#include "tdur/physics/drive_vehicle.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace tdur::physics {
namespace {
constexpr double Pi = 3.14159265358979323846;
constexpr double RpmPerRadianPerSecond = 60.0 / (2.0 * Pi);

Vector3 add(const Vector3& a, const Vector3& b) {
    return {a[0] + b[0], a[1] + b[1], a[2] + b[2]};
}
Vector3 sub(const Vector3& a, const Vector3& b) {
    return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}
Vector3 scale(const Vector3& a, double s) {
    return {a[0] * s, a[1] * s, a[2] * s};
}
double dot(const Vector3& a, const Vector3& b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}
Vector3 cross(const Vector3& a, const Vector3& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
            a[0] * b[1] - a[1] * b[0]};
}
double length(const Vector3& a) { return std::sqrt(dot(a, a)); }
Vector3 normalize(const Vector3& a) {
    const double l = length(a);
    return l > 1e-12 ? scale(a, 1.0 / l) : Vector3{0, 0, 0};
}
bool finite(double value) { return std::isfinite(value); }
bool finite(const Vector3& v) {
    return finite(v[0]) && finite(v[1]) && finite(v[2]);
}
bool positive(double value) { return finite(value) && value > 0; }
bool nonnegative(double value) { return finite(value) && value >= 0; }
bool unit(double value) { return finite(value) && value >= 0 && value <= 1; }

std::unexpected<VehicleError> fail(VehicleErrorCode code, std::string detail) {
    return std::unexpected(VehicleError{code, std::move(detail)});
}

// Rotation of v about the unit axis k by angle (Rodrigues), with the same
// algebraic cross product as the velocity of a point, v + w x r.
Vector3 rotate(const Vector3& v, const Vector3& k, double angle) {
    const double c = std::cos(angle), s = std::sin(angle);
    return add(add(scale(v, c), scale(cross(k, v), s)),
               scale(k, dot(k, v) * (1.0 - c)));
}

bool is_front(std::size_t wheel) { return wheel < 2; }
} // namespace

VehiclePose blend_poses(const VehiclePose& a, const VehiclePose& b,
                        double alpha) {
    VehiclePose result;
    for (std::size_t i = 0; i < 3; ++i)
        result.position[i] =
            a.position[i] + (b.position[i] - a.position[i]) * alpha;
    double sign = 0;
    for (std::size_t i = 0; i < 4; ++i)
        sign += a.rotation[i] * b.rotation[i];
    sign = sign < 0 ? -1.0 : 1.0;
    double norm = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        result.rotation[i] =
            a.rotation[i] + (sign * b.rotation[i] - a.rotation[i]) * alpha;
        norm += result.rotation[i] * result.rotation[i];
    }
    norm = std::sqrt(norm);
    if (norm > 1e-12)
        for (auto& value : result.rotation)
            value /= norm;
    else
        result.rotation = a.rotation;
    return result;
}

std::array<float, 16> pose_matrix(const VehiclePose& pose) {
    const auto [x, y, z, w] = pose.rotation;
    // Column-vector rotation R; its columns are the body axes in world.
    const double r00 = 1 - 2 * (y * y + z * z), r01 = 2 * (x * y - z * w),
                 r02 = 2 * (x * z + y * w);
    const double r10 = 2 * (x * y + z * w), r11 = 1 - 2 * (x * x + z * z),
                 r12 = 2 * (y * z - x * w);
    const double r20 = 2 * (x * z - y * w), r21 = 2 * (y * z + x * w),
                 r22 = 1 - 2 * (x * x + y * y);
    return {float(r00),
            float(r10),
            float(r20),
            0.0f,
            float(r01),
            float(r11),
            float(r21),
            0.0f,
            float(r02),
            float(r12),
            float(r22),
            0.0f,
            float(pose.position[0]),
            float(pose.position[1]),
            float(pose.position[2]),
            1.0f};
}

