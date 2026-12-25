#pragma once

// Resources and uploads of our D3D9 device on D3D12
// on the shared core. New platform code written for
// the project from the public Direct3D 9 and Direct3D 12 APIs; no game
// routine. Built in Win32 (observation mod) and x64 (native client).
//
// Pieces: textures (2D, cube, volume), surfaces (render targets, depth,
// offscreen plain), vertex and index buffers, their locks and D3D9 lock
// flags; copies through a bounded upload ring recorded in order in the
// host's command list; synchronous read backs; dynamic buffer versions in a
// sub-allocated upload pool; D3D12 states per subresource; deferred
// materialisation of render targets; Reset; bytes mapped in the process.
//
// The host (the D3D9 device or a trial) owns the command
// list through `CommandPort`. A single thread calls this layer.

#include "tdur/render/d3d12core/d3d12_core.hpp"
#include "tdur/render/d3d9res/res_format.hpp"
#include "tdur/render/d3d9res/res_logic.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tdur::render::d3d9res {

using d3d12core::ComPtr;
using d3d12core::CoreDevice;
using d3d12core::CoreResult;

// D3D9 result codes of <d3d9.h>.
inline constexpr HRESULT kD3dErrInvalidCall =
    static_cast<HRESULT>(0x8876086CUL);
inline constexpr HRESULT kD3dErrNotAvailable =
    static_cast<HRESULT>(0x8876086AUL);
inline constexpr HRESULT kD3dErrOutOfVideoMemory =
    static_cast<HRESULT>(0x8876017CUL);
inline constexpr HRESULT kD3dErrWasStillDrawing =
    static_cast<HRESULT>(0x8876021CUL);

// A refused call: what the D3D9 method returns, the name it is counted
// under, and the D3D12 failure behind it when there is one.
struct ResError {
    HRESULT result = kD3dErrInvalidCall;
    const char* refusal = refusal::kDevice;
    HRESULT cause = S_OK;
};
template <class T> using ResResult = std::expected<T, ResError>;

// Command list of the host. The layer records its barriers and copies into
// `list()`, in call order with the host's draws. `submit()` closes and
// executes the list, signals the core fence, opens a new list and returns
// the fence value of the submitted work; the host must rebind its state on
// the new list. A submission the host makes on its own must be followed by
// `ResourceManager::on_submitted`. `list()` is null when the host could not
// open a list (device lost, allocator refused): the fence of the submission
// that came before stays valid, and the layer refuses the next recording.
class CommandPort {
  public:
    virtual ~CommandPort() = default;
    [[nodiscard]] virtual ID3D12GraphicsCommandList* list() = 0;
    [[nodiscard]] virtual CoreResult<std::uint64_t> submit() = 0;
};

// Port over the shared command ring (trials, simple hosts).
class RingCommandPort final : public CommandPort {
  public:
    [[nodiscard]] static CoreResult<std::unique_ptr<RingCommandPort>>
    create(CoreDevice& core, std::uint32_t allocators = 3);
    [[nodiscard]] ID3D12GraphicsCommandList* list() override { return list_; }
    [[nodiscard]] CoreResult<std::uint64_t> submit() override;

  private:
    RingCommandPort() = default;
    CoreDevice* core_ = nullptr;
    std::unique_ptr<d3d12core::CommandRing> ring_;
    ID3D12GraphicsCommandList* list_ = nullptr;
};

struct ResourcePolicy {
    std::uint64_t transit_bytes = 32ULL << 20; // upload ring of the copies
    std::uint64_t pool_budget = 192ULL << 20;  // dynamic buffer versions
    std::uint32_t pool_page_bytes = 1U << 20;
    // Wait for the GPU when the manager is destroyed, in milliseconds. Past
    // it, the D3D12 memory the GPU may still use is leaked on purpose,
    // counted by `ResourceManager::shutdown_leaks`, never freed under it.
    std::uint32_t shutdown_wait_ms = 5000;
    // New policies of this project, declared, off by
    // default:
    // render targets and depth surfaces get their D3D12 resource at first
    // use (bind, lock, copy) instead of at creation;
    bool defer_targets = false;
    // MANAGED textures keep no permanent CPU copy; a lock of a level written
    // on the GPU reads it back synchronously (counted).
    bool managed_textures_without_copy = false;
    // A static DEFAULT buffer locked for writing a second time after
    // it was written keeps a CPU copy from then on, read back once, so that
    // later locks no longer wait for the GPU (nothing on the GPU writes a
    // D3D9 buffer). Bytes of these copies at most; 0: none.
    std::uint64_t kept_buffer_bytes = 0;
    // Host with a rendering thread: a static buffer of at most `front_buffer`
    // bytes written again and again keeps a second copy, of the application's
    // thread. Bytes of these copies at most; 0: none.
    std::uint64_t front_copy_bytes = 0;
    std::uint32_t front_buffer = 1U << 20;
};

