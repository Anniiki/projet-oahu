#include "tdur/launcher/player.hpp"
#include "shader_preparation.hpp"

#include "tdur/launcher/json.hpp"
#include "tdur/launcher/platform.hpp"

#include <windows.h>

#include <tlhelp32.h>

#include <algorithm>
#include <format>
#include <iterator>
#include <system_error>

namespace tdur::launcher {
namespace fs = std::filesystem;
namespace {

std::atomic<unsigned> report_counter{0};

// Codes, results and capability names: short lowercase words.
bool plain_word(std::string_view text) {
    return !text.empty() && text.size() <= 64 &&
           std::all_of(text.begin(), text.end(), [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                      c == '-' || c == '_';
           });
}

// At most max bytes, cut on a character boundary.
std::string utf8_prefix(std::string_view text, std::size_t max) {
    if (text.size() <= max)
        return std::string(text);
    std::size_t end = max;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80)
        --end;
    return std::string(text.substr(0, end));
}

std::optional<std::string> text_member(const json::Value& object,
                                       std::string_view key) {
    const auto* value = json::find(object, key);
    if (value == nullptr)
        return std::nullopt;
    const auto text = json::as_string(*value);
    if (!text)
        return std::nullopt;
    return std::string(*text);
}

struct ReportFile {
    fs::path path;
    fs::file_time_type written;
};

// Session reports of a root, the one written last first.
std::vector<ReportFile> session_reports(const fs::path& root) {
    std::vector<ReportFile> reports;
    std::error_code code;
    for (fs::directory_iterator it(report_folder(root), code), end;
         !code && it != end; it.increment(code)) {
        std::error_code entry_code;
        if (it->symlink_status(entry_code).type() != fs::file_type::regular)
            continue;
        const auto name = it->path().filename().wstring();
        if (!name.starts_with(L"play-") || !name.ends_with(L".json"))
            continue;
        const auto written = fs::last_write_time(it->path(), entry_code);
        if (!entry_code)
            reports.push_back({it->path(), written});
    }
    std::sort(reports.begin(), reports.end(),
              [](const ReportFile& a, const ReportFile& b) {
                  return a.written != b.written
                             ? a.written > b.written
                             : a.path.filename() > b.path.filename();
              });
    return reports;
}

bool prepare_report_folder(const fs::path& root, std::string& error) {
    return ensure_plain_directory(root / L"etat", error) &&
           ensure_plain_directory(report_folder(root), error);
}

bool starts_with_ignoring_case(std::wstring_view text,
                               std::wstring_view prefix) {
    return text.size() >= prefix.size() &&
           CompareStringOrdinal(text.data(), static_cast<int>(prefix.size()),
                                prefix.data(), static_cast<int>(prefix.size()),
                                TRUE) == CSTR_EQUAL;
}

} // namespace

