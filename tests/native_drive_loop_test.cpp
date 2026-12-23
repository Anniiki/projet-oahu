// Driving loop of the native client without game data: fixed-step
// service, inspection vehicle, chase camera and ground queries on a
// synthetic hilly tile. The whole chain must give bit-identical results at
// every frame rate, keep its wheels on the drawn ground and hold exactly
// 90 physics steps per second.
#include "tdur/game/chase_camera.hpp"
#include "tdur/game/fixed_step_pump.hpp"
#include "tdur/game/vehicle_views.hpp"
#include "tdur/physics/drive_vehicle.hpp"
#include "tdur/world/terrain_field.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <vector>

using namespace tdur;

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

// 257 x 257 samples at 3 m, gentle hills: synthetic, written for this test.
world::TerrainField Hills() {
    constexpr std::uint32_t n = 257;
    std::vector<float> heights(n * n);
    for (std::uint32_t r = 0; r < n; ++r)
        for (std::uint32_t c = 0; c < n; ++c)
            heights[r * n + c] =
                float(20.0 + 4.0 * std::sin(c * 0.05) * std::cos(r * 0.04) +
                      1.5 * std::sin((c + 2.0 * r) * 0.11));
    world::TerrainField field;
    if (!field.add_grid({-384, 0, -384}, 3.0f, n, n, heights, 1))
        throw std::runtime_error("synthetic hills refused");
    return field;
}

class Ground final : public physics::GroundPort, public game::CameraGround {
  public:
    explicit Ground(const world::TerrainField& field) : field_(field) {}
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
        return g ? std::optional<double>(g->height) : std::nullopt;
    }

  private:
    const world::TerrainField& field_;
};

physics::VehicleGeometry Geometry() {
    physics::VehicleGeometry g;
    g.wheel_centres = {physics::Vector3{-0.78, 0.33, 1.27},
                       physics::Vector3{0.78, 0.33, 1.27},
                       physics::Vector3{-0.78, 0.33, -1.20},
                       physics::Vector3{0.78, 0.33, -1.20}};
    g.wheel_radius = 0.33;
    return g;
}

struct Sample {
    physics::Vector3 position;
    game::CameraVector eye, target;
    std::array<double, 4> spin;
    bool operator==(const Sample&) const = default;
};

struct Loop final : game::FixedStepSink {
    physics::DriveVehicle vehicle;
    game::MountedViews mounted;
    std::vector<Sample> trace;
    game::ChaseCamera camera;
    const Ground& ground;
    physics::VehicleInputs commands;
    std::uint64_t physics = 0, logic = 0, outside = 0;
    double worst_sink = 0; // Deepest wheel bottom below the ground, metres.
    std::uint64_t four_contacts = 0;

    Loop(physics::DriveVehicle v, game::ChaseCamera c, const Ground& g)
        : vehicle(std::move(v)), camera(std::move(c)), ground(g) {}

    // Commands are a function of the logic tick only.
    void logic_tick(const game::SimulationTick& tick) override {
        ++logic;
        const double t = double(tick.index) / 60.0;
        commands = {};
        if (t < 8) {
            commands.throttle = 1;
        } else if (t < 14) {
            commands.throttle = 0.6;
            commands.steering = 0.7 * std::sin((t - 8) * 1.4);
        } else if (t < 16) {
            commands.brake = 1;
        } else {
            commands.throttle = 0.5;
            commands.steering = -0.4;
            commands.handbrake = t > 24 && t < 25;
        }
        if (tick.index == 600)
            commands.shift_request = -1;
    }
    void physics_tick(const game::SimulationTick& tick) override {
        ++physics;
        const auto outcome =
            vehicle.step(commands, tick.delta_seconds(), ground);
        if (!outcome)
            throw std::runtime_error(outcome.error().detail);
        commands.shift_request = 0;
        if (*outcome == physics::VehicleStepOutcome::outside_ground)
            ++outside;
        const auto& w = vehicle.telemetry().wheels;
        for (const auto& wheel : w)
            if (wheel.contact)
                worst_sink = std::max(worst_sink, wheel.compression);
        if (vehicle.telemetry().wheels_in_contact == 4)
            ++four_contacts;
        const auto p = vehicle.pose().position;
        if (mounted.selected()) {
            mounted.input = {commands.steering,
                             tick.index >= 900 && tick.index < 1080};
            const auto cam =
                mounted.transform(physics::pose_matrix(vehicle.pose()));
            trace.push_back(
                {p,
                 cam.eye,
                 cam.target,
                 {w[0].spin_rad, w[1].spin_rad, w[2].spin_rad, w[3].spin_rad}});
        }
        (void)camera.step({p, vehicle.forward(), vehicle.up()}, {},
                          tick.delta_seconds(), &ground);
    }
};

struct Result {
    physics::VehiclePose pose;
    game::CameraPose camera;
    std::uint64_t physics, logic, outside, four;
    double sink;
    double speed;
    std::int32_t gear;
    std::vector<Sample> trace;
};

