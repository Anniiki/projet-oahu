// ProjetOahu.exe, the bootstrap of Projet Oahu: the only
// fixed file of an installation and the target of its shortcuts. It starts
// the launcher of the current version. After an update, that version is on
// trial: the bootstrap waits for the launcher's health file, then confirms
// the version, or goes back to the previous one and starts it.
//
// The test variant (TDUR_LAUNCHER_FIXTURE) takes its root and trial delay on
// the command line; the release build uses its own folder and 90 seconds.

#include "tdur/launcher/command_line.hpp"
#include "tdur/launcher/install_state.hpp"
#include "tdur/launcher/json.hpp"
#include "tdur/launcher/updater.hpp"

#include <windows.h>

#include <exception>
#include <format>

namespace {

using namespace tdur::launcher;
namespace fs = std::filesystem;

#if defined(TDUR_LAUNCHER_FIXTURE)
constexpr bool kFixture = true;
constexpr char kFixtureMarker[] = "TDUR-LAUNCHER-FIXTURE-BUILD";
#else
constexpr bool kFixture = false;
#endif

constexpr unsigned kReleaseTrialSeconds = 90;

#if !defined(TDUR_LAUNCHER_FIXTURE)
// French when Windows lists French among the user's languages.
bool french_preferred() {
    ULONG count = 0;
    ULONG size = 0;
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr,
                                     &size) ||
        size == 0)
        return false;
    std::wstring buffer(size, L'\0');
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, buffer.data(),
                                     &size))
        return false;
    for (std::size_t start = 0; start < buffer.size();) {
        const auto end = buffer.find(L'\0', start);
        if (end == std::wstring::npos || end == start)
            break;
        const std::wstring_view tag(buffer.data() + start, end - start);
        if (tag.size() >= 2 && (tag[0] == L'f' || tag[0] == L'F') &&
            (tag[1] == L'r' || tag[1] == L'R') &&
            (tag.size() == 2 || tag[2] == L'-'))
            return true;
        start = end + 1;
    }
    return false;
}
#endif

// The release build has no console: a start that stops tells the player
// why. The test variant only logs.
int stopped(int code) {
#if defined(TDUR_LAUNCHER_FIXTURE)
    return code;
#else
    const char* french =
        "Projet Oʻahu ne peut pas démarrer. Le détail est dans le dossier "
        "etat\\journaux de l'installation.";
    const char* english = "Projet Oʻahu cannot start. Details are in the "
                          "etat\\journaux folder of the installation.";
    if (code == 2) {
        french = "Projet Oʻahu n'est pas encore installé dans ce dossier.";
        english = "Projet Oʻahu is not installed in this folder yet.";
    } else if (code == 8) {
        french = "Le lanceur de l'archive n'a pas démarré : décompressez de "
                 "nouveau l'archive téléchargée.";
        english = "The archive's launcher did not start: extract the "
                  "downloaded archive again.";
    } else if (code == 7) {
        french = "Projet Oʻahu ne démarre pas : d'autres comptes de ce PC "
                 "peuvent modifier son dossier. Installez-le dans votre "
                 "dossier utilisateur.";
        english = "Projet Oʻahu does not start: other accounts of this PC "
                  "can change its folder. Install it in your user folder.";
    } else if (code == 9) {
        french = "Projet Oʻahu ne peut pas se désinstaller : son lanceur ne "
                 "démarre pas. Supprimez le dossier de l'installation à la "
                 "main, en gardant son dossier joueur si vous voulez garder "
                 "votre progression.";
        english = "Projet Oʻahu cannot uninstall: its launcher does not "
                  "start. Delete the installation folder by hand, keeping its "
                  "joueur folder to keep your progress.";
    } else if (code == 10) {
        french = "Projet Oʻahu ne se désinstalle pas lui-même : d'autres "
                 "comptes de ce PC peuvent modifier son dossier. Supprimez le "
                 "dossier de l'installation à la main, en gardant son dossier "
                 "joueur si vous voulez garder votre progression.";
        english = "Projet Oʻahu does not uninstall itself: other accounts of "
                  "this PC can change its folder. Delete the installation "
                  "folder by hand, keeping its joueur folder to keep your "
                  "progress.";
    }
    const std::wstring text = widen(french_preferred() ? french : english);
    MessageBoxW(nullptr, text.c_str(), L"Projet Oʻahu", MB_OK | MB_ICONERROR);
    return code;
#endif
}

// The health file names the version and the process that wrote it: an old
// file or another program cannot confirm a trial.
bool health_reported(const fs::path& file, const Version& version,
                     unsigned long process) {
    std::string text;
    std::string error;
    if (!read_small_file(file, 4096, text, error))
        return false;
    const auto parsed = json::parse(text, {4096, 2});
    if (!parsed.value)
        return false;
    const auto* reported = json::find(*parsed.value, "version");
    const auto* pid = json::find(*parsed.value, "pid");
    const auto value = reported ? json::as_string(*reported) : std::nullopt;
    const auto writer = pid ? json::as_unsigned(*pid) : std::nullopt;
    return value && *value == to_string(version) && writer &&
           *writer == process;
}

