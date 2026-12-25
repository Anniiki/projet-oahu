// Resources and uploads of our D3D9 device on D3D12. New platform
// code written for the project; see docs/evidence/d3d9_resources.md.

#include "tdur/render/d3d9res/resources.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <new>
#include <utility>

namespace tdur::render::d3d9res {

namespace {

constexpr std::uint64_t kPlacement = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
constexpr std::uint32_t kPitchAlignment = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
constexpr std::uint32_t kMax2D = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
constexpr std::uint32_t kMax3D = D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION;

D3D12_RESOURCE_DESC buffer_desc(std::uint64_t bytes) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return desc;
}

HRESULT committed_buffer(ID3D12Device* device, D3D12_HEAP_TYPE type,
                         std::uint64_t bytes, D3D12_RESOURCE_STATES state,
                         ComPtr<ID3D12Resource>& out) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = type;
    const auto desc = buffer_desc(bytes);
    return device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                           state, nullptr, IID_PPV_ARGS(&out));
}

std::uint64_t microseconds() {
    LARGE_INTEGER frequency{};
    LARGE_INTEGER counter{};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&counter);
    return static_cast<std::uint64_t>(counter.QuadPart) * 1000000ULL /
           static_cast<std::uint64_t>(frequency.QuadPart);
}

std::size_t at(std::uint64_t offset) {
    return static_cast<std::size_t>(offset);
}

// D3D12 objects leaked by managers destroyed while the GPU was busy.
std::atomic<std::uint64_t> g_shutdown_leaks{0};

constexpr std::uint32_t align_pitch(std::uint32_t bytes) {
    return (bytes + kPitchAlignment - 1) & ~(kPitchAlignment - 1);
}

// Copy region of a box of a subresource, in texels of the footprint. A
// block-compressed box that reaches the edge of the level takes the
// physical extent D3D12 reports for the subresource (multiple of 4).
struct CopyRegion {
    std::uint32_t columns = 0; // units
    std::uint32_t rows = 0;    // units
    std::uint32_t row_bytes = 0;
    std::uint32_t pitch = 0; // multiple of 256
    std::uint32_t width = 0; // texels
    std::uint32_t phys_height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
};

CopyRegion copy_region(ID3D12Device* device, ID3D12Resource* resource,
                       std::uint32_t subresource, const FormatEntry& format,
                       const Box& box, std::uint32_t level_width,
                       std::uint32_t level_height) {
    const auto desc = resource->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT full{};
    UINT rows = 0;
    UINT64 row_bytes = 0;
    UINT64 total = 0;
    device->GetCopyableFootprints(&desc, subresource, 1, 0, &full, &rows,
                                  &row_bytes, &total);
    CopyRegion region;
    region.format = full.Footprint.Format;
    const std::uint32_t b = format.block;
    region.columns = units(format, box.right) - box.left / b;
    region.rows = units(format, box.bottom) - box.top / b;
    region.row_bytes = region.columns * format.unit_bytes;
    region.pitch = align_pitch(region.row_bytes);
    // Physical extent of the level, whole blocks.
    const std::uint32_t phys_width = (full.Footprint.Width + b - 1) / b * b;
    const std::uint32_t phys_height = (full.Footprint.Height + b - 1) / b * b;
    region.width =
        box.right == level_width ? phys_width - box.left : region.columns * b;
    region.phys_height = box.bottom == level_height
                             ? phys_height
                             : units(format, box.bottom) * b;
    return region;
}

} // namespace

// Command port ----------------------------------------------------------------

CoreResult<std::unique_ptr<RingCommandPort>>
RingCommandPort::create(CoreDevice& core, std::uint32_t allocators) {
    std::unique_ptr<RingCommandPort> port(new RingCommandPort());
    port->core_ = &core;
    auto ring = d3d12core::CommandRing::create(core.device(), allocators);
    if (!ring) {
        return std::unexpected(ring.error());
    }
    port->ring_ = std::move(*ring);
    auto list = port->ring_->begin(core);
    if (!list) {
        return std::unexpected(list.error());
    }
    port->list_ = *list;
    return port;
}

CoreResult<std::uint64_t> RingCommandPort::submit() {
    auto fence = ring_->submit(*core_);
    list_ = nullptr;
    if (!fence) {
        return fence;
    }
    if (auto list = ring_->begin(*core_)) {
        list_ = *list;
    }
    return fence;
}

// Texture ---------------------------------------------------------------------

Texture::Texture(ResourceManager& owner, const TextureDesc& desc,
                 const FormatEntry& format, std::uint32_t levels,
                 std::uint32_t samples)
    : owner_(&owner), desc_(desc), format_(&format), levels_(levels),
      faces_(desc.kind == TextureKind::cube ? 6U : 1U), samples_(samples),
      states_(levels * (desc.kind == TextureKind::cube ? 6U : 1U), false),
      written_(std::size_t{levels} * (desc.kind == TextureKind::cube ? 6U : 1U),
               0),
      locks_(std::size_t{levels} * (desc.kind == TextureKind::cube ? 6U : 1U)) {
}

Texture::~Texture() {
    auto& m = *owner_;
    for (auto& lock : locks_) {
        if (lock.scratch) {
            m.ledger_.remove(Mapping::scratch, lock.scratch_bytes);
        }
    }
    if (cpu_) {
        m.ledger_.remove(cpu_only_ ? Mapping::system : Mapping::shadow,
                         cpu_bytes_);
    }
    if (resource_) {
        m.remove_video(video_bytes_);
        m.defer_release(std::move(resource_));
    }
    if (counted_) {
        --m.live_default_;
    }
}

std::uint32_t Texture::level_width(std::uint32_t level) const {
    return level_extent(desc_.width, level);
}

std::uint32_t Texture::level_height(std::uint32_t level) const {
    return level_extent(desc_.height, level);
}

std::uint32_t Texture::level_depth(std::uint32_t level) const {
    return desc_.kind == TextureKind::volume ? level_extent(desc_.depth, level)
                                             : 1U;
}

std::uint64_t Texture::level_slice_pitch(std::uint32_t level) const {
    return std::uint64_t{lock_pitch(*format_, level_width(level))} *
           units(*format_, level_height(level));
}

bool Texture::lockable() const {
    if (format_->kind == FormatClass::depth || samples_ > 1) {
        return false;
    }
    if (cpu_only_ || desc_.pool == Pool::managed) {
        return true;
    }
    if (desc_.kind == TextureKind::surface) {
        return desc_.lockable;
    }
    return (desc_.usage & d3dusage::kDynamic) != 0;
}

bool Texture::written(std::uint32_t subresource) const {
    return subresource < written_.size() && written_[subresource] != 0;
}

bool Texture::locked(std::uint32_t level, std::uint32_t face) const {
    const auto sub = subresource(level, face);
    return level < levels_ && face < faces_ && locks_[sub].active;
}

D3D12_RESOURCE_DESC Texture::resource_desc() const {
    D3D12_RESOURCE_DESC desc{};
    const bool volume = desc_.kind == TextureKind::volume;
    desc.Dimension = volume ? D3D12_RESOURCE_DIMENSION_TEXTURE3D
                            : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = desc_.width;
    desc.Height = desc_.height;
    desc.DepthOrArraySize = static_cast<UINT16>(volume ? desc_.depth : faces_);
    desc.MipLevels = static_cast<UINT16>(levels_);
    desc.Format = format_->resource;
    desc.SampleDesc.Count = samples_;
    desc.SampleDesc.Quality = samples_ > 1 ? desc_.quality : 0;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if ((desc_.usage & d3dusage::kRenderTarget) != 0) {
        desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    }
    if ((desc_.usage & d3dusage::kDepthStencil) != 0) {
        desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    }
    return desc;
}

