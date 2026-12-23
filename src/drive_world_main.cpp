// Native x64 driving client using the Oahu zone and the Audi TT,
// driven with a gamepad through the SDL3 transport and the Xbox 360
// profile of ControllerBindings, or with the keyboard. Simulation runs on
// the fixed 90 Hz physics steps of FixedStepScheduler, decoupled from the
// display; the presentation samples dated poses.
//
// The vehicle model, the chase camera, the keyboard layout, the reverse and
// manual-shift rules and the scripted drivers are NEW POLICIES of this
// project, not the game's (see docs/evidence/native_driving_client.md). The
// player's game copy is opened read-only and nothing is written in it.
// The model now takes the car's own data (car_tuning.hpp): mass,
// gearing, torque curve, driven wheels, and declared readings of its tyres
// and brake balance (and of its drag with --drag-reading); --strict-data
// keeps the data only and --inspection-tuning the original values.
//
// Engine sound uses the samples and CarVSTConfig.xmb of
// Sound/Vehicules/<car>_audio.bnk, volumes and pitches of the game's
// routine 0x007D2E20 from engine speed and torque, played by the player
// policy of VehicleSoundMixer through WASAPI (vehicle_sound_mixer.md).
// With --traffic, cars of the game's traffic banks drive on the level road
// graph (new policy, docs/evidence/native_traffic.md).
// The driving HUD is drawn after the scene. The gauges of GAUGES.vmf
// styled by the car's gauge bank and the minimap frame of hud.vmf
// (docs/evidence/native_hud_client.md).
#include "native_hud.hpp"
#include "native_traffic_scene.hpp"
#include "native_zone_scene.hpp"
#include "tdur/assets/wave_adpcm.hpp"
#include "tdur/assets/world_spots.hpp"
#include "tdur/assets/xmb_document.hpp"
#include "tdur/audio/vehicle_sound_mixer.hpp"
#include "tdur/audio/wasapi_output.hpp"
#include "tdur/game/car_physics_catalog.hpp"
#include "tdur/game/chase_camera.hpp"
#include "tdur/game/fixed_step_pump.hpp"
#include "tdur/input/drive_commands.hpp"
#include "tdur/input/sdl_gamepads.hpp"
#include "tdur/physics/car_tuning.hpp"
#include "tdur/physics/drive_vehicle.hpp"
#include "tdur/world/terrain_field.hpp"

#include <SDL3/SDL.h>

#include <DirectXMath.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace tdur::render::d3d12;
using namespace tdur::client;
namespace game = tdur::game;
namespace physics = tdur::physics;
namespace input = tdur::input;
namespace audio = tdur::audio;

namespace {
using Clock = std::chrono::steady_clock;
constexpr double Pi = 3.14159265358979323846;
using Matrix16 = std::array<float, 16>;

enum class Script { none, direct, virtual_pad };
// Tuning of the vehicle model: the car's data and the declared
// readings, the data only, or the original inspection values.
enum class TuningMode { car_data, strict_data, inspection };

struct Options {
    std::filesystem::path game_dir;
    std::filesystem::path bank_root;
    std::string level = "Hawai";
    std::string spot_suffix = "EPH_L1A";
    std::size_t spot_index = 0;
    std::optional<std::array<float, 2>> center;
    float radius = 1200;
    std::uint32_t terrain_step = 1;
    bool roads = true;
    bool common_textures = true;
    std::string vehicle = "Vehicules/TT_Cpe_QS.bnk";
    std::string rim = "Vehicules/Rim/Audi/TT_Cpe_QS_F_01.bnk";
    bool draw_rims = true;
    float vehicle_yaw = 0;
    std::uint32_t seconds = 600;
    bool vsync = false;
    bool warp = false;
    std::uint32_t max_texture_size = 1024;
    std::optional<float> wheel_radius;
    TuningMode tuning = TuningMode::car_data;
    std::optional<std::int64_t> car_id;
    std::string db_language = "us";
    bool drag_reading = false;
    Script script = Script::none;
    bool headless = false;
    std::uint32_t sim_fps = 144;
    std::uint32_t size = 768;
    std::optional<std::uint32_t> width; // headless only
    bool hud = true;                    // Enable the driving HUD by default.
    bool minimap = true;
    std::filesystem::path output_bmp;
    std::filesystem::path trace;
    // Engine sound.
    bool audio = true;
    std::string audio_bank; // Empty: Sound/Vehicules/<vehicle>_audio.bnk.
    bool audio_bank_given = false; // --audio-bank: a failure is fatal.
    std::filesystem::path audio_wav;
    float audio_gain = 1.0f;
    bool audio_low_latency = true;
    std::size_t traffic = 0; // cap of traffic cars, 0: no traffic
    std::size_t traffic_zone = 1;
    std::uint64_t traffic_seed = 0x4e34;
    double traffic_speed_kmh = 50;
    std::string headless_view = "chase"; // or traffic, above, above-traffic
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
        else if (name == L"--rim")
            options.rim = Ascii(value());
        else if (name == L"--no-rims")
            options.draw_rims = false;
        else if (name == L"--vehicle-yaw")
            options.vehicle_yaw = Number<float>(value());
        else if (name == L"--seconds")
            options.seconds = Number<std::uint32_t>(value());
        else if (name == L"--vsync")
            options.vsync = true;
        else if (name == L"--warp")
            options.warp = true;
        else if (name == L"--max-texture-size")
            options.max_texture_size = Number<std::uint32_t>(value());
        else if (name == L"--wheel-radius")
            options.wheel_radius = Number<float>(value());
        else if (name == L"--inspection-tuning")
            options.tuning = TuningMode::inspection;
        else if (name == L"--strict-data")
            options.tuning = TuningMode::strict_data;
        else if (name == L"--car-id")
            options.car_id = Number<std::int64_t>(value());
        else if (name == L"--db-language")
            options.db_language = Ascii(value());
        else if (name == L"--drag-reading")
            options.drag_reading = true;
        else if (name == L"--autodrive")
            options.script = Script::direct;
        else if (name == L"--virtual-pad")
            options.script = Script::virtual_pad;
        else if (name == L"--headless")
            options.headless = true;
        else if (name == L"--sim-fps")
            options.sim_fps = Number<std::uint32_t>(value());
        else if (name == L"--size")
            options.size = Number<std::uint32_t>(value());
        else if (name == L"--width")
            options.width = Number<std::uint32_t>(value());
        else if (name == L"--no-hud")
            options.hud = false;
        else if (name == L"--no-minimap")
            options.minimap = false;
        else if (name == L"--output-bmp")
            options.output_bmp = value();
        else if (name == L"--trace")
            options.trace = value();
        else if (name == L"--no-audio")
            options.audio = false;
        else if (name == L"--audio-bank") {
            options.audio_bank = Ascii(value());
            options.audio_bank_given = true;
        } else if (name == L"--audio-wav")
            options.audio_wav = value();
        else if (name == L"--audio-gain")
            options.audio_gain = Number<float>(value());
        else if (name == L"--audio-standard-period")
            options.audio_low_latency = false;
        else if (name == L"--traffic")
            options.traffic = Number<std::size_t>(value());
        else if (name == L"--traffic-zone")
            options.traffic_zone = Number<std::size_t>(value());
        else if (name == L"--traffic-seed")
            options.traffic_seed = Number<std::uint64_t>(value());
        else if (name == L"--traffic-speed-kmh")
            options.traffic_speed_kmh = Number<double>(value());
        else if (name == L"--headless-view")
            options.headless_view = Ascii(value());
        else
            throw std::invalid_argument("Unknown option: " + Ascii(name));
    }
    if (options.game_dir.empty() && options.bank_root.empty())
        throw std::invalid_argument("Give --game-dir or --bank-root");
    if (options.bank_root.empty())
        options.bank_root = options.game_dir / "Euro" / "Bnk";
    if (!(options.radius >= 100) || options.radius > 4000)
        throw std::invalid_argument("--radius must be 100..4000");
    if (options.terrain_step == 0 || 256 % options.terrain_step)
        throw std::invalid_argument("--terrain-step must divide 256");
    if (options.seconds < 1 || options.seconds > 3600)
        throw std::invalid_argument("--seconds must be 1..3600");
    if (options.max_texture_size < 16 || options.max_texture_size > 4096)
        throw std::invalid_argument("--max-texture-size must be 16..4096");
    if (options.sim_fps < 10 || options.sim_fps > 2000)
        throw std::invalid_argument("--sim-fps must be 10..2000");
    if (options.size < 64 || options.size > 4096)
        throw std::invalid_argument("--size must be 64..4096");
    if (options.width && (*options.width < 64 || *options.width > 4096))
        throw std::invalid_argument("--width must be 64..4096");
    if (options.headless && options.script == Script::none)
        throw std::invalid_argument(
            "--headless needs --autodrive or --virtual-pad");
    if (!(options.audio_gain >= 0 && options.audio_gain <= 4))
        throw std::invalid_argument("--audio-gain must be 0..4");
    if (!options.audio_wav.empty() && (!options.headless || !options.audio))
        throw std::invalid_argument(
            "--audio-wav renders the headless run (no --no-audio)");
    if (options.audio_bank.empty())
        options.audio_bank =
            "Sound/Vehicules/" +
            std::filesystem::path(options.vehicle).stem().string() +
            "_audio.bnk";
    if (options.headless_view != "chase" &&
        options.headless_view != "traffic" &&
        options.headless_view != "above" &&
        options.headless_view != "above-traffic")
        throw std::invalid_argument("--headless-view must be chase, traffic, "
                                    "above or above-traffic");
    if (options.traffic > 512)
        throw std::invalid_argument("--traffic must be 0..512");
    if (options.traffic_zone > 63)
        throw std::invalid_argument("--traffic-zone must be 0..63");
    if (!(options.traffic_speed_kmh >= 5 && options.traffic_speed_kmh <= 150))
        throw std::invalid_argument("--traffic-speed-kmh must be 5..150");
    return options;
}

Matrix16 Multiply(const Matrix16& a, const Matrix16& b) {
    Matrix16 r{};
    for (std::size_t i = 0; i < 4; ++i)
        for (std::size_t j = 0; j < 4; ++j) {
            double sum = 0;
            for (std::size_t k = 0; k < 4; ++k)
                sum += double(a[i * 4 + k]) * b[k * 4 + j];
            r[i * 4 + j] = float(sum);
        }
    return r;
}
Matrix16 Scene(const assets::Scene3DDMatrix& m) {
    Matrix16 r;
    for (std::size_t i = 0; i < 16; ++i)
        r[i] = m[i];
    return r;
}
// Row-vector rotations, the conventions of DirectXMath.
Matrix16 RotationX(double a) {
    const auto c = float(std::cos(a)), s = float(std::sin(a));
    return {1, 0, 0, 0, 0, c, s, 0, 0, -s, c, 0, 0, 0, 0, 1};
}
Matrix16 RotationY(double a) {
    const auto c = float(std::cos(a)), s = float(std::sin(a));
    return {c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, 0, 0, 0, 1};
}
Matrix16 Translation(double x, double y, double z) {
    return {1, 0, 0, 0, 0,        1,        0,        0,
            0, 0, 1, 0, float(x), float(y), float(z), 1};
}

Matrix16 ViewProjection(const game::CameraPose& camera, std::uint32_t width,
                        std::uint32_t height) {
    using namespace DirectX;
    const auto eye = XMVectorSet(float(camera.eye[0]), float(camera.eye[1]),
                                 float(camera.eye[2]), 1);
    const auto at =
        XMVectorSet(float(camera.target[0]), float(camera.target[1]),
                    float(camera.target[2]), 1);
    const auto view = XMMatrixLookAtLH(eye, at, XMVectorSet(0, 1, 0, 0));
    const auto projection = XMMatrixPerspectiveFovLH(
        XMConvertToRadians(60.0f), float(width) / float(height), 0.1f, 8000.0f);
    XMFLOAT4X4 stored;
    XMStoreFloat4x4(&stored, view * projection);
    Matrix16 matrix;
    std::memcpy(matrix.data(), &stored, sizeof(stored));
    return matrix;
}

