#include "tdur/launcher/uninstall.hpp"

#include "tdur/launcher/command_line.hpp"
#include "tdur/launcher/install_root.hpp"
#include "tdur/launcher/manifest.hpp"
#include "tdur/launcher/platform.hpp"
#include "tdur/launcher/player.hpp"
#include "tdur/launcher/updater.hpp"

#include <windows.h>

#include <objbase.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cwchar>
#include <format>
#include <system_error>
#include <utility>

namespace tdur::launcher {
namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace {

// Copies of the launcher left in the temporary folder by earlier
// uninstallations: a running program cannot delete its own image.
constexpr std::wstring_view kHandOverPrefix =
    L"ProjetOahu-lanceur-desinstallation-";

// The player mode's entries of a root: the game copy, its inventory, its
// record and their temporary files. Its profile goes with the progress only.
constexpr std::wstring_view kPlayerEntries[] = {
    L"jeu", L"jeu.inventaire", L"installation.json", L"installation.json.tmp",
    L"jeu.inventaire.tmp"};
constexpr std::wstring_view kProfileFolder = L"joueur";

// The shell stores the long names of an existing target in a shortcut, even
// when it was given short ones: both sides are compared by their long names.
bool same_path(const fs::path& a, const fs::path& b) {
    const std::wstring x = long_form(a).native();
    const std::wstring y = long_form(b).native();
    return CompareStringOrdinal(x.data(), static_cast<int>(x.size()), y.data(),
                                static_cast<int>(y.size()), TRUE) == CSTR_EQUAL;
}

// Only the launcher's own key, or a key of the tests, is ever written or
// removed: never an empty name that would mean the whole of
// HKEY_CURRENT_USER.
bool known_key(std::wstring_view key, std::string& error) {
    const bool test = key.starts_with(kTestKeyPrefix) &&
                      key.size() > kTestKeyPrefix.size() &&
                      key.find(L"..") == std::wstring_view::npos;
    if (key == kUninstallKey || test)
        return true;
    error = "not the launcher's uninstall key";
    return false;
}

// A shortcut that may be written: none yet, this root's own, or one whose
// target is gone.
bool shortcut_free(const fs::path& link, const fs::path& target) {
    if (!path_exists(link))
        return true;
    const auto points = shortcut_target(link);
    return !points || same_path(*points, target) || !path_exists(*points);
}

std::optional<fs::path> known_folder(REFKNOWNFOLDERID id) {
    PWSTR text = nullptr;
    std::optional<fs::path> folder;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &text)) &&
        text != nullptr)
        folder = fs::path(text);
    CoTaskMemFree(text);
    return folder;
}

std::string hresult_text(std::string_view what, HRESULT result) {
    return std::format("{}: error 0x{:08X}", what,
                       static_cast<std::uint32_t>(result));
}

// COM for the shell links of this thread, whatever the thread had before.
class ComScope {
  public:
    ComScope()
        : result_(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED |
                                              COINIT_DISABLE_OLE1DDE)) {}
    ~ComScope() {
        if (SUCCEEDED(result_))
            CoUninitialize();
    }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

  private:
    HRESULT result_;
};

bool set_string(HKEY key, const wchar_t* name, const std::wstring& value) {
    return RegSetValueExW(key, name, 0, REG_SZ,
                          reinterpret_cast<const BYTE*>(value.c_str()),
                          static_cast<DWORD>((value.size() + 1) *
                                             sizeof(wchar_t))) == ERROR_SUCCESS;
}

bool set_number(HKEY key, const wchar_t* name, DWORD value) {
    return RegSetValueExW(key, name, 0, REG_DWORD,
                          reinterpret_cast<const BYTE*>(&value),
                          sizeof(value)) == ERROR_SUCCESS;
}

std::optional<std::wstring> get_string(const std::wstring& key,
                                       const wchar_t* name) {
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_SZ,
                     nullptr, nullptr, &size) != ERROR_SUCCESS ||
        size == 0 || size > 64 * 1024)
        return std::nullopt;
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_SZ,
                     nullptr, value.data(), &size) != ERROR_SUCCESS)
        return std::nullopt;
    value.resize(wcsnlen(value.c_str(), value.size()));
    return value;
}

