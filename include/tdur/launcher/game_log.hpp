#pragma once

// The games played, as their session folders keep them (new policy):
// how each one ended and what the mod wrote in its log, shown by the
// launcher's "My games" page and joined to the report of one game.
//
// The mod's log names files of the player (path=...). What is read here
// never keeps a folder or a file name: a line is cut where one begins. The
// same goes for the other programs the player had open (image=..., class=...),
// apart from the game and the parts of Windows itself.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher {

inline constexpr std::size_t kListedGames = 30;
inline constexpr std::size_t kGameLogBytes = 48 * 1024 * 1024;
inline constexpr std::size_t kGameLogLines = 60000;
// Past the limit, trouble of the middle still kept.
inline constexpr std::size_t kGameLogTrouble = 5000;
inline constexpr std::string_view kGameLogTooLarge = "log too large";

struct GameLogLine {
    std::uint64_t ms = 0; // since the first line
    std::string text;
    bool problem = false;
    std::size_t times = 1; // the same line again, one after the other
};

struct GameLog {
    std::vector<GameLogLine> lines;
    std::uint64_t length_ms = 0;
    std::size_t problems = 0;
    std::size_t left_out = 0; // lines of the middle, said by one of `lines`
};

// The mod's log. A line that is not one of its events is left out.
GameLog parse_game_log(std::string_view text);
// The line the mod writes every minute (frames, machine, game mode,
// car).
bool played_minute(const GameLogLine& line);
// What the mod says of the player's wheel: read, lost, refused, its forces.
bool said_of_wheel(const GameLogLine& line);
// "  1:02:03.456  event ..." and, repeated, " (x12)".
std::string game_log_text(const GameLogLine& line);

enum class GameEnd {
    normal,
    crashed,
    froze,
    not_started,
    unexpected,
    interrupted, // no record: the launcher or the computer stopped first
};

struct PlayedSession {
    std::string name;           // of its folder: letters, digits, '-', '_'
    std::uint64_t start_ms = 0; // Unix time, 0 when unknown
    GameEnd end = GameEnd::interrupted;
    std::string reason; // the player mode's own word
    std::uint64_t exit_code = 0;
    bool crash_file = false; // a dump: private, never read nor joined
    // Files of a game that never ended, found by the next start: the time is
    // that start's, not the game's.
    bool recovered = false;
};

GameEnd game_end(std::string_view reason);
// The start written in a session folder's name (UTC).
std::uint64_t session_start_ms(std::string_view name);
std::string game_end_text(GameEnd end, bool french);
// "25/12, 02:10: ended normally", in local time.
std::string game_title(const PlayedSession& game, int utc_offset_minutes,
                       bool french);

std::filesystem::path session_folder(const std::filesystem::path& root);
// The sessions kept by the player mode, the last one first. The one being
// played (game_running) has no record yet: it is left out.
std::vector<PlayedSession> played_sessions(const std::filesystem::path& root,
                                           bool game_running);
// The log of one of them; nothing when it wrote none, or kGameLogTooLarge.
std::optional<GameLog> read_game_log(const std::filesystem::path& root,
                                     const PlayedSession& game,
                                     std::string& error);

} // namespace tdur::launcher
