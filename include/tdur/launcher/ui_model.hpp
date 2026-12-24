#pragma once

// Window behavior without a window.
// Keyboard, mouse and controller
// all reach the same inputs: a controller player is never forced to use the
// keyboard or the mouse.

#include "tdur/launcher/options.hpp"
#include "tdur/launcher/uninstall.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher {

enum class Page {
    home,
    graphics,
    gameplay,
    controls,
    preferences,
    news,
    about,
    // Opened by ProjetOahu.exe --uninstall: the only page then.
    uninstall
};
inline constexpr Page kPages[] = {
    Page::home,        Page::graphics, Page::gameplay, Page::controls,
    Page::preferences, Page::news,     Page::about};
Text page_title(Page page);

enum class RowKind {
    play,
    update,
    option,
    open_logs,
    game_folder, // gameplay page: the game folder, chosen again on activation
    text,
    purge_progress, // uninstall page: keep or remove the progress
    uninstall,      // uninstall page: confirms
    close,          // uninstall page: cancels, or closes once done
    community,      // about page: the project's Discord
    source_code,    // about page: the project's page on GitHub
};

// The uninstall page: asked, removing, then done or stopped.
enum class UninstallPhase { none, confirm, running, done, stopped };

struct Row {
    RowKind kind = RowKind::text;
    const OptionSpec* option = nullptr; // for RowKind::option
    Text label;
    bool enabled = true; // false: shown greyed, does nothing
};

// Status of updates, as the home page and the status line show it.
enum class UpdatePhase {
    idle,
    checking,
    up_to_date,
    available,
    downloading,
    applied, // switched on; the launcher restarts into it
    offline,
    refused,
    failed,
    cancelled,
    rolled_back, // the update did not start: the bootstrap came back
};

struct UpdateStatus {
    UpdatePhase phase = UpdatePhase::idle;
    std::string installed;
    std::string available;
    std::string notes; // notes of the available or installed version
    std::uint64_t done_bytes = 0;
    std::uint64_t total_bytes = 0;
};

struct UiState {
    Page page = Page::home;
    bool rail_focus = false; // focus on the page list instead of the rows
    std::size_t focus = 0;   // row of the page
    Language language = Language::english;
    Target target = Target::retail_166a;
    bool game_running = false;
    // The player mode has not prepared the game yet: Play prepares it.
    bool prepare_needed = false;
    bool preparing = false;
    bool play_available = false;
    Text play_reason;  // why Play is greyed
    Text last_session; // under an enabled Play
    bool ask_before_update = false;
    UpdateStatus update;
    // The uninstall page; the progress made with Projet Oʻahu is kept
    // unless the player asks for its removal.
    UninstallPhase uninstall = UninstallPhase::none;
    bool purge_progress = false;
    Text uninstall_result; // done or stopped: what happened
    // Optional trial page: Play starts the chosen trial; the home page
    // shows it in place of updates, and during a trial its latest stage.
    // Updates and closing at Play do not exist there.
    bool trials = false;
    Text trial_welcome;
    Text trial_stage;
    // The game folder the launcher works with, or why it has none
    // (game_folder.hpp); its row asks the player for it.
    Text game_folder;
};

enum class Input {
    up,
    down,
    left,
    right,
    activate,
    back,
    next_page,
    previous_page,
    play,
};

enum class EffectKind {
    none,
    play,
    check_updates,
    apply_update,
    open_logs,
    option_changed,
    quit,
    uninstall,          // the player confirmed the uninstallation
    choose_game_folder, // the player asks to choose the game folder
    open_community,     // the project's Discord, in the browser
    open_source_code,   // the project's page on GitHub, in the browser
};

struct Effect {
    EffectKind kind = EffectKind::none;
    std::string_view option_id;
    std::string value;
};

std::vector<Row> rows_of(const UiState& state);

// Applies one input to the state; options are changed in values when their
// row is enabled. The returned effect is carried out by the window.
Effect handle_input(UiState& state, Input input, OptionValues& values,
                    const Capabilities& capabilities);

// The arrows beside a value: the focused option moves by one choice, without
// wrapping around and without moving the focus elsewhere.
Effect step_option(UiState& state, int direction, OptionValues& values,
                   const Capabilities& capabilities);

// Text of the status line and of the update row.
std::string update_line(const UiState& state);
// The line about the last session, from the result and code of its report
// written by the player mode.
Text session_text(std::string_view result, std::string_view code);
// Label of the Play button.
Text play_label(const UiState& state);

// What the check of the player mode leaves on the Play button.
enum class PlayGate {
    play,         // a session can start
    prepare,      // the game copy and the profile come first
    repair,       // the copy of the game is to be made again
    no_player,    // this release carries no player mode
    without_play, // the player mode cannot start a session from here
    refused,      // the player's own reason
    retry,        // busy, silent or unreadable: asked again later
};
PlayGate play_gate(bool can_play, std::string_view reason,
                   std::string_view code);

// What the end of the player's preparation leaves on the Play button.
enum class PrepareEnd {
    check_again, // prepared: the player is asked again
    offer_again, // closed in the player's own window: Play offers it again
    failed,      // Play offers it again, with what went wrong
};
PrepareEnd prepare_end(std::string_view result);

// A line built from what the player mode wrote, owned by the caller.
struct OwnedText {
    std::string fr;
    std::string en;
};
// Keep the report code for support, even for an unfamiliar refusal.
std::string player_refusal_en(std::string_view code);

// The line about the last session: a refusal gives the player's own words,
// and an unusual end names the folder of the session (left out when empty).
OwnedText session_line(std::string_view result, std::string_view code,
                       std::string_view message, std::string_view folder);
// Optional trial page: the verdict of the last trial, in its own words.
OwnedText trial_session_line(std::string_view result, std::string_view code,
                             std::string_view message);

// What the uninstall page says once the removal ended: where the progress
// stays, or why it stopped and what to do. A kept profile is never among
// what it asks to delete by hand.
OwnedText uninstall_result_text(const UninstallOutcome& outcome,
                                std::string_view root);

// Language from the preference, or from the user's preferred UI languages
// (BCP 47 tags, most preferred first) when the preference is automatic.
Language choose_language(std::string_view preference,
                         const std::vector<std::string>& preferred);

} // namespace tdur::launcher
