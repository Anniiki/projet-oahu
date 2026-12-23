#include "tdur/world/world_zone.hpp"

#include "tdur/assets/bank_archive.hpp"
#include "tdur/assets/texture_2db.hpp"
#include "tdur/game/startup_world_loaders.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_map>

namespace tdur::world {
namespace {
namespace startup = tdur::game::startup;
using tdur::game::ModeCallOutcome;
using Matrix = assets::Scene3DDMatrix;

constexpr float SectorSize = 768.0f; // 0x300, the sector step of 705190.
constexpr std::size_t MaxZoneTextures = 256;

// Host ports for one 705190 call: only the reset and the loader are
// reached on the sector path; every other port refuses if ever called.
class CapturePorts final : public startup::WorldLoaderPorts {
  public:
    std::optional<startup::SectorLoadCall> call;
    std::string path;
    std::string name;

    startup::WorldPathFormatter load_formatter_9ec378() override {
        return startup::format_world_path;
    }
    ModeCallOutcome reset_area_709200(startup::AreaLoadPayload&) override {
        return ModeCallOutcome::modern_refusal;
    }
    ModeCallOutcome load_area_709590(startup::AreaLoadPayload&,
                                     const startup::AreaLoadCall&) override {
        return ModeCallOutcome::modern_refusal;
    }
    ModeCallOutcome reset_sector_705cb0(startup::SectorLoadPayload&) override {
        return ModeCallOutcome::native_returned;
    }
    ModeCallOutcome
    load_sector_706030(startup::SectorLoadPayload&,
                       const startup::SectorLoadCall& captured) override {
        // The strings are borrowed for the duration of the call only.
        path.assign(captured.path);
        name.assign(captured.name);
        call = captured;
        call->path = {};
        call->name = {};
        return ModeCallOutcome::native_returned;
    }
    std::optional<std::uint8_t>
    pending_9a2a20(startup::NativeIdentity) override {
        return std::nullopt;
    }
    ModeCallOutcome pump_9a2bd0(startup::NativeIdentity) override {
        return ModeCallOutcome::modern_refusal;
    }
    ModeCallOutcome finish_609a20(startup::NativeIdentity,
                                  std::uint32_t) override {
        return ModeCallOutcome::modern_refusal;
    }
    ModeCallOutcome finish_9b4ba0(tdur::game::GameModeRuntime&,
                                  std::uint32_t) override {
        return ModeCallOutcome::modern_refusal;
    }
    ModeCallOutcome free_674e0c(startup::Allocation) override {
        return ModeCallOutcome::modern_refusal;
    }
};

std::array<float, 3> transform(const Matrix& m, const std::array<float, 3>& p) {
    std::array<double, 4> r{};
    for (std::size_t column = 0; column < 4; ++column) {
        r[column] = m[12 + column];
        for (std::size_t axis = 0; axis < 3; ++axis)
            r[column] += double(p[axis]) * m[axis * 4 + column];
    }
    const double w = r[3] > 0 ? r[3] : 1.0;
    return {float(r[0] / w), float(r[1] / w), float(r[2] / w)};
}

struct StageChoice {
    std::uint64_t token{};
    assets::MaterialTextureSampler sampler;
};
// Inspection policy: first active stage binding a cached texture.
std::optional<StageChoice>
first_cached_stage(const assets::MaterialTextureBindings& bindings,
                   std::size_t material, ZoneDraw::Miss& miss) {
    const auto plan = bindings.plan(material);
    miss = ZoneDraw::Miss::stages;
    if (!plan)
        return std::nullopt;
    if (plan->suppressed) {
        miss = ZoneDraw::Miss::suppressed;
        return std::nullopt;
    }
    miss = ZoneDraw::Miss::empty;
    for (std::size_t i = 0; i < plan->stage_count; ++i) {
        const auto& stage = plan->stages[i];
        if (stage.action == assets::MaterialTextureAction::require_fallback)
            miss = ZoneDraw::Miss::key;
        if (stage.action == assets::MaterialTextureAction::bind_cached &&
            stage.texture_token)
            return StageChoice{*stage.texture_token, stage.sampler};
    }
    return std::nullopt;
}

MaterialIdentity identify(const assets::Material2DM& table, size_t index) {
    const auto& entry = table.materials()[index];
    MaterialIdentity result;
    result.key = entry.key;
    std::copy_n(entry.opaque_payload.begin() + 16, 12,
                result.render_state.begin());
    if (!entry.parameters_index)
        return result;
    const auto& par = table.parameters()[*entry.parameters_index];
    auto& p = par.opaque_payload;
    result.layer_count = uint32_t(par.layer_list.size());
    if (p.size() >= 16 && p[0] == std::byte{2} && p[1] == std::byte{} &&
        p[2] == std::byte{} && p[3] == std::byte{}) {
        std::copy_n(p.begin() + 8, 8, result.family.emplace().begin());
        result.layer_count = par.layer_index ? 1u : 0u;
    }
    return result;
}

// Inspection policy for a type-1 PAR (terrain): the first listed LAY and
// its first slot key. The roles of the other listed layers are unknown.
std::optional<assets::Texture2DBKey>
first_layer_key(const assets::Material2DM& materials, std::size_t material) {
    const auto& entry = materials.materials()[material];
    if (!entry.parameters_index)
        return std::nullopt;
    const auto& parameter = materials.parameters()[*entry.parameters_index];
    if (parameter.layer_list.empty())
        return std::nullopt;
    const auto& layer = materials.layers()[parameter.layer_list.front()];
    if (std::to_integer<unsigned>(layer.opaque_payload[0x0c]) == 0)
        return std::nullopt;
    assets::Texture2DBKey key{};
    std::copy_n(layer.opaque_payload.begin() + 0x18, 8, key.begin());
    return key;
}

bool ends_with_2db(const std::string& name) {
    if (name.size() < 4)
        return false;
    std::string tail = name.substr(name.size() - 4);
    std::ranges::transform(tail, tail.begin(), [](char c) {
        return char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    });
    return tail == ".2db";
}
} // namespace

std::expected<SectorLocation, std::string>
locate_sector_705190(const WorldGrid& grid, SectorCoordinate coordinate) {
    auto sectors = std::make_unique<startup::SectorPreparation>();
    auto areas = std::make_unique<startup::AreaPreparation>();
    auto slot = std::make_unique<startup::SectorPreparationSlot>();
    startup::GridPair scale{grid.sectors_y, grid.sectors_x};
    areas->dimensions = {grid.areas_y, grid.areas_x};
    areas->scale_376c = &scale;
    sectors->dimensions = {grid.sectors_y, grid.sectors_x};
    sectors->areas_76608 = areas.get();
    startup::ForwardCycleObject object;
    if (grid.areas_x <= 0 || grid.areas_y <= 0 || grid.sectors_x <= 0 ||
        grid.sectors_y <= 0 || grid.areas_x > 64 || grid.areas_y > 64 ||
        grid.sectors_x > 64 || grid.sectors_y > 64)
        return std::unexpected("World grid dimensions are outside 1..64");
    // 705190 indexes its property table with the native 11 * 8 * 8 layout;
    // the host table is zero-filled and only sized to that index range.
    object.sector_properties_84090.assign(
        std::size_t(std::max(grid.areas_x, 11)) * grid.areas_y * 64, 0);
    startup::ForwardCycleGlobals globals;
    globals.object_fa48b0 = &object;
    CapturePorts ports;
    startup::GridPair area{coordinate.area_x, coordinate.area_y};
    startup::GridPair sector{coordinate.sector_x, coordinate.sector_y};
    const auto outcome = startup::load_sector_705190(*sectors, *slot, area,
                                                     sector, globals, ports);
    if (outcome != startup::WorldLoadOutcome::native_return)
        return std::unexpected("705190 refused the host sector call");
    if (!ports.call)
        return std::unexpected(
            "705190 took the invalid-coordinate branch (outside the grid)");
    SectorLocation location;
    location.coordinate = coordinate;
    location.path = ports.path;
    location.name = ports.name;
    location.area_x_bits = ports.call->area_x_bits;
    location.area_y_bits = ports.call->area_y_bits;
    location.sector_x_bits = ports.call->sector_x_bits;
    location.sector_y_bits = ports.call->sector_y_bits;
    location.scale_bits = ports.call->scale_bits;
    return location;
}

std::string sector_bank_path(const SectorLocation& location,
                             std::string_view level) {
    std::string result = "Level/";
    result += level;
    result += '/';
    for (const auto c : location.path)
        result.push_back(c == '\\' ? '/' : c);
    result += ".bnk";
    return result;
}

std::expected<std::vector<SectorLocation>, std::string>
sectors_near(const WorldGrid& grid, float world_x, float world_z,
             float radius) {
    if (!std::isfinite(world_x) || !std::isfinite(world_z) ||
        !std::isfinite(radius) || radius < 0 || radius > 50'000)
        return std::unexpected("Centre and radius must be finite, 0..50000");
    std::vector<std::pair<double, SectorLocation>> found;
    const auto rows = grid.areas_y * grid.sectors_y;
    const auto columns = grid.areas_x * grid.sectors_x;
    const auto row_low =
        std::max(0, int(std::floor((world_z - radius) / SectorSize)));
    const auto row_high =
        std::min(rows - 1, int(std::floor((world_z + radius) / SectorSize)));
    for (int row = row_low; row <= row_high; ++row) {
        // Odd rows start half a sector further on X (705190).
        const float shift = (row % 2) ? SectorSize / 2 : 0.0f;
        const auto col_low = std::max(
            0, int(std::floor((world_x - radius - shift) / SectorSize)));
        const auto col_high =
            std::min(columns - 1,
                     int(std::floor((world_x + radius - shift) / SectorSize)));
        for (int column = col_low; column <= col_high; ++column) {
            const SectorCoordinate coordinate{
                column / grid.sectors_x, row / grid.sectors_y,
                column % grid.sectors_x, row % grid.sectors_y};
            auto location = locate_sector_705190(grid, coordinate);
            if (!location)
                return std::unexpected(location.error());
            const auto origin = location->origin();
            const double nx = std::clamp(double(world_x), double(origin[0]),
                                         double(origin[0]) + SectorSize);
            const double nz = std::clamp(double(world_z), double(origin[2]),
                                         double(origin[2]) + SectorSize);
            const double distance = std::hypot(nx - world_x, nz - world_z);
            if (distance > radius)
                continue;
            const double cx = origin[0] + SectorSize / 2 - world_x;
            const double cz = origin[2] + SectorSize / 2 - world_z;
            found.emplace_back(std::hypot(cx, cz), std::move(*location));
        }
    }
    std::ranges::stable_sort(found, {}, &decltype(found)::value_type::first);
    std::vector<SectorLocation> result;
    for (auto& item : found)
        result.push_back(std::move(item.second));
    return result;
}

std::vector<assets::MaterialTextureResource> ZoneAssembly::register_textures(
    std::shared_ptr<const assets::BankArchive> bank) {
    std::vector<assets::MaterialTextureResource> result;
    if (!bank)
        return result;
    for (std::size_t i = 0; i < bank->entries().size(); ++i) {
        if (!ends_with_2db(bank->entries()[i].name))
            continue;
        const auto bytes = bank->stored_bytes(i);
        if (!bytes)
            continue;
        const auto view = assets::Texture2DBView::parse(*bytes);
        // Cube textures are not sampled by this inspection renderer; their
        // keys stay unbound so the stage policy skips them.
        if (!view || view->slice_count() != 1)
            continue;
        result.push_back(register_texture(bank, i, view->resource_key()));
    }
    return result;
}

assets::MaterialTextureResource
ZoneAssembly::register_texture(std::shared_ptr<const assets::BankArchive> bank,
                               std::size_t member,
                               const assets::Texture2DBKey& key) {
    const assets::MaterialTextureResource resource{key, candidates_.size()};
    candidates_.push_back({std::move(bank), member, key});
    candidate_slot_.push_back(std::nullopt);
    return resource;
}

std::optional<std::uint32_t> ZoneAssembly::use_texture(std::uint64_t token) {
    if (token >= candidates_.size())
        return std::nullopt;
    auto& slot = candidate_slot_[std::size_t(token)];
    if (slot)
        return slot;
    if (used_.size() >= MaxZoneTextures)
        return std::nullopt;
    slot = std::uint32_t(used_.size());
    used_.push_back(candidates_[std::size_t(token)]);
    return slot;
}

void ZoneAssembly::include(const Matrix& world,
                           std::span<const ZoneVertex> local) {
    for (const auto& vertex : local) {
        const auto p = transform(world, vertex.position);
        for (std::size_t axis = 0; axis < 3; ++axis) {
            minimum_[axis] = std::min(minimum_[axis], p[axis]);
            maximum_[axis] = std::max(maximum_[axis], p[axis]);
        }
    }
}

std::expected<void, std::string> ZoneAssembly::add_terrain(
    const assets::TerrainHeightmap& tile, const std::array<float, 3>& origin,
    std::uint32_t step, const assets::Material2DM* materials,
    const assets::MaterialTextureBindings* bindings, std::string label) {
    const auto grid = assets::build_terrain_grid(tile, step);
    if (!grid)
        return std::unexpected("Terrain grid: " + grid.error().detail);
    if (vertices_.size() + grid->positions.size() > UINT32_MAX / 2 ||
        indices_.size() + grid->indices.size() > UINT32_MAX / 2)
        return std::unexpected("Zone buffers exceed 32-bit indexing");
    const auto base = std::uint32_t(vertices_.size());
    const auto first_vertex = vertices_.size();
    for (std::size_t i = 0; i < grid->positions.size(); ++i)
        vertices_.push_back({grid->positions[i], grid->texcoords[i]});
    ZoneDraw draw;
    draw.first_index = std::uint32_t(indices_.size());
    draw.index_count = std::uint32_t(grid->indices.size());
    for (const auto index : grid->indices)
        indices_.push_back(base + index);
    draw.world = multiply(tile.instance_transform(),
                          translation(origin[0], origin[1], origin[2]));
    draw.part = std::uint32_t(parts_.size());
    ZonePart part{
        std::move(label), 1, 0, 0, 0, std::uint32_t(grid->indices.size() / 3)};
    if (materials) {
        const auto slot = tile.primitive_binding_word() >> 16;
        draw.miss = ZoneDraw::Miss::stages;
        std::optional<std::size_t> material;
        if (slot != 0xffff && slot < tile.material_keys().size())
            material = materials->find(tile.material_keys()[slot].key);
        std::optional<StageChoice> stage;
        if (material)
            draw.material = identify(*materials, *material);
        if (material && bindings)
            stage = first_cached_stage(*bindings, *material, draw.miss);
        if (material && !stage) {
            // Type-1 PAR: first listed LAY, last candidate with its key
            // (later registrations win, like rebind). Clamped sampler: an
            // inspection choice for a map spanning the tile once.
            if (const auto key = first_layer_key(*materials, *material)) {
                draw.miss = ZoneDraw::Miss::key;
                for (std::size_t i = candidates_.size(); i-- > 0;) {
                    if (candidates_[i].key != *key)
                        continue;
                    assets::MaterialTextureSampler clamp;
                    clamp.address_u = assets::MaterialAddressMode::clamp;
                    clamp.address_v = assets::MaterialAddressMode::clamp;
                    stage = StageChoice{i, clamp};
                    break;
                }
            }
        }
        if (!material) {
            draw.miss = ZoneDraw::Miss::binding;
            ++part.unresolved_materials;
        } else if (stage) {
            draw.texture = use_texture(stage->token);
            draw.miss =
                draw.texture ? ZoneDraw::Miss::none : ZoneDraw::Miss::budget;
            draw.sampler = stage->sampler;
            if (draw.texture)
                ++part.textured_draws;
            else
                ++part.unresolved_stages;
        } else {
            ++part.unresolved_stages;
        }
    }
    include(draw.world, std::span(vertices_).subspan(first_vertex));
    draws_.push_back(draw);
    parts_.push_back(std::move(part));
    tiles_.push_back(
        {draw.world, tile.spacing(), tile.samples_x(), tile.samples_z(),
         std::vector<float>(tile.heights().begin(), tile.heights().end())});
    return {};
}

std::expected<void, std::string> ZoneAssembly::add_scene(
    const assets::Scene3DD& scene, std::span<const std::byte> geometry,
    std::span<const assets::SceneMeshSelection> selection, const Matrix& place,
    const assets::Material2DM* materials,
    const assets::MaterialTextureBindings* bindings, std::string label) {
    const auto packed =
        assets::SceneMesh::build_selected(scene, geometry, selection);
    if (!packed)
        return std::unexpected("SceneMesh: " + packed.error().detail);
    if (vertices_.size() + packed->vertices().size() > UINT32_MAX / 2 ||
        indices_.size() + packed->indices().size() > UINT32_MAX / 2)
        return std::unexpected("Zone buffers exceed 32-bit indexing");
    const auto base = std::uint32_t(vertices_.size());
    const auto index_base = std::uint32_t(indices_.size());
    for (const auto& vertex : packed->vertices())
        vertices_.push_back({vertex.position, vertex.texcoord});
    for (const auto index : packed->indices())
        indices_.push_back(base + index);
    ZonePart part{std::move(label), 0, 0, 0, 0, 0};
    const auto part_index = std::uint32_t(parts_.size());
    for (const auto& instance : packed->instances()) {
        const auto& group = packed->groups()[instance.group_index];
        const auto world = multiply(instance.composed_transform, place);
        for (const auto& primitive : group.primitives) {
            ZoneDraw draw;
            draw.first_index = index_base + primitive.first_index;
            draw.index_count = primitive.index_count;
            draw.world = world;
            draw.part = part_index;
            ++part.draws;
            part.triangles += primitive.index_count / 3;
            if (materials) {
                const auto material = materials->bind_primitive(
                    scene, instance.source_material_bank_index,
                    primitive.opaque_binding_word);
                if (material)
                    draw.material =
                        identify(*materials, material->material_index);
                draw.miss = ZoneDraw::Miss::stages;
                if (!material) {
                    using Miss = ZoneDraw::Miss;
                    draw.miss =
                        !instance.source_material_bank_index ? Miss::bank
                        : (primitive.opaque_binding_word >> 16) == 0xffff
                            ? Miss::sentinel
                        : material.error().code ==
                                assets::Material2DMErrorCode::
                                    invalid_material_slot
                            ? Miss::slot
                            : Miss::binding;
                    ++part.unresolved_materials;
                } else if (const auto stage =
                               bindings
                                   ? first_cached_stage(
                                         *bindings, material->material_index,
                                         draw.miss)
                                   : std::nullopt;
                           stage && primitive.has_texcoords) {
                    draw.texture = use_texture(stage->token);
                    draw.miss = draw.texture ? ZoneDraw::Miss::none
                                             : ZoneDraw::Miss::budget;
                    draw.sampler = stage->sampler;
                    if (draw.texture)
                        ++part.textured_draws;
                    else
                        ++part.unresolved_stages;
                } else {
                    if (!primitive.has_texcoords)
                        draw.miss = ZoneDraw::Miss::uv;
                    ++part.unresolved_stages;
                }
            }
            include(world,
                    std::span(vertices_).subspan(base + primitive.first_vertex,
                                                 primitive.vertex_count));
            draws_.push_back(draw);
        }
    }
    parts_.push_back(std::move(part));
    return {};
}

ZoneSeamReport ZoneAssembly::seams() const {
    // Edge samples only: tiles of one grid share their borders, never more.
    struct Sample {
        std::size_t tile;
        float height;
    };
    std::unordered_map<std::uint64_t, Sample> seen;
    std::map<std::pair<std::size_t, std::size_t>, double> pairs;
    ZoneSeamReport report;
    for (std::size_t t = 0; t < tiles_.size(); ++t) {
        const auto& tile = tiles_[t];
        for (std::uint32_t r = 0; r < tile.rows; ++r) {
            for (std::uint32_t c = 0; c < tile.columns; ++c) {
                if (r && c && r + 1 < tile.rows && c + 1 < tile.columns)
                    continue;
                const auto p =
                    transform(tile.world,
                              {float(c) * tile.spacing,
                               tile.heights[std::size_t(r) * tile.columns + c],
                               float(r) * tile.spacing});
                const auto qx = std::llround(double(p[0]) / tile.spacing);
                const auto qz = std::llround(double(p[2]) / tile.spacing);
                const auto key = (std::uint64_t(std::uint32_t(qx)) << 32) |
                                 std::uint32_t(qz);
                const float h = p[1];
                const auto [it, inserted] = seen.try_emplace(key, Sample{t, h});
                if (inserted || it->second.tile == t)
                    continue;
                ++report.shared_samples;
                const double difference =
                    std::abs(double(h) - it->second.height);
                report.max_abs_difference =
                    std::max(report.max_abs_difference, difference);
                auto& pair = pairs[{std::min(t, it->second.tile),
                                    std::max(t, it->second.tile)}];
                pair = std::max(pair, difference);
            }
        }
    }
    report.tile_pairs = std::uint32_t(pairs.size());
    for (const auto& [tiles, difference] : pairs) {
        report.exact_pairs += difference == 0.0 ? 1U : 0U;
        report.near_pairs += difference <= 1e-4 ? 1U : 0U;
    }
    return report;
}

Matrix translation(float x, float y, float z) {
    return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, z, 1};
}

Matrix yaw_translation(float yaw, float x, float y, float z) {
    const float c = std::cos(yaw), s = std::sin(yaw);
    return {c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, x, y, z, 1};
}

Matrix multiply(const Matrix& a, const Matrix& b) {
    Matrix r{};
    for (std::size_t i = 0; i < 4; ++i)
        for (std::size_t j = 0; j < 4; ++j) {
            double sum = 0;
            for (std::size_t k = 0; k < 4; ++k)
                sum += double(a[i * 4 + k]) * b[k * 4 + j];
            r[i * 4 + j] = float(sum);
        }
    return r;
}

} // namespace tdur::world
