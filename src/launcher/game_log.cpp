#include "tdur/launcher/game_log.hpp"

#include "tdur/launcher/json.hpp"
#include "tdur/launcher/platform.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <format>
#include <iterator>
#include <system_error>
#include <utility>

namespace tdur::launcher {
namespace fs = std::filesystem;
namespace {

constexpr std::size_t kLineBytes = 400;

// Protections doing their ordinary work, steps of every start and the crash
// handler's own start: their names look like trouble, but every normal game
// writes them. The whole log still shows them.
constexpr std::string_view kOrdinary[] = {
    "nt-name-form-refused",       "child-process-refused",
    "shell-execute-refused",      "shell-execute-ex-refused",
    "unconfined-write-refused",   "crash-handler-target",
    "crash-handler-armed",        "menu-code-gate-refused",
    "menu-translate-unavailable", "ui-glyphs-atlas-lost",
    "ui-glyphs-film-refused",     "d3d12-direct-refusal"};
constexpr std::string_view kTrouble[] = {
    "refused", "refusal",  "failed",   "lost",        "crash",   "hang",
    "stall",   "removed",  "error",    "broken",      "invalid", "unreadable",
    "missing", "mismatch", "abnormal", "unavailable", "fault",   "exception"};
// Images the log may name: the mod's own words and parts of Windows.
constexpr std::string_view kKnownImages[] = {"game",
                                             "other",
                                             "unknown",
                                             "none",
                                             "main",
                                             "explorer.exe",
                                             "LockApp.exe",
                                             "SearchHost.exe",
                                             "StartMenuExperienceHost.exe",
                                             "GameBar.exe",
                                             "ShellHost.exe",
                                             "ShellExperienceHost.exe",
                                             "consent.exe",
                                             "TextInputHost.exe"};
constexpr std::string_view kRecovered = "-interrompue";

bool session_name(std::string_view name) {
    return !name.empty() && name.size() <= 64 &&
           std::all_of(name.begin(), name.end(), [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '-' || c == '_';
           });
}

bool trouble(std::string_view event) {
    if (std::find(std::begin(kOrdinary), std::end(kOrdinary), event) !=
        std::end(kOrdinary))
        return false;
    // Whole words only: "installed" and "change" hold two of them.
    while (!event.empty()) {
        const auto end = event.find('-');
        if (std::find(std::begin(kTrouble), std::end(kTrouble),
                      event.substr(0, end)) != std::end(kTrouble))
            return true;
        event = end == std::string_view::npos ? std::string_view()
                                              : event.substr(end + 1);
    }
    return false;
}

// The value after "key=" at the beginning of a word.
std::string_view field(std::string_view line, std::string_view key) {
    for (std::size_t at = line.find(key); at != std::string_view::npos;
         at = line.find(key, at + 1)) {
        if (at != 0 && line[at - 1] != ' ')
            continue;
        const auto rest = line.substr(at + key.size());
        return rest.substr(0, rest.find(' '));
    }
    return {};
}

std::optional<std::uint64_t> number(std::string_view text) {
    std::uint64_t value = 0;
    const auto* end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    if (text.empty() || parsed.ec != std::errc() || parsed.ptr != end)
        return std::nullopt;
    return value;
}

// What follows the event's name, without its path and cut at the start of
// the first word that holds a folder: a name with spaces has no other end.
std::string without_folders(std::string_view text) {
    std::size_t cut = text.size();
    for (const std::string_view mark : {"\\", ":/", "//"})
        cut = std::min(cut, text.find(mark));
    bool hidden = false;
    if (cut < text.size()) {
        const auto start = text.rfind(' ', cut);
        text = text.substr(0, start == std::string_view::npos ? 0 : start);
        hidden = true;
    }
    if (const auto path = text.find(" path="); path != std::string_view::npos) {
        hidden = hidden || path + 6 < text.size();
        text = text.substr(0, path);
    }
    // Another program of the player: its name, then its window's class, which
    // may hold spaces.
    bool program = false;
    if (const auto image = field(text, "image=");
        !image.empty() &&
        std::find(std::begin(kKnownImages), std::end(kKnownImages), image) ==
            std::end(kKnownImages)) {
        text = text.substr(
            0, static_cast<std::size_t>(image.data() - text.data()) - 6);
        program = true;
    }
    std::string out;
    while (!text.empty()) {
        const auto end = text.find(' ');
        const auto word = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view()
                                             : text.substr(end + 1);
        if (word.empty() || word == "error=0" || word == "reason=none")
            continue;
        out += ' ';
        // A command of the game's menus: its four letters, its parameters
        // only for a sound, whose names are the game's. The parameters may
        // hold spaces (a player's name): all is left out up to "arg2=".
        if (word.starts_with("text=") && !word.starts_with("text=sndp:")) {
            const auto next = text.rfind("arg2=");
            out += word.substr(0, 9);
            if (word.size() > 9 || next != 0)
                out += "...";
            text = next == std::string_view::npos ? std::string_view()
                                                  : text.substr(next);
            continue;
        }
        out += word;
    }
    if (program)
        out += " [other program]";
    if (hidden)
        out += " [file]";
    if (out.size() > kLineBytes)
        out.resize(kLineBytes);
    for (char& c : out)
        if (c < 32 || c > 126)
            c = '?';
    return out;
}

} // namespace

GameLog parse_game_log(std::string_view text) {
    GameLog log;
    std::optional<std::uint64_t> first;
    while (!text.empty()) {
        const auto end = text.find('\n');
        auto line = text.substr(0, end);
        text = end == std::string_view::npos ? std::string_view()
                                             : text.substr(end + 1);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        const auto event = field(line, "event=");
        const auto tick = number(field(line, "tick="));
        if (!tick || !session_name(event))
            continue;
        if (!first)
            first = *tick;
        GameLogLine entry;
        entry.ms = *tick >= *first ? *tick - *first : 0;
        const auto rest =
            static_cast<std::size_t>(event.data() - line.data()) + event.size();
        entry.text = std::string(event) + without_folders(line.substr(rest));
        entry.problem = trouble(event);
        log.length_ms = std::max(log.length_ms, entry.ms);
        if (entry.problem)
            ++log.problems;
        if (!log.lines.empty() && log.lines.back().text == entry.text) {
            ++log.lines.back().times;
            continue;
        }
        log.lines.push_back(std::move(entry));
    }
    // The start says how the game was set up, the end how it stopped.
    // Trouble of the middle stays, up to its own limit.
    if (log.lines.size() > kGameLogLines) {
        constexpr std::size_t kStart = kGameLogLines / 5;
        const std::size_t stop = log.lines.size() - (kGameLogLines - kStart);
        const auto from =
            log.lines.begin() + static_cast<std::ptrdiff_t>(kStart);
        const auto to = log.lines.begin() + static_cast<std::ptrdiff_t>(stop);
        GameLogLine said;
        said.ms = from->ms;
        std::vector<GameLogLine> kept(1);
        std::size_t problems = 0;
        std::size_t minutes = 0;
        std::size_t wheel = 0;
        for (auto line = from; line != to; ++line) {
            // Each its own limit: a loose cable never hides the trouble.
            if (line->problem ? problems++ < kGameLogTrouble
                : played_minute(*line)
                    ? minutes++ < kGameLogTrouble
                    : said_of_wheel(*line) && wheel++ < kGameLogTrouble)
                kept.push_back(std::move(*line));
            else
                ++log.left_out;
        }
        said.text = std::format("[{} lines left out]", log.left_out);
        kept.front() = std::move(said);
        log.lines.insert(log.lines.erase(from, to),
                         std::make_move_iterator(kept.begin()),
                         std::make_move_iterator(kept.end()));
    }
    return log;
}

bool played_minute(const GameLogLine& line) {
    return line.text.starts_with("play-minute ");
}

bool said_of_wheel(const GameLogLine& line) {
    return line.text.starts_with("wheel-drive-") ||
           line.text.starts_with("wheel-force");
}

std::string game_log_text(const GameLogLine& line) {
    const auto seconds = line.ms / 1000;
    std::string out =
        std::format("{}:{:02}:{:02}.{:03}  {}", seconds / 3600,
                    seconds / 60 % 60, seconds % 60, line.ms % 1000, line.text);
    if (line.times > 1)
        out += std::format(" (x{})", line.times);
    return out;
}

GameEnd game_end(std::string_view reason) {
    if (reason == "exit" || reason == "normal" || reason == "crash-recovered")
        return GameEnd::normal;
    if (reason.starts_with("crash"))
        return GameEnd::crashed;
    if (reason == "hang-stopped" || reason == "closed-during-hang")
        return GameEnd::froze;
    if (reason == "startup-failed" || reason == "not-started")
        return GameEnd::not_started;
    return reason.empty() ? GameEnd::interrupted : GameEnd::unexpected;
}

std::uint64_t session_start_ms(std::string_view name) {
    // 20261225-021005 or 20261225T021005Z: eight digits, a sign, six digits.
    if (name.size() < 15)
        return 0;
    const auto part = [&](std::size_t at, std::size_t size) {
        return static_cast<unsigned>(
            number(name.substr(at, size)).value_or(9999));
    };
    namespace c = std::chrono;
    const auto year = part(0, 4);
    const c::year_month_day date{c::year(static_cast<int>(year)),
                                 c::month(part(4, 2)), c::day(part(6, 2))};
    const auto hour = part(9, 2);
    const auto minute = part(11, 2);
    const auto second = part(13, 2);
    if (year < 2000 || year > 2999 || !date.ok() || hour > 23 || minute > 59 ||
        second > 59)
        return 0;
    const auto days = c::sys_days(date).time_since_epoch().count();
    return (static_cast<std::uint64_t>(days) * 86400 + hour * 3600ull +
            minute * 60ull + second) *
           1000;
}

std::string game_end_text(GameEnd end, bool french) {
    switch (end) {
    case GameEnd::normal:
        return french ? "terminée normalement" : "ended normally";
    case GameEnd::crashed:
        return french ? "le jeu a planté" : "the game crashed";
    case GameEnd::froze:
        return french ? "le jeu s'est figé" : "the game froze";
    case GameEnd::not_started:
        return french ? "le jeu n'a pas démarré" : "the game did not start";
    case GameEnd::unexpected:
        return french ? "arrêt inattendu" : "stopped unexpectedly";
    case GameEnd::interrupted:
        break;
    }
    return french ? "interrompue, sans compte rendu"
                  : "interrupted, without a record";
}

std::string game_title(const PlayedSession& game, int utc_offset_minutes,
                       bool french) {
    const std::string end =
        !game.recovered ? game_end_text(game.end, french)
        : french        ? "partie précédente interrompue, retrouvée à ce moment"
                        : "earlier game interrupted, found at this time";
    if (game.start_ms == 0)
        return game.name + ": " + end;
    namespace c = std::chrono;
    const c::sys_seconds local{
        c::seconds(static_cast<std::int64_t>(game.start_ms / 1000) +
                   utc_offset_minutes * 60)};
    const auto day = c::floor<c::days>(local);
    const c::year_month_day date(day);
    const auto minutes = (local - day).count() / 60;
    const auto d = static_cast<unsigned>(date.day());
    const auto m = static_cast<unsigned>(date.month());
    // The day first in French, the year first in English: no doubt between
    // the day and the month.
    const auto when = french ? std::format("{:02}/{:02}/{}, {:02}:{:02} : ", d,
                                           m, static_cast<int>(date.year()),
                                           minutes / 60, minutes % 60)
                             : std::format("{}-{:02}-{:02}, {:02}:{:02}: ",
                                           static_cast<int>(date.year()), m, d,
                                           minutes / 60, minutes % 60);
    return when + end;
}

fs::path session_folder(const fs::path& root) {
    return root / L"joueur" / L"sessions";
}

std::vector<PlayedSession> played_sessions(const fs::path& root,
                                           bool game_running) {
    std::vector<PlayedSession> games;
    const auto folder = session_folder(root);
    std::error_code code;
    if (!is_plain_directory(root / L"joueur") || !is_plain_directory(folder))
        return games;
    for (fs::directory_iterator it(folder, code), end; !code && it != end;
         it.increment(code)) {
        PlayedSession game;
        game.name = narrow(it->path().filename().wstring());
        if (!session_name(game.name) || !is_plain_directory(it->path()))
            continue;
        game.start_ms = session_start_ms(game.name);
        game.recovered = game.name.find(kRecovered) != std::string::npos;
        bool never_ran = false;
        std::string text;
        std::string error;
        if (read_small_file(it->path() / L"bilan.json", 256 * 1024, text,
                            error)) {
            const auto parsed = json::parse(text, {256 * 1024, 8});
            if (parsed.value &&
                parsed.value->kind == json::Value::Kind::object) {
                if (const auto* reason =
                        json::find(*parsed.value, "end_reason"))
                    if (const auto word = json::as_string(*reason);
                        word && session_name(*word))
                        game.reason = std::string(*word);
                if (const auto* exit = json::find(*parsed.value, "exit_code"))
                    game.exit_code = json::as_unsigned(*exit).value_or(0);
                // As the player mode says it (game_never_ran).
                const auto* armed =
                    json::find(*parsed.value, "crash_handler_armed");
                never_ran = game.exit_code == 0xC0000142 ||
                            (armed && !json::as_bool(*armed).value_or(true));
            }
        }
        game.end = never_ran ? GameEnd::not_started : game_end(game.reason);
        std::error_code inner;
        for (fs::directory_iterator file(it->path(), inner), last;
             !inner && file != last; file.increment(inner))
            if (file->path().extension() == L".dmp")
                game.crash_file = true;
        games.push_back(std::move(game));
    }
    std::sort(games.begin(), games.end(),
              [](const PlayedSession& a, const PlayedSession& b) {
                  if (a.start_ms != b.start_ms)
                      return a.start_ms > b.start_ms;
                  // Found by that very start, so played before it.
                  if (a.recovered != b.recovered)
                      return b.recovered;
                  return a.name > b.name;
              });
    if (game_running && !games.empty() && !games.front().recovered &&
        games.front().end == GameEnd::interrupted)
        games.erase(games.begin());
    if (games.size() > kListedGames)
        games.resize(kListedGames);
    return games;
}

std::optional<GameLog> read_game_log(const fs::path& root,
                                     const PlayedSession& game,
                                     std::string& error) {
    if (!session_name(game.name)) {
        error = "not a session name";
        return std::nullopt;
    }
    const auto folder = session_folder(root) / widen(game.name);
    std::string text;
    std::error_code code;
    if (is_plain_directory(folder) &&
        fs::file_size(folder / L"observer.log", code) > kGameLogBytes &&
        !code) {
        error = kGameLogTooLarge;
        return std::nullopt;
    }
    if (!is_plain_directory(folder) ||
        !read_small_file(folder / L"observer.log", kGameLogBytes, text, error))
        return std::nullopt;
    return parse_game_log(text);
}

} // namespace tdur::launcher
