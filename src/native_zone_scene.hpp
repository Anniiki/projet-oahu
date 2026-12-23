// Shared loading code of the native x64 test clients (tdur_view_world,
// tdur_drive_world): banks of the player's copy opened read-only, sectors
// placed by the reconstructed 705190, terrain, road graph, the vehicle
// and its rims, texture decoding and the JSON helpers. Moved out of the
// zone client unchanged, except that refusals are passed explicitly and
// the vehicle can be assembled in its own frame for a moving body.
// Camera, lighting, LOD and texture-stage choices remain inspection
// policies of this project, not the original renderer.
#pragma once

#include "tdur/assets/bank_archive.hpp"
#include "tdur/assets/material_textures.hpp"
#include "tdur/assets/scene_mesh.hpp"
#include "tdur/assets/terrain_heightmap.hpp"
#include "tdur/assets/texture_2db.hpp"
#include "tdur/render/d3d12/mesh_viewer.hpp"
#include "tdur/world/world_zone.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::client {

namespace assets = tdur::assets;
namespace world = tdur::world;
namespace d3d12 = tdur::render::d3d12;

inline std::string Ascii(std::wstring_view text) {
    std::string result;
    for (const auto value : text) {
        if (value < 0x20 || value > 0x7e)
            throw std::invalid_argument("Arguments must be printable ASCII");
        result.push_back(static_cast<char>(value));
    }
    return result;
}

template <class Value> Value Number(std::wstring_view text) {
    const auto ascii = Ascii(text);
    Value value{};
    const auto [end, error] =
        std::from_chars(ascii.data(), ascii.data() + ascii.size(), value);
    if (error != std::errc{} || end != ascii.data() + ascii.size())
        throw std::invalid_argument("Invalid number: " + ascii);
    return value;
}

template <std::size_t N> std::array<float, N> Floats(std::wstring_view text) {
    std::array<float, N> result{};
    std::size_t start = 0;
    for (std::size_t i = 0; i < N; ++i) {
        const auto comma = text.find(L',', start);
        if ((i + 1 < N) == (comma == std::wstring_view::npos))
            throw std::invalid_argument("Expected comma-separated numbers");
        result[i] = Number<float>(text.substr(start, comma - start));
        if (!std::isfinite(result[i]))
            throw std::invalid_argument("Numbers must be finite");
        start = comma + 1;
    }
    return result;
}

inline std::string Lower(std::string text) {
    std::ranges::transform(text, text.begin(), [](char c) {
        return char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    });
    return text;
}

class BankCache {
  public:
    explicit BankCache(std::filesystem::path root) : root_(std::move(root)) {}
    std::shared_ptr<const assets::BankArchive>
    open(const std::string& relative) {
        const auto key = Lower(relative);
        if (const auto found = banks_.find(key); found != banks_.end())
            return found->second;
        auto bank = assets::BankArchive::read_file(root_ / relative);
        if (!bank)
            throw std::runtime_error("Bank " + relative + ": " +
                                     bank.error().detail);
        auto shared =
            std::make_shared<const assets::BankArchive>(std::move(*bank));
        banks_.emplace(key, shared);
        return shared;
    }
    std::size_t count() const { return banks_.size(); }
    const std::filesystem::path& root() const { return root_; }

  private:
    std::filesystem::path root_;
    std::map<std::string, std::shared_ptr<const assets::BankArchive>> banks_;
};

inline std::optional<std::span<const std::byte>>
Member(const assets::BankArchive& bank, const std::string& name) {
    const auto wanted = Lower(name);
    for (std::size_t i = 0; i < bank.entries().size(); ++i) {
        if (Lower(bank.entries()[i].name) != wanted)
            continue;
        const auto bytes = bank.stored_bytes(i);
        if (!bytes)
            throw std::runtime_error("Member " + name + ": " +
                                     bytes.error().detail);
        return *bytes;
    }
    return std::nullopt;
}

