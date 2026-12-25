// Decision logic of the D3D9 resources. New platform code; see
// docs/evidence/d3d9_resources.md.

#include "tdur/render/d3d9res/res_logic.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

namespace tdur::render::d3d9res {

bool RefusalCounts::add(const char* name) {
    ++total_;
    for (auto& entry : entries_) {
        if (std::strcmp(entry.name, name) == 0) {
            ++entry.count;
            return false;
        }
    }
    entries_.push_back({name, 1});
    return true;
}

std::uint64_t RefusalCounts::count(const char* name) const {
    for (const auto& entry : entries_) {
        if (std::strcmp(entry.name, name) == 0) {
            return entry.count;
        }
    }
    return 0;
}

LockRequest decode_lock_flags(std::uint32_t flags, bool dynamic_usage) {
    LockRequest request;
    request.do_not_wait = (flags & d3dlock::kDoNotWait) != 0;
    request.no_dirty_update = (flags & d3dlock::kNoDirtyUpdate) != 0;
    switch (d3d12core::lock_kind_from_d3d9_flags(flags, dynamic_usage)) {
    case d3d12core::LockKind::discard:
        request.discard = true;
        break;
    case d3d12core::LockKind::no_overwrite:
        request.no_overwrite = true;
        break;
    case d3d12core::LockKind::read_only:
        request.read_only = true;
        break;
    case d3d12core::LockKind::none:
        break;
    }
    return request;
}

LockFill lock_fill(bool has_shadow, bool written, bool discard) {
    if (has_shadow) {
        return LockFill::shadow;
    }
    if (!written) {
        return LockFill::zero;
    }
    return discard ? LockFill::undefined : LockFill::read_back;
}

BufferLockAction dynamic_lock_action(d3d12core::LockKind kind,
                                     bool current_busy) {
    if (kind == d3d12core::LockKind::no_overwrite ||
        kind == d3d12core::LockKind::read_only || !current_busy) {
        return BufferLockAction::in_place;
    }
    return kind == d3d12core::LockKind::discard ? BufferLockAction::rename
                                                : BufferLockAction::rename_copy;
}

bool writes(D3D12_RESOURCE_STATES state) {
    constexpr auto kWrite =
        D3D12_RESOURCE_STATE_RENDER_TARGET |
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS |
        D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_STREAM_OUT |
        D3D12_RESOURCE_STATE_COPY_DEST | D3D12_RESOURCE_STATE_RESOLVE_DEST;
    return (state & kWrite) != 0;
}

// Subresource states ------------------------------------------------------

SubresourceStates::SubresourceStates(std::uint32_t count, bool decays)
    : states_(std::max<std::uint32_t>(count, 1), D3D12_RESOURCE_STATE_COMMON),
      decays_(decays) {}

D3D12_RESOURCE_STATES SubresourceStates::state(std::uint32_t subresource,
                                               std::uint64_t epoch) const {
    if (decays_ && epoch != epoch_) {
        return D3D12_RESOURCE_STATE_COMMON;
    }
    if (subresource >= states_.size()) {
        subresource = 0;
    }
    return states_[subresource];
}

void SubresourceStates::require(std::uint32_t subresource,
                                D3D12_RESOURCE_STATES state,
                                std::uint64_t epoch,
                                std::vector<Transition>& out) {
    if (decays_) {
        if (epoch != epoch_) {
            std::fill(states_.begin(), states_.end(),
                      D3D12_RESOURCE_STATE_COMMON);
            epoch_ = epoch;
        }
        const auto current = states_[0];
        if (current == state) {
            return;
        }
        if (current == D3D12_RESOURCE_STATE_COMMON) {
            // Implicit promotion of a buffer: no barrier.
            ++promotions_;
        } else {
            out.push_back(
                {D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, current, state});
        }
        std::fill(states_.begin(), states_.end(), state);
        return;
    }
    if (subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
        const bool uniform =
            std::all_of(states_.begin(), states_.end(),
                        [&](auto s) { return s == states_[0]; });
        if (uniform) {
            if (states_[0] != state) {
                out.push_back({D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                               states_[0], state});
            }
        } else {
            for (std::uint32_t i = 0; i < states_.size(); ++i) {
                if (states_[i] != state) {
                    out.push_back({i, states_[i], state});
                }
            }
        }
        std::fill(states_.begin(), states_.end(), state);
        return;
    }
    if (subresource >= states_.size()) {
        return;
    }
    if (states_[subresource] != state) {
        out.push_back({subresource, states_[subresource], state});
        states_[subresource] = state;
    }
}

// Block pool --------------------------------------------------------------

BlockPool::BlockPool(const Config& config) : config_(config) {
    config_.min_block = std::max<std::uint32_t>(config_.min_block, 16);
    config_.page_bytes =
        std::max<std::uint32_t>(config_.page_bytes, config_.min_block);
}

std::uint32_t BlockPool::size_class(std::uint64_t bytes) const {
    if (bytes == 0 || bytes > config_.max_block) {
        return std::numeric_limits<std::uint32_t>::max();
    }
    std::uint32_t c = 0;
    std::uint64_t size = config_.min_block;
    while (size < bytes) {
        size <<= 1;
        ++c;
    }
    return c;
}

std::uint64_t BlockPool::class_bytes(std::uint32_t size_class) const {
    return std::uint64_t{config_.min_block} << size_class;
}

std::uint64_t BlockPool::page_size(std::uint32_t size_class) const {
    const auto bytes = class_bytes(size_class);
    return bytes <= config_.max_paged_block
               ? std::max<std::uint64_t>(config_.page_bytes, bytes)
               : bytes;
}

std::size_t BlockPool::max_page_slots() const {
    // The smallest page: a shared one, or the first block with its own.
    std::uint64_t smallest = config_.page_bytes;
    for (std::uint32_t c = 0; class_bytes(c) < smallest; ++c) {
        smallest = std::min(smallest, page_size(c));
    }
    return static_cast<std::size_t>(config_.budget / smallest + 1);
}

std::uint64_t BlockPool::page_bytes_of(std::uint32_t page) const {
    return page < pages_.size() ? page_size(pages_[page].size_class) : 0;
}

void BlockPool::drop_page(std::uint32_t page) {
    auto& p = pages_[page];
    if (!p.alive) {
        return;
    }
    auto& list = free_[p.size_class];
    std::erase_if(list, [&](const PoolBlock& b) { return b.page == page; });
    p.alive = false;
    page_total_ -= page_size(p.size_class);
    --live_pages_;
}

BlockPool::Answer BlockPool::allocate(std::uint64_t bytes,
                                      std::uint64_t completed) {
    Answer answer;
    retire(completed);
    const auto c = size_class(bytes);
    if (c == std::numeric_limits<std::uint32_t>::max()) {
        return answer;
    }
    if (free_.size() <= c) {
        free_.resize(std::size_t{c} + 1);
    }
    if (!free_[c].empty()) {
        answer.outcome = Outcome::block;
        answer.block = free_[c].back();
        free_[c].pop_back();
        --pages_[answer.block.page].free;
        ++in_use_;
        return answer;
    }
    const auto size = page_size(c);
    if (page_total_ + size > config_.budget) {
        // Pages whose blocks are all free leave the budget first.
        for (std::uint32_t p = 0; p < pages_.size(); ++p) {
            if (pages_[p].alive && pages_[p].free == pages_[p].blocks) {
                drop_page(p);
                empty_.push_back(p);
            }
        }
    }
    if (page_total_ + size > config_.budget) {
        if (pending_.empty()) {
            return answer;
        }
        std::uint64_t oldest = std::numeric_limits<std::uint64_t>::max();
        for (const auto& p : pending_) {
            oldest = std::min(oldest, p.fence);
        }
        answer.outcome = Outcome::wait;
        answer.wait_fence = oldest;
        return answer;
    }
    const auto block_bytes = class_bytes(c);
    Page record;
    record.size_class = c;
    record.blocks = static_cast<std::uint32_t>(size / block_bytes);
    record.free = record.blocks - 1;
    record.alive = true;
    std::uint32_t page = 0;
    if (!spare_.empty()) {
        // Number of a page already destroyed by the caller.
        page = spare_.back();
        spare_.pop_back();
        pages_[page] = record;
    } else {
        page = static_cast<std::uint32_t>(pages_.size());
        pages_.push_back(record);
    }
    page_total_ += size;
    ++live_pages_;
    for (std::uint32_t k = record.blocks; k > 1; --k) {
        free_[c].push_back(
            {page, static_cast<std::uint32_t>((k - 1) * block_bytes), c});
    }
    ++in_use_;
    answer.outcome = Outcome::new_page;
    answer.block = {page, 0, c};
    answer.page_bytes = size;
    return answer;
}

void BlockPool::page_created(std::uint32_t page, bool created) {
    if (created || page >= pages_.size()) {
        return;
    }
    // The block handed out with the page is lost with it; no resource exists
    // for the page, so its number can be given again at once.
    --in_use_;
    if (pages_[page].alive) {
        drop_page(page);
        spare_.push_back(page);
    }
}

void BlockPool::release(const PoolBlock& block, std::uint64_t fence) {
    if (block.page >= pages_.size() || !pages_[block.page].alive) {
        return;
    }
    pending_.push_back({block, fence});
    if (in_use_ > 0) {
        --in_use_;
    }
}

void BlockPool::retire(std::uint64_t completed) {
    auto keep = std::stable_partition(
        pending_.begin(), pending_.end(),
        [&](const Pending& p) { return p.fence > completed; });
    for (auto it = keep; it != pending_.end(); ++it) {
        const auto& block = it->block;
        if (block.page < pages_.size() && pages_[block.page].alive) {
            if (free_.size() <= block.size_class) {
                free_.resize(std::size_t{block.size_class} + 1);
            }
            free_[block.size_class].push_back(block);
            ++pages_[block.page].free;
        }
    }
    pending_.erase(keep, pending_.end());
}

void BlockPool::trim() {
    for (std::uint32_t p = 0; p < pages_.size(); ++p) {
        if (pages_[p].alive && pages_[p].free == pages_[p].blocks) {
            drop_page(p);
            empty_.push_back(p);
        }
    }
}

std::vector<std::uint32_t> BlockPool::take_empty_pages() {
    std::vector<std::uint32_t> pages;
    pages.swap(empty_);
    // The caller destroys them before its next allocate (contract).
    spare_.insert(spare_.end(), pages.begin(), pages.end());
    return pages;
}

// Address ledger ----------------------------------------------------------

const char* mapping_name(Mapping kind) {
    switch (kind) {
    case Mapping::transit:
        return "transit";
    case Mapping::pool:
        return "pool";
    case Mapping::readback:
        return "readback";
    case Mapping::scratch:
        return "scratch";
    case Mapping::shadow:
        return "shadow";
    case Mapping::system:
        return "system";
    }
    return "unknown";
}

void AddressLedger::add(Mapping kind, std::uint64_t bytes) {
    const auto i = static_cast<std::size_t>(kind);
    current_[i] += bytes;
    peak_[i] = std::max(peak_[i], current_[i]);
    total_ += bytes;
    peak_total_ = std::max(peak_total_, total_);
}

void AddressLedger::remove(Mapping kind, std::uint64_t bytes) {
    const auto i = static_cast<std::size_t>(kind);
    bytes = std::min(bytes, current_[i]);
    current_[i] -= bytes;
    total_ -= bytes;
}

} // namespace tdur::render::d3d9res
