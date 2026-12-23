#include "tdur/input/drive_commands.hpp"

#include <algorithm>
#include <cmath>

namespace tdur::input {
namespace {
using Action = ControllerAction;

bool valid_zone(float value) {
    return std::isfinite(value) && value >= 0.0f && value < 0.95f;
}

float rescale(float value, float dead_zone) {
    const float magnitude = std::abs(value);
    if (!(magnitude > dead_zone))
        return 0.0f;
    const float scaled =
        std::min(1.0f, (magnitude - dead_zone) / (1.0f - dead_zone));
    return value < 0 ? -scaled : scaled;
}

// Largest-magnitude value of the action's sources, or an error if the
// context refuses the action (never a silent zero).
std::expected<float, DriveCommandError> read(const ControllerBindings& bindings,
                                             const GamepadControls& controls,
                                             Action action) {
    const auto sources =
        bindings.sources(ControllerContext::basic_driving, action);
    if (!sources)
        return std::unexpected(DriveCommandError::binding);
    float best = 0.0f;
    for (const auto& source : *sources) {
        float value = 0.0f;
        if (source.kind == ControllerSourceKind::button) {
            if (source.index >= 0 && source.index < SDL_GAMEPAD_BUTTON_COUNT &&
                controls.buttons[std::size_t(source.index)])
                value = source.scale;
        } else if (source.index >= 0 && source.index < SDL_GAMEPAD_AXIS_COUNT) {
            value = controls.axes[std::size_t(source.index)] * source.scale;
        }
        if (std::isfinite(value) && std::abs(value) > std::abs(best))
            best = value;
    }
    return best;
}

constexpr std::array<Action, DrivePulseCount> PulseActions{
    Action::shift_up, Action::shift_down, Action::change_view,
    Action::return_to_road, Action::pause};
} // namespace

std::expected<DriveCommandSample, DriveCommandError>
evaluate_pad(const ControllerBindings& bindings,
             const GamepadControls& controls,
             const DriveCommandPolicy& policy) {
    if (!valid_zone(policy.steering_dead_zone) ||
        !valid_zone(policy.trigger_dead_zone) ||
        !valid_zone(policy.look_dead_zone) ||
        !std::isfinite(policy.button_press) || policy.button_press <= 0.0f ||
        policy.button_press > 1.0f)
        return std::unexpected(DriveCommandError::invalid_policy);
    DriveCommandSample sample;
    const auto value = [&](Action action) {
        return read(bindings, controls, action);
    };
    const auto steering = value(Action::steering);
    const auto throttle = value(Action::accelerate);
    const auto brake = value(Action::brake_reverse);
    const auto look = value(Action::look_horizontal);
    const auto handbrake = value(Action::handbrake);
    const auto rear = value(Action::rear_view);
    const auto horn = value(Action::horn);
    if (!steering || !throttle || !brake || !look || !handbrake || !rear ||
        !horn)
        return std::unexpected(DriveCommandError::binding);
    auto& c = sample.controls;
    c.steering =
        std::clamp(rescale(*steering, policy.steering_dead_zone), -1.0f, 1.0f);
    // Pedals take the positive part only: a negative scale never brakes.
    c.throttle =
        std::clamp(rescale(std::max(*throttle, 0.0f), policy.trigger_dead_zone),
                   0.0f, 1.0f);
    c.brake = std::clamp(
        rescale(std::max(*brake, 0.0f), policy.trigger_dead_zone), 0.0f, 1.0f);
    c.look_horizontal =
        std::clamp(rescale(*look, policy.look_dead_zone), -1.0f, 1.0f);
    c.handbrake = std::abs(*handbrake) >= policy.button_press;
    c.rear_view = std::abs(*rear) >= policy.button_press;
    c.horn = std::abs(*horn) >= policy.button_press;
    for (std::size_t i = 0; i < DrivePulseCount; ++i) {
        const auto pulse = value(PulseActions[i]);
        if (!pulse)
            return std::unexpected(DriveCommandError::binding);
        sample.held[i] = std::abs(*pulse) >= policy.button_press;
    }
    return sample;
}

DriveCommandSample evaluate_keyboard(const std::array<bool, 256>& keys) {
    // Windows virtual-key codes, written out to keep this file portable.
    constexpr std::size_t Left = 0x25, Up = 0x26, Right = 0x27, Down = 0x28;
    constexpr std::size_t Space = 0x20;
    const auto key = [&](char c) { return keys[std::size_t(c)]; };
    DriveCommandSample sample;
    auto& c = sample.controls;
    const bool left = key('A') || keys[Left];
    const bool right = key('D') || keys[Right];
    c.steering = float(right) - float(left);
    c.throttle = key('W') || keys[Up] ? 1.0f : 0.0f;
    c.brake = key('S') || keys[Down] ? 1.0f : 0.0f;
    c.handbrake = keys[Space];
    c.rear_view = key('B');
    c.horn = key('H');
    sample.held[std::size_t(DrivePulse::shift_up)] = key('E');
    sample.held[std::size_t(DrivePulse::shift_down)] = key('Q');
    sample.held[std::size_t(DrivePulse::change_view)] = key('C');
    sample.held[std::size_t(DrivePulse::return_to_road)] = key('R');
    sample.held[std::size_t(DrivePulse::pause)] = key('P');
    return sample;
}

DriveCommandSample combine(const DriveCommandSample& a,
                           const DriveCommandSample& b) {
    const auto largest = [](float x, float y) {
        return std::abs(y) > std::abs(x) ? y : x;
    };
    DriveCommandSample result;
    auto& r = result.controls;
    const auto& x = a.controls;
    const auto& y = b.controls;
    r.steering = largest(x.steering, y.steering);
    r.throttle = std::max(x.throttle, y.throttle);
    r.brake = std::max(x.brake, y.brake);
    r.look_horizontal = largest(x.look_horizontal, y.look_horizontal);
    r.handbrake = x.handbrake || y.handbrake;
    r.rear_view = x.rear_view || y.rear_view;
    r.horn = x.horn || y.horn;
    for (std::size_t i = 0; i < DrivePulseCount; ++i)
        result.held[i] = a.held[i] || b.held[i];
    return result;
}

std::optional<std::size_t>
select_driving_pad(const GamepadControlsSnapshot& snapshot) {
    const auto count = std::min(snapshot.device_count, snapshot.devices.size());
    if (snapshot.last_input.kind == LastInputKind::gamepad &&
        snapshot.last_input.gamepad)
        for (std::size_t i = 0; i < count; ++i)
            if (snapshot.devices[i].token == *snapshot.last_input.gamepad &&
                snapshot.devices[i].mapped)
                return i;
    for (std::size_t i = 0; i < count; ++i)
        if (snapshot.devices[i].mapped)
            return i;
    return std::nullopt;
}

void DriveCommandLatch::observe(const DriveCommandSample& sample) {
    controls_ = sample.controls;
    for (std::size_t i = 0; i < DrivePulseCount; ++i) {
        if (sample.held[i] && !held_[i] && pending_[i] < 255)
            ++pending_[i];
        held_[i] = sample.held[i];
    }
}

void DriveCommandLatch::neutralize() {
    controls_ = {};
    held_ = {};
    pending_ = {};
}

DriveCommands DriveCommandLatch::publish() {
    DriveCommands result;
    result.controls = controls_;
    result.pulses = pending_;
    result.sequence = ++sequence_;
    pending_ = {};
    return result;
}

} // namespace tdur::input
