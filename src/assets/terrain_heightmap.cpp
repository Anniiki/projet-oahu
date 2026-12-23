#include "tdur/assets/terrain_heightmap.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <new>
#include <set>
#include <string_view>

namespace tdur::assets {
namespace {
using Bytes = std::span<const std::byte>;
using Code = TerrainHeightmapErrorCode;

struct Failure {
    TerrainHeightmapError error;
};
[[noreturn]] void fail(Code code, std::size_t offset, const char* detail) {
    throw Failure{{code, offset, detail}};
}

constexpr std::uint32_t HmapHeaderBytes = 0x30;
constexpr std::uint32_t PatchRecordBytes = 20;
constexpr std::uint32_t HeightmapPrimitiveType = 7;
constexpr std::uint32_t InstanceBytes = 0xb0;
constexpr std::uint32_t PrimitiveBytes = 0xa0;

std::size_t align16(std::size_t value) {
    return (value + 15) & ~std::size_t{15};
}

struct Chunk {
    std::array<char, 4> tag{};
    std::uint32_t offset{};
    std::uint32_t size{};
    std::uint32_t layout{};
    bool is(std::string_view value) const {
        return std::equal(tag.begin(), tag.end(), value.begin(), value.end());
    }
    std::size_t end() const { return std::size_t(offset) + size; }
    std::size_t payload() const { return std::size_t(offset) + 16; }
};

class Reader {
  public:
    Reader(Bytes bytes, std::size_t limit) : bytes_(bytes) {
        if (bytes.size() > limit || bytes.size() > UINT32_MAX)
            fail(Code::resource_limit, 0, "Terrain file exceeds byte budget");
    }
    void range(std::size_t offset, std::size_t size) const {
        if (offset > bytes_.size() || size > bytes_.size() - offset)
            fail(Code::truncated, offset, "Terrain field exceeds input");
    }
    std::uint32_t u32(std::size_t offset) const {
        range(offset, 4);
        std::uint32_t value = 0;
        for (unsigned i = 0; i < 4; ++i)
            value |= std::to_integer<std::uint32_t>(bytes_[offset + i])
                     << (i * 8);
        return value;
    }
    std::uint16_t u16(std::size_t offset) const {
        range(offset, 2);
        return std::uint16_t(
            std::to_integer<unsigned>(bytes_[offset]) |
            (std::to_integer<unsigned>(bytes_[offset + 1]) << 8));
    }
    float number(std::size_t offset) const {
        const auto value = std::bit_cast<float>(u32(offset));
        if (!std::isfinite(value))
            fail(Code::non_finite_value, offset, "Non-finite terrain value");
        return value;
    }
    Scene3DDKey key(std::size_t offset) const {
        range(offset, 8);
        Scene3DDKey result{};
        std::copy_n(bytes_.begin() + std::ptrdiff_t(offset), 8, result.begin());
        return result;
    }
    void file(std::uint32_t version, std::string_view marker) const {
        range(0, 16);
        if (u32(0) != version)
            fail(Code::unsupported_version, 0, "Unsupported terrain version");
        if (u32(8) != bytes_.size() ||
            std::memcmp(bytes_.data() + 12, marker.data(), 4) != 0)
            fail(Code::invalid_chunk, 8, "File size or format marker differs");
    }
    std::vector<Chunk> children(std::size_t begin, std::size_t end) const {
        std::vector<Chunk> result;
        while (begin < end) {
            if (begin % 16 || end - begin < 16)
                fail(Code::invalid_chunk, begin,
                     "Unaligned or truncated chunk");
            const auto size = u32(begin + 8);
            if (size < 16 || size % 16 || size > end - begin)
                fail(Code::invalid_chunk, begin + 8,
                     "Chunk size exceeds parent or alignment");
            if (result.size() >= 4096)
                fail(Code::resource_limit, begin, "Too many terrain chunks");
            Chunk item{{}, std::uint32_t(begin), size, u32(begin + 12)};
            std::memcpy(item.tag.data(), bytes_.data() + begin, 4);
            result.push_back(item);
            begin += size;
        }
        return result;
    }
    std::vector<Chunk> children(const Chunk& parent) const {
        if (parent.layout != 16)
            fail(Code::unsupported_layout, parent.offset + 12,
                 "Expected container header layout");
        return children(parent.payload(), parent.end());
    }
    void leaf(const Chunk& item, std::string_view type,
              std::uint32_t size = 0) const {
        if (!item.is(type) || item.layout != item.size ||
            (size && item.size != size))
            fail(Code::unsupported_layout, item.offset,
                 "Unsupported typed leaf layout");
    }
    // Interpreted non-null references must be listed in the REAL chunk.
    void relocations(const Chunk& real) {
        leaf(real, "REAL");
        bool padding = false;
        for (std::size_t i = real.payload(); i < real.end(); i += 4) {
            const auto field = u32(i);
            if (!field) {
                padding = true;
                continue;
            }
            if (padding || field < 16 || field % 4 ||
                field > bytes_.size() - 4 || !relocated_.insert(field).second)
                fail(Code::invalid_reference, i,
                     "Invalid or duplicate REAL relocation field");
        }
    }
    std::uint32_t reference(std::size_t field) const {
        const auto value = u32(field);
        if (value && !relocated_.contains(std::uint32_t(field)))
            fail(Code::invalid_reference, field,
                 "Non-null terrain pointer is absent from REAL");
        return value;
    }
    std::size_t size() const { return bytes_.size(); }

