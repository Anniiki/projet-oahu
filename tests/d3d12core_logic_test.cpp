// Allocation and cache-key logic of the shared D3D12 core, without
// any GPU: upload ring, D3D9 dynamic buffer versions, constant shadow, keys
// and cache file of the pipeline cache. Builds in Win32 and x64.

#include "tdur/render/d3d12core/pso_key.hpp"
#include "tdur/render/d3d12core/ring.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace core = tdur::render::d3d12core;

std::size_t checks = 0;
std::size_t failures = 0;

void check(bool passed, std::string_view description) {
    ++checks;
    if (!passed) {
        ++failures;
        std::cerr << "FAIL: " << description << '\n';
    }
}

void ring_basics() {
    core::FencedRing ring(1024);
    check(!ring.allocate(0, 16), "ring refuses size 0");
    check(!ring.allocate(1025, 16), "ring refuses size above capacity");
    check(!ring.allocate(16, 24), "ring refuses alignment not a power of two");
    auto a = ring.allocate(100, 256);
    check(a && *a == 0, "first allocation at 0");
    auto b = ring.allocate(100, 256);
    check(b && *b == 256, "second allocation aligned to 256");
    check(ring.used() == 356, "used counts the alignment padding");
    check(ring.batch() == 0, "no batch closed yet");
    ring.close(1);
    ring.close(1);
    check(ring.batch() == 1, "a close without allocation adds no batch");
    check(!ring.allocate(600, 256), "600 bytes fit neither at the end nor "
                                    "before the tail");
    auto c = ring.allocate(400, 256);
    check(c && *c == 512 && ring.used() == 912, "third allocation at 512");
    ring.close(2);
    check(!ring.allocate(300, 256), "no room while fences 1 and 2 run");
    auto wait = ring.fence_to_wait(300, 256);
    check(wait && *wait == 1, "room after fence 1 (wraps to 0)");
    ring.retire(0);
    check(ring.used() == 912 && ring.closed_spans() == 2,
          "retire(0) frees nothing");
    ring.retire(1);
    check(ring.used() == 556 && ring.closed_spans() == 1,
          "retire(1) frees the first span");
    auto d = ring.allocate(300, 256);
    check(d && *d == 0 && ring.wraps() == 1,
          "allocation wraps to 0 once fence 1 retired");
    check(ring.used() == 968, "skipped tail of 112 bytes counts as used");
    check(!ring.allocate(300, 256), "no room before the span of fence 2");
    ring.retire(2);
    check(ring.used() == 412, "open allocation and its skipped tail survive "
                              "retire");
    check(!ring.allocate(500, 256), "500 bytes do not fit behind 512");
    auto e = ring.allocate(400, 256);
    check(e && *e == 512 && ring.used() == 1024,
          "after fence 2, room behind the open allocation");
    check(!ring.allocate(1, 1), "full ring refuses one byte");
    ring.close(3);
    ring.retire(3);
    check(ring.used() == 0, "everything retired");
    auto f = ring.allocate(1024, 256);
    check(f && *f == 0, "empty ring restarts at 0 for a full-size block");
    check(!ring.allocate(1, 1), "full ring refuses one byte again");
    check(!ring.fence_to_wait(1, 1), "no closed span to wait for");
}

