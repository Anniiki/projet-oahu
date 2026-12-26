#include "tdur/render/d3d9dev/d3d9_device.hpp"

#include "tdur/render/d3d12core/d3d12_core.hpp"
#include "tdur/render/d3d9dev/call_queue.hpp"
#include "tdur/render/d3d9dev/d3d9_scene.hpp"
#include "tdur/render/d3d9dev/d3d9_state.hpp"
#include "tdur/render/d3d9res/resources.hpp"
#include "tdur/render/d3d9sm2/sm2_hlsl.hpp"
#include "tdur/render/d3d9sm2/sm2_program.hpp"
#include "tdur/render/gamma_ramp.hpp"

#include <d3dcompiler.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cfloat>
#include <cstring>
#include <deque>
#include <exception>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <mutex>
#include <new>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace tdur::render::d3d9dev {

namespace core = d3d12core;
namespace res = d3d9res;
namespace sm2 = d3d9sm2;
using core::ComPtr;

namespace {

// Private interface ids: find our objects behind a D3D9 interface pointer.
constexpr GUID kObjectId = {0x6f3a2d41,
                            0x8b1e,
                            0x4c55,
                            {0x9a, 0x07, 0x3e, 0x51, 0xc4, 0x2b, 0x7d, 0x10}};
constexpr GUID kDeviceId = {0x2c8e5b13,
                            0x41d7,
                            0x4f0a,
                            {0x86, 0x3b, 0x0d, 0x92, 0xe1, 0x5a, 0x44, 0xc7}};

constexpr UINT kGpuSrvCount = 16384;
constexpr std::size_t kPipelineMemos = 1024;
constexpr UINT kSamplerBlocks = D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE / 16;
constexpr std::uint64_t kUploadRingBytes = 32ULL << 20;

class Device;
core::PsoProgramLoader warm_loader(std::shared_ptr<ProgramSource> source);
class Surface;

enum class Kind : std::uint8_t {
    texture,
    cube,
    volume,
    surface,
    vertex_buffer,
    index_buffer,
    declaration,
    vertex_shader,
    pixel_shader,
    swap_chain,
    state_block,
    query,
};

void device_add_ref(Device* device);
void device_release(Device* device);
// Recursive lock of the device under D3DCREATE_MULTITHREADED, nothing
// otherwise: every path that changes the counts, the bindings or the queues
// of the device takes it.
void device_lock(Device* device);
// Null without a rendering thread, or on that thread itself.
CallQueue* device_queue(Device* device);
class Object;
void queue_last_release(CallQueue& queue, Object* object);
void queue_revival(CallQueue& queue, Object* object);
void device_unlock(Device* device);

class DeviceLock {
  public:
    explicit DeviceLock(Device* device) : device_(device) {
        device_lock(device_);
    }
    ~DeviceLock() { device_unlock(device_); }
    DeviceLock(const DeviceLock&) = delete;
    DeviceLock& operator=(const DeviceLock&) = delete;

  private:
    Device* device_;
};

// Reference counts of D3D9 objects: public references (AddRef, Release)
// hold one reference on the device while non zero; internal references
// (bindings of the device) keep the object alive without holding the device,
// as the D3D9 runtime does. Both counts change under the device lock.
class Object {
  public:
    Object(Device* device, Kind kind, bool standalone)
        : device_(device), kind_(kind), standalone_(standalone) {
        if (standalone_) {
            device_add_ref(device_);
        }
    }
    // Made by the device for itself: no reference of the application, none on
    // the device. Alive from its first bind() to its last unbind().
    struct Internal {};
    Object(Device* device, Kind kind, Internal)
        : device_(device), kind_(kind), standalone_(true), refs_(0),
          released_(true) {}
    virtual ~Object() = default;
    Object(const Object&) = delete;
    Object& operator=(const Object&) = delete;

    [[nodiscard]] Kind kind() const { return kind_; }
    [[nodiscard]] Device* device() const { return device_; }

    // Owner of the counts: the container texture for a level surface.
    virtual Object& owner() { return *this; }

    ULONG add_ref() {
        if (!standalone_) {
            return owner().add_ref();
        }
        DeviceLock lock(device_);
        const ULONG r = ++refs_;
        if (r == 1) {
            // Given back by a Get method: still bound, so alive, whatever
            // the queue holds; revived after its last release, in order.
            if (CallQueue* const queue = device_queue(device_);
                queue != nullptr && !queue->idle()) {
                queue_revival(*queue, this);
            } else {
                released_ = false;
            }
            device_add_ref(device_);
        }
        return r;
    }
    ULONG release() {
        if (!standalone_) {
            return owner().release();
        }
        Device* d = device_;
        ULONG r = 0;
        {
            // The object is destroyed under the lock (its destructor hands
            // its GPU memory to the device); the device reference is
            // dropped after it, the device may go with it.
            DeviceLock lock(d);
            r = --refs_;
            if (r == 0) {
                if (CallQueue* const queue = device_queue(d);
                    queue != nullptr && !queue->idle()) {
                    // Queued calls may still name the object: it goes after
                    // them, in call order.
                    queue_last_release(*queue, this);
                } else {
                    last_release();
                }
            }
        }
        if (r == 0) {
            device_release(d);
        }
        return r;
    }
    void bind() {
        DeviceLock lock(device_);
        ++owner().internal_;
    }
    void unbind() {
        DeviceLock lock(device_);
        Object& o = owner();
        if (--o.internal_ == 0 && o.released_) {
            delete &o;
        }
    }
    // The application gave its last reference back.
    void last_release() {
        released_ = true;
        if (internal_ == 0) {
            delete this;
        }
    }
    void revive() { released_ = false; }

  protected:
    Device* device_;

  private:
    Kind kind_;
    bool standalone_;
    std::atomic<ULONG> refs_{1};
    // Both belong to the thread that renders.
    bool released_ = false;
    ULONG internal_ = 0;
};

template <class T> T* find_object(IUnknown* unknown, Kind kind) {
    if (unknown == nullptr) {
        return nullptr;
    }
    void* found = nullptr;
    if (FAILED(unknown->QueryInterface(kObjectId, &found)) ||
        found == nullptr) {
        return nullptr;
    }
    auto* object = static_cast<Object*>(found);
    if (object->kind() != kind) {
        return nullptr;
    }
    return static_cast<T*>(object);
}

Object* find_any(IUnknown* unknown) {
    if (unknown == nullptr) {
        return nullptr;
    }
    void* found = nullptr;
    if (FAILED(unknown->QueryInterface(kObjectId, &found))) {
        return nullptr;
    }
    return static_cast<Object*>(found);
}

// IID of each D3D9 interface implemented here (dxguid).
template <class I> const GUID& iid_of();
template <> const GUID& iid_of<IDirect3DSurface9>() {
    return IID_IDirect3DSurface9;
}
template <> const GUID& iid_of<IDirect3DTexture9>() {
    return IID_IDirect3DTexture9;
}
template <> const GUID& iid_of<IDirect3DVolumeTexture9>() {
    return IID_IDirect3DVolumeTexture9;
}
template <> const GUID& iid_of<IDirect3DCubeTexture9>() {
    return IID_IDirect3DCubeTexture9;
}
template <> const GUID& iid_of<IDirect3DVertexBuffer9>() {
    return IID_IDirect3DVertexBuffer9;
}
template <> const GUID& iid_of<IDirect3DIndexBuffer9>() {
    return IID_IDirect3DIndexBuffer9;
}
template <> const GUID& iid_of<IDirect3DVertexDeclaration9>() {
    return IID_IDirect3DVertexDeclaration9;
}
template <> const GUID& iid_of<IDirect3DVertexShader9>() {
    return IID_IDirect3DVertexShader9;
}
template <> const GUID& iid_of<IDirect3DQuery9>() {
    return IID_IDirect3DQuery9;
}
template <> const GUID& iid_of<IDirect3DPixelShader9>() {
    return IID_IDirect3DPixelShader9;
}

// Internal reference held by the device on a bound object.
template <class T> void rebind(T*& slot, T* object) {
    if (slot == object) {
        return;
    }
    if (object != nullptr) {
        object->bind();
    }
    T* old = slot;
    slot = object;
    if (old != nullptr) {
        old->unbind();
    }
}

// A COM object (D3DSPD_IUNKNOWN) is held until it is replaced, freed, or its
// resource dies: a host can watch the end of its textures this way.
struct PrivateData {
    struct Entry {
        std::vector<std::byte> bytes;
        ComPtr<IUnknown> object;
    };
    std::map<std::array<std::uint8_t, 16>, Entry> entries;
    static std::array<std::uint8_t, 16> key(REFGUID guid) {
        std::array<std::uint8_t, 16> k{};
        std::memcpy(k.data(), &guid, 16);
        return k;
    }
    HRESULT set(REFGUID guid, const void* data, DWORD size, DWORD flags) {
        if ((flags & D3DSPD_IUNKNOWN) != 0) {
            if (data == nullptr || size != sizeof(IUnknown*)) {
                return D3DERR_INVALIDCALL;
            }
            // `data` is the interface itself, as in the D3D9 contract.
            auto* object = static_cast<IUnknown*>(const_cast<void*>(data));
            Entry entry{std::vector<std::byte>(sizeof(object)), object};
            std::memcpy(entry.bytes.data(), &object, sizeof(object));
            std::swap(entries[key(guid)], entry);
            return D3D_OK;
        }
        if (data == nullptr && size != 0) {
            return D3DERR_INVALIDCALL;
        }
        Entry entry{std::vector<std::byte>(size), nullptr};
        if (size != 0) {
            std::memcpy(entry.bytes.data(), data, size);
        }
        std::swap(entries[key(guid)], entry);
        return D3D_OK;
    }
    HRESULT get(REFGUID guid, void* data, DWORD* size) const {
        if (size == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        const auto it = entries.find(key(guid));
        if (it == entries.end()) {
            return D3DERR_NOTFOUND;
        }
        const auto bytes = static_cast<DWORD>(it->second.bytes.size());
        if (data == nullptr) {
            *size = bytes;
            return D3D_OK;
        }
        if (*size < bytes) {
            *size = bytes;
            return D3DERR_MOREDATA;
        }
        if (bytes != 0) {
            std::memcpy(data, it->second.bytes.data(), bytes);
        }
        if (it->second.object) {
            it->second.object->AddRef(); // of the caller
        }
        *size = bytes;
        return D3D_OK;
    }
    HRESULT free(REFGUID guid) {
        return entries.erase(key(guid)) != 0 ? D3D_OK : D3DERR_NOTFOUND;
    }
};

// GPU image shared by a texture or a surface and its views: a
// resource of the resource layer (`tex`: memory, locks, uploads, states per
// subresource), or a buffer of the swap chain (`swap_buffer`, whose state the
// device follows itself).
struct Image {
    std::unique_ptr<res::Texture> tex;
    ComPtr<ID3D12Resource> swap_buffer;
    D3D12_RESOURCE_STATES swap_state = D3D12_RESOURCE_STATE_PRESENT;
    const res::FormatEntry* format = nullptr;
    D3DFORMAT d3d9 = D3DFMT_UNKNOWN; // format given back by GetDesc
    UINT width = 0;
    UINT height = 0;
    UINT depth = 1; // volumes only
    UINT levels = 1;
    UINT faces = 1;
    UINT samples = 1;
    DWORD usage = 0;
    D3DPOOL pool = D3DPOOL_DEFAULT;
    bool cube = false;
    bool volume = false;
    bool backbuffer = false;
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 2> srv{};    // linear, sRGB; lazily
    std::vector<D3D12_CPU_DESCRIPTOR_HANDLE> views;      // RTV or DSV, lazily
    std::vector<D3D12_CPU_DESCRIPTOR_HANDLE> srgb_views; // sRGB RTV, lazily

    [[nodiscard]] UINT sub(UINT level, UINT face) const {
        return level + face * levels;
    }
    [[nodiscard]] UINT count() const { return levels * faces; }
    [[nodiscard]] UINT level_width(UINT level) const {
        return level_extent(width, level);
    }
    [[nodiscard]] UINT level_height(UINT level) const {
        return level_extent(height, level);
    }
    [[nodiscard]] ID3D12Resource* resource() const {
        return tex ? tex->resource() : swap_buffer.Get();
    }
    // SYSTEMMEM and SCRATCH: CPU memory only, never on the GPU.
    [[nodiscard]] bool cpu_only() const { return tex && tex->cpu_only(); }
    [[nodiscard]] bool is_depth() const {
        return format->kind == res::FormatClass::depth;
    }
    [[nodiscard]] DXGI_FORMAT target_format(bool srgb) const {
        return srgb && format->target_srgb != DXGI_FORMAT_UNKNOWN
                   ? format->target_srgb
                   : format->target;
    }
};

class DescriptorPool {
  public:
    bool init(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type,
              UINT count) {
        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type = type;
        desc.NumDescriptors = count;
        if (FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap_)))) {
            return false;
        }
        increment_ = device->GetDescriptorHandleIncrementSize(type);
        base_ = heap_->GetCPUDescriptorHandleForHeapStart();
        count_ = count;
        return true;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE allocate() {
        UINT index = 0;
        if (!free_.empty()) {
            index = free_.back();
            free_.pop_back();
        } else if (next_ < count_) {
            index = next_++;
        } else {
            return {};
        }
        return {base_.ptr + static_cast<SIZE_T>(index) * increment_};
    }
    void release(D3D12_CPU_DESCRIPTOR_HANDLE handle) {
        if (handle.ptr != 0) {
            free_.push_back(
                static_cast<UINT>((handle.ptr - base_.ptr) / increment_));
        }
    }

  private:
    ComPtr<ID3D12DescriptorHeap> heap_;
    D3D12_CPU_DESCRIPTOR_HANDLE base_{};
    UINT increment_ = 0;
    UINT count_ = 0;
    UINT next_ = 0;
    std::vector<UINT> free_;
};

std::string hr_text(HRESULT hr);

// Pipelines of the drawn StretchRect: one root signature (a table
// of one view, five root constants, nearest and bilinear static samplers),
// programs compiled once by the D3DCompile of the system (vs_5_0, ps_5_0, as
// the display backend of the mod does), one pipeline per target format and
// filter. Blending, depth and culling off: D3D9 ignores the render states.
class BlitPipelines {
  public:
    bool init(ID3D12Device* device, std::string& why) {
        D3D12_DESCRIPTOR_RANGE range{};
        range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        range.NumDescriptors = 1;
        std::array<D3D12_ROOT_PARAMETER, 2> parameters{};
        parameters[0].ParameterType =
            D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        parameters[0].DescriptorTable = {1, &range};
        parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        parameters[1].Constants = {0, 0, 5};
        std::array<D3D12_STATIC_SAMPLER_DESC, 2> samplers{};
        for (UINT i = 0; i < 2; ++i) {
            auto& s = samplers[i];
            s.Filter = i == 0 ? D3D12_FILTER_MIN_MAG_MIP_POINT
                              : D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            s.AddressU = s.AddressV = s.AddressW =
                D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            s.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
            s.MaxLOD = D3D12_FLOAT32_MAX;
            s.ShaderRegister = i;
            s.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        }
        D3D12_ROOT_SIGNATURE_DESC signature{};
        signature.NumParameters = static_cast<UINT>(parameters.size());
        signature.pParameters = parameters.data();
        signature.NumStaticSamplers = static_cast<UINT>(samplers.size());
        signature.pStaticSamplers = samplers.data();
        ComPtr<ID3DBlob> encoded;
        ComPtr<ID3DBlob> diagnostics;
        HRESULT hr = D3D12SerializeRootSignature(
            &signature, D3D_ROOT_SIGNATURE_VERSION_1, &encoded, &diagnostics);
        if (SUCCEEDED(hr)) {
            hr = device->CreateRootSignature(0, encoded->GetBufferPointer(),
                                             encoded->GetBufferSize(),
                                             IID_PPV_ARGS(&root_));
        }
        if (FAILED(hr)) {
            why = "blit root signature " + hr_text(hr);
            return false;
        }
        constexpr UINT flags =
            D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS;
        const std::array<std::pair<const char*, const char*>, 3> entries{{
            {"vsMain", "vs_5_0"},
            {"psPoint", "ps_5_0"},
            {"psLinear", "ps_5_0"},
        }};
        std::array<ComPtr<ID3DBlob>*, 3> outputs{&vertex_, &pixel_[0],
                                                 &pixel_[1]};
        for (std::size_t i = 0; i < entries.size(); ++i) {
            diagnostics.Reset();
            hr = D3DCompile(kBlitHlsl, std::strlen(kBlitHlsl), "tdur-stretch",
                            nullptr, nullptr, entries[i].first,
                            entries[i].second, flags, 0,
                            outputs[i]->GetAddressOf(), &diagnostics);
            if (FAILED(hr)) {
                why = std::format("blit program {} {}", entries[i].first,
                                  hr_text(hr));
                return false;
            }
        }
        return true;
    }
    [[nodiscard]] ID3D12RootSignature* root() const { return root_.Get(); }
    ID3D12PipelineState* pipeline(ID3D12Device* device, DXGI_FORMAT format,
                                  StretchFilter filter, UINT samples,
                                  std::string& why) {
        const auto key = std::make_pair(static_cast<int>(format) * 8 +
                                            static_cast<int>(samples),
                                        static_cast<int>(filter));
        if (const auto it = pipelines_.find(key); it != pipelines_.end()) {
            return it->second.Get();
        }
        const auto& pixel = pixel_[filter == StretchFilter::point ? 0 : 1];
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root_.Get();
        desc.VS = {vertex_->GetBufferPointer(), vertex_->GetBufferSize()};
        desc.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
        desc.BlendState.RenderTarget[0].RenderTargetWriteMask =
            D3D12_COLOR_WRITE_ENABLE_ALL;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.RasterizerState.DepthClipEnable = TRUE;
        desc.SampleMask = UINT_MAX;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = format;
        desc.SampleDesc.Count = samples;
        desc.RasterizerState.MultisampleEnable = samples > 1;
        ComPtr<ID3D12PipelineState> created;
        const HRESULT hr =
            device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&created));
        if (FAILED(hr)) {
            why = "blit pipeline " + hr_text(hr);
            return nullptr;
        }
        auto* raw = created.Get();
        pipelines_.emplace(key, std::move(created));
        return raw;
    }

  private:
    ComPtr<ID3D12RootSignature> root_;
    ComPtr<ID3DBlob> vertex_;
    std::array<ComPtr<ID3DBlob>, 2> pixel_;
    std::map<std::pair<int, int>, ComPtr<ID3D12PipelineState>> pipelines_;
};

// GPU time of each frame: a timestamp at the start of the first
// command list of the frame and one before its presentation, resolved into
// a persistently mapped read-back buffer, read once the frame's fence has
// passed. Frames whose slot is still in flight are not timed.
class GpuTimer {
  public:
    static constexpr UINT kSlots = 16;
    bool init(ID3D12Device* device, ID3D12CommandQueue* queue) {
        UINT64 frequency = 0;
        if (FAILED(queue->GetTimestampFrequency(&frequency)) ||
            frequency == 0) {
            return false;
        }
        ticks_per_us_ = static_cast<double>(frequency) / 1.0e6;
        D3D12_QUERY_HEAP_DESC heap{};
        heap.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        heap.Count = kSlots * 2;
        if (FAILED(device->CreateQueryHeap(&heap, IID_PPV_ARGS(&heap_)))) {
            return false;
        }
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = sizeof(std::uint64_t) * kSlots * 2;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(device->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST,
                nullptr, IID_PPV_ARGS(&readback_)))) {
            return false;
        }
        void* mapped = nullptr;
        if (FAILED(readback_->Map(0, nullptr, &mapped))) {
            return false;
        }
        mapped_ = static_cast<const std::uint64_t*>(mapped);
        return true;
    }
    [[nodiscard]] bool ready() const { return mapped_ != nullptr; }
    // First list of a frame: start timestamp, when the slot is free.
    void begin(ID3D12GraphicsCommandList* list) {
        if (!ready() || open_) {
            return;
        }
        open_ = true;
        timed_ = !slots_[next_].pending;
        if (timed_) {
            list->EndQuery(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, next_ * 2);
        }
    }
    // Before the presentation's submission at `fence`.
    void end(ID3D12GraphicsCommandList* list, std::uint64_t fence) {
        if (!ready() || !open_) {
            return;
        }
        open_ = false;
        if (!timed_) {
            return;
        }
        list->EndQuery(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, next_ * 2 + 1);
        list->ResolveQueryData(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
                               next_ * 2, 2, readback_.Get(),
                               sizeof(std::uint64_t) * next_ * 2);
        slots_[next_] = {fence, true};
        next_ = (next_ + 1) % kSlots;
    }
    // The frame was abandoned (failed submission): its slot stays free.
    void cancel() { open_ = false; }
    template <class F> void collect(std::uint64_t completed, F&& add) {
        for (auto& slot : slots_) {
            if (!slot.pending || slot.fence > completed) {
                continue;
            }
            const auto index =
                static_cast<std::size_t>(&slot - slots_.data()) * 2;
            const std::uint64_t a = mapped_[index];
            const std::uint64_t b = mapped_[index + 1];
            slot.pending = false;
            if (b >= a) {
                add(static_cast<double>(b - a) / ticks_per_us_);
            }
        }
    }

  private:
    struct Slot {
        std::uint64_t fence = 0;
        bool pending = false;
    };
    ComPtr<ID3D12QueryHeap> heap_;
    ComPtr<ID3D12Resource> readback_;
    const std::uint64_t* mapped_ = nullptr;
    double ticks_per_us_ = 1.0;
    std::array<Slot, kSlots> slots_{};
    UINT next_ = 0;
    bool open_ = false;
    bool timed_ = false;
};

// Census of blocks of 256 frames with the GPU timer.
struct FrameCensus {
    CensusBlock block;
    WaitCensus waits;
    FrameParts parts;
    std::int64_t begin_ticks{}, flush_ticks{};
    std::uint64_t last_resource_us{}, last_pipeline_us{};
    GpuTimer timer;
    FrameCounters start; // totals at the start of the block
    std::uint64_t blocks = 0;
    std::uint64_t frame_ticks = 0;
    LARGE_INTEGER frequency{};
    std::uint64_t frame_draws = 0; // stats_.draws at the start of the frame
    std::string trace;             // frames waiting for a journal line
    std::uint32_t traced = 0;
};

// Length in tokens of a SM2 or SM3 program, end token included; 0 when the
// stream has no end within the bound or is SM1 (instruction lengths unknown).
std::size_t program_length(const DWORD* tokens) {
    constexpr std::size_t kMaxTokens = 1U << 18;
    const DWORD version = tokens[0];
    const DWORD major = (version >> 8) & 0xff;
    if (major < 2) {
        return 0;
    }
    std::size_t i = 1;
    while (i < kMaxTokens) {
        const DWORD t = tokens[i];
        if (t == 0x0000ffffU) {
            return i + 1;
        }
        if ((t & 0xffffU) == 0xfffeU) {
            i += 1 + ((t >> 16) & 0x7fffU);
        } else {
            i += 1 + ((t >> 24) & 0x0fU);
        }
    }
    return 0;
}

std::string hr_text(HRESULT hr) {
    return std::format("0x{:08x}", static_cast<std::uint32_t>(hr));
}

} // namespace

// ---------------------------------------------------------------------------
// Program sources

std::expected<std::vector<std::byte>, std::string>
CacheProgramSource::load(const core::ProgramRef& program,
                         std::span<const std::uint32_t>) {
    const auto path =
        core::dxil_cache_path(root_, sm2::kTranslatorVersion, program);
    {
        std::lock_guard lock(guard_);
        if (!checked_) {
            const auto file = path.parent_path() / "programs.bin";
            std::error_code ec;
            packed_ = std::filesystem::exists(file, ec) || bool(ec);
            if (packed_ && index_.open(file, sm2::kTranslatorVersion)) {
                stream_.open(file, std::ios::binary);
                valid_ = bool(stream_);
            }
            checked_ = true;
        }
        if (packed_) {
            std::vector<std::byte> bytes;
            if (!valid_ ||
                !index_.read(stream_, path.filename().string(), bytes) ||
                (!core::dxil_container_valid(bytes) &&
                 !core::sm51_container_valid(bytes)))
                return std::unexpected("invalid indexed program " +
                                       path.filename().string());
            return bytes;
        }
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return std::unexpected("absent " + path.filename().string());
    }
    std::vector<char> raw((std::istreambuf_iterator<char>(in)),
                          std::istreambuf_iterator<char>());
    std::vector<std::byte> blob(raw.size());
    if (!raw.empty()) {
        std::memcpy(blob.data(), raw.data(), raw.size());
    }
    if (!core::dxil_container_valid(blob)) {
        return std::unexpected("invalid " + path.filename().string());
    }
    return blob;
}

bool drive_cache_present(const std::filesystem::path& root) {
    const auto dir = root / std::format("sm2-t{}", sm2::kTranslatorVersion);
    std::ifstream ready(dir / "drive-v1.ready", std::ios::binary);
    char id[6]{};
    return ready.read(id, sizeof(id)) && std::memcmp(id, "A5c-v1", 6) == 0 &&
           ready.peek() == EOF &&
           CacheProgramSource(root)
               .load({{}, core::ProgramVariant::sprite}, {})
               .has_value();
}

bool program_cache_present(const std::filesystem::path& root) {
    std::error_code error;
    return std::filesystem::is_directory(
        root / std::format("sm2-t{}", sm2::kTranslatorVersion), error);
}

namespace {

// ---------------------------------------------------------------------------
// Objects

template <class I> class ResourceBase : public I, public Object {
  public:
    ResourceBase(Device* device, Kind kind, bool standalone)
        : Object(device, kind, standalone) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        if (riid == kObjectId) {
            *out = static_cast<Object*>(this);
            return S_OK;
        }
        if (riid == IID_IUnknown || riid == iid_of<I>() ||
            riid == IID_IDirect3DResource9 ||
            (riid == IID_IDirect3DBaseTexture9 && is_texture())) {
            *out = static_cast<I*>(this);
            add_ref();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add_ref(); }
    ULONG STDMETHODCALLTYPE Release() override { return release(); }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override;
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, const void* data,
                                             DWORD size, DWORD flags) override {
        return private_.set(guid, data, size, flags);
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, void* data,
                                             DWORD* size) override {
        return private_.get(guid, data, size);
    }
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID guid) override {
        return private_.free(guid);
    }
    DWORD STDMETHODCALLTYPE SetPriority(DWORD priority) override {
        return std::exchange(priority_, priority);
    }
    DWORD STDMETHODCALLTYPE GetPriority() override { return priority_; }
    void STDMETHODCALLTYPE PreLoad() override {}

  protected:
    [[nodiscard]] bool is_texture() const {
        return kind() == Kind::texture || kind() == Kind::cube ||
               kind() == Kind::volume;
    }
    PrivateData private_;
    DWORD priority_ = 0;
};

class Surface final : public ResourceBase<IDirect3DSurface9> {
  public:
    // Standalone surface (render target, depth, offscreen, back buffer).
    Surface(Device* device, std::shared_ptr<Image> image)
        : ResourceBase(device, Kind::surface, true), image_(std::move(image)) {}
    // Level of a texture: counts forwarded to the container.
    Surface(Device* device, Object* container, IUnknown* container_unknown,
            std::shared_ptr<Image> image, UINT level, UINT face)
        : ResourceBase(device, Kind::surface, false), container_(container),
          container_unknown_(container_unknown), image_(std::move(image)),
          level_(level), face_(face) {}
    ~Surface() override;

    Object& owner() override {
        return container_ != nullptr ? *container_ : *this;
    }
    [[nodiscard]] const std::shared_ptr<Image>& image() const { return image_; }
    [[nodiscard]] UINT level() const { return level_; }
    [[nodiscard]] UINT face() const { return face_; }
    [[nodiscard]] UINT sub() const { return image_->sub(level_, face_); }
    [[nodiscard]] bool backbuffer() const { return image_->backbuffer; }

    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override {
        return D3DRTYPE_SURFACE;
    }
    HRESULT STDMETHODCALLTYPE GetContainer(REFIID riid, void** out) override;
    HRESULT STDMETHODCALLTYPE GetDesc(D3DSURFACE_DESC* desc) override;
    HRESULT STDMETHODCALLTYPE LockRect(D3DLOCKED_RECT* locked, const RECT* rect,
                                       DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockRect() override;
    HRESULT STDMETHODCALLTYPE GetDC(HDC*) override;
    HRESULT STDMETHODCALLTYPE ReleaseDC(HDC) override;

  private:
    Object* container_ = nullptr;
    IUnknown* container_unknown_ = nullptr;
    std::shared_ptr<Image> image_;
    UINT level_ = 0;
    UINT face_ = 0;
};

// Shared part of 2D and cube textures.
template <class I> class TextureBase : public ResourceBase<I> {
  public:
    TextureBase(Device* device, Kind kind, std::shared_ptr<Image> image)
        : ResourceBase<I>(device, kind, true), image_(std::move(image)) {
        if (kind == Kind::volume)
            return;
        for (UINT f = 0; f < image_->faces; ++f) {
            for (UINT l = 0; l < image_->levels; ++l) {
                levels_.push_back(std::make_unique<Surface>(
                    device, static_cast<Object*>(this),
                    static_cast<IUnknown*>(static_cast<I*>(this)), image_, l,
                    f));
            }
        }
    }
    ~TextureBase() override;

    [[nodiscard]] const std::shared_ptr<Image>& image() const { return image_; }
    [[nodiscard]] Surface* level_surface(UINT level, UINT face) const {
        return levels_[image_->sub(level, face)].get();
    }

    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override {
        if (this->kind() == Kind::volume)
            return D3DRTYPE_VOLUMETEXTURE;
        return this->kind() == Kind::cube ? D3DRTYPE_CUBETEXTURE
                                          : D3DRTYPE_TEXTURE;
    }
    DWORD STDMETHODCALLTYPE SetLOD(DWORD lod) override {
        return std::exchange(lod_, lod);
    }
    DWORD STDMETHODCALLTYPE GetLOD() override { return lod_; }
    DWORD STDMETHODCALLTYPE GetLevelCount() override { return image_->levels; }
    HRESULT STDMETHODCALLTYPE
    SetAutoGenFilterType(D3DTEXTUREFILTERTYPE filter) override {
        filter_ = filter;
        return D3D_OK;
    }
    D3DTEXTUREFILTERTYPE STDMETHODCALLTYPE GetAutoGenFilterType() override {
        return filter_;
    }
    void STDMETHODCALLTYPE GenerateMipSubLevels() override {}

    HRESULT lock(UINT level, UINT face, D3DLOCKED_RECT* locked,
                 const RECT* rect, DWORD flags);
    HRESULT unlock(UINT level, UINT face);
    HRESULT level_desc(UINT level, D3DSURFACE_DESC* desc) const;

  protected:
    std::shared_ptr<Image> image_;
    std::vector<std::unique_ptr<Surface>> levels_;
    DWORD lod_ = 0;
    D3DTEXTUREFILTERTYPE filter_ = D3DTEXF_LINEAR;
};

class Texture final : public TextureBase<IDirect3DTexture9> {
  public:
    Texture(Device* device, std::shared_ptr<Image> image)
        : TextureBase(device, Kind::texture, std::move(image)) {}
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level,
                                           D3DSURFACE_DESC* desc) override {
        return level_desc(level, desc);
    }
    HRESULT STDMETHODCALLTYPE
    GetSurfaceLevel(UINT level, IDirect3DSurface9** out) override {
        if (out == nullptr || level >= image_->levels) {
            return D3DERR_INVALIDCALL;
        }
        *out = level_surface(level, 0);
        (*out)->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE LockRect(UINT level, D3DLOCKED_RECT* locked,
                                       const RECT* rect, DWORD flags) override {
        return lock(level, 0, locked, rect, flags);
    }
    HRESULT STDMETHODCALLTYPE UnlockRect(UINT level) override {
        return unlock(level, 0);
    }
    HRESULT STDMETHODCALLTYPE AddDirtyRect(const RECT*) override {
        return D3D_OK;
    }
};

class VolumeLevel final : public IDirect3DVolume9 {
    IDirect3DVolumeTexture9* owner_;
    UINT level_;
    PrivateData data_;

  public:
    VolumeLevel(IDirect3DVolumeTexture9* parent, UINT level)
        : owner_(parent), level_(level) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (!out)
            return E_POINTER;
        *out = nullptr;
        if (id != IID_IUnknown && id != IID_IDirect3DVolume9)
            return E_NOINTERFACE;
        *out = static_cast<IDirect3DVolume9*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return owner_->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override { return owner_->Release(); }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override {
        return owner_->GetDevice(out);
    }
    HRESULT STDMETHODCALLTYPE GetContainer(REFIID id, void** out) override {
        return owner_->QueryInterface(id, out);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID id, const void* bytes,
                                             DWORD size, DWORD flags) override {
        return data_.set(id, bytes, size, flags);
    }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID id, void* bytes,
                                             DWORD* size) override {
        return data_.get(id, bytes, size);
    }
    HRESULT STDMETHODCALLTYPE FreePrivateData(REFGUID id) override {
        return data_.free(id);
    }
    HRESULT STDMETHODCALLTYPE GetDesc(D3DVOLUME_DESC* out) override {
        return owner_->GetLevelDesc(level_, out);
    }
    HRESULT STDMETHODCALLTYPE LockBox(D3DLOCKED_BOX* out, const D3DBOX* box,
                                      DWORD flags) override {
        return owner_->LockBox(level_, out, box, flags);
    }
    HRESULT STDMETHODCALLTYPE UnlockBox() override {
        return owner_->UnlockBox(level_);
    }
};

class VolumeTexture final : public TextureBase<IDirect3DVolumeTexture9> {
    std::vector<std::unique_ptr<VolumeLevel>> volumes_;