std::expected<DriveVehicle, VehicleError>
DriveVehicle::create(const VehicleGeometry& geometry,
                     const VehicleTuning& tuning,
                     const AutomaticConfig& automatic) {
    for (const auto& centre : geometry.wheel_centres)
        if (!finite(centre))
            return fail(VehicleErrorCode::invalid_geometry,
                        "Wheel centres must be finite");
    const auto& w = geometry.wheel_centres;
    if (geometry.axle_radii != std::array<double, 2>{})
        for (auto r : geometry.axle_radii)
            if (!positive(r) || r < .05 || r > 2)
                return fail(VehicleErrorCode::invalid_geometry,
                            "Invalid axle radius pair");
    if (!positive(geometry.wheel_radius) || geometry.wheel_radius > 2.0)
        return fail(VehicleErrorCode::invalid_geometry,
                    "Wheel radius must be in (0, 2]");
    if (!finite(geometry.centre_of_mass_height) ||
        geometry.centre_of_mass_height < 0.05 ||
        geometry.centre_of_mass_height > 3.0)
        return fail(VehicleErrorCode::invalid_geometry,
                    "Centre of mass height must be in [0.05, 3]");
    const double front_z = std::min(w[0][2], w[1][2]);
    const double rear_z = std::max(w[2][2], w[3][2]);
    const double wheelbase = (w[0][2] + w[1][2] - w[2][2] - w[3][2]) / 2;
    if (!(front_z > rear_z) || wheelbase < 0.5 || wheelbase > 10.0)
        return fail(VehicleErrorCode::invalid_geometry,
                    "Front wheels must lead the rear ones by 0.5 to 10 m");
    const double front_track = w[1][0] - w[0][0];
    const double rear_track = w[3][0] - w[2][0];
    if (front_track < 0.5 || rear_track < 0.5 || front_track > 5.0 ||
        rear_track > 5.0)
        return fail(VehicleErrorCode::invalid_geometry,
                    "Left wheels must be 0.5 to 5 m left of the right ones");

    const auto& t = tuning;
    // The inspection shape needs ordered rpm; a curve needs ordered points.
    bool engine =
        t.torque_curve_points <= MaxEnginePoints && t.torque_curve_points != 1;
    if (engine && t.torque_curve_points == 0) {
        engine = t.torque_rpm > t.idle_rpm && t.power_rpm >= t.torque_rpm &&
                 t.red_line_rpm > t.power_rpm;
    } else if (engine) {
        double highest = 0;
        for (std::uint32_t i = 0; i < t.torque_curve_points; ++i) {
            const auto& p = t.torque_curve[i];
            engine = engine && finite(p.rpm) && p.rpm >= 0 &&
                     nonnegative(p.torque_nm) &&
                     (i == 0 || p.rpm > t.torque_curve[i - 1].rpm);
            highest = std::max(highest, p.torque_nm);
        }
        engine = engine && highest > 0;
    }
    const bool valid =
        engine && positive(t.mass_kg) && positive(t.gravity) &&
        positive(t.idle_rpm) && t.launch_rpm > t.idle_rpm &&
        t.launch_rpm < t.red_line_rpm && finite(t.red_line_rpm) &&
        positive(t.peak_torque_nm) && unit(t.engine_brake_fraction) &&
        positive(t.reverse_ratio) && positive(t.final_drive) &&
        positive(t.drivetrain_efficiency) && t.drivetrain_efficiency <= 1 &&
        unit(t.front_drive_share) && nonnegative(t.shift_seconds) &&
        t.shift_seconds <= 2 && nonnegative(t.brake_force_n) &&
        unit(t.front_brake_share) && nonnegative(t.handbrake_force_n) &&
        positive(t.handbrake_rear_grip) && t.handbrake_rear_grip <= 1 &&
        positive(t.friction) && positive(t.cornering_per_load) &&
        positive(t.slip_speed_floor) && positive(t.static_speed) &&
        nonnegative(t.rolling_resistance) && positive(t.max_steer_rad) &&
        t.max_steer_rad <= 1.2 && positive(t.steer_rate_rad_s) &&
        positive(t.steer_speed_reference) && positive(t.spring_n_per_m) &&
        nonnegative(t.damper_n_s_per_m) && positive(t.bump_travel_m) &&
        positive(t.bump_stiffness_n_per_m) && t.max_load_factor >= 1 &&
        finite(t.obstacle_compression_m) &&
        t.obstacle_compression_m > t.bump_travel_m &&
        nonnegative(t.upright_rate_rad_s) && finite(t.max_load_factor) &&
        nonnegative(t.drag_n_per_m2s2) && positive(t.body_height_m);
    if (!valid)
        return fail(VehicleErrorCode::invalid_tuning,
                    "Tuning values must be finite and consistent");
    auto gearbox = AdaptiveAutomatic::create(
        {t.gear_count, t.gear_ratios, t.red_line_rpm}, automatic);
    if (!gearbox)
        return fail(VehicleErrorCode::gearbox, gearbox.error().detail);
    return DriveVehicle(geometry, tuning, std::move(*gearbox));
}

