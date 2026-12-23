#include "tdur/game/traffic_flow.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <new>
#include <utility>

namespace tdur::game {
namespace {

double horizontal_distance(const std::array<double, 3>& a, double x, double z) {
    return std::hypot(a[0] - x, a[2] - z);
}

} // namespace

std::size_t wanted_traffic_count(double per_lane_km, double lane_length_m,
                                 std::size_t cap) noexcept {
    if (!(per_lane_km > 0) || !(lane_length_m > 0))
        return 0;
    const double wanted = std::round(per_lane_km * lane_length_m / 1000.0);
    if (!(wanted < double(cap)))
        return cap;
    return std::size_t(wanted);
}

std::uint64_t TrafficFlow::next_random() {
    // splitmix64: a fixed, documented generator of this project.
    std::uint64_t z = (rng_ += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27U)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31U);
}

double TrafficFlow::uniform() {
    return double(next_random() >> 11U) * (1.0 / 9007199254740992.0);
}

std::expected<TrafficFlow, std::string>
TrafficFlow::create(const world::TrafficLanes& lanes,
                    const TrafficFlowParams& params,
                    std::span<const TrafficModelChoice> models,
                    std::span<const std::array<double, 2>> speed_factors,
                    std::size_t count, std::optional<TrafficObstacle> player) {
    try {
        if (models.empty())
            return std::unexpected("No traffic model to draw");
        double model_total = 0;
        for (const auto& model : models) {
            if (!(model.frequency >= 0) || !(model.length > 0.5) ||
                !(model.length < 40))
                return std::unexpected("Invalid traffic model choice");
            model_total += model.frequency;
        }
        if (!(model_total > 0))
            return std::unexpected("Every traffic model has a zero weight");
        for (const auto& factor : speed_factors)
            if (!(factor[0] > 0) || !(factor[0] < 5) || !(factor[1] >= 0))
                return std::unexpected("Invalid speed factor");
        if (!(params.base_speed > 0) || !(params.max_acceleration > 0) ||
            !(params.comfort_deceleration > 0) ||
            !(params.max_deceleration > 0) || !(params.time_headway >= 0) ||
            !(params.minimum_gap >= 0) || !(params.lateral_acceleration > 0) ||
            !(params.area_radius > 0))
            return std::unexpected("Invalid traffic parameters");
        TrafficFlow flow(lanes, params);
        flow.models_.assign(models.begin(), models.end());
        flow.factors_.assign(speed_factors.begin(), speed_factors.end());
        for (std::uint32_t i = 0; i < lanes.paths().size(); ++i) {
            const auto& path = lanes.paths()[i];
            if (path.kind != world::TrafficPath::Kind::road_lane ||
                path.length() < 1.0)
                continue;
            const auto& p = path.points.front();
            Bounds b{p[0], p[0], p[2], p[2]};
            for (const auto& point : path.points) {
                b.left = std::min(b.left, point[0]);
                b.right = std::max(b.right, point[0]);
                b.near_z = std::min(b.near_z, point[2]);
                b.far_z = std::max(b.far_z, point[2]);
            }
            flow.bounds_.emplace_back(i, b);
        }
        if (flow.bounds_.empty())
            return std::unexpected("No road lane in the traffic area");
        flow.index_lanes();
        flow.on_path_.resize(lanes.paths().size());
        flow.cars_.resize(count);
        for (auto& car : flow.cars_) {
            if (flow.spawn(car, player))
                flow.on_path_[car.path].push_back(
                    std::uint32_t(&car - flow.cars_.data()));
        }
        return flow;
    } catch (const std::bad_alloc&) {
        return std::unexpected("Insufficient memory for the traffic");
    }
}

// Keep the full graph and the current cars. Rebuild only the weighted
// spawn list when the player has consumed the 128 m safety margin.
void TrafficFlow::index_lanes() {
    indexed_x_ = params_.centre_x;
    indexed_z_ = params_.centre_z;
    const auto r = params_.area_radius + 128;
    road_lanes_.clear();
    lane_weights_.clear();
    double total = 0;
    for (const auto& [i, b] : bounds_) {
        if (params_.follow_player &&
            (b.right < indexed_x_ - r || b.left > indexed_x_ + r ||
             b.far_z < indexed_z_ - r || b.near_z > indexed_z_ + r))
            continue;
        total += lanes_->paths()[i].length();
        road_lanes_.push_back(i);
        lane_weights_.push_back(total);
    }
}

