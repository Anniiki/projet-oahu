#include "tdur/world/terrain_field.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace tdur::world {

std::expected<void, std::string>
TerrainField::add_tile(const assets::TerrainHeightmap& tile,
                       const std::array<float, 3>& origin, std::uint32_t step) {
    const auto& m = tile.instance_transform();
    // Row-vector matrix: the 3 x 3 linear part must be the identity.
    for (std::size_t row = 0; row < 3; ++row)
        for (std::size_t column = 0; column < 4; ++column) {
            const float expected = row == column ? 1.0f : 0.0f;
            if (m[row * 4 + column] != expected)
                return std::unexpected(
                    "Terrain instance matrix is not a pure translation");
        }
    if (m[15] != 1.0f)
        return std::unexpected(
            "Terrain instance matrix is not a pure translation");
    return add_grid({origin[0] + m[12], origin[1] + m[13], origin[2] + m[14]},
                    tile.spacing(), tile.samples_x(), tile.samples_z(),
                    tile.heights(), step);
}

std::expected<void, std::string>
TerrainField::add_grid(const std::array<float, 3>& origin, float spacing,
                       std::uint32_t samples_x, std::uint32_t samples_z,
                       std::span<const float> heights, std::uint32_t step) {
    for (const auto value : origin)
        if (!std::isfinite(value))
            return std::unexpected("Terrain origin must be finite");
    if (!std::isfinite(spacing) || spacing <= 0)
        return std::unexpected("Terrain spacing must be finite and positive");
    if (samples_x < 2 || samples_z < 2 || samples_x > 65'537 ||
        samples_z > 65'537)
        return std::unexpected("Terrain grid must have 2..65537 samples");
    if (heights.size() != std::size_t(samples_x) * samples_z)
        return std::unexpected("Terrain height count does not match");
    if (!step || (samples_x - 1) % step || (samples_z - 1) % step)
        return std::unexpected("Terrain step must divide the sample grid");
    Tile tile;
    tile.origin_x = origin[0];
    tile.origin_y = origin[1];
    tile.origin_z = origin[2];
    tile.cell = double(spacing) * step;
    tile.cells_x = (samples_x - 1) / step;
    tile.cells_z = (samples_z - 1) / step;
    tile.heights.reserve(std::size_t(tile.cells_x + 1) * (tile.cells_z + 1));
    for (std::uint32_t r = 0; r <= tile.cells_z; ++r)
        for (std::uint32_t c = 0; c <= tile.cells_x; ++c) {
            const float h =
                heights[std::size_t(r * step) * samples_x + c * step];
            if (!std::isfinite(h))
                return std::unexpected("Terrain heights must be finite");
            tile.heights.push_back(h);
        }
    tiles_.push_back(std::move(tile));
    return {};
}

std::optional<GroundSample> TerrainField::sample(double x, double z) const {
    if (!std::isfinite(x) || !std::isfinite(z))
        return std::nullopt;
    for (std::size_t t = 0; t < tiles_.size(); ++t) {
        const auto& tile = tiles_[t];
        const double u = (x - tile.origin_x) / tile.cell;
        const double v = (z - tile.origin_z) / tile.cell;
        if (u < 0 || v < 0 || u > tile.cells_x || v > tile.cells_z)
            continue;
        const auto c =
            std::min<std::uint32_t>(std::uint32_t(u), tile.cells_x - 1);
        const auto r =
            std::min<std::uint32_t>(std::uint32_t(v), tile.cells_z - 1);
        const double fu = u - c, fv = v - r;
        const auto at = [&](std::uint32_t cc, std::uint32_t rr) {
            return double(
                tile.heights[std::size_t(rr) * (tile.cells_x + 1) + cc]);
        };
        const double ha = at(c, r), hb = at(c + 1, r);
        const double hd = at(c, r + 1), he = at(c + 1, r + 1);
        // Triangles (a, d, e) for fv >= fu and (a, e, b) otherwise, the
        // index order of build_terrain_grid.
        double dhu, dhv;
        if (fv >= fu) {
            dhu = he - hd;
            dhv = hd - ha;
        } else {
            dhu = hb - ha;
            dhv = he - hb;
        }
        const double height = tile.origin_y + ha + fu * dhu + fv * dhv;
        // Upward normal of the plane y = h(x, z).
        const double gx = dhu / tile.cell, gz = dhv / tile.cell;
        const double length = std::sqrt(gx * gx + 1.0 + gz * gz);
        GroundSample result;
        result.height = float(height);
        result.normal = {float(-gx / length), float(1.0 / length),
                         float(-gz / length)};
        result.tile = std::uint32_t(t);
        return result;
    }
    return std::nullopt;
}

} // namespace tdur::world