inline std::string KeyName(const assets::Scene3DDKey& key) {
    std::string result;
    for (const auto value : key) {
        if (value == std::byte{0})
            break;
        result.push_back(static_cast<char>(value));
    }
    return result;
}

inline bool EndsWith(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() &&
           text.substr(text.size() - suffix.size()) == suffix;
}

// Vehicle selection, an inspection policy (not the original LOD
// rule): one-entry nodes, except dummies "D_" and "_LR" objects whose "_HR"
// twin is drawn; multi-entry nodes take their "_HR" entry, else are skipped.
struct VehicleSelection {
    std::vector<assets::SceneMeshSelection> picks;
    std::vector<std::string> names;
    std::uint32_t skipped{};
};
inline VehicleSelection SelectVehicle(const assets::Scene3DD& scene) {
    VehicleSelection result;
    std::vector<std::string> single;
    for (const auto& node : scene.nodes())
        if (node.object_entries.size() == 1)
            single.push_back(KeyName(
                scene.objects()[node.object_entries[0].object_index].key));
    const auto has = [&](const std::string& name) {
        return std::ranges::find(single, name) != single.end();
    };
    for (std::size_t n = 0; n < scene.nodes().size(); ++n) {
        const auto& node = scene.nodes()[n];
        if (node.object_entries.empty())
            continue;
        std::optional<std::size_t> entry;
        std::string name;
        if (node.object_entries.size() == 1) {
            name = KeyName(
                scene.objects()[node.object_entries[0].object_index].key);
            const bool twin = EndsWith(name, "_LR") &&
                              has(name.substr(0, name.size() - 3) + "_HR");
            if (!name.starts_with("D_") && !twin)
                entry = 0;
        } else {
            for (std::size_t e = 0; e < node.object_entries.size(); ++e) {
                const auto candidate = KeyName(
                    scene.objects()[node.object_entries[e].object_index].key);
                if (EndsWith(candidate, "_HR")) {
                    entry = e;
                    name = candidate;
                    break;
                }
            }
        }
        if (!entry) {
            ++result.skipped;
            continue;
        }
        result.picks.push_back({n, entry});
        result.names.push_back(name);
    }
    return result;
}

// One-entry drawable nodes of a sector object scene (road graph).
inline std::vector<assets::SceneMeshSelection>
SelectSingleEntries(const assets::Scene3DD& scene, std::uint32_t& skipped) {
    std::vector<assets::SceneMeshSelection> result;
    for (std::size_t n = 0; n < scene.nodes().size(); ++n) {
        const auto count = scene.nodes()[n].object_entries.size();
        if (count == 1)
            result.push_back({n, std::size_t{0}});
        else if (count > 1)
            ++skipped;
    }
    return result;
}

struct SectorReport {
    world::SectorLocation location;
    std::string bank;
    std::uint32_t samples_x{}, samples_z{};
    float spacing{};
    float height_min{}, height_max{};
    std::array<float, 4> sphere{};
    bool roads{};
};

// A refused library or texture path is recorded, never replaced by an
// invented material: the part is then drawn untextured and counted.
using Refusals = std::map<std::string, std::uint32_t>;

struct Material {
    std::optional<assets::Material2DM> library;
    std::optional<assets::MaterialTextureBindings> bindings;
};
inline Material
LoadMaterials(Refusals& refusals,
              std::optional<std::span<const std::byte>> bytes,
              std::span<const assets::MaterialTextureResource> first,
              std::span<const assets::MaterialTextureResource> second,
              assets::Material2DMLimits limits = {}) {
    Material result;
    if (!bytes)
        return result;
    auto library = assets::Material2DM::parse(*bytes, limits);
    if (!library) {
        ++refusals["Material2DM: " + library.error().detail];
        return result;
    }
    auto bindings = assets::MaterialTextureBindings::from_materials(*library);
    if (bindings) {
        // Later matches win: the bank's own textures are rebound last.
        std::vector<assets::MaterialTextureResource> all(first.begin(),
                                                         first.end());
        all.insert(all.end(), second.begin(), second.end());
        const auto rebound = bindings->rebind(all);
        if (!rebound)
            throw std::runtime_error("Texture rebind: " +
                                     rebound.error().detail);
        result.bindings = std::move(*bindings);
    } else {
        ++refusals["Material textures: " + bindings.error().detail];
    }
    result.library = std::move(*library);
    return result;
}

