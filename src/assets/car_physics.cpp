#include "tdur/assets/car_physics.hpp"

#include <bit>
#include <cmath>
#include <optional>
#include <utility>

namespace tdur::assets {
namespace {

std::unexpected<DatabaseError> fail(DatabaseErrorCode code, std::size_t offset,
                                    std::string detail) {
    return std::unexpected(DatabaseError{code, offset, std::move(detail)});
}

std::unexpected<CarDataError> refuse(CarDataErrorCode code, std::size_t offset,
                                     std::string detail) {
    return std::unexpected(CarDataError{code, offset, std::move(detail)});
}

std::uint32_t u32(std::span<const std::byte> bytes, std::size_t offset) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i)
        value |= std::to_integer<std::uint32_t>(bytes[offset + i]) << (i * 8U);
    return value;
}

float f32(std::span<const std::byte> bytes, std::size_t offset) {
    return std::bit_cast<float>(u32(bytes, offset));
}

// A column of that exact name and source symbol.
std::expected<std::size_t, DatabaseError>
column(const DatabaseTable& table, std::string_view name, char symbol) {
    const auto index = table.unique_column(name);
    if (!index)
        return std::unexpected(index.error());
    if (table.columns()[*index].type_symbol != symbol)
        return fail(DatabaseErrorCode::invalid_schema, *index,
                    "Column " + std::string(name) +
                        " has an unexpected source type symbol");
    return *index;
}

template <class Target, class Read>
std::expected<void, DatabaseError>
read_all(const DatabaseTable& table, std::size_t row,
         std::span<const std::pair<std::string_view, Target*>> fields,
         char symbol, Read read) {
    for (const auto& [name, target] : fields) {
        const auto index = column(table, name, symbol);
        if (!index)
            return std::unexpected(index.error());
        const auto value = read(row, *index);
        if (!value)
            return std::unexpected(value.error());
        *target = *value;
    }
    return {};
}

std::expected<void, DatabaseError>
read_integers(const DatabaseTable& table, std::size_t row,
              std::span<const std::pair<std::string_view, std::int64_t*>> f) {
    return read_all(table, row, f, 'i', [&](std::size_t r, std::size_t c) {
        return table.integer_value(r, c);
    });
}

std::expected<void, DatabaseError>
read_decimals(const DatabaseTable& table, std::size_t row,
              std::span<const std::pair<std::string_view, double*>> f) {
    return read_all(table, row, f, 'f', [&](std::size_t r, std::size_t c) {
        return table.decimal_value(r, c);
    });
}

std::expected<void, DatabaseError> read_text(const DatabaseTable& table,
                                             std::size_t row,
                                             std::string_view name, char symbol,
                                             std::string& target) {
    const auto index = column(table, name, symbol);
    if (!index)
        return std::unexpected(index.error());
    const auto value = table.value(row, *index);
    if (!value)
        return std::unexpected(value.error());
    target = std::string(*value);
    return {};
}

} // namespace

