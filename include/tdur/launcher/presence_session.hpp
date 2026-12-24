#pragma once

// Discord presence for a game session.
// A background thread in the launcher holds the game
// process the session names, reads once a second the state the mod
// publishes in its private Documents (tdur-etat-jeu.json, read only when it
// changed) and shows it through Discord's local pipe (tdur::presence).
// Only the desktop application handles presence. No game code runs
// for this feature. The configured Discord application is required.

#include "tdur/presence/activity.hpp"
#include "tdur/presence/discord_ipc.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>

namespace tdur::launcher {

class CarNames;

// The game process of a session: its identifier and its creation time
// (FILETIME), as the process that created it wrote them.
struct GameProcess {
    unsigned long pid = 0;
    std::uint64_t creation_filetime = 0;
};

// The name of the game's image, checked before a presence names the game.
inline constexpr std::wstring_view kGameImageName = L"TestDriveUnlimited.exe";

// Accept a drive-qualified path on a fixed local disk,
// at most 240 characters long. Reject parent components
// and paths on remote shares.
bool is_local_absolute(const std::filesystem::path& path);

// Whether the process is still the one named: same creation time, and its
// image's file name is image_name (case ignored). why says what differs.
bool game_process_matches(const GameProcess& game, std::wstring_view image_name,
                          std::string& why);

// Optional trial page: run_root\suspended-pid.json, written by the observer's
// launcher once the game exists (pid, creation_filetime); the game's private
// Documents are run_root\documents.
std::optional<GameProcess>
read_suspended_pid(const std::filesystem::path& run_root, std::string& error);

// The player mode's live record of the session it runs
// (contract of play in player.hpp). Once the game runs, the player writes
// etat\en-cours\<name of the session's report file>, by a temporary file
// then a rename:
//   {"schema":1,"pid":<game>,"creation_filetime":<game>,
//    "documents":"<private Documents of the game, absolute local path>",
//    "state":"running" or "ended"}
// The launcher removes it once the session ended.
struct LiveSession {
    GameProcess game;
    std::filesystem::path documents;
    bool ended = false;
};
std::filesystem::path live_session_path(const std::filesystem::path& report);
std::optional<LiveSession>
read_live_session(const std::filesystem::path& report, std::string& error);

// The mod writes tdur-etat-jeu.json with schema 1, the process ID,
// mode (null when unreadable) and the car (null, or its ID_Car and
// Car_File_Name). Anything else is ignored.
inline constexpr std::string_view kGameStateFileName = "tdur-etat-jeu.json";
struct PublishedState {
    std::uint64_t sequence = 0;
    unsigned long pid = 0;
    std::optional<int> mode;
    std::uint32_t car_id = 0;
    std::string car_file; // empty when unknown or refused
};
std::optional<PublishedState> read_published_state(std::string_view text,
                                                   std::string& error);

// The name shown for a car without its commercial name: its Car_File_Name
// with spaces for underscores ("SLK_55" becomes "SLK 55").
std::string car_display_name(std::string_view file);

// What the presence shows of a state: the unknown mode when there is none,
// or when it was published by another process than the game's. The car's
// commercial name when names gives one (car_names.hpp), read from
// the copy of the game that runs; else its file name.
presence::GameState presence_state(const std::optional<PublishedState>& state,
                                   unsigned long game_pid,
                                   const CarNames* names = nullptr);

// The folder of the game that runs, and the name shown for a car read there
// once the game closed: its commercial name, else its file name.
std::optional<std::filesystem::path> game_folder_of(const GameProcess& game);
std::string car_name_in(const std::filesystem::path& game_folder,
                        presence::Language language,
                        const PublishedState& state);

// The language of the presence: the launcher's own choice when there is one,
// else the first of the user's languages (BCP 47 tags) the presence speaks.
presence::Language presence_language(std::string_view preference,
                                     std::span<const std::string> preferred);

class PresenceSession {
  public:
    struct Settings {
        std::string client_id; // the Discord application; empty: nothing
        GameProcess game;
        std::wstring image_name = std::wstring(kGameImageName);
        std::filesystem::path state_file; // <documents>\tdur-etat-jeu.json
        presence::Language language = presence::Language::english;
        std::uint64_t start_ms = 0; // start of the session, Unix time in ms
        // Tests: another pipe and shorter delays.
        std::wstring pipe_prefix = std::wstring(presence::kDiscordPipePrefix);
        unsigned poll_ms = 1000;
        std::uint64_t min_interval_ms = 15000;
        std::uint64_t retry_ms = 30000;
    };
    using Log = std::function<void(std::string_view)>;

    PresenceSession() = default;
    ~PresenceSession() { stop(); }
    PresenceSession(const PresenceSession&) = delete;
    PresenceSession& operator=(const PresenceSession&) = delete;

    // Starts the thread once the game process is the one named; false, with
    // the reason logged, without an application or with another process.
    bool start(Settings settings, Log log);
    // Asks the thread to clear the presence and end, without waiting for it:
    // it ends within twice the reply delay of Discord, and the next start or
    // the destructor waits for it. It also ends by itself with the game.
    void stop();
    // A thread runs that was not asked to stop.
    bool started() const {
        return thread_.joinable() && !thread_.get_stop_token().stop_requested();
    }

  private:
    std::jthread thread_;
    std::jthread retiring_; // asked to stop, ending alone
};

} // namespace tdur::launcher