DriveVehicle::DriveVehicle(const VehicleGeometry& geometry,
                           const VehicleTuning& tuning,
                           AdaptiveAutomatic automatic)
    : geometry_(geometry), tuning_(tuning), automatic_(std::move(automatic)) {
    const auto& w = geometry_.wheel_centres;
    // Above the ground plane of the design pose (wheel bottoms), whatever
    // the height of the model origin.
    com_local_ = {(w[0][0] + w[1][0] + w[2][0] + w[3][0]) / 4,
                  (w[0][1] + w[1][1] + w[2][1] + w[3][1]) / 4 -
                      (geometry_.radius(0) + geometry_.radius(2)) * .5 +
                      geometry_.centre_of_mass_height,
                  (w[0][2] + w[1][2] + w[2][2] + w[3][2]) / 4};
    // Inspection inertia: a uniform box around the wheels.
    const double wheelbase = (w[0][2] + w[1][2] - w[2][2] - w[3][2]) / 2;
    const double track = (w[1][0] - w[0][0] + w[3][0] - w[2][0]) / 2;
    const double l = wheelbase + 1.6, wd = track + 0.25;
    const double h = tuning_.body_height_m, m = tuning_.mass_kg;
    inertia_ = {m / 12 * (h * h + l * l), m / 12 * (wd * wd + l * l),
                m / 12 * (wd * wd + h * h)};
    droop_m_ = m * tuning_.gravity / 4 / tuning_.spring_n_per_m;
    telemetry_.gear = gear_;
    telemetry_.engine_rpm = tuning_.idle_rpm;
}

Vector3 DriveVehicle::right() const noexcept {
    return {rotation_[0], rotation_[3], rotation_[6]};
}
Vector3 DriveVehicle::up() const noexcept {
    return {rotation_[1], rotation_[4], rotation_[7]};
}
Vector3 DriveVehicle::forward() const noexcept {
    return {rotation_[2], rotation_[5], rotation_[8]};
}

void DriveVehicle::set_rotation(const Vector3& r, const Vector3& u,
                                const Vector3& f) {
    rotation_ = {r[0], u[0], f[0], r[1], u[1], f[1], r[2], u[2], f[2]};
}

Vector3 DriveVehicle::to_world(const Vector3& local) const {
    const auto& m = rotation_;
    return {position_[0] + m[0] * local[0] + m[1] * local[1] + m[2] * local[2],
            position_[1] + m[3] * local[0] + m[4] * local[1] + m[5] * local[2],
            position_[2] + m[6] * local[0] + m[7] * local[1] + m[8] * local[2]};
}

Vector3 DriveVehicle::centre_of_mass() const { return to_world(com_local_); }

double DriveVehicle::torque_shape(double rpm) const {
    const auto& t = tuning_;
    if (rpm >= t.red_line_rpm)
        return 0.0;
    if (rpm <= t.torque_rpm)
        return 0.55 + 0.45 * std::clamp((rpm - t.idle_rpm) /
                                            (t.torque_rpm - t.idle_rpm),
                                        0.0, 1.0);
    if (rpm <= t.power_rpm)
        return 1.0;
    return 1.0 - 0.25 * (rpm - t.power_rpm) / (t.red_line_rpm - t.power_rpm);
}

double DriveVehicle::curve_torque(double rpm) const {
    const auto& t = tuning_;
    if (rpm >= t.red_line_rpm)
        return 0.0;
    const auto& c = t.torque_curve;
    const std::uint32_t n = t.torque_curve_points;
    if (rpm <= c[0].rpm)
        return c[0].torque_nm;
    for (std::uint32_t i = 1; i < n; ++i) {
        if (rpm <= c[i].rpm) {
            const double a = (rpm - c[i - 1].rpm) / (c[i].rpm - c[i - 1].rpm);
            return c[i - 1].torque_nm +
                   (c[i].torque_nm - c[i - 1].torque_nm) * a;
        }
    }
    return 0.0;
}

