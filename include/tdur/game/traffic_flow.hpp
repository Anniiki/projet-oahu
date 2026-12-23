#pragma once

// Traffic cars on the lane graph, stepped on the fixed physics
// steps of the host. NEW POLICY of this project while the original traffic
// AI (926560 and its controllers) is not
// reconstructed: a car follows its path at a desired speed, slows for the
// curvature ahead, keeps its distance from the car or the player ahead
// (intelligent-driver law), picks the next path at random at a junction,
// and is moved to a free lane away from the player when it leaves the
// area or reaches a dead end. Junctions have no right of way: cars of
// different paths may overlap there. Deterministic for a given seed.

#include "tdur/world/traffic_lanes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace tdur::game {

// Every value is a policy parameter of this project, not a game value.
struct TrafficFlowParams {
    double base_speed{50.0 / 3.6}; // m/s, scaled by the car's factor
    double max_acceleration{1.5};  // m/s^2
    double comfort_deceleration{2.0};
    double max_deceleration{8.0};
    double minimum_gap{2.5};          // m, bumper to bumper at rest
    double time_headway{1.4};         // s
    double lateral_acceleration{2.0}; // m/s^2, curve speed limit
    double curve_lookahead{24.0};     // m
    double spawn_gap{30.0};           // m, free space around a new car
    double player_clearance{60.0};    // m, no spawn closer to the player
    double area_radius{900.0};        // m around the centre
    double centre_x{};
    double centre_z{};
    std::uint64_t seed{0x4e34};
    bool follow_player{};
};

// A vehicle model the host can draw: its weight in the zone mix, its
// length and its desired-speed factor choices.
struct TrafficModelChoice {
    double frequency{};
    double length{4.5};
};

struct TrafficObstacle {
    std::array<double, 3> position{};
    std::array<double, 3> velocity{};
    double half_length{2.2};
};

struct TrafficCar {
    std::uint32_t path{};
    double s{};
    double speed{};
    double desired_speed{};
    std::uint32_t model{};
    double length{};
    std::optional<std::uint32_t> next;
    bool active{};
};

struct TrafficPose {
    std::array<double, 3> position{};
    std::array<double, 3> forward{};
    double speed{};
    std::uint32_t model{};
    bool active{};
};

struct TrafficStats {
    std::uint64_t steps{};
    std::uint64_t path_changes{};
    std::uint64_t respawns_area{};
    std::uint64_t respawns_dead_end{};
    std::uint64_t spawn_failures{};
    std::uint64_t following_steps{}; // car-steps limited by a leader
    std::uint64_t player_steps{};    // car-steps limited by the player
};

class TrafficFlow {
  public:
    // speed_factors: weighted desired-speed factors (value, weight), e.g.
    // the SPEED_DISTRIB points; empty means a factor of 1.
    [[nodiscard]] static std::expected<TrafficFlow, std::string>
    create(const world::TrafficLanes& lanes, const TrafficFlowParams& params,
           std::span<const TrafficModelChoice> models,
           std::span<const std::array<double, 2>> speed_factors,
           std::size_t count, std::optional<TrafficObstacle> player);

    void step(double dt, std::optional<TrafficObstacle> player);

    // Puts a car on a road lane at distance s with a speed (hosts and
    // tests); refused for a connector or an out-of-range value.
    bool place(std::size_t car, std::uint32_t path, double s, double speed);

    [[nodiscard]] std::span<const TrafficCar> cars() const noexcept {
        return cars_;
    }
    [[nodiscard]] TrafficPose pose(std::size_t car) const noexcept;
    [[nodiscard]] std::size_t active_count() const noexcept;
    [[nodiscard]] const TrafficStats& stats() const noexcept { return stats_; }

  private:
    TrafficFlow(const world::TrafficLanes& lanes, TrafficFlowParams params)
        : lanes_(&lanes), params_(params), rng_(params.seed) {}

    std::uint64_t next_random();
    double uniform();
    bool spawn(TrafficCar& car, const std::optional<TrafficObstacle>& player);
    void choose_next(TrafficCar& car);
    double curve_speed(const TrafficCar& car) const;

    const world::TrafficLanes* lanes_;
    TrafficFlowParams params_;
    std::uint64_t rng_;
    std::vector<TrafficModelChoice> models_;
    std::vector<std::array<double, 2>> factors_;
    // Horizontal bounds of road lanes in the island graph, by path.
    struct Bounds {
        double left, right, near_z, far_z;
    };
    std::vector<std::pair<std::uint32_t, Bounds>> bounds_;
    double indexed_x_{}, indexed_z_{};
    void index_lanes();
    std::vector<std::uint32_t> road_lanes_;
    std::vector<double> lane_weights_; // cumulative lengths
    std::vector<TrafficCar> cars_;
    std::vector<std::vector<std::uint32_t>> on_path_; // per path, by s
    std::vector<double> accel_; // per car, reused by every step
    TrafficStats stats_;
};

// Wanted number of cars for a density per lane kilometre over a total
// lane length in metres (policy: the attribute's name read literally).
[[nodiscard]] std::size_t wanted_traffic_count(double per_lane_km,
                                               double lane_length_m,
                                               std::size_t cap) noexcept;

} // namespace tdur::game
