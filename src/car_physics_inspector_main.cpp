// Physical data of the cars of a game copy, and the straight-line bench of
// the inspection vehicle model before and after them. Read-only:
// the executable is read only for its sixteen-byte format constant
// (car_physics_catalog.hpp), the banks are opened read-only, nothing is
// written. The JSON report holds values of the player's copy: it goes to
// local logs, never to the repository.
#include "tdur/game/car_physics_catalog.hpp"
#include "tdur/physics/car_tuning.hpp"
#include "tdur/physics/vehicle_bench.hpp"

#include <cmath>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace fs = std::filesystem;
namespace physics = tdur::physics;
constexpr double Pi = 3.14159265358979323846;

std::string quoted(std::string_view value) {
    std::ostringstream output;
    output << '"';
    for (const unsigned char character : value) {
        if (character == '"' || character == '\\')
            output << '\\' << static_cast<char>(character);
        else if (character < 32)
            output << "\\u00" << std::hex << std::setfill('0') << std::setw(2)
                   << static_cast<unsigned int>(character) << std::dec;
        else
            output << static_cast<char>(character);
    }
    output << '"';
    return output.str();
}

std::string_view source_name(physics::TuningSource source) {
    switch (source) {
    case physics::TuningSource::data:
        return "data";
    case physics::TuningSource::reading:
        return "reading";
    case physics::TuningSource::inspection:
        break;
    }
    return "inspection";
}

struct Options {
    fs::path game_dir;
    fs::path bank_root;
    std::string language = "us";
    std::vector<std::string> cars;
    std::optional<std::int64_t> car_id;
    bool all = false;
    bool bench = false;
    bool points = false;
    double max_seconds = 180;
};

Options parse(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view name = argv[i];
        const auto value = [&]() -> std::string {
            if (++i >= argc)
                throw std::invalid_argument("Missing option value");
            return argv[i];
        };
        if (name == "--game-dir")
            options.game_dir = value();
        else if (name == "--bank-root")
            options.bank_root = value();
        else if (name == "--language")
            options.language = value();
        else if (name == "--car")
            options.cars.push_back(value());
        else if (name == "--car-id")
            options.car_id = std::stoll(value());
        else if (name == "--all")
            options.all = true;
        else if (name == "--bench")
            options.bench = true;
        else if (name == "--points")
            options.points = true;
        else if (name == "--max-seconds")
            options.max_seconds = std::stod(value());
        else
            throw std::invalid_argument("Unknown option");
    }
    if (options.game_dir.empty())
        throw std::invalid_argument("--game-dir is required");
    if (options.bank_root.empty())
        options.bank_root = options.game_dir / "Euro" / "Bnk";
    if (options.cars.empty() && !options.all)
        throw std::invalid_argument("--car NAME or --all is required");
    if (options.car_id && options.cars.size() != 1)
        throw std::invalid_argument("--car-id needs exactly one --car");
    if (!(options.max_seconds >= 10 && options.max_seconds <= 3600))
        throw std::invalid_argument("--max-seconds must be 10..3600");
    return options;
}

void bench_json(std::ostream& out, const physics::VehicleGeometry& geometry,
                const physics::VehicleTuning& tuning, double max_seconds) {
    physics::BenchConfig config;
    config.max_seconds = max_seconds;
    const auto result = physics::full_throttle_bench(geometry, tuning, config);
    if (!result) {
        out << "{\"refused\":" << quoted(result.error().detail) << '}';
        return;
    }
    const auto optional = [&](const std::optional<double>& v) {
        if (v)
            out << *v;
        else
            out << "null";
    };
    out << "{\"wheel_radius_m\":" << geometry.wheel_radius
        << ",\"t_0_100_kmh_s\":";
    optional(result->t_0_100_kmh_s);
    out << ",\"t_0_1000_m_s\":";
    optional(result->t_0_1000_m_s);
    out << ",\"speed_at_1000_m_kmh\":" << result->speed_at_1000_m_kmh
        << ",\"top_speed_kmh\":" << result->top_speed_kmh
        << ",\"top_speed_at_s\":" << result->top_speed_at_s
        << ",\"top_speed_settled\":"
        << (result->top_speed_settled ? "true" : "false")
        << ",\"final_gear\":" << result->final_gear
        << ",\"final_rpm\":" << result->final_rpm
        << ",\"gear_changes\":" << result->gear_changes
        << ",\"simulated_s\":" << result->simulated_s
        << ",\"outside_ground_steps\":" << result->outside_ground_steps << '}';
}