// Sectors of a zone: terrain tiles and, optionally, the road graph of the
// "-O" scenes. Sea sectors have no bank in the copy: they are listed.
struct ZoneLoad {
    world::ZoneAssembly zone;
    std::vector<SectorReport> reports;
    std::vector<assets::TerrainHeightmap> maps;
    std::vector<std::string> absent;
    std::uint32_t skipped_nodes{};
    Refusals refusals;
    // Tokens are local to this assembly. Multiple buildings on the same
    // page share sector and common textures, including their upload slots.
    using Bank = std::shared_ptr<const assets::BankArchive>;
    using Resources = std::vector<assets::MaterialTextureResource>;
    std::map<Bank, Resources> registered;
    const Resources& resources(const Bank& bank) {
        auto [it, fresh] = registered.try_emplace(bank);
        if (fresh)
            it->second = zone.register_textures(bank);
        return it->second;
    }
};
inline void LoadSectors(ZoneLoad& load, BankCache& banks,
                        const std::vector<world::SectorLocation>& located,
                        const std::string& level, std::uint32_t terrain_step,
                        bool roads, bool common_textures) {
    auto& zone = load.zone;
    std::vector<assets::MaterialTextureResource> common;
    if (roads && common_textures)
        common =
            load.resources(banks.open("Level/" + level + "/CommonWorld.bnk"));
    for (const auto& location : located) {
        SectorReport report;
        report.location = location;
        report.bank = world::sector_bank_path(location, level);
        std::error_code missing;
        if (!std::filesystem::is_regular_file(banks.root() / report.bank,
                                              missing)) {
            load.absent.push_back(location.name);
            continue;
        }
        const auto bank = banks.open(report.bank);
        const auto& own = load.resources(bank);
        const auto scene = Member(*bank, location.name + ".3DD");
        const auto geometry = Member(*bank, location.name + ".3DG");
        if (!scene || !geometry)
            throw std::runtime_error("Terrain pair missing in " + report.bank);
        auto map = assets::TerrainHeightmap::parse(*scene, *geometry);
        if (!map)
            throw std::runtime_error(location.name +
                                     " terrain: " + map.error().detail);
        const auto terrain_materials = LoadMaterials(
            load.refusals, Member(*bank, location.name + ".2DM"), {}, own);
        auto added = zone.add_terrain(
            *map, location.origin(), terrain_step,
            terrain_materials.library ? &*terrain_materials.library : nullptr,
            terrain_materials.bindings ? &*terrain_materials.bindings : nullptr,
            location.name + " terrain");
        if (!added)
            throw std::runtime_error(added.error());
        report.samples_x = map->samples_x();
        report.samples_z = map->samples_z();
        report.spacing = map->spacing();
        const auto [low, high] = std::ranges::minmax(map->heights());
        report.height_min = low;
        report.height_max = high;
        report.sphere = map->bounding_sphere();
        if (roads) {
            const auto objects = Member(*bank, location.name + "-O.3DD");
            const auto object_geometry =
                Member(*bank, location.name + "-O.3DG");
            const auto parsed = objects
                                    ? assets::Scene3DD::parse(*objects)
                                    : std::unexpected(assets::Scene3DDError{});
            if (objects && !parsed) {
                // Some object scenes hold only MBNA and REAL: recorded and
                // skipped, never replaced.
                ++load.refusals["Object Scene3DD: " + parsed.error().detail];
            } else if (objects && object_geometry) {
                const auto picks =
                    SelectSingleEntries(*parsed, load.skipped_nodes);
                if (!picks.empty()) {
                    const auto object_materials = LoadMaterials(
                        load.refusals, Member(*bank, location.name + "-O.2DM"),
                        common, own);
                    const auto origin = location.origin();
                    auto placed = zone.add_scene(
                        *parsed, *object_geometry, picks,
                        world::translation(origin[0], origin[1], origin[2]),
                        object_materials.library ? &*object_materials.library
                                                 : nullptr,
                        object_materials.bindings ? &*object_materials.bindings
                                                  : nullptr,
                        location.name + " road network");
                    if (!placed)
                        throw std::runtime_error(placed.error());
                    report.roads = true;
                }
            }
        }
        load.reports.push_back(std::move(report));
        load.maps.push_back(std::move(*map));
    }
}

