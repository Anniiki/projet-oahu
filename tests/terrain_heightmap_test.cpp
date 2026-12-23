#include "fixtures/terrain_heightmap_fixture.hpp"
#include "tdur/assets/bank_archive.hpp"
#include "tdur/assets/terrain_heightmap.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
#include <optional>
#include <string>

using namespace tdur::assets;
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
bool close(float a, double b) { return std::abs(double(a) - b) < 0.0001; }

bool refused(const Data& scene, const Data& geometry,
             TerrainHeightmapErrorCode code,
             TerrainHeightmapLimits limits = {}) {
    const auto result = TerrainHeightmap::parse(scene, geometry, limits);
    return !result && result.error().code == code;
}

void accepted() {
    const auto scene = terrain_scene();
    const auto geometry = terrain_geometry();
    const auto map = TerrainHeightmap::parse(scene, geometry);
    check(bool(map), "synthetic terrain tile parses");
    if (!map) {
        std::cerr << map.error().detail << " at " << map.error().offset << '\n';
        return;
    }
    check(std::string(reinterpret_cast<const char*>(map->key().data()), 6) ==
              "GROUND",
          "shared OBJA/GEOA key is exposed");
    check(map->header_words() == std::array<std::uint32_t, 4>{0, 0, 0, 1},
          "HMAP header words are kept raw");
    check(close(map->bounding_sphere()[0], 3.0) &&
              close(map->bounding_sphere()[1], 110.0) &&
              close(map->bounding_sphere()[2], 1.5) &&
              close(map->bounding_sphere()[3], 120.0),
          "stored bounding sphere is exposed unchanged");
    check(map->patches_x() == 2 && map->patches_z() == 1 &&
              map->patch_cells() == 2 && close(map->spacing(), 1.5),
          "patch grid and spacing are read");
    check(map->samples_x() == TerrainColumns &&
              map->samples_z() == TerrainRows &&
              map->heights().size() == TerrainColumns * TerrainRows,
          "sample grid derives from patches * cells + 1");
    bool heights = true;
    for (std::uint32_t row = 0; row < TerrainRows; ++row)
        for (std::uint32_t column = 0; column < TerrainColumns; ++column)
            heights = heights &&
                      map->height(column, row) == terrain_height(column, row);
    check(heights, "heights are row-major: column = X, row = Z");
    check(map->patch_records().size() == 2 &&
              close(map->patch_records()[0][0], 0.5) &&
              close(map->patch_records()[1][4], 9.5),
          "patch records keep source order");
    check(close(map->instance_transform()[12], 7.0) &&
              close(map->instance_transform()[0], 1.0),
          "stored instance matrix is exposed without composition");
    check(map->material_keys().size() == 2 &&
              std::string(reinterpret_cast<const char*>(
                              map->material_keys()[1].key.data()),
                          5) == "TER_B" &&
              map->material_keys()[0].opaque_tail[0] == std::byte{0x11},
          "INS MBNK keys and opaque tails are exposed");
    check(map->primitive_binding_word() == 0x10000,
          "PRIM binding word is kept raw");

    const auto grid = build_terrain_grid(*map);
    check(bool(grid), "full-resolution grid builds");
    if (grid) {
        check(grid->positions.size() == 15 && grid->texcoords.size() == 15 &&
                  grid->indices.size() == 4 * 2 * 6,
              "two triangles per cell");
        check(
            std::ranges::equal(std::span(grid->indices).first(6),
                               std::array<std::uint32_t, 6>{0, 5, 6, 0, 6, 1}),
            "declared diagonal and winding of the first cell");
        const auto& last = grid->positions.back();
        check(close(last[0], 6.0) && close(last[1], terrain_height(4, 2)) &&
                  close(last[2], 3.0),
              "grid positions use spacing on X/Z and heights on Y");
        check(close(grid->texcoords.back()[0], 1.0) &&
                  close(grid->texcoords.back()[1], 1.0) &&
                  close(grid->texcoords[1][0], 0.25),
              "declared UV policy spans the tile once");
    }
    const auto coarse = build_terrain_grid(*map, 2);
    check(coarse && coarse->positions.size() == 6 &&
              coarse->indices.size() == 12 &&
              close(coarse->positions[1][0], 3.0) &&
              close(coarse->positions[1][1], terrain_height(2, 0)),
          "step 2 keeps every second sample");
    check(!build_terrain_grid(*map, 3) && !build_terrain_grid(*map, 0),
          "a step that does not divide the grid is refused");
}