std::optional<PlayerReport> read_player_report(std::string_view text,
                                               std::string& error) {
    const auto parsed = json::parse(text, {64 * 1024, 8});
    if (!parsed.value || parsed.value->kind != json::Value::Kind::object) {
        error = "player report is not a JSON object";
        return std::nullopt;
    }
    const auto& root = *parsed.value;
    const auto command = text_member(root, "command");
    const auto result = text_member(root, "result");
    const auto code = text_member(root, "code");
    if (!command || !result || !code || !plain_word(*command) ||
        !plain_word(*result) || !plain_word(*code)) {
        error = "player report without command, result or code";
        return std::nullopt;
    }
    PlayerReport report;
    report.command = *command;
    report.result = *result;
    report.code = *code;
    if (const auto message = text_member(root, "message"))
        report.message = utf8_prefix(*message, 512);
    const auto* details = json::find(root, "details");
    if (details != nullptr && details->kind == json::Value::Kind::object) {
        if (const auto* list = json::find(*details, "capabilities")) {
            if (list->kind != json::Value::Kind::array ||
                list->items.size() > 32) {
                error = "invalid capabilities in the player report";
                return std::nullopt;
            }
            for (const auto& item : list->items) {
                const auto name = json::as_string(item);
                if (!name || !plain_word(*name)) {
                    error = "invalid capability in the player report";
                    return std::nullopt;
                }
                report.capabilities.emplace_back(*name);
            }
        }
        // The name of a session folder, never a path.
        if (const auto session = text_member(*details, "session");
            session && !session->empty() && session->size() <= 128 &&
            *session != "." && *session != ".." &&
            session->find_first_of("/\\:") == std::string::npos &&
            std::none_of(session->begin(), session->end(), [](char c) {
                return static_cast<unsigned char>(c) < 0x20;
            }))
            report.session = *session;
        if (const auto* kept = json::find(*details, "progress_kept"))
            report.progress_kept = json::as_bool(*kept);
        // The options the mod applied: names of options, never a path.
        if (const auto* list = json::find(*details, "applied")) {
            if (list->kind != json::Value::Kind::array ||
                list->items.size() > 64) {
                error = "invalid applied options in the player report";
                return std::nullopt;
            }
            std::vector<std::string> applied;
            for (const auto& item : list->items) {
                const auto name = json::as_string(item);
                if (!name || name->empty() || name->size() > 64 ||
                    !std::all_of(name->begin(), name->end(), [](char c) {
                        return (c >= 'a' && c <= 'z') ||
                               (c >= '0' && c <= '9') || c == '.' || c == '_' ||
                               c == '-';
                    })) {
                    error = "invalid applied option in the player report";
                    return std::nullopt;
                }
                applied.emplace_back(*name);
            }
            report.applied = std::move(applied);
        }
    }
    return report;
}

fs::path report_folder(const fs::path& root) {
    return root / L"etat" / L"rapports";
}

// Unique names: time in 100 ns units, process and counter.
fs::path new_report_path(const fs::path& root, std::string_view command) {
    FILETIME now{};
    GetSystemTimePreciseAsFileTime(&now);
    const std::uint64_t ticks =
        (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) |
        now.dwLowDateTime;
    return report_folder(root) /
           widen(std::format("{}-{:020}-{}-{}.json", command, ticks,
                             GetCurrentProcessId(),
                             report_counter.fetch_add(1)));
}

PlayerCheck check_player(const fs::path& root, const fs::path& version_folder,
                         bool hidden_console, unsigned timeout_ms,
                         const std::atomic<bool>* cancel) {
    PlayerCheck out;
    const fs::path program = version_folder / widen(kPlayerFileName);
    if (!is_plain_file(program)) {
        out.reason = "player-missing";
        return out;
    }
    std::string error;
    if (!prepare_report_folder(root, error)) {
        out.reason = "player-not-started";
        out.message = error;
        return out;
    }
    const fs::path report = new_report_path(root, "check");
    auto child = start_child(program,
                             {L"check", L"--root", root.wstring(), L"--no-ui",
                              L"--report-json", report.wstring()},
                             hidden_console, error);
    if (!child) {
        out.reason = "player-not-started";
        out.message = error;
        return out;
    }
    const auto process = static_cast<HANDLE>(child->process);
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    DWORD waited = WAIT_TIMEOUT;
    for (;;) {
        waited = WaitForSingleObject(process, 100);
        if (waited != WAIT_TIMEOUT)
            break;
        if ((cancel != nullptr && cancel->load()) ||
            GetTickCount64() >= deadline)
            break;
    }
    if (waited != WAIT_OBJECT_0) {
        TerminateProcess(process, 1);
        WaitForSingleObject(process, 5000);
        close_child(*child);
        DeleteFileW(report.c_str());
        out.reason = cancel != nullptr && cancel->load() ? "cancelled"
                                                         : "player-timeout";
        return out;
    }
    close_child(*child);
    std::string text;
    const bool read = read_small_file(report, 64 * 1024, text, error);
    DeleteFileW(report.c_str());
    if (!read) {
        out.reason = "player-no-report";
        out.message = error;
        return out;
    }
    const auto parsed = read_player_report(text, error);
    if (!parsed || parsed->command != "check") {
        out.reason = "player-bad-report";
        out.message = parsed ? "report of another command" : error;
        return out;
    }
    out.code = parsed->code;
    out.message = parsed->message;
    const bool play =
        std::find(parsed->capabilities.begin(), parsed->capabilities.end(),
                  "play") != parsed->capabilities.end();
    if (parsed->result == "ok" && play) {
        out.can_play = true;
        out.capabilities = parsed->capabilities;
    } else if (parsed->result == "ok") {
        out.reason = "player-without-play";
    } else if (parsed->result == "busy") {
        out.reason = "player-busy";
    } else {
        out.reason = "player-refused";
    }
    return out;
}

