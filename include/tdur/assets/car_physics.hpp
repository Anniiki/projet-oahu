#pragma once

#include "tdur/assets/database.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::assets {

// Physical parameters of the cars in the original data files:
// the chassis columns of TDU_CarPhysicsData, the tyre designations of
// TDU_Rims, the full-load torque curve of each vehicle bank (.btrq) and
// the Pacejka tyre models of Physics/tires.bnk. Values keep their stored
// scale; a unit is stated only where the column name or a measurement gives
// it (docs/evidence/car_physics.md). Nothing here says how the original
// vehicle simulation uses them.

// Chassis, suspension, aerodynamic, brake and published-figure columns of
// one TDU_CarPhysicsData row. The drivetrain columns are read by
// read_stored_car_drivetrain (database.hpp).
struct StoredCarChassis {
    std::string reference_token;        // REF
    std::int64_t car_id{};              // ID_Car
    std::string default_rims_reference; // Default_Rims, a REF of TDU_Rims
    // Width, Lenght, Height, Track_Front, Track_Back, WheelBase,
    // OverHang_Front, OverHang_Rear: stored values (mm for Width and
    // WheelBase, which the observation mod found in metres in memory).
    std::int64_t width{};
    std::int64_t length{};
    std::int64_t height{};
    std::int64_t track_front{};
    std::int64_t track_back{};
    std::int64_t wheelbase{};
    std::int64_t overhang_front{};
    std::int64_t overhang_rear{};
    std::int64_t brakes_dim_front{}; // Brakes_Dim_Front
    std::int64_t brakes_dim_rear{};  // Brakes_Dim_Rear
    // Units and engine semantics unknown: raw stored values.
    std::int64_t ride_height_front_raw{};
    std::int64_t ride_height_rear_raw{};
    std::int64_t ride_height_max_front_raw{};
    std::int64_t ride_height_max_rear_raw{};
    std::int64_t suspension_length_front_raw{}; // Suspension_Lenght_Front
    std::int64_t suspension_length_rear_raw{};  // Suspension_Lenght_Rear
    std::int64_t suspension_rate_front_raw{};
    std::int64_t suspension_rate_rear_raw{};
    std::int64_t damper_rate_front_raw{};
    std::int64_t damper_rate_rear_raw{};
    std::int64_t gravity_center_length_raw{};
    std::int64_t gravity_center_height_raw{};
    double cx_length_raw{};
    double cx_height_raw{};
    std::int64_t steer_lock_raw{};
    std::int64_t transmission_primacy_raw{};
    std::int64_t brake_balance_raw{};
    std::int64_t coef_grip_raw{};
    std::int64_t coef_overturning_raw{};
    std::int64_t coef_accel_raw{};
    std::int64_t coef_brake_raw{};
    std::int64_t handling_raw{};
    std::int64_t coef_suspension_raw{};
    std::int64_t coef_sharpness_raw{};
    // Published figures of the car (stored scale), for comparison only.
    double acceleration_0_100_kmh{};
    double top_speed_kmh{};
    double t0_to_1000m_sec{};
    double braking_100_0_kmh_raw{};
};

// Exact original names and type symbols; refused when a column is missing,
// duplicated, of another symbol, or holds a malformed number.
[[nodiscard]] std::expected<StoredCarChassis, DatabaseError>
read_stored_car_chassis(const DatabaseTable& table, std::size_t row);

// Tyre designation of a TDU_Rims row: Largeur (width), Hauteur (aspect
// ratio) and Diameter (rim), as stored, like the 265/40 R18 of a tyre.
struct StoredTyreSize {
    std::int64_t largeur{};
    std::int64_t hauteur{};
    std::int64_t diameter{};
};
struct StoredRim {
    std::string reference_token; // REF
    StoredTyreSize front;
    StoredTyreSize rear;
};
[[nodiscard]] std::expected<StoredRim, DatabaseError>
read_stored_rim(const DatabaseTable& table, std::size_t row);

// The row of a REF value; refused when it is absent or on two rows.
[[nodiscard]] std::expected<std::size_t, DatabaseError>
row_of_reference(const DatabaseTable& table, std::string_view reference);

// Full-load torque curve of a vehicle bank (member <car>.btrq): the database
// resource encoding (decode_database_resource), then a little-endian DWORD
// count and count pairs of float32 (engine speed in rad/s, torque in N m).
// The units are those whose peaks equal the Torque_Nm at Torque_RPM and the
// Power_bhp at Power_RPM columns of the same car (evidence note). Bytes
// after the last pair are counted, never interpreted.
struct TorqueCurvePoint {
    float speed_rad_s{};
    float torque_nm{};
};
struct TorqueCurve {
    std::vector<TorqueCurvePoint> points;
    std::size_t trailing_bytes{};
    // First point of the highest torque, and of the highest speed x torque.
    [[nodiscard]] TorqueCurvePoint peak_torque() const noexcept;
    [[nodiscard]] TorqueCurvePoint peak_power() const noexcept;
};
enum class CarDataErrorCode {
    invalid_ciphertext,
    truncated,
    invalid_count,
    invalid_value,
    invalid_magic,
};
struct CarDataError {
    CarDataErrorCode code{};
    std::size_t offset{};
    std::string detail;
};
// Limits of the reader (modern refusals, not the game's tolerance): 2 to 256
// points, fewer than 64 trailing bytes, speeds finite, the first >= 0, then
// strictly increasing up to 5000 rad/s, torques finite in [0, 100000].
[[nodiscard]] std::expected<TorqueCurve, CarDataError>
parse_torque_curve_plaintext(std::span<const std::byte> plaintext);
[[nodiscard]] std::expected<TorqueCurve, CarDataError>
parse_torque_curve_asset(std::span<const std::byte> stored,
                         const DatabaseAssetKey& key);

// One model of Physics/tires.bnk (members tire1 to tire6, .bpjka, 384
// bytes): the 17 characters "PACEJKA TIRE FLE " and three NUL, then 91
// little-endian float32, named by their offsets. Their roles are not
// reconstructed: the eleven values at 0x18 and the fifteen at 0x44 fall in
// the ranges of the longitudinal b0..b10 and lateral a0..a14 coefficients
// of the Pacejka 1989 formula (identification, see the evidence note);
// table_80 and table_100 hold 32 values each. Which car uses which model is
// not known.
struct PacejkaTireModel {
    float value_14{};
    std::array<float, 11> values_18{};
    std::array<float, 15> values_44{};
    std::array<float, 32> table_80{};
    std::array<float, 32> table_100{};
};
[[nodiscard]] std::expected<PacejkaTireModel, CarDataError>
parse_pacejka_tire_model(std::span<const std::byte> bytes);

} // namespace tdur::assets
