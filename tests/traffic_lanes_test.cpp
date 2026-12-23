// Lane graph of the traffic on the synthetic loop graph of
// tests/fixtures/road_network_fixture.hpp: selected roads, lane counts,
// side of the lanes, junction connectors, dead ends and path sampling.

#include "fixtures/road_network_fixture.hpp"
#include "tdur/world/traffic_lanes.hpp"

#include <cmath>
#include <cstdio>

namespace {

using namespace tdur;

int checks = 0;
int failures = 0;

#define CHECK(condition)                                                       \
    do {                                                                       \
        ++checks;                                                              \
        if (!(condition)) {                                                    \
            ++failures;                                                        \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition);           \
        }                                                                      \
    } while (false)

bool near(double a, double b, double tolerance = 1e-4) {
    return std::abs(a - b) <= tolerance;
}

const world::TrafficPath* find_lane(const world::TrafficLanes& lanes,
                                    std::uint32_t road, bool forward,
                                    std::uint8_t lane) {
    for (const auto& path : lanes.paths())
        if (path.kind == world::TrafficPath::Kind::road_lane &&
            path.road == road && path.forward == forward && path.lane == lane)
            return &path;
    return nullptr;
}

void test_lanes() {
    const auto net = fixtures::loop_network(200);
    const auto map_bytes = fixtures::build_road_map(net.nodes, net.roads);
    const auto detail_bytes = fixtures::build_road_detail(net.nodes, net.roads);
    const auto map = assets::RoadMapIA::parse(map_bytes);
    const auto detail = assets::RoadDetailIA::parse(detail_bytes);
    CHECK(map && detail);
    if (!map || !detail)
        return;
    const auto check = assets::check_road_network(*map, *detail);
    CHECK(check && check->road_ends_not_listed == 0 &&
          check->sections_with_other_lanes == 0);
    world::TrafficLaneOptions options;
    options.centre_x = 100;
    options.centre_z = 100;
    options.radius = 1000;
    const auto lanes = world::TrafficLanes::build(*map, *detail, options);
    CHECK(lanes.has_value());
    if (!lanes)
        return;
    CHECK(lanes->road_count() == 5);
    CHECK(lanes->road_lane_count() == 10);
    CHECK(lanes->connector_count() == 10);
    CHECK(lanes->dead_ends() == 2);
    CHECK(near(lanes->road_lane_length(), 8 * 190.0 + 2 * 50.0, 1e-3));

    // Road 1 runs along +X: its forward lane lies on +Z (the right of +X
    // in the game frame), at the profile offset 2.5, height 1.0 + 0.2.
    const auto* forward = find_lane(*lanes, 1, true, 0);
    CHECK(forward != nullptr);
    if (forward) {
        CHECK(near(forward->points.front()[0], 5) &&
              near(forward->points.front()[2], 2.5));
        CHECK(near(forward->points.back()[0], 195));
        CHECK(near(forward->points.front()[1], 1.2, 1e-5));
        CHECK(forward->end_node == 2);
        CHECK(forward->next.size() == 2);
    }
    const auto* backward = find_lane(*lanes, 1, false, 0);
    CHECK(backward != nullptr);
    if (backward) {
        CHECK(near(backward->points.front()[0], 195) &&
              near(backward->points.front()[2], -2.5));
        CHECK(near(backward->points.back()[0], 5));
        CHECK(backward->end_node == 1);
        CHECK(backward->next.size() == 1);
    }
    // The spur's two forward lanes: lane 0 is the rightmost (+Z).
    const auto* spur0 = find_lane(*lanes, 5, true, 0);
    const auto* spur1 = find_lane(*lanes, 5, true, 1);
    CHECK(spur0 && spur1);
    if (spur0 && spur1) {
        CHECK(near(spur0->points.front()[2], 2.0) &&
              near(spur1->points.front()[2], -2.0));
        CHECK(spur0->next.empty() && spur1->next.empty());
    }
    CHECK(!find_lane(*lanes, 5, false, 0));

    // A connector joins the end of a lane to the start of its target.
    for (const auto& path : lanes->paths()) {
        if (path.kind != world::TrafficPath::Kind::connector)
            continue;
        CHECK(path.next.size() == 1);
        const auto& target = lanes->paths()[path.next[0]];
        const auto& last = path.points.back();
        CHECK(near(last[0], target.points.front()[0], 1e-6) &&
              near(last[2], target.points.front()[2], 1e-6));
    }
    if (forward) {
        const auto& connector = lanes->paths()[forward->next[0]];
        CHECK(near(connector.points.front()[0], forward->points.back()[0]));
    }

    // Sampling.
    const auto index = std::uint32_t(forward - lanes->paths().data());
    const auto start = lanes->sample(index, 0);
    CHECK(near(start.position[0], 5) && near(start.direction[0], 1));
    const auto middle = lanes->sample(index, 95);
    CHECK(near(middle.position[0], 100, 1e-3));
    const auto clamped = lanes->sample(index, 1e9);
    CHECK(near(clamped.position[0], 195));
    const auto none = lanes->sample(9999, 0);
    CHECK(none.position[0] == 0);

    // A centre far from the graph selects nothing.
    world::TrafficLaneOptions far = options;
    far.centre_x = 10'000;
    far.radius = 100;
    const auto empty = world::TrafficLanes::build(*map, *detail, far);
    CHECK(empty && empty->paths().empty());
    world::TrafficLaneOptions small = options;
    small.max_paths = 3;
    CHECK(!world::TrafficLanes::build(*map, *detail, small));
    world::TrafficLaneOptions bad = options;
    bad.radius = -1;
    CHECK(!world::TrafficLanes::build(*map, *detail, bad));

    const auto right = world::right_of(0, 1);
    CHECK(right[0] == -1 && right[1] == 0);
}

} // namespace

int main() {
    test_lanes();
    std::printf("traffic_lanes: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