OptionValues read_option_values(const fs::path& root) {
    std::string text;
    std::string ignored;
    if (!read_small_file(root / L"etat" / L"options.json", 64 * 1024, text,
                         ignored))
        return {};
    std::string unreadable;
    auto stored = OptionValues::read(text, unreadable);
    return unreadable.empty() ? stored : OptionValues{};
}

namespace {

fs::path launched_options_file(const fs::path& root, Target target) {
    return root / L"etat" /
           widen(std::format("options-lancement-{}.json", target_id(target)));
}

// The options of a started session, waiting for its report.
fs::path held_options_file(const fs::path& root, Target target) {
    return root / L"etat" /
           widen(std::format("options-lancement-{}.attente.json",
                             target_id(target)));
}

// The "options" object of an options file, as string members.
std::optional<std::map<std::string, std::string, std::less<>>>
options_object(std::string_view text) {
    const auto parsed = json::parse(text, {64 * 1024, 4});
    const auto* options =
        parsed.value ? json::find(*parsed.value, "options") : nullptr;
    if (options == nullptr || options->kind != json::Value::Kind::object)
        return std::nullopt;
    std::map<std::string, std::string, std::less<>> out;
    for (const auto& member : options->members) {
        const auto value = json::as_string(member.value);
        if (!value)
            return std::nullopt;
        out.emplace(member.key, std::string(*value));
    }
    return out;
}

std::string
options_record(Target target,
               const std::map<std::string, std::string, std::less<>>& options,
               std::string_view report) {
    std::string text = "{\n  \"schema\": 1,\n  \"target\": ";
    text += json::quote(target_id(target));
    if (!report.empty()) {
        text += ",\n  \"report\": ";
        text += json::quote(report);
    }
    text += ",\n  \"options\": {";
    bool first = true;
    for (const auto& [key, value] : options) {
        text += first ? "\n    " : ",\n    ";
        text += json::quote(key) + ": " + json::quote(value);
        first = false;
    }
    text += options.empty() ? "}\n}\n" : "\n  }\n}\n";
    return text;
}

// A report of etat\rapports named by a held record: a plain file name.
bool report_name(std::string_view name) {
    return name.size() > 5 && name.size() <= 128 && name.ends_with(".json") &&
           std::all_of(name.begin(), name.end(),
                       [](char c) {
                           return (c >= 'a' && c <= 'z') ||
                                  (c >= 'A' && c <= 'Z') ||
                                  (c >= '0' && c <= '9') || c == '-' ||
                                  c == '_' || c == '.';
                       }) &&
           name.find("..") == std::string_view::npos;
}

// The options passed at the last launch that started; known is false
// without a readable record.
std::map<std::string, std::string, std::less<>>
launched_options(const fs::path& root, Target target, bool& known) {
    std::map<std::string, std::string, std::less<>> last;
    known = false;
    std::string text;
    std::string error;
    if (!read_small_file(launched_options_file(root, target), 64 * 1024, text,
                         error))
        return last;
    const auto parsed = json::parse(text, {64 * 1024, 4});
    const auto* options =
        parsed.value ? json::find(*parsed.value, "options") : nullptr;
    if (options == nullptr || options->kind != json::Value::Kind::object)
        return last;
    for (const auto& member : options->members) {
        if (const auto value = json::as_string(member.value))
            last.emplace(member.key, std::string(*value));
    }
    known = true;
    return last;
}

} // namespace