bool TrafficFlow::spawn(TrafficCar& car,
                        const std::optional<TrafficObstacle>& player) {
    car.active = false;
    if (road_lanes_.empty())
        return false;
    for (int attempt = 0; attempt < 64; ++attempt) {
        const double pick = uniform() * lane_weights_.back();
        const auto it =
            std::upper_bound(lane_weights_.begin(), lane_weights_.end(), pick);
        const auto index = std::size_t(
            std::min<std::ptrdiff_t>(it - lane_weights_.begin(),
                                     std::ptrdiff_t(road_lanes_.size()) - 1));
        const auto path = road_lanes_[index];
        const auto& p = lanes_->paths()[path];
        const double s = uniform() * p.length();
        const auto at = lanes_->sample(path, s).position;
        if (horizontal_distance(at, params_.centre_x, params_.centre_z) >
            params_.area_radius)
            continue;
        if (player &&
            horizontal_distance(at, player->position[0], player->position[2]) <
                params_.player_clearance)
            continue;
        bool free = true;
        for (const auto other : on_path_[path]) {
            const auto& o = cars_[other];
            if (&o != &car && o.active &&
                std::abs(o.s - s) < params_.spawn_gap) {
                free = false;
                break;
            }
        }
        if (!free)
            continue;
        // Model and desired speed drawn by weight (policy).
        double model_total = 0;
        for (const auto& m : models_)
            model_total += m.frequency;
        double wanted = uniform() * model_total, sum = 0;
        car.model = std::uint32_t(models_.size() - 1);
        for (std::uint32_t m = 0; m < models_.size(); ++m) {
            sum += models_[m].frequency;
            if (models_[m].frequency > 0 && wanted < sum) {
                car.model = m;
                break;
            }
        }
        car.length = models_[car.model].length;
        double factor = 1.0;
        double factor_total = 0;
        for (const auto& f : factors_)
            factor_total += f[1];
        if (factor_total > 0) {
            double u = uniform() * factor_total, acc = 0;
            for (const auto& f : factors_) {
                acc += f[1];
                if (f[1] > 0 && u < acc) {
                    factor = f[0];
                    break;
                }
            }
        }
        car.desired_speed = params_.base_speed * factor;
        car.speed = car.desired_speed * 0.5;
        car.path = path;
        car.s = s;
        car.next.reset();
        car.active = true;
        choose_next(car);
        return true;
    }
    ++stats_.spawn_failures;
    return false;
}

void TrafficFlow::choose_next(TrafficCar& car) {
    const auto& next = lanes_->paths()[car.path].next;
    if (next.empty()) {
        car.next.reset();
        return;
    }
    const auto i = std::size_t(uniform() * double(next.size()));
    car.next = next[std::min(i, next.size() - 1)];
}

double TrafficFlow::curve_speed(const TrafficCar& car) const {
    // Direction change over the look-ahead, on this path and the next one.
    const auto& path = lanes_->paths()[car.path];
    const auto here = lanes_->sample(car.path, car.s).direction;
    double ahead_s = car.s + params_.curve_lookahead;
    std::uint32_t ahead_path = car.path;
    if (ahead_s > path.length() && car.next) {
        ahead_s -= path.length();
        ahead_path = *car.next;
    }
    const auto ahead = lanes_->sample(ahead_path, ahead_s).direction;
    const double n1 = std::hypot(here[0], here[2]);
    const double n2 = std::hypot(ahead[0], ahead[2]);
    if (n1 <= 1e-9 || n2 <= 1e-9)
        return std::numeric_limits<double>::infinity();
    const double dot = std::clamp(
        (here[0] * ahead[0] + here[2] * ahead[2]) / (n1 * n2), -1.0, 1.0);
    const double angle = std::acos(dot);
    if (angle < 1e-4)
        return std::numeric_limits<double>::infinity();
    const double radius = params_.curve_lookahead / angle;
    return std::sqrt(params_.lateral_acceleration * radius);
}

