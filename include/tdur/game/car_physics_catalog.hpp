#pragma once

#include "tdur/assets/bank_archive.hpp"
#include "tdur/assets/car_physics.hpp"
#include "tdur/assets/database.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::game {

// Physical data of the cars of a game copy, read-only: the rows of
// TDU_CarPhysicsData and TDU_Rims (DB.bnk), the car file names of a
// language bank (DB_<code>.bnk) and the torque curve of a vehicle bank.

// The public format constant of the database resources (database.md), read
// as the sixteen bytes at file offset 0xB99F38 (VA 0xF99F38, .data) of the
// executable after a check of its size, 16 797 696 bytes. Unlike
// read_database_asset_key, no digest of the whole image is computed: no
// byte outside these sixteen is read. The caller must prove the constant by
// decoding a known table (CarPhysicsCatalog::load does). The value is never
// written anywhere.
[[nodiscard]] std::expected<assets::DatabaseAssetKey, std::string>
read_database_asset_key_window_b99f38(const std::filesystem::path& executable);
// The same read for any size and offset (tests: synthetic files).
[[nodiscard]] std::expected<assets::DatabaseAssetKey, std::string>
read_key_window(const std::filesystem::path& file, std::uintmax_t expected_size,
                std::uintmax_t offset);

struct CarPhysicsEntry {
    std::size_t row{};
    std::string file_name; // Car_File_Name, resolved; empty when unresolved
    assets::StoredCarDrivetrain drivetrain;
    assets::StoredCarChassis chassis;
    std::optional<assets::StoredRim> rims; // Default_Rims
    std::optional<uint32_t> camera; // Camera, independent of ID_Car and Same_IK
};

class CarPhysicsCatalog {
  public:
    // From decoded tables and the CarPhysicsData texts of one language. A
    // row whose columns are refused is counted, never guessed. The constant
    // decodes the torque curves (tests: a synthetic one, or none).
    [[nodiscard]] static std::expected<CarPhysicsCatalog, std::string>
    from_tables(const assets::DatabaseTable& cars,
                const assets::DatabaseTable& rims,
                const assets::DatabaseStrings& car_texts,
                std::optional<assets::DatabaseAssetKey> key = std::nullopt);
    // From a game copy: the key window of the executable, then DB.bnk and
    // DB_<language>.bnk under bank_root/DataBase. Refused, with the reason,
    // when the constant does not decode TDU_CarPhysicsData.
    [[nodiscard]] static std::expected<CarPhysicsCatalog, std::string>
    load(const std::filesystem::path& executable,
         const std::filesystem::path& bank_root,
         std::string_view language = "us");

    [[nodiscard]] std::span<const CarPhysicsEntry> entries() const noexcept {
        return entries_;
    }
    [[nodiscard]] std::size_t refused_rows() const noexcept {
        return refused_rows_;
    }
    // Rows of that Car_File_Name (ASCII case ignored), in table order.
    [[nodiscard]] std::vector<const CarPhysicsEntry*>
    named(std::string_view file_name) const;
    // The only row of that name, or the row of car_id among them.
    [[nodiscard]] std::expected<const CarPhysicsEntry*, std::string>
    find(std::string_view file_name, std::optional<std::int64_t> car_id) const;
    // The torque curve of a vehicle bank: its member <file_name>.btrq,
    // decoded with the constant of load() or from_tables(); refused
    // without one.
    [[nodiscard]] std::expected<assets::TorqueCurve, std::string>
    torque_curve(const assets::BankArchive& vehicle_bank,
                 std::string_view file_name) const;

  private:
    std::vector<CarPhysicsEntry> entries_;
    std::size_t refused_rows_{};
    std::optional<assets::DatabaseAssetKey> key_;
};

} // namespace tdur::game
