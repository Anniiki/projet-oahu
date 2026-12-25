#include "tdur/input/wheel_assistant.hpp"

#include <algorithm>
#include <utility>

namespace tdur::input::wheel {
namespace {

std::size_t at(Control control) { return static_cast<std::size_t>(control); }

// Driving first, then the gears, then the buttons: a player who stops early
// can already drive.
constexpr std::array<Control, Assistant::kSteps> kOrder = {
    Control::steer_left, Control::steer_right, Control::throttle,
    Control::brake,      Control::shift_up,    Control::shift_down,
    Control::confirm,    Control::cancel,      Control::up,
    Control::down,       Control::left,        Control::right,
    Control::pause,      Control::camera,      Control::look_back,
    Control::horn,       Control::lights,      Control::handbrake,
    Control::clutch,     Control::gear_1,      Control::gear_2,
    Control::gear_3,     Control::gear_4,      Control::gear_5,
    Control::gear_6,     Control::gear_7,      Control::gear_reverse};

constexpr std::pair<Control, HatWay> kDirections[] = {
    {Control::up, HatWay::up},
    {Control::down, HatWay::down},
    {Control::left, HatWay::left},
    {Control::right, HatWay::right}};

bool is_gear(Control control) {
    return control >= Control::gear_reverse && control <= Control::gear_7;
}

} // namespace

Assistant::Assistant(std::vector<DeviceKey> devices, std::uint8_t force_percent)
    : learner_(kOrder[0], WheelSetup{}) {
    if (devices.size() > kMaxDevices)
        devices.resize(kMaxDevices);
    setup_.devices = std::move(devices);
    setup_.force_percent = std::min<std::uint8_t>(force_percent, 100);
}

Control Assistant::control() const noexcept {
    return kOrder[std::min(step_, kSteps - 1)];
}

bool Assistant::can_skip() const noexcept {
    return !finished() && !needs_axis(control());
}

void Assistant::begin(std::size_t step) noexcept {
    step_ = step;
    note_ = Note::none;
    learner_ = Learner(control(), setup_);
}

void Assistant::next() noexcept {
    auto step = step_ + 1;
    while (step < kSteps && passed_[step])
        ++step;
    begin(step);
}

void Assistant::observe(States states, std::uint64_t now_ms) noexcept {
    if (finished())
        return;
    const bool whole =
        states.size() == setup_.devices.size() &&
        std::all_of(states.begin(), states.end(),
                    [](const auto& state) { return state.has_value(); });
    if (!whole) {
        note_ = Note::unplugged;
        return;
    }
    if (note_ == Note::unplugged) {
        // Its rest is read again.
        begin(step_);
    }
    const auto found = learner_.observe(states, now_ms);
    if (!found)
        return;
    const auto asked = control();
    for (std::size_t i = 0; i < kControls; ++i) {
        const auto& other = setup_.sources[i];
        if (i == at(asked) || !other || !conflict(*other, *found))
            continue;
        begin(step_);
        note_ = Note::already_used;
        used_by_ = static_cast<Control>(i);
        return;
    }
    setup_.sources[at(asked)] = found;
    // The hat gives the four directions at once, those still free.
    if (asked == Control::up && found->kind == SourceKind::hat &&
        found->way == HatWay::up)
        for (std::size_t step = 0; step < kSteps; ++step)
            for (const auto& [control, way] : kDirections) {
                if (kOrder[step] != control || control == Control::up)
                    continue;
                auto source = *found;
                source.way = way;
                if (std::any_of(setup_.sources.begin(), setup_.sources.end(),
                                [&](const auto& other) {
                                    return other && conflict(*other, source);
                                }))
                    continue;
                setup_.sources[at(control)] = source;
                passed_[step] = true;
            }
    next();
}

bool Assistant::skip() noexcept {
    if (!can_skip())
        return false;
    const auto skipped = control();
    setup_.sources[at(skipped)].reset();
    if (skipped == Control::gear_1)
        for (std::size_t step = 0; step < kSteps; ++step)
            if (is_gear(kOrder[step]) && kOrder[step] != Control::gear_1)
                passed_[step] = true;
    next();
    return true;
}

bool Assistant::back() noexcept {
    auto step = step_;
    do {
        if (step == 0)
            return false;
        --step;
    } while (passed_[step]);
    // What this step had decided for others is asked again with it.
    const auto control = kOrder[step];
    setup_.sources[at(control)].reset();
    for (std::size_t i = 0; i < kSteps; ++i) {
        const bool direction =
            control == Control::up &&
            (kOrder[i] == Control::down || kOrder[i] == Control::left ||
             kOrder[i] == Control::right);
        const bool gear = control == Control::gear_1 && is_gear(kOrder[i]);
        if (passed_[i] && (direction || gear)) {
            passed_[i] = false;
            setup_.sources[at(kOrder[i])].reset();
        }
    }
    begin(step);
    return true;
}

WheelSetup Assistant::setup() const {
    WheelSetup kept;
    kept.force_percent = setup_.force_percent;
    std::array<std::optional<std::uint8_t>, kMaxDevices> moved{};
    for (std::size_t d = 0; d < setup_.devices.size(); ++d) {
        const bool used = std::any_of(
            setup_.sources.begin(), setup_.sources.end(),
            [&](const auto& source) { return source && source->device == d; });
        if (!used)
            continue;
        moved[d] = static_cast<std::uint8_t>(kept.devices.size());
        kept.devices.push_back(setup_.devices[d]);
    }
    for (std::size_t i = 0; i < kControls; ++i)
        if (auto source = setup_.sources[i]) {
            source->device = *moved[source->device];
            kept.sources[i] = source;
        }
    return kept;
}

} // namespace tdur::input::wheel
