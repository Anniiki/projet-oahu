// Logic of the D3D9 resources without a GPU: format table and
// layouts, lock boxes and flags, contents of a lock, dynamic buffer renames,
// D3D12 states of subresources, block pool of dynamic versions and reuse of
// its page numbers, bound on CPU memory, address ledger, refusal counts.
// Builds in Win32 and x64.

#include "tdur/render/d3d9res/res_format.hpp"
#include "tdur/render/d3d9res/res_logic.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string_view>
#include <vector>

namespace {

namespace res = tdur::render::d3d9res;
namespace core = tdur::render::d3d12core;
namespace fmt = res::d3dfmt;

int failures = 0;
int checks = 0;

void check(bool passed, std::string_view what) {
    ++checks;
    if (!passed) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

static_assert(res::kIdentityMapping ==
              D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING);
static_assert(res::component_mapping(res::kFromR, res::kFromG, res::kFromB,
                                     res::kForce1) ==
              D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_1,
                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_2,
                  D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1));
static_assert(res::component_mapping(res::kFromR, res::kFromR, res::kFromR,
                                     res::kForce0) ==
              D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
                  D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
                  D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0));
static_assert(fmt::kDxt1 == 0x31545844U);
static_assert(fmt::kDxt5 == 0x35545844U);

void formats() {
    const std::uint32_t plan[] = {
        fmt::kA8R8G8B8,      fmt::kX8R8G8B8, fmt::kR5G6B5,  fmt::kA1R5G5B5,
        fmt::kA4R4G4B4,      fmt::kL8,       fmt::kA8L8,    fmt::kA8,
        fmt::kDxt1,          fmt::kDxt2,     fmt::kDxt3,    fmt::kDxt4,
        fmt::kDxt5,          fmt::kR32F,     fmt::kG16R16F, fmt::kA16B16G16R16F,
        fmt::kA32B32G32R32F, fmt::kV8U8,     fmt::kD24S8,   fmt::kD16};
    std::size_t in_plan = 0;
    for (const auto& entry : res::format_table()) {
        check(res::format_entry(entry.d3d9) == &entry,
              "every table entry is found by its D3D9 code");
        check(entry.unit_bytes != 0 && entry.resource != DXGI_FORMAT_UNKNOWN &&
                  entry.view != DXGI_FORMAT_UNKNOWN,
              "every entry has a resource, a view and a size");
        check(entry.kind != res::FormatClass::block || entry.block == 4,
              "block formats have 4 x 4 blocks");
        check(entry.kind != res::FormatClass::depth ||
                  entry.target != DXGI_FORMAT_UNKNOWN,
              "depth formats have a depth view");
        in_plan += entry.plan ? 1 : 0;
        if (entry.plan) {
            check(std::find(std::begin(plan), std::end(plan), entry.d3d9) !=
                      std::end(plan),
                  "a plan entry is in the required list");
        }
    }
    check(in_plan == std::size(plan), "every required format is there");
    for (const auto code : plan) {
        check(res::format_entry(code) != nullptr &&
                  res::format_entry(code)->plan,
              "required format present and marked");
    }
    for (const std::uint32_t refused :
         {fmt::kIntz, fmt::kDf24, fmt::kNull, 20U, 41U, 70U, 82U, 0U}) {
        check(res::format_entry(refused) == nullptr,
              "INTZ, DF24, NULL, R8G8B8, P8, lockable depth refused");
    }
    const auto* x8 = res::format_entry(fmt::kX8R8G8B8);
    const auto* a8 = res::format_entry(fmt::kA8R8G8B8);
    check(x8->resource == a8->resource &&
              x8->resource == DXGI_FORMAT_B8G8R8A8_TYPELESS,
          "A8R8G8B8 and X8R8G8B8 share a typeless resource");
    check(x8->mapping == res::component_mapping(0, 1, 2, res::kForce1) &&
              x8->alpha_ignored,
          "X8R8G8B8 forces alpha to one");
    check(a8->view_srgb == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB &&
              a8->target_srgb == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
          "A8R8G8B8 has sRGB views");
    check(res::format_entry(fmt::kL8)->mapping ==
              res::component_mapping(0, 0, 0, res::kForce1),
          "L8 reads (L, L, L, 1)");
    check(res::format_entry(fmt::kA8L8)->mapping ==
              res::component_mapping(0, 0, 0, 1),
          "A8L8 reads (L, L, L, A)");
    check(
        res::format_entry(fmt::kR32F)->mapping ==
            res::component_mapping(0, res::kForce1, res::kForce1, res::kForce1),
        "R32F reads (R, 1, 1, 1)");
    check(res::format_entry(fmt::kV8U8)->view == DXGI_FORMAT_R8G8_SNORM,
          "V8U8 is signed");
    check(res::format_entry(fmt::kDxt1)->view_srgb ==
              DXGI_FORMAT_BC1_UNORM_SRGB,
          "DXT1 has an sRGB view");
    check(res::format_entry(fmt::kDxt1)->target == DXGI_FORMAT_UNKNOWN,
          "DXT1 is no render target");
    const auto* d24 = res::format_entry(fmt::kD24S8);
    check(d24->resource == DXGI_FORMAT_R24G8_TYPELESS &&
              d24->view == DXGI_FORMAT_R24_UNORM_X8_TYPELESS &&
              d24->target == DXGI_FORMAT_D24_UNORM_S8_UINT,
          "D24S8 typeless, sampled and as depth");
    check(res::format_entry(fmt::kA2R10G10B10)->target == DXGI_FORMAT_UNKNOWN,
          "A2R10G10B10 is no render target (swapped channels)");
    check(res::index_format(fmt::kIndex16) == DXGI_FORMAT_R16_UINT &&
              res::index_format(fmt::kIndex32) == DXGI_FORMAT_R32_UINT &&
              res::index_format(fmt::kA8R8G8B8) == DXGI_FORMAT_UNKNOWN,
          "index formats");
}

