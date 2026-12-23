// Driving commands of the native client: the Xbox 360 profile of
// ControllerBindings read into steering, pedals and pulses, dead zones,
// remapping, keyboard fallback, pad selection and the per-tick latch.
// Synthetic controls only: no SDL device is opened.
#include "tdur/input/drive_commands.hpp"

#include <cmath>
#include <iostream>

using namespace tdur::input;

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
bool near(float a, float b) { return std::abs(a - b) < 1e-5f; }

GamepadControls Pad() { return {}; }
void Axis(GamepadControls& c, SDL_GamepadAxis axis, float value) {
    c.axes[std::size_t(axis)] = value;
}
void Button(GamepadControls& c, SDL_GamepadButton button, bool value = true) {
    c.buttons[std::size_t(button)] = value;
}
std::size_t P(DrivePulse pulse) { return std::size_t(pulse); }

void xbox_profile() {
    const auto bindings = ControllerBindings::xbox360_defaults();
    auto c = Pad();
    const auto neutral = evaluate_pad(bindings, c);
    check(neutral && neutral->controls == DriveControls{},
          "a neutral pad gives neutral controls");
    Axis(c, SDL_GAMEPAD_AXIS_LEFTX, 0.55f);
    Axis(c, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 0.8f);
    Axis(c, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0.25f);
    Axis(c, SDL_GAMEPAD_AXIS_RIGHTX, -1.0f);
    Button(c, SDL_GAMEPAD_BUTTON_WEST);
    Button(c, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    Button(c, SDL_GAMEPAD_BUTTON_NORTH);
    Button(c, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
    Button(c, SDL_GAMEPAD_BUTTON_BACK);
    const auto s = evaluate_pad(bindings, c);
    check(bool(s), "the Xbox 360 driving profile is read");
    if (!s)
        return;
    check(near(s->controls.steering, (0.55f - 0.10f) / 0.90f),
          "left stick X steers, dead zone removed and range rescaled");
    check(near(s->controls.throttle, (0.8f - 0.03f) / 0.97f),
          "right trigger accelerates");
    check(near(s->controls.brake, (0.25f - 0.03f) / 0.97f),
          "left trigger brakes");
    check(near(s->controls.look_horizontal, -1.0f),
          "right stick X looks around");
    check(s->controls.handbrake, "X (west) is the handbrake");
    check(s->controls.rear_view, "LB is the rear view");
    check(s->held[P(DrivePulse::shift_up)] &&
              !s->held[P(DrivePulse::shift_down)],
          "Y (north) shifts up, B (east) not pressed");
    check(s->held[P(DrivePulse::change_view)], "RB changes the view");
    check(s->held[P(DrivePulse::return_to_road)], "Back returns to road");
    check(!s->held[P(DrivePulse::pause)], "Start not pressed");

    auto d = Pad();
    Axis(d, SDL_GAMEPAD_AXIS_LEFTX, -0.08f);
    Axis(d, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0.02f);
    Button(d, SDL_GAMEPAD_BUTTON_EAST);
    Button(d, SDL_GAMEPAD_BUTTON_START);
    const auto t = evaluate_pad(bindings, d);
    check(t && t->controls.steering == 0.0f && t->controls.brake == 0.0f,
          "inputs inside the dead zones read as zero");
    check(t && t->held[P(DrivePulse::shift_down)] &&
              t->held[P(DrivePulse::pause)],
          "B shifts down, Start pauses");
    Axis(d, SDL_GAMEPAD_AXIS_LEFTX, -1.0f);
    const auto full = evaluate_pad(bindings, d);
    check(full && full->controls.steering == -1.0f, "full left is -1");

    DriveCommandPolicy bad;
    bad.steering_dead_zone = 0.99f;
    check(!evaluate_pad(bindings, c, bad), "a dead zone of 0.99 is refused");
}

void remapped_profile() {
    const auto defaults = ControllerBindings::xbox360_defaults();
    // The user moves the throttle to A (south) and unbinds the handbrake.
    const std::array accelerate{
        ControllerSource::button(SDL_GAMEPAD_BUTTON_SOUTH)};
    const ControllerBindingOverride changes[] = {
        {ControllerContext::basic_driving, ControllerAction::accelerate,
         accelerate},
        {ControllerContext::basic_driving, ControllerAction::handbrake, {}}};
    const auto profile = defaults.with_overrides(changes);
    check(bool(profile), "the user profile is accepted");
    if (!profile)
        return;
    auto c = Pad();
    Axis(c, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, 1.0f);
    Button(c, SDL_GAMEPAD_BUTTON_WEST);
    const auto before = evaluate_pad(*profile, c);
    check(before && before->controls.throttle == 0.0f &&
              !before->controls.handbrake,
          "the old trigger and the unbound button do nothing");
    Button(c, SDL_GAMEPAD_BUTTON_SOUTH);
    const auto after = evaluate_pad(*profile, c);
    check(after && after->controls.throttle == 1.0f,
          "the remapped button accelerates fully");

    // Two sources: the largest magnitude wins, a negative pedal is ignored.
    const std::array steer{
        ControllerSource::axis(SDL_GAMEPAD_AXIS_LEFTX),
        ControllerSource::button(SDL_GAMEPAD_BUTTON_DPAD_LEFT, -1.0f)};
    const std::array brake{
        ControllerSource::axis(SDL_GAMEPAD_AXIS_LEFTY, 1.0f)};
    const ControllerBindingOverride more[] = {
        {ControllerContext::basic_driving, ControllerAction::steering, steer},
        {ControllerContext::basic_driving, ControllerAction::brake_reverse,
         brake}};
    const auto both = defaults.with_overrides(more);
    auto d = Pad();
    Axis(d, SDL_GAMEPAD_AXIS_LEFTX, 0.4f);
    Button(d, SDL_GAMEPAD_BUTTON_DPAD_LEFT);
    Axis(d, SDL_GAMEPAD_AXIS_LEFTY, -0.7f);
    const auto e = both ? evaluate_pad(*both, d)
                        : std::expected<DriveCommandSample, DriveCommandError>(
                              std::unexpected(DriveCommandError::binding));
    check(e && e->controls.steering == -1.0f,
          "the larger of two steering sources wins");
    check(e && e->controls.brake == 0.0f,
          "a negative value never presses a pedal");
}

void keyboard_and_combine() {
    std::array<bool, 256> keys{};
    keys['W'] = true;
    keys[0x25] = true; // left arrow
    keys[0x20] = true; // space
    keys['E'] = true;
    const auto k = evaluate_keyboard(keys);
    check(k.controls.throttle == 1.0f && k.controls.steering == -1.0f &&
              k.controls.handbrake && k.held[P(DrivePulse::shift_up)],
          "keyboard: W, left arrow, space, E");
    keys[0x27] = true; // right arrow too
    check(evaluate_keyboard(keys).controls.steering == 0.0f,
          "left and right together cancel");

    DriveCommandSample pad;
    pad.controls.steering = 0.3f;
    pad.controls.brake = 0.6f;
    pad.held[P(DrivePulse::pause)] = true;
    const auto both = combine(k, pad);
    check(both.controls.steering == -1.0f && both.controls.brake == 0.6f &&
              both.controls.throttle == 1.0f &&
              both.held[P(DrivePulse::pause)] &&
              both.held[P(DrivePulse::shift_up)],
          "combination keeps the largest values and every press");
}

void pad_selection() {
    GamepadControlsSnapshot snapshot;
    check(!select_driving_pad(snapshot), "no pad, no selection");
    snapshot.device_count = 3;
    snapshot.devices[0] = {11, 1, false, {}};
    snapshot.devices[1] = {12, 2, true, {}};
    snapshot.devices[2] = {13, 3, true, {}};
    check(select_driving_pad(snapshot) == 1u,
          "without activity: the first mapped pad");
    snapshot.last_input = {LastInputKind::gamepad, 13, 4};
    check(select_driving_pad(snapshot) == 2u, "the last active pad drives");
    snapshot.last_input = {LastInputKind::gamepad, 11, 5};
    check(select_driving_pad(snapshot) == 1u,
          "an unmapped last pad falls back to the first mapped one");
    snapshot.last_input = {LastInputKind::gamepad, 99, 6};
    check(select_driving_pad(snapshot) == 1u,
          "a disconnected last pad falls back too");
}

void latch() {
    DriveCommandLatch latch;
    DriveCommandSample s;
    s.controls.throttle = 0.5f;
    s.held[P(DrivePulse::shift_up)] = true;
    latch.observe(s);
    s.held[P(DrivePulse::shift_up)] = false;
    latch.observe(s);
    const auto first = latch.publish();
    check(first.pulses[P(DrivePulse::shift_up)] == 1 &&
              first.controls.throttle == 0.5f && first.sequence == 1,
          "a press released before the tick is still delivered once");
    const auto second = latch.publish();
    check(second.pulses[P(DrivePulse::shift_up)] == 0 && second.sequence == 2,
          "and only once");
    s.held[P(DrivePulse::change_view)] = true;
    latch.observe(s);
    latch.observe(s);
    const auto held = latch.publish();
    latch.observe(s);
    const auto still = latch.publish();
    check(held.pulses[P(DrivePulse::change_view)] == 1 &&
              still.pulses[P(DrivePulse::change_view)] == 0,
          "a held button counts one press across ticks");
    for (int i = 0; i < 3; ++i) {
        s.held[P(DrivePulse::shift_down)] = true;
        latch.observe(s);
        s.held[P(DrivePulse::shift_down)] = false;
        latch.observe(s);
    }
    check(latch.publish().pulses[P(DrivePulse::shift_down)] == 3,
          "three quick presses count three");
    s.held[P(DrivePulse::pause)] = true;
    latch.observe(s);
    latch.neutralize();
    const auto cleared = latch.publish();
    check(cleared.pulses[P(DrivePulse::pause)] == 0 &&
              cleared.controls == DriveControls{},
          "neutralize drops held controls and pending presses");
    latch.observe(s);
    check(latch.publish().pulses[P(DrivePulse::pause)] == 1,
          "after neutralize a held button counts as a new press");
}
} // namespace

int main() {
    xbox_profile();
    remapped_profile();
    keyboard_and_combine();
    pad_selection();
    latch();
    std::cout << checks - failures << '/' << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