enum class TextureKind : std::uint8_t { surface, texture, cube, volume };

struct TextureDesc {
    TextureKind kind = TextureKind::texture;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t depth = 1;  // volumes only
    std::uint32_t levels = 1; // 0: full chain (textures, cubes, volumes)
    std::uint32_t format = 0; // D3DFORMAT
    std::uint32_t usage = 0;  // D3DUSAGE_*
    Pool pool = Pool::default_pool;
    std::uint32_t multisample = 0; // D3DMULTISAMPLE_TYPE (surfaces only)
    std::uint32_t quality = 0;
    // Surfaces: Lockable of CreateRenderTarget, true for an offscreen plain
    // surface. Textures follow the D3D9 rules (pool, D3DUSAGE_DYNAMIC).
    bool lockable = false;
    // Implicit surfaces of the device (back buffer, automatic depth): not
    // counted against Reset.
    bool device_owned = false;
};

struct BufferDesc {
    std::uint32_t bytes = 0;
    std::uint32_t usage = 0; // D3DUSAGE_*
    Pool pool = Pool::default_pool;
    std::uint32_t format = 0; // INDEX16 or INDEX32 for an index buffer
    bool device_owned = false;
};

struct LockedBox {
    std::byte* bits = nullptr;
    std::uint32_t row_pitch = 0;
    std::uint64_t slice_pitch = 0;
};

struct ResourceStats {
    std::uint64_t textures_created = 0;
    std::uint64_t buffers_created = 0;
    std::uint64_t targets_deferred = 0;
    std::uint64_t targets_materialised = 0;
    std::uint64_t locks = 0;
    std::uint64_t uploads = 0;
    std::uint64_t upload_bytes = 0;
    std::uint64_t upload_copies = 0;
    std::uint64_t transit_submits = 0; // submissions forced by a full ring
    std::uint64_t readbacks = 0;
    std::uint64_t readback_bytes = 0;
    std::uint64_t readback_wait_us = 0;
    std::uint64_t buffers_kept = 0;      // copies of kept_buffer_bytes
    std::uint64_t buffer_bytes_kept = 0; // now
    std::uint64_t front_copies = 0;      // of front_copy_bytes, ever made
    std::uint64_t front_bytes = 0;       // now
    std::uint64_t front_writes = 0;      // locks served by them
    std::uint64_t renames = 0;
    std::uint64_t rename_copies = 0;
    std::uint64_t pool_waits = 0;
    std::uint64_t do_not_wait_waits = 0;
    std::uint64_t barriers = 0;
    std::uint64_t deferred_releases = 0;
    std::uint64_t resets = 0;
    std::uint64_t video_bytes = 0; // D3D12 DEFAULT resources alive
    std::uint64_t video_peak = 0;
};

// One kind of resource read back from the GPU, with the time the caller
// waited (it names what the game reads at each frame).
struct ReadbackSite {
    bool texture = false;
    std::uint32_t width = 0; // of the box; bytes of a buffer
    std::uint32_t height = 0;
    std::uint32_t format = 0;
    std::uint32_t usage = 0;
    std::uint32_t pool = 0;
    std::uint64_t count = 0; // since the last take_readback_sites
    std::uint64_t wait_us = 0;
};

class ResourceManager;

class Texture {
  public:
    ~Texture();
    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;

