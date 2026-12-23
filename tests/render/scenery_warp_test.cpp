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
        return placed && placed == seen && textured ? 0 : 12;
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
    NativeDevice device;
    device.initialize(true, false);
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
                vertices.push_back({{xc + dx, h, 8}, {1, 1, 1, 1}});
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
                    auto count = [&](std::span<const MeshDraw> parts) {
                        auto pixels =
                            viewer.render_readback(320, 180, parts, true);
                        size_t n = 0;
                        for (size_t i = 0; i < pixels.pixels.size(); i += 4)
                            n += std::to_integer<unsigned>(
                                     pixels.pixels[i + 1]) >
                                 std::to_integer<unsigned>(pixels.pixels[i]) +
                                     50;
                        return n;
                    };
                    const auto all = count(std::span(&panel, 1));
                    const auto nearCount = count(std::span(versions).first(1));
                    const auto farCount = count(std::span(versions).last(1));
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
