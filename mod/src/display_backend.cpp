#include "tdur/mod/display_backend.hpp"

#include "display_drain.hpp"

#include <d3d9on12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

namespace tdur::mod {
namespace {
using Microsoft::WRL::ComPtr;

// The bridge's own window operations on this thread (mode, repair, monitor
// and restoration), innermost first. Messages a window receives from its own
// thread during SetWindowPos/SetWindowLongPtrW are sent synchronously, so the
// HWND procedure can tell them from foreign changes. Each operation records
// the host-handler depth where it began: a message received deeper comes
// from a call made by the host's handler while the operation was running
// (the host reacting to the bridge's WM_SIZE), not from the bridge. Thread
// state, not an Impl flag: ~Impl runs restoreWindow() after the owning
// unique_ptr has already been cleared.
thread_local unsigned hostHandlerDepth = 0;
struct WindowOperation;
thread_local const WindowOperation* currentOperation = nullptr;
struct WindowOperation {
    // What the operation leaves on screen. Only borderless is constrained.
    enum class Target : std::uint8_t {
        windowed,
        borderless,
        exclusive,
        restore,
        monitor
    };
    WindowOperation(HWND target_window, Target operation_target) noexcept
        : window(target_window), target(operation_target),
          level(hostHandlerDepth), previous(currentOperation) {
        currentOperation = this;
    }
    ~WindowOperation() { currentOperation = previous; }
    WindowOperation(const WindowOperation&) = delete;
    WindowOperation& operator=(const WindowOperation&) = delete;

    HWND window;
    Target target;
    unsigned level;
    const WindowOperation* previous;
};

WindowOperation::Target TargetOf(WindowMode mode) noexcept {
    switch (mode) {
    case WindowMode::windowed:
        return WindowOperation::Target::windowed;
    case WindowMode::borderless:
        return WindowOperation::Target::borderless;
    case WindowMode::exclusive:
        break;
    }
    return WindowOperation::Target::exclusive;
}

// Innermost operation of the bridge on this HWND, or null.
const WindowOperation* OperationOn(HWND window) noexcept {
    for (auto* operation = currentOperation; operation != nullptr;
         operation = operation->previous)
        if (operation->window == window)
            return operation;
    return nullptr;
}

void Check(HRESULT result, const char* operation) {
    if (FAILED(result))
        throw DisplayError(result, operation);
}

// RTV of readback_surface9, after the three swap chain buffers at most.
constexpr UINT ReadbackRtv = 3;

// Marks the site of a profiled presentation (no-op without one).
void MarkSite(PresentProbe* probe, std::uint32_t site) noexcept {
    if (probe && probe->mark)
        probe->mark(probe->mark_context, site);
}

struct Handle {
    HANDLE value = nullptr;
    ~Handle() {
        if (value)
            CloseHandle(value);
    }
};

struct SystemD3D9 {
    HMODULE value = nullptr;
    ~SystemD3D9() {
        if (value)
            FreeLibrary(value);
    }
};

struct SinkWindow {
    HWND value = nullptr;
    ~SinkWindow() {
        if (value)
            DestroyWindow(value);
    }
};

std::string ErrorText(HRESULT result, const char* operation) {
    char text[256]{};
    std::snprintf(text, sizeof(text), "%s: HRESULT 0x%08lX", operation,
                  static_cast<unsigned long>(result));
    return text;
}

MonitorState DescribeMonitor(HMONITOR monitor) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info))
        throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                           "GetMonitorInfoW");
    MonitorState result;
    result.handle = monitor;
    result.bounds = info.rcMonitor;
    result.work_area = info.rcWork;
    result.gdi_name = info.szDevice;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (EnumDisplaySettingsExW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode,
                               0) &&
        mode.dmDisplayFrequency > 1) {
        result.refresh_numerator = mode.dmDisplayFrequency;
    }

    // The integer GDI rate rounds e.g. 60000/1001. Match the current source to
    // its active DisplayConfig paths, retaining the exact rational rate.
    for (unsigned retry = 0; retry < 3; ++retry) {
        UINT32 pathCount = 0;
        UINT32 modeCount = 0;
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount,
                                        &modeCount) != ERROR_SUCCESS)
            break;
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
        const LONG status =
            QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(),
                               &modeCount, modes.data(), nullptr);
        if (status == ERROR_INSUFFICIENT_BUFFER)
            continue;
        if (status != ERROR_SUCCESS)
            break;
        for (UINT32 index = 0; index < pathCount; ++index) {
            const auto& path = paths[index];
            DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
            name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            name.header.size = sizeof(name);
            name.header.adapterId = path.sourceInfo.adapterId;
            name.header.id = path.sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS ||
                result.gdi_name != name.viewGdiDeviceName)
                continue;
            const auto rate = path.targetInfo.refreshRate;
            if (rate.Numerator == 0 || rate.Denominator == 0)
                continue;
            const double hz =
                static_cast<double>(rate.Numerator) / rate.Denominator;
            if (result.rational_refresh_observed) {
                const bool differs =
                    static_cast<uint64_t>(result.refresh_numerator) *
                        rate.Denominator !=
                    static_cast<uint64_t>(rate.Numerator) *
                        result.refresh_denominator;
                result.cloned_source_ambiguous |= differs;
                if (hz >= result.refresh_hz())
                    continue;
            }
            result.refresh_numerator = rate.Numerator;
            result.refresh_denominator = rate.Denominator;
            result.rational_refresh_observed = true;
        }
        break;
    }
    return result;
}

BOOL CALLBACK CollectMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM parameter) {
    auto& list = *reinterpret_cast<std::vector<HMONITOR>*>(parameter);
    list.push_back(monitor);
    return TRUE;
}

D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* resource,
                                  D3D12_RESOURCE_STATES before,
                                  D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    return barrier;
}

constexpr char BlitShader[] = R"(
Texture2D<float4> sourceTexture : register(t0);
SamplerState pointSampler : register(s0);
struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };
Vertex vsMain(uint id : SV_VertexID) {
    Vertex v;
    v.uv = float2((id << 1) & 2, id & 2);
    v.position = float4(v.uv.x * 2 - 1, 1 - v.uv.y * 2, 0, 1);
    return v;
}
float4 psMain(Vertex v) : SV_Target {
    return float4(sourceTexture.SampleLevel(pointSampler, v.uv, 0).rgb, 1);
}
)";

DXGI_FORMAT SampleFormat(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
        return DXGI_FORMAT_B8G8R8X8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    default:
        throw DisplayError(DXGI_ERROR_UNSUPPORTED,
                           "unsupported D3D9On12 source format");
    }
}
HMODULE ResidentSystemD3D9() {
    static const HMODULE module = [] {
        std::array<wchar_t, MAX_PATH> path{};
        const UINT length =
            GetSystemDirectoryW(path.data(), static_cast<UINT>(path.size()));
        if (length == 0 || length + 11 >= path.size())
            throw DisplayError(E_FAIL, "GetSystemDirectoryW d3d9");
        const std::wstring file =
            std::wstring(path.data(), length) + L"\\d3d9.dll";
        const HMODULE loaded =
            LoadLibraryExW(file.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!loaded)
            throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                               "LoadLibraryExW system d3d9");
        return loaded;
    }();
    // No static destructor calls FreeLibrary during loader teardown. Public
    // COM methods remain backed by their real system module until process exit.
    return module;
}
} // namespace

IDirect3D9* CreateFactory9On12(UINT sdkVersion) {
    const FARPROC address =
        GetProcAddress(ResidentSystemD3D9(), "Direct3DCreate9On12");
    if (!address)
        throw DisplayError(DXGI_ERROR_UNSUPPORTED,
                           "Direct3DCreate9On12 missing");
    PFN_Direct3DCreate9On12 create = nullptr;
    static_assert(sizeof(create) == sizeof(address));
    std::memcpy(&create, &address, sizeof(create));
    D3D9ON12_ARGS overrides{};
    overrides.Enable9On12 = TRUE;
    auto* result = create(sdkVersion, &overrides, 1);
    if (!result)
        throw DisplayError(D3DERR_NOTAVAILABLE, "Direct3DCreate9On12");
    return result;
}

DisplayError::DisplayError(HRESULT result, const char* operation)
    : std::runtime_error(ErrorText(result, operation)), result_(result) {}

double MonitorState::refresh_hz() const noexcept {
    return refresh_denominator == 0
               ? 0
               : static_cast<double>(refresh_numerator) / refresh_denominator;
}

double EffectiveFrameCap(const DisplayPreferences& preferences,
                         double refresh) {
    if (preferences.cap == FrameCapMode::unlimited)
        return 0;
    if (preferences.cap == FrameCapMode::fixed) {
        if (!std::isfinite(preferences.fixed_fps) ||
            preferences.fixed_fps < 1 || preferences.fixed_fps > 1000)
            throw std::invalid_argument("fixed frame cap must be in [1,1000]");
        return preferences.fixed_fps;
    }
    if (!std::isfinite(refresh) || refresh < 1 || refresh > 1000)
        throw std::invalid_argument("invalid monitor refresh rate");
    return preferences.cap == FrameCapMode::native_minus_three
               ? std::max(1.0, refresh - 3.0)
               : refresh;
}

DisplayHostHandlerScope::DisplayHostHandlerScope() noexcept {
    ++hostHandlerDepth;
}

DisplayHostHandlerScope::~DisplayHostHandlerScope() { --hostHandlerDepth; }

bool DisplayWindowOperationActive() noexcept {
    return currentOperation != nullptr &&
           currentOperation->level == hostHandlerDepth;
}

SwitchSetting ParseSwitchSetting(const wchar_t* value, DWORD length,
                                 DWORD last_error) noexcept {
    if (length == 0)
        return last_error == ERROR_ENVVAR_NOT_FOUND ? SwitchSetting::absent
                                                    : SwitchSetting::invalid;
    if (length == 1 && value != nullptr && value[0] == L'1')
        return SwitchSetting::enabled;
    if (length == 1 && value != nullptr && value[0] == L'0')
        return SwitchSetting::disabled;
    return SwitchSetting::invalid;
}

BorderlessCorrectionGuard::Verdict
BorderlessCorrectionGuard::record(Kind kind, std::uint64_t now_ms) noexcept {
    opened_ = false;
    if (!anchored_) {
        anchored_ = true;
        last_summary_ms_ = now_ms;
    }
    if (kind == Kind::migration) {
        ++counters_.migrations;
        return Verdict::apply;
    }
    if (episode_ && now_ms >= suspended_until_) {
        // A fresh ring: the instants suspended inside the episode must not
        // reopen it at once, or a lasting cause would suspend forever.
        episode_ = false;
        ring_count_ = 0;
        ring_next_ = 0;
    }
    ring_[ring_next_] = now_ms;
    ring_next_ = (ring_next_ + 1) % storm_corrections;
    if (ring_count_ < storm_corrections)
        ++ring_count_;
    // Oldest of the last five instants, the current one included.
    const std::uint64_t oldest = ring_[ring_next_];
    if (!episode_ && ring_count_ == storm_corrections &&
        now_ms - oldest < storm_window_ms) {
        episode_ = opened_ = true;
        suspended_until_ = now_ms + suspension_ms;
        ++counters_.storms;
    }
    if (kind == Kind::constrained) {
        ++counters_.constrained;
        return opened_ ? Verdict::apply_storm : Verdict::apply;
    }
    if (episode_) {
        ++counters_.suspended;
        return Verdict::suspend;
    }
    ++counters_.repaired;
    return Verdict::apply;
}

bool BorderlessCorrectionGuard::take_individual_line() noexcept {
    if (individual_left_ == 0)
        return false;
    --individual_left_;
    return true;
}

bool BorderlessCorrectionGuard::take_storm_line() noexcept {
    if (storm_left_ == 0)
        return false;
    --storm_left_;
    return true;
}

bool BorderlessCorrectionGuard::changed() const noexcept {
    return counters_.constrained != summarized_.constrained ||
           counters_.repaired != summarized_.repaired ||
           counters_.suspended != summarized_.suspended ||
           counters_.storms != summarized_.storms ||
           counters_.migrations != summarized_.migrations ||
           counters_.skipped != summarized_.skipped;
}

bool BorderlessCorrectionGuard::summary_due(std::uint64_t now_ms) noexcept {
    if (!anchored_ || !changed())
        return false;
    // 5 s for the first 32 summaries, then 10 s, 20 s, 40 s... (capped
    // shift: about 60 days, far beyond any session).
    const unsigned doubling =
        summaries_ < summary_lines
            ? 0U
            : std::min(summaries_ - summary_lines + 1U, 20U);
    if (now_ms - last_summary_ms_ < (summary_interval_ms << doubling))
        return false;
    ++summaries_;
    last_summary_ms_ = now_ms;
    summarized_ = counters_;
    return true;
}

bool BorderlessCorrectionGuard::take_sparse_notice() noexcept {
    if (sparse_noticed_ || summaries_ < summary_lines)
        return false;
    sparse_noticed_ = true;
    return true;
}

bool BorderlessCorrectionGuard::final_summary_due() noexcept {
    if (!changed())
        return false;
    summarized_ = counters_;
    return true;
}

PresentationPolicy SelectPresentationPolicy(bool exclusive, bool tearing,
                                            bool allowTearing,
                                            bool vsync) noexcept {
    PresentationPolicy policy;
    policy.sync_interval = vsync ? 1U : 0U;
    policy.vrr_eligible = !exclusive && tearing && allowTearing && !vsync;
    policy.present_flags =
        policy.vrr_eligible ? DXGI_PRESENT_ALLOW_TEARING : 0U;
    return policy;
}

struct DisplayBackend::Impl {
    // Kept alive until all D3D9 COM objects have been destroyed.
    SystemD3D9 runtime;
    SinkWindow sink;
    HWND window;
    DWORD ownerThread;
    LONG_PTR originalStyle;
    LONG_PTR originalExStyle;
    WINDOWPLACEMENT originalPlacement{sizeof(WINDOWPLACEMENT)};
    DisplayPreferences preferences;
    DisplayState status;
    LARGE_INTEGER frequency{};
    int64_t nextDeadline = 0;
    // Monitor description cached until the window changes monitor or the
    // display configuration changes: no periodic query on the render thread.
    bool monitorStale = true;
    // A description without a proven DisplayConfig rate (GDI fallback, which
    // can be 60 Hz) is retried every two seconds, five times at most, so a
    // transient QueryDisplayConfig failure cannot pin the native cap.
    ULONGLONG monitorRetryAt = 0;
    unsigned monitorRetries = 0;