ResResult<LockedBox> Texture::lock(std::uint32_t level, std::uint32_t face,
                                   const Box* box, std::uint32_t flags) {
    auto& m = *owner_;
    if (level >= levels_ || face >= faces_) {
        return std::unexpected(
            m.refuse(refusal::kLockBounds, kD3dErrInvalidCall));
    }
    if (format_->kind == FormatClass::depth) {
        return std::unexpected(
            m.refuse(refusal::kLockDepth, kD3dErrInvalidCall));
    }
    if (samples_ > 1) {
        return std::unexpected(
            m.refuse(refusal::kLockMultisample, kD3dErrInvalidCall));
    }
    if (!lockable()) {
        return std::unexpected(
            m.refuse(refusal::kLockNotLockable, kD3dErrInvalidCall));
    }
    const auto sub = subresource(level, face);
    auto& state = locks_[sub];
    if (state.active) {
        return std::unexpected(
            m.refuse(refusal::kLockTwice, kD3dErrInvalidCall));
    }
    const auto w = level_width(level);
    const auto h = level_height(level);
    const auto d = level_depth(level);
    const Box b = box != nullptr ? *box : Box{0, 0, 0, w, h, d};
    if (desc_.kind != TextureKind::volume && (b.front != 0 || b.back != 1)) {
        return std::unexpected(
            m.refuse(refusal::kLockBounds, kD3dErrInvalidCall));
    }
    switch (check_box(*format_, b, w, h, d)) {
    case BoxCheck::ok:
        break;
    case BoxCheck::misaligned:
        return std::unexpected(
            m.refuse(refusal::kLockMisaligned, kD3dErrInvalidCall));
    case BoxCheck::empty:
    case BoxCheck::out_of_bounds:
        return std::unexpected(
            m.refuse(refusal::kLockBounds, kD3dErrInvalidCall));
    }
    const auto request =
        decode_lock_flags(flags, (desc_.usage & d3dusage::kDynamic) != 0);
    if (request.no_dirty_update && desc_.pool == Pool::managed) {
        return std::unexpected(
            m.refuse(refusal::kLockNoDirtyUpdate, kD3dErrInvalidCall));
    }
    const auto pitch = lock_pitch(*format_, w);
    const std::uint32_t block = format_->block;
    LockState next;
    next.box = b;
    next.pitch = pitch;
    next.read_only = request.read_only;
    if (cpu_ != nullptr) {
        const auto slice = level_slice_pitch(level);
        next.slice_pitch = slice;
        next.bits = cpu_.get() + at(cpu_offsets_[sub] +
                                    box_offset(*format_, b, pitch, slice));
    } else {
        const auto rows = units(*format_, b.bottom) - b.top / block;
        next.slice_pitch = std::uint64_t{pitch} * rows;
        next.scratch_bytes = next.slice_pitch * (b.back - b.front);
        if (!cpu_bytes_fit(next.scratch_bytes)) {
            // A target without resource yet has no D3D12 bound on its size.
            return std::unexpected(
                m.refuse(refusal::kSize, kD3dErrInvalidCall));
        }
        try {
            next.scratch = std::make_unique_for_overwrite<std::byte[]>(
                static_cast<std::size_t>(next.scratch_bytes));
        } catch (const std::bad_alloc&) {
            return std::unexpected(
                m.refuse(refusal::kDevice, E_OUTOFMEMORY, E_OUTOFMEMORY));
        }
        m.ledger_.add(Mapping::scratch, next.scratch_bytes);
        next.bits = next.scratch.get() +
                    std::size_t{b.left / block} * format_->unit_bytes;
        switch (lock_fill(false, written(sub), request.discard)) {
        case LockFill::zero:
            std::memset(next.scratch.get(), 0,
                        static_cast<std::size_t>(next.scratch_bytes));
            break;
        case LockFill::read_back: {
            if (request.do_not_wait) {
                ++m.stats_.do_not_wait_waits;
            }
            auto read =
                m.read_back(*this, sub, b, next.bits, pitch, next.slice_pitch);
            if (!read) {
                m.ledger_.remove(Mapping::scratch, next.scratch_bytes);
                return std::unexpected(read.error());
            }
            break;
        }
        case LockFill::shadow:
        case LockFill::undefined:
            break;
        }
    }
    next.active = true;
    state = std::move(next);
    ++m.stats_.locks;
    return LockedBox{state.bits, state.pitch, state.slice_pitch};
}

ResResult<void> Texture::unlock(std::uint32_t level, std::uint32_t face) {
    auto& m = *owner_;
    if (level >= levels_ || face >= faces_ ||
        !locks_[subresource(level, face)].active) {
        return std::unexpected(
            m.refuse(refusal::kNotLocked, kD3dErrInvalidCall));
    }
    const auto sub = subresource(level, face);
    auto& state = locks_[sub];
    ResResult<void> result;
    if (!cpu_only_ && !state.read_only) {
        result = m.upload(*this, sub, state.box, state.bits, state.pitch,
                          state.slice_pitch);
    }
    if (state.scratch) {
        m.ledger_.remove(Mapping::scratch, state.scratch_bytes);
    }
    state = LockState{};
    return result;
}

D3D12_SHADER_RESOURCE_VIEW_DESC Texture::srv_desc(bool srgb) const {
    D3D12_SHADER_RESOURCE_VIEW_DESC v{};
    v.Format = srgb && has_srgb_view() ? format_->view_srgb : format_->view;
    v.Shader4ComponentMapping = format_->mapping;
    if (samples_ > 1) {
        v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DMS;
    } else if (desc_.kind == TextureKind::cube) {
        v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
        v.TextureCube.MipLevels = levels_;
    } else if (desc_.kind == TextureKind::volume) {
        v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        v.Texture3D.MipLevels = levels_;
    } else {
        v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        v.Texture2D.MipLevels = levels_;
    }
    return v;
}

D3D12_RENDER_TARGET_VIEW_DESC
Texture::rtv_desc(std::uint32_t level, std::uint32_t face, bool srgb) const {
    D3D12_RENDER_TARGET_VIEW_DESC v{};
    v.Format = srgb && format_->target_srgb != DXGI_FORMAT_UNKNOWN
                   ? format_->target_srgb
                   : format_->target;
    if (samples_ > 1) {
        v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMS;
    } else if (desc_.kind == TextureKind::cube) {
        v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
        v.Texture2DArray.MipSlice = level;
        v.Texture2DArray.FirstArraySlice = face;
        v.Texture2DArray.ArraySize = 1;
    } else {
        v.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
        v.Texture2D.MipSlice = level;
    }
    return v;
}

D3D12_DEPTH_STENCIL_VIEW_DESC Texture::dsv_desc(std::uint32_t level,
                                                std::uint32_t face) const {
    D3D12_DEPTH_STENCIL_VIEW_DESC v{};
    v.Format = format_->target;
    if (samples_ > 1) {
        v.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
    } else if (desc_.kind == TextureKind::cube) {
        v.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
        v.Texture2DArray.MipSlice = level;
        v.Texture2DArray.FirstArraySlice = face;
        v.Texture2DArray.ArraySize = 1;
    } else {
        v.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        v.Texture2D.MipSlice = level;
    }
    return v;
}

// Buffer ----------------------------------------------------------------------

Buffer::Buffer(ResourceManager& owner, const BufferDesc& desc, Storage storage)
    : owner_(&owner), desc_(desc), storage_(storage) {}

Buffer::~Buffer() {
    auto& m = *owner_;
    if (scratch_) {
        m.ledger_.remove(Mapping::scratch, lock_size_);
    }
    if (cpu_) {
        m.ledger_.remove(storage_ == Storage::cpu ? Mapping::system
                                                  : Mapping::shadow,
                         desc_.bytes);
    }
    if (kept_) {
        m.stats_.buffer_bytes_kept -= desc_.bytes;
    }
    if (front_copy_) {
        m.ledger_.remove(Mapping::shadow, desc_.bytes);
        m.stats_.front_bytes -= desc_.bytes;
    }
    if (front_depth_ != 0 && front_renamed_) {
        m.pool_release(front_block_, 0); // never adopted, never read
    }
    if (has_block_) {
        // Recorded draws may still read it until the pending fence.
        m.pool_release(block_, std::max(last_use_, m.core_->pending()));
    }
    if (resource_) {
        m.remove_video(video_bytes_);
        m.defer_release(std::move(resource_));
    }
    if (counted_) {
        --m.live_default_;
    }
}