void car_json(std::ostream& out, const tdur::game::CarPhysicsCatalog& catalog,
              const tdur::game::CarPhysicsEntry& entry,
              const Options& options) {
    const auto& d = entry.drivetrain;
    const auto& c = entry.chassis;
    out << "{\"file_name\":" << quoted(entry.file_name)
        << ",\"row\":" << entry.row << ",\"car_id\":" << c.car_id
        << ",\"published\":{\"acceleration_0_100_kmh\":"
        << c.acceleration_0_100_kmh << ",\"top_speed_kmh\":" << c.top_speed_kmh
        << ",\"t0_to_1000m_sec\":" << c.t0_to_1000m_sec
        << "},\"drivetrain\":{\"weight_kg\":" << d.weight_kg
        << ",\"red_line\":" << d.red_line << ",\"nb_gears\":" << d.nb_gears
        << ",\"final_drive\":" << d.final_drive_ratio << ",\"ratios\":[";
    for (std::size_t i = 0; i < d.gear_ratios.size(); ++i)
        out << (i ? "," : "") << d.gear_ratios[i];
    out << "],\"power_bhp\":" << d.power_bhp << ",\"power_rpm\":" << d.power_rpm
        << ",\"torque_nm\":" << d.torque_nm
        << ",\"torque_rpm\":" << d.torque_rpm
        << ",\"drive_token\":" << quoted(d.drive_resource_token)
        << ",\"transmission_primacy_raw\":" << c.transmission_primacy_raw
        << "},\"chassis\":{\"width\":" << c.width << ",\"length\":" << c.length
        << ",\"height\":" << c.height << ",\"track_front\":" << c.track_front
        << ",\"track_back\":" << c.track_back
        << ",\"wheelbase\":" << c.wheelbase
        << ",\"cx_length_raw\":" << c.cx_length_raw
        << ",\"brake_balance_raw\":" << c.brake_balance_raw
        << ",\"suspension_rate_raw\":[" << c.suspension_rate_front_raw << ','
        << c.suspension_rate_rear_raw << "],\"damper_rate_raw\":["
        << c.damper_rate_front_raw << ',' << c.damper_rate_rear_raw
        << "],\"gravity_center_length_raw\":" << c.gravity_center_length_raw
        << ",\"steer_lock_raw\":" << c.steer_lock_raw
        << ",\"coef_grip_raw\":" << c.coef_grip_raw << '}';
    out << ",\"rims\":";
    if (entry.rims)
        out << "{\"front\":[" << entry.rims->front.largeur << ','
            << entry.rims->front.hauteur << ',' << entry.rims->front.diameter
            << "],\"rear\":[" << entry.rims->rear.largeur << ','
            << entry.rims->rear.hauteur << ',' << entry.rims->rear.diameter
            << "]}";
    else
        out << "null";

    // The curve of the car's own bank.
    std::optional<tdur::assets::TorqueCurve> curve;
    std::string curve_status = "ok";
    const auto bank_path =
        options.bank_root / "Vehicules" / (entry.file_name + ".bnk");
    if (!fs::is_regular_file(bank_path)) {
        curve_status = "no vehicle bank";
    } else if (const auto bank =
                   tdur::assets::BankArchive::read_file(bank_path);
               !bank) {
        curve_status = "vehicle bank: " + bank.error().detail;
    } else if (auto read = catalog.torque_curve(*bank, entry.file_name);
               !read) {
        curve_status = read.error();
    } else {
        curve = std::move(*read);
    }
    out << ",\"curve\":{\"status\":" << quoted(curve_status);
    if (curve) {
        const auto peak = curve->peak_torque();
        const auto power = curve->peak_power();
        out << ",\"points\":" << curve->points.size()
            << ",\"trailing_bytes\":" << curve->trailing_bytes
            << ",\"peak_torque_nm\":" << peak.torque_nm
            << ",\"peak_torque_rpm\":" << peak.speed_rad_s * 60 / (2 * Pi)
            << ",\"peak_power_kw\":"
            << double(power.speed_rad_s) * power.torque_nm / 1000.0
            << ",\"peak_power_rpm\":" << power.speed_rad_s * 60 / (2 * Pi);
        if (options.points) {
            out << ",\"rad_s_nm\":[";
            for (std::size_t i = 0; i < curve->points.size(); ++i)
                out << (i ? "," : "") << '[' << curve->points[i].speed_rad_s
                    << ',' << curve->points[i].torque_nm << ']';
            out << ']';
        }
    }
    out << '}';

    // Tunings: original inspection, data only, data and readings (the client's
    // default), and with the drag reading.
    const physics::CarTuningInput input{
        &d, &c, entry.rims ? &*entry.rims : nullptr, curve ? &*curve : nullptr};
    physics::CarTuningOptions strict;
    strict.readings = false;
    const auto data_only = physics::tune_from_car_data(input, strict);
    const auto full = physics::tune_from_car_data(input);
    out << ",\"tuning\":";
    if (!full) {
        out << "{\"refused\":" << quoted(full.error().detail) << '}';
    } else {
        out << "{\"layout\":"
            << quoted(physics::drive_layout_name(full->layout))
            << ",\"fields\":[";
        for (std::size_t i = 0; i < full->fields.size(); ++i) {
            const auto& f = full->fields[i];
            out << (i ? "," : "") << "{\"name\":" << quoted(f.name)
                << ",\"source\":\"" << source_name(f.source)
                << "\",\"value\":" << f.value
                << ",\"origin\":" << quoted(f.origin) << '}';
        }
        out << "],\"notes\":[";
        for (std::size_t i = 0; i < full->notes.size(); ++i)
            out << (i ? "," : "") << quoted(full->notes[i]);
        out << "]}";
    }
    if (options.bench) {
        // Bench geometry: the stored tracks and wheelbase for every tuning;
        // the original radius (0.32 m) unless the reading gives one.
        const double tf = double(c.track_front) / 1000.0;
        const double tb = double(c.track_back) / 1000.0;
        const double wb = double(c.wheelbase) / 1000.0;
        out << ",\"bench\":{\"geometry\":{\"track_front_m\":" << tf
            << ",\"track_back_m\":" << tb << ",\"wheelbase_m\":" << wb
            << "},\"inspection\":";
        bench_json(out, physics::bench_geometry(tf, tb, wb, 0.32),
                   physics::VehicleTuning{}, options.max_seconds);
        out << ",\"data\":";
        if (data_only)
            bench_json(out, physics::bench_geometry(tf, tb, wb, 0.32),
                       data_only->tuning, options.max_seconds);
        else
            out << "{\"refused\":" << quoted(data_only.error().detail) << '}';
        out << ",\"data_readings\":";
        if (full)
            bench_json(out,
                       physics::bench_geometry(
                           tf, tb, wb, full->wheel_radius_m.value_or(0.32)),
                       full->tuning, options.max_seconds);
        else
            out << "{\"refused\":" << quoted(full.error().detail) << '}';
        // The drag reading too (off by default, CarTuningOptions).
        physics::CarTuningOptions drag;
        drag.drag_reading = true;
        const auto with_drag = physics::tune_from_car_data(input, drag);
        out << ",\"data_readings_drag\":";
        if (with_drag)
            bench_json(
                out,
                physics::bench_geometry(
                    tf, tb, wb, with_drag->wheel_radius_m.value_or(0.32)),
                with_drag->tuning, options.max_seconds);
        else
            out << "{\"refused\":" << quoted(with_drag.error().detail) << '}';
        out << '}';
    }
    out << '}';
}
} // namespace