// Draw range [first, end) of ZoneAssembly::draws().
struct DrawRange {
    std::size_t first{};
    std::size_t end{};
};

// One rim drawn at a vehicle node named D_RIM_*.
struct RimMount {
    std::string node;
    assets::Scene3DDMatrix composed{};
    DrawRange draws;
};

struct VehicleLoad {
    VehicleSelection selection;
    std::uint32_t rims_drawn{};
    DrawRange body;
    std::vector<RimMount> rims;
};

// Vehicle and rims. Rims: inspection policy. The rim bank's root
// instances are drawn at every vehicle node named D_RIM_*, with that node's
// composed matrix; no mirroring is added for the right side, and tyres are
// not drawn. With rims_at_nodes false, each rim is assembled in its own
// frame and the caller applies the node matrix (moving wheels).
inline VehicleLoad LoadVehicle(ZoneLoad& load, BankCache& banks,
                               const std::string& vehicle_path,
                               const std::string& rim_path, bool draw_rims,
                               const assets::Scene3DDMatrix& place,
                               bool rims_at_nodes) {
    auto& zone = load.zone;
    VehicleLoad result;
    const auto bank = banks.open(vehicle_path);
    const auto stem = std::filesystem::path(vehicle_path).stem().string();
    const auto scene_bytes = Member(*bank, stem + ".3DD");
    const auto geometry = Member(*bank, stem + ".3DG");
    if (!scene_bytes || !geometry)
        throw std::runtime_error("Vehicle scene pair is missing");
    const auto scene = assets::Scene3DD::parse(*scene_bytes);
    if (!scene)
        throw std::runtime_error("Vehicle Scene3DD: " + scene.error().detail);
    result.selection = SelectVehicle(*scene);
    const auto own = zone.register_textures(bank);
    const auto materials =
        LoadMaterials(load.refusals, Member(*bank, stem + ".2DM"), {}, own);
    result.body.first = zone.draws().size();
    auto placed =
        zone.add_scene(*scene, *geometry, result.selection.picks, place,
                       materials.library ? &*materials.library : nullptr,
                       materials.bindings ? &*materials.bindings : nullptr,
                       stem + " exterior");
    if (!placed)
        throw std::runtime_error(placed.error());
    result.body.end = zone.draws().size();
    if (!draw_rims)
        return result;
    const auto rim_bank = banks.open(rim_path);
    const auto rim_stem = std::filesystem::path(rim_path).stem().string();
    const auto rim_scene_bytes = Member(*rim_bank, rim_stem + ".3DD");
    const auto rim_geometry = Member(*rim_bank, rim_stem + ".3DG");
    if (!rim_scene_bytes || !rim_geometry)
        throw std::runtime_error("Rim scene pair is missing");
    const auto rim_scene = assets::Scene3DD::parse(*rim_scene_bytes);
    if (!rim_scene)
        throw std::runtime_error("Rim Scene3DD: " + rim_scene.error().detail);
    std::uint32_t rim_skipped = 0;
    const auto rim_picks = SelectSingleEntries(*rim_scene, rim_skipped);
    const auto rim_own = zone.register_textures(rim_bank);
    const auto rim_materials = LoadMaterials(
        load.refusals, Member(*rim_bank, rim_stem + ".2DM"), {}, rim_own);
    for (const auto& node : scene->nodes()) {
        const auto name = KeyName(node.key);
        if (!name.starts_with("D_RIM_"))
            continue;
        RimMount mount{name, node.composed_transform, {zone.draws().size(), 0}};
        auto rim = zone.add_scene(
            *rim_scene, *rim_geometry, rim_picks,
            rims_at_nodes ? world::multiply(node.composed_transform, place)
                          : place,
            rim_materials.library ? &*rim_materials.library : nullptr,
            rim_materials.bindings ? &*rim_materials.bindings : nullptr,
            rim_stem + " at " + name);
        if (!rim)
            throw std::runtime_error(rim.error());
        mount.draws.end = zone.draws().size();
        result.rims.push_back(std::move(mount));
        ++result.rims_drawn;
    }
    return result;
}

