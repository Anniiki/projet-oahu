#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>

namespace tdur::game {

// Chase camera of the native client.
//
// NEW POLICY, NOT THE GAME'S CAMERA. The original camera rigs (distances,
// springs, collision, cockpit views) are not reconstructed; these three
// views and their constants are inspection choices. The camera
// is stepped on the fixed physics ticks and sampled like any other dated
// pose, so its motion does not depend on the frame rate.
//
// Axes: x right, y up, z forward; a positive yaw turns +z towards +x.

using CameraVector = std::array<double, 3>;

enum class ChaseView : std::uint8_t { far_chase, near_chase, bumper, count };

struct ChaseRig {
    double distance{};    // Behind the body origin (bumper: ahead of it).
    double height{};      // Eye height above the body origin.
    double look_height{}; // Height of the aimed point.
    double look_ahead{};  // Aimed point ahead of the body origin.
};

struct ChaseCameraConfig {
    std::array<ChaseRig, 3> rigs{ChaseRig{6.8, 2.1, 1.0, 2.5},
                                 ChaseRig{4.6, 1.55, 0.9, 2.5},
                                 ChaseRig{-1.9, 0.75, 0.75, 12.0}};
    double heading_seconds = 0.22; // Yaw follow time constant.
    double height_seconds = 0.15;  // Vertical follow time constant.
    double clearance = 0.5;        // Minimum eye height above the ground.
    double look_max_rad = 1.5707963267948966;
};

// Body origin and axes of the followed vehicle, world coordinates.
struct CameraTarget {
    CameraVector position{};
    CameraVector forward{0, 0, 1};
    CameraVector up{0, 1, 0};
};

struct CameraInput {
    double look_horizontal{}; // [-1, 1], positive looks right.
    bool rear_view{};
};

struct CameraPose {
    CameraVector eye{};
    CameraVector target{0, 0, 1};
};
[[nodiscard]] CameraPose blend_camera(const CameraPose& a, const CameraPose& b,
                                      double alpha);

// Ground height under a world point, for the eye clearance only.
class CameraGround {
  public:
    virtual ~CameraGround() = default;
    [[nodiscard]] virtual std::optional<double> height(double x,
                                                       double z) const = 0;
};

class ChaseCamera {
  public:
    [[nodiscard]] static std::expected<ChaseCamera, std::string>
    create(const ChaseCameraConfig& config = {});

    // Snaps behind the target, without smoothing (start, return to road).
    void reset(const CameraTarget& target, const CameraGround* ground);
    void cycle_view() noexcept;
    [[nodiscard]] ChaseView view() const noexcept { return view_; }

    // One step of dt seconds. Invalid arguments leave the camera unchanged.
    [[nodiscard]] std::expected<CameraPose, std::string>
    step(const CameraTarget& target, const CameraInput& input, double dt,
         const CameraGround* ground);
    [[nodiscard]] const CameraPose& pose() const noexcept { return pose_; }
    // Smoothed yaw of the chase rigs, radians.
    [[nodiscard]] double heading() const noexcept { return heading_; }

  private:
    explicit ChaseCamera(const ChaseCameraConfig& config) : config_(config) {}
    [[nodiscard]] CameraPose compose(const CameraTarget& target,
                                     const CameraInput& input,
                                     const CameraGround* ground) const;
    ChaseCameraConfig config_;
    ChaseView view_ = ChaseView::far_chase;
    double heading_{};
    double eye_height_{};
    CameraPose pose_;
};

} // namespace tdur::game