// The terrain field answers both the vehicle and the camera.
class FieldGround final : public physics::GroundPort,
                          public game::CameraGround {
  public:
    explicit FieldGround(const tdur::world::TerrainField& field)
        : field_(field) {}
    std::optional<physics::GroundContact> ground(double x,
                                                 double z) const override {
        const auto g = field_.sample(x, z);
        if (!g)
            return std::nullopt;
        return physics::GroundContact{
            g->height, {g->normal[0], g->normal[1], g->normal[2]}};
    }
    std::optional<double> height(double x, double z) const override {
        const auto g = field_.sample(x, z);
        if (!g)
            return std::nullopt;
        return g->height;
    }

  private:
    const tdur::world::TerrainField& field_;
};

// Wheels measured on the vehicle's D_RIM_FL/FR/RL/RR nodes. Front and rear
// come from the names; a model facing -Z is turned by 180 degrees. Left and
// right are taken from the drawn geometry (smaller x is left in the body
// frame): on TT_Cpe_QS the "L" nodes lie on +X, so the names are recorded
// as mirrored for this frame, without interpreting why. Rolling radius:
// --wheel-radius if given; else the mean height of the centres above the
// model origin when it is plausible (origin on the ground); else the
// inspection value 0.32 m, reported as such. Tyres are not in the rim bank.
struct WheelLayout {
    physics::VehicleGeometry geometry;
    std::array<std::size_t, 4> rim{};
    std::array<std::string_view, 4> node{};
    std::array<std::array<double, 3>, 4> raw{}; // Node positions, model.
    double model_sign = 1;                      // +1: model forward is +Z.
    bool names_mirrored{};
    const char* radius_source = "nodes";
};
std::expected<WheelLayout, std::string>
MeasureWheels(const std::vector<RimMount>& rims,
              std::optional<float> radius_override) {
    constexpr std::array<std::string_view, 4> names{"D_RIM_FL", "D_RIM_FR",
                                                    "D_RIM_RL", "D_RIM_RR"};
    WheelLayout layout;
    std::array<std::array<double, 3>, 4> p{};
    for (std::size_t w = 0; w < 4; ++w) {
        const auto found = std::ranges::find_if(
            rims, [&](const RimMount& r) { return r.node == names[w]; });
        if (found == rims.end())
            return std::unexpected("Vehicle has no node " +
                                   std::string(names[w]));
        layout.rim[w] = std::size_t(found - rims.begin());
        p[w] = {found->composed[12], found->composed[13], found->composed[14]};
    }
    layout.raw = p;
    std::ostringstream where;
    for (std::size_t w = 0; w < 4; ++w)
        where << ' ' << names[w] << " (" << p[w][0] << ", " << p[w][1] << ", "
              << p[w][2] << ')';
    const double front = (p[0][2] + p[1][2]) / 2,
                 rear = (p[2][2] + p[3][2]) / 2;
    layout.model_sign = front > rear ? 1.0 : -1.0;
    double radius = 0;
    for (std::size_t w = 0; w < 4; ++w) {
        layout.geometry.wheel_centres[w] = {
            p[w][0] * layout.model_sign, p[w][1], p[w][2] * layout.model_sign};
        radius += p[w][1] / 4;
    }
    layout.node = names;
    auto& c = layout.geometry.wheel_centres;
    const bool front_swapped = c[0][0] > c[1][0];
    const bool rear_swapped = c[2][0] > c[3][0];
    if (front_swapped != rear_swapped)
        return std::unexpected("D_RIM front and rear axles disagree on sides:" +
                               where.str());
    if (front_swapped) {
        for (const std::size_t first : {std::size_t{0}, std::size_t{2}}) {
            std::swap(c[first], c[first + 1]);
            std::swap(layout.rim[first], layout.rim[first + 1]);
            std::swap(layout.node[first], layout.node[first + 1]);
        }
        layout.names_mirrored = true;
    }
    if (radius_override) {
        radius = *radius_override;
        layout.radius_source = "option";
    } else if (!(radius > 0.15 && radius < 0.8)) {
        radius = 0.32;
        layout.radius_source = "inspection";
    }
    if (!(radius > 0.05 && radius < 2.0))
        return std::unexpected("Wheel radius outside (0.05, 2):" + where.str());
    layout.geometry.wheel_radius = radius;
    return layout;
}

// Presented state: body pose and the wheels' visual angles and lift.
struct BodyPose {
    physics::VehiclePose body;
    std::array<double, 4> spin{};
    std::array<double, 4> steer{};
    std::array<double, 4> lift{};
};
BodyPose BlendBody(const BodyPose& a, const BodyPose& b, double alpha) {
    BodyPose r;
    r.body = physics::blend_poses(a.body, b.body, alpha);
    for (std::size_t i = 0; i < 4; ++i) {
        r.spin[i] =
            a.spin[i] + std::remainder(b.spin[i] - a.spin[i], 2 * Pi) * alpha;
        r.steer[i] = a.steer[i] + (b.steer[i] - a.steer[i]) * alpha;
        r.lift[i] = a.lift[i] + (b.lift[i] - a.lift[i]) * alpha;
    }
    return r;
}

// Scripted drivers for measurements without hands: a loop of 30 s that
// starts with a return to the spot. Test scripts of this project only.
input::DriveCommandSample ScriptSample(double t) {
    input::DriveCommandSample s;
    const double c = std::fmod(t, 30.0);
    auto& k = s.controls;
    if (c < 0.2)
        s.held[std::size_t(input::DrivePulse::return_to_road)] = true;
    else if (c < 1.0) {
    } else if (c < 9.0) {
        k.throttle = 1.0f;
    } else if (c < 14.0) {
        k.throttle = 0.6f;
        k.steering = float(0.6 * std::sin((c - 9.0) * 1.3));
    } else if (c < 16.5) {
        k.brake = 1.0f;
    } else if (c < 26.0) {
        k.throttle = 0.5f;
        k.steering = -0.35f;
    } else if (c < 28.0) {
        k.brake = 0.7f;
        k.steering = -0.35f;
    } else {
        // Handbrake only: holding the brake at a standstill would engage
        // the reverse gear.
        k.handbrake = true;
    }
    if (c >= 20.0 && c < 20.2)
        s.held[std::size_t(input::DrivePulse::change_view)] = true;
    return s;
}

// Source-owned SDL virtual gamepad driven by ScriptSample: the scripted
// values travel through SDL events, the transport and the bindings.
class VirtualGamepad {
  public:
    VirtualGamepad() {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = Uint16(SDL_JOYSTICK_TYPE_GAMEPAD);
        desc.vendor_id = 0xf17e; // source-owned test identity
        desc.product_id = 0x0237;
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        desc.axis_mask = (1U << SDL_GAMEPAD_AXIS_COUNT) - 1;
        desc.button_mask = (1U << SDL_GAMEPAD_BUTTON_COUNT) - 1;
        desc.name = "TDU-Recompilation scripted pad";
        id_ = SDL_AttachVirtualJoystick(&desc);
        if (!id_)
            throw std::runtime_error(std::string("Virtual pad: ") +
                                     SDL_GetError());
        joystick_ = SDL_OpenJoystick(id_);
        if (!joystick_)
            throw std::runtime_error(std::string("Virtual pad open: ") +
                                     SDL_GetError());
        apply({});
    }
    ~VirtualGamepad() {
        if (joystick_)
            SDL_CloseJoystick(joystick_);
        if (id_)
            (void)SDL_DetachVirtualJoystick(id_);
    }
    VirtualGamepad(const VirtualGamepad&) = delete;
    VirtualGamepad& operator=(const VirtualGamepad&) = delete;
    void apply(const input::DriveCommandSample& s) {
        const auto stick = [](float v) {
            return Sint16(
                std::clamp(std::lround(v * 32767.0f), -32768L, 32767L));
        };
        // Raw trigger axes rest at -32768 and reach 32767 when pressed.
        const auto trigger = [](float v) {
            return Sint16(std::lround(-32768.0 + double(v) * 65535.0));
        };
        (void)SDL_SetJoystickVirtualAxis(joystick_, SDL_GAMEPAD_AXIS_LEFTX,
                                         stick(s.controls.steering));
        (void)SDL_SetJoystickVirtualAxis(joystick_,
                                         SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,
                                         trigger(s.controls.throttle));
        (void)SDL_SetJoystickVirtualAxis(joystick_,
                                         SDL_GAMEPAD_AXIS_LEFT_TRIGGER,
                                         trigger(s.controls.brake));
        (void)SDL_SetJoystickVirtualButton(
            joystick_, SDL_GAMEPAD_BUTTON_BACK,
            s.held[std::size_t(input::DrivePulse::return_to_road)]);
        (void)SDL_SetJoystickVirtualButton(
            joystick_, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
            s.held[std::size_t(input::DrivePulse::change_view)]);
    }

  private:
    SDL_JoystickID id_{};
    SDL_Joystick* joystick_{};
};

struct Percentiles {
    double p50{}, p95{}, p99{}, max{}, mean{};
    std::size_t count{};
};
Percentiles Summarize(std::vector<double> values) {
    Percentiles r;
    r.count = values.size();
    if (values.empty())
        return r;
    std::ranges::sort(values);
    const auto at = [&](double q) {
        return values[std::min(values.size() - 1,
                               std::size_t(q * double(values.size())))];
    };
    r.p50 = at(0.50);
    r.p95 = at(0.95);
    r.p99 = at(0.99);
    r.max = values.back();
    double total = 0;
    for (const auto v : values)
        total += v;
    r.mean = total / double(values.size());
    return r;
}

// Create-new only, like the BMP: CREATE_NEW fails when the file exists, with
// no window between that test and the creation. The handle is returned
// open for writing.
HANDLE CreateNewFile(const std::filesystem::path& path, const char* what) {
    const auto handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                                    CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        throw std::runtime_error(std::string("Cannot create the new ") + what +
                                 " (Win32 error " +
                                 std::to_string(GetLastError()) + ")");
    return handle;
}
void WriteNewFile(const std::filesystem::path& path,
                  std::span<const std::byte> bytes, const char* what) {
    if (bytes.size() > MAXDWORD)
        throw std::runtime_error(std::string("The ") + what +
                                 " is larger than one write");
    const auto handle = CreateNewFile(path, what);
    DWORD written = 0;
    const auto success =
        WriteFile(handle, bytes.data(), DWORD(bytes.size()), &written, nullptr);
    CloseHandle(handle);
    if (!success || written != bytes.size())
        throw std::runtime_error(std::string("Cannot write the ") + what);
}

// ---- Engine sound -------------------------------------------------

