#pragma once

#include "tdur/assets/car_physics.hpp"
#include "tdur/assets/database.hpp"
#include "tdur/physics/drive_vehicle.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::physics {

// Tuning of the inspection vehicle model from the data of one car.
//
// NEW POLICY. The model stays the inspection model
// (drive_vehicle.hpp), not the game's vehicle simulation; this mapping only
// replaces its inspection values where the car's data gives the quantity.
// Each field says where its value comes from:
//   data        a column whose unit is in its name or was measured
//               (Weight_Kg, Red_Line, Gear_ratio_n...), or the .btrq curve;
//   reading     a declared interpretation of a column whose engine meaning
//               is not reconstructed (tyre designation as a radius, Cx_Length
//               as a drag coefficient, Brake_Balance as a front percentage);
//   inspection  the original value, kept.
// See docs/evidence/car_tuning.md.
enum class TuningSource : std::uint8_t { inspection, data, reading };

struct TuningField {
    std::string name;
    TuningSource source{};
    double value{};
    std::string origin;
};

// The Drive column holds resource tokens; their texts in the language banks
// (DB_FR.bnk, DB_US.bnk) name the layout. Tokens, language-independent:
// 56356917 front, 55356917 rear, 54356917 and 58356917 four wheels.
enum class DriveLayout : std::uint8_t { unknown, front, rear, four_wheels };
[[nodiscard]] DriveLayout drive_layout_of_token(std::string_view token);
[[nodiscard]] std::string_view drive_layout_name(DriveLayout layout);

// Declared reading of a tyre designation (width/height R diameter, like
// 265/40 R18): unloaded radius = diameter x 25.4 / 2 + width x height /
// 100, in mm, returned in metres. Refused outside widths 50..500 mm, aspect
// 10..100 % and rims 8..30 in.
[[nodiscard]] std::optional<double>
tyre_radius_m(const assets::StoredTyreSize& size);

struct CarTuningInput {
    const assets::StoredCarDrivetrain* drivetrain{};
    const assets::StoredCarChassis* chassis{};
    const assets::StoredRim* rims{};    // May be null.
    const assets::TorqueCurve* curve{}; // May be null.
};

struct CarTuningOptions {
    // false: data fields only, the readings stay inspection values.
    bool readings = true;
    // The drag reading, off by default: on the straight-line bench of the
    // 102 cars of the local copy it moves the top speed away from the
    // published Top_Speed_kmh (median -7.1 %, against +0.5 % with the
    // inspection drag; car_tuning.md). Needs readings.
    bool drag_reading = false;
};

struct CarTuning {
    VehicleTuning tuning;
    // Rolling radius of the reading (driven axle, the mean of both axles
    // for four wheels); empty in data-only mode or without rims.
    std::optional<double> wheel_radius_m;
    DriveLayout layout{};
    std::vector<TuningField> fields;
    // Consistency checks and refused fields, in words.
    std::vector<std::string> notes;
};

// Standard sea-level air density used by the drag reading, kg/m^3.
inline constexpr double AirDensity = 1.225;

// Refused when a data value is outside physical bounds (mass 30..20000 kg,
// red line 1000..30000 rpm, 1..7 strictly decreasing positive ratios, final
// drive in (0, 20]), or when the result does not make a DriveVehicle.
[[nodiscard]] std::expected<CarTuning, VehicleError>
tune_from_car_data(const CarTuningInput& input,
                   const CarTuningOptions& options = {},
                   const VehicleTuning& base = {});

} // namespace tdur::physics
