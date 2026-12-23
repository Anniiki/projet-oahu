// VMF visual definitions: pre-triangulated shapes, bitmap fonts,
// edit texts and image sizes decoded from synthetic PC films, with the
// refusals of every unobserved variant.
#include "tdur/assets/vmf_shapes.hpp"

#include "fixtures/vmf_hud_film_fixture.hpp"

#include <cmath>
#include <iostream>
#include <string>

using namespace tdur::assets;
using namespace hudfix;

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

std::vector<Glyph> Digits() {
    std::vector<Glyph> glyphs;
    for (int i = 0; i < 26; ++i) // ASCII 32 .. 57 ('9')
        glyphs.push_back({512, 10.0f, -900.0f, 0.04f * float(i), 0.0f, 500.0f,
                          100.0f, 0.04f * float(i) + 0.03f, 0.5f});
    return glyphs;
}

std::expected<VmfVisuals, VmfShapeError> Decode(const std::vector<Bytes>& defs,
                                                std::uint16_t count) {
    Frame frame = defs;
    const auto film = Wrap(Sprite(0, {frame}), count);
    auto movie = VmfMovie::parse(film, VmfProfile::pc_2_8);
    if (!movie) {
        std::cerr << "fixture film refused: " << movie.error().detail << '\n';
        return std::unexpected(VmfShapeError{0, "fixture film refused"});
    }
    return VmfVisuals::decode(*movie);
}

void decodes_definitions() {
    const auto visuals =
        Decode({Image(1, 64, 32),
                Shape(2, {-100, 1180, -50, 590},
                      {{0x41, {}, 0xFFFF, {20, 20, 0, 0, 0, 0}},
                       {0x41, {}, 1, {20, 20, 0, 0, -100, -50}}},
                      {{2,
                        {{-100, -50},
                         {1180, -50},
                         {1180, 590},
                         {-100, -50},
                         {1180, 590},
                         {-100, 590}}}}),
                Shape(3, {0, 650, -325, 325}, {{0, {255, 153, 0, 255}, 0, {}}},
                      {{1, {{0, -325}, {650, -325}, {650, 325}}}}),
                Font(4, 1, 1025, 224, "Digital", Digits()),
                EditText(5, {-40, 395, -40, 625}, 4, 480, {51, 51, 51, 255},
                         "/:Speed_c", "0")},
               6);
    check(bool(visuals), "synthetic definitions decode");
    if (!visuals) {
        std::cerr << visuals.error().detail << '\n';
        return;
    }
    check(visuals->shapes().size() == 2, "two shapes");
    const auto* needle = visuals->shape(2);
    check(needle && needle->fills.size() == 2, "two fills kept");
    if (needle) {
        check(needle->fills[0].bitmap_id == 0xFFFF, "placeholder fill kept");
        check(needle->fills[1].kind == VmfFillKind::bitmap &&
                  needle->fills[1].bitmap_id == 1 &&
                  needle->fills[1].raw_type == 0x41,
              "bitmap fill type and image");
        check(needle->fills[1].matrix[4] == -100 &&
                  needle->fills[1].matrix[5] == -50,
              "bitmap matrix translation");
        check(needle->groups.size() == 1 && needle->groups[0].fill_index == 2 &&
                  needle->groups[0].vertices.size() == 6,
              "one group of two triangles");
        check(needle->groups[0].vertices[1].x == 1180 &&
                  needle->groups[0].vertices[1].y == -50,
              "signed packed vertex");
        check(needle->bounds.x_min == -100 && needle->bounds.y_max == 590,
              "bounds x_min, x_max, y_min, y_max");
    }
    const auto* rect = visuals->shape(3);
    check(rect && rect->fills[0].kind == VmfFillKind::solid &&
              rect->fills[0].rgba ==
                  std::array<std::uint8_t, 4>{255, 153, 0, 255},
          "solid fill bytes are R, G, B, A");
    const auto* font = visuals->font(4);
    check(font && font->glyphs.size() == 26 && font->atlas_image_id == 1 &&
              font->ascent == 1025 && font->descent == 224 &&
              font->name == "Digital",
          "font header");
    if (font) {
        const auto* zero = vmf_ascii_glyph(*font, '0');
        check(zero && zero->advance == 512 &&
                  std::abs(zero->first.u - 0.64f) < 1e-6f &&
                  zero->second.x == 500.0f && zero->first.y == -900.0f,
              "'0' is glyph 16");
        check(vmf_ascii_glyph(*font, 31) == nullptr &&
                  vmf_ascii_glyph(*font, 'A') == nullptr,
              "codes outside the font have no glyph");
    }
    const auto* text = visuals->text(5);
    check(text && text->font_id == 4 && text->height == 480 &&
              text->variable == "/:Speed_c" && text->initial[0] == '0' &&
              text->margin == 40 && text->rgba[0] == 51,
          "edit text fields");
    const auto* image = visuals->image(1);
    check(image && image->width == 64 && image->height == 32, "image size");
    check(visuals->triangle_count() == 3, "triangle count");
    check(visuals->shape(99) == nullptr, "absent id");
}

