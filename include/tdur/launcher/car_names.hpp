#pragma once

// Commercial car names for the Discord status are read at runtime
// from the local game copy. They never come
// from the repository. TDU_CarPhysicsData and TDU_Brands of DB.bnk, decoded
// with the public format constant of the audited executable
// (tdur::game::read_database_asset_key, docs/evidence/database.md), and their
// texts in DB_<code>.bnk. A car's name is its brand (Manufacturer_Name of
// TDU_Brands), then its Model_Name and Version_Name, as the game's garage
// names it; the placeholder "??" counts as empty. A car whose ID_Car is on
// two rows, or whose model text is missing or ambiguous, has no name: the
// status then shows its file name, as before.

#include "tdur/assets/database.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace tdur::launcher {

class CarNames {
  public:
    // From the decoded tables and their texts (tests: plain fixtures).
    static CarNames from_tables(const assets::DatabaseTable& cars,
                                const assets::DatabaseTable& brands,
                                const assets::DatabaseStrings& car_texts,
                                const assets::DatabaseStrings& brand_texts);
    // From a game folder, its texts in the first of the language codes
    // ("fr", "us"...) whose bank the copy holds: nothing, with the reason,
    // when the copy is not the audited one or a bank cannot be read. The
    // executable and DB.bnk are read once. Never writes anything.
    static std::optional<CarNames> load(const std::filesystem::path& game_root,
                                        std::span<const std::string_view> codes,
                                        std::string& error);
    std::optional<std::string_view> name_of(std::uint32_t car_id) const;
    std::size_t size() const { return names_.size(); }

  private:
    std::map<std::uint32_t, std::string> names_;
};

} // namespace tdur::launcher
