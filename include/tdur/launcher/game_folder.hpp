#pragma once

// The game folder the launcher works with: the
// player's own copy of Test Drive Unlimited, read for its languages and
// given to the player mode, which copies it. In this order: the folder the
// player chose in the launcher's window, while it holds the game; the
// folder the game's installer registered (HKLM\SOFTWARE\Atari\TDU, 32-bit
// view, read, never written) when it holds the audited edition; the folder
// a search found before, while it still does. Otherwise a search of the
// usual places of the fixed disks, never on the window's thread: the only
// copy of the audited edition found is kept, several or none leave the
// choice to the player. A folder is kept in etat\dossier-du-jeu.json with
// its origin, chosen or found. Test variants read the kept folder only:
// never the registry nor the disks of the computer that runs them.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher {

// The game's program and its database bank, plain files in a plain folder.
inline constexpr std::wstring_view kGameProgramName = L"TestDriveUnlimited.exe";
bool holds_game(const std::filesystem::path& folder);
// And a program of the audited edition's size (a cheap test; the player
// mode checks its fingerprint): what the launcher adopts without asking.
bool holds_audited_game(const std::filesystem::path& folder);
// The size of the folder's program, 0 when it cannot be read.
std::uint64_t game_program_size(const std::filesystem::path& folder);
// The libraries of the original installation the folder lacks. Only a warning:
// another official edition may come without one of them.
std::vector<std::string>
missing_companions(const std::filesystem::path& folder);
// Why a folder that holds another program is refused: many copies show
// "1.66 A" with a program changed by a repack or a mod pack.
struct OtherProgram {
    std::string fr;
    std::string en;
};
OtherProgram other_program_text(std::uint64_t size);
// A game folder the launcher accepts: an absolute path of a local disk,
// fixed or removable, 240 characters at most, that never climbs.
bool is_game_folder_path(const std::filesystem::path& folder);
// a is b, or one of them is inside the other (case ignored).
bool folders_overlap(const std::filesystem::path& a,
                     const std::filesystem::path& b);

// The usual places of the game on the given fixed disks (their letters):
// for each disk, the registered path's place on it, then
// X:\Test Drive Unlimited, X:\Program Files (x86)\Atari\Test Drive Unlimited
// and X:\Program Files\Atari\Test Drive Unlimited. Never the registered
// folder itself, each place once.
std::vector<std::filesystem::path>
game_folder_candidates(const std::optional<std::filesystem::path>& registered,
                       std::span<const wchar_t> drives);
// The letters of the fixed disks of this computer.
std::vector<wchar_t> fixed_drives();

enum class GameFolderSource { chosen, registered, found, several, none };
std::string_view describe(GameFolderSource source);

struct KeptGameFolder {
    std::filesystem::path folder;
    bool chosen = false; // by the player; else found by a search
};

struct GameFolderSearch {
    std::optional<std::filesystem::path> folder; // chosen, registered, found
    GameFolderSource source = GameFolderSource::none;
    std::vector<std::filesystem::path> found; // several: the copies found
};

using FolderTest = std::function<bool(const std::filesystem::path&)>;
// Without a search of the disks: the folder chosen, the registered one, the
// one found before, in this order; holds and audited are holds_game and
// holds_audited_game, or a test's. A folder overlapping the launcher's root
// is never the game's.
GameFolderSearch
known_game_folder(const std::optional<KeptGameFolder>& kept,
                  const std::optional<std::filesystem::path>& registered,
                  const std::filesystem::path& root, const FolderTest& holds,
                  const FolderTest& audited);
// The search among the candidates: the only one holding the audited
// edition, several, or none.
GameFolderSearch
search_game_folder(std::span<const std::filesystem::path> candidates,
                   const std::filesystem::path& root,
                   const FolderTest& audited);

// etat\dossier-du-jeu.json: {"schema": 1, "folder": "<path>", "chosen": B};
// a folder is_game_folder_path refuses reads as none.
std::filesystem::path kept_game_folder_file(const std::filesystem::path& root);
std::optional<KeptGameFolder>
read_kept_game_folder(const std::filesystem::path& root);
bool keep_game_folder(const std::filesystem::path& root,
                      const std::filesystem::path& folder, bool chosen,
                      std::string& error);
bool forget_game_folder(const std::filesystem::path& root, std::string& error);

// On this computer: the known folder (a few files, quick); the search of
// the fixed disks (slow when a disk sleeps: never on the window's thread);
// both, the copy found kept in the root (first installation, command line).
// root empty (before the first installation): nothing kept, nothing read.
GameFolderSearch find_known_game_folder(const std::filesystem::path& root);
GameFolderSearch search_this_computer(const std::filesystem::path& root);
GameFolderSearch find_game_folder(const std::filesystem::path& root);

} // namespace tdur::launcher