std::expected<StoredCarChassis, DatabaseError>
read_stored_car_chassis(const DatabaseTable& table, std::size_t row) {
    if (table.topic() != "TDU_CarPhysicsData")
        return fail(DatabaseErrorCode::invalid_schema, 0,
                    "Expected the original CarPhysicsData topic");
    StoredCarChassis r;
    if (auto ok = read_text(table, row, "REF", 'x', r.reference_token); !ok)
        return std::unexpected(ok.error());
    if (auto ok = read_text(table, row, "Default_Rims", 'r',
                            r.default_rims_reference);
        !ok)
        return std::unexpected(ok.error());
    const std::pair<std::string_view, std::int64_t*> integers[] = {
        {"ID_Car", &r.car_id},
        {"Width", &r.width},
        {"Lenght", &r.length},
        {"Height", &r.height},
        {"Track_Front", &r.track_front},
        {"Track_Back", &r.track_back},
        {"WheelBase", &r.wheelbase},
        {"OverHang_Front", &r.overhang_front},
        {"OverHang_Rear", &r.overhang_rear},
        {"Brakes_Dim_Front", &r.brakes_dim_front},
        {"Brakes_Dim_Rear", &r.brakes_dim_rear},
        {"Ride_Height_Front", &r.ride_height_front_raw},
        {"Ride_Height_Rear", &r.ride_height_rear_raw},
        {"Ride_Height_Max_Front", &r.ride_height_max_front_raw},
        {"Ride_Height_Max_Rear", &r.ride_height_max_rear_raw},
        {"Suspension_Lenght_Front", &r.suspension_length_front_raw},
        {"Suspension_Lenght_Rear", &r.suspension_length_rear_raw},
        {"Suspension_Rate_Front", &r.suspension_rate_front_raw},
        {"Suspension_Rate_Rear", &r.suspension_rate_rear_raw},
        {"Damper_Rate_Front", &r.damper_rate_front_raw},
        {"Damper_Rate_Rear", &r.damper_rate_rear_raw},
        {"Gravity_Center_Length", &r.gravity_center_length_raw},
        {"Gravity_Center_Height", &r.gravity_center_height_raw},
        {"SteerLock", &r.steer_lock_raw},
        {"Transmission_Primacy", &r.transmission_primacy_raw},
        {"Brake_Balance", &r.brake_balance_raw},
        {"coef_grip", &r.coef_grip_raw},
        {"coef_overturning", &r.coef_overturning_raw},
        {"coef_accel", &r.coef_accel_raw},
        {"coef_brake", &r.coef_brake_raw},
        {"Handling", &r.handling_raw},
        {"coef_suspension", &r.coef_suspension_raw},
        {"coef_sharpness", &r.coef_sharpness_raw},
    };
    if (auto ok = read_integers(table, row, integers); !ok)
        return std::unexpected(ok.error());
    const std::pair<std::string_view, double*> decimals[] = {
        {"Cx_Length", &r.cx_length_raw},
        {"Cx_Height", &r.cx_height_raw},
        {"Acceleration_0_100_kmh", &r.acceleration_0_100_kmh},
        {"Top_Speed_kmh", &r.top_speed_kmh},
        {"t0_to_1000m_sec", &r.t0_to_1000m_sec},
        {"Braking_100_0_kmh", &r.braking_100_0_kmh_raw},
    };
    if (auto ok = read_decimals(table, row, decimals); !ok)
        return std::unexpected(ok.error());
    return r;
}

std::expected<StoredRim, DatabaseError>
read_stored_rim(const DatabaseTable& table, std::size_t row) {
    if (table.topic() != "TDU_Rims")
        return fail(DatabaseErrorCode::invalid_schema, 0,
                    "Expected the original Rims topic");
    StoredRim r;
    if (auto ok = read_text(table, row, "REF", 'x', r.reference_token); !ok)
        return std::unexpected(ok.error());
    const std::pair<std::string_view, std::int64_t*> integers[] = {
        {"Largeur_Front", &r.front.largeur},
        {"Hauteur_Front", &r.front.hauteur},
        {"Diameter_Front", &r.front.diameter},
        {"Largeur_Rear", &r.rear.largeur},
        {"Hauteur_Rear", &r.rear.hauteur},
        {"Diameter_Rear", &r.rear.diameter},
    };
    if (auto ok = read_integers(table, row, integers); !ok)
        return std::unexpected(ok.error());
    return r;
}

std::expected<std::size_t, DatabaseError>
row_of_reference(const DatabaseTable& table, std::string_view reference) {
    const auto index = column(table, "REF", 'x');
    if (!index)
        return std::unexpected(index.error());
    std::optional<std::size_t> found;
    for (std::size_t row = 0; row < table.rows().size(); ++row) {
        const auto value = table.value(row, *index);
        if (!value || *value != reference)
            continue;
        if (found)
            return fail(DatabaseErrorCode::ambiguous_reference, row,
                        "REF " + std::string(reference) + " is on two rows");
        found = row;
    }
    if (!found)
        return fail(DatabaseErrorCode::reference_not_found, 0,
                    "REF " + std::string(reference) + " is absent");
    return *found;
}

TorqueCurvePoint TorqueCurve::peak_torque() const noexcept {
    TorqueCurvePoint best{};
    for (const auto& point : points)
        if (point.torque_nm > best.torque_nm)
            best = point;
    return best;
}

