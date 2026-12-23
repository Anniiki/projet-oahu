// Native x64 test client: one zone of the local world and one vehicle,
// assembled by the reconstructed modules and drawn directly with D3D12.
// It reads the player's game copy in place, read-only, and writes nothing
// in it. Camera, lighting, LOD and texture-stage choices are inspection
// policies of this project, not the original renderer.
#include "native_zone_scene.hpp"
#include "tdur/assets/world_spots.hpp"

#include <DirectXMath.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace tdur::render::d3d12;
using namespace tdur::client;

namespace {
struct Options {
    std::filesystem::path game_dir;
    std::filesystem::path bank_root;
    std::string level = "Hawai";
    std::string spot_suffix = "EPH_L1A";
    std::size_t spot_index = 0;
    std::optional<std::array<float, 2>> center;
    float radius = 800;
    std::uint32_t terrain_step = 1;
    bool roads = true;
    bool common_textures = true;
    std::string vehicle = "Vehicules/TT_Cpe_QS.bnk";
    std::string rim = "Vehicules/Rim/Audi/TT_Cpe_QS_F_01.bnk";
    bool draw_vehicle = true;
    bool draw_rims = true;
    float vehicle_yaw = 0;
    std::optional<std::array<float, 5>> camera;
    bool headless = false;
    std::uint32_t size = 768;
    std::filesystem::path output_bmp;
    std::uint32_t seconds = 10;
    bool fly = false;
    bool vsync = false;
    bool warp = false;
    std::uint32_t max_texture_size = 1024;
};

Options Parse(int argc, wchar_t** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view name = argv[i];
        const auto value = [&]() -> std::wstring_view {
            if (++i >= argc)
                throw std::invalid_argument("Missing option value");
            return argv[i];
        };
        if (name == L"--game-dir")
            options.game_dir = value();
        else if (name == L"--bank-root")
            options.bank_root = value();
        else if (name == L"--level")
            options.level = Ascii(value());
        else if (name == L"--spot-suffix")
            options.spot_suffix = Ascii(value());
        else if (name == L"--spot-index")
            options.spot_index = Number<std::size_t>(value());
        else if (name == L"--center")
            options.center = Floats<2>(value());
        else if (name == L"--radius")
            options.radius = Number<float>(value());
        else if (name == L"--terrain-step")
            options.terrain_step = Number<std::uint32_t>(value());
        else if (name == L"--no-roads")
            options.roads = false;
        else if (name == L"--no-common-textures")
            options.common_textures = false;
        else if (name == L"--vehicle")
            options.vehicle = Ascii(value());
        else if (name == L"--no-vehicle")
            options.draw_vehicle = false;
        else if (name == L"--rim")
            options.rim = Ascii(value());
        else if (name == L"--no-rims")
            options.draw_rims = false;
        else if (name == L"--vehicle-yaw")
            options.vehicle_yaw = Number<float>(value());
        else if (name == L"--camera")
            options.camera = Floats<5>(value());
        else if (name == L"--headless")
            options.headless = true;
        else if (name == L"--size")
            options.size = Number<std::uint32_t>(value());
        else if (name == L"--output-bmp")
            options.output_bmp = value();
        else if (name == L"--seconds")
            options.seconds = Number<std::uint32_t>(value());
        else if (name == L"--fly")
            options.fly = true;
        else if (name == L"--vsync")
            options.vsync = true;
        else if (name == L"--warp")
            options.warp = true;
        else if (name == L"--max-texture-size")
            options.max_texture_size = Number<std::uint32_t>(value());
        else
            throw std::invalid_argument("Unknown option: " + Ascii(name));
    }
    if (options.game_dir.empty() && options.bank_root.empty())
        throw std::invalid_argument("Give --game-dir or --bank-root");
    if (options.bank_root.empty())
        options.bank_root = options.game_dir / "Euro" / "Bnk";
    if (options.radius < 0 || options.radius > 4000)
        throw std::invalid_argument("--radius must be 0..4000");
    if (options.terrain_step == 0 || 256 % options.terrain_step)
        throw std::invalid_argument("--terrain-step must divide 256");
    if (options.size < 64 || options.size > 4096)
        throw std::invalid_argument("--size must be 64..4096");
    if (options.seconds < 1 || options.seconds > 600)
        throw std::invalid_argument("--seconds must be 1..600");
    if (options.max_texture_size < 16 || options.max_texture_size > 4096)
        throw std::invalid_argument("--max-texture-size must be 16..4096");
    return options;
}

