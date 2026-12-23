#pragma once

#include "tdur/physics/adaptive_automatic.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>

namespace tdur::physics {

// Inspection vehicle model of the native client.
//
// NEW POLICY, NOT THE ORIGINAL VEHICLE SIMULATION. The game integrates its
// cars with Havok and its own tyre and drivetrain code; none of that is
// reconstructed. This model stands in its place behind an explicit port so
// that the client can drive on the loaded relief: one rigid body on four
// suspended wheel contacts, slip-angle tyres, a torque curve and the
// project's AdaptiveAutomatic gearbox policy. Its constants are inspection
// values unless a field says where a value comes from.
//
// Axes: x right, y up, z forward (the drawn model frame). A positive yaw
// turns +z towards +x, like world::yaw_translation.

using Vector3 = std::array<double, 3>;

// Ground under a world point (x, z): height and upward unit normal. Empty
// outside the loaded ground; the model then refuses to move (it never
// invents a surface).
struct GroundContact {
    double height{};
    Vector3 normal{0, 1, 0};
};
class GroundPort {
  public:
    virtual ~GroundPort() = default;
    [[nodiscard]] virtual std::optional<GroundContact>
    ground(double x, double z) const = 0;
    virtual std::optional<GroundContact> wheel_ground(double x, double z,
                                                      double) const {
        return ground(x, z);
    }
};

enum class Wheel : std::uint8_t {
    front_left,
    front_right,
    rear_left,
    rear_right
};

// Wheel centres in the body frame at the model's design pose, and the
// rolling radius. The client measures them on the vehicle's D_RIM_* nodes.
struct VehicleGeometry {
    std::array<Vector3, 4> wheel_centres{};
    double wheel_radius{};
    // Height of the centre of mass above the ground plane of the design
    // pose (the wheel bottoms). Inspection value.
    double centre_of_mass_height = 0.50;
    // A matched pair only. Zeroes use the single inspection radius.
    std::array<double, 2> axle_radii{};
    double radius(std::size_t wheel) const {
        return axle_radii[wheel / 2] ? axle_radii[wheel / 2] : wheel_radius;
    }
};

// A point of a full-load torque curve: engine speed and torque.
struct EnginePoint {
    double rpm{};
    double torque_nm{};
};
inline constexpr std::size_t MaxEnginePoints = 64;

struct VehicleTuning {
    double mass_kg = 1400;
    double gravity = 9.81;
    // Engine. red_line_rpm and power_rpm are the TT_Cpe_QS values of
    // TDU_CarPhysicsData read by the observation mod (measured values
    // red=6600 p=5700). The torque figures are inspection values.
    double idle_rpm = 900;
    double launch_rpm = 2600;
    double torque_rpm = 4000;
    double power_rpm = 5700;
    double red_line_rpm = 6600;
    double peak_torque_nm = 320;
    double engine_brake_fraction = 0.12;
    // Full-load torque curve (the car's .btrq, car_tuning.hpp),
    // rpm strictly increasing; linear between points, the first torque
    // below the first point, zero past the last and at the red line. With
    // no point, the inspection shape from peak_torque_nm, torque_rpm and
    // power_rpm applies, and only then must idle < torque <= power < red.
    std::array<EnginePoint, MaxEnginePoints> torque_curve{};
    std::uint32_t torque_curve_points = 0;
    // Transmission. Forward ratios: TT_Cpe_QS Gear_ratio_1..6 from the same
    // record. Final drive, reverse, split and efficiency are inspection values.
    std::uint32_t gear_count = 6;
    std::array<double, 7> gear_ratios{3.357, 2.087, 1.469, 1.108,
                                      0.850, 0.700, 0.0};
    double reverse_ratio = 3.2;
    double final_drive = 3.9;
    double drivetrain_efficiency = 0.85;
    double front_drive_share = 0.5;
    double shift_seconds = 0.20;
    // Brakes, tyres, steering, suspension, body: inspection values.
    double brake_force_n = 15000;
    double front_brake_share = 0.62;
    double handbrake_force_n = 7000;
    double handbrake_rear_grip = 0.55;
    double friction = 1.05;
    double cornering_per_load = 12.0;
    double slip_speed_floor = 3.0;
    double static_speed = 0.6;
    double rolling_resistance = 0.012;
    double max_steer_rad = 0.60;
    double steer_rate_rad_s = 2.6;
    double steer_speed_reference = 22.0;
    double spring_n_per_m = 32000;
    double damper_n_s_per_m = 2900;
    double bump_travel_m = 0.09;
    double bump_stiffness_n_per_m = 400000;
    double max_load_factor = 4.0; // Wheel load cap, times the static load.
    double obstacle_compression_m = 0.5;
    double upright_rate_rad_s = 3.0; // 0 disables the upright assist.
    double drag_n_per_m2s2 = 0.42;
    double body_height_m = 1.35;
};

struct VehicleInputs {
    double steering{}; // [-1, 1], positive turns right.
    double throttle{}; // [0, 1].
    double brake{};    // [0, 1]; drives in reverse once reverse is engaged.
    bool handbrake{};
    // Sequential shift pulses since the last step (positive up). Any pulse
    // switches the gearbox to manual until the car stands still.
    std::int32_t shift_request{};
};

struct VehiclePose {
    Vector3 position{};                         // Body origin, world.
    std::array<double, 4> rotation{0, 0, 0, 1}; // Unit quaternion x y z w.
};
// Position lerp and normalized quaternion lerp, shortest arc.
[[nodiscard]] VehiclePose blend_poses(const VehiclePose& a,
                                      const VehiclePose& b, double alpha);
// Row-vector body-to-world matrix: rows right, up, forward, position.
[[nodiscard]] std::array<float, 16> pose_matrix(const VehiclePose& pose);

struct WheelState {
    bool contact{};
    double compression{}; // Metres from the design position, + = up.
    double load_n{};
    double steer_rad{};
    double spin_rad{};
    double ground_height{};
};

struct VehicleTelemetry {
    double forward_speed{}; // m/s along the body's forward axis.
    double engine_rpm{};
    // Engine torque of the step, N m: drive torque (+), engine braking
    // (-), 0 while shifting. Same inspection model as the forces.
    double engine_torque_nm{};
    std::int32_t gear{}; // -1 reverse, 1..gear_count forward.
    bool manual{};
    bool shifting{};
    std::uint32_t wheels_in_contact{};
    // Wheels whose ground lay above obstacle_compression_m this step.
    std::uint32_t obstacle_wheels{};
    std::array<WheelState, 4> wheels{};
    AutomaticReason automatic_reason{AutomaticReason::steady};
};

enum class VehicleStepOutcome {
    simulated,
    // A wheel is over no loaded ground: velocities are zeroed and the body
    // does not move (modern refusal at the edge of the loaded zone).
    outside_ground,
};

enum class VehicleErrorCode {
    invalid_geometry,
    invalid_tuning,
    invalid_input,
    no_ground,
    gearbox,
};
struct VehicleError {
    VehicleErrorCode code{};
    std::string detail;
};

class DriveVehicle {
  public:
    [[nodiscard]] static std::expected<DriveVehicle, VehicleError>
    create(const VehicleGeometry& geometry, const VehicleTuning& tuning = {},
           const AutomaticConfig& automatic = {});