    [[nodiscard]] const TextureDesc& desc() const { return desc_; }
    [[nodiscard]] const FormatEntry& format() const { return *format_; }
    [[nodiscard]] std::uint32_t levels() const { return levels_; }
    [[nodiscard]] std::uint32_t faces() const { return faces_; }
    [[nodiscard]] std::uint32_t samples() const { return samples_; }
    [[nodiscard]] std::uint32_t level_width(std::uint32_t level) const;
    [[nodiscard]] std::uint32_t level_height(std::uint32_t level) const;
    [[nodiscard]] std::uint32_t level_depth(std::uint32_t level) const;
    [[nodiscard]] std::uint32_t subresource(std::uint32_t level,
                                            std::uint32_t face) const {
        return level + face * levels_;
    }
    [[nodiscard]] std::uint32_t subresource_count() const {
        return levels_ * faces_;
    }
    // Null until materialised (deferred render target) and for SYSTEMMEM or
    // SCRATCH textures, which live in CPU memory only.
    [[nodiscard]] ID3D12Resource* resource() const { return resource_.Get(); }
    [[nodiscard]] bool materialised() const { return resource_ != nullptr; }
    [[nodiscard]] bool cpu_only() const { return cpu_only_; }
    [[nodiscard]] bool has_shadow() const { return has_shadow_; }
    [[nodiscard]] bool lockable() const;
    [[nodiscard]] bool written(std::uint32_t subresource) const;
    [[nodiscard]] bool locked(std::uint32_t level, std::uint32_t face) const;
    [[nodiscard]] std::uint64_t video_bytes() const { return video_bytes_; }

    // LockRect (box with front 0 and back 1) and LockBox. `box` null locks
    // the whole level.
    [[nodiscard]] ResResult<LockedBox> lock(std::uint32_t level,
                                            std::uint32_t face, const Box* box,
                                            std::uint32_t flags);
    [[nodiscard]] ResResult<void> unlock(std::uint32_t level,
                                         std::uint32_t face);

    // View descriptions for the host's descriptor heaps.
    [[nodiscard]] bool has_srgb_view() const {
        return format_->view_srgb != DXGI_FORMAT_UNKNOWN;
    }
    [[nodiscard]] D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc(bool srgb) const;
    [[nodiscard]] D3D12_RENDER_TARGET_VIEW_DESC
    rtv_desc(std::uint32_t level, std::uint32_t face, bool srgb) const;
    [[nodiscard]] D3D12_DEPTH_STENCIL_VIEW_DESC
    dsv_desc(std::uint32_t level, std::uint32_t face) const;

  private:
    friend class ResourceManager;
    Texture(ResourceManager& owner, const TextureDesc& desc,
            const FormatEntry& format, std::uint32_t levels,
            std::uint32_t samples);

    struct LockState {
        bool active = false;
        bool read_only = false;
        Box box;
        std::uint32_t pitch = 0;
        std::uint64_t slice_pitch = 0;
        std::byte* bits = nullptr;
        std::unique_ptr<std::byte[]> scratch;
        std::uint64_t scratch_bytes = 0;
    };
    [[nodiscard]] std::uint64_t level_slice_pitch(std::uint32_t level) const;
    [[nodiscard]] D3D12_RESOURCE_DESC resource_desc() const;

    ResourceManager* owner_ = nullptr;
    TextureDesc desc_;
    const FormatEntry* format_ = nullptr;
    std::uint32_t levels_ = 1;
    std::uint32_t faces_ = 1;
    std::uint32_t samples_ = 1;
    ComPtr<ID3D12Resource> resource_;
    SubresourceStates states_;
    std::vector<std::uint8_t> written_;
    std::vector<LockState> locks_;
    std::unique_ptr<std::byte[]> cpu_; // shadow or CPU-only storage
    std::vector<std::uint64_t> cpu_offsets_;
    std::uint64_t cpu_bytes_ = 0;
    std::uint64_t video_bytes_ = 0;
    bool cpu_only_ = false;
    bool has_shadow_ = false;
    bool target_ = false;  // render target or depth stencil
    bool counted_ = false; // counted against Reset
};

class Buffer {
  public:
    ~Buffer();
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;

    [[nodiscard]] const BufferDesc& desc() const { return desc_; }
    [[nodiscard]] bool dynamic() const { return storage_ == Storage::dynamic; }
    [[nodiscard]] bool cpu_only() const { return storage_ == Storage::cpu; }
    [[nodiscard]] bool has_shadow() const { return has_shadow_; }
    // Lock(OffsetToLock, SizeToLock, ppbData, Flags); size 0 locks to the
    // end. Nested locks are allowed on dynamic buffers only.
    [[nodiscard]] ResResult<std::byte*>
    lock(std::uint32_t offset, std::uint32_t size, std::uint32_t flags);
    [[nodiscard]] ResResult<void> unlock();
    [[nodiscard]] bool locked() const { return lock_depth_ != 0; }
    // For the rendering thread: the bytes kept on the processor's side, null
    // without any (a DEFAULT buffer never read back). Nothing is locked.
    [[nodiscard]] const std::byte* contents() const;

