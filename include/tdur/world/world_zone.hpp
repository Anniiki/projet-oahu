#pragma once

#include "tdur/assets/material_textures.hpp"
#include "tdur/assets/scene_mesh.hpp"
#include "tdur/assets/terrain_heightmap.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tdur::assets {
class BankArchive;
}

namespace tdur::world {

// Grid dimensions supplied by the host. The reconstructed 705190 checks
// coordinates against them; Hawai uses 11 x 9 areas of 8 x 8 sectors (the
// native property index multiplies by 11 and 8, and the level banks follow
// that tree). These values are host inputs, not read from a game structure.
struct WorldGrid {
    std::int32_t areas_x = 11;
    std::int32_t areas_y = 9;
    std::int32_t sectors_x = 8;
    std::int32_t sectors_y = 8;
};

struct SectorCoordinate {
    std::int32_t area_x{};
    std::int32_t area_y{};
    std::int32_t sector_x{};
    std::int32_t sector_y{};
    friend bool operator==(SectorCoordinate, SectorCoordinate) = default;
};

// What the reconstructed caller 705190 hands to its loader 706030.
struct SectorLocation {
    SectorCoordinate coordinate;
    // Formatted by format_world_path, native backslashes kept:
    // "Area-x\\Area-x-y\\Sector-x-y-sx-sy" and "Sector-x-y-sx-sy".
    std::string path;
    std::string name;
    std::uint32_t area_x_bits{};
    std::uint32_t area_y_bits{};
    std::uint32_t sector_x_bits{};
    std::uint32_t sector_y_bits{};
    std::uint32_t scale_bits{};
    // Host reading of the two sector words as the tile origin on world X and
    // Z. Established by the seam measurement, not by the loader.
    [[nodiscard]] std::array<float, 3> origin() const noexcept {
        return {float(std::int32_t(sector_x_bits)), 0.0f,
                float(std::int32_t(sector_y_bits))};
    }
};

// Runs the reconstructed 705190 with host ports that capture its 706030
// call. Coordinates outside the grid take the native invalid branch and are
// refused here. The reset port is a no-op on a fresh host slot.
[[nodiscard]] std::expected<SectorLocation, std::string>
locate_sector_705190(const WorldGrid& grid, SectorCoordinate coordinate);

// Bank file relative to the bank root, as 706030 formats it
// ("%sLevel\\%s\\%s.bnk"), with '/' separators for the host filesystem.
[[nodiscard]] std::string sector_bank_path(const SectorLocation& location,
                                           std::string_view level);

// Host streaming policy (not the original visibility rule):
// every sector whose 768-unit tile intersects the disc, located through
// locate_sector_705190 and sorted by distance from the centre.
[[nodiscard]] std::expected<std::vector<SectorLocation>, std::string>
sectors_near(const WorldGrid& grid, float world_x, float world_z, float radius);

struct ZoneVertex {
    std::array<float, 3> position;
    std::array<float, 2> texcoord;
};

// Exact file bytes, in disk order. Neither key is a program digest.
struct MaterialIdentity {
    assets::Material2DMKey key{};
    std::optional<assets::Material2DMKey> family;
    std::array<std::byte, 12> render_state{};
    std::uint32_t layer_count{};
    bool operator==(const MaterialIdentity&) const = default;
};

// One triangle-list range with a row-vector local-to-world matrix.
struct ZoneDraw {
    std::uint32_t first_index{};
    std::uint32_t index_count{};
    assets::Scene3DDMatrix world{};
    // Index into ZoneAssembly::textures(), when a stage was resolved.
    std::optional<std::uint32_t> texture;
    assets::MaterialTextureSampler sampler;
    std::uint32_t part{};
    std::optional<MaterialIdentity> material;
    enum class Miss {
        none,
        library,
        binding,
        uv,
        stages,
        suppressed,
        key,
        empty,
        budget,
        bank,
        sentinel,
        slot
    };
    Miss miss{Miss::library};
};

// Texture candidate of a material collection: one 2DB member of a bank.
struct ZoneTexture {
    std::shared_ptr<const assets::BankArchive> bank;
    std::size_t member{};
    assets::Texture2DBKey key{};
};

// What the assembly drew, for the report.
struct ZonePart {
    std::string label;
    std::uint32_t draws{};
    std::uint32_t textured_draws{};
    std::uint32_t unresolved_materials{};
    std::uint32_t unresolved_stages{};
    std::uint32_t triangles{};
};

struct ZoneSeamReport {
    std::uint64_t shared_samples{};
    double max_abs_difference{};
    std::uint32_t tile_pairs{};
    // Pairs whose coincident samples are all bit-identical heights, and
    // pairs whose largest difference stays within 1e-4 (float rounding).
    std::uint32_t exact_pairs{};
    std::uint32_t near_pairs{};
};

// Backend-independent assembly of terrain tiles and scene instances into
// one vertex/index buffer. Texture choice is an inspection policy of this
// project: the first active stage that binds a cached texture. It is not
// the original program or stage composition.
class ZoneAssembly {
  public:
    // Registers every parsable 2DB member of a bank as a candidate and
    // returns the resources to pass to MaterialTextureBindings::rebind.
    [[nodiscard]] std::vector<assets::MaterialTextureResource>
    register_textures(std::shared_ptr<const assets::BankArchive> bank);
    // One explicit candidate; token = candidate index.
    [[nodiscard]] assets::MaterialTextureResource
    register_texture(std::shared_ptr<const assets::BankArchive> bank,
                     std::size_t member, const assets::Texture2DBKey& key);