void layouts() {
    const auto& dxt1 = *res::format_entry(fmt::kDxt1);
    const auto& dxt5 = *res::format_entry(fmt::kDxt5);
    const auto& argb = *res::format_entry(fmt::kA8R8G8B8);
    const auto& f128 = *res::format_entry(fmt::kA32B32G32R32F);
    check(res::lock_pitch(dxt1, 6) == 16 && res::lock_pitch(dxt1, 1) == 8 &&
              res::lock_pitch(dxt5, 2) == 16 &&
              res::lock_pitch(dxt5, 64) == 256,
          "pitch of block formats counts blocks");
    check(res::lock_pitch(argb, 37) == 148 && res::copy_pitch(argb, 37) == 256,
          "tight lock pitch, 256-byte copy pitch");
    check(res::lock_pitch(f128, 16) == 256 && res::copy_pitch(f128, 16) == 256,
          "aligned pitch unchanged");
    check(res::level_bytes(dxt1, 6, 6) == 32 &&
              res::level_bytes(dxt5, 10, 5) == 96 &&
              res::level_bytes(argb, 8, 8, 4) == 1024,
          "level sizes");
    check(res::full_mip_count(37, 19) == 6 && res::full_mip_count(1, 1) == 1 &&
              res::full_mip_count(6, 6) == 3 &&
              res::full_mip_count(8, 8, 4) == 4 &&
              res::full_mip_count(1024, 1) == 11,
          "full chain length");
    check(res::level_extent(37, 1) == 18 && res::level_extent(37, 5) == 1 &&
              res::level_extent(37, 9) == 1 && res::level_extent(6, 1) == 3,
          "level extents truncate and clamp to 1");
    using res::BoxCheck;
    check(res::check_box(dxt1, {0, 0, 0, 6, 6, 1}, 6, 6, 1) == BoxCheck::ok,
          "whole unaligned DXT level");
    check(res::check_box(dxt1, {4, 0, 0, 6, 4, 1}, 6, 6, 1) == BoxCheck::ok,
          "box reaching the edge of a DXT level");
    check(res::check_box(dxt1, {2, 0, 0, 6, 4, 1}, 6, 6, 1) ==
              BoxCheck::misaligned,
          "DXT box starting off a block");
    check(res::check_box(dxt1, {0, 0, 0, 5, 4, 1}, 6, 6, 1) ==
              BoxCheck::misaligned,
          "DXT box ending off a block and off the edge");
    check(res::check_box(dxt1, {0, 0, 0, 8, 4, 1}, 6, 6, 1) ==
              BoxCheck::out_of_bounds,
          "box beyond the level");
    check(res::check_box(argb, {3, 3, 0, 3, 5, 1}, 8, 8, 1) == BoxCheck::empty,
          "empty box");
    check(res::check_box(argb, {1, 2, 1, 7, 8, 3}, 8, 8, 4) == BoxCheck::ok,
          "volume box");
    check(res::check_box(argb, {1, 2, 3, 7, 8, 5}, 8, 8, 4) ==
              BoxCheck::out_of_bounds,
          "volume box beyond the depth");
    check(res::box_offset(argb, {2, 3, 1, 4, 4, 2}, 32, 256) == 256 + 96 + 8,
          "offset of a box");
    check(res::box_offset(dxt1, {4, 8, 0, 8, 12, 1}, 16, 0) == 2 * 16 + 8,
          "offset of a DXT box");
    check(res::sample_count(0, 0) == 1 && res::sample_count(0, 1) == 0 &&
              res::sample_count(1, 0) == 0 && res::sample_count(4, 0) == 4 &&
              res::sample_count(4, 2) == 4 && res::sample_count(17, 0) == 0,
          "multisample types");
}

