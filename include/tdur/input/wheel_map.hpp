#pragma once

// Steering wheel, pedals and shifter (NEW POLICY of this project):
// which axis, button or hat of which device gives each driving command. The
// launcher learns it by asking the player to move each control; the mod
// reads it and shows the game one wheel, whatever the devices are.
//
// No device is opened here: the states come from the caller. Nothing is
// deduced from a maker or a model. An axis is read from its value at rest to
// its value at the end of its travel, so that a pedal whose axis is reversed,
// or shared with another pedal, keeps its whole travel.

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::input::wheel {

inline constexpr std::size_t kAxes = 8; // X Y Z Rx Ry Rz, two sliders
inline constexpr std::size_t kButtons = 128;
inline constexpr std::size_t kHats = 4;
inline constexpr std::int32_t kAxisMax = 65535; // axes are 0 to kAxisMax
inline constexpr std::int32_t kAxisCentre = 32768;
inline constexpr std::size_t kMaxDevices = 4; // base, pedals, shifter, brake
inline constexpr std::uint32_t kHatCentred = 0xFFFFFFFF;

struct DeviceState {
    std::array<std::int32_t, kAxes> axes{};
    std::bitset<kAxes> has_axis;
    std::bitset<kButtons> buttons;
    // Hundredths of degrees, clockwise from the top.
    std::array<std::uint32_t, kHats> hats{kHatCentred, kHatCentred, kHatCentred,
                                          kHatCentred};
};
// One entry per device of the setup; empty: not connected.
using States = std::span<const std::optional<DeviceState>>;

enum class Control : std::uint8_t {
    steer_left,
    steer_right,
    throttle,
    brake,
    clutch,
    handbrake,
    shift_up,
    shift_down,
    gear_reverse,
    gear_1,
    gear_2,
    gear_3,
    gear_4,
    gear_5,
    gear_6,
    gear_7,
    camera,
    look_back,
    horn,
    lights,
    pause,
    confirm,
    cancel,
    up,
    down,
    left,
    right,
    count
};
inline constexpr std::size_t kControls =
    static_cast<std::size_t>(Control::count);
[[nodiscard]] std::string_view control_name(Control control) noexcept;
[[nodiscard]] std::optional<Control>
control_from_name(std::string_view name) noexcept;
[[nodiscard]] bool is_steering(Control control) noexcept;
// Commands that need an axis: steering, throttle and brake.
[[nodiscard]] bool needs_axis(Control control) noexcept;
// Clutch and handbrake: an axis or a button.
[[nodiscard]] bool takes_axis(Control control) noexcept;

enum class SourceKind : std::uint8_t { axis, button, hat };
enum class HatWay : std::uint8_t { up, right, down, left };

struct Source {
    std::uint8_t device{}; // index in WheelSetup::devices
    SourceKind kind{};
    std::uint8_t index{}; // axis, button or hat
    HatWay way{};         // hat only
    std::int32_t rest{};  // axis only: value giving 0
    std::int32_t full{};  // axis only: value giving 1
    bool operator==(const Source&) const = default;
};

// A model of device and, among those of one model, its rank. Never its
// serial number nor its Windows instance.
struct DeviceKey {
    std::uint16_t vendor{};
    std::uint16_t product{};
    std::uint8_t rank{};
    bool operator==(const DeviceKey&) const = default;
};

struct WheelSetup {
    std::vector<DeviceKey> devices;
    std::array<std::optional<Source>, kControls> sources{};
    std::uint8_t force_percent = 30; // 0 to 100; a light first setting
    bool operator==(const WheelSetup&) const = default;
};
// What the base of the wheel must give now: a torque from -1 to 1, in the sign
// of DirectInput's constant force, and a damping from 0 to 1.
struct Force {
    float torque{}, damper{};
    bool operator==(const Force&) const = default;
};
// The device and the axis that take the forces.
struct ForceAxis {
    std::size_t device{}, axis{};
};

// Two commands that one gesture would give together: the same button, the
// same way of a hat, or parts of one axis that overlap by more than a tenth
// of its range (two pedals may share an axis from its middle).
[[nodiscard]] bool conflict(const Source& a, const Source& b) noexcept;
// Steering both ways, throttle and brake: the least to drive.
[[nodiscard]] bool can_drive(const WheelSetup& setup) noexcept;
// At least the first gear and the reverse of a gate shifter.
[[nodiscard]] bool has_gate(const WheelSetup& setup) noexcept;

inline constexpr std::size_t kSetupBytes = 8 * 1024;
[[nodiscard]] std::string write_setup(const WheelSetup& setup);
// Strict: an unknown word, a value out of range, a control given twice or a
// device that is not declared refuses the whole text; so do two commands in
// conflict.
[[nodiscard]] std::expected<WheelSetup, std::string>
read_setup(std::string_view text);

// The commands of one reading, 0 to 1. A missing device gives 0.
using Commands = std::array<float, kControls>;

class Reader {
  public:
    // Forgets a source out of bounds: never from read_setup or a Learner.
    explicit Reader(WheelSetup setup) noexcept;
    // Several drivers give the middle of the travel for an axis that has not
    // moved since the device was opened: a pedal counts only once it was
    // seen near its rest. Also after a device comes back.
    Commands read(States states) noexcept;
    [[nodiscard]] const WheelSetup& setup() const noexcept { return setup_; }

  private:
    WheelSetup setup_;
    std::array<bool, kControls> trusted_{};
};

// -1 (full left) to 1 (full right).
[[nodiscard]] float steering(const Commands& commands) noexcept;
// 0 neutral or no gate, -1 reverse, 1 to 7. Two gears at once: neutral.
[[nodiscard]] int gate_gear(const Commands& commands) noexcept;

// Learns one control. Axis: the player moves it to its end, then lets it
// come back. Button or hat: the first one pressed.
class Learner {
  public:
    // `known` keeps the steering axis out of the search of a pedal.
    Learner(Control control, const WheelSetup& known) noexcept;
    // `now_ms`: any steady clock. Gives the source once it is certain.
    std::optional<Source> observe(States states, std::uint64_t now_ms) noexcept;
    // 0 to 1, for the launcher: how far the best axis went.
    [[nodiscard]] float travel() const noexcept;

  private:
    struct Axis {
        bool present{};
        bool moved{};
        std::int32_t opened{};   // first reading, not always true
        std::int32_t start{};    // first reading after a move
        std::int32_t farthest{}; // from start
        std::uint64_t back_since{};
        std::int32_t back_at{}; // where it came to rest
        bool back{};
    };
    struct Device {
        bool present{};
        std::array<Axis, kAxes> axes{};
        std::bitset<kButtons> buttons;
        std::array<std::uint32_t, kHats> hats{};
    };
    [[nodiscard]] bool excluded(std::size_t device,
                                std::size_t axis) const noexcept;
    std::optional<Source> pressed(std::size_t device, Device& before,
                                  const DeviceState& state) const noexcept;

    Control control_;
    std::array<Device, kMaxDevices> devices_{};
    std::array<std::bitset<kAxes>, kMaxDevices> steering_{};
};

} // namespace tdur::input::wheel