D3D12_GPU_VIRTUAL_ADDRESS Buffer::gpu_address() const {
    switch (storage_) {
    case Storage::gpu:
        return gpu_;
    case Storage::dynamic:
        return owner_->pool_gpu(block_);
    case Storage::cpu:
        break;
    }
    return 0;
}

ID3D12Resource* Buffer::resource() const {
    switch (storage_) {
    case Storage::gpu:
        return resource_.Get();
    case Storage::dynamic:
        return owner_->pool_resource(block_);
    case Storage::cpu:
        break;
    }
    return nullptr;
}

std::uint64_t Buffer::resource_offset() const {
    return storage_ == Storage::dynamic ? block_.offset : 0U;
}

const std::byte* Buffer::contents() const {
    return storage_ == Storage::dynamic ? owner_->pool_cpu(block_) : cpu_.get();
}

void Buffer::mark_used(std::uint64_t fence) {
    last_use_ = std::max(last_use_, fence);
}

void Buffer::keep_copy() {
    auto& m = *owner_;
    if (!std::exchange(relocked_, true) || keep_failed_ ||
        m.stats_.buffer_bytes_kept + desc_.bytes >
            m.policy_.kept_buffer_bytes) {
        return;
    }
    std::unique_ptr<std::byte[]> copy;
    try {
        copy = std::make_unique_for_overwrite<std::byte[]>(desc_.bytes);
    } catch (const std::bad_alloc&) {
        keep_failed_ = true;
        return;
    }
    // A failure leaves the lock to its own, smaller read back, which reports
    // its error if it fails too; this buffer is not tried again.
    if (!m.read_back(*this, 0, desc_.bytes, copy.get())) {
        keep_failed_ = true;
        return;
    }
    cpu_ = std::move(copy);
    has_shadow_ = true;
    kept_ = true;
    m.ledger_.add(Mapping::shadow, desc_.bytes);
    m.stats_.buffer_bytes_kept += desc_.bytes;
    ++m.stats_.buffers_kept;
}

ResResult<std::byte*> Buffer::lock(std::uint32_t offset, std::uint32_t size,
                                   std::uint32_t flags) {
    auto& m = *owner_;
    if (size == 0 && offset < desc_.bytes) {
        size = desc_.bytes - offset;
    }
    if (offset >= desc_.bytes || size == 0 || size > desc_.bytes - offset) {
        return std::unexpected(
            m.refuse(refusal::kLockBounds, kD3dErrInvalidCall));
    }
    const bool dynamic_usage = (desc_.usage & d3dusage::kDynamic) != 0;
    const auto request = decode_lock_flags(flags, dynamic_usage);
    if (request.no_dirty_update && desc_.pool == Pool::managed) {
        return std::unexpected(
            m.refuse(refusal::kLockNoDirtyUpdate, kD3dErrInvalidCall));
    }
    switch (storage_) {
    case Storage::cpu:
        ++lock_depth_;
        ++m.stats_.locks;
        return cpu_.get() + offset;
    case Storage::dynamic: {
        if (lock_depth_ == 0) {
            const auto kind =
                d3d12core::lock_kind_from_d3d9_flags(flags, dynamic_usage);
            const bool busy = last_use_ > m.core_->completed();
            const auto action = dynamic_lock_action(kind, busy);
            if (action != BufferLockAction::in_place) {
                const auto waits = m.stats_.pool_waits;
                auto block = m.pool_allocate(desc_.bytes);
                if (!block) {
                    return std::unexpected(block.error());
                }
                if (request.do_not_wait && m.stats_.pool_waits != waits) {
                    ++m.stats_.do_not_wait_waits;
                }
                if (action == BufferLockAction::rename_copy) {
                    // Upload memory is write-combined: this read is slow,
                    // taken only by a lock without flag while the GPU reads.
                    std::memcpy(m.pool_cpu(*block), m.pool_cpu(block_),
                                desc_.bytes);
                    ++copies_;
                    ++m.stats_.rename_copies;
                }
                m.pool_release(block_, last_use_);
                block_ = *block;
                last_use_ = 0;
                ++renames_;
                ++m.stats_.renames;
            }
        }
        ++lock_depth_;
        ++m.stats_.locks;
        return m.pool_cpu(block_) + offset;
    }
    case Storage::gpu:
        break;
    }
    if (lock_depth_ != 0) {
        return std::unexpected(
            m.refuse(refusal::kLockNested, kD3dErrInvalidCall));
    }
    std::byte* bits = nullptr;
    if (!has_shadow_ && written_ && !request.read_only) {
        keep_copy();
        if (has_shadow_ && request.do_not_wait) {
            ++m.stats_.do_not_wait_waits;
        }
    }
    if (has_shadow_) {
        bits = cpu_.get() + offset;
    } else {
        try {
            scratch_ = std::make_unique_for_overwrite<std::byte[]>(size);
        } catch (const std::bad_alloc&) {
            return std::unexpected(
                m.refuse(refusal::kDevice, E_OUTOFMEMORY, E_OUTOFMEMORY));
        }
        m.ledger_.add(Mapping::scratch, size);
        lock_size_ = size;
        bits = scratch_.get();
        if (lock_fill(false, written_, false) == LockFill::zero) {
            std::memset(bits, 0, size);
        } else {
            if (request.do_not_wait) {
                ++m.stats_.do_not_wait_waits;
            }
            auto read = m.read_back(*this, offset, size, bits);
            if (!read) {
                m.ledger_.remove(Mapping::scratch, size);
                scratch_.reset();
                return std::unexpected(read.error());
            }
        }
    }
    lock_offset_ = offset;
    lock_size_ = size;
    lock_read_only_ = request.read_only;
    lock_depth_ = 1;
    ++m.stats_.locks;
    return bits;
}

ResResult<void> Buffer::unlock() {
    auto& m = *owner_;
    if (lock_depth_ == 0) {
        return std::unexpected(
            m.refuse(refusal::kNotLocked, kD3dErrInvalidCall));
    }
    if (storage_ != Storage::gpu) {
        --lock_depth_;
        return {};
    }
    lock_depth_ = 0;
    ResResult<void> result;
    if (!lock_read_only_) {
        const std::byte* source =
            has_shadow_ ? cpu_.get() + lock_offset_ : scratch_.get();
        result = m.upload(*this, lock_offset_, lock_size_, source);
    }
    if (scratch_) {
        m.ledger_.remove(Mapping::scratch, lock_size_);
        scratch_.reset();
    }
    return result;
}

std::byte* Buffer::front_lock(std::uint32_t offset, std::uint32_t size,
                              std::uint32_t flags) {
    // An ordinary lock not given back yet: the next one is of the same kind.
    front_refusal_ = FrontRefusal::none;
    // The depth last: without a front copy, the rendering thread writes it
    // when it reads a buffer back for the raw attributes.
    if ((storage_ == Storage::dynamic ? !front_valid_ : !front_copy_) ||
        lock_depth_ != 0) {
        front_refusal_ = FrontRefusal::first;
        return nullptr;
    }
    if (size == 0 && offset < desc_.bytes) {
        size = desc_.bytes - offset;
    }
    if (offset >= desc_.bytes || size == 0 || size > desc_.bytes - offset) {
        return nullptr;
    }
    const auto request =
        decode_lock_flags(flags, (desc_.usage & d3dusage::kDynamic) != 0);
    if (storage_ != Storage::dynamic) {
        if (front_depth_ != 0 ||
            (request.no_dirty_update && desc_.pool == Pool::managed)) {
            return nullptr; // refused by the ordinary lock
        }
        front_depth_ = 1;
        front_range_ = {front_copy_.get() + offset, offset, size,
                        !request.read_only};
        return front_copy_.get() + offset;
    }
    // Inside another lock, whatever is asked: the same block, as in `lock`.
    const bool inside = front_depth_ != 0;
    // Reading asks nothing of the rendering thread: the newest version is held
    // here.
    if (!inside &&
        (request.read_only ? request.discard
                           : !request.discard && !request.no_overwrite)) {
        front_refusal_ = FrontRefusal::plain;
        return nullptr;
    }
    auto& m = *owner_;
    const std::lock_guard lock(m.pool_mutex_);
    if (request.discard && !inside) {
        const auto answer = m.pool_.allocate(desc_.bytes, m.core_->completed());
        // At once: left mapped, they would add to the pages made below.
        m.destroy_empty_pages();
        if (answer.outcome == BlockPool::Outcome::new_page) {
            // The versions still in the queue are not free yet: without a page
            // of its own, this thread would wait for them at every frame.
            const bool made = SUCCEEDED(m.create_page(answer));
            m.pool_.page_created(answer.block.page, made);
            if (!made) {
                front_refusal_ = FrontRefusal::room;
                return nullptr;
            }
        } else if (answer.outcome != BlockPool::Outcome::block) {
            front_refusal_ = FrontRefusal::room;
            return nullptr; // the ordinary lock waits for the GPU
        }
        front_block_ = answer.block;
        front_renamed_ = true;
    }
    ++front_depth_;
    return m.pool_cpu(front_block_) + offset;
}