VehiclePose DriveVehicle::pose() const {
    const auto& m = rotation_;
    const double r00 = m[0], r01 = m[1], r02 = m[2];
    const double r10 = m[3], r11 = m[4], r12 = m[5];
    const double r20 = m[6], r21 = m[7], r22 = m[8];
    VehiclePose result;
    result.position = position_;
    double x = 0, y = 0, z = 0, w = 1;
    const double trace = r00 + r11 + r22;
    if (trace > 0) {
        const double s = std::sqrt(trace + 1.0) * 2;
        w = 0.25 * s;
        x = (r21 - r12) / s;
        y = (r02 - r20) / s;
        z = (r10 - r01) / s;
    } else if (r00 > r11 && r00 > r22) {
        const double s = std::sqrt(1.0 + r00 - r11 - r22) * 2;
        w = (r21 - r12) / s;
        x = 0.25 * s;
        y = (r01 + r10) / s;
        z = (r02 + r20) / s;
    } else if (r11 > r22) {
        const double s = std::sqrt(1.0 + r11 - r00 - r22) * 2;
        w = (r02 - r20) / s;
        x = (r01 + r10) / s;
        y = 0.25 * s;
        z = (r12 + r21) / s;
    } else {
        const double s = std::sqrt(1.0 + r22 - r00 - r11) * 2;
        w = (r10 - r01) / s;
        x = (r02 + r20) / s;
        y = (r12 + r21) / s;
        z = 0.25 * s;
    }
    result.rotation = {x, y, z, w};
    return result;
}

std::expected<void, VehicleError>
DriveVehicle::place(double x, double z, double yaw, const GroundPort& ground) {
    if (!finite(x) || !finite(z) || !finite(yaw))
        return fail(VehicleErrorCode::invalid_input,
                    "Placement must be finite");
    const Vector3 f0{std::sin(yaw), 0, std::cos(yaw)};
    const Vector3 r0{std::cos(yaw), 0, -std::sin(yaw)};
    std::array<Vector3, 4> points{};
    for (std::size_t i = 0; i < 4; ++i) {
        const auto& w = geometry_.wheel_centres[i];
        const double px = x + r0[0] * w[0] + f0[0] * w[2];
        const double pz = z + r0[2] * w[0] + f0[2] * w[2];
        const auto g = ground.ground(px, pz);
        if (!g)
            return fail(VehicleErrorCode::no_ground,
                        "A wheel of the placement has no ground");
        points[i] = {px, g->height, pz};
    }
    // Plane of the contacts from the two diagonals, FL - RR and FR - RL.
    auto u =
        normalize(cross(sub(points[0], points[3]), sub(points[1], points[2])));
    if (u[1] < 0)
        u = scale(u, -1.0);
    if (u[1] < 0.2)
        return fail(VehicleErrorCode::no_ground,
                    "Ground under the placement is steeper than 78 degrees");
    const auto f = normalize(sub(f0, scale(u, dot(f0, u))));
    const auto r = cross(u, f);
    set_rotation(r, u, f);
    position_ = {x, 0, z};
    double ground_mean = 0, bottom_mean = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        auto bottom = geometry_.wheel_centres[i];
        bottom[1] -= geometry_.radius(i);
        ground_mean += points[i][1] / 4;
        bottom_mean += to_world(bottom)[1] / 4;
    }
    position_[1] = ground_mean - bottom_mean;
    velocity_ = {};
    angular_velocity_ = {};
    steer_ = 0;
    gear_ = 1;
    manual_ = false;
    shift_remaining_ = 0;
    shift_target_ = 0;
    reverse_hold_ = 0;
    spin_ = {};
    automatic_.reset();
    telemetry_ = {};
    telemetry_.gear = gear_;
    telemetry_.engine_rpm = tuning_.idle_rpm;
    telemetry_.wheels_in_contact = 4;
    for (std::size_t i = 0; i < 4; ++i) {
        telemetry_.wheels[i].contact = true;
        telemetry_.wheels[i].ground_height = points[i][1];
    }
    return {};
}