void TrafficFlow::step(double dt, std::optional<TrafficObstacle> player) {
    if (!(dt > 0))
        return;
    ++stats_.steps;
    if (params_.follow_player && player) {
        params_.centre_x = player->position[0];
        params_.centre_z = player->position[2];
        if (std::abs(params_.centre_x - indexed_x_) >= 128 ||
            std::abs(params_.centre_z - indexed_z_) >= 128)
            index_lanes();
    }
    for (std::size_t i = 0; i < cars_.size(); ++i) {
        if (!cars_[i].active)
            continue;
        auto& list = on_path_[cars_[i].path];
        if (list.size() < 2 || *std::ranges::min_element(list) != i)
            continue;
        std::ranges::sort(list, [&](std::uint32_t a, std::uint32_t b) {
            return cars_[a].s < cars_[b].s ||
                   (cars_[a].s == cars_[b].s && a < b);
        });
    }
    // Accelerations from the state at the start of the step.
    accel_.assign(cars_.size(), 0.0);
    auto& accel = accel_;
    for (std::size_t i = 0; i < cars_.size(); ++i) {
        const auto& car = cars_[i];
        if (!car.active)
            continue;
        const auto& path = lanes_->paths()[car.path];
        double gap = std::numeric_limits<double>::infinity();
        double leader_speed = 0;
        bool by_player = false;
        const auto& same = on_path_[car.path];
        const auto me = std::ranges::find(same, std::uint32_t(i));
        if (me != same.end() && me + 1 != same.end()) {
            const auto& leader = cars_[*(me + 1)];
            gap = leader.s - car.s - (leader.length + car.length) / 2;
            leader_speed = leader.speed;
        } else if (car.next && !on_path_[*car.next].empty()) {
            const auto& leader = cars_[on_path_[*car.next].front()];
            gap = path.length() - car.s + leader.s -
                  (leader.length + car.length) / 2;
            leader_speed = leader.speed;
        }
        if (player) {
            const auto here = lanes_->sample(car.path, car.s);
            const double dx = player->position[0] - here.position[0];
            const double dz = player->position[2] - here.position[2];
            const double h = std::hypot(here.direction[0], here.direction[2]);
            if (h > 1e-9) {
                const double fx = here.direction[0] / h,
                             fz = here.direction[2] / h;
                const double along = dx * fx + dz * fz;
                const double across = std::abs(dx * fz - dz * fx);
                if (along > 0 && along < 80 && across < 2.5) {
                    const double g =
                        along - player->half_length - car.length / 2;
                    if (g < gap) {
                        gap = g;
                        leader_speed =
                            std::max(0.0, player->velocity[0] * fx +
                                              player->velocity[2] * fz);
                        by_player = true;
                    }
                }
            }
        }
        const double desired =
            std::max(0.5, std::min(car.desired_speed, curve_speed(car)));
        const double v = car.speed;
        double a = params_.max_acceleration * (1 - std::pow(v / desired, 4.0));
        if (std::isfinite(gap)) {
            const double interaction =
                params_.minimum_gap +
                std::max(0.0,
                         v * params_.time_headway +
                             v * (v - leader_speed) /
                                 (2 * std::sqrt(params_.max_acceleration *
                                                params_.comfort_deceleration)));
            const double g = std::max(gap, 0.1);
            a -= params_.max_acceleration * (interaction / g) *
                 (interaction / g);
            if (interaction > gap * 0.5) {
                if (by_player)
                    ++stats_.player_steps;
                else
                    ++stats_.following_steps;
            }
        }
        accel[i] =
            std::clamp(a, -params_.max_deceleration, params_.max_acceleration);
    }
    for (std::size_t i = 0; i < cars_.size(); ++i) {
        auto& car = cars_[i];
        if (!car.active) {
            if (spawn(car, player))
                on_path_[car.path].push_back(std::uint32_t(i));
            continue;
        }
        car.speed = std::max(0.0, car.speed + accel[i] * dt);
        car.s += car.speed * dt;
        bool respawn = false;
        // At most 16 path changes per step: a chain of degenerate paths of
        // zero length ends as a dead end instead of looping.
        int changes = 0;
        while (car.s > lanes_->paths()[car.path].length()) {
            if (!car.next || ++changes > 16) {
                respawn = true;
                ++stats_.respawns_dead_end;
                break;
            }
            car.s -= lanes_->paths()[car.path].length();
            auto& from = on_path_[car.path];
            std::erase(from, std::uint32_t(i));
            car.path = *car.next;
            on_path_[car.path].push_back(std::uint32_t(i));
            ++stats_.path_changes;
            choose_next(car);
        }
        if (!respawn) {
            const auto at = lanes_->sample(car.path, car.s).position;
            if (horizontal_distance(at, params_.centre_x, params_.centre_z) >
                params_.area_radius) {
                respawn = true;
                ++stats_.respawns_area;
            }
        }
        if (respawn) {
            std::erase(on_path_[car.path], std::uint32_t(i));
            if (spawn(car, player))
                on_path_[car.path].push_back(std::uint32_t(i));
        }
    }
}

bool TrafficFlow::place(std::size_t index, std::uint32_t path, double s,
                        double speed) {
    if (index >= cars_.size() || path >= lanes_->paths().size())
        return false;
    const auto& p = lanes_->paths()[path];
    if (p.kind != world::TrafficPath::Kind::road_lane || !(s >= 0) ||
        !(s <= p.length()) || !(speed >= 0) || !std::isfinite(speed))
        return false;
    auto& car = cars_[index];
    if (car.active)
        std::erase(on_path_[car.path], std::uint32_t(index));
    car.path = path;
    car.s = s;
    car.speed = speed;
    car.active = true;
    if (!(car.length > 0)) {
        car.model = 0;
        car.length = models_[0].length;
    }
    if (!(car.desired_speed > 0))
        car.desired_speed = params_.base_speed;
    choose_next(car);
    on_path_[path].push_back(std::uint32_t(index));
    return true;
}

TrafficPose TrafficFlow::pose(std::size_t index) const noexcept {
    TrafficPose result;
    if (index >= cars_.size())
        return result;
    const auto& car = cars_[index];
    result.active = car.active;
    result.model = car.model;
    result.speed = car.speed;
    if (!car.active)
        return result;
    // Position and direction of the path at the car's centre (policy).
    const auto centre = lanes_->sample(car.path, car.s);
    result.position = centre.position;
    result.forward = centre.direction;
    return result;
}

std::size_t TrafficFlow::active_count() const noexcept {
    return std::size_t(std::ranges::count_if(
        cars_, [](const TrafficCar& car) { return car.active; }));
}

} // namespace tdur::game
