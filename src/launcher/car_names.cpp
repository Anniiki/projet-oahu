#include "tdur/launcher/car_names.hpp"

#include "tdur/assets/bank_archive.hpp"
#include "tdur/game/database_resource_key.hpp"
#include "tdur/launcher/platform.hpp"

#include <algorithm>
#include <span>

namespace tdur::launcher {
namespace fs = std::filesystem;
namespace {

constexpr std::string_view kPlaceholder = "??";
// The status cuts a longer name anyway (activity.cpp): never more is kept.
constexpr std::size_t kMaxNameBytes = 96;

char lower(char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
}

bool same_ascii(std::string_view a, std::string_view b) {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(),
                      [](char x, char y) { return lower(x) == lower(y); });
}

std::string trimmed(std::string_view text) {
    const auto first = text.find_first_not_of(" \t");
    if (first == std::string_view::npos)
        return {};
    const auto last = text.find_last_not_of(" \t");
    return std::string(text.substr(first, last - first + 1));
}

// A text of a bank, empty for the placeholder; nothing when it is missing,
// ambiguous or holds a control character.
std::optional<std::string> text_of(const assets::DatabaseStrings& texts,
                                   std::string_view token) {
    const auto value = texts.unique_value(token);
    if (!value)
        return std::nullopt;
    auto text = trimmed(*value);
    if (text == kPlaceholder)
        return std::string();
    if (std::any_of(text.begin(), text.end(), [](char c) {
            return static_cast<unsigned char>(c) < 0x20;
        }))
        return std::nullopt;
    return text;
}

std::optional<std::size_t> column_of(const assets::DatabaseTable& table,
                                     std::string_view name) {
    const auto found = table.unique_column(name);
    if (!found)
        return std::nullopt;
    return *found;
}

// At most kMaxNameBytes, cut on a character boundary.
std::string bounded(std::string text) {
    if (text.size() <= kMaxNameBytes)
        return text;
    std::size_t end = kMaxNameBytes;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80)
        --end;
    text.resize(end);
    return text;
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

CarNames CarNames::from_tables(const assets::DatabaseTable& cars,
                               const assets::DatabaseTable& brands,
                               const assets::DatabaseStrings& car_texts,
                               const assets::DatabaseStrings& brand_texts) {
    CarNames out;
    const auto id = column_of(cars, "ID_Car");
    const auto brand = column_of(cars, "Car_Brand");
    const auto model = column_of(cars, "Model_Name");
    const auto version = column_of(cars, "Version_Name");
    const auto reference = column_of(brands, "REF");
    const auto maker = column_of(brands, "Manufacturer_Name");
    if (!id || !brand || !model || !version || !reference || !maker)
        return out;
    // The brands by their reference; a reference on two rows names none.
    std::map<std::string, std::optional<std::string>, std::less<>> makers;
    for (std::size_t row = 0; row < brands.rows().size(); ++row) {
        const auto key = brands.value(row, *reference);
        const auto token = brands.value(row, *maker);
        if (!key || !token)
            continue;
        const auto [at, added] =
            makers.emplace(std::string(*key), text_of(brand_texts, *token));
        if (!added)
            at->second.reset();
    }
    // An ID_Car on two rows names no car.
    std::map<std::uint32_t, std::size_t> rows_per_id;
    for (std::size_t row = 0; row < cars.rows().size(); ++row) {
        const auto car = cars.integer_value(row, *id);
        if (car && *car > 0 && *car <= 0xFFFFFFFFll)
            ++rows_per_id[static_cast<std::uint32_t>(*car)];
    }
    for (std::size_t row = 0; row < cars.rows().size(); ++row) {
        const auto car = cars.integer_value(row, *id);
        if (!car || *car <= 0 || *car > 0xFFFFFFFFll)
            continue;
        const auto car_id = static_cast<std::uint32_t>(*car);
        if (rows_per_id[car_id] != 1)
            continue;
        const auto model_token = cars.value(row, *model);
        const auto version_token = cars.value(row, *version);
        const auto brand_key = cars.value(row, *brand);
        if (!model_token || !version_token || !brand_key)
            continue;
        const auto model_text = text_of(car_texts, *model_token);
        if (!model_text || model_text->empty())
            continue;
        // A version text missing or ambiguous leaves the brand and model.
        const auto version_text =
            text_of(car_texts, *version_token).value_or(std::string());
        std::string name;
        if (const auto found = makers.find(*brand_key);
            found != makers.end() && found->second)
            name = *found->second;
        for (const auto* part : {&*model_text, &version_text}) {
            if (part->empty())
                continue;
            if (!name.empty())
                name += ' ';
            name += *part;
        }
        out.names_.emplace(car_id, bounded(std::move(name)));
    }
    return out;
}

std::optional<CarNames> CarNames::load(const fs::path& game_root,
                                       std::span<const std::string_view> codes,
                                       std::string& error) {
    for (const auto code : codes) {
        if (code.empty() || code.size() > 4 ||
            !std::all_of(code.begin(), code.end(),
                         [](char c) { return c >= 'a' && c <= 'z'; })) {
            error = "invalid language code";
            return std::nullopt;
        }
    }
    const auto key = game::read_database_asset_key(game_root);
    if (!key) {
        error = key.error();
        return std::nullopt;
    }
    const fs::path folder = game_root / L"Euro" / L"Bnk" / L"DataBase";
    const auto base = assets::BankArchive::read_file(folder / L"DB.bnk");
    if (!base) {
        error = "DB.bnk: " + base.error().detail;
        return std::nullopt;
    }
    const auto cars_bytes = member(*base, "TDU_CarPhysicsData.db");
    const auto brands_bytes = member(*base, "TDU_Brands.db");
    if (!cars_bytes || !brands_bytes) {
        error = "DB.bnk: the table of the cars or of the brands is missing";
        return std::nullopt;
    }
    const auto cars = assets::DatabaseTable::parse_asset(*cars_bytes, *key);
    const auto brands = assets::DatabaseTable::parse_asset(*brands_bytes, *key);
    if (!cars || !brands) {
        error = "DB.bnk: the table of the cars or of the brands cannot be "
                "read";
        return std::nullopt;
    }
    // The texts in the first language whose bank the copy holds.
    error = "no text bank of the languages asked";
    for (const auto code : codes) {
        std::string upper(code);
        std::transform(upper.begin(), upper.end(), upper.begin(),
                       [](char c) { return static_cast<char>(c - 32); });
        const fs::path bank = folder / widen("DB_" + upper + ".bnk");
        if (!is_plain_file(bank))
            continue;
        const auto texts = assets::BankArchive::read_file(bank);
        if (!texts) {
            error = "DB_" + upper + ".bnk: " + texts.error().detail;
            return std::nullopt;
        }
        const std::string suffix = "." + std::string(code);
        const auto parsed = [&](const std::string& name)
            -> std::optional<assets::DatabaseStrings> {
            const auto bytes = member(*texts, name);
            if (!bytes)
                return std::nullopt;
            auto strings = assets::DatabaseStrings::parse(*bytes);
            if (!strings)
                return std::nullopt;
            return std::move(*strings);
        };
        const auto car_texts = parsed("TDU_CarPhysicsData" + suffix);
        const auto brand_texts = parsed("TDU_Brands" + suffix);
        if (!car_texts || !brand_texts) {
            error = "DB_" + upper +
                    ".bnk: the texts of the cars or of the "
                    "brands cannot be read";
            return std::nullopt;
        }
        return from_tables(*cars, *brands, *car_texts, *brand_texts);
    }
    return std::nullopt;
}

std::optional<std::string_view> CarNames::name_of(std::uint32_t car_id) const {
    const auto found = names_.find(car_id);
    if (found == names_.end())
        return std::nullopt;
    return found->second;
}

} // namespace tdur::launcher