  public:
    VolumeTexture(Device* d, std::shared_ptr<Image> img)
        : TextureBase(d, Kind::volume, std::move(img)) {
        for (UINT l = 0; l < image_->levels; ++l)
            volumes_.push_back(std::make_unique<VolumeLevel>(this, l));
    }
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level,
                                           D3DVOLUME_DESC* desc) override {
        if (!desc || level >= volumes_.size())
            return D3DERR_INVALIDCALL;
        *desc = {image_->d3d9,
                 D3DRTYPE_VOLUME,
                 image_->usage,
                 image_->pool,
                 image_->level_width(level),
                 image_->level_height(level),
                 image_->tex->level_depth(level)};
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetVolumeLevel(UINT level,
                                             IDirect3DVolume9** out) override {
        if (!out || level >= volumes_.size())
            return D3DERR_INVALIDCALL;
        *out = volumes_[level].get();
        (*out)->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE LockBox(UINT level, D3DLOCKED_BOX* out,
                                      const D3DBOX* box, DWORD flags) override;
    HRESULT STDMETHODCALLTYPE UnlockBox(UINT level) override {
        return unlock(level, 0);
    }
    HRESULT STDMETHODCALLTYPE AddDirtyBox(const D3DBOX*) override {
        return D3D_OK;
    }
};

class CubeTexture final : public TextureBase<IDirect3DCubeTexture9> {
  public:
    CubeTexture(Device* device, std::shared_ptr<Image> image)
        : TextureBase(device, Kind::cube, std::move(image)) {}
    HRESULT STDMETHODCALLTYPE GetLevelDesc(UINT level,
                                           D3DSURFACE_DESC* desc) override {
        return level_desc(level, desc);
    }
    HRESULT STDMETHODCALLTYPE GetCubeMapSurface(
        D3DCUBEMAP_FACES face, UINT level, IDirect3DSurface9** out) override {
        if (out == nullptr || level >= image_->levels ||
            static_cast<UINT>(face) >= 6) {
            return D3DERR_INVALIDCALL;
        }
        *out = level_surface(level, static_cast<UINT>(face));
        (*out)->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE LockRect(D3DCUBEMAP_FACES face, UINT level,
                                       D3DLOCKED_RECT* locked, const RECT* rect,
                                       DWORD flags) override {
        if (static_cast<UINT>(face) >= 6) {
            return D3DERR_INVALIDCALL;
        }
        return lock(level, static_cast<UINT>(face), locked, rect, flags);
    }
    HRESULT STDMETHODCALLTYPE UnlockRect(D3DCUBEMAP_FACES face,
                                         UINT level) override {
        if (static_cast<UINT>(face) >= 6) {
            return D3DERR_INVALIDCALL;
        }
        return unlock(level, static_cast<UINT>(face));
    }
    HRESULT STDMETHODCALLTYPE AddDirtyRect(D3DCUBEMAP_FACES,
                                           const RECT*) override {
        return D3D_OK;
    }
};

// One cache per source buffer. A draw pins its entries through any sampler
// rollover and LRU eviction. The pool fences them after binding.
struct RawCache {
    struct Entry {
        UINT offset;
        UINT stride;
        BYTE type;
        std::shared_ptr<res::Buffer> converted;
    };
    std::uint64_t revision = 0;
    std::vector<std::byte> snapshot;
    std::vector<Entry> entries;
    UINT bytes = 0;
    void invalidate() {
        ++revision;
        entries.clear();
        snapshot.clear();
        bytes = 0;
    }
};

// Vertex or index buffer, stored by the resource layer: static buffers
// in GPU memory, MANAGED with a CPU copy, dynamic buffers as versions of the
// upload pool, SYSTEMMEM in CPU memory only.
template <class I, class Desc> class Buffer final : public ResourceBase<I> {
  public:
    Buffer(Device* device, Kind kind, std::unique_ptr<res::Buffer> data,
           const Desc& desc)
        : ResourceBase<I>(device, kind, true), data_(std::move(data)),
          desc_(desc) {}
    RawCache raw_cache;
    ~Buffer() override = default; // the resource layer defers the GPU memory
    [[nodiscard]] res::Buffer& data() { return *data_; }
    [[nodiscard]] const Desc& desc() const { return desc_; }

    D3DRESOURCETYPE STDMETHODCALLTYPE GetType() override { return desc_.Type; }
    HRESULT STDMETHODCALLTYPE Lock(UINT offset, UINT size, void** out,
                                   DWORD flags) override;
    HRESULT STDMETHODCALLTYPE Unlock() override;
    HRESULT STDMETHODCALLTYPE GetDesc(Desc* desc) override {
        if (desc == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        *desc = desc_;
        return D3D_OK;
    }

  private:
    std::unique_ptr<res::Buffer> data_;
    Desc desc_;
};
using VertexBuffer = Buffer<IDirect3DVertexBuffer9, D3DVERTEXBUFFER_DESC>;
using IndexBuffer = Buffer<IDirect3DIndexBuffer9, D3DINDEXBUFFER_DESC>;

IDirect3DBaseTexture9* base_texture(Object* o) {
    if (!o)
        return nullptr;
    if (o->kind() == Kind::texture)
        return static_cast<Texture*>(o);
    if (o->kind() == Kind::cube)
        return static_cast<CubeTexture*>(o);
    return static_cast<VolumeTexture*>(o);
}
const std::shared_ptr<Image>& texture_image(Object* o) {
    if (o->kind() == Kind::texture)
        return static_cast<Texture*>(o)->image();
    if (o->kind() == Kind::cube)
        return static_cast<CubeTexture*>(o)->image();
    return static_cast<VolumeTexture*>(o)->image();
}

template <class I> class ChildBase : public I, public Object {
  public:
    ChildBase(Device* device, Kind kind) : Object(device, kind, true) {}
    ChildBase(Device* device, Kind kind, Object::Internal internal)
        : Object(device, kind, internal) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        if (riid == kObjectId) {
            *out = static_cast<Object*>(this);
            return S_OK;
        }
        if (riid == IID_IUnknown || riid == iid_of<I>()) {
            *out = static_cast<I*>(this);
            add_ref();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add_ref(); }
    ULONG STDMETHODCALLTYPE Release() override { return release(); }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override;
};

class Declaration final : public ChildBase<IDirect3DVertexDeclaration9> {
  public:
    Declaration(Device* device, std::vector<D3DVERTEXELEMENT9> d3d9,
                std::vector<core::VertexElement> elements)
        : ChildBase(device, Kind::declaration), d3d9_(std::move(d3d9)),
          elements_(std::move(elements)) {
        convert();
    }
    Declaration(Device* device, std::vector<D3DVERTEXELEMENT9> d3d9,
                std::vector<core::VertexElement> elements,
                Object::Internal internal)
        : ChildBase(device, Kind::declaration, internal),
          d3d9_(std::move(d3d9)), elements_(std::move(elements)) {
        convert();
    }
    void convert() {
        for (auto& e : elements_) {
            streams_ = std::max<UINT>(streams_, e.stream + 1U);
            const auto& src = d3d9_[static_cast<size_t>(&e - elements_.data())];
            if (converted_vertex_type(src.Type)) {
                e.offset = 0;
                e.stream = static_cast<std::uint8_t>(17 + raw_.size());
                raw_.push_back(src);
            }
        }
    }
    [[nodiscard]] const std::vector<core::VertexElement>& elements() const {
        return elements_;
    }
    [[nodiscard]] const auto& raw() const { return raw_; }
    [[nodiscard]] UINT streams() const { return streams_; }
    HRESULT STDMETHODCALLTYPE GetDeclaration(D3DVERTEXELEMENT9* out,
                                             UINT* count) override {
        if (count == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        if (out != nullptr) {
            std::memcpy(out, d3d9_.data(),
                        d3d9_.size() * sizeof(D3DVERTEXELEMENT9));
        }
        *count = static_cast<UINT>(d3d9_.size());
        return D3D_OK;
    }

    // The declaration as created, end element included.
    [[nodiscard]] const std::vector<D3DVERTEXELEMENT9>& d3d9() const {
        return d3d9_;
    }

  private:
    std::vector<D3DVERTEXELEMENT9> raw_;
    std::vector<D3DVERTEXELEMENT9> d3d9_; // end element included
    std::vector<core::VertexElement> elements_;
    UINT streams_ = 0;
};

// What a draw needs of a program; its tokens, digest and DXIL variants.
struct ProgramData {
    std::vector<std::uint32_t> tokens;
    core::Sha256 sha256{};
    std::uint32_t constants_used = 0;
    std::uint32_t sampler_mask = 0;
    std::array<std::uint8_t, 16> sampler_types{};
    std::vector<std::pair<std::uint8_t, std::uint8_t>> inputs; // vertex
    std::map<std::uint32_t, std::vector<std::byte>> shadow_dxil;
    std::array<std::vector<std::byte>, 3> dxil;
    std::array<std::uint8_t, 3> state{}; // 0 not tried, 1 loaded, 2 refused
};

template <class I> class Shader final : public ChildBase<I> {
  public:
    Shader(Device* device, Kind kind, std::unique_ptr<ProgramData> program)
        : ChildBase<I>(device, kind), program_(std::move(program)) {}
    [[nodiscard]] ProgramData& program() { return *program_; }
    HRESULT STDMETHODCALLTYPE GetFunction(void* data, UINT* size) override {
        if (size == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        const auto bytes =
            static_cast<UINT>(program_->tokens.size() * sizeof(std::uint32_t));
        if (data != nullptr) {
            if (*size < bytes) {
                return D3DERR_INVALIDCALL;
            }
            std::memcpy(data, program_->tokens.data(), bytes);
        }
        *size = bytes;
        return D3D_OK;
    }

  private:
    std::unique_ptr<ProgramData> program_;
};
using VertexShader = Shader<IDirect3DVertexShader9>;
using PixelShader = Shader<IDirect3DPixelShader9>;

class SwapChain final : public IDirect3DSwapChain9, public Object {
  public:
    explicit SwapChain(Device* device)
        : Object(device, Kind::swap_chain, true) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        if (riid == kObjectId) {
            *out = static_cast<Object*>(this);
            return S_OK;
        }
        if (riid == IID_IUnknown || riid == IID_IDirect3DSwapChain9) {
            *out = static_cast<IDirect3DSwapChain9*>(this);
            add_ref();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add_ref(); }
    ULONG STDMETHODCALLTYPE Release() override { return release(); }
    HRESULT STDMETHODCALLTYPE Present(const RECT* source, const RECT* dest,
                                      HWND window, const RGNDATA* dirty,
                                      DWORD flags) override;
    HRESULT STDMETHODCALLTYPE GetFrontBufferData(IDirect3DSurface9*) override;
    HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT index, D3DBACKBUFFER_TYPE type,
                                            IDirect3DSurface9** out) override;
    HRESULT STDMETHODCALLTYPE
    GetRasterStatus(D3DRASTER_STATUS* status) override;
    HRESULT STDMETHODCALLTYPE GetDisplayMode(D3DDISPLAYMODE* mode) override;
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override;
    HRESULT STDMETHODCALLTYPE
    GetPresentParameters(D3DPRESENT_PARAMETERS* parameters) override;
};

// States recorded by a state block between BeginStateBlock and
// EndStateBlock (public D3D9 documentation): the values given while
// recording, by key; the objects are held by internal references. Render
// targets and the depth surface are not part of a state block.
struct StateRecord {
    std::map<DWORD, DWORD> render;
    std::map<std::pair<DWORD, DWORD>, DWORD> sampler;
    std::map<std::pair<DWORD, DWORD>, DWORD> stage;
    std::map<DWORD, Object*> textures;
    struct StreamValue {
        VertexBuffer* buffer = nullptr;
        UINT offset = 0;
        UINT stride = 0;
    };
    std::map<UINT, StreamValue> streams;
    std::map<UINT, UINT> frequencies;
    bool has_indices = false;
    IndexBuffer* indices = nullptr;
    bool has_declaration = false; // SetVertexDeclaration or SetFVF
    Declaration* declaration = nullptr;
    DWORD fvf = 0; // SetFVF when non zero
    bool has_vertex_shader = false;
    VertexShader* vertex_shader = nullptr;
    bool has_pixel_shader = false;
    PixelShader* pixel_shader = nullptr;
    std::map<UINT, std::array<float, 4>> vs_float;
    std::map<UINT, std::array<float, 4>> ps_float;
    std::map<UINT, std::array<int, 4>> vs_int;
    std::map<UINT, std::array<int, 4>> ps_int;
    std::map<UINT, BOOL> vs_bool;
    std::map<UINT, BOOL> ps_bool;
    std::optional<D3DVIEWPORT9> viewport;
    std::optional<RECT> scissor;
    std::map<DWORD, std::array<float, 4>> clip_planes;
    std::map<DWORD, D3DMATRIX> transforms;
    std::optional<D3DMATERIAL9> material;
    std::map<DWORD, D3DLIGHT9> lights;
    std::map<DWORD, BOOL> light_enabled;
};

// The state the application last set, kept on its side so that a Get
// method answers without waiting. An unknown value is read from the device,
// at rest, then kept.
template <class T> struct Known {
    T value{};
    bool known = false;
    void set(const T& v) {
        value = v;
        known = true;
    }
};
struct FrontState {
    struct Stream {
        IDirect3DVertexBuffer9* buffer = nullptr;
        UINT offset = 0;
        UINT stride = 0;
    };
    std::array<Known<IDirect3DSurface9*>, 4> targets{};
    Known<IDirect3DSurface9*> depth{};
    std::array<Known<IDirect3DBaseTexture9*>, 16> textures{};
    std::array<Known<DWORD>, 256> render{};
    std::array<std::array<Known<DWORD>, 16>, 16> samplers{};
    std::array<std::array<Known<DWORD>, 33>, 8> stages{};
    std::array<Known<Stream>, 16> streams{};
    std::array<Known<UINT>, 16> frequencies{};
    Known<IDirect3DIndexBuffer9*> indices{};
    Known<IDirect3DVertexDeclaration9*> declaration{};
    Known<DWORD> fvf{};
    Known<IDirect3DVertexShader9*> vertex_shader{};
    Known<IDirect3DPixelShader9*> pixel_shader{};
};

// IDirect3DStateBlock9 of a recorded block.
// Apply replays the recorded values through the device's Set methods;
// Capture reads the current values of the recorded or predefined keys back.
class StateBlock final : public IDirect3DStateBlock9, public Object {
  public:
    explicit StateBlock(Device* device)
        : Object(device, Kind::state_block, true) {}
    ~StateBlock() override;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        if (riid == kObjectId) {
            *out = static_cast<Object*>(this);
            return S_OK;
        }
        if (riid == IID_IUnknown || riid == IID_IDirect3DStateBlock9) {
            *out = static_cast<IDirect3DStateBlock9*>(this);
            add_ref();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return add_ref(); }
    ULONG STDMETHODCALLTYPE Release() override { return release(); }
    HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9** out) override;
    HRESULT STDMETHODCALLTYPE Capture() override;
    HRESULT STDMETHODCALLTYPE Apply() override;
    [[nodiscard]] StateRecord& record() { return record_; }
    // Every state (D3DSBT_ALL): what the application knew comes back too.
    bool whole = false;

  private:
    StateRecord record_;
    std::unique_ptr<FrontState> seen_;
};

// ---------------------------------------------------------------------------
// Device

class Query final : public ChildBase<IDirect3DQuery9> {
  public:
    Query(Device* d, D3DQUERYTYPE type)
        : ChildBase(d, Kind::query), type_(type) {}
    ~Query() override;
    D3DQUERYTYPE STDMETHODCALLTYPE GetType() override { return type_; }
    DWORD STDMETHODCALLTYPE GetDataSize() override { return sizeof(DWORD); }
    HRESULT STDMETHODCALLTYPE Issue(DWORD flags) override;
    HRESULT STDMETHODCALLTYPE GetData(void* data, DWORD size,
                                      DWORD flags) override;
    HRESULT init();
    HRESULT issue(DWORD flags);
    HRESULT read(void* data, DWORD size, DWORD flags);
    HRESULT answer(void* data, DWORD size, DWORD flags);
    void close_segment(ID3D12GraphicsCommandList* list) {
        list->EndQuery(heap_.Get(), D3D12_QUERY_TYPE_OCCLUSION, 0);
        if (segments_ < max_segments)
            list->ResolveQueryData(heap_.Get(), D3D12_QUERY_TYPE_OCCLUSION, 0,
                                   1, result_.Get(),
                                   sizeof(UINT64) * segments_++);
        else
            overflow_ = true;
    }
    void reopen(ID3D12GraphicsCommandList* list) {
        list->BeginQuery(heap_.Get(), D3D12_QUERY_TYPE_OCCLUSION, 0);
    }

  private:
    // End and resolve each segment on the list that started it. The
    // final fence covers every earlier submission on the same queue.
    static constexpr unsigned max_segments = 8192;
    unsigned segments_ = 0;
    bool overflow_ = false;
    D3DQUERYTYPE type_;
    bool open_ = false;
    std::uint64_t fence_ = 0;
    // Issue calls queued, then run, by the rendering thread.
    std::uint32_t issued_ = 0;
    std::atomic<std::uint32_t> ran_{0};
    bool flush_asked_ = false;
    ComPtr<ID3D12QueryHeap> heap_;
    ComPtr<ID3D12Resource> result_;
};

// What a whole state block captures of the front state, and gives back.
std::unique_ptr<FrontState> front_captured(Device& device);
void front_applied(Device& device, const FrontState* seen);
bool front_recording(Device& device);

class ThreadedDevice;
struct ThreadedDeviceDeleter {
    void operator()(ThreadedDevice* front) const;
};

class Device final : public IDirect3DDevice9 {
    friend class Query;
    friend class VolumeTexture;

  public:
    struct Guard {
        explicit Guard(Device* d, bool measure = true,
                       const char* from = __builtin_FUNCTION())
            : device(d), timed(measure),
              mutex(d->multithreaded_ ? &d->mutex_ : nullptr) {
            // Any method outside the rendering thread first lets
            // the queued calls end; the ones worth it are queued instead.
            if (d->queue_ && !d->queue_->on_consumer()) {
                d->settle(from);
            }
            if (mutex != nullptr) {
                mutex->lock();
            }
            counted = d->timing_;
            if (counted && d->guard_depth_++ == 0 && timed)
                QueryPerformanceCounter(&start);
        }
        ~Guard() {
            if (counted && --device->guard_depth_ == 0 && timed) {
                LARGE_INTEGER end{};
                QueryPerformanceCounter(&end);
                device->stats_.method_ticks +=
                    static_cast<std::uint64_t>(end.QuadPart - start.QuadPart);
                ++device->stats_.method_calls;
            }
            if (mutex != nullptr) {
                mutex->unlock();
            }
        }
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;
        Device* device;
        bool timed;
        bool counted = false; // the timed frame may begin or end inside a call
        LARGE_INTEGER start{};
        std::recursive_mutex* mutex;
    };

    Device(IDirect3D9* factory, UINT adapter, D3DDEVTYPE type, HWND focus,
           DWORD behavior, const DirectOptions& options)
        : factory_(factory), adapter_(adapter), type_(type), focus_(focus),
          behavior_(behavior), options_(options),
          multithreaded_((behavior & D3DCREATE_MULTITHREADED) != 0) {}
    ~Device();

    // Creation; on failure `reason` names the step.
    bool initialize(D3DPRESENT_PARAMETERS& parameters, std::string& reason);

    // Refusal after creation: counted, reported once per name.
    void refuse(const char* what, const std::string& detail = {});
    // D3D9 public contract of D3DCREATE_FPU_PRESERVE, at creation and Reset.
    void apply_fpu_contract() const;
    void log(const char* event, const std::string& detail) const {
        if (options_.log != nullptr) {
            options_.log(event, detail.c_str(), options_.log_context);
        }
    }

    void retire(std::shared_ptr<Image> image);

    // Texture and buffer access from the objects (resource layer).
    HRESULT lock_image(Image& image, UINT level, UINT face,
                       D3DLOCKED_RECT* locked, const RECT* rect, DWORD flags);
    HRESULT unlock_image(Image& image, UINT level, UINT face);
    // A refusal of the resource layer: counted under its name, D3D9 code given
    // back to the caller.
    HRESULT resource_refusal(const char* what, const res::ResError& error);
    [[nodiscard]] std::uint64_t completed() const { return core_->completed(); }
    core::CoreDevice& core() { return *core_; }
    [[nodiscard]] Surface* backbuffer_surface() const { return backbuffer_; }
    // The same objects from its creation to its end.
    [[nodiscard]] SwapChain* swap_chain() const { return swap_object_; }
    [[nodiscard]] std::uint64_t front_writes() const {
        return resources_ ? resources_->stats().front_writes : 0;
    }
    [[nodiscard]] const D3DPRESENT_PARAMETERS& parameters() const {
        return params_;
    }
    [[nodiscard]] IDirect3D9* factory() const { return factory_.Get(); }
    [[nodiscard]] UINT adapter() const { return adapter_; }
    DirectStats& stats() { return stats_; }
    HRESULT save_pipelines();
    void log_readbacks();
    void fail_next_reset() { fail_next_reset_ = true; }
    std::recursive_mutex& mutex() { return mutex_; }
    [[nodiscard]] bool multithreaded() const { return multithreaded_; }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override;
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto left = options_.references_left;
        void* const context = options_.context;
        IDirect3DDevice9* const device = shown();
        const ULONG r = --refs_;
        if (r == 0) {
            delete this;
        } else if (left != nullptr && left(device, r, context)) {
            return 0; // The host's references were the last ones.
        }
        return r;
    }

    // IDirect3DDevice9
    HRESULT STDMETHODCALLTYPE TestCooperativeLevel() override {
        Guard guard(this);
        switch (lost_) {
        case Lost::none:
            return D3D_OK;
        case Lost::not_reset:
            return D3DERR_DEVICENOTRESET;
        case Lost::removed:
            break;
        }
        return D3DERR_DEVICELOST;
    }
    UINT STDMETHODCALLTYPE GetAvailableTextureMem() override;
    HRESULT STDMETHODCALLTYPE EvictManagedResources() override {
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDirect3D(IDirect3D9** out) override {
        if (out == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        *out = factory_.Get();
        (*out)->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDeviceCaps(D3DCAPS9* caps) override;
    HRESULT STDMETHODCALLTYPE GetDisplayMode(UINT swap,
                                             D3DDISPLAYMODE* mode) override;
    HRESULT STDMETHODCALLTYPE
    GetCreationParameters(D3DDEVICE_CREATION_PARAMETERS* out) override {
        if (out == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        *out = {adapter_, type_, focus_, behavior_};
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetCursorProperties(UINT, UINT,
                                                  IDirect3DSurface9*) override {
        return D3D_OK; // hardware cursor ignored (declared)
    }
    void STDMETHODCALLTYPE SetCursorPosition(int, int, DWORD) override {}
    BOOL STDMETHODCALLTYPE ShowCursor(BOOL show) override {
        Guard guard(this);
        return std::exchange(cursor_shown_, show);
    }
    HRESULT STDMETHODCALLTYPE CreateAdditionalSwapChain(
        D3DPRESENT_PARAMETERS*, IDirect3DSwapChain9**) override {
        refuse("CreateAdditionalSwapChain");
        return D3DERR_NOTAVAILABLE;
    }
    HRESULT STDMETHODCALLTYPE GetSwapChain(UINT index,
                                           IDirect3DSwapChain9** out) override {
        Guard guard(this);
        if (out == nullptr || index != 0) {
            return D3DERR_INVALIDCALL;
        }
        *out = swap_object_;
        (*out)->AddRef();
        return D3D_OK;
    }
    UINT STDMETHODCALLTYPE GetNumberOfSwapChains() override { return 1; }
    HRESULT STDMETHODCALLTYPE Reset(D3DPRESENT_PARAMETERS* parameters) override;
    HRESULT check_reset(D3DPRESENT_PARAMETERS* parameters);
    HRESULT reset_device(D3DPRESENT_PARAMETERS* parameters);
    HRESULT STDMETHODCALLTYPE Present(const RECT* source, const RECT* dest,
                                      HWND window,
                                      const RGNDATA* dirty) override;
    HRESULT STDMETHODCALLTYPE GetBackBuffer(UINT swap, UINT index,
                                            D3DBACKBUFFER_TYPE type,
                                            IDirect3DSurface9** out) override {
        Guard guard(this);
        if (out == nullptr || swap != 0 || index != 0 ||
            type != D3DBACKBUFFER_TYPE_MONO) {
            return D3DERR_INVALIDCALL;
        }
        *out = backbuffer_;
        (*out)->AddRef();
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE
    GetRasterStatus(UINT, D3DRASTER_STATUS* status) override {
        if (status == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        *status = {FALSE, 0};
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetDialogBoxMode(BOOL) override { return D3D_OK; }
    void STDMETHODCALLTYPE SetGammaRamp(UINT, DWORD,
                                        const D3DGAMMARAMP* ramp) override {
        Guard guard(this);
        if (ramp != nullptr) {
            set_gamma(*ramp);
        }
    }
    void STDMETHODCALLTYPE GetGammaRamp(UINT, D3DGAMMARAMP* ramp) override {
        Guard guard(this);
        if (ramp != nullptr) {
            *ramp = gamma_;
        }
    }
    HRESULT STDMETHODCALLTYPE CreateTexture(UINT width, UINT height,
                                            UINT levels, DWORD usage,
                                            D3DFORMAT format, D3DPOOL pool,
                                            IDirect3DTexture9** out,
                                            HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateVolumeTexture(UINT, UINT, UINT, UINT, DWORD,
                                                  D3DFORMAT, D3DPOOL,
                                                  IDirect3DVolumeTexture9**,
                                                  HANDLE*) override;
    HRESULT STDMETHODCALLTYPE CreateCubeTexture(UINT edge, UINT levels,
                                                DWORD usage, D3DFORMAT format,
                                                D3DPOOL pool,
                                                IDirect3DCubeTexture9** out,
                                                HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateVertexBuffer(UINT length, DWORD usage,
                                                 DWORD fvf, D3DPOOL pool,
                                                 IDirect3DVertexBuffer9** out,
                                                 HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateIndexBuffer(UINT length, DWORD usage,
                                                D3DFORMAT format, D3DPOOL pool,
                                                IDirect3DIndexBuffer9** out,
                                                HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateRenderTarget(
        UINT width, UINT height, D3DFORMAT format,
        D3DMULTISAMPLE_TYPE multisample, DWORD quality, BOOL lockable,
        IDirect3DSurface9** out, HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE CreateDepthStencilSurface(
        UINT width, UINT height, D3DFORMAT format,
        D3DMULTISAMPLE_TYPE multisample, DWORD quality, BOOL discard,
        IDirect3DSurface9** out, HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE UpdateSurface(IDirect3DSurface9* source,
                                            const RECT* rect,
                                            IDirect3DSurface9* dest,
                                            const POINT* point) override;
    HRESULT STDMETHODCALLTYPE UpdateTexture(
        IDirect3DBaseTexture9* source, IDirect3DBaseTexture9* dest) override;
    HRESULT STDMETHODCALLTYPE GetRenderTargetData(
        IDirect3DSurface9* target, IDirect3DSurface9* dest) override;
    HRESULT STDMETHODCALLTYPE GetFrontBufferData(UINT,
                                                 IDirect3DSurface9*) override {
        refuse("GetFrontBufferData");
        return D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE StretchRect(IDirect3DSurface9* source,
                                          const RECT* source_rect,
                                          IDirect3DSurface9* dest,
                                          const RECT* dest_rect,
                                          D3DTEXTUREFILTERTYPE filter) override;
    HRESULT STDMETHODCALLTYPE ColorFill(IDirect3DSurface9* surface,
                                        const RECT* rect,
                                        D3DCOLOR colour) override;
    HRESULT STDMETHODCALLTYPE CreateOffscreenPlainSurface(
        UINT width, UINT height, D3DFORMAT format, D3DPOOL pool,
        IDirect3DSurface9** out, HANDLE* shared) override;
    HRESULT STDMETHODCALLTYPE
    SetRenderTarget(DWORD index, IDirect3DSurface9* surface) override;
    HRESULT STDMETHODCALLTYPE GetRenderTarget(DWORD index,
                                              IDirect3DSurface9** out) override;
    HRESULT STDMETHODCALLTYPE
    SetDepthStencilSurface(IDirect3DSurface9* surface) override;
    HRESULT STDMETHODCALLTYPE
    GetDepthStencilSurface(IDirect3DSurface9** out) override;
    HRESULT STDMETHODCALLTYPE BeginScene() override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE EndScene() override { return D3D_OK; }
    HRESULT STDMETHODCALLTYPE Clear(DWORD count, const D3DRECT* rects,
                                    DWORD flags, D3DCOLOR colour, float z,
                                    DWORD stencil) override;
    HRESULT STDMETHODCALLTYPE SetTransform(D3DTRANSFORMSTATETYPE state,
                                           const D3DMATRIX* matrix) override {
        Guard guard(this);
        if (matrix == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        if (recording_ != nullptr) {
            recording_->record().transforms[static_cast<DWORD>(state)] =
                *matrix;
            return D3D_OK;
        }
        transforms_[static_cast<std::uint32_t>(state)] = *matrix;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTransform(D3DTRANSFORMSTATETYPE state,
                                           D3DMATRIX* matrix) override {
        Guard guard(this);
        if (matrix == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        const auto it = transforms_.find(static_cast<std::uint32_t>(state));
        if (it != transforms_.end()) {
            *matrix = it->second;
        } else {
            *matrix = {};
            matrix->_11 = matrix->_22 = matrix->_33 = matrix->_44 = 1.0F;
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE MultiplyTransform(D3DTRANSFORMSTATETYPE,
                                                const D3DMATRIX*) override {
        refuse("MultiplyTransform");
        return D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE
    SetViewport(const D3DVIEWPORT9* viewport) override;
    HRESULT STDMETHODCALLTYPE GetViewport(D3DVIEWPORT9* viewport) override {
        Guard guard(this);
        if (viewport == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        *viewport = viewport_;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE
    SetMaterial(const D3DMATERIAL9* material) override {
        Guard guard(this);
        if (material == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        if (recording_ != nullptr) {
            recording_->record().material = *material;
            return D3D_OK;
        }
        material_ = *material;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetMaterial(D3DMATERIAL9* material) override {
        Guard guard(this);
        if (material == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        *material = material_;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetLight(DWORD index,
                                       const D3DLIGHT9* light) override {
        Guard guard(this);
        if (light == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        if (recording_ != nullptr) {
            recording_->record().lights[index] = *light;
            return D3D_OK;
        }
        lights_[index] = *light;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetLight(DWORD index, D3DLIGHT9* light) override {
        Guard guard(this);
        const auto it = lights_.find(index);
        if (light == nullptr || it == lights_.end()) {
            return D3DERR_INVALIDCALL;
        }
        *light = it->second;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE LightEnable(DWORD index, BOOL enable) override {
        Guard guard(this);
        if (recording_ != nullptr) {
            recording_->record().light_enabled[index] = enable;
            return D3D_OK;
        }
        light_enabled_[index] = enable;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetLightEnable(DWORD index,
                                             BOOL* enable) override {
        Guard guard(this);
        if (enable == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        const auto it = light_enabled_.find(index);
        *enable = it != light_enabled_.end() ? it->second : FALSE;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetClipPlane(DWORD index,
                                           const float* plane) override {
        Guard guard(this);
        if (plane == nullptr || index >= 6) {
            return D3DERR_INVALIDCALL;
        }
        if (recording_ != nullptr) {
            auto& slot = recording_->record().clip_planes[index];
            std::memcpy(slot.data(), plane, 4 * sizeof(float));
            return D3D_OK;
        }
        std::memcpy(clip_planes_[index].data(), plane, 4 * sizeof(float));
        fixed_dirty_ = true;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetClipPlane(DWORD index, float* plane) override {
        Guard guard(this);
        if (plane == nullptr || index >= 6) {
            return D3DERR_INVALIDCALL;
        }
        std::memcpy(plane, clip_planes_[index].data(), 4 * sizeof(float));
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetRenderState(D3DRENDERSTATETYPE state,
                                             DWORD value) override;
    HRESULT STDMETHODCALLTYPE GetRenderState(D3DRENDERSTATETYPE state,
                                             DWORD* value) override {
        Guard guard(this);
        if (value == nullptr ||
            static_cast<std::size_t>(state) >= kRenderStateCount) {
            return D3DERR_INVALIDCALL;
        }
        *value = rs_.values[static_cast<std::size_t>(state)];
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateStateBlock(D3DSTATEBLOCKTYPE,
                                               IDirect3DStateBlock9**) override;
    HRESULT STDMETHODCALLTYPE BeginStateBlock() override {
        Guard guard(this);
        if (recording_ != nullptr) {
            return D3DERR_INVALIDCALL;
        }
        try {
            recording_ = new StateBlock(this);
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        }
        ++stats_.state_blocks;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE
    EndStateBlock(IDirect3DStateBlock9** out) override {
        Guard guard(this);
        if (out == nullptr || recording_ == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        *out = std::exchange(recording_, nullptr); // its reference goes out
        return D3D_OK;
    }
    // The device's side of IDirect3DStateBlock9::Apply and Capture.
    HRESULT apply_record(const StateRecord& r);
    HRESULT capture_record(StateRecord& r);
    HRESULT STDMETHODCALLTYPE SetClipStatus(const D3DCLIPSTATUS9*) override {
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetClipStatus(D3DCLIPSTATUS9* status) override {
        if (status == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        *status = {};
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTexture(DWORD stage,
                                         IDirect3DBaseTexture9** out) override;
    HRESULT STDMETHODCALLTYPE
    SetTexture(DWORD stage, IDirect3DBaseTexture9* texture) override;
    HRESULT STDMETHODCALLTYPE GetTextureStageState(
        DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD* value) override {
        Guard guard(this);
        if (value == nullptr || stage >= 8 || type >= 33) {
            return D3DERR_INVALIDCALL;
        }
        *value = stage_states_[stage][type];
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetTextureStageState(
        DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD value) override {
        Guard guard(this);
        // Fixed-function texture stages: stored, unused by programs.
        if (stage >= 8 || type >= 33) {
            return D3DERR_INVALIDCALL;
        }
        if (recording_ != nullptr) {
            recording_->record().stage[{stage, static_cast<DWORD>(type)}] =
                value;
            return D3D_OK;
        }
        stage_states_[stage][type] = value;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSamplerState(DWORD sampler,
                                              D3DSAMPLERSTATETYPE type,
                                              DWORD* value) override {
        Guard guard(this);
        if (value == nullptr || sampler >= 16 ||
            static_cast<std::size_t>(type) >= kSamplerStateCount) {
            return D3DERR_INVALIDCALL;
        }
        *value = samplers_[sampler].values[type];
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSamplerState(DWORD sampler,
                                              D3DSAMPLERSTATETYPE type,
                                              DWORD value) override;
    HRESULT STDMETHODCALLTYPE ValidateDevice(DWORD* passes) override {
        if (passes != nullptr) {
            *passes = 1;
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetPaletteEntries(UINT,
                                                const PALETTEENTRY*) override {
        refuse("SetPaletteEntries");
        return D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE GetPaletteEntries(UINT, PALETTEENTRY*) override {
        return D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE SetCurrentTexturePalette(UINT) override {
        refuse("SetCurrentTexturePalette");
        return D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentTexturePalette(UINT*) override {
        return D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE SetScissorRect(const RECT* rect) override {
        Guard guard(this);
        if (rect == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        if (recording_ != nullptr) {
            recording_->record().scissor = *rect;
            return D3D_OK;
        }
        scissor_ = *rect;
        viewport_dirty_ = true;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetScissorRect(RECT* rect) override {
        Guard guard(this);
        if (rect == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        *rect = scissor_;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSoftwareVertexProcessing(BOOL) override {
        return D3D_OK;
    }
    BOOL STDMETHODCALLTYPE GetSoftwareVertexProcessing() override {
        return FALSE;
    }
    HRESULT STDMETHODCALLTYPE SetNPatchMode(float segments) override {
        if (segments != 0.0F) {
            refuse("SetNPatchMode");
        }
        return D3D_OK;
    }
    float STDMETHODCALLTYPE GetNPatchMode() override { return 0.0F; }
    HRESULT STDMETHODCALLTYPE DrawPrimitive(D3DPRIMITIVETYPE type, UINT start,
                                            UINT primitives) override;
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitive(D3DPRIMITIVETYPE type,
                                                   INT base_vertex,
                                                   UINT min_index,
                                                   UINT vertices, UINT start,
                                                   UINT primitives) override;
    HRESULT STDMETHODCALLTYPE DrawPrimitiveUP(D3DPRIMITIVETYPE type,
                                              UINT primitives, const void* data,
                                              UINT stride) override;
    HRESULT STDMETHODCALLTYPE DrawIndexedPrimitiveUP(
        D3DPRIMITIVETYPE type, UINT min_index, UINT vertices, UINT primitives,
        const void* indices, D3DFORMAT index_format, const void* data,
        UINT stride) override;
    HRESULT STDMETHODCALLTYPE ProcessVertices(UINT, UINT, UINT,
                                              IDirect3DVertexBuffer9*,
                                              IDirect3DVertexDeclaration9*,
                                              DWORD) override {
        refuse("ProcessVertices");
        return D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE
    CreateVertexDeclaration(const D3DVERTEXELEMENT9* elements,
                            IDirect3DVertexDeclaration9** out) override;
    HRESULT STDMETHODCALLTYPE
    SetVertexDeclaration(IDirect3DVertexDeclaration9* declaration) override;
    HRESULT STDMETHODCALLTYPE
    GetVertexDeclaration(IDirect3DVertexDeclaration9** out) override {
        Guard guard(this);
        if (out == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        *out = declaration_;
        if (*out != nullptr) {
            (*out)->AddRef();
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFVF(DWORD fvf) override;
    HRESULT STDMETHODCALLTYPE GetFVF(DWORD* fvf) override {
        Guard guard(this);
        if (fvf == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        *fvf = fvf_;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE CreateVertexShader(
        const DWORD* function, IDirect3DVertexShader9** out) override;
    HRESULT STDMETHODCALLTYPE
    SetVertexShader(IDirect3DVertexShader9* shader) override;
    HRESULT STDMETHODCALLTYPE
    GetVertexShader(IDirect3DVertexShader9** out) override {
        Guard guard(this);
        if (out == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        *out = vertex_shader_;
        if (*out != nullptr) {
            (*out)->AddRef();
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantF(UINT start,
                                                       const float* data,
                                                       UINT count) override {
        Guard guard(this);
        if (recording_ != nullptr) {
            return record_floats(recording_->record().vs_float,
                                 vs_constants_.registers(), start, data, count);
        }
        return vs_constants_.set(start, data, count) ? D3D_OK
                                                     : D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantF(UINT start, float* data,
                                                       UINT count) override {
        Guard guard(this);
        return read_constants(vs_constants_, start, data, count);
    }
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantI(UINT start,
                                                       const int* data,
                                                       UINT count) override {
        Guard guard(this);
        if (recording_ != nullptr) {
            return record_values(recording_->record().vs_int, start, data,
                                 count);
        }
        return store(vs_ints_, start, data, count, 4);
    }
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantI(UINT start, int* data,
                                                       UINT count) override {
        Guard guard(this);
        return load(vs_ints_, start, data, count, 4);
    }
    HRESULT STDMETHODCALLTYPE SetVertexShaderConstantB(UINT start,
                                                       const BOOL* data,
                                                       UINT count) override {
        Guard guard(this);
        if (recording_ != nullptr) {
            return record_values(recording_->record().vs_bool, start, data,
                                 count);
        }
        return store(vs_bools_, start, data, count, 1);
    }
    HRESULT STDMETHODCALLTYPE GetVertexShaderConstantB(UINT start, BOOL* data,
                                                       UINT count) override {
        Guard guard(this);
        return load(vs_bools_, start, data, count, 1);
    }
    HRESULT STDMETHODCALLTYPE SetStreamSource(UINT stream,
                                              IDirect3DVertexBuffer9* buffer,
                                              UINT offset,
                                              UINT stride) override;
    HRESULT STDMETHODCALLTYPE GetStreamSource(UINT stream,
                                              IDirect3DVertexBuffer9** buffer,
                                              UINT* offset,
                                              UINT* stride) override;
    HRESULT STDMETHODCALLTYPE SetStreamSourceFreq(UINT stream,
                                                  UINT setting) override {
        Guard guard(this);
        if (stream >= 16 ||
            (setting != 1 &&
             !(stream == 0 &&
               (setting & 0xc0000000U) == D3DSTREAMSOURCE_INDEXEDDATA &&
               (setting & 0x3fffffffU)) &&
             !(stream != 0 &&
               setting == (D3DSTREAMSOURCE_INSTANCEDATA | 1U)))) {
            refuse("SetStreamSourceFreq",
                   std::format("stream={} setting={:#x}", stream, setting));
            return D3DERR_INVALIDCALL;
        }
        if (recording_ != nullptr) {
            recording_->record().frequencies[stream] = setting;
            return D3D_OK;
        }
        if (streams_[stream].frequency != setting)
            pso_dirty_ = true;
        streams_[stream].frequency = setting;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStreamSourceFreq(UINT stream,
                                                  UINT* setting) override {
        Guard guard(this);
        if (stream >= 16 || setting == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        *setting = streams_[stream].frequency;
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE
    SetIndices(IDirect3DIndexBuffer9* buffer) override;
    HRESULT STDMETHODCALLTYPE GetIndices(IDirect3DIndexBuffer9** out) override {
        Guard guard(this);
        if (out == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        *out = indices_;
        if (*out != nullptr) {
            (*out)->AddRef();
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE CreatePixelShader(
        const DWORD* function, IDirect3DPixelShader9** out) override;
    HRESULT STDMETHODCALLTYPE
    SetPixelShader(IDirect3DPixelShader9* shader) override;
    HRESULT STDMETHODCALLTYPE
    GetPixelShader(IDirect3DPixelShader9** out) override {
        Guard guard(this);
        if (out == nullptr) {
            return D3DERR_INVALIDCALL;
        }
        *out = pixel_shader_;
        if (*out != nullptr) {
            (*out)->AddRef();
        }
        return D3D_OK;
    }
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantF(UINT start,
                                                      const float* data,
                                                      UINT count) override {
        Guard guard(this);
        if (recording_ != nullptr) {
            return record_floats(recording_->record().ps_float,
                                 ps_constants_.registers(), start, data, count);
        }
        return ps_constants_.set(start, data, count) ? D3D_OK
                                                     : D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantF(UINT start, float* data,
                                                      UINT count) override {
        Guard guard(this);
        return read_constants(ps_constants_, start, data, count);
    }
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantI(UINT start,
                                                      const int* data,
                                                      UINT count) override {
        Guard guard(this);
        if (recording_ != nullptr) {
            return record_values(recording_->record().ps_int, start, data,
                                 count);
        }
        return store(ps_ints_, start, data, count, 4);
    }
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantI(UINT start, int* data,
                                                      UINT count) override {
        Guard guard(this);
        return load(ps_ints_, start, data, count, 4);
    }
    HRESULT STDMETHODCALLTYPE SetPixelShaderConstantB(UINT start,
                                                      const BOOL* data,
                                                      UINT count) override {
        Guard guard(this);
        if (recording_ != nullptr) {
            return record_values(recording_->record().ps_bool, start, data,
                                 count);
        }
        return store(ps_bools_, start, data, count, 1);
    }
    HRESULT STDMETHODCALLTYPE GetPixelShaderConstantB(UINT start, BOOL* data,
                                                      UINT count) override {
        Guard guard(this);
        return load(ps_bools_, start, data, count, 1);
    }
    HRESULT STDMETHODCALLTYPE DrawRectPatch(UINT, const float*,
                                            const D3DRECTPATCH_INFO*) override {
        refuse("DrawRectPatch");
        return D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE DrawTriPatch(UINT, const float*,
                                           const D3DTRIPATCH_INFO*) override {
        refuse("DrawTriPatch");
        return D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE DeletePatch(UINT) override {
        return D3DERR_INVALIDCALL;
    }
    HRESULT STDMETHODCALLTYPE CreateQuery(D3DQUERYTYPE type,
                                          IDirect3DQuery9** out) override;

    // The rendering on a thread of its own. The application then
    // holds `front_`, which queues the frequent calls for this device.
    bool start_rendering_thread();
    [[nodiscard]] IDirect3DDevice9* shown();
    [[nodiscard]] CallQueue* queue() const {
        return queue_ && !queue_->on_consumer() ? queue_.get() : nullptr;
    }
    void settle(const char* from);
    void present_queued();
    [[nodiscard]] const DirectOptions& options() const { return options_; }
    [[nodiscard]] bool usable() const { return lost_ == Lost::none; }
    [[nodiscard]] bool recording() const { return recording_ != nullptr; }

    // Shared by the device and its swap chain.
    HRESULT present_frame(const RECT* source, const RECT* dest, HWND window,
                          const RGNDATA* dirty);

  private:
    // Device loss of the D3D9 contract: after a failed Reset the device
    // waits for another Reset (D3DERR_DEVICENOTRESET); after the removal of
    // the D3D12 device nothing brings it back (D3DERR_DEVICELOST). While
    // lost, Clear, the draws and the copies do nothing and succeed, as in
    // D3D9; Present and GetRenderTargetData give D3DERR_DEVICELOST.
    enum class Lost : std::uint8_t { none, not_reset, removed };
    struct PresentOutcome {
        bool shown = false; // S_OK, not occluded
        bool first = false;
    };
    HRESULT present_locked(const RECT* source, const RECT* dest, HWND window,
                           const RGNDATA* dirty, PresentOutcome& outcome);
    // Marks the device removed when D3D12 says so (after a failed submit,
    // present or command list).
    void note_removal();
    struct Stream {
        VertexBuffer* buffer = nullptr;
        UINT offset = 0;
        UINT stride = 0;
        UINT frequency = 1;
    };
    struct Retired {
        std::uint64_t fence = 0;
        std::shared_ptr<Image> image;
        ComPtr<ID3D12Resource> resource;
        ComPtr<ID3D12QueryHeap> query;
    };
    // Command list of the device lent to the resource layer: it records its
    // barriers and copies in it, in call order with the draws, and submits
    // it when its upload ring is full or for a read back.
    class Port final : public res::CommandPort {
      public:
        explicit Port(Device& device) : device_(device) {}
        [[nodiscard]] ID3D12GraphicsCommandList* list() override;
        [[nodiscard]] core::CoreResult<std::uint64_t> submit() override;

      private:
        Device& device_;
    };

    template <class T>
    static HRESULT store(std::vector<T>& out, UINT start, const T* data,
                         UINT count, UINT width) {
        if (data == nullptr && count != 0) {
            return D3DERR_INVALIDCALL;
        }
        const std::size_t end =
            (static_cast<std::size_t>(start) + count) * width;
        if (end > 4096) {
            return D3DERR_INVALIDCALL;
        }
        if (out.size() < end) {
            out.resize(end);
        }
        std::copy_n(data, static_cast<std::size_t>(count) * width,
                    out.begin() + static_cast<std::ptrdiff_t>(start) * width);
        return D3D_OK;
    }
    // Shader constants written into a recorded block (same bounds as the
    // device's own).
    static HRESULT record_floats(std::map<UINT, std::array<float, 4>>& out,
                                 std::uint32_t registers, UINT start,
                                 const float* data, UINT count) {
        if ((data == nullptr && count != 0) ||
            static_cast<std::uint64_t>(start) + count > registers) {
            return D3DERR_INVALIDCALL;
        }
        for (UINT i = 0; i < count; ++i) {
            std::memcpy(out[start + i].data(), data + 4 * i, 16);
        }
        return D3D_OK;
    }
    static HRESULT record_values(std::map<UINT, std::array<int, 4>>& out,
                                 UINT start, const int* data, UINT count) {
        if ((data == nullptr && count != 0) ||
            (static_cast<std::size_t>(start) + count) * 4 > 4096) {
            return D3DERR_INVALIDCALL;
        }
        for (UINT i = 0; i < count; ++i) {
            std::memcpy(out[start + i].data(), data + 4 * i, 16);
        }
        return D3D_OK;
    }
    static HRESULT record_values(std::map<UINT, BOOL>& out, UINT start,
                                 const BOOL* data, UINT count) {
        if ((data == nullptr && count != 0) ||
            static_cast<std::size_t>(start) + count > 4096) {
            return D3DERR_INVALIDCALL;
        }
        for (UINT i = 0; i < count; ++i) {
            out[start + i] = data[i];
        }
        return D3D_OK;
    }
    template <class T>
    static HRESULT load(const std::vector<T>& in, UINT start, T* data,
                        UINT count, UINT width) {
        if (data == nullptr && count != 0) {
            return D3DERR_INVALIDCALL;
        }
        for (std::size_t i = 0; i < static_cast<std::size_t>(count) * width;
             ++i) {
            const std::size_t at = static_cast<std::size_t>(start) * width + i;
            data[i] = at < in.size() ? in[at] : T{};
        }
        return D3D_OK;
    }
    static HRESULT read_constants(const core::ConstantShadow& shadow,
                                  UINT start, float* data, UINT count) {
        if (data == nullptr ||
            static_cast<std::uint64_t>(start) + count > shadow.registers()) {
            return D3DERR_INVALIDCALL;
        }
        const auto bytes = shadow.bytes(start + count);
        std::memcpy(data, bytes.data() + static_cast<std::size_t>(start) * 16,
                    static_cast<std::size_t>(count) * 16);
        return D3D_OK;
    }

    // One line every kCadenceFrames presentations: mean and longest interval
    // between two Present calls, draws per frame.
    void cadence(LARGE_INTEGER entry);
    bool create_backbuffers(std::string& reason);
    bool create_auto_depth(std::string& reason);
    void reset_state();
    bool begin_list();
    bool flush(bool wait);
    // Submits the open list (barriers of the resource layer first); `notify`
    // tells the layer (every submission but its own through Port).
    std::optional<std::uint64_t> submit_list(bool notify);
    void retire_completed();
    [[nodiscard]] std::uint64_t pending() const { return core_->pending(); }
    // Texture or surface through the resource layer; null when refused
    // (counted, `hr` the D3D9 code).
    std::shared_ptr<Image> make_image(const res::TextureDesc& desc,
                                      const char* what, HRESULT& hr);
    D3D12_CPU_DESCRIPTOR_HANDLE target_view(Image& image, UINT sub,
                                            bool srgb = false);
    D3D12_CPU_DESCRIPTOR_HANDLE shader_view(Image& image, bool srgb);
    // Queues the barriers bringing a subresource (or all of them) of an
    // image to `state`; false when the resource layer refused (counted).
    bool transition(Image& image, UINT sub, D3D12_RESOURCE_STATES state);
    // Records the queued barriers: before any GPU work that needs them.
    void barriers_now();
    // States of textures may have changed outside a draw (copy, clear,
    // target, upload): the next draw checks its textures again.
    void touch_states() { textures_dirty_ = true; }
    [[nodiscard]] bool bound_as_target(const Image& image) const;
    // Vertex and index buffers of a draw (resource layer); false when refused.
    bool bind_streams(bool indexed);
    void unbind_all();
    HRESULT copy_level(Image& source, UINT source_level, UINT source_face,
                       Image& dest, UINT dest_level, UINT dest_face,
                       const char* what);
    HRESULT stretch_draw(Image& si, UINT level, UINT ssub, const RECT& sr,
                         Image& di, UINT dsub, const RECT& dr,
                         StretchFilter filter, float gamma = 1.0F);
    std::shared_ptr<Image> blit_temp(D3DFORMAT format, UINT width, UINT height);
    [[nodiscard]] FrameCounters census_totals() const;
    void census_frame(double interval_us);
    // Copy of the presented image when the host asked for one:
    // recorded before the presentation, handed over once its fence passed.
    void capture_if_requested(Image& shown);
    void finish_capture(std::uint64_t fence);
    Image& resolve(const Surface& surface) const {
        return surface.backbuffer() ? *back_[swap_->current_index()]
                                    : *surface.image();
    }
    std::expected<core::UploadSpan, std::string>
    upload_alloc(std::uint64_t size, std::uint64_t alignment,
                 bool flush_allowed);
    bool room_for_draw(std::uint64_t extra);
    struct Converted {
        using Row = std::array<float, 4>;
        std::vector<Row> values;
        std::array<D3D12_VERTEX_BUFFER_VIEW, 15> views;
        std::array<std::shared_ptr<res::Buffer>, 15> pins;
        std::size_t pinned = 0; // pins in use
    };
    // The one set of converted inputs, emptied after each draw: its arrays
    // are not built again thousands of times per frame.
    struct ConvertedUse {
        explicit ConvertedUse(Converted& c) : converted(c) {}
        ~ConvertedUse() {
            // A large draw does not keep its memory in a 32-bit process.
            if (converted.values.capacity() > 65536) {
                converted.values = {};
            }
            converted.values.clear();
            while (converted.pinned != 0) {
                converted.pins[--converted.pinned].reset();
            }
        }
        ConvertedUse(const ConvertedUse&) = delete;
        ConvertedUse& operator=(const ConvertedUse&) = delete;
        Converted& converted;
    };
    std::shared_ptr<res::Buffer> raw_stream(VertexBuffer& vb, UINT offset,
                                            UINT stride, BYTE type, UINT bytes);
    bool raw_inputs(Converted& converted, const void* up = nullptr,
                    UINT first = 0, UINT rows = 0, UINT stride = 0);
    bool bind_targets();
    // D3D9 accepts a depth surface larger than the colour target; D3D12
    // wants equal sizes. A depth of another size is bound only while the
    // depth or stencil test is on (new policy).
    [[nodiscard]] bool want_depth() const;
    void viewport_to_target();
    std::expected<void, std::string> prepare_draw(const DrawShape& shape,
                                                  Converted& converted);
    [[nodiscard]] D3DMATRIX transform(D3DTRANSFORMSTATETYPE state) const;
    bool compile_fixed_programs();
    bool load_variant(ProgramData& program, core::ProgramVariant variant,
                      bool vertex);
    HRESULT create_shader(const DWORD* function, bool vertex, void** out);
    std::uint64_t sampler_key(std::uint32_t mask);
    HRESULT readback(Image& source, UINT sub, Image& dest, UINT dest_sub);

    std::atomic<ULONG> refs_{1};
    ComPtr<IDirect3D9> factory_;
    UINT adapter_;
    D3DDEVTYPE type_;
    HWND focus_;
    DWORD behavior_;
    DirectOptions options_;
    bool multithreaded_;
    std::recursive_mutex mutex_;
    D3DPRESENT_PARAMETERS params_{};
    HWND window_ = nullptr;
    UINT sync_interval_ = 1;

    std::unique_ptr<core::CoreDevice> core_;
    core::RootSignature root_;
    std::unique_ptr<core::CommandRing> commands_;
    ID3D12GraphicsCommandList* list_ = nullptr;
    // Resources; declared before every holder of an Image so
    // that it outlives them.
    std::unique_ptr<Port> port_;
    std::unique_ptr<res::ResourceManager> resources_;
    bool in_port_submit_ = false;
    std::uint64_t own_barriers_ = 0;
    // State block being recorded (between BeginStateBlock and
    // EndStateBlock): the Set methods write into it instead of the device.
    StateBlock* recording_ = nullptr;
    std::vector<std::shared_ptr<Image>> blit_temps_;
    bool bound_srgb_ = false;
    ComPtr<ID3D12Resource> capture_buffer_;
    UINT64 capture_bytes_ = 0;
    UINT capture_width_ = 0;
    UINT capture_height_ = 0;
    UINT capture_pitch_ = 0;
    bool capture_pending_ = false;
    // StretchRect drawn (scaled, converting, or resolved then scaled).
    std::unique_ptr<BlitPipelines> blit_;
    // Native census of 256 frames and GPU time of the frame.
    std::unique_ptr<FrameCensus> census_;
    std::unique_ptr<core::UploadRing> upload_;
    std::unique_ptr<core::PsoCache> pso_cache_;
    bool warm_started_ = false;
    bool warm_logged_ = false;
    struct NameHash {
        std::size_t operator()(const core::PsoName& n) const {
            return static_cast<std::size_t>(n.low ^ (n.high * 31));
        }
    };
    std::unordered_map<core::PsoName, ComPtr<ID3D12PipelineState>, NameHash>
        pipelines_;
    std::unique_ptr<core::DirectSwapChain> swap_;
    DescriptorPool rtv_pool_;
    DescriptorPool dsv_pool_;
    DescriptorPool srv_pool_;
    ComPtr<ID3D12DescriptorHeap> gpu_srv_heap_;
    ComPtr<ID3D12DescriptorHeap> gpu_sampler_heap_;
    UINT srv_increment_ = 0;
    UINT sampler_increment_ = 0;
    core::FencedRing srv_ring_{kGpuSrvCount};
    std::uint64_t open_srv_ = 0;
    std::uint64_t open_upload_ = 0;
    std::unordered_map<std::uint64_t, UINT> sampler_blocks_;
    std::vector<std::array<D3D12_SAMPLER_DESC, 16>> sampler_contents_;
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 3> null_srv_{};
    ComPtr<ID3D12Resource> zero_buffer_;

    std::array<std::shared_ptr<Image>, core::DirectSwapChain::kMaxBuffers>
        back_;
    Surface* backbuffer_ = nullptr; // internal reference
    Surface* auto_depth_ = nullptr; // internal reference
    SwapChain* swap_object_ = nullptr;

    RenderStates rs_;
    std::array<SamplerStates, 16> samplers_;
    std::array<std::array<DWORD, 33>, 8> stage_states_{};
    std::array<Object*, 16> textures_{};
    std::array<Surface*, 4> targets_{};
    Surface* depth_ = nullptr;
    std::array<Stream, 16> streams_{};
    IndexBuffer* indices_ = nullptr;
    Declaration* declaration_ = nullptr;
    DWORD fvf_ = 0;
    std::unordered_map<DWORD, Declaration*> fvf_declarations_; // internal
    VertexShader* vertex_shader_ = nullptr;
    PixelShader* pixel_shader_ = nullptr;
    core::ConstantShadow vs_constants_{256};
    core::ConstantShadow ps_constants_{224};
    std::vector<int> vs_ints_, ps_ints_;
    std::vector<BOOL> vs_bools_, ps_bools_;
    D3DVIEWPORT9 viewport_{};
    RECT scissor_{};
    std::array<std::array<float, 4>, 6> clip_planes_{};
    std::map<std::uint32_t, D3DMATRIX> transforms_;
    D3DMATERIAL9 material_{};
    std::map<DWORD, D3DLIGHT9> lights_;
    std::map<DWORD, BOOL> light_enabled_;
    // The ramp of the game, neutral at first, and its curve, applied to the
    // image just before its presentation.
    void set_gamma(const D3DGAMMARAMP& ramp);
    static D3DGAMMARAMP neutral_ramp() {
        D3DGAMMARAMP r{};
        for (WORD i = 0; i < 256; ++i) {
            r.red[i] = r.green[i] = r.blue[i] = static_cast<WORD>(i * 257);
        }
        return r;
    }
    D3DGAMMARAMP gamma_ = neutral_ramp();
    float gamma_exponent_ = 1.0F;
    BOOL cursor_shown_ = FALSE;

    // What the open list already holds: the same binding again is not sent
    // to the driver. Addresses only, so a match is always the same binding.
    struct ListBindings {
        std::array<D3D12_VERTEX_BUFFER_VIEW, 16> vertex{};
        UINT vertex_count = 0;
        D3D12_INDEX_BUFFER_VIEW index{};
        std::array<D3D12_GPU_VIRTUAL_ADDRESS, core::kRootFixedState + 1>
            constants{};
        UINT sampler_block = ~0U;
    };
    void set_vertex_buffers(UINT count, const D3D12_VERTEX_BUFFER_VIEW* views);
    void set_index_buffer(const D3D12_INDEX_BUFFER_VIEW& view);
    void set_constants(UINT parameter, D3D12_GPU_VIRTUAL_ADDRESS address);
    ListBindings bound_;
    Converted converted_;
    // Pipelines by the bytes of their key, before the name is computed.
    struct PipelineMemo {
        std::array<std::byte, 384> bytes;
        std::size_t size = 0;
        ID3D12PipelineState* pso = nullptr; // held by pipelines_
    };
    std::vector<PipelineMemo> pipeline_memo_ =
        std::vector<PipelineMemo>(kPipelineMemos);
    core::PsoKey pso_key_; // keeps the memory of its elements
    // D3D12 form of each sampler, renewed when one of its states changes.
    std::array<D3D12_SAMPLER_DESC, 16> sampler_descs_{};
    std::array<std::uint64_t, 16> sampler_hashes_{};
    std::uint32_t samplers_stale_ = 0xffff;

    bool pso_dirty_ = true;
    bool targets_dirty_ = true;
    bool textures_dirty_ = true;
    bool samplers_dirty_ = true;
    bool fixed_dirty_ = true;
    bool viewport_dirty_ = true;
    bool dynamic_dirty_ = true; // blend factor, stencil reference
    ID3D12PipelineState* pso_ = nullptr;
    std::uint8_t pso_topology_type_ = 0;
    core::ProgramVariant pso_vertex_variant_ = core::ProgramVariant::base;
    core::ProgramVariant pso_pixel_variant_ = core::ProgramVariant::base;
    D3D_PRIMITIVE_TOPOLOGY topology_ = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    std::uint64_t fixed_batch_ = ~0ULL;
    D3D12_GPU_VIRTUAL_ADDRESS fixed_address_ = 0;
    std::vector<std::byte> sprite_;
    // Fixed-function programs, compiled at the first such draw:
    // untransformed and transformed vertices, then the modulated texture.
    std::array<std::unique_ptr<ProgramData>, 3> fixed_programs_;
    bool fixed_programs_failed_ = false;
    // Depth and stencil passes: a pipeline without pixel program.
    ProgramData no_pixel_program_{.state = {1, 1, 1}};
    std::uint16_t bound_shadow_mask_ = 0;
    std::uint32_t bound_sampler_mask_ = 0;
    bool depth_bound_ = false;

    std::atomic<Lost> lost_{Lost::none};
    bool presented_once_ = false;
    bool initialized_ = false;
    bool fail_next_reset_ = false; // trials only

    std::atomic<std::int64_t> last_present_{0};
    std::uint64_t window_frames_ = 0;
    double window_sum_us_ = 0.0;
    double window_max_us_ = 0.0;
    std::uint64_t window_draws_ = 0;

    std::vector<Query*> active_queries_;
    std::deque<Retired> retired_;
    friend class ThreadedDevice;
    std::unique_ptr<ThreadedDevice, ThreadedDeviceDeleter> front_;
    std::unique_ptr<CallQueue> queue_;
    // Presentations run and shown, counted by the rendering thread.
    std::atomic<std::uint32_t> frames_done_{0};
    std::atomic<std::uint32_t> frames_shown_{0};
    std::atomic<bool> first_shown_{false};
    // DXGI entry of the last presentations, by their number.
    std::array<std::atomic<std::int64_t>, 4> present_ticks_{};
    // Waits for the rendering thread to rest, by the method that asked.
    struct Settles {
        std::uint32_t count = 0;
        std::int64_t ticks = 0;
    };
    std::map<std::string_view, Settles> settles_;
    std::int64_t settle_ticks_ = 0;
    unsigned guard_depth_ = 0;
    bool timing_ = false; // methods timed during this frame
    DirectStats stats_;
    std::unordered_set<std::string> seen_;
};

void device_add_ref(Device* device) { device->AddRef(); }
void device_release(Device* device) { device->Release(); }
void device_lock(Device* device) {
    if (device->multithreaded()) {
        device->mutex().lock();
    }
}
CallQueue* device_queue(Device* device) { return device->queue(); }
void queue_last_release(CallQueue& queue, Object* object) {
    (void)queue.push([object](void*, std::byte*) { object->last_release(); },
                     0);
}
void queue_revival(CallQueue& queue, Object* object) {
    (void)queue.push([object](void*, std::byte*) { object->revive(); }, 0);
}
void device_unlock(Device* device) {
    if (device->multithreaded()) {
        device->mutex().unlock();
    }
}

template <class I>
HRESULT STDMETHODCALLTYPE ResourceBase<I>::GetDevice(IDirect3DDevice9** out) {
    if (out == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    *out = device_->shown();
    device_->AddRef();
    return D3D_OK;
}

template <class I>
HRESULT STDMETHODCALLTYPE ChildBase<I>::GetDevice(IDirect3DDevice9** out) {
    if (out == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    *out = device_->shown();
    device_->AddRef();
    return D3D_OK;
}

// ---------------------------------------------------------------------------
// State blocks

HRESULT Device::CreateQuery(D3DQUERYTYPE type, IDirect3DQuery9** out) {
    Guard guard(this);
    if (out)
        *out = nullptr;
    if (type != D3DQUERYTYPE_EVENT && type != D3DQUERYTYPE_OCCLUSION) {
        if (out)
            refuse("CreateQuery", std::to_string(type));
        return D3DERR_NOTAVAILABLE;
    }
    if (!out)
        return D3D_OK;
    auto* q = new (std::nothrow) Query(this, type);
    if (!q)
        return E_OUTOFMEMORY;
    auto hr = q->init();
    if (FAILED(hr))
        q->Release();
    else
        *out = q;
    return hr;
}

HRESULT Query::init() {
    if (type_ == D3DQUERYTYPE_EVENT)
        return D3D_OK;
    auto* native = device_->core().device();
    D3D12_QUERY_HEAP_DESC desc{D3D12_QUERY_HEAP_TYPE_OCCLUSION, 1, 0};
    auto hr = native->CreateQueryHeap(&desc, IID_PPV_ARGS(&heap_));
    if (FAILED(hr))
        return hr;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = sizeof(UINT64) * max_segments;
    buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return native->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                                           D3D12_RESOURCE_STATE_COPY_DEST,
                                           nullptr, IID_PPV_ARGS(&result_));
}

Query::~Query() {
    if (!heap_)
        return;
    if (open_) {
        std::erase(device_->active_queries_, this);
        if (device_->list_)
            device_->list_->EndQuery(heap_.Get(), D3D12_QUERY_TYPE_OCCLUSION,
                                     0);
    }
    if (open_ || fence_ > device_->completed()) {
        Device::Retired r;
        r.fence = open_ ? device_->pending() : fence_;
        r.query = std::move(heap_);
        r.resource = std::move(result_);
        device_->retired_.push_back(std::move(r));
    }
}

HRESULT Query::Issue(DWORD flags) {
    if (CallQueue* const queue = device_->queue()) {
        flush_asked_ = false;
        ++issued_;
        (void)queue->push(
            [this, flags](void*, std::byte*) {
                try {
                    (void)issue(flags);
                } catch (...) {
                    overflow_ = true; // refused by GetData, never awaited
                }
                ran_.fetch_add(1, std::memory_order_release);
            },
            0);
        return device_->usable() ? D3D_OK : D3DERR_DEVICELOST;
    }
    return issue(flags);
}

HRESULT Query::issue(DWORD flags) {
    Device::Guard guard(device_);
    auto* list = device_->list_;
    if (!list || device_->lost_ != Device::Lost::none)
        return D3DERR_DEVICELOST;
    if (flags == D3DISSUE_BEGIN && heap_ && !open_) {
        try {
            device_->active_queries_.push_back(this);
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        }
        segments_ = 0;
        overflow_ = false;
        reopen(list);
        open_ = true;
        return D3D_OK;
    }
    if (flags != D3DISSUE_END || (heap_ && !open_))
        return D3DERR_INVALIDCALL;
    if (heap_) {
        close_segment(list);
        std::erase(device_->active_queries_, this);
        open_ = false;
    }
    fence_ = device_->pending();
    if (overflow_) {
        device_->refuse("query segment limit");
        return E_OUTOFMEMORY;
    }
    return D3D_OK;
}

HRESULT Query::GetData(void* data, DWORD size, DWORD flags) {
    if (CallQueue* const queue = device_->queue()) {
        // "Not ready" is a legal answer: nobody waits for the rendering
        // thread here. A flush asked is queued once per Issue.
        if (ran_.load(std::memory_order_acquire) != issued_ ||
            (!open_ && !overflow_ && device_->usable() &&
             device_->completed() < fence_)) {
            if ((flags & D3DGETDATA_FLUSH) &&
                !std::exchange(flush_asked_, true)) {
                (void)queue->push(
                    [this](void*, std::byte*) {
                        (void)read(nullptr, 0, D3DGETDATA_FLUSH);
                    },
                    0);
            }
            queue->publish();
            return device_->usable() ? S_FALSE : D3DERR_DEVICELOST;
        }
        if (!open_ && !overflow_ && device_->usable()) {
            // Ended, and the card is past it: nothing changes this query any
            // more, so the calls still queued are not waited for.
            return answer(data, size, flags);
        }
    }
    return read(data, size, flags);
}

HRESULT Query::read(void* data, DWORD size, DWORD flags) {
    Device::Guard guard(device_);
    return answer(data, size, flags);
}

HRESULT Query::answer(void* data, DWORD size, DWORD flags) {
    if (overflow_ || open_ || (!data && size) ||
        (data && size != sizeof(DWORD)) || (flags & ~DWORD(D3DGETDATA_FLUSH)))
        return D3DERR_INVALIDCALL;
    if (device_->lost_ != Device::Lost::none)
        return D3DERR_DEVICELOST;
    if ((flags & D3DGETDATA_FLUSH) && fence_ > device_->core().last_signal() &&
        !device_->flush(false))
        return D3DERR_DEVICELOST;
    const auto done = device_->completed();
    if (done == UINT64_MAX)
        return D3DERR_DEVICELOST;
    if (done < fence_)
        return S_FALSE;
    if (!data)
        return S_OK;
    DWORD answer = type_ == D3DQUERYTYPE_EVENT ? TRUE : 0;
    if (result_ && fence_) {
        void* mapped = nullptr;
        auto hr = result_->Map(0, nullptr, &mapped);
        if (FAILED(hr))
            return hr;
        UINT64 samples = 0;
        for (unsigned i = 0; i < segments_; ++i) {
            UINT64 count;
            std::memcpy(&count,
                        static_cast<const std::byte*>(mapped) +
                            i * sizeof(count),
                        sizeof(count));
            if (count >= UINT32_MAX - samples) {
                samples = UINT32_MAX;
                break;
            }
            samples += count;
        }
        const D3D12_RANGE empty{0, 0};
        result_->Unmap(0, &empty);
        answer = static_cast<DWORD>(std::min<UINT64>(samples, UINT32_MAX));
    }
    std::memcpy(data, &answer, sizeof(answer));
    return S_OK;
}

HRESULT Device::CreateStateBlock(D3DSTATEBLOCKTYPE type,
                                 IDirect3DStateBlock9** out) {
    Guard guard(this);
    if (!out)
        return D3DERR_INVALIDCALL;
    *out = nullptr;
    const bool all = type == D3DSBT_ALL;
    const bool pixel = all || type == D3DSBT_PIXELSTATE;
    const bool vertex = all || type == D3DSBT_VERTEXSTATE;
    if (recording_ || (!pixel && !vertex))
        return D3DERR_INVALIDCALL;
    ComPtr<IDirect3DStateBlock9> block;
    try {
        auto* b = new StateBlock(this);
        block.Attach(b);
        b->whole = all;
        auto& r = b->record();
        // Predefine the keys only. Capture and Apply also handle the
        // internal lifetime of the bound objects, as for recorded blocks.
        if (all) {
            r.viewport.emplace();
            r.scissor.emplace();
            r.material.emplace();
            r.has_indices = true;
            for (UINT i = 0; i < streams_.size(); ++i)
                r.streams.try_emplace(i);
            for (UINT i = 0; i < clip_planes_.size(); ++i)
                r.clip_planes.try_emplace(i);
            r.transforms.try_emplace(D3DTS_VIEW);
            r.transforms.try_emplace(D3DTS_PROJECTION);
            for (UINT i = 0; i < 256; ++i)
                r.transforms.try_emplace(D3DTS_WORLD + i);
            for (UINT i = 0; i < 8; ++i)
                r.transforms.try_emplace(D3DTS_TEXTURE0 + i);
            for (DWORD i = 0; i < textures_.size(); ++i)
                r.textures.try_emplace(i, nullptr);
            for (DWORD i = 0; i < kRenderStateCount; ++i)
                r.render.try_emplace(i);
        }
        if (vertex) {
            r.has_vertex_shader = r.has_declaration = true;
            for (UINT i = 0; i < 256; ++i)
                r.vs_float.try_emplace(i);
            for (UINT i = 0; i < 16; ++i) {
                r.vs_int.try_emplace(i);
                r.vs_bool.try_emplace(i);
                r.frequencies.try_emplace(i);
            }
            r.lights = lights_;
            r.light_enabled = light_enabled_;
            for (auto& [key, light] : r.lights)
                r.light_enabled.try_emplace(key);
            for (auto state : {D3DRS_CULLMODE,
                               D3DRS_FOGENABLE,
                               D3DRS_FOGCOLOR,
                               D3DRS_FOGSTART,
                               D3DRS_FOGEND,
                               D3DRS_FOGDENSITY,
                               D3DRS_RANGEFOGENABLE,
                               D3DRS_CLIPPING,
                               D3DRS_LIGHTING,
                               D3DRS_AMBIENT,
                               D3DRS_FOGVERTEXMODE,
                               D3DRS_COLORVERTEX,
                               D3DRS_LOCALVIEWER,
                               D3DRS_NORMALIZENORMALS,
                               D3DRS_DIFFUSEMATERIALSOURCE,
                               D3DRS_SPECULARMATERIALSOURCE,
                               D3DRS_AMBIENTMATERIALSOURCE,
                               D3DRS_EMISSIVEMATERIALSOURCE,
                               D3DRS_VERTEXBLEND,
                               D3DRS_CLIPPLANEENABLE,
                               D3DRS_POINTSIZE,
                               D3DRS_POINTSIZE_MIN,
                               D3DRS_POINTSIZE_MAX,
                               D3DRS_POINTSPRITEENABLE,
                               D3DRS_POINTSCALEENABLE,
                               D3DRS_POINTSCALE_A,
                               D3DRS_POINTSCALE_B,
                               D3DRS_POINTSCALE_C,
                               D3DRS_MULTISAMPLEANTIALIAS,
                               D3DRS_MULTISAMPLEMASK,
                               D3DRS_PATCHEDGESTYLE,
                               D3DRS_INDEXEDVERTEXBLENDENABLE,
                               D3DRS_TWEENFACTOR,
                               D3DRS_POSITIONDEGREE,
                               D3DRS_NORMALDEGREE,
                               D3DRS_MINTESSELLATIONLEVEL,
                               D3DRS_MAXTESSELLATIONLEVEL,
                               D3DRS_ADAPTIVETESS_X,
                               D3DRS_ADAPTIVETESS_Y,
                               D3DRS_ADAPTIVETESS_Z,
                               D3DRS_ADAPTIVETESS_W,
                               D3DRS_ENABLEADAPTIVETESSELLATION,
                               D3DRS_SHADEMODE,
                               D3DRS_SPECULARENABLE})
                r.render.try_emplace(state);
            for (DWORD i = 0; i < 16; ++i)
                r.render.try_emplace(i < 8 ? D3DRS_WRAP0 + i
                                           : D3DRS_WRAP8 + i - 8);
        }
        if (pixel) {
            r.has_pixel_shader = true;
            for (UINT i = 0; i < 224; ++i)
                r.ps_float.try_emplace(i);
            for (UINT i = 0; i < 16; ++i) {
                r.ps_int.try_emplace(i);
                r.ps_bool.try_emplace(i);
            }
            for (auto state : {D3DRS_ZENABLE,
                               D3DRS_FILLMODE,
                               D3DRS_SHADEMODE,
                               D3DRS_ZWRITEENABLE,
                               D3DRS_ALPHATESTENABLE,
                               D3DRS_LASTPIXEL,
                               D3DRS_SRCBLEND,
                               D3DRS_DESTBLEND,
                               D3DRS_ZFUNC,
                               D3DRS_ALPHAREF,
                               D3DRS_ALPHAFUNC,
                               D3DRS_DITHERENABLE,
                               D3DRS_ALPHABLENDENABLE,
                               D3DRS_FOGSTART,
                               D3DRS_FOGEND,
                               D3DRS_FOGDENSITY,
                               D3DRS_FOGTABLEMODE,
                               D3DRS_STENCILENABLE,
                               D3DRS_STENCILFAIL,
                               D3DRS_STENCILZFAIL,
                               D3DRS_STENCILPASS,
                               D3DRS_STENCILFUNC,
                               D3DRS_STENCILREF,
                               D3DRS_STENCILMASK,
                               D3DRS_STENCILWRITEMASK,
                               D3DRS_TEXTUREFACTOR,
                               D3DRS_COLORWRITEENABLE,
                               D3DRS_BLENDOP,
                               D3DRS_SCISSORTESTENABLE,
                               D3DRS_SLOPESCALEDEPTHBIAS,
                               D3DRS_ANTIALIASEDLINEENABLE,
                               D3DRS_TWOSIDEDSTENCILMODE,
                               D3DRS_CCW_STENCILFAIL,
                               D3DRS_CCW_STENCILZFAIL,
                               D3DRS_CCW_STENCILPASS,
                               D3DRS_CCW_STENCILFUNC,
                               D3DRS_COLORWRITEENABLE1,
                               D3DRS_COLORWRITEENABLE2,
                               D3DRS_COLORWRITEENABLE3,
                               D3DRS_BLENDFACTOR,
                               D3DRS_SRGBWRITEENABLE,
                               D3DRS_DEPTHBIAS,
                               D3DRS_SEPARATEALPHABLENDENABLE,
                               D3DRS_SRCBLENDALPHA,
                               D3DRS_DESTBLENDALPHA,
                               D3DRS_BLENDOPALPHA})
                r.render.try_emplace(state);
        }
        for (DWORD i = 0; i < 16; ++i) {
            for (DWORD j = 1; j < kSamplerStateCount; ++j)
                if ((j == D3DSAMP_DMAPOFFSET ? vertex : pixel))
                    r.sampler.try_emplace(std::pair{i, j});
            if (i < 8)
                for (DWORD j = 1; j <= 32; ++j)
                    if ((j == D3DTSS_TEXCOORDINDEX ||
                         j == D3DTSS_TEXTURETRANSFORMFLAGS)
                            ? vertex
                            : pixel)
                        r.stage.try_emplace(std::pair{i, j});
        }
        auto hr = block->Capture();
        if (FAILED(hr))
            return hr;
        *out = block.Detach();
        ++stats_.state_blocks;
        return D3D_OK;
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
}

StateBlock::~StateBlock() {
    auto& r = record_;
    for (auto& [stage, texture] : r.textures) {
        (void)stage;
        if (texture != nullptr) {
            texture->unbind();
        }
    }
    for (auto& [stream, value] : r.streams) {
        (void)stream;
        rebind(value.buffer, static_cast<VertexBuffer*>(nullptr));
    }
    rebind(r.indices, static_cast<IndexBuffer*>(nullptr));
    rebind(r.declaration, static_cast<Declaration*>(nullptr));
    rebind(r.vertex_shader, static_cast<VertexShader*>(nullptr));
    rebind(r.pixel_shader, static_cast<PixelShader*>(nullptr));
}

HRESULT STDMETHODCALLTYPE StateBlock::GetDevice(IDirect3DDevice9** out) {
    if (out == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    *out = device_->shown();
    device_->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE StateBlock::Apply() {
    if (CallQueue* const queue = device_->queue()) {
        if (front_recording(*device_)) {
            return device_->apply_record(record_); // refused, as before
        }
        (void)queue->push(
            [this](void*, std::byte*) { (void)device_->apply_record(record_); },
            0);
        front_applied(*device_, seen_.get());
        return D3D_OK;
    }
    return device_->apply_record(record_);
}

HRESULT STDMETHODCALLTYPE StateBlock::Capture() {
    if (CallQueue* const queue = device_->queue()) {
        if (front_recording(*device_)) {
            return device_->capture_record(record_); // refused, as before
        }
        (void)queue->push(
            [this](void*, std::byte*) {
                (void)device_->capture_record(record_);
            },
            0);
        if (whole) {
            seen_ = front_captured(*device_);
        }
        return D3D_OK;
    }
    return device_->capture_record(record_);
}

HRESULT Device::apply_record(const StateRecord& r) {
    Guard guard(this);
    if (recording_ != nullptr) {
        return D3DERR_INVALIDCALL; // D3D9: not while a block is recorded
    }
    // Through the Set methods: the dirty marks follow.
    for (const auto& [state, value] : r.render) {
        SetRenderState(static_cast<D3DRENDERSTATETYPE>(state), value);
    }
    for (const auto& [key, value] : r.sampler) {
        SetSamplerState(key.first, static_cast<D3DSAMPLERSTATETYPE>(key.second),
                        value);
    }
    for (const auto& [key, value] : r.stage) {
        SetTextureStageState(key.first,
                             static_cast<D3DTEXTURESTAGESTATETYPE>(key.second),
                             value);
    }
    for (const auto& [stage, texture] : r.textures) {
        auto* base = base_texture(texture);
        SetTexture(stage, base);
    }
    for (const auto& [stream, value] : r.streams) {
        SetStreamSource(stream, value.buffer, value.offset, value.stride);
    }
    for (const auto& [stream, setting] : r.frequencies) {
        SetStreamSourceFreq(stream, setting);
    }
    if (r.has_indices) {
        SetIndices(r.indices);
    }
    if (r.has_declaration) {
        if (r.fvf != 0) {
            SetFVF(r.fvf);
        } else {
            SetVertexDeclaration(r.declaration);
        }
    }
    if (r.has_vertex_shader) {
        SetVertexShader(r.vertex_shader);
    }
    if (r.has_pixel_shader) {
        SetPixelShader(r.pixel_shader);
    }
    for (const auto& [index, v] : r.vs_float) {
        SetVertexShaderConstantF(index, v.data(), 1);
    }
    for (const auto& [index, v] : r.ps_float) {
        SetPixelShaderConstantF(index, v.data(), 1);
    }
    for (const auto& [index, v] : r.vs_int) {
        SetVertexShaderConstantI(index, v.data(), 1);
    }
    for (const auto& [index, v] : r.ps_int) {
        SetPixelShaderConstantI(index, v.data(), 1);
    }
    for (const auto& [index, v] : r.vs_bool) {
        SetVertexShaderConstantB(index, &v, 1);
    }
    for (const auto& [index, v] : r.ps_bool) {
        SetPixelShaderConstantB(index, &v, 1);
    }
    if (r.viewport) {
        SetViewport(&*r.viewport);
    }
    if (r.scissor) {
        SetScissorRect(&*r.scissor);
    }
    for (const auto& [index, plane] : r.clip_planes) {
        SetClipPlane(index, plane.data());
    }
    for (const auto& [state, matrix] : r.transforms) {
        SetTransform(static_cast<D3DTRANSFORMSTATETYPE>(state), &matrix);
    }
    if (r.material) {
        SetMaterial(&*r.material);
    }
    for (const auto& [index, light] : r.lights) {
        SetLight(index, &light);
    }
    for (const auto& [index, enabled] : r.light_enabled) {
        LightEnable(index, enabled);
    }
    return D3D_OK;
}

HRESULT Device::capture_record(StateRecord& r) {
    Guard guard(this);
    if (recording_ != nullptr) {
        return D3DERR_INVALIDCALL; // D3D9: not while a block is recorded
    }
    for (auto& [state, value] : r.render) {
        value = rs_.values[state];
    }
    for (auto& [key, value] : r.sampler) {
        value = samplers_[key.first].values[key.second];
    }
    for (auto& [key, value] : r.stage) {
        value = stage_states_[key.first][key.second];
    }
    for (auto& [stage, texture] : r.textures) {
        Object* current = textures_[stage];
        if (current != texture) {
            if (current != nullptr) {
                current->bind();
            }
            if (texture != nullptr) {
                texture->unbind();
            }
            texture = current;
        }
    }
    for (auto& [stream, value] : r.streams) {
        rebind(value.buffer, streams_[stream].buffer);
        value.offset = streams_[stream].offset;
        value.stride = streams_[stream].stride;
    }
    for (auto& [stream, setting] : r.frequencies) {
        setting = streams_[stream].frequency;
    }
    if (r.has_indices) {
        rebind(r.indices, indices_);
    }
    if (r.has_declaration) {
        rebind(r.declaration,
               fvf_ != 0 ? static_cast<Declaration*>(nullptr) : declaration_);
        r.fvf = fvf_;
    }
    if (r.has_vertex_shader) {
        rebind(r.vertex_shader, vertex_shader_);
    }
    if (r.has_pixel_shader) {
        rebind(r.pixel_shader, pixel_shader_);
    }
    for (auto& [index, v] : r.vs_float) {
        (void)read_constants(vs_constants_, index, v.data(), 1);
    }
    for (auto& [index, v] : r.ps_float) {
        (void)read_constants(ps_constants_, index, v.data(), 1);
    }
    for (auto& [index, v] : r.vs_int) {
        (void)load(vs_ints_, index, v.data(), 1, 4);
    }
    for (auto& [index, v] : r.ps_int) {
        (void)load(ps_ints_, index, v.data(), 1, 4);
    }
    for (auto& [index, v] : r.vs_bool) {
        (void)load(vs_bools_, index, &v, 1, 1);
    }
    for (auto& [index, v] : r.ps_bool) {
        (void)load(ps_bools_, index, &v, 1, 1);
    }
    if (r.viewport) {
        r.viewport = viewport_;
    }
    if (r.scissor) {
        r.scissor = scissor_;
    }
    for (auto& [index, plane] : r.clip_planes) {
        plane = clip_planes_[index];
    }
    for (auto& [state, matrix] : r.transforms) {
        (void)GetTransform(static_cast<D3DTRANSFORMSTATETYPE>(state), &matrix);
    }
    if (r.material) {
        r.material = material_;
    }
    for (auto& [index, light] : r.lights) {
        const auto it = lights_.find(index);
        if (it != lights_.end()) {
            light = it->second;
        }
    }
    for (auto& [index, enabled] : r.light_enabled) {
        const auto it = light_enabled_.find(index);
        enabled = it != light_enabled_.end() ? it->second : FALSE;
    }
    return D3D_OK;
}

// ---------------------------------------------------------------------------
// Surface

Surface::~Surface() {
    if (container_ == nullptr && image_ && !image_->backbuffer) {
        device_->retire(std::move(image_));
    }
}

HRESULT STDMETHODCALLTYPE Surface::GetContainer(REFIID riid, void** out) {
    if (out == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    if (container_unknown_ != nullptr) {
        return container_unknown_->QueryInterface(riid, out);
    }
    return device_->QueryInterface(riid, out);
}

HRESULT STDMETHODCALLTYPE Surface::GetDesc(D3DSURFACE_DESC* desc) {
    if (desc == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    const Image& i = *image_;
    desc->Format = i.d3d9;
    desc->Type = D3DRTYPE_SURFACE;
    desc->Usage = i.usage;
    desc->Pool = i.pool;
    desc->MultiSampleType = i.samples > 1
                                ? static_cast<D3DMULTISAMPLE_TYPE>(i.samples)
                                : D3DMULTISAMPLE_NONE;
    desc->MultiSampleQuality = 0;
    desc->Width = i.level_width(level_);
    desc->Height = i.level_height(level_);
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Surface::LockRect(D3DLOCKED_RECT* locked,
                                            const RECT* rect, DWORD flags) {
    if (container_ != nullptr) {
        if (container_->kind() == Kind::cube) {
            return static_cast<CubeTexture*>(container_)
                ->lock(level_, face_, locked, rect, flags);
        }
        return static_cast<Texture*>(container_)
            ->lock(level_, face_, locked, rect, flags);
    }
    Device::Guard guard(device_);
    if (locked == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    if (!image_->tex) {
        device_->refuse("LockRect back buffer");
        return D3DERR_INVALIDCALL;
    }
    return device_->lock_image(*image_, 0, 0, locked, rect, flags);
}

HRESULT STDMETHODCALLTYPE Surface::UnlockRect() {
    if (container_ != nullptr) {
        if (container_->kind() == Kind::cube) {
            return static_cast<CubeTexture*>(container_)->unlock(level_, face_);
        }
        return static_cast<Texture*>(container_)->unlock(level_, face_);
    }
    Device::Guard guard(device_);
    if (!image_->tex) {
        return D3DERR_INVALIDCALL;
    }
    return device_->unlock_image(*image_, 0, 0);
}

HRESULT STDMETHODCALLTYPE Surface::GetDC(HDC*) {
    device_->refuse("Surface::GetDC");
    return D3DERR_INVALIDCALL;
}

HRESULT STDMETHODCALLTYPE Surface::ReleaseDC(HDC) { return D3DERR_INVALIDCALL; }

// ---------------------------------------------------------------------------
// Textures

template <class I> TextureBase<I>::~TextureBase() {
    levels_.clear();
    this->device_->retire(std::move(image_));
}

template <class I>
HRESULT TextureBase<I>::lock(UINT level, UINT face, D3DLOCKED_RECT* locked,
                             const RECT* rect, DWORD flags) {
    Device::Guard guard(this->device_);
    Image& i = *image_;
    if (locked == nullptr || level >= i.levels || face >= i.faces) {
        return D3DERR_INVALIDCALL;
    }
    return this->device_->lock_image(i, level, face, locked, rect, flags);
}

template <class I> HRESULT TextureBase<I>::unlock(UINT level, UINT face) {
    Device::Guard guard(this->device_);
    Image& i = *image_;
    if (level >= i.levels || face >= i.faces) {
        return D3DERR_INVALIDCALL;
    }
    return this->device_->unlock_image(i, level, face);
}

template <class I>
HRESULT TextureBase<I>::level_desc(UINT level, D3DSURFACE_DESC* desc) const {
    if (desc == nullptr || level >= image_->levels) {
        return D3DERR_INVALIDCALL;
    }
    desc->Format = image_->d3d9;
    desc->Type = D3DRTYPE_SURFACE;
    desc->Usage = image_->usage;
    desc->Pool = image_->pool;
    desc->MultiSampleType = D3DMULTISAMPLE_NONE;
    desc->MultiSampleQuality = 0;
    desc->Width = image_->level_width(level);
    desc->Height = image_->level_height(level);
    return D3D_OK;
}

// ---------------------------------------------------------------------------
// Buffers

template <class I, class Desc>
HRESULT STDMETHODCALLTYPE Buffer<I, Desc>::Lock(UINT offset, UINT size,
                                                void** out, DWORD flags) {
    if (out != nullptr && this->device_->queue() != nullptr) {
        if (std::byte* const bits = data_->front_lock(offset, size, flags)) {
            *out = bits;
            return D3D_OK;
        }
    }
    Device::Guard guard(this->device_, true, data_->lock_name());
    if (out == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    *out = nullptr;
    if (data_->front_locked() && !data_->dynamic()) {
        return this->device_->resource_refusal(
            "buffer lock", {D3DERR_INVALIDCALL, res::refusal::kLockNested,
                            D3DERR_INVALIDCALL});
    }
    auto locked = data_->lock(offset, size, flags);
    if (!locked) {
        return this->device_->resource_refusal("buffer lock", locked.error());
    }
    if (!res::decode_lock_flags(flags, data_->dynamic()).read_only)
        raw_cache.invalidate();
    *out = *locked;
    return D3D_OK;
}

template <class I, class Desc>
HRESULT STDMETHODCALLTYPE Buffer<I, Desc>::Unlock() {
    if (CallQueue* const queue = this->device_->queue();
        queue != nullptr && data_->front_locked()) {
        if (const auto range = data_->front_range(); range.data != nullptr) {
            if (range.write) {
                std::byte* const at = queue->push(
                    [this, offset = range.offset,
                     size = range.size](void*, std::byte* data) {
                        raw_cache.invalidate();
                        if (auto stored =
                                data_->front_store(offset, size, data);
                            !stored) {
                            (void)this->device_->resource_refusal(
                                "buffer unlock", stored.error());
                        }
                    },
                    range.size);
                std::memcpy(at, range.data, range.size);
            }
            (void)data_->front_unlock();
        } else if (const auto block = data_->front_unlock()) {
            (void)queue->push(
                [this, block = *block](void*, std::byte*) {
                    data_->adopt(block);
                    raw_cache.invalidate();
                },
                0);
        } else {
            (void)queue->push(
                [this](void*, std::byte*) { raw_cache.invalidate(); }, 0);
        }
        return D3D_OK;
    }
    Device::Guard guard(this->device_);
    auto unlocked = data_->unlock();
    if (unlocked && this->device_->queue() != nullptr) {
        data_->front_follow();
    }
    if (!unlocked) {
        return this->device_->resource_refusal("buffer unlock",
                                               unlocked.error());
    }
    return D3D_OK;
}

// ---------------------------------------------------------------------------
// Swap chain object

HRESULT STDMETHODCALLTYPE SwapChain::Present(const RECT* source,
                                             const RECT* dest, HWND window,
                                             const RGNDATA* dirty, DWORD) {
    return device_->shown()->Present(source, dest, window, dirty);
}
HRESULT STDMETHODCALLTYPE SwapChain::GetFrontBufferData(IDirect3DSurface9*) {
    device_->refuse("GetFrontBufferData");
    return D3DERR_INVALIDCALL;
}
HRESULT STDMETHODCALLTYPE SwapChain::GetBackBuffer(UINT index,
                                                   D3DBACKBUFFER_TYPE type,
                                                   IDirect3DSurface9** out) {
    return device_->shown()->GetBackBuffer(0, index, type, out);
}
HRESULT STDMETHODCALLTYPE SwapChain::GetRasterStatus(D3DRASTER_STATUS* status) {
    return device_->GetRasterStatus(0, status);
}
HRESULT STDMETHODCALLTYPE SwapChain::GetDisplayMode(D3DDISPLAYMODE* mode) {
    return device_->GetDisplayMode(0, mode);
}
HRESULT STDMETHODCALLTYPE SwapChain::GetDevice(IDirect3DDevice9** out) {
    if (out == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    *out = device_->shown();
    device_->AddRef();
    return D3D_OK;
}
HRESULT STDMETHODCALLTYPE
SwapChain::GetPresentParameters(D3DPRESENT_PARAMETERS* parameters) {
    if (parameters == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    *parameters = device_->parameters();
    return D3D_OK;
}

// ---------------------------------------------------------------------------
// Device: creation and frame

HRESULT STDMETHODCALLTYPE Device::QueryInterface(REFIID riid, void** out) {
    if (out == nullptr) {
        return E_POINTER;
    }
    if (riid == kDeviceId) {
        *out = this;
        return S_OK;
    }
    if (riid == IID_IUnknown || riid == IID_IDirect3DDevice9) {
        *out = shown(); // never the device behind the queue
        AddRef();
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

void Device::refuse(const char* what, const std::string& detail) {
    Guard guard(this);
    ++stats_.refusals;
    std::string name =
        detail.empty() ? std::string(what) : std::string(what) + " " + detail;
    if (stats_.first_refusal.empty()) {
        stats_.first_refusal = name;
    }
    if (seen_.size() < 256 && seen_.insert(name).second) {
        log("d3d12-direct-refusal", name);
    }
}

HRESULT Device::resource_refusal(const char* what, const res::ResError& error) {
    std::string detail = error.refusal;
    if (FAILED(error.cause)) {
        detail += " " + hr_text(error.cause);
    }
    refuse(what, detail);
    if (error.refusal == res::refusal::kDevice) {
        note_removal();
    }
    return error.result;
}

ID3D12GraphicsCommandList* Device::Port::list() {
    if (device_.list_ == nullptr) {
        (void)device_.begin_list();
    }
    return device_.list_;
}

core::CoreResult<std::uint64_t> Device::Port::submit() {
    // Submitted for the resource layer (full upload ring, read back): the layer
    // calls on_submitted itself; nothing retires here, the layer may be in
    // the middle of a call.
    device_.in_port_submit_ = true;
    const auto fence = device_.submit_list(false);
    device_.in_port_submit_ = false;
    if (!fence) {
        return std::unexpected(core::CoreError{E_FAIL, "device submit"});
    }
    ++device_.stats_.flushes;
    (void)device_.begin_list();
    return *fence;
}

HRESULT Device::lock_image(Image& image, UINT level, UINT face,
                           D3DLOCKED_RECT* locked, const RECT* rect,
                           DWORD flags) {
    if (!image.tex) {
        refuse("LockRect back buffer");
        return D3DERR_INVALIDCALL;
    }
    res::Box box;
    if (rect != nullptr) {
        if (rect->left < 0 || rect->top < 0 || rect->right < rect->left ||
            rect->bottom < rect->top) {
            refuse("LockRect", res::refusal::kLockBounds);
            return D3DERR_INVALIDCALL;
        }
        box = {static_cast<std::uint32_t>(rect->left),
               static_cast<std::uint32_t>(rect->top),
               0,
               static_cast<std::uint32_t>(rect->right),
               static_cast<std::uint32_t>(rect->bottom),
               1};
    }
    auto got =
        image.tex->lock(level, face, rect != nullptr ? &box : nullptr, flags);
    touch_states(); // a read back may have moved the level's state
    if (!got) {
        return resource_refusal("LockRect", got.error());
    }
    locked->Pitch = static_cast<INT>(got->row_pitch);
    locked->pBits = got->bits;
    return D3D_OK;
}

HRESULT VolumeTexture::LockBox(UINT level, D3DLOCKED_BOX* out,
                               const D3DBOX* box, DWORD flags) {
    Device::Guard guard(device_);
    if (!out || level >= volumes_.size())
        return D3DERR_INVALIDCALL;
    res::Box b{};
    if (box)
        b = {box->Left,  box->Top,    box->Front,
             box->Right, box->Bottom, box->Back};
    auto data = image_->tex->lock(level, 0, box ? &b : nullptr, flags);
    device_->touch_states();
    if (!data)
        return device_->resource_refusal("LockBox", data.error());
    if (data->row_pitch > INT_MAX || data->slice_pitch > INT_MAX) {
        (void)image_->tex->unlock(level, 0);
        return D3DERR_INVALIDCALL;
    }
    *out = {static_cast<INT>(data->row_pitch),
            static_cast<INT>(data->slice_pitch), data->bits};
    return D3D_OK;
}

HRESULT Device::unlock_image(Image& image, UINT level, UINT face) {
    if (!image.tex) {
        return D3DERR_INVALIDCALL;
    }
    // The upload is recorded in the device's list, in call order.
    auto done = image.tex->unlock(level, face);
    touch_states();
    if (!done) {
        return resource_refusal("UnlockRect", done.error());
    }
    return D3D_OK;
}

void Device::apply_fpu_contract() const {
#if defined(_M_IX86)
    // Public D3D9 documentation of D3DCREATE_FPU_PRESERVE: without the flag,
    // Direct3D sets the floating-point unit of the calling thread to single
    // precision, rounding to nearest. Only the x87 word is set (precision and
    // rounding); x64 has no x87 precision to set.
    if ((behavior_ & D3DCREATE_FPU_PRESERVE) == 0) {
        unsigned int x87 = 0;
        (void)__control87_2(_PC_24 | _RC_NEAR, _MCW_PC | _MCW_RC, &x87,
                            nullptr);
    }
#endif
}

void Device::note_removal() {
    if (lost_ == Lost::removed || !core_) {
        return;
    }
    const HRESULT reason = core_->device()->GetDeviceRemovedReason();
    if (FAILED(reason)) {
        lost_ = Lost::removed;
        log("d3d12-direct-device-removed", hr_text(reason));
    }
}

bool Device::initialize(D3DPRESENT_PARAMETERS& p, std::string& reason) {
    window_ = p.hDeviceWindow != nullptr ? p.hDeviceWindow : focus_;
    if (window_ == nullptr) {
        reason = "no window";
        return false;
    }
    if (!options_.programs) {
        reason = "no program source";
        return false;
    }
    if (p.MultiSampleType != D3DMULTISAMPLE_NONE) {
        reason = std::format("multisampled back buffer {}",
                             static_cast<int>(p.MultiSampleType));
        return false;
    }
    if (p.BackBufferFormat == D3DFMT_UNKNOWN) {
        p.BackBufferFormat = D3DFMT_X8R8G8B8;
    }
    if (p.BackBufferFormat != D3DFMT_X8R8G8B8 &&
        p.BackBufferFormat != D3DFMT_A8R8G8B8) {
        reason = std::format("back buffer format {}",
                             static_cast<int>(p.BackBufferFormat));
        return false;
    }
    if (p.BackBufferWidth == 0 || p.BackBufferHeight == 0) {
        RECT client{};
        GetClientRect(window_, &client);
        p.BackBufferWidth = std::max<LONG>(1, client.right - client.left);
        p.BackBufferHeight = std::max<LONG>(1, client.bottom - client.top);
    }
    p.BackBufferCount = 1;
    params_ = p;
    sync_interval_ = p.PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE
                         ? 0U
                     : p.PresentationInterval == D3DPRESENT_INTERVAL_TWO ? 2U
                                                                         : 1U;

    auto created = core::CoreDevice::create(
        {.warp = options_.warp, .debug_layer = options_.debug_layer});
    if (!created) {
        reason = "D3D12 device " + core::describe(created.error());
        return false;
    }
    core_ = std::move(*created);
    ID3D12Device* d = core_->device();
    auto root = core::create_d3d9_root_signature(d);
    if (!root) {
        reason = "root signature " + core::describe(root.error());
        return false;
    }
    root_ = std::move(*root);
    auto commands = core::CommandRing::create(d, 3);
    if (!commands) {
        reason = "command ring " + core::describe(commands.error());
        return false;
    }
    commands_ = std::move(*commands);
    auto upload = core::UploadRing::create(d, kUploadRingBytes);
    if (!upload) {
        reason = "upload ring " + core::describe(upload.error());
        return false;
    }
    upload_ = std::move(*upload);
    port_ = std::make_unique<Port>(*this);
    {
        res::ResourcePolicy policy;
        policy.defer_targets = options_.defer_targets;
        policy.managed_textures_without_copy =
            options_.managed_textures_without_copy;
        // The game opens the same three static buffers at each
        // frame, for a few vertices.
        policy.kept_buffer_bytes = 64ULL << 20;
        policy.front_copy_bytes = 16ULL << 20;
        auto resources = res::ResourceManager::create(*core_, *port_, policy);
        if (!resources) {
            reason = "resources " + core::describe(resources.error());
            return false;
        }
        resources_ = std::move(*resources);
    }
    census_ = std::make_unique<FrameCensus>();
    QueryPerformanceFrequency(&census_->frequency);
    timing_ = options_.measure_methods;
    if (!census_->timer.init(d, core_->queue())) {
        log("d3d12-direct-gpu-timer-off", "no timestamp on this queue");
    }
    if (!rtv_pool_.init(d, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 4096) ||
        !dsv_pool_.init(d, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1024) ||
        !srv_pool_.init(d, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 65536)) {
        reason = "descriptor heaps";
        return false;
    }
    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap.NumDescriptors = kGpuSrvCount;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(d->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&gpu_srv_heap_)))) {
        reason = "shader-visible view heap";
        return false;
    }
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    heap.NumDescriptors = D3D12_MAX_SHADER_VISIBLE_SAMPLER_HEAP_SIZE;
    if (FAILED(
            d->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&gpu_sampler_heap_)))) {
        reason = "shader-visible sampler heap";
        return false;
    }
    srv_increment_ = d->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    sampler_increment_ =
        d->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    // Null views for unbound samplers, one per dimension.
    const D3D12_SRV_DIMENSION dims[3] = {D3D12_SRV_DIMENSION_TEXTURE2D,
                                         D3D12_SRV_DIMENSION_TEXTURECUBE,
                                         D3D12_SRV_DIMENSION_TEXTURE3D};
    for (std::size_t i = 0; i < 3; ++i) {
        null_srv_[i] = srv_pool_.allocate();
        D3D12_SHADER_RESOURCE_VIEW_DESC v{};
        v.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        v.ViewDimension = dims[i];
        v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (i == 0) {
            v.Texture2D.MipLevels = 1;
        } else if (i == 1) {
            v.TextureCube.MipLevels = 1;
        } else {
            v.Texture3D.MipLevels = 1;
        }
        d->CreateShaderResourceView(nullptr, &v, null_srv_[i]);
    }
    // Zero constants for programs that read none.
    {
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = 4096;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                                              D3D12_RESOURCE_STATE_GENERIC_READ,
                                              nullptr,
                                              IID_PPV_ARGS(&zero_buffer_)))) {
            reason = "zero constant buffer";
            return false;
        }
        void* mapped = nullptr;
        if (SUCCEEDED(zero_buffer_->Map(0, nullptr, &mapped))) {
            std::memset(mapped, 0, 4096);
            zero_buffer_->Unmap(0, nullptr);
        }
    }
    if (!options_.pso_cache_file.empty()) {
        auto cache = core::PsoCache::open(
            d, options_.pso_cache_file,
            core_->cache_identity(sm2::kTranslatorVersion, root_.version));
        if (cache) {
            pso_cache_ = std::move(*cache);
            log("d3d12-direct-pso-cache",
                core::pso_cache_state_name(pso_cache_->state()));
        } else {
            log("d3d12-direct-pso-cache-refused",
                core::describe(cache.error()));
        }
    }
    core::SwapChainOptions sc;
    sc.width = p.BackBufferWidth;
    sc.height = p.BackBufferHeight;
    sc.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sc.max_latency = std::max<std::uint32_t>(1, options_.max_frame_latency);
    sc.buffer_count = options_.swap_buffers;
    sc.allow_tearing = true;
    auto swap = core::DirectSwapChain::create(*core_, window_, sc);
    if (!swap) {
        reason = "swap chain " + core::describe(swap.error());
        return false;
    }
    swap_ = std::move(*swap);
    // DXGI asks for one wait before the first frame too; without it a third
    // frame stays queued and Present waits for a buffer instead.
    (void)swap_->wait_frame(1000);
    if (!create_backbuffers(reason)) {
        return false;
    }
    if (p.EnableAutoDepthStencil && !create_auto_depth(reason)) {
        return false;
    }
    swap_object_ = new SwapChain(this);
    swap_object_->bind();
    swap_object_->release(); // only the internal reference remains
    if (!begin_list()) {
        reason = "first command list";
        return false;
    }
    reset_state();
    apply_fpu_contract();
    initialized_ = true;
    return true;
}

bool Device::create_backbuffers(std::string& reason) {
    // The swap chain buffers are B8G8R8A8_UNORM for both back buffer formats
    // of D3D9; an X8R8G8B8 back buffer reads destination alpha as one.
    const auto* format = res::format_entry(params_.BackBufferFormat);
    if (format == nullptr) {
        reason = "back buffer format";
        return false;
    }
    for (UINT i = 0; i < swap_->buffer_count(); ++i) {
        auto image = back_[i] ? back_[i] : std::make_shared<Image>();
        image->swap_buffer = swap_->buffer(i);
        image->swap_state = D3D12_RESOURCE_STATE_PRESENT;
        image->format = format;
        image->d3d9 = params_.BackBufferFormat;
        image->width = params_.BackBufferWidth;
        image->height = params_.BackBufferHeight;
        image->usage = D3DUSAGE_RENDERTARGET;
        image->backbuffer = true;
        image->views.assign(1, rtv_pool_.allocate());
        if (image->views[0].ptr == 0) {
            reason = "back buffer view";
            return false;
        }
        D3D12_RENDER_TARGET_VIEW_DESC v{};
        v.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        core_->device()->CreateRenderTargetView(image->swap_buffer.Get(), &v,
                                                image->views[0]);
        back_[i] = std::move(image);
    }
    if (backbuffer_ == nullptr) {
        backbuffer_ = new Surface(this, back_[0]);
        backbuffer_->bind();
        backbuffer_->release();
    }
    return true;
}

bool Device::create_auto_depth(std::string& reason) {
    const auto* format = res::format_entry(params_.AutoDepthStencilFormat);
    if (format == nullptr || format->kind != res::FormatClass::depth) {
        reason = std::format("auto depth format {}",
                             static_cast<int>(params_.AutoDepthStencilFormat));
        return false;
    }
    res::TextureDesc desc;
    desc.kind = res::TextureKind::surface;
    desc.width = params_.BackBufferWidth;
    desc.height = params_.BackBufferHeight;
    desc.format = static_cast<std::uint32_t>(params_.AutoDepthStencilFormat);
    desc.usage = D3DUSAGE_DEPTHSTENCIL;
    desc.device_owned = true;
    HRESULT hr = D3D_OK;
    auto image = make_image(desc, "auto depth", hr);
    if (!image) {
        reason = "auto depth " + hr_text(hr);
        return false;
    }
    auto* surface = new Surface(this, std::move(image));
    rebind(auto_depth_, surface);
    surface->release();
    return true;
}

Device::~Device() {
    // Every queued call runs, the last releases included, and the thread
    // ends; what follows is on this thread alone. Drained first: a queued
    // presentation still names the queue.
    if (queue_) {
        (void)queue_->drain();
        queue_.reset();
    }
    if (core_) {
        if (list_ != nullptr) {
            (void)flush(true);
        }
        (void)core_->wait_idle();
        (void)save_pipelines();
    }
    for (auto& t : textures_) {
        rebind(t, static_cast<Object*>(nullptr));
    }
    for (auto& t : targets_) {
        rebind(t, static_cast<Surface*>(nullptr));
    }
    rebind(depth_, static_cast<Surface*>(nullptr));
    for (auto& s : streams_) {
        rebind(s.buffer, static_cast<VertexBuffer*>(nullptr));
    }
    rebind(indices_, static_cast<IndexBuffer*>(nullptr));
    rebind(declaration_, static_cast<Declaration*>(nullptr));
    for (auto& [fvf, decl] : fvf_declarations_) {
        (void)fvf;
        decl->unbind();
    }
    fvf_declarations_.clear();
    rebind(vertex_shader_, static_cast<VertexShader*>(nullptr));
    rebind(pixel_shader_, static_cast<PixelShader*>(nullptr));
    rebind(auto_depth_, static_cast<Surface*>(nullptr));
    rebind(backbuffer_, static_cast<Surface*>(nullptr));
    rebind(swap_object_, static_cast<SwapChain*>(nullptr));
    retired_.clear();
    blit_temps_.clear();
    // The window is free once the swap chain and its buffers are gone.
    for (auto& b : back_) {
        b.reset();
    }
    swap_.reset();
    // Every texture and buffer of the resource layer is gone: the manager waits
    // for the GPU, then frees its memory (or leaks it, counted).
    if (resources_) {
        const auto& ledger = resources_->ledger();
        const auto summary = std::format(
            "mapped_peak_kib={} video_peak_mib={} readbacks={} "
            "transit_submits={} pool_waits={} renames={} refusals={}",
            ledger.peak_total() / 1024, resources_->stats().video_peak >> 20,
            resources_->stats().readbacks, resources_->stats().transit_submits,
            resources_->stats().pool_waits, resources_->stats().renames,
            resources_->refusals().total());
        resources_.reset();
        // No memory left to the GPU at closing.
        log("d3d12-direct-resources-closed",
            std::format("leaks={} {}", res::ResourceManager::shutdown_leaks(),
                        summary));
    }
    port_.reset();
    if (options_.destroyed != nullptr && initialized_) {
        options_.destroyed(window_, options_.context);
    }
}

// Programs of a listed pipeline, from the same source as those of the draws.
// Fixed-function programs are compiled by the device, not in the source: their
// pipelines wait for their draw.
core::PsoProgramLoader warm_loader(std::shared_ptr<ProgramSource> source) {
    return [source = std::move(source)](
               const core::PsoKey& key) -> std::optional<core::PsoPrograms> {
        if (!source || key.translator_version != sm2::kTranslatorVersion) {
            return std::nullopt;
        }
        core::PsoPrograms programs;
        auto vertex = key.vertex;
        if (vertex.variant == core::ProgramVariant::sprite) {
            auto gs = source->load({{}, core::ProgramVariant::sprite}, {});
            if (!gs) {
                return std::nullopt;
            }
            programs.geometry = std::move(*gs);
            vertex.variant = core::ProgramVariant::base;
        }
        auto vs = source->load(vertex, {});
        if (!vs) {
            return std::nullopt;
        }
        programs.vertex = std::move(*vs);
        if (key.pixel.sha256 != core::Sha256{}) { // else depth only
            auto ps = source->load(key.pixel, {});
            if (!ps) {
                return std::nullopt;
            }
            programs.pixel = std::move(*ps);
        }
        return programs;
    };
}

HRESULT Device::save_pipelines() {
    if (!pso_cache_) {
        return S_FALSE;
    }
    try { // called by the destructor too
        auto saved = pso_cache_->save();
        if (!saved) {
            log("d3d12-direct-pso-save-failed", core::describe(saved.error()));
            return saved.error().result;
        }
        return *saved ? S_OK : S_FALSE;
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
}

void Device::reset_state() {
    rs_ = RenderStates();
    rs_.values[D3DRS_ZENABLE] =
        params_.EnableAutoDepthStencil ? D3DZB_TRUE : D3DZB_FALSE;
    for (auto& s : samplers_) {
        s = SamplerStates();
    }
    samplers_stale_ = 0xffff;
    for (auto& t : textures_) {
        rebind(t, static_cast<Object*>(nullptr));
    }
    rebind(targets_[0], backbuffer_);
    for (std::size_t i = 1; i < targets_.size(); ++i) {
        rebind(targets_[i], static_cast<Surface*>(nullptr));
    }
    rebind(depth_, auto_depth_);
    for (auto& s : streams_) {
        rebind(s.buffer, static_cast<VertexBuffer*>(nullptr));
        s = Stream{};
    }
    rebind(indices_, static_cast<IndexBuffer*>(nullptr));
    rebind(declaration_, static_cast<Declaration*>(nullptr));
    fvf_ = 0;
    rebind(vertex_shader_, static_cast<VertexShader*>(nullptr));
    rebind(pixel_shader_, static_cast<PixelShader*>(nullptr));
    viewport_to_target();
    clip_planes_ = {};
    pso_dirty_ = targets_dirty_ = textures_dirty_ = samplers_dirty_ = true;
    fixed_dirty_ = viewport_dirty_ = dynamic_dirty_ = true;
}

void Device::viewport_to_target() {
    UINT w = params_.BackBufferWidth;
    UINT h = params_.BackBufferHeight;
    if (targets_[0] != nullptr) {
        const Image& i = resolve(*targets_[0]);
        w = i.level_width(targets_[0]->level());
        h = i.level_height(targets_[0]->level());
    }
    viewport_ = {0, 0, w, h, 0.0F, 1.0F};
    scissor_ = {0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
    viewport_dirty_ = fixed_dirty_ = true;
}

bool Device::begin_list() {
    LARGE_INTEGER before{}, after{};
    QueryPerformanceCounter(&before);
    auto list = commands_->begin(*core_);
    QueryPerformanceCounter(&after);
    if (census_)
        census_->begin_ticks += after.QuadPart - before.QuadPart;
    if (!list) {
        log("d3d12-direct-command-list-failed", core::describe(list.error()));
        list_ = nullptr;
        note_removal();
        return false;
    }
    list_ = *list;
    for (auto* q : active_queries_)
        q->reopen(list_);
    ID3D12DescriptorHeap* heaps[] = {gpu_srv_heap_.Get(),
                                     gpu_sampler_heap_.Get()};
    list_->SetDescriptorHeaps(2, heaps);
    list_->SetGraphicsRootSignature(root_.object.Get());
    pso_ = nullptr;
    bound_ = {};
    topology_ = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    targets_dirty_ = textures_dirty_ = samplers_dirty_ = true;
    fixed_dirty_ = viewport_dirty_ = dynamic_dirty_ = true;
    pso_dirty_ = true;
    fixed_batch_ = ~0ULL;
    if (census_) {
        census_->timer.begin(list_); // once per frame
    }
    return true;
}

std::optional<std::uint64_t> Device::submit_list(bool notify) {
    if (list_ == nullptr) {
        return std::nullopt;
    }
    resources_->flush_barriers();
    for (auto* q : active_queries_)
        q->close_segment(list_);
    auto fence = commands_->submit(*core_);
    list_ = nullptr;
    if (!fence) {
        log("d3d12-direct-submit-failed", core::describe(fence.error()));
        note_removal();
        return std::nullopt;
    }
    upload_->close(*fence);
    srv_ring_.close(*fence);
    open_srv_ = 0;
    open_upload_ = 0;
    if (notify) {
        resources_->on_submitted(*fence);
    }
    return *fence;
}

bool Device::flush(bool wait) {
    const auto fence = submit_list(true);
    if (!fence) {
        return false;
    }
    ++stats_.flushes;
    if (wait) {
        LARGE_INTEGER before{}, after{};
        QueryPerformanceCounter(&before);
        (void)core_->wait(*fence);
        QueryPerformanceCounter(&after);
        if (census_)
            census_->flush_ticks += after.QuadPart - before.QuadPart;
    }
    retire_completed();
    return begin_list();
}

void Device::retire_completed() {
    const auto done = core_->completed();
    upload_->retire(done);
    srv_ring_.retire(done);
    while (!retired_.empty() && retired_.front().fence <= done) {
        auto& r = retired_.front();
        if (r.image) {
            for (const auto& v : r.image->srv) {
                srv_pool_.release(v);
            }
            auto& pool = r.image->is_depth() ? dsv_pool_ : rtv_pool_;
            for (const auto& v : r.image->views) {
                pool.release(v);
            }
            for (const auto& v : r.image->srgb_views) {
                rtv_pool_.release(v);
            }
        }
        retired_.pop_front();
    }
    resources_->retire();
}

void Device::retire(std::shared_ptr<Image> image) {
    if (!image || image->backbuffer) {
        return;
    }
    Guard guard(this);
    Retired r;
    r.fence = core_ ? core_->pending() : 0;
    r.image = std::move(image);
    retired_.push_back(std::move(r));
}

std::shared_ptr<Image> Device::make_image(const res::TextureDesc& desc,
                                          const char* what, HRESULT& hr) {
    auto created = resources_->create_texture(desc);
    if (!created) {
        hr = resource_refusal(what, created.error());
        return nullptr;
    }
    auto image = std::make_shared<Image>();
    image->tex = std::move(*created);
    const auto& t = *image->tex;
    image->format = &t.format();
    image->d3d9 = static_cast<D3DFORMAT>(desc.format);
    image->width = desc.width;
    image->height = desc.height;
    image->depth = t.level_depth(0);
    image->levels = t.levels();
    image->faces = t.faces();
    image->samples = t.samples();
    image->usage = desc.usage;
    image->pool = static_cast<D3DPOOL>(desc.pool);
    image->cube = desc.kind == res::TextureKind::cube;
    image->volume = desc.kind == res::TextureKind::volume;
    hr = D3D_OK;
    return image;
}

D3D12_CPU_DESCRIPTOR_HANDLE Device::target_view(Image& image, UINT sub,
                                                bool srgb) {
    srgb = srgb && !image.is_depth() &&
           image.format->target_srgb != DXGI_FORMAT_UNKNOWN;
    auto& views = srgb ? image.srgb_views : image.views;
    if (sub < views.size() && views[sub].ptr != 0) {
        return views[sub];
    }
    if (views.size() < image.count()) {
        views.resize(image.count());
    }
    const UINT level = sub % image.levels;
    const UINT face = sub / image.levels;
    ID3D12Resource* resource = image.resource();
    if (image.tex && resource == nullptr) {
        // Deferred render target (resource policy): its resource now.
        if (auto made = resources_->materialise(*image.tex); !made) {
            (void)resource_refusal("target view", made.error());
            return {};
        }
        resource = image.resource();
    }
    if (resource == nullptr) {
        return {};
    }
    if (image.is_depth()) {
        const auto handle = dsv_pool_.allocate();
        if (handle.ptr == 0) {
            return handle;
        }
        const auto v = image.tex->dsv_desc(level, face);
        core_->device()->CreateDepthStencilView(resource, &v, handle);
        views[sub] = handle;
        return handle;
    }
    const auto handle = rtv_pool_.allocate();
    if (handle.ptr == 0) {
        return handle;
    }
    if (image.tex) {
        const auto v = image.tex->rtv_desc(level, face, srgb);
        core_->device()->CreateRenderTargetView(resource, &v, handle);
    } else {
        D3D12_RENDER_TARGET_VIEW_DESC v{};
        v.Format =
            srgb ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8A8_UNORM;
        v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        core_->device()->CreateRenderTargetView(resource, &v, handle);
    }
    views[sub] = handle;
    return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE Device::shader_view(Image& image, bool srgb) {
    if (!image.tex || image.cpu_only() || image.samples > 1) {
        return {};
    }
    srgb = srgb && image.tex->has_srgb_view();
    auto& handle = image.srv[srgb ? 1 : 0];
    if (handle.ptr != 0) {
        return handle;
    }
    if (image.resource() == nullptr) {
        if (auto made = resources_->materialise(*image.tex); !made) {
            (void)resource_refusal("shader view", made.error());
            return {};
        }
    }
    handle = srv_pool_.allocate();
    if (handle.ptr == 0) {
        return handle;
    }
    const auto v = image.tex->srv_desc(srgb);
    core_->device()->CreateShaderResourceView(image.resource(), &v, handle);
    return handle;
}

bool Device::transition(Image& image, UINT sub, D3D12_RESOURCE_STATES state) {
    if (list_ == nullptr) {
        return false;
    }
    if (image.tex) {
        auto done = resources_->require(*image.tex, sub, state);
        if (!done) {
            (void)resource_refusal("barrier", done.error());
            return false;
        }
        return true;
    }
    if (image.swap_state == state || !image.swap_buffer) {
        return true;
    }
    // Swap chain buffers: one subresource, followed here.
    resources_->flush_barriers();
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = image.swap_buffer.Get();
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = image.swap_state;
    b.Transition.StateAfter = state;
    list_->ResourceBarrier(1, &b);
    image.swap_state = state;
    ++own_barriers_;
    return true;
}

void Device::barriers_now() {
    if (list_ != nullptr) {
        resources_->flush_barriers();
    }
}

std::expected<core::UploadSpan, std::string>
Device::upload_alloc(std::uint64_t size, std::uint64_t alignment,
                     bool flush_allowed) {
    if (list_ == nullptr) {
        return std::unexpected(std::string("no command list"));
    }
    if (size > kUploadRingBytes / 4) {
        // Too large for the ring: own upload buffer, retired by fence.
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = size;
        rd.Height = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ComPtr<ID3D12Resource> buffer;
        HRESULT hr = core_->device()->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr, IID_PPV_ARGS(&buffer));
        if (FAILED(hr)) {
            return std::unexpected("large upload " + hr_text(hr));
        }
        void* mapped = nullptr;
        hr = buffer->Map(0, nullptr, &mapped);
        if (FAILED(hr)) {
            return std::unexpected("large upload map " + hr_text(hr));
        }
        core::UploadSpan span;
        span.cpu = static_cast<std::byte*>(mapped);
        span.gpu = buffer->GetGPUVirtualAddress();
        span.offset = 0;
        Retired r;
        r.fence = core_->pending();
        r.resource = buffer;
        retired_.push_back(std::move(r));
        return span;
    }
    if (flush_allowed && open_upload_ + size > kUploadRingBytes / 2) {
        if (!flush(false)) {
            return std::unexpected(std::string("flush"));
        }
    }
    auto span = upload_->allocate_waiting(*core_, size, alignment);
    if (!span) {
        return std::unexpected(core::describe(span.error()));
    }
    open_upload_ += size;
    stats_.upload_bytes += size;
    return *span;
}

void Device::present_queued() {
    PresentOutcome outcome;
    try {
        Guard guard(this, false);
        (void)present_locked(nullptr, nullptr, nullptr, nullptr, outcome);
    } catch (...) {
        outcome = {}; // counted below all the same: the game waits for it
    }
    if (outcome.shown) {
        if (outcome.first) {
            first_shown_.store(true, std::memory_order_relaxed);
        }
        frames_shown_.fetch_add(1, std::memory_order_release);
    }
    present_ticks_[frames_done_.load() % present_ticks_.size()] =
        last_present_.load();
    frames_done_.fetch_add(1, std::memory_order_seq_cst);
    queue_->notify();
}

// `from`: the name of the method alone. A std::source_location would put the
// path of this file, so a folder of the builder, in the DLL.
void Device::settle(const char* from) {
    if (queue_->on_consumer() || queue_->idle()) {
        return;
    }
    LARGE_INTEGER start{}, end{};
    QueryPerformanceCounter(&start);
    (void)queue_->drain();
    QueryPerformanceCounter(&end);
    settle_ticks_ += end.QuadPart - start.QuadPart;
    try {
        auto& one = settles_[from];
        ++one.count;
        one.ticks += end.QuadPart - start.QuadPart;
        ++stats_.thread_waits;
    } catch (const std::bad_alloc&) {
        return; // one wait less in the journal
    }
}

HRESULT Device::present_frame(const RECT* source, const RECT* dest, HWND window,
                              const RGNDATA* dirty) {
    PresentOutcome outcome;
    if (options_.overlay && !queue_ && usable())
        options_.overlay(window_, last_present_, options_.context);
    HRESULT result = D3D_OK;
    {
        // The frame census separates Present (including pacing) from
        // the time spent recording the other calls.
        Guard guard(this, false);
        result = present_locked(source, dest, window, dirty, outcome);
    }
    // Outside the device lock: the host's frame policies.
    if (outcome.shown && options_.presented != nullptr) {
        options_.presented(outcome.first, options_.context);
    }
    return result;
}

void Device::set_gamma(const D3DGAMMARAMP& ramp) {
    // The game sends its ramp again for every image of its options.
    if (std::memcmp(&gamma_, &ramp, sizeof(ramp)) == 0) {
        return;
    }
    gamma_ = ramp;
    const auto exponent = gamma_ramp_exponent(ramp.red, ramp.green, ramp.blue);
    if (!exponent) {
        refuse("SetGammaRamp not a power curve");
    }
    gamma_exponent_ = exponent.value_or(1.0F);
    log("d3d12-direct-gamma",
        std::format("exponent={:.4f} green={},{},{}", gamma_exponent_,
                    ramp.green[64], ramp.green[128], ramp.green[192]));
}

HRESULT Device::present_locked(const RECT* source, const RECT* dest,
                               HWND window, const RGNDATA* dirty,
                               PresentOutcome& outcome) {
    if (lost_ != Lost::none) {
        return D3DERR_DEVICELOST;
    }
    if (source != nullptr || dest != nullptr || dirty != nullptr ||
        (window != nullptr && window != window_)) {
        refuse("Present with rectangles or another window");
    }
    if (list_ == nullptr && !begin_list()) {
        return D3DERR_DEVICELOST;
    }
    Image& shown = *back_[swap_->current_index()];
    if (gamma_exponent_ != 1.0F) {
        const RECT whole{0, 0, static_cast<LONG>(shown.width),
                         static_cast<LONG>(shown.height)};
        (void)stretch_draw(shown, 0, 0, whole, shown, 0, whole,
                           StretchFilter::point, gamma_exponent_);
        if (list_ == nullptr) {
            return D3DERR_DEVICELOST;
        }
    }
    capture_if_requested(shown);
    (void)transition(shown, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                     D3D12_RESOURCE_STATE_PRESENT);
    barriers_now();
    census_->timer.end(list_, pending());
    const auto fence = submit_list(true);
    if (!fence) {
        census_->timer.cancel();
        capture_pending_ = false;
        return D3DERR_DEVICELOST;
    }
    LARGE_INTEGER copy_start{};
    if (capture_pending_)
        QueryPerformanceCounter(&copy_start);
    finish_capture(*fence);
    // Keep pacing after submission and capture. Nothing that records
    // graphics work lies between the frame deadline and the DXGI entry.
    LARGE_INTEGER start{}, entry{}, returned{};
    QueryPerformanceCounter(&start);
    if (options_.pace && !queue_) // else the front already did
        options_.pace(window_, options_.context);
    QueryPerformanceCounter(&entry);
    auto presented = swap_->present(sync_interval_);
    QueryPerformanceCounter(&returned);
    if (!presented) {
        last_present_ = 0;
        log("d3d12-direct-present-failed", core::describe(presented.error()));
        note_removal();
        if (lost_ == Lost::none) {
            (void)begin_list();
        }
        return D3DERR_DEVICELOST;
    }
    ++stats_.presents;
    auto& c = *census_;
    const double us = 1e6 / double(c.frequency.QuadPart);
    c.parts.begin = double(std::exchange(c.begin_ticks, 0)) * us;
    c.parts.flush = double(std::exchange(c.flush_ticks, 0)) * us;
    c.parts.cap = double(entry.QuadPart - start.QuadPart) * us;
    c.parts.capture = copy_start.QuadPart
                          ? double(start.QuadPart - copy_start.QuadPart) * us
                          : 0.0;
    const auto resource_us = resources_->stats().readback_wait_us;
    c.parts.resource = double(resource_us - c.last_resource_us);
    c.parts.pipeline = double(stats_.pipeline_us - c.last_pipeline_us);
    c.last_resource_us = resource_us;
    c.last_pipeline_us = stats_.pipeline_us;
    cadence(entry);
    // Between DXGI entries, charge the previous presentation and latency
    // wait, then the current frame cap. Do not count this call twice.
    LARGE_INTEGER t0{}, t1{};
    QueryPerformanceCounter(&t0);
    (void)swap_->wait_frame(1000);
    QueryPerformanceCounter(&t1);
    c.parts.dxgi = double(returned.QuadPart - entry.QuadPart) * us;
    c.parts.latency = double(t1.QuadPart - t0.QuadPart) * us;
    retire_completed();
    if (!begin_list()) {
        return D3DERR_DEVICELOST;
    }
    if (*presented == S_OK) {
        ++stats_.presents_shown;
        outcome.shown = true;
        outcome.first = !presented_once_;
        presented_once_ = true;
    }
    return D3D_OK;
}

void Device::cadence(LARGE_INTEGER now) {
    constexpr std::uint64_t kCadenceFrames = 600;
    const auto frequency = census_->frequency;
    double interval = -1.0;
    const auto previous = last_present_.load();
    if (previous != 0 && frequency.QuadPart != 0) {
        const double us = static_cast<double>(now.QuadPart - previous) * 1.0e6 /
                          static_cast<double>(frequency.QuadPart);
        window_sum_us_ += us;
        window_max_us_ = std::max(window_max_us_, us);
        ++window_frames_;
        interval = us;
    }
    last_present_ = now.QuadPart;
    census_frame(interval);
    if (window_frames_ < kCadenceFrames) {
        return;
    }
    const auto frames = static_cast<double>(window_frames_);
    log("d3d12-direct-cadence",
        std::format(
            "frames={} mean_us={:.0f} max_us={:.0f} "
            "draws_per_frame={:.0f} skipped={} refusals={} "
            "pipelines={} flushes={} timed_calls={} timed_method_us={:.0f} "
            "standard_msaa={} raw_conversions={} raw_bytes={} raw_readbacks={}",
            window_frames_, window_sum_us_ / frames, window_max_us_,
            static_cast<double>(stats_.draws - window_draws_) / frames,
            stats_.skipped_draws, stats_.refusals, stats_.pipelines_created,
            stats_.flushes, stats_.method_calls,
            double(stats_.method_ticks) * 1.0e6 / double(frequency.QuadPart),
            stats_.msaa_standard, stats_.raw_conversions, stats_.raw_bytes,
            stats_.raw_readbacks));
    log_readbacks();
    window_frames_ = 0;
    window_sum_us_ = 0.0;
    window_max_us_ = 0.0;
    window_draws_ = stats_.draws;
}

// What was read back from the GPU since the last line, longest wait
// first, after the totals since the creation. The own copies of a swap chain
// buffer are not here.
void Device::log_readbacks() {
    auto sites = resources_->take_readback_sites();
    std::ranges::sort(sites, std::ranges::greater{},
                      &res::ReadbackSite::wait_us);
    std::string text =
        std::format("total={} wait_us={}", resources_->stats().readbacks,
                    resources_->stats().readback_wait_us);
    for (std::size_t i = 0; i < std::min<std::size_t>(6, sites.size()); ++i) {
        const auto& s = sites[i];
        text += std::format(" {}:{}x{}/f{:x}/u{:x}/p{}={}@{}",
                            s.texture ? "tex" : "buf", s.width, s.height,
                            s.format, s.usage, s.pool, s.count, s.wait_us);
    }
    text += std::format(" kept_buffers={} kept_kib={}",
                        resources_->stats().buffers_kept,
                        resources_->stats().buffer_bytes_kept >> 10);
    if (queue_) {
        text += std::format(" front_buffers={} front_kib={} front_writes={}",
                            resources_->stats().front_copies,
                            resources_->stats().front_bytes >> 10,
                            resources_->stats().front_writes);
    }
    log("d3d12-direct-readbacks", text);
    if (!pso_cache_ || !options_.warm_pipelines || warm_logged_) {
        return;
    }
    const auto free_mib = [] {
        MEMORYSTATUSEX memory{};
        memory.dwLength = sizeof(memory);
        return GlobalMemoryStatusEx(&memory) != 0 ? memory.ullAvailVirtual >> 20
                                                  : 0;
    };
    if (!warm_started_) {
        // Not at the creation: the host still places its hooks then, for which
        // it suspends every thread of the process, and the driver runs short
        // lived threads of its own while pipelines are built.
        warm_started_ = true;
        log("d3d12-direct-warm-up",
            std::format("start presents={} va_free_mib={}", stats_.presents,
                        free_mib()));
        try {
            pso_cache_->warm_up(root_.object.Get(),
                                warm_loader(options_.programs));
        } catch (const std::bad_alloc&) {
            warm_logged_ = true; // no warm-up: the draws build, as before
        }
    } else {
        const auto w = pso_cache_->warm_up_state();
        log("d3d12-direct-warm-up",
            std::format("listed={} ready={} skipped={} failed={} us={} "
                        "finished={} va_free_mib={}",
                        w.listed, w.ready, w.skipped, w.failed, w.us,
                        w.finished ? 1 : 0, free_mib()));
        warm_logged_ = w.finished;
    }
}

FrameCounters Device::census_totals() const {
    FrameCounters c;
    const auto& r = resources_->stats();
    c.draws = stats_.draws;
    c.skipped = stats_.skipped_draws;
    c.refusals = stats_.refusals;
    c.pipelines = stats_.pipelines_created;
    c.pipeline_us = stats_.pipeline_us;
    c.flushes = stats_.flushes;
    c.barriers = r.barriers + own_barriers_;
    c.view_tables = stats_.view_tables;
    c.upload_bytes = stats_.upload_bytes + r.upload_bytes;
    c.readbacks = r.readbacks + stats_.readbacks;
    c.stretch_draws = stats_.stretch_draws;
    c.hazards = stats_.hazards;
    return c;
}

void Device::unbind_all() {
    for (auto& t : textures_) {
        rebind(t, static_cast<Object*>(nullptr));
    }
    for (auto& t : targets_) {
        rebind(t, static_cast<Surface*>(nullptr));
    }
    rebind(depth_, static_cast<Surface*>(nullptr));
    for (auto& s : streams_) {
        rebind(s.buffer, static_cast<VertexBuffer*>(nullptr));
        s = Stream{};
    }
    rebind(indices_, static_cast<IndexBuffer*>(nullptr));
    rebind(declaration_, static_cast<Declaration*>(nullptr));
    fvf_ = 0;
    rebind(vertex_shader_, static_cast<VertexShader*>(nullptr));
    rebind(pixel_shader_, static_cast<PixelShader*>(nullptr));
    for (auto& t : blit_temps_) {
        retire(std::move(t));
    }
    blit_temps_.clear();
}

void Device::capture_if_requested(Image& shown) {
    capture_pending_ = false;
    if (options_.capture_wanted == nullptr ||
        options_.capture_ready == nullptr ||
        !options_.capture_wanted(options_.context)) {
        return;
    }
    D3D12_RESOURCE_DESC rd = shown.resource()->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT rows = 0;
    UINT64 row_bytes = 0;
    UINT64 total = 0;
    core_->device()->GetCopyableFootprints(&rd, 0, 1, 0, &fp, &rows, &row_bytes,
                                           &total);
    if (!capture_buffer_ || capture_bytes_ < total) {
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
        D3D12_RESOURCE_DESC bd{};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = total;
        bd.Height = 1;
        bd.DepthOrArraySize = 1;
        bd.MipLevels = 1;
        bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        capture_buffer_.Reset();
        if (FAILED(core_->device()->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST,
                nullptr, IID_PPV_ARGS(&capture_buffer_)))) {
            log("d3d12-direct-capture-failed", "read-back buffer");
            return;
        }
        capture_bytes_ = total;
    }
    (void)transition(shown, 0, D3D12_RESOURCE_STATE_COPY_SOURCE);
    barriers_now();
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = shown.resource();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource = capture_buffer_.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = fp;
    list_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    capture_width_ = fp.Footprint.Width;
    capture_height_ = rows;
    capture_pitch_ = fp.Footprint.RowPitch;
    capture_pending_ = true;
}

void Device::finish_capture(std::uint64_t fence) {
    if (!capture_pending_) {
        return;
    }
    capture_pending_ = false;
    if (!core_->wait(fence)) {
        log("d3d12-direct-capture-failed", "wait");
        return;
    }
    void* mapped = nullptr;
    if (FAILED(capture_buffer_->Map(0, nullptr, &mapped))) {
        log("d3d12-direct-capture-failed", "map");
        return;
    }
    options_.capture_ready(static_cast<const std::byte*>(mapped),
                           capture_width_, capture_height_, capture_pitch_,
                           options_.context);
    const D3D12_RANGE nothing{0, 0};
    capture_buffer_->Unmap(0, &nothing);
    ++stats_.captures;
}

void Device::census_frame(double interval_us) {
    auto& c = *census_;
    double gpu_us = 0.0; // of the frames ended since the last presentation
    c.timer.collect(core_->completed(), [&](double us) {
        c.block.add_gpu(us);
        gpu_us += us;
    });
    if (options_.trace_frames) {
        // Interval, DXGI call, wait for a place, frame cap, GPU, draws.
        c.trace += std::format(
            " {:.0f}/{:.0f}/{:.0f}/{:.0f}/{:.0f}/{}", interval_us, c.parts.dxgi,
            c.parts.latency, c.parts.cap, gpu_us, stats_.draws - c.frame_draws);
        if (++c.traced == 8) {
            log("d3d12-direct-frames", std::exchange(c.trace, {}));
            c.traced = 0;
        }
    }
    const auto frequency = c.frequency;
    const auto ticks = stats_.method_ticks - c.frame_ticks;
    c.frame_ticks = stats_.method_ticks;
    c.waits.add(interval_us, c.parts);
    c.block.add_frame(interval_us, stats_.draws - c.frame_draws,
                      GetForegroundWindow() == window_,
                      timing_ ? double(ticks) * 1e6 / double(frequency.QuadPart)
                              : -1.0,
                      c.parts.cap + c.parts.dxgi + c.parts.latency);
    timing_ = options_.measure_methods && c.block.frames() % kMethodFrames == 0;
    c.frame_draws = stats_.draws;
    if (!c.block.full()) {
        return;
    }
    const FrameCounters now = census_totals();
    FrameCounters d;
    d.draws = now.draws - c.start.draws;
    d.skipped = now.skipped - c.start.skipped;
    d.refusals = now.refusals - c.start.refusals;
    d.pipelines = now.pipelines - c.start.pipelines;
    d.pipeline_us = now.pipeline_us - c.start.pipeline_us;
    d.flushes = now.flushes - c.start.flushes;
    d.barriers = now.barriers - c.start.barriers;
    d.view_tables = now.view_tables - c.start.view_tables;
    d.upload_bytes = now.upload_bytes - c.start.upload_bytes;
    d.readbacks = now.readbacks - c.start.readbacks;
    d.stretch_draws = now.stretch_draws - c.start.stretch_draws;
    d.hazards = now.hazards - c.start.hazards;
    log("d3d12-direct-census",
        c.block.take_line(c.blocks, d, resources_->ledger().total() / 1024,
                          resources_->stats().video_bytes >> 20));
    log("d3d12-direct-interval", c.waits.take(c.blocks));
    ++c.blocks;
    ++stats_.census_blocks;
    c.start = now;
}

HRESULT STDMETHODCALLTYPE Device::Present(const RECT* source, const RECT* dest,
                                          HWND window, const RGNDATA* dirty) {
    return present_frame(source, dest, window, dirty);
}

HRESULT STDMETHODCALLTYPE Device::Reset(D3DPRESENT_PARAMETERS* p) {
    // Refused parameters change nothing: the host is not told either.
    if (const HRESULT checked = check_reset(p); FAILED(checked)) {
        return checked;
    }
    if (options_.before_reset != nullptr) {
        options_.before_reset(shown(), options_.context);
    }
    const HRESULT result = reset_device(p);
    if (SUCCEEDED(result) && options_.after_reset != nullptr) {
        options_.after_reset(shown(), options_.context);
    }
    return result;
}

HRESULT Device::check_reset(D3DPRESENT_PARAMETERS* p) {
    Guard guard(this);
    if (lost_ == Lost::removed) {
        return D3DERR_DEVICELOST; // the D3D12 device does not come back
    }
    if (p == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    if (p->MultiSampleType != D3DMULTISAMPLE_NONE) {
        refuse("Reset multisampled back buffer");
        return D3DERR_INVALIDCALL;
    }
    if (p->BackBufferFormat == D3DFMT_UNKNOWN) {
        p->BackBufferFormat = D3DFMT_X8R8G8B8;
    }
    if (p->BackBufferFormat != D3DFMT_X8R8G8B8 &&
        p->BackBufferFormat != D3DFMT_A8R8G8B8) {
        refuse("Reset back buffer format");
        return D3DERR_INVALIDCALL;
    }
    if (p->EnableAutoDepthStencil) {
        const auto* depth = res::format_entry(p->AutoDepthStencilFormat);
        if (depth == nullptr || depth->kind != res::FormatClass::depth) {
            refuse("Reset auto depth format");
            return D3DERR_INVALIDCALL;
        }
    }
    return D3D_OK;
}

HRESULT Device::reset_device(D3DPRESENT_PARAMETERS* p) {
    Guard guard(this);
    // The device lets go of every object it holds: a resource the
    // application released is then really gone before the D3D9 rule is
    // checked (no D3DPOOL_DEFAULT resource alive).
    unbind_all();
    // A state block still being recorded is dropped with what it holds.
    if (StateBlock* const block = std::exchange(recording_, nullptr)) {
        block->Release();
    }
    last_present_ = 0;
    if (list_ != nullptr) {
        (void)flush(true);
    }
    (void)core_->wait_idle();
    retire_completed();
    note_removal();
    if (lost_ == Lost::removed) {
        return D3DERR_DEVICELOST;
    }
    // From here on a failure leaves the device to be reset again.
    lost_ = Lost::not_reset;
    // Refused while a D3DPOOL_DEFAULT resource of the application is
    // alive (as D3D9 does); otherwise the GPU is idle and the pools trimmed.
    if (auto trimmed = resources_->reset(); !trimmed) {
        return resource_refusal("Reset", trimmed.error());
    }
    if (p->BackBufferWidth == 0 || p->BackBufferHeight == 0) {
        RECT client{};
        GetClientRect(window_, &client);
        p->BackBufferWidth = std::max<LONG>(1, client.right - client.left);
        p->BackBufferHeight = std::max<LONG>(1, client.bottom - client.top);
    }
    p->BackBufferCount = 1;
    // Drop every reference to the buffers before resizing.
    for (auto& b : back_) {
        if (b) {
            for (auto& v : b->views) {
                rtv_pool_.release(v);
            }
            for (auto& v : b->srgb_views) {
                rtv_pool_.release(v);
            }
            b->views.clear();
            b->srgb_views.clear();
            b->swap_buffer.Reset();
        }
    }
    params_ = *p;
    sync_interval_ = p->PresentationInterval == D3DPRESENT_INTERVAL_IMMEDIATE
                         ? 0U
                     : p->PresentationInterval == D3DPRESENT_INTERVAL_TWO ? 2U
                                                                          : 1U;
    if (std::exchange(fail_next_reset_, false)) {
        log("d3d12-direct-reset-failed", "injected by the trial");
        return D3DERR_DEVICELOST;
    }
    auto resized = swap_->resize(p->BackBufferWidth, p->BackBufferHeight);
    if (!resized) {
        log("d3d12-direct-reset-failed", core::describe(resized.error()));
        return D3DERR_DEVICELOST;
    }
    std::string reason;
    if (!create_backbuffers(reason)) {
        log("d3d12-direct-reset-failed", reason);
        return D3DERR_DEVICELOST;
    }
    rebind(auto_depth_, static_cast<Surface*>(nullptr));
    if (p->EnableAutoDepthStencil && !create_auto_depth(reason)) {
        log("d3d12-direct-reset-failed", reason);
        return D3DERR_DEVICELOST;
    }
    lost_ = Lost::none;
    presented_once_ = false;
    reset_state();
    census_->parts = {};
    last_present_ = 0;
    window_frames_ = 0;
    window_draws_ = stats_.draws;
    window_sum_us_ = window_max_us_ = 0;
    apply_fpu_contract();
    return D3D_OK;
}

UINT STDMETHODCALLTYPE Device::GetAvailableTextureMem() {
    const auto bytes = core_->adapter().DedicatedVideoMemory;
    return static_cast<UINT>(std::min<std::uint64_t>(bytes, 0x7ff00000ULL) &
                             ~0xfffffULL);
}

HRESULT STDMETHODCALLTYPE Device::GetDeviceCaps(D3DCAPS9* caps) {
    if (caps == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    const HRESULT hr = factory_->GetDeviceCaps(adapter_, type_, caps);
    if (SUCCEEDED(hr)) {
        caps->NumSimultaneousRTs = std::min<DWORD>(caps->NumSimultaneousRTs, 4);
        caps->MaxStreams = std::min<DWORD>(caps->MaxStreams, 16);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Device::GetDisplayMode(UINT swap,
                                                 D3DDISPLAYMODE* mode) {
    if (swap != 0 || mode == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    return factory_->GetAdapterDisplayMode(adapter_, mode);
}

// ---------------------------------------------------------------------------
// Device: resources

HRESULT STDMETHODCALLTYPE Device::CreateTexture(UINT width, UINT height,
                                                UINT levels, DWORD usage,
                                                D3DFORMAT format, D3DPOOL pool,
                                                IDirect3DTexture9** out,
                                                HANDLE* shared) {
    Guard guard(this);
    if (out == nullptr || width == 0 || height == 0) {
        return D3DERR_INVALIDCALL;
    }
    *out = nullptr;
    if (shared != nullptr) {
        refuse("CreateTexture shared handle");
        return D3DERR_INVALIDCALL;
    }
    if ((usage & D3DUSAGE_AUTOGENMIPMAP) != 0) {
        // Automatic mip generation not reproduced (declared, counted): one
        // level, which is also what GetLevelCount shows in D3D9.
        levels = 1;
        refuse("CreateTexture autogenmipmap reduced to one level");
    }
    res::TextureDesc desc;
    desc.kind = res::TextureKind::texture;
    desc.width = width;
    desc.height = height;
    desc.levels = levels;
    desc.format = static_cast<std::uint32_t>(format);
    desc.usage = usage & ~static_cast<DWORD>(D3DUSAGE_AUTOGENMIPMAP);
    desc.pool = static_cast<res::Pool>(pool);
    try {
        HRESULT hr = D3D_OK;
        auto image = make_image(desc, "CreateTexture", hr);
        if (!image) {
            return hr;
        }
        image->usage = usage;
        ++stats_.textures;
        *out = new Texture(this, std::move(image));
        return D3D_OK;
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
}

HRESULT STDMETHODCALLTYPE
Device::CreateVolumeTexture(UINT width, UINT height, UINT depth, UINT levels,
                            DWORD usage, D3DFORMAT format, D3DPOOL pool,
                            IDirect3DVolumeTexture9** out, HANDLE* shared) {
    Guard guard(this);
    if (out == nullptr || !width || !height || !depth) {
        return D3DERR_INVALIDCALL;
    }
    *out = nullptr;
    if (shared != nullptr) {
        refuse("CreateVolumeTexture shared handle");
        return D3DERR_INVALIDCALL;
    }
    if ((usage & D3DUSAGE_AUTOGENMIPMAP) != 0) {
        levels = 1;
        refuse("CreateVolumeTexture autogenmipmap reduced to one level");
    }
    res::TextureDesc desc;
    desc.kind = res::TextureKind::volume;
    desc.width = width;
    desc.depth = depth;
    desc.height = height;
    desc.levels = levels;
    desc.format = static_cast<std::uint32_t>(format);
    desc.usage = usage & ~static_cast<DWORD>(D3DUSAGE_AUTOGENMIPMAP);
    desc.pool = static_cast<res::Pool>(pool);
    try {
        HRESULT hr = D3D_OK;
        auto image = make_image(desc, "CreateVolumeTexture", hr);
        if (!image) {
            return hr;
        }
        image->usage = usage;
        ++stats_.textures;
        *out = new VolumeTexture(this, std::move(image));
        return D3D_OK;
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
}

HRESULT STDMETHODCALLTYPE Device::CreateCubeTexture(
    UINT edge, UINT levels, DWORD usage, D3DFORMAT format, D3DPOOL pool,
    IDirect3DCubeTexture9** out, HANDLE* shared) {
    Guard guard(this);
    if (out == nullptr || edge == 0) {
        return D3DERR_INVALIDCALL;
    }
    *out = nullptr;
    if (shared != nullptr) {
        refuse("CreateCubeTexture shared handle");
        return D3DERR_INVALIDCALL;
    }
    if ((usage & D3DUSAGE_AUTOGENMIPMAP) != 0) {
        levels = 1;
        refuse("CreateCubeTexture autogenmipmap reduced to one level");
    }
    res::TextureDesc desc;
    desc.kind = res::TextureKind::cube;
    desc.width = edge;
    desc.height = edge;
    desc.levels = levels;
    desc.format = static_cast<std::uint32_t>(format);
    desc.usage = usage & ~static_cast<DWORD>(D3DUSAGE_AUTOGENMIPMAP);
    desc.pool = static_cast<res::Pool>(pool);
    try {
        HRESULT hr = D3D_OK;
        auto image = make_image(desc, "CreateCubeTexture", hr);
        if (!image) {
            return hr;
        }
        image->usage = usage;
        ++stats_.textures;
        *out = new CubeTexture(this, std::move(image));
        return D3D_OK;
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
}

HRESULT STDMETHODCALLTYPE
Device::CreateVertexBuffer(UINT length, DWORD usage, DWORD fvf, D3DPOOL pool,
                           IDirect3DVertexBuffer9** out, HANDLE* shared) {
    Guard guard(this);
    if (out == nullptr || length == 0 || shared != nullptr) {
        return D3DERR_INVALIDCALL;
    }
    *out = nullptr;
    res::BufferDesc bd;
    bd.bytes = length;
    bd.usage = usage;
    bd.pool = static_cast<res::Pool>(pool);
    auto data = resources_->create_buffer(bd);
    if (!data) {
        return resource_refusal("CreateVertexBuffer", data.error());
    }
    D3DVERTEXBUFFER_DESC desc{
        D3DFMT_VERTEXDATA, D3DRTYPE_VERTEXBUFFER, usage, pool, length, fvf};
    try {
        *out =
            new VertexBuffer(this, Kind::vertex_buffer, std::move(*data), desc);
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::CreateIndexBuffer(UINT length, DWORD usage,
                                                    D3DFORMAT format,
                                                    D3DPOOL pool,
                                                    IDirect3DIndexBuffer9** out,
                                                    HANDLE* shared) {
    Guard guard(this);
    if (out == nullptr || length == 0 || shared != nullptr ||
        (format != D3DFMT_INDEX16 && format != D3DFMT_INDEX32)) {
        return D3DERR_INVALIDCALL;
    }
    *out = nullptr;
    res::BufferDesc bd;
    bd.bytes = length;
    bd.usage = usage;
    bd.pool = static_cast<res::Pool>(pool);
    bd.format = static_cast<std::uint32_t>(format);
    auto data = resources_->create_buffer(bd);
    if (!data) {
        return resource_refusal("CreateIndexBuffer", data.error());
    }
    D3DINDEXBUFFER_DESC desc{format, D3DRTYPE_INDEXBUFFER, usage, pool, length};
    try {
        *out =
            new IndexBuffer(this, Kind::index_buffer, std::move(*data), desc);
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::CreateRenderTarget(
    UINT width, UINT height, D3DFORMAT format, D3DMULTISAMPLE_TYPE multisample,
    DWORD quality, BOOL lockable, IDirect3DSurface9** out, HANDLE* shared) {
    Guard guard(this);
    if (out == nullptr || width == 0 || height == 0 || shared != nullptr) {
        return D3DERR_INVALIDCALL;
    }
    *out = nullptr;
    res::TextureDesc desc;
    desc.kind = res::TextureKind::surface;
    desc.width = width;
    desc.height = height;
    desc.format = static_cast<std::uint32_t>(format);
    desc.usage = D3DUSAGE_RENDERTARGET;
    desc.multisample = static_cast<std::uint32_t>(multisample);
    // Colour and depth must share a quality supported by both. The resource
    // layer verifies support for index zero on the actual D3D12 adapter.
    desc.quality = multisample == D3DMULTISAMPLE_4_SAMPLES ? 0 : quality;
    if (desc.quality != quality)
        ++stats_.msaa_standard;
    desc.lockable = lockable != FALSE;
    try {
        HRESULT hr = D3D_OK;
        auto image = make_image(desc, "CreateRenderTarget", hr);
        if (!image) {
            return hr;
        }
        *out = new Surface(this, std::move(image));
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::CreateDepthStencilSurface(
    UINT width, UINT height, D3DFORMAT format, D3DMULTISAMPLE_TYPE multisample,
    DWORD quality, BOOL, IDirect3DSurface9** out, HANDLE* shared) {
    Guard guard(this);
    if (out == nullptr || width == 0 || height == 0 || shared != nullptr) {
        return D3DERR_INVALIDCALL;
    }
    *out = nullptr;
    res::TextureDesc desc;
    desc.kind = res::TextureKind::surface;
    desc.width = width;
    desc.height = height;
    desc.format = static_cast<std::uint32_t>(format);
    desc.usage = D3DUSAGE_DEPTHSTENCIL;
    desc.multisample = static_cast<std::uint32_t>(multisample);
    // Colour and depth must share a quality supported by both. The resource
    // layer verifies support for index zero on the actual D3D12 adapter.
    desc.quality = multisample == D3DMULTISAMPLE_4_SAMPLES ? 0 : quality;
    if (desc.quality != quality)
        ++stats_.msaa_standard;
    try {
        HRESULT hr = D3D_OK;
        auto image = make_image(desc, "CreateDepthStencilSurface", hr);
        if (!image) {
            return hr;
        }
        *out = new Surface(this, std::move(image));
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::CreateOffscreenPlainSurface(
    UINT width, UINT height, D3DFORMAT format, D3DPOOL pool,
    IDirect3DSurface9** out, HANDLE* shared) {
    Guard guard(this);
    if (out == nullptr || width == 0 || height == 0 || shared != nullptr) {
        return D3DERR_INVALIDCALL;
    }
    *out = nullptr;
    if (pool == D3DPOOL_MANAGED) {
        // D3D9 refuses MANAGED offscreen plain surfaces.
        refuse("CreateOffscreenPlainSurface managed");
        return D3DERR_INVALIDCALL;
    }
    res::TextureDesc desc;
    desc.kind = res::TextureKind::surface;
    desc.width = width;
    desc.height = height;
    desc.format = static_cast<std::uint32_t>(format);
    desc.pool = static_cast<res::Pool>(pool);
    desc.lockable = true;
    try {
        HRESULT hr = D3D_OK;
        auto image = make_image(desc, "CreateOffscreenPlainSurface", hr);
        if (!image) {
            return hr;
        }
        *out = new Surface(this, std::move(image));
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::UpdateSurface(IDirect3DSurface9* source,
                                                const RECT* rect,
                                                IDirect3DSurface9* dest,
                                                const POINT* point) {
    Guard guard(this);
    auto* s = find_object<Surface>(source, Kind::surface);
    auto* d = find_object<Surface>(dest, Kind::surface);
    if (s == nullptr || d == nullptr || rect != nullptr || point != nullptr) {
        refuse("UpdateSurface partial or foreign");
        return D3DERR_INVALIDCALL;
    }
    Image& si = *s->image();
    Image& di = *d->image();
    // D3D9: from a SYSTEMMEM surface to a DEFAULT one of the same format and
    // size; the whole level is sent through the resource layer.
    if (!si.cpu_only() || !di.tex || di.cpu_only() || si.d3d9 != di.d3d9 ||
        si.level_width(s->level()) != di.level_width(d->level()) ||
        si.level_height(s->level()) != di.level_height(d->level())) {
        refuse("UpdateSurface mismatch");
        return D3DERR_INVALIDCALL;
    }
    return copy_level(si, s->level(), s->face(), di, d->level(), d->face(),
                      "UpdateSurface");
}

HRESULT STDMETHODCALLTYPE Device::UpdateTexture(IDirect3DBaseTexture9* source,
                                                IDirect3DBaseTexture9* dest) {
    Guard guard(this);
    Object* so = find_any(source);
    Object* dob = find_any(dest);
    if (so == nullptr || dob == nullptr || so->kind() != dob->kind() ||
        (so->kind() != Kind::texture && so->kind() != Kind::cube &&
         so->kind() != Kind::volume)) {
        refuse("UpdateTexture kinds");
        return D3DERR_INVALIDCALL;
    }
    const auto& si = texture_image(so);
    const auto& di = texture_image(dob);
    if (!si->cpu_only() || di->cpu_only() || si->d3d9 != di->d3d9 ||
        si->width != di->width || si->height != di->height ||
        si->depth != di->depth || si->levels < di->levels) {
        refuse("UpdateTexture mismatch");
        return D3DERR_INVALIDCALL;
    }
    for (UINT f = 0; f < di->faces; ++f) {
        for (UINT l = 0; l < di->levels; ++l) {
            const HRESULT hr =
                copy_level(*si, l, f, *di, l, f, "UpdateTexture");
            if (FAILED(hr)) {
                return hr;
            }
        }
    }
    return D3D_OK;
}

HRESULT Device::copy_level(Image& source, UINT source_level, UINT source_face,
                           Image& dest, UINT dest_level, UINT dest_face,
                           const char* what) {
    // The source lives in CPU memory (SYSTEMMEM): its lock gives its bytes
    // without GPU work; the destination receives them as an upload of the
    // resource layer, recorded in call order.
    auto from =
        source.tex->lock(source_level, source_face, nullptr, D3DLOCK_READONLY);
    if (!from) {
        return resource_refusal(what, from.error());
    }
    const auto w = dest.level_width(dest_level);
    const auto h = dest.level_height(dest_level);
    const res::Box box{0, 0, 0, w, h, dest.tex->level_depth(dest_level)};
    auto sent =
        resources_->write(*dest.tex, dest.sub(dest_level, dest_face), box,
                          from->bits, from->row_pitch, from->slice_pitch);
    (void)source.tex->unlock(source_level, source_face);
    touch_states();
    if (!sent) {
        return resource_refusal(what, sent.error());
    }
    return D3D_OK;
}

HRESULT Device::readback(Image& source, UINT sub, Image& dest, UINT dest_sub) {
    // A swap chain buffer, not a resource of the resource layer: copied here.
    const UINT dest_level = dest_sub % dest.levels;
    const UINT dest_face = dest_sub / dest.levels;
    auto out = dest.tex->lock(dest_level, dest_face, nullptr, 0);
    if (!out) {
        return resource_refusal("GetRenderTargetData", out.error());
    }
    const auto unlock = [&] { (void)dest.tex->unlock(dest_level, dest_face); };
    D3D12_RESOURCE_DESC rd = source.resource()->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT rows = 0;
    UINT64 row_bytes = 0;
    UINT64 total = 0;
    core_->device()->GetCopyableFootprints(&rd, sub, 1, 0, &fp, &rows,
                                           &row_bytes, &total);
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = total;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> buffer;
    HRESULT hr = core_->device()->CreateCommittedResource(
        &hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
        IID_PPV_ARGS(&buffer));
    if (FAILED(hr)) {
        unlock();
        return hr;
    }
    if (list_ == nullptr) {
        unlock();
        return D3DERR_DEVICELOST;
    }
    const auto before = source.swap_state;
    (void)transition(source, sub, D3D12_RESOURCE_STATE_COPY_SOURCE);
    barriers_now();
    D3D12_TEXTURE_COPY_LOCATION src{};
    src.pResource = source.resource();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.SubresourceIndex = sub;
    D3D12_TEXTURE_COPY_LOCATION dst{};
    dst.pResource = buffer.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = fp;
    list_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    (void)transition(source, sub, before);
    touch_states();
    ++stats_.readbacks;
    if (!flush(true)) {
        unlock();
        return D3DERR_DEVICELOST;
    }
    void* mapped = nullptr;
    hr = buffer->Map(0, nullptr, &mapped);
    if (FAILED(hr)) {
        unlock();
        return hr;
    }
    const std::size_t pitch = out->row_pitch;
    const auto copy =
        std::min<std::size_t>(pitch, static_cast<std::size_t>(row_bytes));
    for (UINT r = 0; r < rows; ++r) {
        std::memcpy(out->bits + r * pitch,
                    static_cast<const std::byte*>(mapped) +
                        static_cast<std::size_t>(r) * fp.Footprint.RowPitch,
                    copy);
    }
    buffer->Unmap(0, nullptr);
    unlock();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetRenderTargetData(IDirect3DSurface9* target,
                                                      IDirect3DSurface9* dest) {
    Guard guard(this);
    auto* s = find_object<Surface>(target, Kind::surface);
    auto* d = find_object<Surface>(dest, Kind::surface);
    if (s == nullptr || d == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    if (lost_ != Lost::none) {
        return D3DERR_DEVICELOST;
    }
    Image& si = resolve(*s);
    Image& di = *d->image();
    // D3D9: a render target (not multisampled) into a SYSTEMMEM surface of
    // the same size and format.
    if (si.cpu_only() || si.samples > 1 || !di.cpu_only() ||
        si.level_width(s->level()) != di.width ||
        si.level_height(s->level()) != di.height ||
        si.format->unit_bytes != di.format->unit_bytes ||
        si.format->block != di.format->block) {
        refuse("GetRenderTargetData mismatch");
        return D3DERR_INVALIDCALL;
    }
    if (!si.tex) {
        return readback(si, 0, di, d->sub());
    }
    // A render target of the resource layer: its synchronous read back
    // (counted).
    auto out = di.tex->lock(d->level(), d->face(), nullptr, 0);
    if (!out) {
        return resource_refusal("GetRenderTargetData", out.error());
    }
    const res::Box box{0, 0, 0, di.width, di.height, 1};
    auto read = resources_->read_back(*si.tex, s->sub(), box, out->bits,
                                      out->row_pitch, out->slice_pitch);
    (void)di.tex->unlock(d->level(), d->face());
    touch_states();
    if (!read) {
        return resource_refusal("GetRenderTargetData", read.error());
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::StretchRect(IDirect3DSurface9* source,
                                              const RECT* source_rect,
                                              IDirect3DSurface9* dest,
                                              const RECT* dest_rect,
                                              D3DTEXTUREFILTERTYPE filter) {
    Guard guard(this);
    auto* s = find_object<Surface>(source, Kind::surface);
    auto* d = find_object<Surface>(dest, Kind::surface);
    if (s == nullptr || d == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    if (lost_ != Lost::none) {
        return D3D_OK;
    }
    if (list_ == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    const auto mode = stretch_filter(static_cast<DWORD>(filter));
    if (!mode) {
        refuse("StretchRect filter", std::to_string(filter));
        return D3DERR_INVALIDCALL;
    }
    Image& si = resolve(*s);
    Image& di = resolve(*d);
    const UINT ssub = s->backbuffer() ? 0 : s->sub();
    const UINT dsub = d->backbuffer() ? 0 : d->sub();
    const UINT sw = si.level_width(s->level());
    const UINT sh = si.level_height(s->level());
    const UINT dw = di.level_width(d->level());
    const UINT dh = di.level_height(d->level());
    const RECT sr = source_rect != nullptr ? *source_rect
                                           : RECT{0, 0, static_cast<LONG>(sw),
                                                  static_cast<LONG>(sh)};
    const RECT dr = dest_rect != nullptr ? *dest_rect
                                         : RECT{0, 0, static_cast<LONG>(dw),
                                                static_cast<LONG>(dh)};
    if (!stretch_rect_valid(sr, sw, sh) || !stretch_rect_valid(dr, dw, dh)) {
        refuse("StretchRect rectangle");
        return D3DERR_INVALIDCALL;
    }
    if (si.cpu_only() || di.cpu_only() || si.volume || di.volume) {
        refuse("StretchRect memory or volume surface");
        return D3DERR_INVALIDCALL;
    }
    if (&si == &di && ssub == dsub) {
        refuse("StretchRect onto itself");
        return D3DERR_INVALIDCALL;
    }
    StretchCase c;
    c.source_depth = si.is_depth();
    c.dest_depth = di.is_depth();
    c.source_samples = si.samples;
    c.dest_samples = di.samples;
    c.same_extent = sr.right - sr.left == dr.right - dr.left &&
                    sr.bottom - sr.top == dr.bottom - dr.top;
    c.whole = sw == dw && sh == dh && sr.left == 0 && sr.top == 0 &&
              static_cast<UINT>(sr.right) == sw &&
              static_cast<UINT>(sr.bottom) == sh && dr.left == 0 &&
              dr.top == 0 && static_cast<UINT>(dr.right) == dw &&
              static_cast<UINT>(dr.bottom) == dh;
    c.same_resource_format = si.format->resource == di.format->resource;
    c.same_target_format = si.format->target == di.format->target;
    const auto path = stretch_path(c);
    switch (path) {
    case StretchPath::refuse_depth:
    case StretchPath::refuse_multisampled_dest:
        refuse("StretchRect", stretch_path_name(path));
        return D3DERR_INVALIDCALL;
    case StretchPath::resolve:
        (void)transition(si, ssub, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
        (void)transition(di, dsub, D3D12_RESOURCE_STATE_RESOLVE_DEST);
        barriers_now();
        list_->ResolveSubresource(di.resource(), dsub, si.resource(), ssub,
                                  di.format->target);
        touch_states();
        targets_dirty_ = true;
        return D3D_OK;
    case StretchPath::copy: {
        if (si.is_depth() &&
            (si.count() != 1 || di.count() != 1 || filter != D3DTEXF_NONE))
            return D3DERR_INVALIDCALL;
        if (!transition(si,
                        si.is_depth() ? D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES
                                      : ssub,
                        D3D12_RESOURCE_STATE_COPY_SOURCE) ||
            !transition(di,
                        di.is_depth() ? D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES
                                      : dsub,
                        D3D12_RESOURCE_STATE_COPY_DEST))
            return D3DERR_INVALIDCALL;
        barriers_now();
        if (si.samples > 1 || si.is_depth()) {
            list_->CopyResource(di.resource(), si.resource());
        } else {
            D3D12_TEXTURE_COPY_LOCATION src{};
            src.pResource = si.resource();
            src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            src.SubresourceIndex = ssub;
            D3D12_TEXTURE_COPY_LOCATION dst{};
            dst.pResource = di.resource();
            dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dst.SubresourceIndex = dsub;
            const D3D12_BOX box{
                static_cast<UINT>(sr.left),  static_cast<UINT>(sr.top),    0,
                static_cast<UINT>(sr.right), static_cast<UINT>(sr.bottom), 1};
            list_->CopyTextureRegion(&dst, static_cast<UINT>(dr.left),
                                     static_cast<UINT>(dr.top), 0, &src, &box);
        }
        touch_states();
        targets_dirty_ = true;
        return D3D_OK;
    }
    case StretchPath::draw:
    case StretchPath::resolve_draw:
        break;
    }
    return stretch_draw(si, s->level(), ssub, sr, di, dsub, dr, *mode);
}

HRESULT Device::stretch_draw(Image& si, UINT level, UINT ssub, const RECT& sr,
                             Image& di, UINT dsub, const RECT& dr,
                             StretchFilter filter, float gamma) {
    if ((di.usage & D3DUSAGE_RENDERTARGET) == 0) {
        refuse("StretchRect destination not a render target");
        return D3DERR_INVALIDCALL;
    }
    std::string why;
    if (!blit_) {
        auto pipelines = std::make_unique<BlitPipelines>();
        if (!pipelines->init(core_->device(), why)) {
            refuse("StretchRect", why);
            return D3DERR_INVALIDCALL;
        }
        blit_ = std::move(pipelines);
    }
    const DXGI_FORMAT target = di.target_format(false);
    ID3D12PipelineState* pso =
        blit_->pipeline(core_->device(), target, filter, di.samples, why);
    if (pso == nullptr) {
        refuse("StretchRect", why);
        return D3DERR_INVALIDCALL;
    }
    // The program samples level 0 of a 2D view: another level, a cube face,
    // a swap chain buffer or a multisampled surface is first copied (or
    // resolved) whole into a texture of the device of that level's size.
    Image* sampled = &si;
    const RECT rect = sr;
    const bool direct = si.tex && !si.cube && si.samples == 1 && level == 0;
    if (!direct) {
        const UINT w = si.level_width(level);
        const UINT h = si.level_height(level);
        auto temp = blit_temp(si.d3d9, w, h);
        if (!temp) {
            return D3DERR_OUTOFVIDEOMEMORY;
        }
        (void)transition(*temp, 0, D3D12_RESOURCE_STATE_COPY_DEST);
        if (si.samples > 1) {
            (void)transition(si, ssub, D3D12_RESOURCE_STATE_RESOLVE_SOURCE);
            (void)transition(*temp, 0, D3D12_RESOURCE_STATE_RESOLVE_DEST);
            barriers_now();
            list_->ResolveSubresource(temp->resource(), 0, si.resource(), ssub,
                                      si.format->target);
        } else {
            (void)transition(si, ssub, D3D12_RESOURCE_STATE_COPY_SOURCE);
            barriers_now();
            D3D12_TEXTURE_COPY_LOCATION src{};
            src.pResource = si.resource();
            src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            src.SubresourceIndex = ssub;
            D3D12_TEXTURE_COPY_LOCATION dst{};
            dst.pResource = temp->resource();
            dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dst.SubresourceIndex = 0;
            list_->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        }
        sampled = temp.get();
    }
    const auto view = shader_view(*sampled, false);
    const auto rtv = target_view(di, dsub, false);
    if (view.ptr == 0 || rtv.ptr == 0) {
        refuse("StretchRect views");
        return D3DERR_OUTOFVIDEOMEMORY;
    }
    if (!room_for_draw(0)) {
        return D3DERR_DEVICELOST;
    }
    auto slot = srv_ring_.allocate(1, 1);
    if (!slot) {
        if (const auto wait = srv_ring_.fence_to_wait(1, 1)) {
            (void)core_->wait(*wait);
            retire_completed();
        }
        slot = srv_ring_.allocate(1, 1);
    }
    if (!slot) {
        refuse("StretchRect view ring full");
        return D3DERR_OUTOFVIDEOMEMORY;
    }
    ++open_srv_;
    const D3D12_CPU_DESCRIPTOR_HANDLE cpu{
        gpu_srv_heap_->GetCPUDescriptorHandleForHeapStart().ptr +
        static_cast<SIZE_T>(*slot) * srv_increment_};
    core_->device()->CopyDescriptorsSimple(
        1, cpu, view, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    (void)transition(*sampled, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                     D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    (void)transition(di, dsub, D3D12_RESOURCE_STATE_RENDER_TARGET);
    barriers_now();
    const auto c =
        blit_constants(rect, sampled->level_width(0), sampled->level_height(0));
    const float constants[5] = {c.u0, c.v0, c.du, c.dv, gamma};
    list_->SetGraphicsRootSignature(blit_->root());
    list_->SetPipelineState(pso);
    list_->SetGraphicsRootDescriptorTable(
        0, {gpu_srv_heap_->GetGPUDescriptorHandleForHeapStart().ptr +
            *slot * srv_increment_});
    list_->SetGraphicsRoot32BitConstants(1, 5, constants, 0);
    list_->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    const D3D12_VIEWPORT viewport{static_cast<float>(dr.left),
                                  static_cast<float>(dr.top),
                                  static_cast<float>(dr.right - dr.left),
                                  static_cast<float>(dr.bottom - dr.top),
                                  0.0F,
                                  1.0F};
    const D3D12_RECT scissor{dr.left, dr.top, dr.right, dr.bottom};
    list_->RSSetViewports(1, &viewport);
    list_->RSSetScissorRects(1, &scissor);
    list_->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list_->DrawInstanced(3, 1, 0, 0);
    ++stats_.stretch_draws;
    // Everything the device bound on the list is to be bound again.
    list_->SetGraphicsRootSignature(root_.object.Get());
    pso_ = nullptr;
    bound_ = {};
    topology_ = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    pso_dirty_ = targets_dirty_ = samplers_dirty_ = true;
    fixed_dirty_ = viewport_dirty_ = dynamic_dirty_ = true;
    fixed_batch_ = ~0ULL;
    bound_sampler_mask_ = 0;
    touch_states();
    return D3D_OK;
}

std::shared_ptr<Image> Device::blit_temp(D3DFORMAT format, UINT width,
                                         UINT height) {
    for (const auto& t : blit_temps_) {
        if (t->d3d9 == format && t->width == width && t->height == height) {
            return t;
        }
    }
    res::TextureDesc desc;
    desc.kind = res::TextureKind::texture;
    desc.width = width;
    desc.height = height;
    desc.levels = 1;
    desc.format = static_cast<std::uint32_t>(format);
    desc.device_owned = true; // not counted against Reset
    HRESULT hr = D3D_OK;
    auto image = make_image(desc, "StretchRect temporary", hr);
    if (!image) {
        return nullptr;
    }
    // A few sizes at most (the scene's chain of reductions).
    if (blit_temps_.size() >= 8) {
        retire(std::move(blit_temps_.front()));
        blit_temps_.erase(blit_temps_.begin());
    }
    blit_temps_.push_back(image);
    return image;
}

HRESULT STDMETHODCALLTYPE Device::ColorFill(IDirect3DSurface9* surface,
                                            const RECT* rect, D3DCOLOR colour) {
    Guard guard(this);
    auto* s = find_object<Surface>(surface, Kind::surface);
    if (s == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    if (lost_ != Lost::none) {
        return D3D_OK;
    }
    if (list_ == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    Image& i = resolve(*s);
    if (i.cpu_only() || i.is_depth() ||
        (i.usage & D3DUSAGE_RENDERTARGET) == 0) {
        refuse("ColorFill not a render target");
        return D3DERR_INVALIDCALL;
    }
    const UINT sub = s->backbuffer() ? 0 : s->sub();
    const auto view = target_view(i, sub);
    if (view.ptr == 0) {
        return D3DERR_OUTOFVIDEOMEMORY;
    }
    (void)transition(i, sub, D3D12_RESOURCE_STATE_RENDER_TARGET);
    barriers_now();
    const float c[4] = {static_cast<float>((colour >> 16) & 0xff) / 255.0F,
                        static_cast<float>((colour >> 8) & 0xff) / 255.0F,
                        static_cast<float>(colour & 0xff) / 255.0F,
                        static_cast<float>((colour >> 24) & 0xff) / 255.0F};
    list_->ClearRenderTargetView(view, c, rect != nullptr ? 1U : 0U, rect);
    touch_states();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetRenderTarget(DWORD index,
                                                  IDirect3DSurface9* surface) {
    Guard guard(this);
    if (index >= targets_.size()) {
        return D3DERR_INVALIDCALL;
    }
    Surface* s = nullptr;
    if (surface != nullptr) {
        s = find_object<Surface>(surface, Kind::surface);
        if (s == nullptr || s->image()->cpu_only() || s->image()->is_depth()) {
            return D3DERR_INVALIDCALL;
        }
        if (!s->backbuffer() &&
            (s->image()->usage & D3DUSAGE_RENDERTARGET) == 0) {
            return D3DERR_INVALIDCALL;
        }
    } else if (index == 0) {
        return D3DERR_INVALIDCALL;
    }
    rebind(targets_[index], s);
    targets_dirty_ = pso_dirty_ = true;
    touch_states();
    if (index == 0) {
        viewport_to_target();
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetRenderTarget(DWORD index,
                                                  IDirect3DSurface9** out) {
    Guard guard(this);
    if (out == nullptr || index >= targets_.size()) {
        return D3DERR_INVALIDCALL;
    }
    *out = targets_[index];
    if (*out == nullptr) {
        return D3DERR_NOTFOUND;
    }
    (*out)->AddRef();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE
Device::SetDepthStencilSurface(IDirect3DSurface9* surface) {
    Guard guard(this);
    Surface* s = nullptr;
    if (surface != nullptr) {
        s = find_object<Surface>(surface, Kind::surface);
        if (s == nullptr || !s->image()->is_depth()) {
            return D3DERR_INVALIDCALL;
        }
    }
    rebind(depth_, s);
    targets_dirty_ = pso_dirty_ = true;
    touch_states();
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE
Device::GetDepthStencilSurface(IDirect3DSurface9** out) {
    Guard guard(this);
    if (out == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    *out = depth_;
    if (*out == nullptr) {
        return D3DERR_NOTFOUND;
    }
    (*out)->AddRef();
    return D3D_OK;
}

bool Device::bind_targets() {
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 4> views{};
    UINT count = 0;
    const bool srgb = rs_[D3DRS_SRGBWRITEENABLE] != 0;
    for (std::size_t i = 0; i < targets_.size(); ++i) {
        if (targets_[i] == nullptr) {
            break;
        }
        Image& image = resolve(*targets_[i]);
        const UINT sub = targets_[i]->backbuffer() ? 0 : targets_[i]->sub();
        views[i] = target_view(image, sub, srgb);
        if (views[i].ptr == 0) {
            return false;
        }
        if (!transition(image, sub, D3D12_RESOURCE_STATE_RENDER_TARGET)) {
            return false;
        }
        ++count;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE depth{};
    depth_bound_ = want_depth();
    if (depth_bound_) {
        Image& image = *depth_->image();
        depth = target_view(image, depth_->sub());
        if (depth.ptr == 0) {
            return false;
        }
        if (!transition(image, depth_->sub(),
                        D3D12_RESOURCE_STATE_DEPTH_WRITE)) {
            return false;
        }
    }
    barriers_now();
    list_->OMSetRenderTargets(count, views.data(), FALSE,
                              depth.ptr != 0 ? &depth : nullptr);
    targets_dirty_ = false;
    bound_srgb_ = srgb;
    textures_dirty_ = true; // a sampled image may be a target now
    return true;
}

bool Device::want_depth() const {
    if (depth_ == nullptr) {
        return false;
    }
    if (targets_[0] == nullptr) {
        return true;
    }
    const Image& t = resolve(*targets_[0]);
    const Image& d = *depth_->image();
    const bool same = t.level_width(targets_[0]->level()) == d.width &&
                      t.level_height(targets_[0]->level()) == d.height &&
                      t.samples == d.samples;
    return same || rs_[D3DRS_ZENABLE] != D3DZB_FALSE ||
           rs_[D3DRS_STENCILENABLE] != 0;
}

HRESULT STDMETHODCALLTYPE Device::Clear(DWORD count, const D3DRECT* rects,
                                        DWORD flags, D3DCOLOR colour, float z,
                                        DWORD stencil) {
    Guard guard(this);
    if (lost_ != Lost::none) {
        return D3D_OK; // D3D9: nothing is drawn while the device is lost
    }
    if (list_ == nullptr) {
        return D3DERR_DEVICELOST;
    }
    if ((targets_dirty_ || bound_srgb_ != (rs_[D3DRS_SRGBWRITEENABLE] != 0)) &&
        !bind_targets()) {
        refuse("Clear targets");
        return D3DERR_INVALIDCALL;
    }
    // D3D9 clears inside the viewport, and the scissor rectangle when the
    // scissor test is on.
    RECT area{static_cast<LONG>(viewport_.X), static_cast<LONG>(viewport_.Y),
              static_cast<LONG>(viewport_.X + viewport_.Width),
              static_cast<LONG>(viewport_.Y + viewport_.Height)};
    if (rs_[D3DRS_SCISSORTESTENABLE] != 0) {
        area.left = std::max(area.left, scissor_.left);
        area.top = std::max(area.top, scissor_.top);
        area.right = std::min(area.right, scissor_.right);
        area.bottom = std::min(area.bottom, scissor_.bottom);
    }
    std::vector<D3D12_RECT> list;
    if (count == 0 || rects == nullptr) {
        list.push_back(area);
    } else {
        for (DWORD i = 0; i < count; ++i) {
            D3D12_RECT r{std::max(rects[i].x1, area.left),
                         std::max(rects[i].y1, area.top),
                         std::min(rects[i].x2, area.right),
                         std::min(rects[i].y2, area.bottom)};
            if (r.right > r.left && r.bottom > r.top) {
                list.push_back(r);
            }
        }
    }
    if (list.empty()) {
        return D3D_OK;
    }
    const auto n = static_cast<UINT>(list.size());
    if ((flags & D3DCLEAR_TARGET) != 0) {
        const float c[4] = {static_cast<float>((colour >> 16) & 0xff) / 255.0F,
                            static_cast<float>((colour >> 8) & 0xff) / 255.0F,
                            static_cast<float>(colour & 0xff) / 255.0F,
                            static_cast<float>((colour >> 24) & 0xff) / 255.0F};
        for (auto* t : targets_) {
            if (t == nullptr) {
                break;
            }
            Image& image = resolve(*t);
            list_->ClearRenderTargetView(
                target_view(image, t->backbuffer() ? 0 : t->sub(), bound_srgb_),
                c, n, list.data());
        }
    }
    if ((flags & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)) != 0 &&
        depth_ != nullptr) {
        D3D12_CLEAR_FLAGS f{};
        if ((flags & D3DCLEAR_ZBUFFER) != 0) {
            f |= D3D12_CLEAR_FLAG_DEPTH;
        }
        Image& image = *depth_->image();
        if ((flags & D3DCLEAR_STENCIL) != 0 &&
            image.format->target == DXGI_FORMAT_D24_UNORM_S8_UINT) {
            f |= D3D12_CLEAR_FLAG_STENCIL;
        }
        // The depth surface may be unbound (another size, tests off): it is
        // cleared in the depth write state all the same.
        const auto view = target_view(image, depth_->sub());
        if (view.ptr != 0 && transition(image, depth_->sub(),
                                        D3D12_RESOURCE_STATE_DEPTH_WRITE)) {
            barriers_now();
            list_->ClearDepthStencilView(view, f, std::clamp(z, 0.0F, 1.0F),
                                         static_cast<UINT8>(stencil), n,
                                         list.data());
        }
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetViewport(const D3DVIEWPORT9* viewport) {
    Guard guard(this);
    if (viewport == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    if (recording_ != nullptr) {
        recording_->record().viewport = *viewport;
        return D3D_OK;
    }
    viewport_ = *viewport;
    viewport_dirty_ = fixed_dirty_ = true;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetRenderState(D3DRENDERSTATETYPE state,
                                                 DWORD value) {
    Guard guard(this);
    const auto index = static_cast<std::size_t>(state);
    if (index >= kRenderStateCount) {
        return D3DERR_INVALIDCALL;
    }
    if (recording_ != nullptr) {
        recording_->record().render[static_cast<DWORD>(state)] = value;
        return D3D_OK;
    }
    if (rs_.values[index] == value) {
        return D3D_OK;
    }
    rs_.values[index] = value;
    switch (state) {
    case D3DRS_BLENDFACTOR:
    case D3DRS_STENCILREF:
        dynamic_dirty_ = true;
        break;
    case D3DRS_POINTSIZE:
    case D3DRS_POINTSIZE_MIN:
    case D3DRS_POINTSIZE_MAX:
    case D3DRS_ALPHAREF:
    case D3DRS_FOGCOLOR:
    case D3DRS_FOGSTART:
    case D3DRS_FOGEND:
    case D3DRS_FOGDENSITY:
        fixed_dirty_ = true;
        break;
    case D3DRS_ALPHATESTENABLE:
    case D3DRS_ALPHAFUNC:
    case D3DRS_CLIPPLANEENABLE:
    case D3DRS_FOGENABLE:
    case D3DRS_FOGTABLEMODE:
        fixed_dirty_ = pso_dirty_ = true;
        break;
    case D3DRS_SCISSORTESTENABLE:
        viewport_dirty_ = true;
        break;
    case D3DRS_SRGBWRITEENABLE:
        // sRGB or linear views of the targets, and their pipeline formats.
        targets_dirty_ = pso_dirty_ = true;
        break;
    default:
        pso_dirty_ = true;
        break;
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetSamplerState(DWORD sampler,
                                                  D3DSAMPLERSTATETYPE type,
                                                  DWORD value) {
    Guard guard(this);
    if (sampler >= D3DVERTEXTEXTURESAMPLER0 &&
        sampler <= D3DVERTEXTEXTURESAMPLER3) {
        return D3D_OK; // vertex samplers: no vertex texture is accepted
    }
    if (sampler >= 16 || static_cast<std::size_t>(type) >= kSamplerStateCount) {
        return D3DERR_INVALIDCALL;
    }
    if (recording_ != nullptr) {
        recording_->record().sampler[{sampler, static_cast<DWORD>(type)}] =
            value;
        return D3D_OK;
    }
    auto& v = samplers_[sampler].values[type];
    if (v != value) {
        v = value;
        samplers_dirty_ = true;
        samplers_stale_ |= 1U << sampler;
        if (type == D3DSAMP_SRGBTEXTURE) {
            textures_dirty_ = true; // sRGB or linear view of the texture
        }
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetTexture(DWORD stage,
                                             IDirect3DBaseTexture9** out) {
    Guard guard(this);
    if (out == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    *out = nullptr;
    if (stage >= 16) {
        return D3D_OK;
    }
    Object* o = textures_[stage];
    if (o != nullptr) {
        *out = base_texture(o);
        (*out)->AddRef();
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetTexture(DWORD stage,
                                             IDirect3DBaseTexture9* texture) {
    Guard guard(this);
    if (stage >= D3DVERTEXTEXTURESAMPLER0 &&
        stage <= D3DVERTEXTEXTURESAMPLER3) {
        if (texture != nullptr) {
            refuse("vertex texture");
            return D3DERR_INVALIDCALL;
        }
        return D3D_OK;
    }
    if (stage >= 16) {
        return D3DERR_INVALIDCALL;
    }
    Object* o = nullptr;
    if (texture != nullptr) {
        o = find_any(texture);
        if (o == nullptr ||
            (o->kind() != Kind::texture && o->kind() != Kind::cube &&
             o->kind() != Kind::volume)) {
            return D3DERR_INVALIDCALL;
        }
    }
    if (recording_ != nullptr) {
        auto& slot = recording_->record().textures[stage];
        if (slot != o) {
            if (o != nullptr) {
                o->bind();
            }
            if (slot != nullptr) {
                slot->unbind();
            }
            slot = o;
        }
        return D3D_OK;
    }
    if (textures_[stage] != o) {
        rebind(textures_[stage], o);
        textures_dirty_ = true;
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::CreateVertexDeclaration(
    const D3DVERTEXELEMENT9* elements, IDirect3DVertexDeclaration9** out) {
    Guard guard(this);
    if (elements == nullptr || out == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    *out = nullptr;
    std::vector<D3DVERTEXELEMENT9> d3d9;
    for (std::size_t i = 0; i < 65; ++i) {
        d3d9.push_back(elements[i]);
        if (elements[i].Stream == 0xff) {
            break;
        }
    }
    auto converted = convert_declaration(d3d9);
    if (!converted) {
        refuse("CreateVertexDeclaration", converted.error());
        return D3DERR_INVALIDCALL;
    }
    try {
        *out = new Declaration(this, std::move(d3d9), std::move(*converted));
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE
Device::SetVertexDeclaration(IDirect3DVertexDeclaration9* declaration) {
    Guard guard(this);
    Declaration* d = nullptr;
    if (declaration != nullptr) {
        d = find_object<Declaration>(declaration, Kind::declaration);
        if (d == nullptr) {
            return D3DERR_INVALIDCALL;
        }
    }
    if (recording_ != nullptr) {
        auto& r = recording_->record();
        r.has_declaration = true;
        rebind(r.declaration, d);
        r.fvf = 0;
        return D3D_OK;
    }
    if (d != declaration_) {
        rebind(declaration_, d);
        pso_dirty_ = true;
    }
    fvf_ = 0;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetFVF(DWORD fvf) {
    Guard guard(this);
    if (recording_ != nullptr) {
        auto& r = recording_->record();
        r.has_declaration = true;
        rebind(r.declaration, static_cast<Declaration*>(nullptr));
        r.fvf = fvf;
        return D3D_OK;
    }
    if (fvf == 0) {
        fvf_ = 0;
        return D3D_OK;
    }
    auto it = fvf_declarations_.find(fvf);
    if (it == fvf_declarations_.end()) {
        auto d3d9 = fvf_declaration(fvf);
        if (!d3d9) {
            refuse("SetFVF", d3d9.error());
            return D3DERR_INVALIDCALL;
        }
        auto converted = convert_declaration(*d3d9);
        if (!converted) {
            refuse("SetFVF", converted.error());
            return D3DERR_INVALIDCALL;
        }
        auto* decl = new Declaration(this, std::move(*d3d9),
                                     std::move(*converted), Object::Internal{});
        decl->bind();
        it = fvf_declarations_.emplace(fvf, decl).first;
    }
    if (declaration_ != it->second) {
        rebind(declaration_, it->second);
        pso_dirty_ = true;
    }
    fvf_ = fvf;
    return D3D_OK;
}

HRESULT Device::create_shader(const DWORD* function, bool vertex, void** out) {
    if (function == nullptr || out == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    *out = nullptr;
    const std::size_t length = program_length(function);
    if (length == 0) {
        refuse(vertex ? "CreateVertexShader length"
                      : "CreatePixelShader length");
        return D3DERR_INVALIDCALL;
    }
    try {
        auto program = std::make_unique<ProgramData>();
        program->tokens.assign(function, function + length);
        auto parsed = sm2::parse_program(program->tokens);
        if (!parsed ||
            (parsed->version.kind == sm2::ShaderKind::vertex) != vertex) {
            refuse(vertex ? "CreateVertexShader parse"
                          : "CreatePixelShader parse",
                   parsed ? std::string("kind") : parsed.error().detail);
            return D3DERR_INVALIDCALL;
        }
        auto translated = sm2::translate_to_hlsl(*parsed);
        if (!translated) {
            refuse(vertex ? "CreateVertexShader translate"
                          : "CreatePixelShader translate",
                   translated.error().detail);
            return D3DERR_INVALIDCALL;
        }
        program->constants_used = translated->constants_used;
        program->sampler_mask = translated->sampler_mask;
        program->sampler_types = translated->sampler_types;
        if (vertex) {
            for (const auto& ins : parsed->instructions) {
                if (ins.code == sm2::opcode::dcl && ins.dst &&
                    ins.dst->type == sm2::RegisterType::input) {
                    program->inputs.emplace_back(ins.declaration.usage,
                                                 ins.declaration.usage_index);
                }
            }
        }
        const auto digest = core::program_sha256(program->tokens);
        if (!digest) {
            refuse("program sha256");
            return D3DERR_INVALIDCALL;
        }
        program->sha256 = *digest;
        if (!load_variant(*program, core::ProgramVariant::base, vertex)) {
            return D3DERR_INVALIDCALL;
        }
        ++stats_.shaders;
        if (vertex) {
            *out = static_cast<IDirect3DVertexShader9*>(new VertexShader(
                this, Kind::vertex_shader, std::move(program)));
        } else {
            *out = static_cast<IDirect3DPixelShader9*>(
                new PixelShader(this, Kind::pixel_shader, std::move(program)));
        }
        return D3D_OK;
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
}

bool Device::load_variant(ProgramData& program, core::ProgramVariant variant,
                          bool vertex) {
    const auto v = static_cast<std::size_t>(variant);
    if (program.state[v] == 1) {
        return true;
    }
    if (program.state[v] == 2) {
        return false;
    }
    auto blob =
        options_.programs->load({program.sha256, variant}, program.tokens);
    if (!blob) {
        program.state[v] = 2;
        refuse(vertex ? "vertex program" : "pixel program",
               core::sha256_hex(program.sha256).substr(0, 16) + " " +
                   blob.error());
        return false;
    }
    program.dxil[v] = std::move(*blob);
    program.state[v] = 1;
    ++stats_.variants_loaded;
    return true;
}

D3DMATRIX Device::transform(D3DTRANSFORMSTATETYPE state) const {
    const auto it = transforms_.find(static_cast<std::uint32_t>(state));
    if (it != transforms_.end()) {
        return it->second;
    }
    D3DMATRIX identity{};
    identity._11 = identity._22 = identity._33 = identity._44 = 1.0F;
    return identity;
}

// The three programs of the fixed pipeline, compiled in the process like
// those of StretchRect (no game program, no cache file). Their digest is the
// one of the compiled code, which names the pipelines.
bool Device::compile_fixed_programs() {
    if (fixed_programs_[2] != nullptr) {
        return true;
    }
    if (fixed_programs_failed_) {
        return false;
    }
    const auto compile = [&](const char* entry, const char* profile,
                             bool alpha) -> std::vector<std::byte> {
        const D3D_SHADER_MACRO macros[] = {
            {"D3D9_ALPHA_TEST", alpha ? "1" : "0"}, {nullptr, nullptr}};
        ComPtr<ID3DBlob> code;
        ComPtr<ID3DBlob> diagnostics;
        const HRESULT hr = D3DCompile(
            kFixedFunctionHlsl, std::strlen(kFixedFunctionHlsl), "tdur-fixed",
            macros, nullptr, entry, profile,
            D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS, 0,
            &code, &diagnostics);
        if (FAILED(hr)) {
            std::string detail = std::string(entry) + " " + hr_text(hr);
            if (diagnostics) {
                detail += " ";
                detail +=
                    static_cast<const char*>(diagnostics->GetBufferPointer());
            }
            refuse("fixed-function program", detail);
            return {};
        }
        const auto* bytes =
            static_cast<const std::byte*>(code->GetBufferPointer());
        return {bytes, bytes + code->GetBufferSize()};
    };
    const auto program = [&](const char* entry, const char* profile) {
        auto data = std::make_unique<ProgramData>();
        data->dxil[0] = compile(entry, profile, false);
        const auto words = (data->dxil[0].size() + 3) / 4;
        data->tokens.resize(words);
        if (words != 0) {
            std::memcpy(data->tokens.data(), data->dxil[0].data(),
                        data->dxil[0].size());
        }
        const auto digest = core::program_sha256(data->tokens);
        if (words == 0 || !digest) {
            return std::unique_ptr<ProgramData>();
        }
        data->sha256 = *digest;
        data->state = {1, 2, 2};
        return data;
    };
    std::array<std::unique_ptr<ProgramData>, 3> built{
        program("vsPosition", "vs_5_0"), program("vsTransformed", "vs_5_0"),
        program("psModulate", "ps_5_0")};
    constexpr auto kAlpha =
        static_cast<std::size_t>(core::ProgramVariant::alpha);
    if (built[2] != nullptr) {
        built[2]->dxil[kAlpha] = compile("psModulate", "ps_5_0", true);
        built[2]->state[kAlpha] = 1;
        built[2]->sampler_mask = 1;
        built[2]->sampler_types[0] = 2;
    }
    if (built[0] == nullptr || built[1] == nullptr || built[2] == nullptr ||
        built[2]->dxil[kAlpha].empty()) {
        fixed_programs_failed_ = true;
        return false;
    }
    constexpr auto kPosition = std::uint8_t{D3DDECLUSAGE_POSITION};
    constexpr auto kTransformed = std::uint8_t{D3DDECLUSAGE_POSITIONT};
    for (std::size_t i = 0; i < 2; ++i) {
        built[i]->inputs = {
            {i == 0 ? kPosition : kTransformed, std::uint8_t{0}},
            {std::uint8_t{D3DDECLUSAGE_COLOR}, std::uint8_t{0}},
            {std::uint8_t{D3DDECLUSAGE_TEXCOORD}, std::uint8_t{0}}};
    }
    fixed_programs_ = std::move(built);
    return true;
}

HRESULT STDMETHODCALLTYPE Device::CreateVertexShader(
    const DWORD* function, IDirect3DVertexShader9** out) {
    Guard guard(this);
    return create_shader(function, true, reinterpret_cast<void**>(out));
}

HRESULT STDMETHODCALLTYPE
Device::CreatePixelShader(const DWORD* function, IDirect3DPixelShader9** out) {
    Guard guard(this);
    return create_shader(function, false, reinterpret_cast<void**>(out));
}

HRESULT STDMETHODCALLTYPE
Device::SetVertexShader(IDirect3DVertexShader9* shader) {
    Guard guard(this);
    VertexShader* s = nullptr;
    if (shader != nullptr) {
        s = find_object<VertexShader>(shader, Kind::vertex_shader);
        if (s == nullptr) {
            return D3DERR_INVALIDCALL;
        }
    }
    if (recording_ != nullptr) {
        auto& r = recording_->record();
        r.has_vertex_shader = true;
        rebind(r.vertex_shader, s);
        return D3D_OK;
    }
    if (s != vertex_shader_) {
        rebind(vertex_shader_, s);
        pso_dirty_ = true;
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE
Device::SetPixelShader(IDirect3DPixelShader9* shader) {
    Guard guard(this);
    PixelShader* s = nullptr;
    if (shader != nullptr) {
        s = find_object<PixelShader>(shader, Kind::pixel_shader);
        if (s == nullptr) {
            return D3DERR_INVALIDCALL;
        }
    }
    if (recording_ != nullptr) {
        auto& r = recording_->record();
        r.has_pixel_shader = true;
        rebind(r.pixel_shader, s);
        return D3D_OK;
    }
    if (s != pixel_shader_) {
        rebind(pixel_shader_, s);
        pso_dirty_ = textures_dirty_ = samplers_dirty_ = true;
    }
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetStreamSource(
    UINT stream, IDirect3DVertexBuffer9* buffer, UINT offset, UINT stride) {
    Guard guard(this);
    if (stream >= 16) {
        return D3DERR_INVALIDCALL;
    }
    VertexBuffer* b = nullptr;
    if (buffer != nullptr) {
        b = find_object<VertexBuffer>(buffer, Kind::vertex_buffer);
        if (b == nullptr) {
            return D3DERR_INVALIDCALL;
        }
    }
    if (recording_ != nullptr) {
        auto& v = recording_->record().streams[stream];
        rebind(v.buffer, b);
        v.offset = offset;
        v.stride = stride;
        return D3D_OK;
    }
    rebind(streams_[stream].buffer, b);
    streams_[stream].offset = offset;
    streams_[stream].stride = stride;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::GetStreamSource(
    UINT stream, IDirect3DVertexBuffer9** buffer, UINT* offset, UINT* stride) {
    Guard guard(this);
    if (stream >= 16 || buffer == nullptr || offset == nullptr ||
        stride == nullptr) {
        return D3DERR_INVALIDCALL;
    }
    *buffer = streams_[stream].buffer;
    if (*buffer != nullptr) {
        (*buffer)->AddRef();
    }
    *offset = streams_[stream].offset;
    *stride = streams_[stream].stride;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::SetIndices(IDirect3DIndexBuffer9* buffer) {
    Guard guard(this);
    IndexBuffer* b = nullptr;
    if (buffer != nullptr) {
        b = find_object<IndexBuffer>(buffer, Kind::index_buffer);
        if (b == nullptr) {
            return D3DERR_INVALIDCALL;
        }
    }
    if (recording_ != nullptr) {
        auto& r = recording_->record();
        r.has_indices = true;
        rebind(r.indices, b);
        return D3D_OK;
    }
    rebind(indices_, b);
    return D3D_OK;
}

// ---------------------------------------------------------------------------
// Device: draws

std::uint64_t Device::sampler_key(std::uint32_t mask) {
    static_assert(sizeof(D3D12_SAMPLER_DESC) == 13 * sizeof(std::uint32_t));
    constexpr std::uint64_t kPrime = 1099511628211ULL;
    for (; samplers_stale_ != 0; samplers_stale_ &= samplers_stale_ - 1) {
        const auto i = std::countr_zero(samplers_stale_);
        sampler_descs_[i] = sampler_desc(samplers_[i]);
        std::uint64_t h = 1469598103934665603ULL;
        for (const auto v :
             std::bit_cast<std::array<std::uint32_t, 13>>(sampler_descs_[i])) {
            h = (h ^ v) * kPrime;
        }
        sampler_hashes_[i] = h;
    }
    std::uint64_t h = 1469598103934665603ULL ^ mask;
    for (; mask != 0; mask &= mask - 1) {
        h = (h ^ sampler_hashes_[std::countr_zero(mask)]) * kPrime;
    }
    return h;
}

void Device::set_vertex_buffers(UINT count,
                                const D3D12_VERTEX_BUFFER_VIEW* views) {
    static_assert(
        std::has_unique_object_representations_v<D3D12_VERTEX_BUFFER_VIEW>);
    const auto bytes = count * sizeof(D3D12_VERTEX_BUFFER_VIEW);
    if (count <= bound_.vertex_count &&
        std::memcmp(views, bound_.vertex.data(), bytes) == 0) {
        return;
    }
    list_->IASetVertexBuffers(0, count, views);
    std::memcpy(bound_.vertex.data(), views, bytes);
    bound_.vertex_count = std::max(bound_.vertex_count, count);
}

void Device::set_index_buffer(const D3D12_INDEX_BUFFER_VIEW& view) {
    static_assert(
        std::has_unique_object_representations_v<D3D12_INDEX_BUFFER_VIEW>);
    if (std::memcmp(&view, &bound_.index, sizeof(view)) != 0) {
        list_->IASetIndexBuffer(&view);
        bound_.index = view;
    }
}

void Device::set_constants(UINT parameter, D3D12_GPU_VIRTUAL_ADDRESS address) {
    if (bound_.constants[parameter] != address) {
        list_->SetGraphicsRootConstantBufferView(parameter, address);
        bound_.constants[parameter] = address;
    }
}

std::shared_ptr<res::Buffer> Device::raw_stream(VertexBuffer& vb, UINT offset,
                                                UINT stride, BYTE type,
                                                UINT bytes) {
    auto& data = vb.data();
    if (data.locked() || data.cpu_only())
        return {};
    auto& cache = vb.raw_cache;
    auto& entries = cache.entries;
    // Entries and the readback snapshot belong to the current revision
    // only: even a partial write invalidates the entire set at Lock.
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        if (it->offset == offset && it->stride == stride && it->type == type) {
            std::rotate(it, it + 1, entries.end());
            return entries.back().converted;
        }
    }
    while (!entries.empty() && (entries.size() >= 32 ||
                                cache.bytes + bytes > kUploadRingBytes / 4)) {
        cache.bytes -= entries.front().converted->desc().bytes;
        entries.erase(entries.begin());
    }
    res::BufferDesc desc;
    desc.bytes = bytes;
    desc.usage = D3DUSAGE_WRITEONLY | D3DUSAGE_DYNAMIC;
    desc.device_owned = true;
    auto output = resources_->create_buffer(desc);
    if (!output)
        return {};
    auto target = (*output)->lock(0, 0, 0);
    if (!target)
        return {};
    const bool gpu = !data.dynamic() && !data.has_shadow();
    const std::byte* src = nullptr;
    if (gpu && !cache.snapshot.empty()) {
        src = cache.snapshot.data();
    } else if (!gpu) {
        src = data.contents(); // no lock: the application's thread has its own
    } else {
        const auto before = resources_->stats().readbacks;
        auto locked = data.lock(0, 0, D3DLOCK_READONLY);
        if (!locked)
            return {};
        stats_.raw_readbacks += resources_->stats().readbacks - before;
        try {
            cache.snapshot.assign(*locked, *locked + data.desc().bytes);
        } catch (...) {
            (void)data.unlock();
            throw;
        }
        if (!data.unlock()) {
            cache.snapshot.clear();
            return {};
        }
        src = cache.snapshot.data();
    }
    using Row = Converted::Row;
    for (size_t i = 0; i < bytes / sizeof(Row); ++i) {
        const auto row = convert_vertex_value(src + offset + i * stride, type);
        std::memcpy(*target + i * sizeof(Row), row.data(), sizeof(Row));
    }
    if (!(*output)->unlock())
        return {};
    entries.push_back({offset, stride, type, std::move(*output)});
    cache.bytes += bytes;
    ++stats_.raw_conversions;
    stats_.raw_bytes += bytes;
    return entries.back().converted;
}

// D3D9 converts UBYTE4, SHORT2 and SHORT4 to *unnormalized* floats, and
// D3D12 has no input format for DEC3N. D3D12 UINT and SINT inputs are
// incompatible with the translated float signatures.
// Slots 0..15 remain untouched, 16 is reserved for missing inputs.

bool Device::raw_inputs(Converted& converted, const void* up, UINT first,
                        UINT rows, UINT stride) {
    if (!declaration_ || declaration_->raw().empty())
        return true;
    const auto& elements = declaration_->raw();
    if (elements.size() > 15)
        return false;
    using Row = Converted::Row;
    auto& values = converted.values;
    auto& views = converted.views;
    std::uint64_t total = 0;
    try {
        for (size_t k = 0; k < elements.size(); ++k) {
            const auto& e = elements[k];
            const auto& s = streams_[e.Stream];
            if (up ? e.Stream != 0 : !s.buffer)
                return false;
            const UINT step = up ? stride : s.stride;
            const UINT width = e.Type == D3DDECLTYPE_SHORT4 ? 8U : 4U;
            const std::uint64_t start =
                up ? std::uint64_t(first) * step : s.offset;
            const auto bytes = up ? std::uint64_t(rows) * step + start
                                  : s.buffer->data().desc().bytes;
            if (start + e.Offset + width > bytes || bytes > SIZE_MAX)
                return false;
            const auto n =
                step ? (bytes - start - e.Offset - width) / step + 1 : 1;
            total += n;
            if (total > kUploadRingBytes / 4 / sizeof(Row))
                return false;
            auto& view = views[k];
            view.BufferLocation = values.size() * sizeof(Row);
            view.StrideInBytes = step ? sizeof(Row) : 0;
            view.SizeInBytes = static_cast<UINT>(n * sizeof(Row));
            if (!up) {
                auto& pin = converted.pins[k];
                converted.pinned = k + 1;
                pin = raw_stream(*s.buffer, s.offset + e.Offset, step, e.Type,
                                 view.SizeInBytes);
                if (!pin)
                    return false;
                view.BufferLocation = pin->gpu_address();
                continue;
            }
            const auto* src = static_cast<const std::byte*>(up) +
                              static_cast<size_t>(start) + e.Offset;
            for (size_t i = 0; i < n; ++i)
                values.push_back(convert_vertex_value(src + i * step, e.Type));
        }
    } catch (const std::bad_alloc&) {
        return false;
    }
    return true;
}

// Slot of a key in the memo: a quick 32-bit mix, the bytes are compared.
std::size_t memo_index(std::span<const std::byte> bytes) {
    std::uint32_t h = 0;
    for (std::size_t i = 0; i + 4 <= bytes.size(); i += 4) {
        std::uint32_t v = 0;
        std::memcpy(&v, bytes.data() + i, 4);
        h = (std::rotl(h, 5) ^ v) * 0x9e3779b1U;
    }
    for (std::size_t i = bytes.size() & ~std::size_t{3}; i < bytes.size();
         ++i) {
        h = (std::rotl(h, 5) ^ std::to_integer<std::uint32_t>(bytes[i])) *
            0x9e3779b1U;
    }
    return (h >> 16) % kPipelineMemos;
}

bool Device::room_for_draw(std::uint64_t extra) {
    // Keep every allocation of a draw in one batch: flush before, never
    // during, the recording of a draw.
    if (open_upload_ + extra + (64U << 10) > kUploadRingBytes / 2 ||
        open_srv_ + 16 > kGpuSrvCount / 2) {
        return flush(false);
    }
    return true;
}

std::expected<void, std::string> Device::prepare_draw(const DrawShape& shape,
                                                      Converted& converted) {
    if (declaration_ == nullptr) {
        return std::unexpected(std::string("draw without declaration"));
    }
    const bool fixed = vertex_shader_ == nullptr && pixel_shader_ == nullptr;
    const bool masked =
        vertex_shader_ != nullptr && pixel_shader_ == nullptr &&
        depth_only(rs_, targets_[1] == nullptr && targets_[2] == nullptr &&
                            targets_[3] == nullptr);
    if (!fixed && !masked &&
        (vertex_shader_ == nullptr || pixel_shader_ == nullptr)) {
        return std::unexpected(
            half_program(vertex_shader_ != nullptr, rs_, fvf_));
    }
    FixedFunction form;
    if (fixed) {
        auto supported = fixed_function(
            rs_, stage_states_, declaration_->d3d9(), textures_[0] != nullptr);
        if (!supported) {
            return std::unexpected(supported.error());
        }
        form = *supported;
        if (!compile_fixed_programs()) {
            return std::unexpected(std::string("fixed-function programs"));
        }
    }
    if (targets_[0] == nullptr) {
        return std::unexpected(std::string("draw without target"));
    }
    ProgramData& vp = fixed ? *fixed_programs_[form.transformed ? 1 : 0]
                            : vertex_shader_->program();
    ProgramData& pp = fixed    ? *fixed_programs_[2]
                      : masked ? no_pixel_program_
                               : pixel_shader_->program();
    const bool sprite =
        shape.topology_type == D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT &&
        rs_.values[D3DRS_POINTSPRITEENABLE];
    // Transformed vertices ignore the clip planes.
    const auto vv = fixed ? core::ProgramVariant::base : vertex_variant(rs_);
    if (sprite && (fixed || vv != core::ProgramVariant::base ||
                   ((vp.tokens.front() >> 8) & 255) > 2 ||
                   rs_.values[D3DRS_POINTSCALEENABLE]))
        return std::unexpected(
            std::string("sprite requires unscaled SM2 without clip planes"));
    if (sprite && sprite_.empty()) {
        auto gs =
            options_.programs->load({{}, core::ProgramVariant::sprite}, {});
        if (!gs)
            return std::unexpected(gs.error());
        sprite_ = std::move(*gs);
    }
    const auto pv = pixel_variant(rs_);
    std::uint16_t shadows = 0;
    for (auto left = pp.sampler_mask; left != 0; left &= left - 1) {
        const auto i = std::countr_zero(left);
        if (pp.sampler_types[i] == 2 && textures_[i] &&
            texture_image(textures_[i])->is_depth())
            shadows |= static_cast<std::uint16_t>(1U << i);
    }
    const auto shadow_key = (std::uint32_t(shadows) << 8) | std::uint32_t(pv);
    if (shadows && !pp.shadow_dxil.contains(shadow_key)) {
        auto blob =
            options_.programs->load({pp.sha256, pv, shadows}, pp.tokens);
        if (!blob) {
            refuse("shadow cache", core::sha256_hex(pp.sha256) +
                                       " mask=" + std::to_string(shadows));
            pp.shadow_dxil.emplace(shadow_key, std::vector<std::byte>{});
        } else {
            pp.shadow_dxil.emplace(shadow_key, std::move(*blob));
            ++stats_.variants_loaded;
        }
    }
    if (shadows && pp.shadow_dxil.at(shadow_key).empty())
        return std::unexpected(std::string("shadow variant"));
    if (shadows != bound_shadow_mask_)
        pso_dirty_ = samplers_dirty_ = true;
    if (!load_variant(vp, vv, true) || !load_variant(pp, pv, false)) {
        return std::unexpected(std::string("program variant"));
    }
    if (pso_dirty_ || pso_topology_type_ != shape.topology_type ||
        pso_vertex_variant_ != vv || pso_pixel_variant_ != pv ||
        pso_ == nullptr) {
        TargetFormats tf;
        const bool srgb = rs_[D3DRS_SRGBWRITEENABLE] != 0;
        for (std::size_t i = 0; i < targets_.size(); ++i) {
            if (targets_[i] == nullptr) {
                break;
            }
            const Image& image = resolve(*targets_[i]);
            tf.colour[i] = image.target_format(srgb);
            tf.samples = image.samples;
            tf.colour_count = static_cast<std::uint32_t>(i + 1);
            if (i == 0) {
                tf.alpha_ignored = image.format->alpha_ignored;
            }
        }
        if (want_depth()) {
            const Image& d = *depth_->image();
            if (d.samples != tf.samples) {
                return std::unexpected(std::string("depth sample mismatch"));
            }
            tf.depth = d.format->target;
            tf.depth_bits = d.format->target == DXGI_FORMAT_D16_UNORM   ? 16U
                            : d.format->target == DXGI_FORMAT_D32_FLOAT ? 23U
                                                                        : 24U;
        }
        auto& key = pso_key_;
        auto layout = std::move(key.state.elements);
        key = {};
        key.state.elements = std::move(layout);
        key.translator_version = sm2::kTranslatorVersion;
        key.vertex = {vp.sha256, sprite ? core::ProgramVariant::sprite : vv};
        key.pixel = {pp.sha256, pv, shadows};
        key.state.elements = declaration_->elements();
        for (auto& e : key.state.elements) {
            const auto stream = e.stream < 16
                                    ? e.stream
                                    : declaration_->raw()[e.stream - 17].Stream;
            e.per_instance =
                (streams_[stream].frequency & D3DSTREAMSOURCE_INSTANCEDATA) ? 1
                                                                            : 0;
        }
        add_missing_inputs(key.state.elements, vp.inputs);
        key.state.topology_type = shape.topology_type;
        if (auto applied = apply_render_states(rs_, tf, key.state); !applied) {
            return std::unexpected(applied.error());
        }
        // The bytes of the key first: its name takes two passes of 64-bit
        // products over them, slow in a 32-bit process.
        std::array<std::byte, sizeof(PipelineMemo::bytes)> bytes;
        const auto size = core::encode_pso_key(key, bytes);
        auto& memo = pipeline_memo_[memo_index({bytes.data(), size})];
        const bool known =
            size != 0 && memo.size == size &&
            std::memcmp(memo.bytes.data(), bytes.data(), size) == 0;
        const auto name = known ? core::PsoName{} : core::pso_name(key);
        ID3D12PipelineState* pso = nullptr;
        if (known) {
            pso = memo.pso;
            ++stats_.pipeline_cache_hits;
        } else if (const auto it = pipelines_.find(name);
                   it != pipelines_.end()) {
            pso = it->second.Get();
            ++stats_.pipeline_cache_hits;
        } else {
            std::vector<D3D12_INPUT_ELEMENT_DESC> elements;
            D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
            core::fill_pipeline_desc(
                key.state, root_.object.Get(),
                vp.dxil[static_cast<std::size_t>(vv)],
                shadows ? pp.shadow_dxil.at(shadow_key)
                        : pp.dxil[static_cast<std::size_t>(pv)],
                elements, desc);
            if (sprite)
                desc.GS = {sprite_.data(), sprite_.size()};
            ComPtr<ID3D12PipelineState> created;
            LARGE_INTEGER t0{};
            LARGE_INTEGER t1{};
            LARGE_INTEGER frequency{};
            QueryPerformanceCounter(&t0);
            if (pso_cache_) {
                auto got = pso_cache_->get(key, desc);
                if (!got) {
                    return std::unexpected("pipeline " +
                                           core::describe(got.error()));
                }
                created = *got;
            } else {
                const HRESULT hr = core_->device()->CreateGraphicsPipelineState(
                    &desc, IID_PPV_ARGS(&created));
                if (FAILED(hr)) {
                    return std::unexpected("pipeline " + hr_text(hr));
                }
            }
            QueryPerformanceCounter(&t1);
            QueryPerformanceFrequency(&frequency);
            if (frequency.QuadPart != 0) {
                stats_.pipeline_us += static_cast<std::uint64_t>(
                    (t1.QuadPart - t0.QuadPart) * 1000000 / frequency.QuadPart);
            }
            ++stats_.pipelines_created;
            pso = created.Get();
            pipelines_.emplace(name, std::move(created));
        }
        if (size != 0 && !known) {
            std::memcpy(memo.bytes.data(), bytes.data(), size);
            memo.size = size;
            memo.pso = pso;
        }
        if (pso != pso_) {
            list_->SetPipelineState(pso);
            pso_ = pso;
        }
        pso_dirty_ = false;
        pso_topology_type_ = shape.topology_type;
        pso_vertex_variant_ = vv;
        pso_pixel_variant_ = pv;
    }
    if (depth_bound_ != want_depth() ||
        bound_srgb_ != (rs_[D3DRS_SRGBWRITEENABLE] != 0)) {
        targets_dirty_ = true;
    }
    if (targets_dirty_ && !bind_targets()) {
        return std::unexpected(std::string("target views"));
    }
    // Textures of the pixel program: sRGB or linear view by SRGBTEXTURE,
    // shader resource state for all their subresources. An image bound as a
    // target of this draw is not sampled (null view, counted): D3D9 leaves
    // the result undefined, D3D12 forbids both states at once.
    const std::uint32_t mask = pp.sampler_mask;
    if (textures_dirty_ || bound_sampler_mask_ != mask) {
        std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 16> sources{};
        for (std::uint32_t i = 0; i < 16; ++i) {
            if ((mask & (1U << i)) == 0 || textures_[i] == nullptr) {
                continue;
            }
            Object* o = textures_[i];
            Image& image = *texture_image(o);
            if (bound_as_target(image)) {
                ++stats_.hazards;
                continue;
            }
            if (image.cpu_only()) {
                refuse("sampled system-memory texture");
                continue;
            }
            const bool srgb = samplers_[i].values[D3DSAMP_SRGBTEXTURE] != 0;
            sources[i] = shader_view(image, srgb);
            if (sources[i].ptr != 0 &&
                !transition(image, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)) {
                sources[i] = {};
            }
        }
        auto offset = srv_ring_.allocate(16, 1);
        if (!offset) {
            if (const auto wait = srv_ring_.fence_to_wait(16, 1)) {
                (void)core_->wait(*wait);
                retire_completed();
            }
            offset = srv_ring_.allocate(16, 1);
        }
        if (!offset) {
            return std::unexpected(std::string("view ring full"));
        }
        open_srv_ += 16;
        const auto cpu_base =
            gpu_srv_heap_->GetCPUDescriptorHandleForHeapStart();
        const auto gpu_base =
            gpu_srv_heap_->GetGPUDescriptorHandleForHeapStart();
        for (std::uint32_t i = 0; i < 16; ++i) {
            if (sources[i].ptr == 0) {
                const auto type = pp.sampler_types[i];
                sources[i] = null_srv_[type == 3 ? 1 : type == 4 ? 2 : 0];
            }
        }
        // One call for the table: sixteen ranges of one view into one range.
        const D3D12_CPU_DESCRIPTOR_HANDLE dest{
            cpu_base.ptr + static_cast<SIZE_T>(*offset) * srv_increment_};
        const UINT views = 16;
        core_->device()->CopyDescriptors(
            1, &dest, &views, views, sources.data(), nullptr,
            D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        list_->SetGraphicsRootDescriptorTable(
            core::kRootPixelTextures,
            {gpu_base.ptr + *offset * srv_increment_});
        ++stats_.view_tables;
        textures_dirty_ = false;
    }
    if (samplers_dirty_ || bound_sampler_mask_ != mask) {
        const auto key = sampler_key(mask) ^ (std::uint64_t(shadows) << 32);
        static const auto unused = sampler_desc(SamplerStates());
        std::array<D3D12_SAMPLER_DESC, 16> descs;
        for (std::uint32_t i = 0; i < 16; ++i) {
            descs[i] = (mask & (1U << i)) != 0 ? sampler_descs_[i] : unused;
            if (shadows & (1U << i)) {
                descs[i].Filter = static_cast<D3D12_FILTER>(
                    static_cast<UINT>(descs[i].Filter) | 0x80U);
                descs[i].ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            }
        }
        UINT block = 0;
        auto it = sampler_blocks_.find(key);
        if (it != sampler_blocks_.end() &&
            std::memcmp(&sampler_contents_[it->second], &descs,
                        sizeof(descs)) == 0) {
            block = it->second;
        } else {
            if (sampler_contents_.size() >= kSamplerBlocks) {
                // Every block may be in flight: wait, then start over.
                if (!flush(true)) {
                    return std::unexpected(std::string("sampler flush"));
                }
                (void)core_->wait_idle();
                sampler_blocks_.clear();
                sampler_contents_.clear();
                return prepare_draw(shape, converted);
            }
            block = static_cast<UINT>(sampler_contents_.size());
            sampler_contents_.push_back(descs);
            sampler_blocks_[key] = block;
            const auto base =
                gpu_sampler_heap_->GetCPUDescriptorHandleForHeapStart();
            for (UINT i = 0; i < 16; ++i) {
                core_->device()->CreateSampler(
                    &descs[i], {base.ptr + static_cast<SIZE_T>(block * 16 + i) *
                                               sampler_increment_});
            }
        }
        const auto gpu =
            gpu_sampler_heap_->GetGPUDescriptorHandleForHeapStart();
        if (block != bound_.sampler_block) {
            list_->SetGraphicsRootDescriptorTable(
                core::kRootPixelSamplers,
                {gpu.ptr +
                 static_cast<UINT64>(block) * 16 * sampler_increment_});
            bound_.sampler_block = block;
        }
        samplers_dirty_ = false;
    }
    bound_shadow_mask_ = shadows;
    bound_sampler_mask_ = mask;
    // Constants and fixed state.
    const auto before = upload_->constant_uploads();
    auto vsc =
        upload_->upload_constants(*core_, vs_constants_, vp.constants_used);
    auto psc =
        upload_->upload_constants(*core_, ps_constants_, pp.constants_used);
    if (!vsc || !psc) {
        return std::unexpected(std::string("constant upload"));
    }
    open_upload_ += (upload_->constant_uploads() - before) * 4096;
    const auto zero = zero_buffer_->GetGPUVirtualAddress();
    if (fixed) {
        const auto c = fixed_vertex_constants(
            transform(D3DTS_WORLD), transform(D3DTS_VIEW),
            transform(D3DTS_PROJECTION), viewport_);
        auto span = upload_->allocate_waiting(*core_, 256, 256);
        if (!span) {
            return std::unexpected(std::string("fixed-function constants"));
        }
        std::memcpy(span->cpu, &c, sizeof(c));
        open_upload_ += 256;
        *vsc = span->gpu;
    }
    set_constants(core::kRootVertexConstants, *vsc != 0 ? *vsc : zero);
    set_constants(core::kRootPixelConstants, *psc != 0 ? *psc : zero);
    if (fixed_dirty_ || fixed_batch_ != upload_->logic().batch()) {
        const auto f = fixed_state(
            rs_, static_cast<std::uint32_t>(viewport_.Width),
            static_cast<std::uint32_t>(viewport_.Height), clip_planes_);
        auto span = upload_->allocate_waiting(*core_, 256, 256);
        if (!span) {
            return std::unexpected(std::string("fixed state upload"));
        }
        std::memcpy(span->cpu, &f, sizeof(f));
        open_upload_ += 256;
        fixed_address_ = span->gpu;
        fixed_batch_ = upload_->logic().batch();
        fixed_dirty_ = false;
    }
    set_constants(core::kRootFixedState, fixed_address_);
    if (viewport_dirty_) {
        const D3D12_VIEWPORT vp12{static_cast<float>(viewport_.X),
                                  static_cast<float>(viewport_.Y),
                                  static_cast<float>(viewport_.Width),
                                  static_cast<float>(viewport_.Height),
                                  viewport_.MinZ,
                                  viewport_.MaxZ};
        list_->RSSetViewports(1, &vp12);
        const Image& t = resolve(*targets_[0]);
        D3D12_RECT sc{0, 0,
                      static_cast<LONG>(t.level_width(targets_[0]->level())),
                      static_cast<LONG>(t.level_height(targets_[0]->level()))};
        if (rs_[D3DRS_SCISSORTESTENABLE] != 0) {
            sc.left = std::max(sc.left, scissor_.left);
            sc.top = std::max(sc.top, scissor_.top);
            sc.right = std::max(sc.left, std::min(sc.right, scissor_.right));
            sc.bottom = std::max(sc.top, std::min(sc.bottom, scissor_.bottom));
        }
        list_->RSSetScissorRects(1, &sc);
        viewport_dirty_ = false;
    }
    if (dynamic_dirty_) {
        const auto factor = rs_[D3DRS_BLENDFACTOR];
        const float bf[4] = {static_cast<float>((factor >> 16) & 0xff) / 255.0F,
                             static_cast<float>((factor >> 8) & 0xff) / 255.0F,
                             static_cast<float>(factor & 0xff) / 255.0F,
                             static_cast<float>((factor >> 24) & 0xff) /
                                 255.0F};
        list_->OMSetBlendFactor(bf);
        list_->OMSetStencilRef(rs_[D3DRS_STENCILREF] & 0xffU);
        dynamic_dirty_ = false;
    }
    if (topology_ != shape.topology) {
        list_->IASetPrimitiveTopology(shape.topology);
        topology_ = shape.topology;
    }
    // A sampler heap rollover can submit and reopen the command list.
    // Read the source before preparation, but upload to the final list.
    if (!converted.values.empty()) {
        const auto bytes = converted.values.size() * sizeof(Converted::Row);
        auto span = upload_alloc(bytes, 16, false);
        if (!span)
            return std::unexpected(span.error());
        std::memcpy(span->cpu, converted.values.data(), bytes);
        const auto n = static_cast<UINT>(declaration_->raw().size());
        for (UINT i = 0; i < n; ++i)
            converted.views[i].BufferLocation += span->gpu;
        list_->IASetVertexBuffers(17, n, converted.views.data());
    } else if (converted.pins[0]) {
        const auto n = static_cast<UINT>(declaration_->raw().size());
        for (UINT i = 0; i < n; ++i)
            converted.pins[i]->mark_used(pending());
        list_->IASetVertexBuffers(17, n, converted.views.data());
    }
    barriers_now();
    return {};
}

bool Device::bound_as_target(const Image& image) const {
    for (const auto* t : targets_) {
        if (t == nullptr) {
            break;
        }
        if (&resolve(*t) == &image) {
            return true;
        }
    }
    return depth_bound_ && depth_ != nullptr && depth_->image().get() == &image;
}

bool Device::bind_streams(bool indexed) {
    std::array<D3D12_VERTEX_BUFFER_VIEW, 16> views;
    const UINT count = declaration_->streams();
    for (UINT i = 0; i < count; ++i) {
        const auto& s = streams_[i];
        views[i] = {};
        if (s.buffer == nullptr) {
            continue;
        }
        auto& data = s.buffer->data();
        const auto address = data.gpu_address();
        if (address == 0) {
            refuse("draw from a system-memory vertex buffer");
            return false;
        }
        const auto size = data.desc().bytes;
        views[i].BufferLocation = address + s.offset;
        views[i].SizeInBytes = size > s.offset ? size - s.offset : 0;
        views[i].StrideInBytes = s.stride;
        resources_->require(data,
                            D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
        data.mark_used(pending());
    }
    set_vertex_buffers(count, views.data());
    if (indexed) {
        auto& idata = indices_->data();
        const auto address = idata.gpu_address();
        if (address == 0) {
            refuse("draw from a system-memory index buffer");
            return false;
        }
        const D3D12_INDEX_BUFFER_VIEW ib{
            address, idata.desc().bytes,
            indices_->desc().Format == D3DFMT_INDEX32 ? DXGI_FORMAT_R32_UINT
                                                      : DXGI_FORMAT_R16_UINT};
        resources_->require(idata, D3D12_RESOURCE_STATE_INDEX_BUFFER);
        idata.mark_used(pending());
        set_index_buffer(ib);
    }
    barriers_now();
    return true;
}

HRESULT STDMETHODCALLTYPE Device::DrawPrimitive(D3DPRIMITIVETYPE type,
                                                UINT start, UINT primitives) {
    Guard guard(this);
    if (lost_ != Lost::none) {
        ++stats_.skipped_draws;
        return D3D_OK;
    }
    const auto shape = draw_shape(type, primitives);
    if (!shape || list_ == nullptr) {
        return shape ? D3DERR_DEVICELOST : D3DERR_INVALIDCALL;
    }
    if (shape->fan && shape->vertices > 65535) {
        refuse("fan above 65535 vertices");
        ++stats_.skipped_draws;
        return D3DERR_INVALIDCALL;
    }
    const std::uint64_t fan_bytes =
        shape->fan ? static_cast<std::uint64_t>(primitives) * 6 : 0;
    if (!room_for_draw(fan_bytes)) {
        return D3DERR_DEVICELOST;
    }
    const ConvertedUse use(converted_);
    auto& converted = use.converted;
    if (!raw_inputs(converted)) {
        refuse("raw vertex conversion");
        ++stats_.skipped_draws;
        return D3DERR_INVALIDCALL;
    }
    if (auto prepared = prepare_draw(*shape, converted); !prepared) {
        refuse("draw", prepared.error());
        ++stats_.skipped_draws;
        return D3D_OK;
    }
    if (!bind_streams(false)) {
        ++stats_.skipped_draws;
        return D3D_OK;
    }
    if (shape->fan) {
        auto span = upload_alloc(fan_bytes, 4, false);
        if (!span) {
            refuse("fan indices", span.error());
            ++stats_.skipped_draws;
            return D3D_OK;
        }
        fan_indices(primitives, reinterpret_cast<std::uint16_t*>(span->cpu));
        const D3D12_INDEX_BUFFER_VIEW ib{
            span->gpu, static_cast<UINT>(fan_bytes), DXGI_FORMAT_R16_UINT};
        set_index_buffer(ib);
        list_->DrawIndexedInstanced(primitives * 3, 1, 0,
                                    static_cast<INT>(start), 0);
    } else {
        list_->DrawInstanced(shape->vertices, 1, start, 0);
    }
    ++stats_.draws;
    return D3D_OK;
}

// Do not assume alignment of a user memory index array.
void expand_fan(const void* input, std::byte* output, UINT count, UINT step) {
    const auto* src = static_cast<const std::byte*>(input);
    for (UINT i = 0; i < count; ++i) {
        std::memcpy(output, src, step);
        std::memcpy(output + step, src + (i + 1) * step, 2 * step);
        output += 3 * step;
    }
}

HRESULT STDMETHODCALLTYPE Device::DrawIndexedPrimitive(D3DPRIMITIVETYPE type,
                                                       INT base_vertex, UINT,
                                                       UINT, UINT start,
                                                       UINT primitives) {
    Guard guard(this);
    if (lost_ != Lost::none) {
        ++stats_.skipped_draws;
        return D3D_OK;
    }
    const auto shape = draw_shape(type, primitives);
    if (!shape || list_ == nullptr || indices_ == nullptr) {
        return list_ == nullptr ? D3DERR_DEVICELOST : D3DERR_INVALIDCALL;
    }
    const UINT step = indices_->desc().Format == D3DFMT_INDEX32 ? 4U : 2U;
    const auto bytes = shape->fan ? 3ULL * primitives * step : 0;
    std::vector<std::byte> expanded;
    if (shape->fan) {
        auto& src = indices_->data();
        if (bytes > kUploadRingBytes / 4 || !bytes || src.locked() ||
            (std::uint64_t(start) + shape->vertices) * step > src.desc().bytes)
            return D3DERR_INVALIDCALL;
        try {
            expanded.resize(static_cast<size_t>(bytes));
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        }
        // Read before prepare_draw: a default-pool readback can submit.
        auto raw =
            src.lock(start * step, shape->vertices * step, D3DLOCK_READONLY);
        if (!raw)
            return D3DERR_INVALIDCALL;
        expand_fan(*raw, expanded.data(), primitives, step);
        if (!src.unlock())
            return D3DERR_INVALIDCALL;
    }
    if (!room_for_draw(bytes + 4)) {
        return D3DERR_DEVICELOST;
    }
    const ConvertedUse use(converted_);
    auto& converted = use.converted;
    if (!raw_inputs(converted)) {
        refuse("raw vertex conversion");
        ++stats_.skipped_draws;
        return D3DERR_INVALIDCALL;
    }
    if (auto prepared = prepare_draw(*shape, converted); !prepared) {
        refuse("draw", prepared.error());
        ++stats_.skipped_draws;
        return D3D_OK;
    }
    if (!bind_streams(!shape->fan)) {
        ++stats_.skipped_draws;
        return D3D_OK;
    }
    if (shape->fan) {
        auto upload = upload_alloc(bytes, 4, false);
        if (!upload)
            return E_OUTOFMEMORY;
        std::memcpy(upload->cpu, expanded.data(), expanded.size());
        const D3D12_INDEX_BUFFER_VIEW ib{upload->gpu, static_cast<UINT>(bytes),
                                         step == 4 ? DXGI_FORMAT_R32_UINT
                                                   : DXGI_FORMAT_R16_UINT};
        set_index_buffer(ib);
        start = 0;
    }
    list_->DrawIndexedInstanced(shape->fan ? primitives * 3 : shape->vertices,
                                streams_[0].frequency & 0x3fffffffU, start,
                                base_vertex, 0);
    ++stats_.draws;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::DrawPrimitiveUP(D3DPRIMITIVETYPE type,
                                                  UINT primitives,
                                                  const void* data,
                                                  UINT stride) {
    Guard guard(this);
    if (lost_ != Lost::none) {
        ++stats_.skipped_draws;
        return D3D_OK;
    }
    const auto shape = draw_shape(type, primitives);
    if (!shape || data == nullptr || stride == 0 || list_ == nullptr) {
        return list_ == nullptr ? D3DERR_DEVICELOST : D3DERR_INVALIDCALL;
    }
    const std::uint64_t vertex_bytes =
        static_cast<std::uint64_t>(shape->vertices) * stride;
    const std::uint64_t fan_bytes =
        shape->fan ? static_cast<std::uint64_t>(primitives) * 6 : 0;
    if (vertex_bytes + fan_bytes > kUploadRingBytes / 4 ||
        (shape->fan && shape->vertices > 65535)) {
        refuse("DrawPrimitiveUP too large");
        ++stats_.skipped_draws;
        return D3DERR_INVALIDCALL;
    }
    if (!room_for_draw(vertex_bytes + fan_bytes + 32)) {
        return D3DERR_DEVICELOST;
    }
    // D3D9 unbinds stream 0 after a UP draw.
    rebind(streams_[0].buffer, static_cast<VertexBuffer*>(nullptr));
    streams_[0].offset = 0;
    streams_[0].stride = 0;
    const ConvertedUse use(converted_);
    auto& converted = use.converted;
    if (!raw_inputs(converted, data, 0, shape->vertices, stride)) {
        refuse("raw vertex conversion");
        ++stats_.skipped_draws;
        return D3DERR_INVALIDCALL;
    }
    if (auto prepared = prepare_draw(*shape, converted); !prepared) {
        refuse("draw", prepared.error());
        ++stats_.skipped_draws;
        return D3D_OK;
    }
    auto span = upload_alloc(vertex_bytes, 16, false);
    if (!span) {
        refuse("UP vertices", span.error());
        ++stats_.skipped_draws;
        return D3D_OK;
    }
    std::memcpy(span->cpu, data, static_cast<std::size_t>(vertex_bytes));
    const D3D12_VERTEX_BUFFER_VIEW vb{span->gpu,
                                      static_cast<UINT>(vertex_bytes), stride};
    set_vertex_buffers(1, &vb);
    if (shape->fan) {
        auto ispan = upload_alloc(fan_bytes, 4, false);
        if (!ispan) {
            refuse("fan indices", ispan.error());
            ++stats_.skipped_draws;
            return D3D_OK;
        }
        fan_indices(primitives, reinterpret_cast<std::uint16_t*>(ispan->cpu));
        const D3D12_INDEX_BUFFER_VIEW ib{
            ispan->gpu, static_cast<UINT>(fan_bytes), DXGI_FORMAT_R16_UINT};
        set_index_buffer(ib);
        list_->DrawIndexedInstanced(primitives * 3, 1, 0, 0, 0);
    } else {
        list_->DrawInstanced(shape->vertices, 1, 0, 0);
    }
    ++stats_.draws;
    return D3D_OK;
}

HRESULT STDMETHODCALLTYPE Device::DrawIndexedPrimitiveUP(
    D3DPRIMITIVETYPE type, UINT min_index, UINT vertices, UINT primitives,
    const void* indices, D3DFORMAT index_format, const void* data,
    UINT stride) {
    Guard guard(this);
    if (lost_ != Lost::none) {
        ++stats_.skipped_draws;
        return D3D_OK;
    }
    const auto shape = draw_shape(type, primitives);
    if (!shape || data == nullptr || indices == nullptr || stride == 0 ||
        list_ == nullptr ||
        (index_format != D3DFMT_INDEX16 && index_format != D3DFMT_INDEX32)) {
        return list_ == nullptr ? D3DERR_DEVICELOST : D3DERR_INVALIDCALL;
    }
    const std::uint64_t vertex_bytes =
        static_cast<std::uint64_t>(vertices) * stride;
    const UINT index_size = index_format == D3DFMT_INDEX32 ? 4U : 2U;
    const std::uint64_t index_bytes =
        (shape->fan ? 3ULL * primitives : shape->vertices) * index_size;
    if (vertex_bytes > kUploadRingBytes / 4 ||
        vertex_bytes + index_bytes > kUploadRingBytes / 4 ||
        min_index > INT_MAX ||
        (std::uint64_t(min_index) + vertices) * stride > SIZE_MAX) {
        refuse("DrawIndexedPrimitiveUP too large");
        ++stats_.skipped_draws;
        return D3DERR_INVALIDCALL;
    }
    if (!room_for_draw(vertex_bytes + index_bytes + 32)) {
        return D3DERR_DEVICELOST;
    }
    rebind(streams_[0].buffer, static_cast<VertexBuffer*>(nullptr));
    streams_[0].offset = 0;
    streams_[0].stride = 0;
    rebind(indices_, static_cast<IndexBuffer*>(nullptr));
    const ConvertedUse use(converted_);
    auto& converted = use.converted;
    if (!raw_inputs(converted, data, min_index, vertices, stride)) {
        refuse("raw vertex conversion");
        ++stats_.skipped_draws;
        return D3DERR_INVALIDCALL;
    }
    if (auto prepared = prepare_draw(*shape, converted); !prepared) {
        refuse("draw", prepared.error());
        ++stats_.skipped_draws;
        return D3D_OK;
    }
    auto vspan =
        upload_alloc(std::max<std::uint64_t>(vertex_bytes, 16), 16, false);
    auto ispan = upload_alloc(index_bytes, 4, false);
    if (!vspan || !ispan) {
        refuse("UP upload");
        ++stats_.skipped_draws;
        return D3D_OK;
    }
    std::memcpy(vspan->cpu,
                static_cast<const std::byte*>(data) +
                    static_cast<std::size_t>(min_index) * stride,
                static_cast<std::size_t>(vertex_bytes));
    if (shape->fan)
        expand_fan(indices, reinterpret_cast<std::byte*>(ispan->cpu),
                   primitives, index_size);
    else
        std::memcpy(ispan->cpu, indices, static_cast<std::size_t>(index_bytes));
    const D3D12_VERTEX_BUFFER_VIEW vb{vspan->gpu,
                                      static_cast<UINT>(vertex_bytes), stride};
    set_vertex_buffers(1, &vb);
    const D3D12_INDEX_BUFFER_VIEW ib{ispan->gpu, static_cast<UINT>(index_bytes),
                                     index_size == 4 ? DXGI_FORMAT_R32_UINT
                                                     : DXGI_FORMAT_R16_UINT};
    set_index_buffer(ib);
    list_->DrawIndexedInstanced(shape->fan ? primitives * 3 : shape->vertices,
                                1, 0, -static_cast<INT>(min_index), 0);
    ++stats_.draws;
    return D3D_OK;
}

// ---------------------------------------------------------------------------
// Our IDirect3D9

#include "threaded_device.inc"

class Direct3D9 final : public IDirect3D9 {
  public:
    Direct3D9(IDirect3D9* inner, DirectOptions options)
        : inner_(inner), options_(std::move(options)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_IDirect3D9) {
            *out = static_cast<IDirect3D9*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = --refs_;
        if (r == 0) {
            delete this;
        }
        return r;
    }
    HRESULT STDMETHODCALLTYPE RegisterSoftwareDevice(void* f) override {
        return inner_->RegisterSoftwareDevice(f);
    }
    UINT STDMETHODCALLTYPE GetAdapterCount() override {
        return inner_->GetAdapterCount();
    }
    HRESULT STDMETHODCALLTYPE
    GetAdapterIdentifier(UINT a, DWORD f, D3DADAPTER_IDENTIFIER9* id) override {
        return inner_->GetAdapterIdentifier(a, f, id);
    }
    UINT STDMETHODCALLTYPE GetAdapterModeCount(UINT a, D3DFORMAT f) override {
        return inner_->GetAdapterModeCount(a, f);
    }
    HRESULT STDMETHODCALLTYPE EnumAdapterModes(UINT a, D3DFORMAT f, UINT m,
                                               D3DDISPLAYMODE* mode) override {
        return inner_->EnumAdapterModes(a, f, m, mode);
    }
    HRESULT STDMETHODCALLTYPE
    GetAdapterDisplayMode(UINT a, D3DDISPLAYMODE* m) override {
        return inner_->GetAdapterDisplayMode(a, m);
    }
    HRESULT STDMETHODCALLTYPE CheckDeviceType(UINT a, D3DDEVTYPE t,
                                              D3DFORMAT af, D3DFORMAT bf,
                                              BOOL w) override {
        return inner_->CheckDeviceType(a, t, af, bf, w);
    }
    HRESULT STDMETHODCALLTYPE CheckDeviceFormat(UINT a, D3DDEVTYPE t,
                                                D3DFORMAT af, DWORD u,
                                                D3DRESOURCETYPE r,
                                                D3DFORMAT f) override {
        return inner_->CheckDeviceFormat(a, t, af, u, r, f);
    }
    HRESULT STDMETHODCALLTYPE CheckDeviceMultiSampleType(UINT a, D3DDEVTYPE t,
                                                         D3DFORMAT f, BOOL w,
                                                         D3DMULTISAMPLE_TYPE m,
                                                         DWORD* q) override {
        return inner_->CheckDeviceMultiSampleType(a, t, f, w, m, q);
    }
    HRESULT STDMETHODCALLTYPE CheckDepthStencilMatch(UINT a, D3DDEVTYPE t,
                                                     D3DFORMAT af, D3DFORMAT rf,
                                                     D3DFORMAT df) override {
        return inner_->CheckDepthStencilMatch(a, t, af, rf, df);
    }
    HRESULT STDMETHODCALLTYPE CheckDeviceFormatConversion(
        UINT a, D3DDEVTYPE t, D3DFORMAT s, D3DFORMAT d) override {
        return inner_->CheckDeviceFormatConversion(a, t, s, d);
    }
    HRESULT STDMETHODCALLTYPE GetDeviceCaps(UINT a, D3DDEVTYPE t,
                                            D3DCAPS9* c) override {
        return inner_->GetDeviceCaps(a, t, c);
    }
    HMONITOR STDMETHODCALLTYPE GetAdapterMonitor(UINT a) override {
        return inner_->GetAdapterMonitor(a);
    }
    HRESULT STDMETHODCALLTYPE CreateDevice(UINT a, D3DDEVTYPE t, HWND focus,
                                           DWORD behavior,
                                           D3DPRESENT_PARAMETERS* p,
                                           IDirect3DDevice9** out) override {
        std::string reason;
        const HRESULT hr = create_direct_device(this, a, t, focus, behavior, p,
                                                options_, out, reason);
        if (SUCCEEDED(hr)) {
            return hr;
        }
        if (options_.log != nullptr) {
            options_.log("d3d12-direct-fallback", reason.c_str(),
                         options_.log_context);
        }
        return inner_->CreateDevice(a, t, focus, behavior, p, out);
    }

  private:
    std::atomic<ULONG> refs_{1};
    ComPtr<IDirect3D9> inner_;
    DirectOptions options_;
};

} // namespace

HRESULT create_direct_device(IDirect3D9* factory, UINT adapter, D3DDEVTYPE type,
                             HWND focus, DWORD behavior,
                             D3DPRESENT_PARAMETERS* parameters,
                             const DirectOptions& options,
                             IDirect3DDevice9** output,
                             std::string& reason) noexcept {
    if (output == nullptr || parameters == nullptr || factory == nullptr) {
        reason = "invalid arguments";
        return D3DERR_INVALIDCALL;
    }
    *output = nullptr;
    // Held until success: an exception releases the device, its D3D12
    // objects and its swap chain before the caller falls back on the same
    // window.
    struct Releaser {
        void operator()(Device* d) const { d->Release(); }
    };
    std::unique_ptr<Device, Releaser> device;
    try {
        D3DPRESENT_PARAMETERS p = *parameters;
        device.reset(
            new Device(factory, adapter, type, focus, behavior, options));
        if (!device->initialize(p, reason)) {
            device.reset();
            if (options.log != nullptr) {
                options.log("d3d12-direct-refused", reason.c_str(),
                            options.log_context);
            }
            return D3DERR_NOTAVAILABLE;
        }
        // The behaviour flags the game asked (MULTITHREADED, FPU_PRESERVE,
        // vertex processing) are written with the creation.
        const std::string created = std::format(
            "{}x{} interval {} behavior 0x{:08x}", p.BackBufferWidth,
            p.BackBufferHeight, p.PresentationInterval, behavior);
        *parameters = p;
        const bool threaded = device->start_rendering_thread();
        Device* const made = device.release();
        *output = made->shown();
        if (options.log != nullptr && options.render_thread) {
            options.log("d3d12-direct-rendering-thread",
                        threaded ? "on" : "off (one thread as before)",
                        options.log_context);
        }
        if (options.log != nullptr) {
            options.log("d3d12-direct-created", created.c_str(),
                        options.log_context);
        }
        return D3D_OK;
    } catch (const std::exception& e) {
        device.reset();
        reason = std::string("exception ") + e.what();
        return E_FAIL;
    } catch (...) {
        device.reset();
        reason = "exception";
        return E_FAIL;
    }
}

IDirect3D9* create_direct3d9(IDirect3D9* inner, const DirectOptions& options) {
    if (inner == nullptr) {
        return nullptr;
    }
    return new Direct3D9(inner, options);
}

namespace {
Device* our_device(IDirect3DDevice9* device) {
    if (device == nullptr) {
        return nullptr;
    }
    void* found = nullptr;
    if (FAILED(device->QueryInterface(kDeviceId, &found))) {
        return nullptr;
    }
    return static_cast<Device*>(found);
}
} // namespace

bool direct_device_stats(IDirect3DDevice9* device, DirectStats& stats) {
    Device* d = our_device(device);
    if (d == nullptr) {
        return false;
    }
    Device::Guard guard(d);
    stats = d->stats();
    stats.front_writes = d->front_writes();
    return true;
}

bool is_direct_device(IDirect3DDevice9* device) {
    return our_device(device) != nullptr;
}

HRESULT direct_device_save_pipelines(IDirect3DDevice9* device) {
    Device* d = our_device(device);
    if (d == nullptr) {
        return E_NOINTERFACE;
    }
    Device::Guard guard(d);
    return d->save_pipelines();
}

HRESULT direct_device_fail_next_reset(IDirect3DDevice9* device) {
    Device* d = our_device(device);
    if (d == nullptr) {
        return E_NOINTERFACE;
    }
    Device::Guard guard(d);
    d->fail_next_reset();
    return S_OK;
}

} // namespace tdur::render::d3d9dev