// Random use against a model of the live spans: no live allocation overlaps
// another, each lies inside the ring and keeps its alignment.
void ring_random() {
    std::mt19937 random(1234567);
    core::FencedRing ring(64 * 1024);
    struct Live {
        std::uint64_t offset;
        std::uint64_t size;
        std::uint64_t fence; // 0 while open
    };
    std::vector<Live> live;
    std::uint64_t fence = 0;
    std::uint64_t completed = 0;
    bool ok = true;
    std::size_t refusals = 0;
    for (int step = 0; step < 200000; ++step) {
        const auto action = random() % 10;
        if (action < 6) {
            const std::uint64_t size = 1 + random() % 9000;
            const std::uint64_t alignment = std::uint64_t{1} << (random() % 9);
            const auto offset = ring.allocate(size, alignment);
            if (!offset) {
                ++refusals;
                const auto need = ring.fence_to_wait(size, alignment);
                if (need) {
                    ok = ok && *need > completed && *need <= fence;
                    completed = *need;
                    ring.retire(completed);
                    std::erase_if(live, [&](const Live& l) {
                        return l.fence != 0 && l.fence <= completed;
                    });
                    const auto again = ring.allocate(size, alignment);
                    ok = ok && again.has_value();
                    if (again) {
                        live.push_back({*again, size, 0});
                    }
                }
                continue;
            }
            ok = ok && *offset % alignment == 0 &&
                 *offset + size <= ring.capacity();
            for (const auto& l : live) {
                const bool apart =
                    *offset + size <= l.offset || l.offset + l.size <= *offset;
                ok = ok && apart;
            }
            live.push_back({*offset, size, 0});
        } else if (action < 8) {
            ++fence;
            ring.close(fence);
            for (auto& l : live) {
                if (l.fence == 0) {
                    l.fence = fence;
                }
            }
        } else if (fence > completed) {
            completed += 1 + random() % (fence - completed);
            ring.retire(completed);
            std::erase_if(live, [&](const Live& l) {
                return l.fence != 0 && l.fence <= completed;
            });
        }
        if (!ok) {
            break;
        }
    }
    check(ok, "200000 random steps: no overlap, bounds and alignment kept");
    check(refusals > 0 && ring.wraps() > 0,
          "random run exercised refusals and wraps");
}

void lock_kinds() {
    using core::LockKind;
    check(core::lock_kind_from_d3d9_flags(0, true) == LockKind::none,
          "no flag");
    check(core::lock_kind_from_d3d9_flags(core::kD3dLockDiscard, true) ==
              LockKind::discard,
          "DISCARD on a dynamic buffer");
    check(core::lock_kind_from_d3d9_flags(core::kD3dLockDiscard |
                                              core::kD3dLockNoOverwrite,
                                          true) == LockKind::discard,
          "DISCARD wins over NOOVERWRITE");
    check(core::lock_kind_from_d3d9_flags(core::kD3dLockNoOverwrite, true) ==
              LockKind::no_overwrite,
          "NOOVERWRITE on a dynamic buffer");
    check(core::lock_kind_from_d3d9_flags(core::kD3dLockDiscard, false) ==
              LockKind::none,
          "DISCARD ignored on a static buffer");
    check(core::lock_kind_from_d3d9_flags(core::kD3dLockReadOnly, false) ==
              LockKind::read_only,
          "READONLY");
    check(core::lock_kind_from_d3d9_flags(core::kD3dLockReadOnly |
                                              core::kD3dLockNoOverwrite,
                                          true) == LockKind::no_overwrite,
          "READONLY with NOOVERWRITE is NOOVERWRITE");
}

void dynamic_versions() {
    using core::LockAction;
    using core::LockKind;
    core::DynamicVersions v(3);
    auto d = v.lock(LockKind::discard, 0);
    check(d.action == LockAction::in_place && d.version == 0,
          "DISCARD on an idle buffer writes in place");
    v.mark_used(5);
    d = v.lock(LockKind::no_overwrite, 0);
    check(d.action == LockAction::in_place && d.version == 0,
          "NOOVERWRITE writes in place while in use");
    d = v.lock(LockKind::read_only, 0);
    check(d.action == LockAction::in_place, "READONLY reads in place");
    d = v.lock(LockKind::discard, 4);
    check(d.action == LockAction::rename && d.created && d.version == 1,
          "DISCARD on a busy buffer renames to a new version");
    v.mark_used(6);
    d = v.lock(LockKind::discard, 4);
    check(d.action == LockAction::rename && d.created && d.version == 2,
          "second rename creates the third version");
    v.mark_used(7);
    d = v.lock(LockKind::discard, 4);
    check(d.action == LockAction::wait && d.wait_fence == 5 &&
              v.version_count() == 3,
          "all versions busy: wait for the oldest (fence 5)");
    d = v.lock(LockKind::discard, 5);
    check(d.action == LockAction::rename && !d.created && d.version == 0,
          "after fence 5 the first version is reused");
    v.mark_used(8);
    d = v.lock(LockKind::none, 6);
    check(d.action == LockAction::rename_and_copy && d.previous == 0 &&
              d.version == 1 && !d.created,
          "lock without flag on a busy buffer copies into an idle version");
    v.mark_used(9);
    d = v.lock(LockKind::none, 7);
    check(d.action == LockAction::rename_and_copy && d.version == 2,
          "copy on write again");
    v.mark_used(10);
    d = v.lock(LockKind::none, 7);
    check(d.action == LockAction::wait && d.wait_fence == 10,
          "no idle version: lock without flag waits for the current one");
    d = v.lock(LockKind::none, 10);
    check(d.action == LockAction::in_place && d.version == 2,
          "idle current version: lock without flag in place");
    core::DynamicVersions one(1);
    one.mark_used(3);
    d = one.lock(LockKind::discard, 2);
    check(d.action == LockAction::wait && d.wait_fence == 3,
          "single version: DISCARD waits");
}

