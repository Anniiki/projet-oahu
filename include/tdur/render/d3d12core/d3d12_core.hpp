#pragma once

// Shared D3D12 core of the D3D9 device on D3D12. New platform code written for the project, no game
// routine. It builds in Win32, for the observation mod that will load it in
// the game process, and in x64, for the native client. No exception crosses
// this interface: every failure is a CoreError naming the D3D12 step.
//
// Pieces: device and fence; root signature of the SM2 binding contract; upload
// ring for constants; D3D9 dynamic buffers with DISCARD and NOOVERWRITE;
// persistent pipeline cache keyed by the SM2 DXIL cache identity; direct swap
// chain with three buffers and a frame latency object.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>
#include <wrl/client.h>

#include "tdur/render/d3d12core/pso_key.hpp"
#include "tdur/render/d3d12core/ring.hpp"

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace tdur::render::d3d12core {

template <class T> using ComPtr = Microsoft::WRL::ComPtr<T>;

struct CoreError {
    HRESULT result = E_FAIL;
    const char* step = "";
};
template <class T> using CoreResult = std::expected<T, CoreError>;

[[nodiscard]] std::string describe(const CoreError& error);

// SHA-256 of the program tokens, the key of the SM2 DXIL cache (bcrypt).
[[nodiscard]] std::optional<Sha256>
program_sha256(std::span<const std::uint32_t> tokens);

struct DeviceOptions {
    bool warp = false;        // software adapter
    bool debug_layer = false; // only when the Graphics Tools are installed
};

class CoreDevice {
  public:
    [[nodiscard]] static CoreResult<std::unique_ptr<CoreDevice>>
    create(const DeviceOptions& options);
    ~CoreDevice();
    CoreDevice(const CoreDevice&) = delete;
    CoreDevice& operator=(const CoreDevice&) = delete;

    [[nodiscard]] ID3D12Device* device() const { return device_.Get(); }
    [[nodiscard]] ID3D12CommandQueue* queue() const { return queue_.Get(); }
    [[nodiscard]] IDXGIFactory4* factory() const { return factory_.Get(); }
    [[nodiscard]] const DXGI_ADAPTER_DESC1& adapter() const { return adapter_; }
    [[nodiscard]] std::uint64_t driver_version() const {
        return driver_version_;
    }
    [[nodiscard]] bool tearing_supported() const { return tearing_; }
    [[nodiscard]] bool debug_layer_active() const {
        return info_queue_ != nullptr;
    }
    // Messages of severity error or corruption stored by the debug layer.
    [[nodiscard]] std::uint64_t debug_errors() const;
    void print_debug_messages() const;

    [[nodiscard]] PsoCacheIdentity
    cache_identity(std::uint32_t translator_version,
                   std::uint32_t root_signature_version) const;

    // Fence of the queue. `pending()` is the value the next `signal()` will
    // write: work recorded now is retired once it completes.
    [[nodiscard]] CoreResult<std::uint64_t> signal();
    [[nodiscard]] std::uint64_t completed() const;
    [[nodiscard]] std::uint64_t pending() const { return last_signal_ + 1; }
    [[nodiscard]] std::uint64_t last_signal() const { return last_signal_; }
    [[nodiscard]] CoreResult<void> wait(std::uint64_t value,
                                        DWORD milliseconds = INFINITE);
    [[nodiscard]] CoreResult<void> wait_idle();
    [[nodiscard]] std::uint64_t cpu_waits() const { return waits_; }

  private:
    CoreDevice() = default;

    ComPtr<IDXGIFactory4> factory_;
    ComPtr<IDXGIAdapter1> adapter_object_;
    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<ID3D12Fence> fence_;
    ComPtr<ID3D12InfoQueue> info_queue_;
    HANDLE event_ = nullptr;
    DXGI_ADAPTER_DESC1 adapter_{};
    std::uint64_t driver_version_ = 0;
    std::uint64_t last_signal_ = 0;
    std::uint64_t waits_ = 0;
    bool tearing_ = false;
};

// Root signature of the SM2 binding contract
// (docs/evidence/sm2_translation.md): b0 vertex constants, b1 pixel constants,
// b2 fixed state, t0-t15 and s0-s15 of the pixel stage. Root constant buffers
// point into the upload ring.
inline constexpr UINT kRootVertexConstants = 0;
inline constexpr UINT kRootPixelConstants = 1;
inline constexpr UINT kRootFixedState = 2;
inline constexpr UINT kRootPixelTextures = 3;
inline constexpr UINT kRootPixelSamplers = 4;
inline constexpr UINT kPixelSamplerCount = 16;

struct RootSignature {
    ComPtr<ID3D12RootSignature> object;
    std::uint32_t version = 0; // 0x11 for 1.1, 0x10 for 1.0
};
[[nodiscard]] CoreResult<RootSignature>
create_d3d9_root_signature(ID3D12Device* device);

// Command allocators reused in turn; reusing one waits for the fence of the
// work it recorded (three by default, matching the swap chain).
class CommandRing {
  public:
    [[nodiscard]] static CoreResult<std::unique_ptr<CommandRing>>
    create(ID3D12Device* device, std::uint32_t count = 3);
    [[nodiscard]] CoreResult<ID3D12GraphicsCommandList*>
    begin(CoreDevice& device);
    // Close, execute, signal; returns the fence of the submitted work.
    [[nodiscard]] CoreResult<std::uint64_t> submit(CoreDevice& device);
    [[nodiscard]] ID3D12GraphicsCommandList* list() const {
        return list_.Get();
    }

  private:
    CommandRing() = default;
    std::vector<ComPtr<ID3D12CommandAllocator>> allocators_;
    std::vector<std::uint64_t> fences_;
    ComPtr<ID3D12GraphicsCommandList> list_;
    std::uint32_t next_ = 0;
    std::uint32_t current_ = 0;
    bool recording_ = false;
};

struct UploadSpan {
    std::byte* cpu = nullptr;
    D3D12_GPU_VIRTUAL_ADDRESS gpu = 0;
    std::uint64_t offset = 0;
};

// FencedRing over one upload buffer mapped for its whole life.
class UploadRing {
  public:
    [[nodiscard]] static CoreResult<std::unique_ptr<UploadRing>>
    create(ID3D12Device* device, std::uint64_t capacity);
    ~UploadRing();
    UploadRing(const UploadRing&) = delete;
    UploadRing& operator=(const UploadRing&) = delete;

    [[nodiscard]] std::optional<UploadSpan> allocate(std::uint64_t size,
                                                     std::uint64_t alignment);
    // Retires completed spans first; waits for the fence that frees room if
    // needed. Refused when unsubmitted allocations fill the ring.
    [[nodiscard]] CoreResult<UploadSpan>
    allocate_waiting(CoreDevice& device, std::uint64_t size,
                     std::uint64_t alignment);
    void close(std::uint64_t fence) { ring_.close(fence); }
    void retire(std::uint64_t completed) { ring_.retire(completed); }

    // Uploads the first `used` registers of a stage unless the same values
    // were already uploaded in the open batch (before the next close), at
    // 256-byte alignment for a root constant buffer; returns the GPU address
    // to bind (0 when `used` is 0).
    [[nodiscard]] CoreResult<D3D12_GPU_VIRTUAL_ADDRESS>
    upload_constants(CoreDevice& device, ConstantShadow& shadow,
                     std::uint32_t used);

    [[nodiscard]] const FencedRing& logic() const { return ring_; }
    [[nodiscard]] ID3D12Resource* resource() const { return buffer_.Get(); }
    [[nodiscard]] std::uint64_t waits() const { return waits_; }
    [[nodiscard]] std::uint64_t constant_uploads() const { return uploads_; }
    [[nodiscard]] std::uint64_t constant_reuses() const { return reuses_; }

  private:
    explicit UploadRing(std::uint64_t capacity) : ring_(capacity) {}
    FencedRing ring_;
    ComPtr<ID3D12Resource> buffer_;
    std::byte* mapped_ = nullptr;
    D3D12_GPU_VIRTUAL_ADDRESS base_ = 0;
    std::uint64_t waits_ = 0;
    std::uint64_t uploads_ = 0;
    std::uint64_t reuses_ = 0;
};

// D3D9 vertex or index buffer in upload memory, one committed buffer per
// version (DynamicVersions), each mapped for its whole life.
class DynamicBuffer {
  public:
    struct Locked {
        std::byte* data = nullptr; // null when decision.action is wait
        LockDecision decision;
    };

    [[nodiscard]] static CoreResult<std::unique_ptr<DynamicBuffer>>
    create(ID3D12Device* device, std::uint32_t bytes,
           std::uint32_t max_versions);
    ~DynamicBuffer();
    DynamicBuffer(const DynamicBuffer&) = delete;
    DynamicBuffer& operator=(const DynamicBuffer&) = delete;

    [[nodiscard]] CoreResult<Locked>
    lock(std::uint32_t d3d9_flags, bool dynamic_usage, std::uint64_t completed);
    // Same, waiting on the device fence while every version is in use.
    [[nodiscard]] CoreResult<Locked> lock_waiting(CoreDevice& device,
                                                  std::uint32_t d3d9_flags,
                                                  bool dynamic_usage);
    void mark_used(std::uint64_t fence) { versions_.mark_used(fence); }
    // Address of the current version; 0 once the buffer is faulted.
    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS gpu_address() const;
    // A version could not be allocated: every later lock is refused.
    [[nodiscard]] bool faulted() const { return faulted_; }
    [[nodiscard]] std::uint32_t size() const { return bytes_; }
    [[nodiscard]] const DynamicVersions& versions() const { return versions_; }
    [[nodiscard]] std::uint64_t renames() const { return renames_; }
    [[nodiscard]] std::uint64_t copies() const { return copies_; }

  private:
    DynamicBuffer(ID3D12Device* device, std::uint32_t bytes,
                  std::uint32_t max_versions)
        : device_(device), versions_(max_versions), bytes_(bytes) {}
    [[nodiscard]] CoreResult<void> add_version();

    ComPtr<ID3D12Device> device_;
    DynamicVersions versions_;
    std::vector<ComPtr<ID3D12Resource>> buffers_;
    std::vector<std::byte*> mapped_;
    std::uint32_t bytes_ = 0;
    std::uint64_t renames_ = 0;
    std::uint64_t copies_ = 0;
    bool faulted_ = false;
};

enum class PsoCacheState {
    loaded,         // library read from the cache file
    absent,         // no file yet: empty library
    file_refused,   // file refused by its header: empty library
    driver_refused, // D3D12 refused the library (other driver or adapter)
    unsupported,    // no pipeline library on this device: memory only
};
[[nodiscard]] const char* pso_cache_state_name(PsoCacheState state);

struct PsoCacheStats {
    std::uint64_t memory_hits = 0;
    std::uint64_t library_hits = 0;
    std::uint64_t created = 0;
    std::uint64_t stored = 0;
    std::uint64_t store_failures = 0;
};

// Programs of a pipeline built ahead of its draws. An empty pixel program is
// a pipeline without one (depth only).
struct PsoPrograms {
    std::vector<std::byte> vertex;
    std::vector<std::byte> pixel;
    std::vector<std::byte> geometry;
};
// Nothing: the programs are not there, the pipeline waits for its draw.
// Called on the warm-up thread, while the owner draws.
using PsoProgramLoader =
    std::function<std::optional<PsoPrograms>(const PsoKey&)>;

struct PsoWarmUp {
    std::size_t listed = 0;  // keys of the list file
    std::size_t ready = 0;   // pipelines built ahead
    std::size_t skipped = 0; // met by a draw first, or programs missing
    std::size_t failed = 0;  // refused by D3D12
    std::uint64_t us = 0;    // from the start to the last pipeline
    bool finished = false;
};

// Pipelines by PsoKey: memory map first, then the ID3D12PipelineLibrary read
// from the cache file, else created and stored. `save()` writes the library
// through a temporary file renamed over the old one. The cache folder is
// refused inside a Git work tree.
//
// The keys met are listed in `<file>.keys`, those of the last session
// first; `warm_up` builds them on a thread of its own. Everything else belongs
// to one thread, the owner's.
class PsoCache {
  public:
    [[nodiscard]] static CoreResult<std::unique_ptr<PsoCache>>
    open(ID3D12Device* device, const std::filesystem::path& file,
         const PsoCacheIdentity& identity);
    ~PsoCache();
    PsoCache(const PsoCache&) = delete;
    PsoCache& operator=(const PsoCache&) = delete;

    [[nodiscard]] CoreResult<ID3D12PipelineState*>
    get(const PsoKey& key, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc);
    // True when a file was written; false when nothing changed. Ends the
    // warm-up.
    [[nodiscard]] CoreResult<bool> save();

    // Builds the listed pipelines on a thread of lower priority. A draw that
    // needs the pipeline being built waits for it; any other goes its way.
    void warm_up(ID3D12RootSignature* root_signature, PsoProgramLoader loader);
    // Waits for the pipeline being built, at most.
    void stop_warm_up();
    [[nodiscard]] PsoWarmUp warm_up_state() const;

    [[nodiscard]] PsoCacheState state() const { return state_; }
    [[nodiscard]] PsoCacheStats stats() const;
    [[nodiscard]] const std::string& detail() const { return detail_; }

  private:
    PsoCache() = default;
    struct NameHash {
        std::size_t operator()(const PsoName& n) const {
            return static_cast<std::size_t>(n.low ^ (n.high * 31));
        }
    };

    struct Slot {
        ComPtr<ID3D12PipelineState> pipeline; // empty once done: refused
        bool done = false;                    // else a thread is building it
        bool used = false;                    // asked for by a draw
    };
    // Loads or creates the pipeline, without the lock, then files it.
    HRESULT build(const PsoName& name,
                  const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc, Slot& slot);
    void run_warm_up(const std::stop_token& stop,
                     ID3D12RootSignature* root_signature,
                     const PsoProgramLoader& loader);
    [[nodiscard]] CoreResult<bool> save_library();
    [[nodiscard]] CoreResult<bool> save_keys();

    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12Device1> device1_; // pipeline libraries, when available
    ComPtr<ID3D12PipelineLibrary> library_;
    std::vector<std::byte> blob_; // must outlive library_
    // Guards the slots, the statistics, `dirty_` and `warm_`. The elements of
    // the map never move.
    mutable std::mutex mutex_;
    std::condition_variable built_;
    std::unordered_map<PsoName, Slot, NameHash> slots_;
    std::vector<std::vector<std::byte>> listed_; // the file, as read
    std::vector<std::vector<std::byte>> used_;   // by the draws, in order
    PsoWarmUp warm_;
    std::filesystem::path file_;
    PsoCacheIdentity identity_;
    PsoCacheState state_ = PsoCacheState::unsupported;
    PsoCacheStats stats_;
    std::string detail_;
    bool dirty_ = false;
    std::jthread warm_thread_;
};

// Fills a pipeline description from the key and the DXIL of both programs.
// `elements` receives the input layout and must outlive the description.
void fill_pipeline_desc(const PipelineState& state,
                        ID3D12RootSignature* root_signature,
                        std::span<const std::byte> vertex_dxil,
                        std::span<const std::byte> pixel_dxil,
                        std::vector<D3D12_INPUT_ELEMENT_DESC>& elements,
                        D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc);

// Semantic name emitted by the SM2 translator for a D3DDECLUSAGE.
[[nodiscard]] const char* usage_semantic_name(std::uint8_t usage);

// Value of FixedState::half_pixel for a viewport. D3D9 puts pixel
// centres on integer coordinates, D3D12 on half integers: a D3D9 position
// lands half a pixel further right and down, so the clip-space offset per
// unit of w is (+1 / width, -1 / height). Measured on WARP and hardware by
// d3d12_core_gpu (texel to pixel mapping of a D3D9 screen quad).
[[nodiscard]] inline std::array<float, 2>
d3d9_half_pixel_offset(std::uint32_t width, std::uint32_t height) {
    return {width != 0 ? 1.0F / static_cast<float>(width) : 0.0F,
            height != 0 ? -1.0F / static_cast<float>(height) : 0.0F};
}

struct SwapChainOptions {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_B8G8R8A8_UNORM; // X8R8G8B8 of D3D9
    std::uint32_t max_latency = 1;
    std::uint32_t buffer_count = 3; // 2 to DirectSwapChain::kMaxBuffers
    bool allow_tearing = true;
};

// Flip model swap chain of the application window on the core queue, no
// intermediate window nor copy: three buffers by default, frame latency
// waitable object.
class DirectSwapChain {
  public:
    static constexpr std::uint32_t kMaxBuffers = 6;

    [[nodiscard]] static CoreResult<std::unique_ptr<DirectSwapChain>>
    create(CoreDevice& device, HWND window, const SwapChainOptions& options);
    ~DirectSwapChain();
    DirectSwapChain(const DirectSwapChain&) = delete;
    DirectSwapChain& operator=(const DirectSwapChain&) = delete;

    // Waits until DXGI takes a new frame; WAIT_OBJECT_0 or WAIT_TIMEOUT.
    [[nodiscard]] DWORD wait_frame(DWORD milliseconds);
    // S_OK or a DXGI status such as DXGI_STATUS_OCCLUDED; error otherwise.
    [[nodiscard]] CoreResult<HRESULT> present(std::uint32_t sync_interval);
    // The caller has waited for the GPU and dropped every buffer reference.
    [[nodiscard]] CoreResult<void> resize(std::uint32_t width,
                                          std::uint32_t height);

    [[nodiscard]] ID3D12Resource* buffer(std::uint32_t index) const {
        return buffers_[index].Get();
    }
    [[nodiscard]] std::uint32_t buffer_count() const { return count_; }
    [[nodiscard]] std::uint32_t current_index() const;
    [[nodiscard]] IDXGISwapChain3* object() const { return swap_.Get(); }
    [[nodiscard]] HANDLE latency_object() const { return latency_; }
    [[nodiscard]] bool tearing() const { return tearing_; }

  private:
    DirectSwapChain() = default;
    [[nodiscard]] CoreResult<void> acquire();

    ComPtr<IDXGISwapChain3> swap_;
    std::array<ComPtr<ID3D12Resource>, kMaxBuffers> buffers_;
    std::uint32_t count_ = 3;
    HANDLE latency_ = nullptr;
    UINT flags_ = 0;
    bool tearing_ = false;
};

} // namespace tdur::render::d3d12core
