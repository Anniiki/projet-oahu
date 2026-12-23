#pragma once
#include "tdur/render/d3d12/mesh_viewer.hpp"
#include "tdur/world/terrain_field.hpp"
#include "tdur/world/world_zone.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace tdur::client {
namespace d3d12 = tdur::render::d3d12;
using SunMatrix = std::array<float, 16>;

inline void local_light(d3d12::MeshDraw& draw, const SunMatrix& model) {
    const auto& s = d3d12::LocalSun;
    std::array<float, 3> light{};
    for (int k = 0; k < 3; ++k)
        light[k] = model[k * 4] * s[0] + model[k * 4 + 1] * s[1] +
                   model[k * 4 + 2] * s[2];
    if (std::hypot(light[0], light[1], light[2]) > .0001f)
        draw.sun = light;
}

// Project the middle of the body on the contact tangent. A second,
// broader lobe models the height of the roof, with no simulation effect.
inline void cast_vehicle(std::vector<d3d12::MeshDraw>& draws, uint32_t first,
                         const SunMatrix& body, const SunMatrix& vp,
                         float half_width, float half_length, float height) {
    for (bool roof : {true, false}) {
        auto shape = body;
        auto& s = d3d12::LocalSun;
        const float h = roof ? height * .62f : 0;
        shape[12] -= h * s[0] / s[1];
        shape[14] -= h * s[2] / s[1];
        for (int i = 0; i < 3; ++i) {
            shape[i] *= half_width * (roof ? 1.12f : 1.04f);
            shape[8 + i] *= half_length * (roof ? 1.02f : 1.10f);
        }
        shape[13] += .035f;
        const float ny = body[10] * body[0] - body[8] * body[2];
        if (std::abs(ny) > .3f)
            shape[13] -= (shape[14] - body[14]) *
                         (body[1] * body[8] - body[9] * body[0]) / ny;
        d3d12::MeshDraw draw{first, 6};
        draw.surface = d3d12::MeshSurface::shadow;
        draw.transform = {};
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++)
                for (int k = 0; k < 4; k++)
                    draw.transform[4 * i + j] +=
                        shape[4 * i + k] * vp[k * 4 + j];
        draws.push_back(draw);
    }
}

// One texel per metre. Project onto the joined terrain under the
// vertices. The screen shader fades this approximation in the distance.
class GroundShade {
    static constexpr int side = 768;
    struct Point {
        float x, z, h;
    };
    std::vector<std::byte> bytes_ = std::vector<std::byte>(side * side * 4);
    size_t budget_ = 8000000;
    bool limited_ = false;
    static float edge(Point a, Point b, Point p) {
        return (b.x - a.x) * (p.z - a.z) - (b.z - a.z) * (p.x - a.x);
    }
    void triangle(Point a, Point b, Point c, std::byte opacity) {
        if (std::max({a.h, b.h, c.h}) < .4f)
            return;
        auto bound = [](float v) {
            return int(std::clamp(v, 0.f, float(side - 1)));
        };
        const int right = bound(std::max({a.x, b.x, c.x})),
                  bottom = bound(std::max({a.z, b.z, c.z}));
        const int left = bound(std::min({a.x, b.x, c.x})),
                  top = bound(std::min({a.z, b.z, c.z}));
        const float area = edge(a, b, c);
        if (std::abs(area) < .001f)
            return;
        const auto cost = size_t(right - left + 1) * size_t(bottom - top + 1);
        if (cost > budget_) {
            limited_ = true;
            return;
        }
        budget_ -= cost;
        for (int y = top; y <= bottom; ++y)
            for (int x = left; x <= right; ++x) {
                Point p{float(x) + .5f, float(y) + .5f, 0};
                if (edge(a, b, p) * area >= 0 && edge(b, c, p) * area >= 0 &&
                    edge(c, a, p) * area >= 0) {
                    auto& v = bytes_[size_t(y * side + x) * 4];
                    v = std::max(v, opacity);
                }
            }
    }

  public:
    bool limited() const { return limited_; }
    d3d12::MeshTextureLevel level() const { return {side, side, bytes_}; }
    void project(const world::TerrainField& ground, std::array<float, 3> origin,
                 std::span<const d3d12::MeshVertex> vertices,
                 std::span<const uint32_t> indices, const SunMatrix& matrix,
                 bool solid) {
        if (limited_)
            return;
        if (indices.size() % 3)
            throw std::invalid_argument("Incomplete shadow triangle");
        auto point = [&](uint32_t index) {
            if (index >= vertices.size())
                throw std::invalid_argument("Invalid shadow index");
            const auto& v = vertices[index].position;
            auto coord = [&](int k) {
                return v[0] * matrix[k] + v[1] * matrix[k + 4] +
                       v[2] * matrix[k + 8] + matrix[k + 12];
            };
            const float x = coord(0), z = coord(2);
            if (!std::isfinite(x) || !std::isfinite(z) ||
                !std::isfinite(coord(1)))
                return Point{0, 0, -1};
            const auto g = ground.sample(x, z);
            if (!g)
                return Point{0, 0, -1};
            const float h = std::clamp(coord(1) - g->height, 0.f, 60.f);
            const auto& s = d3d12::LocalSun;
            return Point{x - origin[0] - h * s[0] / s[1],
                         z - origin[2] - h * s[2] / s[1], h};
        };
        for (size_t i = 0; i + 2 < indices.size() && !limited_; i += 3) {
            const auto a = point(indices[i]), b = point(indices[i + 1]),
                       c = point(indices[i + 2]);
            if (std::min({a.h, b.h, c.h}) >= 0)
                triangle(a, b, c, solid ? std::byte{235} : std::byte{143});
        }
    }
};
} // namespace tdur::client