    // Host with a rendering thread of its own: a DISCARD or
    // NOOVERWRITE lock of a dynamic buffer that needs nothing from the
    // rendering thread. The thread of the application writes into the version
    // it holds; the rendering thread takes a new version over (`adopt`) in
    // call order. A static buffer often written gives its front copy, and
    // the bytes written follow in the queue (`front_store`).
    // Null: lock the ordinary way, the rendering thread at rest.
    [[nodiscard]] std::byte*
    front_lock(std::uint32_t offset, std::uint32_t size, std::uint32_t flags);
    [[nodiscard]] bool front_locked() const { return front_depth_ != 0; }
    // The version to adopt, when the lock made one.
    [[nodiscard]] std::optional<PoolBlock> front_unlock();
    void adopt(const PoolBlock& block);
    // Range of the front copy locked now; empty when the lock is of another
    // kind. `write`: false for a read-only lock.
    struct FrontRange {
        const std::byte* data = nullptr;
        std::uint32_t offset = 0, size = 0;
        bool write = false;
    };
    [[nodiscard]] FrontRange front_range() const { return front_range_; }
    // Rendering thread: the bytes of a front copy, in call order.
    [[nodiscard]] ResResult<void> front_store(std::uint32_t offset,
                                              std::uint32_t size,
                                              const std::byte* data);
    // Kind of buffer, for the journal of the waits.
    [[nodiscard]] const char* lock_name() const;
    // After an ordinary lock, the rendering thread still at rest.
    void front_follow();

    // Address of the data for a vertex or index buffer view: the current
    // version of a dynamic buffer; 0 for a CPU-only buffer.
    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS gpu_address() const;
    // Resource holding the data and offset of the data inside it.
    [[nodiscard]] ID3D12Resource* resource() const;
    [[nodiscard]] std::uint64_t resource_offset() const;
    // The current version is read by GPU work signalled at `fence` (the
    // host passes CoreDevice::pending() when it records a draw).
    void mark_used(std::uint64_t fence);
    [[nodiscard]] std::uint64_t last_use() const { return last_use_; }
    [[nodiscard]] std::uint64_t renames() const { return renames_; }
    [[nodiscard]] std::uint64_t rename_copies() const { return copies_; }
    [[nodiscard]] std::uint64_t video_bytes() const { return video_bytes_; }

  private:
    friend class ResourceManager;
    enum class Storage { cpu, dynamic, gpu };
    // Takes the CPU copy of `ResourcePolicy::kept_buffer_bytes` when it is due
    // and fits; without it, a lock reads its own range back.
    void keep_copy();
    Buffer(ResourceManager& owner, const BufferDesc& desc, Storage storage);

    ResourceManager* owner_ = nullptr;
    BufferDesc desc_;
    Storage storage_ = Storage::gpu;
    ComPtr<ID3D12Resource> resource_;
    D3D12_GPU_VIRTUAL_ADDRESS gpu_ = 0; // of resource_, asked for once
    SubresourceStates states_{1, true};
    std::unique_ptr<std::byte[]> cpu_; // shadow or CPU-only storage
    PoolBlock block_;
    bool has_block_ = false;
    bool has_shadow_ = false;
    bool written_ = false;
    bool kept_ = false;        // copy counted in kept_buffer_bytes
    bool relocked_ = false;    // already read back for a writing lock
    bool keep_failed_ = false; // no memory for the copy: not tried again
    std::uint64_t last_use_ = 0;
    PoolBlock front_block_; // of the application's thread, as the next three
    bool front_valid_ = false;
    unsigned front_depth_ = 0; // locks not yet given back
    bool front_renamed_ = false;
    // Copy of the application's thread. Made and freed with the rendering
    // thread at rest, or by the last release.
    std::unique_ptr<std::byte[]> front_copy_;
    FrontRange front_range_;
    std::uint32_t front_rewrites_ = 0;
    enum class FrontRefusal { none, first, plain, room };
    FrontRefusal front_refusal_ = FrontRefusal::none; // last ordinary lock
    std::uint32_t lock_depth_ = 0;
    std::uint32_t lock_offset_ = 0;
    std::uint32_t lock_size_ = 0;
    bool lock_read_only_ = false;
    std::unique_ptr<std::byte[]> scratch_;
    std::uint64_t renames_ = 0;
    std::uint64_t copies_ = 0;
    std::uint64_t video_bytes_ = 0;
    bool counted_ = false; // counted against Reset
};

