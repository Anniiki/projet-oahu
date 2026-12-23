#include "tdur/launcher/install_root.hpp"

#include <windows.h>

#include <objbase.h>
#include <shlobj.h>

#include <array>
#include <string>
#include <system_error>

namespace tdur::launcher {
namespace fs = std::filesystem;
namespace {

constexpr std::uint64_t kGiB = 1024ull * 1024 * 1024;
// Without a registered game, the room asked for the game copy.
constexpr std::uint64_t kDefaultCopyBytes = 12 * kGiB;

bool same_ignoring_case(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::vector<std::wstring> parts_of(const fs::path& path) {
    std::vector<std::wstring> parts;
    for (const auto& part : path.lexically_normal()) {
        if (!part.empty())
            parts.push_back(part.native());
    }
    return parts;
}

// inner is outer or below it; parts compared without case.
bool inside(const fs::path& inner, const fs::path& outer) {
    const auto a = parts_of(inner);
    const auto b = parts_of(outer);
    if (b.empty() || b.size() > a.size())
        return false;
    for (std::size_t i = 0; i < b.size(); ++i) {
        if (!same_ignoring_case(a[i], b[i]))
            return false;
    }
    return true;
}

// After the root, reject empty parts, dots, parent paths, trailing dots or
// spaces, and characters Windows forbids in names.
bool safe_parts(std::wstring_view relative) {
    if (relative.empty())
        return false;
    for (std::size_t start = 0;;) {
        const auto end = relative.find(L'\\', start);
        const auto part = relative.substr(start, end == std::wstring_view::npos
                                                     ? std::wstring_view::npos
                                                     : end - start);
        if (part.empty() || part == L"." || part == L".." ||
            part.back() == L'.' || part.back() == L' ')
            return false;
        for (const wchar_t c : part) {
            if (c < 32 || c == L':' || c == L'<' || c == L'>' || c == L'"' ||
                c == L'|' || c == L'?' || c == L'*')
                return false;
        }
        if (end == std::wstring_view::npos)
            return true;
        start = end + 1;
    }
}

std::optional<fs::path> known_folder(REFKNOWNFOLDERID id) {
    PWSTR text = nullptr;
    const HRESULT result =
        SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &text);
    std::optional<fs::path> folder;
    if (SUCCEEDED(result) && text != nullptr)
        folder = fs::path(text);
    CoTaskMemFree(text);
    return folder;
}

RootCandidate facts_of(const fs::path& path) {
    RootCandidate candidate;
    candidate.path = path;
    const std::wstring drive = path.root_name().native() + L"\\";
    candidate.fixed_local_volume = GetDriveTypeW(drive.c_str()) == DRIVE_FIXED;
    ULARGE_INTEGER available{};
    if (GetDiskFreeSpaceExW(drive.c_str(), &available, nullptr, nullptr))
        candidate.free_bytes = available.QuadPart;
    // Reparse points among the parts that exist already.
    fs::path current = path.root_path();
    for (const auto& part : path.relative_path()) {
        current /= part;
        const DWORD attributes = GetFileAttributesW(current.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES)
            break;
        if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            candidate.reparse_point_in_path = true;
            break;
        }
    }
    return candidate;
}

} // namespace

std::string_view describe(RootRefusal refusal) {
    switch (refusal) {
    case RootRefusal::none:
        return "none";
    case RootRefusal::not_absolute:
        return "not-absolute";
    case RootRefusal::not_printable_ascii:
        return "not-printable-ascii";
    case RootRefusal::too_long:
        return "too-long";
    case RootRefusal::drive_root:
        return "drive-root";
    case RootRefusal::wrong_name:
        return "wrong-name";
    case RootRefusal::not_fixed_volume:
        return "not-fixed-volume";
    case RootRefusal::reparse_point:
        return "reparse-point";
    case RootRefusal::inside_game:
        return "inside-game";
    case RootRefusal::contains_game:
        return "contains-game";
    case RootRefusal::inside_documents:
        return "inside-documents";
    case RootRefusal::contains_documents:
        return "contains-documents";
    case RootRefusal::not_enough_space:
        return "not-enough-space";
    }
    return "unknown";
}