std::optional<fs::path> write_play_options(const fs::path& root, Target target,
                                           const OptionValues& values,
                                           const Capabilities& capabilities,
                                           std::string& error,
                                           void* progress_owner) {
    auto resolved = resolve_for(target, values, capabilities);
    // Fall back for this launch only. Keep the saved preference for retry.
    std::erase_if(resolved, [&](const auto& option) {
        return option.id == "display.direct" &&
               !prepare_direct_renderer(
                   root / L"jeu" / L"TestDriveUnlimited.exe", progress_owner);
    });
    // The options changed since the last launch, only for a player that
    // reads them: an earlier one refuses any member it does not know.
    // Without a record of the last launch (a first launch, a new
    // installation keeping its progress), nothing counts as changed: a
    // profile already made keeps what the player chose in the game.
    std::string text;
    if (capabilities.has(kLaunchChangesCapability)) {
        bool known = false;
        const auto last = launched_options(root, target, known);
        const auto changed = known ? changed_since(resolved, last)
                                   : std::vector<std::string_view>{};
        text = write_target_options(target, resolved, changed);
    } else {
        text = write_target_options(target, resolved);
    }
    const fs::path file =
        root / L"etat" /
        widen(std::format("options-{}.json", target_id(target)));
    if (!ensure_plain_directory(root / L"etat", error) ||
        !write_file_atomically(file, text, error))
        return std::nullopt;
    return file;
}

bool hold_launched_options(const fs::path& root, Target target,
                           const fs::path& options_file,
                           std::span<const std::string_view> retained,
                           const fs::path& report, std::string& error) {
    std::string text;
    if (!read_small_file(options_file, 64 * 1024, text, error))
        return false;
    auto options = options_object(text);
    const auto name = narrow(report.filename().wstring());
    if (!options || !report_name(name) ||
        report.parent_path() != report_folder(root)) {
        error = "options file or session report not usable";
        return false;
    }
    // Retained options are held empty: never a value of an option.
    for (const auto id : retained)
        options->try_emplace(std::string(id));
    return write_file_atomically(held_options_file(root, target),
                                 options_record(target, *options, name), error);
}

LaunchSettled settle_launched_options(const fs::path& root, Target target,
                                      bool player_ended, std::string& error) {
    const auto held = held_options_file(root, target);
    if (!is_plain_file(held))
        return LaunchSettled::nothing;
    const auto drop = [&] {
        if (!DeleteFileW(held.c_str()) &&
            GetLastError() != ERROR_FILE_NOT_FOUND)
            error = "held options of the last session not removed";
        return LaunchSettled::dropped;
    };
    std::string text;
    if (!read_small_file(held, 64 * 1024, text, error)) {
        error = "held options of the last session unreadable: " + error;
        return drop();
    }
    const auto parsed = json::parse(text, {64 * 1024, 4});
    const auto name =
        parsed.value ? text_member(*parsed.value, "report") : std::nullopt;
    const auto options = options_object(text);
    if (!name || !report_name(*name) || !options) {
        error = "held options of the last session not understood";
        return drop();
    }
    const fs::path report = report_folder(root) / widen(*name);
    std::string report_text;
    std::string ignored;
    if (!is_plain_file(report) ||
        !read_small_file(report, 64 * 1024, report_text, ignored)) {
        // The player writes its report once it checked the original saves,
        // after the game closed: without knowing it ended, wait for it.
        if (!player_ended || session_running(root))
            return LaunchSettled::waiting;
        return drop();
    }
    const auto read = read_player_report(report_text, ignored);
    if (!read || read->command != "play" || read->result != "ok" ||
        (read->code != kSessionPlayedCode && read->code != kTrialDoneCode))
        return drop();
    // A read-only native session applies no retail settings. Preserve the
    // last actual retail launch, including the absence of a first launch.
    if (options->contains("gameplay.native"))
        return drop();
    auto recorded = *options;
    if (read->applied) {
        // Passed but not applied: the last launch keeps its value, or an
        // empty one, never a value of the options, so that it counts again.
        // A retained option stays empty.
        bool known = false;
        const auto last = launched_options(root, target, known);
        for (auto& [id, value] : recorded) {
            if (value.empty() ||
                std::find(read->applied->begin(), read->applied->end(), id) !=
                    read->applied->end())
                continue;
            const auto found = last.find(id);
            value = found != last.end() ? found->second : std::string();
        }
    }
    if (!write_file_atomically(launched_options_file(root, target),
                               options_record(target, recorded, ""), error))
        return LaunchSettled::failed;
    drop();
    return LaunchSettled::recorded;
}

