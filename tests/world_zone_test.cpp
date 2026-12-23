#include "fixtures/material_layer_list_fixture.hpp"
#include "fixtures/material_textures_fixture.hpp"
#include "fixtures/scene_mesh_fixture.hpp"
#include "fixtures/terrain_heightmap_fixture.hpp"
#include "tdur/world/world_zone.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>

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
bool close(double a, double b) { return std::abs(a - b) < 0.0001; }

void location() {
    const WorldGrid grid;
    const auto odd = locate_sector_705190(grid, {3, 4, 0, 3});
    check(bool(odd), "sector inside the 11 x 9 x 8 x 8 grid is located");
    if (odd) {
        check(odd->path == "Area-3\\Area-3-4\\Sector-3-4-0-3" &&
                  odd->name == "Sector-3-4-0-3",
              "705190 formats the sector path and name");
        check(odd->area_x_bits == 3u * 8 * 768 &&
                  odd->area_y_bits == 4u * 8 * 768,
              "area words are width*x*768 and height*y*768");
        check(odd->sector_x_bits == (3u * 8 + 0) * 768 + 384 &&
                  odd->sector_y_bits == (4u * 8 + 3) * 768,
              "odd sector rows are shifted by half a sector on X");
        check(odd->scale_bits == 0x40400000, "sector scale literal 3.0");
        check(sector_bank_path(*odd, "Hawai") ==
                  "Level/Hawai/Area-3/Area-3-4/Sector-3-4-0-3.bnk",
              "706030 bank format with host separators");
        const auto origin = odd->origin();
        check(close(origin[0], 18816) && close(origin[2], 26880) &&
                  origin[1] == 0.0f,
              "origin reads the sector words on X and Z");
    }
    const auto even = locate_sector_705190(grid, {3, 4, 5, 4});
    check(even && even->sector_x_bits == (24u + 5) * 768 &&
              even->sector_y_bits == (32u + 4) * 768,
          "even rows are not shifted");
    check(!locate_sector_705190(grid, {11, 0, 0, 0}) &&
              !locate_sector_705190(grid, {0, 9, 0, 0}) &&
              !locate_sector_705190(grid, {0, 0, 8, 0}) &&
              !locate_sector_705190(grid, {0, 0, 0, 8}) &&
              !locate_sector_705190(grid, {-1, 0, 0, 0}),
          "coordinates outside the grid take the invalid branch");
    WorldGrid bad;
    bad.areas_x = 0;
    check(!locate_sector_705190(bad, {0, 0, 0, 0}),
          "empty host grid is refused");
}

void nearby() {
    const WorldGrid grid;
    const auto single = sectors_near(grid, 18816 + 384, 26880 + 384, 0);
    check(single && single->size() == 1 &&
              single->front().coordinate == SectorCoordinate{3, 4, 0, 3},
          "radius zero inside an odd-row tile selects that tile only");
    const auto around = sectors_near(grid, 18816 + 384, 26880 + 384, 800);
    check(around && around->size() >= 7 &&
              around->front().coordinate == SectorCoordinate{3, 4, 0, 3},
          "nearest tile first, staggered neighbours included");
    if (around) {
        bool intersect = true;
        for (const auto& item : *around) {
            const auto o = item.origin();
            const double nx = std::clamp(19200.0, double(o[0]), o[0] + 768.0);
            const double nz = std::clamp(27264.0, double(o[2]), o[2] + 768.0);
            intersect =
                intersect && std::hypot(nx - 19200.0, nz - 27264.0) <= 800.0;
        }
        check(intersect, "every selected tile intersects the disc");
    }
    const auto corner = sectors_near(grid, 10, 10, 100);
    check(corner && corner->size() == 1, "grid edge clamps the search");
    check(!sectors_near(grid, 0, 0, -1) && !sectors_near(grid, NAN, 0, 1),
          "invalid centre or radius is refused");
}

