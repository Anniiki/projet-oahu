// Draws every page of the launcher's window into PNG files, in French and in
// English, without opening a window. The files let a
// reviewer look at the layout; the tool checks that each one was written.

#include "ui_window.hpp"

#include <windows.h>

#include <objbase.h>

#include <cstdio>
#include <filesystem>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>

namespace {

using namespace tdur::launcher;
namespace fs = std::filesystem;

constexpr const char* kPageNames[] = {
    "home", "graphics", "gameplay", "controls", "preferences", "news", "about"};
static_assert(std::size(kPageNames) == std::size(kPages));

int write_preview(const WindowContext& context, PreviewRequest request,
                  const fs::path& file) {
    request.file = file;
    std::string error;
    if (!render_preview(context, request, error)) {
        std::fprintf(stderr, "FAIL %s\n", error.c_str());
        return 1;
    }
    std::error_code code;
    const auto size = fs::file_size(file, code);
    if (code || size < 4096) {
        std::fprintf(stderr, "FAIL preview missing or empty: %s\n",
                     file.string().c_str());
        return 1;
    }
    return 0;
}

int run(int argc, wchar_t** argv) {
    if (argc != 3 || std::wstring_view(argv[1]) != L"--out") {
        std::fputs("usage: tdur_launcher_preview --out <folder>\n", stderr);
        return 2;
    }
    const fs::path out(argv[2]);
    std::error_code code;
    fs::create_directories(out, code);
    if (code) {
        std::fputs("FAIL output folder not created\n", stderr);
        return 3;
    }
    WindowContext context;
    context.installed = *parse_version("0.3.0");
    context.installed_notes_en =
        "Example notes of this version: what changes for players.";
    context.installed_notes_fr =
        "Notes d'exemple de cette version : ce qui change pour les joueurs.";
    context.play_available = false;
    context.play_reason = {
        "Jouer arrive avec une prochaine version du lanceur.",
        "Play comes with a coming version of the launcher."};
    int failures = 0;
    int written = 0;
    for (std::size_t page = 0; page < std::size(kPages); ++page) {
        for (const auto language : {Language::french, Language::english}) {
            PreviewRequest request;
            request.page = kPages[page];
            request.language = language;
            request.update.phase = UpdatePhase::up_to_date;
            request.update.installed = "0.3.0";
            const std::string name =
                std::string(kPageNames[page]) +
                (language == Language::french ? "-fr.png" : "-en.png");
            failures += write_preview(context, request, out / name);
            ++written;
        }
    }
    // The home page in the states a player meets around an update.
    PreviewRequest downloading;
    downloading.language = Language::french;
    downloading.update.phase = UpdatePhase::downloading;
    downloading.update.installed = "0.3.0";
    downloading.update.available = "0.4.0";
    downloading.update.notes =
        "Notes d'exemple de la version 0.4.0, montrées avant l'installation.";
    downloading.update.done_bytes = 45;
    downloading.update.total_bytes = 100;
    downloading.focus = 1;
    failures +=
        write_preview(context, downloading, out / "home-downloading-fr.png");
    // The home page once games were played, Play ready.
    context.play_available = true;
    context.play_reason = {};
    for (const auto language : {Language::french, Language::english}) {
        const bool french = language == Language::french;
        PreviewRequest played;
        played.language = language;
        played.update.phase = UpdatePhase::up_to_date;
        played.update.installed = "0.3.0";
        played.now_ms = 1798146000000ull; // 24 December 2026, 21:00 UTC
        constexpr std::uint64_t kDay = 86400000ull;
        constexpr std::uint64_t kMinutes[] = {35, 0, 80, 52, 0, 125, 72};
        for (std::size_t i = 0; i < std::size(kMinutes); ++i)
            played.history.add({played.now_ms - (6 - i) * kDay - 7200000ull,
                                kMinutes[i] * 60, "Example Coupe GT"});
        played.history.total_seconds += 37 * 3600;
        played.controller = true;
        played.last_session = {"Dernière session : terminée normalement.",
                               "Last session: ended normally."};
        failures += write_preview(
            context, played,
            out / (french ? "home-played-fr.png" : "home-played-en.png"));
        played.height = 620;
        played.width = 1100;
        played.rail_focus = true;
        failures += write_preview(
            context, played,
            out / (french ? "home-small-fr.png" : "home-small-en.png"));
        written += 2;
    }
    context.play_available = false;
    context.play_reason = {
        "Jouer arrive avec une prochaine version du lanceur.",
        "Play comes with a coming version of the launcher."};
    PreviewRequest restored;
    restored.language = Language::english;
    restored.update.phase = UpdatePhase::rolled_back;
    restored.update.installed = "0.3.0";
    restored.update.available = "0.4.0";
    failures +=
        write_preview(context, restored, out / "home-rolled-back-en.png");
    written += 2;
    // The uninstall page: asked (the progress row focused, kept), then
    // done with the progress kept.
    for (const auto language : {Language::french, Language::english}) {
        PreviewRequest asked;
        asked.page = Page::uninstall;
        asked.language = language;
        asked.uninstall = UninstallPhase::confirm;
        asked.focus = 1;
        failures += write_preview(context, asked,
                                  out / (language == Language::french
                                             ? "uninstall-fr.png"
                                             : "uninstall-en.png"));
        ++written;
    }
    PreviewRequest done;
    done.page = Page::uninstall;
    done.language = Language::french;
    done.uninstall = UninstallPhase::done;
    UninstallOutcome kept;
    kept.ok = true;
    kept.progress_kept = true;
    done.uninstall_result = uninstall_result_text(kept, "D:\\ProjetOahu");
    done.focus = 1;
    failures += write_preview(context, done, out / "uninstall-done-fr.png");
    ++written;
    // Optional trial page: the trial ready with the line of the last
    // trial, a trial under way, the preferences without updates.
    WindowContext ready = context;
    ready.play_available = true;
    ready.play_reason = {};
    PreviewRequest trial;
    trial.language = Language::french;
    trial.trials = true;
    trial.trial_welcome = {
        "Nouvel essai prêt : premier lancement réglé\n"
        "Profil : neuf.\nCe qu'il faut faire :\n1. Appuie sur A pour jouer, "
        "puis crée le profil Oahu.\n2. Conduis une minute en conduite "
        "libre.\n3. Quitte par le menu du jeu et attends le résultat ici.",
        "New trial ready: first launch set\nProfile: "
        "new.\nWhat to do:\n1. Press A to play and create the Oahu profile. "
        "\n2. Drive for one minute in free ride.\n3. Exit from the game "
        "menu and wait here for the result."};
    trial.last_session = trial_session_line(
        "ok", "trial-done",
        "Le jeu s'est fermé normalement (code 0x00000001). Sauvegardes "
        "d'origine intactes : oui.");
    failures += write_preview(ready, trial, out / "home-trial-ready-fr.png");
    PreviewRequest under_way = trial;
    under_way.game_running = true;
    under_way.trial_stage = {
        "Copie du jeu pour l'essai, puis contrôle (plusieurs minutes)...",
        "Copying the game for the trial, then checking it (several "
        "minutes)..."};
    under_way.last_session = {};
    failures +=
        write_preview(ready, under_way, out / "home-trial-under-way-fr.png");
    PreviewRequest preferences = trial;
    preferences.page = Page::preferences;
    failures +=
        write_preview(ready, preferences, out / "preferences-trials-fr.png");
    written += 3;
    std::printf("%d previews written, %d failures\n", written, failures);
    return failures == 0 ? 0 : 1;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const int result = run(argc, argv);
    if (SUCCEEDED(com))
        CoUninitialize();
    return result;
}