std::optional<PoolBlock> Buffer::front_unlock() {
    front_range_ = {};
    if (--front_depth_ != 0 || !std::exchange(front_renamed_, false)) {
        return std::nullopt;
    }
    return front_block_;
}

void Buffer::adopt(const PoolBlock& block) {
    auto& m = *owner_;
    // First the version the application already writes into, whatever follows.
    const auto old = std::exchange(block_, block);
    m.pool_release(old, std::exchange(last_use_, 0));
    ++renames_;
    ++m.stats_.renames;
    ++m.stats_.locks;
}

ResResult<void> Buffer::front_store(std::uint32_t offset, std::uint32_t size,
                                    const std::byte* data) {
    auto& m = *owner_;
    std::memcpy(cpu_.get() + offset, data, size);
    ++m.stats_.locks;
    ++m.stats_.front_writes;
    return m.upload(*this, offset, size, data);
}

const char* Buffer::lock_name() const {
    switch (storage_) {
    case Storage::cpu:
        return "LockSystem";
    case Storage::dynamic:
        switch (front_refusal_) {
        case FrontRefusal::none:
            return "LockBounds";
        case FrontRefusal::first:
            return "LockFirst";
        case FrontRefusal::plain:
            return "LockPlain";
        case FrontRefusal::room:
            return "LockRoom";
        }
        break;
    case Storage::gpu:
        break;
    }
    return has_shadow_ ? "LockStatic" : "LockVideo";
}

void Buffer::front_follow() {
    // The second writing lock after the first filling: the application
    // rewrites this buffer. The ordinary copy is then up to date.
    auto& m = *owner_;
    if (front_copy_ && !lock_read_only_) {
        std::memcpy(front_copy_.get() + lock_offset_, cpu_.get() + lock_offset_,
                    lock_size_);
    }
    if (storage_ == Storage::gpu && has_shadow_ && !front_copy_ &&
        !lock_read_only_ && ++front_rewrites_ == 2 &&
        desc_.bytes <= m.policy_.front_buffer &&
        m.stats_.front_bytes + desc_.bytes <= m.policy_.front_copy_bytes) {
        front_copy_.reset(new (std::nothrow) std::byte[desc_.bytes]);
        if (front_copy_) {
            std::memcpy(front_copy_.get(), cpu_.get(), desc_.bytes);
            m.ledger_.add(Mapping::shadow, desc_.bytes);
            m.stats_.front_bytes += desc_.bytes;
            ++m.stats_.front_copies;
        }
    }
    if (storage_ == Storage::dynamic && front_depth_ == 0) {
        front_block_ = block_;
        front_valid_ = true;
    }
}

// Manager ---------------------------------------------------------------------

ResourceManager::ResourceManager(CoreDevice& core, CommandPort& port,
                                 const ResourcePolicy& policy)
    : core_(&core), port_(&port), policy_(policy), pool_([&] {
          BlockPool::Config config;
          config.budget = policy.pool_budget;
          config.page_bytes = policy.pool_page_bytes;
          return config;
      }()) {
    pages_.resize(pool_.max_page_slots());
}

CoreResult<std::unique_ptr<ResourceManager>>
ResourceManager::create(CoreDevice& core, CommandPort& port,
                        const ResourcePolicy& policy) {
    std::unique_ptr<ResourceManager> m(new ResourceManager(core, port, policy));
    auto ring =
        d3d12core::UploadRing::create(core.device(), policy.transit_bytes);
    if (!ring) {
        return std::unexpected(ring.error());
    }
    m->transit_ = std::move(*ring);
    m->ledger_.add(Mapping::transit, m->transit_->logic().capacity());
    D3D12_FEATURE_DATA_D3D12_OPTIONS8 options{};
    if (SUCCEEDED(core.device()->CheckFeatureSupport(
            D3D12_FEATURE_D3D12_OPTIONS8, &options, sizeof(options)))) {
        m->unaligned_blocks_ = options.UnalignedBlockTexturesSupported != FALSE;
    }
    return m;
}

ResourceManager::~ResourceManager() {
    bool idle = true;
    if (core_->last_signal() > core_->completed()) {
        // A removed device runs nothing any more: its memory can go.
        idle = core_->wait(core_->last_signal(), policy_.shutdown_wait_ms)
                   .has_value() ||
               FAILED(core_->device()->GetDeviceRemovedReason());
    }
    if (!idle) {
        // The GPU may still read or write this memory: leaked on purpose
        // (counted) rather than freed under it.
        std::uint64_t leaked = 0;
        for (auto& d : deferred_) {
            if (d.resource) {
                (void)d.resource.Detach();
                ++leaked;
            }
        }
        for (auto& page : pages_) {
            if (page.resource) {
                (void)page.resource.Detach();
                ++leaked;
            }
        }
        if (transit_) {
            (void)transit_.release();
            ++leaked;
        }
        g_shutdown_leaks.fetch_add(leaked);
        return;
    }
    deferred_.clear();
    for (auto& page : pages_) {
        if (page.resource && page.mapped != nullptr) {
            page.resource->Unmap(0, nullptr);
        }
    }
    pages_.clear();
}

std::uint64_t ResourceManager::shutdown_leaks() {
    return g_shutdown_leaks.load();
}

ResError ResourceManager::refuse(const char* name, HRESULT result,
                                 HRESULT cause) {
    refusals_.add(name);
    return {result, name, cause};
}

ResError ResourceManager::device_error(const d3d12core::CoreError& error) {
    return refuse(refusal::kDevice,
                  error.result == E_OUTOFMEMORY ? kD3dErrOutOfVideoMemory
                                                : kD3dErrInvalidCall,
                  error.result);
}

bool ResourceManager::format_supports(DXGI_FORMAT format,
                                      D3D12_FORMAT_SUPPORT1 bits) {
    auto it = caps_.find(static_cast<int>(format));
    if (it == caps_.end()) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{};
        support.Format = format;
        if (FAILED(core_->device()->CheckFeatureSupport(
                D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))) {
            support.Support1 = D3D12_FORMAT_SUPPORT1_NONE;
            support.Support2 = D3D12_FORMAT_SUPPORT2_NONE;
        }
        it = caps_.emplace(static_cast<int>(format), support).first;
    }
    return (it->second.Support1 & bits) == bits;
}

std::uint32_t ResourceManager::quality_levels(DXGI_FORMAT format,
                                              std::uint32_t samples) {
    D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels{};
    levels.Format = format;
    levels.SampleCount = samples;
    if (FAILED(core_->device()->CheckFeatureSupport(
            D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels,
            sizeof(levels)))) {
        return 0;
    }
    return levels.NumQualityLevels;
}

