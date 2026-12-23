// Allocation logic of the shared D3D12 core. New platform code; see
// docs/evidence/d3d12_core.md.

#include "tdur/render/d3d12core/ring.hpp"

#include <algorithm>
#include <cstring>

namespace tdur::render::d3d12core {

namespace {

bool power_of_two(std::uint64_t value) {
    return value != 0 && (value & (value - 1)) == 0;
}

} // namespace

FencedRing::FencedRing(std::uint64_t capacity) : capacity_(capacity) {}

std::optional<std::uint64_t> FencedRing::place(std::uint64_t size,
                                               std::uint64_t alignment,
                                               std::uint64_t& consumed,
                                               bool& wrapped) const {
    consumed = 0;
    wrapped = false;
    if (size == 0 || size > capacity_ || !power_of_two(alignment) ||
        alignment > capacity_) {
        return std::nullopt;
    }
    const auto held = allocated_total_ - retired_total_;
    if (held == 0) {
        // Empty ring: start again at 0, which every alignment accepts.
        consumed = size;
        return 0;
    }
    if (held >= capacity_) {
        return std::nullopt;
    }
    const auto aligned = align_up(head_, alignment);
    if (head_ >= tail_) {
        // Free bytes: [head, capacity) then [0, tail).
        if (aligned <= capacity_ && size <= capacity_ - aligned) {
            consumed = aligned - head_ + size;
            return aligned;
        }
        if (size <= tail_) {
            consumed = capacity_ - head_ + size;
            wrapped = true;
            return 0;
        }
        return std::nullopt;
    }
    // Wrapped: free bytes are [head, tail).
    if (aligned <= tail_ && size <= tail_ - aligned) {
        consumed = aligned - head_ + size;
        return aligned;
    }
    return std::nullopt;
}

std::optional<std::uint64_t> FencedRing::allocate(std::uint64_t size,
                                                  std::uint64_t alignment) {
    std::uint64_t consumed = 0;
    bool wrapped = false;
    const auto offset = place(size, alignment, consumed, wrapped);
    if (!offset) {
        return std::nullopt;
    }
    if (allocated_total_ == retired_total_) {
        head_ = 0;
        tail_ = 0;
    }
    if (wrapped) {
        ++wraps_;
    }
    allocated_total_ += consumed;
    head_ = *offset + size;
    if (head_ == capacity_) {
        head_ = 0; // with tail 0 the ring is full, which `place` detects
    }
    return offset;
}

void FencedRing::close(std::uint64_t fence) {
    if (allocated_total_ == open_total_) {
        return; // nothing allocated since the last close
    }
    closed_.push_back({head_, allocated_total_, fence});
    open_total_ = allocated_total_;
    ++batches_;
}

void FencedRing::retire(std::uint64_t completed) {
    while (!closed_.empty() && closed_.front().fence <= completed) {
        tail_ = closed_.front().end;
        retired_total_ = closed_.front().total;
        closed_.pop_front();
    }
    if (allocated_total_ == retired_total_) {
        head_ = 0;
        tail_ = 0;
    }
}

std::optional<std::uint64_t>
FencedRing::fence_to_wait(std::uint64_t size, std::uint64_t alignment) const {
    std::uint64_t consumed = 0;
    bool wrapped = false;
    if (place(size, alignment, consumed, wrapped)) {
        return std::nullopt;
    }
    if (size == 0 || size > capacity_ || !power_of_two(alignment) ||
        alignment > capacity_) {
        return std::nullopt;
    }
    FencedRing copy = *this;
    for (const auto& span : closed_) {
        copy.retire(span.fence);
        if (copy.place(size, alignment, consumed, wrapped)) {
            return span.fence;
        }
    }
    return std::nullopt;
}

LockKind lock_kind_from_d3d9_flags(std::uint32_t flags, bool dynamic_usage) {
    if (dynamic_usage && (flags & kD3dLockDiscard) != 0) {
        return LockKind::discard;
    }
    if (dynamic_usage && (flags & kD3dLockNoOverwrite) != 0) {
        return LockKind::no_overwrite;
    }
    if ((flags & kD3dLockReadOnly) != 0 &&
        (flags & (kD3dLockDiscard | kD3dLockNoOverwrite)) == 0) {
        return LockKind::read_only;
    }
    return LockKind::none;
}

DynamicVersions::DynamicVersions(std::uint32_t max_versions)
    : last_use_(1, 0), max_versions_(std::max<std::uint32_t>(max_versions, 1)) {
}

std::optional<std::uint32_t>
DynamicVersions::idle_version(std::uint64_t completed,
                              bool include_current) const {
    if (include_current && last_use_[current_] <= completed) {
        return current_;
    }
    for (std::uint32_t v = 0; v < last_use_.size(); ++v) {
        if (v != current_ && last_use_[v] <= completed) {
            return v;
        }
    }
    return std::nullopt;
}

std::uint64_t DynamicVersions::oldest_use() const {
    return *std::min_element(last_use_.begin(), last_use_.end());
}

LockDecision DynamicVersions::lock(LockKind kind, std::uint64_t completed) {
    LockDecision decision;
    decision.previous = current_;
    decision.version = current_;
    const bool current_idle = last_use_[current_] <= completed;
    if (kind == LockKind::no_overwrite || kind == LockKind::read_only ||
        current_idle) {
        decision.action = LockAction::in_place;
        return decision;
    }
    const auto take = [&](LockAction action) {
        decision.action = action;
        if (auto idle = idle_version(completed, false)) {
            current_ = *idle;
        } else if (last_use_.size() < max_versions_) {
            last_use_.push_back(0);
            current_ = static_cast<std::uint32_t>(last_use_.size() - 1);
            decision.created = true;
        } else {
            decision.action = LockAction::wait;
            decision.wait_fence =
                kind == LockKind::discard ? oldest_use() : last_use_[current_];
            return;
        }
        decision.version = current_;
    };
    take(kind == LockKind::discard ? LockAction::rename
                                   : LockAction::rename_and_copy);
    return decision;
}

void DynamicVersions::mark_used(std::uint64_t fence) {
    last_use_[current_] = std::max(last_use_[current_], fence);
}

ConstantShadow::ConstantShadow(std::uint32_t registers)
    : values_(std::size_t{registers} * 4, 0.0F), registers_(registers) {}

bool ConstantShadow::set(std::uint32_t start, const float* values,
                         std::uint32_t count) {
    if (start > registers_ || count > registers_ - start ||
        (values == nullptr && count != 0)) {
        return false;
    }
    if (count == 0) {
        return true;
    }
    auto* target = values_.data() + std::size_t{start} * 4;
    const auto bytes = std::size_t{count} * 4 * sizeof(float);
    if (std::memcmp(target, values, bytes) == 0) {
        ++unchanged_sets_;
        return true;
    }
    std::memcpy(target, values, bytes);
    ++version_;
    return true;
}

bool ConstantShadow::needs_upload(std::uint32_t used,
                                  std::uint64_t batch) const {
    used = std::min(used, registers_);
    return uploaded_version_ != version_ || used > uploaded_used_ ||
           uploaded_batch_ != batch;
}

std::span<const std::byte> ConstantShadow::bytes(std::uint32_t used) const {
    used = std::min(used, registers_);
    return std::as_bytes(
        std::span<const float>(values_.data(), std::size_t{used} * 4));
}

void ConstantShadow::mark_uploaded(std::uint32_t used, std::uint64_t address,
                                   std::uint64_t batch) {
    uploaded_version_ = version_;
    uploaded_used_ = std::min(used, registers_);
    uploaded_batch_ = batch;
    last_address_ = address;
}

} // namespace tdur::render::d3d12core
