#pragma once

// The launcher delegates preparation to tdur_player.exe.
// It asks the player
// program of its own version folder whether a session can start, passes it
// the options of the target and reads what it reports.
//
// Contract with tdur_player.exe:
//   check --root <root> --no-ui --report-json <file>
//       "play" among details.capabilities: a session can start now. The
//       other capabilities are those of the installed mod.
//   play --root <root> --options <file> --report-json <file>
//       runs a session to its end. The options file holds the enabled
//       options of the target (write_target_options) and, for a player
//       declaring the capability launch-changes, in "changed", those
//       changed since the last launch that ended normally: with a profile
//       already made, the player applies these only. Its report then names,
//       in details.applied, the options the mod really applied. Once the
//       game runs, it writes its live record of the session for the
//       launcher's Discord status, etat\en-cours\<name of the report file>
//       (read_live_session, presence_session.hpp), and starts the mod with
//       TDUR_GAME_STATE=1 so that the mode and the car are published.
//   install --root <root> --report-json <file>
//       asked when the check refuses with the code not-installed: the
//       player prepares the game copy, the profile and its own record for
//       the program folder it runs from, with its own progress window, and
//       leaves the launcher's entries of the root (etat\, ProjetOahu.exe,
//       programme\) as they are. Asked as well when the check refuses with
//       copy-damaged or copy-inventory: on an existing installation, the
//       player makes the copy of the game again, profile and record kept.
//   uninstall --root <root> --no-ui --report-json <file> [--purge-progress]
//       asked before the launcher removes its own entries: in one stage,
//       the player removes its entries of the root (jeu\, jeu.inventaire,
//       installation.json and their .tmp files), its profile joueur\ only
//       with --purge-progress, and nothing of the launcher's. It answers ok
//       also when the game was never prepared, with details.progress_kept;
//       busy while another of its commands or the game runs; and it never
//       waits for the launcher's root lock, which the launcher holds then.
// A report is {"command", "result", "code", "message", "details"}, written
// by the player into a new file: it never replaces one.

