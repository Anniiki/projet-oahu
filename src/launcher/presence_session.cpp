#include "tdur/launcher/presence_session.hpp"

#include "tdur/launcher/car_names.hpp"
#include "tdur/launcher/json.hpp"
#include "tdur/launcher/platform.hpp"

#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <format>
#include <mutex>
#include <utility>

namespace tdur::launcher {
namespace {

std::uint64_t filetime_value(const FILETIME& time) {
    return (std::uint64_t{time.dwHighDateTime} << 32) | time.dwLowDateTime;
}

bool same_name_ignoring_case(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

// The game process, opened to wait for its end, once it is the one named:
// the handle held keeps its identifier from being given to another process.
HANDLE open_game(const GameProcess& game, std::wstring_view image_name,
                 std::string& why) {
    if (game.pid == 0 || game.creation_filetime == 0) {
        why = "no game process named";
        return nullptr;
    }
    const HANDLE process = OpenProcess(
        SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, game.pid);
    if (process == nullptr) {
        why =
            std::format("process {} not opened ({})", game.pid, GetLastError());
        return nullptr;
    }
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    wchar_t image[1024]{};
    DWORD length = 1024;
    if (WaitForSingleObject(process, 0) != WAIT_TIMEOUT) {
        why = std::format("process {} ended", game.pid);
    } else if (!GetProcessTimes(process, &created, &exited, &kernel, &user) ||
               filetime_value(created) != game.creation_filetime) {
        why = std::format("process {} is not the game named (creation time)",
                          game.pid);
    } else if (!QueryFullProcessImageNameW(process, 0, image, &length) ||
               !same_name_ignoring_case(
                   std::filesystem::path(std::wstring(image, length))
                       .filename()
                       .native(),
                   image_name)) {
        why = std::format("process {} is not the game named (image)", game.pid);
    } else {
        return process;
    }
    CloseHandle(process);
    return nullptr;
}

std::optional<std::uint64_t> unsigned_member(const json::Value& object,
                                             std::string_view key) {
    const auto* value = json::find(object, key);
    return value != nullptr ? json::as_unsigned(*value) : std::nullopt;
}

bool safe_car_file(std::string_view file) {
    if (file.empty() || file.size() > 32)
        return false;
    for (const char c : file) {
        const bool allowed = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                             (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!allowed)
            return false;
    }
    return true;
}

// The folder of the program of an opened process, on a fixed local disk.
std::optional<std::filesystem::path> program_folder(HANDLE process,
                                                    std::string& why) {
    wchar_t image[1024]{};
    DWORD length = 1024;
    if (!QueryFullProcessImageNameW(process, 0, image, &length)) {
        why = std::format("the game's program not named ({})", GetLastError());
        return std::nullopt;
    }
    auto folder =
        std::filesystem::path(std::wstring(image, length)).parent_path();
    if (!is_local_absolute(folder)) {
        why = "the game's folder is not on a fixed local disk";
        return std::nullopt;
    }
    return folder;
}

// The commercial names of the cars, from a copy of the game. Its
// texts in the status's language first.
std::optional<CarNames> names_in(const std::filesystem::path& folder,
                                 presence::Language language,
                                 std::string& why) {
    // The texts in the status's language when the game has a bank for it,
    // else English then French (PC 1.66 A has no Russian bank).
    static constexpr std::string_view kFrench[] = {"fr", "us"};
    static constexpr std::string_view kEnglish[] = {"us", "fr"};
    static constexpr std::string_view kSpanish[] = {"sp", "us", "fr"};
    static constexpr std::string_view kItalian[] = {"it", "us", "fr"};
    static constexpr std::string_view kGerman[] = {"ge", "us", "fr"};
    std::span<const std::string_view> codes = kEnglish;
    switch (language) {
    case presence::Language::french:
        codes = kFrench;
        break;
    case presence::Language::spanish:
        codes = kSpanish;
        break;
    case presence::Language::italian:
        codes = kItalian;
        break;
    case presence::Language::german:
        codes = kGerman;
        break;
    case presence::Language::english:
    case presence::Language::russian:
        codes = kEnglish;
        break;
    }
    return CarNames::load(folder, codes, why);
}

std::optional<CarNames>
names_of_game(HANDLE process, presence::Language language, std::string& why) {
    const auto folder = program_folder(process, why);
    return folder ? names_in(*folder, language, why) : std::nullopt;
}

// Last write time and size of the state file last read.
struct FileStamp {
    std::uint64_t written = 0;
    std::uint64_t size = 0;
    friend bool operator==(const FileStamp&, const FileStamp&) = default;
};

void follow(std::stop_token stop, const PresenceSession::Settings& settings,
            const PresenceSession::Log& log, HANDLE process) {
    // Never competes with the game, nor with the launcher's window.
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    const auto note = [&](std::string_view line) {
        if (log)
            log(std::string("presence: ") + std::string(line));
    };
    presence::PresenceClient::Settings client_settings;
    client_settings.client_id = settings.client_id;
    client_settings.pipe_prefix = settings.pipe_prefix;
    client_settings.min_interval_ms = settings.min_interval_ms;
    client_settings.retry_ms = settings.retry_ms;
    presence::PresenceClient client(
        client_settings, settings.game.pid, [] { return GetTickCount64(); },
        presence::open_pipe, note);
    // Read once, at the thread's background priority, before the first
    // status: without them, the file names, as before.
    std::string why;
    const auto names = names_of_game(process, settings.language, why);
    note(names
             ? std::format("car names: {} from the game's copy", names->size())
             : "car names: none, " + why);
    // Asked to stop, or the game gone, while the names were read: nothing is
    // shown.
    const bool over = stop.stop_requested() ||
                      WaitForSingleObject(process, 0) != WAIT_TIMEOUT;
    std::optional<PublishedState> state;
    std::optional<FileStamp> last;
    bool unreadable_noted = false;
    std::mutex mutex;
    std::condition_variable_any wake;
    for (; !over;) {
        // The state file, read again only when it changed: the mod replaces
        // it whole, and a read that meets the replacement waits for the next
        // tick.
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (GetFileAttributesExW(settings.state_file.c_str(),
                                 GetFileExInfoStandard, &data)) {
            const FileStamp stamp{filetime_value(data.ftLastWriteTime),
                                  (std::uint64_t{data.nFileSizeHigh} << 32) |
                                      data.nFileSizeLow};
            std::string text;
            std::string error;
            // Written before this game existed: a file of an earlier
            // session, whose process identifier may be given again.
            const bool fresh = stamp.written >= settings.game.creation_filetime;
            if (fresh && stamp != last &&
                read_small_file(settings.state_file, 4096, text, error)) {
                last = stamp;
                if (auto parsed = read_published_state(text, error))
                    state = std::move(parsed);
                else if (!unreadable_noted) {
                    unreadable_noted = true;
                    note("game state not understood: " + error);
                }
            }
        }
        client.set(presence::activity_for(
            presence_state(state, settings.game.pid, names ? &*names : nullptr),
            settings.language, settings.start_ms));
        client.tick();
        if (WaitForSingleObject(process, 0) != WAIT_TIMEOUT) {
            note("the game closed");
            break;
        }
        std::unique_lock lock(mutex);
        if (wake.wait_for(lock, stop,
                          std::chrono::milliseconds(settings.poll_ms),
                          [&] { return stop.stop_requested(); }))
            break;
    }
    // The end comes at once, even when the computer is busy.
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
    client.finish();
    CloseHandle(process);
}

} // namespace

bool game_process_matches(const GameProcess& game, std::wstring_view image_name,
                          std::string& why) {
    const HANDLE process = open_game(game, image_name, why);
    if (process == nullptr)
        return false;
    CloseHandle(process);
    return true;
}

std::optional<GameProcess>
read_suspended_pid(const std::filesystem::path& run_root, std::string& error) {
    std::string text;
    if (!read_small_file(run_root / L"suspended-pid.json", 4096, text, error))
        return std::nullopt;
    const auto parsed = json::parse(text, {4096, 4});
    if (!parsed.value || parsed.value->kind != json::Value::Kind::object) {
        error = "suspended-pid.json is not a JSON object";
        return std::nullopt;
    }
    const auto pid = unsigned_member(*parsed.value, "pid");
    const auto creation = unsigned_member(*parsed.value, "creation_filetime");
    if (!pid || *pid == 0 || *pid > 0xFFFFFFFFull || !creation ||
        *creation == 0) {
        error = "suspended-pid.json names no process with its creation time";
        return std::nullopt;
    }
    return GameProcess{static_cast<unsigned long>(*pid), *creation};
}

bool is_local_absolute(const std::filesystem::path& path) {
    const auto& native = path.native();
    const bool drive = native.size() >= 4 &&
                       ((native[0] >= L'A' && native[0] <= L'Z') ||
                        (native[0] >= L'a' && native[0] <= L'z')) &&
                       native[1] == L':' && native[2] == L'\\';
    if (!drive || native.size() > 240)
        return false;
    // A drive letter given to a remote share or a removable disk is not
    // local: only a fixed disk.
    const wchar_t root[] = {native[0], L':', L'\\', L'\0'};
    if (GetDriveTypeW(root) != DRIVE_FIXED)
        return false;
    for (const auto& part : path) {
        if (part.native() == L"..")
            return false;
    }
    return true;
}

std::filesystem::path live_session_path(const std::filesystem::path& report) {
    return report.parent_path().parent_path() / L"en-cours" / report.filename();
}

std::optional<LiveSession>
read_live_session(const std::filesystem::path& report, std::string& error) {
    std::string text;
    if (!read_small_file(live_session_path(report), 8192, text, error))
        return std::nullopt;
    const auto parsed = json::parse(text, {8192, 4});
    if (!parsed.value || parsed.value->kind != json::Value::Kind::object ||
        unsigned_member(*parsed.value, "schema") != 1u) {
        error = "live session: not a schema 1 object";
        return std::nullopt;
    }
    const auto& root = *parsed.value;
    const auto pid = unsigned_member(root, "pid");
    const auto creation = unsigned_member(root, "creation_filetime");
    const auto* documents = json::find(root, "documents");
    const auto folder =
        documents != nullptr ? json::as_string(*documents) : std::nullopt;
    const auto* state = json::find(root, "state");
    const auto phase =
        state != nullptr ? json::as_string(*state) : std::nullopt;
    if (!pid || *pid == 0 || *pid > 0xFFFFFFFFull || !creation ||
        *creation == 0) {
        error = "live session: no game process with its creation time";
        return std::nullopt;
    }
    const std::filesystem::path path(widen(folder.value_or("")));
    if (!is_local_absolute(path)) {
        error = "live session: Documents not an absolute local path";
        return std::nullopt;
    }
    if (phase != "running" && phase != "ended") {
        error = "live session: state neither running nor ended";
        return std::nullopt;
    }
    return LiveSession{GameProcess{static_cast<unsigned long>(*pid), *creation},
                       path, phase == "ended"};
}

std::optional<PublishedState> read_published_state(std::string_view text,
                                                   std::string& error) {
    const auto parsed = json::parse(text, {4096, 4});
    if (!parsed.value || parsed.value->kind != json::Value::Kind::object) {
        error = "not a JSON object";
        return std::nullopt;
    }
    const auto& root = *parsed.value;
    if (unsigned_member(root, "schema") != 1u) {
        error = "schema other than 1";
        return std::nullopt;
    }
    PublishedState state;
    const auto pid = unsigned_member(root, "pid");
    if (!pid || *pid == 0 || *pid > 0xFFFFFFFFull) {
        error = "no process identifier";
        return std::nullopt;
    }
    state.pid = static_cast<unsigned long>(*pid);
    state.sequence = unsigned_member(root, "sequence").value_or(0);
    if (const auto mode = unsigned_member(root, "mode"); mode && *mode <= 1000)
        state.mode = static_cast<int>(*mode);
    if (const auto* car = json::find(root, "car");
        car != nullptr && car->kind == json::Value::Kind::object) {
        const auto id = unsigned_member(*car, "id");
        if (id && *id <= 0xFFFFFFFFull)
            state.car_id = static_cast<std::uint32_t>(*id);
        if (const auto* file = json::find(*car, "file")) {
            const auto name = json::as_string(*file);
            if (name && safe_car_file(*name))
                state.car_file = std::string(*name);
        }
    }
    return state;
}

std::string car_display_name(std::string_view file) {
    std::string name(file);
    for (auto& c : name) {
        if (c == '_')
            c = ' ';
    }
    return name;
}

presence::GameState presence_state(const std::optional<PublishedState>& state,
                                   unsigned long game_pid,
                                   const CarNames* names) {
    presence::GameState shown;
    shown.mode = presence::kUnknownMode;
    if (!state || state->pid != game_pid || !state->mode)
        return shown;
    shown.mode = *state->mode;
    shown.car_id = state->car_id;
    const auto name = names != nullptr && state->car_id != 0
                          ? names->name_of(state->car_id)
                          : std::nullopt;
    shown.car_name =
        name ? std::string(*name) : car_display_name(state->car_file);
    return shown;
}

std::optional<std::filesystem::path> game_folder_of(const GameProcess& game) {
    std::string why;
    const HANDLE process = open_game(game, kGameImageName, why);
    if (process == nullptr)
        return std::nullopt;
    auto folder = program_folder(process, why);
    CloseHandle(process);
    return folder;
}

std::string car_name_in(const std::filesystem::path& game_folder,
                        presence::Language language,
                        const PublishedState& state) {
    if (state.car_id != 0 && is_local_absolute(game_folder)) {
        std::string why;
        if (const auto names = names_in(game_folder, language, why)) {
            if (const auto name = names->name_of(state.car_id))
                return std::string(*name);
        }
    }
    return car_display_name(state.car_file);
}

presence::Language presence_language(std::string_view preference,
                                     std::span<const std::string> preferred) {
    struct Known {
        std::string_view code;
        presence::Language language;
    };
    static constexpr Known kKnown[] = {{"fr", presence::Language::french},
                                       {"en", presence::Language::english},
                                       {"es", presence::Language::spanish},
                                       {"it", presence::Language::italian},
                                       {"de", presence::Language::german},
                                       {"ru", presence::Language::russian}};
    const auto known = [](std::string_view tag) -> const Known* {
        // "fr", "fr-BE": the language is the part before the first hyphen.
        const auto code = tag.substr(0, tag.find('-'));
        for (const auto& entry : kKnown) {
            if (code.size() == 2 && (code[0] | 0x20) == entry.code[0] &&
                (code[1] | 0x20) == entry.code[1])
                return &entry;
        }
        return nullptr;
    };
    if (const auto* chosen = known(preference))
        return chosen->language;
    for (const auto& tag : preferred) {
        if (const auto* entry = known(tag))
            return entry->language;
    }
    return presence::Language::english;
}

bool PresenceSession::start(Settings settings, Log log) {
    stop();
    // A thread still ending waits aside; an older one is waited for first.
    if (thread_.joinable())
        retiring_ = std::move(thread_);
    if (settings.client_id.empty()) {
        if (log)
            log("presence: no Discord application in this build");
        return false;
    }
    std::string why;
    const HANDLE process = open_game(settings.game, settings.image_name, why);
    if (process == nullptr) {
        if (log)
            log("presence: not shown, " + why);
        return false;
    }
    thread_ = std::jthread(
        [settings = std::move(settings), log = std::move(log), process](
            std::stop_token stop) { follow(stop, settings, log, process); });
    return true;
}

void PresenceSession::stop() {
    if (thread_.joinable())
        thread_.request_stop();
}

} // namespace tdur::launcher
