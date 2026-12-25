#pragma once

// Decision logic for resources of our D3D9 device on D3D12,
// including lock flags, contents a lock must show, D3D12 states
// of subresources, sub-allocator of dynamic buffer versions, bytes mapped in
// the process. New platform code written for the project from the public
// Direct3D 9 and Direct3D 12 APIs; no game routine. No GPU call here: built
// and tested in Win32 and x64 without a device.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d12.h>

#include "tdur/render/d3d12core/ring.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace tdur::render::d3d9res {

// Largest block of CPU memory this layer allocates for one resource (copy of
// a MANAGED texture, SYSTEMMEM or SCRATCH storage) or one lock: PTRDIFF_MAX,
// that is 2 GiB - 1 in the 32-bit game process (whose address space is
// 2 GiB) and no practical bound in x64. A size beyond it would be truncated
// by the std::size_t of the Win32 build: the call is refused by name (size)
// before any allocation.
inline constexpr std::uint64_t kMaxCpuBytes =
    static_cast<std::uint64_t>((std::numeric_limits<std::ptrdiff_t>::max)());
[[nodiscard]] constexpr bool cpu_bytes_fit(std::uint64_t bytes) {
    return bytes <= kMaxCpuBytes;
}

// D3DLOCK_*, D3DUSAGE_* and D3DPOOL values of the public D3D9 headers.
namespace d3dlock {
inline constexpr std::uint32_t kReadOnly = 0x00000010U;
inline constexpr std::uint32_t kNoSysLock = 0x00000800U;
inline constexpr std::uint32_t kNoOverwrite = 0x00001000U;
inline constexpr std::uint32_t kDiscard = 0x00002000U;
inline constexpr std::uint32_t kDoNotWait = 0x00004000U;
inline constexpr std::uint32_t kNoDirtyUpdate = 0x00008000U;
} // namespace d3dlock
namespace d3dusage {
inline constexpr std::uint32_t kRenderTarget = 0x00000001U;
inline constexpr std::uint32_t kDepthStencil = 0x00000002U;
inline constexpr std::uint32_t kWriteOnly = 0x00000008U;
inline constexpr std::uint32_t kDynamic = 0x00000200U;
inline constexpr std::uint32_t kAutoGenMipmap = 0x00000400U;
} // namespace d3dusage
enum class Pool : std::uint32_t {
    default_pool = 0,
    managed = 1,
    system_memory = 2,
    scratch = 3,
};

// Names of the refusals: every call this layer refuses is counted under one
// of these names (pointer identity), never turned into an invented effect.
namespace refusal {
inline constexpr const char* kFormatUnknown = "format-unknown";
inline constexpr const char* kFormatAdapter = "format-unsupported-by-adapter";
inline constexpr const char* kFormatUsage = "format-usage";
inline constexpr const char* kBlockUnaligned = "dxt-unaligned-top-level";
inline constexpr const char* kMultisample = "multisample-type";
inline constexpr const char* kMultisampleAdapter =
    "multisample-unsupported-by-adapter";
inline constexpr const char* kPoolUsage = "pool-usage";
inline constexpr const char* kSize = "size";
inline constexpr const char* kAutoGenMipmap = "autogen-mipmap";
inline constexpr const char* kLockNotLockable = "lock-not-lockable";
inline constexpr const char* kLockBounds = "lock-out-of-bounds";
inline constexpr const char* kLockMisaligned = "lock-box-misaligned";
inline constexpr const char* kLockTwice = "lock-already-locked";
inline constexpr const char* kLockNoDirtyUpdate = "lock-no-dirty-update";
inline constexpr const char* kLockDepth = "lock-depth";
inline constexpr const char* kLockMultisample = "lock-multisample";
inline constexpr const char* kLockNested = "buffer-nested-lock";
inline constexpr const char* kNotLocked = "unlock-not-locked";
inline constexpr const char* kPoolExhausted = "dynamic-pool-exhausted";
inline constexpr const char* kTransitRow = "transit-row-too-large";
inline constexpr const char* kResetDefault = "reset-with-default-resources";
inline constexpr const char* kDevice = "device-error";
} // namespace refusal

// Counts of refusals by name; `add` is true the first time a name is seen
// (the host writes one journal line per name).
class RefusalCounts {
  public:
    bool add(const char* name);
    [[nodiscard]] std::uint64_t count(const char* name) const;
    [[nodiscard]] std::uint64_t total() const { return total_; }
    struct Entry {
        const char* name = "";
        std::uint64_t count = 0;
    };
    [[nodiscard]] const std::vector<Entry>& entries() const { return entries_; }