PlayStart start_play(const fs::path& root, const fs::path& version_folder,
                     const fs::path& options_file, bool hidden_console) {
    PlayStart out;
    const fs::path program = version_folder / widen(kPlayerFileName);
    if (!is_plain_file(program)) {
        out.error = "player-missing";
        return out;
    }
    if (!prepare_report_folder(root, out.error))
        return out;
    prune_session_reports(root, kKeptSessionReports - 1);
    out.report = new_report_path(root, "play");
    out.process = start_child(program,
                              {L"play", L"--root", root.wstring(), L"--options",
                               options_file.wstring(), L"--report-json",
                               out.report.wstring()},
                              hidden_console, out.error);
    return out;
}

PlayerReport finish_session(const fs::path& report) {
    std::string text;
    std::string error;
    if (read_small_file(report, 64 * 1024, text, error)) {
        if (auto read = read_player_report(text, error);
            read && read->command == "play")
            return *read;
    }
    PlayerReport stopped;
    stopped.command = "play";
    stopped.result = "refused";
    stopped.code = "no-launcher-report";
    return stopped;
}

std::vector<std::wstring>
install_arguments(const fs::path& root, const fs::path& report,
                  const std::optional<fs::path>& game_folder) {
    std::vector<std::wstring> arguments{L"install", L"--root", root.wstring(),
                                        L"--report-json", report.wstring()};
    if (game_folder) {
        arguments.emplace_back(L"--game-dir");
        arguments.push_back(game_folder->wstring());
    }
    return arguments;
}

PlayerReport prepare_game(const fs::path& root, const fs::path& version_folder,
                          bool hidden_console, const std::atomic<bool>* cancel,
                          const std::optional<fs::path>& game_folder) {
    PlayerReport refused;
    refused.command = "install";
    refused.result = "refused";
    const fs::path program = version_folder / widen(kPlayerFileName);
    std::string error;
    if (!is_plain_file(program)) {
        refused.code = "player-missing";
        return refused;
    }
    if (!prepare_report_folder(root, error)) {
        refused.code = "player-not-started";
        refused.message = error;
        return refused;
    }
    const fs::path report = new_report_path(root, "install");
    auto child =
        start_child(program, install_arguments(root, report, game_folder),
                    hidden_console, error);
    if (!child) {
        refused.code = "player-not-started";
        refused.message = error;
        return refused;
    }
    const auto process = static_cast<HANDLE>(child->process);
    while (WaitForSingleObject(process, 200) == WAIT_TIMEOUT) {
        if (cancel != nullptr && cancel->load()) {
            // The player finishes alone; its report stays for later.
            close_child(*child);
            PlayerReport left;
            left.command = "install";
            left.result = "cancelled";
            left.code = "left-running";
            return left;
        }
    }
    close_child(*child);
    std::string text;
    const bool read = read_small_file(report, 64 * 1024, text, error);
    DeleteFileW(report.c_str());
    if (read) {
        if (auto parsed = read_player_report(text, error);
            parsed && parsed->command == "install")
            return *parsed;
    }
    refused.code = "player-no-report";
    return refused;
}