struct Camera {
    float x{}, y{}, z{};
    float yaw{}, pitch{};
};

std::array<float, 16> ViewProjection(const Camera& camera, std::uint32_t width,
                                     std::uint32_t height) {
    using namespace DirectX;
    const auto eye = XMVectorSet(camera.x, camera.y, camera.z, 1);
    const auto direction = XMVectorSet(
        std::sin(camera.yaw) * std::cos(camera.pitch), std::sin(camera.pitch),
        std::cos(camera.yaw) * std::cos(camera.pitch), 0);
    const auto view = XMMatrixLookToLH(eye, direction, XMVectorSet(0, 1, 0, 0));
    const auto projection =
        XMMatrixPerspectiveFovLH(XMConvertToRadians(60.0f),
                                 float(width) / float(height), 0.25f, 8000.0f);
    XMFLOAT4X4 stored;
    XMStoreFloat4x4(&stored, view * projection);
    std::array<float, 16> matrix;
    std::memcpy(matrix.data(), &stored, sizeof(stored));
    return matrix;
}

std::vector<MeshDraw> Draws(const world::ZoneAssembly& zone,
                            const std::vector<MeshSampler>& samplers,
                            const std::array<float, 16>& camera) {
    std::vector<MeshDraw> result;
    result.reserve(zone.draws().size());
    for (std::size_t d = 0; d < zone.draws().size(); ++d) {
        const auto& draw = zone.draws()[d];
        MeshDraw item{draw.first_index, draw.index_count};
        for (std::size_t row = 0; row < 4; ++row)
            for (std::size_t col = 0; col < 4; ++col) {
                double value = 0;
                for (std::size_t k = 0; k < 4; ++k)
                    value +=
                        double(draw.world[row * 4 + k]) * camera[k * 4 + col];
                item.transform[row * 4 + col] = float(value);
            }
        if (draw.texture) {
            item.texture_index = *draw.texture;
            item.sampler = samplers[d];
        }
        result.push_back(item);
    }
    return result;
}

struct Input {
    std::array<bool, 256> keys{};
    bool dragging{};
    POINT last{};
    float yaw_delta{}, pitch_delta{};
};
Input* g_input = nullptr;

LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM word,
                                 LPARAM data) {
    switch (message) {
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    case WM_KEYDOWN:
        if (word == VK_ESCAPE) {
            DestroyWindow(window);
            return 0;
        }
        if (g_input && word < 256)
            g_input->keys[word] = true;
        return 0;
    case WM_KEYUP:
        if (g_input && word < 256)
            g_input->keys[word] = false;
        return 0;
    case WM_RBUTTONDOWN:
        if (g_input) {
            g_input->dragging = true;
            g_input->last = {short(LOWORD(data)), short(HIWORD(data))};
            SetCapture(window);
        }
        return 0;
    case WM_RBUTTONUP:
        if (g_input)
            g_input->dragging = false;
        ReleaseCapture();
        return 0;
    case WM_MOUSEMOVE:
        if (g_input && g_input->dragging) {
            const POINT now{short(LOWORD(data)), short(HIWORD(data))};
            g_input->yaw_delta += float(now.x - g_input->last.x) * 0.005f;
            g_input->pitch_delta -= float(now.y - g_input->last.y) * 0.005f;
            g_input->last = now;
        }
        return 0;
    default:
        return DefWindowProcW(window, message, word, data);
    }
}