std::optional<DWORD> get_number(const std::wstring& key, const wchar_t* name) {
    DWORD value = 0;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_DWORD,
                     nullptr, &value, &size) != ERROR_SUCCESS)
        return std::nullopt;
    return value;
}

std::uint64_t tree_bytes_at(const fs::path& folder, int depth) {
    if (depth > 32)
        return 0;
    std::uint64_t total = 0;
    WIN32_FIND_DATAW data{};
    const HANDLE find =
        FindFirstFileExW((folder / L"*").c_str(), FindExInfoBasic, &data,
                         FindExSearchNameMatch, nullptr, 0);
    if (find == INVALID_HANDLE_VALUE)
        return 0;
    do {
        const std::wstring_view name(data.cFileName);
        if (name == L"." || name == L".." ||
            (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            continue;
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
            total += tree_bytes_at(folder / name, depth + 1);
        else
            total += (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) |
                     data.nFileSizeLow;
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return total;
}

// The version folder whose player mode removes its entries: the current
// version, then the previous one, then the highest version folder that
// holds a player when the pointer cannot be read.
std::optional<fs::path> player_folder(const fs::path& root) {
    std::vector<fs::path> candidates;
    InstallState state;
    std::string error;
    if (load_state(root, state, error)) {
        candidates.push_back(version_folder(root, state.current));
        if (state.previous)
            candidates.push_back(version_folder(root, *state.previous));
    }
    std::vector<std::pair<Version, fs::path>> found;
    std::error_code code;
    for (fs::directory_iterator it(programme_folder(root), code), end;
         !code && it != end; it.increment(code)) {
        std::error_code entry_code;
        if (it->symlink_status(entry_code).type() != fs::file_type::directory)
            continue;
        if (const auto version =
                parse_version(narrow(it->path().filename().wstring())))
            found.emplace_back(*version, it->path());
    }
    std::sort(found.begin(), found.end(),
              [](const auto& a, const auto& b) { return b.first < a.first; });
    for (const auto& item : found)
        candidates.push_back(item.second);
    for (const auto& folder : candidates) {
        if (is_plain_file(folder / widen(kPlayerFileName)))
            return folder;
    }
    return std::nullopt;
}

} // namespace

std::optional<RegistrationPlaces> user_registration_places(std::string& error) {
    const auto desktop = known_folder(FOLDERID_Desktop);
    const auto programs = known_folder(FOLDERID_Programs);
    if (!desktop || !programs) {
        error = "the user's desktop or Start menu cannot be found";
        return std::nullopt;
    }
    return RegistrationPlaces{std::wstring(kUninstallKey), *desktop, *programs};
}

std::optional<RegistrationPlaces>
test_registration_places(std::wstring_view key, const fs::path& folder,
                         std::string& error) {
    if (!key.starts_with(kTestKeyPrefix) ||
        key.size() <= kTestKeyPrefix.size() ||
        key.find(L"..") != std::wstring_view::npos) {
        error = "the test key must be under HKCU\\" + narrow(kTestKeyPrefix);
        return std::nullopt;
    }
    if (!folder.is_absolute()) {
        error = "the test folder must be absolute";
        return std::nullopt;
    }
    RegistrationPlaces places{std::wstring(key), folder / L"bureau",
                              folder / L"programmes"};
    if (!ensure_plain_directory(folder, error) ||
        !ensure_plain_directory(places.desktop, error) ||
        !ensure_plain_directory(places.programs, error))
        return std::nullopt;
    return places;
}

UninstallEntry uninstall_entry_for(const fs::path& root,
                                   std::string_view version,
                                   std::uint64_t bytes) {
    const std::wstring bootstrap = (root / widen(kBootstrapFileName)).wstring();
    UninstallEntry entry;
    entry.display_name = kDisplayName;
    entry.display_version = widen(version);
    entry.publisher = kDisplayName;
    entry.install_location = root.wstring();
    entry.display_icon = bootstrap + L",0";
    // A root holds neither a space nor a quote (install_root.hpp).
    entry.uninstall_string = L"\"" + bootstrap + L"\" --uninstall";
    entry.estimated_size_kb = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(bytes / 1024, 0xFFFFFFFFull));
    return entry;
}

bool write_uninstall_entry(const RegistrationPlaces& places,
                           const UninstallEntry& entry, std::string& error) {
    if (!known_key(places.uninstall_key, error))
        return false;
    HKEY key = nullptr;
    const LSTATUS created = RegCreateKeyExW(
        HKEY_CURRENT_USER, places.uninstall_key.c_str(), 0, nullptr,
        REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key, nullptr);
    if (created != ERROR_SUCCESS) {
        error =
            std::format("cannot write the uninstall entry (error {})", created);
        return false;
    }
    const bool ok =
        set_string(key, L"DisplayName", entry.display_name) &&
        set_string(key, L"DisplayVersion", entry.display_version) &&
        set_string(key, L"Publisher", entry.publisher) &&
        set_string(key, L"InstallLocation", entry.install_location) &&
        set_string(key, L"DisplayIcon", entry.display_icon) &&
        set_string(key, L"UninstallString", entry.uninstall_string) &&
        set_number(key, L"NoModify", 1) && set_number(key, L"NoRepair", 1) &&
        set_number(key, L"EstimatedSize", entry.estimated_size_kb);
    RegCloseKey(key);
    if (!ok)
        error = "cannot write the values of the uninstall entry";
    return ok;
}

std::optional<UninstallEntry>
read_uninstall_entry(const RegistrationPlaces& places) {
    const auto& key = places.uninstall_key;
    const auto location = get_string(key, L"InstallLocation");
    if (!location)
        return std::nullopt;
    UninstallEntry entry;
    entry.install_location = *location;
    entry.display_name = get_string(key, L"DisplayName").value_or(L"");
    entry.display_version = get_string(key, L"DisplayVersion").value_or(L"");
    entry.publisher = get_string(key, L"Publisher").value_or(L"");
    entry.display_icon = get_string(key, L"DisplayIcon").value_or(L"");
    entry.uninstall_string = get_string(key, L"UninstallString").value_or(L"");
    entry.estimated_size_kb = get_number(key, L"EstimatedSize").value_or(0);
    return entry;
}

bool entry_of_another_installation(const RegistrationPlaces& places,
                                   const fs::path& root) {
    const auto entry = read_uninstall_entry(places);
    if (!entry)
        return false;
    const fs::path location(entry->install_location);
    return !same_path(location, root) && location.is_absolute() &&
           path_exists(location / widen(kBootstrapFileName));
}

bool remove_uninstall_entry(const RegistrationPlaces& places,
                            const fs::path& root, std::string& error) {
    if (!known_key(places.uninstall_key, error))
        return false;
    const auto entry = read_uninstall_entry(places);
    if (!entry || !same_path(fs::path(entry->install_location), root))
        return true; // none, or another installation's
    const LSTATUS removed =
        RegDeleteTreeW(HKEY_CURRENT_USER, places.uninstall_key.c_str());
    if (removed != ERROR_SUCCESS && removed != ERROR_FILE_NOT_FOUND) {
        error = std::format("cannot remove the uninstall entry (error {})",
                            removed);
        return false;
    }
    const LSTATUS key_removed =
        RegDeleteKeyW(HKEY_CURRENT_USER, places.uninstall_key.c_str());
    if (key_removed != ERROR_SUCCESS && key_removed != ERROR_FILE_NOT_FOUND) {
        error = std::format("cannot remove the uninstall key (error {})",
                            key_removed);
        return false;
    }
    return true;
}

bool create_shortcut(const fs::path& link, const fs::path& target,
                     std::string& error) {
    ComScope com;
    ComPtr<IShellLinkW> shell;
    HRESULT result =
        CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(shell.GetAddressOf()));
    if (FAILED(result)) {
        error = hresult_text("shell link", result);
        return false;
    }
    const std::wstring description(kDisplayName);
    result = shell->SetPath(target.c_str());
    if (SUCCEEDED(result))
        result = shell->SetWorkingDirectory(target.parent_path().c_str());
    if (SUCCEEDED(result))
        result = shell->SetDescription(description.c_str());
    if (SUCCEEDED(result))
        result = shell->SetIconLocation(target.c_str(), 0);
    ComPtr<IPersistFile> file;
    if (SUCCEEDED(result))
        result = shell.As(&file);
    if (SUCCEEDED(result))
        result = file->Save(link.c_str(), TRUE);
    if (FAILED(result)) {
        error = hresult_text("shortcut " + narrow(link.wstring()), result);
        return false;
    }
    return true;
}

