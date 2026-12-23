#include "tdur/world/sector_window.hpp"
#include <cstdio>
#include <limits>
#include <set>
using namespace tdur::world;

int main() {
    int checks = 0, failures = 0;
    const auto check = [&](bool ok) {
        ++checks;
        if (!ok)
            ++failures;
    };
    for (int row = 0; row < 72; ++row) {
        for (int col = 0; col < 88; ++col) {
            SectorKey key{row, col};
            const auto x = key.x() + 384, z = key.z() + 384;
            const auto requests = sector_window(x, z, 70, 0, 320);
            check(!requests.empty() && requests.front().key == key);
            if (col < 87)
                check(std::ranges::any_of(requests, [&](auto r) {
                    return r.key == SectorKey{row, col + 1};
                }));
            if ((row * 88 + col) % 101 == 0) {
                auto location = locate_sector_705190({}, key.coordinate());
                check(location && location->origin()[0] == key.x() &&
                      location->origin()[2] == key.z());
            }
        }
    }
    std::array<float, 16> matrix{1, 0, -3e-17f, 0, 0,      1,      0,     0,
                                 0, 0, 1,       0, 0.161f, -.022f, -.11f, 1};
    check(grid_aligned(matrix));
    matrix[12] = .2f;
    check(!grid_aligned(matrix));
    matrix[12] = 0;
    matrix[2] = .001f;
    check(!grid_aligned(matrix));
    matrix[2] = std::numeric_limits<float>::quiet_NaN();
    check(!grid_aligned(matrix));
    std::set<SectorKey> crossed;
    for (int dir : {1, -1})
        for (int i = 0; i < 200; ++i) {
            double x = 50077.6 + (dir > 0 ? i : 199 - i) * 23;
            double z = 50427.5 + (dir > 0 ? i : 199 - i) * 11;
            const auto all = sector_window(x, z, dir * 46, dir * 22, 1200);
            std::set<SectorKey> keys;
            for (const auto& r : all) {
                check(keys.insert(r.key).second);
                if (r.distance == 0)
                    crossed.insert(r.key);
            }
            check(keys.size() < 40);
            for (double dx : {-4., 4.})
                for (double dz : {-4., 4.})
                    check(std::ranges::any_of(keys, [&](auto k) {
                        return k.distance(x + dx, z + dz) == 0;
                    }));
        }
    check(crossed.size() >= 8);
    check(sector_window(1e30, 0, 0, 0, 100).empty());
    check(sector_window(0, 0, std::numeric_limits<double>::quiet_NaN(), 0, 100)
              .empty());
    check(sector_window(0, 0, 0, 0, 100).size() == 1);
    std::printf("sector window: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
