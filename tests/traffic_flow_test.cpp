// Traffic cars (new policy) on the synthetic loop graph:
// population, fixed steps, distances kept, junction changes, dead ends,
// the player as an obstacle, determinism and the cost of a step.

#include "fixtures/road_network_fixture.hpp"
#include "tdur/game/traffic_flow.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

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

struct Network {
    std::optional<assets::RoadMapIA> map;
    std::optional<assets::RoadDetailIA> detail;
    std::optional<world::TrafficLanes> lanes;
};

Network build(float side) {
    Network net;
    const auto fixture = fixtures::loop_network(side);
    auto map = assets::RoadMapIA::parse(
        fixtures::build_road_map(fixture.nodes, fixture.roads));
    auto detail = assets::RoadDetailIA::parse(
        fixtures::build_road_detail(fixture.nodes, fixture.roads));
    if (!map || !detail)
        return net;
    net.map = std::move(*map);
    net.detail = std::move(*detail);
    world::TrafficLaneOptions options;
    options.centre_x = side / 2;
    options.centre_z = side / 2;
    options.radius = side * 2;
    auto lanes = world::TrafficLanes::build(*net.map, *net.detail, options);
    if (lanes)
        net.lanes = std::move(*lanes);
    return net;
}

game::TrafficFlowParams params_for(float side) {
    game::TrafficFlowParams params;
    params.centre_x = side / 2;
    params.centre_z = side / 2;
    params.area_radius = side * 2;
    params.player_clearance = 0;
    params.spawn_gap = 20;
    return params;
}

const std::vector<game::TrafficModelChoice> kModels{{1.0, 4.5}, {0.0, 10.0}};
const std::vector<std::array<double, 2>> kFactors{{1.0, 1.0}};

// Smallest bumper gap between successive cars on the same lane of the loop
// (roads 1 to 4, where no two connectors lead into the same lane).
double smallest_gap(const world::TrafficLanes& lanes,
                    const game::TrafficFlow& flow) {
    double result = 1e9;
    const auto cars = flow.cars();
    for (std::size_t i = 0; i < cars.size(); ++i)
        for (std::size_t j = 0; j < cars.size(); ++j) {
            if (i == j || !cars[i].active || !cars[j].active ||
                cars[i].path != cars[j].path ||
                lanes.paths()[cars[i].path].kind !=
                    world::TrafficPath::Kind::road_lane ||
                lanes.paths()[cars[i].path].road > 4 || cars[j].s < cars[i].s)
                continue;
            result =
                std::min(result, cars[j].s - cars[i].s -
                                     (cars[i].length + cars[j].length) / 2);
        }
    return result;
}