class ZoneWindow {
  public:
    ZoneWindow() {
        WNDCLASSW description{};
        description.lpfnWndProc = WindowProcedure;
        description.hInstance = GetModuleHandleW(nullptr);
        description.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        description.lpszClassName = ClassName;
        if (!RegisterClassW(&description))
            Check(HRESULT_FROM_WIN32(GetLastError()), "Register zone window");
        RECT bounds{0, 0, 1280, 720};
        AdjustWindowRect(&bounds, WS_OVERLAPPEDWINDOW, FALSE);
        window_ = CreateWindowExW(
            0, ClassName, L"TDU-Recompilation | Native D3D12 client (test)",
            WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
            bounds.right - bounds.left, bounds.bottom - bounds.top, nullptr,
            nullptr, description.hInstance, nullptr);
        if (!window_)
            Check(HRESULT_FROM_WIN32(GetLastError()), "Create zone window");
    }
    ~ZoneWindow() {
        if (window_ && IsWindow(window_))
            DestroyWindow(window_);
        UnregisterClassW(ClassName, GetModuleHandleW(nullptr));
    }
    ZoneWindow(const ZoneWindow&) = delete;
    ZoneWindow& operator=(const ZoneWindow&) = delete;
    HWND get() const { return window_; }

  private:
    static constexpr wchar_t ClassName[] = L"TDUR_Native_Zone_Client";
    HWND window_ = nullptr;
};

struct FrameStats {
    std::uint32_t frames{};
    double seconds{};
    double p50{}, p95{}, p99{}, max{}, mean_fps{};
    std::uint32_t width{}, height{};
    bool tearing{};
};