  private:
    Bytes bytes_;
    std::set<std::uint32_t> relocated_;
};

void require_tags(const std::vector<Chunk>& roots,
                  std::span<const std::string_view> tags) {
    if (roots.size() != tags.size())
        fail(Code::unsupported_layout, 16, "Unsupported terrain root layout");
    for (std::size_t i = 0; i < roots.size(); ++i)
        if (!roots[i].is(tags[i]))
            fail(Code::unsupported_layout, roots[i].offset,
                 "Unexpected terrain root container");
}

// One HASH leaf with a single entry, then exactly one record of `type`.
struct SingleHash {
    Scene3DDKey key{};
    std::uint32_t entry{};
    Chunk record;
};
SingleHash single_hash(const Reader& reader, const Chunk& container,
                       std::string_view type) {
    const auto children = reader.children(container);
    if (children.size() != 2)
        fail(Code::unsupported_layout, container.offset,
             "Expected one HASH table and one record");
    reader.leaf(children[0], "HASH", 32);
    reader.leaf(children[1], type);
    const auto entry = children[0].payload();
    if (reader.reference(entry + 8) != children[1].offset)
        fail(Code::invalid_reference, entry + 8,
             "HASH entry does not target its record");
    return {reader.key(entry), std::uint32_t(entry), children[1]};
}
} // namespace

std::expected<TerrainHeightmap, TerrainHeightmapError>
TerrainHeightmap::parse(Bytes scene, Bytes geometry,
                        TerrainHeightmapLimits limits) {
    try {
        TerrainHeightmap result;
        Reader dd(scene, limits.max_file_bytes);
        dd.file(2, ".3DD");
        const auto roots = dd.children(16, dd.size());
        constexpr std::string_view scene_tags[] = {"MBNA", "OBJA", "INSA",
                                                   "REAL"};
        require_tags(roots, scene_tags);
        dd.relocations(roots[3]);

        // OBJA: HASH -> HMAP.
        const auto object = single_hash(dd, roots[1], "HMAP");
        result.key_ = object.key;
        const auto hmap = object.record.payload();
        for (std::size_t i = 0; i < 4; ++i)
            result.header_words_[i] = dd.u32(hmap + i * 4);
        for (std::size_t i = 0; i < 4; ++i)
            result.sphere_[i] = dd.number(hmap + 0x10 + i * 4);
        result.patches_x_ = dd.u32(hmap + 0x20);
        result.patches_z_ = dd.u32(hmap + 0x24);
        result.patch_cells_ = dd.u32(hmap + 0x28);
        result.spacing_ = dd.number(hmap + 0x2c);
        const auto px = std::uint64_t(result.patches_x_);
        const auto pz = std::uint64_t(result.patches_z_);
        const auto pc = std::uint64_t(result.patch_cells_);
        if (!px || !pz || !pc || px * pc + 1 > limits.max_samples_per_side ||
            pz * pc + 1 > limits.max_samples_per_side)
            fail(Code::invalid_grid, hmap + 0x20,
                 "Patch grid is empty or exceeds the sample budget");
        if (!(result.spacing_ > 0.0f))
            fail(Code::invalid_grid, hmap + 0x2c,
                 "Sample spacing must be positive");
        const auto patch_count = std::size_t(px * pz);
        if (object.record.size !=
            align16(16 + HmapHeaderBytes + patch_count * PatchRecordBytes))
            fail(Code::unsupported_layout, object.record.offset + 8,
                 "HMAP size differs from its patch grid");
        result.patches_.resize(patch_count);
        for (std::size_t p = 0; p < patch_count; ++p)
            for (std::size_t v = 0; v < 5; ++v)
                result.patches_[p][v] = dd.number(hmap + HmapHeaderBytes +
                                                  p * PatchRecordBytes + v * 4);

        // MBNA: MBNK leaves; the INS reference picks one.
        const auto banks = dd.children(roots[0]);
        for (const auto& bank : banks)
            dd.leaf(bank, "MBNK");

        // INSA: HASH -> INS., referencing the MBNK and the OBJA HASH entry.
        const auto instance = single_hash(dd, roots[2], "INS.");
        dd.leaf(instance.record, "INS.", InstanceBytes);
        const auto ins = std::size_t(instance.record.offset);
        for (std::size_t i = 0; i < 16; ++i)
            result.transform_[i] = dd.number(ins + 0x10 + i * 4);
        const auto bank_offset = dd.reference(ins + 0x54);
        const auto bank =
            std::find_if(banks.begin(), banks.end(), [&](const Chunk& item) {
                return item.offset == bank_offset;
            });
        if (bank == banks.end())
            fail(Code::invalid_reference, ins + 0x54,
                 "INS material bank is not a declared MBNK");
        for (std::size_t i = bank->payload(); i < bank->end(); i += 16)
            result.material_keys_.push_back({dd.key(i), dd.key(i + 8)});
        if (dd.u16(ins + 0x5e) != 1)
            fail(Code::unsupported_layout, ins + 0x5e,
                 "Terrain instance must reference one object entry");
        if (dd.reference(ins + 0x60) != object.entry)
            fail(Code::invalid_reference, ins + 0x60,
                 "INS object entry does not target the HMAP HASH entry");

        // .3DG: GEOA(HASH, GEOM(PRIM)), VBA.(DXVB), IBA. empty, MORA, REAL.
        Reader dg(geometry, limits.max_file_bytes);
        dg.file(0x30003, ".3DG");
        const auto groots = dg.children(16, dg.size());
        constexpr std::string_view geometry_tags[] = {"GEOA", "VBA.", "IBA.",
                                                      "MORA", "REAL"};
        // Four isolated Hawai sectors in Area-1-1 omit MORA entirely.
        constexpr std::string_view short_tags[]{"GEOA", "VBA.", "IBA.", "REAL"};
        if (groots.size() == std::size(short_tags))
            require_tags(groots, short_tags);
        else
            require_tags(groots, geometry_tags);
        dg.relocations(groots.back());
        // Observed: the GEOM header is empty (size 16) and its PRIM follows
        // as the next GEOA child, unlike the strip groups of Geometry3DG.
        const auto group = dg.children(groots[0]);
        if (group.size() != 3)
            fail(Code::unsupported_layout, groots[0].offset,
                 "Terrain GEOA must hold HASH, GEOM and PRIM");
        dg.leaf(group[0], "HASH", 32);
        if (!group[1].is("GEOM") || group[1].layout != 16 ||
            group[1].size != 16)
            fail(Code::unsupported_layout, group[1].offset,
                 "Terrain GEOM header is not the observed empty form");
        const auto entry = group[0].payload();
        if (dg.reference(entry + 8) != group[1].offset)
            fail(Code::invalid_reference, entry + 8,
                 "GEOA HASH entry does not target its GEOM");
        if (dg.key(entry) != result.key_)
            fail(Code::key_mismatch, entry, "GEOA and OBJA keys differ");
        dg.leaf(group[2], "PRIM", PrimitiveBytes);
        const auto prim = std::size_t(group[2].offset);
        if (dg.u32(prim + 0x14) != HeightmapPrimitiveType)
            fail(Code::unsupported_layout, prim + 0x14,
                 "PRIM is not the observed heightmap type");
        result.binding_word_ = dg.u32(prim + 0x28);
        const auto vertex_buffers = dg.children(groots[1]);
        if (vertex_buffers.size() != 1)
            fail(Code::unsupported_layout, groots[1].offset,
                 "Terrain VBA. must hold one DXVB");
        const auto& dxvb = vertex_buffers[0];
        dg.leaf(dxvb, "DXVB");
        if (dg.children(groots[2]).size() != 0)
            fail(Code::unsupported_layout, groots[2].offset,
                 "Terrain index buffers are not expected");
        if (dg.reference(prim + 0x88) != dxvb.payload())
            fail(Code::invalid_reference, prim + 0x88,
                 "PRIM height stream does not start the DXVB payload");
        const auto samples =
            std::size_t(result.samples_x()) * std::size_t(result.samples_z());
        if (dxvb.size != align16(16 + samples * 4))
            fail(Code::invalid_grid, dxvb.offset + 8,
                 "DXVB size differs from the HMAP sample grid");
        result.heights_.resize(samples);
        for (std::size_t i = 0; i < samples; ++i)
            result.heights_[i] = dg.number(dxvb.payload() + i * 4);
        return result;
    } catch (const Failure& failure) {
        return std::unexpected(failure.error);
    } catch (const std::bad_alloc&) {
        return std::unexpected(TerrainHeightmapError{
            Code::resource_limit, 0, "Terrain allocation failed"});
    }
}

std::expected<TerrainGridMesh, TerrainHeightmapError>
build_terrain_grid(const TerrainHeightmap& heightmap, std::uint32_t step) {
    const auto columns = heightmap.samples_x() - 1;
    const auto rows = heightmap.samples_z() - 1;
    if (!step || columns % step || rows % step || heightmap.heights().empty())
        return std::unexpected(TerrainHeightmapError{
            Code::invalid_grid, 0, "Grid step must divide the sample grid"});
    const auto cx = columns / step;
    const auto cz = rows / step;
    TerrainGridMesh mesh;
    try {
        mesh.positions.reserve(std::size_t(cx + 1) * (cz + 1));
        mesh.texcoords.reserve(mesh.positions.capacity());
        mesh.indices.reserve(std::size_t(cx) * cz * 6);
        const auto spacing = heightmap.spacing();
        for (std::uint32_t r = 0; r <= cz; ++r) {
            for (std::uint32_t c = 0; c <= cx; ++c) {
                const auto sc = c * step;
                const auto sr = r * step;
                mesh.positions.push_back({float(sc) * spacing,
                                          heightmap.height(sc, sr),
                                          float(sr) * spacing});
                mesh.texcoords.push_back(
                    {float(c) / float(cx), float(r) / float(cz)});
            }
        }
        for (std::uint32_t r = 0; r < cz; ++r) {
            for (std::uint32_t c = 0; c < cx; ++c) {
                const auto a = r * (cx + 1) + c;
                const auto b = a + 1;
                const auto d = a + (cx + 1);
                const auto e = d + 1;
                mesh.indices.insert(mesh.indices.end(), {a, d, e, a, e, b});
            }
        }
    } catch (const std::bad_alloc&) {
        return std::unexpected(TerrainHeightmapError{
            Code::resource_limit, 0, "Terrain grid allocation failed"});
    }
    return mesh;
}

} // namespace tdur::assets
