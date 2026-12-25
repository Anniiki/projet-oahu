// Steering wheel, pedals and shifter: the setup file, the commands
// of one reading and the search of each control, on synthetic devices. No
// DirectInput device is opened.
#include "tdur/input/wheel_map.hpp"

#include <array>
#include <cmath>
#include <iostream>
#include <optional>
#include <string>

using namespace tdur::input::wheel;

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
bool close(float a, float b) { return std::abs(a - b) < 0.002f; }
std::size_t C(Control control) { return static_cast<std::size_t>(control); }

using Devices = std::array<std::optional<DeviceState>, 3>;

// Base with X, separate pedals with Y (reversed) and Rz, gate shifter.
Devices rig() {
    Devices out;
    out[0].emplace();
    out[0]->has_axis.set(0);
    out[0]->axes[0] = kAxisCentre;
    out[1].emplace();
    out[1]->has_axis.set(1);
    out[1]->has_axis.set(5);
    out[1]->axes[1] = kAxisMax;
    out[1]->axes[5] = 0;
    out[2].emplace();
    return out;
}

constexpr std::string_view kText = "tdur-wheel 1\r\n"
                                   "device 046d c24f 0\r\n"
                                   "device 044f b660 0\r\n"
                                   "device 044f b660 1\r\n"
                                   "force 45\r\n"
                                   "steer_left 0 axis 0 32768 0\r\n"
                                   "steer_right 0 axis 0 32768 65535\r\n"
                                   "throttle 1 axis 1 65535 0\r\n"
                                   "brake 1 axis 5 0 65535\r\n"
                                   "gear_r 2 button 7\r\n"
                                   "gear_1 2 button 0\r\n"
                                   "gear_2 2 button 1\r\n"
                                   "shift_up 0 button 4\r\n"
                                   "up 0 hat 0 up\r\n"
                                   "right 0 hat 0 right\r\n";

void setup_file() {
    const auto setup = read_setup(kText);
    check(setup && setup->devices.size() == 3 && setup->force_percent == 45 &&
              can_drive(*setup) && has_gate(*setup),
          "setup: read");
    check(setup && read_setup(write_setup(*setup)) == *setup,
          "setup: the same once written and read again");
    check(!can_drive(WheelSetup{}) && !has_gate(WheelSetup{}),
          "setup: empty, nothing to drive with");
    auto twice = *setup;
    twice.sources[C(Control::steer_right)] =
        twice.sources[C(Control::steer_left)];
    check(!can_drive(twice), "setup: turned twice the same way");
    const std::string head = "tdur-wheel 1\ndevice 046d c24f 0\n";
    for (const char* line :
         {"horn 0 button 128", "horn 1 button 1", "horn 0 axis 1 0 65535",
          "throttle 0 button 1", "throttle 0 axis 8 0 65535",
          "throttle 0 axis 1 0 100", "throttle 0 axis 1 0 70000",
          "throttle 0 axis 1 0", "up 0 hat 0 upward", "up 0 hat 4 up",
          "fly 0 button 1", "force 101", "force 1\nforce 2",
          "horn 0 button 1\nhorn 0 button 2", "device 046d c24f 0",
          "device zz c24f 0", "horn 0 button -1", "horn 0 button 1 2"})
        check(!read_setup(head + line + "\n"), line);
    check(!read_setup("") && !read_setup("horn 0 button 1\n") &&
              !read_setup("tdur-wheel 2\n") &&
              !read_setup(std::string(kSetupBytes + 1, ' ')),
          "setup: neither empty, headless, newer nor too large");
}

void commands() {
    Reader reader(*read_setup(kText));
    auto devices = rig();
    auto out = reader.read(devices);
    check(steering(out) == 0 && out[C(Control::throttle)] == 0 &&
              out[C(Control::brake)] == 0 && gate_gear(out) == 0,
          "commands: nothing at rest");
    devices[1]->axes[1] = 0;
    devices[1]->axes[5] = kAxisMax / 2;
    devices[0]->axes[0] = 0;
    out = reader.read(devices);
    check(close(steering(out), -1) && close(out[C(Control::throttle)], 1) &&
              close(out[C(Control::brake)], 0.5f),
          "commands: reversed pedal whole, both pedals at once");
    devices[0]->axes[0] = kAxisCentre + 16384;
    check(close(steering(reader.read(devices)), 0.5f), "commands: half right");
    float last = -1;
    bool rises = true;
    for (std::int32_t x = 0; x <= kAxisMax; x += 97) {
        devices[0]->axes[0] = x;
        const float now = steering(reader.read(devices));
        rises = rises && now >= last && now - last < 0.01f;
        last = now;
    }
    check(rises, "commands: steering rises without a step");
    devices[2]->buttons.set(7);
    check(gate_gear(reader.read(devices)) == -1, "commands: reverse");
    devices[2]->buttons.set(1);
    check(gate_gear(reader.read(devices)) == 0, "commands: two gears, none");
    devices[2]->buttons.reset(7);
    check(gate_gear(reader.read(devices)) == 2, "commands: second");
    devices[0]->hats[0] = 4500;
    out = reader.read(devices);
    check(out[C(Control::up)] == 1 && out[C(Control::right)] == 1,
          "commands: a diagonal holds both ways");
    for (const std::uint32_t centred : {0xFFFFFFFFu, 0xFFFFu, 36000u}) {
        devices[0]->hats[0] = centred;
        out = reader.read(devices);
        check(out[C(Control::up)] == 0, "commands: centred hat");
    }
    devices[1].reset();
    out = reader.read(devices);
    check(out[C(Control::throttle)] == 0 && out[C(Control::brake)] == 0,
          "commands: pedals unplugged, released");
    check(Reader(*read_setup(kText)).read({}) == Commands{},
          "commands: no device at all");
}

