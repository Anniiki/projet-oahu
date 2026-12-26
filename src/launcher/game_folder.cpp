#include "tdur/launcher/game_folder.hpp"

#include "tdur/game/installation.hpp"
#include "tdur/launcher/command_line.hpp"
#include "tdur/launcher/install_root.hpp"
#include "tdur/launcher/json.hpp"
#include "tdur/launcher/platform.hpp"

#include <windows.h>

#include <cstddef>
#include <string>

namespace tdur::launcher {
namespace fs = std::filesystem;
namespace {

constexpr std::wstring_view kUsualPlaces[] = {
    L"Test Drive Unlimited",
    L"Program Files (x86)\\Atari\\Test Drive Unlimited",
    L"Program Files\\Atari\\Test Drive Unlimited",
};

bool same_text(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::vector<std::wstring> parts_of(const fs::path& path) {
    std::vector<std::wstring> parts;
    for (const auto& part : path.lexically_normal()) {
        if (!part.empty() && part.native() != L"\\")
            parts.push_back(part.native());
    }
    return parts;
}

// inner is outer or below it.
bool inside(const fs::path& inner, const fs::path& outer) {
    const auto a = parts_of(inner);
    const auto b = parts_of(outer);
    if (b.empty() || b.size() > a.size())
        return false;
    for (std::size_t i = 0; i < b.size(); ++i) {
        if (!same_text(a[i], b[i]))
            return false;
    }
    return true;
}

} // namespace

bool holds_game(const fs::path& folder) {
    return is_plain_directory(folder) &&
           is_plain_file(folder / kGameProgramName) &&
           is_plain_file(folder / L"Euro" / L"Bnk" / L"DataBase" / L"DB.bnk");
}

std::uint64_t game_program_size(const fs::path& folder) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW((folder / kGameProgramName).c_str(),
                              GetFileExInfoStandard, &data))
        return 0;
    return (std::uint64_t{data.nFileSizeHigh} << 32) | data.nFileSizeLow;
}

bool holds_audited_game(const fs::path& folder) {
    return holds_game(folder) &&
           game_program_size(folder) == tdur::game::audited_executable_size;
}

std::vector<std::string> missing_companions(const fs::path& folder) {
    std::vector<std::string> missing;
    for (const std::string_view name :
         {"binkw32.dll", "dbghelp.dll", "msvcr71.dll", "paul.dll"})
        if (!is_plain_file(folder / fs::path(name)))
            missing.emplace_back(name);
    return missing;
}

OtherProgram other_program_text(std::uint64_t size) {
    const auto grouped = [](std::uint64_t value, char mark) {
        auto digits = std::to_string(value);
        for (auto at = static_cast<std::ptrdiff_t>(digits.size()) - 3; at > 0;
             at -= 3)
            digits.insert(static_cast<std::size_t>(at), 1, mark);
        return digits;
    };
    constexpr std::uint64_t wanted = tdur::game::audited_executable_size;
    return {"contient un jeu modifié (repack ou pack de mods) : son programme "
            "fait " +
                grouped(size, ' ') + " octets, l'original 1.66 A " +
                grouped(wanted, ' '),
            "holds a modified game (repack or mod pack): its program is " +
                grouped(size, ',') + " bytes, the original 1.66 A is " +
                grouped(wanted, ',')};
}

bool is_game_folder_path(const fs::path& folder) {
    const auto& native = folder.native();
    const bool drive = native.size() >= 4 &&
                       ((native[0] >= L'A' && native[0] <= L'Z') ||
                        (native[0] >= L'a' && native[0] <= L'z')) &&
                       native[1] == L':' && native[2] == L'\\';
    if (!drive || native.size() > 240 ||
        native.find(L':', 2) != std::wstring::npos)
        return false;
    for (const auto& part : folder) {
        if (part.native() == L"..")
            return false;
    }
    const wchar_t root[] = {native[0], L':', L'\\', L'\0'};
    const UINT type = GetDriveTypeW(root);
    return type == DRIVE_FIXED || type == DRIVE_REMOVABLE;
}

bool folders_overlap(const fs::path& a, const fs::path& b) {
    return !a.empty() && !b.empty() && (inside(a, b) || inside(b, a));
}

std::vector<fs::path>
game_folder_candidates(const std::optional<fs::path>& registered,
                       std::span<const wchar_t> drives) {
    std::vector<fs::path> out;
    const auto same = [](const fs::path& a, const fs::path& b) {
        return same_text(a.lexically_normal().native(),
                         b.lexically_normal().native());
    };
    const auto add = [&](const fs::path& path) {
        if (registered && same(path, *registered))
            return;
        for (const auto& existing : out) {
            if (same(existing, path))
                return;
        }
        out.push_back(path);
    };
    for (const wchar_t drive : drives) {
        const fs::path root(std::wstring(1, drive) + L":\\");
        if (registered && registered->has_root_name() &&
            !registered->relative_path().empty())
            add(root / registered->relative_path());
        for (const auto place : kUsualPlaces)
            add(root / place);
    }
    return out;
}

std::vector<wchar_t> fixed_drives() {
    std::vector<wchar_t> drives;
    const DWORD mask = GetLogicalDrives();
    for (wchar_t letter = L'A'; letter <= L'Z'; ++letter) {
        if ((mask & (1u << (letter - L'A'))) == 0)
            continue;
        const wchar_t root[] = {letter, L':', L'\\', L'\0'};
        if (GetDriveTypeW(root) == DRIVE_FIXED)
            drives.push_back(letter);
    }
    return drives;
}

