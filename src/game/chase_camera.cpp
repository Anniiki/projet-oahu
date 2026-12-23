#include "tdur/game/chase_camera.hpp"

#include <algorithm>
#include <cmath>

namespace tdur::game {
namespace {
constexpr double Pi = 3.14159265358979323846;

bool finite(const CameraVector& v) {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}
double wrap(double angle) { return std::remainder(angle, 2 * Pi); }
// Yaw of a direction projected on the horizontal plane.
std::optional<double> yaw_of(const CameraVector& v) {
    if (std::hypot(v[0], v[2]) < 1e-9)
        return std::nullopt;
    return std::atan2(v[0], v[2]);
}
} // namespace

CameraPose blend_camera(const CameraPose& a, const CameraPose& b,
                        double alpha) {
    CameraPose result;
    for (std::size_t i = 0; i < 3; ++i) {
        result.eye[i] = a.eye[i] + (b.eye[i] - a.eye[i]) * alpha;
        result.target[i] = a.target[i] + (b.target[i] - a.target[i]) * alpha;
    }
    return result;
}

std::expected<ChaseCamera, std::string>
ChaseCamera::create(const ChaseCameraConfig& config) {
    for (const auto& rig : config.rigs)
        if (!std::isfinite(rig.distance) || !std::isfinite(rig.height) ||
            !std::isfinite(rig.look_height) || !std::isfinite(rig.look_ahead))
            return std::unexpected("Camera rigs must be finite");
    if (!(config.heading_seconds > 0) || !(config.height_seconds > 0) ||
        !std::isfinite(config.heading_seconds) ||
        !std::isfinite(config.height_seconds) ||
        !std::isfinite(config.clearance) || config.clearance < 0 ||
        !std::isfinite(config.look_max_rad) || config.look_max_rad < 0 ||
        config.look_max_rad > Pi)
        return std::unexpected(
            "Camera time constants must be positive, clearance and look "
            "range finite and non-negative");
    return ChaseCamera(config);
}

void ChaseCamera::cycle_view() noexcept {
    const auto rig_before = config_.rigs[std::size_t(view_)].height;
    view_ =
        ChaseView((std::uint8_t(view_) + 1) % std::uint8_t(ChaseView::count));
    eye_height_ += config_.rigs[std::size_t(view_)].height - rig_before;
}

CameraPose ChaseCamera::compose(const CameraTarget& target,
                                const CameraInput& input,
                                const CameraGround* ground) const {
    const auto& rig = config_.rigs[std::size_t(view_)];
    const double look =
        std::clamp(input.look_horizontal, -1.0, 1.0) * config_.look_max_rad +
        (input.rear_view ? Pi : 0.0);
    CameraPose pose;
    if (view_ == ChaseView::bumper) {
        // Rigidly attached to the body; looking turns about its up axis.
        const auto& f = target.forward;
        const auto& u = target.up;
        const CameraVector r{u[1] * f[2] - u[2] * f[1],
                             u[2] * f[0] - u[0] * f[2],
                             u[0] * f[1] - u[1] * f[0]};
        const double c = std::cos(look), s = std::sin(look);
        // Bumper rig distance is negative: the eye is ahead of the origin.
        for (std::size_t i = 0; i < 3; ++i) {
            pose.eye[i] =
                target.position[i] - f[i] * rig.distance + u[i] * rig.height;
            const double dir = f[i] * c + r[i] * s;
            pose.target[i] = pose.eye[i] + dir * rig.look_ahead +
                             u[i] * (rig.look_height - rig.height);
        }
        return pose;
    }
    const double yaw = heading_ + look;
    const CameraVector dir{std::sin(yaw), 0, std::cos(yaw)};
    const auto& p = target.position;
    pose.eye = {p[0] - dir[0] * rig.distance, eye_height_,
                p[2] - dir[2] * rig.distance};
    pose.target = {p[0] + dir[0] * rig.look_ahead, p[1] + rig.look_height,
                   p[2] + dir[2] * rig.look_ahead};
    if (ground)
        if (const auto h = ground->height(pose.eye[0], pose.eye[2]))
            pose.eye[1] = std::max(pose.eye[1], *h + config_.clearance);
    return pose;
}

void ChaseCamera::reset(const CameraTarget& target,
                        const CameraGround* ground) {
    if (const auto yaw = yaw_of(target.forward))
        heading_ = *yaw;
    eye_height_ = target.position[1] + config_.rigs[std::size_t(view_)].height;
    pose_ = compose(target, {}, ground);
}

std::expected<CameraPose, std::string>
ChaseCamera::step(const CameraTarget& target, const CameraInput& input,
                  double dt, const CameraGround* ground) {
    if (!std::isfinite(dt) || dt <= 0 || dt > 1 || !finite(target.position) ||
        !finite(target.forward) || !finite(target.up) ||
        !std::isfinite(input.look_horizontal))
        return std::unexpected("Camera step needs finite values and dt in "
                               "(0, 1]");
    // Exponential follow: exact composition for any split of dt.
    if (const auto yaw = yaw_of(target.forward))
        heading_ = wrap(heading_ +
                        wrap(*yaw - heading_) *
                            (1.0 - std::exp(-dt / config_.heading_seconds)));
    // Vertical lag of the chase eye, clamped to two metres.
    const double wanted =
        target.position[1] + config_.rigs[std::size_t(view_)].height;
    eye_height_ =
        wanted + std::clamp((eye_height_ - wanted) *
                                std::exp(-dt / config_.height_seconds),
                            -2.0, 2.0);
    pose_ = compose(target, input, ground);
    return pose_;
}

} // namespace tdur::game