FrameStats Run(NativeDevice& native, MeshViewer& viewer,
               const world::ZoneAssembly& zone,
               const std::vector<MeshSampler>& samplers, Camera camera,
               const std::array<float, 3>& focus, const Options& options) {
    ZoneWindow window;
    Input input;
    g_input = &input;
    RECT client{};
    GetClientRect(window.get(), &client);
    std::uint32_t width = std::uint32_t(client.right);
    std::uint32_t height = std::uint32_t(client.bottom);
    native.createSwapchain(window.get(), width, height);
    ShowWindow(window.get(), SW_SHOWNOACTIVATE);
    using Clock = std::chrono::steady_clock;
    const auto start = Clock::now();
    const auto deadline = start + std::chrono::seconds(options.seconds);
    auto previous = start;
    std::vector<double> intervals;
    intervals.reserve(100'000);
    bool running = true;
    while (running && Clock::now() < deadline) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT)
                running = false;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (!running || !IsWindow(window.get()))
            break;
        GetClientRect(window.get(), &client);
        const auto w = std::uint32_t(client.right);
        const auto h = std::uint32_t(client.bottom);
        if (!w || !h) {
            Sleep(10);
            continue;
        }
        if (w != width || h != height) {
            native.resizeSwapchain(w, h);
            width = w;
            height = h;
        }
        const auto now = Clock::now();
        const double dt = std::chrono::duration<double>(now - previous).count();
        if (!intervals.empty() || now != start)
            intervals.push_back(dt * 1000.0);
        previous = now;
        const double t = std::chrono::duration<double>(now - start).count();
        if (options.fly) {
            // Scripted orbit around the vehicle, for repeatable timings.
            const double angle = t * 0.35;
            camera.x = float(focus[0] + 40 * std::sin(angle));
            camera.z = float(focus[2] + 40 * std::cos(angle));
            camera.y = focus[1] + 14;
            camera.yaw = float(angle + 3.14159265358979);
            camera.pitch = -0.33f;
        } else {
            camera.yaw += input.yaw_delta;
            camera.pitch =
                std::clamp(camera.pitch + input.pitch_delta, -1.5f, 1.5f);
            input.yaw_delta = input.pitch_delta = 0;
            const float speed =
                float(dt) * (input.keys[VK_SHIFT] ? 150.0f : 30.0f);
            const float turn = float(dt) * 1.5f;
            if (input.keys[VK_LEFT])
                camera.yaw -= turn;
            if (input.keys[VK_RIGHT])
                camera.yaw += turn;
            if (input.keys[VK_UP])
                camera.pitch = std::min(1.5f, camera.pitch + turn);
            if (input.keys[VK_DOWN])
                camera.pitch = std::max(-1.5f, camera.pitch - turn);
            const float fx = std::sin(camera.yaw) * std::cos(camera.pitch);
            const float fy = std::sin(camera.pitch);
            const float fz = std::cos(camera.yaw) * std::cos(camera.pitch);
            const float rx = std::cos(camera.yaw);
            const float rz = -std::sin(camera.yaw);
            const float forward =
                float(input.keys['W']) - float(input.keys['S']);
            const float strafe =
                float(input.keys['D']) - float(input.keys['A']);
            const float lift = float(input.keys['E']) - float(input.keys['Q']);
            camera.x += speed * (forward * fx + strafe * rx);
            camera.y += speed * (forward * fy + lift);
            camera.z += speed * (forward * fz + strafe * rz);
        }
        const auto draws =
            Draws(zone, samplers, ViewProjection(camera, width, height));
        (void)viewer.present_async(draws, true, options.vsync);
    }
    native.waitForIdle();
    g_input = nullptr;
    FrameStats stats;
    stats.width = width;
    stats.height = height;
    stats.tearing = native.tearingSupported() && !options.vsync;
    stats.frames = std::uint32_t(intervals.size());
    stats.seconds = std::chrono::duration<double>(previous - start).count();
    if (!intervals.empty()) {
        // Skip the first interval: it holds the swapchain's first present.
        std::vector<double> sorted(intervals.begin() + 1, intervals.end());
        if (sorted.empty())
            sorted = intervals;
        std::ranges::sort(sorted);
        const auto at = [&](double q) {
            return sorted[std::min(sorted.size() - 1,
                                   std::size_t(q * double(sorted.size())))];
        };
        stats.p50 = at(0.50);
        stats.p95 = at(0.95);
        stats.p99 = at(0.99);
        stats.max = sorted.back();
        double total = 0;
        for (const auto value : sorted)
            total += value;
        stats.mean_fps =
            total > 0 ? 1000.0 * double(sorted.size()) / total : 0.0;
    }
    return stats;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--help") {
        std::cout
            << "TDU-Recompilation - native x64 zone client, D3D12 direct\n"
               "Usage: tdur_view_world --game-dir <copy> [--level Hawai]\n"
               "  [--spot-suffix EPH_L1A --spot-index 0 | --center X,Z]\n"
               "  [--radius 800] [--terrain-step 1] [--no-roads]\n"
               "  [--vehicle Vehicules/TT_Cpe_QS.bnk | --no-vehicle] "
               "[--vehicle-yaw deg]\n"
               "  [--rim Vehicules/Rim/Audi/TT_Cpe_QS_F_01.bnk | --no-rims]\n"
               "  [--camera X,Y,Z,yawdeg,pitchdeg] [--headless --size 768 "
               "--output-bmp <new-file>]\n"
               "  [--seconds 10] [--fly] [--vsync] [--warp] "
               "[--max-texture-size 1024]\n"
               "Window: W/S/A/D move, Q/E down/up, arrows or right drag "
               "look, Shift fast, Esc quits.\n"
               "The game copy is opened read-only; nothing is written in "
               "it.\n";
        return 0;
    }
    try {
        const auto options = Parse(argc, argv);
        using Clock = std::chrono::steady_clock;
        const auto load_start = Clock::now();
        BankCache banks(options.bank_root);
        const world::WorldGrid grid;

        // Centre: a level spot, or explicit coordinates.
        std::array<float, 3> focus{};
        std::string spot_label;
        if (options.center) {
            focus = {(*options.center)[0], 0, (*options.center)[1]};
        } else {
            const auto spot_bank = banks.open("Level/" + options.level + "/" +
                                              options.level + "Spt.bnk");
            const auto table_bytes = Member(*spot_bank, options.level + ".spt");
            if (!table_bytes)
                throw std::runtime_error("Level spot table is missing");
            const auto table = assets::WorldSpots::parse(*table_bytes);
            if (!table)
                throw std::runtime_error("WorldSpots: " + table.error().detail);
            const auto found = table->find_suffix(options.spot_suffix);
            if (options.spot_index >= found.size())
                throw std::runtime_error("No spot with that suffix/index");
            const auto& spot = table->spots()[found[options.spot_index]];
            focus = spot.position;
            spot_label = spot.label();
        }

        const auto located =
            world::sectors_near(grid, focus[0], focus[2], options.radius);
        if (!located)
            throw std::runtime_error(located.error());
        if (located->empty())
            throw std::runtime_error("No sector around the centre");

        ZoneLoad load;
        LoadSectors(load, banks, *located, options.level, options.terrain_step,
                    options.roads, options.common_textures);
        auto& zone = load.zone;
        const auto& reports = load.reports;
        const auto& maps = load.maps;
        const auto& absent = load.absent;
        const auto skipped_nodes = load.skipped_nodes;

        if (reports.empty())
            throw std::runtime_error("No sector bank around the centre");
        const auto ground = HeightAt(reports, maps, focus[0], focus[2]);
        if (options.center)
            focus[1] = ground.value_or(0.0f);

        VehicleSelection vehicle;
        std::uint32_t rims_drawn = 0;
        if (options.draw_vehicle) {
            const auto place = world::yaw_translation(
                options.vehicle_yaw * 3.14159265f / 180.0f, focus[0], focus[1],
                focus[2]);
            auto loaded = LoadVehicle(load, banks, options.vehicle, options.rim,
                                      options.draw_rims, place, true);
            vehicle = std::move(loaded.selection);
            rims_drawn = loaded.rims_drawn;
        }

        const auto vertices = ZoneVertices(zone);
        std::vector<MeshSampler> samplers;
        samplers.reserve(zone.draws().size());
        for (const auto& draw : zone.draws())
            samplers.push_back(Sampler(draw.sampler));
        const auto textures =
            DecodeTextures(zone.textures(), options.max_texture_size);
        const auto load_ms =
            std::chrono::duration<double, std::milli>(Clock::now() - load_start)
                .count();

        const auto upload_start = Clock::now();
        NativeDevice native;
        native.initialize(options.warp, false);
        MeshViewer viewer(native);
        viewer.upload(vertices, {zone.indices().data(), zone.indices().size()});
        viewer.upload_textures(textures.gpu);
        const auto upload_ms = std::chrono::duration<double, std::milli>(
                                   Clock::now() - upload_start)
                                   .count();

        Camera camera;
        if (options.camera) {
            camera = {(*options.camera)[0], (*options.camera)[1],
                      (*options.camera)[2],
                      (*options.camera)[3] * 3.14159265f / 180.0f,
                      (*options.camera)[4] * 3.14159265f / 180.0f};
        } else {
            camera = {focus[0] - 16.0f, focus[1] + 6.0f, focus[2] - 16.0f,
                      0.785398f, -0.25f};
        }
        const auto image = viewer.render_readback(
            options.size, options.size,
            Draws(zone, samplers,
                  ViewProjection(camera, options.size, options.size)),
            true);
        const auto covered = Coverage(image);
        SaveReadback(options.output_bmp, image);
        FrameStats stats;
        if (!options.headless)
            stats = Run(native, viewer, zone, samplers, camera, focus, options);
        if (native.validationErrorCount() != 0)
            throw std::runtime_error("D3D12 validation reported errors");

        const auto seams = zone.seams();
        std::ostringstream out;
        out << std::setprecision(9);
        out << "{\"project\":\"TDU-Recompilation\",\"scope\":"
               "\"native-x64-zone-client\",\"game_executed\":false,"
               "\"api\":\"D3D12\",\"process_bits\":"
            << sizeof(void*) * 8 << ",\"adapter\":";
        Quoted(out, native.adapterName());
        out << ",\"software\":" << (options.warp ? "true" : "false")
            << ",\"level\":";
        Quoted(out, options.level);
        out << ",\"spot_label\":";
        Quoted(out, spot_label);
        out << ",\"spot_suffix\":";
        Quoted(out, options.spot_suffix);
        out << ",\"spot_index\":" << options.spot_index << ",\"focus\":["
            << focus[0] << ',' << focus[1] << ',' << focus[2]
            << "],\"terrain_height_at_focus\":";
        if (ground)
            out << *ground;
        else
            out << "null";
        out << ",\"radius\":" << options.radius
            << ",\"terrain_step\":" << options.terrain_step << ",\"sectors\":[";
        for (std::size_t i = 0; i < reports.size(); ++i) {
            const auto& r = reports[i];
            if (i)
                out << ',';
            out << "{\"name\":";
            Quoted(out, r.location.name);
            out << ",\"bank\":";
            Quoted(out, r.bank);
            const auto o = r.location.origin();
            out << ",\"coordinate\":[" << r.location.coordinate.area_x << ','
                << r.location.coordinate.area_y << ','
                << r.location.coordinate.sector_x << ','
                << r.location.coordinate.sector_y << "],\"origin\":[" << o[0]
                << ',' << o[2] << "],\"samples\":[" << r.samples_x << ','
                << r.samples_z << "],\"spacing\":" << r.spacing
                << ",\"height_min\":" << r.height_min
                << ",\"height_max\":" << r.height_max << ",\"sphere\":["
                << r.sphere[0] << ',' << r.sphere[1] << ',' << r.sphere[2]
                << ',' << r.sphere[3]
                << "],\"road_network\":" << (r.roads ? "true" : "false") << '}';
        }
        out << "],\"refusals\":{";
        {
            bool first_refusal = true;
            for (const auto& [reason, count] : load.refusals) {
                if (!first_refusal)
                    out << ',';
                first_refusal = false;
                Quoted(out, reason);
                out << ':' << count;
            }
        }
        out << "},\"absent_sectors\":[";
        for (std::size_t i = 0; i < absent.size(); ++i) {
            if (i)
                out << ',';
            Quoted(out, absent[i]);
        }
        out << "],\"seams\":{\"shared_samples\":" << seams.shared_samples
            << ",\"tile_pairs\":" << seams.tile_pairs
            << ",\"exact_pairs\":" << seams.exact_pairs
            << ",\"near_pairs\":" << seams.near_pairs
            << ",\"max_abs_difference\":" << seams.max_abs_difference
            << "},\"parts\":[";
        std::uint64_t triangles = 0;
        for (std::size_t i = 0; i < zone.parts().size(); ++i) {
            const auto& part = zone.parts()[i];
            if (i)
                out << ',';
            out << "{\"label\":";
            Quoted(out, part.label);
            out << ",\"draws\":" << part.draws
                << ",\"textured_draws\":" << part.textured_draws
                << ",\"unresolved_materials\":" << part.unresolved_materials
                << ",\"unresolved_stages\":" << part.unresolved_stages
                << ",\"triangles\":" << part.triangles << '}';
            triangles += part.triangles;
        }
        out << "],\"vehicle_nodes\":[";
        for (std::size_t i = 0; i < vehicle.names.size(); ++i) {
            if (i)
                out << ',';
            Quoted(out, vehicle.names[i]);
        }
        out << "],\"vehicle_nodes_skipped\":" << vehicle.skipped
            << ",\"rims_drawn\":" << rims_drawn
            << ",\"object_nodes_skipped\":" << skipped_nodes
            << ",\"vertices\":" << zone.vertices().size()
            << ",\"indices\":" << zone.indices().size()
            << ",\"triangles\":" << triangles
            << ",\"draws\":" << zone.draws().size()
            << ",\"textures\":" << zone.textures().size()
            << ",\"texture_bytes_rgba8\":" << textures.bytes
            << ",\"banks_opened\":" << banks.count()
            << ",\"load_ms\":" << load_ms << ",\"upload_ms\":" << upload_ms
            << ",\"readback_size\":" << options.size
            << ",\"coverage_pixels\":" << covered
            << ",\"rendered_rgba_fnv1a64\":\"" << std::hex << std::setw(16)
            << std::setfill('0') << Fingerprint(image.pixels) << std::dec
            << std::setfill(' ') << "\",\"camera\":[" << camera.x << ','
            << camera.y << ',' << camera.z << ',' << camera.yaw << ','
            << camera.pitch << "],\"frames\":" << stats.frames
            << ",\"frame_seconds\":" << stats.seconds
            << ",\"frame_ms_p50\":" << stats.p50
            << ",\"frame_ms_p95\":" << stats.p95
            << ",\"frame_ms_p99\":" << stats.p99
            << ",\"frame_ms_max\":" << stats.max
            << ",\"mean_fps\":" << stats.mean_fps << ",\"present_size\":["
            << stats.width << ',' << stats.height
            << "],\"vsync\":" << (options.vsync ? "true" : "false")
            << ",\"tearing\":" << (stats.tearing ? "true" : "false")
            << ",\"scripted_camera\":" << (options.fly ? "true" : "false")
            << ",\"original_shaders_reconstructed\":false,"
               "\"dxil_cache_used\":false,\"inspection_lighting\":true,"
               "\"texture_stage_policy\":\"first-cached-stage\","
               "\"lod_policy\":\"inspection\"}\n";
        std::cout << out.str();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "TDU-Recompilation zone client: " << error.what() << '\n';
        return 1;
    }
}