ResResult<std::unique_ptr<Texture>>
ResourceManager::create_texture(const TextureDesc& desc) {
    const FormatEntry* format = format_entry(desc.format);
    if (format == nullptr) {
        return std::unexpected(
            refuse(refusal::kFormatUnknown, kD3dErrNotAvailable));
    }
    const bool rt = (desc.usage & d3dusage::kRenderTarget) != 0;
    const bool ds = (desc.usage & d3dusage::kDepthStencil) != 0;
    const bool dynamic = (desc.usage & d3dusage::kDynamic) != 0;
    const bool surface = desc.kind == TextureKind::surface;
    const bool cube = desc.kind == TextureKind::cube;
    const bool volume = desc.kind == TextureKind::volume;
    const bool cpu =
        desc.pool == Pool::system_memory || desc.pool == Pool::scratch;
    if ((desc.usage & d3dusage::kAutoGenMipmap) != 0) {
        return std::unexpected(
            refuse(refusal::kAutoGenMipmap, kD3dErrNotAvailable));
    }
    const std::uint32_t depth = volume ? desc.depth : 1U;
    const std::uint32_t limit = volume ? kMax3D : kMax2D;
    if (desc.width == 0 || desc.height == 0 || depth == 0 ||
        desc.width > limit || desc.height > limit || depth > limit ||
        (cube && desc.width != desc.height)) {
        return std::unexpected(refuse(refusal::kSize, kD3dErrInvalidCall));
    }
    const auto full = full_mip_count(desc.width, desc.height, depth);
    std::uint32_t levels = desc.levels == 0 ? full : desc.levels;
    if (surface) {
        if (desc.levels > 1) {
            return std::unexpected(refuse(refusal::kSize, kD3dErrInvalidCall));
        }
        levels = 1;
    }
    if (levels > full) {
        return std::unexpected(refuse(refusal::kSize, kD3dErrInvalidCall));
    }
    if (((rt || ds) && desc.pool != Pool::default_pool) ||
        (dynamic && desc.pool == Pool::managed) || (rt && dynamic) ||
        (rt && ds)) {
        return std::unexpected(refuse(refusal::kPoolUsage, kD3dErrInvalidCall));
    }
    if ((format->kind == FormatClass::depth && (!ds || cube || volume)) ||
        (ds && format->kind != FormatClass::depth) ||
        (rt && (format->target == DXGI_FORMAT_UNKNOWN ||
                format->kind != FormatClass::colour || volume))) {
        return std::unexpected(
            refuse(refusal::kFormatUsage, kD3dErrInvalidCall));
    }
    const auto samples = sample_count(desc.multisample, desc.quality);
    if (samples == 0) {
        return std::unexpected(
            refuse(refusal::kMultisample, kD3dErrNotAvailable));
    }
    if (samples > 1 && (!surface || !(rt || ds))) {
        return std::unexpected(
            refuse(refusal::kMultisample, kD3dErrInvalidCall));
    }
    if (format->block > 1 && !cpu && !unaligned_blocks_ &&
        (desc.width % format->block != 0 || desc.height % format->block != 0)) {
        return std::unexpected(
            refuse(refusal::kBlockUnaligned, kD3dErrNotAvailable));
    }
    if (!cpu) {
        auto need = volume ? D3D12_FORMAT_SUPPORT1_TEXTURE3D
                           : (cube ? D3D12_FORMAT_SUPPORT1_TEXTURECUBE
                                   : D3D12_FORMAT_SUPPORT1_TEXTURE2D);
        if (!surface) {
            need |= D3D12_FORMAT_SUPPORT1_SHADER_LOAD;
        }
        bool supported = format_supports(format->view, need);
        if (rt) {
            auto target = D3D12_FORMAT_SUPPORT1_RENDER_TARGET;
            if (samples > 1) {
                target |= D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RENDERTARGET;
            }
            supported = supported && format_supports(format->target, target);
        }
        if (ds) {
            supported = supported &&
                        format_supports(format->target,
                                        D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL);
        }
        if (!supported) {
            return std::unexpected(
                refuse(refusal::kFormatAdapter, kD3dErrNotAvailable));
        }
        if (samples > 1 &&
            quality_levels(format->target, samples) <= desc.quality) {
            return std::unexpected(
                refuse(refusal::kMultisampleAdapter, kD3dErrNotAvailable));
        }
    }
    std::unique_ptr<Texture> texture;
    try {
        texture.reset(new Texture(*this, desc, *format, levels, samples));
        texture->cpu_only_ = cpu;
        texture->target_ = rt || ds;
        texture->has_shadow_ = !cpu && desc.pool == Pool::managed &&
                               !policy_.managed_textures_without_copy;
        if (cpu || texture->has_shadow_) {
            texture->cpu_offsets_.resize(texture->subresource_count());
            std::uint64_t total = 0;
            for (std::uint32_t face = 0; face < texture->faces_; ++face) {
                for (std::uint32_t level = 0; level < levels; ++level) {
                    texture->cpu_offsets_[texture->subresource(level, face)] =
                        total;
                    total += level_bytes(*format, texture->level_width(level),
                                         texture->level_height(level),
                                         texture->level_depth(level));
                }
            }
            if (!cpu_bytes_fit(total)) {
                // More than the process can hold (2^32 would allocate 0 bytes
                // in Win32): refused before any allocation.
                return std::unexpected(refuse(refusal::kSize, E_OUTOFMEMORY));
            }
            texture->cpu_ =
                std::make_unique<std::byte[]>(static_cast<std::size_t>(total));
            texture->cpu_bytes_ = total;
            ledger_.add(cpu ? Mapping::system : Mapping::shadow, total);
        }
    } catch (const std::bad_alloc&) {
        return std::unexpected(
            refuse(refusal::kDevice, E_OUTOFMEMORY, E_OUTOFMEMORY));
    }
    if (!cpu) {
        if (texture->target_ && policy_.defer_targets) {
            ++stats_.targets_deferred;
        } else if (auto created = create_texture_resource(*texture); !created) {
            return std::unexpected(created.error());
        }
    }
    ++stats_.textures_created;
    if (desc.pool == Pool::default_pool && !desc.device_owned) {
        ++live_default_;
        texture->counted_ = true;
    }
    return texture;
}

ResResult<void> ResourceManager::create_texture_resource(Texture& texture) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    const auto desc = texture.resource_desc();
    const HRESULT hr = core_->device()->CreateCommittedResource(
        &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
        nullptr, IID_PPV_ARGS(&texture.resource_));
    if (FAILED(hr)) {
        return std::unexpected(
            refuse(refusal::kDevice, kD3dErrOutOfVideoMemory, hr));
    }
    const auto info = core_->device()->GetResourceAllocationInfo(0, 1, &desc);
    texture.video_bytes_ = info.SizeInBytes;
    add_video(texture.video_bytes_);
    if (texture.target_) {
        ++stats_.targets_materialised;
    }
    return {};
}

ResResult<void> ResourceManager::materialise(Texture& texture) {
    if (texture.cpu_only_ || texture.resource_) {
        return {};
    }
    return create_texture_resource(texture);
}

