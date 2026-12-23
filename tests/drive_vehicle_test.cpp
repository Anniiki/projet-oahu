// Inspection vehicle model of the native client on synthetic
// grounds: rest, traction, gears, brakes, steering, slopes, reverse,
// manual pulses, refusal outside the ground, determinism and pose helpers.
// These checks bound a new policy; they do not describe the game's cars.
#include "tdur/physics/drive_vehicle.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <utility>

using namespace tdur::physics;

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

constexpr double Dt = 1.0 / 90.0;

// Plane y = base + slope_z * z, optionally bounded on X and Z.
class Plane final : public GroundPort {
  public:
    explicit Plane(double base = 2.0, double slope_z = 0.0, double limit = 1e9)
        : base_(base), slope_(slope_z), limit_(limit) {}
    std::optional<GroundContact> ground(double x, double z) const override {
        if (std::abs(x) > limit_ || std::abs(z) > limit_)
            return std::nullopt;
        const double l = std::sqrt(1 + slope_ * slope_);
        return GroundContact{base_ + slope_ * z, {0, 1 / l, -slope_ / l}};
    }

  private:
    double base_, slope_, limit_;
};

// Flat ground with a step of height rise for z > at.
class Step final : public GroundPort {
  public:
    Step(double at, double rise) : at_(at), rise_(rise) {}
    std::optional<GroundContact> ground(double, double z) const override {
        return GroundContact{z > at_ ? rise_ : 0.0, {0, 1, 0}};
    }

  private:
    double at_, rise_;
};

// Flat ground with a narrow 4 m spike under the left wheels' track: a step
// far beyond any suspension travel, like the height jumps measured
// on some seams between terrain tiles.
class Spike final : public GroundPort {
  public:
    std::optional<GroundContact> ground(double x, double z) const override {
        const bool spike = x < 0 && z > 5.0 && z < 5.2;
        return GroundContact{spike ? 4.0 : 0.0, {0, 1, 0}};
    }
};

VehicleGeometry Geometry() {
    VehicleGeometry g;
    g.wheel_centres = {Vector3{-0.78, 0.33, 1.25}, Vector3{0.78, 0.33, 1.25},
                       Vector3{-0.78, 0.33, -1.25}, Vector3{0.78, 0.33, -1.25}};
    g.wheel_radius = 0.33;
    return g;
}

DriveVehicle Make() {
    auto vehicle = DriveVehicle::create(Geometry());
    if (!vehicle)
        throw std::runtime_error(vehicle.error().detail);
    return std::move(*vehicle);
}

void Run(DriveVehicle& vehicle, const GroundPort& ground,
         const VehicleInputs& in, double seconds) {
    const auto steps = int(std::lround(seconds * 90));
    for (int i = 0; i < steps; ++i)
        (void)vehicle.step(in, Dt, ground);
}

double Speed(const DriveVehicle& v) { return v.telemetry().forward_speed; }

void impact_response() {
    auto v = Make();
    const Plane ground;
    check(bool(v.place(0, 0, 0, ground)), "place before impact");
    VehicleInputs input;
    input.throttle = 1;
    Run(v, ground, input, 2);
    const auto before = v.pose().position;
    const auto speed = v.velocity();
    check(speed[2] > 2, "approach another car");
    v.separate({0, 0, -1}, 0.12, {0, 0, 2});
    check(std::abs(v.velocity()[2] - 2) < 1e-8 && v.velocity()[1] == speed[1] &&
              std::abs(v.pose().position[2] - before[2] + 0.12) < 1e-8,
          "follow moving contact without vertical impulse");
    v.separate({0, 0, 1}, 0.01, {});
    check(std::abs(v.velocity()[2] - 2) < 1e-8,
          "separating contact never brakes");
    v.separate({0, 0, -1}, 0.04, {});
    check(std::abs(v.velocity()[2]) < 1e-8, "static wall stops normal motion");
    const auto position = v.pose().position;
    v.separate({0, 0, 0}, 1, {});
    check(v.pose().position == position, "degenerate normal ignored");
}