std::expected<VehicleStepOutcome, VehicleError>
DriveVehicle::step(const VehicleInputs& in, double dt,
                   const GroundPort& ground) {
    if (!positive(dt) || dt > 0.1 || !finite(in.steering) ||
        std::abs(in.steering) > 1 || !unit(in.throttle) || !unit(in.brake) ||
        std::abs(in.shift_request) > 8)
        return fail(VehicleErrorCode::invalid_input,
                    "Expected dt in (0, 0.1], steering in [-1, 1], pedals in "
                    "[0, 1] and at most 8 shift pulses");
    const auto& t = tuning_;
    const double m = t.mass_kg;
    const double radius = geometry_.wheel_radius;
    const auto rt = right(), upv = up(), fw = forward();

    // Wheel attachments and the ground under them.
    std::array<Vector3, 4> attach{};
    std::array<GroundContact, 4> contact{};
    for (std::size_t i = 0; i < 4; ++i) {
        attach[i] = to_world(geometry_.wheel_centres[i]);
        const auto g =
            ground.wheel_ground(attach[i][0], attach[i][2], attach[i][1]);
        if (!g) {
            velocity_ = {};
            angular_velocity_ = {};
            telemetry_.forward_speed = 0;
            return VehicleStepOutcome::outside_ground;
        }
        contact[i] = *g;
    }

    const double speed = dot(velocity_, fw);
    const bool standstill = std::abs(speed) < t.static_speed;

    // Steering: rate-limited, its range shrinking with speed.
    const double max_steer =
        t.max_steer_rad / (1.0 + std::abs(speed) / t.steer_speed_reference);
    const double rate = t.steer_rate_rad_s * dt;
    steer_ += std::clamp(in.steering * max_steer - steer_, -rate, rate);

    // Reverse: engaged by holding the brake at a standstill, left by the
    // throttle at a standstill. Inspection policy, not the game's rule.
    if (gear_ > 0) {
        if (standstill && in.brake > 0.3 && in.throttle < 0.05)
            reverse_hold_ += dt;
        else
            reverse_hold_ = 0;
        if (reverse_hold_ >= 0.25) {
            gear_ = -1;
            shift_remaining_ = 0;
            manual_ = false;
            reverse_hold_ = 0;
            automatic_.reset();
        }
    } else if (standstill && in.throttle > 0.05 && in.brake < 0.05) {
        gear_ = 1;
        automatic_.reset();
    }
    const bool reverse = gear_ < 0;
    const double drive_pedal = reverse ? in.brake : in.throttle;
    const double brake_pedal = reverse ? in.throttle : in.brake;

    const auto ratio_of = [&](std::int32_t gear) {
        return gear > 0 ? t.gear_ratios[std::size_t(gear - 1)] * t.final_drive
                        : t.reverse_ratio * t.final_drive;
    };
    double ratio = ratio_of(gear_);
    double rpm_locked =
        std::abs(speed) / radius * ratio * RpmPerRadianPerSecond;

    // Sequential pulses: manual until the next standstill.
    if (in.shift_request != 0 && gear_ > 0) {
        manual_ = true;
        const auto from = shift_remaining_ > 0 ? shift_target_ : gear_;
        const auto target = std::clamp<std::int32_t>(
            from + in.shift_request, 1, std::int32_t(t.gear_count));
        // A downshift that would over-rev the engine is refused.
        const double projected = rpm_locked * ratio_of(target) / ratio;
        if (target != gear_ && projected < t.red_line_rpm) {
            shift_target_ = target;
            shift_remaining_ = std::max(t.shift_seconds, 1e-9);
        }
    }
    if (manual_ && standstill && in.throttle < 0.05 && in.shift_request == 0)
        manual_ = false;
    if (shift_remaining_ > 0) {
        shift_remaining_ -= dt;
        if (shift_remaining_ <= 0) {
            shift_remaining_ = 0;
            gear_ = shift_target_;
            ratio = ratio_of(gear_);
            rpm_locked =
                std::abs(speed) / radius * ratio * RpmPerRadianPerSecond;
        }
    }
    bool shifting = shift_remaining_ > 0;
    const double slip_rpm =
        t.idle_rpm + drive_pedal * (t.launch_rpm - t.idle_rpm);
    const double engine_rpm = shifting ? std::max(rpm_locked, t.idle_rpm)
                                       : std::max(rpm_locked, slip_rpm);

    // Forward gear choice by the project's adaptive automatic policy.
    AutomaticInputs automatic_inputs;
    automatic_inputs.dt_seconds = dt;
    automatic_inputs.throttle = in.throttle;
    automatic_inputs.brake = in.brake;
    automatic_inputs.engine_rpm = engine_rpm;
    automatic_inputs.current_gear = gear_ > 0 ? std::uint32_t(gear_) : 0;
    automatic_inputs.automatic_enabled = !manual_ && gear_ > 0;
    automatic_inputs.shift_allowed = gear_ > 0;
    automatic_inputs.shift_in_progress = shifting;
    const auto decision = automatic_.update(automatic_inputs);
    if (!decision)
        return fail(VehicleErrorCode::gearbox, decision.error().detail);
    if (decision->requested_gear && !shifting && gear_ > 0 &&
        std::int32_t(*decision->requested_gear) != gear_) {
        shift_target_ = std::int32_t(*decision->requested_gear);
        shift_remaining_ = std::max(t.shift_seconds, 1e-9);
        shifting = true;
    }

    // Drive force at the wheels and engine braking (a resistance).
    double drive_force = 0, engine_brake = 0;
    if (!shifting) {
        const double torque =
            t.torque_curve_points > 0
                ? drive_pedal * curve_torque(engine_rpm)
                : drive_pedal * t.peak_torque_nm * torque_shape(engine_rpm);
        drive_force = torque * ratio * t.drivetrain_efficiency / radius;
        if (reverse)
            drive_force = -drive_force;
        if (drive_pedal < 0.05 && rpm_locked > t.idle_rpm)
            engine_brake = t.engine_brake_fraction * t.peak_torque_nm *
                           std::min(1.0, rpm_locked / t.red_line_rpm) * ratio *
                           t.drivetrain_efficiency / radius;
    }
    // Engine torque of the step for the telemetry: the two forces
    // above brought back through the driveline.
    const double driveline = ratio * t.drivetrain_efficiency / radius;
    const double engine_torque =
        driveline > 0 ? (std::abs(drive_force) - engine_brake) / driveline
                      : 0.0;

    // Forces of the step, except the impulse-based resistances.
    const auto com = centre_of_mass();
    Vector3 force{0, -m * t.gravity, 0};
    Vector3 torque{0, 0, 0};
    const double preload = m * t.gravity / 4;
    struct Patch {
        bool touching{};
        Vector3 lever{};
        Vector3 forward{};
        Vector3 side{};
        double resist{};
        double static_grip{};
    };
    std::array<Patch, 4> patch{};
    auto& wheels = telemetry_.wheels;
    std::uint32_t touching = 0, obstacles = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        const auto& n = contact[i].normal;
        const double bottom_y = attach[i][1] - geometry_.radius(i) * upv[1];
        const double compression = (contact[i].height - bottom_y) * n[1];
        auto& wheel = wheels[i];
        wheel.steer_rad = is_front(i) ? steer_ : 0.0;
        wheel.ground_height = contact[i].height;
        if (compression <= -droop_m_) {
            wheel.contact = false;
            wheel.compression = -droop_m_;
            wheel.load_n = 0;
            continue;
        }
        // Ground far above the wheel bottom is an obstacle (a wall or a
        // spike of the relief), not a suspension travel: no spring force
        // and no projection from it. Inspection safeguard, counted.
        if (compression > t.obstacle_compression_m) {
            wheel.contact = false;
            wheel.compression = t.bump_travel_m;
            wheel.load_n = 0;
            ++obstacles;
            continue;
        }
        const Vector3 point{attach[i][0], contact[i].height, attach[i][2]};
        const auto lever = sub(point, com);
        const auto v_point = add(velocity_, cross(angular_velocity_, lever));
        const double closing = -dot(v_point, n);
        double load = preload + t.spring_n_per_m * compression +
                      t.damper_n_s_per_m * closing;
        if (compression > t.bump_travel_m)
            load += t.bump_stiffness_n_per_m * (compression - t.bump_travel_m);
        // A seam or a step of the relief can put a wheel deep past its bump
        // stop in one step; the load is capped and the position projection
        // below lifts the body, instead of an impulse that would throw it.
        load = std::clamp(load, 0.0, preload * t.max_load_factor);

        const double delta = wheel.steer_rad;
        const auto heading =
            add(scale(fw, std::cos(delta)), scale(rt, std::sin(delta)));
        const auto lateral =
            sub(scale(rt, std::cos(delta)), scale(fw, std::sin(delta)));
        const auto tf = normalize(sub(heading, scale(n, dot(heading, n))));
        auto ts = sub(lateral, scale(n, dot(lateral, n)));
        ts = normalize(sub(ts, scale(tf, dot(ts, tf))));
        const double vl = dot(v_point, tf);
        const double vs = dot(v_point, ts);
        const bool rear = !is_front(i);
        const double grip = t.friction * load *
                            (rear && in.handbrake ? t.handbrake_rear_grip : 1);
        // Near a standstill the slip force fades into a static impulse.
        const double blend =
            std::clamp(1.0 - std::hypot(vl, vs) / t.static_speed, 0.0, 1.0);
        const double slip =
            std::atan2(vs, std::max(std::abs(vl), t.slip_speed_floor));
        const double fy =
            std::clamp(-t.cornering_per_load * load * slip, -grip, grip) *
            (1.0 - blend);
        // The driveline supplies torque, so convert it to ground force
        // with this tyre's radius, including during engine braking.
        const double share = (is_front(i) ? t.front_drive_share / 2
                                          : (1.0 - t.front_drive_share) / 2) *
                             (radius / geometry_.radius(i));
        const double fx_limit = std::sqrt(std::max(0.0, grip * grip - fy * fy));
        const double fx = std::clamp(drive_force * share, -fx_limit, fx_limit);
        const auto f = add(add(scale(n, load), scale(tf, fx)), scale(ts, fy));
        force = add(force, f);
        torque = add(torque, cross(lever, f));

        const double brake =
            brake_pedal * t.brake_force_n *
                (is_front(i) ? t.front_brake_share : 1 - t.front_brake_share) /
                2 +
            (rear && in.handbrake ? t.handbrake_force_n / 2 : 0.0);
        // The resistances share the grip left by the drive and side forces.
        const double resist =
            std::min(brake + t.rolling_resistance * load + engine_brake * share,
                     std::max(0.0, fx_limit - std::abs(fx)));
        patch[i] = {true, lever, tf, ts, resist, grip * blend};
        wheel.contact = true;
        wheel.compression = compression;
        wheel.load_n = load;
        ++touching;
    }
    force =
        add(force, scale(velocity_, -t.drag_n_per_m2s2 * length(velocity_)));

    // Semi-implicit Euler: velocities first.
    const auto to_body = [&](const Vector3& v) {
        return Vector3{dot(rt, v), dot(upv, v), dot(fw, v)};
    };
    const auto to_world_dir = [&](const Vector3& v) {
        return add(add(scale(rt, v[0]), scale(upv, v[1])), scale(fw, v[2]));
    };
    const auto inverse_inertia = [&](const Vector3& world) {
        const auto b = to_body(world);
        return to_world_dir(
            {b[0] / inertia_[0], b[1] / inertia_[1], b[2] / inertia_[2]});
    };
    // Upright assist with fewer than three wheels on the ground (jumps,
    // tipping): a critically damped pull of the body's up axis towards the
    // vertical, about the pitch and roll axes only. Inspection policy of
    // this model, absent with three or four contacts.
    if (touching < 3 && t.upright_rate_rad_s > 0) {
        const double w0 = t.upright_rate_rad_s;
        const auto tilt = to_body(cross(upv, Vector3{0, 1, 0}));
        const auto wb = to_body(angular_velocity_);
        const Vector3 assist{
            inertia_[0] * (w0 * w0 * tilt[0] - 2 * w0 * wb[0]), 0,
            inertia_[2] * (w0 * w0 * tilt[2] - 2 * w0 * wb[2])};
        torque = add(torque, to_world_dir(assist));
    }
    velocity_ = add(velocity_, scale(force, dt / m));
    {
        const auto wb = to_body(angular_velocity_);
        const Vector3 lb{inertia_[0] * wb[0], inertia_[1] * wb[1],
                         inertia_[2] * wb[2]};
        const auto tb = sub(to_body(torque), cross(wb, lb));
        const Vector3 next{wb[0] + tb[0] / inertia_[0] * dt,
                           wb[1] + tb[1] / inertia_[1] * dt,
                           wb[2] + tb[2] / inertia_[2] * dt};
        angular_velocity_ = to_world_dir(next);
    }
    // Brakes, rolling resistance, engine braking and static grip as
    // impulses that bring a contact velocity towards zero, never past it.
    for (std::size_t i = 0; i < 4; ++i) {
        if (!patch[i].touching)
            continue;
        const std::array<std::pair<Vector3, double>, 2> directions{
            std::pair{patch[i].forward, patch[i].resist * dt},
            std::pair{patch[i].side, patch[i].static_grip * dt}};
        for (const auto& [direction, limit] : directions) {
            if (limit <= 0)
                continue;
            const auto& lever = patch[i].lever;
            const auto v_point =
                add(velocity_, cross(angular_velocity_, lever));
            const double vd = dot(v_point, direction);
            const auto arm = cross(lever, direction);
            const double inverse_mass =
                1.0 / m + dot(arm, inverse_inertia(arm));
            const double impulse =
                std::clamp(-vd / inverse_mass, -limit, limit);
            velocity_ = add(velocity_, scale(direction, impulse / m));
            angular_velocity_ =
                add(angular_velocity_, inverse_inertia(scale(arm, impulse)));
        }
    }

    // Positions: centre of mass, then the orientation.
    const auto com_next = add(com, scale(velocity_, dt));
    const double spin = length(angular_velocity_);
    if (spin * dt > 1e-12) {
        const auto axis = scale(angular_velocity_, 1.0 / spin);
        auto f = normalize(rotate(fw, axis, spin * dt));
        auto u = rotate(upv, axis, spin * dt);
        u = normalize(sub(u, scale(f, dot(u, f))));
        set_rotation(cross(u, f), u, f);
    }
    const auto offset = sub(to_world(com_local_), position_);
    position_ = sub(com_next, offset);

    // Projection against tunnelling through steep relief: no wheel stays
    // more than 4 cm past its bump stop. Inspection safeguard.
    {
        double worst = 0;
        const double up_y = up()[1];
        for (std::size_t i = 0; i < 4; ++i) {
            const auto a = to_world(geometry_.wheel_centres[i]);
            const auto g = ground.wheel_ground(a[0], a[2], a[1]);
            if (!g)
                continue;
            const double c = (g->height - (a[1] - geometry_.radius(i) * up_y)) *
                             g->normal[1];
            if (c > t.obstacle_compression_m)
                continue;
            worst = std::max(worst, c - (t.bump_travel_m + 0.04));
        }
        if (worst > 0) {
            position_[1] += worst;
            if (velocity_[1] < 0)
                velocity_[1] = 0;
        }
    }

    const auto fw_now = forward();
    telemetry_.forward_speed = dot(velocity_, fw_now);
    for (std::size_t i = 0; i < 4; ++i) {
        const auto lever =
            sub(to_world(geometry_.wheel_centres[i]), to_world(com_local_));
        const auto v_point = add(velocity_, cross(angular_velocity_, lever));
        spin_[i] += dot(v_point, fw_now) / geometry_.radius(i) * dt;
        spin_[i] = std::remainder(spin_[i], 2 * Pi);
        wheels[i].spin_rad = spin_[i];
    }
    telemetry_.engine_rpm = engine_rpm;
    telemetry_.engine_torque_nm = engine_torque;
    telemetry_.gear = gear_;
    telemetry_.manual = manual_;
    telemetry_.shifting = shift_remaining_ > 0;
    telemetry_.wheels_in_contact = touching;
    telemetry_.obstacle_wheels = obstacles;
    telemetry_.automatic_reason = decision->reason;
    return VehicleStepOutcome::simulated;
}

void DriveVehicle::separate(const Vector3& normal, double depth,
                            const Vector3& other) {
    if (!(depth > 0) || !(std::abs(length(normal) - 1) < 0.001) ||
        !(length(other) < 300))
        return;
    position_ = add(position_, scale(normal, std::min(depth, 0.5)));
    const double inward = dot(sub(velocity_, other), normal);
    if (inward < 0)
        velocity_ = sub(velocity_, scale(normal, inward));
    telemetry_.forward_speed = dot(velocity_, forward());
}
} // namespace tdur::physics
