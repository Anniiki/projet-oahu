#pragma once

// Lane graph of the traffic, built from the road graph read by
// RoadMapIA and RoadDetailIA around a centre. What comes from the data:
// the graph (nodes, roads, their ends), the lane counts per direction, the
// Bezier sections and the lateral centre of every lane strip of their
// cross-section profile (kinds 2 and 3). The side of the lanes follows the
// measurement of the evidence note: in the game frame, the right of a
// travel direction (dx, dz) is (-dz, dx), and profile offsets x > 0 lie on
// the right of the curve direction (start to end node).
//
// INSPECTION POLICIES of this project, not the game's: sampling step of the
// curves, lane offset taken from the section under the point (clamped to
// its last lane when a section has fewer lanes), height = curve height plus
// the strip height of the profile, and junction connectors drawn as cubic
// Hermite curves from a lane end to every lane start of the other roads at
// the same node (no turn restriction, signal or right of way is read).

#include "tdur/assets/road_network_ia.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tdur::world {

struct TrafficLaneOptions {
    double centre_x{};
    double centre_z{};
    double radius{1000};     // roads with a control point inside
    double sample_step{4.0}; // metres between curve samples (policy)
    std::size_t max_paths{200'000};
    std::size_t max_points{4'000'000};
};

// A drivable path: a road lane in its travel direction, or a connector
// across a junction. Points are in travel order with cumulative distance.
struct TrafficPath {
    enum class Kind : std::uint8_t { road_lane, connector };
    Kind kind{};
    std::uint32_t road{};     // road index (road lanes), 0 for connectors
    bool forward{};           // start to end node of the road
    std::uint8_t lane{};      // 0 = rightmost lane of the travel direction
    std::uint32_t end_node{}; // node reached at the end (0 = none)
    std::vector<std::array<double, 3>> points;
    std::vector<double> distance;    // cumulative, distance.front() == 0
    std::vector<std::uint32_t> next; // paths that may follow this one

    [[nodiscard]] double length() const noexcept {
        return distance.empty() ? 0.0 : distance.back();
    }
};

struct TrafficPathSample {
    std::array<double, 3> position{};
    std::array<double, 3> direction{}; // unit vector of travel
};

class TrafficLanes {
  public:
    [[nodiscard]] static std::expected<TrafficLanes, std::string>
    build(const assets::RoadMapIA& map, const assets::RoadDetailIA& detail,
          const TrafficLaneOptions& options);

    [[nodiscard]] std::span<const TrafficPath> paths() const noexcept {
        return paths_;
    }
    [[nodiscard]] std::size_t road_count() const noexcept { return roads_; }
    [[nodiscard]] std::size_t road_lane_count() const noexcept {
        return road_lanes_;
    }
    [[nodiscard]] std::size_t connector_count() const noexcept {
        return connectors_;
    }
    // Total length of the road lanes, in metres.
    [[nodiscard]] double road_lane_length() const noexcept {
        return lane_length_;
    }
    [[nodiscard]] std::size_t dead_ends() const noexcept { return dead_ends_; }

    // Position and direction at distance s along a path (clamped).
    [[nodiscard]] TrafficPathSample sample(std::uint32_t path,
                                           double s) const noexcept;

  private:
    std::vector<TrafficPath> paths_;
    std::size_t roads_{};
    std::size_t road_lanes_{};
    std::size_t connectors_{};
    std::size_t dead_ends_{};
    double lane_length_{};
};

// Right of a horizontal travel direction in the game frame (see above).
[[nodiscard]] std::array<double, 2> right_of(double dx, double dz) noexcept;

} // namespace tdur::world
