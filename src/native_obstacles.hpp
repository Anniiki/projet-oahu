#pragma once
#include "tdur/render/d3d12/mesh_viewer.hpp"
#include "tdur/world/contact_field.hpp"

namespace tdur::client {
// Until the corresponding visible objects are bound, make solid
// obstacles visible with the same shape as the physics query.
inline void DrawObstacles(const world::ContactField& contacts,
                          const assets::Point3& origin,
                          std::vector<d3d12::MeshVertex>& vertices,
                          std::vector<std::uint32_t>& indices,
                          std::span<const uint8_t> covered = {}) {
    using P = assets::Point3;
    using S = assets::StaticShape;
    using Color = std::array<float, 4>;
    size_t pieceIndex = 0;
    for (const auto& part : contacts.pieces()) {
        const auto index = pieceIndex++;
        if (index < covered.size() && covered[index])
            continue;
        const auto& s = part.shape;
        Color tint = part.source == world::Source::spot
                         ? Color{0.78f, 0.68f, 0.54f, 1}
                         : Color{0.61f, 0.59f, 0.54f, 1};
        if (s.kind == S::Kind::triangle) {
            if (part.source != world::Source::spot)
                continue;
            for (auto p : {s.a, s.b, s.c}) {
                for (int j = 0; j < 3; j++)
                    p[j] -= origin[j];
                indices.push_back(uint32_t(vertices.size()));
                vertices.push_back({p, tint});
            }
            continue;
        }
        const uint32_t base = uint32_t(vertices.size());
        for (int i = 0; i < 8; i++) {
            P p{};
            if (s.kind == S::Kind::capsule) {
                tint = {0.37f, 0.31f, 0.19f, 1};
                p = (i & 2) ? s.a : s.b;
                p[0] += (i & 1) ? s.radius : -s.radius;
                p[2] += (i & 4) ? s.radius : -s.radius;
                p[1] +=
                    ((i & 2) != 0) == (s.a[1] >= s.b[1]) ? s.radius : -s.radius;
            } else {
                for (int j = 0; j < 3; j++)
                    p[j] = s.centre[j] + ((i & 1) ? s.a[j] : -s.a[j]) +
                           ((i & 2) ? s.b[j] : -s.b[j]) +
                           ((i & 4) ? s.c[j] : -s.c[j]);
            }
            for (int j = 0; j < 3; j++)
                p[j] -= origin[j];
            vertices.push_back({p, tint});
        }
        for (unsigned j :
             {0, 1, 3, 0, 3, 2, 4, 6, 7, 4, 7, 5, 0, 4, 5, 0, 5, 1,
              2, 3, 7, 2, 7, 6, 1, 5, 7, 1, 7, 3, 0, 2, 6, 0, 6, 4})
            indices.push_back(base + j);
    }
}
} // namespace tdur::client
