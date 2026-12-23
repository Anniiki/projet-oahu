// Type-1 PAR with a LAY list (world terrain form).
#include "fixtures/material_layer_list_fixture.hpp"
#include "tdur/assets/material_2dm.hpp"
#include "tdur/assets/material_textures.hpp"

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

bool refused(const Data& bytes) { return !Material2DM::parse(bytes); }
} // namespace

int main() {
    const auto bytes = layer_list_library();
    const auto library = Material2DM::parse(bytes);
    check(bool(library), "type-1 PAR library parses");
    if (library) {
        check(library->materials().size() == 1 &&
                  library->parameters().size() == 1 &&
                  library->layers().size() == 2,
              "one MAT, one PAR, two LAY");
        const auto& parameter = library->parameters()[0];
        check(!parameter.layer_index, "type-1 PAR has no +54 LAY link");
        check(parameter.layer_list.size() == 2 &&
                  parameter.layer_list[0] == 1 && parameter.layer_list[1] == 0,
              "LAY list keeps source order, not file order");
        check(library->materials()[0].parameters_index == 0u,
              "MAT +E0 resolves the type-1 PAR");
        const auto bindings = MaterialTextureBindings::from_materials(*library);
        check(!bindings &&
                  bindings.error().code ==
                      MaterialTextureErrorCode::unsupported_parameter_type,
              "the type-2 texture path still refuses type 1");
    }
    auto zero = bytes;
    scene_word(zero, 0x284, 0);
    check(refused(zero), "empty layer list is refused");
    auto many = bytes;
    scene_word(many, 0x284, 9);
    check(refused(many), "layer count above the 0x90 capacity is refused");
    auto trailing = bytes;
    scene_word(trailing, 0x2e8, 0x20);
    check(refused(trailing), "data after the declared list is refused");
    auto leading = bytes;
    scene_word(leading, 0x2d0, 0x20);
    check(refused(leading), "data before the list at +70 is refused");
    auto unlisted = bytes;
    scene_word(unlisted, 0x45c, 0);
    check(refused(unlisted), "listed layer absent from REAL is refused");
    auto wrong = bytes;
    scene_word(wrong, 0x2e4, 0x30);
    check(refused(wrong), "list entry that is not a LAY start is refused");
    auto linked = bytes;
    scene_word(linked, 0x2c4, 0x20);
    check(refused(linked), "type-1 PAR with a +54 LAY link is refused");
    auto type = bytes;
    scene_word(type, 0x280, 2);
    check(refused(type), "a 0x90 PAR of another type stays refused");
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
