#pragma once

#include "tdur/assets/terrain_heightmap.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tdur::world {

// Ground under a world point: height and upward unit normal of the drawn
// triangle, and the tile that answered.
struct GroundSample {
    float height{};
    std::array<float, 3> normal{0, 1, 0};
    std::uint32_t tile{};
};

// Ground queries of the native client over the terrain tiles of a
// loaded zone. The surface is exactly the one ZoneAssembly draws: tiles
// placed by their instance matrix then their sector origin, and the
// triangles of build_terrain_grid at the same step (diagonal from (c, r) to
// (c+1, r+1)). That tessellation is an inspection policy, not the
// game's; collision meshes, road surfaces and objects are not part of it.
class TerrainField {
  public:
    // Same placement as ZoneAssembly::add_terrain. Only tiles whose stored
    // instance matrix is a pure translation are accepted (every tile read on
    // the PC copy has the identity); another matrix is refused rather than
    // approximated.
    [[nodiscard]] std::expected<void, std::string>
    add_tile(const assets::TerrainHeightmap& tile,
             const std::array<float, 3>& origin, std::uint32_t step);

    // Raw grid: samples_x * samples_z heights, row-major (column +X, row
    // +Z), spacing between samples, placed at origin. (samples - 1) must
    // divide by step.
    [[nodiscard]] std::expected<void, std::string>
    add_grid(const std::array<float, 3>& origin, float spacing,
             std::uint32_t samples_x, std::uint32_t samples_z,
             std::span<const float> heights, std::uint32_t step);

    // First tile, in insertion order, whose closed extent contains (x, z).
    // Empty outside every tile: the caller must refuse, not invent ground.
    [[nodiscard]] std::optional<GroundSample> sample(double x, double z) const;

    [[nodiscard]] std::size_t tile_count() const noexcept {
        return tiles_.size();
    }

  private:
    struct Tile {
        double origin_x{}, origin_y{}, origin_z{};
        double cell{}; // spacing * step
        std::uint32_t cells_x{}, cells_z{};
        std::vector<float> heights; // (cells_x + 1) * (cells_z + 1)
    };
    std::vector<Tile> tiles_;
};

} // namespace tdur::world