// Forward the launcher's arguments.
std::vector<std::wstring>
launcher_arguments([[maybe_unused]] const Arguments& arguments,
                   std::vector<std::wstring> first) {
    return first;
}

TrialObservation watch_trial(const ChildProcess& child, const fs::path& health,
                             const Version& version, unsigned seconds) {
    const ULONGLONG deadline = GetTickCount64() + seconds * 1000ull;
    for (;;) {
        if (health_reported(health, version, child.id))
            return TrialObservation::health_written;
        const DWORD wait =
            WaitForSingleObject(static_cast<HANDLE>(child.process), 100);
        if (wait == WAIT_OBJECT_0) {
            if (health_reported(health, version, child.id))
                return TrialObservation::health_written;
            DWORD code = 1;
            GetExitCodeProcess(static_cast<HANDLE>(child.process), &code);
            return code == 0 ? TrialObservation::exited_without_health
                             : TrialObservation::exited_with_error;
        }
        if (GetTickCount64() >= deadline)
            return TrialObservation::timed_out;
    }
}

// Back to the previous version when its launcher is still on disk; the
// version that failed is refused at its sequence. Without a usable previous
// version there is nothing to go back to and the current one stays.
int roll_back(const fs::path& root, const InstallState& state,
              std::string_view reason, const Logger& log) {
    std::string error;
    const Version failed = state.current;
    const bool previous_usable =
        state.previous && is_plain_file(version_folder(root, *state.previous) /
                                        widen(kLauncherFileName));
    if (!previous_usable) {
        log.line(std::format("trial of {} failed ({}), and no previous "
                             "version is usable",
                             to_string(failed), reason));
        if (!save_state(root, state_after_confirm(state), error))
            log.line("state not saved: " + error);
        return 6;
    }
    const InstallState restored = state_after_rollback(state, reason);
    if (!save_state(root, restored, error)) {
        log.line("rollback not saved: " + error);
        return 3;
    }
    log.line(std::format("back to {} after the trial of {} ({})",
                         to_string(restored.current), to_string(failed),
                         reason));
    const fs::path previous =
        version_folder(root, restored.current) / widen(kLauncherFileName);
    auto restarted =
        start_child(previous,
                    {L"--started-by-bootstrap", L"--rolled-back-from",
                     widen(to_string(failed))},
                    kFixture, error);
    if (!restarted) {
        log.line("previous launcher not started: " + error);
        return 5;
    }
    close_child(*restarted);
    return 0;
}