void test_population_and_steps() {
    const auto net = build(400);
    CHECK(net.lanes.has_value());
    if (!net.lanes)
        return;
    const auto& lanes = *net.lanes;
    auto flow = game::TrafficFlow::create(lanes, params_for(400), kModels,
                                          kFactors, 12, std::nullopt);
    CHECK(flow.has_value());
    if (!flow)
        return;
    CHECK(flow->active_count() == 12);
    for (const auto& car : flow->cars())
        CHECK(car.model == 0 && car.length == 4.5);
    const double dt = 1.0 / 90.0;
    double smallest = 1e9;
    double fastest = 0;
    for (int step = 0; step < 90 * 120; ++step) {
        const auto before = flow->cars()[0].s;
        const auto path = flow->cars()[0].path;
        const auto respawns =
            flow->stats().respawns_dead_end + flow->stats().respawns_area;
        flow->step(dt, std::nullopt);
        if (flow->cars()[0].path == path && flow->cars()[0].active &&
            respawns ==
                flow->stats().respawns_dead_end + flow->stats().respawns_area)
            CHECK(flow->cars()[0].s >= before);
        for (const auto& car : flow->cars())
            fastest = std::max(fastest, car.speed);
        if (step > 90 * 10)
            smallest = std::min(smallest, smallest_gap(lanes, *flow));
    }
    CHECK(flow->stats().steps == 90 * 120);
    CHECK(flow->stats().path_changes > 20);
    CHECK(flow->stats().respawns_dead_end > 0);
    CHECK(flow->active_count() == 12);
    CHECK(fastest <= 50.0 / 3.6 + 1e-9);
    CHECK(smallest > 0.5);
    std::printf(
        "loop 400 m, 12 cars, 120 s: changes %llu, dead ends %llu, "
        "following steps %llu, smallest gap %.2f m, fastest %.2f "
        "km/h\n",
        static_cast<unsigned long long>(flow->stats().path_changes),
        static_cast<unsigned long long>(flow->stats().respawns_dead_end),
        static_cast<unsigned long long>(flow->stats().following_steps),
        smallest, fastest * 3.6);
    // Poses lie on the paths and face along them.
    for (std::size_t i = 0; i < flow->cars().size(); ++i) {
        const auto pose = flow->pose(i);
        CHECK(pose.active);
        const double norm =
            std::hypot(pose.forward[0], pose.forward[1], pose.forward[2]);
        CHECK(std::abs(norm - 1) < 1e-9);
    }
    CHECK(!flow->pose(99).active);
}

void test_player_obstacle() {
    const auto net = build(400);
    if (!net.lanes)
        return;
    const auto& lanes = *net.lanes;
    auto flow = game::TrafficFlow::create(lanes, params_for(400), kModels,
                                          kFactors, 1, std::nullopt);
    CHECK(flow.has_value());
    if (!flow)
        return;
    // Road 1 forward lane: x from 5 to 395 along +X, z = +2.5.
    std::uint32_t lane = 0;
    for (std::uint32_t i = 0; i < lanes.paths().size(); ++i)
        if (lanes.paths()[i].kind == world::TrafficPath::Kind::road_lane &&
            lanes.paths()[i].road == 1 && lanes.paths()[i].forward)
            lane = i;
    CHECK(flow->place(0, lane, 10, 10));
    CHECK(!flow->place(0, lane, -1, 10));
    CHECK(!flow->place(3, lane, 10, 10));
    game::TrafficObstacle player;
    player.position = {115, 1.2, 2.5};
    player.half_length = 2.2;
    for (int step = 0; step < 90 * 30; ++step)
        flow->step(1.0 / 90.0, player);
    const auto pose = flow->pose(0);
    const double gap = player.position[0] - pose.position[0] - 2.2 - 2.25;
    CHECK(flow->cars()[0].path == lane);
    CHECK(gap > 0.5 && gap < 6.0);
    CHECK(flow->cars()[0].speed < 0.2);
    CHECK(flow->stats().player_steps > 0);
    std::printf("stopped %.2f m behind a standing player\n", gap);
}

void test_determinism() {
    const auto net = build(400);
    if (!net.lanes)
        return;
    auto params = params_for(400);
    auto a = game::TrafficFlow::create(*net.lanes, params, kModels, kFactors,
                                       10, std::nullopt);
    auto b = game::TrafficFlow::create(*net.lanes, params, kModels, kFactors,
                                       10, std::nullopt);
    params.seed = 99;
    auto c = game::TrafficFlow::create(*net.lanes, params, kModels, kFactors,
                                       10, std::nullopt);
    CHECK(a && b && c);
    if (!a || !b || !c)
        return;
    for (int step = 0; step < 900; ++step) {
        a->step(1.0 / 90.0, std::nullopt);
        b->step(1.0 / 90.0, std::nullopt);
        c->step(1.0 / 90.0, std::nullopt);
    }
    bool same = true, other = false;
    for (std::size_t i = 0; i < 10; ++i) {
        same = same && a->cars()[i].path == b->cars()[i].path &&
               a->cars()[i].s == b->cars()[i].s &&
               a->cars()[i].speed == b->cars()[i].speed;
        other = other || a->cars()[i].path != c->cars()[i].path ||
                a->cars()[i].s != c->cars()[i].s;
    }
    CHECK(same);
    CHECK(other);
}

