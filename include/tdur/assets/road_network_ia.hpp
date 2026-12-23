#pragma once

// Readers of the level road graph used by the traffic:
// `<level>_ROAD_MAP.IA` (graph of junction nodes, roads, cross-section
// profiles, names) and `<level>_ROAD_DETAIL.IA` (cubic Bezier sections of
// every road, junction outlines), members of `Level/<level>/<level>.bnk`.
// Layout read on the player's copy, opened read-only, and bounded strictly;
// see docs/evidence/road_network_ia.md. Fields whose meaning is not
// established are kept raw under their offset. No game data is embedded.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace tdur::assets {

struct RoadIaLimits {
    std::size_t max_bytes = 64U * 1024U * 1024U;
    std::size_t max_nodes = 65'536;
    std::size_t max_roads = 65'536;
    std::size_t max_links_per_node = 255;
    std::size_t max_profiles = 4'096;
    std::size_t max_profile_points = 1'024;
    std::size_t max_speeds = 64;
    std::size_t max_names = 65'536;
    std::size_t max_sections_per_road = 1'024;
    std::size_t max_section_points = 65'535;
    std::size_t max_junction_points = 1'020;
};

enum class RoadIaErrorCode {
    resource_limit,
    truncated,
    invalid_magic,
    invalid_header,
    invalid_record,
    invalid_reference,
    invalid_value,
};

struct RoadIaError {
    RoadIaErrorCode code{};
    std::size_t offset{};
    std::string detail;
};

// NODE record: a junction of the graph.
struct RoadMapNode {
    std::uint32_t index{};                // +04, 1-based, consecutive
    std::array<std::uint8_t, 3> raw_09{}; // +09..+0B kept raw
    std::array<float, 3> position{};      // +0C..+17, world X, Y, Z
    std::uint32_t raw_18{};               // +18 kept raw
    std::vector<std::uint32_t> roads;     // +1C..., count in byte +08

    // Byte +0A equals the number of junction outline parts minus one on the
    // copy read (see the evidence note); kept raw, exposed for checks.
    [[nodiscard]] std::uint8_t extra_outline_parts() const noexcept {
        return raw_09[1];
    }
};

// ROAD record, 48 bytes: an edge between two nodes (0 = no node).
struct RoadMapRoad {
    std::uint32_t index{};         // +04, 1-based, consecutive
    std::uint8_t backward_lanes{}; // +08: lanes from end to start node
    std::uint8_t forward_lanes{};  // +09: lanes from start to end node
    std::array<std::uint8_t, 2> raw_0a{};
    std::uint32_t raw_0c{};
    std::uint16_t length_m{}; // +10: whole metres of the detail curve
    std::uint16_t raw_12{};
    std::uint32_t raw_14{};
    std::uint32_t raw_18{};
    std::uint32_t start_node{}; // +1C
    std::uint32_t end_node{};   // +20
    std::array<std::uint32_t, 3> raw_24{};
};

// A point of a cross-section profile: lateral offset, height, kind of the
// strip that starts at this point. Kinds 2 and 3 are the backward and
// forward driving lanes (counted by the profile header); others are raw.
struct RoadProfilePoint {
    float x{};
    float y{};
    std::uint32_t kind{};
};

struct RoadProfileLane {
    float centre{}; // lateral offset of the strip centre
    float width{};
};

struct RoadProfile {
    std::uint32_t index{}; // +04
    std::uint32_t raw_08{};
    float raw_0c{};
    std::uint32_t backward_lanes{}; // +14: strips of kind 2
    std::uint32_t forward_lanes{};  // +18: strips of kind 3
    float width{};                  // +1C kept as stored
    float total_width{};            // +20 kept as stored
    std::vector<RoadProfilePoint> points;

    static constexpr std::uint32_t backward_lane_kind = 2;
    static constexpr std::uint32_t forward_lane_kind = 3;
    // Strips of one kind in profile order (increasing x for the copy read).
    [[nodiscard]] std::vector<RoadProfileLane> lanes(std::uint32_t kind) const;
};

class RoadMapIA {
  public:
    [[nodiscard]] static std::expected<RoadMapIA, RoadIaError>
    parse(std::span<const std::byte> bytes, RoadIaLimits limits = {});