void creation() {
    auto g = Geometry();
    g.wheel_radius = 0;
    check(!DriveVehicle::create(g), "zero wheel radius refused");
    g = Geometry();
    std::swap(g.wheel_centres[0], g.wheel_centres[2]);
    check(!DriveVehicle::create(g), "front wheels behind the rear refused");
    g = Geometry();
    std::swap(g.wheel_centres[0], g.wheel_centres[1]);
    check(!DriveVehicle::create(g), "left wheel right of the right refused");
    VehicleTuning t;
    t.red_line_rpm = t.power_rpm;
    check(!DriveVehicle::create(Geometry(), t), "red line <= power refused");
    t = {};
    t.gear_ratios[2] = t.gear_ratios[1];
    const auto gearbox = DriveVehicle::create(Geometry(), t);
    check(!gearbox && gearbox.error().code == VehicleErrorCode::gearbox,
          "ratios refused by AdaptiveAutomatic");
    t = {};
    t.mass_kg = std::nan("");
    check(!DriveVehicle::create(Geometry(), t), "non-finite mass refused");
    check(bool(DriveVehicle::create(Geometry())), "default tuning accepted");
}

void rest_on_flat() {
    auto v = Make();
    const Plane flat(2.0);
    check(bool(v.place(10, 20, 0.7, flat)), "placed on flat ground");
    const auto p0 = v.pose();
    check(std::abs(p0.position[1] - 2.0) < 1e-9,
          "wheel bottoms touch the ground: origin at ground height");
    check(std::abs(v.forward()[0] - std::sin(0.7)) < 1e-9 &&
              std::abs(v.forward()[2] - std::cos(0.7)) < 1e-9 &&
              std::abs(v.up()[1] - 1) < 1e-9,
          "heading follows the yaw convention of yaw_translation");
    Run(v, flat, {}, 5);
    const auto p = v.pose();
    check(std::abs(Speed(v)) < 1e-3, "at rest without input");
    check(std::hypot(p.position[0] - 10, p.position[2] - 20) < 1e-3,
          "no horizontal drift at rest");
    check(std::abs(p.position[1] - 2.0) < 3e-3,
          "preloaded springs hold the design ride height");
    check(v.telemetry().wheels_in_contact == 4, "four wheels in contact");
    bool small = true;
    for (const auto& w : v.telemetry().wheels)
        small = small && std::abs(w.compression) < 3e-3;
    check(small, "compressions stay near the design position");
}

void traction_and_gears() {
    auto v = Make();
    const Plane flat(0.0);
    (void)v.place(0, 0, 0, flat);
    VehicleInputs in;
    in.throttle = 1;
    double previous = 0;
    bool monotonic = true, rpm_ok = true;
    std::int32_t highest = 1;
    double time_100 = -1;
    for (int i = 0; i < 90 * 30; ++i) {
        (void)v.step(in, Dt, flat);
        const double s = Speed(v);
        monotonic = monotonic && s >= previous - 0.05;
        previous = s;
        rpm_ok =
            rpm_ok && v.telemetry().engine_rpm <= v.tuning().red_line_rpm + 50;
        highest = std::max(highest, v.telemetry().gear);
        if (time_100 < 0 && s >= 100 / 3.6)
            time_100 = (i + 1) * Dt;
    }
    check(monotonic, "full throttle never slows the car (shift dips < 5 cm/s)");
    check(rpm_ok, "engine speed stays within one step of the red line");
    check(time_100 > 3 && time_100 < 12, "0 to 100 km/h in 3 to 12 s");
    check(highest >= 4, "the adaptive automatic shifts up under throttle");
    check(std::abs(v.pose().position[0]) < 0.05,
          "straight line: no lateral drift");
    Run(v, flat, in, 60);
    const double top = Speed(v);
    check(top > 50 && top < 80, "top speed bounded by drag (180-290 km/h)");
}

// Engine torque telemetry (fed to the engine sound curves).
void engine_torque() {
    auto v = Make();
    const Plane flat(0.0);
    (void)v.place(0, 0, 0, flat);
    check(v.telemetry().engine_torque_nm == 0, "torque 0 after placement");
    VehicleInputs gas;
    gas.throttle = 1;
    Run(v, flat, gas, 1.0);
    const auto& t = v.telemetry();
    check(!t.shifting && t.engine_torque_nm > 0 &&
              t.engine_torque_nm <= v.tuning().peak_torque_nm,
          "full throttle in first gear: drive torque up to the peak");
    Run(v, flat, gas, 3.0);
    Run(v, flat, {}, 0.1);
    check(t.shifting ||
              (t.engine_torque_nm < 0 &&
               t.engine_torque_nm >= -v.tuning().engine_brake_fraction *
                                         v.tuning().peak_torque_nm),
          "lifted throttle at speed: engine braking torque");
}

