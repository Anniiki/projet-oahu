// Static scene of a synthetic PC VMF film: timeline replay by
// label, composed transforms, rotation override (442D40), bitmap UV, solid
// colours and colour transforms, font text, substitution, host quads,
// hidden paths, subtree, masks and refusals.
#include "tdur/ui/vmf_static_scene.hpp"

#include "fixtures/vmf_hud_film_fixture.hpp"

#include <cmath>
#include <iostream>
#include <memory>

using namespace tdur;
using namespace tdur::ui;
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
bool near(float a, float b, float e = 1e-3f) { return std::abs(a - b) <= e; }

struct Film {
    std::unique_ptr<assets::VmfMovie> movie;
    std::unique_ptr<assets::VmfDisplayData> display;
    std::unique_ptr<assets::VmfVisuals> visuals;
    std::unique_ptr<VmfStaticScene> scene;
};

Film Load(const Bytes& bytes) {
    Film film;
    auto movie = assets::VmfMovie::parse(bytes, assets::VmfProfile::pc_2_8);
    if (!movie) {
        std::cerr << "fixture refused: " << movie.error().detail << '\n';
        return film;
    }
    film.movie = std::make_unique<assets::VmfMovie>(std::move(*movie));
    auto display = assets::VmfDisplayData::decode(*film.movie);
    auto visuals = assets::VmfVisuals::decode(*film.movie);
    if (!display || !visuals) {
        std::cerr << "fixture decode failed\n";
        return film;
    }
    film.display =
        std::make_unique<assets::VmfDisplayData>(std::move(*display));
    film.visuals = std::make_unique<assets::VmfVisuals>(std::move(*visuals));
    film.scene = std::make_unique<VmfStaticScene>(*film.movie, *film.display,
                                                  *film.visuals);
    return film;
}

std::vector<Glyph> Digits() {
    std::vector<Glyph> glyphs;
    for (int i = 0; i < 26; ++i)
        glyphs.push_back({512, 0.0f, -1024.0f, 0.03f * float(i), 0.0f, 512.0f,
                          0.0f, 0.03f * float(i) + 0.02f, 1.0f});
    return glyphs;
}

// 1 image 64x32, 2 needle shape (bitmap 1), 3 needle sprite, 4 red rect,
// 5 atlas 256x64, 6 font, 7 text /:Speed_u, 8 gauge sprite (2 labelled
// frames), 9 masked shape. Root: HUD at (2000, 1000), alpha 128 at "on".
Bytes GaugeFilm() {
    const std::array<std::uint16_t, 8> half{256, 256, 256, 128, 0, 0, 0, 0};
    const std::array<std::uint16_t, 8> tint{0, 0, 0, 256, 255, 0, 0, 0};
    Frame defs{
        Image(1, 64, 32),
        Shape(2, {0, 1280, 0, 640},
              {{0x41, {}, 0xFFFF, {20, 20, 0, 0, 0, 0}},
               {0x41, {}, 1, {20, 20, 0, 0, 0, 0}}},
              {{2,
                {{0, 0},
                 {1280, 0},
                 {1280, 640},
                 {0, 0},
                 {1280, 640},
                 {0, 640}}}}),
        Sprite(3, {{Placement({1, 2, false, {}, {}, {}, {}, {}, ""})}}),
        Shape(4, {0, 200, -100, 100}, {{0, {255, 0, 0, 255}, 0, {}}},
              {{1, {{0, -100}, {200, -100}, {200, 100}}}}),
        Image(5, 256, 64),
        Font(6, 5, 1024, 0, "Synthetic", Digits()),
        EditText(7, {-40, 1000, -40, 1200}, 6, 1024, {255, 255, 255, 255},
                 "/:Speed_u", "9"),
        Sprite(8, {{Label("neutre"),
                    Placement({1,
                               3,
                               false,
                               {},
                               {},
                               std::array{100.0f, 200.0f},
                               {},
                               {},
                               "aiguille"}),
                    Placement({2, 7, false, {}, {}, {}, {}, {}, ""})},
                   {Label("style_b"), Removal(2),
                    Placement({1,
                               {},
                               true,
                               std::array{2.0f, 2.0f},
                               {},
                               std::array{100.0f, 200.0f},
                               {},
                               {},
                               ""}),
                    Placement({3,
                               4,
                               false,
                               {},
                               {},
                               std::array{-500.0f, 0.0f},
                               tint,
                               {},
                               "c_ext"}),
                    Placement({4, 4, false, {}, {}, {}, {}, 5, "mask"})}}),
    };
    Frame first = defs;
    first.push_back(Placement(
        {1, 8, false, {}, {}, std::array{2000.0f, 1000.0f}, {}, {}, "HUD"}));
    Frame second{Label("on"),
                 Placement({1, {}, true, {}, {}, {}, half, {}, ""})};
    return Wrap(Sprite(0, {first, second}), 9);
}

