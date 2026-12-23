#pragma once

#include "scene_mesh_fixture.hpp"

#include <array>
#include <cstdint>

namespace tdur::fixtures {

// Hand-laid synthetic terrain tile, written for the tests: 2 x 1 patches of
// 2 cells, so 5 x 3 samples at spacing 1.5. Offsets follow the observed PC
// layout (OBJA HASH -> HMAP, INSA HASH -> INS., empty GEOM then PRIM type 7,
// DXVB of float heights); no value comes from a commercial file.
inline constexpr std::uint32_t TerrainColumns = 5;
inline constexpr std::uint32_t TerrainRows = 3;

inline float terrain_height(std::uint32_t column, std::uint32_t row) {
    return 10.0f + float(column) + 100.0f * float(row);
}

inline Data terrain_scene() {
    Data data(0x1f0);
    scene_word(data, 0, 2);
    scene_word(data, 8, std::uint32_t(data.size()));
    scene_text(data, 12, ".3DD");
    scene_chunk(data, 0x10, "MBNA", 0x40, true);
    scene_chunk(data, 0x20, "MBNK", 0x30);
    scene_text(data, 0x30, "TER_A");
    data[0x38] = std::byte{0x11};
    scene_text(data, 0x40, "TER_B");
    scene_chunk(data, 0x50, "OBJA", 0xa0, true);
    scene_chunk(data, 0x60, "HASH", 0x20);
    scene_text(data, 0x70, "GROUND");
    scene_word(data, 0x78, 0x80);
    scene_chunk(data, 0x80, "HMAP", 0x70);
    scene_word(data, 0x9c, 1);
    scene_number(data, 0xa0, 3.0f);
    scene_number(data, 0xa4, 110.0f);
    scene_number(data, 0xa8, 1.5f);
    scene_number(data, 0xac, 120.0f);
    scene_word(data, 0xb0, 2);
    scene_word(data, 0xb4, 1);
    scene_word(data, 0xb8, 2);
    scene_number(data, 0xbc, 1.5f);
    for (std::uint32_t i = 0; i < 10; ++i)
        scene_number(data, 0xc0 + i * 4, 0.5f + float(i));
    scene_chunk(data, 0xf0, "INSA", 0xe0, true);
    scene_chunk(data, 0x100, "HASH", 0x20);
    scene_text(data, 0x110, "GROUND");
    scene_word(data, 0x118, 0x120);
    scene_chunk(data, 0x120, "INS.", 0xb0);
    auto matrix = SceneIdentity;
    matrix[12] = 7.0f;
    scene_matrix(data, 0x130, matrix);
    scene_word(data, 0x174, 0x20);
    scene_word(data, 0x17c, 0x10000);
    scene_word(data, 0x180, 0x70);
    scene_chunk(data, 0x1d0, "REAL", 0x20);
    scene_word(data, 0x1e0, 0x78);
    scene_word(data, 0x1e4, 0x118);
    scene_word(data, 0x1e8, 0x174);
    scene_word(data, 0x1ec, 0x180);
    return data;
}

inline Data terrain_geometry() {
    Data data(0x190);
    scene_word(data, 0, 0x30003);
    scene_word(data, 8, std::uint32_t(data.size()));
    scene_text(data, 12, ".3DG");
    scene_chunk(data, 0x10, "GEOA", 0xe0, true);
    scene_chunk(data, 0x20, "HASH", 0x20);
    scene_text(data, 0x30, "GROUND");
    scene_word(data, 0x38, 0x40);
    scene_chunk(data, 0x40, "GEOM", 0x10, true);
    scene_chunk(data, 0x50, "PRIM", 0xa0);
    scene_word(data, 0x64, 7);
    scene_word(data, 0x78, 0x10000);
    scene_word(data, 0xd8, 0x110);
    scene_chunk(data, 0xf0, "VBA.", 0x60, true);
    scene_chunk(data, 0x100, "DXVB", 0x50);
    for (std::uint32_t row = 0; row < TerrainRows; ++row)
        for (std::uint32_t column = 0; column < TerrainColumns; ++column)
            scene_number(data, 0x110 + (row * TerrainColumns + column) * 4,
                         terrain_height(column, row));
    scene_chunk(data, 0x150, "IBA.", 0x10, true);
    scene_chunk(data, 0x160, "MORA", 0x10, true);
    scene_chunk(data, 0x170, "REAL", 0x20);
    scene_word(data, 0x180, 0x38);
    scene_word(data, 0x184, 0xd8);
    return data;
}

} // namespace tdur::fixtures
