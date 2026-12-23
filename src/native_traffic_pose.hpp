#pragma once
#include "tdur/game/traffic_flow.hpp"
#include <cmath>

namespace tdur::client {
// Model matrix of a traffic car (inspection policy): the model is
// taken to face +Z like the TT, its +X is the left of the travel direction
// in the game frame (left of (dx, dz) is (dz, -dx)), its lowest vertex is
// put on the lane height and the middle of its length on the car's place.
inline std::array<float, 16> TrafficMatrix(const game::TrafficPose& pose,
                                           float low_y, float middle_z) {
    auto f = pose.forward;
    double h = std::hypot(f[0], f[2]);
    if (h < 1e-9) {
        f = {0, 0, 1};
        h = 1;
    }
    const std::array<double, 3> l{f[2] / h, 0, -f[0] / h};
    std::array<double, 3> u{f[1] * l[2] - f[2] * l[1],
                            f[2] * l[0] - f[0] * l[2],
                            f[0] * l[1] - f[1] * l[0]};
    const double n = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    for (auto& value : u)
        value /= n > 1e-9 ? n : 1.0;
    std::array<double, 3> p{};
    for (std::size_t k = 0; k < 3; ++k)
        p[k] =
            pose.position[k] - double(low_y) * u[k] - double(middle_z) * f[k];
    return {float(l[0]), float(l[1]), float(l[2]), 0,
            float(u[0]), float(u[1]), float(u[2]), 0,
            float(f[0]), float(f[1]), float(f[2]), 0,
            float(p[0]), float(p[1]), float(p[2]), 1};
}

} // namespace tdur::client
