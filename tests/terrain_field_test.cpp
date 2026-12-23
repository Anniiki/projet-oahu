// Ground queries of the native client against the triangles that
// build_terrain_grid draws, on synthetic tiles only.
#include "fixtures/terrain_heightmap_fixture.hpp"
#include "tdur/assets/terrain_heightmap.hpp"
#include "tdur/world/terrain_field.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

using namespace tdur::assets;
using namespace tdur::world;
using namespace tdur::fixtures;

namespace {
unsigned checks = 0;
unsigned failures = 0;
void check(bool value, const char* description) {
    ++checks;
    if (!value) {
        ++failures;
        std::cerr << "FAIL " << description << '\n';
    }
}

// Non-planar heights, so that the diagonal choice matters.
float saddle(std::uint32_t c, std::uint32_t r) {
    return 4.0f + float((c * 7 + r * 3) % 5) - 2.5f * float(c % 2 * (r % 2));
}

TerrainHeightmap SaddleTile() {
    auto geometry = terrain_geometry();
    for (std::uint32_t row = 0; row < TerrainRows; ++row)
        for (std::uint32_t column = 0; column < TerrainColumns; ++column)
            scene_number(geometry, 0x110 + (row * TerrainColumns + column) * 4,
                         saddle(column, row));
    auto tile = TerrainHeightmap::parse(terrain_scene(), geometry);
    if (!tile)
        throw std::runtime_error("synthetic tile refused");
    return std::move(*tile);
}

// Height of the mesh triangle containing (x, z), by barycentric
// interpolation of the drawn vertices: the reference for the field.
std::optional<double> MeshHeight(const TerrainGridMesh& mesh,
                                 const std::array<float, 3>& origin, double x,
                                 double z) {
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const auto& p0 = mesh.positions[mesh.indices[i]];
        const auto& p1 = mesh.positions[mesh.indices[i + 1]];
        const auto& p2 = mesh.positions[mesh.indices[i + 2]];
        const double ax = p0[0] + origin[0], az = p0[2] + origin[2];
        const double bx = p1[0] + origin[0], bz = p1[2] + origin[2];
        const double cx = p2[0] + origin[0], cz = p2[2] + origin[2];
        const double d = (bz - cz) * (ax - cx) + (cx - bx) * (az - cz);
        const double w0 = ((bz - cz) * (x - cx) + (cx - bx) * (z - cz)) / d;
        const double w1 = ((cz - az) * (x - cx) + (ax - cx) * (z - cz)) / d;
        const double w2 = 1 - w0 - w1;
        if (w0 < -1e-9 || w1 < -1e-9 || w2 < -1e-9)
            continue;
        return origin[1] + w0 * p0[1] + w1 * p1[1] + w2 * p2[1];
    }
    return std::nullopt;
}

void matches_drawn_mesh() {
    const auto tile = SaddleTile();
    for (const std::uint32_t step : {1u, 2u}) {
        const auto mesh = build_terrain_grid(tile, step);
        check(bool(mesh), "synthetic mesh builds");
        if (!mesh)
            return;
        const std::array<float, 3> origin{100.0f, -3.0f, 250.0f};
        TerrainField field;
        check(bool(field.add_tile(tile, origin, step)),
              "tile with an identity instance matrix is accepted");
        // The fixture's instance matrix translates by 7 on X: the field must
        // add it to the sector origin, like ZoneAssembly::add_terrain.
        const auto& m = tile.instance_transform();
        const std::array<float, 3> placed{origin[0] + m[12], origin[1] + m[13],
                                          origin[2] + m[14]};
        check(m[12] == 7.0f, "fixture instance translation is 7 on X");
        const double width = (TerrainColumns - 1) * tile.spacing();
        const double depth = (TerrainRows - 1) * tile.spacing();
        bool all_inside = true, all_equal = true;
        double worst = 0;
        for (int i = 0; i <= 60; ++i)
            for (int j = 0; j <= 40; ++j) {
                const double x = placed[0] + width * i / 60.0;
                const double z = placed[2] + depth * j / 40.0;
                const auto ground = field.sample(x, z);
                const auto reference = MeshHeight(*mesh, placed, x, z);
                all_inside = all_inside && ground && reference;
                if (ground && reference) {
                    const double e = std::abs(ground->height - *reference);
                    worst = std::max(worst, e);
                    all_equal = all_equal && e < 1e-4;
                }
            }
        check(all_inside, "every point of the extent has ground");
        check(all_equal, step == 1
                             ? "field equals the drawn triangles at step 1"
                             : "field equals the drawn triangles at step 2");
        (void)worst;
    }
}

void normals_and_planes() {
    // Plane y = 2 + 0.5 x - 0.25 z on a 3 x 3 grid of spacing 2.
    std::vector<float> heights;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            heights.push_back(2.0f + 0.5f * (2.0f * c) - 0.25f * (2.0f * r));
    TerrainField field;
    check(bool(field.add_grid({10, 1, 20}, 2.0f, 3, 3, heights, 1)),
          "raw grid accepted");
    const auto g = field.sample(11.3, 22.7);
    check(g && std::abs(g->height - (1 + 2 + 0.5 * 1.3 - 0.25 * 2.7)) < 1e-5,
          "planar height with origin offset");
    const double len = std::sqrt(0.25 + 1 + 0.0625);
    check(g && std::abs(g->normal[0] + 0.5 / len) < 1e-6 &&
              std::abs(g->normal[1] - 1 / len) < 1e-6 &&
              std::abs(g->normal[2] - 0.25 / len) < 1e-6,
          "upward unit normal of the slope");
    const auto corner = field.sample(14.0, 24.0);
    check(corner && std::abs(corner->height - (1 + 2 + 2 - 1)) < 1e-5,
          "far corner is inside the closed extent");
    check(!field.sample(9.999, 21.0) && !field.sample(12.0, 24.001),
          "outside every tile: no ground is invented");
    check(!field.sample(std::nan(""), 21.0), "non-finite query refused");
}

void tile_order_and_refusals() {
    TerrainField field;
    const std::vector<float> low(4, 1.0f), high(4, 5.0f);
    (void)field.add_grid({0, 0, 0}, 10.0f, 2, 2, low, 1);
    (void)field.add_grid({10, 0, 0}, 10.0f, 2, 2, high, 1);
    const auto seam = field.sample(10.0, 5.0);
    check(seam && seam->tile == 0 && seam->height == 1.0f,
          "on a shared border the first tile answers");
    const auto second = field.sample(15.0, 5.0);
    check(second && second->tile == 1 && second->height == 5.0f,
          "the second tile answers inside its own extent");
    check(field.tile_count() == 2, "two tiles");
    check(!field.add_grid({0, 0, 0}, 0.0f, 2, 2, low, 1),
          "zero spacing refused");
    check(!field.add_grid({0, 0, 0}, 1.0f, 2, 3, low, 1),
          "height count mismatch refused");
    check(
        !field.add_grid({0, 0, 0}, 1.0f, 4, 4, std::vector<float>(16, 0.0f), 2),
        "step that does not divide the grid refused");
    std::vector<float> bad(4, 0.0f);
    bad[3] = std::nanf("");
    check(!field.add_grid({0, 0, 0}, 1.0f, 2, 2, bad, 1),
          "non-finite height refused");
    check(field.tile_count() == 2, "refusals add no tile");
}
} // namespace

int main() {
    try {
        matches_drawn_mesh();
        normals_and_planes();
        tile_order_and_refusals();
    } catch (const std::exception& error) {
        std::cerr << "FAIL exception " << error.what() << '\n';
        ++failures;
    }
    std::cout << checks - failures << '/' << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