VmfSceneRequest Base() {
    VmfSceneRequest r;
    r.root_frame.label = "on";
    r.map = [](float x, float y) {
        return std::array<float, 2>{x / 20, y / 20};
    };
    return r;
}

const VmfSceneInstance* Find(const VmfScene& s, const std::string& path) {
    for (const auto& i : s.instances)
        if (i.path == path)
            return &i;
    return nullptr;
}

void neutral_frame(const Film& film) {
    auto r = Base();
    r.texts.push_back({"/:SPEED_U", "7"});
    const auto scene = film.scene->evaluate(r);
    check(bool(scene), "neutral frame evaluates");
    if (!scene) {
        std::cerr << scene.error().detail << '\n';
        return;
    }
    check(Find(*scene, "/hud") && Find(*scene, "/hud/aiguille") &&
              Find(*scene, "/hud/aiguille/#1"),
          "lower-case instance paths, unnamed depth as #n");
    // Needle: 6 vertices, (0,0) at (2000+100, 1000+200) twips.
    check(scene->batches.size() == 2, "needle batch and text batch");
    const auto& v = scene->vertices;
    check(v.size() == 12, "two triangles of needle and of one glyph");
    if (v.size() < 12 || scene->batches.size() < 2)
        return;
    check(near(v[0].x, 105) && near(v[0].y, 60), "needle origin mapped");
    check(near(v[2].x, 169) && near(v[2].y, 92), "needle far corner");
    check(near(v[2].u, 1) && near(v[2].v, 1) && near(v[0].u, 0),
          "bitmap UV from the inverted fill matrix");
    check(near(v[0].multiply[3], 0.5f), "alpha of the root colour transform");
    const auto& b0 = scene->batches[0];
    check(b0.texture == VmfSceneTexture::film_image && b0.image_id == 1 &&
              b0.clamp && !b0.point,
          "clipped smoothed bitmap batch");
    // Text "7": glyph 23, pen at x_min + 40 = 0, baseline 0 + 1024.
    check(near(v[6].x, 100) && near(v[6].y, 50), "glyph top-left corner");
    check(near(v[6].u, 0.69f) && near(v[8].u, 0.71f) && near(v[8].v, 1.0f),
          "glyph UV of '7'");
    check(scene->batches[1].image_id == 5 &&
              scene->batches[1].luminance_alpha &&
              !scene->batches[0].luminance_alpha,
          "text batch uses the font atlas, coverage from red");
}

void style_frame(const Film& film) {
    auto r = Base();
    r.frames.push_back({"/HUD", {"style_b", {}}});
    const auto scene = film.scene->evaluate(r);
    check(bool(scene), "style frame evaluates");
    if (!scene)
        return;
    const auto* hud = Find(*scene, "/hud");
    check(hud && hud->frame == 1, "frame chosen by label");
    check(Find(*scene, "/hud/#2") == nullptr, "removed text is gone");
    check(scene->masks_ignored == 1, "mask layer counted, not drawn");
    const auto& v = scene->vertices;
    check(v.size() >= 9 && near(v[2].x, 2100.0f / 20 + 128) &&
              near(v[2].y, 1200.0f / 20 + 64),
          "modified placement doubles the needle");
    const auto* ext = Find(*scene, "/hud/c_ext");
    check(ext && ext->drew && near(ext->bounds[0], 75) &&
              near(ext->bounds[2], 85),
          "solid shape bounds");
    if (v.size() >= 9) {
        check(near(v[6].multiply[0], 1.0f) && near(v[6].multiply[1], 0.0f) &&
                  near(v[6].multiply[3], 0.5f),
              "solid colour through the colour transform");
    }
}