// The car's audio bank, read-only: CarVSTConfig.xmb and its SampleFiles
// decoded to mono floats in SampleFiles order. A file that is absent or not
// mono stays empty; the player then reports no_wave for its samples.
struct EngineSoundBank {
    std::string bank;
    audio::VehicleSoundConfig config;
    std::vector<audio::MixerWave> waves;
    std::size_t decoded_frames{};
    double load_ms{};
};
EngineSoundBank LoadEngineSound(BankCache& banks, const std::string& relative) {
    const auto start = Clock::now();
    EngineSoundBank sound;
    sound.bank = relative;
    const auto bank = banks.open(relative);
    const auto xmb = Member(*bank, "CarVSTConfig.xmb");
    if (!xmb)
        throw std::runtime_error(relative + " has no CarVSTConfig.xmb");
    const auto document = assets::XmbDocument::parse(*xmb);
    if (!document)
        throw std::runtime_error("CarVSTConfig.xmb: " +
                                 document.error().detail);
    auto config = audio::VehicleSoundConfig::from_document(*document);
    if (!config)
        throw std::runtime_error("CarVSTConfig.xmb: " + config.error().detail);
    sound.config = std::move(*config);
    for (const auto& file : sound.config.sample_files) {
        audio::MixerWave wave;
        if (const auto bytes = Member(*bank, file)) {
            const auto parsed = assets::Wave::parse(*bytes);
            if (!parsed)
                throw std::runtime_error(file + ": " + parsed.error().detail);
            if (parsed->channels() == 1) {
                wave.sample_rate = parsed->sample_rate();
                wave.samples.reserve(parsed->samples().size());
                for (const auto s : parsed->samples())
                    wave.samples.push_back(float(s) / 32768.0f);
                sound.decoded_frames += wave.samples.size();
            }
        }
        sound.waves.push_back(std::move(wave));
    }
    sound.load_ms =
        std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    return sound;
}

audio::VehicleSoundMixerConfig
MixerSettings(std::uint32_t rate, std::uint32_t channels, float gain) {
    audio::VehicleSoundMixerConfig mc;
    mc.output_rate = rate;
    mc.output_channels = channels;
    mc.master_gain = gain;
    return mc;
}

// Engine speed and torque published at each physics step for the audio
// thread: one writer, one reader, a sequence lock over relaxed atomics.
class EngineControlChannel {
  public:
    struct Snapshot {
        float rpm{}, torque{};
        std::uint64_t sequence{};
        Clock::time_point published{};
    };
    void publish(float rpm, float torque) {
        const auto s = sequence_.load(std::memory_order_relaxed);
        sequence_.store(s + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        rpm_.store(std::bit_cast<std::uint32_t>(rpm),
                   std::memory_order_relaxed);
        torque_.store(std::bit_cast<std::uint32_t>(torque),
                      std::memory_order_relaxed);
        time_.store(Clock::now().time_since_epoch().count(),
                    std::memory_order_relaxed);
        sequence_.store(s + 2, std::memory_order_release);
    }
    // Empty if the writer stayed inside its update for 64 attempts: the
    // audio thread then keeps its previous values instead of spinning.
    std::optional<Snapshot> read() const {
        for (int attempt = 0; attempt < 64; ++attempt) {
            const auto s = sequence_.load(std::memory_order_acquire);
            if (s & 1)
                continue;
            Snapshot r;
            r.rpm = std::bit_cast<float>(rpm_.load(std::memory_order_relaxed));
            r.torque =
                std::bit_cast<float>(torque_.load(std::memory_order_relaxed));
            r.published = Clock::time_point(
                Clock::duration(time_.load(std::memory_order_relaxed)));
            r.sequence = s / 2;
            std::atomic_thread_fence(std::memory_order_acquire);
            if (sequence_.load(std::memory_order_relaxed) == s)
                return r;
        }
        return std::nullopt;
    }

  private:
    std::atomic<std::uint64_t> sequence_{0};
    std::atomic<std::uint32_t> rpm_{0}, torque_{0};
    std::atomic<std::int64_t> time_{0};
};

// Render callback of the WASAPI thread. The mixer is created on the first
// call, once the endpoint's rate and channel count are known; the starter
// (trigger sample "StartEngine") is played once then, a policy of this
// client. Measures the age of each new control value when it is consumed
// and the queue in front of the block that carries it.
class EngineAudio final : public audio::AudioRenderCallback {
  public:
    EngineAudio(const EngineSoundBank& sound,
                const EngineControlChannel& channel, float gain)
        : sound_(sound), channel_(channel), gain_(gain) {
        age_ms_.reserve(1 << 17);
        audible_ms_.reserve(1 << 17);
        clock_ms_.reserve(1 << 17);
    }
    void render(std::span<float> interleaved, const audio::AudioFormat& format,
                const audio::RenderTiming& timing) override {
        if (!mixer_ && error_.empty()) {
            auto created = audio::VehicleSoundMixer::create(
                sound_.config, sound_.waves,
                MixerSettings(format.sample_rate, format.channels, gain_));
            if (created) {
                mixer_.emplace(std::move(*created));
                starter_ = mixer_->trigger("StartEngine");
            } else {
                error_ = created.error().detail;
            }
        }
        if (const auto read = channel_.read())
            last_ = *read;
        else
            ++busy_reads_;
        const auto& snapshot = last_;
        if (mixer_ && snapshot.sequence) {
            audio::MixerControls controls;
            controls.parameters[audio::ParameterEngineRpm] = snapshot.rpm;
            controls.parameters[audio::ParameterEngineTorque] = snapshot.torque;
            mixer_->set_controls(controls);
        }
        if (!mixer_) {
            std::ranges::fill(interleaved, 0.0f);
        } else if (const auto rendered = mixer_->render(interleaved);
                   !rendered) {
            // The refused block is silent; the first reason is kept.
            std::ranges::fill(interleaved, 0.0f);
            if (render_errors_++ == 0)
                first_render_error_ = rendered.error().detail;
        }
        if (snapshot.sequence && snapshot.sequence != seen_) {
            seen_ = snapshot.sequence;
            const double age = std::chrono::duration<double, std::milli>(
                                   timing.now - snapshot.published)
                                   .count();
            if (age_ms_.size() < age_ms_.capacity()) {
                age_ms_.push_back(age);
                audible_ms_.push_back(age + 1000.0 * timing.queued_frames /
                                                format.sample_rate);
                if (timing.clock_queue_ms >= 0)
                    clock_ms_.push_back(age + timing.clock_queue_ms);
            }
        }
        ++blocks_;
    }
    // Read once the output has stopped.
    const std::optional<audio::VehicleSoundMixer>& mixer() const {
        return mixer_;
    }
    const std::string& error() const { return error_; }
    const std::string& first_render_error() const {
        return first_render_error_;
    }
    bool starter() const { return starter_; }
    std::uint64_t blocks() const { return blocks_; }
    std::uint64_t render_errors() const { return render_errors_; }
    std::uint64_t busy_reads() const { return busy_reads_; }
    const std::vector<double>& age_ms() const { return age_ms_; }
    const std::vector<double>& audible_ms() const { return audible_ms_; }
    // Age plus the wait the device clock gives the block's first frame.
    const std::vector<double>& clock_ms() const { return clock_ms_; }

  private:
    const EngineSoundBank& sound_;
    const EngineControlChannel& channel_;
    float gain_{};
    std::optional<audio::VehicleSoundMixer> mixer_;
    EngineControlChannel::Snapshot last_;
    std::uint64_t busy_reads_{};
    std::string error_, first_render_error_;
    bool starter_{};
    std::uint64_t seen_{}, blocks_{}, render_errors_{};
    std::vector<double> age_ms_, audible_ms_, clock_ms_;
};

// What the player does with the car's samples.
struct SampleCounts {
    std::size_t looping{}, triggers{}, common_bank{}, parameters{}, other{};
};
SampleCounts CountSamples(const audio::VehicleSoundMixer& mixer) {
    SampleCounts c;
    for (const auto& s : mixer.samples()) {
        switch (s.status) {
        case audio::MixerSampleStatus::looping:
            ++c.looping;
            break;
        case audio::MixerSampleStatus::trigger:
            ++c.triggers;
            break;
        case audio::MixerSampleStatus::common_bank_not_loaded:
            ++c.common_bank;
            break;
        case audio::MixerSampleStatus::parameter_not_supplied:
            ++c.parameters;
            break;
        default:
            ++c.other;
        }
    }
    return c;
}

std::uint64_t Fnv1a64(std::span<const std::byte> bytes) {
    std::uint64_t h = 0xcbf29ce484222325ULL;
    for (const auto b : bytes) {
        h ^= std::to_integer<std::uint64_t>(b);
        h *= 0x100000001b3ULL;
    }
    return h;
}

// Headless rendering: one control value per physics step, held for the
// step's share of output frames, starter at the first frame. Deterministic.
std::vector<float>
RenderEngineOffline(const EngineSoundBank& sound,
                    std::span<const std::array<float, 2>> steps,
                    std::uint32_t rate, float gain, audio::MixerStats& stats,
                    SampleCounts& counts) {
    auto mixer = audio::VehicleSoundMixer::create(sound.config, sound.waves,
                                                  MixerSettings(rate, 2, gain));
    if (!mixer)
        throw std::runtime_error("Engine sound: " + mixer.error().detail);
    counts = CountSamples(*mixer);
    (void)mixer->trigger("StartEngine");
    const auto frames_until = [&](std::size_t k) {
        return std::size_t(std::uint64_t(k) * rate / 90);
    };
    std::vector<float> pcm(frames_until(steps.size()) * 2);
    for (std::size_t k = 0; k < steps.size(); ++k) {
        audio::MixerControls controls;
        controls.parameters[audio::ParameterEngineRpm] = steps[k][0];
        controls.parameters[audio::ParameterEngineTorque] = steps[k][1];
        mixer->set_controls(controls);
        const auto first = frames_until(k), end = frames_until(k + 1);
        const auto rendered =
            mixer->render(std::span(pcm).subspan(first * 2, (end - first) * 2));
        if (!rendered)
            throw std::runtime_error("Engine sound: " +
                                     rendered.error().detail);
    }
    stats = mixer->stats();
    return pcm;
}

// Everything the fixed ticks touch.
class Simulation final : public game::FixedStepSink {
  public:
    Simulation(physics::DriveVehicle vehicle, game::ChaseCamera camera,
               const FieldGround& ground, std::array<double, 3> spawn)
        : vehicle_(std::move(vehicle)), camera_(std::move(camera)),
          ground_(ground), spawn_(spawn) {
        respawn(0.0);
        step_us_.reserve(1 << 20);
    }

    input::DriveCommandLatch latch;
    // Called at the end of each physics step (engine sound).
    std::function<void(const physics::VehicleTelemetry&)> on_physics;

    // --autodrive: the script is dated on the logic ticks, not sampled per
    // frame, so that runs at different frame rates can be compared.
    void set_scripted(bool scripted) { scripted_ = scripted; }

    void logic_tick(const game::SimulationTick& tick) override {
        commands_ = latch.publish();
        if (scripted_) {
            script_latch_.observe(ScriptSample(tick.deadline_seconds()));
            const auto script = script_latch_.publish();
            input::DriveCommandSample player, scripted;
            player.controls = commands_.controls;
            scripted.controls = script.controls;
            commands_.controls = input::combine(player, scripted).controls;
            for (std::size_t i = 0; i < commands_.pulses.size(); ++i)
                commands_.pulses[i] = std::uint8_t(
                    std::min(255, commands_.pulses[i] + script.pulses[i]));
        }
        const auto pulse = [&](input::DrivePulse p) {
            return commands_.pulses[std::size_t(p)];
        };
        pending_shift_ += pulse(input::DrivePulse::shift_up);
        pending_shift_ -= pulse(input::DrivePulse::shift_down);
        for (std::uint8_t i = 0; i < pulse(input::DrivePulse::change_view); ++i)
            camera_.cycle_view();
        if (pulse(input::DrivePulse::return_to_road)) {
            respawn(last_deadline_);
            ++returns_;
        }
        for (std::size_t i = 0; i < pulses_.size(); ++i)
            pulses_[i] += commands_.pulses[i];
    }