std::optional<fs::path> shortcut_target(const fs::path& link) {
    if (!is_plain_file(link))
        return std::nullopt;
    ComScope com;
    ComPtr<IShellLinkW> shell;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(shell.GetAddressOf()))))
        return std::nullopt;
    ComPtr<IPersistFile> file;
    if (FAILED(shell.As(&file)) || FAILED(file->Load(link.c_str(), STGM_READ)))
        return std::nullopt;
    std::array<wchar_t, 2 * MAX_PATH> buffer{};
    if (shell->GetPath(buffer.data(), static_cast<int>(buffer.size()), nullptr,
                       SLGP_RAWPATH) != S_OK ||
        buffer[0] == L'\0')
        return std::nullopt;
    return fs::path(buffer.data());
}

bool remove_shortcut_to(const fs::path& link, const fs::path& target,
                        std::string& error) {
    if (!path_exists(link))
        return true;
    const auto points = shortcut_target(link);
    if (!points || !same_path(*points, target))
        return true; // someone else's shortcut: left alone
    if (!DeleteFileW(link.c_str())) {
        error = std::format("cannot remove {} (error {})",
                            narrow(link.wstring()), GetLastError());
        return false;
    }
    return true;
}

std::uint64_t tree_bytes(const fs::path& root) {
    return tree_bytes_at(root, 0);
}

