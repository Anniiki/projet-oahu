#include "tdur/input/wheel_map.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <format>
#include <utility>

namespace tdur::input::wheel {
namespace {

constexpr std::string_view kNames[] = {
    "steer_left", "steer_right", "throttle", "brake",   "clutch", "handbrake",
    "shift_up",   "shift_down",  "gear_r",   "gear_1",  "gear_2", "gear_3",
    "gear_4",     "gear_5",      "gear_6",   "gear_7",  "camera", "look_back",
    "horn",       "lights",      "pause",    "confirm", "cancel", "up",
    "down",       "left",        "right"};
static_assert(std::size(kNames) == kControls);
constexpr std::string_view kWays[] = {"up", "right", "down", "left"};

// Least travel of a learnt axis: a quarter of its range.
constexpr std::int32_t kLeastTravel = kAxisMax / 4;
// Back at rest: this part of the travel at most, this long.
constexpr float kBackPart = 0.2f;
constexpr std::uint64_t kBackMs = 250;
// Still: within this much for all that time. A twentieth of the range tells a
// move from the noise of an axis.
constexpr std::int32_t kStill = kAxisMax / 50;
constexpr std::int32_t kMove = kAxisMax / 20;
constexpr std::int32_t kOverlap = kAxisMax / 10;
// Ends of a pedal's travel that count as its rest and its floor.
constexpr float kPedalMargin = 0.02f;
constexpr float kNearRest = 0.1f;

std::size_t at(Control control) { return static_cast<std::size_t>(control); }

float part(const Source& source, std::int32_t value) {
    const auto length = static_cast<float>(source.full - source.rest);
    return length == 0.0f
               ? 0.0f
               : std::clamp(static_cast<float>(value - source.rest) / length,
                            0.0f, 1.0f);
}

bool hat_holds(std::uint32_t hat, HatWay way) {
    // Low word 0xFFFF: centred, as some drivers write it.
    if ((hat & 0xFFFF) == 0xFFFF || hat >= 36000)
        return false;
    const auto turned =
        (hat + 36000 - 9000 * static_cast<std::uint32_t>(way)) % 36000;
    return turned <= 4500 || turned >= 31500;
}

std::vector<std::string_view> words(std::string_view line) {
    std::vector<std::string_view> out;
    while (!line.empty()) {
        const auto end = line.find(' ');
        if (end != 0)
            out.push_back(line.substr(0, end));
        line = end == std::string_view::npos ? std::string_view()
                                             : line.substr(end + 1);
    }
    return out;
}

template <class T>
bool number(std::string_view text, T low, T high, T& out, int base = 10) {
    const auto* end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, out, base);
    return !text.empty() && parsed.ec == std::errc() && parsed.ptr == end &&
           out >= low && out <= high;
}

bool read_source(std::span<const std::string_view> word, std::size_t devices,
                 Control control, Source& out) {
    unsigned device = 0;
    unsigned index = 0;
    if (word.size() < 3 || devices == 0 ||
        !number(word[0], 0u, static_cast<unsigned>(devices - 1), device))
        return false;
    out.device = static_cast<std::uint8_t>(device);
    if (word[1] == "axis") {
        if (!takes_axis(control) || word.size() != 5 ||
            !number(word[2], 0u, static_cast<unsigned>(kAxes - 1), index) ||
            !number(word[3], 0, kAxisMax, out.rest) ||
            !number(word[4], 0, kAxisMax, out.full) ||
            std::abs(out.full - out.rest) < kLeastTravel)
            return false;
        out.kind = SourceKind::axis;
    } else if (word[1] == "button") {
        if (needs_axis(control) || word.size() != 3 ||
            !number(word[2], 0u, static_cast<unsigned>(kButtons - 1), index))
            return false;
        out.kind = SourceKind::button;
    } else if (word[1] == "hat") {
        if (needs_axis(control) || word.size() != 4 ||
            !number(word[2], 0u, static_cast<unsigned>(kHats - 1), index))
            return false;
        const auto* way =
            std::find(std::begin(kWays), std::end(kWays), word[3]);
        if (way == std::end(kWays))
            return false;
        out.kind = SourceKind::hat;
        out.way = static_cast<HatWay>(way - std::begin(kWays));
    } else {
        return false;
    }
    out.index = static_cast<std::uint8_t>(index);
    return true;
}

} // namespace