ResResult<std::unique_ptr<Buffer>>
ResourceManager::create_buffer(const BufferDesc& desc) {
    const bool dynamic = (desc.usage & d3dusage::kDynamic) != 0;
    const bool cpu =
        desc.pool == Pool::system_memory || desc.pool == Pool::scratch;
    if (desc.bytes == 0) {
        return std::unexpected(refuse(refusal::kSize, kD3dErrInvalidCall));
    }
    if (desc.format != 0 && index_format(desc.format) == DXGI_FORMAT_UNKNOWN) {
        return std::unexpected(
            refuse(refusal::kFormatUnknown, kD3dErrInvalidCall));
    }
    if ((dynamic && desc.pool == Pool::managed) ||
        (desc.usage & (d3dusage::kRenderTarget | d3dusage::kDepthStencil)) !=
            0) {
        return std::unexpected(refuse(refusal::kPoolUsage, kD3dErrInvalidCall));
    }
    const auto storage = cpu       ? Buffer::Storage::cpu
                         : dynamic ? Buffer::Storage::dynamic
                                   : Buffer::Storage::gpu;
    std::unique_ptr<Buffer> buffer;
    try {
        buffer.reset(new Buffer(*this, desc, storage));
        buffer->has_shadow_ =
            storage == Buffer::Storage::gpu && desc.pool == Pool::managed;
        if (cpu || buffer->has_shadow_) {
            buffer->cpu_ = std::make_unique<std::byte[]>(desc.bytes);
            ledger_.add(cpu ? Mapping::system : Mapping::shadow, desc.bytes);
        }
    } catch (const std::bad_alloc&) {
        return std::unexpected(
            refuse(refusal::kDevice, E_OUTOFMEMORY, E_OUTOFMEMORY));
    }
    if (storage == Buffer::Storage::dynamic) {
        auto block = pool_allocate(desc.bytes);
        if (!block) {
            return std::unexpected(block.error());
        }
        buffer->block_ = *block;
        buffer->has_block_ = true;
        buffer->front_follow(); // its first lock need not wait
    } else if (storage == Buffer::Storage::gpu) {
        const HRESULT hr = committed_buffer(
            core_->device(), D3D12_HEAP_TYPE_DEFAULT, desc.bytes,
            D3D12_RESOURCE_STATE_COMMON, buffer->resource_);
        if (FAILED(hr)) {
            return std::unexpected(
                refuse(refusal::kDevice, kD3dErrOutOfVideoMemory, hr));
        }
        buffer->gpu_ = buffer->resource_->GetGPUVirtualAddress();
        const auto rd = buffer_desc(desc.bytes);
        buffer->video_bytes_ =
            core_->device()->GetResourceAllocationInfo(0, 1, &rd).SizeInBytes;
        add_video(buffer->video_bytes_);
    }
    ++stats_.buffers_created;
    if (desc.pool == Pool::default_pool && !desc.device_owned) {
        ++live_default_;
        buffer->counted_ = true;
    }
    return buffer;
}

void ResourceManager::queue_transitions(
    ID3D12Resource* resource, const std::vector<Transition>& transitions) {
    for (const auto& t : transitions) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = resource;
        barrier.Transition.Subresource = t.subresource;
        barrier.Transition.StateBefore = t.before;
        barrier.Transition.StateAfter = t.after;
        barriers_.push_back(barrier);
        ++stats_.barriers;
    }
}

ResResult<void> ResourceManager::require(Texture& texture,
                                         std::uint32_t subresource,
                                         D3D12_RESOURCE_STATES state) {
    if (texture.cpu_only_) {
        return {};
    }
    if (auto created = materialise(texture); !created) {
        return created;
    }
    scratch_transitions_.clear();
    texture.states_.require(subresource, state, epoch_, scratch_transitions_);
    queue_transitions(texture.resource_.Get(), scratch_transitions_);
    if (writes(state)) {
        if (subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
            std::fill(texture.written_.begin(), texture.written_.end(),
                      std::uint8_t{1});
        } else if (subresource < texture.written_.size()) {
            texture.written_[subresource] = 1;
        }
    }
    return {};
}

void ResourceManager::require(Buffer& buffer, D3D12_RESOURCE_STATES state) {
    if (buffer.storage_ != Buffer::Storage::gpu) {
        return;
    }
    scratch_transitions_.clear();
    buffer.states_.require(0, state, epoch_, scratch_transitions_);
    queue_transitions(buffer.resource_.Get(), scratch_transitions_);
    if (writes(state)) {
        buffer.written_ = true;
    }
}

void ResourceManager::flush_barriers() {
    if (barriers_.empty()) {
        return;
    }
    if (auto* list = port_->list(); list != nullptr) {
        list->ResourceBarrier(static_cast<UINT>(barriers_.size()),
                              barriers_.data());
        barriers_.clear();
    }
}

ResResult<ID3D12GraphicsCommandList*> ResourceManager::open_list() {
    auto* list = port_->list();
    if (list == nullptr) {
        const HRESULT removed = core_->device()->GetDeviceRemovedReason();
        return std::unexpected(refuse(refusal::kDevice, kD3dErrInvalidCall,
                                      FAILED(removed) ? removed : E_FAIL));
    }
    flush_barriers();
    return list;
}

ResResult<d3d12core::UploadSpan>
ResourceManager::transit_alloc(std::uint64_t size, std::uint64_t alignment) {
    transit_->retire(core_->completed());
    if (auto span = transit_->allocate(size, alignment)) {
        return *span;
    }
    if (!transit_->logic().fence_to_wait(size, alignment)) {
        // Only copies not yet submitted hold the room: submit them.
        auto fence = submit();
        if (!fence) {
            return std::unexpected(device_error(fence.error()));
        }
        ++stats_.transit_submits;
    }
    auto span = transit_->allocate_waiting(*core_, size, alignment);
    if (!span) {
        return std::unexpected(device_error(span.error()));
    }
    return *span;
}

ResResult<void> ResourceManager::upload(Texture& texture,
                                        std::uint32_t subresource,
                                        const Box& box, const std::byte* src,
                                        std::uint32_t pitch,
                                        std::uint64_t slice_pitch) {
    if (auto created = materialise(texture); !created) {
        return created;
    }
    const auto& format = *texture.format_;
    const auto level = subresource % texture.levels_;
    const auto region = copy_region(
        core_->device(), texture.resource_.Get(), subresource, format, box,
        texture.level_width(level), texture.level_height(level));
    const auto chunk = transit_->logic().capacity() / 4;
    if (region.pitch > chunk) {
        return std::unexpected(
            refuse(refusal::kTransitRow, kD3dErrOutOfVideoMemory));
    }
    const auto per_chunk = static_cast<std::uint32_t>(std::min<std::uint64_t>(
        std::max<std::uint64_t>(chunk / region.pitch, 1), region.rows));
    const std::uint32_t block = format.block;
    for (std::uint32_t z = box.front; z < box.back; ++z) {
        const std::byte* slice = src + at((z - box.front) * slice_pitch);
        for (std::uint32_t first = 0; first < region.rows; first += per_chunk) {
            const auto rows = std::min(per_chunk, region.rows - first);
            auto span =
                transit_alloc(std::uint64_t{region.pitch} * rows, kPlacement);
            if (!span) {
                return std::unexpected(span.error());
            }
            for (std::uint32_t r = 0; r < rows; ++r) {
                std::memcpy(span->cpu + std::size_t{r} * region.pitch,
                            slice + std::size_t{first + r} * pitch,
                            region.row_bytes);
            }
            const auto top = box.top + first * block;
            const bool last = first + rows == region.rows;
            const auto height = last ? region.phys_height - top : rows * block;
            if (auto ready = require(texture, subresource,
                                     D3D12_RESOURCE_STATE_COPY_DEST);
                !ready) {
                return ready;
            }
            const auto list = open_list();
            if (!list) {
                return std::unexpected(list.error());
            }
            D3D12_TEXTURE_COPY_LOCATION dst{};
            dst.pResource = texture.resource_.Get();
            dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dst.SubresourceIndex = subresource;
            D3D12_TEXTURE_COPY_LOCATION from{};
            from.pResource = transit_->resource();
            from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            from.PlacedFootprint.Offset = span->offset;
            from.PlacedFootprint.Footprint.Format = region.format;
            from.PlacedFootprint.Footprint.Width = region.width;
            from.PlacedFootprint.Footprint.Height = height;
            from.PlacedFootprint.Footprint.Depth = 1;
            from.PlacedFootprint.Footprint.RowPitch = region.pitch;
            (*list)->CopyTextureRegion(&dst, box.left, top, z, &from, nullptr);
            ++stats_.upload_copies;
            stats_.upload_bytes += std::uint64_t{region.row_bytes} * rows;
        }
    }
    ++stats_.uploads;
    return {};
}