int main(int argc, char** argv) {
    try {
        const auto options = parse(argc, argv);
        const auto catalog = tdur::game::CarPhysicsCatalog::load(
            options.game_dir / "TestDriveUnlimited.exe", options.bank_root,
            options.language);
        if (!catalog)
            throw std::runtime_error(catalog.error());
        std::ostringstream out;
        out << std::setprecision(7);
        out << "{\"project\":\"TDU-Recompilation\",\"scope\":"
               "\"car-physics-data\",\"game_executed\":false,"
               "\"vehicle_model\":\"inspection-policy\","
               "\"original_vehicle_simulation\":false,\"rows\":"
            << catalog->entries().size()
            << ",\"refused_rows\":" << catalog->refused_rows() << ",\"cars\":[";
        bool first = true;
        if (options.all) {
            for (const auto& entry : catalog->entries()) {
                if (entry.file_name.empty() ||
                    !fs::is_regular_file(options.bank_root / "Vehicules" /
                                         (entry.file_name + ".bnk")))
                    continue;
                out << (first ? "" : ",");
                first = false;
                car_json(out, *catalog, entry, options);
            }
        } else {
            for (const auto& name : options.cars) {
                const auto entry = catalog->find(name, options.car_id);
                if (!entry)
                    throw std::runtime_error(entry.error());
                out << (first ? "" : ",");
                first = false;
                car_json(out, *catalog, **entry, options);
            }
        }
        out << "]}\n";
        std::cout << out.str();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "tdur_inspect_car_physics: " << error.what() << '\n';
        return 1;
    }
}