    // Speeds of the header, in metres per second as stored.
    [[nodiscard]] std::span<const float> speeds() const noexcept;
    [[nodiscard]] std::uint32_t raw_header_24() const noexcept;
    [[nodiscard]] std::span<const RoadMapNode> nodes() const noexcept;
    [[nodiscard]] std::span<const RoadMapRoad> roads() const noexcept;
    [[nodiscard]] std::span<const RoadProfile> profiles() const noexcept;
    [[nodiscard]] std::span<const std::string> names() const noexcept;
    // Offset of the last section (tag "ENTA" read little-endian), kept raw.
    [[nodiscard]] std::size_t raw_grid_offset() const noexcept;

    // 1-based lookups; nullptr when out of range.
    [[nodiscard]] const RoadMapNode* node(std::uint32_t index) const noexcept;
    [[nodiscard]] const RoadMapRoad* road(std::uint32_t index) const noexcept;
    [[nodiscard]] const RoadProfile*
    profile(std::uint32_t index) const noexcept;

  private:
    std::vector<float> speeds_;
    std::uint32_t raw_header_24_{};
    std::vector<RoadMapNode> nodes_;
    std::vector<RoadMapRoad> roads_;
    std::vector<RoadProfile> profiles_;
    std::vector<std::string> names_;
    std::size_t grid_offset_{};
};

// One section of a road: a chain of cubic Bezier segments (1 + 3k control
// points) with one cross-section profile and its lane counts.
struct RoadDetailSection {
    std::uint16_t raw_02{};
    std::uint32_t profile{};       // +04, index in RoadMapIA::profiles()
    std::uint8_t backward_lanes{}; // +08
    std::uint8_t forward_lanes{};  // +09
    std::uint16_t raw_0a{};
    std::uint32_t raw_0c{};
    std::uint32_t raw_10{};
    std::vector<std::array<float, 3>> points; // control points, X Y Z
    std::vector<float> raw_point_values;      // one after P0, one per segment

    [[nodiscard]] std::size_t segment_count() const noexcept {
        return points.empty() ? 0 : (points.size() - 1) / 3;
    }
};

struct RoadDetail {
    std::uint32_t road{};
    std::vector<RoadDetailSection> sections;
};

// Junction outline: up to four parts of (x, z) points.
struct JunctionOutline {
    std::uint32_t node{};
    std::array<std::uint8_t, 4> part_points{};
    std::vector<std::array<float, 2>> points;
};

class RoadDetailIA {
  public:
    [[nodiscard]] static std::expected<RoadDetailIA, RoadIaError>
    parse(std::span<const std::byte> bytes, RoadIaLimits limits = {});

    [[nodiscard]] std::span<const RoadDetail> roads() const noexcept;
    [[nodiscard]] std::span<const JunctionOutline> junctions() const noexcept;
    [[nodiscard]] const RoadDetail* road(std::uint32_t index) const noexcept;

  private:
    std::vector<RoadDetail> roads_;
    std::vector<JunctionOutline> junctions_;
};

// Cross-checks between the two files, as measured on the copy: same road
// and node counts, every section's profile exists with the section's lane
// counts, the road's lane counts equal those of its first and last
// sections, and every node lists the roads that end at it. Failures are
// counted, not repaired.
struct RoadNetworkCheck {
    std::size_t sections{};
    std::size_t sections_with_unknown_profile{};
    std::size_t sections_with_other_lanes{};
    std::size_t roads_with_other_end_lanes{};
    std::size_t road_ends_not_listed{};
    std::size_t node_links_not_touching{};
    std::size_t junctions_with_other_parts{};
};
[[nodiscard]] std::expected<RoadNetworkCheck, RoadIaError>
check_road_network(const RoadMapIA& map, const RoadDetailIA& detail);

// Point of a cubic Bezier segment (control points p[0..3]) at t in [0, 1].
[[nodiscard]] std::array<double, 3>
bezier_point(std::span<const std::array<float, 3>, 4> p, double t) noexcept;
[[nodiscard]] std::array<double, 3>
bezier_tangent(std::span<const std::array<float, 3>, 4> p, double t) noexcept;

} // namespace tdur::assets