std::string_view control_name(Control control) noexcept {
    return at(control) < kControls ? kNames[at(control)] : std::string_view();
}

std::optional<Control> control_from_name(std::string_view name) noexcept {
    const auto* found = std::find(std::begin(kNames), std::end(kNames), name);
    if (found == std::end(kNames))
        return std::nullopt;
    return static_cast<Control>(found - std::begin(kNames));
}

bool is_steering(Control control) noexcept {
    return control == Control::steer_left || control == Control::steer_right;
}

bool needs_axis(Control control) noexcept {
    return is_steering(control) || control == Control::throttle ||
           control == Control::brake;
}

bool takes_axis(Control control) noexcept {
    return needs_axis(control) || control == Control::clutch ||
           control == Control::handbrake;
}

bool conflict(const Source& a, const Source& b) noexcept {
    if (a.device != b.device || a.kind != b.kind || a.index != b.index)
        return false;
    if (a.kind == SourceKind::hat)
        return a.way == b.way;
    return a.kind == SourceKind::button ||
           std::min(std::max(a.rest, a.full), std::max(b.rest, b.full)) -
                   std::max(std::min(a.rest, a.full),
                            std::min(b.rest, b.full)) >
               kOverlap;
}

bool can_drive(const WheelSetup& setup) noexcept {
    const auto& left = setup.sources[at(Control::steer_left)];
    const auto& right = setup.sources[at(Control::steer_right)];
    const auto& throttle = setup.sources[at(Control::throttle)];
    const auto& brake = setup.sources[at(Control::brake)];
    // In conflict: turned twice the same way while it was learnt.
    return left && right && throttle && brake && !conflict(*left, *right) &&
           !conflict(*throttle, *brake);
}

bool has_gate(const WheelSetup& setup) noexcept {
    return setup.sources[at(Control::gear_1)] &&
           setup.sources[at(Control::gear_reverse)];
}

std::string write_setup(const WheelSetup& setup) {
    std::string out = "tdur-wheel 1\n";
    for (const auto& device : setup.devices)
        out += std::format("device {:04x} {:04x} {}\n", device.vendor,
                           device.product, device.rank);
    out += std::format("force {}\n", setup.force_percent);
    for (std::size_t i = 0; i < kControls; ++i) {
        const auto& source = setup.sources[i];
        if (!source)
            continue;
        out += std::format("{} {} ", kNames[i], source->device);
        switch (source->kind) {
        case SourceKind::axis:
            out += std::format("axis {} {} {}\n", source->index, source->rest,
                               source->full);
            break;
        case SourceKind::button:
            out += std::format("button {}\n", source->index);
            break;
        case SourceKind::hat:
            out += std::format("hat {} {}\n", source->index,
                               kWays[static_cast<std::size_t>(source->way)]);
            break;
        }
    }
    return out;
}

std::expected<WheelSetup, std::string> read_setup(std::string_view text) {
    if (text.size() > kSetupBytes)
        return std::unexpected("wheel setup: too large");
    WheelSetup setup;
    bool head = false;
    bool force = false;
    std::size_t row = 0;
    while (!text.empty()) {
        const auto end = text.find('\n');
        auto line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view()
                                             : text.substr(end + 1);
        ++row;
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        const auto word = words(line);
        if (word.empty())
            continue;
        const auto refuse = [row] {
            return std::unexpected(std::format("wheel setup: line {}", row));
        };
        if (!head) {
            if (word.size() != 2 || word[0] != "tdur-wheel" || word[1] != "1")
                return refuse();
            head = true;
        } else if (word[0] == "device") {
            DeviceKey key;
            unsigned rank = 0;
            if (word.size() != 4 || setup.devices.size() == kMaxDevices ||
                !number<std::uint16_t>(word[1], 0, 0xFFFF, key.vendor, 16) ||
                !number<std::uint16_t>(word[2], 0, 0xFFFF, key.product, 16) ||
                !number(word[3], 0u, 15u, rank))
                return refuse();
            key.rank = static_cast<std::uint8_t>(rank);
            if (std::find(setup.devices.begin(), setup.devices.end(), key) !=
                setup.devices.end())
                return refuse();
            setup.devices.push_back(key);
        } else if (word[0] == "force") {
            unsigned percent = 0;
            if (force || word.size() != 2 ||
                !number(word[1], 0u, 100u, percent))
                return refuse();
            setup.force_percent = static_cast<std::uint8_t>(percent);
            force = true;
        } else {
            const auto control = control_from_name(word[0]);
            Source source;
            if (!control || setup.sources[at(*control)] ||
                !read_source(std::span(word).subspan(1), setup.devices.size(),
                             *control, source))
                return refuse();
            for (const auto& other : setup.sources)
                if (other && conflict(*other, source))
                    return refuse();
            setup.sources[at(*control)] = source;
        }
    }
    if (!head)
        return std::unexpected("wheel setup: empty");
    return setup;
}