int run(const std::vector<std::wstring>& args) {
    // --uninstall: the target of the Windows entry.
    const std::set<std::wstring> flags = {
        L"--uninstall",
    };
    const std::set<std::wstring> values = {
#if defined(TDUR_LAUNCHER_FIXTURE)
        L"--fixture-root",
        L"--fixture-trial-seconds",
#endif
    };
    std::string error;
    const auto arguments = parse_arguments(args, flags, values, error);
    if (!arguments) {
        write_standard_error("ProjetOahu: " + error + "\n");
        return 2;
    }
    fs::path root;
    unsigned trial_seconds = kReleaseTrialSeconds;
#if defined(TDUR_LAUNCHER_FIXTURE)
    const auto* root_value = arguments->value(L"--fixture-root");
    const auto* seconds_value = arguments->value(L"--fixture-trial-seconds");
    if (root_value == nullptr || seconds_value == nullptr) {
        write_standard_error("ProjetOahu: the test variant needs "
                             "--fixture-root and --fixture-trial-seconds\n");
        return 2;
    }
    root = fs::path(*root_value);
    try {
        trial_seconds = static_cast<unsigned>(std::stoul(*seconds_value));
    } catch (const std::exception&) {
        trial_seconds = 0;
    }
    if (trial_seconds == 0 || trial_seconds > 120) {
        write_standard_error("ProjetOahu: invalid --fixture-trial-seconds\n");
        return 2;
    }
#else
    const auto exe = executable_path();
    if (!exe)
        return stopped(3);
    root = exe->parent_path();
    // Started from the unpacked package, beside its signed envelope: the
    // package's launcher makes the first installation. Nothing is written
    // into the package folder.
    if (!arguments->has(L"--uninstall") && !is_plain_file(state_file(root)) &&
        is_plain_file(root / L"oahu-release.json")) {
        auto installer = start_child(root / widen(kLauncherFileName),
                                     {L"--first-install"}, false, error);
        if (!installer)
            return stopped(8);
        close_child(*installer);
        return 0;
    }
#endif
    const Logger log(log_folder(root), "amorce", kFixture);
#if defined(TDUR_LAUNCHER_FIXTURE)
    log.line(std::string(kFixtureMarker) + " bootstrap");
#endif
    if (!is_plain_file(state_file(root))) {
        log.line("not installed: no etat\\courant.json");
        return stopped(2);
    }
    if (!ensure_private_root(root, error)) {
        log.line("bootstrap refused: " + error);
        return stopped(arguments->has(L"--uninstall") ? 10 : 7);
    }
    const auto lock = RootMutex::acquire(root, 30000, error);
    if (!lock) {
        log.line("bootstrap stopped: " + error);
        return stopped(3);
    }
    InstallState state;
    if (!load_state(root, state, error)) {
        log.line("bootstrap stopped: " + error);
        return stopped(3);
    }
    const fs::path launcher =
        version_folder(root, state.current) / widen(kLauncherFileName);
    // The launcher of the current version shows the uninstall page; the
    // previous one is tried when the current one cannot start or does not
    // know the page (a launcher older than the page refuses the option, code
    // 2). Neither a trial nor the page itself is waited for.
    if (arguments->has(L"--uninstall")) {
        std::vector<fs::path> launchers{launcher};
        if (state.previous)
            launchers.push_back(version_folder(root, *state.previous) /
                                widen(kLauncherFileName));
        for (const auto& candidate : launchers) {
            auto child =
                start_child(candidate, {L"--uninstall"}, kFixture, error);
            if (!child) {
                log.line("uninstaller not started: " + error);
                continue;
            }
            const auto process = static_cast<HANDLE>(child->process);
            DWORD code = STILL_ACTIVE;
            if (WaitForSingleObject(process, 3000) == WAIT_OBJECT_0)
                GetExitCodeProcess(process, &code);
            close_child(*child);
            if (code != 2)
                return 0;
            log.line("launcher without the uninstall page: " +
                     narrow(candidate.wstring()));
        }
        return stopped(9);
    }
    if (state.state == SlotState::confirmed) {
        auto child = start_child(
            launcher,
            launcher_arguments(*arguments, {L"--started-by-bootstrap"}),
            kFixture, error);
        if (!child) {
            log.line("launcher not started: " + error);
            return stopped(5);
        }
        close_child(*child);
        return 0;
    }
    // Earlier starts that never reached a decision count against the trial.
    if (trial_interrupted(state)) {
        const int code = roll_back(root, state, "trial-interrupted", log);
        return code == 0 ? 0 : stopped(code);
    }
    state.trial_starts += 1;
    if (!save_state(root, state, error))
        log.line("trial count not saved: " + error);
    if (!ensure_plain_directory(health_folder(root), error)) {
        log.line("bootstrap stopped: " + error);
        return stopped(3);
    }
    const fs::path health =
        health_folder(root) /
        widen(std::format("{}-{}.ok", to_string(state.current),
                          state.current_sequence));
    DeleteFileW(health.c_str());
    TrialObservation observation = TrialObservation::failed_to_start;
    auto child = start_child(
        launcher,
        launcher_arguments(*arguments, {L"--started-by-bootstrap",
                                        L"--health-file", health.wstring()}),
        kFixture, error);
    if (child)
        observation = watch_trial(*child, health, state.current, trial_seconds);
    else
        log.line("trial launcher not started: " + error);
    const auto decision = decide_trial(observation, state.trial_inconclusive);
    log.line(std::format("trial of {}: {}", to_string(state.current),
                         describe(observation)));
    DeleteFileW(health.c_str());
    if (decision == TrialDecision::confirm) {
        if (child)
            close_child(*child);
        if (!save_state(root, state_after_confirm(state), error))
            log.line("confirmation not saved: " + error);
        return 0;
    }
    if (decision == TrialDecision::keep_trial) {
        if (child)
            close_child(*child);
        state.trial_inconclusive += 1;
        if (!save_state(root, state, error))
            log.line("trial count not saved: " + error);
        return 0;
    }
    if (child) {
        if (WaitForSingleObject(static_cast<HANDLE>(child->process), 0) ==
            WAIT_TIMEOUT) {
            TerminateProcess(static_cast<HANDLE>(child->process), 1);
            WaitForSingleObject(static_cast<HANDLE>(child->process), 5000);
        }
        close_child(*child);
    }
    const int code = roll_back(root, state, describe(observation), log);
    return code == 0 ? 0 : stopped(code);
}

int guarded_run(const std::vector<std::wstring>& args) {
    // Libraries loaded at run time come from System32 only.
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    try {
        return run(args);
    } catch (const std::exception& error) {
        write_standard_error(std::string("ProjetOahu: ") + error.what() + "\n");
        return 3;
    }
}

} // namespace

#if defined(TDUR_LAUNCHER_FIXTURE)
int wmain(int, wchar_t**) { return guarded_run(arguments_of_process()); }
#else
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    return guarded_run(arguments_of_process());
}
#endif
