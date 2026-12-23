#pragma once
#include "tdur/assets/static_shapes.hpp"
#include "tdur/game/chase_camera.hpp"
#include "tdur/physics/drive_vehicle.hpp"
#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <vector>

namespace tdur::world {
struct Bumper {
    physics::Vector3 centre{};
    double radius{};
};
struct Impact {
    physics::Vector3 normal{};
    double depth{};
};
enum class Source { sector, road, spot, instance, traffic };
struct Hit {
    Impact impact;
    Source source{};
    physics::Vector3 velocity{};
};
template <class Ground>
game::CameraPose clear_camera(const game::CameraVector& p, game::CameraPose c,
                              const Ground& ground) {

    const double dx = c.eye[0] - p[0], dz = c.eye[2] - p[2];
    const double length = std::hypot(dx, dz);
    if (length < 2.1)
        return c;
    // March outwards from just above the roof. Raise the eye when the
    // shortened boom would put it in the body.
    const auto eye = [&](double d) {
        auto y = std::lerp(p[1] + 1.65, c.eye[1], d / length);
        return game::CameraVector{p[0] + dx * d / length, y,
                                  p[2] + dz * d / length};
    };
    for (double dist = 0.15; dist < length + 0.15; dist += 0.15) {
        world::Hit hit;
        ground.contact({eye(std::min(dist, length)), 0.24}, hit);
        if (!hit.impact.depth)
            continue;
        c.eye = eye(std::max(0., dist - 0.3));
        c.target = {p[0] - 0.9 * dx / length, p[1] + 0.55,
                    p[2] - 0.9 * dz / length};
        break;
    }
    return c;
}

// Static pages have their own bounded, local broad phase. No global
// acceleration structure to rebuild at a sector crossing.
class ContactField {
  public:
    void add(const assets::StaticShape& shape, const assets::Placement& pose,
             Source source);
    void surface(double x, double z, double ceiling,
                 std::optional<physics::GroundContact>& top) const;
    void contact(Bumper ball, Hit& best) const;
    size_t size() const { return pieces_.size(); }
    size_t count(Source source) const;
    static Impact against(Bumper ball, const assets::StaticShape& solid);

    struct Piece {
        assets::StaticShape shape;
        Source source;
    };
    std::span<const Piece> pieces() const { return pieces_; }

  private:
    std::vector<Piece> pieces_;
    std::map<std::pair<int, int>, std::vector<size_t>> grid_;
    size_t entries_{};
};
} // namespace tdur::world
