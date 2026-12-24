#pragma once

// Shortcuts, the Windows uninstall entry and removal.
// The launcher
// removes what it placed and asks the player mode to remove what the player
// placed (player.hpp); the progress made with Projet Oʻahu is kept unless
// its removal is asked. Nothing outside the root is touched but the
// shortcuts and the entry, each removed only when it names this root.

#include "tdur/launcher/platform.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher {

// Key of the entry under HKEY_CURRENT_USER: distinct from the one of the
// preview's own installer (ProjetOahu), so that neither replaces the other.
inline constexpr std::wstring_view kUninstallKey =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
    L"ProjetOahu-Lanceur";
inline constexpr std::wstring_view kDisplayName = L"Projet Oʻahu";
inline constexpr std::wstring_view kShortcutFileName = L"Projet Oʻahu.lnk";
// Keys of the tests live under this one only.
inline constexpr std::wstring_view kTestKeyPrefix =
    L"Software\\ProjetOahu-Essais\\";

// Where the shortcuts and the entry go: the user's desktop, Start menu and
// uninstall key in a release build; folders and a key of the test in a test
// variant.
struct RegistrationPlaces {
    std::wstring uninstall_key; // under HKEY_CURRENT_USER
    std::filesystem::path desktop;
    std::filesystem::path programs; // the Start menu's Programs folder
};
std::optional<RegistrationPlaces> user_registration_places(std::string& error);
// A test variant's places: a key under kTestKeyPrefix and two folders of
// the test; anything else is refused.
std::optional<RegistrationPlaces>
test_registration_places(std::wstring_view key,
                         const std::filesystem::path& folder,
                         std::string& error);

struct UninstallEntry {
    std::wstring display_name;
    std::wstring display_version;
    std::wstring publisher;
    std::wstring install_location;
    std::wstring display_icon;
    std::wstring uninstall_string;
    std::uint32_t estimated_size_kb = 0;
};
// The entry of the installation in root: the bootstrap, the only fixed file
// of an installation, uninstalls it.
UninstallEntry uninstall_entry_for(const std::filesystem::path& root,
                                   std::string_view version,
                                   std::uint64_t bytes);
// The key must be kUninstallKey or a key under kTestKeyPrefix.
bool write_uninstall_entry(const RegistrationPlaces& places,
                           const UninstallEntry& entry, std::string& error);
std::optional<UninstallEntry>
read_uninstall_entry(const RegistrationPlaces& places);
// The entry names another installation whose bootstrap is still there:
// it is never written over.
bool entry_of_another_installation(const RegistrationPlaces& places,
                                   const std::filesystem::path& root);
// Removed only when it names this root; true when nothing of this root is
// left.
bool remove_uninstall_entry(const RegistrationPlaces& places,
                            const std::filesystem::path& root,
                            std::string& error);

bool create_shortcut(const std::filesystem::path& link,
                     const std::filesystem::path& target, std::string& error);
std::optional<std::filesystem::path>
shortcut_target(const std::filesystem::path& link);
// Removed only when it starts target; true when nothing of it is left.
bool remove_shortcut_to(const std::filesystem::path& link,
                        const std::filesystem::path& target,
                        std::string& error);

// Bytes of the files of a tree; a reparse point is never followed.
std::uint64_t tree_bytes(const std::filesystem::path& root);

// Shortcuts and entry of a new installation: what failed is named, and
// nothing is undone for it. The entry or a shortcut of another installation
// whose bootstrap is still there is left as it is.
struct RegistrationOutcome {
    bool entry = false;
    bool desktop = false;
    bool programs = false;
    std::string detail;
};
RegistrationOutcome register_installation(const RegistrationPlaces& places,
                                          const std::filesystem::path& root,
                                          std::string_view version);
// The entry follows the version that runs: written when missing or when it
// names another version, keeping its size, which only resize measures again
// (the tree of a game copy is long to walk). An entry of another
// installation whose bootstrap is still there is left alone.
bool refresh_uninstall_entry(const RegistrationPlaces& places,
                             const std::filesystem::path& root,
                             std::string_view version, bool resize,
                             std::string& error);

// Stage one of an uninstallation: a copy of the running launcher, in the
// user's temporary folder, waits for this process to end, then removes the
// installation, since a running program cannot delete its own folder. The
// copy is started with --uninstall-stage2 --root <root> --parent-handle <h>,
// --purge-progress when asked, and extra; copies left by earlier
// uninstallations are removed first when they no longer run.
bool hand_over_uninstall(const std::filesystem::path& root, bool purge_progress,
                         const std::vector<std::wstring>& extra,
                         bool hidden_console, std::string& error);
// Stage two waits for stage one through the handle it inherited.
bool wait_for_parent(std::wstring_view handle_text, unsigned timeout_ms);

// A program running from inside the root (a launcher window, the player
// mode, the game copy, a bootstrap closing), this process aside: the image
// of the first one found.
std::optional<std::filesystem::path>
program_running_under(const std::filesystem::path& root);

struct UninstallRequest {
    std::filesystem::path root;
    RegistrationPlaces places;
    // Programs of the direct renderer, prepared for the whole account (see
    // prepare_direct_renderer): derived data, always removed. Empty: none.
    std::filesystem::path shader_programs;
    bool purge_progress = false;
    // Test variants: the stand-in player is a console program.
    bool hidden_console = false;
    unsigned player_timeout_ms = 15 * 60 * 1000;
    unsigned lock_wait_ms = 30000;
    // The trace of the removal, kept outside the root it removes.
    const Logger* log = nullptr;
};
struct UninstallOutcome {
    bool ok = false;
    bool progress_kept = false;
    bool root_removed = false;
    // Where an unfinished removal stopped, and why:
    //   root: not-absolute, not-a-root, not-private;
    //   busy: locked, game-running, in-use (a program of the root runs),
    //         programme-in-use (its programs cannot be set aside);
    //   player: player-missing, player-not-started, player-timeout,
    //           player-no-report, entries-left, or the player's own code;
    //   launcher: left (what could not be removed is in left).
    // Nothing of the launcher is removed before the player mode has removed
    // its own entries; at root, busy and player, nothing is removed at all.
    std::string stage;
    std::string code;
    std::string message; // the player mode's own words, in French
    std::string detail;  // technical, in English
    // Entries left in the root (a kept profile aside) and registrations
    // that could not be removed.
    std::vector<std::string> left;
};
UninstallOutcome uninstall_installation(const UninstallRequest& request);

} // namespace tdur::launcher
