#include "../../src/native_horizon.hpp"
#include "../../src/native_stream.hpp"
#include "../../src/native_traffic_pose.hpp"
#include "tdur/game/fixed_step.hpp"
#include <DirectXMath.h>
#include <iostream>

using namespace tdur::client;
using namespace tdur::render::d3d12;

namespace {
std::array<float, 16> project(float x, float y, float z, float pitch) {
    using namespace DirectX;
    auto view =
        XMMatrixLookToLH(XMVectorSet(x, y, z, 1), XMVectorSet(0, pitch, 1, 0),
                         XMVectorSet(0, 1, 0, 0));
    auto projection = XMMatrixPerspectiveFovLH(XMConvertToRadians(60.f),
                                               16.f / 9.f, .1f, 8000.f);
    XMFLOAT4X4 values;
    XMStoreFloat4x4(&values, view * projection * XMMatrixScaling(-1, 1, 1));
    std::array<float, 16> result;
    std::memcpy(result.data(), &values, sizeof(values));
    return result;
}
// Position.w is supplied by the rasterizer. Verify the shader with actual
// perspective and white panels lit only by ambient light (sun parallel).
bool check_mist(NativeDevice& device) {
    MeshViewer panel(device);
    std::vector<MeshVertex> v;
    std::vector<uint32_t> indices;
    for (float z : {50.f, 150.f, 400.f}) {
        auto first = uint32_t(v.size());
        for (float y : {-.4f, .4f})
            for (float x : {-.4f, .4f})
                v.push_back({{x * z, y * z, z}, {1, 1, 1, 1}});
        for (auto index : {0u, 1u, 2u, 2u, 1u, 3u})
            indices.push_back(first + index);
    }
    panel.upload(v, indices);
    unsigned start = 0;
    bool ok = true;
    for (float z : {50.f, 150.f, 400.f}) {
        MeshDraw draw{start, 6, project(0, 0, 0, 0)};
        start += 6;
        draw.surface = MeshSurface::daylight;
        draw.sun = {0, 1, 0};
        const auto image =
            panel.render_readback(64, 36, std::span(&draw, 1), true);
        const float amount = 1 - std::exp2(-std::max(0.f, z - 75) * .0023f);
        const float base[] = {.26098f + .18f * .64f, .26127f + .22f * .64f,
                              .26221f + .29f * .64f};
        const float fog[] = {.81f, .90f, .96f};
        std::cout << "mist " << z << " m observed/expected";
        for (unsigned c = 0; c < 3; ++c) {
            const int sample =
                std::to_integer<int>(image.pixels[(18 * 64 + 32) * 4 + c]);
            const auto expected =
                std::lround(255 * std::lerp(base[c], fog[c], amount));
            std::cout << " " << sample << "/" << expected;
            ok &= std::abs(sample - expected) <= 1;
        }
        std::cout << std::endl;
    }
    return ok;
}
} // namespace

