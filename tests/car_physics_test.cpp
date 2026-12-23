// Reader of the cars' physical data on synthetic resources: the
// chassis columns of TDU_CarPhysicsData, the tyre designations of TDU_Rims,
// the .btrq torque curves and the Pacejka tyre models, with their refusals.
#include "fixtures/car_physics_fixture.hpp"
#include "tdur/assets/car_physics.hpp"

#include <bit>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

using namespace tdur::assets;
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

DatabaseTable table_of(const std::string& text) {
    const auto bytes = fx::car_bytes(text);
    auto table = DatabaseTable::parse_plaintext(bytes);
    if (!table)
        throw std::runtime_error("fixture refused: " + table.error().detail);
    return std::move(*table);
}

std::string replaced(std::string text, const std::string& from,
                     const std::string& to) {
    const auto at = text.find(from);
    if (at == std::string::npos)
        throw std::runtime_error("fixture text not found");
    return text.replace(at, from.size(), to);
}

void chassis_rows() {
    const auto table = table_of(fx::car_table(
        {{}, {{"REF", "900002"}, {"Width", "1750"}, {"Cx_Length", "0.41"}}}));
    const auto c = read_stored_car_chassis(table, 0);
    check(c.has_value(), "synthetic chassis row read");
    if (!c)
        return;
    check(c->reference_token == "900001" && c->car_id == 501 &&
              c->default_rims_reference == "910001",
          "identity and the rims reference");
    check(c->width == 1800 && c->length == 4310 && c->height == 1300 &&
              c->track_front == 1500 && c->track_back == 1490 &&
              c->wheelbase == 2500 && c->overhang_front == 900,
          "dimensions at stored scale");
    check(c->suspension_length_front_raw == 110 &&
              c->suspension_rate_rear_raw == 72 &&
              c->damper_rate_front_raw == 66 &&
              c->gravity_center_length_raw == 52 && c->steer_lock_raw == 40 &&
              c->brake_balance_raw == 58 && c->coef_grip_raw == 990 &&
              c->coef_sharpness_raw == 102,
          "raw columns kept without units");
    check(std::abs(c->cx_length_raw - 0.35) < 1e-12 &&
              std::abs(c->acceleration_0_100_kmh - 6.1) < 1e-12 &&
              std::abs(c->top_speed_kmh - 240) < 1e-12 &&
              std::abs(c->t0_to_1000m_sec - 26.1) < 1e-12,
          "decimal comma read");
    const auto second = read_stored_car_chassis(table, 1);
    check(second && second->width == 1750 &&
              std::abs(second->cx_length_raw - 0.41) < 1e-12,
          "second row and decimal point");
    const auto drivetrain = read_stored_car_drivetrain(table, 0);
    check(drivetrain && drivetrain->weight_kg == 1250 &&
              drivetrain->drive_resource_token == "55356917" &&
              std::abs(drivetrain->final_drive_ratio - 3.8) < 1e-12,
          "the drivetrain projection reads the same synthetic row");
    check(!read_stored_car_chassis(table, 2), "row out of range refused");
}

void chassis_refusals() {
    const auto base = fx::car_table({{}});
    const auto missing = table_of(fx::car_table({{}}, {"Track_Back"}));
    const auto r1 = read_stored_car_chassis(missing, 0);
    check(!r1 && r1.error().code == DatabaseErrorCode::column_not_found,
          "missing column refused");
    const auto symbol = table_of(replaced(base, "{Width} i", "{Width} f"));
    const auto r2 = read_stored_car_chassis(symbol, 0);
    check(!r2 && r2.error().code == DatabaseErrorCode::invalid_schema,
          "unexpected symbol refused");
    const auto bad = table_of(fx::car_table({{{"Height", "13a0"}}}));
    const auto r3 = read_stored_car_chassis(bad, 0);
    check(!r3 && r3.error().code == DatabaseErrorCode::invalid_number,
          "malformed number refused");
    const auto twice = table_of(
        replaced(replaced(base, "{Lenght} i", "{Lenght} i\r\r\n{Height} i"),
                 "4310;", "4310;1;"));
    const auto r4 = read_stored_car_chassis(twice, 0);
    check(!r4 && r4.error().code == DatabaseErrorCode::ambiguous_column,
          "duplicated column refused");
    const auto rims =
        table_of(fx::rims_table({{"910001", {1, 2, 3, 4, 5, 6}}}));
    check(!read_stored_car_chassis(rims, 0), "another topic refused");
}

void rims() {
    const auto table =
        table_of(fx::rims_table({{"910001", {245, 40, 19, 275, 35, 19}},
                                 {"910002", {205, 55, 16, 205, 55, 16}},
                                 {"910002", {1, 1, 1, 1, 1, 1}}}));
    const auto row = row_of_reference(table, "910001");
    check(row && *row == 0, "reference found");
    const auto rim = read_stored_rim(table, 0);
    check(rim && rim->reference_token == "910001" &&
              rim->front.largeur == 245 && rim->front.hauteur == 40 &&
              rim->front.diameter == 19 && rim->rear.largeur == 275 &&
              rim->rear.hauteur == 35 && rim->rear.diameter == 19,
          "tyre designations front and rear");
    const auto twice = row_of_reference(table, "910002");
    check(!twice &&
              twice.error().code == DatabaseErrorCode::ambiguous_reference,
          "reference on two rows refused");
    const auto absent = row_of_reference(table, "910009");
    check(!absent &&
              absent.error().code == DatabaseErrorCode::reference_not_found,
          "absent reference refused");
    const auto cars = table_of(fx::car_table({{}}));
    check(!read_stored_rim(cars, 0), "rims reader refuses the car table");
}