void locks() {
    using namespace res::d3dlock;
    auto r = res::decode_lock_flags(kDiscard | kNoOverwrite, true);
    check(r.discard && !r.no_overwrite && !r.read_only,
          "DISCARD wins on a dynamic resource");
    r = res::decode_lock_flags(kDiscard, false);
    check(!r.discard && !r.no_overwrite && !r.read_only,
          "DISCARD ignored on a static resource");
    r = res::decode_lock_flags(kNoOverwrite, true);
    check(r.no_overwrite && !r.discard, "NOOVERWRITE on a dynamic resource");
    r = res::decode_lock_flags(kReadOnly | kDoNotWait | kNoDirtyUpdate, false);
    check(r.read_only && r.do_not_wait && r.no_dirty_update,
          "READONLY, DONOTWAIT and NO_DIRTY_UPDATE");
    r = res::decode_lock_flags(kReadOnly | kDiscard, true);
    check(r.discard && !r.read_only, "READONLY applies only alone");
    using res::LockFill;
    check(res::lock_fill(true, true, false) == LockFill::shadow &&
              res::lock_fill(false, false, false) == LockFill::zero &&
              res::lock_fill(false, false, true) == LockFill::zero &&
              res::lock_fill(false, true, true) == LockFill::undefined &&
              res::lock_fill(false, true, false) == LockFill::read_back,
          "contents a lock shows");
    using core::LockKind;
    using res::BufferLockAction;
    check(res::dynamic_lock_action(LockKind::discard, false) ==
                  BufferLockAction::in_place &&
              res::dynamic_lock_action(LockKind::discard, true) ==
                  BufferLockAction::rename &&
              res::dynamic_lock_action(LockKind::no_overwrite, true) ==
                  BufferLockAction::in_place &&
              res::dynamic_lock_action(LockKind::read_only, true) ==
                  BufferLockAction::in_place &&
              res::dynamic_lock_action(LockKind::none, true) ==
                  BufferLockAction::rename_copy &&
              res::dynamic_lock_action(LockKind::none, false) ==
                  BufferLockAction::in_place,
          "dynamic buffer lock table");
}

void states() {
    constexpr auto kAll = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    std::vector<res::Transition> out;
    res::SubresourceStates texture(3, false);
    texture.require(kAll, D3D12_RESOURCE_STATE_COPY_DEST, 1, out);
    check(out.size() == 1 && out[0].subresource == kAll &&
              out[0].before == D3D12_RESOURCE_STATE_COMMON &&
              out[0].after == D3D12_RESOURCE_STATE_COPY_DEST,
          "texture: one barrier for every subresource");
    out.clear();
    texture.require(1, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, 7, out);
    check(out.size() == 1 && out[0].subresource == 1,
          "texture: one subresource");
    out.clear();
    texture.require(kAll, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, 9, out);
    check(out.size() == 2 && out[0].subresource == 0 &&
              out[1].subresource == 2 &&
              out[0].before == D3D12_RESOURCE_STATE_COPY_DEST,
          "texture: only the subresources that differ");
    out.clear();
    texture.require(kAll, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, 10, out);
    check(out.empty() && texture.promotions() == 0,
          "texture: no barrier when already there, never promoted");
    check(texture.state(2, 99) == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
          "texture state kept across epochs");

    res::SubresourceStates buffer(1, true);
    buffer.require(0, D3D12_RESOURCE_STATE_COPY_DEST, 1, out);
    check(out.empty() && buffer.promotions() == 1,
          "buffer: first use promoted from COMMON");
    buffer.require(0, D3D12_RESOURCE_STATE_GENERIC_READ, 1, out);
    check(out.size() == 1 && out[0].before == D3D12_RESOURCE_STATE_COPY_DEST &&
              out[0].after == D3D12_RESOURCE_STATE_GENERIC_READ,
          "buffer: explicit barrier after promotion");
    out.clear();
    check(buffer.state(0, 2) == D3D12_RESOURCE_STATE_COMMON,
          "buffer decays to COMMON in the next epoch");
    buffer.require(0, D3D12_RESOURCE_STATE_COPY_DEST, 2, out);
    check(out.empty() && buffer.promotions() == 2,
          "buffer: promoted again in the next epoch");
    check(res::writes(D3D12_RESOURCE_STATE_COPY_DEST) &&
              res::writes(D3D12_RESOURCE_STATE_RENDER_TARGET) &&
              res::writes(D3D12_RESOURCE_STATE_DEPTH_WRITE) &&
              !res::writes(D3D12_RESOURCE_STATE_GENERIC_READ) &&
              !res::writes(D3D12_RESOURCE_STATE_COPY_SOURCE),
          "write states");
}