void braking() {
    auto v = Make();
    const Plane flat(0.0);
    (void)v.place(0, 0, 0, flat);
    VehicleInputs gas;
    gas.throttle = 1;
    while (Speed(v) < 25)
        (void)v.step(gas, Dt, flat);
    const double z0 = v.pose().position[2];
    VehicleInputs brake;
    brake.brake = 1;
    int steps = 0;
    while (Speed(v) > 0.01 && steps < 90 * 20) {
        (void)v.step(brake, Dt, flat);
        ++steps;
    }
    const double distance = v.pose().position[2] - z0;
    check(distance > 20 && distance < 60, "stops from 90 km/h in 20 to 60 m");
    const auto stopped = v.pose().position;
    // Reverse engages after 0.25 s of brake below 0.6 m/s, part of which
    // elapsed while stopping: hold the brake briefly.
    Run(v, flat, brake, 0.1);
    check(std::hypot(v.pose().position[0] - stopped[0],
                     v.pose().position[2] - stopped[2]) < 0.01 &&
              v.telemetry().gear > 0,
          "stays stopped under the brake (before reverse engages)");
    VehicleInputs hand;
    hand.handbrake = true;
    Run(v, flat, hand, 2);
    check(std::hypot(v.pose().position[0] - stopped[0],
                     v.pose().position[2] - stopped[2]) < 0.01,
          "stays stopped under the handbrake");
}

void steering() {
    for (const double side : {1.0, -1.0}) {
        auto v = Make();
        const Plane flat(0.0);
        (void)v.place(0, 0, 0, flat);
        VehicleInputs gas;
        gas.throttle = 0.6;
        while (Speed(v) < 15)
            (void)v.step(gas, Dt, flat);
        VehicleInputs turn;
        turn.throttle = 0.3;
        turn.steering = side;
        Run(v, flat, turn, 2);
        const double heading = std::atan2(v.forward()[0], v.forward()[2]);
        check(side > 0 ? heading > 0.3 : heading < -0.3,
              side > 0 ? "steering right turns towards +x"
                       : "steering left turns towards -x");
        check(side * v.angular_velocity()[1] > 0.1,
              "yaw rate has the steering sign");
        check(v.telemetry().wheels_in_contact == 4,
              "four wheels stay on the ground in the turn");
        check(side * v.telemetry().wheels[0].steer_rad > 0,
              "front wheel angle follows the input");
    }
}

void slopes() {
    const double slope = 0.10;
    const Plane hill(0.0, slope);
    auto v = Make();
    check(bool(v.place(0, 0, 0, hill)), "placed on a 10 % slope");
    const double expected = slope / std::sqrt(1 + slope * slope);
    check(std::abs(v.forward()[1] - expected) < 1e-9,
          "body pitched to the slope (facing uphill)");
    VehicleInputs brake;
    brake.brake = 1;
    Run(v, hill, brake, 0.2); // reverse needs 0.25 s of brake at rest
    const auto held = v.pose().position;
    VehicleInputs hand;
    hand.handbrake = true;
    Run(v, hill, hand, 3);
    check(std::hypot(v.pose().position[0] - held[0],
                     v.pose().position[2] - held[2]) < 0.02,
          "the handbrake holds the car on the slope");
    Run(v, hill, {}, 3);
    check(Speed(v) < -1.0, "released, the car rolls back down the slope");
}