RegistrationOutcome register_installation(const RegistrationPlaces& places,
                                          const fs::path& root,
                                          std::string_view version) {
    RegistrationOutcome out;
    std::string error;
    if (entry_of_another_installation(places, root)) {
        out.detail += "entry: another installation's, left alone; ";
    } else {
        out.entry = write_uninstall_entry(
            places, uninstall_entry_for(root, version, tree_bytes(root)),
            error);
        if (!out.entry)
            out.detail += "entry: " + error + "; ";
    }
    const fs::path bootstrap = root / widen(kBootstrapFileName);
    const auto shortcut = [&](const fs::path& folder, const char* name) {
        const fs::path link = folder / kShortcutFileName;
        if (!shortcut_free(link, bootstrap)) {
            out.detail += std::string(name) + ": another installation's, left "
                                              "alone; ";
            return false;
        }
        if (create_shortcut(link, bootstrap, error))
            return true;
        out.detail += std::string(name) + ": " + error + "; ";
        return false;
    };
    out.desktop = shortcut(places.desktop, "desktop");
    out.programs = shortcut(places.programs, "Start menu");
    return out;
}

bool refresh_uninstall_entry(const RegistrationPlaces& places,
                             const fs::path& root, std::string_view version,
                             bool resize, std::string& error) {
    if (entry_of_another_installation(places, root))
        return true; // another installation's entry stays its own
    std::uint64_t bytes = 0;
    const auto existing = read_uninstall_entry(places);
    if (existing && same_path(fs::path(existing->install_location), root)) {
        if (!resize && existing->display_version == widen(version))
            return true;
        bytes = static_cast<std::uint64_t>(existing->estimated_size_kb) * 1024;
    }
    if (resize)
        bytes = tree_bytes(root);
    return write_uninstall_entry(
        places, uninstall_entry_for(root, version, bytes), error);
}