int wmain(int argc, wchar_t** argv) try {
    if (argc == 3 && std::wstring_view(argv[2]) == L"--spots") {
        namespace fs = std::filesystem;
        const auto level = fs::path(argv[1]) / "Level/Hawai";
        BankCache cache(level);
        auto common = cache.open("CommonWorld.bnk");
        size_t seen = 0, placed = 0, draws = 0, textured = 0;
        for (const auto& file : fs::directory_iterator(level / "Spots")) {
            if (Lower(file.path().extension().string()) != ".bnk")
                continue;
            ++seen;
            // Each bank gets a separate assembly. No SPT or sector
            // textures here, the view below exercises those in context.
            BankCache local(file.path().parent_path());
            auto bank = local.open(file.path().filename().string());
            ZoneLoad load;
            assets::SpotFrame spot{file.path().stem().string(), {}};
            if (draw_spot(load, spot, bank, {}, common)) {
                ++placed;
                const auto& part = load.zone.parts().back();
                draws += part.draws;
                textured += part.textured_draws;
                for (const auto& draw : load.zone.draws())
                    if (!draw.texture)
                        ++load.refusals[material_miss(draw.miss)];
                if (part.draws != part.textured_draws)
                    std::cout << spot.bank << " textures "
                              << part.textured_draws << "/" << part.draws
                              << '\n';
            }
            for (const auto& issue : load.refusals)
                std::cout << spot.bank << " " << issue.first << " "
                          << issue.second << '\n';
        }
        std::cout << "spots " << placed << "/" << seen << " textures "
                  << textured << "/" << draws << '\n';
        // Regression floor for the local MC 1.66 A corpus.
        return seen == 70 && placed == seen && draws >= 1397 && textured >= 1380
                   ? 0
                   : 12;
    }
    if (argc != 1 && argc != 3)
        return 2;
    // With our final projection +X appears left for a +Z view. On both
    // carriageways the nose must advance and the model must not reflect.
    for (double sign : {-1., 1.}) {
        tdur::game::TrafficPose pose{};
        pose.position = {-3 * sign, 0, 0};
        pose.forward = {0, 0, sign};
        const auto m = TrafficMatrix(pose, 0, .5f);
        const auto vp = project(0, 1, -8, 0);
        if (m[10] * sign <= 0 || m[0] * m[5] * m[10] <= 0 ||
            m[12] * vp[0] * sign <= 0 || std::abs(m[14] + .5f * m[10]) > 1e-5f)
            return 9;
    }
    // A horizontal roof three metres above a flat receiver projects
    // five metres towards -Z, independently of the observer.
    tdur::world::TerrainField flat;
    const std::array<float, 4> heights{};
    if (!flat.add_grid({0, 0, 0}, 768, 2, 2, heights, 1))
        return 16;
    std::array<std::byte, 12> edge{};
    edge[0] = std::byte{99};
    edge[3] = std::byte{255};
    branch_border(edge, 3, 1);
    if (edge[4] != edge[0] || edge[7] != std::byte{} || edge[8] != std::byte{})
        return 38;
    GroundShade field;
    std::array<MeshVertex, 3> roof{};
    roof[0].position = {3, 3, 20};
    roof[1].position = {7, 3, 20};
    roof[2].position = {3, 3, 24};
    field.project(flat, {0, 0, 0}, roof, std::array<uint32_t, 3>{0, 1, 2},
                  tdur::world::translation(0, 0, 0), true);
    if (field.limited() ||
        field.level().pixels[(16 * 768 + 4) * 4] != std::byte{235} ||
        field.level().pixels[(21 * 768 + 4) * 4] != std::byte{})
        return 17;
    NativeDevice device;
    device.initialize(true, false);
    if (!check_mist(device))
        return 36;
    std::cout << device.adapterName() << '\n';
    std::unique_ptr<NativeStream> stream;
    float x = 0, y = 3, z = 0;
    if (argc == 3) {
        stream = std::make_unique<NativeStream>(
            device, StreamOptions{argv[1], "Hawai", 300, 2, 256, true, true,
                                  false, true});
        x = 50077.61f;
        z = 50427.49f;
        if (!stream->follow(x, z, 0, 0, true))
            return 3;
        auto sample = stream->sample(x, z);
        if (!sample)
            return 4;
        y = float(sample->height) + 5;
    }
    MeshViewer viewer(device);
    std::vector<MeshVertex> vertices;
    std::vector<uint32_t> indices;
    append_horizon(vertices, indices);
    // Two otherwise identical panels with transparent and opaque texels.
    for (float xc : {-1.6f, 1.6f}) {
        auto start = uint32_t(vertices.size());
        for (float h : {1.f, 4.f})
            for (float dx : {-1.f, 1.f})
                vertices.push_back(
                    {{xc + dx, h, 8}, {1, 1, 1, 1}, {}, {0, 0, 8}});
        for (uint32_t i : {0u, 1u, 2u, 2u, 1u, 3u})
            indices.push_back(start + i);
    }
    // Same projection as panel 2, different depths, common anchor.
    for (float zPanel : {145.f, 105.f}) {
        auto start = uint32_t(vertices.size());
        for (float h : {1.f, 4.f})
            for (float dx : {-1.f, 1.f})
                vertices.push_back({{(1.6f + dx) * zPanel / 8,
                                     3 + (h - 3) * zPanel / 8, zPanel},
                                    {1, 1, 1, 1},
                                    {},
                                    {0, 0, 125}});
        for (uint32_t i : {0u, 1u, 2u, 2u, 1u, 3u})
            indices.push_back(start + i);
    }
    viewer.upload(vertices, indices);
    std::array<uint8_t, 8> texels{255, 0, 0, 0, 0, 255, 0, 255};
    auto data = std::as_bytes(std::span(texels));
    std::array<MeshTextureLevel, 2> levels{
        {{1, 1, data.first(4)}, {1, 1, data.last(4)}}};
    const std::array<MeshTexture, 2> textures{
        {{std::span(levels).first(1)}, {std::span(levels).last(1)}}};
    viewer.upload_textures(textures);
    std::vector<std::byte> reference;
    for (int fps : {30, 144, 1000}) {
        auto clock = tdur::game::FixedStepScheduler::create().value();
        int64_t previous = 0;
        double cameraZ = z - 9.;
        for (int frame = 1; frame <= fps; ++frame) {
            const auto deadline = 1000000000LL * frame / fps;
            if (!clock.advance(std::chrono::nanoseconds(deadline - previous)))
                return 5;
            previous = deadline;
            while (auto tick = clock.next_tick()) {
                if (tick->domain == tdur::game::SimulationDomain::physics)
                    cameraZ += 9 * tick->delta_seconds();
            }
        }
        const auto ticks = clock.snapshot().physics_ticks;
        if (ticks != 90)
            return 5;
        auto vp = project(x, y, float(cameraZ), -.115f);
        std::vector<MeshDraw> draws;
        draw_horizon(draws, 0, vp, x, z);
        if (stream) {
            stream->prepare(vp, nullptr, nullptr);
            viewer.set_overlay(stream.get());
        } else {
            MeshDraw shadow{9, 6, vp};
            shadow.surface = MeshSurface::shadow;
            for (int j = 0; j < 4; ++j)
                shadow.transform[12 + j] += .03f * vp[4 + j] + 5.f * vp[8 + j];
            draws.push_back(shadow);
            MeshDraw pane{15, 6, vp};
            pane.surface = MeshSurface::glass;
            draws.push_back(pane);
            for (uint32_t i = 0; i < 2; ++i) {
                MeshDraw d{15 + 6 * i, 6, vp, i};
                d.surface = MeshSurface::foliage;
                draws.push_back(d);
            }
        }
        auto image = viewer.render_readback(960, 540, draws, true);
        if (!stream) {
            if (fps == 30) {
                std::vector<MeshDraw> level;
                draw_horizon(level, 0, project(0, 1.3f, 0, 0), 0, 0);
                const auto horizonImage =
                    viewer.render_readback(960, 540, level, true);
                for (unsigned channel = 0; channel < 3; channel++) {
                    auto at = [&](size_t y) {
                        return std::to_integer<int>(
                            horizonImage.pixels[4 * (960 * y + 480) + channel]);
                    };
                    if (std::abs(at(269) - at(270)) > 2 ||
                        std::abs(at(270) - at(271)) > 10)
                        return 37;
                }
            }
            const auto background = viewer.render_readback(
                960, 540, std::span(draws).first(2), true);
            const auto shaded = viewer.render_readback(
                960, 540, std::span(draws).first(3), true);
            const auto glazed = viewer.render_readback(
                960, 540, std::span(draws).first(4), true);
            const auto cut = viewer.render_readback(
                960, 540, std::span(draws).first(5), true);
            if (background.pixels == shaded.pixels ||
                shaded.pixels == glazed.pixels || cut.pixels != glazed.pixels)
                return 8;
            size_t red = 0, green = 0;
            for (size_t i = 0; i < image.pixels.size(); i += 4) {
                auto r = std::to_integer<unsigned>(image.pixels[i]);
                auto g = std::to_integer<unsigned>(image.pixels[i + 1]);
                red += r > g + 100;
                green += g > r + 100;
            }
            std::cout << "red " << red << " green " << green << '\n';
            if (red || green < 2000)
                return 6;
            // Keep the screen footprint fixed while changing clip W. The
            // two complementary versions must cover exactly one panel.
            if (fps == 30) {
                for (float depth : {40.f, 125.f, 225.f}) {
                    auto panel = draws.back();
                    panel.transform = project(0, 3, 0, 0);
                    const auto w =
                        panel.transform[11] * 8 + panel.transform[15];
                    if (w <= 0)
                        return 10;
                    for (auto& coefficient : panel.transform)
                        coefficient *= depth / w;
                    auto versions = std::array{panel, panel};
                    using Detail = MeshDraw::Detail;
                    versions[0].detail = Detail::close;
                    versions[1].detail = Detail::distant;
                    auto mask = [&](MeshDraw part) {
                        auto pixels = viewer.render_readback(
                            320, 180, std::span(&part, 1), true);
                        std::vector<unsigned char> covered;
                        for (size_t i = 0; i < pixels.pixels.size(); i += 4)
                            covered.push_back(
                                std::to_integer<unsigned>(
                                    pixels.pixels[i + 1]) >
                                std::to_integer<unsigned>(pixels.pixels[i]) +
                                    50);
                        return covered;
                    };
                    const auto full = mask(panel);
                    const auto close = mask(versions[0]),
                               farther = mask(versions[1]);
                    const auto all = std::ranges::count(full, 1);
                    const auto nearCount = std::ranges::count(close, 1);
                    const auto farCount = std::ranges::count(farther, 1);
                    for (size_t i = 0; i < full.size(); ++i)
                        if (close[i] + farther[i] != full[i])
                            return 14;
                    if (depth == 125) {
                        for (unsigned i = 0; i < 2; ++i) {
                            versions[i].transform = project(0, 3, 0, 0);
                            versions[i].first_index = 27 + 6 * i;
                            if (mask(versions[i]) != (i == 0 ? close : farther))
                                return 15;
                        }
                    }
                    std::cout << "depth " << depth << " all/near/far " << all
                              << "/" << nearCount << "/" << farCount << '\n';
                    if (!all || all != nearCount + farCount ||
                        (depth == 40 && farCount) ||
                        (depth == 225 && nearCount) ||
                        (depth == 125 && (!nearCount || !farCount)))
                        return 11;
                }
            }
        }
        std::cout << fps << " fps " << ticks << " ticks "
                  << Fingerprint(image.pixels) << '\n';
        if (!reference.empty() && reference != image.pixels)
            return 7;
        if (reference.empty() && stream)
            SaveReadback(argv[2], image);
        reference = std::move(image.pixels);
    }
    if (stream) {
        stream->report(std::cout);
        std::cout << '\n';
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
