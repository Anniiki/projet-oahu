// Straight-line bench of the inspection vehicle model: geometry,
// standing start to a settled top speed, ordering by mass and drag,
// determinism and refusals. These checks bound a measuring tool; they do
// not describe the game's cars.
#include "tdur/physics/vehicle_bench.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>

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

BenchResult run(const VehicleTuning& tuning, double seconds = 120) {
    BenchConfig config;
    config.max_seconds = seconds;
    const auto result = full_throttle_bench(
        bench_geometry(1.5, 1.48, 2.45, 0.32), tuning, config);
    if (!result)
        throw std::runtime_error("bench refused: " + result.error().detail);
    return *result;
}

void geometry() {
    const auto g = bench_geometry(1.5, 1.4, 2.4, 0.33);
    check(g.wheel_radius == 0.33 && g.wheel_centres[0][0] == -0.75 &&
              g.wheel_centres[1][0] == 0.75 && g.wheel_centres[2][0] == -0.7 &&
              g.wheel_centres[3][0] == 0.7 && g.wheel_centres[0][2] == 1.2 &&
              g.wheel_centres[2][2] == -1.2 && g.wheel_centres[3][1] == 0.33,
          "wheels from tracks, wheelbase and radius");
}

void standing_start() {
    const auto r = run(VehicleTuning{});
    check(r.t_0_100_kmh_s && *r.t_0_100_kmh_s > 3 && *r.t_0_100_kmh_s < 12,
          "0 to 100 km/h between 3 and 12 s");
    check(r.t_0_1000_m_s && *r.t_0_1000_m_s > *r.t_0_100_kmh_s &&
              r.speed_at_1000_m_kmh > 100,
          "1000 m after 100 km/h, faster than 100 there");
    check(r.top_speed_settled && r.top_speed_kmh > 150 && r.top_speed_kmh < 350,
          "top speed settled, bounded by the drag");
    check(r.gear_changes >= 4 && r.final_gear >= 4, "the gearbox went up");
    check(r.outside_ground_steps == 0 && r.simulated_s > 119.99,
          "whole run on the ground");
    const auto again = run(VehicleTuning{});
    check(*again.t_0_100_kmh_s == *r.t_0_100_kmh_s &&
              again.top_speed_kmh == r.top_speed_kmh,
          "deterministic");
}

void ordering() {
    const auto base = run(VehicleTuning{});
    VehicleTuning heavy;
    heavy.mass_kg = 1900;
    const auto h = run(heavy);
    check(h.t_0_100_kmh_s && *h.t_0_100_kmh_s > *base.t_0_100_kmh_s,
          "heavier, slower to 100");
    VehicleTuning draggy;
    draggy.drag_n_per_m2s2 = 0.84;
    const auto d = run(draggy);
    check(d.top_speed_kmh < base.top_speed_kmh - 20,
          "twice the drag, lower top speed");
    const auto short_run = run(VehicleTuning{}, 10);
    check(!short_run.top_speed_settled && short_run.t_0_100_kmh_s,
          "a 10 s run is not settled");
}

void refusals() {
    BenchConfig config;
    config.dt = 0;
    check(!full_throttle_bench(bench_geometry(1.5, 1.5, 2.4, 0.32),
                               VehicleTuning{}, config),
          "dt of zero refused");
    VehicleTuning bad;
    bad.mass_kg = -1;
    check(!full_throttle_bench(bench_geometry(1.5, 1.5, 2.4, 0.32), bad),
          "invalid tuning refused");
    check(!full_throttle_bench(bench_geometry(0.1, 0.1, 2.4, 0.32),
                               VehicleTuning{}),
          "invalid geometry refused");
}
} // namespace

int main() {
    try {
        geometry();
        standing_start();
        ordering();
        refusals();
    } catch (const std::exception& error) {
        std::cerr << "FAIL exception " << error.what() << '\n';
        ++failures;
    }
    std::cout << checks - failures << '/' << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