class ResourceManager {
  public:
    [[nodiscard]] static CoreResult<std::unique_ptr<ResourceManager>>
    create(CoreDevice& core, CommandPort& port, const ResourcePolicy& policy);
    // Textures and buffers must be destroyed before their manager. Waits for
    // the GPU (`ResourcePolicy::shutdown_wait_ms`) before freeing anything.
    ~ResourceManager();
    // D3D12 objects leaked by managers of this process destroyed while the
    // GPU was still busy past their wait (the host writes it to its journal
    // at closing; 0 expected).
    [[nodiscard]] static std::uint64_t shutdown_leaks();
    ResourceManager(const ResourceManager&) = delete;
    ResourceManager& operator=(const ResourceManager&) = delete;

    [[nodiscard]] ResResult<std::unique_ptr<Texture>>
    create_texture(const TextureDesc& desc);
    [[nodiscard]] ResResult<std::unique_ptr<Buffer>>
    create_buffer(const BufferDesc& desc);

    // Creates the D3D12 resource of a deferred render target now.
    [[nodiscard]] ResResult<void> materialise(Texture& texture);
    // Queues the barriers that bring a subresource (or every subresource,
    // D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) to `state`; materialises a
    // deferred target first. Buffers in upload memory need none.
    [[nodiscard]] ResResult<void> require(Texture& texture,
                                          std::uint32_t subresource,
                                          D3D12_RESOURCE_STATES state);
    void require(Buffer& buffer, D3D12_RESOURCE_STATES state);
    // Records the queued barriers into the port's list; without a list they
    // stay queued.
    void flush_barriers();

    // Synchronous read back of a box of a subresource into `out`, rows of
    // the box at `pitch`, slices at `slice_pitch` (counted).
    [[nodiscard]] ResResult<void>
    read_back(Texture& texture, std::uint32_t subresource, const Box& box,
              std::byte* out, std::uint32_t pitch, std::uint64_t slice_pitch);
    [[nodiscard]] ResResult<void> read_back(Buffer& buffer,
                                            std::uint32_t offset,
                                            std::uint32_t size, std::byte* out);

    // Upload of a box of a subresource from CPU memory, recorded in call
    // order (UpdateSurface and UpdateTexture of the device). Only a
    // D3DPOOL_DEFAULT texture without CPU copy is a valid destination, as in
    // D3D9; `src` rows at `pitch`, slices at `slice_pitch`.
    [[nodiscard]] ResResult<void>
    write(Texture& texture, std::uint32_t subresource, const Box& box,
          const std::byte* src, std::uint32_t pitch, std::uint64_t slice_pitch);

    // Submits the port's list, then on_submitted.
    [[nodiscard]] CoreResult<std::uint64_t> submit();
    // The work recorded so far was submitted at `fence`: copies of the
    // upload ring retire with it, buffer states decay to COMMON.
    void on_submitted(std::uint64_t fence);
    // Frees what completed GPU work no longer needs.
    void retire();

    // Reset of the D3D9 device: refused while a D3DPOOL_DEFAULT resource
    // created by the application is alive (as D3D9 does); otherwise submits
    // and waits for the GPU, releases what was deferred and the empty pool
    // pages. MANAGED and SYSTEMMEM resources keep their contents.
    [[nodiscard]] ResResult<void> reset();

    [[nodiscard]] const ResourceStats& stats() const { return stats_; }
    // Kinds read since the last call, at most 64; the readbacks of any
    // other are only in stats().
    [[nodiscard]] std::vector<ReadbackSite> take_readback_sites() {
        return std::exchange(readback_sites_, {});
    }
    [[nodiscard]] const RefusalCounts& refusals() const { return refusals_; }
    [[nodiscard]] const AddressLedger& ledger() const { return ledger_; }
    [[nodiscard]] const ResourcePolicy& policy() const { return policy_; }
    [[nodiscard]] const BlockPool& pool() const { return pool_; }
    [[nodiscard]] const d3d12core::UploadRing& transit() const {
        return *transit_;
    }
    [[nodiscard]] bool unaligned_blocks() const { return unaligned_blocks_; }
    [[nodiscard]] std::uint64_t live_default_resources() const {
        return live_default_;
    }
    [[nodiscard]] std::uint64_t epoch() const { return epoch_; }
    [[nodiscard]] CoreDevice& core() const { return *core_; }

