#include "tdur/physics/vehicle_bench.hpp"

#include <cmath>
#include <deque>
#include <utility>

namespace tdur::physics {
namespace {
class FlatGround final : public GroundPort {
  public:
    std::optional<GroundContact> ground(double, double) const override {
        return GroundContact{};
    }
};
} // namespace

VehicleGeometry bench_geometry(double track_front_m, double track_back_m,
                               double wheelbase_m, double wheel_radius_m) {
    VehicleGeometry g;
    g.wheel_radius = wheel_radius_m;
    g.wheel_centres = {
        Vector3{-track_front_m / 2, wheel_radius_m, wheelbase_m / 2},
        Vector3{track_front_m / 2, wheel_radius_m, wheelbase_m / 2},
        Vector3{-track_back_m / 2, wheel_radius_m, -wheelbase_m / 2},
        Vector3{track_back_m / 2, wheel_radius_m, -wheelbase_m / 2}};
    return g;
}

std::expected<BenchResult, VehicleError>
full_throttle_bench(const VehicleGeometry& geometry,
                    const VehicleTuning& tuning, const BenchConfig& config) {
    if (!(config.dt > 0 && config.dt <= 0.1) ||
        !(config.max_seconds > 0 && config.max_seconds <= 3600) ||
        !(config.settle_seconds > 0) || !(config.settle_kmh > 0))
        return std::unexpected(VehicleError{VehicleErrorCode::invalid_input,
                                            "Invalid bench configuration"});
    auto vehicle = DriveVehicle::create(geometry, tuning);
    if (!vehicle)
        return std::unexpected(vehicle.error());
    const FlatGround ground;
    if (auto placed = vehicle->place(0, 0, 0, ground); !placed)
        return std::unexpected(placed.error());
    BenchResult result;
    VehicleInputs inputs;
    inputs.throttle = 1.0;
    const auto steps = static_cast<std::uint64_t>(
        std::llround(config.max_seconds / config.dt));
    const auto settle_steps = static_cast<std::size_t>(
        std::llround(config.settle_seconds / config.dt));
    std::deque<double> recent;
    double distance = 0;
    double previous_speed = 0;
    std::int32_t gear = vehicle->telemetry().gear;
    for (std::uint64_t i = 1; i <= steps; ++i) {
        const auto outcome = vehicle->step(inputs, config.dt, ground);
        if (!outcome)
            return std::unexpected(outcome.error());
        if (*outcome == VehicleStepOutcome::outside_ground)
            ++result.outside_ground_steps;
        const auto& t = vehicle->telemetry();
        const double speed = t.forward_speed;
        const double now = double(i) * config.dt;
        const double before = distance;
        distance += (speed + previous_speed) / 2.0 * config.dt;
        if (!result.t_0_100_kmh_s && speed * 3.6 >= 100.0) {
            // Linear between the two steps.
            const double a =
                (100.0 / 3.6 - previous_speed) / (speed - previous_speed);
            result.t_0_100_kmh_s = now - config.dt + a * config.dt;
        }
        if (!result.t_0_1000_m_s && distance >= 1000.0) {
            const double a = (1000.0 - before) / (distance - before);
            result.t_0_1000_m_s = now - config.dt + a * config.dt;
            result.speed_at_1000_m_kmh =
                (previous_speed + (speed - previous_speed) * a) * 3.6;
        }
        if (speed * 3.6 > result.top_speed_kmh) {
            result.top_speed_kmh = speed * 3.6;
            result.top_speed_at_s = now;
        }
        if (t.gear != gear) {
            ++result.gear_changes;
            gear = t.gear;
        }
        recent.push_back(speed * 3.6);
        if (recent.size() > settle_steps + 1)
            recent.pop_front();
        previous_speed = speed;
        result.simulated_s = now;
        result.final_gear = t.gear;
        result.final_rpm = t.engine_rpm;
    }
    result.top_speed_settled =
        recent.size() == settle_steps + 1 &&
        recent.back() - recent.front() < config.settle_kmh;
    return result;
}

} // namespace tdur::physics