TorqueCurvePoint TorqueCurve::peak_power() const noexcept {
    TorqueCurvePoint best{};
    double power = 0;
    for (const auto& point : points) {
        const double p = double(point.speed_rad_s) * double(point.torque_nm);
        if (p > power) {
            power = p;
            best = point;
        }
    }
    return best;
}

std::expected<TorqueCurve, CarDataError>
parse_torque_curve_plaintext(std::span<const std::byte> plaintext) {
    if (plaintext.size() < 4)
        return refuse(CarDataErrorCode::truncated, 0,
                      "A torque curve starts with a DWORD count");
    const std::uint32_t count = u32(plaintext, 0);
    if (count < 2 || count > 256)
        return refuse(CarDataErrorCode::invalid_count, 0,
                      "Torque curve count outside 2..256");
    const std::size_t end = 4 + std::size_t(count) * 8;
    if (end > plaintext.size())
        return refuse(CarDataErrorCode::truncated, plaintext.size(),
                      "Torque curve shorter than its count");
    if (plaintext.size() - end >= 64)
        return refuse(CarDataErrorCode::invalid_count, end,
                      "64 or more bytes follow the torque curve");
    TorqueCurve curve;
    curve.points.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t at = 4 + i * 8;
        const TorqueCurvePoint point{f32(plaintext, at),
                                     f32(plaintext, at + 4)};
        const bool speed_ok =
            std::isfinite(point.speed_rad_s) && point.speed_rad_s >= 0 &&
            point.speed_rad_s <= 5000 &&
            (curve.points.empty() ||
             point.speed_rad_s > curve.points.back().speed_rad_s);
        if (!speed_ok)
            return refuse(CarDataErrorCode::invalid_value, at,
                          "Torque curve speeds must be finite, >= 0, "
                          "strictly increasing and at most 5000 rad/s");
        if (!std::isfinite(point.torque_nm) || point.torque_nm < 0 ||
            point.torque_nm > 100000)
            return refuse(CarDataErrorCode::invalid_value, at + 4,
                          "Torque curve torques must be finite in "
                          "[0, 100000] N m");
        curve.points.push_back(point);
    }
    if (curve.peak_torque().torque_nm <= 0)
        return refuse(CarDataErrorCode::invalid_value, 4,
                      "Torque curve without any positive torque");
    curve.trailing_bytes = plaintext.size() - end;
    return curve;
}

std::expected<TorqueCurve, CarDataError>
parse_torque_curve_asset(std::span<const std::byte> stored,
                         const DatabaseAssetKey& key) {
    DatabaseLimits limits;
    limits.max_bytes = 4096;
    const auto plain = decode_database_resource(stored, key, limits);
    if (!plain)
        return refuse(CarDataErrorCode::invalid_ciphertext,
                      plain.error().offset, plain.error().detail);
    return parse_torque_curve_plaintext(*plain);
}

std::expected<PacejkaTireModel, CarDataError>
parse_pacejka_tire_model(std::span<const std::byte> bytes) {
    constexpr std::string_view magic = "PACEJKA TIRE FLE ";
    if (bytes.size() != 384)
        return refuse(CarDataErrorCode::truncated, bytes.size(),
                      "A tyre model holds 384 bytes");
    for (std::size_t i = 0; i < 20; ++i) {
        const char expected = i < magic.size() ? magic[i] : '\0';
        if (std::to_integer<char>(bytes[i]) != expected)
            return refuse(CarDataErrorCode::invalid_magic, i,
                          "Tyre model header differs from "
                          "\"PACEJKA TIRE FLE \" and three NUL");
    }
    PacejkaTireModel model;
    std::size_t at = 0x14;
    const auto next = [&]() {
        const float value = f32(bytes, at);
        at += 4;
        return value;
    };
    model.value_14 = next();
    for (auto& value : model.values_18)
        value = next();
    for (auto& value : model.values_44)
        value = next();
    for (auto& value : model.table_80)
        value = next();
    for (auto& value : model.table_100)
        value = next();
    for (std::size_t offset = 0x14; offset < 384; offset += 4)
        if (!std::isfinite(f32(bytes, offset)))
            return refuse(CarDataErrorCode::invalid_value, offset,
                          "Tyre model values must be finite");
    return model;
}

} // namespace tdur::assets