    // Adapter support of a DXGI format (D3D12_FORMAT_SUPPORT1 bits).
    [[nodiscard]] bool format_supports(DXGI_FORMAT format,
                                       D3D12_FORMAT_SUPPORT1 bits);
    [[nodiscard]] std::uint32_t quality_levels(DXGI_FORMAT format,
                                               std::uint32_t samples);

  private:
    friend class Texture;
    friend class Buffer;
    ResourceManager(CoreDevice& core, CommandPort& port,
                    const ResourcePolicy& policy);

    struct PoolPage {
        ComPtr<ID3D12Resource> resource;
        std::byte* mapped = nullptr;
        D3D12_GPU_VIRTUAL_ADDRESS gpu = 0;
        std::uint64_t bytes = 0;
    };
    struct Deferred {
        ComPtr<ID3D12Resource> resource;
        std::uint64_t fence = 0;
    };

    ResError refuse(const char* name, HRESULT result, HRESULT cause = S_OK);
    ResError device_error(const d3d12core::CoreError& error);
    // The port's list with the queued barriers recorded, or a refusal by
    // name when the host has none open.
    [[nodiscard]] ResResult<ID3D12GraphicsCommandList*> open_list();
    [[nodiscard]] ResResult<void> create_texture_resource(Texture& texture);
    [[nodiscard]] ResResult<d3d12core::UploadSpan>
    transit_alloc(std::uint64_t size, std::uint64_t alignment);
    [[nodiscard]] ResResult<void> upload(Texture& texture,
                                         std::uint32_t subresource,
                                         const Box& box, const std::byte* src,
                                         std::uint32_t pitch,
                                         std::uint64_t slice_pitch);
    [[nodiscard]] ResResult<void> upload(Buffer& buffer, std::uint32_t offset,
                                         std::uint32_t size,
                                         const std::byte* src);
    [[nodiscard]] ResResult<PoolBlock> pool_allocate(std::uint64_t bytes);
    void pool_release(const PoolBlock& block, std::uint64_t fence);
    [[nodiscard]] std::byte* pool_cpu(const PoolBlock& block) const;
    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS
    pool_gpu(const PoolBlock& block) const;
    [[nodiscard]] ID3D12Resource* pool_resource(const PoolBlock& block) const;
    void destroy_empty_pages();
    [[nodiscard]] HRESULT create_page(const BlockPool::Answer& answer);
    void list_pages();
    void defer_release(ComPtr<ID3D12Resource> resource);
    void add_video(std::uint64_t bytes);
    void remove_video(std::uint64_t bytes);
    [[nodiscard]] ResResult<void> wait_fence(std::uint64_t fence);
    void queue_transitions(ID3D12Resource* resource,
                           const std::vector<Transition>& transitions);

    CoreDevice* core_ = nullptr;
    CommandPort* port_ = nullptr;
    ResourcePolicy policy_;
    std::unique_ptr<d3d12core::UploadRing> transit_;
    // Front locks come from the application's thread. Recursive: a wait
    // inside an allocation may submit, and retire blocks.
    std::recursive_mutex pool_mutex_;
    BlockPool pool_;
    // Sized once for the budget: the application's thread adds pages too, and
    // the rendering thread reads the others meanwhile.
    std::vector<PoolPage> pages_;
    std::int64_t pages_unlisted_ = 0; // bytes added or freed, for the ledger
    std::vector<Deferred> deferred_;
    std::vector<D3D12_RESOURCE_BARRIER> barriers_;
    std::vector<Transition> scratch_transitions_;
    std::unordered_map<int, D3D12_FEATURE_DATA_FORMAT_SUPPORT> caps_;
    void note_readback(const ReadbackSite& site, std::uint64_t wait_us);
    ResourceStats stats_;
    std::vector<ReadbackSite> readback_sites_;
    RefusalCounts refusals_;
    AddressLedger ledger_;
    std::uint64_t live_default_ = 0;
    std::uint64_t epoch_ = 1;
    bool unaligned_blocks_ = false;
};

} // namespace tdur::render::d3d9res
