#include "tdur/launcher/play_history.hpp"

#include "tdur/launcher/json.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace tdur::launcher {
namespace {

constexpr std::uint64_t kLongestGame = 14 * 24 * 3600;
constexpr std::uint64_t kLatestMoment = 32503680000000ull; // year 3000
constexpr std::uint64_t kLargestTotal = 1000000000ull;     // over 30 years
constexpr std::size_t kLongestName = 96;

std::optional<std::uint64_t>
number(const json::Value& object, std::string_view key, std::uint64_t largest) {
    const auto* value = json::find(object, key);
    const auto result =
        value != nullptr ? json::as_unsigned(*value) : std::nullopt;
    return result && *result <= largest ? result : std::nullopt;
}

// Cut between two characters, never inside one.
std::string bounded_name(std::string_view name) {
    std::size_t size = std::min(name.size(), kLongestName);
    while (size < name.size() && size > 0 &&
           (static_cast<unsigned char>(name[size]) & 0xC0) == 0x80)
        --size;
    return std::string(name.substr(0, size));
}

} // namespace

bool PlayHistory::add(PlayedGame game) {
    if (game.seconds < 60 || game.start_ms > kLatestMoment)
        return false;
    game.seconds = std::min(game.seconds, kLongestGame);
    game.car = bounded_name(game.car);
    total_seconds = std::min(total_seconds + game.seconds, kLargestTotal);
    games.push_back(std::move(game));
    if (games.size() > kPlayHistoryLimit)
        games.erase(games.begin(), games.end() - static_cast<std::ptrdiff_t>(
                                                     kPlayHistoryLimit));
    return true;
}

std::array<std::uint64_t, 7>
PlayHistory::last_days(std::uint64_t now_ms, int utc_offset_minutes) const {
    std::array<std::uint64_t, 7> days{};
    const auto today = local_day(now_ms, utc_offset_minutes);
    for (const auto& game : games) {
        const auto ago = today - local_day(game.start_ms, utc_offset_minutes);
        if (ago >= 0 && ago < 7)
            days[static_cast<std::size_t>(6 - ago)] += game.seconds;
    }
    return days;
}

std::string PlayHistory::write() const {
    std::string text = std::format(
        "{{\"schema\":1,\"total_seconds\":{},\"games\":[", total_seconds);
    bool first = true;
    for (const auto& game : games) {
        text += std::format("{}\n{{\"start_ms\":{},\"seconds\":{},\"car\":{}}}",
                            first ? "" : ",", game.start_ms, game.seconds,
                            json::quote(game.car));
        first = false;
    }
    return text + "\n]}\n";
}

std::optional<PlayHistory> PlayHistory::read(std::string_view text) {
    const auto parsed = json::parse(text, {kPlayHistoryBytes, 4});
    if (!parsed.value || parsed.value->kind != json::Value::Kind::object ||
        number(*parsed.value, "schema", 1) != 1u)
        return std::nullopt;
    const auto total = number(*parsed.value, "total_seconds", kLargestTotal);
    const auto* list = json::find(*parsed.value, "games");
    if (!total || list == nullptr || list->kind != json::Value::Kind::array ||
        list->items.size() > kPlayHistoryLimit)
        return std::nullopt;
    PlayHistory history;
    history.total_seconds = *total;
    for (const auto& item : list->items) {
        if (item.kind != json::Value::Kind::object)
            return std::nullopt;
        const auto start = number(item, "start_ms", kLatestMoment);
        const auto seconds = number(item, "seconds", kLongestGame);
        const auto* car = json::find(item, "car");
        const auto name = car != nullptr ? json::as_string(*car) : std::nullopt;
        if (!start || !seconds || !name || name->size() > kLongestName)
            return std::nullopt;
        history.games.push_back({*start, *seconds, std::string(*name)});
    }
    return history;
}

std::int64_t local_day(std::uint64_t ms, int utc_offset_minutes) {
    constexpr std::int64_t kDay = 86400000;
    const auto local = static_cast<std::int64_t>(ms) +
                       std::int64_t{utc_offset_minutes} * 60000;
    return local >= 0 ? local / kDay : -((-local + kDay - 1) / kDay);
}

int weekday_of(std::int64_t day) {
    // 1970-01-01 was a Thursday.
    return static_cast<int>(((day + 4) % 7 + 7) % 7);
}

std::string duration_text(std::uint64_t seconds) {
    const auto minutes = seconds / 60;
    return minutes < 60 ? std::format("{} min", minutes)
                        : std::format("{} h {:02}", minutes / 60, minutes % 60);
}

std::string day_text(std::uint64_t then_ms, std::uint64_t now_ms,
                     int utc_offset_minutes, bool french) {
    const auto ago = local_day(now_ms, utc_offset_minutes) -
                     local_day(then_ms, utc_offset_minutes);
    if (ago <= 0)
        return french ? "aujourd'hui" : "today";
    if (ago == 1)
        return french ? "hier" : "yesterday";
    return french ? std::format("il y a {} jours", ago)
                  : std::format("{} days ago", ago);
}

} // namespace tdur::launcher
