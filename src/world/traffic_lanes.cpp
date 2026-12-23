#include "tdur/world/traffic_lanes.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <new>
#include <utility>

namespace tdur::world {
namespace {

using Point = std::array<double, 3>;

double distance(const Point& a, const Point& b) {
    const double x = b[0] - a[0], y = b[1] - a[1], z = b[2] - a[2];
    return std::sqrt(x * x + y * y + z * z);
}

struct CurveSample {
    Point position{};
    std::array<double, 2> right{}; // horizontal right of the curve direction
    std::size_t section{};
};

// Lateral offset and strip height of lane `lane` (0 = rightmost of the
// travel direction) in a profile, or nothing when the profile has no strip
// of that kind. Fewer strips: the last one is taken (policy).
std::optional<std::pair<double, double>>
lane_offset(const assets::RoadProfile& profile, bool forward,
            std::size_t lane) {
    const auto kind = forward ? assets::RoadProfile::forward_lane_kind
                              : assets::RoadProfile::backward_lane_kind;
    std::vector<std::pair<double, double>> strips;
    for (std::size_t i = 0; i + 1 < profile.points.size(); ++i) {
        if (profile.points[i].kind != kind)
            continue;
        strips.push_back(
            {(double(profile.points[i].x) + profile.points[i + 1].x) / 2,
             double(profile.points[i].y)});
    }
    if (strips.empty())
        return std::nullopt;
    // Rightmost first: largest x forward, smallest x backward.
    std::ranges::sort(strips, [&](const auto& a, const auto& b) {
        return forward ? a.first > b.first : a.first < b.first;
    });
    return strips[std::min(lane, strips.size() - 1)];
}

void finish_path(TrafficPath& path) {
    std::vector<Point> points;
    points.reserve(path.points.size());
    for (const auto& p : path.points)
        if (points.empty() || distance(points.back(), p) > 1e-6)
            points.push_back(p);
    if (points.size() == 1)
        points.push_back(points.front());
    path.points = std::move(points);
    path.distance.assign(path.points.size(), 0.0);
    for (std::size_t i = 1; i < path.points.size(); ++i)
        path.distance[i] =
            path.distance[i - 1] + distance(path.points[i - 1], path.points[i]);
}

std::array<double, 3> end_direction(const TrafficPath& path, bool at_end) {
    const auto n = path.points.size();
    const auto& a = at_end ? path.points[n - 2] : path.points[0];
    const auto& b = at_end ? path.points[n - 1] : path.points[1];
    const double d = distance(a, b);
    if (d <= 0)
        return {0, 0, 1};
    return {(b[0] - a[0]) / d, (b[1] - a[1]) / d, (b[2] - a[2]) / d};
}

} // namespace

std::array<double, 2> right_of(double dx, double dz) noexcept {
    return {-dz, dx};
}

std::expected<TrafficLanes, std::string>
TrafficLanes::build(const assets::RoadMapIA& map,
                    const assets::RoadDetailIA& detail,
                    const TrafficLaneOptions& options) {
    try {
        if (!(options.radius > 0) || !(options.sample_step > 0.1) ||
            !std::isfinite(options.centre_x) ||
            !std::isfinite(options.centre_z))
            return std::unexpected("Invalid traffic lane options");
        if (map.roads().size() != detail.roads().size())
            return std::unexpected("Road counts of the two files differ");
        TrafficLanes result;
        std::size_t points_total = 0;
        // Paths starting at a node, by node: (path index).
        std::map<std::uint32_t, std::vector<std::uint32_t>> starting;
        std::vector<std::uint32_t> lane_paths;
        for (const auto& road : map.roads()) {
            const auto& sections = detail.roads()[road.index - 1].sections;
            bool inside = false;
            for (const auto& section : sections)
                for (const auto& p : section.points) {
                    const double dx = p[0] - options.centre_x;
                    const double dz = p[2] - options.centre_z;
                    if (dx * dx + dz * dz <= options.radius * options.radius)
                        inside = true;
                }
            if (!inside)
                continue;
            ++result.roads_;
            // Centre-line samples of every section.
            std::vector<CurveSample> samples;
            for (std::size_t s = 0; s < sections.size(); ++s) {
                const auto& section = sections[s];
                for (std::size_t g = 0; g < section.segment_count(); ++g) {
                    const std::span<const std::array<float, 3>, 4> control(
                        section.points.data() + 3 * g, 4);
                    double polygon = 0;
                    for (std::size_t k = 0; k < 3; ++k) {
                        Point a{control[k][0], control[k][1], control[k][2]};
                        Point b{control[k + 1][0], control[k + 1][1],
                                control[k + 1][2]};
                        polygon += distance(a, b);
                    }
                    const auto steps = std::max<std::size_t>(
                        1,
                        std::size_t(std::ceil(polygon / options.sample_step)));
                    for (std::size_t k = samples.empty() ? 0 : 1; k <= steps;
                         ++k) {
                        const double t = double(k) / double(steps);
                        const auto p = assets::bezier_point(control, t);
                        auto d = assets::bezier_tangent(control, t);
                        double h = std::hypot(d[0], d[2]);
                        if (h <= 1e-9) {
                            // Degenerate tangent: the chord of the segment.
                            d = {double(control[3][0]) - control[0][0], 0,
                                 double(control[3][2]) - control[0][2]};
                            h = std::hypot(d[0], d[2]);
                        }
                        const auto r = h > 1e-9 ? right_of(d[0] / h, d[2] / h)
                                                : std::array<double, 2>{1, 0};
                        samples.push_back({p, r, s});
                    }
                }
            }
            for (const bool forward : {true, false}) {
                const std::size_t lanes =
                    forward ? road.forward_lanes : road.backward_lanes;
                for (std::size_t lane = 0; lane < lanes; ++lane) {
                    TrafficPath path;
                    path.kind = TrafficPath::Kind::road_lane;
                    path.road = road.index;
                    path.forward = forward;
                    path.lane = std::uint8_t(lane);
                    path.end_node = forward ? road.end_node : road.start_node;
                    std::pair<double, double> last{0.0, 0.0};
                    for (const auto& sample : samples) {
                        const auto* profile =
                            map.profile(sections[sample.section].profile);
                        if (profile)
                            if (const auto o =
                                    lane_offset(*profile, forward, lane))
                                last = *o;
                        const auto& c = sample.position;
                        path.points.push_back(
                            {c[0] + last.first * sample.right[0],
                             c[1] + last.second,
                             c[2] + last.first * sample.right[1]});
                    }
                    if (!forward)
                        std::ranges::reverse(path.points);
                    finish_path(path);
                    points_total += path.points.size();
                    if (result.paths_.size() >= options.max_paths ||
                        points_total > options.max_points)
                        return std::unexpected(
                            "Traffic lanes exceed the path or point limit");
                    const auto index = std::uint32_t(result.paths_.size());
                    const auto start =
                        forward ? road.start_node : road.end_node;
                    if (start != 0)
                        starting[start].push_back(index);
                    result.lane_length_ += path.length();
                    lane_paths.push_back(index);
                    result.paths_.push_back(std::move(path));
                    ++result.road_lanes_;
                }
            }
        }
        // Connectors: from every lane end to one lane of every other road
        // leaving the same node (same lane number, clamped). A U-turn on
        // the same road is used only at a dead end.
        for (const auto from : lane_paths) {
            const auto node = result.paths_[from].end_node;
            const auto found = starting.find(node);
            std::vector<std::uint32_t> targets;
            if (node != 0 && found != starting.end()) {
                std::map<std::pair<std::uint32_t, bool>,
                         std::vector<std::uint32_t>>
                    groups;
                for (const auto to : found->second)
                    groups[{result.paths_[to].road, result.paths_[to].forward}]
                        .push_back(to);
                const auto choose = [&](const std::vector<std::uint32_t>& g) {
                    // Same lane number, else the highest one below, else
                    // the lowest of the group.
                    const auto lane = result.paths_[from].lane;
                    std::optional<std::uint32_t> best;
                    std::uint32_t lowest = g.front();
                    for (const auto to : g) {
                        const auto l = result.paths_[to].lane;
                        if (l < result.paths_[lowest].lane)
                            lowest = to;
                        if (l <= lane &&
                            (!best || l > result.paths_[*best].lane))
                            best = to;
                    }
                    return best.value_or(lowest);
                };
                for (const auto& [key, group] : groups)
                    if (key.first != result.paths_[from].road)
                        targets.push_back(choose(group));
                if (targets.empty())
                    for (const auto& [key, group] : groups)
                        targets.push_back(choose(group));
            }
            if (targets.empty()) {
                ++result.dead_ends_;
                continue;
            }
            for (const auto to : targets) {
                const auto& a = result.paths_[from];
                const auto& b = result.paths_[to];
                const auto p0 = a.points.back();
                const auto p1 = b.points.front();
                const auto t0 = end_direction(a, true);
                const auto t1 = end_direction(b, false);
                const double span = std::max(1.0, distance(p0, p1));
                TrafficPath connector;
                connector.kind = TrafficPath::Kind::connector;
                connector.end_node = 0;
                connector.lane = b.lane;
                connector.forward = b.forward;
                const auto steps = std::max<std::size_t>(
                    2, std::size_t(std::ceil(span / options.sample_step)));
                for (std::size_t k = 0; k <= steps; ++k) {
                    const double t = double(k) / double(steps);
                    const double h00 = 2 * t * t * t - 3 * t * t + 1;
                    const double h10 = t * t * t - 2 * t * t + t;
                    const double h01 = -2 * t * t * t + 3 * t * t;
                    const double h11 = t * t * t - t * t;
                    Point q{};
                    for (std::size_t i = 0; i < 3; ++i)
                        q[i] = h00 * p0[i] + h10 * span * t0[i] + h01 * p1[i] +
                               h11 * span * t1[i];
                    connector.points.push_back(q);
                }
                finish_path(connector);
                connector.next.push_back(to);
                points_total += connector.points.size();
                if (result.paths_.size() >= options.max_paths ||
                    points_total > options.max_points)
                    return std::unexpected(
                        "Traffic lanes exceed the path or point limit");
                const auto index = std::uint32_t(result.paths_.size());
                result.paths_.push_back(std::move(connector));
                result.paths_[from].next.push_back(index);
                ++result.connectors_;
            }
        }
        return result;
    } catch (const std::bad_alloc&) {
        return std::unexpected("Insufficient memory for the traffic lanes");
    }
}

TrafficPathSample TrafficLanes::sample(std::uint32_t path,
                                       double s) const noexcept {
    TrafficPathSample result;
    if (path >= paths_.size())
        return result;
    const auto& p = paths_[path];
    const auto n = p.points.size();
    if (n < 2)
        return result;
    s = std::clamp(s, 0.0, p.distance.back());
    const auto it = std::upper_bound(p.distance.begin(), p.distance.end(), s);
    std::size_t i = it == p.distance.end()
                        ? n - 2
                        : std::size_t(std::max<std::ptrdiff_t>(
                              0, (it - p.distance.begin()) - 1));
    i = std::min(i, n - 2);
    const double length = p.distance[i + 1] - p.distance[i];
    const double f = length > 0 ? (s - p.distance[i]) / length : 0.0;
    const auto& a = p.points[i];
    const auto& b = p.points[i + 1];
    for (std::size_t k = 0; k < 3; ++k)
        result.position[k] = a[k] + (b[k] - a[k]) * f;
    const double d = distance(a, b);
    result.direction =
        d > 0 ? std::array<double, 3>{(b[0] - a[0]) / d, (b[1] - a[1]) / d,
                                      (b[2] - a[2]) / d}
              : std::array<double, 3>{0, 0, 1};
    return result;
}

} // namespace tdur::world