void pool() {
    res::BlockPool::Config config;
    config.budget = 4ULL << 20;
    config.page_bytes = 1U << 20;
    config.min_block = 256;
    config.max_paged_block = 64U << 10;
    res::BlockPool pool(config);
    using Outcome = res::BlockPool::Outcome;

    auto a = pool.allocate(100, 0);
    check(a.outcome == Outcome::new_page && a.block.page == 0 &&
              a.block.offset == 0 && a.block.size_class == 0 &&
              a.page_bytes == (1U << 20),
          "first block opens a page");
    pool.page_created(0, true);
    auto a2 = pool.allocate(256, 0);
    check(a2.outcome == Outcome::block && a2.block.page == 0 &&
              a2.block.offset != 0 && a2.block.offset % 256 == 0,
          "second block of the class from the same page");
    auto b = pool.allocate(300, 0);
    check(b.outcome == Outcome::new_page && b.block.page == 1 &&
              b.block.size_class == 1 && pool.class_bytes(1) == 512,
          "next class, next page");
    pool.page_created(1, true);
    auto c = pool.allocate(100U << 10, 0);
    check(c.outcome == Outcome::new_page && c.page_bytes == (128U << 10),
          "large class takes a page of its own size");
    pool.page_created(c.block.page, true);
    check(pool.bytes_in_pages() == (2U << 20) + (128U << 10) &&
              pool.live_pages() == 3 && pool.blocks_in_use() == 4,
          "pages and blocks counted");

    pool.release(c.block, 5);
    auto w = pool.allocate(2U << 20, 0);
    check(w.outcome == Outcome::wait && w.wait_fence == 5,
          "over budget: wait for the oldest pending block");
    auto d = pool.allocate(2U << 20, 5);
    check(d.outcome == Outcome::new_page && d.page_bytes == (2U << 20),
          "after the fence the empty page leaves the budget");
    pool.page_created(d.block.page, true);
    const auto empty = pool.take_empty_pages();
    check(empty.size() == 1 && empty[0] == c.block.page,
          "the emptied page is handed over");
    check(pool.bytes_in_pages() == (4U << 20), "budget reached exactly");
    check(pool.allocate(4U << 20, 5).outcome == Outcome::refuse,
          "over budget with nothing pending: refused");
    check(pool.allocate(2ULL << 30, 5).outcome == Outcome::refuse &&
              pool.allocate(0, 5).outcome == Outcome::refuse,
          "beyond the largest class or empty: refused");

    pool.release(a2.block, 7);
    pool.retire(6);
    check(pool.pending() == 1, "block kept while its fence is pending");
    pool.retire(7);
    auto again = pool.allocate(200, 7);
    check(again.outcome == Outcome::block && again.block.page == 0 &&
              again.block.offset == a2.block.offset,
          "released block reused after its fence");

    res::BlockPool tiny(config);
    auto e = tiny.allocate(1000, 0);
    tiny.page_created(e.block.page, false);
    check(tiny.bytes_in_pages() == 0 && tiny.live_pages() == 0 &&
              tiny.blocks_in_use() == 0,
          "a page that could not be created is forgotten");
    auto f = tiny.allocate(1000, 0);
    check(f.outcome == Outcome::new_page && f.block.page == e.block.page &&
              tiny.page_slots() == 1,
          "the number of a page that could not be created is reused");
    tiny.page_created(f.block.page, true);
    tiny.release(f.block, 1);
    tiny.retire(1);
    tiny.trim();
    const auto trimmed = tiny.take_empty_pages();
    check(trimmed.size() == 1 && trimmed[0] == f.block.page &&
              tiny.bytes_in_pages() == 0,
          "trim hands over every free page");

    // Long session: pages dropped under budget pressure and by trim, the
    // caller destroying each page handed over before its next allocate.
    res::BlockPool::Config one_page = config;
    one_page.budget = 1U << 20;
    res::BlockPool cycle(one_page);
    bool cycled = true;
    std::uint64_t fence = 0;
    for (int i = 0; i < 1000; ++i) {
        // Two classes in turn: each new page evicts the other, now empty.
        const auto bytes = (i % 2 == 0) ? 100U : 300U;
        auto g = cycle.allocate(bytes, fence);
        const auto handed = cycle.take_empty_pages();
        cycled = cycled && g.outcome == Outcome::new_page &&
                 std::find(handed.begin(), handed.end(), g.block.page) ==
                     handed.end();
        cycle.page_created(g.block.page, true);
        cycle.release(g.block, ++fence);
        if (i % 100 == 99) {
            cycle.retire(fence);
            cycle.trim();
            (void)cycle.take_empty_pages();
        }
    }
    check(cycled, "1 000 pages, none given a number still to destroy");
    check(cycle.page_slots() <= 2 && cycle.live_pages() <= 1,
          "page numbers reused: two slots after 1 000 pages");
}