  private:
    std::vector<Entry> entries_;
    std::uint64_t total_ = 0;
};

// Lock flags as this layer honours them. As in D3D9, DISCARD and NOOVERWRITE
// apply only to D3DUSAGE_DYNAMIC resources (treated as no flag elsewhere),
// DISCARD wins over NOOVERWRITE and READONLY applies only without them.
struct LockRequest {
    bool read_only = false;
    bool discard = false;
    bool no_overwrite = false;
    bool do_not_wait = false;
    bool no_dirty_update = false;
};
[[nodiscard]] LockRequest decode_lock_flags(std::uint32_t flags,
                                            bool dynamic_usage);

// Contents a lock of a texture level or of a static buffer must show.
enum class LockFill {
    shadow,    // a CPU copy is kept: the lock points into it
    zero,      // never written: zeros (D3D9 leaves them undefined)
    undefined, // DISCARD on a dynamic texture: contents abandoned
    read_back, // written on the GPU: synchronous read back (counted)
};
[[nodiscard]] LockFill lock_fill(bool has_shadow, bool written, bool discard);

// Lock of a dynamic buffer stored in upload memory, from the D3D9 lock kind
// (`lock_kind_from_d3d9_flags`) and whether the GPU may still read the
// current version. Same table as the shared core: DISCARD renames when busy,
// NOOVERWRITE and READONLY stay in place, no flag copies when busy.
enum class BufferLockAction { in_place, rename, rename_copy };
[[nodiscard]] BufferLockAction dynamic_lock_action(d3d12core::LockKind kind,
                                                   bool current_busy);

// One barrier to record, for the subresource or every subresource
// (D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES).
struct Transition {
    std::uint32_t subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    D3D12_RESOURCE_STATES before = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES after = D3D12_RESOURCE_STATE_COMMON;
};

// D3D12 state of each subresource of one resource, from the creation state
// COMMON. A texture is moved only by explicit barriers. A buffer (`decays`)
// returns to COMMON at the end of every ExecuteCommandLists: the state is
// kept for one list epoch only, and the first use in an epoch is an implicit
// promotion from COMMON, without barrier (the D3D12 rules for buffers).
class SubresourceStates {
  public:
    SubresourceStates(std::uint32_t count, bool decays);

    // Appends to `out` the barriers that bring `subresource` (or every
    // subresource) to `state` for work recorded in `epoch`.
    void require(std::uint32_t subresource, D3D12_RESOURCE_STATES state,
                 std::uint64_t epoch, std::vector<Transition>& out);
    [[nodiscard]] D3D12_RESOURCE_STATES state(std::uint32_t subresource,
                                              std::uint64_t epoch) const;
    [[nodiscard]] std::uint32_t count() const {
        return static_cast<std::uint32_t>(states_.size());
    }
    [[nodiscard]] bool decays() const { return decays_; }
    [[nodiscard]] std::uint64_t promotions() const { return promotions_; }

  private:
    std::vector<D3D12_RESOURCE_STATES> states_;
    std::uint64_t epoch_ = 0;
    std::uint64_t promotions_ = 0;
    bool decays_ = false;
};

// True for the states in which the GPU writes the subresource.
[[nodiscard]] bool writes(D3D12_RESOURCE_STATES state);

// Sub-allocator of the versions of D3D9 dynamic buffers, in upload memory
// mapped for its whole life (new policy of this project, replacing the one
// committed buffer per version of the shared core). Size classes are powers of
// two from `min_block`; classes up to `max_paged_block` share pages of
// `page_bytes`, larger classes take a page of their own size. A released
// block returns to its class once the fence of its last GPU use completes.
// The pages never exceed `budget` bytes, the bound on the address space.
struct PoolBlock {
    std::uint32_t page = 0;
    std::uint32_t offset = 0;
    std::uint32_t size_class = 0;
};

class BlockPool {
  public:
    struct Config {
        std::uint64_t budget = 192ULL << 20;
        std::uint32_t page_bytes = 1U << 20;
        std::uint32_t min_block = 256;
        std::uint32_t max_paged_block = 64U << 10;
        std::uint32_t max_block = 1U << 30;
    };
    explicit BlockPool(const Config& config);

