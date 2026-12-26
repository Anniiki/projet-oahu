#pragma once

// The launcher's window: Direct2D and DirectWrite drawing of the model in
// ui_model.hpp, keyboard, mouse and XInput controllers, and the update worker.
// Release build only; test variants never open a window. The same drawing
// can be rendered to a PNG file without any window, for reviews.

#include "tdur/input/wheel_devices.hpp"
#include "tdur/launcher/options.hpp"
#include "tdur/launcher/play_history.hpp"
#include "tdur/launcher/ui_model.hpp"
#include "tdur/launcher/uninstall.hpp"
#include "tdur/launcher/updater.hpp"

#include <filesystem>
#include <optional>
#include <string>

namespace tdur::launcher {

struct WindowContext {
    std::filesystem::path root;
    // Pointers inside stay owned by the caller, which outlives the window.
    UpdaterConfig updater;
    Version installed;
    std::uint64_t installed_sequence = 0;
    std::string installed_notes_en;
    std::string installed_notes_fr;
    std::optional<std::filesystem::path> health_file;
    std::filesystem::path bootstrap;
    // The release whose trial failed, when the bootstrap came back from it.
    std::optional<Version> rolled_back_from;
    // Before the player's check; then the player decides. play_reason is
    // also shown when this release carries no player mode.
    Capabilities capabilities;
    bool play_available = false;
    Text play_reason;
    // The uninstall page alone: confirm (stage one, which hands the removal
    // over to a copy of the launcher outside the root) or running (stage
    // two, which removes what removal names).
    UninstallPhase uninstall = UninstallPhase::none;
    std::optional<UninstallRequest> removal;
    // Where the Windows entry lives: its size follows a new game copy.
    std::optional<RegistrationPlaces> places;
};

// Returns the process exit code. The caller has already checked the version
// folder the launcher runs from: the window writes the health file, when
// given, once it has run for three seconds.
int run_window(WindowContext context);

// Messages shown when no window can open, in the language of Windows.
Language system_language();
void show_message(const Text& text);
void show_message(std::string_view french, std::string_view english);

// Draws one page as the window would show it, into a PNG file, without
// opening a window or reading the installation.
struct PreviewRequest {
    Page page = Page::home;
    Language language = Language::english;
    std::size_t focus = 0;
    bool rail_focus = false;
    UpdateStatus update;
    // The uninstall page (page uninstall): its phase and what it shows.
    UninstallPhase uninstall = UninstallPhase::none;
    bool purge_progress = false;
    OwnedText uninstall_result;
    // Optional trial page: the trial ready, its stage while
    // it runs, the line of the last trial.
    bool trials = false;
    bool game_running = false;
    OwnedText trial_welcome;
    OwnedText trial_stage;
    OwnedText last_session;
    // The gameplay page: why the folder just chosen is refused.
    OwnedText folder_refused;
    std::filesystem::path game_folder;
    // The home page: the games played, seen at now_ms (0: now, UTC).
    PlayHistory history;
    std::uint64_t now_ms = 0;
    bool controller = false;
    // The games page: its list, and the first one open on this log.
    std::vector<OwnedText> games;
    std::optional<std::string> game_log;
    bool trouble_only = false;
    // The wheel page: the devices found with their states, the setup kept,
    // the assistant open on its first step.
    std::vector<input::wheel::DeviceInfo> wheel_devices;
    std::vector<input::wheel::DeviceState> wheel_states;
    std::optional<input::wheel::WheelSetup> wheel_setup;
    bool wheel_assistant = false;
    unsigned width = 1280;
    unsigned height = 760;
    std::filesystem::path file;
};
bool render_preview(const WindowContext& context, const PreviewRequest& request,
                    std::string& error);

} // namespace tdur::launcher
