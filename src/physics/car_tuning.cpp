#include "tdur/physics/car_tuning.hpp"

#include <cmath>
#include <cstdio>
#include <utility>

namespace tdur::physics {
namespace {
constexpr double Pi = 3.14159265358979323846;
constexpr double RpmPerRadianPerSecond = 60.0 / (2.0 * Pi);

std::unexpected<VehicleError> fail(std::string detail) {
    return std::unexpected(
        VehicleError{VehicleErrorCode::invalid_tuning, std::move(detail)});
}

std::string format(const char* pattern, double a, double b = 0, double c = 0,
                   double d = 0) {
    char buffer[256];
    std::snprintf(buffer, sizeof buffer, pattern, a, b, c, d);
    return buffer;
}

void add(CarTuning& out, std::string name, TuningSource source, double value,
         std::string origin) {
    out.fields.push_back({std::move(name), source, value, std::move(origin)});
}
} // namespace

DriveLayout drive_layout_of_token(std::string_view token) {
    if (token == "56356917")
        return DriveLayout::front;
    if (token == "55356917")
        return DriveLayout::rear;
    if (token == "54356917" || token == "58356917")
        return DriveLayout::four_wheels;
    return DriveLayout::unknown;
}

std::string_view drive_layout_name(DriveLayout layout) {
    switch (layout) {
    case DriveLayout::front:
        return "front";
    case DriveLayout::rear:
        return "rear";
    case DriveLayout::four_wheels:
        return "four-wheels";
    case DriveLayout::unknown:
        break;
    }
    return "unknown";
}

std::optional<double> tyre_radius_m(const assets::StoredTyreSize& size) {
    if (size.largeur < 50 || size.largeur > 500 || size.hauteur < 10 ||
        size.hauteur > 100 || size.diameter < 8 || size.diameter > 30)
        return std::nullopt;
    const double mm = double(size.diameter) * 25.4 / 2.0 +
                      double(size.largeur) * double(size.hauteur) / 100.0;
    return mm / 1000.0;
}

std::expected<CarTuning, VehicleError>
tune_from_car_data(const CarTuningInput& input, const CarTuningOptions& options,
                   const VehicleTuning& base) {
    if (input.drivetrain == nullptr || input.chassis == nullptr)
        return fail("The drivetrain and chassis rows are required");
    const auto& d = *input.drivetrain;
    const auto& c = *input.chassis;
    CarTuning out;
    out.tuning = base;
    auto& t = out.tuning;

    // Data: mass, red line, ratios, final drive.
    if (d.weight_kg < 30 || d.weight_kg > 20000)
        return fail("Weight_Kg outside 30..20000");
    t.mass_kg = double(d.weight_kg);
    add(out, "mass_kg", TuningSource::data, t.mass_kg, "Weight_Kg");
    if (d.red_line < 1000 || d.red_line > 30000)
        return fail("Red_Line outside 1000..30000");
    t.red_line_rpm = double(d.red_line);
    add(out, "red_line_rpm", TuningSource::data, t.red_line_rpm, "Red_Line");
    if (d.nb_gears < 1 || d.nb_gears > 7)
        return fail("Nb_Gears outside 1..7");
    t.gear_count = std::uint32_t(d.nb_gears);
    add(out, "gear_count", TuningSource::data, double(t.gear_count),
        "Nb_Gears");
    t.gear_ratios = {};
    for (std::uint32_t i = 0; i < t.gear_count; ++i) {
        const double ratio = d.gear_ratios[i];
        if (!std::isfinite(ratio) || ratio <= 0 ||
            (i > 0 && ratio >= d.gear_ratios[i - 1]))
            return fail("Gear ratios must be positive and decreasing");
        t.gear_ratios[i] = ratio;
        add(out, "gear_ratio_" + std::to_string(i + 1), TuningSource::data,
            ratio, "Gear_ratio_" + std::to_string(i + 1));
    }
    if (!std::isfinite(d.final_drive_ratio) || d.final_drive_ratio <= 0 ||
        d.final_drive_ratio > 20)
        return fail("Final_Drive_Ratio outside (0, 20]");
    t.final_drive = d.final_drive_ratio;
    add(out, "final_drive", TuningSource::data, t.final_drive,
        "Final_Drive_Ratio");

    // Data: engine. The curve of the bank when it fits the model, the
    // stored peaks otherwise (the inspection shape then draws the curve).
    t.torque_rpm = double(d.torque_rpm);
    t.power_rpm = double(d.power_rpm);
    add(out, "torque_rpm", TuningSource::data, t.torque_rpm, "Torque_RPM");
    add(out, "power_rpm", TuningSource::data, t.power_rpm, "Power_RPM");
    t.torque_curve = {};
    t.torque_curve_points = 0;
    if (input.curve != nullptr &&
        input.curve->points.size() <= MaxEnginePoints) {
        const auto& points = input.curve->points;
        for (std::size_t i = 0; i < points.size(); ++i)
            t.torque_curve[i] = {double(points[i].speed_rad_s) *
                                     RpmPerRadianPerSecond,
                                 double(points[i].torque_nm)};
        t.torque_curve_points = std::uint32_t(points.size());
        const auto peak = input.curve->peak_torque();
        const auto power = input.curve->peak_power();
        t.peak_torque_nm = double(peak.torque_nm);
        add(out, "torque_curve", TuningSource::data,
            double(t.torque_curve_points), ".btrq (rad/s, N m)");
        add(out, "peak_torque_nm", TuningSource::data, t.peak_torque_nm,
            ".btrq maximum");
        const double peak_rpm =
            double(peak.speed_rad_s) * RpmPerRadianPerSecond;
        const double power_w =
            double(power.speed_rad_s) * double(power.torque_nm);
        out.notes.push_back(format(
            "curve peak torque %.1f N m at %.0f rpm; Torque_Nm %.0f at %.0f",
            t.peak_torque_nm, peak_rpm, double(d.torque_nm),
            double(d.torque_rpm)));
        out.notes.push_back(format(
            "curve peak power %.1f kW at %.0f rpm; Power_bhp %.0f at %.0f",
            power_w / 1000.0, double(power.speed_rad_s) * RpmPerRadianPerSecond,
            double(d.power_bhp), double(d.power_rpm)));
    } else {
        if (input.curve != nullptr)
            out.notes.push_back("curve refused: more than 64 points");
        else
            out.notes.push_back("no torque curve: inspection shape");
        t.peak_torque_nm = double(d.torque_nm);
        add(out, "peak_torque_nm", TuningSource::data, t.peak_torque_nm,
            "Torque_Nm");
    }

    // Drive selects the layout first. A nonzero Primacy cannot make
    // a rear-driven vehicle send torque to the front axle.
    out.layout = drive_layout_of_token(d.drive_resource_token);
    switch (out.layout) {
    case DriveLayout::front:
        t.front_drive_share = 1.0;
        add(out, "front_drive_share", TuningSource::data, 1.0, "Drive");
        break;
    case DriveLayout::rear:
        t.front_drive_share = 0.0;
        add(out, "front_drive_share", TuningSource::data, 0.0, "Drive");
        break;
    case DriveLayout::four_wheels:
        if (options.readings && c.transmission_primacy_raw > 0 &&
            c.transmission_primacy_raw < 100) {
            t.front_drive_share = double(c.transmission_primacy_raw) / 100.;
            add(out, "front_drive_share", TuningSource::reading,
                t.front_drive_share,
                "AWD Transmission_Primacy / 100 (client policy)");
            break;
        }
        add(out, "front_drive_share", TuningSource::inspection,
            t.front_drive_share, "four wheels driven (Drive), split unknown");
        break;
    case DriveLayout::unknown:
        add(out, "front_drive_share", TuningSource::inspection,
            t.front_drive_share, "Drive token unknown");
        out.notes.push_back("Drive token " + d.drive_resource_token +
                            " is not a known layout");
        break;
    }

    // Readings, declared.
    if (options.readings) {
        if (input.rims != nullptr) {
            const auto front = tyre_radius_m(input.rims->front);
            const auto rear = tyre_radius_m(input.rims->rear);
            if (front && rear) {
                const double radius = out.layout == DriveLayout::front ? *front
                                      : out.layout == DriveLayout::rear
                                          ? *rear
                                          : (*front + *rear) / 2.0;
                out.wheel_radius_m = radius;
                add(out, "wheel_radius_m", TuningSource::reading, radius,
                    "TDU_Rims tyre designation of Default_Rims");
                const auto& tf = input.rims->front;
                const auto& tr = input.rims->rear;
                out.notes.push_back(
                    format("tyres front %.0f/%.0f R%.0f, %.4f m; ",
                           double(tf.largeur), double(tf.hauteur),
                           double(tf.diameter), *front) +
                    format("rear %.0f/%.0f R%.0f, %.4f m", double(tr.largeur),
                           double(tr.hauteur), double(tr.diameter), *rear));
            } else {
                out.notes.push_back("tyre designation refused");
            }
        } else {
            out.notes.push_back("no rims row: radius left to the client");
        }
        const double area =
            double(c.width) / 1000.0 * double(c.height) / 1000.0;
        if (std::isfinite(c.cx_length_raw) && c.cx_length_raw > 0 &&
            c.cx_length_raw < 5 && area > 0.2 && area < 20) {
            const double drag = 0.5 * AirDensity * c.cx_length_raw * area;
            if (options.drag_reading) {
                t.drag_n_per_m2s2 = drag;
                add(out, "drag_n_per_m2s2", TuningSource::reading,
                    t.drag_n_per_m2s2,
                    "0.5 x 1.225 x Cx_Length x Width x Height");
            } else {
                add(out, "drag_n_per_m2s2", TuningSource::inspection,
                    t.drag_n_per_m2s2, "Cx_Length reading off");
                out.notes.push_back(
                    format("drag reading %.4f not applied", drag));
            }
        } else {
            add(out, "drag_n_per_m2s2", TuningSource::inspection,
                t.drag_n_per_m2s2, "Cx_Length or dimensions refused");
        }
        if (c.brake_balance_raw >= 0 && c.brake_balance_raw <= 100) {
            t.front_brake_share = double(c.brake_balance_raw) / 100.0;
            add(out, "front_brake_share", TuningSource::reading,
                t.front_brake_share, "Brake_Balance / 100");
        } else {
            add(out, "front_brake_share", TuningSource::inspection,
                t.front_brake_share, "Brake_Balance refused");
        }
    } else {
        add(out, "drag_n_per_m2s2", TuningSource::inspection, t.drag_n_per_m2s2,
            "data-only mode");
        add(out, "front_brake_share", TuningSource::inspection,
            t.front_brake_share, "data-only mode");
    }
    const std::pair<const char*, double> kept[] = {
        {"brake_force_n", t.brake_force_n},
        {"friction", t.friction},
        {"spring_n_per_m", t.spring_n_per_m},
        {"damper_n_s_per_m", t.damper_n_s_per_m},
        {"drivetrain_efficiency", t.drivetrain_efficiency},
        {"max_steer_rad", t.max_steer_rad}};
    for (const auto& [name, value] : kept)
        add(out, name, TuningSource::inspection, value, "inspection model");

    // The model must accept the result on a nominal geometry of the car.
    const double track_front = double(c.track_front) / 1000.0;
    const double track_back = double(c.track_back) / 1000.0;
    const double wheelbase = double(c.wheelbase) / 1000.0;
    const double radius = out.wheel_radius_m.value_or(0.32);
    VehicleGeometry nominal;
    nominal.wheel_radius = radius;
    nominal.wheel_centres = {Vector3{-track_front / 2, radius, wheelbase / 2},
                             Vector3{track_front / 2, radius, wheelbase / 2},
                             Vector3{-track_back / 2, radius, -wheelbase / 2},
                             Vector3{track_back / 2, radius, -wheelbase / 2}};
    const auto check = DriveVehicle::create(nominal, t);
    if (!check)
        return std::unexpected(check.error());
    return out;
}

} // namespace tdur::physics
