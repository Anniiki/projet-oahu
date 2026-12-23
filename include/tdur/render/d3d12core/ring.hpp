#pragma once

// Allocation logic of the shared D3D12 core for the D3D9 device on
// D3D12. New platform code written for the project. Pure
// C++ without Windows headers: it builds and is tested in Win32 and x64.
//
// Every policy here is a new policy of this project, not a behaviour found in
// the game or in Direct3D 9:
//   FencedRing      linear ring of upload memory retired by fence value;
//   DynamicVersions renames of a D3D9 dynamic buffer (DISCARD, NOOVERWRITE);
//   ConstantShadow  D3D9 float constants of one stage, uploaded only when
//                   changed since the last upload.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <vector>

namespace tdur::render::d3d12core {

// Linear ring of `capacity` bytes. Allocations are contiguous; one that does
// not fit before the end wraps to offset 0 and the skipped tail counts as
// used until it retires. `close(fence)` gives every allocation made since the
// previous close to the GPU work signalled at `fence`; `retire(completed)`
// frees the spans whose fence is at most `completed`. Allocations not yet
// closed are never freed. Refusals: size 0, size above capacity, alignment
// not a power of two, no room until older spans retire.
class FencedRing {
  public:
    explicit FencedRing(std::uint64_t capacity);

    [[nodiscard]] std::optional<std::uint64_t>
    allocate(std::uint64_t size, std::uint64_t alignment);
    void close(std::uint64_t fence);
    void retire(std::uint64_t completed);
    // Smallest closed fence after whose completion `allocate(size, alignment)`
    // succeeds; nullopt when it already succeeds or never would.
    [[nodiscard]] std::optional<std::uint64_t>
    fence_to_wait(std::uint64_t size, std::uint64_t alignment) const;

    [[nodiscard]] std::uint64_t capacity() const { return capacity_; }
    // Bytes held, padding and skipped tail included.
    [[nodiscard]] std::uint64_t used() const {
        return allocated_total_ - retired_total_;
    }
    [[nodiscard]] std::size_t closed_spans() const { return closed_.size(); }
    [[nodiscard]] std::uint64_t wraps() const { return wraps_; }
    // Number of spans closed so far: an allocation made while this value
    // holds is retired with the next span, and must not be bound after it.
    [[nodiscard]] std::uint64_t batch() const { return batches_; }

  private:
    struct Span {
        std::uint64_t end = 0;   // head after the last allocation of the span
        std::uint64_t total = 0; // allocated_total_ at close
        std::uint64_t fence = 0;
    };
    [[nodiscard]] std::optional<std::uint64_t> place(std::uint64_t size,
                                                     std::uint64_t alignment,
                                                     std::uint64_t& consumed,
                                                     bool& wrapped) const;

    std::uint64_t capacity_ = 0;
    std::uint64_t head_ = 0; // next free byte
    std::uint64_t tail_ = 0; // oldest byte still held
    std::uint64_t allocated_total_ = 0;
    std::uint64_t retired_total_ = 0;
    std::uint64_t open_total_ = 0; // allocated_total_ at the last close
    std::uint64_t wraps_ = 0;
    std::uint64_t batches_ = 0;
    std::deque<Span> closed_;
};

// Lock kinds of a D3D9 buffer, from the D3DLOCK_* flags of the public API.
enum class LockKind {
    none,         // no flag: contents kept, GPU work may still read them
    discard,      // D3DLOCK_DISCARD on a dynamic buffer: contents abandoned
    no_overwrite, // D3DLOCK_NOOVERWRITE: caller promises not to touch bytes
                  // in use
    read_only,    // D3DLOCK_READONLY: no write
};

inline constexpr std::uint32_t kD3dLockReadOnly = 0x00000010U;
inline constexpr std::uint32_t kD3dLockNoOverwrite = 0x00001000U;
inline constexpr std::uint32_t kD3dLockDiscard = 0x00002000U;

// D3D9 honours DISCARD and NOOVERWRITE only on D3DUSAGE_DYNAMIC buffers; on
// another buffer they are treated as no flag here. DISCARD wins over
// NOOVERWRITE; READONLY applies only alone.
[[nodiscard]] LockKind lock_kind_from_d3d9_flags(std::uint32_t flags,
                                                 bool dynamic_usage);

enum class LockAction {
    in_place,        // write into the current version, no wait
    rename,          // switch to another version, contents undefined
    rename_and_copy, // switch to another version, copy the current contents
    wait,            // every version is in use: wait for `wait_fence`, retry
};

struct LockDecision {
    LockAction action = LockAction::in_place;
    std::uint32_t version = 0;    // version to write after the decision
    std::uint32_t previous = 0;   // version to copy from (rename_and_copy)
    bool created = false;         // version allocated by this decision
    std::uint64_t wait_fence = 0; // for LockAction::wait
};

// Versions of one D3D9 buffer. A version is in use while its last use fence
// is above the completed fence. DISCARD takes an idle version (the current
// one first), else creates one up to `max_versions`, else waits for the
// oldest; NOOVERWRITE writes in place; no flag writes in place when idle,
// else copies the contents into an idle or new version (copy on write, never
// a GPU stall unless every version is in use); READONLY reads in place, as
// neither the GPU nor the CPU writes.
class DynamicVersions {
  public:
    explicit DynamicVersions(std::uint32_t max_versions);