void constant_shadow() {
    core::ConstantShadow s(4);
    const float a[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    check(!s.set(3, a, 2), "range beyond the registers refused");
    check(!s.set(5, a, 0), "start beyond the registers refused");
    check(!s.set(0, nullptr, 1), "null source refused");
    check(s.set(4, nullptr, 0), "empty set at the end accepted");
    check(s.needs_upload(1, 0), "fresh shadow needs an upload");
    check(s.set(1, a, 2), "set c1..c2");
    const auto v = s.version();
    check(s.set(1, a, 2) && s.version() == v && s.unchanged_sets() == 1,
          "same values: version kept");
    const auto bytes = s.bytes(3);
    float back[12] = {};
    std::memcpy(back, bytes.data(), bytes.size());
    check(bytes.size() == 48 && back[0] == 0 && back[4] == 1 && back[11] == 8,
          "bytes hold c0..c2");
    s.mark_uploaded(3, 0x1000, 7);
    check(!s.needs_upload(2, 7) && !s.needs_upload(3, 7),
          "no upload while unchanged and covered in the same batch");
    check(s.needs_upload(3, 8),
          "upload again once the ring batch is closed (memory recycled)");
    check(s.needs_upload(4, 7), "upload when a program reads more registers");
    const float b[4] = {9, 9, 9, 9};
    check(s.set(0, b, 1) && s.needs_upload(1, 7), "changed value: upload");
    check(s.bytes(99).size() == 64, "bytes clamped to the registers");
}

void keys() {
    core::Sha256 sha{};
    for (std::size_t i = 0; i < sha.size(); ++i) {
        sha[i] = static_cast<std::uint8_t>(i * 7 + 1);
    }
    const auto hex = core::sha256_hex(sha);
    check(hex.size() == 64 && hex.substr(0, 4) == "0108",
          "hex of a digest, lowercase");
    check(core::sha256_from_hex(hex) == sha, "hex round trip");
    std::string upper = hex;
    std::transform(upper.begin(), upper.end(), upper.begin(), [](char c) {
        return static_cast<char>(c >= 'a' && c <= 'f' ? c - 32 : c);
    });
    check(!core::sha256_from_hex(upper), "uppercase refused (cache is lower)");
    check(!core::sha256_from_hex(hex.substr(1)), "short text refused");

    const std::filesystem::path root = "cache";
    core::ProgramRef p{sha, core::ProgramVariant::base};
    check(core::dxil_cache_path(root, 2, p) ==
              root / "sm2-t2" / (hex + ".dxil"),
          "SM2 path of the base program");
    p.variant = core::ProgramVariant::clip;
    check(core::dxil_cache_path(root, 2, p).filename() == hex + ".clip.dxil",
          "SM2 path of the clip-plane variant");
    p.variant = core::ProgramVariant::alpha;
    check(core::dxil_cache_path(root, 7, p) ==
              root / "sm2-t7" / (hex + ".alpha.dxil"),
          "SM2 path of the alpha-test variant");

    const char* a = "a";
    check(core::fnv1a64(std::as_bytes(std::span(a, 1)),
                        0xcbf29ce484222325ULL) == 0xaf63dc4c8601ec8cULL,
          "FNV-1a 64 reference value of \"a\"");

    core::PsoKey base;
    base.translator_version = 2;
    base.vertex.sha256 = sha;
    base.pixel.sha256 = sha;
    base.pixel.sha256[0] ^= 0xff;
    base.state.elements.push_back({0, 0, 0, 2, 0, 0, 0});
    const auto name = core::pso_name(base);
    check(core::pso_name(base) == name, "name is deterministic");
    check(core::pso_name_text(name).size() == 32, "name text of 32 digits");
    // Every field of the key changes the name.
    std::vector<std::function<void(core::PsoKey&)>> edits = {
        [](core::PsoKey& k) { k.translator_version = 3; },
        [](core::PsoKey& k) { k.vertex.sha256[31] ^= 1; },
        [](core::PsoKey& k) { k.vertex.variant = core::ProgramVariant::clip; },
        [](core::PsoKey& k) { k.pixel.variant = core::ProgramVariant::alpha; },
        [](core::PsoKey& k) { k.state.elements[0].offset = 4; },
        [](core::PsoKey& k) { k.state.elements[0].format = 16; },
        [](core::PsoKey& k) { k.state.elements[0].usage_index = 1; },
        [](core::PsoKey& k) { k.state.elements[0].stream = 1; },
        [](core::PsoKey& k) { k.state.elements[0].per_instance = 1; },
        [](core::PsoKey& k) { k.state.elements.push_back({}); },
        [](core::PsoKey& k) { k.state.cull_mode = 3; },
        [](core::PsoKey& k) { k.state.depth_bias = 1; },
        [](core::PsoKey& k) { k.state.slope_scaled_depth_bias = 0.5F; },
        [](core::PsoKey& k) { k.state.depth_enable = 1; },
        [](core::PsoKey& k) { k.state.depth_func = 2; },
        [](core::PsoKey& k) { k.state.stencil_front[3] = 3; },
        [](core::PsoKey& k) { k.state.stencil_back[0] = 2; },
        [](core::PsoKey& k) { k.state.blend_enable = 1; },
        [](core::PsoKey& k) { k.state.dest_blend_alpha = 6; },
        [](core::PsoKey& k) { k.state.write_mask = 7; },
        [](core::PsoKey& k) { k.state.render_target_formats[0] = 10; },
        [](core::PsoKey& k) { k.state.depth_format = 45; },
        [](core::PsoKey& k) { k.state.sample_count = 4; },
        [](core::PsoKey& k) { k.state.topology_type = 2; },
    };
    bool all_differ = true;
    for (std::size_t i = 0; i < edits.size(); ++i) {
        auto edited = base;
        edits[i](edited);
        if (core::pso_name(edited) == name) {
            all_differ = false;
            std::cerr << "  edit " << i << " keeps the name\n";
        }
    }
    check(all_differ, "each of 24 key edits changes the name");
}

void key_list() {
    core::PsoKey key;
    key.translator_version = 2;
    key.vertex.sha256[3] = 7;
    key.vertex.variant = core::ProgramVariant::clip;
    key.pixel.sha256[31] = 9;
    key.pixel.shadow_mask = 0x24;
    key.state.elements = {{0, 0, 0, 6, 0, 0, 0}, {5, 1, 1, 16, 12, 1, 0}};
    key.state.depth_bias = -3;
    key.state.slope_scaled_depth_bias = 1.5F;
    key.state.render_target_formats = {28, 10, 0, 0};
    key.state.render_target_count = 2;
    key.state.depth_format = 45;
    const auto bytes = core::encode_pso_key(key);
    const auto back = core::decode_pso_key(bytes);
    check(back && core::encode_pso_key(*back) == bytes &&
              core::pso_name(*back) == core::pso_name(key) &&
              back->pixel.shadow_mask == 0x24 &&
              back->state.elements.size() == 2 && back->state.depth_bias == -3,
          "key read back from its bytes");
    // The names on the disks of the players: they must never move.
    check(core::fnv1a64(bytes, 0xcbf29ce484222325ULL) == 0xdb737444934a2400ULL,
          "bytes of a known key unchanged");
    std::vector<std::byte> room(bytes.size() + 5, std::byte{0xab});
    check(core::encode_pso_key(key, room) == bytes.size() &&
              std::equal(bytes.begin(), bytes.end(), room.begin()) &&
              room[bytes.size()] == std::byte{0xab},
          "key written into given memory");
    bool short_refused = true;
    for (std::size_t n = 0; n < bytes.size(); ++n) {
        std::vector<std::byte> tight(n);
        short_refused = short_refused && core::encode_pso_key(key, tight) == 0;
    }
    check(short_refused, "key refused by memory too short for it");
    bool refused = true;
    for (std::size_t n = 0; n < bytes.size(); ++n) {
        refused = refused && !core::decode_pso_key({bytes.data(), n});
    }
    auto longer = bytes;
    longer.push_back(std::byte{0});
    check(refused && !core::decode_pso_key(longer),
          "key of any other length refused");
    // Offsets: magic 4, version 4, vertex 33, pixel 35, element count.
    auto bad = bytes;
    bad[76] = std::byte{33};
    check(!core::decode_pso_key(bad), "more than 32 elements refused");
    bad = bytes;
    bad[80] = std::byte{14};
    check(!core::decode_pso_key(bad), "unknown element usage refused");
    bad = bytes;
    bad[40] = std::byte{4};
    check(!core::decode_pso_key(bad), "unknown program variant refused");
    bad = bytes;
    bad[bytes.size() - 13] = std::byte{5}; // before 4 formats, depth, samples
    check(!core::decode_pso_key(bad), "more than four targets refused");

    const std::vector<std::vector<std::byte>> keys{bytes, longer};
    const auto file = core::encode_key_list(keys);
    const auto read = core::decode_key_list(file);
    check(read && *read == keys, "key list round trip");
    check(core::decode_key_list(core::encode_key_list({})).has_value(),
          "empty key list accepted");
    const auto refusal = [](const std::vector<std::byte>& f) {
        const auto r = core::decode_key_list(f);
        return r ? std::string("accepted")
                 : std::string(core::cache_file_refusal_name(r.error()));
    };
    bool named = refusal({file.begin(), file.begin() + 23}) == "truncated" &&
                 refusal({file.begin(), file.end() - 1}) == "checksum";
    bad = file;
    bad[0] = std::byte{'X'};
    named = named && refusal(bad) == "magic";
    bad = file;
    bad[8] = std::byte{9};
    named = named && refusal(bad) == "format version";
    bad = file;
    bad[12] = std::byte{1};
    named = named && refusal(bad) == "truncated";
    bad[12] = std::byte{3};
    named = named && refusal(bad) == "truncated";
    check(named, "altered key list refused by name");
    const std::vector<std::vector<std::byte>> many(core::kMaxListedKeys + 5,
                                                   bytes);
    const auto capped = core::decode_key_list(core::encode_key_list(many));
    check(capped && capped->size() == core::kMaxListedKeys, "key list bounded");
}

void cache_file() {
    core::PsoCacheIdentity id{0x10de, 0x2684, 0x1, 0xa1, 0x0020001e000d4567ULL,
                              32,     2,      0x11};
    const std::vector<std::byte> payload = {
        std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}, std::byte{5}};
    auto file = core::encode_cache_file(id, payload);
    check(file.size() == 64 + payload.size(), "header of 64 bytes");
    auto decoded = core::decode_cache_file(id, file);
    check(decoded && decoded->size() == 5 &&
              std::equal(decoded->begin(), decoded->end(), payload.begin()),
          "cache file round trip");
    auto refusal = [&](const std::vector<std::byte>& bytes,
                       const core::PsoCacheIdentity& expected) {
        auto r = core::decode_cache_file(expected, bytes);
        return r ? std::string("accepted")
                 : std::string(core::cache_file_refusal_name(r.error()));
    };
    check(refusal({file.begin(), file.begin() + 40}, id) == "truncated",
          "short file refused");
    auto bad = file;
    bad[0] = std::byte{'X'};
    check(refusal(bad, id) == "magic", "magic refused");
    bad = file;
    bad[8] = std::byte{9};
    check(refusal(bad, id) == "format version", "format version refused");
    const std::vector<std::function<void(core::PsoCacheIdentity&)>> edits = {
        [](auto& i) { i.vendor_id ^= 1; },
        [](auto& i) { i.device_id ^= 1; },
        [](auto& i) { i.subsystem_id ^= 1; },
        [](auto& i) { i.revision ^= 1; },
        [](auto& i) { i.driver_version ^= 1; },
        [](auto& i) { i.pointer_bits = 64; },
        [](auto& i) { i.translator_version = 3; },
        [](auto& i) { i.root_signature_version = 0x10; },
    };
    bool all_refused = true;
    for (const auto& edit : edits) {
        auto other = id;
        edit(other);
        all_refused = all_refused && refusal(file, other) == "identity";
    }
    check(all_refused, "each identity field refuses the file");
    bad = file;
    bad.back() ^= std::byte{0x40};
    check(refusal(bad, id) == "checksum", "altered payload refused");
    bad = file;
    bad.push_back(std::byte{0});
    check(refusal(bad, id) == "truncated", "trailing byte refused");
}