Reader::Reader(WheelSetup setup) noexcept : setup_(std::move(setup)) {
    for (auto& source : setup_.sources) {
        if (!source)
            continue;
        const std::size_t count = source->kind == SourceKind::axis ? kAxes
                                  : source->kind == SourceKind::button
                                      ? kButtons
                                      : kHats;
        if (source->index >= count)
            source.reset();
    }
}

Commands Reader::read(States states) noexcept {
    Commands out{};
    for (std::size_t i = 0; i < kControls; ++i) {
        const auto& source = setup_.sources[i];
        if (!source)
            continue;
        if (source->device >= states.size() || !states[source->device]) {
            trusted_[i] = false;
            continue;
        }
        const auto& state = *states[source->device];
        if (source->kind == SourceKind::button) {
            out[i] = state.buttons.test(source->index) ? 1.0f : 0.0f;
            continue;
        }
        if (source->kind == SourceKind::hat) {
            out[i] =
                hat_holds(state.hats[source->index], source->way) ? 1.0f : 0.0f;
            continue;
        }
        if (!state.has_axis.test(source->index))
            continue;
        const auto value = state.axes[source->index];
        const float travel = part(*source, value);
        if (is_steering(static_cast<Control>(i))) {
            out[i] = travel;
            continue;
        }
        trusted_[i] = trusted_[i] || travel <= kNearRest;
        if (trusted_[i])
            out[i] = std::clamp((travel - kPedalMargin) /
                                    (1.0f - 2.0f * kPedalMargin),
                                0.0f, 1.0f);
    }
    return out;
}

float steering(const Commands& commands) noexcept {
    return commands[at(Control::steer_right)] -
           commands[at(Control::steer_left)];
}

int gate_gear(const Commands& commands) noexcept {
    int gear = 0;
    int held = 0;
    for (std::size_t i = at(Control::gear_reverse); i <= at(Control::gear_7);
         ++i)
        if (commands[i] >= 0.5f) {
            ++held;
            gear = i == at(Control::gear_reverse)
                       ? -1
                       : static_cast<int>(i - at(Control::gear_1)) + 1;
        }
    return held == 1 ? gear : 0;
}

Learner::Learner(Control control, const WheelSetup& known) noexcept
    : control_(control) {
    if (is_steering(control))
        return;
    for (const auto side : {Control::steer_left, Control::steer_right})
        if (const auto& source = known.sources[at(side)];
            source && source->kind == SourceKind::axis &&
            source->device < kMaxDevices)
            steering_[source->device].set(source->index);
}

bool Learner::excluded(std::size_t device, std::size_t axis) const noexcept {
    return steering_[device].test(axis);
}

std::optional<Source>
Learner::pressed(std::size_t device, Device& before,
                 const DeviceState& state) const noexcept {
    Source source;
    source.device = static_cast<std::uint8_t>(device);
    const auto fresh = state.buttons & ~before.buttons;
    before.buttons = state.buttons;
    const auto hats = std::exchange(before.hats, state.hats);
    if (fresh.any()) {
        source.kind = SourceKind::button;
        std::size_t index = 0;
        while (!fresh.test(index))
            ++index;
        source.index = static_cast<std::uint8_t>(index);
        return source;
    }
    for (std::size_t hat = 0; hat < kHats; ++hat)
        for (const auto way :
             {HatWay::up, HatWay::right, HatWay::down, HatWay::left})
            // A diagonal is not a choice.
            if (state.hats[hat] == 9000u * static_cast<std::uint32_t>(way) &&
                !hat_holds(hats[hat], way)) {
                source.kind = SourceKind::hat;
                source.index = static_cast<std::uint8_t>(hat);
                source.way = way;
                return source;
            }
    return std::nullopt;
}