void reverse_gear() {
    auto v = Make();
    const Plane flat(0.0);
    (void)v.place(0, 0, 0, flat);
    VehicleInputs brake;
    brake.brake = 1;
    Run(v, flat, brake, 0.5);
    check(v.telemetry().gear == -1,
          "brake held at a standstill engages reverse");
    Run(v, flat, brake, 2);
    check(Speed(v) < -1.0, "in reverse the brake pedal drives backwards");
    VehicleInputs gas;
    gas.throttle = 1;
    Run(v, flat, gas, 0.1);
    check(v.telemetry().gear == -1 && Speed(v) < 0,
          "in reverse the throttle brakes first");
    Run(v, flat, gas, 3);
    check(v.telemetry().gear == 1 && Speed(v) > 1,
          "throttle at a standstill returns to first gear");
}

void manual_pulses() {
    auto v = Make();
    const Plane flat(0.0);
    (void)v.place(0, 0, 0, flat);
    VehicleInputs gas;
    gas.throttle = 1;
    while (Speed(v) < 20)
        (void)v.step(gas, Dt, flat);
    while (v.telemetry().shifting) // let an automatic shift commit
        (void)v.step(gas, Dt, flat);
    const auto before = v.telemetry().gear;
    VehicleInputs up;
    up.throttle = 0.3;
    up.shift_request = 1;
    (void)v.step(up, Dt, flat);
    check(v.telemetry().manual && v.telemetry().shifting,
          "a pulse starts a manual shift");
    VehicleInputs cruise;
    cruise.throttle = 0.3;
    Run(v, flat, cruise, 0.3);
    check(v.telemetry().gear == before + 1, "the shift commits one gear up");
    const auto held = v.telemetry().gear;
    Run(v, flat, cruise, 2);
    check(v.telemetry().gear == held && v.telemetry().manual,
          "manual mode keeps the gear (no automatic shift)");
    VehicleInputs down = cruise;
    down.shift_request = -6;
    (void)v.step(down, Dt, flat);
    Run(v, flat, cruise, 0.3);
    check(v.telemetry().gear == held,
          "a downshift that would pass the red line is refused");
    VehicleInputs brake;
    brake.brake = 1;
    Run(v, flat, brake, 6);
    check(!v.telemetry().manual, "standstill returns to the automatic");
}

void outside_ground() {
    auto v = Make();
    const Plane island(0.0, 0.0, 20.0);
    check(bool(v.place(0, 0, 0, island)), "placed on a bounded ground");
    VehicleInputs gas;
    gas.throttle = 1;
    VehicleStepOutcome last = VehicleStepOutcome::simulated;
    for (int i = 0; i < 90 * 10 && last == VehicleStepOutcome::simulated; ++i)
        last = *v.step(gas, Dt, island);
    check(last == VehicleStepOutcome::outside_ground,
          "leaving the loaded ground is refused");
    const auto stopped = v.pose().position;
    check(v.velocity() == Vector3{0, 0, 0}, "velocities zeroed at the edge");
    const auto again = v.step(gas, Dt, island);
    check(again && *again == VehicleStepOutcome::outside_ground &&
              v.pose().position == stopped,
          "the body does not move past the edge");
    const Plane none(0.0, 0.0, 0.1);
    auto w = Make();
    check(!w.place(0, 0, 0, none), "placement without ground refused");
}

void step_and_invalid() {
    auto v = Make();
    const Step bump(5.0, 0.06);
    (void)v.place(0, 0, 0, bump);
    VehicleInputs gas;
    gas.throttle = 0.7;
    bool above = true;
    for (int i = 0; i < 90 * 4; ++i) {
        (void)v.step(gas, Dt, bump);
        const double ground = v.pose().position[2] > 5.0 ? 0.06 : 0.0;
        above = above && v.pose().position[1] > ground - 0.15;
    }
    check(above, "a 6 cm step is climbed without sinking into the ground");
    check(v.pose().position[2] > 10, "the car carried on past the step");

    auto s = Make();
    const Spike spike;
    (void)s.place(0, -20, 0, spike);
    VehicleInputs fast;
    fast.throttle = 1;
    std::uint32_t obstacle_steps = 0;
    double lowest_up = 1;
    for (int i = 0; i < 90 * 5; ++i) {
        (void)s.step(fast, Dt, spike);
        obstacle_steps += s.telemetry().obstacle_wheels ? 1 : 0;
        lowest_up = std::min(lowest_up, s.up()[1]);
    }
    check(obstacle_steps > 0, "the 4 m spike is met and counted as obstacle");
    check(lowest_up > 0.99, "an obstacle gives no kick to the body");
    check(s.pose().position[2] > 10, "the car passes the spike");

    auto w = Make();
    const Plane flat(0.0);
    (void)w.place(0, 0, 0, flat);
    const auto pose = w.pose();
    VehicleInputs bad;
    bad.throttle = 2;
    check(!w.step(bad, Dt, flat), "throttle above 1 refused");
    bad = {};
    bad.steering = std::nan("");
    check(!w.step(bad, Dt, flat), "non-finite steering refused");
    check(!w.step({}, 0.0, flat) && !w.step({}, 0.5, flat),
          "dt outside (0, 0.1] refused");
    check(w.pose().position == pose.position, "refusals change nothing");
}