void refuses_unobserved_variants() {
    check(!Decode({Shape(1, {0, 1, 0, 1}, {{0x20, {}, 0, {}}},
                         {{1, {{0, 0}, {1, 0}, {1, 1}}}})},
                  2),
          "unknown fill type refused");
    check(!Decode({Shape(1, {0, 1, 0, 1}, {{0, {1, 2, 3, 4}, 0, {}}},
                         {{1, {{0, 0}, {1, 0}, {1, 1}}}}, 9)},
                  2),
          "unknown triangle group tag refused");
    check(!Decode({Shape(1, {0, 1, 0, 1}, {{0, {1, 2, 3, 4}, 0, {}}},
                         {{2, {{0, 0}, {1, 0}, {1, 1}}}})},
                  2),
          "group naming a missing fill refused");
    check(
        !Decode({Shape(1, {0, std::nanf(""), 0, 1}, {{0, {1, 2, 3, 4}, 0, {}}},
                       {{1, {{0, 0}, {1, 0}, {1, 1}}}})},
                2),
        "non-finite bounds refused");
    auto glyphs = Digits();
    glyphs[3].tag = 7;
    check(!Decode({Image(1, 8, 8), Font(2, 1, 1, 1, "x", glyphs)}, 3),
          "glyph layout not observed refused");
    check(!Decode({Image(1, 8, 8), EditText(2, {0, 1, 0, 1}, 9, 10,
                                            {0, 0, 0, 0}, "/:a", "", 116)},
                  3),
          "edit text size not observed refused");
    VmfShapeLimits tight;
    tight.max_triangles = 0;
    Frame frame{Shape(1, {0, 1, 0, 1}, {{0, {1, 2, 3, 4}, 0, {}}},
                      {{1, {{0, 0}, {1, 0}, {1, 1}}}})};
    const auto film = Wrap(Sprite(0, {frame}), 2);
    const auto movie = VmfMovie::parse(film, VmfProfile::pc_2_8);
    check(movie && !VmfVisuals::decode(*movie, tight),
          "triangle limit refused before storage");
}

void absent_glyphs_and_lines() {
    auto glyphs = Digits();
    glyphs[1].tag = 0; // '!' absent
    glyphs[2].tag = 0; // '"' absent
    const auto visuals =
        Decode({Image(1, 8, 8), Font(2, 1, 1024, 0, "Holes", glyphs),
                Shape(3, {0, 100, 0, 100}, {{0, {9, 9, 9, 255}, 0, {}}},
                      {{1, {{0, 0}, {100, 0}, {100, 100}}}}, 8,
                      {{20, {0, 0, 0, 255}, {{0, 0}, {100, 0}, {100, -100}}}})},
               4);
    check(bool(visuals), "zero glyph entries and line groups decode");
    if (!visuals)
        return;
    const auto* font = visuals->font(2);
    check(font && font->glyphs.size() == 26 && !font->glyphs[1].present &&
              font->glyphs[3].present,
          "zero table entry is an absent glyph");
    check(font && vmf_ascii_glyph(*font, '!') == nullptr &&
              vmf_ascii_glyph(*font, '#') != nullptr,
          "absent glyph has no lookup");
    const auto* shape = visuals->shape(3);
    check(shape && shape->lines.size() == 1 && shape->lines[0].width == 20 &&
              shape->lines[0].points.size() == 3 &&
              shape->lines[0].points[2].y == -100 &&
              shape->lines[0].rgba[3] == 255,
          "line group: width, colour, points");
}

// Tag 3: a second fill list for the following groups.
Bytes StyleShape() {
    auto b = Shape(1, {0, 10, 0, 10}, {{0, {255, 0, 0, 255}, 0, {}}},
                   {{1, {{0, 0}, {10, 0}, {10, 10}}}});
    b.resize(b.size() - 4); // drop the terminator
    const auto p = b.size();
    AppendValue(b, 3, 4);
    AppendValue(b, std::uint32_t(p + 20 - 4), 4); // triangles at p+20
    AppendValue(b, std::uint32_t(p + 12 - 4), 4); // fill at p+12
    AppendValue(b, 0, 4);
    for (const int c : {0, 0, 255, 255})
        b.push_back(std::byte(c));
    AppendValue(b, 8, 4);
    AppendValue(b, (1U << 16) | 1U, 4);
    for (int i = 0; i < 3; ++i)
        AppendValue(b, std::uint32_t(i * 3), 4);
    AppendValue(b, 0, 4);
    Finish(b);
    return b;
}

void style_lists() {
    const auto visuals = Decode({StyleShape()}, 2);
    check(bool(visuals), "second fill list decodes");
    if (!visuals)
        return;
    const auto* s = visuals->shape(1);
    check(s && s->fills.size() == 2 && s->groups.size() == 2 &&
              s->groups[0].fill_index == 1 && s->groups[1].fill_index == 2 &&
              s->fills[1].rgba[2] == 255,
          "groups after tag 3 name the new list");
}

void empty_film() {
    const auto visuals = Decode({}, 1);
    check(visuals && visuals->shapes().empty() && visuals->fonts().empty(),
          "film without visual definitions");
}
} // namespace

int main() {
    decodes_definitions();
    refuses_unobserved_variants();
    absent_glyphs_and_lines();
    style_lists();
    empty_film();
    std::cout << "vmf_shapes: " << checks << " checks, " << failures
              << " failures\n";
    return failures == 0 ? 0 : 1;
}