    // Terrain tile placed by its sector origin (instance matrix, then the
    // origin translation). Material through MBNK slot PRIM bits 16..31.
    [[nodiscard]] std::expected<void, std::string>
    add_terrain(const assets::TerrainHeightmap& tile,
                const std::array<float, 3>& origin, std::uint32_t step,
                const assets::Material2DM* materials,
                const assets::MaterialTextureBindings* bindings,
                std::string label);

    // Explicit SceneMesh selection, each composed matrix followed by place.
    [[nodiscard]] std::expected<void, std::string> add_scene(
        const assets::Scene3DD& scene, std::span<const std::byte> geometry,
        std::span<const assets::SceneMeshSelection> selection,
        const assets::Scene3DDMatrix& place,
        const assets::Material2DM* materials,
        const assets::MaterialTextureBindings* bindings, std::string label);

    // Height continuity of the placed tiles on coincident sample positions.
    [[nodiscard]] ZoneSeamReport seams() const;

    [[nodiscard]] std::span<const ZoneVertex> vertices() const noexcept {
        return vertices_;
    }
    [[nodiscard]] std::span<const std::uint32_t> indices() const noexcept {
        return indices_;
    }
    [[nodiscard]] std::span<const ZoneDraw> draws() const noexcept {
        return draws_;
    }
    [[nodiscard]] std::span<const ZonePart> parts() const noexcept {
        return parts_;
    }
    // Only the candidates referenced by a draw, in first-use order.
    [[nodiscard]] std::span<const ZoneTexture> textures() const noexcept {
        return used_;
    }
    [[nodiscard]] const std::array<float, 3>& minimum() const noexcept {
        return minimum_;
    }
    [[nodiscard]] const std::array<float, 3>& maximum() const noexcept {
        return maximum_;
    }

  private:
    struct PlacedTile {
        assets::Scene3DDMatrix world;
        float spacing;
        std::uint32_t columns;
        std::uint32_t rows;
        std::vector<float> heights;
    };
    std::optional<std::uint32_t> use_texture(std::uint64_t token);
    void include(const assets::Scene3DDMatrix& world,
                 std::span<const ZoneVertex> local);
    std::vector<ZoneVertex> vertices_;
    std::vector<std::uint32_t> indices_;
    std::vector<ZoneDraw> draws_;
    std::vector<ZonePart> parts_;
    std::vector<ZoneTexture> candidates_;
    std::vector<std::optional<std::uint32_t>> candidate_slot_;
    std::vector<ZoneTexture> used_;
    std::vector<PlacedTile> tiles_;
    std::array<float, 3> minimum_{3.4e38f, 3.4e38f, 3.4e38f};
    std::array<float, 3> maximum_{-3.4e38f, -3.4e38f, -3.4e38f};
};

// Row-vector helpers: translation and rotation about +Y (radians).
[[nodiscard]] assets::Scene3DDMatrix translation(float x, float y, float z);
[[nodiscard]] assets::Scene3DDMatrix yaw_translation(float yaw, float x,
                                                     float y, float z);
[[nodiscard]] assets::Scene3DDMatrix multiply(const assets::Scene3DDMatrix& a,
                                              const assets::Scene3DDMatrix& b);

} // namespace tdur::world