// Vertex colours: white under a texture, a flat part colour else.
inline std::vector<d3d12::MeshVertex>
ZoneVertices(const world::ZoneAssembly& zone) {
    std::vector<d3d12::MeshVertex> vertices;
    vertices.reserve(zone.vertices().size());
    for (const auto& vertex : zone.vertices())
        vertices.push_back({vertex.position, {1, 1, 1, 1}, vertex.texcoord});
    std::vector<std::uint8_t> textured(vertices.size(), 0);
    for (const auto& draw : zone.draws())
        if (draw.texture)
            for (std::uint32_t i = 0; i < draw.index_count; ++i)
                textured[zone.indices()[draw.first_index + i]] = 1;
    for (const auto& draw : zone.draws()) {
        if (draw.texture)
            continue;
        const auto& label = zone.parts()[draw.part].label;
        std::array<float, 4> color{0.62f, 0.62f, 0.66f, 1};
        if (EndsWith(label, "terrain"))
            color = {0.42f, 0.52f, 0.32f, 1};
        else if (EndsWith(label, "road network"))
            color = {0.32f, 0.32f, 0.34f, 1};
        for (std::uint32_t i = 0; i < draw.index_count; ++i) {
            const auto index = zone.indices()[draw.first_index + i];
            if (!textured[index])
                vertices[index].color = color;
        }
    }
    return vertices;
}