#include "tdur/launcher/command_line.hpp"
#include "tdur/launcher/options.hpp"

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher {

inline constexpr std::string_view kPlayerFileName = "tdur_player.exe";
inline constexpr std::size_t kKeptSessionReports = 10;

struct PlayerReport {
    std::string command;
    std::string result; // ok, refused, alarm, busy, cancelled, error
    std::string code;
    std::string message; // written by the player, in French
    std::vector<std::string> capabilities;
    std::string session; // play: name of the session folder
    // uninstall: whether the progress made with Projet Oʻahu stays.
    std::optional<bool> progress_kept;
    // play, from a player declaring launch-changes: the options the mod
    // really applied during the session (details.applied).
    std::optional<std::vector<std::string>> applied;
};

// A session that ended normally: result ok with the code played, or, in
// the optional trial page, the trial's verdict ok.
inline constexpr std::string_view kSessionPlayedCode = "played";
inline constexpr std::string_view kTrialDoneCode = "trial-done";
std::optional<PlayerReport> read_player_report(std::string_view text,
                                               std::string& error);

// etat\rapports: one new report file for each run of the player.
std::filesystem::path report_folder(const std::filesystem::path& root);
std::filesystem::path new_report_path(const std::filesystem::path& root,
                                      std::string_view command);

struct PlayerCheck {
    bool can_play = false;
    // Capabilities of the mod, kept only when a session can start.
    std::vector<std::string> capabilities;
    // Why a session cannot start: player-missing, player-not-started,
    // player-timeout, player-no-report, player-bad-report, player-busy,
    // player-without-play, player-refused (code and message of the player)
    // or cancelled. Empty when a session can start.
    std::string reason;
    std::string code;
    std::string message;
};
// Runs the player's check and reads its report. The check is stopped after
// timeout_ms, or as soon as cancel becomes true. hidden_console: test
// variants, whose stand-in player is a console program.
PlayerCheck check_player(const std::filesystem::path& root,
                         const std::filesystem::path& version_folder,
                         bool hidden_console, unsigned timeout_ms = 60000,
                         const std::atomic<bool>* cancel = nullptr);

// The player's values (etat\options.json), the defaults when they cannot be
// read.
OptionValues read_option_values(const std::filesystem::path& root);
// The options file of a session, etat\options-<target>.json: the enabled
// options of the target, from the values and the capabilities.
std::optional<std::filesystem::path>
write_play_options(const std::filesystem::path& root, Target target,
                   const OptionValues& values, const Capabilities& capabilities,
                   std::string& error, void* progress_owner = nullptr);

// The player reads "changed" in its options file.
inline constexpr std::string_view kLaunchChangesCapability = "launch-changes";

// The options of a session become those of the last launch, against which
// the next launch counts the options changed ("changed" of the options
// file), only once its report says it ended normally (result ok, code
// played): a session refused, stopped before the game, failing or busy
// leaves the last launch as it was, so that a change it could not apply is
// counted again. When the report names the options the mod applied
// (details.applied), the others keep their value of the last launch, or
// none, and count again. Options the target could take but did not
// receive (retained: greyed under a preset, without the computer's
// choices) are recorded empty, so that they count as changed once passed
// again. Once the session started, its options wait in etat\ beside the
// name of its report (hold_launched_options); settle_launched_options, at
// the end of the session or at the next Play, records them or drops them.
bool hold_launched_options(const std::filesystem::path& root, Target target,
                           const std::filesystem::path& options_file,
                           std::span<const std::string_view> retained,
                           const std::filesystem::path& report,
                           std::string& error);
enum class LaunchSettled {
    nothing, // no options waiting
    recorded,
    dropped,
    waiting, // the session or its player still runs, without its report
    failed,  // the record could not be written: tried again later
};
// player_ended: the caller knows the player of the session ended (it
// waited for its process, or the player answered a check since). Without
// it, a missing report means the player may still be writing it.
LaunchSettled settle_launched_options(const std::filesystem::path& root,
                                      Target target, bool player_ended,
                                      std::string& error);

struct PlayStart {
    std::optional<ChildProcess> process;
    std::filesystem::path report;
    std::string error;
};
// Starts a session; the caller closes the process handle. The oldest
// session reports are removed first, so that ten remain with the new one.
PlayStart start_play(const std::filesystem::path& root,
                     const std::filesystem::path& version_folder,
                     const std::filesystem::path& options_file,
                     bool hidden_console);

// The report of a session once it ended; without a readable report, the
// session counts as stopped without a record.
PlayerReport finish_session(const std::filesystem::path& report);

// The check's refusal that asks for the preparation of the game.
inline constexpr std::string_view kNotPreparedCode = "not-installed";
// The check's refusals of an installation whose copy of the game is to be
// made again: the preparation makes it again.
inline constexpr std::string_view kCopyDamagedCode = "copy-damaged";
inline constexpr std::string_view kCopyInventoryCode = "copy-inventory";
// The player's command line for its preparation of the game. With the game
// folder the launcher knows (game_folder.hpp), --game-dir: the player copies
// that folder without asking for it.
std::vector<std::wstring>
install_arguments(const std::filesystem::path& root,
                  const std::filesystem::path& report,
                  const std::optional<std::filesystem::path>& game_folder);
// Runs the player's preparation of the game and waits for its end, which
// can take minutes; when cancel becomes true the launcher stops waiting and
// lets the player finish alone (result "cancelled"). Without a readable
// report, the preparation counts as refused.
PlayerReport prepare_game(
    const std::filesystem::path& root,
    const std::filesystem::path& version_folder, bool hidden_console,
    const std::atomic<bool>* cancel = nullptr,
    const std::optional<std::filesystem::path>& game_folder = std::nullopt);

// Asks the player mode to remove what it placed in the root, without a
// window, and waits for its end (timeout_ms at most). Without a readable
// report, the removal counts as refused.
PlayerReport uninstall_player(const std::filesystem::path& root,
                              const std::filesystem::path& version_folder,
                              bool purge_progress, bool hidden_console,
                              unsigned timeout_ms);

// Session reports: the most recent ones are kept; the last session is the
// report written last, a refused second start (busy) aside.
void prune_session_reports(const std::filesystem::path& root, std::size_t keep);
std::optional<PlayerReport> last_session(const std::filesystem::path& root);

// A game session of this installation: the game or the session launcher of
// the player mode running from inside the root.
bool session_running(const std::filesystem::path& root);

} // namespace tdur::launcher