std::optional<fs::path> program_running_under(const fs::path& root) {
    const std::wstring prefix = long_form(root).wstring() + L"\\";
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return std::nullopt;
    std::optional<fs::path> found;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(snapshot, &entry); more && !found;
         more = Process32NextW(snapshot, &entry)) {
        if (entry.th32ProcessID == GetCurrentProcessId())
            continue;
        const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,
                                           FALSE, entry.th32ProcessID);
        if (process == nullptr)
            continue;
        std::array<wchar_t, 32768> image{};
        DWORD size = static_cast<DWORD>(image.size());
        if (QueryFullProcessImageNameW(process, 0, image.data(), &size)) {
            const fs::path program =
                long_form(std::wstring(image.data(), size));
            const std::wstring& name = program.native();
            if (name.size() > prefix.size() &&
                CompareStringOrdinal(
                    name.data(), static_cast<int>(prefix.size()), prefix.data(),
                    static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL)
                found = program;
        }
        CloseHandle(process);
    }
    CloseHandle(snapshot);
    return found;
}

bool hand_over_uninstall(const fs::path& root, bool purge_progress,
                         const std::vector<std::wstring>& extra,
                         bool hidden_console, std::string& error) {
    const auto self = executable_path();
    if (!self) {
        error = "cannot locate the launcher";
        return false;
    }
    std::array<wchar_t, MAX_PATH + 1> buffer{};
    const DWORD length =
        GetTempPathW(static_cast<DWORD>(buffer.size()), buffer.data());
    if (length == 0 || length > MAX_PATH) {
        error = "no temporary folder";
        return false;
    }
    const fs::path temp(std::wstring(buffer.data(), length));
    // Copies of earlier uninstallations, removed when they no longer run.
    WIN32_FIND_DATAW data{};
    const HANDLE find = FindFirstFileExW(
        (temp / (std::wstring(kHandOverPrefix) + L"*.exe")).c_str(),
        FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
    if (find != INVALID_HANDLE_VALUE) {
        std::vector<std::wstring> names;
        do {
            if ((data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY |
                                          FILE_ATTRIBUTE_REPARSE_POINT)) == 0)
                names.emplace_back(data.cFileName);
        } while (FindNextFileW(find, &data));
        FindClose(find);
        for (const auto& name : names)
            DeleteFileW((temp / name).c_str());
    }
    const fs::path copy =
        temp / (std::wstring(kHandOverPrefix) +
                std::to_wstring(GetCurrentProcessId()) + L".exe");
    if (!CopyFileW(self->c_str(), copy.c_str(), FALSE)) {
        error =
            std::format("cannot copy the launcher (error {})", GetLastError());
        return false;
    }
    // Stage two waits on this handle; it stays open until this process ends.
    HANDLE inherited = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(),
                         GetCurrentProcess(), &inherited, SYNCHRONIZE, TRUE,
                         0)) {
        error = std::format("cannot prepare the uninstaller (error {})",
                            GetLastError());
        DeleteFileW(copy.c_str());
        return false;
    }
    std::vector<std::wstring> arguments{
        copy.wstring(),
        L"--uninstall-stage2",
        L"--root",
        root.wstring(),
        L"--parent-handle",
        std::to_wstring(reinterpret_cast<std::uintptr_t>(inherited))};
    if (purge_progress)
        arguments.emplace_back(L"--purge-progress");
    arguments.insert(arguments.end(), extra.begin(), extra.end());
    std::wstring command;
    for (const auto& argument : arguments) {
        if (!command.empty())
            command += L' ';
        command += quote_argument(argument);
    }
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<std::byte> storage(size);
    auto* attributes =
        reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    bool started = false;
    if (InitializeProcThreadAttributeList(attributes, 1, 0, &size)) {
        HANDLE handles[] = {inherited};
        if (UpdateProcThreadAttribute(
                attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles,
                sizeof(handles), nullptr, nullptr)) {
            STARTUPINFOEXW startup{};
            startup.StartupInfo.cb = sizeof(startup);
            startup.lpAttributeList = attributes;
            PROCESS_INFORMATION created{};
            const DWORD flags = EXTENDED_STARTUPINFO_PRESENT |
                                (hidden_console ? CREATE_NO_WINDOW : 0u);
            started =
                CreateProcessW(copy.c_str(), command.data(), nullptr, nullptr,
                               TRUE, flags, nullptr, temp.c_str(),
                               &startup.StartupInfo, &created) != FALSE;
            if (started) {
                CloseHandle(created.hThread);
                CloseHandle(created.hProcess);
            }
        }
        DeleteProcThreadAttributeList(attributes);
    }
    if (!started) {
        error = std::format("cannot start the uninstaller (error {})",
                            GetLastError());
        CloseHandle(inherited);
        DeleteFileW(copy.c_str());
    }
    return started;
}