ResResult<void> ResourceManager::write(Texture& texture,
                                       std::uint32_t subresource,
                                       const Box& box, const std::byte* src,
                                       std::uint32_t pitch,
                                       std::uint64_t slice_pitch) {
    if (texture.cpu_only_ || texture.has_shadow_ ||
        texture.desc_.pool != Pool::default_pool) {
        return std::unexpected(refuse(refusal::kPoolUsage, kD3dErrInvalidCall));
    }
    if (subresource >= texture.subresource_count()) {
        return std::unexpected(
            refuse(refusal::kLockBounds, kD3dErrInvalidCall));
    }
    const auto level = subresource % texture.levels_;
    if (check_box(*texture.format_, box, texture.level_width(level),
                  texture.level_height(level),
                  texture.level_depth(level)) != BoxCheck::ok) {
        return std::unexpected(
            refuse(refusal::kLockBounds, kD3dErrInvalidCall));
    }
    return upload(texture, subresource, box, src, pitch, slice_pitch);
}

ResResult<void> ResourceManager::upload(Buffer& buffer, std::uint32_t offset,
                                        std::uint32_t size,
                                        const std::byte* src) {
    const auto chunk = transit_->logic().capacity() / 4;
    for (std::uint64_t done = 0; done < size;) {
        const auto bytes = std::min<std::uint64_t>(chunk, size - done);
        auto span = transit_alloc(bytes, 16);
        if (!span) {
            return std::unexpected(span.error());
        }
        std::memcpy(span->cpu, src + at(done), at(bytes));
        require(buffer, D3D12_RESOURCE_STATE_COPY_DEST);
        const auto list = open_list();
        if (!list) {
            return std::unexpected(list.error());
        }
        (*list)->CopyBufferRegion(buffer.resource_.Get(), offset + done,
                                  transit_->resource(), span->offset, bytes);
        ++stats_.upload_copies;
        stats_.upload_bytes += bytes;
        done += bytes;
    }
    buffer.written_ = true;
    ++stats_.uploads;
    return {};
}

ResResult<void> ResourceManager::wait_fence(std::uint64_t fence) {
    if (fence > core_->last_signal()) {
        auto submitted = submit();
        if (!submitted) {
            return std::unexpected(device_error(submitted.error()));
        }
    }
    if (auto waited = core_->wait(fence); !waited) {
        return std::unexpected(device_error(waited.error()));
    }
    retire();
    return {};
}

void ResourceManager::note_readback(const ReadbackSite& site,
                                    std::uint64_t wait_us) {
    constexpr std::size_t kSites = 64;
    stats_.readback_wait_us += wait_us;
    for (auto& known : readback_sites_) {
        if (known.texture == site.texture && known.width == site.width &&
            known.height == site.height && known.format == site.format &&
            known.usage == site.usage && known.pool == site.pool) {
            ++known.count;
            known.wait_us += wait_us;
            return;
        }
    }
    if (readback_sites_.size() < kSites) {
        readback_sites_.push_back(site);
        readback_sites_.back().count = 1;
        readback_sites_.back().wait_us = wait_us;
    }
}

ResResult<void> ResourceManager::read_back(Texture& texture,
                                           std::uint32_t subresource,
                                           const Box& box, std::byte* out,
                                           std::uint32_t pitch,
                                           std::uint64_t slice_pitch) {
    const auto& format = *texture.format_;
    const auto rows_total = units(format, box.bottom) - box.top / format.block;
    const auto row_bytes =
        (units(format, box.right) - box.left / format.block) *
        format.unit_bytes;
    if (texture.cpu_ != nullptr) {
        const auto level = subresource % texture.levels_;
        const auto level_pitch = lock_pitch(format, texture.level_width(level));
        const auto level_slice = texture.level_slice_pitch(level);
        const std::byte* base =
            texture.cpu_.get() +
            at(texture.cpu_offsets_[subresource] +
               box_offset(format, box, level_pitch, level_slice));
        for (std::uint32_t z = 0; z < box.back - box.front; ++z) {
            for (std::uint32_t r = 0; r < rows_total; ++r) {
                std::memcpy(out + at(z * slice_pitch) + std::size_t{r} * pitch,
                            base + at(z * level_slice) +
                                std::size_t{r} * level_pitch,
                            row_bytes);
            }
        }
        return {};
    }
    if (!texture.resource_) {
        for (std::uint32_t z = 0; z < box.back - box.front; ++z) {
            for (std::uint32_t r = 0; r < rows_total; ++r) {
                std::memset(out + at(z * slice_pitch) + std::size_t{r} * pitch,
                            0, row_bytes);
            }
        }
        return {};
    }
    const auto level = subresource % texture.levels_;
    const auto region = copy_region(
        core_->device(), texture.resource_.Get(), subresource, format, box,
        texture.level_width(level), texture.level_height(level));
    const auto slices = box.back - box.front;
    const auto slice_stride = d3d12core::align_up(
        std::uint64_t{region.pitch} * region.rows, kPlacement);
    if (!cpu_bytes_fit(slice_stride * slices)) {
        // The read-back buffer is mapped in the process.
        return std::unexpected(refuse(refusal::kSize, kD3dErrInvalidCall));
    }
    ComPtr<ID3D12Resource> readback;
    HRESULT hr = committed_buffer(core_->device(), D3D12_HEAP_TYPE_READBACK,
                                  slice_stride * slices,
                                  D3D12_RESOURCE_STATE_COPY_DEST, readback);
    if (FAILED(hr)) {
        return std::unexpected(
            refuse(refusal::kDevice, kD3dErrOutOfVideoMemory, hr));
    }
    if (auto ready =
            require(texture, subresource, D3D12_RESOURCE_STATE_COPY_SOURCE);
        !ready) {
        return ready;
    }
    const auto list = open_list();
    if (!list) {
        return std::unexpected(list.error());
    }
    const auto height = region.phys_height - box.top;
    for (std::uint32_t z = 0; z < slices; ++z) {
        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource = readback.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Offset = z * slice_stride;
        dst.PlacedFootprint.Footprint.Format = region.format;
        dst.PlacedFootprint.Footprint.Width = region.width;
        dst.PlacedFootprint.Footprint.Height = height;
        dst.PlacedFootprint.Footprint.Depth = 1;
        dst.PlacedFootprint.Footprint.RowPitch = region.pitch;
        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource = texture.resource_.Get();
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src.SubresourceIndex = subresource;
        D3D12_BOX from{box.left,         box.top,
                       box.front + z,    box.left + region.width,
                       box.top + height, box.front + z + 1};
        (*list)->CopyTextureRegion(&dst, 0, 0, 0, &src, &from);
    }
    const auto start = microseconds();
    auto fence = submit();
    if (!fence) {
        return std::unexpected(device_error(fence.error()));
    }
    if (auto waited = wait_fence(*fence); !waited) {
        return waited;
    }
    note_readback({true, box.right - box.left, box.bottom - box.top,
                   texture.desc_.format, texture.desc_.usage,
                   static_cast<std::uint32_t>(texture.desc_.pool)},
                  microseconds() - start);
    void* mapped = nullptr;
    const D3D12_RANGE whole{0, static_cast<SIZE_T>(slice_stride * slices)};
    hr = readback->Map(0, &whole, &mapped);
    if (FAILED(hr)) {
        return std::unexpected(
            refuse(refusal::kDevice, kD3dErrInvalidCall, hr));
    }
    ledger_.add(Mapping::readback, slice_stride * slices);
    const auto* bytes = static_cast<const std::byte*>(mapped);
    for (std::uint32_t z = 0; z < slices; ++z) {
        for (std::uint32_t r = 0; r < region.rows; ++r) {
            std::memcpy(out + at(z * slice_pitch) + std::size_t{r} * pitch,
                        bytes + at(z * slice_stride) +
                            std::size_t{r} * region.pitch,
                        region.row_bytes);
        }
    }
    const D3D12_RANGE nothing{0, 0};
    readback->Unmap(0, &nothing);
    ledger_.remove(Mapping::readback, slice_stride * slices);
    ++stats_.readbacks;
    stats_.readback_bytes +=
        std::uint64_t{region.row_bytes} * region.rows * slices;
    return {};
}