    void physics_tick(const game::SimulationTick& tick) override {
        const auto start = Clock::now();
        const double dt = tick.delta_seconds();
        physics::VehicleInputs in;
        const auto& c = commands_.controls;
        in.steering = std::clamp(double(c.steering), -1.0, 1.0);
        in.throttle = std::clamp(double(c.throttle), 0.0, 1.0);
        in.brake = std::clamp(double(c.brake), 0.0, 1.0);
        in.handbrake = c.handbrake;
        in.shift_request = std::clamp(pending_shift_, -8, 8);
        pending_shift_ = 0;
        const auto gear_before = vehicle_.telemetry().gear;
        const auto outcome = vehicle_.step(in, dt, ground_);
        if (!outcome)
            throw std::runtime_error("Vehicle step: " + outcome.error().detail);
        if (*outcome == physics::VehicleStepOutcome::outside_ground)
            ++outside_;
        const auto& t = vehicle_.telemetry();
        if (t.gear != gear_before)
            ++gear_changes_;
        const auto v = vehicle_.velocity();
        distance_ += std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) * dt;
        max_speed_ = std::max(max_speed_, std::abs(t.forward_speed));
        contacts_[std::min<std::uint32_t>(t.wheels_in_contact, 4)]++;
        if (t.obstacle_wheels)
            ++obstacle_ticks_;
        if (vehicle_.up()[1] < 0)
            ++upside_down_ticks_;
        game::CameraInput look;
        look.look_horizontal = c.look_horizontal;
        look.rear_view = c.rear_view;
        if (const auto pose = camera_.step(target(), look, dt, &ground_); !pose)
            throw std::runtime_error("Camera step: " + pose.error());
        last_deadline_ = tick.deadline_seconds();
        if (trace_)
            write_trace(*outcome);
        bodies_.push(last_deadline_, body());
        cameras_.push(last_deadline_, camera_.pose());
        if (on_physics)
            on_physics(t);
        step_us_.push_back(
            std::chrono::duration<double, std::micro>(Clock::now() - start)
                .count());
        if (traffic_)
            step_traffic(dt);
    }

    // Poses at the presentation date, or the latest while behind.
    std::pair<BodyPose, game::CameraPose>
    present(std::optional<double> when) const {
        if (when) {
            const auto b = bodies_.sample(*when, BlendBody);
            const auto c = cameras_.sample(*when, game::blend_camera);
            if (b && c)
                return {b->pose, c->pose};
        }
        return {bodies_.latest().value_or(body()),
                cameras_.latest().value_or(camera_.pose())};
    }

    // Traffic, stepped after the vehicle on every physics tick
    // (outside the vehicle's step time) with the player as an obstacle.
    void set_traffic(TrafficScene* traffic) {
        traffic_ = traffic;
        if (traffic_) {
            traffic_us_.reserve(1 << 20);
            snapshot_traffic(traffic_now_);
            traffic_before_ = traffic_now_;
        }
    }
    // Traffic poses at the presentation date, blended between the last two
    // ticks; a car moved to a new place (respawn) is not blended.
    void present_traffic(std::optional<double> when,
                         std::vector<game::TrafficPose>& out) const {
        out = traffic_now_;
        if (!when || !(traffic_times_[1] > traffic_times_[0]))
            return;
        const double alpha =
            std::clamp((*when - traffic_times_[0]) /
                           (traffic_times_[1] - traffic_times_[0]),
                       0.0, 1.0);
        for (std::size_t i = 0; i < out.size() && i < traffic_before_.size();
             ++i) {
            const auto& a = traffic_before_[i];
            const auto& b = traffic_now_[i];
            if (!a.active || !b.active || a.model != b.model)
                continue;
            const double dx = b.position[0] - a.position[0],
                         dy = b.position[1] - a.position[1],
                         dz = b.position[2] - a.position[2];
            if (dx * dx + dy * dy + dz * dz > 100.0)
                continue;
            double norm = 0;
            for (std::size_t k = 0; k < 3; ++k) {
                out[i].position[k] =
                    a.position[k] + (b.position[k] - a.position[k]) * alpha;
                out[i].forward[k] =
                    a.forward[k] + (b.forward[k] - a.forward[k]) * alpha;
                norm += out[i].forward[k] * out[i].forward[k];
            }
            norm = std::sqrt(norm);
            if (norm > 1e-9)
                for (auto& value : out[i].forward)
                    value /= norm;
            else
                out[i].forward = b.forward;
        }
    }
    const std::vector<double>& traffic_us() const { return traffic_us_; }

    const physics::DriveVehicle& vehicle() const { return vehicle_; }
    const game::ChaseCamera& camera() const { return camera_; }
    const std::vector<double>& step_us() const { return step_us_; }
    double distance() const { return distance_; }
    double max_speed() const { return max_speed_; }
    std::uint64_t outside() const { return outside_; }
    std::uint64_t obstacle_ticks() const { return obstacle_ticks_; }
    std::uint64_t upside_down_ticks() const { return upside_down_ticks_; }
    std::uint64_t gear_changes() const { return gear_changes_; }
    std::uint64_t returns() const { return returns_; }
    const std::array<std::uint64_t, 5>& contacts() const { return contacts_; }
    const std::array<std::uint64_t, input::DrivePulseCount>& pulses() const {
        return pulses_;
    }

    // One CSV line per physics step (measurement aid of this client).
    void set_trace(std::ostream* trace) {
        trace_ = trace;
        if (trace_)
            *trace_ << "t,x,y,z,ground,up_y,speed_kmh,gear,rpm,contacts,c_fl,"
                       "c_fr,c_rl,c_rr,steering,throttle,brake,handbrake,"
                       "outside,obstacles\n";
    }

  private:
    void write_trace(physics::VehicleStepOutcome outcome) {
        const auto p = vehicle_.pose().position;
        const auto g = ground_.ground(p[0], p[2]);
        const auto& t = vehicle_.telemetry();
        const auto& c = commands_.controls;
        auto& out = *trace_;
        out << std::setprecision(9) << last_deadline_ << ',' << p[0] << ','
            << p[1] << ',' << p[2] << ',';
        if (g)
            out << g->height;
        out << ',' << vehicle_.up()[1] << ',' << t.forward_speed * 3.6 << ','
            << t.gear << ',' << t.engine_rpm << ',' << t.wheels_in_contact;
        for (const auto& wheel : t.wheels)
            out << ',' << wheel.compression;
        out << ',' << c.steering << ',' << c.throttle << ',' << c.brake << ','
            << (c.handbrake ? 1 : 0) << ','
            << (outcome == physics::VehicleStepOutcome::outside_ground ? 1 : 0)
            << ',' << t.obstacle_wheels << '\n';
    }
    game::CameraTarget target() const {
        const auto p = vehicle_.pose().position;
        return {p, vehicle_.forward(), vehicle_.up()};
    }
    BodyPose body() const {
        BodyPose b;
        b.body = vehicle_.pose();
        const auto& wheels = vehicle_.telemetry().wheels;
        for (std::size_t i = 0; i < 4; ++i) {
            b.spin[i] = wheels[i].spin_rad;
            b.steer[i] = wheels[i].steer_rad;
            b.lift[i] = wheels[i].compression;
        }
        return b;
    }
    void snapshot_traffic(std::vector<game::TrafficPose>& out) const {
        const auto& flow = *traffic_->flow;
        out.resize(flow.cars().size());
        for (std::size_t i = 0; i < out.size(); ++i)
            out[i] = flow.pose(i);
    }
    void step_traffic(double dt) {
        const auto start = Clock::now();
        game::TrafficObstacle player;
        player.position = vehicle_.pose().position;
        player.velocity = vehicle_.velocity();
        traffic_->flow->step(dt, player);
        std::swap(traffic_before_, traffic_now_);
        snapshot_traffic(traffic_now_);
        traffic_times_ = {traffic_times_[1], last_deadline_};
        traffic_us_.push_back(
            std::chrono::duration<double, std::micro>(Clock::now() - start)
                .count());
    }
    void respawn(double when) {
        const auto placed =
            vehicle_.place(spawn_[0], spawn_[1], spawn_[2], ground_);
        if (!placed)
            throw std::runtime_error("Vehicle placement: " +
                                     placed.error().detail);
        camera_.reset(target(), &ground_);
        bodies_.invalidate();
        cameras_.invalidate();
        bodies_.push(when, body());
        cameras_.push(when, camera_.pose());
    }

    physics::DriveVehicle vehicle_;
    game::ChaseCamera camera_;
    const FieldGround& ground_;
    std::array<double, 3> spawn_; // x, z, yaw
    input::DriveCommands commands_;
    bool scripted_{};
    input::DriveCommandLatch script_latch_;
    std::int32_t pending_shift_{};
    double last_deadline_{};
    game::PoseHistory<BodyPose> bodies_;
    game::PoseHistory<game::CameraPose> cameras_;
    std::vector<double> step_us_;
    std::ostream* trace_{};
    double distance_{}, max_speed_{};
    std::uint64_t outside_{}, gear_changes_{}, returns_{};
    std::uint64_t obstacle_ticks_{}, upside_down_ticks_{};
    std::array<std::uint64_t, 5> contacts_{};
    std::array<std::uint64_t, input::DrivePulseCount> pulses_{};
    TrafficScene* traffic_{};
    std::vector<game::TrafficPose> traffic_before_, traffic_now_;
    std::array<double, 2> traffic_times_{};
    std::vector<double> traffic_us_;
};

// Model matrix of a traffic car (inspection policy): the model is
// taken to face +Z like the TT, its +X is the left of the travel direction
// in the game frame (left of (dx, dz) is (dz, -dx)), its lowest vertex is
// put on the lane height and the middle of its length on the car's place.
Matrix16 TrafficMatrix(const game::TrafficPose& pose, float low_y,
                       float middle_z) {
    auto f = pose.forward;
    double h = std::hypot(f[0], f[2]);
    if (h < 1e-9) {
        f = {0, 0, 1};
        h = 1;
    }
    const std::array<double, 3> l{f[2] / h, 0, -f[0] / h};
    std::array<double, 3> u{f[1] * l[2] - f[2] * l[1],
                            f[2] * l[0] - f[0] * l[2],
                            f[0] * l[1] - f[1] * l[0]};
    const double n = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    for (auto& value : u)
        value /= n > 1e-9 ? n : 1.0;
    std::array<double, 3> p{};
    for (std::size_t k = 0; k < 3; ++k)
        p[k] =
            pose.position[k] - double(low_y) * u[k] - double(middle_z) * f[k];
    return {float(l[0]), float(l[1]), float(l[2]), 0,
            float(u[0]), float(u[1]), float(u[2]), 0,
            float(f[0]), float(f[1]), float(f[2]), 0,
            float(p[0]), float(p[1]), float(p[2]), 1};
}

// Draw list of one presented frame: static zone draws, the body and the
// four rims with their spin, steering and suspension lift.
class DrawBuilder {
  public:
    DrawBuilder(const tdur::world::ZoneAssembly& zone,
                const std::vector<MeshSampler>& samplers,
                const VehicleLoad& vehicle, const WheelLayout& wheels)
        : zone_(zone), samplers_(samplers), wheels_(wheels) {
        owner_.assign(zone.draws().size(), -1);
        for (auto d = vehicle.body.first; d < vehicle.body.end; ++d)
            owner_[d] = 4;
        for (std::size_t w = 0; w < 4; ++w) {
            const auto& rim = vehicle.rims[wheels.rim[w]];
            for (auto d = rim.draws.first; d < rim.draws.end; ++d)
                owner_[d] = int(w);
            // Rotation part of the node matrix: the rim's orientation.
            rotation_[w] = Scene(rim.composed);
            rotation_[w][12] = rotation_[w][13] = rotation_[w][14] = 0;
            centre_[w] = {rim.composed[12], rim.composed[13], rim.composed[14]};
        }
        model_to_body_ =
            wheels.model_sign > 0 ? Translation(0, 0, 0) : RotationY(Pi);
        draws_.reserve(zone.draws().size());
    }