Result Drive(const Ground& ground, const std::vector<std::int64_t>& frames,
             bool staggered = false) {
    auto geometry = Geometry();
    physics::VehicleTuning tuning;
    if (staggered) {
        geometry.axle_radii = {.32, .34};
        tuning.front_drive_share = .4;
    }
    auto vehicle = physics::DriveVehicle::create(geometry, tuning);
    auto camera = game::ChaseCamera::create();
    auto pump = game::FixedStepPump::create();
    if (!vehicle || !camera || !pump)
        throw std::runtime_error("loop parts refused");
    Loop loop(std::move(*vehicle), std::move(*camera), ground);
    if (staggered) {
        loop.mounted.slots[0] =
            game::VehicleView{{{.3, .9, 0}, {.3, .8, 1}}, 1.1, 901, 23};
        loop.mounted.slots[2] =
            game::VehicleView{{{0, .9, 0}, {0, .8, -1}}, 1.1, 901, 43};
        if (!loop.mounted.cycle(game::ChaseView::bumper))
            throw std::runtime_error("mounted view missing");
    }
    if (!loop.vehicle.place(0, -300, 0.4, ground))
        throw std::runtime_error("placement refused");
    loop.camera.reset({loop.vehicle.pose().position, loop.vehicle.forward(),
                       loop.vehicle.up()},
                      &ground);
    for (const auto ns : frames)
        if (!pump->pump(std::chrono::nanoseconds(ns), false, loop))
            throw std::runtime_error("interval refused");
    return {loop.vehicle.pose(),
            loop.camera.pose(),
            loop.physics,
            loop.logic,
            loop.outside,
            loop.four_contacts,
            loop.worst_sink,
            loop.vehicle.telemetry().forward_speed,
            loop.vehicle.telemetry().gear,
            std::move(loop.trace)};
}

std::vector<std::int64_t> Regular(double fps, double seconds) {
    const auto count = std::int64_t(std::llround(fps * seconds));
    std::vector<std::int64_t> frames;
    std::int64_t sent = 0;
    for (std::int64_t f = 1; f <= count; ++f) {
        const auto target = std::int64_t(
            std::llround(double(f) * seconds * 1e9 / double(count)));
        frames.push_back(target - sent);
        sent = target;
    }
    return frames;
}

std::vector<std::int64_t> Irregular(double seconds) {
    std::vector<std::int64_t> frames;
    std::uint64_t state = 0x2545f4914f6cdd1dULL;
    std::int64_t total = 0;
    const auto end = std::int64_t(seconds * 1e9);
    while (total < end) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        auto step = std::int64_t(1'000'000 + state % 45'000'000);
        step = std::min(step, end - total);
        frames.push_back(step);
        total += step;
    }
    return frames;
}
} // namespace

int main() {
    try {
        const auto field = Hills();
        const Ground ground(field);
        const auto reference = Drive(ground, Regular(60, 30));
        check(reference.physics == 2'700 && reference.logic == 1'800,
              "30 s give 2 700 physics and 1 800 logic steps");
        check(reference.outside == 0, "the drive stays on the loaded ground");
        check(reference.sink < 0.09 + 0.04 + 0.005,
              "no wheel sinks past its bump stop margin on the hills");
        check(reference.four >= reference.physics * 9 / 10,
              "four wheels on the ground for at least 90 % of the steps");
        const double moved = std::hypot(reference.pose.position[0],
                                        reference.pose.position[2] + 300);
        check(moved > 150, "the car covered more than 150 m");
        for (const double fps : {24.0, 30.0, 144.0, 500.0, 1000.0}) {
            const auto other = Drive(ground, Regular(fps, 30));
            check(other.pose.position == reference.pose.position &&
                      other.pose.rotation == reference.pose.rotation &&
                      other.camera.eye == reference.camera.eye &&
                      other.physics == reference.physics,
                  "bit-identical vehicle and camera at another frame rate");
        }
        const auto mixed = Drive(ground, Regular(30, 30), true);
        check(mixed.physics == 2700 &&
                  mixed.pose.position != reference.pose.position &&
                  mixed.outside == 0,
              "mixed tyres and torque split exercised");
        for (const double fps : {144.0, 1000.0}) {
            const auto run = Drive(ground, Regular(fps, 30), true);
            check(run.pose.position == mixed.pose.position &&
                      run.pose.rotation == mixed.pose.rotation &&
                      run.camera.eye == mixed.camera.eye &&
                      run.camera.target == mixed.camera.target &&
                      run.trace.size() == 2700 && run.trace == mixed.trace &&
                      run.physics == mixed.physics &&
                      run.speed == mixed.speed && run.gear == mixed.gear &&
                      run.sink == mixed.sink,
                  "mixed axle replay across frame rates");
        }
        const auto irregular = Drive(ground, Irregular(30));
        check(irregular.pose.position == reference.pose.position &&
                  irregular.camera.target == reference.camera.target,
              "bit-identical with irregular frames of 1 to 46 ms");
        std::cout << "final position " << reference.pose.position[0] << ' '
                  << reference.pose.position[1] << ' '
                  << reference.pose.position[2] << ", speed "
                  << reference.speed * 3.6 << " km/h, gear " << reference.gear
                  << ", deepest compression " << reference.sink << " m\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL exception " << error.what() << '\n';
        ++failures;
    }
    std::cout << checks - failures << '/' << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