Data terrain_with_key(const material::Key& key) {
    auto scene = terrain_scene();
    std::copy(key.begin(), key.end(), scene.begin() + 0x40);
    return scene;
}

void assembly() {
    const auto materials_bytes = material_textures::fixture();
    const auto materials = Material2DM::parse(materials_bytes);
    check(bool(materials), "material fixture parses");
    if (!materials)
        return;
    auto bindings = MaterialTextureBindings::from_materials(*materials);
    check(bool(bindings), "material bindings decode");
    if (!bindings)
        return;
    ZoneAssembly zone;
    const auto resource =
        zone.register_texture(nullptr, 7, material_textures::SlotKeys[0]);
    check(resource.token == 0, "first candidate token");
    check(bindings->rebind(std::array{resource}).has_value(),
          "candidate rebinds its key");

    const auto geometry = terrain_geometry();
    const auto known =
        TerrainHeightmap::parse(terrain_with_key(material::Keys[0]), geometry);
    const auto unknown = TerrainHeightmap::parse(terrain_scene(), geometry);
    check(known && unknown, "terrain tiles parse");
    if (!known || !unknown)
        return;
    check(zone.add_terrain(*known, {100, 0, 50}, 1, &*materials, &*bindings,
                           "tile A")
              .has_value(),
          "first tile is assembled");
    check(zone.draws().size() == 1 && zone.draws()[0].texture == 0u &&
              zone.textures().size() == 1 && zone.textures()[0].member == 7,
          "MBNK slot 1 -> MAT -> first cached stage -> candidate");
    const auto& mat = zone.draws()[0].material;
    check(mat && mat->key == material::Keys[0] && mat->family &&
              mat->layer_count == 1,
          "full MAT key and type-2 family");

    check(zone.parts()[0].textured_draws == 1 &&
              zone.parts()[0].triangles == 16,
          "part report counts the textured tile");
    check(close(zone.draws()[0].world[12], 107) &&
              close(zone.draws()[0].world[14], 50),
          "instance matrix then sector origin");
    check(close(zone.minimum()[0], 107) && close(zone.maximum()[0], 113) &&
              close(zone.minimum()[1], 10) && close(zone.maximum()[1], 214),
          "bounds use placed vertices");

    // Second tile shares its X edge: heights there differ by 4 units.
    check(zone.add_terrain(*unknown, {106, 0, 50}, 1, &*materials, &*bindings,
                           "tile B")
              .has_value(),
          "second tile is assembled");
    check(zone.parts()[1].unresolved_materials == 1 &&
              !zone.draws()[1].material && !zone.draws()[1].texture &&
              zone.draws()[1].miss == ZoneDraw::Miss::binding,
          "unresolved MBNK key leaves the tile untextured and counted");
    check(zone.indices()[zone.draws()[1].first_index] == 15,
          "second tile indices are rebased");
    const auto seams = zone.seams();
    check(seams.shared_samples == 3 && seams.tile_pairs == 1 &&
              seams.exact_pairs == 0 && seams.near_pairs == 0 &&
              close(seams.max_abs_difference, 4.0),
          "seam measurement compares coincident edge samples");

    ZoneAssembly matching;
    auto flat = geometry;
    for (std::uint32_t i = 0; i < 15; ++i)
        scene_number(flat, 0x110 + i * 4, 5.0f);
    const auto flat_tile = TerrainHeightmap::parse(terrain_scene(), flat);
    check(flat_tile &&
              matching.add_terrain(*flat_tile, {0, 0, 0}, 2, nullptr, nullptr,
                                   "flat A") &&
              matching.add_terrain(*flat_tile, {0, 0, 3}, 2, nullptr, nullptr,
                                   "flat B"),
          "untextured tiles assemble without materials");
    const auto flat_seams = matching.seams();
    check(flat_seams.shared_samples == 5 && flat_seams.exact_pairs == 1 &&
              flat_seams.near_pairs == 1 &&
              flat_seams.max_abs_difference == 0.0,
          "continuous tiles report a zero seam");

    // Scene instances: the shared quad of the scene fixture, placed.
    const auto scene_bytes = scene_mesh_scene();
    const auto scene = Scene3DD::parse(scene_bytes);
    const auto quad = scene_mesh_geometry(true);
    check(bool(scene), "scene fixture parses");
    if (!scene)
        return;
    const std::array<SceneMeshSelection, 1> pick{SceneMeshSelection{1, {}}};
    ZoneAssembly objects;
    check(objects
              .add_scene(*scene, quad, pick, translation(1000, 0, 0), nullptr,
                         nullptr, "objects")
              .has_value(),
          "scene selection is assembled");
    check(objects.draws().size() == 1 && objects.parts()[0].draws == 1 &&
              objects.draws()[0].world[12] > 1000.0f,
          "composed instance matrix then placement");
    const std::array<SceneMeshSelection, 1> wrong{SceneMeshSelection{0, {}}};
    check(!objects.add_scene(*scene, quad, wrong, translation(0, 0, 0), nullptr,
                             nullptr, "none"),
          "SceneMesh refusals are reported");
}

