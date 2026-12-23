#pragma once

#include "tdur/input/controller_bindings.hpp"
#include "tdur/input/sdl_gamepads.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>

namespace tdur::input {

// Driving commands of the native client, read through the
// basic_driving context of ControllerBindings. NEW POLICY of this project:
// dead zones, the combination of several sources and the keyboard layout
// are not calibration or dispatch recovered from the game.
struct DriveCommandPolicy {
    float steering_dead_zone = 0.10f;
    float trigger_dead_zone = 0.03f;
    float look_dead_zone = 0.20f;
    float button_press = 0.5f; // Analog value that counts as a press.
};

// Held controls. Steering and look are [-1, 1] (positive right), pedals
// [0, 1].
struct DriveControls {
    float steering{};
    float throttle{};
    float brake{};
    float look_horizontal{};
    bool handbrake{};
    bool rear_view{};
    bool horn{};
    bool operator==(const DriveControls&) const = default;
};

// Actions taken once per press.
enum class DrivePulse : std::uint8_t {
    shift_up,
    shift_down,
    change_view,
    return_to_road,
    pause,
    count
};
inline constexpr std::size_t DrivePulseCount =
    static_cast<std::size_t>(DrivePulse::count);

// One reading of a device: held controls and the held state of the pulse
// actions (their edges are found by DriveCommandLatch).
struct DriveCommandSample {
    DriveControls controls;
    std::array<bool, DrivePulseCount> held{};
};

enum class DriveCommandError { invalid_policy, binding };

// Reads one pad. Several sources of one action: the largest magnitude wins.
// A button source gives its scale; an axis source its value times its
// scale. Dead zones are removed and the remaining range rescaled.
[[nodiscard]] std::expected<DriveCommandSample, DriveCommandError>
evaluate_pad(const ControllerBindings& bindings,
             const GamepadControls& controls,
             const DriveCommandPolicy& policy = {});

// Keyboard fallback of the test client: W/S or arrows up/down for the
// pedals, A/D or arrows left/right for the steering, Space handbrake,
// E/Q shift up/down, C change view, B rear view, R return to road, P pause.
// Indexed by Windows virtual-key code.
[[nodiscard]] DriveCommandSample
evaluate_keyboard(const std::array<bool, 256>& keys);

// Largest magnitudes, any press.
[[nodiscard]] DriveCommandSample combine(const DriveCommandSample& a,
                                         const DriveCommandSample& b);

// The pad that drives: the last pad with a deliberate input if it is still
// connected and mapped, else the first mapped pad. Empty without one.
[[nodiscard]] std::optional<std::size_t>
select_driving_pad(const GamepadControlsSnapshot& snapshot);

// Commands handed to the simulation at one logic tick.
struct DriveCommands {
    DriveControls controls;
    // Presses observed since the previous publication (rising edges).
    std::array<std::uint8_t, DrivePulseCount> pulses{};
    std::uint64_t sequence{};
};

// Collects the readings of the frames and publishes them at the fixed
// logic ticks: held controls are the latest reading; each rising edge of a
// pulse action is counted once, even if it was released before the tick.
class DriveCommandLatch {
  public:
    void observe(const DriveCommandSample& sample);
    // Clears every held state and pending press (device lost, remap).
    void neutralize();
    [[nodiscard]] DriveCommands publish();

  private:
    DriveControls controls_;
    std::array<bool, DrivePulseCount> held_{};
    std::array<std::uint8_t, DrivePulseCount> pending_{};
    std::uint64_t sequence_{};
};

} // namespace tdur::input
