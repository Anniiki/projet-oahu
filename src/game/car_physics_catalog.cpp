#include "tdur/game/car_physics_catalog.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <system_error>
#include <utility>

namespace tdur::game {
namespace fs = std::filesystem;
namespace {

// Size of the audited PC MC 1.66 A executable (database.md).
constexpr std::uintmax_t audited_executable_size = 16'797'696;
// The public format constant in its .data (database.md, cross-checked).
constexpr std::uintmax_t format_constant_offset = 0x00b99f38;

char lower(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
}

bool same_ascii(std::string_view a, std::string_view b) {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(),
                      [](char x, char y) { return lower(x) == lower(y); });
}

// The bank's member of that name (case ignored).
std::optional<std::span<const std::byte>>
member(const assets::BankArchive& bank, std::string_view name) {
    const auto entries = bank.entries();
    for (std::size_t index = 0; index < entries.size(); ++index) {
        if (!same_ascii(entries[index].name, name))
            continue;
        const auto bytes = bank.stored_bytes(index);
        if (!bytes)
            return std::nullopt;
        return *bytes;
    }
    return std::nullopt;
}

} // namespace

std::expected<assets::DatabaseAssetKey, std::string>
read_key_window(const fs::path& file, std::uintmax_t expected_size,
                std::uintmax_t offset) {
    std::error_code error;
    const auto size = fs::file_size(file, error);
    if (error)
        return std::unexpected("Cannot read the size of the executable");
    if (size != expected_size)
        return std::unexpected("The executable is not the audited size");
    if (offset > size || size - offset < 16)
        return std::unexpected("The constant lies past the end of the file");
    std::ifstream stream(file, std::ios::binary);
    if (!stream)
        return std::unexpected("Cannot open the executable");
    stream.seekg(static_cast<std::streamoff>(offset));
    std::array<unsigned char, 16> bytes{};
    stream.read(reinterpret_cast<char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    if (!stream ||
        stream.gcount() != static_cast<std::streamsize>(bytes.size()))
        return std::unexpected("Cannot read the format constant");
    assets::DatabaseAssetKey key{};
    for (std::size_t word = 0; word < key.size(); ++word)
        for (std::size_t octet = 0; octet < 4; ++octet)
            key[word] |= static_cast<std::uint32_t>(bytes[word * 4 + octet])
                         << (octet * 8);
    bytes.fill(0);
    return key;
}

std::expected<assets::DatabaseAssetKey, std::string>
read_database_asset_key_window_b99f38(const fs::path& executable) {
    return read_key_window(executable, audited_executable_size,
                           format_constant_offset);
}

std::expected<CarPhysicsCatalog, std::string>
CarPhysicsCatalog::from_tables(const assets::DatabaseTable& cars,
                               const assets::DatabaseTable& rims,
                               const assets::DatabaseStrings& car_texts,
                               std::optional<assets::DatabaseAssetKey> key) {
    if (cars.topic() != "TDU_CarPhysicsData")
        return std::unexpected("Expected the TDU_CarPhysicsData table");
    if (rims.topic() != "TDU_Rims")
        return std::unexpected("Expected the TDU_Rims table");
    CarPhysicsCatalog catalog;
    catalog.key_ = key;
    const auto camera = cars.unique_column("Camera");
    for (std::size_t row = 0; row < cars.rows().size(); ++row) {
        auto drivetrain = assets::read_stored_car_drivetrain(cars, row);
        auto chassis = assets::read_stored_car_chassis(cars, row);
        if (!drivetrain || !chassis) {
            ++catalog.refused_rows_;
            continue;
        }
        CarPhysicsEntry entry;
        entry.row = row;
        if (camera && cars.columns()[*camera].type_symbol == 'i') {
            auto id = cars.integer_value(row, *camera);
            if (id && *id > 0 && *id <= UINT32_MAX)
                entry.camera = uint32_t(*id);
        }
        if (const auto name =
                car_texts.unique_value(drivetrain->car_file_resource_token))
            entry.file_name = std::string(*name);
        if (const auto rim_row =
                assets::row_of_reference(rims, chassis->default_rims_reference))
            if (auto rim = assets::read_stored_rim(rims, *rim_row))
                entry.rims = std::move(*rim);
        entry.drivetrain = std::move(*drivetrain);
        entry.chassis = std::move(*chassis);
        catalog.entries_.push_back(std::move(entry));
    }
    return catalog;
}

std::expected<CarPhysicsCatalog, std::string>
CarPhysicsCatalog::load(const fs::path& executable, const fs::path& bank_root,
                        std::string_view language) {
    if (language.empty() || language.size() > 4 ||
        !std::all_of(language.begin(), language.end(),
                     [](char c) { return c >= 'a' && c <= 'z'; }))
        return std::unexpected("Invalid language code");
    auto key = read_database_asset_key_window_b99f38(executable);
    if (!key)
        return std::unexpected(key.error());
    const fs::path folder = bank_root / "DataBase";
    const auto base = assets::BankArchive::read_file(folder / "DB.bnk");
    if (!base)
        return std::unexpected("DB.bnk: " + base.error().detail);
    std::string upper(language);
    std::transform(upper.begin(), upper.end(), upper.begin(),
                   [](char c) { return static_cast<char>(c - 32); });
    const auto texts =
        assets::BankArchive::read_file(folder / ("DB_" + upper + ".bnk"));
    if (!texts)
        return std::unexpected("DB_" + upper + ".bnk: " + texts.error().detail);
    const auto cars_bytes = member(*base, "TDU_CarPhysicsData.db");
    const auto rims_bytes = member(*base, "TDU_Rims.db");
    const auto text_bytes =
        member(*texts, "TDU_CarPhysicsData." + std::string(language));
    if (!cars_bytes || !rims_bytes || !text_bytes)
        return std::unexpected("A table of the cars or of the rims is missing");
    // The proof of the constant: it decodes the known table of the cars.
    const auto cars = assets::DatabaseTable::parse_asset(*cars_bytes, *key);
    if (!cars || cars->topic() != "TDU_CarPhysicsData") {
        key->fill(0);
        return std::unexpected("The constant does not decode "
                               "TDU_CarPhysicsData: not the audited copy");
    }
    const auto rims = assets::DatabaseTable::parse_asset(*rims_bytes, *key);
    if (!rims)
        return std::unexpected("TDU_Rims: " + rims.error().detail);
    const auto strings = assets::DatabaseStrings::parse(*text_bytes);
    if (!strings)
        return std::unexpected("TDU_CarPhysicsData." + std::string(language) +
                               ": " + strings.error().detail);
    return from_tables(*cars, *rims, *strings, *key);
}

std::vector<const CarPhysicsEntry*>
CarPhysicsCatalog::named(std::string_view file_name) const {
    std::vector<const CarPhysicsEntry*> found;
    for (const auto& entry : entries_)
        if (!entry.file_name.empty() && same_ascii(entry.file_name, file_name))
            found.push_back(&entry);
    return found;
}

std::expected<const CarPhysicsEntry*, std::string>
CarPhysicsCatalog::find(std::string_view file_name,
                        std::optional<std::int64_t> car_id) const {
    const auto rows = named(file_name);
    if (rows.empty())
        return std::unexpected("No TDU_CarPhysicsData row is named " +
                               std::string(file_name));
    if (car_id) {
        for (const auto* entry : rows)
            if (entry->chassis.car_id == *car_id)
                return entry;
        return std::unexpected("No row of " + std::string(file_name) +
                               " has ID_Car " + std::to_string(*car_id));
    }
    if (rows.size() != 1) {
        std::string ids;
        for (const auto* entry : rows)
            ids += ' ' + std::to_string(entry->chassis.car_id);
        return std::unexpected(std::string(file_name) + " is on " +
                               std::to_string(rows.size()) +
                               " rows; choose an ID_Car:" + ids);
    }
    return rows.front();
}

std::expected<assets::TorqueCurve, std::string>
CarPhysicsCatalog::torque_curve(const assets::BankArchive& vehicle_bank,
                                std::string_view file_name) const {
    if (!key_)
        return std::unexpected("No format constant to decode the curve");
    const auto bytes = member(vehicle_bank, std::string(file_name) + ".btrq");
    if (!bytes)
        return std::unexpected("The vehicle bank has no " +
                               std::string(file_name) + ".btrq");
    auto curve = assets::parse_torque_curve_asset(*bytes, *key_);
    if (!curve)
        return std::unexpected(std::string(file_name) +
                               ".btrq: " + curve.error().detail);
    return std::move(*curve);
}

} // namespace tdur::game