bool wait_for_parent(std::wstring_view handle_text, unsigned timeout_ms) {
    std::uintptr_t value = 0;
    if (handle_text.empty() || handle_text.size() > 20)
        return false;
    for (const wchar_t c : handle_text) {
        if (c < L'0' || c > L'9')
            return false;
        const auto digit = static_cast<std::uintptr_t>(c - L'0');
        if (value > (UINTPTR_MAX - digit) / 10)
            return false;
        value = value * 10 + digit;
    }
    if (value == 0)
        return false;
    const auto handle = reinterpret_cast<HANDLE>(value);
    const DWORD waited = WaitForSingleObject(handle, timeout_ms);
    CloseHandle(handle);
    return waited == WAIT_OBJECT_0;
}

namespace {

// A scanner may hold a file for a moment: a folder that cannot be set aside
// is tried again for a few seconds, like the bootstrap below.
bool retire_patiently(const fs::path& path, std::string& error) {
    for (int attempt = 0;; ++attempt) {
        if (retire_folder(path, error))
            return true;
        if (attempt == 20 || !path_exists(path))
            return false;
        Sleep(250);
    }
}

// What was set aside but not wholly deleted: the launcher's own folders of
// the root, known by their name and mark. False when one stays.
bool remove_retired(const fs::path& root, std::string& error) {
    for (int attempt = 0; attempt < 20; ++attempt) {
        std::vector<fs::path> retired;
        std::error_code code;
        for (fs::directory_iterator it(root, code), end; !code && it != end;
             it.increment(code)) {
            const auto name = it->path().filename().wstring();
            for (const auto& own : {programme_folder(root), root / L"etat"}) {
                if (name.starts_with(own.filename().wstring() +
                                     std::wstring(kRetiredMark)) &&
                    is_plain_directory(it->path()))
                    retired.push_back(it->path());
            }
        }
        bool held = false;
        for (const auto& path : retired)
            held = !remove_tree(path, error) || held;
        if (!held)
            return true;
        Sleep(250);
    }
    return false;
}

// A shortcut held by a scanner can be neither read nor deleted: its release
// is awaited for a few seconds.
void await_release(const fs::path& file) {
    for (int attempt = 0; attempt < 20; ++attempt) {
        const HANDLE handle =
            CreateFileW(file.c_str(), GENERIC_READ | DELETE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_EXISTING, 0, nullptr);
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
            return;
        }
        if (GetLastError() != ERROR_SHARING_VIOLATION)
            return;
        Sleep(250);
    }
}

} // namespace