    // Draws left to the extra appender (traffic models).
    void skip(const DrawRange& range) {
        for (auto d = range.first; d < range.end; ++d)
            owner_[d] = -2;
    }
    std::function<void(std::vector<MeshDraw>&, const Matrix16&)> extra;

    std::span<const MeshDraw> build(const BodyPose& pose,
                                    const Matrix16& view_projection) {
        const auto body =
            Multiply(model_to_body_, physics::pose_matrix(pose.body));
        const auto body_vp = Multiply(body, view_projection);
        std::array<Matrix16, 4> wheel_vp{};
        for (std::size_t w = 0; w < 4; ++w) {
            // Model frame: orientation, roll about the axle, steering, then
            // the node centre lifted by the suspension.
            const auto& c = centre_[w];
            auto m = Multiply(rotation_[w],
                              RotationX(pose.spin[w] * wheels_.model_sign));
            m = Multiply(m, RotationY(pose.steer[w]));
            m = Multiply(m, Translation(c[0], c[1] + pose.lift[w], c[2]));
            wheel_vp[w] = Multiply(m, body_vp);
        }
        draws_.clear();
        for (std::size_t d = 0; d < zone_.draws().size(); ++d) {
            if (owner_[d] == -2)
                continue;
            const auto& draw = zone_.draws()[d];
            MeshDraw item{draw.first_index, draw.index_count};
            const auto world = Scene(draw.world);
            const int owner = owner_[d];
            item.transform = owner < 0    ? Multiply(world, view_projection)
                             : owner == 4 ? Multiply(world, body_vp)
                                          : Multiply(world, wheel_vp[owner]);
            if (draw.texture) {
                item.texture_index = *draw.texture;
                item.sampler = samplers_[d];
            }
            draws_.push_back(item);
        }
        if (extra)
            extra(draws_, view_projection);
        return draws_;
    }

  private:
    const tdur::world::ZoneAssembly& zone_;
    const std::vector<MeshSampler>& samplers_;
    const WheelLayout& wheels_;
    std::vector<int> owner_;
    std::array<Matrix16, 4> rotation_{};
    std::array<std::array<double, 3>, 4> centre_{};
    Matrix16 model_to_body_{};
    std::vector<MeshDraw> draws_;
};

struct KeyState {
    std::array<bool, 256> keys{};
};
KeyState* g_keys = nullptr;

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
        if (g_keys && word < 256)
            g_keys->keys[word] = true;
        return 0;
    case WM_KEYUP:
        if (g_keys && word < 256)
            g_keys->keys[word] = false;
        return 0;
    case WM_KILLFOCUS:
        // Released keys are not reported without focus: drop them. The
        // simulation itself keeps running (no pause on focus loss).
        if (g_keys)
            g_keys->keys = {};
        return 0;
    default:
        return DefWindowProcW(window, message, word, data);
    }
}

class DriveWindow {
  public:
    DriveWindow() {
        WNDCLASSW description{};
        description.lpfnWndProc = WindowProcedure;
        description.hInstance = GetModuleHandleW(nullptr);
        description.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        description.lpszClassName = ClassName;
        if (!RegisterClassW(&description))
            Check(HRESULT_FROM_WIN32(GetLastError()), "Register drive window");
        RECT bounds{0, 0, 1280, 720};
        AdjustWindowRect(&bounds, WS_OVERLAPPEDWINDOW, FALSE);
        window_ = CreateWindowExW(
            0, ClassName, L"TDU-Recompilation | Native D3D12 drive (test)",
            WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
            bounds.right - bounds.left, bounds.bottom - bounds.top, nullptr,
            nullptr, description.hInstance, nullptr);
        if (!window_)
            Check(HRESULT_FROM_WIN32(GetLastError()), "Create drive window");
    }
    ~DriveWindow() {
        if (window_ && IsWindow(window_))
            DestroyWindow(window_);
        UnregisterClassW(ClassName, GetModuleHandleW(nullptr));
    }
    DriveWindow(const DriveWindow&) = delete;
    DriveWindow& operator=(const DriveWindow&) = delete;
    HWND get() const { return window_; }

  private:
    static constexpr wchar_t ClassName[] = L"TDUR_Native_Drive_Client";
    HWND window_ = nullptr;
};

// Input side of a frame: SDL events into the transport, pad and keyboard
// readings into the latch. The pause button is handled here, outside the
// simulation, so that it can also resume.
struct InputStats {
    std::uint64_t sdl_events{}, pad_frames{}, resets{};
    std::size_t pads_seen{};
    std::string driving_pad;
};
class InputFrame {
  public:
    InputFrame(input::SdlGamepads& pads, input::ControllerBindings bindings)
        : pads_(pads), bindings_(bindings) {}
    // Returns true when the pause state toggled.
    bool run(Simulation& sim, const KeyState& keys,
             const std::optional<input::DriveCommandSample>& script,
             VirtualGamepad* virtual_pad) {
        if (virtual_pad && script)
            virtual_pad->apply(*script);
        SDL_Event event;
        bool devices_changed = false;
        while (SDL_PollEvent(&event)) {
            ++stats.sdl_events;
            const auto changes = pads_.handle_event(event);
            if (!changes)
                continue;
            devices_changed = devices_changed || changes->devices_changed;
            if (changes->neutralized_count) {
                ++stats.resets;
                sim.latch.neutralize();
            }
        }
        if (devices_changed)
            refresh_names();
        auto sample = input::evaluate_keyboard(keys.keys);
        if (const auto controls = pads_.controls_snapshot()) {
            if (const auto index = input::select_driving_pad(*controls)) {
                const auto pad = input::evaluate_pad(
                    bindings_, controls->devices[*index].controls);
                if (pad) {
                    sample = input::combine(sample, *pad);
                    ++stats.pad_frames;
                    const auto token = controls->devices[*index].token;
                    if (token != driving_token_) {
                        driving_token_ = token;
                        refresh_names();
                    }
                }
            }
        }
        sim.latch.observe(sample);
        const bool pause = sample.held[std::size_t(input::DrivePulse::pause)];
        const bool toggled = pause && !pause_held_;
        pause_held_ = pause;
        if (toggled)
            refresh_names();
        return toggled;
    }
    void refresh_names() {
        if (const auto snapshot = pads_.snapshot()) {
            stats.pads_seen =
                std::max(stats.pads_seen, snapshot->devices.size());
            for (const auto& device : snapshot->devices)
                if (device.token == driving_token_)
                    stats.driving_pad = device.name;
        }
    }
    InputStats stats;

  private:
    input::SdlGamepads& pads_;
    input::ControllerBindings bindings_;
    bool pause_held_{};
    input::GamepadToken driving_token_{};
};
} // namespace

// The car's data for the vehicle model: its TDU_CarPhysicsData row
// by the vehicle bank's name (and --car-id among duplicates), its tyres and
// the torque curve of its bank. Anything refused leaves the original
// inspection values, and the report says why.
struct CarData {
    std::string status = "inspection";
    std::string file_name;
    std::int64_t car_id{};
    std::size_t row{};
    std::string curve = "not read";
    std::optional<physics::CarTuning> tuning;
};
CarData LoadCarData(const Options& options, BankCache& banks) {
    CarData car;
    car.file_name = std::filesystem::path(options.vehicle).stem().string();
    if (options.tuning == TuningMode::inspection) {
        car.status = "inspection (option)";
        return car;
    }
    if (options.game_dir.empty()) {
        car.status = "refused: the executable needs --game-dir";
        return car;
    }
    const auto catalog = game::CarPhysicsCatalog::load(
        options.game_dir / "TestDriveUnlimited.exe", options.bank_root,
        options.db_language);
    if (!catalog) {
        car.status = "refused: " + catalog.error();
        return car;
    }
    const auto entry = catalog->find(car.file_name, options.car_id);
    if (!entry) {
        car.status = "refused: " + entry.error();
        return car;
    }
    car.car_id = (*entry)->chassis.car_id;
    car.row = (*entry)->row;
    std::optional<assets::TorqueCurve> curve;
    if (const auto bank = banks.open(options.vehicle)) {
        auto read = catalog->torque_curve(*bank, (*entry)->file_name);
        if (read) {
            curve = std::move(*read);
            car.curve = "ok";
        } else {
            car.curve = read.error();
        }
    }
    physics::CarTuningOptions tuning_options;
    tuning_options.readings = options.tuning == TuningMode::car_data;
    tuning_options.drag_reading = options.drag_reading;
    const auto& e = **entry;
    auto tuned = physics::tune_from_car_data({&e.drivetrain, &e.chassis,
                                              e.rims ? &*e.rims : nullptr,
                                              curve ? &*curve : nullptr},
                                             tuning_options);
    if (!tuned) {
        car.status = "refused: " + tuned.error().detail;
        return car;
    }
    car.tuning = std::move(*tuned);
    car.status =
        options.tuning == TuningMode::car_data ? "car-data" : "strict-data";
    return car;
}