void curves() {
    const auto points = fx::synthetic_curve();
    const auto curve =
        parse_torque_curve_plaintext(fx::curve_plaintext(points));
    check(curve && curve->points.size() == points.size() &&
              curve->trailing_bytes == 0,
          "synthetic curve read");
    if (!curve)
        return;
    check(curve->points[3].speed_rad_s == 450.0f &&
              curve->points[3].torque_nm == 300.0f &&
              curve->points.back().torque_nm == 0.0f,
          "points kept as stored");
    check(curve->peak_torque().speed_rad_s == 450.0f &&
              curve->peak_torque().torque_nm == 300.0f,
          "peak torque");
    check(curve->peak_power().speed_rad_s == 600.0f,
          "peak power (600 x 270 > 450 x 300)");
    const auto trailing =
        parse_torque_curve_plaintext(fx::curve_plaintext(points, 20));
    check(trailing && trailing->trailing_bytes == 20,
          "trailing bytes counted, not interpreted");
    check(!parse_torque_curve_plaintext(fx::curve_plaintext(points, 64)),
          "64 trailing bytes refused");
    check(!parse_torque_curve_plaintext(fx::curve_plaintext({{0.0f, 1.0f}})),
          "one point refused");
    check(!parse_torque_curve_plaintext(fx::curve_plaintext(points, 0, 8)),
          "count larger than the data refused");
    check(!parse_torque_curve_plaintext(fx::curve_plaintext(points, 0, 300)),
          "count over 256 refused");
    check(!parse_torque_curve_plaintext(fx::Bytes(3)), "three bytes refused");
    auto decreasing = points;
    decreasing[2].first = 100.0f;
    check(!parse_torque_curve_plaintext(fx::curve_plaintext(decreasing)),
          "speeds not increasing refused");
    auto equal = points;
    equal[2].first = equal[1].first;
    check(!parse_torque_curve_plaintext(fx::curve_plaintext(equal)),
          "equal speeds refused");
    auto negative = points;
    negative[0].first = -1.0f;
    check(!parse_torque_curve_plaintext(fx::curve_plaintext(negative)),
          "negative speed refused");
    auto below = points;
    below[4].second = -5.0f;
    check(!parse_torque_curve_plaintext(fx::curve_plaintext(below)),
          "negative torque refused");
    auto nan = points;
    nan[5].second = std::numeric_limits<float>::quiet_NaN();
    check(!parse_torque_curve_plaintext(fx::curve_plaintext(nan)),
          "NaN torque refused");
    auto fast = points;
    fast.back().first = 6000.0f;
    check(!parse_torque_curve_plaintext(fx::curve_plaintext(fast)),
          "speed over 5000 rad/s refused");
    check(!parse_torque_curve_plaintext(fx::curve_plaintext(
              {{0.0f, 0.0f}, {100.0f, 0.0f}, {200.0f, 0.0f}})),
          "curve without torque refused");

    const auto stored =
        fx::encode_resource(fx::curve_plaintext(points, 12), fx::SyntheticKey);
    const auto decoded = parse_torque_curve_asset(stored, fx::SyntheticKey);
    check(decoded && decoded->points.size() == points.size() &&
              decoded->points[4].torque_nm == 270.0f &&
              decoded->trailing_bytes == 12,
          "encoded synthetic curve decoded with its 12 trailing bytes");
    auto other = fx::SyntheticKey;
    other[2] ^= 1u;
    check(!parse_torque_curve_asset(stored, other), "another constant refused");
    check(!parse_torque_curve_asset(fx::Bytes(12), fx::SyntheticKey),
          "partial block refused");
}

fx::Bytes tyre_bytes() {
    fx::Bytes out(384);
    const std::string magic = "PACEJKA TIRE FLE ";
    for (std::size_t i = 0; i < magic.size(); ++i)
        out[i] = std::byte(static_cast<unsigned char>(magic[i]));
    for (std::size_t i = 0; i < 91; ++i)
        fx::put_u32(out, 0x14 + i * 4,
                    std::bit_cast<std::uint32_t>(float(i) * 0.5f + 1.0f));
    return out;
}

void tyres() {
    const auto model = parse_pacejka_tire_model(tyre_bytes());
    check(model.has_value(), "synthetic tyre model read");
    if (!model)
        return;
    check(model->value_14 == 1.0f && model->values_18[0] == 1.5f &&
              model->values_18[10] == 6.5f && model->values_44[0] == 7.0f &&
              model->values_44[14] == 14.0f && model->table_80[0] == 14.5f &&
              model->table_80[31] == 30.0f && model->table_100[0] == 30.5f &&
              model->table_100[31] == 46.0f,
          "values named by their offsets");
    auto magic = tyre_bytes();
    magic[3] = std::byte{'X'};
    check(!parse_pacejka_tire_model(magic), "another header refused");
    auto nul = tyre_bytes();
    nul[18] = std::byte{'Y'};
    check(!parse_pacejka_tire_model(nul), "header without its NUL refused");
    auto shorter = tyre_bytes();
    shorter.pop_back();
    check(!parse_pacejka_tire_model(shorter), "383 bytes refused");
    auto nan = tyre_bytes();
    fx::put_u32(
        nan, 0x100,
        std::bit_cast<std::uint32_t>(std::numeric_limits<float>::infinity()));
    check(!parse_pacejka_tire_model(nan), "infinite value refused");
}
} // namespace

int main() {
    try {
        chassis_rows();
        chassis_refusals();
        rims();
        curves();
        tyres();
    } catch (const std::exception& error) {
        std::cerr << "FAIL exception " << error.what() << '\n';
        ++failures;
    }
    std::cout << checks - failures << '/' << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