std::string_view describe(GameFolderSource source) {
    switch (source) {
    case GameFolderSource::chosen:
        return "chosen";
    case GameFolderSource::registered:
        return "registered";
    case GameFolderSource::found:
        return "found";
    case GameFolderSource::several:
        return "several";
    case GameFolderSource::none:
        return "none";
    }
    return "none";
}

GameFolderSearch known_game_folder(const std::optional<KeptGameFolder>& kept,
                                   const std::optional<fs::path>& registered,
                                   const fs::path& root,
                                   const FolderTest& holds,
                                   const FolderTest& audited) {
    const auto usable = [&](const fs::path& folder) {
        return is_game_folder_path(folder) && !folders_overlap(folder, root);
    };
    GameFolderSearch search;
    if (kept && kept->chosen && usable(kept->folder) && holds(kept->folder)) {
        search.folder = kept->folder;
        search.source = GameFolderSource::chosen;
    } else if (registered && usable(*registered) && audited(*registered)) {
        search.folder = *registered;
        search.source = GameFolderSource::registered;
    } else if (kept && !kept->chosen && usable(kept->folder) &&
               audited(kept->folder)) {
        search.folder = kept->folder;
        search.source = GameFolderSource::found;
    }
    return search;
}

GameFolderSearch search_game_folder(std::span<const fs::path> candidates,
                                    const fs::path& root,
                                    const FolderTest& audited) {
    GameFolderSearch search;
    for (const auto& candidate : candidates) {
        if (is_game_folder_path(candidate) &&
            !folders_overlap(candidate, root) && audited(candidate))
            search.found.push_back(candidate);
    }
    if (search.found.size() == 1) {
        search.folder = search.found.front();
        search.source = GameFolderSource::found;
    } else if (!search.found.empty()) {
        search.source = GameFolderSource::several;
    }
    return search;
}

fs::path kept_game_folder_file(const fs::path& root) {
    return root / L"etat" / L"dossier-du-jeu.json";
}

std::optional<KeptGameFolder> read_kept_game_folder(const fs::path& root) {
    std::string text;
    std::string error;
    if (!read_small_file(kept_game_folder_file(root), 4096, text, error))
        return std::nullopt;
    const auto parsed = json::parse(text, {4096, 2});
    if (!parsed.value || parsed.value->kind != json::Value::Kind::object)
        return std::nullopt;
    const auto* schema = json::find(*parsed.value, "schema");
    const auto* folder = json::find(*parsed.value, "folder");
    const auto* chosen = json::find(*parsed.value, "chosen");
    const auto value = folder != nullptr ? json::as_string(*folder)
                                         : std::optional<std::string_view>{};
    const auto flag =
        chosen != nullptr ? json::as_bool(*chosen) : std::optional<bool>(false);
    if (schema == nullptr ||
        json::as_unsigned(*schema) != std::optional<std::uint64_t>(1) ||
        !value || value->empty() || !flag)
        return std::nullopt;
    const fs::path path = fs::path(widen(*value)).lexically_normal();
    if (!is_game_folder_path(path))
        return std::nullopt;
    return KeptGameFolder{path, *flag};
}

bool keep_game_folder(const fs::path& root, const fs::path& folder, bool chosen,
                      std::string& error) {
    if (!is_game_folder_path(folder)) {
        error = "not a folder of a local disk: " + narrow(folder.wstring());
        return false;
    }
    JsonObject content;
    content.number("schema", 1);
    content.text("folder", narrow(folder.lexically_normal().wstring()));
    content.boolean("chosen", chosen);
    return ensure_plain_directory(root / L"etat", error) &&
           write_file_atomically(kept_game_folder_file(root), content.str(),
                                 error);
}

bool forget_game_folder(const fs::path& root, std::string& error) {
    const auto file = kept_game_folder_file(root);
    if (DeleteFileW(file.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND)
        return true;
    error = "cannot forget the game folder: error " +
            std::to_string(GetLastError());
    return false;
}

GameFolderSearch find_known_game_folder(const fs::path& root) {
    const auto kept = root.empty() ? std::nullopt : read_kept_game_folder(root);
#if defined(TDUR_LAUNCHER_FIXTURE)
    const std::optional<fs::path> registered;
#else
    const auto registered = registered_game_folder();
#endif
    return known_game_folder(kept, registered, root, holds_game,
                             holds_audited_game);
}

GameFolderSearch search_this_computer(const fs::path& root) {
#if defined(TDUR_LAUNCHER_FIXTURE)
    static_cast<void>(root);
    return {};
#else
    const auto candidates =
        game_folder_candidates(registered_game_folder(), fixed_drives());
    return search_game_folder(candidates, root, holds_audited_game);
#endif
}

GameFolderSearch find_game_folder(const fs::path& root) {
    auto known = find_known_game_folder(root);
    if (known.folder)
        return known;
    auto search = search_this_computer(root);
    std::string ignored;
    if (search.folder && !root.empty())
        keep_game_folder(root, *search.folder, false, ignored);
    return search;
}

} // namespace tdur::launcher
