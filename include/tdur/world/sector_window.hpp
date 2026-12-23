#pragma once
#include "tdur/world/world_zone.hpp"
#include <algorithm>
#include <cmath>
#include <compare>

namespace tdur::world {
// Client policy. The grid step and odd-row half offset are those of 705190.
// Cheap scheduling keys only. The worker resolves every new key with 705190.
struct SectorKey {
    int row{}, column{};
    auto operator<=>(const SectorKey&) const = default;
    SectorCoordinate coordinate() const {
        return {column / 8, row / 8, column % 8, row % 8};
    }
    double x() const { return column * 768.0 + (row % 2) * 384.0; }
    double z() const { return row * 768.0; }
    double distance(double px, double pz) const {
        return std::hypot(px - std::clamp(px, x(), x() + 768),
                          pz - std::clamp(pz, z(), z() + 768));
    }
};

// Streaming-only policy: glue sub-metre authoring offsets to the
// unshifted 705190 lattice. Do not silently flatten arbitrary transforms.
inline bool grid_aligned(const std::array<float, 16>& m) {
    for (std::size_t i = 0; i < m.size(); ++i) {
        const float tolerance = i >= 12 && i <= 14 ? 0.17f : 1e-15f;
        if (!std::isfinite(m[i]) ||
            std::abs(m[i] - (i % 5 == 0 ? 1.f : 0.f)) > tolerance)
            return false;
    }
    return true;
}

struct SectorRequest {
    SectorKey key;
    double distance{};
    double priority{};
};

inline std::vector<SectorRequest> sector_window(double x, double z, double vx,
                                                double vz, double radius) {
    std::vector<SectorRequest> result;
    if (!std::isfinite(x) || !std::isfinite(z) || !std::isfinite(vx) ||
        !std::isfinite(vz) || !(radius >= 100 && radius <= 4000) ||
        std::abs(x) > 100000 || std::abs(z) > 100000)
        return result;
    const auto speed = std::hypot(vx, vz);
    const auto lead = std::min(384.0, speed * 5);
    const auto reach = radius + 256 + lead;
    const auto dt = lead / std::max(1.0, speed);
    const int first = std::max(0, int(std::floor((z - reach) / 768)));
    const int last = std::min(71, int(std::floor((z + reach) / 768)));
    for (int row = first; row <= last; ++row) {
        const double left = x - (row % 2) * 384;
        const int start = std::max(0, int(std::floor((left - reach) / 768)));
        const int end = std::min(87, int(std::floor((left + reach) / 768)));
        for (int col = start; col <= end; ++col) {
            const SectorKey k{row, col};
            const double d = k.distance(x, z);
            if (d > reach)
                continue;
            const auto future = k.distance(x + vx * dt, z + vz * dt);
            if (std::min(d, future) > radius + 256)
                continue;
            result.push_back(
                {k, d, d <= radius ? d : radius + 1 + std::min(d, future)});
        }
    }
    std::ranges::stable_sort(result, {}, &SectorRequest::priority);
    return result;
}
} // namespace tdur::world
