#pragma once

#include "scene_mesh_fixture.hpp"

namespace tdur::fixtures {

// Hand-laid synthetic library written for the tests: two LAY, one type-1
// PAR of 0x90 bytes listing both, one MAT. Offsets follow the observed PC
// form; no byte comes from a commercial file.
inline Data layer_list_library() {
    Data data(0x460);
    scene_word(data, 0, 2);
    scene_word(data, 8, std::uint32_t(data.size()));
    scene_text(data, 12, ".2DM");
    scene_chunk(data, 0x10, "LAYA", 0x250, true);
    scene_chunk(data, 0x20, "LAY.", 0x120);
    data[0x3c] = std::byte{1};
    scene_text(data, 0x48, "TEX_C");
    scene_chunk(data, 0x140, "LAY.", 0x120);
    data[0x15c] = std::byte{1};
    scene_text(data, 0x168, "TEX_D");
    scene_chunk(data, 0x260, "PARA", 0xa0, true);
    scene_chunk(data, 0x270, "PAR.", 0x90);
    scene_word(data, 0x280, 1);
    scene_word(data, 0x284, 2);
    scene_word(data, 0x2e0, 0x140);
    scene_word(data, 0x2e4, 0x20);
    scene_chunk(data, 0x300, "MATA", 0x120, true);
    scene_chunk(data, 0x310, "HASH", 0x20);
    scene_text(data, 0x320, "GROUND");
    scene_word(data, 0x328, 0x330);
    scene_chunk(data, 0x330, "MAT.", 0xf0);
    scene_word(data, 0x340, 0x10000);
    scene_word(data, 0x410, 0x270);
    scene_chunk(data, 0x420, "MTPA", 0x10, true);
    scene_chunk(data, 0x430, "UVAA", 0x10, true);
    scene_chunk(data, 0x440, "REAL", 0x20);
    scene_word(data, 0x450, 0x328);
    scene_word(data, 0x454, 0x410);
    scene_word(data, 0x458, 0x2e0);
    scene_word(data, 0x45c, 0x2e4);
    return data;
}

} // namespace tdur::fixtures