RootRefusal check_install_root(const RootCandidate& candidate,
                               const fs::path& game, const fs::path& documents,
                               std::uint64_t required_bytes) {
    const std::wstring& text = candidate.path.native();
    if (text.size() < 4 || text[1] != L':' || text[2] != L'\\' ||
        !((text[0] >= L'A' && text[0] <= L'Z') ||
          (text[0] >= L'a' && text[0] <= L'z')))
        return RootRefusal::not_absolute;
    for (const wchar_t c : text) {
        if (c < 33 || c > 126 || c == L'"' || c == L'<' || c == L'>' ||
            c == L'|' || c == L'?' || c == L'*' || c == L'%' || c == L'/')
            return RootRefusal::not_printable_ascii;
    }
    if (text.size() > kMaxRootLength)
        return RootRefusal::too_long;
    if (text.find(L':', 2) != std::wstring::npos)
        return RootRefusal::not_absolute;
    if (!safe_parts(std::wstring_view(text).substr(3)))
        return RootRefusal::drive_root;
    if (!same_ignoring_case(candidate.path.filename().native(),
                            kRootFolderName))
        return RootRefusal::wrong_name;
    if (!candidate.fixed_local_volume)
        return RootRefusal::not_fixed_volume;
    if (candidate.reparse_point_in_path)
        return RootRefusal::reparse_point;
    if (!game.empty() && inside(candidate.path, game))
        return RootRefusal::inside_game;
    if (!game.empty() && inside(game, candidate.path))
        return RootRefusal::contains_game;
    if (!documents.empty() && inside(candidate.path, documents))
        return RootRefusal::inside_documents;
    if (!documents.empty() && inside(documents, candidate.path))
        return RootRefusal::contains_documents;
    if (candidate.free_bytes < required_bytes)
        return RootRefusal::not_enough_space;
    return RootRefusal::none;
}

RootChoice choose_install_root(std::span<const RootCandidate> candidates,
                               const fs::path& game, const fs::path& documents,
                               std::uint64_t required_bytes) {
    RootChoice choice;
    for (const auto& candidate : candidates) {
        const auto refusal =
            check_install_root(candidate, game, documents, required_bytes);
        if (refusal == RootRefusal::none) {
            choice.root = candidate.path;
            return choice;
        }
        choice.refused.emplace_back(candidate.path, refusal);
    }
    return choice;
}

std::optional<ExistingRoot>
existing_installation(std::span<const RootCandidate> candidates) {
    const auto plain_file = [](const fs::path& path) {
        const DWORD attributes = GetFileAttributesW(path.c_str());
        return attributes != INVALID_FILE_ATTRIBUTES &&
               (attributes &
                (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0;
    };
    for (const auto& candidate : candidates) {
        if (plain_file(candidate.path / L"etat" / L"courant.json"))
            return ExistingRoot{candidate.path, false};
    }
    for (const auto& candidate : candidates) {
        if (plain_file(candidate.path / L"installation.json"))
            return ExistingRoot{candidate.path, true};
    }
    return std::nullopt;
}

std::optional<fs::path> registered_game_folder() {
    std::array<wchar_t, 1024> buffer{};
    DWORD size = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Atari\\TDU",
                     L"install_path", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6432KEY,
                     nullptr, buffer.data(), &size) != ERROR_SUCCESS)
        return std::nullopt;
    std::wstring text(buffer.data());
    while (text.size() > 3 && (text.back() == L'\\' || text.back() == L' '))
        text.pop_back();
    if (text.empty())
        return std::nullopt;
    return fs::path(text);
}

fs::path documents_folder() {
    return known_folder(FOLDERID_Documents).value_or(fs::path());
}

std::vector<RootCandidate>
install_root_candidates(const std::optional<fs::path>& game) {
    std::vector<fs::path> paths;
    if (const auto local = known_folder(FOLDERID_LocalAppData))
        paths.push_back(*local / kRootFolderName);
    if (game && game->has_root_name())
        paths.push_back(fs::path(game->root_name().native() + L"\\") /
                        kRootFolderName);
    if (const auto data = known_folder(FOLDERID_ProgramData))
        paths.push_back(*data / kRootFolderName);
    std::vector<RootCandidate> candidates;
    for (const auto& path : paths)
        candidates.push_back(facts_of(path));
    return candidates;
}

// The game folder's files, its savegame folder aside (never copied), plus a
// gigabyte for the launcher, the profile and the sessions.
std::uint64_t space_for_game_copy(const std::optional<fs::path>& game) {
    if (!game)
        return kDefaultCopyBytes;
    std::uint64_t total = kGiB;
    std::error_code code;
    for (fs::recursive_directory_iterator
             it(*game, fs::directory_options::skip_permission_denied, code),
         end;
         !code && it != end; it.increment(code)) {
        if (it.depth() == 0 &&
            same_ignoring_case(it->path().filename().native(), L"savegame")) {
            it.disable_recursion_pending();
            continue;
        }
        std::error_code entry_code;
        if (!it->is_regular_file(entry_code))
            continue;
        const auto bytes = it->file_size(entry_code);
        if (!entry_code)
            total += bytes;
    }
    return code ? kDefaultCopyBytes : total;
}

} // namespace tdur::launcher
