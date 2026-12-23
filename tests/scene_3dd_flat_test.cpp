// Root-instance .3DD form without HIEA (Vehicules/Rim banks).
#include "fixtures/scene_mesh_fixture.hpp"
#include "tdur/assets/scene_mesh.hpp"

#include <cmath>
#include <iostream>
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

// Hand-laid synthetic scene written for this test: MBNA, OBJA, INSA and
// REAL, no HIEA. Offsets follow the observed PC form; the object "PART"
// matches the quad of scene_mesh_geometry().
Data flat_scene() {
    Data data(0x1a0);
    scene_word(data, 0, 2);
    scene_word(data, 8, std::uint32_t(data.size()));
    scene_text(data, 12, ".3DD");
    scene_chunk(data, 0x10, "MBNA", 0x30, true);
    scene_chunk(data, 0x20, "MBNK", 0x20);
    scene_text(data, 0x30, "MAT_A");
    scene_chunk(data, 0x40, "OBJA", 0x60, true);
    scene_chunk(data, 0x50, "HASH", 0x20);
    scene_text(data, 0x60, "PART");
    scene_word(data, 0x68, 0x70);
    scene_chunk(data, 0x70, "OBJ.", 0x30);
    scene_word(data, 0x8c, 1);
    scene_chunk(data, 0xa0, "INSA", 0xe0, true);
    scene_chunk(data, 0xb0, "HASH", 0x20);
    scene_text(data, 0xc0, "WHEEL");
    scene_word(data, 0xc8, 0xd0);
    scene_chunk(data, 0xd0, "INS.", 0xb0);
    auto matrix = SceneIdentity;
    matrix[12] = 5;
    matrix[13] = 6;
    matrix[14] = 7;
    scene_matrix(data, 0xe0, matrix);
    scene_word(data, 0x124, 0x20);
    scene_word(data, 0x12c, 0x10000);
    scene_word(data, 0x130, 0x60);
    scene_chunk(data, 0x180, "REAL", 0x20);
    scene_word(data, 0x190, 0x68);
    scene_word(data, 0x194, 0x130);
    scene_word(data, 0x198, 0x124);
    scene_word(data, 0x19c, 0xc8);
    return data;
}
} // namespace

int main() {
    const auto bytes = flat_scene();
    const auto scene = Scene3DD::parse(bytes);
    check(bool(scene), "root-instance scene parses");
    if (scene) {
        check(scene->nodes().size() == 1 && scene->objects().size() == 1 &&
                  scene->material_banks().size() == 1,
              "one node per INS, one object, one MBNK");
        const auto& node = scene->nodes()[0];
        check(std::string(reinterpret_cast<const char*>(node.key.data()), 5) ==
                      "WHEEL" &&
                  node.instance_key == node.key,
              "node key is the INS HASH key");
        check(!node.parent_index && node.hierarchy_offset == 0 &&
                  node.hierarchy_word == 0,
              "no parent and no hierarchy record");
        check(node.composed_transform == node.stored_transform &&
                  node.stored_transform[12] == 5.0f,
              "root composition keeps the stored matrix");
        check(node.object_entries.size() == 1 &&
                  node.object_entries[0].object_index == 0 &&
                  node.material_bank_index == 0u,
              "object entry and MBNK resolve as in the HIEA form");
        const auto geometry = scene_mesh_geometry(true);
        const std::array<SceneMeshSelection, 1> pick{SceneMeshSelection{0, {}}};
        const auto mesh = SceneMesh::build_selected(*scene, geometry, pick);
        check(mesh && mesh->instances().size() == 1 &&
                  mesh->instances()[0].composed_transform[13] == 6.0f,
              "SceneMesh assembles the root instance");
    }
    auto real = bytes;
    scene_word(real, 0x194, 0);
    check(!Scene3DD::parse(real), "object reference absent from REAL");
    auto order = bytes;
    scene_text(order, 0xa0, "HIEA");
    check(!Scene3DD::parse(order), "four roots in another order are refused");
    auto two = bytes;
    scene_word(two, 0x12c, 0x50000);
    check(!Scene3DD::parse(two), "entry count beyond the INS extent");
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