// Before its first move, a pedal may be given in the middle of its travel.
void untouched_pedal() {
    Reader reader(*read_setup(kText));
    auto devices = rig();
    devices[1]->axes[1] = 32767;
    check(reader.read(devices)[C(Control::throttle)] == 0,
          "untouched: no throttle by itself");
    devices[1]->axes[1] = 32766;
    check(reader.read(devices)[C(Control::throttle)] == 0,
          "untouched: nor by the noise of the axis");
    devices[1]->axes[1] = 65000;
    (void)reader.read(devices);
    devices[1]->axes[1] = 30000;
    check(reader.read(devices)[C(Control::throttle)] > 0.5f,
          "untouched: true once it was seen near its rest");
    devices[1].reset();
    (void)reader.read(devices);
    devices[1].emplace();
    devices[1]->has_axis.set(1);
    devices[1]->axes[1] = 32767;
    check(reader.read(devices)[C(Control::throttle)] == 0,
          "untouched: again after it was unplugged");
}

struct Player {
    Devices devices = rig();
    std::uint64_t now = 0;
    std::optional<Source> found;
    void tick(Learner& learner) {
        now += 10;
        if (auto source = learner.observe(devices, now); source && !found)
            found = source;
    }
    void move(Learner& learner, std::size_t device, std::size_t axis,
              std::int32_t to, int steps = 40) {
        const auto from = devices[device]->axes[axis];
        for (int i = 1; i <= steps; ++i) {
            devices[device]->axes[axis] = from + (to - from) * i / steps;
            tick(learner);
        }
    }
    void wait(Learner& learner, int ticks) {
        for (int i = 0; i < ticks; ++i)
            tick(learner);
    }
};

// Found by an independent reading of the module.
void hard_cases() {
    const std::string head = "tdur-wheel 1\ndevice 1 1 0\n";
    check(!read_setup(head + "throttle 0 axis 1 65535 0\n"
                             "brake 0 axis 1 65535 0\n"),
          "refused: one axis for two pedals");
    check(!read_setup(head + "throttle 0 axis 1 65535 0\n"
                             "brake 0 axis 1 0 65535\n"),
          "refused: two whole pedals head to tail on one axis");
    check(read_setup(head + "throttle 0 axis 1 33000 0\n"
                            "brake 0 axis 1 32600 65535\n")
              .has_value(),
          "accepted: two pedals sharing an axis from its middle");
    check(!read_setup(head + "gear_1 0 button 3\ngear_2 0 button 3\n"),
          "refused: one button for two gears");
    WheelSetup wild;
    wild.devices = {{1, 1, 0}};
    wild.sources[C(Control::up)] = Source{0, SourceKind::hat, 9};
    wild.sources[C(Control::horn)] = Source{0, SourceKind::button, 200};
    check(Reader(wild).read(rig()) == Commands{}, "out of bounds: forgotten");

    WheelSetup known;
    known.devices = {{1, 1, 0}, {2, 2, 0}, {3, 3, 0}};
    {
        Player player; // first seen at 25000, already on its way down
        Learner learner(Control::throttle, known);
        player.tick(learner);
        player.devices[1]->axes[1] = 25000;
        player.tick(learner);
        player.move(learner, 1, 1, 0, 5);
        player.move(learner, 1, 1, kAxisMax);
        player.wait(learner, 40);
        check(player.found ==
                  Source{1, SourceKind::axis, 1, HatWay::up, kAxisMax, 0},
              "learning: a pedal pressed at once is not reversed");
    }
    {
        Player player;
        Learner learner(Control::throttle, known);
        player.tick(learner);
        player.move(learner, 1, 1, 0);
        player.move(learner, 1, 1, kAxisMax, 400);
        player.wait(learner, 40);
        check(player.found && player.found->rest == kAxisMax,
              "learning: a pedal let up slowly, its true rest");
    }
    {
        Player player;
        player.devices[0]->axes[0] = 26500;
        Learner learner(Control::steer_right, known);
        player.tick(learner);
        player.move(learner, 0, 0, 50000);
        player.move(learner, 0, 0, kAxisCentre);
        player.wait(learner, 40);
        check(player.found && player.found->full == 50000,
              "learning: a wheel that was not centred at first");
    }
}

