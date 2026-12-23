#pragma once

// Where a first installation goes. The root is shared
// with the player mode, which refuses a root outside its rules: the launcher
// applies the same rules, so that the player accepts the root it chose.
//
// A root is an absolute path of printable ASCII without spaces, 120
// characters at most, a folder named ProjetOahu on a fixed local volume,
// without reparse point, neither inside nor around the game folder or
// Documents, with enough free space. Candidates, in this order:
// %LOCALAPPDATA%\ProjetOahu, <game drive>:\ProjetOahu,
// %ProgramData%\ProjetOahu.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace tdur::launcher {

inline constexpr std::size_t kMaxRootLength = 120;
inline constexpr std::wstring_view kRootFolderName = L"ProjetOahu";

struct RootCandidate {
    std::filesystem::path path;
    bool fixed_local_volume = false;
    bool reparse_point_in_path = false;
    std::uint64_t free_bytes = 0;
};

enum class RootRefusal {
    none,
    not_absolute,
    not_printable_ascii,
    too_long,
    drive_root,
    wrong_name,
    not_fixed_volume,
    reparse_point,
    inside_game,
    contains_game,
    inside_documents,
    contains_documents,
    not_enough_space,
};
std::string_view describe(RootRefusal refusal);

RootRefusal check_install_root(const RootCandidate& candidate,
                               const std::filesystem::path& game,
                               const std::filesystem::path& documents,
                               std::uint64_t required_bytes);

struct RootChoice {
    std::optional<std::filesystem::path> root;
    std::vector<std::pair<std::filesystem::path, RootRefusal>> refused;
};
RootChoice choose_install_root(std::span<const RootCandidate> candidates,
                               const std::filesystem::path& game,
                               const std::filesystem::path& documents,
                               std::uint64_t required_bytes);

// An installation already in a candidate root. The launcher's own (its
// pointer etat\courant.json) is used as it is, whatever its free space; one
// made by the preview's own installer (installation.json without the
// launcher's pointer) is reported and never adopted.
struct ExistingRoot {
    std::filesystem::path root;
    bool preview = false;
};
std::optional<ExistingRoot>
existing_installation(std::span<const RootCandidate> candidates);

// The machine: the game folder registered by its installer (32-bit view of
// HKLM\SOFTWARE\Atari\TDU), the user's Documents, the candidates with their
// volume, reparse points and free space, and the room a game copy needs.
std::optional<std::filesystem::path> registered_game_folder();
std::filesystem::path documents_folder();
std::vector<RootCandidate>
install_root_candidates(const std::optional<std::filesystem::path>& game);
std::uint64_t
space_for_game_copy(const std::optional<std::filesystem::path>& game);

} // namespace tdur::launcher