    // A display configuration change (resolution, refresh rate, DPI) or a
    // new work area makes the cached description stale. Owner thread only:
    // refresh() reads the flag there, so no other thread ever writes it.
    bool noteDisplayChange(UINT message, WPARAM wparam) noexcept {
        if (GetCurrentThreadId() != ownerThread)
            return false;
        if (message != WM_DISPLAYCHANGE && message != WM_DPICHANGED &&
            !(message == WM_SETTINGCHANGE && wparam == SPI_SETWORKAREA) &&
            !(message == WM_ACTIVATEAPP && wparam != FALSE))
            return false;
        monitorStale = true;
        return true;
    }
    // Sampleable copy of the D3D9 source, kept while the source description
    // is unchanged; dropped on any failed submission and on device reset.
    ComPtr<ID3D12Resource> sampledCache;
    D3D12_RESOURCE_DESC sampledCacheDesc{};
    Handle pacingTimer;
    Handle fenceEvent;
    ComPtr<IDirect3D9Ex> factory9;
    ComPtr<IDirect3D9> compatibilityFactory9;
    IDirect3DDevice9* device9 = nullptr;
    ComPtr<IDirect3DDevice9Ex> reference9;
    ComPtr<IDirect3DSurface9> referenceTarget;
    ComPtr<ID3D12Device> device;
    ComPtr<IDXGIFactory5> factory;
    ComPtr<IDXGISwapChain3> swapchain;
    // Two buffers, three with the flux policy.
    std::array<ComPtr<ID3D12Resource>, 3> buffers;
    UINT bufferCount = 2;
    UINT swapWidth = 0;
    UINT swapHeight = 0;
    UINT swapFlags = 0;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    ComPtr<ID3D12Fence> fence;
    uint64_t fenceValue = 0;
    ComPtr<ID3D12DescriptorHeap> rtvs;
    ComPtr<ID3D12DescriptorHeap> srvs;
    UINT rtvIncrement = 0;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline;
    struct BlitLifetime {
        ComPtr<IDirect3DSurface9> source;
        ComPtr<IDirect3DDevice9On12> interop;
        ComPtr<ID3D12Resource> unwrapped;
        ComPtr<ID3D12Resource> sampled;
        ComPtr<ID3D12Resource> output;
        ComPtr<ID3D12Resource> readback;
        bool returned = false;
    };
    std::unique_ptr<BlitLifetime> pendingBlit;
    BorderlessCorrectionGuard guard;
    bool skippedMonitorLogged = false;
    bool skippedRectangleLogged = false;
    // Two timestamp queries of the copy list and their readback,
    // created at the first profiled presentation only. Each blit waits for
    // its own fence, so the readback is complete when it is read.
    ComPtr<ID3D12QueryHeap> timestampHeap;
    ComPtr<ID3D12Resource> timestampReadback;
    HRESULT timestampStatus = S_OK;
    // The probe of the presentation in progress, set by
    // present_surface9 around its own blit only (never for a readback).
    PresentProbe* presentProbe = nullptr;

    // Optional flux presentation. See DisplayPreferences::present_flux.
    // Call n copies the game's back buffer into slot n % 3 with D3D9
    // (StretchRect), returns the slot checked out by call n - 1, checks
    // out slot (n - 1) % 3 and draws it with the frame context n % 3 of the
    // ring. A slot is thus copied at n, checked out at n + 1, returned at
    // n + 2 and copied again at n + 3: never used by D3D9 while checked out.
    // A frame context is reused three calls later, after its own fence.
    static constexpr UINT FluxDepth = 3;
    struct FluxFrame {
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> commands;
        uint64_t fence_value = 0; // 0: nothing in flight
        // Kept until the frame's fence is reached.
        ComPtr<ID3D12Resource> unwrapped, sampled, output;
        bool timed = false;
        std::int64_t execute_qpc = 0;
    };
    std::array<FluxFrame, FluxDepth> fluxFrames;
    std::array<ComPtr<IDirect3DSurface9>, FluxDepth> fluxSlots;
    UINT fluxSlotWidth = 0, fluxSlotHeight = 0;
    D3DFORMAT fluxSlotFormat = D3DFMT_UNKNOWN;
    // References of device9 held by the slots, measured at their creation.
    ULONG fluxDeviceRefs = 0;
    // The single-sample target an antialiased surface is resolved into, kept
    // from one blit to the next. Created and released around each blit, its
    // returned checkout is still read by the D3D9 worker thread afterwards
    // (use after free in d3d9on12, Windows build 26300, December 2026).
    // References of device9 it holds, measured like those of the slots.
    ComPtr<IDirect3DSurface9> resolveTarget;
    UINT resolveWidth = 0, resolveHeight = 0;
    D3DFORMAT resolveFormat = D3DFMT_UNKNOWN;
    ULONG resolveDeviceRefs = 0;
    ComPtr<ID3D12Resource> fluxSampled;
    D3D12_RESOURCE_DESC fluxSampledDesc{};
    // The slot checked out by the previous call, returned by the next one
    // with the fence value of the copy that read it.
    ComPtr<IDirect3DSurface9> fluxCheckedOut;
    uint64_t fluxCheckedOutValue = 0;
    // Calls since the last drain; call 0 has nothing to show yet.
    uint64_t fluxSequence = 0;
    // The cap's deadline (QPC), decided by wait_for_frame, waited for right
    // before DXGI; 0: no wait.
    std::int64_t fluxDeadline = 0;
    ComPtr<ID3D12QueryHeap> fluxTimestampHeap;
    ComPtr<ID3D12Resource> fluxTimestampReadback;
    HRESULT fluxTimestampStatus = S_OK;
    // The swap chain's frame latency waitable object (owned handle); after a
    // timeout it is only polled until it is signaled again, so that an
    // occluded window never stalls the game's thread.
    Handle latencyObject;
    bool latencyPolled = false;
    // Waited for in this call already (at most once per presented frame).
    bool latencyConsumed = false;
    static constexpr UINT FluxMaximumLatency = 2;
    static constexpr DWORD FluxLatencyTimeoutMs = 100;

    static std::int64_t Now() noexcept {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        return now.QuadPart;
    }

    static bool Cycles(std::uint64_t& cycles) noexcept {
        ULONG64 value = 0;
        if (!QueryThreadCycleTime(GetCurrentThread(), &value))
            return false;
        cycles = value;
        return true;
    }

    // The HRESULT of the exception being handled (inside a catch).
    static HRESULT CurrentFailure() noexcept {
        try {
            throw;
        } catch (const DisplayError& error) {
            return error.result();
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        } catch (...) {
            return E_FAIL;
        }
    }

    // The swap chain's frame latency object, once per presented
    // frame before its buffer is drawn, by the flux and (after a refusal)
    // by the synchronous copy. Bounded; after a timeout only polled until
    // it is signaled again. False when the wait itself failed.
    bool waitLatency(PresentProbe* probe) noexcept {
        if (!latencyObject.value || latencyConsumed)
            return true;
        latencyConsumed = true;
        MarkSite(probe, present_site::latency);
        const DWORD waited = WaitForSingleObjectEx(
            latencyObject.value, latencyPolled ? 0 : FluxLatencyTimeoutMs,
            FALSE);
        if (waited == WAIT_FAILED)
            return false;
        latencyPolled = waited == WAIT_TIMEOUT;
        if (probe) {
            probe->latency_waited = true;
            probe->latency_timeout = waited == WAIT_TIMEOUT;
        }
        return true;
    }

    bool ensureTimestamps(PresentProbe& probe) noexcept {
        if (timestampHeap && timestampReadback)
            return true;
        if (FAILED(timestampStatus) || !device) {
            probe.gpu_status =
                FAILED(timestampStatus) ? timestampStatus : E_UNEXPECTED;
            return false;
        }
        D3D12_QUERY_HEAP_DESC heapDesc{};
        heapDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        heapDesc.Count = 2;
        HRESULT result =
            device->CreateQueryHeap(&heapDesc, IID_PPV_ARGS(&timestampHeap));
        if (SUCCEEDED(result)) {
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_READBACK;
            D3D12_RESOURCE_DESC buffer{};
            buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            buffer.Width = 2 * sizeof(UINT64);
            buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1;
            buffer.SampleDesc.Count = 1;
            buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            result = device->CreateCommittedResource(
                &heap, D3D12_HEAP_FLAG_NONE, &buffer,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                IID_PPV_ARGS(&timestampReadback));
        }
        if (FAILED(result)) {
            timestampStatus = result;
            timestampHeap.Reset();
            timestampReadback.Reset();
            probe.gpu_status = result;
            return false;
        }
        return true;
    }

    void readTimestamps(PresentProbe& probe) noexcept {
        void* mapped = nullptr;
        const D3D12_RANGE range{0, 2 * sizeof(UINT64)};
        const HRESULT result = timestampReadback->Map(0, &range, &mapped);
        if (FAILED(result) || !mapped) {
            probe.gpu_status = FAILED(result) ? result : E_POINTER;
            return;
        }
        std::array<UINT64, 2> stamps{};
        std::memcpy(stamps.data(), mapped, sizeof(stamps));
        const D3D12_RANGE written{0, 0};
        timestampReadback->Unmap(0, &written);
        probe.gpu_begin = stamps[0];
        probe.gpu_end = stamps[1];
        probe.gpu_valid = stamps[0] != 0 && stamps[1] >= stamps[0];
    }