void learning() {
    WheelSetup known;
    known.devices = {{1, 1, 0}, {2, 2, 0}, {3, 3, 0}};
    {
        Player player;
        Learner left(Control::steer_left, known);
        player.tick(left);
        player.move(left, 0, 0, 300);
        player.wait(left, 100);
        check(!player.found && left.travel() > 0.9f,
              "learning: a wheel held at its end is not finished");
        player.move(left, 0, 0, kAxisCentre - 900);
        player.wait(left, 40);
        check(player.found ==
                  Source{0, SourceKind::axis, 0, HatWay::up, kAxisCentre, 300},
              "learning: left, from the true centre");
        known.sources[C(Control::steer_left)] = player.found;
        player.found.reset();
        Learner right(Control::steer_right, known);
        player.tick(right);
        player.move(right, 0, 0, 65200);
        player.move(right, 0, 0, kAxisCentre);
        player.wait(right, 40);
        check(player.found && player.found->full == 65200, "learning: right");
        known.sources[C(Control::steer_right)] = player.found;
    }
    {
        // Untouched pedal: the middle, then its true value.
        Player player;
        player.devices[1]->axes[1] = 32767;
        Learner pedal(Control::throttle, known);
        player.tick(pedal);
        player.devices[1]->axes[1] = 65000;
        player.tick(pedal);
        // The wheel moves by itself meanwhile, a button is brushed.
        player.move(pedal, 0, 0, 0, 5);
        player.move(pedal, 0, 0, kAxisCentre, 5);
        player.devices[0]->buttons.set(3);
        player.move(pedal, 1, 1, 0);
        player.wait(pedal, 100);
        check(!player.found, "learning: a pedal held down is not finished");
        player.move(pedal, 1, 1, kAxisMax);
        player.wait(pedal, 40);
        check(player.found ==
                  Source{1, SourceKind::axis, 1, HatWay::up, kAxisMax, 0},
              "learning: reversed pedal, whole travel, not the wheel");
    }
    {
        // Both pedals on one axis: each its half.
        Player player;
        player.devices[1]->axes[1] = 32767;
        Learner pedal(Control::brake, known);
        player.tick(pedal);
        player.move(pedal, 1, 1, kAxisMax);
        player.move(pedal, 1, 1, 32767);
        player.wait(pedal, 40);
        check(player.found && player.found->full == kAxisMax &&
                  std::abs(player.found->rest - 32767) < 1000,
              "learning: shared axis");
    }
    {
        Player player;
        player.devices[2]->buttons.set(0);
        Learner gear(Control::gear_2, known);
        player.wait(gear, 5);
        check(!player.found, "learning: the gear already held is not taken");
        player.devices[2]->buttons.reset(0);
        player.tick(gear);
        player.devices[2]->buttons.set(1);
        player.tick(gear);
        check(player.found && player.found->kind == SourceKind::button &&
                  player.found->device == 2 && player.found->index == 1,
              "learning: next gear");
    }
    {
        Player player;
        Learner hat(Control::up, known);
        player.tick(hat);
        player.devices[0]->hats[0] = 4500;
        player.tick(hat);
        check(!player.found, "learning: a diagonal is not a choice");
        player.devices[0]->hats[0] = kHatCentred;
        player.tick(hat);
        player.devices[0]->hats[0] = 27000;
        player.tick(hat);
        check(player.found && player.found->kind == SourceKind::hat &&
                  player.found->way == HatWay::left,
              "learning: hat");
    }
    {
        Player player;
        Learner pedal(Control::throttle, known);
        player.tick(pedal);
        for (int i = 0; i < 300; ++i) {
            player.devices[1]->axes[5] = i % 7 * 100;
            player.tick(pedal);
        }
        check(!player.found, "learning: noise is not a pedal");
        player.devices[1].reset();
        player.wait(pedal, 5);
        check(!player.found, "learning: unplugged meanwhile");
    }
}
} // namespace

int main() {
    setup_file();
    commands();
    untouched_pedal();
    learning();
    hard_cases();
    std::cout << "wheel map: " << checks << " checks, " << failures
              << " failures\n";
    return failures == 0 ? 0 : 1;
}