PlayerReport uninstall_player(const fs::path& root,
                              const fs::path& version_folder,
                              bool purge_progress, bool hidden_console,
                              unsigned timeout_ms) {
    PlayerReport refused;
    refused.command = "uninstall";
    refused.result = "refused";
    const fs::path program = version_folder / widen(kPlayerFileName);
    std::string error;
    if (!is_plain_file(program)) {
        refused.code = "player-missing";
        return refused;
    }
    if (!prepare_report_folder(root, error)) {
        refused.code = "player-not-started";
        refused.message = error;
        return refused;
    }
    const fs::path report = new_report_path(root, "uninstall");
    std::vector<std::wstring> arguments{L"uninstall",     L"--root",
                                        root.wstring(),   L"--no-ui",
                                        L"--report-json", report.wstring()};
    if (purge_progress)
        arguments.emplace_back(L"--purge-progress");
    auto child = start_child(program, arguments, hidden_console, error);
    if (!child) {
        refused.code = "player-not-started";
        refused.message = error;
        return refused;
    }
    const auto process = static_cast<HANDLE>(child->process);
    if (WaitForSingleObject(process, timeout_ms) != WAIT_OBJECT_0) {
        // Never left running beside a removal: the root stays as it is.
        TerminateProcess(process, 1);
        WaitForSingleObject(process, 5000);
        close_child(*child);
        refused.code = "player-timeout";
        return refused;
    }
    close_child(*child);
    std::string text;
    const bool read = read_small_file(report, 64 * 1024, text, error);
    DeleteFileW(report.c_str());
    if (read) {
        if (auto parsed = read_player_report(text, error);
            parsed && parsed->command == "uninstall")
            return *parsed;
    }
    refused.code = "player-no-report";
    return refused;
}

void prune_session_reports(const fs::path& root, std::size_t keep) {
    const auto reports = session_reports(root);
    for (std::size_t i = keep; i < reports.size(); ++i)
        DeleteFileW(reports[i].path.c_str());
}

std::optional<PlayerReport> last_session(const fs::path& root) {
    for (const auto& file : session_reports(root)) {
        std::string text;
        std::string error;
        if (!read_small_file(file.path, 64 * 1024, text, error))
            continue;
        auto report = read_player_report(text, error);
        if (report && report->command == "play" && report->result != "busy")
            return report;
    }
    return std::nullopt;
}

bool session_running(const fs::path& root) {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return false;
    const std::wstring inside = long_form(root).wstring() + L"\\";
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    bool found = false;
    for (BOOL more = Process32FirstW(snapshot, &entry); more && !found;
         more = Process32NextW(snapshot, &entry)) {
        const std::wstring_view name(entry.szExeFile);
        if (CompareStringOrdinal(name.data(), static_cast<int>(name.size()),
                                 L"TestDriveUnlimited.exe", -1,
                                 TRUE) != CSTR_EQUAL &&
            CompareStringOrdinal(name.data(), static_cast<int>(name.size()),
                                 L"tdur_observe_launch.exe", -1,
                                 TRUE) != CSTR_EQUAL)
            continue;
        const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,
                                           FALSE, entry.th32ProcessID);
        if (process == nullptr)
            continue;
        wchar_t image[1024]{};
        DWORD size = static_cast<DWORD>(std::size(image));
        if (QueryFullProcessImageNameW(process, 0, image, &size))
            found = starts_with_ignoring_case(
                long_form(std::wstring(image, size)).native(), inside);
        CloseHandle(process);
    }
    CloseHandle(snapshot);
    return found;
}

} // namespace tdur::launcher
