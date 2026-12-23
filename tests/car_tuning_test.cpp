// Tuning of the inspection vehicle model from a car's data, on
// synthetic rows: sources of the fields, data-only mode, drive layouts,
// tyre radius, refusals, and the torque curve inside the model.
#include "fixtures/car_physics_fixture.hpp"
#include "tdur/physics/car_tuning.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace tdur;
using namespace tdur::physics;
namespace fx = tdur::fixtures;

namespace {
unsigned checks = 0;
unsigned failures = 0;
void check(bool value, const char* description) {
    ++checks;
    if (!value) {
        ++failures;
        std::cerr << "FAIL " << description << '\n';
    }
}
bool near(double a, double b, double tolerance = 1e-9) {
    return std::abs(a - b) <= tolerance;
}

constexpr double Pi = 3.14159265358979323846;

struct Car {
    assets::StoredCarDrivetrain drivetrain;
    assets::StoredCarChassis chassis;
};

Car car_of(const fx::CarRow& row) {
    const auto bytes = fx::car_bytes(fx::car_table({row}));
    const auto table = assets::DatabaseTable::parse_plaintext(bytes);
    if (!table)
        throw std::runtime_error("fixture refused");
    auto d = assets::read_stored_car_drivetrain(*table, 0);
    auto c = assets::read_stored_car_chassis(*table, 0);
    if (!d || !c)
        throw std::runtime_error("fixture row refused");
    return {std::move(*d), std::move(*c)};
}

assets::TorqueCurve curve_of(const std::vector<std::pair<float, float>>& p) {
    auto curve = assets::parse_torque_curve_plaintext(fx::curve_plaintext(p));
    if (!curve)
        throw std::runtime_error("curve fixture refused");
    return std::move(*curve);
}

const TuningField* field(const CarTuning& t, std::string_view name) {
    for (const auto& f : t.fields)
        if (f.name == name)
            return &f;
    return nullptr;
}

bool source_is(const CarTuning& t, std::string_view name, TuningSource s) {
    const auto* f = field(t, name);
    return f != nullptr && f->source == s;
}

const assets::StoredRim rims{"910001", {245, 40, 19}, {275, 35, 19}};

void tyres_and_layouts() {
    const auto r = tyre_radius_m({265, 40, 18});
    check(r && near(*r, 0.2286 + 0.106), "265/40 R18 radius");
    check(!tyre_radius_m({40, 40, 18}) && !tyre_radius_m({205, 5, 16}) &&
              !tyre_radius_m({205, 55, 40}),
          "implausible designations refused");
    check(drive_layout_of_token("56356917") == DriveLayout::front &&
              drive_layout_of_token("55356917") == DriveLayout::rear &&
              drive_layout_of_token("54356917") == DriveLayout::four_wheels &&
              drive_layout_of_token("58356917") == DriveLayout::four_wheels &&
              drive_layout_of_token("57356917") == DriveLayout::unknown,
          "drive tokens");
    check(drive_layout_name(DriveLayout::rear) == "rear", "layout names");
}

void full_mapping() {
    const auto car = car_of({});
    const auto curve = curve_of(fx::synthetic_curve());
    const auto plain =
        tune_from_car_data({&car.drivetrain, &car.chassis, &rims, &curve});
    check(plain &&
              plain->tuning.drag_n_per_m2s2 ==
                  VehicleTuning{}.drag_n_per_m2s2 &&
              source_is(*plain, "drag_n_per_m2s2", TuningSource::inspection) &&
              std::ranges::count(plain->notes,
                                 std::string("drag reading 0.5016 not "
                                             "applied")) == 1,
          "drag reading off by default, its value noted");
    CarTuningOptions with_drag;
    with_drag.drag_reading = true;
    const auto tuned = tune_from_car_data(
        {&car.drivetrain, &car.chassis, &rims, &curve}, with_drag);
    check(tuned.has_value(), "synthetic car tuned");
    if (!tuned)
        return;
    const auto& t = tuned->tuning;
    check(t.mass_kg == 1250 && t.red_line_rpm == 7100 && t.gear_count == 6 &&
              near(t.final_drive, 3.8) && near(t.gear_ratios[0], 3.2) &&
              near(t.gear_ratios[5], 0.68) && t.gear_ratios[6] == 0,
          "mass, red line, ratios, final drive");
    check(source_is(*tuned, "mass_kg", TuningSource::data) &&
              source_is(*tuned, "gear_ratio_6", TuningSource::data) &&
              source_is(*tuned, "final_drive", TuningSource::data),
          "data fields declared as data");
    check(t.torque_curve_points == 7 &&
              near(t.torque_curve[3].rpm, 450.0 * 60.0 / (2 * Pi)) &&
              t.torque_curve[3].torque_nm == 300 && t.peak_torque_nm == 300 &&
              t.torque_curve[6].torque_nm == 0,
          "curve converted from rad/s to rpm, peak from the curve");
    check(t.front_drive_share == 0.0 &&
              source_is(*tuned, "front_drive_share", TuningSource::data) &&
              tuned->layout == DriveLayout::rear,
          "rear-driven from the Drive token");
    check(tuned->wheel_radius_m &&
              near(*tuned->wheel_radius_m, 0.2413 + 0.09625) &&
              source_is(*tuned, "wheel_radius_m", TuningSource::reading),
          "radius of the driven (rear) axle, as a reading");
    check(near(t.drag_n_per_m2s2, 0.5 * 1.225 * 0.35 * 1.8 * 1.3) &&
              source_is(*tuned, "drag_n_per_m2s2", TuningSource::reading),
          "drag reading from Cx_Length, Width and Height");
    check(near(t.front_brake_share, 0.58) &&
              source_is(*tuned, "front_brake_share", TuningSource::reading),
          "brake balance reading");
    check(t.friction == VehicleTuning{}.friction &&
              source_is(*tuned, "friction", TuningSource::inspection) &&
              source_is(*tuned, "spring_n_per_m", TuningSource::inspection),
          "unmapped fields stay inspection values, declared");
    check(tuned->notes.size() >= 3, "consistency notes written");
    bool tyre_note = false, torque_note = false;
    for (const auto& note : tuned->notes) {
        tyre_note = tyre_note ||
                    note.starts_with("tyres front 245/40 R19, 0.3393 m; rear "
                                     "275/35 R19, 0.337");
        torque_note =
            torque_note || note == "curve peak torque 300.0 N m at 4297 rpm; "
                                   "Torque_Nm 290 at 4300";
    }
    check(tyre_note && torque_note, "notes state the tyres and the peaks");
}

void data_only_and_layouts() {
    const auto car = car_of({});
    CarTuningOptions strict;
    strict.readings = false;
    const auto tuned = tune_from_car_data(
        {&car.drivetrain, &car.chassis, &rims, nullptr}, strict);
    check(tuned && !tuned->wheel_radius_m &&
              tuned->tuning.drag_n_per_m2s2 ==
                  VehicleTuning{}.drag_n_per_m2s2 &&
              tuned->tuning.front_brake_share ==
                  VehicleTuning{}.front_brake_share &&
              source_is(*tuned, "drag_n_per_m2s2", TuningSource::inspection),
          "data-only mode keeps the readings out");
    check(tuned && tuned->tuning.torque_curve_points == 0 &&
              tuned->tuning.peak_torque_nm == 290 &&
              tuned->tuning.torque_rpm == 4300 &&
              tuned->tuning.power_rpm == 6100,
          "no curve: stored peaks for the inspection shape");

    const auto front = car_of({{"Drive", "56356917"}});
    const auto f =
        tune_from_car_data({&front.drivetrain, &front.chassis, &rims, nullptr});
    check(f && f->tuning.front_drive_share == 1.0 && f->wheel_radius_m &&
              near(*f->wheel_radius_m, 0.2413 + 0.098),
          "front-driven: front radius");
    const auto four = car_of({{"Drive", "54356917"}});
    const auto a =
        tune_from_car_data({&four.drivetrain, &four.chassis, &rims, nullptr});
    check(a && a->tuning.front_drive_share == 0.5 &&
              source_is(*a, "front_drive_share", TuningSource::inspection) &&
              near(*a->wheel_radius_m, 0.2413 + (0.098 + 0.09625) / 2),
          "four wheels: split stays inspection, mean radius");
    for (const auto token :
         {"54356917", "58356917", "56356917", "55356917", "1234"}) {
        auto sample =
            car_of({{"Drive", token}, {"Transmission_Primacy", "40"}});
        const auto mapped =
            tune_from_car_data({&sample.drivetrain, &sample.chassis});
        const auto exact =
            tune_from_car_data({&sample.drivetrain, &sample.chassis}, {false});
        const auto layout = drive_layout_of_token(token);
        if (layout == DriveLayout::four_wheels) {
            check(mapped && near(mapped->tuning.front_drive_share, .4) &&
                      source_is(*mapped, "front_drive_share",
                                TuningSource::reading),
                  "primacy on AWD only");
            check(exact && near(exact->tuning.front_drive_share, .5),
                  "exact split unchanged");
            sample.chassis.transmission_primacy_raw = 100;
            const auto invalid =
                tune_from_car_data({&sample.drivetrain, &sample.chassis});
            check(invalid && near(invalid->tuning.front_drive_share, .5),
                  "unsupported AWD percentage");
        } else
            check(mapped && exact &&
                      mapped->tuning.front_drive_share ==
                          exact->tuning.front_drive_share,
                  "other layouts ignore primacy");
    }
    const auto unknown = car_of({{"Drive", "1234"}});
    const auto u = tune_from_car_data(
        {&unknown.drivetrain, &unknown.chassis, nullptr, nullptr});
    check(u && u->layout == DriveLayout::unknown && !u->wheel_radius_m &&
              source_is(*u, "front_drive_share", TuningSource::inspection),
          "unknown token and no rims: inspection values kept");
}

void refusals() {
    const auto heavy = car_of({{"Weight_Kg", "10"}});
    check(!tune_from_car_data({&heavy.drivetrain, &heavy.chassis}),
          "mass under 30 kg refused");
    const auto ratios = car_of({{"Gear_ratio_3", "2,5"}});
    check(!tune_from_car_data({&ratios.drivetrain, &ratios.chassis}),
          "increasing ratios refused");
    const auto gears = car_of({{"Nb_Gears", "0"}});
    check(!tune_from_car_data({&gears.drivetrain, &gears.chassis}),
          "no gear refused");
    const auto drive = car_of({{"Final_Drive_Ratio", "0"}});
    check(!tune_from_car_data({&drive.drivetrain, &drive.chassis}),
          "zero final drive refused");
    const auto red = car_of({{"Red_Line", "500"}});
    check(!tune_from_car_data({&red.drivetrain, &red.chassis}),
          "red line under 1000 refused");
    // Without a curve, the inspection shape needs torque < power < red.
    const auto order = car_of({{"Power_RPM", "7100"}});
    check(!tune_from_car_data({&order.drivetrain, &order.chassis}),
          "no curve and power at the red line refused by the model");
    const auto curve = curve_of(fx::synthetic_curve());
    check(
        tune_from_car_data({&order.drivetrain, &order.chassis, nullptr, &curve})
            .has_value(),
        "with a curve, power at the red line accepted");
    const auto narrow = car_of({{"Track_Front", "100"}});
    check(!tune_from_car_data({&narrow.drivetrain, &narrow.chassis}),
          "a track of 0.1 m (two wheels) refused");
    check(!tune_from_car_data({}), "missing rows refused");
}

class Flat final : public GroundPort {
  public:
    std::optional<GroundContact> ground(double, double) const override {
        return GroundContact{};
    }
};

VehicleGeometry geometry() {
    VehicleGeometry g;
    g.wheel_radius = 0.32;
    g.wheel_centres = {Vector3{-0.75, 0.32, 1.25}, Vector3{0.75, 0.32, 1.25},
                       Vector3{-0.75, 0.32, -1.25}, Vector3{0.75, 0.32, -1.25}};
    return g;
}

double speed_after(const VehicleTuning& tuning, double seconds) {
    auto vehicle = DriveVehicle::create(geometry(), tuning);
    if (!vehicle)
        throw std::runtime_error("vehicle refused: " + vehicle.error().detail);
    const Flat flat;
    if (!vehicle->place(0, 0, 0, flat))
        throw std::runtime_error("placement refused");
    VehicleInputs in;
    in.throttle = 1;
    for (int i = 0; i < int(seconds * 90); ++i)
        if (!vehicle->step(in, 1.0 / 90, flat))
            throw std::runtime_error("step refused");
    return vehicle->telemetry().forward_speed;
}

void curve_in_model() {
    VehicleTuning shape; // Inspection shape, peak 320 N m.
    VehicleTuning flat_curve;
    flat_curve.torque_curve[0] = {0, 320};
    flat_curve.torque_curve[1] = {7000, 320};
    flat_curve.torque_curve_points = 2;
    const double v_shape = speed_after(shape, 2.0);
    const double v_curve = speed_after(flat_curve, 2.0);
    check(v_curve > v_shape,
          "a flat 320 N m curve pulls harder than the shape below 4000 rpm");
    VehicleTuning weak = flat_curve;
    weak.torque_curve[0].torque_nm = 160;
    weak.torque_curve[1].torque_nm = 160;
    check(speed_after(weak, 2.0) < v_curve, "half the curve, slower");
    check(speed_after(flat_curve, 2.0) == v_curve,
          "deterministic with a curve");
    VehicleTuning one = flat_curve;
    one.torque_curve_points = 1;
    check(!DriveVehicle::create(geometry(), one), "one point refused");
    VehicleTuning back = flat_curve;
    back.torque_curve[1].rpm = 0;
    check(!DriveVehicle::create(geometry(), back), "repeated rpm refused");
    VehicleTuning zero = flat_curve;
    zero.torque_curve[0].torque_nm = 0;
    zero.torque_curve[1].torque_nm = 0;
    check(!DriveVehicle::create(geometry(), zero), "no torque refused");
    VehicleTuning many = flat_curve;
    many.torque_curve_points = std::uint32_t(MaxEnginePoints + 1);
    check(!DriveVehicle::create(geometry(), many), "65 points refused");
    VehicleTuning negative = flat_curve;
    negative.torque_curve[0].torque_nm = -1;
    check(!DriveVehicle::create(geometry(), negative),
          "negative torque refused");
}
} // namespace

int main() {
    try {
        tyres_and_layouts();
        full_mapping();
        data_only_and_layouts();
        refusals();
        curve_in_model();
    } catch (const std::exception& error) {
        std::cerr << "FAIL exception " << error.what() << '\n';
        ++failures;
    }
    std::cout << checks - failures << '/' << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