void layer_list_terrain() {
    // Type-1 PAR: the first listed LAY (TEX_D) gives the inspection map.
    const auto library_bytes = layer_list_library();
    const auto library = Material2DM::parse(library_bytes);
    check(bool(library), "layer-list library parses");
    if (!library)
        return;
    auto scene = terrain_scene();
    scene_text(scene, 0x40, "GROUND");
    const auto tile = TerrainHeightmap::parse(scene, terrain_geometry());
    check(bool(tile), "terrain tile keyed GROUND parses");
    if (!tile)
        return;
    ZoneAssembly zone;
    Texture2DBKey tex_c{}, tex_d{};
    std::copy_n(reinterpret_cast<const std::byte*>("TEX_C"), 5, tex_c.begin());
    std::copy_n(reinterpret_cast<const std::byte*>("TEX_D"), 5, tex_d.begin());
    (void)zone.register_texture(nullptr, 3, tex_c);
    (void)zone.register_texture(nullptr, 4, tex_d);
    (void)zone.register_texture(nullptr, 9, tex_d);
    check(zone.add_terrain(*tile, {0, 0, 0}, 1, &*library, nullptr, "typed")
              .has_value(),
          "type-1 tile is assembled without type-2 bindings");
    check(zone.draws().size() == 1 && zone.draws()[0].texture == 0u &&
              zone.textures().size() == 1 && zone.textures()[0].member == 9 &&
              zone.draws()[0].miss == ZoneDraw::Miss::none,
          "first listed LAY key, last registered candidate wins");
    const auto& mat = zone.draws()[0].material;
    check(mat && !mat->family && mat->layer_count == 2,
          "no invented shader key for terrain");
    check(zone.draws()[0].sampler.address_u == MaterialAddressMode::clamp &&
              zone.draws()[0].sampler.address_v == MaterialAddressMode::clamp,
          "declared clamped inspection sampler");
    ZoneAssembly none;
    check(none.add_terrain(*tile, {0, 0, 0}, 1, &*library, nullptr, "none")
                  .has_value() &&
              !none.draws()[0].texture &&
              none.parts()[0].unresolved_stages == 1 &&
              none.draws()[0].miss == ZoneDraw::Miss::key,
          "no registered key leaves the tile untextured and counted");
}

void matrices() {
    const auto r =
        multiply(yaw_translation(float(3.14159265358979 / 2), 1, 2, 3),
                 translation(10, 0, 0));
    // Row vector (1,0,0,1): +X rotates to -Z (left-handed yaw), then moves.
    const double x = 1 * r[0] + r[12];
    const double z = 1 * r[2] + r[14];
    check(close(x, 11) && close(z, 2), "yaw then translation, row vectors");
}
} // namespace

int main() {
    location();
    nearby();
    assembly();
    layer_list_terrain();
    matrices();
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