std::vector<std::byte> container(bool digest, bool dxil_part) {
    // Header (32) + one part offset (4) + part header (8) + 4 bytes.
    std::vector<std::byte> blob(48, std::byte{0});
    std::memcpy(blob.data(), "DXBC", 4);
    if (digest) {
        blob[9] = std::byte{0x5a};
    }
    auto put = [&](std::size_t at, std::uint32_t v) {
        std::memcpy(blob.data() + at, &v, 4);
    };
    put(20, 1);
    put(24, static_cast<std::uint32_t>(blob.size()));
    put(28, 1);
    put(32, 36);
    std::memcpy(blob.data() + 36, dxil_part ? "DXIL" : "ISG1", 4);
    put(40, 4);
    return blob;
}

void dxil_containers() {
    auto legacy = container(true, false);
    legacy.resize(56);
    auto word = [&](size_t offset, uint32_t v) {
        std::memcpy(legacy.data() + offset, &v, 4);
    };
    word(24, 56);
    std::memcpy(legacy.data() + 36, "SHEX", 4);
    word(40, 12);
    word(44, 0x10051);
    word(48, 3);
    check(core::sm51_container_valid(legacy) &&
              !core::dxil_container_valid(legacy),
          "separate shader models");
    word(48, 4);
    check(!core::sm51_container_valid(legacy), "shader token count overrun");
    word(48, 3);
    word(44, 0x30051);
    check(!core::sm51_container_valid(legacy), "unknown stage");
    word(44, 0x50);
    check(!core::sm51_container_valid(legacy), "wrong shader model");
    check(core::dxil_container_valid(container(true, true)),
          "synthetic signed DXIL container accepted");
    check(!core::dxil_container_valid(container(false, true)),
          "zero digest refused");
    check(!core::dxil_container_valid(container(true, false)),
          "container without DXIL part refused");
    auto blob = container(true, true);
    blob.push_back(std::byte{0});
    check(!core::dxil_container_valid(blob), "size field mismatch refused");
    blob = container(true, true);
    const std::uint32_t far = 47;
    std::memcpy(blob.data() + 32, &far, 4);
    check(!core::dxil_container_valid(blob), "part outside the blob refused");
    blob = container(true, true);
    const std::uint32_t big = 5;
    std::memcpy(blob.data() + 40, &big, 4);
    check(!core::dxil_container_valid(blob), "part size beyond blob refused");
    check(!core::dxil_container_valid({}), "empty blob refused");
}

void locations() {
    std::error_code error;
    const auto base = std::filesystem::temp_directory_path(error) /
                      "tdur-d3d12core-logic-test";
    std::filesystem::remove_all(base, error);
    std::filesystem::create_directories(base / "repo" / ".git", error);
    std::filesystem::create_directories(base / "repo" / "build" / "cache",
                                        error);
    std::filesystem::create_directories(base / "outside" / "cache", error);
    check(!core::cache_location_allowed(base / "repo" / "build" / "cache"),
          "cache folder inside a Git work tree refused");
    check(core::cache_location_allowed(base / "outside" / "cache"),
          "cache folder outside Git accepted");
    std::filesystem::remove_all(base, error);
}

} // namespace

int main() {
    ring_basics();
    ring_random();
    lock_kinds();
    dynamic_versions();
    constant_shadow();
    keys();
    key_list();
    cache_file();
    dxil_containers();
    locations();
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