ResResult<void> ResourceManager::read_back(Buffer& buffer, std::uint32_t offset,
                                           std::uint32_t size, std::byte* out) {
    if (offset > buffer.desc_.bytes || size > buffer.desc_.bytes - offset) {
        return std::unexpected(
            refuse(refusal::kLockBounds, kD3dErrInvalidCall));
    }
    if (buffer.cpu_ != nullptr) {
        std::memcpy(out, buffer.cpu_.get() + offset, size);
        return {};
    }
    if (buffer.storage_ == Buffer::Storage::dynamic) {
        std::memcpy(out, pool_cpu(buffer.block_) + offset, size);
        return {};
    }
    ComPtr<ID3D12Resource> readback;
    HRESULT hr =
        committed_buffer(core_->device(), D3D12_HEAP_TYPE_READBACK, size,
                         D3D12_RESOURCE_STATE_COPY_DEST, readback);
    if (FAILED(hr)) {
        return std::unexpected(
            refuse(refusal::kDevice, kD3dErrOutOfVideoMemory, hr));
    }
    require(buffer, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const auto list = open_list();
    if (!list) {
        return std::unexpected(list.error());
    }
    (*list)->CopyBufferRegion(readback.Get(), 0, buffer.resource_.Get(), offset,
                              size);
    const auto start = microseconds();
    auto fence = submit();
    if (!fence) {
        return std::unexpected(device_error(fence.error()));
    }
    if (auto waited = wait_fence(*fence); !waited) {
        return waited;
    }
    note_readback({false, size, 1, buffer.desc_.format, buffer.desc_.usage,
                   static_cast<std::uint32_t>(buffer.desc_.pool)},
                  microseconds() - start);
    void* mapped = nullptr;
    const D3D12_RANGE whole{0, size};
    hr = readback->Map(0, &whole, &mapped);
    if (FAILED(hr)) {
        return std::unexpected(
            refuse(refusal::kDevice, kD3dErrInvalidCall, hr));
    }
    ledger_.add(Mapping::readback, size);
    std::memcpy(out, mapped, size);
    const D3D12_RANGE nothing{0, 0};
    readback->Unmap(0, &nothing);
    ledger_.remove(Mapping::readback, size);
    ++stats_.readbacks;
    stats_.readback_bytes += size;
    return {};
}

CoreResult<std::uint64_t> ResourceManager::submit() {
    flush_barriers();
    auto fence = port_->submit();
    if (fence) {
        on_submitted(*fence);
    }
    return fence;
}

void ResourceManager::on_submitted(std::uint64_t fence) {
    transit_->close(fence);
    ++epoch_;
    retire();
}

void ResourceManager::retire() {
    const auto completed = core_->completed();
    std::erase_if(deferred_,
                  [&](const Deferred& d) { return d.fence <= completed; });
    transit_->retire(completed);
    const std::lock_guard lock(pool_mutex_);
    pool_.retire(completed);
    list_pages();
}

// Under pool_mutex_, by either thread: only the page of the answer is written,
// that no block published yet names.
HRESULT ResourceManager::create_page(const BlockPool::Answer& answer) {
    if (answer.block.page >= pages_.size()) {
        return E_OUTOFMEMORY; // never grown: the other thread reads it
    }
    PoolPage page;
    page.bytes = answer.page_bytes;
    HRESULT hr =
        committed_buffer(core_->device(), D3D12_HEAP_TYPE_UPLOAD, page.bytes,
                         D3D12_RESOURCE_STATE_GENERIC_READ, page.resource);
    void* mapped = nullptr;
    if (SUCCEEDED(hr)) {
        const D3D12_RANGE nothing{0, 0};
        hr = page.resource->Map(0, &nothing, &mapped);
    }
    if (FAILED(hr)) {
        return hr;
    }
    page.mapped = static_cast<std::byte*>(mapped);
    page.gpu = page.resource->GetGPUVirtualAddress();
    pages_[answer.block.page] = std::move(page);
    pages_unlisted_ += static_cast<std::int64_t>(answer.page_bytes);
    return S_OK;
}

// The ledger belongs to the rendering thread.
void ResourceManager::list_pages() {
    const auto bytes = std::exchange(pages_unlisted_, 0);
    if (bytes > 0) {
        ledger_.add(Mapping::pool, static_cast<std::uint64_t>(bytes));
    } else if (bytes < 0) {
        ledger_.remove(Mapping::pool, static_cast<std::uint64_t>(-bytes));
    }
}

ResResult<PoolBlock> ResourceManager::pool_allocate(std::uint64_t bytes) {
    const std::lock_guard lock(pool_mutex_);
    for (int attempt = 0; attempt < 64; ++attempt) {
        const auto answer = pool_.allocate(bytes, core_->completed());
        destroy_empty_pages();
        list_pages();
        switch (answer.outcome) {
        case BlockPool::Outcome::block:
            return answer.block;
        case BlockPool::Outcome::new_page: {
            if (const HRESULT hr = create_page(answer); FAILED(hr)) {
                pool_.page_created(answer.block.page, false);
                return std::unexpected(refuse(refusal::kPoolExhausted,
                                              kD3dErrOutOfVideoMemory, hr));
            }
            list_pages();
            pool_.page_created(answer.block.page, true);
            return answer.block;
        }
        case BlockPool::Outcome::wait:
            ++stats_.pool_waits;
            if (auto waited = wait_fence(answer.wait_fence); !waited) {
                return std::unexpected(waited.error());
            }
            continue;
        case BlockPool::Outcome::refuse:
            break;
        }
        break;
    }
    return std::unexpected(
        refuse(refusal::kPoolExhausted, kD3dErrOutOfVideoMemory));
}

void ResourceManager::pool_release(const PoolBlock& block,
                                   std::uint64_t fence) {
    const std::lock_guard lock(pool_mutex_);
    pool_.release(block, fence);
}

std::byte* ResourceManager::pool_cpu(const PoolBlock& block) const {
    return pages_[block.page].mapped + block.offset;
}

D3D12_GPU_VIRTUAL_ADDRESS
ResourceManager::pool_gpu(const PoolBlock& block) const {
    return pages_[block.page].gpu + block.offset;
}

ID3D12Resource* ResourceManager::pool_resource(const PoolBlock& block) const {
    return pages_[block.page].resource.Get();
}

void ResourceManager::destroy_empty_pages() {
    const std::lock_guard lock(pool_mutex_);
    for (const auto page : pool_.take_empty_pages()) {
        if (page >= pages_.size() || !pages_[page].resource) {
            continue;
        }
        auto& p = pages_[page];
        p.resource->Unmap(0, nullptr);
        pages_unlisted_ -= static_cast<std::int64_t>(p.bytes);
        p = PoolPage{};
    }
}

void ResourceManager::defer_release(ComPtr<ID3D12Resource> resource) {
    deferred_.push_back({std::move(resource), core_->pending()});
    ++stats_.deferred_releases;
}

void ResourceManager::add_video(std::uint64_t bytes) {
    stats_.video_bytes += bytes;
    stats_.video_peak = std::max(stats_.video_peak, stats_.video_bytes);
}

void ResourceManager::remove_video(std::uint64_t bytes) {
    stats_.video_bytes -= std::min(bytes, stats_.video_bytes);
}

ResResult<void> ResourceManager::reset() {
    if (live_default_ > 0) {
        return std::unexpected(
            refuse(refusal::kResetDefault, kD3dErrInvalidCall));
    }
    auto fence = submit();
    if (!fence) {
        return std::unexpected(device_error(fence.error()));
    }
    if (auto idle = core_->wait_idle(); !idle) {
        return std::unexpected(device_error(idle.error()));
    }
    retire();
    {
        const std::lock_guard lock(pool_mutex_);
        pool_.trim();
    }
    {
        const std::lock_guard lock(pool_mutex_);
        destroy_empty_pages();
        list_pages();
    }
    ++stats_.resets;
    return {};
}

} // namespace tdur::render::d3d9res