void CarDataJson(std::ostream& out, const CarData& car) {
    out << "{\"status\":";
    Quoted(out, car.status);
    out << ",\"file_name\":";
    Quoted(out, car.file_name);
    out << ",\"car_id\":" << car.car_id << ",\"row\":" << car.row
        << ",\"curve\":";
    Quoted(out, car.curve);
    if (car.tuning) {
        out << ",\"layout\":";
        Quoted(out, physics::drive_layout_name(car.tuning->layout));
        out << ",\"fields\":[";
        for (std::size_t i = 0; i < car.tuning->fields.size(); ++i) {
            const auto& f = car.tuning->fields[i];
            out << (i ? "," : "") << "{\"name\":";
            Quoted(out, f.name);
            out << ",\"source\":\""
                << (f.source == physics::TuningSource::data      ? "data"
                    : f.source == physics::TuningSource::reading ? "reading"
                                                                 : "inspection")
                << "\",\"value\":" << f.value << ",\"origin\":";
            Quoted(out, f.origin);
            out << '}';
        }
        out << "],\"notes\":[";
        for (std::size_t i = 0; i < car.tuning->notes.size(); ++i) {
            out << (i ? "," : "");
            Quoted(out, car.tuning->notes[i]);
        }
        out << ']';
    }
    out << '}';
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--help") {
        std::cout
            << "TDU-Recompilation - native x64 driving client, D3D12 direct\n"
               "Usage: tdur_drive_world --game-dir <copy> [--level Hawai]\n"
               "  [--spot-suffix EPH_L1A --spot-index 0 | --center X,Z]\n"
               "  [--radius 1200] [--terrain-step 1] [--no-roads]\n"
               "  [--vehicle Vehicules/TT_Cpe_QS.bnk] [--vehicle-yaw deg]\n"
               "  [--rim Vehicules/Rim/Audi/TT_Cpe_QS_F_01.bnk | --no-rims]\n"
               "  [--seconds 600] [--vsync] [--warp] [--max-texture-size "
               "1024] [--wheel-radius m] [--trace <new.csv>]\n"
               "  [--strict-data | --inspection-tuning] [--car-id N] "
               "[--db-language us] [--drag-reading]\n"
               "  [--autodrive | --virtual-pad] [--headless --sim-fps 144 "
               "--size 768 --output-bmp <new-file>] [--width 1280]\n"
               "  [--no-audio] [--audio-bank Sound/Vehicules/"
               "<vehicle>_audio.bnk] [--audio-gain 1]\n"
               "  [--audio-standard-period] [--audio-wav <new.wav> "
               "(headless)]\n"
               "  [--traffic <max cars> [--traffic-zone 1] [--traffic-seed n]"
               " [--traffic-speed-kmh 50]]\n"
               "  [--headless-view chase|traffic|above|above-traffic] (final "
               "image only)\n"
               "  [--no-hud] [--no-minimap]\n"
               "Pad (Xbox 360 profile): left stick steer, RT accelerate, LT "
               "brake/reverse, X handbrake,\n"
               "  Y/B shift up/down (manual until standstill), RB view, LB "
               "rear view, right stick look,\n"
               "  Back return to the spot, Start pause.\n"
               "Keyboard: W/S or arrows pedals, A/D or arrows steer, Space "
               "handbrake, E/Q shift,\n"
               "  C view, B rear view, R return, P pause, Esc quits.\n"
               "The game copy is opened read-only; nothing is written in "
               "it.\n";
        return 0;
    }
    try {
        const auto options = Parse(argc, argv);
        const auto load_start = Clock::now();
        BankCache banks(options.bank_root);
        const tdur::world::WorldGrid grid;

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
            tdur::world::sectors_near(grid, focus[0], focus[2], options.radius);
        if (!located)
            throw std::runtime_error(located.error());
        ZoneLoad load;
        LoadSectors(load, banks, *located, options.level, options.terrain_step,
                    options.roads, options.common_textures);
        if (load.reports.empty())
            throw std::runtime_error("No sector bank around the centre");
        tdur::world::TerrainField field;
        for (std::size_t i = 0; i < load.maps.size(); ++i) {
            const auto added =
                field.add_tile(load.maps[i], load.reports[i].location.origin(),
                               options.terrain_step);
            if (!added)
                throw std::runtime_error(load.reports[i].location.name + ": " +
                                         added.error());
        }
        const auto vehicle_load = LoadVehicle(
            load, banks, options.vehicle, options.rim, options.draw_rims,
            tdur::world::translation(0, 0, 0), false);
        if (!options.draw_rims)
            throw std::runtime_error(
                "The driving client measures its wheels on the rims");
        // The car's data; its tyre radius unless --wheel-radius.
        const auto car = LoadCarData(options, banks);
        std::optional<float> radius = options.wheel_radius;
        const bool radius_from_rims =
            !radius && car.tuning && car.tuning->wheel_radius_m;
        if (radius_from_rims)
            radius = float(*car.tuning->wheel_radius_m);
        auto wheels = MeasureWheels(vehicle_load.rims, radius);
        if (!wheels)
            throw std::runtime_error(wheels.error());
        if (radius_from_rims)
            wheels->radius_source = "rims-reading";
        std::unique_ptr<TrafficScene> traffic;
        if (options.traffic) {
            TrafficSetup setup;
            setup.game_dir = options.game_dir;
            setup.level = options.level;
            setup.focus = focus;
            setup.radius = options.radius;
            setup.zone = options.traffic_zone;
            setup.cap = options.traffic;
            setup.base_speed = options.traffic_speed_kmh / 3.6;
            setup.seed = options.traffic_seed;
            traffic = LoadTraffic(load, banks, setup);
        }

        const auto vertices = ZoneVertices(load.zone);
        std::vector<MeshSampler> samplers;
        samplers.reserve(load.zone.draws().size());
        for (const auto& draw : load.zone.draws())
            samplers.push_back(Sampler(draw.sampler));
        const auto textures =
            DecodeTextures(load.zone.textures(), options.max_texture_size);
        const auto load_ms =
            std::chrono::duration<double, std::milli>(Clock::now() - load_start)
                .count();

        auto vehicle = physics::DriveVehicle::create(
            wheels->geometry,
            car.tuning ? car.tuning->tuning : physics::VehicleTuning{});
        if (!vehicle) {
            std::ostringstream where;
            for (const auto& raw : wheels->raw)
                where << " (" << raw[0] << ", " << raw[1] << ", " << raw[2]
                      << ')';
            throw std::runtime_error("Vehicle: " + vehicle.error().detail +
                                     "; D_RIM nodes" + where.str());
        }
        auto camera = game::ChaseCamera::create();
        if (!camera)
            throw std::runtime_error("Camera: " + camera.error());
        const FieldGround ground(field);
        const double yaw = options.vehicle_yaw * Pi / 180.0;
        Simulation sim(std::move(*vehicle), std::move(*camera), ground,
                       {focus[0], focus[2], yaw});
        sim.set_scripted(options.script == Script::direct);

        // Engine sound: the physics steps feed the audio thread (window)
        // or a list rendered after the run (headless).
        std::optional<EngineSoundBank> engine_sound;
        std::string audio_load_error;
        EngineControlChannel engine_channel;
        std::vector<std::array<float, 2>> engine_steps;
        if (options.audio) {
            // Early test so that a long run is not lost; the final write is
            // create-new only anyway.
            if (!options.audio_wav.empty() &&
                std::filesystem::exists(options.audio_wav))
                throw std::runtime_error("The audio WAVE file already exists");
            try {
                engine_sound = LoadEngineSound(banks, options.audio_bank);
            } catch (const std::exception& error) {
                // The bank named after --vehicle may be absent or refused:
                // the client drives on without sound and reports why. A
                // bank given by --audio-bank, or a requested --audio-wav,
                // stays fatal.
                if (options.audio_bank_given || !options.audio_wav.empty())
                    throw;
                audio_load_error = error.what();
            }
        }
        if (engine_sound) {
            if (options.headless) {
                engine_steps.reserve(std::size_t(options.seconds) * 90 + 16);
                sim.on_physics = [&](const physics::VehicleTelemetry& t) {
                    engine_steps.push_back(
                        {float(t.engine_rpm), float(t.engine_torque_nm)});
                };
            } else {
                sim.on_physics = [&](const physics::VehicleTelemetry& t) {
                    engine_channel.publish(float(t.engine_rpm),
                                           float(t.engine_torque_nm));
                };
            }
        }
        std::unique_ptr<EngineAudio> engine_audio;
        std::optional<audio::WasapiReport> wasapi_report;
        std::string audio_error;
        std::vector<float> offline_pcm;
        audio::MixerStats offline_stats;
        SampleCounts sample_counts;
        std::uint64_t audio_fingerprint = 0;
        constexpr std::uint32_t OfflineRate = 48000;

        sim.set_traffic(traffic.get());
        std::ofstream trace;
        if (!options.trace.empty()) {
            // Create-new only, like the BMP: CREATE_NEW reserves the name
            // (an existing file is kept), then the stream opens the empty
            // file just created.
            CloseHandle(CreateNewFile(options.trace, "trace file"));
            trace.open(options.trace, std::ios::out | std::ios::trunc);
            if (!trace)
                throw std::runtime_error("Cannot create the trace file");
            sim.set_trace(&trace);
        }
        auto pump = game::FixedStepPump::create();
        if (!pump)
            throw std::runtime_error("Fixed-step pump refused its defaults");

        // Commands from pads work without focus: an explicit choice of this
        // client (continuity out of focus), made before SDL starts.
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        auto pads = input::SdlGamepads::create();
        if (!pads)
            throw std::runtime_error("SDL gamepads: " + pads.error().detail);
        std::unique_ptr<VirtualGamepad> virtual_pad;
        if (options.script == Script::virtual_pad)
            virtual_pad = std::make_unique<VirtualGamepad>();
        InputFrame inputs(**pads,
                          input::ControllerBindings::xbox360_defaults());

        const auto upload_start = Clock::now();
        NativeDevice native;
        native.initialize(options.warp, false);
        MeshViewer viewer(native);
        viewer.upload(vertices,
                      {load.zone.indices().data(), load.zone.indices().size()});
        viewer.upload_textures(textures.gpu);
        const auto upload_ms = std::chrono::duration<double, std::milli>(
                                   Clock::now() - upload_start)
                                   .count();
        DrawBuilder builder(load.zone, samplers, vehicle_load, *wheels);
        std::vector<game::TrafficPose> traffic_poses;
        if (traffic) {
            for (const auto& model : traffic->models)
                builder.skip(model.draws);
            builder.extra = [&](std::vector<MeshDraw>& draws,
                                const Matrix16& view_projection) {
                for (const auto& pose : traffic_poses) {
                    if (!pose.active)
                        continue;
                    const auto& model = traffic->models[pose.model];
                    const auto mvp = Multiply(
                        TrafficMatrix(pose, model.low[1],
                                      (model.low[2] + model.high[2]) / 2),
                        view_projection);
                    for (auto d = model.draws.first; d < model.draws.end; ++d) {
                        const auto& draw = load.zone.draws()[d];
                        MeshDraw item{draw.first_index, draw.index_count};
                        item.transform = Multiply(Scene(draw.world), mvp);
                        if (draw.texture) {
                            item.texture_index = *draw.texture;
                            item.sampler = samplers[d];
                        }
                        draws.push_back(item);
                    }
                }
            };
        }
        // Driving HUD: GAUGES.vmf, the car's gauge bank and the
        // minimap frame of hud.vmf, drawn after the scene by HudOverlay.
        HudOverlay overlay(native);
        std::optional<NativeHud> hud;
        if (options.hud) {
            const auto first_width =
                options.headless ? options.width.value_or(options.size) : 1280;
            hud.emplace(banks,
                        std::filesystem::path(options.vehicle).stem().string(),
                        first_width > 640, options.minimap);
            if (options.minimap)
                hud->set_roads(RoadTriangles(load.zone));
            hud->upload(overlay);
            viewer.set_overlay(&overlay);
        }
        const auto update_hud = [&](std::uint32_t w, std::uint32_t h) {
            if (!hud)
                return;
            const auto& t = sim.vehicle().telemetry();
            const auto pose = sim.vehicle().pose();
            const auto& q = pose.rotation; // x y z w; the model looks +Z
            HudFrameInput input{float(std::abs(t.forward_speed)),
                                float(t.engine_rpm), t.gear,
                                float(sim.distance() / 1000.0)};
            input.x = float(pose.position[0]);
            input.z = float(pose.position[2]);
            input.forward_x = float(2 * (q[0] * q[2] + q[3] * q[1]));
            input.forward_z = float(1 - 2 * (q[0] * q[0] + q[1] * q[1]));
            hud->update(overlay, input, w, h);
        };

        std::vector<double> frame_ms, frame_cpu_ms;
        frame_ms.reserve(1 << 20);
        frame_cpu_ms.reserve(1 << 20);
        bool paused = false;
        std::uint64_t pause_toggles = 0;
        std::uint32_t width = options.width.value_or(options.size),
                      height = options.size;
        std::uint64_t image_fingerprint = 0;
        std::uint32_t covered = 0;
        double simulated_seconds = 0;
        const KeyState no_keys{};

        if (options.headless) {
            // Simulated clock: deterministic, independent of this machine.
            const auto frames =
                std::uint64_t(options.seconds) * options.sim_fps;
            const std::int64_t total =
                std::int64_t(options.seconds) * 1'000'000'000LL;
            std::int64_t sent = 0;
            for (std::uint64_t f = 1; f <= frames; ++f) {
                const double t = double(sent) / 1e9;
                if (inputs.run(sim, no_keys, ScriptSample(t),
                               virtual_pad.get())) {
                    paused = !paused;
                    ++pause_toggles;
                }
                const auto target = std::int64_t((long double)(f)*total /
                                                 (long double)(frames));
                const auto report = pump->pump(
                    std::chrono::nanoseconds(target - sent), paused, sim);
                sent = target;
                if (!report)
                    throw std::runtime_error("Fixed-step interval refused");
            }
            simulated_seconds = double(sent) / 1e9;
            const auto [body, cam] =
                sim.present(pump->snapshot().presentation_seconds);
            if (traffic)
                sim.present_traffic(pump->snapshot().presentation_seconds,
                                    traffic_poses);
            // Inspection views of the final image (aid of this client):
            // straight down on the player, behind or straight down on the
            // nearest traffic car.
            auto view = cam;
            const auto& at = body.body.position;
            if (options.headless_view == "above") {
                view.eye = {at[0], at[1] + 150.0, at[2] + 0.01};
                view.target = {at[0], at[1], at[2]};
            } else if (options.headless_view == "traffic" ||
                       options.headless_view == "above-traffic") {
                const game::TrafficPose* nearest = nullptr;
                double best = 1e300;
                for (const auto& pose : traffic_poses) {
                    const double d = std::hypot(pose.position[0] - at[0],
                                                pose.position[2] - at[2]);
                    if (pose.active && d < best) {
                        best = d;
                        nearest = &pose;
                    }
                }
                if (nearest) {
                    const auto& p = nearest->position;
                    const auto& f = nearest->forward;
                    if (options.headless_view == "traffic") {
                        view.eye = {p[0] - 14 * f[0], p[1] + 6,
                                    p[2] - 14 * f[2]};
                        view.target = {p[0], p[1] + 1, p[2]};
                    } else {
                        view.eye = {p[0], p[1] + 45, p[2] + 0.01};
                        view.target = {p[0], p[1], p[2]};
                    }
                }
            }
            const auto draws =
                builder.build(body, ViewProjection(view, width, height));
            update_hud(width, height);
            const auto image =
                viewer.render_readback(width, height, draws, true);
            covered = Coverage(image);
            image_fingerprint = Fingerprint(image.pixels);
            SaveReadback(options.output_bmp, image);
            if (engine_sound) {
                offline_pcm = RenderEngineOffline(
                    *engine_sound, engine_steps, OfflineRate,
                    options.audio_gain, offline_stats, sample_counts);
                const auto encoded =
                    assets::encode_pcm16_wave(offline_pcm, 2, OfflineRate);
                if (!encoded)
                    throw std::runtime_error("Audio WAVE: " +
                                             encoded.error().detail);
                audio_fingerprint = Fnv1a64(*encoded);
                if (!options.audio_wav.empty())
                    WriteNewFile(options.audio_wav, *encoded,
                                 "audio WAVE file");
            }
        } else {
            DriveWindow window;
            KeyState keys;
            g_keys = &keys;
            RECT client{};
            GetClientRect(window.get(), &client);
            width = std::uint32_t(client.right);
            height = std::uint32_t(client.bottom);
            native.createSwapchain(window.get(), width, height);
            ShowWindow(window.get(), SW_SHOWNOACTIVATE);
            // No render endpoint or a refused stream: the client drives on
            // without sound and reports why.
            std::unique_ptr<audio::WasapiOutput> output;
            if (engine_sound) {
                engine_audio = std::make_unique<EngineAudio>(
                    *engine_sound, engine_channel, options.audio_gain);
                audio::WasapiOptions wasapi;
                wasapi.low_latency = options.audio_low_latency;
                auto started =
                    audio::WasapiOutput::start(*engine_audio, wasapi);
                if (started)
                    output = std::move(*started);
                else
                    audio_error = started.error();
            }
            const auto start = Clock::now();
            const auto deadline = start + std::chrono::seconds(options.seconds);
            auto previous = start;
            std::optional<Clock::time_point> last_frame;
            bool first_interval_skipped = false;
            bool running = true;
            while (running && Clock::now() < deadline) {
                const auto frame_start = Clock::now();
                MSG message{};
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                    if (message.message == WM_QUIT)
                        running = false;
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
                if (!running || !IsWindow(window.get()))
                    break;
                const double t =
                    std::chrono::duration<double>(frame_start - start).count();
                std::optional<input::DriveCommandSample> script;
                if (options.script != Script::none)
                    script = ScriptSample(t);
                if (inputs.run(sim, keys, script, virtual_pad.get())) {
                    paused = !paused;
                    ++pause_toggles;
                }
                const auto now = Clock::now();
                const auto report = pump->pump(now - previous, paused, sim);
                previous = now;
                if (!report)
                    throw std::runtime_error("Fixed-step interval refused");
                // The simulation is served before any early exit: a hidden
                // or minimized window only skips drawing.
                GetClientRect(window.get(), &client);
                const auto w = std::uint32_t(client.right);
                const auto h = std::uint32_t(client.bottom);
                if (!w || !h || IsIconic(window.get())) {
                    Sleep(1);
                    continue;
                }
                if (w != width || h != height) {
                    native.resizeSwapchain(w, h);
                    width = w;
                    height = h;
                }
                const auto [body, cam] =
                    sim.present(report->snapshot.presentation_seconds);
                if (traffic)
                    sim.present_traffic(report->snapshot.presentation_seconds,
                                        traffic_poses);
                const auto draws =
                    builder.build(body, ViewProjection(cam, width, height));
                update_hud(width, height);
                (void)viewer.present_async(draws, true, options.vsync);
                frame_cpu_ms.push_back(
                    std::chrono::duration<double, std::milli>(Clock::now() -
                                                              frame_start)
                        .count());
                // Intervals between frame starts; the first one, which holds
                // the swapchain's first present, is left out.
                if (last_frame && first_interval_skipped)
                    frame_ms.push_back(
                        std::chrono::duration<double, std::milli>(frame_start -
                                                                  *last_frame)
                            .count());
                else if (last_frame)
                    first_interval_skipped = true;
                last_frame = frame_start;
            }
            native.waitForIdle();
            if (output) {
                output->stop();
                wasapi_report = output->report();
                if (engine_audio->mixer())
                    sample_counts = CountSamples(*engine_audio->mixer());
            }
            g_keys = nullptr;
            simulated_seconds =
                std::chrono::duration<double>(previous - start).count();
        }
        if (native.validationErrorCount() != 0)
            throw std::runtime_error("D3D12 validation reported errors");

        const auto snapshot = pump->snapshot();
        const auto& stats = pump->stats();
        const auto frames = Summarize(frame_ms);
        const auto cpu = Summarize(frame_cpu_ms);
        const auto steps = Summarize(sim.step_us());
        const auto& vt = sim.vehicle().telemetry();
        const auto pose = sim.vehicle().pose();
        const auto under = ground.ground(pose.position[0], pose.position[2]);
        const double active =
            std::chrono::duration<double>(snapshot.active_elapsed).count();

        std::ostringstream out;
        out << std::setprecision(9);
        out << "{\"project\":\"TDU-Recompilation\",\"scope\":"
               "\"native-x64-driving-client\",\"game_executed\":false,"
               "\"api\":\"D3D12\",\"process_bits\":"
            << sizeof(void*) * 8 << ",\"adapter\":";
        Quoted(out, native.adapterName());
        out << ",\"software\":" << (options.warp ? "true" : "false")
            << ",\"headless\":" << (options.headless ? "true" : "false")
            << ",\"script\":\""
            << (options.script == Script::none     ? "none"
                : options.script == Script::direct ? "autodrive"
                                                   : "virtual-pad")
            << "\",\"spot_label\":";
        Quoted(out, spot_label);
        out << ",\"focus\":[" << focus[0] << ',' << focus[1] << ',' << focus[2]
            << "],\"radius\":" << options.radius
            << ",\"sectors\":" << load.reports.size()
            << ",\"terrain_tiles\":" << field.tile_count()
            << ",\"draws\":" << load.zone.draws().size()
            << ",\"textures\":" << load.zone.textures().size()
            << ",\"load_ms\":" << load_ms << ",\"upload_ms\":" << upload_ms
            << ",\"refusals\":" << load.refusals.size() << ",\"wheels\":{";
        const auto& g = wheels->geometry;
        const char* wheel_names[] = {"FL", "FR", "RL", "RR"};
        for (std::size_t w = 0; w < 4; ++w)
            out << '"' << wheel_names[w] << "\":[" << g.wheel_centres[w][0]
                << ',' << g.wheel_centres[w][1] << ',' << g.wheel_centres[w][2]
                << "],";
        out << "\"nodes\":[";
        for (std::size_t w = 0; w < 4; ++w)
            out << (w ? "," : "") << '"' << wheels->node[w] << '"';
        out << "],\"raw_nodes\":[";
        for (std::size_t w = 0; w < 4; ++w)
            out << (w ? "," : "") << '[' << wheels->raw[w][0] << ','
                << wheels->raw[w][1] << ',' << wheels->raw[w][2] << ']';
        out << "],\"radius_source\":\"" << wheels->radius_source
            << "\",\"names_mirrored\":"
            << (wheels->names_mirrored ? "true" : "false")
            << ",\"radius\":" << g.wheel_radius << ",\"model_forward\":"
            << (wheels->model_sign > 0 ? "\"+Z\"" : "\"-Z\"")
            << "},\"car_data\":";
        CarDataJson(out, car);
        out << ",\"steps\":{\"physics_hz\":" << pump->config().steps.physics_hz
            << ",\"logic_hz\":" << pump->config().steps.logic_hz
            << ",\"physics_ticks\":" << stats.physics_ticks
            << ",\"logic_ticks\":" << stats.logic_ticks
            << ",\"active_seconds\":" << active << ",\"wall_seconds\":"
            << std::chrono::duration<double>(snapshot.wall_elapsed).count()
            << ",\"physics_per_active_second\":"
            << (active > 0 ? double(stats.physics_ticks) / active : 0.0)
            << ",\"expected_physics_ticks\":"
            << std::uint64_t(std::floor(active * 90.0 + 1e-9))
            << ",\"pending_physics\":" << snapshot.pending_physics
            << ",\"pumps\":" << stats.pumps
            << ",\"max_physics_per_pump\":" << stats.max_physics_per_pump
            << ",\"pumps_left_behind\":" << stats.pumps_left_behind
            << ",\"physics_per_pump\":[";
        for (std::size_t i = 0; i < stats.physics_per_pump.size(); ++i)
            out << (i ? "," : "") << stats.physics_per_pump[i];
        out << "],\"step_us_p50\":" << steps.p50
            << ",\"step_us_p99\":" << steps.p99
            << ",\"step_us_max\":" << steps.max
            << "},\"frames\":{\"count\":" << frames.count
            << ",\"interval_ms_p50\":" << frames.p50
            << ",\"interval_ms_p95\":" << frames.p95
            << ",\"interval_ms_p99\":" << frames.p99
            << ",\"interval_ms_max\":" << frames.max
            << ",\"cpu_ms_p50\":" << cpu.p50 << ",\"cpu_ms_p99\":" << cpu.p99
            << ",\"cpu_ms_max\":" << cpu.max << ",\"mean_fps\":"
            << (frames.mean > 0 ? 1000.0 / frames.mean : 0.0)
            << ",\"present_size\":[" << width << ',' << height
            << "],\"vsync\":" << (options.vsync ? "true" : "false")
            << ",\"simulated_seconds\":" << simulated_seconds
            << ",\"sim_fps\":" << (options.headless ? options.sim_fps : 0)
            << "},\"vehicle\":{\"distance_m\":" << sim.distance()
            << ",\"max_speed_kmh\":" << sim.max_speed() * 3.6
            << ",\"final_speed_kmh\":" << vt.forward_speed * 3.6
            << ",\"gear\":" << vt.gear
            << ",\"gear_changes\":" << sim.gear_changes()
            << ",\"engine_rpm\":" << vt.engine_rpm
            << ",\"wheels_in_contact_ticks\":[";
        for (std::size_t i = 0; i < 5; ++i)
            out << (i ? "," : "") << sim.contacts()[i];
        out << "],\"outside_ground_ticks\":" << sim.outside()
            << ",\"obstacle_ticks\":" << sim.obstacle_ticks()
            << ",\"upside_down_ticks\":" << sim.upside_down_ticks()
            << ",\"returns_to_spot\":" << sim.returns() << ",\"position\":["
            << pose.position[0] << ',' << pose.position[1] << ','
            << pose.position[2] << "],\"rotation\":[" << pose.rotation[0] << ','
            << pose.rotation[1] << ',' << pose.rotation[2] << ','
            << pose.rotation[3] << "],\"ground_under_origin\":";
        if (under)
            out << under->height;
        else
            out << "null";
        out << "},\"input\":{\"sdl_events\":" << inputs.stats.sdl_events
            << ",\"pad_frames\":" << inputs.stats.pad_frames
            << ",\"pads_seen\":" << inputs.stats.pads_seen
            << ",\"resets\":" << inputs.stats.resets << ",\"driving_pad\":";
        Quoted(out, inputs.stats.driving_pad);
        out << ",\"pulses\":[";
        for (std::size_t i = 0; i < input::DrivePulseCount; ++i)
            out << (i ? "," : "") << unsigned(sim.pulses()[i]);
        out << "],\"pause_toggles\":" << pause_toggles << "},\"traffic\":";
        if (traffic) {
            const auto& lanes = *traffic->lanes;
            const auto& flow = *traffic->flow;
            const auto& ts = flow.stats();
            const auto cost = Summarize(sim.traffic_us());
            const auto& c = traffic->check;
            out << "{\"policy\":\"new-policy-not-original-ai\","
                   "\"network\":{\"nodes\":"
                << traffic->map->nodes().size()
                << ",\"roads\":" << traffic->map->roads().size()
                << ",\"profiles\":" << traffic->map->profiles().size()
                << ",\"sections\":" << c.sections << ",\"check_failures\":"
                << c.sections_with_unknown_profile +
                       c.sections_with_other_lanes +
                       c.roads_with_other_end_lanes + c.road_ends_not_listed +
                       c.node_links_not_touching + c.junctions_with_other_parts
                << "},\"area\":{\"roads\":" << lanes.road_count()
                << ",\"road_lanes\":" << lanes.road_lane_count()
                << ",\"connectors\":" << lanes.connector_count()
                << ",\"dead_ends\":" << lanes.dead_ends()
                << ",\"lane_km\":" << lanes.road_lane_length() / 1000
                << "},\"zone\":" << options.traffic_zone
                << ",\"density_per_lane_km\":" << traffic->density
                << ",\"wanted\":" << traffic->wanted
                << ",\"cap\":" << options.traffic
                << ",\"cars\":" << flow.cars().size()
                << ",\"active_at_end\":" << flow.active_count()
                << ",\"text_bank\":";
            Quoted(out, traffic->text_bank);
            out << ",\"models\":[";
            for (std::size_t i = 0; i < traffic->models.size(); ++i) {
                const auto& m = traffic->models[i];
                out << (i ? "," : "") << "{\"id\":" << m.database_id
                    << ",\"bank\":";
                Quoted(out, m.stem);
                out << ",\"frequency\":" << m.frequency << ",\"low\":["
                    << m.low[0] << ',' << m.low[1] << ',' << m.low[2]
                    << "],\"high\":[" << m.high[0] << ',' << m.high[1] << ','
                    << m.high[2] << "]}";
            }
            out << "],\"missing_banks\":[";
            for (std::size_t i = 0; i < traffic->missing_banks.size(); ++i) {
                out << (i ? "," : "");
                Quoted(out, traffic->missing_banks[i]);
            }
            out << "],\"model_refusals\":{";
            bool first_refusal = true;
            for (const auto& [reason, count] : traffic->refusals) {
                out << (first_refusal ? "" : ",");
                first_refusal = false;
                Quoted(out, reason);
                out << ':' << count;
            }
            out << "},\"steps\":" << ts.steps
                << ",\"path_changes\":" << ts.path_changes
                << ",\"respawns_area\":" << ts.respawns_area
                << ",\"respawns_dead_end\":" << ts.respawns_dead_end
                << ",\"spawn_failures\":" << ts.spawn_failures
                << ",\"following_steps\":" << ts.following_steps
                << ",\"player_steps\":" << ts.player_steps
                << ",\"step_us_p50\":" << cost.p50
                << ",\"step_us_p99\":" << cost.p99
                << ",\"step_us_max\":" << cost.max
                << ",\"load_ms\":" << traffic->load_ms << '}';
        } else {
            out << "null";
        }
        out << ",\"hud\":";
        if (hud) {
            const auto& hs = hud->stats();
            const auto build = Summarize(hs.build_us);
            out << "{\"gauge_bank\":";
            Quoted(out, hud->car_bank());
            out << ",\"style\":";
            Quoted(out, hud->ini().style);
            out << ",\"textures\":" << hud->texture_count()
                << ",\"road_triangles\":" << hud->road_triangles()
                << ",\"frames\":" << hs.frames
                << ",\"vertices\":" << hs.vertices << ",\"draws\":" << hs.draws
                << ",\"missing_textures\":" << hs.missing_textures
                << ",\"masks_ignored\":" << hs.masks_ignored
                << ",\"placeholder_fills\":" << hs.placeholder_fills
                << ",\"missing_glyphs\":" << hs.missing_glyphs
                << ",\"build_us_p50\":" << build.p50
                << ",\"build_us_p99\":" << build.p99
                << ",\"build_us_max\":" << build.max
                << ",\"needle_degrees\":" << hs.needle_angle << ",\"speed\":";
            Quoted(out, hs.speed_text);
            out << ",\"gear\":";
            Quoted(out, hs.gear_text);
            out << ",\"km\":";
            Quoted(out, hs.km_text);
            out << "}";
        } else {
            out << "null";
        }
        out << ",\"camera_view\":" << unsigned(sim.camera().view())
            << ",\"readback_coverage_pixels\":" << covered
            << ",\"rendered_rgba_fnv1a64\":\"" << std::hex << std::setw(16)
            << std::setfill('0') << image_fingerprint << std::dec
            << std::setfill(' ') << "\",\"audio\":{\"enabled\":"
            << (engine_sound ? "true" : "false");
        if (!engine_sound && !audio_load_error.empty()) {
            out << ",\"bank\":";
            Quoted(out, options.audio_bank);
            out << ",\"error\":";
            Quoted(out, audio_load_error);
        }
        if (engine_sound) {
            out << ",\"bank\":";
            Quoted(out, engine_sound->bank);
            out << ",\"car_id\":" << engine_sound->config.car_id
                << ",\"load_ms\":" << engine_sound->load_ms
                << ",\"decoded_frames\":" << engine_sound->decoded_frames
                << ",\"samples\":" << engine_sound->config.samples.size()
                << ",\"looping\":" << sample_counts.looping
                << ",\"triggers\":" << sample_counts.triggers
                << ",\"common_bank_not_loaded\":" << sample_counts.common_bank
                << ",\"parameter_not_supplied\":" << sample_counts.parameters
                << ",\"other_not_played\":" << sample_counts.other
                << ",\"gain\":" << options.audio_gain;
            const auto mixer_json = [&](const audio::MixerStats& st) {
                out << ",\"mixer\":{\"frames\":" << st.frames
                    << ",\"blocks\":" << st.blocks << ",\"peak\":" << st.peak
                    << ",\"clipped_samples\":" << st.clipped_samples
                    << ",\"non_finite_samples\":" << st.non_finite_samples
                    << ",\"voice_starts\":" << st.voice_starts
                    << ",\"voice_stops\":" << st.voice_stops
                    << ",\"max_active_voices\":" << st.max_active_voices << '}';
            };
            if (options.headless) {
                out << ",\"mode\":\"offline\",\"physics_steps\":"
                    << engine_steps.size() << ",\"rate\":" << OfflineRate
                    << ",\"seconds\":"
                    << double(offline_pcm.size() / 2) / OfflineRate
                    << ",\"wav_written\":"
                    << (options.audio_wav.empty() ? "false" : "true")
                    << ",\"pcm16_wave_fnv1a64\":\"" << std::hex << std::setw(16)
                    << std::setfill('0') << audio_fingerprint << std::dec
                    << std::setfill(' ') << '"';
                mixer_json(offline_stats);
            } else {
                out << ",\"mode\":\"wasapi\",\"started\":"
                    << (wasapi_report ? "true" : "false") << ",\"error\":";
                Quoted(out, audio_error);
                if (wasapi_report && engine_audio) {
                    const auto& r = *wasapi_report;
                    const auto age = Summarize(engine_audio->age_ms());
                    const auto queue_end =
                        Summarize(engine_audio->audible_ms());
                    const auto clock = Summarize(engine_audio->clock_ms());
                    out << ",\"rate\":" << r.format.sample_rate
                        << ",\"channels\":" << r.format.channels
                        << ",\"float_mix_format\":"
                        << (r.float_mix_format ? "true" : "false")
                        << ",\"audio_client3\":"
                        << (r.audio_client3 ? "true" : "false")
                        << ",\"mmcss\":" << (r.mmcss ? "true" : "false")
                        << ",\"period_frames\":" << r.period_frames
                        << ",\"buffer_frames\":" << r.buffer_frames
                        << ",\"default_period_ms\":" << r.default_period_ms
                        << ",\"minimum_period_ms\":" << r.minimum_period_ms
                        << ",\"stream_latency_ms\":" << r.stream_latency_ms
                        << ",\"wakeups\":" << r.wakeups
                        << ",\"frames_written\":" << r.frames_written
                        << ",\"empty_buffer_wakeups\":"
                        << r.empty_buffer_wakeups
                        << ",\"wake_interval_ms_p50\":"
                        << r.wake_interval_ms.p50
                        << ",\"wake_interval_ms_p99\":"
                        << r.wake_interval_ms.p99
                        << ",\"wake_interval_ms_max\":"
                        << r.wake_interval_ms.max
                        << ",\"callback_us_p50\":" << r.callback_us.p50
                        << ",\"callback_us_p99\":" << r.callback_us.p99
                        << ",\"callback_us_max\":" << r.callback_us.max
                        << ",\"queued_after_write_ms_p50\":"
                        << r.queued_after_ms.p50
                        << ",\"queued_after_write_ms_max\":"
                        << r.queued_after_ms.max
                        << ",\"control_updates_consumed\":" << age.count
                        << ",\"control_age_ms_p50\":" << age.p50
                        << ",\"control_age_ms_p99\":" << age.p99
                        << ",\"control_age_ms_max\":" << age.max
                        << ",\"control_to_queue_end_ms_p50\":" << queue_end.p50
                        << ",\"control_to_queue_end_ms_p99\":" << queue_end.p99
                        << ",\"control_to_queue_end_ms_max\":" << queue_end.max
                        << ",\"control_to_device_clock_ms_p50\":" << clock.p50
                        << ",\"control_to_device_clock_ms_p99\":" << clock.p99
                        << ",\"control_to_device_clock_ms_max\":" << clock.max
                        << ",\"starter_played\":"
                        << (engine_audio->starter() ? "true" : "false")
                        << ",\"render_errors\":"
                        << engine_audio->render_errors()
                        << ",\"busy_control_reads\":"
                        << engine_audio->busy_reads() << ",\"mixer_error\":";
                    Quoted(out, engine_audio->error());
                    out << ",\"first_render_error\":";
                    Quoted(out, engine_audio->first_render_error());
                    out << ",\"thread_failure\":";
                    Quoted(out, r.failure);
                    if (engine_audio->mixer())
                        mixer_json(engine_audio->mixer()->stats());
                }
            }
            out << ",\"policy\":\"vehicle_sound_mixer\","
                   "\"original_curves\":\"0x007D2E20\"";
        }
        out << "},\"vehicle_model\":\"inspection-policy\","
               "\"original_vehicle_simulation\":false,"
               "\"original_camera\":false}\n";
        std::cout << out.str();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "TDU-Recompilation driving client: " << error.what()
                  << '\n';
        return 1;
    }
}
