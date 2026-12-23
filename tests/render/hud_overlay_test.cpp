// Source-owned D3D12 fixture of the HUD overlay: straight-alpha
// blending over the scene, plain and textured triangles in pixels, colour
// multiply and add, point and clamp sampling, and the scene unchanged
// without an overlay. No game assets.
#include "tdur/render/d3d12/hud_overlay.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace tdur::render::d3d12;

namespace {
uint64_t checks = 0;

void Require(bool condition, const char* message) {
    ++checks;
    if (!condition)
        throw std::runtime_error(message);
}

std::array<unsigned, 4> Pixel(const MeshReadback& image, uint32_t x,
                              uint32_t y) {
    const auto* p = image.pixels.data() + (size_t(y) * image.width + x) * 4;
    return {unsigned(p[0]), unsigned(p[1]), unsigned(p[2]), unsigned(p[3])};
}

bool Near(std::array<unsigned, 4> a, std::array<unsigned, 4> b,
          unsigned tolerance = 2) {
    for (size_t i = 0; i < 4; ++i)
        if ((a[i] > b[i] ? a[i] - b[i] : b[i] - a[i]) > tolerance)
            return false;
    return true;
}

void Rect(std::vector<HudVertex>& v, float x0, float y0, float x1, float y1,
          std::array<float, 4> multiply, std::array<float, 4> add = {},
          float u1 = 1, float v1 = 1) {
    const HudVertex a{x0, y0, 0, 0, multiply, add};
    const HudVertex b{x1, y0, u1, 0, multiply, add};
    const HudVertex c{x1, y1, u1, v1, multiply, add};
    const HudVertex d{x0, y1, 0, v1, multiply, add};
    v.insert(v.end(), {a, b, c, a, c, d});
}

void Run(bool warp) {
    NativeDevice native;
    native.initialize(warp, false);
    MeshViewer viewer(native);
    // A blue triangle covering the whole target, as the "scene".
    const std::array<MeshVertex, 3> scene{{{{-1, -1, 0.5f}, {0, 0, 1, 1}},
                                           {{-1, 3, 0.5f}, {0, 0, 1, 1}},
                                           {{3, -1, 0.5f}, {0, 0, 1, 1}}}};
    const std::array<uint32_t, 3> indices{0, 1, 2};
    viewer.upload(scene, indices);
    const std::array<float, 16> identity{1, 0, 0, 0, 0, 1, 0, 0,
                                         0, 0, 1, 0, 0, 0, 0, 1};
    const auto plain = viewer.render_readback(64, 32, identity);
    Require(Near(Pixel(plain, 10, 10), {0, 0, 255, 255}), "scene without HUD");

    HudOverlay overlay(native);
    // 2x2 texture: opaque white, transparent, opaque green, opaque red.
    const std::array<std::byte, 16> texels{
        std::byte{255}, std::byte{255}, std::byte{255}, std::byte{255},
        std::byte{0},   std::byte{0},   std::byte{0},   std::byte{0},
        std::byte{0},   std::byte{255}, std::byte{0},   std::byte{255},
        std::byte{255}, std::byte{0},   std::byte{0},   std::byte{255}};
    const std::array<HudImage, 1> images{HudImage{2, 2, texels}};
    overlay.upload_textures(images);
    std::vector<HudVertex> v;
    // Left: half-transparent red over blue.
    Rect(v, 0, 0, 16, 32, {1, 0, 0, 0.5f});
    // Right: the texture, point sampled, 16x16 pixels per texel.
    Rect(v, 32, 0, 64, 32, {1, 1, 1, 1});
    // Middle: colour add on a plain black rectangle.
    Rect(v, 16, 0, 32, 16, {0, 0, 0, 1}, {0, 1, 0, 0});
    // Middle bottom: the texture as a font (coverage from red), black.
    Rect(v, 16, 16, 32, 32, {0, 0, 0, 1});
    const std::array<HudDraw, 4> draws{
        HudDraw{0, 6, std::nullopt, true, false}, HudDraw{6, 6, 0u, true, true},
        HudDraw{12, 6, std::nullopt, true, false},
        HudDraw{18, 6, 0u, true, true, true}};
    overlay.set_frame(v, draws);
    viewer.set_overlay(&overlay);
    const auto image = viewer.render_readback(64, 32, identity);
    Require(Near(Pixel(image, 8, 16), {128, 0, 127, 255}, 3),
            "straight alpha blend over the scene");
    Require(Near(Pixel(image, 40, 8), {255, 255, 255, 255}),
            "opaque white texel");
    Require(Near(Pixel(image, 56, 8), {0, 0, 255, 255}),
            "transparent texel shows the scene");
    Require(Near(Pixel(image, 40, 24), {0, 255, 0, 255}), "green texel");
    Require(Near(Pixel(image, 56, 24), {255, 0, 0, 255}), "red texel");
    Require(Near(Pixel(image, 24, 8), {0, 255, 0, 255}), "colour add");
    // Font rectangle: texel (0,1) green (red 0) keeps the blue scene,
    // texel (1,1) red (red 255) writes black.
    Require(Near(Pixel(image, 20, 28), {0, 0, 255, 255}),
            "font coverage 0 keeps the scene");
    Require(Near(Pixel(image, 28, 28), {0, 0, 0, 255}),
            "font coverage from red, colour from the vertex");
    // Refusals before any recording.
    bool refused = false;
    try {
        const std::array<HudDraw, 1> bad{HudDraw{0, 7, std::nullopt}};
        overlay.set_frame(v, bad);
    } catch (const std::invalid_argument&) {
        refused = true;
    }
    Require(refused, "vertex count not a multiple of three refused");
    refused = false;
    try {
        const std::array<HudDraw, 1> bad{HudDraw{0, 6, 3u}};
        overlay.set_frame(v, bad);
    } catch (const std::invalid_argument&) {
        refused = true;
    }
    Require(refused, "draw naming no texture refused");
    viewer.set_overlay(nullptr);
    const auto again = viewer.render_readback(64, 32, identity);
    Require(again.pixels == plain.pixels, "removing the overlay restores");
    Require(native.validationErrorCount() == 0, "no validation errors");
}
} // namespace

int main(int argc, char** argv) {
    const bool warp = argc > 1 && std::string_view(argv[1]) == "--warp";
    try {
        Run(warp);
    } catch (const std::exception& error) {
        std::cerr << "hud_overlay failure: " << error.what() << '\n';
        return 1;
    }
    std::cout << "hud_overlay " << (warp ? "warp" : "hardware") << ": "
              << checks << " checks\n";
    return 0;
}
