#pragma once

#include "tdur/physics/drive_vehicle.hpp"

#include <cstdint>
#include <expected>
#include <optional>

namespace tdur::physics {

// Straight-line bench of the inspection vehicle model: flat
// infinite ground, standing start, full throttle, automatic gearbox, no
// steering, fixed steps. NEW POLICY of this project, a measuring tool for
// comparing tunings, not a test procedure of the game.
struct BenchConfig {
    double dt = 1.0 / 90.0;
    double max_seconds = 180.0;
    // The top speed is "settled" when the speed gained over the last
    // settle_seconds stays under settle_kmh.
    double settle_seconds = 10.0;
    double settle_kmh = 0.5;
};

struct BenchResult {
    std::optional<double> t_0_100_kmh_s;
    std::optional<double> t_0_1000_m_s;
    double speed_at_1000_m_kmh{};
    double top_speed_kmh{};
    double top_speed_at_s{};
    bool top_speed_settled{};
    double simulated_s{};
    std::uint32_t gear_changes{};
    std::int32_t final_gear{};
    double final_rpm{};
    std::uint32_t outside_ground_steps{};
};

// Wheel centres from track widths and wheelbase (metres), at the radius
// above the ground plane of the design pose, centred on the origin.
[[nodiscard]] VehicleGeometry bench_geometry(double track_front_m,
                                             double track_back_m,
                                             double wheelbase_m,
                                             double wheel_radius_m);

[[nodiscard]] std::expected<BenchResult, VehicleError>
full_throttle_bench(const VehicleGeometry& geometry,
                    const VehicleTuning& tuning,
                    const BenchConfig& config = {});

} // namespace tdur::physics