struct GpuTextures {
    std::vector<std::vector<assets::Texture2DBRGBA8>> decoded;
    std::vector<std::vector<d3d12::MeshTextureLevel>> levels;
    std::vector<d3d12::MeshTexture> gpu;
    std::uint64_t bytes{};
};
// This binary cutout has black RGB outside the branches. Give transparent
// neighbours the local branch colour before bilinear filtering. Alpha and
// source bytes are unchanged. Apply only to the observed scenery map.
inline void branch_border(std::span<std::byte> pixels, uint32_t width,
                          uint32_t height) {
    if (!width || !height || uint64_t(width) * height != pixels.size() / 4)
        return;
    for (uint32_t y = 0; y < height; y++)
        for (uint32_t x = 0; x < width; x++) {
            auto dst = 4 * (size_t(y) * width + x);
            if (pixels[dst + 3] != std::byte{})
                continue;
            unsigned n = 0, sum[3]{};
            for (uint32_t j = y ? y - 1 : y; j < height && j <= y + 1; ++j)
                for (uint32_t i = x ? x - 1 : x; i < width && i <= x + 1; ++i) {
                    auto src = 4 * (size_t(j) * width + i);
                    if (pixels[src + 3] != std::byte{255})
                        continue;
                    ++n;
                    for (size_t c = 0; c < 3; c++)
                        sum[c] += std::to_integer<unsigned>(pixels[src + c]);
                }
            if (n)
                for (size_t c = 0; c < 3; c++)
                    pixels[dst + c] = std::byte(sum[c] / n);
        }
}
inline GpuTextures DecodeTextures(std::span<const world::ZoneTexture> textures,
                                  std::uint32_t max_size,
                                  size_t scenery_start = SIZE_MAX) {
    using d3d12::MeshViewer;
    GpuTextures result;
    const std::uint32_t per_texture =
        textures.empty()
            ? 1
            : std::max<std::uint32_t>(1, MeshViewer::MaxTotalMipLevels /
                                             std::uint32_t(textures.size()));
    for (const auto& texture : textures) {
        const auto bytes = texture.bank->stored_bytes(texture.member);
        if (!bytes)
            throw std::runtime_error("Texture member: " + bytes.error().detail);
        const auto view = assets::Texture2DBView::parse(*bytes);
        if (!view)
            throw std::runtime_error("Texture2DB: " + view.error().detail);
        const auto cap = result.decoded.size() >= scenery_start
                             ? std::min(max_size, 256u)
                             : max_size;
        std::uint32_t first = 0;
        while (first + 1 < view->mip_count() &&
               std::max(view->width() >> first, view->height() >> first) > cap)
            ++first;
        const auto last = std::min(
            view->mip_count(),
            first + std::min(per_texture, MeshViewer::MaxMipLevelsPerTexture));
        std::vector<assets::Texture2DBRGBA8> mips;
        for (auto mip = first; mip < last; ++mip) {
            auto image = view->decode_rgba8(mip);
            if (!image)
                throw std::runtime_error("Texture pixels: " +
                                         image.error().detail);
            if (result.decoded.size() >= scenery_start &&
                texture.bank->entries()[texture.member].name == "v_arbu2.2db")
                branch_border(image->pixels, image->width, image->height);
            result.bytes += image->pixels.size();
            mips.push_back(std::move(*image));
        }
        if (result.bytes > MeshViewer::MaxTextureBytes)
            throw std::runtime_error(
                "Decoded textures exceed the renderer budget; lower "
                "--max-texture-size or --radius");
        result.decoded.push_back(std::move(mips));
    }
    result.levels.resize(result.decoded.size());
    for (std::size_t t = 0; t < result.decoded.size(); ++t) {
        for (const auto& image : result.decoded[t])
            result.levels[t].push_back(
                {image.width, image.height, image.pixels});
        result.gpu.push_back({result.levels[t]});
    }
    return result;
}

inline d3d12::MeshSampler
Sampler(const assets::MaterialTextureSampler& source) {
    using namespace tdur::render::d3d12;
    MeshSampler result;
    result.min_filter = result.mag_filter =
        source.min_mag == assets::MaterialMinMagFilter::point
            ? MeshTextureFilter::point
            : MeshTextureFilter::linear;
    result.mip_filter = source.mip == assets::MaterialMipFilter::none
                            ? MeshMipFilter::none
                            : MeshMipFilter::linear;
    const auto address = [](assets::MaterialAddressMode mode) {
        switch (mode) {
        case assets::MaterialAddressMode::clamp:
            return MeshAddressMode::clamp;
        case assets::MaterialAddressMode::mirror:
            return MeshAddressMode::mirror;
        case assets::MaterialAddressMode::border:
            return MeshAddressMode::border;
        default:
            return MeshAddressMode::wrap;
        }
    };
    result.address_u = address(source.address_u);
    result.address_v = address(source.address_v);
    // Inspection border colour: transparent black (not a native value).
    result.border_rgba = {0, 0, 0, 0};
    return result;
}