    enum class Outcome {
        block,    // a free block of the class
        new_page, // create page `block.page` of `page_bytes`, then use block
        wait,     // wait for `wait_fence`, retire, ask again
        refuse,   // larger than the largest class, or no room ever
    };
    struct Answer {
        Outcome outcome = Outcome::refuse;
        PoolBlock block;
        std::uint64_t page_bytes = 0;
        std::uint64_t wait_fence = 0;
    };
    [[nodiscard]] Answer allocate(std::uint64_t bytes, std::uint64_t completed);
    // The page of a new_page answer exists (true) or could not be created
    // (false: the page is forgotten and its bytes leave the budget).
    void page_created(std::uint32_t page, bool created);
    void release(const PoolBlock& block, std::uint64_t fence);
    void retire(std::uint64_t completed);
    // Forgets every page whose blocks are all free (Reset).
    void trim();
    // Pages forgotten by `allocate` (under budget pressure) or by `trim`,
    // handed over for destruction: no GPU work can still read them. Their
    // numbers are given again to new pages by later calls to `allocate`:
    // the caller destroys the pages handed over before its next `allocate`.
    // The number of a page that could not be created is reused the same way.
    [[nodiscard]] std::vector<std::uint32_t> take_empty_pages();
    // Page numbers in use or reusable: bounded by the largest number of
    // pages alive at once, whatever the length of the session.
    [[nodiscard]] std::size_t page_slots() const { return pages_.size(); }
    // The most `page_slots` can reach within the budget, empty pages being
    // taken after every `allocate`.
    [[nodiscard]] std::size_t max_page_slots() const;

    [[nodiscard]] std::uint64_t class_bytes(std::uint32_t size_class) const;
    [[nodiscard]] std::uint64_t page_bytes_of(std::uint32_t page) const;
    [[nodiscard]] std::uint64_t bytes_in_pages() const { return page_total_; }
    [[nodiscard]] std::uint32_t live_pages() const { return live_pages_; }
    [[nodiscard]] std::size_t pending() const { return pending_.size(); }
    [[nodiscard]] std::uint64_t blocks_in_use() const { return in_use_; }
    [[nodiscard]] std::uint64_t budget() const { return config_.budget; }

  private:
    struct Page {
        std::uint32_t size_class = 0;
        std::uint32_t blocks = 0;
        std::uint32_t free = 0;
        bool alive = false;
    };
    struct Pending {
        PoolBlock block;
        std::uint64_t fence = 0;
    };
    [[nodiscard]] std::uint32_t size_class(std::uint64_t bytes) const;
    [[nodiscard]] std::uint64_t page_size(std::uint32_t size_class) const;
    void drop_page(std::uint32_t page);

    Config config_;
    std::vector<Page> pages_;
    std::vector<std::vector<PoolBlock>> free_;
    std::vector<Pending> pending_;
    std::vector<std::uint32_t> empty_;
    std::vector<std::uint32_t> spare_; // numbers of destroyed pages
    std::uint64_t page_total_ = 0;
    std::uint64_t in_use_ = 0;
    std::uint32_t live_pages_ = 0;
};

// Bytes this layer keeps mapped in the address space of the process, by
// kind (the game process has 2 GiB, without the large
// address flag).
enum class Mapping : std::uint8_t {
    transit,  // upload ring of the copies, mapped for its whole life
    pool,     // pages of dynamic buffer versions
    readback, // read-back buffers, mapped during a read only
    scratch,  // CPU memory of a lock in progress
    shadow,   // CPU copies kept for MANAGED resources
    system,   // SYSTEMMEM and SCRATCH pool resources
};
inline constexpr std::size_t kMappingKinds = 6;
[[nodiscard]] const char* mapping_name(Mapping kind);

class AddressLedger {
  public:
    void add(Mapping kind, std::uint64_t bytes);
    void remove(Mapping kind, std::uint64_t bytes);
    [[nodiscard]] std::uint64_t current(Mapping kind) const {
        return current_[static_cast<std::size_t>(kind)];
    }
    [[nodiscard]] std::uint64_t peak(Mapping kind) const {
        return peak_[static_cast<std::size_t>(kind)];
    }
    [[nodiscard]] std::uint64_t total() const { return total_; }
    [[nodiscard]] std::uint64_t peak_total() const { return peak_total_; }

  private:
    std::array<std::uint64_t, kMappingKinds> current_{};
    std::array<std::uint64_t, kMappingKinds> peak_{};
    std::uint64_t total_ = 0;
    std::uint64_t peak_total_ = 0;
};

} // namespace tdur::render::d3d9res