void test_refusals() {
    const auto net = build(400);
    if (!net.lanes)
        return;
    const auto params = params_for(400);
    CHECK(!game::TrafficFlow::create(*net.lanes, params, {}, kFactors, 1,
                                     std::nullopt));
    const std::vector<game::TrafficModelChoice> zero{{0.0, 4.0}};
    CHECK(!game::TrafficFlow::create(*net.lanes, params, zero, kFactors, 1,
                                     std::nullopt));
    const std::vector<std::array<double, 2>> bad{{-1.0, 1.0}};
    CHECK(!game::TrafficFlow::create(*net.lanes, params, kModels, bad, 1,
                                     std::nullopt));
    auto wrong = params;
    wrong.base_speed = 0;
    CHECK(!game::TrafficFlow::create(*net.lanes, wrong, kModels, kFactors, 1,
                                     std::nullopt));
    // Spawning far from a player that covers the whole area fails safely.
    auto blocked = params;
    blocked.player_clearance = 10'000;
    game::TrafficObstacle player;
    auto flow = game::TrafficFlow::create(*net.lanes, blocked, kModels,
                                          kFactors, 3, player);
    CHECK(flow && flow->active_count() == 0 &&
          flow->stats().spawn_failures == 3);
    CHECK(game::wanted_traffic_count(4.0, 2500.0, 100) == 10);
    CHECK(game::wanted_traffic_count(4.0, 1e9, 100) == 100);
    CHECK(game::wanted_traffic_count(0.0, 2500.0, 100) == 0);
}

void test_streaming_area() {
    const auto net = build(1000);
    CHECK(net.lanes);
    if (!net.lanes)
        return;
    auto params = params_for(1000);
    params.follow_player = true;
    params.area_radius = 200;
    params.centre_x = params.centre_z = 10000;
    auto flow = game::TrafficFlow::create(*net.lanes, params, kModels, kFactors,
                                          4, std::nullopt);
    CHECK(flow);
    if (!flow)
        return;
    CHECK(flow->active_count() == 0);
    game::TrafficObstacle player;
    for (int i = 0; i < 8; ++i)
        flow->step(1.0 / 90, player);
    CHECK(flow->active_count() == 4);
    player.position = {10000, 0, 10000};
    flow->step(1.0 / 90, player);
    CHECK(flow->active_count() == 0);
    player.position = {1000, 0, 1000};
    for (int i = 0; i < 8; ++i)
        flow->step(1.0 / 90, player);
    CHECK(flow->active_count() == 4);
}

void test_cost() {
    const auto net = build(3000);
    if (!net.lanes)
        return;
    auto flow = game::TrafficFlow::create(*net.lanes, params_for(3000), kModels,
                                          kFactors, 200, std::nullopt);
    CHECK(flow.has_value());
    if (!flow)
        return;
    std::vector<double> us;
    for (int step = 0; step < 900; ++step) {
        const auto start = std::chrono::steady_clock::now();
        flow->step(1.0 / 90.0, std::nullopt);
        us.push_back(std::chrono::duration<double, std::micro>(
                         std::chrono::steady_clock::now() - start)
                         .count());
    }
    std::ranges::sort(us);
    std::printf("200 cars: step p50 %.1f us, p99 %.1f us, max %.1f us "
                "(measure, not a criterion)\n",
                us[us.size() / 2], us[us.size() * 99 / 100], us.back());
    CHECK(flow->active_count() > 150);
}

} // namespace

int main() {
    test_population_and_steps();
    test_player_obstacle();
    test_determinism();
    test_refusals();
    test_streaming_area();
    test_cost();
    std::printf("traffic_flow: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