inline std::uint32_t Coverage(const d3d12::MeshReadback& image) {
    std::uint32_t result = 0;
    for (std::size_t i = 0; i < image.pixels.size(); i += 4)
        result += image.pixels[i] != std::byte{0} ||
                  image.pixels[i + 1] != std::byte{0} ||
                  image.pixels[i + 2] != std::byte{0};
    return result;
}

inline std::uint64_t Fingerprint(std::span<const std::byte> bytes) {
    std::uint64_t result = 14695981039346656037ULL;
    for (const auto value : bytes)
        result =
            (result ^ std::to_integer<std::uint8_t>(value)) * 1099511628211ULL;
    return result;
}

inline void SaveReadback(const std::filesystem::path& path,
                         const d3d12::MeshReadback& image) {
    if (path.empty())
        return;
    BITMAPFILEHEADER file{};
    BITMAPINFOHEADER info{};
    file.bfType = 0x4d42;
    file.bfOffBits = sizeof(file) + sizeof(info);
    file.bfSize = file.bfOffBits + DWORD(image.pixels.size());
    info.biSize = sizeof(info);
    info.biWidth = LONG(image.width);
    info.biHeight = -LONG(image.height);
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biCompression = BI_RGB;
    info.biSizeImage = DWORD(image.pixels.size());
    std::vector<std::byte> bitmap(file.bfSize);
    std::memcpy(bitmap.data(), &file, sizeof(file));
    std::memcpy(bitmap.data() + sizeof(file), &info, sizeof(info));
    for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
        bitmap[file.bfOffBits + i] = image.pixels[i + 2];
        bitmap[file.bfOffBits + i + 1] = image.pixels[i + 1];
        bitmap[file.bfOffBits + i + 2] = image.pixels[i];
        bitmap[file.bfOffBits + i + 3] = image.pixels[i + 3];
    }
    // Create-new only: an existing file is never replaced.
    const auto handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                                    CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        d3d12::Check(HRESULT_FROM_WIN32(GetLastError()), "Create new zone BMP");
    DWORD written = 0;
    const auto success = WriteFile(handle, bitmap.data(), DWORD(bitmap.size()),
                                   &written, nullptr);
    CloseHandle(handle);
    if (!success || written != bitmap.size())
        d3d12::Check(E_FAIL, "Write zone BMP");
}

inline void Quoted(std::ostream& out, std::string_view text) {
    out << '"';
    for (const auto value : text) {
        const auto byte = static_cast<unsigned char>(value);
        if (byte == '"' || byte == '\\')
            out << '\\' << value;
        else if (byte < 0x20 || byte >= 0x7f)
            out << "\\u00" << std::hex << std::setw(2) << std::setfill('0')
                << unsigned(byte) << std::dec << std::setfill(' ');
        else
            out << value;
    }
    out << '"';
}

// Bilinear height of the first loaded tile that contains (x, z).
inline std::optional<float>
HeightAt(const std::vector<SectorReport>& reports,
         const std::vector<assets::TerrainHeightmap>& maps, float x, float z) {
    for (std::size_t i = 0; i < maps.size(); ++i) {
        const auto o = reports[i].location.origin();
        const auto& map = maps[i];
        const double u = (double(x) - o[0]) / map.spacing();
        const double v = (double(z) - o[2]) / map.spacing();
        if (u < 0 || v < 0 || u > map.samples_x() - 1 ||
            v > map.samples_z() - 1)
            continue;
        const auto c =
            std::min<std::uint32_t>(std::uint32_t(u), map.samples_x() - 2);
        const auto r =
            std::min<std::uint32_t>(std::uint32_t(v), map.samples_z() - 2);
        const double fu = u - c, fv = v - r;
        const double h = (1 - fu) * (1 - fv) * map.height(c, r) +
                         fu * (1 - fv) * map.height(c + 1, r) +
                         (1 - fu) * fv * map.height(c, r + 1) +
                         fu * fv * map.height(c + 1, r + 1);
        return float(h);
    }
    return std::nullopt;
}

} // namespace tdur::client