    Impl(HWND target, DisplayPreferences prefs)
        : window(target), ownerThread(GetCurrentThreadId()),
          originalStyle(GetWindowLongPtrW(target, GWL_STYLE)),
          originalExStyle(GetWindowLongPtrW(target, GWL_EXSTYLE)),
          preferences(prefs) {
        if (!IsWindow(window) ||
            GetWindowThreadProcessId(window, nullptr) != ownerThread)
            throw std::invalid_argument(
                "display HWND must belong to this thread");
        if (!GetWindowPlacement(window, &originalPlacement))
            throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                               "GetWindowPlacement");
        QueryPerformanceFrequency(&frequency);
        pacingTimer.value = CreateWaitableTimerExW(
            nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
            TIMER_MODIFY_STATE | SYNCHRONIZE);
        if (!pacingTimer.value)
            pacingTimer.value = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        if (!pacingTimer.value)
            throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                               "CreateWaitableTimer");
        Check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)),
              "CreateDXGIFactory2");
        BOOL allow = FALSE;
        status.tearing_supported =
            SUCCEEDED(factory->CheckFeatureSupport(
                DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow))) &&
            allow;
        swapFlags =
            status.tearing_supported ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0U;
        // Three buffers and the frame latency waitable object.
        status.present_flux_requested = preferences.present_flux;
        status.present_flux_active = preferences.present_flux;
        if (preferences.present_flux) {
            bufferCount = 3;
            swapFlags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        }
        WNDCLASSW klass{};
        klass.lpfnWndProc = DefWindowProcW;
        klass.hInstance = GetModuleHandleW(nullptr);
        klass.lpszClassName = L"TDUR.D3D9On12.RenderSink.v1";
        if (!RegisterClassW(&klass) &&
            GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                               "RegisterClassW render sink");
        sink.value = CreateWindowExW(
            0, klass.lpszClassName, L"TDU reconstruction D3D9On12 render sink",
            WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, klass.hInstance, nullptr);
        if (!sink.value)
            throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                               "CreateWindowExW render sink");
        refresh();
    }

    void restoreWindow(bool restoreChain = true) noexcept {
        WindowOperation operation(window, WindowOperation::Target::restore);
        if (restoreChain && swapchain)
            swapchain->SetFullscreenState(FALSE, nullptr);
        if (IsWindow(window) && GetCurrentThreadId() == ownerThread) {
            SetWindowLongPtrW(window, GWL_STYLE, originalStyle);
            SetWindowLongPtrW(window, GWL_EXSTYLE, originalExStyle);
            auto placement = originalPlacement;
            // GetWindowPlacement can report SW_SHOWNORMAL for a window that
            // has never been shown. Do not turn destruction into ShowWindow.
            if ((originalStyle & WS_VISIBLE) == 0)
                placement.showCmd = SW_HIDE;
            else if (placement.showCmd == SW_SHOWNORMAL)
                placement.showCmd = SW_SHOWNOACTIVATE;
            SetWindowPlacement(window, &placement);
            SetWindowPos(window, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                             SWP_NOACTIVATE | SWP_FRAMECHANGED);
        }
    }

    ~Impl() {
        if (!device) {
            restoreWindow();
            finalSummary();
            return;
        }
        auto start = GetTickCount64();
        stage("chain-begin", start);
        restoreWindow();
        for (auto& buffer : buffers)
            buffer.Reset();
        swapchain.Reset();
        stage("chain", start);
        start = GetTickCount64();
        stage("on12-begin", start);
        referenceTarget.Reset();
        reference9.Reset();
        factory9.Reset();
        compatibilityFactory9.Reset();
        stage("on12", start);
        start = GetTickCount64();
        stage("resources-begin", start);
        for (auto& frame : fluxFrames) {
            frame.commands.Reset();
            frame.allocator.Reset();
        }
        commands.Reset();
        allocator.Reset();
        pipeline.Reset();
        root.Reset();
        timestampReadback.Reset();
        timestampHeap.Reset();
        fluxTimestampReadback.Reset();
        fluxTimestampHeap.Reset();
        sampledCache.Reset();
        srvs.Reset();
        rtvs.Reset();
        fence.Reset();
        stage("resources", start);
        start = GetTickCount64();
        stage("queue-begin", start);
        queue.Reset();
        stage("queue", start);
        start = GetTickCount64();
        stage("device-begin", start);
        device.Reset();
        stage("device", start);
        finalSummary();
    }

    HRESULT removalReason = S_OK;
    bool stopped = false;
    bool firstPresent = false;
    ComPtr<ID3D12Resource> pendingReadback;
    void stage(const char* operation, ULONGLONG start,
               HRESULT hr = S_OK) const noexcept {
        SYSTEMTIME now{};
        GetLocalTime(&now);
        char line[320]{};
        std::snprintf(line, sizeof(line),
                      "gpu-step step=%s duration_ms=%llu pid=%lu "
                      "local=%04u-%02u-%02uT%02u:%02u:%02u.%03u path=on12-%s "
                      "hr=0x%08lx reason=0x%08lx",
                      operation, GetTickCount64() - start,
                      GetCurrentProcessId(), now.wYear, now.wMonth, now.wDay,
                      now.wHour, now.wMinute, now.wSecond, now.wMilliseconds,
                      status.present_flux_active ? "flux" : "classic",
                      static_cast<unsigned long>(hr),
                      static_cast<unsigned long>(removalReason));
        logText(line);
        if (GetEnvironmentVariableW(L"TDUR_GPU_TRIAL", nullptr, 0))
            std::fprintf(stderr, "%s\n", line);
    }

    bool lost(HRESULT hr, const char* operation) noexcept {
        if (stopped)
            return true;
        removalReason = device ? device->GetDeviceRemovedReason() : S_OK;
        if (SUCCEEDED(removalReason) && hr != DXGI_ERROR_DEVICE_REMOVED &&
            hr != DXGI_ERROR_DEVICE_HUNG && hr != DXGI_ERROR_DEVICE_RESET)
            return false;
        stopped = true;
        status.backend_failure = FAILED(removalReason) ? removalReason : hr;
        stage(operation, GetTickCount64(), hr);
        return true;
    }

    // Owner-thread correction log; a no-op without preferences.log.
    void logText(const char* text) const noexcept {
        if (preferences.log)
            preferences.log(text, preferences.log_context);
    }

    void stormLine() noexcept {
        if (!guard.take_storm_line())
            return;
        const auto& n = guard.counters();
        char text[192]{};
        std::snprintf(text, sizeof(text),
                      "display-borderless-correction-storm constrained=%llu "
                      "repaired=%llu suspended=%llu storms=%llu",
                      static_cast<unsigned long long>(n.constrained),
                      static_cast<unsigned long long>(n.repaired),
                      static_cast<unsigned long long>(n.suspended),
                      static_cast<unsigned long long>(n.storms));
        logText(text);
    }

    void summaryLine() const noexcept {
        const auto& n = guard.counters();
        char text[256]{};
        std::snprintf(text, sizeof(text),
                      "display-borderless-correction-summary constrained=%llu "
                      "repaired=%llu suspended=%llu storms=%llu "
                      "migrations=%llu skipped=%llu",
                      static_cast<unsigned long long>(n.constrained),
                      static_cast<unsigned long long>(n.repaired),
                      static_cast<unsigned long long>(n.suspended),
                      static_cast<unsigned long long>(n.storms),
                      static_cast<unsigned long long>(n.migrations),
                      static_cast<unsigned long long>(n.skipped));
        logText(text);
    }

    void periodicSummary() noexcept {
        if (!guard.summary_due(GetTickCount64()))
            return;
        summaryLine();
        // Once: the summaries go on, at a doubling interval.
        if (guard.take_sparse_notice())
            logText("display-borderless-correction-summary-sparse after=32 "
                    "next_interval_ms=10000 doubling=1");
    }

    // The constraint had to abstain: counted in every summary, one line per reason.
    void skipped(bool& logged, const char* reason, DWORD error) noexcept {
        guard.record_skipped();
        if (logged)
            return;
        logged = true;
        char text[128]{};
        std::snprintf(
            text, sizeof(text),
            "display-borderless-constraint-skipped reason=%s "
            "error=%lu n=%llu",
            reason, static_cast<unsigned long>(error),
            static_cast<unsigned long long>(guard.counters().skipped));
        logText(text);
    }

    void finalSummary() noexcept {
        if (guard.final_summary_due())
            summaryLine();
    }

    BorderlessCorrectionGuard::Verdict
    recordCorrection(BorderlessCorrectionGuard::Kind kind) noexcept {
        const auto verdict = guard.record(kind, GetTickCount64());
        if (guard.opened_episode())
            stormLine();
        return verdict;
    }

    DisplayBackend::WindowConstraint constrain(UINT message, WPARAM wparam,
                                               LPARAM lparam) noexcept {
        DisplayBackend::WindowConstraint result;
        // The innermost bridge operation on this HWND, if any, decides what
        // must stay on screen; outside any, the current mode does. At the
        // operation's own level the message is the bridge's: exempt unless
        // the operation targets borderless, where the bridge's request equals
        // the bounds and any difference was written by the host handler. A
        // deeper message is a call made by the host handler meanwhile.
        const WindowOperation* operation = OperationOn(window);
        const bool ownLevel =
            operation != nullptr && operation->level == hostHandlerDepth;
        const bool borderless =
            operation != nullptr
                ? operation->target == WindowOperation::Target::borderless
                : preferences.mode == WindowMode::borderless;
        const char* bridge = operation == nullptr ? "none"
                             : ownLevel           ? "altered"
                                                  : "reaction";
        // Ignored cases are not refusals and write nothing: another thread,
        // another mode, a bridge operation that does not target borderless,
        // a dead HWND.
        if (GetCurrentThreadId() != ownerThread || !borderless ||
            !preferences.constrain_borderless || status.exclusive_active ||
            window == nullptr || !IsWindow(window))
            return result;
        char text[192]{};
        if (message == WM_WINDOWPOSCHANGING) {
            auto* position = reinterpret_cast<WINDOWPOS*>(lparam);
            if (position == nullptr || position->hwnd != window)
                return result;
            const UINT flags = position->flags;
            if ((flags & SWP_NOSIZE) && (flags & SWP_NOMOVE))
                return result;
            // Abstentions below are counted and announced once per reason.
            RECT current{};
            if ((flags & (SWP_NOSIZE | SWP_NOMOVE)) &&
                !GetWindowRect(window, &current)) {
                skipped(skippedRectangleLogged, "rect", GetLastError());
                return result;
            }
            const RECT bounds = status.monitor.bounds;
            if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) {
                skipped(skippedMonitorLogged, "monitor", ERROR_SUCCESS);
                return result;
            }
            const long x = (flags & SWP_NOMOVE) ? current.left : position->x;
            const long y = (flags & SWP_NOMOVE) ? current.top : position->y;
            const long width = (flags & SWP_NOSIZE)
                                   ? current.right - current.left
                                   : position->cx;
            const long height = (flags & SWP_NOSIZE)
                                    ? current.bottom - current.top
                                    : position->cy;
            const RECT target{x, y, x + width, y + height};
            if (EqualRect(&target, &bounds))
                return result;
            // Minimized or being minimized: never restore or resize.
            if ((GetWindowLongPtrW(window, GWL_STYLE) & WS_MINIMIZE) != 0 ||
                (x <= -32000 && y <= -32000))
                return result;
            // An exact other monitor is a shell migration (Win+Shift+arrow).
            const HMONITOR other =
                MonitorFromRect(&target, MONITOR_DEFAULTTONULL);
            MONITORINFO info{};
            info.cbSize = sizeof(info);
            if (other && other != status.monitor.handle &&
                GetMonitorInfoW(other, &info) &&
                EqualRect(&info.rcMonitor, &target)) {
                recordCorrection(BorderlessCorrectionGuard::Kind::migration);
                if (guard.take_individual_line()) {
                    std::snprintf(text, sizeof(text),
                                  "display-borderless-monitor-migration n=%llu",
                                  static_cast<unsigned long long>(
                                      guard.counters().migrations));
                    logText(text);
                }
                return result;
            }
            position->x = bounds.left;
            position->y = bounds.top;
            position->cx = bounds.right - bounds.left;
            position->cy = bounds.bottom - bounds.top;
            position->flags &= ~static_cast<UINT>(SWP_NOMOVE | SWP_NOSIZE);
            result.changed = result.position = true;
            result.requested_width = width;
            result.requested_height = height;
            recordCorrection(BorderlessCorrectionGuard::Kind::constrained);
            if (guard.take_individual_line()) {
                std::snprintf(text, sizeof(text),
                              "display-borderless-constrained kind=position "
                              "req=%ldx%ld out=%ldx%ld n=%llu bridge=%s",
                              width, height, bounds.right - bounds.left,
                              bounds.bottom - bounds.top,
                              static_cast<unsigned long long>(
                                  guard.counters().constrained),
                              bridge);
                logText(text);
            }
            periodicSummary();
            return result;
        }
        if (message != WM_STYLECHANGING)
            return result;
        auto* change = reinterpret_cast<STYLESTRUCT*>(lparam);
        if (change == nullptr)
            return result;
        if (static_cast<int>(wparam) == GWL_STYLE) {
            // Removing a frame never restores a minimized window, so the
            // style constraint also applies while minimized.
            constexpr DWORD decoration = WS_CAPTION | WS_THICKFRAME |
                                         WS_SYSMENU | WS_MINIMIZEBOX |
                                         WS_MAXIMIZEBOX;
            const DWORD next = (change->styleNew & ~decoration) | WS_POPUP;
            if (next == change->styleNew)
                return result;
            const unsigned caption =
                (change->styleNew & WS_CAPTION) == WS_CAPTION ? 1U : 0U;
            const unsigned frame =
                (change->styleNew & WS_THICKFRAME) != 0 ? 1U : 0U;
            change->styleNew = next;
            result.changed = result.style = true;
            recordCorrection(BorderlessCorrectionGuard::Kind::constrained);
            if (guard.take_individual_line()) {
                std::snprintf(text, sizeof(text),
                              "display-borderless-constrained kind=style "
                              "caption=%u frame=%u n=%llu bridge=%s",
                              caption, frame,
                              static_cast<unsigned long long>(
                                  guard.counters().constrained),
                              bridge);
                logText(text);
            }
        } else if (static_cast<int>(wparam) == GWL_EXSTYLE) {
            constexpr DWORD edges = WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE |
                                    WS_EX_CLIENTEDGE | WS_EX_STATICEDGE;
            const DWORD removed = change->styleNew & (edges | WS_EX_TOPMOST);
            if (removed == 0)
                return result;
            change->styleNew &= ~(edges | WS_EX_TOPMOST);
            result.changed = result.extended_style = true;
            recordCorrection(BorderlessCorrectionGuard::Kind::constrained);
            if (guard.take_individual_line()) {
                std::snprintf(text, sizeof(text),
                              "display-borderless-constrained kind=exstyle "
                              "edges=%u topmost=%u n=%llu bridge=%s",
                              (removed & edges) ? 1U : 0U,
                              (removed & WS_EX_TOPMOST) ? 1U : 0U,
                              static_cast<unsigned long long>(
                                  guard.counters().constrained),
                              bridge);
                logText(text);
            }
        } else {
            return result;
        }
        periodicSummary();
        return result;
    }

    void checkUsable() {
        if (FAILED(status.backend_failure))
            throw DisplayError(
                status.backend_failure,
                "display backend is in a persistent failure state");
        if (lost(S_OK, "availability"))
            throw DisplayError(status.backend_failure,
                               "D3D12 device availability");
    }

    void owner() const {
        if (GetCurrentThreadId() != ownerThread)
            throw std::logic_error(
                "display operation requires the HWND thread");
    }

    void refresh() {
        owner();
        const auto monitor =
            MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
        const bool retry =
            monitorRetryAt != 0 && GetTickCount64() >= monitorRetryAt;
        if (monitor != status.monitor.handle || monitorStale || retry) {
            const auto previous = status.monitor;
            status.monitor = DescribeMonitor(monitor);
            ++status.monitor_descriptions;
            if (monitor != previous.handle || monitorStale)
                monitorRetries = 0;
            monitorStale = false;
            monitorRetryAt = 0;
            if (!status.monitor.rational_refresh_observed &&
                monitorRetries < 5) {
                ++monitorRetries;
                monitorRetryAt = GetTickCount64() + 2000;
            }
            if (previous.handle != monitor ||
                previous.refresh_numerator !=
                    status.monitor.refresh_numerator ||
                previous.refresh_denominator !=
                    status.monitor.refresh_denominator)
                nextDeadline = 0;
        }
        status.effective_cap_hz =
            EffectiveFrameCap(preferences, status.monitor.refresh_hz());
        const HWND foreground = GetForegroundWindow();
        DWORD foregroundProcess = 0;
        if (foreground)
            GetWindowThreadProcessId(foreground, &foregroundProcess);
        status.window_has_foreground = foreground == window;
        status.process_has_foreground =
            foregroundProcess == GetCurrentProcessId();
        BOOL exclusive = FALSE;
        if (swapchain)
            Check(swapchain->GetFullscreenState(&exclusive, nullptr),
                  "GetFullscreenState");
        status.exclusive_active = exclusive != FALSE;
        status.requested_mode = preferences.mode;
        status.exclusive_transition_pending =
            preferences.mode == WindowMode::exclusive &&
            !status.exclusive_active;
    }

    // Callers hold a WindowOperation naming what this call leaves on screen.
    void style(WindowMode mode) {
        owner();
        refresh();
        const LONG_PTR visible =
            GetWindowLongPtrW(window, GWL_STYLE) & WS_VISIBLE;
        RECT rectangle{};
        LONG_PTR styleBits = WS_CLIPCHILDREN | WS_CLIPSIBLINGS | visible;
        if (mode == WindowMode::windowed) {
            styleBits |= WS_OVERLAPPEDWINDOW;
            const RECT work = status.monitor.work_area;
            const LONG width = static_cast<LONG>(std::min<uint32_t>(
                preferences.window_width,
                static_cast<uint32_t>(work.right - work.left)));
            const LONG height = static_cast<LONG>(std::min<uint32_t>(
                preferences.window_height,
                static_cast<uint32_t>(work.bottom - work.top)));
            rectangle = {0, 0, std::max(1L, width), std::max(1L, height)};
            if (!AdjustWindowRectExForDpi(&rectangle,
                                          static_cast<DWORD>(styleBits), FALSE,
                                          0, GetDpiForWindow(window)))
                throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                                   "AdjustWindowRectExForDpi");
            const LONG outerWidth = std::min(rectangle.right - rectangle.left,
                                             work.right - work.left);
            const LONG outerHeight = std::min(rectangle.bottom - rectangle.top,
                                              work.bottom - work.top);
            rectangle.left =
                work.left + (work.right - work.left - outerWidth) / 2;
            rectangle.top =
                work.top + (work.bottom - work.top - outerHeight) / 2;
            rectangle.right = rectangle.left + outerWidth;
            rectangle.bottom = rectangle.top + outerHeight;
        } else {
            styleBits |= WS_POPUP;
            rectangle = status.monitor.bounds;
        }
        SetLastError(ERROR_SUCCESS);
        const LONG_PTR old = SetWindowLongPtrW(window, GWL_STYLE, styleBits);
        if (old == 0 && GetLastError() != ERROR_SUCCESS)
            throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                               "SetWindowLongPtrW style");
        // No focus spoof, topmost window, desktop mode or system setting.
        const LONG_PTR exStyle =
            originalExStyle &
            ~(WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE |
              WS_EX_STATICEDGE | WS_EX_TOPMOST);
        SetWindowLongPtrW(window, GWL_EXSTYLE, exStyle);
        if (!SetWindowPos(window, nullptr, rectangle.left, rectangle.top,
                          rectangle.right - rectangle.left,
                          rectangle.bottom - rectangle.top,
                          SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED))
            throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                               "SetWindowPos");
    }

    void maintainBorderless() {
        owner();
        if (preferences.mode != WindowMode::borderless ||
            status.exclusive_active || !IsWindow(window) || IsIconic(window))
            return;
        RECT actual{};
        if (!GetWindowRect(window, &actual))
            throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                               "GetWindowRect borderless");
        const auto& target = status.monitor.bounds;
        const auto bits = GetWindowLongPtrW(window, GWL_STYLE);
        const auto edges =
            GetWindowLongPtrW(window, GWL_EXSTYLE) &
            (WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE |
             WS_EX_STATICEDGE | WS_EX_TOPMOST);
        const bool styleMismatch =
            (bits & (WS_POPUP | WS_CAPTION | WS_THICKFRAME)) != WS_POPUP ||
            edges;
        const bool rectangleMismatch =
            actual.left != target.left || actual.top != target.top ||
            actual.right != target.right || actual.bottom != target.bottom;
        if (styleMismatch || rectangleMismatch) {
            // The host can resize its visible HWND after CreateDevice/Reset.
            // Repair only a mismatch; stable frames never call SetWindowPos.
            // The shared guard suspends repairs during a correction storm;
            // the storm line announces it and the counters keep the trace.
            const auto verdict =
                recordCorrection(BorderlessCorrectionGuard::Kind::repaired);
            if (verdict != BorderlessCorrectionGuard::Verdict::suspend) {
                if (guard.take_individual_line()) {
                    char text[160]{};
                    std::snprintf(
                        text, sizeof(text),
                        "display-borderless-repaired style=%u "
                        "rect=%u w=%ld h=%ld n=%llu",
                        styleMismatch ? 1U : 0U, rectangleMismatch ? 1U : 0U,
                        actual.right - actual.left, actual.bottom - actual.top,
                        static_cast<unsigned long long>(
                            guard.counters().repaired));
                    logText(text);
                }
                WindowOperation operation(window,
                                          WindowOperation::Target::borderless);
                style(WindowMode::borderless);
            }
        }
        periodicSummary();
    }

    void loadRuntime() {
        owner();
        if (runtime.value)
            return;
        std::array<wchar_t, MAX_PATH> path{};
        const UINT length =
            GetSystemDirectoryW(path.data(), static_cast<UINT>(path.size()));
        if (length == 0 || length + 11 >= path.size())
            throw DisplayError(E_FAIL, "GetSystemDirectoryW d3d9");
        const std::wstring file =
            std::wstring(path.data(), length) + L"\\d3d9.dll";
        runtime.value =
            LoadLibraryExW(file.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!runtime.value)
            throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                               "LoadLibraryExW system d3d9");
    }

    IDirect3D9* factory9on12Compat() {
        owner();
        if (compatibilityFactory9)
            return compatibilityFactory9.Get();
        compatibilityFactory9.Attach(CreateFactory9On12());
        return compatibilityFactory9.Get();
    }

    IDirect3D9Ex* factory9on12() {
        loadRuntime();
        if (factory9)
            return factory9.Get();
        const FARPROC address =
            GetProcAddress(runtime.value, "Direct3DCreate9On12Ex");
        if (!address)
            throw DisplayError(DXGI_ERROR_UNSUPPORTED,
                               "Direct3DCreate9On12Ex missing");
        PFN_Direct3DCreate9On12Ex create = nullptr;
        static_assert(sizeof(create) == sizeof(address));
        std::memcpy(&create, &address, sizeof(create));
        D3D9ON12_ARGS overrides{};
        overrides.Enable9On12 = TRUE;
        Check(create(D3D_SDK_VERSION, &overrides, 1, &factory9),
              "Direct3DCreate9On12Ex");
        return factory9.Get();
    }

    void initializeDevice(IDirect3DDevice9* candidate) {
        owner();
        if (!candidate || device9)
            throw std::invalid_argument(
                "attach exactly one nonnull D3D9 device");
        ComPtr<IDirect3DDevice9On12> checked;
        Check(candidate->QueryInterface(IID_PPV_ARGS(&checked)),
              "QueryInterface IDirect3DDevice9On12");
        Check(checked->GetD3D12Device(IID_PPV_ARGS(&device)),
              "GetD3D12Device (no classic D3D9 fallback)");
        device9 = candidate;
        ComPtr<IDXGIAdapter1> adapter;
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(factory->EnumAdapterByLuid(device->GetAdapterLuid(),
                                                 IID_PPV_ARGS(&adapter))) &&
            SUCCEEDED(adapter->GetDesc1(&desc))) {
            char line[160]{};
            std::snprintf(
                line, sizeof(line),
                "gpu-adapter pid=%lu vendor=%04x device=%04x luid=%08lx:%08lx",
                GetCurrentProcessId(), desc.VendorId, desc.DeviceId,
                static_cast<unsigned long>(desc.AdapterLuid.HighPart),
                desc.AdapterLuid.LowPart);
            logText(line);
            if (GetEnvironmentVariableW(L"TDUR_GPU_TRIAL", nullptr, 0))
                std::fprintf(stderr, "%s\n", line);
        }
        stage("attach", GetTickCount64());
        D3DCAPS9 caps{};
        Check(device9->GetDeviceCaps(&caps), "GetDeviceCaps");
        status.maximum_anisotropy = caps.MaxAnisotropy;
        D3D12_COMMAND_QUEUE_DESC queueDesc{};
        queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        Check(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)),
              "CreateCommandQueue");
        Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                             IID_PPV_ARGS(&allocator)),
              "CreateCommandAllocator");
        Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                        allocator.Get(), nullptr,
                                        IID_PPV_ARGS(&commands)),
              "CreateCommandList");
        Check(commands->Close(), "initial Close");
        Check(
            device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)),
            "CreateFence");
        fenceEvent.value = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!fenceEvent.value)
            throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                               "CreateEventW");
        D3D12_DESCRIPTOR_HEAP_DESC heap{};
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        // Three swap chain buffers at most, then the readback target.
        heap.NumDescriptors = ReadbackRtv + 1;
        Check(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&rtvs)),
              "CreateDescriptorHeap RTV");
        rtvIncrement = device->GetDescriptorHandleIncrementSize(heap.Type);
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        // The synchronous copy's view, then one per flux frame context.
        heap.NumDescriptors = 1 + FluxDepth;
        heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        Check(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&srvs)),
              "CreateDescriptorHeap SRV");
        makePipeline();
        if (status.present_flux_active) {
            // A failure here refuses the flux alone; the bridge
            // goes on with the synchronous copy.
            try {
                for (auto& frame : fluxFrames) {
                    Check(device->CreateCommandAllocator(
                              D3D12_COMMAND_LIST_TYPE_DIRECT,
                              IID_PPV_ARGS(&frame.allocator)),
                          "CreateCommandAllocator flux");
                    Check(device->CreateCommandList(
                              0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                              frame.allocator.Get(), nullptr,
                              IID_PPV_ARGS(&frame.commands)),
                          "CreateCommandList flux");
                    Check(frame.commands->Close(), "initial Close flux");
                }
            } catch (...) {
                const HRESULT failure = CurrentFailure();
                for (auto& frame : fluxFrames) {
                    frame.commands.Reset();
                    frame.allocator.Reset();
                }
                if (!refuseFlux(failure))
                    throw;
            }
        }
        status.d3d9on12_verified = true;
        refresh();
        enterRequestedExclusiveIfReady();
    }

    void makePipeline() {
        D3D12_DESCRIPTOR_RANGE range{};
        range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        range.NumDescriptors = 1;
        D3D12_ROOT_PARAMETER parameter{};
        parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        parameter.DescriptorTable = {1, &range};
        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW =
            D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        sampler.MaxLOD = D3D12_FLOAT32_MAX;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC signature{};
        signature.NumParameters = 1;
        signature.pParameters = &parameter;
        signature.NumStaticSamplers = 1;
        signature.pStaticSamplers = &sampler;
        ComPtr<ID3DBlob> encoded;
        ComPtr<ID3DBlob> diagnostics;
        Check(D3D12SerializeRootSignature(&signature,
                                          D3D_ROOT_SIGNATURE_VERSION_1,
                                          &encoded, &diagnostics),
              "D3D12SerializeRootSignature");
        Check(device->CreateRootSignature(0, encoded->GetBufferPointer(),
                                          encoded->GetBufferSize(),
                                          IID_PPV_ARGS(&root)),
              "CreateRootSignature");
        ComPtr<ID3DBlob> vertex;
        ComPtr<ID3DBlob> pixel;
        constexpr UINT flags =
            D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS;
        Check(D3DCompile(BlitShader, sizeof(BlitShader) - 1,
                         "tdur-display-blit", nullptr, nullptr, "vsMain",
                         "vs_5_0", flags, 0, &vertex, &diagnostics),
              "D3DCompile vertex");
        Check(D3DCompile(BlitShader, sizeof(BlitShader) - 1,
                         "tdur-display-blit", nullptr, nullptr, "psMain",
                         "ps_5_0", flags, 0, &pixel, &diagnostics),
              "D3DCompile pixel");
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = root.Get();
        pso.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
        pso.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
        pso.BlendState.RenderTarget[0].RenderTargetWriteMask =
            D3D12_COLOR_WRITE_ENABLE_ALL;
        pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pso.RasterizerState.DepthClipEnable = TRUE;
        pso.SampleMask = UINT_MAX;
        pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.NumRenderTargets = 1;
        pso.RTVFormats[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
        pso.SampleDesc.Count = 1;
        Check(
            device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipeline)),
            "CreateGraphicsPipelineState");
    }

    ComPtr<IDXGIOutput> currentOutput() {
        const LUID luid = device->GetAdapterLuid();
        ComPtr<IDXGIAdapter1> adapter;
        Check(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)),
              "EnumAdapterByLuid");
        for (UINT index = 0;; ++index) {
            ComPtr<IDXGIOutput> output;
            const HRESULT result = adapter->EnumOutputs(index, &output);
            if (result == DXGI_ERROR_NOT_FOUND)
                break;
            Check(result, "EnumOutputs");
            DXGI_OUTPUT_DESC desc{};
            Check(output->GetDesc(&desc), "GetDesc output");
            if (desc.Monitor == status.monitor.handle)
                return output;
        }
        throw DisplayError(DXGI_ERROR_NOT_FOUND,
                           "monitor is not an output of the rendering adapter");
    }

    void ensureSwapchain() {
        if (!queue)
            throw DisplayError(E_UNEXPECTED,
                               "attach D3D9On12 before presentation");
        RECT client{};
        GetClientRect(window, &client);
        const UINT width = static_cast<UINT>(std::max(1L, client.right));
        const UINT height = static_cast<UINT>(std::max(1L, client.bottom));
        if (!swapchain) {
            DXGI_SWAP_CHAIN_DESC1 desc{};
            desc.Width = width;
            desc.Height = height;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount = bufferCount;
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            desc.Flags = swapFlags;
            ComPtr<IDXGISwapChain1> created;
            Check(factory->CreateSwapChainForHwnd(queue.Get(), window, &desc,
                                                  nullptr, nullptr, &created),
                  "CreateSwapChainForHwnd D3D12");
            Check(created.As(&swapchain), "QueryInterface IDXGISwapChain3");
            Check(factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER),
                  "MakeWindowAssociation");
            if ((swapFlags &
                 DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) != 0) {
                // IDXGISwapChain3 derives from IDXGISwapChain2.
                Check(swapchain->SetMaximumFrameLatency(FluxMaximumLatency),
                      "SetMaximumFrameLatency flux");
                latencyObject.value =
                    swapchain->GetFrameLatencyWaitableObject();
                char text[128]{};
                std::snprintf(text, sizeof(text),
                              "present-flux-swapchain buffers=%u latency=%u "
                              "waitable=%u",
                              bufferCount, FluxMaximumLatency,
                              latencyObject.value ? 1U : 0U);
                logText(text);
            }
        } else if (width != swapWidth || height != swapHeight) {
            drainGpu("resize");
            for (auto& buffer : buffers)
                buffer.Reset();
            Check(swapchain->ResizeBuffers(bufferCount, width, height,
                                           DXGI_FORMAT_B8G8R8A8_UNORM,
                                           swapFlags),
                  "ResizeBuffers");
        }
        swapWidth = width;
        swapHeight = height;
        auto handle = rtvs->GetCPUDescriptorHandleForHeapStart();
        for (UINT index = 0; index < bufferCount; ++index) {
            if (!buffers[index])
                Check(
                    swapchain->GetBuffer(index, IID_PPV_ARGS(&buffers[index])),
                    "GetBuffer");
            device->CreateRenderTargetView(buffers[index].Get(), nullptr,
                                           handle);
            handle.ptr += rtvIncrement;
        }
    }

    void setMode(WindowMode mode) {
        // Covers the attempt and the rollback, SetFullscreenState included.
        WindowOperation operation(window, TargetOf(mode));
        owner();
        checkUsable();
        if (mode != WindowMode::windowed && mode != WindowMode::borderless &&
            mode != WindowMode::exclusive)
            throw std::invalid_argument("unknown window mode");
        if (mode == WindowMode::exclusive && !queue)
            throw DisplayError(E_UNEXPECTED,
                               "exclusive mode needs an attached device");
        if (mode == WindowMode::exclusive &&
            (!IsWindowVisible(window) || GetForegroundWindow() != window))
            throw DisplayError(DXGI_ERROR_NOT_CURRENTLY_AVAILABLE,
                               "exclusive requires a visible foreground HWND");
        const auto oldMode = preferences.mode;
        const LONG_PTR oldStyle = GetWindowLongPtrW(window, GWL_STYLE);
        const LONG_PTR oldExStyle = GetWindowLongPtrW(window, GWL_EXSTYLE);
        RECT oldRectangle{};
        GetWindowRect(window, &oldRectangle);
        BOOL wasExclusive = FALSE;
        ComPtr<IDXGIOutput> oldOutput;
        drainGpu("mode");
        if (swapchain)
            Check(swapchain->GetFullscreenState(&wasExclusive, &oldOutput),
                  "save fullscreen state");
        try {
            if (mode != WindowMode::exclusive && swapchain) {
                Check(swapchain->SetFullscreenState(FALSE, nullptr),
                      "SetFullscreenState windowed");
            }
            style(mode);
            if (mode == WindowMode::exclusive) {
                ensureSwapchain();
                const auto output = currentOutput();
                Check(swapchain->SetFullscreenState(TRUE, output.Get()),
                      "SetFullscreenState exclusive (no window-style "
                      "substitute)");
                BOOL active = FALSE;
                Check(swapchain->GetFullscreenState(&active, nullptr),
                      "verify exclusive state");
                if (!active)
                    throw DisplayError(DXGI_ERROR_NOT_CURRENTLY_AVAILABLE,
                                       "exclusive state is not active");
                // A flip swapchain must resize buffers after entering
                // exclusive.
                drainGpu("exclusive-resize");
                for (auto& buffer : buffers)
                    buffer.Reset();
                Check(swapchain->ResizeBuffers(
                          bufferCount, swapWidth, swapHeight,
                                               DXGI_FORMAT_B8G8R8A8_UNORM,
                                               swapFlags),
                      "ResizeBuffers exclusive");
            }
            preferences.mode = mode;
            nextDeadline = 0;
            refresh();
        } catch (...) {
            // A refused exclusive transition must not leave a borderless
            // window labeled windowed. Restore the previous public API state.
            operation.target = TargetOf(oldMode);
            if (swapchain && !lost(CurrentFailure(), "mode") &&
                drainQueue(transitionDrainMs, "rollback"))
                swapchain->SetFullscreenState(wasExclusive, oldOutput.Get());
            SetWindowLongPtrW(window, GWL_STYLE, oldStyle);
            SetWindowLongPtrW(window, GWL_EXSTYLE, oldExStyle);
            SetWindowPos(window, nullptr, oldRectangle.left, oldRectangle.top,
                         oldRectangle.right - oldRectangle.left,
                         oldRectangle.bottom - oldRectangle.top,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
            preferences.mode = oldMode;
            nextDeadline = 0;
            throw;
        }
    }

    void enterRequestedExclusiveIfReady() {
        // The retail HWND is often still hidden during CreateDevice. Keep
        // its requested mode pending without fabricating visibility/focus or
        // claiming exclusive ownership. Transition only when it is eligible.
        if (status.exclusive_transition_pending && queue &&
            status.window_has_foreground && IsWindowVisible(window))
            setMode(WindowMode::exclusive);
    }

    // Every blit waits for its own fence before returning: outside a retained
    // submission, nothing of ours uses the target any more.
    void releaseResolveTarget() noexcept {
        if (pendingBlit)
            return;
        resolveTarget.Reset();
        resolveWidth = resolveHeight = 0;
        resolveFormat = D3DFMT_UNKNOWN;
        resolveDeviceRefs = 0;
    }

    void ensureResolveTarget(const D3DSURFACE_DESC& desc) {
        if (resolveTarget && resolveWidth == desc.Width &&
            resolveHeight == desc.Height && resolveFormat == desc.Format)
            return;
        releaseResolveTarget();
        device9->AddRef();
        const ULONG before = device9->Release();
        Check(device9->CreateRenderTarget(desc.Width, desc.Height, desc.Format,
                                          D3DMULTISAMPLE_NONE, 0, FALSE,
                                          &resolveTarget, nullptr),
              "CreateRenderTarget MSAA resolve");
        device9->AddRef();
        const ULONG after = device9->Release();
        resolveDeviceRefs = after > before ? after - before : 0;
        resolveWidth = desc.Width;
        resolveHeight = desc.Height;
        resolveFormat = desc.Format;
    }

    ComPtr<IDirect3DSurface9> sourceSurface(IDirect3DSurface9* surface) {
        if (!surface || !device9)
            throw std::invalid_argument(
                "a surface and attached device are required");
        ComPtr<IDirect3DDevice9> sourceDevice;
        Check(surface->GetDevice(&sourceDevice), "GetDevice surface");
        ComPtr<IUnknown> expectedIdentity;
        ComPtr<IUnknown> actualIdentity;
        Check(device9->QueryInterface(IID_PPV_ARGS(&expectedIdentity)),
              "device identity");
        Check(sourceDevice.As(&actualIdentity), "surface device identity");
        if (expectedIdentity.Get() != actualIdentity.Get())
            throw std::invalid_argument(
                "surface belongs to a different D3D9 device");
        D3DSURFACE_DESC desc{};
        Check(surface->GetDesc(&desc), "GetDesc D3D9 surface");
        if (desc.Format != D3DFMT_A8R8G8B8 && desc.Format != D3DFMT_X8R8G8B8)
            throw DisplayError(DXGI_ERROR_UNSUPPORTED,
                               "only 32-bit RGB source surfaces supported");
        ComPtr<IDirect3DSurface9> source = surface;
        if (desc.MultiSampleType != D3DMULTISAMPLE_NONE) {
            ensureResolveTarget(desc);
            Check(device9->StretchRect(surface, nullptr, resolveTarget.Get(),
                                       nullptr, D3DTEXF_NONE),
                  "StretchRect MSAA resolve");
            source = resolveTarget;
        }
        return source;
    }

    // True when the CPU had to wait (the fence was not complete yet).
    bool waitFence(uint64_t value) {
        const auto completed = fence->GetCompletedValue();
        if (completed == std::numeric_limits<uint64_t>::max())
            throw DisplayError(DXGI_ERROR_DEVICE_REMOVED,
                               "fence reports device removal");
        if (completed >= value)
            return false;
        Check(fence->SetEventOnCompletion(value, fenceEvent.value),
              "SetEventOnCompletion");
        if (WaitForSingleObject(fenceEvent.value, 10000) != WAIT_OBJECT_0)
            throw DisplayError(DXGI_ERROR_DEVICE_HUNG, "D3D12 fence timeout");
        const auto after = fence->GetCompletedValue();
        if (after == std::numeric_limits<uint64_t>::max())
            throw DisplayError(DXGI_ERROR_DEVICE_REMOVED,
                               "device removed while awaiting the fence");
        if (after < value)
            throw DisplayError(E_UNEXPECTED, "fence event without completion");
        return true;
    }

    // A checkout is always returned in COMMON. Commands are synchronous here:
    // no descriptor, allocator or D3D9 resource is reused before its own fence.
    void blit(IDirect3DSurface9* input, ID3D12Resource* output,
              D3D12_CPU_DESCRIPTOR_HANDLE rtv, UINT width, UINT height,
              D3D12_RESOURCE_STATES finalState,
              ID3D12Resource* readback = nullptr,
              const D3D12_PLACED_SUBRESOURCE_FOOTPRINT* footprint = nullptr,
              D3D12_RESOURCE_STATES initialState =
                  D3D12_RESOURCE_STATE_RENDER_TARGET) {
        // The presentation's probe, set only around its own blit;
        // thread cycles from here to the end of the checkout.
        PresentProbe* const probe = presentProbe;
        std::uint64_t cyclesStart = 0;
        const bool cyclesStarted = probe && Cycles(cyclesStart);
        checkUsable();
        if (pendingBlit)
            throw DisplayError(E_UNEXPECTED,
                               "a GPU submission is still retained");
        const auto source = sourceSurface(input);
        ComPtr<IDirect3DDevice9On12> interop;
        Check(device9->QueryInterface(IID_PPV_ARGS(&interop)),
              "QueryInterface interop for this operation");
        Check(allocator->Reset(), "Reset allocator");
        Check(commands->Reset(allocator.Get(), pipeline.Get()),
              "Reset commands");
        // Allocate ownership before checkout/submission, not while unwinding
        // a failed Signal. Every resource referenced by the GPU survives until
        // its own completion is proved, including local readback destinations.
        auto lifetime = std::make_unique<BlitLifetime>();
        lifetime->source = source;
        lifetime->interop = interop;
        lifetime->output = output;
        lifetime->readback = readback;
        ComPtr<ID3D12Resource> resource;
        MarkSite(probe, present_site::unwrap);
        Check(interop->UnwrapUnderlyingResource(source.Get(), queue.Get(),
                                                IID_PPV_ARGS(&resource)),
              "UnwrapUnderlyingResource");
        MarkSite(probe, present_site::record);
        lifetime->unwrapped = resource;
        bool timed = false;
        if (probe) {
            probe->unwrap_end = Now();
            std::uint64_t cyclesEnd = 0;
            if (cyclesStarted && Cycles(cyclesEnd) &&
                cyclesEnd >= cyclesStart) {
                probe->unwrap_cycles = cyclesEnd - cyclesStart;
                probe->unwrap_cycles_valid = true;
            }
            timed = ensureTimestamps(*probe);
        }
        bool submitted = false;
        bool returned = false;
        try {
            // First command of the list, when the GPU starts it.
            if (timed)
                commands->EndQuery(timestampHeap.Get(),
                                   D3D12_QUERY_TYPE_TIMESTAMP, 0);
            const auto sourceDesc = resource->GetDesc();
            if (sourceDesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
                sourceDesc.SampleDesc.Count != 1 || sourceDesc.MipLevels != 1 ||
                sourceDesc.DepthOrArraySize != 1)
                throw DisplayError(
                    DXGI_ERROR_UNSUPPORTED,
                    "unwrapped source is not a resolved 2D texture");
            // A standalone D3D9 render target may deny shader resources. Copy
            // it to our own sampleable texture instead of inventing an SRV on
            // a resource whose creation flags forbid that use.
            auto sampleDesc = sourceDesc;
            sampleDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
            sampleDesc.Alignment = 0;
            // One copy per source description, reused while it is unchanged:
            // every blit waits for its own fence before returning, so the
            // previous use is complete and the copy sits in the pixel shader
            // state it was left in. Any failure below drops it.
            // Field by field: the structure has padding after Dimension.
            const auto& cached = sampledCacheDesc;
            const bool reuse =
                sampledCache && cached.Dimension == sampleDesc.Dimension &&
                cached.Width == sampleDesc.Width &&
                cached.Height == sampleDesc.Height &&
                cached.DepthOrArraySize == sampleDesc.DepthOrArraySize &&
                cached.MipLevels == sampleDesc.MipLevels &&
                cached.Format == sampleDesc.Format &&
                cached.SampleDesc.Count == sampleDesc.SampleDesc.Count &&
                cached.SampleDesc.Quality == sampleDesc.SampleDesc.Quality &&
                cached.Layout == sampleDesc.Layout &&
                cached.Flags == sampleDesc.Flags;
            if (!reuse) {
                sampledCache.Reset();
                D3D12_HEAP_PROPERTIES sampleHeap{};
                sampleHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
                Check(device->CreateCommittedResource(
                          &sampleHeap, D3D12_HEAP_FLAG_NONE, &sampleDesc,
                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                          IID_PPV_ARGS(&sampledCache)),
                      "Create sampleable interop copy");
                sampledCacheDesc = sampleDesc;
            }
            ComPtr<ID3D12Resource> sampled = sampledCache;
            lifetime->sampled = sampled;
            D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = SampleFormat(sourceDesc.Format);
            srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            srv.Shader4ComponentMapping =
                D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srv.Texture2D.MipLevels = 1;
            device->CreateShaderResourceView(
                sampled.Get(), &srv,
                srvs->GetCPUDescriptorHandleForHeapStart());
            if (initialState != D3D12_RESOURCE_STATE_RENDER_TARGET) {
                auto targetBarrier = Transition(
                    output, initialState, D3D12_RESOURCE_STATE_RENDER_TARGET);
                commands->ResourceBarrier(1, &targetBarrier);
            }
            if (reuse) {
                auto copyBarrier = Transition(
                    sampled.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_COPY_DEST);
                commands->ResourceBarrier(1, &copyBarrier);
            }
            auto barrier =
                Transition(resource.Get(), D3D12_RESOURCE_STATE_COMMON,
                           D3D12_RESOURCE_STATE_COPY_SOURCE);
            commands->ResourceBarrier(1, &barrier);
            commands->CopyResource(sampled.Get(), resource.Get());
            barrier =
                Transition(resource.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                           D3D12_RESOURCE_STATE_COMMON);
            commands->ResourceBarrier(1, &barrier);
            barrier = Transition(sampled.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            commands->ResourceBarrier(1, &barrier);
            commands->SetGraphicsRootSignature(root.Get());
            ID3D12DescriptorHeap* heaps[]{srvs.Get()};
            commands->SetDescriptorHeaps(1, heaps);
            commands->SetGraphicsRootDescriptorTable(
                0, srvs->GetGPUDescriptorHandleForHeapStart());
            const D3D12_VIEWPORT viewport{
                0, 0, static_cast<float>(width), static_cast<float>(height),
                0, 1};
            const D3D12_RECT scissor{0, 0, static_cast<LONG>(width),
                                     static_cast<LONG>(height)};
            commands->RSSetViewports(1, &viewport);
            commands->RSSetScissorRects(1, &scissor);
            commands->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            commands->IASetPrimitiveTopology(
                D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            commands->DrawInstanced(3, 1, 0, 0);
            barrier = Transition(output, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                 finalState);
            commands->ResourceBarrier(1, &barrier);
            if (readback && footprint) {
                D3D12_TEXTURE_COPY_LOCATION destination{};
                destination.pResource = readback;
                destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                destination.PlacedFootprint = *footprint;
                D3D12_TEXTURE_COPY_LOCATION origin{};
                origin.pResource = output;
                origin.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                commands->CopyTextureRegion(&destination, 0, 0, 0, &origin,
                                            nullptr);
            }
            // Last commands, the end of the copy and the resolve.
            if (timed) {
                commands->EndQuery(timestampHeap.Get(),
                                   D3D12_QUERY_TYPE_TIMESTAMP, 1);
                commands->ResolveQueryData(timestampHeap.Get(),
                                           D3D12_QUERY_TYPE_TIMESTAMP, 0, 2,
                                           timestampReadback.Get(), 0);
            }
            Check(commands->Close(), "Close blit commands");
            ID3D12CommandList* lists[]{commands.Get()};
            pendingBlit = std::move(lifetime);
            submitted = true;
            MarkSite(probe, present_site::exec);
            if (probe)
                probe->execute_start = Now();
            queue->ExecuteCommandLists(1, lists);
            const UINT64 value = ++fenceValue;
            Check(queue->Signal(fence.Get(), value), "Signal interop fence");
            ID3D12Fence* fences[]{fence.Get()};
            UINT64 values[]{value};
            MarkSite(probe, present_site::ret);
            Check(interop->ReturnUnderlyingResource(source.Get(), 1, values,
                                                    fences),
                  "ReturnUnderlyingResource");
            returned = true;
            pendingBlit->returned = true;
            if (probe)
                probe->submit_end = Now();
            MarkSite(probe, present_site::fence);
            const bool blocked = waitFence(value);
            pendingBlit.reset();
            if (probe) {
                probe->fence_end = Now();
                probe->fence_blocked = blocked;
                if (timed)
                    readTimestamps(*probe);
            }
        } catch (...) {
            // Its state is no longer known: the next blit creates a new copy.
            // A retained submission keeps its own reference in pendingBlit.
            sampledCache.Reset();
            HRESULT failure = E_FAIL;
            try {
                throw;
            } catch (const DisplayError& error) {
                failure = error.result();
            } catch (const std::bad_alloc&) {
                failure = E_OUTOFMEMORY;
            } catch (...) {
            }
            if (!returned && !submitted) {
                // Nothing was submitted; close the recording and return the
                // checkout without inventing a signaled GPU dependency.
                commands->Close();
                const auto released = interop->ReturnUnderlyingResource(
                    source.Get(), 0, nullptr, nullptr);
                if (FAILED(released)) {
                    pendingBlit = std::move(lifetime);
                    failure = released;
                }
            }
            lost(failure, "blit");
            if (submitted || pendingBlit) {
                status.backend_failure = failure;
                status.retained_gpu_submission = true;
            }
            throw;
        }
    }

    // --- Flux presentation ------------------------------------------

    // The checks of sourceSurface without its resolve: a null or foreign
    // surface, or an unsupported format, is the caller's error, never a
    // reason to refuse the policy.
    D3DSURFACE_DESC checkSource(IDirect3DSurface9* surface) {
        if (!surface || !device9)
            throw std::invalid_argument(
                "a surface and attached device are required");
        ComPtr<IDirect3DDevice9> sourceDevice;
        Check(surface->GetDevice(&sourceDevice), "GetDevice surface");
        ComPtr<IUnknown> expectedIdentity;
        ComPtr<IUnknown> actualIdentity;
        Check(device9->QueryInterface(IID_PPV_ARGS(&expectedIdentity)),
              "device identity");
        Check(sourceDevice.As(&actualIdentity), "surface device identity");
        if (expectedIdentity.Get() != actualIdentity.Get())
            throw std::invalid_argument(
                "surface belongs to a different D3D9 device");
        D3DSURFACE_DESC desc{};
        Check(surface->GetDesc(&desc), "GetDesc D3D9 surface");
        if (desc.Format != D3DFMT_A8R8G8B8 && desc.Format != D3DFMT_X8R8G8B8)
            throw DisplayError(DXGI_ERROR_UNSUPPORTED,
                               "only 32-bit RGB source surfaces supported");
        return desc;
    }

    // Bounds measured against the 3.4 s driver stalls of December 2026: a slow
    // queue must not turn a mode change into a lost display. A stuck one still
    // ends here, and the resources are then kept until the process exits.
    static constexpr DWORD transitionDrainMs = 10000;
    static constexpr DWORD teardownDrainMs = 5000;

    struct QueueProbe {
        Impl& backend;
        HRESULT reason() const noexcept {
            return backend.device->GetDeviceRemovedReason();
        }
        HRESULT signal(UINT64 value) const noexcept {
            return backend.queue->Signal(backend.fence.Get(), value);
        }
        UINT64 completed() const noexcept {
            return backend.fence->GetCompletedValue();
        }
        HRESULT wait(UINT64 value, DWORD timeout) const noexcept {
            // Previous submissions may still own the usual event after a
            // timeout. This marker has its own auto-reset event.
            Handle event{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
            if (!event.value)
                return HRESULT_FROM_WIN32(GetLastError());
            const auto result =
                backend.fence->SetEventOnCompletion(value, event.value);
            if (FAILED(result))
                return result;
            const auto waited = WaitForSingleObject(event.value, timeout);
            if (waited == WAIT_OBJECT_0)
                return S_OK;
            return waited == WAIT_TIMEOUT ? HRESULT_FROM_WIN32(ERROR_TIMEOUT)
                                          : HRESULT_FROM_WIN32(GetLastError());
        }
    };

    bool drainQueue(DWORD timeout, const char* operation) noexcept {
        if (stopped)
            return false;
        if (!queue || !fence)
            return true; // Initialization stopped before any submission.
        QueueProbe probe{*this};
        const auto start = GetTickCount64();
        stage("drain-begin", start);
        const auto result = detail::drain(probe, fenceValue, timeout);
        if (FAILED(result)) {
            lost(result, operation);
            stopped = true;
            status.backend_failure = result;
            status.retained_gpu_submission = true;
        }
        stage(operation, start, result);
        if (FAILED(result))
            return false;
        for (auto& frame : fluxFrames) {
            frame.unwrapped.Reset();
            frame.sampled.Reset();
            frame.output.Reset();
            frame.fence_value = 0;
            frame.timed = false;
        }
        return true;
    }

    void drainGpu(const char* operation) {
        if (!drainQueue(transitionDrainMs, operation))
            throw DisplayError(status.backend_failure, "GPU queue not drained");
    }

    bool finishFlux(DWORD timeoutMs, const char* operation) noexcept {
        if (!drainQueue(timeoutMs, operation))
            return false;
        const auto value = fenceValue;
        if (fluxCheckedOut) {
            ComPtr<IDirect3DDevice9On12> interop;
            const HRESULT query =
                device9 ? device9->QueryInterface(IID_PPV_ARGS(&interop))
                        : E_POINTER;
            if (FAILED(query)) {
                lost(query, "return-query");
                stopped = true;
                status.backend_failure = query;
                status.retained_gpu_submission = true;
                stage("return-query", GetTickCount64(), query);
                return false;
            }
            ID3D12Fence* fences[]{fence.Get()};
            UINT64 values[]{value};
            const HRESULT returned = interop->ReturnUnderlyingResource(
                fluxCheckedOut.Get(), value ? 1U : 0U, value ? values : nullptr,
                value ? fences : nullptr);
            if (FAILED(returned)) {
                lost(returned, "return");
                stopped = true;
                status.backend_failure = returned;
                status.retained_gpu_submission = true;
                stage("return", GetTickCount64(), returned);
                return false;
            }
            fluxCheckedOut.Reset();
            fluxCheckedOutValue = 0;
        }
        for (auto& slot : fluxSlots)
            slot.Reset();
        fluxDeviceRefs = 0;
        fluxSlotWidth = fluxSlotHeight = 0;
        fluxSlotFormat = D3DFMT_UNKNOWN;
        fluxSampled.Reset();
        fluxSequence = 0;
        fluxDeadline = 0;
        return true;
    }

    // The policy is refused for the session after a failure in its path,
    // once its state is back to nothing (finishFlux); otherwise the failure
    // is persistent and the backend keeps everything (teardown included).
    bool refuseFlux(HRESULT failure) noexcept {
        status.present_flux_active = false;
        status.flux_refusal = FAILED(failure) ? failure : E_FAIL;
        // Before the swap chain exists, the session becomes exactly the
        // synchronous one: two buffers, latency bounded by DXGI. Afterwards
        // the chain keeps its three buffers and its latency object, which
        // the synchronous copy then waits on (waitLatency).
        if (!swapchain) {
            bufferCount = 2;
            swapFlags &= ~static_cast<UINT>(
                DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
        }
        char text[96]{};
        std::snprintf(text, sizeof(text), "present-flux-refused hr=0x%08lx",
                      static_cast<unsigned long>(status.flux_refusal));
        logText(text);
        if (!lost(failure, "flux") && finishFlux(1000, "fallback"))
            return true;
        status.backend_failure = status.flux_refusal;
        status.retained_gpu_submission = true;
        return false;
    }

    // Three render targets of the back buffer's size and format, created by
    // the game's device; their device references are measured.
    void ensureFluxSlots(const D3DSURFACE_DESC& desc) {
        if (fluxSlots[0] && fluxSlotWidth == desc.Width &&
            fluxSlotHeight == desc.Height && fluxSlotFormat == desc.Format)
            return;
        if (fluxSlots[0] && !finishFlux(transitionDrainMs, "new-slots"))
            throw DisplayError(status.backend_failure,
                               "flux frames did not complete");
        device9->AddRef();
        const ULONG before = device9->Release();
        for (auto& slot : fluxSlots)
            Check(device9->CreateRenderTarget(desc.Width, desc.Height,
                                              desc.Format, D3DMULTISAMPLE_NONE,
                                              0, FALSE, &slot, nullptr),
                  "CreateRenderTarget flux slot");
        device9->AddRef();
        const ULONG after = device9->Release();
        fluxDeviceRefs = after > before ? after - before : 0;
        fluxSlotWidth = desc.Width;
        fluxSlotHeight = desc.Height;
        fluxSlotFormat = desc.Format;
    }

    bool ensureFluxTimestamps(PresentProbe& probe) noexcept {
        if (fluxTimestampHeap && fluxTimestampReadback)
            return true;
        if (FAILED(fluxTimestampStatus) || !device) {
            probe.gpu_status = FAILED(fluxTimestampStatus) ? fluxTimestampStatus
                                                           : E_UNEXPECTED;
            return false;
        }
        D3D12_QUERY_HEAP_DESC heapDesc{};
        heapDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        heapDesc.Count = 2 * FluxDepth;
        HRESULT result = device->CreateQueryHeap(
            &heapDesc, IID_PPV_ARGS(&fluxTimestampHeap));
        if (SUCCEEDED(result)) {
            D3D12_HEAP_PROPERTIES heap{};
            heap.Type = D3D12_HEAP_TYPE_READBACK;
            D3D12_RESOURCE_DESC buffer{};
            buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            buffer.Width = 2 * FluxDepth * sizeof(UINT64);
            buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1;
            buffer.SampleDesc.Count = 1;
            buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            result = device->CreateCommittedResource(
                &heap, D3D12_HEAP_FLAG_NONE, &buffer,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                IID_PPV_ARGS(&fluxTimestampReadback));
        }
        if (FAILED(result)) {
            fluxTimestampStatus = result;
            fluxTimestampHeap.Reset();
            fluxTimestampReadback.Reset();
            probe.gpu_status = result;
            return false;
        }
        return true;
    }

    // The two timestamps of frame context `index`, after its fence.
    void readFluxTimestamps(UINT index, const FluxFrame& frame,
                            PresentProbe& probe) noexcept {
        void* mapped = nullptr;
        const D3D12_RANGE range{2 * index * sizeof(UINT64),
                                2 * (index + 1) * sizeof(UINT64)};
        const HRESULT result = fluxTimestampReadback->Map(0, &range, &mapped);
        if (FAILED(result) || !mapped) {
            probe.gpu_status = FAILED(result) ? result : E_POINTER;
            return;
        }
        std::array<UINT64, 2> stamps{};
        std::memcpy(stamps.data(),
                    static_cast<const std::byte*>(mapped) + range.Begin,
                    sizeof(stamps));
        const D3D12_RANGE written{0, 0};
        fluxTimestampReadback->Unmap(0, &written);
        probe.gpu_begin = stamps[0];
        probe.gpu_end = stamps[1];
        probe.gpu_valid = stamps[0] != 0 && stamps[1] >= stamps[0];
        probe.execute_start = frame.execute_qpc;
        probe.gpu_deferred = probe.gpu_valid;
    }

    HRESULT presentDxgi(PresentProbe* probe) {
        status.last_present = SelectPresentationPolicy(
            status.exclusive_active, status.tearing_supported,
            preferences.allow_tearing, preferences.vsync);
        const auto policy = status.last_present;
        MarkSite(probe, present_site::dxgi);
        std::uint64_t cyclesStart = 0;
        const bool cyclesStarted = probe && Cycles(cyclesStart);
        const HRESULT result =
            swapchain->Present(policy.sync_interval, policy.present_flags);
        if (probe) {
            probe->dxgi_end = Now();
            probe->sync_interval = policy.sync_interval;
            probe->present_flags = policy.present_flags;
            std::uint64_t cyclesEnd = 0;
            if (cyclesStarted && Cycles(cyclesEnd) &&
                cyclesEnd >= cyclesStart) {
                probe->dxgi_cycles = cyclesEnd - cyclesStart;
                probe->dxgi_cycles_valid = true;
            }
        }
        MarkSite(probe, present_site::hook);
        if (FAILED(result)) {
            if (!lost(result, "present"))
                stage("present", GetTickCount64(), result);
        } else if (!firstPresent) {
            firstPresent = true;
            stage("first-present", GetTickCount64(), result);
        }
        return result;
    }

    // One flux call (see the members above). S_FALSE: nothing to show yet
    // (first call after a start, a reset or new slots), DXGI not called.
    HRESULT presentFlux(IDirect3DSurface9* surface, const D3DSURFACE_DESC& desc,
                        PresentProbe* probe) {
        if (probe) {
            probe->flux = true;
            probe->latency_object = latencyObject.value;
        }
        const bool showing =
            fluxSequence != 0 && fluxSlots[0] && fluxSlotWidth == desc.Width &&
            fluxSlotHeight == desc.Height && fluxSlotFormat == desc.Format;
        // Once per presented frame, before its back buffer is drawn.
        if (showing && !waitLatency(probe))
            throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                               "frame latency wait");
        const UINT context = static_cast<UINT>(fluxSequence % FluxDepth);
        auto& frame = fluxFrames[context];
        if (frame.fence_value != 0) {
            MarkSite(probe, present_site::ring);
            const bool blocked = waitFence(frame.fence_value);
            if (probe) {
                probe->ring_blocked = blocked;
                if (frame.timed && fluxTimestampReadback)
                    readFluxTimestamps(context, frame, *probe);
            }
            frame.unwrapped.Reset();
            frame.sampled.Reset();
            frame.output.Reset();
            frame.fence_value = 0;
            frame.timed = false;
        }
        if (probe)
            probe->prepare_end = Now();
        ComPtr<IDirect3DDevice9On12> interop;
        Check(device9->QueryInterface(IID_PPV_ARGS(&interop)),
              "QueryInterface interop flux");
        // The slot checked out by the previous call: its copy was signaled
        // then, the D3D9On12 queue waits for that value on the GPU.
        if (fluxCheckedOut) {
            MarkSite(probe, present_site::ret);
            ID3D12Fence* fences[]{fence.Get()};
            UINT64 values[]{fluxCheckedOutValue};
            Check(interop->ReturnUnderlyingResource(fluxCheckedOut.Get(), 1,
                                                    values, fences),
                  "ReturnUnderlyingResource flux");
            fluxCheckedOut.Reset();
            fluxCheckedOutValue = 0;
        }
        MarkSite(probe, present_site::stretch);
        ensureFluxSlots(desc);
        const UINT current = static_cast<UINT>(fluxSequence % FluxDepth);
        // D3D9 orders this copy before anything the game draws next into
        // its back buffer: no CPU wait is needed for that.
        Check(device9->StretchRect(surface, nullptr, fluxSlots[current].Get(),
                                   nullptr, D3DTEXF_NONE),
              "StretchRect flux slot");
        if (fluxSequence == 0) {
            fluxSequence = 1;
            ++status.flux_skipped;
            fluxDeadline = 0;
            if (probe) {
                probe->flux_skipped = true;
                probe->unwrap_end = probe->submit_end = probe->fence_end =
                    probe->dxgi_end = Now();
            }
            MarkSite(probe, present_site::hook);
            return S_FALSE;
        }
        const UINT previous = static_cast<UINT>((fluxSequence - 1) % FluxDepth);
        MarkSite(probe, present_site::unwrap);
        std::uint64_t cyclesStart = 0;
        const bool cyclesStarted = probe && Cycles(cyclesStart);
        ComPtr<ID3D12Resource> resource;
        Check(interop->UnwrapUnderlyingResource(fluxSlots[previous].Get(),
                                                queue.Get(),
                                                IID_PPV_ARGS(&resource)),
              "UnwrapUnderlyingResource flux");
        fluxCheckedOut = fluxSlots[previous];
        fluxCheckedOutValue = 0;
        if (probe) {
            probe->unwrap_end = Now();
            std::uint64_t cyclesEnd = 0;
            if (cyclesStarted && Cycles(cyclesEnd) &&
                cyclesEnd >= cyclesStart) {
                probe->unwrap_cycles = cyclesEnd - cyclesStart;
                probe->unwrap_cycles_valid = true;
            }
        }
        MarkSite(probe, present_site::record);
        const bool timed = probe && ensureFluxTimestamps(*probe);
        const auto sourceDesc = resource->GetDesc();
        if (sourceDesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
            sourceDesc.SampleDesc.Count != 1 || sourceDesc.MipLevels != 1 ||
            sourceDesc.DepthOrArraySize != 1)
            throw DisplayError(DXGI_ERROR_UNSUPPORTED,
                               "flux slot is not a resolved 2D texture");
        auto sampleDesc = sourceDesc;
        sampleDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
        sampleDesc.Alignment = 0;
        const auto& cached = fluxSampledDesc;
        const bool reuse =
            fluxSampled && cached.Dimension == sampleDesc.Dimension &&
            cached.Width == sampleDesc.Width &&
            cached.Height == sampleDesc.Height &&
            cached.DepthOrArraySize == sampleDesc.DepthOrArraySize &&
            cached.MipLevels == sampleDesc.MipLevels &&
            cached.Format == sampleDesc.Format &&
            cached.SampleDesc.Count == sampleDesc.SampleDesc.Count &&
            cached.SampleDesc.Quality == sampleDesc.SampleDesc.Quality &&
            cached.Layout == sampleDesc.Layout &&
            cached.Flags == sampleDesc.Flags;
        if (!reuse) {
            // A frame in flight keeps its own reference to the old copy.
            fluxSampled.Reset();
            D3D12_HEAP_PROPERTIES sampleHeap{};
            sampleHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
            Check(device->CreateCommittedResource(
                      &sampleHeap, D3D12_HEAP_FLAG_NONE, &sampleDesc,
                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                      IID_PPV_ARGS(&fluxSampled)),
                  "Create sampleable flux copy");
            fluxSampledDesc = sampleDesc;
        }
        const UINT index = swapchain->GetCurrentBackBufferIndex();
        if (index >= bufferCount || !buffers[index])
            throw DisplayError(E_UNEXPECTED, "flux back buffer index");
        auto rtv = rtvs->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += static_cast<SIZE_T>(index) * rtvIncrement;
        auto* list = frame.commands.Get();
        Check(frame.allocator->Reset(), "Reset flux allocator");
        Check(list->Reset(frame.allocator.Get(), pipeline.Get()),
              "Reset flux commands");
        if (timed)
            list->EndQuery(fluxTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
                           2 * context);
        // The view of this frame context: its previous use is complete.
        auto srvCpu = srvs->GetCPUDescriptorHandleForHeapStart();
        auto srvGpu = srvs->GetGPUDescriptorHandleForHeapStart();
        const UINT srvIncrement = device->GetDescriptorHandleIncrementSize(
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        srvCpu.ptr += static_cast<SIZE_T>(1 + context) * srvIncrement;
        srvGpu.ptr += static_cast<UINT64>(1 + context) * srvIncrement;
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = SampleFormat(sourceDesc.Format);
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(fluxSampled.Get(), &srv, srvCpu);
        auto* output = buffers[index].Get();
        auto barrier = Transition(output, D3D12_RESOURCE_STATE_PRESENT,
                                  D3D12_RESOURCE_STATE_RENDER_TARGET);
        list->ResourceBarrier(1, &barrier);
        if (reuse) {
            barrier = Transition(fluxSampled.Get(),
                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                 D3D12_RESOURCE_STATE_COPY_DEST);
            list->ResourceBarrier(1, &barrier);
        }
        barrier = Transition(resource.Get(), D3D12_RESOURCE_STATE_COMMON,
                             D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->ResourceBarrier(1, &barrier);
        list->CopyResource(fluxSampled.Get(), resource.Get());
        barrier = Transition(resource.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                             D3D12_RESOURCE_STATE_COMMON);
        list->ResourceBarrier(1, &barrier);
        barrier = Transition(fluxSampled.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                             D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        list->ResourceBarrier(1, &barrier);
        list->SetGraphicsRootSignature(root.Get());
        ID3D12DescriptorHeap* heaps[]{srvs.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootDescriptorTable(0, srvGpu);
        const D3D12_VIEWPORT viewport{
            0, 0, static_cast<float>(swapWidth), static_cast<float>(swapHeight),
            0, 1};
        const D3D12_RECT scissor{0, 0, static_cast<LONG>(swapWidth),
                                 static_cast<LONG>(swapHeight)};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->DrawInstanced(3, 1, 0, 0);
        barrier = Transition(output, D3D12_RESOURCE_STATE_RENDER_TARGET,
                             D3D12_RESOURCE_STATE_PRESENT);
        list->ResourceBarrier(1, &barrier);
        if (timed) {
            list->EndQuery(fluxTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
                           2 * context + 1);
            list->ResolveQueryData(fluxTimestampHeap.Get(),
                                   D3D12_QUERY_TYPE_TIMESTAMP, 2 * context, 2,
                                   fluxTimestampReadback.Get(),
                                   2 * context * sizeof(UINT64));
        }
        Check(list->Close(), "Close flux commands");
        MarkSite(probe, present_site::exec);
        ID3D12CommandList* lists[]{list};
        // Owned before submission: the references live until the fence.
        frame.unwrapped = resource;
        frame.sampled = fluxSampled;
        frame.output = buffers[index];
        frame.timed = timed;
        frame.execute_qpc = Now();
        queue->ExecuteCommandLists(1, lists);
        const UINT64 value = ++fenceValue;
        Check(queue->Signal(fence.Get(), value), "Signal flux fence");
        frame.fence_value = value;
        fluxCheckedOutValue = value;
        if (probe)
            probe->submit_end = probe->fence_end = Now();
        // The cap at its deadline, right before DXGI.
        if (fluxDeadline != 0) {
            MarkSite(probe, present_site::pace);
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            const int64_t remaining = fluxDeadline - now.QuadPart;
            fluxDeadline = 0;
            if (remaining > 0) {
                LARGE_INTEGER due{};
                due.QuadPart = -std::max<int64_t>(1, remaining * 10000000 /
                                                         frequency.QuadPart);
                if (!SetWaitableTimerEx(pacingTimer.value, &due, 0, nullptr,
                                        nullptr, nullptr, 0))
                    throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                                       "SetWaitableTimerEx flux");
                if (WaitForSingleObject(pacingTimer.value, 2000) !=
                    WAIT_OBJECT_0)
                    throw DisplayError(HRESULT_FROM_WIN32(ERROR_TIMEOUT),
                                       "flux pacing timer");
            }
        }
        ++fluxSequence;
        const HRESULT result = presentDxgi(probe);
        ++status.flux_presents;
        return result;
    }

    // Teardown may retire a failed submission, but never make this backend
    // usable again. A fresh successful Signal proves the queue's earlier work
    // if the first Signal failed; timeouts are not treated as completion.
    bool retireFailedSubmission() noexcept {
        if (!finishFlux(teardownDrainMs, "drain"))
            return false;
        pendingReadback.Reset();
        if (!pendingBlit) {
            releaseResolveTarget();
            return true;
        }
        auto& pending = *pendingBlit;
        const auto value = fenceValue;
        if (!pending.returned) {
            ID3D12Fence* fences[]{fence.Get()};
            UINT64 values[]{value};
            const HRESULT result = pending.interop->ReturnUnderlyingResource(
                pending.source.Get(), 1, values, fences);
            if (FAILED(result)) {
                status.backend_failure = result;
                lost(result, "return-pending");
                stage("return-pending", GetTickCount64(), result);
                return false;
            }
        }
        pendingBlit.reset();
        releaseResolveTarget();
        return true;
    }
};

DisplayBackend::DisplayBackend(HWND window, DisplayPreferences preferences)
    : impl_(std::make_unique<Impl>(window, preferences)) {
    WindowOperation operation(window, TargetOf(preferences.mode));
    impl_->style(preferences.mode);
}

DisplayBackend::~DisplayBackend() {
    if (impl_ && !impl_->retireFailedSubmission()) {
        impl_->stage("retained", GetTickCount64(),
                     impl_->status.backend_failure);
        impl_->finalSummary();
        impl_->restoreWindow(false);
        // Completion is unknown. Keep the entire failed command context and
        // resource ownership until process exit instead of freeing in-use GPU
        // objects. This terminal path is never reused for another frame.
        OutputDebugStringW(
            L"TDUR: retaining failed GPU submission until process exit\n");
        (void)impl_.release();
    }
}

void DisplayBackend::set_mode(WindowMode mode) { impl_->setMode(mode); }

DisplayBackend::WindowConstraint
DisplayBackend::constrain_window_message(UINT message, WPARAM wparam,
                                         LPARAM lparam) noexcept {
    return impl_ ? impl_->constrain(message, wparam, lparam)
                 : WindowConstraint{};
}

BorderlessCorrectionCounters DisplayBackend::corrections() const noexcept {
    return impl_ ? impl_->guard.counters() : BorderlessCorrectionCounters{};
}

void DisplayBackend::move_to_monitor(HMONITOR monitor) {
    WindowOperation operation(impl_->window, WindowOperation::Target::monitor);
    impl_->owner();
    impl_->checkUsable();
    impl_->drainGpu("monitor");
    const auto target = DescribeMonitor(monitor);
    const auto requested = impl_->preferences.mode;
    if (impl_->swapchain)
        Check(impl_->swapchain->SetFullscreenState(FALSE, nullptr),
              "leave exclusive before monitor migration");
    if (!SetWindowPos(impl_->window, nullptr, target.bounds.left,
                      target.bounds.top,
                      target.bounds.right - target.bounds.left,
                      target.bounds.bottom - target.bounds.top,
                      SWP_NOZORDER | SWP_NOACTIVATE))
        throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                           "move to monitor");
    impl_->monitorStale = true;
    impl_->nextDeadline = 0;
    impl_->setMode(requested);
}

bool DisplayBackend::note_display_change(UINT message, WPARAM wparam) noexcept {
    return impl_ ? impl_->noteDisplayChange(message, wparam) : false;
}

void DisplayBackend::refresh_monitor() {
    impl_->monitorStale = true;
    impl_->refresh();
}

DisplayState DisplayBackend::state() {
    impl_->refresh();
    return impl_->status;
}

void DisplayBackend::wait_for_frame(PresentProbe* probe) {
    MarkSite(probe, present_site::monitor);
    // With the flux policy the wait is made at the deadline,
    // right before DXGI (presentFlux); only the decision is made here.
    impl_->fluxDeadline = 0;
    const bool deferred = impl_->status.present_flux_active;
    impl_->refresh();
    impl_->maintainBorderless();
    impl_->enterRequestedExclusiveIfReady();
    const double hz = impl_->status.effective_cap_hz;
    if (probe) {
        // What this frame was paced against, read from the state
        // refresh() just updated (no query of its own).
        probe->monitor_end = Impl::Now();
        const auto& monitor = impl_->status.monitor;
        probe->refresh_millihz =
            monitor.refresh_denominator == 0
                ? 0U
                : static_cast<std::uint32_t>(std::min<std::uint64_t>(
                      std::uint64_t{monitor.refresh_numerator} * 1000 /
                          monitor.refresh_denominator,
                      std::numeric_limits<std::uint32_t>::max()));
        probe->cap_millihz =
            hz > 0 && hz < 4000000
                ? static_cast<std::uint32_t>(std::llround(hz * 1000))
                : 0U;
        probe->window_foreground = impl_->status.window_has_foreground;
        probe->process_foreground = impl_->status.process_has_foreground;
        probe->monitor_descriptions = impl_->status.monitor_descriptions;
    }
    if (hz == 0) {
        impl_->nextDeadline = 0;
        if (probe)
            probe->pacing_end = Impl::Now();
        MarkSite(probe, present_site::hook);
        return;
    }
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const int64_t period = std::max<int64_t>(
        1, static_cast<int64_t>(std::llround(impl_->frequency.QuadPart / hz)));
    if (impl_->nextDeadline == 0 ||
        now.QuadPart > impl_->nextDeadline + period) {
        if (probe) {
            probe->pacing_action = 3;
            probe->pacing_remaining = impl_->nextDeadline == 0
                                          ? 0
                                          : impl_->nextDeadline - now.QuadPart;
        }
        impl_->nextDeadline = now.QuadPart + period;
        if (probe)
            probe->pacing_end = Impl::Now();
        MarkSite(probe, present_site::hook);
        return;
    }
    const int64_t remaining = impl_->nextDeadline - now.QuadPart;
    if (remaining > 0 && deferred) {
        impl_->fluxDeadline = impl_->nextDeadline;
    } else if (remaining > 0) {
        MarkSite(probe, present_site::pace);
        LARGE_INTEGER due{};
        due.QuadPart = -std::max<int64_t>(1, remaining * 10000000 /
                                                 impl_->frequency.QuadPart);
        if (!SetWaitableTimerEx(impl_->pacingTimer.value, &due, 0, nullptr,
                                nullptr, nullptr, 0))
            throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                               "SetWaitableTimerEx");
        if (WaitForSingleObject(impl_->pacingTimer.value, 2000) !=
            WAIT_OBJECT_0)
            throw DisplayError(HRESULT_FROM_WIN32(ERROR_TIMEOUT),
                               "frame pacing timer");
    }
    impl_->nextDeadline += period;
    if (probe) {
        probe->pacing_action = remaining > 0 ? 1U : 2U;
        probe->pacing_remaining = remaining;
        probe->pacing_end = Impl::Now();
    }
    MarkSite(probe, present_site::hook);
}

HWND DisplayBackend::render_window() const { return impl_->sink.value; }
IDirect3D9* DisplayBackend::factory9on12_compat() {
    return impl_->factory9on12Compat();
}
IDirect3D9Ex* DisplayBackend::factory9on12() { return impl_->factory9on12(); }
void DisplayBackend::attach_device9(IDirect3DDevice9* device) {
    impl_->initializeDevice(device);
}

void DisplayBackend::prepare_device_reset() {
    impl_->owner();
    impl_->checkUsable();
    if (!impl_->finishFlux(Impl::transitionDrainMs, "reset"))
        throw DisplayError(impl_->status.backend_failure,
                           "GPU drain before Reset");
    impl_->releaseResolveTarget();
    // Real attachment retains no D3D9 resource. Only the optional source-owned
    // reference fixture has a target to unbind here.
    if (impl_->referenceTarget) {
        ComPtr<IDirect3DSurface9> backbuffer;
        Check(impl_->device9->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO,
                                            &backbuffer),
              "GetBackBuffer before reference Reset");
        Check(impl_->device9->SetRenderTarget(0, backbuffer.Get()),
              "unbind reference target before Reset");
        impl_->referenceTarget.Reset();
    }
    // The sampleable copy is recreated after Reset (the fence above proved
    // its last use complete).
    impl_->sampledCache.Reset();
    impl_->nextDeadline = 0;
}

void DisplayBackend::complete_device_reset() {
    impl_->owner();
    impl_->checkUsable();
    if (!impl_->device9)
        throw DisplayError(E_UNEXPECTED,
                           "Reset completion needs a live device");
    ComPtr<IDirect3DDevice9On12> interop;
    Check(impl_->device9->QueryInterface(IID_PPV_ARGS(&interop)),
          "QueryInterface interop after Reset");
    ComPtr<ID3D12Device> device;
    Check(interop->GetD3D12Device(IID_PPV_ARGS(&device)),
          "GetD3D12Device after Reset");
    ComPtr<IUnknown> before;
    ComPtr<IUnknown> after;
    Check(impl_->device.As(&before), "pre-Reset device identity");
    Check(device.As(&after), "post-Reset device identity");
    if (before.Get() != after.Get()) {
        impl_->lost(DXGI_ERROR_DEVICE_RESET, "reset-identity");
        throw DisplayError(DXGI_ERROR_DEVICE_RESET,
                           "D3D12 device identity changed across Reset");
    }
    impl_->nextDeadline = 0;
    refresh_monitor();
}

void DisplayBackend::abandon_window() noexcept {
    // Safe during reentrant WM_NCDESTROY: GPU teardown waits until the host's
    // active operation exits. Mark the HWND unusable without calling DXGI.
    impl_->window = nullptr;
}

void DisplayBackend::create_reference_device(uint32_t width, uint32_t height) {
    impl_->owner();
    if (width == 0 || height == 0 || width > 16384 || height > 16384)
        throw std::invalid_argument(
            "reference dimensions must be in [1,16384]");
    auto* factory = factory9on12();
    D3DPRESENT_PARAMETERS parameters{};
    parameters.BackBufferWidth = width;
    parameters.BackBufferHeight = height;
    parameters.BackBufferFormat = D3DFMT_A8R8G8B8;
    parameters.BackBufferCount = 1;
    parameters.SwapEffect = D3DSWAPEFFECT_DISCARD;
    parameters.hDeviceWindow = impl_->sink.value;
    parameters.Windowed = TRUE;
    parameters.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    ComPtr<IDirect3DDevice9Ex> created;
    Check(factory->CreateDeviceEx(
              D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, impl_->window,
              D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED |
                  D3DCREATE_FPU_PRESERVE,
              &parameters, nullptr, &created),
          "CreateDeviceEx 9On12 reference");
    attach_device9(created.Get());
    impl_->reference9 = std::move(created);
    D3DMULTISAMPLE_TYPE msaa = D3DMULTISAMPLE_NONE;
    DWORD quality = 0;
    if (impl_->preferences.maximum_reference_quality) {
        for (int count = 16; count >= 2; --count) {
            DWORD levels = 0;
            const auto candidate = static_cast<D3DMULTISAMPLE_TYPE>(count);
            if (SUCCEEDED(factory->CheckDeviceMultiSampleType(
                    D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, D3DFMT_A8R8G8B8, TRUE,
                    candidate, &levels)) &&
                levels > 0) {
                msaa = candidate;
                quality = levels - 1;
                break;
            }
        }
        if (impl_->status.maximum_anisotropy > 1) {
            Check(
                impl_->device9->SetSamplerState(
                    0, D3DSAMP_MAXANISOTROPY, impl_->status.maximum_anisotropy),
                "reference anisotropy capability");
        }
    }
    Check(impl_->device9->CreateRenderTarget(width, height, D3DFMT_A8R8G8B8,
                                             msaa, quality, FALSE,
                                             &impl_->referenceTarget, nullptr),
          "CreateRenderTarget reference");
    Check(impl_->device9->SetRenderTarget(0, impl_->referenceTarget.Get()),
          "SetRenderTarget reference");
    impl_->status.reference_msaa_samples =
        msaa == D3DMULTISAMPLE_NONE ? 1 : static_cast<uint32_t>(msaa);
}

IDirect3DDevice9Ex* DisplayBackend::reference_device() const {
    return impl_->reference9.Get();
}
IDirect3DSurface9* DisplayBackend::reference_target() const {
    return impl_->referenceTarget.Get();
}
ID3D12Device* DisplayBackend::device12() const { return impl_->device.Get(); }

DisplayPixels DisplayBackend::readback_surface9(IDirect3DSurface9* surface) {
    impl_->owner();
    impl_->checkUsable();
    if (!surface || !impl_->device)
        throw std::invalid_argument("readback requires an attached surface");
    D3DSURFACE_DESC original{};
    Check(surface->GetDesc(&original), "GetDesc readback surface");
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = original.Width;
    desc.Height = original.Height;
    desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    ComPtr<ID3D12Resource> output;
    Check(impl_->device->CreateCommittedResource(
              &heap, D3D12_HEAP_FLAG_NONE, &desc,
              D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
              IID_PPV_ARGS(&output)),
          "CreateCommittedResource readback color");
    auto rtv = impl_->rtvs->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += ReadbackRtv * impl_->rtvIncrement;
    impl_->device->CreateRenderTargetView(output.Get(), nullptr, rtv);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 bytes = 0;
    impl_->device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr,
                                         nullptr, &bytes);
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = bytes;
    buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    ComPtr<ID3D12Resource> readback;
    Check(impl_->device->CreateCommittedResource(
              &heap, D3D12_HEAP_FLAG_NONE, &buffer,
              D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)),
          "CreateCommittedResource readback buffer");
    impl_->blit(surface, output.Get(), rtv, original.Width, original.Height,
                D3D12_RESOURCE_STATE_COPY_SOURCE, readback.Get(), &footprint);
    void* mappedAddress = nullptr;
    const D3D12_RANGE range{0, static_cast<SIZE_T>(bytes)};
    Check(readback->Map(0, &range, &mappedAddress), "Map D3D12 readback");
    const auto* mapped = static_cast<const std::byte*>(mappedAddress);
    DisplayPixels result;
    result.width = original.Width;
    result.height = original.Height;
    result.rgba.resize(static_cast<size_t>(result.width) * result.height * 4);
    for (uint32_t row = 0; row < result.height; ++row) {
        const auto* source =
            mapped + footprint.Offset +
            static_cast<size_t>(row) * footprint.Footprint.RowPitch;
        auto* target =
            result.rgba.data() + static_cast<size_t>(row) * result.width * 4;
        for (uint32_t column = 0; column < result.width; ++column) {
            target[column * 4] = source[column * 4 + 2];
            target[column * 4 + 1] = source[column * 4 + 1];
            target[column * 4 + 2] = source[column * 4];
            target[column * 4 + 3] = source[column * 4 + 3];
        }
    }
    const D3D12_RANGE noWrite{0, 0};
    readback->Unmap(0, &noWrite);
    return result;
}

HRESULT DisplayBackend::present_surface9(IDirect3DSurface9* surface,
                                         PresentProbe* probe) {
    impl_->owner();
    impl_->checkUsable();
    if (!surface || !impl_->status.d3d9on12_verified)
        throw std::invalid_argument(
            "presentation requires an attached surface");
    MarkSite(probe, present_site::prepare);
    if (probe) {
        // Our own objects, so that the waits on them are named.
        probe->copy_fence = impl_->fence.Get();
        probe->copy_event = impl_->fenceEvent.value;
        probe->pacing_timer = impl_->pacingTimer.value;
    }
    impl_->refresh();
    impl_->enterRequestedExclusiveIfReady();
    impl_->ensureSwapchain();
    if (probe)
        probe->prepare_end = Impl::Now();
    impl_->latencyConsumed = false;
    // The flux policy while it is active. A failure in its path
    // refuses it for the session and, once its state is back to nothing,
    // this same call goes on with the synchronous copy.
    if (impl_->status.present_flux_active) {
        const auto desc = impl_->checkSource(surface);
        try {
            return impl_->presentFlux(surface, desc, probe);
        } catch (...) {
            const HRESULT failure = Impl::CurrentFailure();
            if (!impl_->refuseFlux(failure))
                throw;
            impl_->checkUsable();
        }
    }
    // A chain made for the flux (refused since) keeps its latency
    // object; the synchronous copy waits on it, as DXGI no longer does.
    // A failed wait is not a failure of this presentation.
    (void)impl_->waitLatency(probe);
    const UINT index = impl_->swapchain->GetCurrentBackBufferIndex();
    auto rtv = impl_->rtvs->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += static_cast<SIZE_T>(index) * impl_->rtvIncrement;
    {
        // The probe reaches this blit only, even if it throws.
        struct ProbeScope {
            Impl* impl;
            ~ProbeScope() { impl->presentProbe = nullptr; }
        } scope{impl_.get()};
        impl_->presentProbe = probe;
        impl_->blit(surface, impl_->buffers[index].Get(), rtv, impl_->swapWidth,
                    impl_->swapHeight, D3D12_RESOURCE_STATE_PRESENT, nullptr,
                    nullptr, D3D12_RESOURCE_STATE_PRESENT);
    }
    return impl_->presentDxgi(probe);
}

bool DisplayBackend::gpu_clock(std::uint64_t& gpu, std::uint64_t& qpc,
                               std::uint64_t& frequency) noexcept {
    if (!impl_ || !impl_->queue)
        return false;
    UINT64 rate = 0, gpuTicks = 0, cpuTicks = 0;
    if (FAILED(impl_->queue->GetTimestampFrequency(&rate)) || rate == 0 ||
        FAILED(impl_->queue->GetClockCalibration(&gpuTicks, &cpuTicks)))
        return false;
    gpu = gpuTicks;
    qpc = cpuTicks;
    frequency = rate;
    return true;
}

ID3D12CommandQueue* DisplayBackend::queue12() const noexcept {
    return impl_ ? impl_->queue.Get() : nullptr;
}

ID3D12Fence* DisplayBackend::fence12() const noexcept {
    return impl_ ? impl_->fence.Get() : nullptr;
}

ULONG DisplayBackend::flux_device_references() const noexcept {
    if (!impl_)
        return 0;
    return (impl_->fluxSlots[0] ? impl_->fluxDeviceRefs : 0) +
           (impl_->resolveTarget ? impl_->resolveDeviceRefs : 0);
}

void DisplayBackend::release_flux_references() noexcept {
    if (!impl_)
        return;
    const bool slots = static_cast<bool>(impl_->fluxSlots[0]);
    const bool checkedOut = static_cast<bool>(impl_->fluxCheckedOut);
    const ULONG references = impl_->fluxDeviceRefs;
    const bool finished = impl_->finishFlux(1000, "release");
    if (finished)
        impl_->releaseResolveTarget();
    if (!slots)
        return;
    if (!finished) {
        // Completion unknown: the slots stay (the device with them).
        impl_->status.retained_gpu_submission = true;
    }
    // Once per call that held slots (the device's last Release).
    char text[96]{};
    std::snprintf(text, sizeof(text),
                  "present-flux-released checked_out=%u refs=%lu finished=%u",
                  checkedOut ? 1U : 0U, static_cast<unsigned long>(references),
                  finished ? 1U : 0U);
    impl_->logText(text);
}

DisplayPixels DisplayBackend::readback_last_copy() {
    impl_->owner();
    impl_->checkUsable();
    auto& impl = *impl_;
    impl.drainGpu("readback");
    if (!impl.fluxSampled)
        throw DisplayError(E_UNEXPECTED, "no flux copy to read back");
    const auto desc = impl.fluxSampledDesc;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 bytes = 0;
    impl.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr,
                                       nullptr, &bytes);
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = bytes;
    buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> readback;
    Check(impl.device->CreateCommittedResource(
              &heap, D3D12_HEAP_FLAG_NONE, &buffer,
              D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback)),
          "CreateCommittedResource flux readback");
    Check(impl.allocator->Reset(), "Reset allocator flux readback");
    Check(impl.commands->Reset(impl.allocator.Get(), nullptr),
          "Reset commands flux readback");
    auto barrier = Transition(impl.fluxSampled.Get(),
                              D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                              D3D12_RESOURCE_STATE_COPY_SOURCE);
    impl.commands->ResourceBarrier(1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = readback.Get();
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint = footprint;
    D3D12_TEXTURE_COPY_LOCATION origin{};
    origin.pResource = impl.fluxSampled.Get();
    origin.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    impl.commands->CopyTextureRegion(&destination, 0, 0, 0, &origin, nullptr);
    barrier =
        Transition(impl.fluxSampled.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    impl.commands->ResourceBarrier(1, &barrier);
    Check(impl.commands->Close(), "Close flux readback");
    ID3D12CommandList* lists[]{impl.commands.Get()};
    impl.pendingReadback = readback;
    impl.queue->ExecuteCommandLists(1, lists);
    const UINT64 value = ++impl.fenceValue;
    try {
        Check(impl.queue->Signal(impl.fence.Get(), value),
              "Signal flux readback");
        (void)impl.waitFence(value);
        impl.pendingReadback.Reset();
    } catch (...) {
        const auto result = Impl::CurrentFailure();
        impl.lost(result, "readback");
        impl.status.backend_failure = result;
        impl.status.retained_gpu_submission = true;
        throw;
    }
    void* mappedAddress = nullptr;
    const D3D12_RANGE range{0, static_cast<SIZE_T>(bytes)};
    Check(readback->Map(0, &range, &mappedAddress), "Map flux readback");
    const auto* mapped = static_cast<const std::byte*>(mappedAddress);
    DisplayPixels result;
    result.width = static_cast<uint32_t>(desc.Width);
    result.height = desc.Height;
    result.rgba.resize(static_cast<size_t>(result.width) * result.height * 4);
    for (uint32_t row = 0; row < result.height; ++row) {
        const auto* source =
            mapped + footprint.Offset +
            static_cast<size_t>(row) * footprint.Footprint.RowPitch;
        auto* target =
            result.rgba.data() + static_cast<size_t>(row) * result.width * 4;
        for (uint32_t column = 0; column < result.width; ++column) {
            target[column * 4] = source[column * 4 + 2];
            target[column * 4 + 1] = source[column * 4 + 1];
            target[column * 4 + 2] = source[column * 4];
            target[column * 4 + 3] = source[column * 4 + 3];
        }
    }
    const D3D12_RANGE noWrite{0, 0};
    readback->Unmap(0, &noWrite);
    return result;
}

std::vector<MonitorState> DisplayBackend::monitors() {
    std::vector<HMONITOR> handles;
    if (!EnumDisplayMonitors(nullptr, nullptr, CollectMonitor,
                             reinterpret_cast<LPARAM>(&handles)))
        throw DisplayError(HRESULT_FROM_WIN32(GetLastError()),
                           "EnumDisplayMonitors");
    std::vector<MonitorState> result;
    result.reserve(handles.size());
    for (const auto monitor : handles)
        result.push_back(DescribeMonitor(monitor));
    return result;
}

} // namespace tdur::mod