void determinism() {
    const Plane flat(0.0);
    auto a = Make(), b = Make();
    (void)a.place(0, 0, 0.3, flat);
    (void)b.place(0, 0, 0.3, flat);
    for (int i = 0; i < 90 * 8; ++i) {
        VehicleInputs in;
        in.throttle = 0.8;
        in.steering = std::sin(i * 0.02);
        in.handbrake = i % 300 > 250;
        (void)a.step(in, Dt, flat);
        (void)b.step(in, Dt, flat);
    }
    check(a.pose().position == b.pose().position &&
              a.pose().rotation == b.pose().rotation,
          "same inputs give bit-identical poses");
}

void pose_helpers() {
    VehiclePose identity;
    const auto m = pose_matrix(identity);
    check(m[0] == 1 && m[5] == 1 && m[10] == 1 && m[15] == 1 && m[1] == 0,
          "identity pose gives the identity matrix");
    auto v = Make();
    const Plane flat(1.0);
    (void)v.place(3, 4, std::numbers::pi / 2, flat);
    const auto pm = pose_matrix(v.pose());
    check(std::abs(pm[8] - 1) < 1e-6 && std::abs(pm[10]) < 1e-6 &&
              std::abs(pm[0]) < 1e-6 && std::abs(pm[2] + 1) < 1e-6,
          "row 2 is the forward axis, row 0 the right axis");
    check(pm[12] == 3.0f && pm[13] == 1.0f && pm[14] == 4.0f,
          "row 3 is the body origin");
    VehiclePose a, b;
    b.position = {2, 4, 6};
    b.rotation = {0, std::sin(0.5), 0, std::cos(0.5)};
    const auto half = blend_poses(a, b, 0.5);
    check(half.position == Vector3{1, 2, 3}, "position is interpolated");
    check(std::abs(half.rotation[1] - std::sin(0.25)) < 1e-3 &&
              std::abs(half.rotation[3] - std::cos(0.25)) < 1e-3,
          "rotation blends halfway");
    VehiclePose c = b;
    for (auto& q : c.rotation)
        q = -q;
    const auto same = blend_poses(b, c, 0.5);
    check(std::abs(std::abs(same.rotation[1]) - std::sin(0.5)) < 1e-9,
          "opposite quaternion signs take the shortest arc");
}
} // namespace

int main() {
    try {
        creation();
        {
            auto g = Geometry();
            g.axle_radii = {.31, 0};
            check(!DriveVehicle::create(g), "half a radius pair");
            g.axle_radii = {.31, .35};
            for (size_t i = 0; i < 4; ++i)
                g.wheel_centres[i][1] = g.radius(i);
            auto v = DriveVehicle::create(g).value();
            Plane flat;
            check(bool(v.place(0, 0, 0, flat)), "place mixed radii");
            VehicleInputs pedal;
            pedal.throttle = .6;
            Run(v, flat, pedal, .2);
            const auto& w = v.telemetry().wheels;
            check(w[0].spin_rad > w[2].spin_rad && w[2].spin_rad > 0,
                  "smaller front tyres turn faster");
        }
        impact_response();
        rest_on_flat();
        traction_and_gears();
        engine_torque();
        braking();
        steering();
        slopes();
        reverse_gear();
        manual_pulses();
        outside_ground();
        step_and_invalid();
        determinism();
        pose_helpers();
    } catch (const std::exception& error) {
        std::cerr << "FAIL exception " << error.what() << '\n';
        ++failures;
    }
    std::cout << checks - failures << '/' << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