    // Puts the body at rest on the ground at (x, z), heading yaw, tilted to
    // the plane of the four wheel contacts; first gear, automatic, engine
    // at idle. Refused (state unchanged) if a wheel has no ground.
    [[nodiscard]] std::expected<void, VehicleError>
    place(double x, double z, double yaw, const GroundPort& ground);

    // One integration step of dt seconds (the 1/90 s physics tick in the
    // client). Invalid inputs leave the state unchanged.
    [[nodiscard]] std::expected<VehicleStepOutcome, VehicleError>
    step(const VehicleInputs& inputs, double dt, const GroundPort& ground);

    // Separate after integration and remove only inward relative speed.
    void separate(const Vector3& normal, double depth, const Vector3& other);
    [[nodiscard]] VehiclePose pose() const;
    [[nodiscard]] const VehicleTelemetry& telemetry() const noexcept {
        return telemetry_;
    }
    [[nodiscard]] Vector3 velocity() const noexcept { return velocity_; }
    [[nodiscard]] Vector3 angular_velocity() const noexcept {
        return angular_velocity_;
    }
    // Body axes in world coordinates.
    [[nodiscard]] Vector3 right() const noexcept;
    [[nodiscard]] Vector3 up() const noexcept;
    [[nodiscard]] Vector3 forward() const noexcept;
    [[nodiscard]] const VehicleGeometry& geometry() const noexcept {
        return geometry_;
    }
    [[nodiscard]] const VehicleTuning& tuning() const noexcept {
        return tuning_;
    }

  private:
    DriveVehicle(const VehicleGeometry& geometry, const VehicleTuning& tuning,
                 AdaptiveAutomatic automatic);
    [[nodiscard]] Vector3 to_world(const Vector3& local) const;
    [[nodiscard]] Vector3 centre_of_mass() const;
    [[nodiscard]] double torque_shape(double rpm) const;
    [[nodiscard]] double curve_torque(double rpm) const;
    void set_rotation(const Vector3& right, const Vector3& up,
                      const Vector3& forward);

    VehicleGeometry geometry_;
    VehicleTuning tuning_;
    AdaptiveAutomatic automatic_;
    Vector3 com_local_{};
    Vector3 inertia_{}; // Body x (pitch), y (yaw), z (roll), kg m^2.
    double droop_m_{};

    Vector3 position_{};
    std::array<double, 9> rotation_{1, 0, 0, 0, 1, 0, 0, 0, 1};
    Vector3 velocity_{};
    Vector3 angular_velocity_{};
    double steer_{};
    std::int32_t gear_ = 1;
    bool manual_{};
    double shift_remaining_{};
    std::int32_t shift_target_{};
    double reverse_hold_{};
    std::array<double, 4> spin_{};
    VehicleTelemetry telemetry_;
};

} // namespace tdur::physics