void process_bounds() {
    // Bytes of one level of a SCRATCH 16384 x 16384 A32B32G32R32F texture
    // and of a 2048 x 2048 x 1024 L8 volume: 2^32 each, 0 once cut to the
    // 32-bit std::size_t of the Win32 build.
    const auto* f128 = res::format_entry(fmt::kA32B32G32R32F);
    const auto* l8 = res::format_entry(fmt::kL8);
    check(f128 != nullptr && l8 != nullptr &&
              res::level_bytes(*f128, 16384, 16384) == (1ULL << 32) &&
              res::level_bytes(*l8, 2048, 2048, 1024) == (1ULL << 32),
          "level sizes beyond 32 bits computed in 64 bits");
    check(res::cpu_bytes_fit(res::kMaxCpuBytes) &&
              !res::cpu_bytes_fit(res::kMaxCpuBytes + 1),
          "CPU memory bounded by PTRDIFF_MAX");
    if constexpr (sizeof(void*) == 4) {
        check(res::kMaxCpuBytes == (1ULL << 31) - 1 &&
                  !res::cpu_bytes_fit(1ULL << 31) &&
                  !res::cpu_bytes_fit(1ULL << 32) &&
                  res::cpu_bytes_fit((1ULL << 31) - 1),
              "Win32: 2 GiB and beyond refused, never truncated");
    } else {
        check(res::cpu_bytes_fit(1ULL << 32) && res::cpu_bytes_fit(1ULL << 40),
              "x64: no practical bound");
    }
}

void ledger_and_refusals() {
    res::AddressLedger ledger;
    ledger.add(res::Mapping::transit, 1000);
    ledger.add(res::Mapping::scratch, 500);
    ledger.remove(res::Mapping::scratch, 500);
    ledger.add(res::Mapping::scratch, 200);
    check(ledger.total() == 1200 && ledger.peak_total() == 1500 &&
              ledger.peak(res::Mapping::scratch) == 500 &&
              ledger.current(res::Mapping::transit) == 1000,
          "ledger current and peaks");
    ledger.remove(res::Mapping::pool, 99);
    check(ledger.total() == 1200, "removing more than held is clamped");
    check(std::strcmp(res::mapping_name(res::Mapping::readback), "readback") ==
              0,
          "mapping names");

    res::RefusalCounts refusals;
    check(refusals.add(res::refusal::kLockDepth), "first refusal of a name");
    check(!refusals.add(res::refusal::kLockDepth), "second one is not new");
    refusals.add(res::refusal::kSize);
    check(refusals.count(res::refusal::kLockDepth) == 2 &&
              refusals.count(res::refusal::kFormatUnknown) == 0 &&
              refusals.total() == 3 && refusals.entries().size() == 2,
          "refusals counted by name");
}

} // namespace

int main() {
    formats();
    layouts();
    locks();
    states();
    pool();
    process_bounds();
    ledger_and_refusals();
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
