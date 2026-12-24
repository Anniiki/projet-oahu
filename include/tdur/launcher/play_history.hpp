#pragma once

// The games played from the launcher, for its home page (new
// policy): when each one started, how long it lasted and the last car driven.
// Kept on this computer only, in etat\parties.json; never sent anywhere.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher {

inline constexpr std::string_view kPlayHistoryFileName = "parties.json";
inline constexpr std::size_t kPlayHistoryLimit = 400;
inline constexpr std::size_t kPlayHistoryBytes = 128 * 1024;

struct PlayedGame {
    std::uint64_t start_ms = 0; // Unix time
    std::uint64_t seconds = 0;
    std::string car; // name shown; empty when unknown
};

struct PlayHistory {
    std::vector<PlayedGame> games;   // oldest first
    std::uint64_t total_seconds = 0; // every game, also those left out since

    // A game of less than a minute is not one; the oldest ones leave the
    // list past the limit, their time stays in the total.
    bool add(PlayedGame game);
    // Seconds of each of the last seven days, today last. The clock's offset
    // from UTC is given in minutes.
    std::array<std::uint64_t, 7> last_days(std::uint64_t now_ms,
                                           int utc_offset_minutes) const;
    const PlayedGame* last() const {
        return games.empty() ? nullptr : &games.back();
    }
    std::string write() const;
    static std::optional<PlayHistory> read(std::string_view text);
};

// Local day of a moment, counted from 1970, and its weekday (0: Sunday).
std::int64_t local_day(std::uint64_t ms, int utc_offset_minutes);
int weekday_of(std::int64_t day);

// "1 h 05" or "12 min": the same words in both languages.
std::string duration_text(std::uint64_t seconds);
// "aujourd'hui", "hier", "il y a 3 jours".
std::string day_text(std::uint64_t then_ms, std::uint64_t now_ms,
                     int utc_offset_minutes, bool french);

} // namespace tdur::launcher