    [[nodiscard]] LockDecision lock(LockKind kind, std::uint64_t completed);
    // The current version is read by GPU work signalled at `fence`.
    void mark_used(std::uint64_t fence);

    [[nodiscard]] std::uint32_t current() const { return current_; }
    [[nodiscard]] std::uint32_t version_count() const {
        return static_cast<std::uint32_t>(last_use_.size());
    }
    [[nodiscard]] std::uint32_t max_versions() const { return max_versions_; }

  private:
    [[nodiscard]] std::optional<std::uint32_t>
    idle_version(std::uint64_t completed, bool include_current) const;
    [[nodiscard]] std::uint64_t oldest_use() const;

    std::vector<std::uint64_t> last_use_;
    std::uint32_t current_ = 0;
    std::uint32_t max_versions_ = 1;
};

// D3D9 float constants of one stage (256 registers for vertex programs, 224
// for pixel programs of shader model 3, 32 for SM2). `set` copies values in
// and bumps the version only when a value changes. `needs_upload(used,
// batch)` is false while the last upload covered `used` registers of the
// same version in the same ring batch: once the batch is closed, its memory
// is recycled when the GPU finishes it, so a later batch uploads again.
class ConstantShadow {
  public:
    explicit ConstantShadow(std::uint32_t registers);

    // Refuses (false) a range beyond the registers or a null source with a
    // non-zero count, as the D3D9 runtime does with D3DERR_INVALIDCALL.
    [[nodiscard]] bool set(std::uint32_t start, const float* values,
                           std::uint32_t count);
    [[nodiscard]] bool needs_upload(std::uint32_t used,
                                    std::uint64_t batch) const;
    // First `used` registers, 16 bytes each (used clamped to registers).
    [[nodiscard]] std::span<const std::byte> bytes(std::uint32_t used) const;
    void mark_uploaded(std::uint32_t used, std::uint64_t address,
                       std::uint64_t batch);
    [[nodiscard]] std::uint64_t last_address() const { return last_address_; }

    [[nodiscard]] std::uint32_t registers() const { return registers_; }
    [[nodiscard]] std::uint64_t version() const { return version_; }
    [[nodiscard]] std::uint64_t unchanged_sets() const {
        return unchanged_sets_;
    }

  private:
    std::vector<float> values_;
    std::uint32_t registers_ = 0;
    std::uint64_t version_ = 1;
    std::uint64_t uploaded_version_ = 0;
    std::uint32_t uploaded_used_ = 0;
    std::uint64_t uploaded_batch_ = 0;
    std::uint64_t last_address_ = 0;
    std::uint64_t unchanged_sets_ = 0;
};

// Round `value` up to `alignment`, a power of two.
[[nodiscard]] constexpr std::uint64_t align_up(std::uint64_t value,
                                               std::uint64_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

} // namespace tdur::render::d3d12core