UninstallOutcome uninstall_installation(const UninstallRequest& request) {
    UninstallOutcome out;
    const fs::path root = request.root.lexically_normal();
    const auto note = [&](const std::string& line) {
        if (request.log != nullptr)
            request.log->line(line);
    };
    const auto stop = [&](std::string stage, std::string code,
                          std::string detail) {
        note("uninstall stopped at " + stage + ": " + code + " " + detail);
        out.stage = std::move(stage);
        out.code = std::move(code);
        out.detail = std::move(detail);
        return out;
    };
    std::string error;
    note("uninstall " + narrow(root.wstring()) +
         (request.purge_progress ? ", progress removed" : ", progress kept"));
    // A root of the launcher only: absolute, its name, a plain folder with
    // the launcher's pointer, and private like every root the bootstrap
    // starts: no program of it runs from a folder others may change.
    if (!root.is_absolute())
        return stop("root", "not-absolute", narrow(root.wstring()));
    if (!same_name_ignoring_case(root.filename().wstring(), kRootFolderName) ||
        !is_plain_directory(root) || !is_plain_file(state_file(root)))
        return stop("root", "not-a-root", narrow(root.wstring()));
    bool others = true;
    if (!others_may_write(root, others, error) || others)
        return stop("root", "not-private", error);
    const auto lock = RootMutex::acquire(root, request.lock_wait_ms, error);
    if (!lock)
        return stop("busy", "locked", error);
    if (session_running(root))
        return stop("busy", "game-running", "a game session runs");
    // A program of the root still running (a launcher window, the player
    // mode, a bootstrap closing): a few seconds for one that is closing.
    for (int attempt = 0;; ++attempt) {
        const auto running = program_running_under(root);
        if (!running)
            break;
        if (attempt == 20)
            return stop("busy", "in-use", narrow(running->wstring()));
        Sleep(250);
    }

    // 1. The player mode removes what it placed; its profile only with the
    // progress. Nothing of the launcher goes before.
    const fs::path profile = root / kProfileFolder;
    bool player_entries = request.purge_progress && path_exists(profile);
    for (const auto entry : kPlayerEntries)
        player_entries = player_entries || path_exists(root / entry);
    if (player_entries) {
        const auto folder = player_folder(root);
        if (!folder)
            return stop("player", "player-missing", "no player mode left");
        const auto report =
            uninstall_player(root, *folder, request.purge_progress,
                             request.hidden_console, request.player_timeout_ms);
        if (report.result != "ok") {
            out.message = report.message;
            return stop("player", report.code, report.result);
        }
        for (const auto entry : kPlayerEntries) {
            if (path_exists(root / entry))
                return stop("player", "entries-left", narrow(entry));
        }
        if (request.purge_progress && path_exists(profile))
            return stop("player", "entries-left", narrow(kProfileFolder));
        note("player mode removed its entries");
    }
    out.progress_kept = path_exists(profile);

    // 2. What the launcher placed. Its programs go first, set aside before
    // they are deleted: when a scanner holds one of them the rename fails,
    // nothing is removed and the uninstallation can run again.
    if (!retire_patiently(programme_folder(root), error) &&
        path_exists(programme_folder(root)))
        return stop("busy", "programme-in-use", error);
    std::vector<std::string> registrations;
    if (!retire_patiently(root / L"etat", error))
        note("state folder: " + error);
    if (!remove_retired(root, error))
        note("retired folder kept: " + error);
    // The bootstrap may still be closing after starting this removal.
    const fs::path bootstrap = root / widen(kBootstrapFileName);
    for (int attempt = 0; path_exists(bootstrap) && attempt < 20; ++attempt) {
        if (DeleteFileW(bootstrap.c_str()))
            break;
        Sleep(250);
    }
    for (const auto& folder :
         {request.places.desktop, request.places.programs}) {
        const fs::path link = folder / kShortcutFileName;
        await_release(link);
        if (!remove_shortcut_to(link, bootstrap, error)) {
            note(error);
            registrations.push_back(narrow(link.wstring()));
        }
    }
    if (!remove_uninstall_entry(request.places, root, error)) {
        note(error);
        registrations.emplace_back("uninstall entry");
    }
    // Inside the root when it is the default one, else beside it.
    if (!request.shader_programs.empty()) {
        if (!remove_tree(request.shader_programs, error)) {
            note(error);
            registrations.push_back(narrow(request.shader_programs.wstring()));
        }
        // Its folder too, unless it holds something else.
        RemoveDirectoryW(request.shader_programs.parent_path().c_str());
    }
    // Removed when nothing is left in it: a kept profile stays there.
    RemoveDirectoryW(root.c_str());
    out.root_removed = !path_exists(root);
    // What stays: every entry of the root but a kept profile, and the
    // registrations that could not go.
    std::error_code code;
    for (fs::directory_iterator it(root, code), end; !code && it != end;
         it.increment(code)) {
        const auto name = it->path().filename().wstring();
        if (!(out.progress_kept &&
              same_name_ignoring_case(name, kProfileFolder)))
            out.left.push_back(narrow(name));
    }
    out.left.insert(out.left.end(), registrations.begin(), registrations.end());
    if (!out.left.empty()) {
        std::string detail;
        for (const auto& item : out.left)
            detail += (detail.empty() ? "" : ", ") + item;
        return stop("launcher", "left", detail);
    }
    note(out.progress_kept ? "uninstalled, progress kept"
                           : "uninstalled, nothing left");
    out.ok = true;
    return out;
}

} // namespace tdur::launcher