void overrides(const Film& film) {
    auto r = Base();
    r.frames.push_back({"/HUD", {"style_b", {}}});
    r.rotations.push_back({"/HUD/aiguille", 90.0f});
    r.substitutions.push_back({"/HUD/aiguille", "NEEDLE"});
    r.host_quads.push_back(
        {"/HUD/c_ext", "EXT_RPM", 0.8359375f, 0.8359375f, "/HUD"});
    const auto scene = film.scene->evaluate(r);
    check(bool(scene), "overrides evaluate");
    if (!scene || scene->vertices.size() < 12)
        return;
    const auto& v = scene->vertices;
    // Rotated by 90 degrees keeping the scale 2: (1280, 0) -> (0, 2560).
    check(near(v[1].x, 105, 0.01f) && near(v[1].y, 60 + 128, 0.01f),
          "rotation keeps the norms (442D40)");
    check(scene->batches[0].texture == VmfSceneTexture::substitute &&
              scene->batches[0].substitute == "NEEDLE" &&
              scene->batches[0].image_id == 1,
          "substituted texture keeps the film image for fallback");
    const auto& quad = scene->batches.back();
    check(quad.substitute == "EXT_RPM" && quad.vertex_count == 6,
          "host quad replaces the instance");
    check(near(v[v.size() - 4].u, 0.8359375f), "host quad UV maximum");
    check(near(v.back().multiply[3], 0.5f) && near(v.back().multiply[0], 1.0f),
          "host quad white with the alpha of /HUD, not of c_ext");
    check(near(v.back().x, 75) && near(v.back().y, 55), "host quad corner");
}

void hidden_and_subtree(const Film& film) {
    auto r = Base();
    r.hidden.push_back("/HUD/aiguille");
    auto scene = film.scene->evaluate(r);
    check(scene && scene->vertices.size() == 6, "hidden needle not drawn");
    r = Base();
    r.subtree = "/HUD/aiguille";
    scene = film.scene->evaluate(r);
    check(scene && scene->vertices.size() == 6 &&
              scene->batches[0].image_id == 1,
          "subtree draws the needle only");
}

void positions(const Film& film) {
    auto r = Base();
    r.positions.push_back({"/HUD/aiguille", {0.0f, 0.0f}});
    const auto scene = film.scene->evaluate(r);
    check(scene && !scene->vertices.empty() &&
              near(scene->vertices[0].x, 100) && near(scene->vertices[0].y, 50),
          "position override replaces the translation (_x, _y)");
}

void refusals(const Film& film) {
    auto r = Base();
    r.frames.push_back({"/HUD", {"absent", {}}});
    check(!film.scene->evaluate(r), "missing label refused");
    r = Base();
    r.root_frame = {"", std::uint16_t{5}};
    check(!film.scene->evaluate(r), "frame index outside the sprite refused");
    Frame defs{
        Shape(1, {0, 1, 0, 1}, {{0, {1, 2, 3, 4}, 0, {}}},
              {{1, {{0, 0}, {1, 0}, {1, 1}}}}),
        Placement({3, {}, true, {}, {}, std::array{1.0f, 1.0f}, {}, {}, ""})};
    const auto bad = Load(Wrap(Sprite(0, {defs}), 2));
    if (bad.scene) {
        auto b = Base();
        b.root_frame = {};
        check(!bad.scene->evaluate(b),
              "modification of an empty depth refused");
    }
}
} // namespace

int main() {
    const auto film = Load(GaugeFilm());
    check(bool(film.scene), "synthetic gauge film loads");
    if (film.scene) {
        neutral_frame(film);
        style_frame(film);
        overrides(film);
        hidden_and_subtree(film);
        positions(film);
        refusals(film);
    }
    std::cout << "vmf_static_scene: " << checks << " checks, " << failures
              << " failures\n";
    return failures == 0 ? 0 : 1;
}
