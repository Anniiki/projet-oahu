#include "tdur/world/contact_field.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
namespace tdur::world {
namespace {
using P = assets::Point3;
using S = assets::StaticShape;
using V = physics::Vector3;
P sub(P a, P b) {
    for (int i = 0; i < 3; i++)
        a[i] -= b[i];
    return a;
}
P plus(P a, P b) {
    for (int i = 0; i < 3; i++)
        a[i] += b[i];
    return a;
}
P scale(P a, float s) {
    for (auto& x : a)
        x *= s;
    return a;
}
float dot(P a, P b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
float size_of(P a) { return std::sqrt(dot(a, a)); }
P cross(P a, P b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
            a[0] * b[1] - a[1] * b[0]};
}
V widen(P p) { return {p[0], p[1], p[2]}; }
P nearest(P a, P b, P p) {
    auto d = sub(b, a);
    float t = dot(d, d);
    return t > 0
               ? plus(a, scale(d, std::clamp(dot(sub(p, a), d) / t, 0.f, 1.f)))
               : a;
}
bool inside(const S& s, P p, P n) {
    return dot(cross(sub(s.b, s.a), sub(p, s.a)), n) >= -1e-4f &&
           dot(cross(sub(s.c, s.b), sub(p, s.b)), n) >= -1e-4f &&
           dot(cross(sub(s.a, s.c), sub(p, s.c)), n) >= -1e-4f;
}
int cell(double x) { return int(std::floor(x / 16)); }
} // namespace
void ContactField::add(const S& local, const assets::Placement& pose,
                       Source source) {
    auto s = local;
    P lo{}, hi{};
    if (s.kind == S::Kind::box) {
        s.centre = pose.point(s.centre);
        s.a = pose.vector(s.a);
        s.b = pose.vector(s.b);
        s.c = pose.vector(s.c);
        for (int i = 0; i < 3; i++) {
            const float extent =
                std::abs(s.a[i]) + std::abs(s.b[i]) + std::abs(s.c[i]);
            lo[i] = s.centre[i] - extent;
            hi[i] = s.centre[i] + extent;
        }
    } else {
        s.a = pose.point(s.a);
        s.b = pose.point(s.b);
        s.c = s.kind == S::Kind::triangle ? pose.point(s.c) : s.a;
        s.radius *=
            std::max({size_of(pose.x), size_of(pose.y), size_of(pose.z)});
        for (int i = 0; i < 3; i++) {
            lo[i] = std::min({s.a[i], s.b[i], s.c[i]}) - s.radius;
            hi[i] = std::max({s.a[i], s.b[i], s.c[i]}) + s.radius;
        }
    }
    for (int i = 0; i < 3; ++i)
        if (!(lo[i] > -200000 && hi[i] < 200000 && hi[i] - lo[i] < 2048))
            throw std::runtime_error("invalid collision bounds");
    const int x0 = cell(lo[0] - 2), x1 = cell(hi[0] + 2), z0 = cell(lo[2] - 2),
              z1 = cell(hi[2] + 2);
    entries_ += size_t(x1 - x0 + 1) * (z1 - z0 + 1);
    if (entries_ > 2000000 || pieces_.size() >= 250000)
        throw std::runtime_error("sector contact capacity");
    for (int x = x0; x <= x1; ++x)
        for (int z = z0; z <= z1; ++z)
            grid_[{x, z}].push_back(pieces_.size());
    pieces_.push_back({s, source});
}
size_t ContactField::count(Source source) const {
    return std::ranges::count(pieces_, source, &Piece::source);
}
void ContactField::surface(double x, double z, double ceiling,
                           std::optional<physics::GroundContact>& top) const {
    if (!(std::abs(x) < 200000 && std::abs(z) < 200000))
        return;
    auto it = grid_.find({cell(x), cell(z)});
    if (it == grid_.end())
        return;
    for (auto i : it->second) {
        const auto& s = pieces_[i].shape;
        if (s.kind != S::Kind::triangle)
            continue;
        auto n = cross(sub(s.b, s.a), sub(s.c, s.a));
        const float len = size_of(n);
        if (len < 0.00001f || n[1] < 0.65f * len)
            continue;
        const double y =
            s.a[1] - ((x - s.a[0]) * n[0] + (z - s.a[2]) * n[2]) / n[1];
        if (y > ceiling || (top && y <= top->height))
            continue;
        n = scale(n, 1 / len);
        if (inside(s, {float(x), float(y), float(z)}, n))
            top = physics::GroundContact{y, widen(n)};
    }
}
Impact ContactField::against(Bumper ball, const S& s) {
    P p{float(ball.centre[0]), float(ball.centre[1]), float(ball.centre[2])};
    P near_point{};
    double radius = ball.radius;
    if (s.kind == S::Kind::box) {
        const auto delta = sub(p, s.centre);
        near_point = s.centre;
        float gap = 1e9f;
        P outward{};
        for (auto axis : {s.a, s.b, s.c}) {
            float len = size_of(axis);
            if (len < 1e-6f)
                return {};
            axis = scale(axis, 1 / len);
            float a = dot(delta, axis);
            if (std::abs(a) > len + radius)
                return {};
            near_point =
                plus(near_point, scale(axis, std::clamp(a, -len, len)));
            if (len - std::abs(a) < gap) {
                gap = len - std::abs(a);
                outward = scale(axis, a < 0 ? -1.f : 1.f);
            }
        }
        if (gap >= 0)
            return {widen(outward), radius + gap};
    } else if (s.kind == S::Kind::capsule) {
        near_point = nearest(s.a, s.b, p);
        radius += s.radius;
    } else {
        auto n = cross(sub(s.b, s.a), sub(s.c, s.a));
        float len = size_of(n);
        if (len < 1e-5f || n[1] >= 0.65f * len)
            return {};
        n = scale(n, 1 / len);
        auto dist = dot(sub(p, s.a), n);
        if (std::abs(dist) > radius)
            return {};
        near_point = sub(p, scale(n, dist));
        if (!inside(s, near_point, n)) {
            near_point = nearest(s.a, s.b, p);
            for (auto q : {nearest(s.b, s.c, p), nearest(s.c, s.a, p)})
                if (size_of(sub(p, q)) < size_of(sub(p, near_point)))
                    near_point = q;
        }
        if (size_of(sub(p, near_point)) < 1e-5f)
            return {widen(n), radius};
    }
    const auto delta = sub(p, near_point);
    float distance = size_of(delta);
    if (distance >= radius)
        return {};
    return {distance < 1e-6f ? V{1, 0, 0} : widen(scale(delta, 1 / distance)),
            radius - distance};
}
void ContactField::contact(Bumper ball, Hit& best) const {
    double x = ball.centre[0], z = ball.centre[2];
    if (!(std::abs(x) < 200000 && std::abs(z) < 200000))
        return;
    auto it = grid_.find({cell(x), cell(z)});
    if (it == grid_.end())
        return;
    for (auto i : it->second) {
        auto hit = against(ball, pieces_[i].shape);
        if (hit.depth > best.impact.depth)
            best = {hit, pieces_[i].source, {}};
    }
}
} // namespace tdur::world