void refusals() {
    const auto scene = terrain_scene();
    const auto geometry = terrain_geometry();
    bool truncation = true;
    for (std::size_t size = 0; size < scene.size(); size += 4) {
        const Data cut(scene.begin(), scene.begin() + std::ptrdiff_t(size));
        truncation = truncation && !TerrainHeightmap::parse(cut, geometry);
    }
    for (std::size_t size = 0; size < geometry.size(); size += 4) {
        const Data cut(geometry.begin(),
                       geometry.begin() + std::ptrdiff_t(size));
        truncation = truncation && !TerrainHeightmap::parse(scene, cut);
    }
    check(truncation, "every truncation of either file is refused");

    auto compact = geometry;
    compact.erase(compact.begin() + 0x160, compact.begin() + 0x170);
    scene_word(compact, 8, std::uint32_t(compact.size()));
    check(TerrainHeightmap::parse(scene, compact).has_value(),
          "four-root geometry with no MORA");
    scene_text(compact, 0x160, "MORA");
    check(
        refused(scene, compact, TerrainHeightmapErrorCode::unsupported_layout),
        "REAL is mandatory even in compact geometry");
    auto version = scene;
    scene_word(version, 0, 3);
    check(refused(version, geometry,
                  TerrainHeightmapErrorCode::unsupported_version),
          "unknown scene version is refused");
    auto key = geometry;
    key[0x30] = std::byte{'X'};
    check(refused(scene, key, TerrainHeightmapErrorCode::key_mismatch),
          "GEOA key different from OBJA is refused");
    auto real = scene;
    scene_word(real, 0x1ec, 0);
    check(refused(real, geometry, TerrainHeightmapErrorCode::invalid_reference),
          "interpreted pointer absent from REAL is refused");
    auto grid = scene;
    scene_word(grid, 0xb0, 3);
    check(
        refused(grid, geometry, TerrainHeightmapErrorCode::unsupported_layout),
        "HMAP size different from its patch grid is refused");
    auto cells = scene;
    scene_word(cells, 0xb8, 3);
    check(refused(cells, geometry, TerrainHeightmapErrorCode::invalid_grid),
          "DXVB size different from the sample grid is refused");
    auto spacing = scene;
    scene_number(spacing, 0xbc, -1.0f);
    check(refused(spacing, geometry, TerrainHeightmapErrorCode::invalid_grid),
          "non-positive spacing is refused");
    auto nan = geometry;
    scene_number(nan, 0x114, std::numeric_limits<float>::quiet_NaN());
    check(refused(scene, nan, TerrainHeightmapErrorCode::non_finite_value),
          "non-finite height is refused");
    auto type = geometry;
    scene_word(type, 0x64, 4);
    check(refused(scene, type, TerrainHeightmapErrorCode::unsupported_layout),
          "strip PRIM type is not read as a heightmap");
    auto count = scene;
    scene_word(count, 0x17c, 0x20000);
    check(
        refused(count, geometry, TerrainHeightmapErrorCode::unsupported_layout),
        "instance with two object entries is refused");
    auto bank = scene;
    scene_word(bank, 0x174, 0x30);
    check(refused(bank, geometry, TerrainHeightmapErrorCode::invalid_reference),
          "INS bank reference outside the MBNK chunks is refused");
    auto stream = geometry;
    scene_word(stream, 0xd8, 0x114);
    check(refused(scene, stream, TerrainHeightmapErrorCode::invalid_reference),
          "height stream not at the DXVB payload start is refused");
    TerrainHeightmapLimits samples;
    samples.max_samples_per_side = 4;
    check(refused(scene, geometry, TerrainHeightmapErrorCode::invalid_grid,
                  samples),
          "sample budget is enforced before allocation");
    TerrainHeightmapLimits bytes;
    bytes.max_file_bytes = 64;
    check(refused(scene, geometry, TerrainHeightmapErrorCode::resource_limit,
                  bytes),
          "file byte budget is enforced");
}

// Optional manual pass over local official banks (never run by CTest).
void official(const std::filesystem::path& path) {
    auto bank = BankArchive::read_file(path);
    check(bool(bank), "official bank opens read-only");
    if (!bank)
        return;
    const auto stem = path.stem().string();
    std::optional<std::size_t> scene_member, geometry_member;
    for (std::size_t i = 0; i < bank->entries().size(); ++i) {
        const auto& name = bank->entries()[i].name;
        if (name == stem + ".3DD")
            scene_member = i;
        if (name == stem + ".3DG")
            geometry_member = i;
    }
    check(scene_member && geometry_member, "official terrain pair is present");
    if (!scene_member || !geometry_member)
        return;
    const auto scene = bank->stored_bytes(*scene_member);
    const auto geometry = bank->stored_bytes(*geometry_member);
    const auto map = TerrainHeightmap::parse(*scene, *geometry);
    check(bool(map), "official terrain tile parses");
    if (!map) {
        std::cerr << map.error().detail << '\n';
        return;
    }
    const auto [low, high] = std::ranges::minmax(map->heights());
    const auto half_x = 0.5 * map->spacing() * (map->samples_x() - 1);
    const auto half_z = 0.5 * map->spacing() * (map->samples_z() - 1);
    const auto radius =
        std::sqrt(half_x * half_x + half_z * half_z +
                  0.25 * double(high - low) * double(high - low));
    std::cout << "official=" << path.filename().string()
              << " samples=" << map->samples_x() << "x" << map->samples_z()
              << " spacing=" << map->spacing() << " height_min=" << low
              << " height_max=" << high
              << " sphere_y=" << map->bounding_sphere()[1]
              << " mid_y=" << 0.5 * (double(low) + high)
              << " sphere_r=" << map->bounding_sphere()[3]
              << " r_from_heights=" << radius << '\n';
}
} // namespace

int main(int argc, char** argv) {
    accepted();
    refusals();
    for (int i = 1; i < argc; ++i)
        official(std::filesystem::path(argv[i]));
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
