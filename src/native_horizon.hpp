#pragma once
#include "tdur/render/d3d12/mesh_viewer.hpp"
#include <cmath>
#include <vector>

namespace tdur::client {
namespace d3d12 = tdur::render::d3d12;
inline void append_horizon(std::vector<d3d12::MeshVertex>& vertices,
                           std::vector<uint32_t>& indices) {
    const auto base = uint32_t(vertices.size());
    for (auto p : std::array<std::array<float, 3>, 7>{{{-1, -1, 0},
                                                       {-1, 3, 0},
                                                       {3, -1, 0},
                                                       {-9000, 0, -9000},
                                                       {9000, 0, -9000},
                                                       {9000, 0, 9000},
                                                       {-9000, 0, 9000}}})
        vertices.push_back({p, {1, 1, 1, 1}});
    for (uint32_t i : {0u, 1u, 2u, 3u, 4u, 5u, 3u, 5u, 6u})
        indices.push_back(base + i);
    for (float z : {-1.f, 1.f})
        for (float x : {-1.f, 1.f})
            vertices.push_back(
                {{x, 0, z}, {1, 1, 1, 1}, {(x + 1) * .5f, (z + 1) * .5f}});
    for (uint32_t i : {7u, 8u, 9u, 9u, 8u, 10u})
        indices.push_back(base + i);
}
inline void draw_horizon(std::vector<d3d12::MeshDraw>& draws, uint32_t first,
                         const std::array<float, 16>& vp, double x, double z) {
    d3d12::MeshDraw sky{first, 3};
    sky.surface = d3d12::MeshSurface::sky;
    sky.transform = {};
    for (int i = 0; i < 3; ++i) {
        float norm2 = 0;
        for (int j = 0; j < 3; ++j)
            norm2 += vp[j * 4 + i] * vp[j * 4 + i];
        for (int j = 0; j < 3; ++j)
            sky.transform[(i == 2 ? 3 : i) * 4 + j] = vp[j * 4 + i] / norm2;
    }
    sky.transform[15] = 1;
    draws.push_back(sky);
    // Mean sea level is a visual approximation. No new collision surface.
    // Recenter only in whole periods of the analytic wave field.
    d3d12::MeshDraw sea{first + 3, 6};
    sea.surface = d3d12::MeshSurface::water;
    sea.transform = vp;
    for (int j = 0; j < 4; ++j)
        sea.transform[12 + j] =
            float(std::round(x / 512) * 512 * vp[j] +
                  std::round(z / 512) * 512 * vp[8 + j] + vp[12 + j]);
    draws.push_back(sea);
}
} // namespace tdur::client