std::optional<Source> Learner::observe(States states,
                                       std::uint64_t now_ms) noexcept {
    std::optional<Source> best;
    std::int32_t best_travel = 0;
    std::optional<Source> button;
    for (std::size_t d = 0; d < std::min(states.size(), kMaxDevices); ++d) {
        auto& device = devices_[d];
        if (!states[d]) {
            device = {};
            continue;
        }
        const auto& state = *states[d];
        if (!device.present) {
            device.present = true;
            device.buttons = state.buttons;
            device.hats = state.hats;
            for (std::size_t a = 0; a < kAxes; ++a) {
                device.axes[a].present = state.has_axis.test(a);
                device.axes[a].opened = state.axes[a];
            }
            continue;
        }
        if (auto found = pressed(d, device, state); found && !button)
            button = found;
        if (!takes_axis(control_))
            continue;
        for (std::size_t a = 0; a < kAxes; ++a) {
            auto& axis = device.axes[a];
            if (!axis.present || !state.has_axis.test(a) || excluded(d, a))
                continue;
            const auto value = state.axes[a];
            if (!axis.moved) {
                if (value == axis.opened)
                    continue;
                // The first change tells the true value; the reading before
                // it too, unless the driver gave the middle or a far value.
                axis.moved = true;
                const bool told =
                    std::abs(axis.opened - kAxisCentre) > kStill &&
                    std::abs(value - axis.opened) < kAxisCentre;
                axis.opened = told ? axis.opened : value;
                axis.start = is_steering(control_) ? kAxisCentre : axis.opened;
                axis.farthest = axis.start;
            }
            // A pedal at rest that trembles is not a wheel held at its end.
            if (is_steering(control_) && axis.farthest == axis.start &&
                std::abs(value - axis.opened) < kMove)
                continue;
            // Pressed before its first reading: its rest lies further back.
            if (!is_steering(control_) &&
                std::abs(axis.farthest - axis.start) >= kLeastTravel &&
                (axis.farthest < axis.start ? value > axis.start
                                            : value < axis.start))
                axis.start = value;
            else if (std::abs(value - axis.start) >
                     std::abs(axis.farthest - axis.start))
                axis.farthest = value;
            const auto travel = std::abs(axis.farthest - axis.start);
            const bool back =
                travel >= kLeastTravel &&
                static_cast<float>(std::abs(value - axis.start)) <=
                    kBackPart * static_cast<float>(travel);
            if (back &&
                (!axis.back || std::abs(value - axis.back_at) > kStill)) {
                axis.back_since = now_ms;
                axis.back_at = value;
            }
            axis.back = back;
            if (!back || now_ms - axis.back_since < kBackMs ||
                travel <= best_travel)
                continue;
            Source source;
            source.device = static_cast<std::uint8_t>(d);
            source.kind = SourceKind::axis;
            source.index = static_cast<std::uint8_t>(a);
            // Nobody brings a wheel back to its exact centre.
            source.rest = is_steering(control_) ? kAxisCentre : value;
            source.full = axis.farthest;
            if (std::abs(source.full - source.rest) < kLeastTravel)
                continue;
            best = source;
            best_travel = travel;
        }
    }
    if (best || needs_axis(control_))
        return best;
    return button;
}

float Learner::travel() const noexcept {
    std::int32_t most = 0;
    for (std::size_t d = 0; d < kMaxDevices; ++d)
        for (std::size_t a = 0; a < kAxes; ++a)
            if (const auto& axis = devices_[d].axes[a];
                axis.moved && !excluded(d, a))
                most = std::max(most, std::abs(axis.farthest - axis.start));
    const auto whole = is_steering(control_) ? kAxisCentre : kAxisMax;
    return std::min(1.0f, static_cast<float>(most) / static_cast<float>(whole));
}

} // namespace tdur::input::wheel
