#include "tdur/launcher/ui_model.hpp"

#include "tdur/launcher/player.hpp"

#include <algorithm>
#include <format>
#include <iterator>

namespace tdur::launcher {
namespace {

constexpr Text kPlay{"Jouer", "Play"};
constexpr Text kCheck{"Rechercher les mises à jour", "Check for updates"};
constexpr Text kUpdate{"Mettre à jour", "Update"};
constexpr Text kUpdating{"Mise à jour en cours", "Update in progress"};
constexpr Text kAfterGame{"Mises à jour après la partie",
                          "Updates after the game"};
constexpr Text kOpenLogs{"Ouvrir le dossier des journaux",
                         "Open the logs folder"};
constexpr Text kNoGames{
    "Vos parties apparaîtront ici, chacune avec son journal.",
    "Your games will show up here, each one with its log."};
constexpr Text kNoWheel{
    "Aucun volant trouvé. Branchez-le au PC et au secteur, en mode PC s'il a "
    "un sélecteur : il apparaîtra ici.",
    "No wheel found. Plug it into the PC and the mains, in PC mode if it has a "
    "switch: it will appear here."};
constexpr Text kWheelStart{"Régler mon volant", "Set up my wheel"};
constexpr Text kWheelAgain{"Refaire le réglage", "Redo the setup"};
constexpr Text kWheelForget{"Oublier ce réglage", "Forget this setup"};
struct WheelForce {
    unsigned percent;
    Text label;
};
constexpr WheelForce kWheelForces[] = {
    {0, {"Retour de force : désactivé", "Force feedback: off"}},
    {15, {"Retour de force : 15 %", "Force feedback: 15%"}},
    {30, {"Retour de force : 30 %", "Force feedback: 30%"}},
    {45, {"Retour de force : 45 %", "Force feedback: 45%"}},
    {60, {"Retour de force : 60 %", "Force feedback: 60%"}},
    {80, {"Retour de force : 80 %", "Force feedback: 80%"}},
    {100, {"Retour de force : 100 %", "Force feedback: 100%"}},
};
constexpr Text kWheelSkip{"Passer", "Skip"};
constexpr Text kWheelBack{"Étape précédente", "Previous step"};
constexpr Text kWheelStop{"Annuler le réglage", "Cancel the setup"};
constexpr Text kLogBack{"Retour à la liste", "Back to the list"};
constexpr Text kLogAll{"Journal : tout", "Log: everything"};
constexpr Text kLogTrouble{"Journal : problèmes", "Log: trouble only"};
constexpr Text kLogShare{"Fichier à partager", "File to share"};
constexpr Text kLogFolder{"Ouvrir le dossier", "Open the folder"};
constexpr std::size_t kLogRow = 4; // the log, after its four buttons
constexpr std::size_t kLogStep = 3;
constexpr Text kTestReport{"Créer un rapport de test", "Create a test report"};
constexpr Text kNews{"Nouveautés de la version", "What is new in this version"};
constexpr Text kAbout{
    "Projet Oʻahu : reconstruction indépendante de Test Drive Unlimited. Votre "
    "propre copie du jeu est utilisée ; aucune donnée du jeu n'est fournie.",
    "Projet Oʻahu: an independent reconstruction of Test Drive Unlimited. Your "
    "own copy of the game is used; no game data is provided."};

constexpr Text kCommunity{"Rejoindre le Discord du projet",
                          "Join the project's Discord"};
constexpr Text kSourceCode{"Voir le projet sur GitHub",
                           "See the project on GitHub"};

constexpr Text kUninstallExplained{
    "Projet Oʻahu, sa copie du jeu, ses raccourcis et son entrée dans Windows "
    "seront supprimés. La désinstallation ne touche ni votre jeu d'origine "
    "ni vos sauvegardes d'origine.",
    "Projet Oʻahu, its game copy, its shortcuts and its Windows entry will be "
    "removed. The uninstallation touches neither your original game nor your "
    "original saves."};
constexpr Text kProgressKept{
    "Progression faite avec Projet Oʻahu : gardée. Choisir pour la supprimer.",
    "Progress made with Projet Oʻahu: kept. Select to remove it."};
constexpr Text kProgressRemoved{
    "Progression faite avec Projet Oʻahu : supprimée. Choisir pour la "
    "garder.",
    "Progress made with Projet Oʻahu: removed. Select to keep it."};
constexpr Text kUninstallButton{"Désinstaller Projet Oʻahu",
                                "Uninstall Projet Oʻahu"};
constexpr Text kCancel{"Annuler", "Cancel"};
constexpr Text kClose{"Fermer", "Close"};
constexpr Text kUninstalling{
    "Désinstallation en cours. Le jeu et sa copie ne doivent pas être lancés "
    "d'ici la fin.",
    "Uninstalling. Do not start the game or its copy until it ends."};

std::optional<Section> section_of(Page page) {
    switch (page) {
    case Page::graphics:
        return Section::graphics;
    case Page::gameplay:
        return Section::gameplay;
    case Page::controls:
        return Section::controls;
    case Page::preferences:
        return Section::preferences;
    case Page::home:
    case Page::wheel:
    case Page::games:
    case Page::news:
    case Page::about:
    case Page::uninstall:
        break;
    }
    return std::nullopt;
}

std::size_t page_index(Page page) {
    for (std::size_t i = 0; i < std::size(kPages); ++i) {
        if (kPages[i] == page)
            return i;
    }
    return 0;
}

void go_to_page(UiState& state, std::size_t index) {
    state.page = kPages[index % std::size(kPages)];
    state.focus = 0;
    state.game_open = false;
    state.wheel_running = false; // its page closes the assistant
}

Effect change_option(UiState& state, const OptionSpec& option, int direction,
                     bool wrap, OptionValues& values,
                     const Capabilities& capabilities) {
    if (!option_state(option, state.target, capabilities, values).enabled)
        return {};
    if (state.game_running && !option.launcher_preference)
        return {};
    // The choices offered on this computer (screen modes, languages of the
    // copy) and the value they give.
    const auto choices = choices_of(option, capabilities);
    if (choices.size() < 2)
        return {};
    const auto current = effective_value(option, values, capabilities);
    std::size_t index = 0;
    for (std::size_t i = 0; i < choices.size(); ++i) {
        if (choices[i].value == current)
            index = i;
    }
    const auto count = choices.size();
    std::size_t next = index;
    if (direction > 0) {
        if (index + 1 < count)
            next = index + 1;
        else if (wrap)
            next = 0;
    } else if (index > 0) {
        next = index - 1;
    } else if (wrap) {
        next = count - 1;
    }
    if (next == index)
        return {};
    const auto value = choices[next].value;
    if (!values.set(option.id, value))
        return {};
    return {EffectKind::option_changed, option.id, std::string(value)};
}

Effect activate_row(UiState& state, const Row& row, OptionValues& values,
                    const Capabilities& capabilities) {
    switch (row.kind) {
    case RowKind::play:
        if (state.play_available && !state.game_running)
            return {EffectKind::play, {}, {}};
        return {};
    case RowKind::update:
        if (state.game_running)
            return {};
        if (state.update.phase == UpdatePhase::available)
            return {EffectKind::apply_update, {}, {}};
        if (state.update.phase == UpdatePhase::checking ||
            state.update.phase == UpdatePhase::downloading ||
            state.update.phase == UpdatePhase::applied)
            return {};
        return {EffectKind::check_updates, {}, {}};
    case RowKind::option:
        return change_option(state, *row.option, 1, true, values, capabilities);
    case RowKind::open_logs:
        return {EffectKind::open_logs, {}, {}};
    case RowKind::game:
        state.game = state.focus;
        state.game_open = true;
        state.trouble_only = false;
        state.log_shared = {};
        state.focus = kLogRow;
        return {EffectKind::open_game, {}, {}};
    case RowKind::log_back:
        state.game_open = false;
        state.focus = state.game;
        return {};
    case RowKind::log_filter:
        state.trouble_only = !state.trouble_only;
        return {EffectKind::filter_log, {}, {}};
    case RowKind::log_share:
        return {EffectKind::share_game, {}, {}};
    case RowKind::log_folder:
        return {EffectKind::open_game_folder, {}, {}};
    case RowKind::wheel_start:
        if (!row.enabled)
            return {};
        return {EffectKind::start_wheel, {}, {}};
    case RowKind::wheel_forget:
        if (!row.enabled)
            return {};
        state.focus = 0;
        return {EffectKind::forget_wheel, {}, {}};
    case RowKind::wheel_force: {
        if (!row.enabled)
            return {};
        // Up by a step, then off again after the whole strength.
        unsigned next = 0;
        for (const auto& one : kWheelForces)
            if (next == 0 && one.percent > state.wheel_force)
                next = one.percent;
        state.wheel_force = next;
        return {EffectKind::force_wheel, {}, {}};
    }
    case RowKind::wheel_skip:
        if (!row.enabled)
            return {};
        return {EffectKind::skip_wheel, {}, {}};
    case RowKind::wheel_back:
        if (!row.enabled)
            return {};
        return {EffectKind::back_wheel, {}, {}};
    case RowKind::wheel_stop:
        state.focus = 0;
        return {EffectKind::stop_wheel, {}, {}};
    case RowKind::test_report:
        return {EffectKind::make_test_report, {}, {}};
    case RowKind::game_folder:
        // Never while a game runs from it.
        if (!state.game_running)
            return {EffectKind::choose_game_folder, {}, {}};
        return {};
    case RowKind::purge_progress:
        if (state.uninstall == UninstallPhase::confirm)
            state.purge_progress = !state.purge_progress;
        return {};
    case RowKind::uninstall:
        if (state.uninstall == UninstallPhase::confirm)
            return {EffectKind::uninstall, {}, {}};
        return {};
    case RowKind::close:
        if (state.uninstall != UninstallPhase::running)
            return {EffectKind::quit, {}, {}};
        return {};
    case RowKind::community:
        return {EffectKind::open_community, {}, {}};
    case RowKind::source_code:
        return {EffectKind::open_source_code, {}, {}};
    case RowKind::text:
        break;
    }
    return {};
}

// The uninstall page is the only page: no other page, no Play; leaving is
// possible before and after the removal, never during it.
Effect handle_uninstall_input(UiState& state, Input input, OptionValues& values,
                              const Capabilities& capabilities) {
    const auto rows = rows_of(state);
    if (rows.empty())
        return {};
    state.rail_focus = false;
    state.focus = std::min(state.focus, rows.size() - 1);
    switch (input) {
    case Input::up:
        if (state.focus > 0)
            --state.focus;
        return {};
    case Input::down:
        if (state.focus + 1 < rows.size())
            ++state.focus;
        return {};
    case Input::activate:
        return activate_row(state, rows[state.focus], values, capabilities);
    case Input::back:
        if (state.uninstall != UninstallPhase::running)
            return {EffectKind::quit, {}, {}};
        return {};
    default:
        return {};
    }
}

} // namespace

Text page_title(Page page) {
    switch (page) {
    case Page::home:
        return {"Accueil", "Home"};
    case Page::graphics:
        return {"Graphismes", "Graphics"};
    case Page::gameplay:
        return {"Jouabilité", "Gameplay"};
    case Page::controls:
        return {"Commandes", "Controls"};
    case Page::wheel:
        return {"Volant", "Wheel"};
    case Page::games:
        return {"Mes parties", "My games"};
    case Page::preferences:
        return {"Préférences", "Preferences"};
    case Page::news:
        return {"Nouveautés", "What's new"};
    case Page::about:
        return {"À propos", "About"};
    case Page::uninstall:
        return {"Désinstaller", "Uninstall"};
    }
    return {"", ""};
}

std::vector<Row> rows_of(const UiState& state) {
    std::vector<Row> rows;
    switch (state.page) {
    case Page::home: {
        rows.push_back({RowKind::play, nullptr, play_label(state),
                        state.play_available && !state.game_running});
        if (state.trials) {
            // The trial in place of updates: its stage while it runs, then
            // what it is and what to do.
            if (state.game_running && !state.trial_stage.fr.empty())
                rows.push_back({RowKind::text, nullptr, state.trial_stage});
            // The verdict of the last trial stays, whatever Play shows.
            else if (!state.last_session.fr.empty())
                rows.push_back({RowKind::text, nullptr, state.last_session});
            if (!state.trial_welcome.fr.empty())
                rows.push_back({RowKind::text, nullptr, state.trial_welcome});
            return rows;
        }
        const auto phase = state.update.phase;
        const bool busy = phase == UpdatePhase::checking ||
                          phase == UpdatePhase::downloading ||
                          phase == UpdatePhase::applied;
        // Never during a game: updates wait for its end.
        rows.push_back({RowKind::update, nullptr,
                        busy                              ? kUpdating
                        : state.game_running              ? kAfterGame
                        : phase == UpdatePhase::available ? kUpdate
                                                          : kCheck,
                        !busy && !state.game_running});
        return rows;
    }
    case Page::games:
        if (state.game_open) {
            rows.push_back({RowKind::log_back, nullptr, kLogBack});
            rows.push_back({RowKind::log_filter, nullptr,
                            state.trouble_only ? kLogTrouble : kLogAll});
            rows.push_back(
                {RowKind::log_share, nullptr,
                 state.log_shared.fr.empty() ? kLogShare : state.log_shared});
            rows.push_back({RowKind::log_folder, nullptr, kLogFolder});
            rows.push_back({RowKind::log_text, nullptr, {}});
            return rows;
        }
        for (const auto& game : state.games)
            rows.push_back({RowKind::game, nullptr, {game.fr, game.en}});
        if (rows.empty())
            rows.push_back({RowKind::text, nullptr, kNoGames});
        return rows;
    case Page::wheel:
        if (state.wheel_running) {
            rows.push_back({RowKind::wheel_skip, nullptr, kWheelSkip,
                            state.wheel_can_skip});
            rows.push_back({RowKind::wheel_back, nullptr, kWheelBack,
                            state.wheel_can_back});
            rows.push_back({RowKind::wheel_stop, nullptr, kWheelStop});
            return rows;
        }
        if (state.wheel_devices.empty())
            rows.push_back({RowKind::text, nullptr, kNoWheel});
        else
            rows.push_back({RowKind::wheel_start, nullptr,
                            state.wheel_ready ? kWheelAgain : kWheelStart,
                            !state.game_running});
        if (state.wheel_ready) {
            const auto* shown = &kWheelForces[0];
            for (const auto& one : kWheelForces)
                if (state.wheel_force >= one.percent)
                    shown = &one;
            rows.push_back({RowKind::wheel_force, nullptr, shown->label,
                            !state.game_running});
            rows.push_back({RowKind::wheel_forget, nullptr, kWheelForget,
                            !state.game_running});
        }
        return rows;
    case Page::news:
        rows.push_back({RowKind::text, nullptr, kNews});
        return rows;
    case Page::about:
        rows.push_back({RowKind::text, nullptr, kAbout});
        rows.push_back({RowKind::community, nullptr, kCommunity});
        rows.push_back({RowKind::source_code, nullptr, kSourceCode});
        return rows;
    case Page::uninstall:
        switch (state.uninstall) {
        case UninstallPhase::confirm:
            rows.push_back({RowKind::text, nullptr, kUninstallExplained});
            rows.push_back(
                {RowKind::purge_progress, nullptr,
                 state.purge_progress ? kProgressRemoved : kProgressKept});
            rows.push_back({RowKind::uninstall, nullptr, kUninstallButton});
            rows.push_back({RowKind::close, nullptr, kCancel});
            break;
        case UninstallPhase::running:
            rows.push_back({RowKind::text, nullptr, kUninstalling});
            break;
        case UninstallPhase::done:
        case UninstallPhase::stopped:
            rows.push_back({RowKind::text, nullptr, state.uninstall_result});
            rows.push_back({RowKind::close, nullptr, kClose});
            break;
        case UninstallPhase::none:
            break;
        }
        return rows;
    case Page::graphics:
    case Page::gameplay:
    case Page::controls:
    case Page::preferences:
        break;
    }
    const auto section = section_of(state.page);
    // Without updates and never closing at Play, the trial page hides the
    // preferences about them.
    constexpr std::string_view kNotInTrials[] = {"launcher.check_updates",
                                                 "launcher.install_updates",
                                                 "launcher.close_on_play"};
    for (const auto& option : option_table()) {
        if (state.trials &&
            std::find(std::begin(kNotInTrials), std::end(kNotInTrials),
                      option.id) != std::end(kNotInTrials))
            continue;
        if (section && option.section == *section)
            rows.push_back({RowKind::option, &option, option.label});
    }
    if (state.page == Page::preferences) {
        rows.push_back({RowKind::open_logs, nullptr, kOpenLogs});
        rows.push_back(
            {RowKind::test_report, nullptr,
             state.test_report.fr.empty() ? kTestReport : state.test_report});
    }
    // The game folder, where its languages are read.
    if (state.page == Page::gameplay && !state.game_folder.fr.empty())
        rows.push_back({RowKind::game_folder, nullptr, state.game_folder,
                        !state.game_running});
    return rows;
}

namespace {

// An open game: its four buttons side by side, the log below. Left and right
// move along the buttons, up and down scroll the log.
Effect handle_log_input(UiState& state, Input input, OptionValues& values,
                        const Capabilities& capabilities) {
    const std::size_t most = state.log_lines > state.log_visible
                                 ? state.log_lines - state.log_visible
                                 : 0;
    const auto screen = std::max<std::size_t>(state.log_visible, 2) - 1;
    state.focus = std::min(state.focus, kLogRow);
    state.log_top = std::min(state.log_top, most);
    const auto up = [&](std::size_t lines) {
        state.log_top -= std::min(lines, state.log_top);
    };
    switch (input) {
    case Input::up:
        if (state.focus == kLogRow && state.log_top == 0)
            state.focus = 0;
        else if (state.focus == kLogRow)
            up(kLogStep);
        return {};
    case Input::down:
        if (state.focus == kLogRow)
            state.log_top = std::min(most, state.log_top + kLogStep);
        state.focus = kLogRow;
        return {};
    case Input::scroll_up:
        up(screen);
        state.focus = kLogRow;
        return {};
    case Input::scroll_down:
        state.log_top = std::min(most, state.log_top + screen);
        state.focus = kLogRow;
        return {};
    case Input::left:
        if (state.focus == 0)
            state.rail_focus = true;
        else
            state.focus = state.focus == kLogRow ? 0 : state.focus - 1;
        return {};
    case Input::right:
        if (state.focus + 1 < kLogRow)
            ++state.focus;
        else if (state.focus == kLogRow)
            state.focus = 0;
        return {};
    case Input::activate:
        return activate_row(state, rows_of(state)[state.focus], values,
                            capabilities);
    case Input::back:
        state.game_open = false;
        state.focus = state.game;
        return {};
    default:
        return {};
    }
}

} // namespace

Effect handle_input(UiState& state, Input input, OptionValues& values,
                    const Capabilities& capabilities) {
    if (state.page == Page::uninstall)
        return handle_uninstall_input(state, input, values, capabilities);
    const std::size_t index = page_index(state.page);
    const std::size_t count = std::size(kPages);
    if (input == Input::next_page) {
        go_to_page(state, index + 1);
        state.rail_focus = false;
        return {};
    }
    if (input == Input::previous_page) {
        go_to_page(state, index + count - 1);
        state.rail_focus = false;
        return {};
    }
    if (input == Input::play) {
        if (state.play_available && !state.game_running)
            return {EffectKind::play, {}, {}};
        return {};
    }
    if (state.rail_focus) {
        switch (input) {
        case Input::up:
            if (index > 0)
                go_to_page(state, index - 1);
            return {};
        case Input::down:
            if (index + 1 < count)
                go_to_page(state, index + 1);
            return {};
        case Input::right:
        case Input::activate:
            state.rail_focus = false;
            state.focus = 0;
            return {};
        case Input::back:
            return {EffectKind::quit, {}, {}};
        default:
            return {};
        }
    }
    if (state.page == Page::games && state.game_open)
        return handle_log_input(state, input, values, capabilities);
    const auto rows = rows_of(state);
    if (rows.empty()) {
        state.rail_focus = true;
        return {};
    }
    // The three buttons of this page are side by side.
    if (state.page == Page::wheel &&
        (state.wheel_running || state.wheel_ready)) {
        if (state.wheel_running && input == Input::back) {
            state.focus = 0;
            return {EffectKind::stop_wheel, {}, {}};
        }
        if (input == Input::left && state.focus > 0)
            input = Input::up;
        else if (input == Input::right)
            input = Input::down;
    }
    state.focus = std::min(state.focus, rows.size() - 1);
    const Row& row = rows[state.focus];
    switch (input) {
    case Input::up:
        if (state.focus > 0)
            --state.focus;
        return {};
    case Input::down:
        if (state.focus + 1 < rows.size())
            ++state.focus;
        return {};
    case Input::left:
        if (row.kind == RowKind::option) {
            const auto effect = change_option(state, *row.option, -1, false,
                                              values, capabilities);
            if (effect.kind != EffectKind::none)
                return effect;
        }
        state.rail_focus = true;
        return {};
    case Input::right:
        if (row.kind == RowKind::option)
            return change_option(state, *row.option, 1, false, values,
                                 capabilities);
        return {};
    case Input::activate:
        return activate_row(state, row, values, capabilities);
    case Input::back:
        state.rail_focus = true;
        return {};
    default:
        return {};
    }
}

Effect step_option(UiState& state, int direction, OptionValues& values,
                   const Capabilities& capabilities) {
    const auto rows = rows_of(state);
    if (state.rail_focus || state.focus >= rows.size() ||
        rows[state.focus].kind != RowKind::option)
        return {};
    return change_option(state, *rows[state.focus].option, direction, false,
                         values, capabilities);
}

std::string update_line(const UiState& state) {
    const bool fr = state.language == Language::french;
    const auto& update = state.update;
    switch (update.phase) {
    case UpdatePhase::idle:
        return "Version " + update.installed;
    case UpdatePhase::checking:
        return fr ? "Recherche des mises à jour" : "Checking for updates";
    case UpdatePhase::up_to_date:
        return fr ? "Version " + update.installed + ", à jour"
                  : "Version " + update.installed + ", up to date";
    case UpdatePhase::available:
        return fr ? "Version " + update.available + " disponible"
                  : "Version " + update.available + " available";
    case UpdatePhase::downloading: {
        if (update.total_bytes == 0)
            return fr ? "Téléchargement de la version " + update.available
                      : "Downloading version " + update.available;
        const auto percent =
            update.total_bytes == 0
                ? 0
                : static_cast<unsigned>(std::min<std::uint64_t>(
                      100, update.done_bytes * 100 / update.total_bytes));
        return fr ? std::format("Téléchargement de la version {} : {} %",
                                update.available, percent)
                  : std::format("Downloading version {}: {}%", update.available,
                                percent);
    }
    case UpdatePhase::applied:
        return fr ? "Version " + update.available +
                        " installée, redémarrage du lanceur"
                  : "Version " + update.available +
                        " installed, restarting the launcher";
    case UpdatePhase::offline:
        return fr ? "Hors ligne : version " + update.installed
                  : "Offline: version " + update.installed;
    case UpdatePhase::refused:
        return fr ? "Mise à jour refusée par la vérification : version " +
                        update.installed + " gardée"
                  : "Update refused by verification: version " +
                        update.installed + " kept";
    case UpdatePhase::failed:
        return fr ? "Mise à jour impossible : version " + update.installed +
                        " gardée"
                  : "Update failed: version " + update.installed + " kept";
    case UpdatePhase::cancelled:
        return fr ? "Mise à jour interrompue : version " + update.installed +
                        " gardée"
                  : "Update interrupted: version " + update.installed + " kept";
    case UpdatePhase::rolled_back:
        return fr ? "La mise à jour " + update.available +
                        " n'a pas démarré : version " + update.installed +
                        " rétablie"
                  : "Update " + update.available + " did not start: version " +
                        update.installed + " restored";
    }
    return {};
}

Text session_text(std::string_view result, std::string_view code) {
    if (result == "ok")
        return {"Dernière session : terminée normalement.",
                "Last session: ended normally."};
    if (result == "alarm")
        return {"Dernière session : vos sauvegardes d'origine ont changé ; "
                "le relevé de la session est gardé.",
                "Last session: your original saves changed; the record of "
                "the session is kept."};
    if (result == "cancelled")
        return {"Dernière session : annulée.", "Last session: cancelled."};
    if (code == "startup-failed")
        return {"Dernière session : le jeu n'a pas pu démarrer.",
                "Last session: the game could not start."};
    if (code == "no-launcher-report")
        return {"Dernière session : arrêtée sans compte rendu.",
                "Last session: stopped without a record."};
    return {"Dernière session : interrompue.", "Last session: interrupted."};
}

std::string player_refusal_en(std::string_view code) {
    std::string_view reason = "Check the launcher logs for details.";
    if (code == "player-missing")
        reason = "The player app is missing.";
    else if (code == "player-not-started")
        reason = "The player app could not start.";
    else if (code == "player-no-report")
        reason = "The player app sent no report.";
    else if (code == "dll-refused")
        reason = "A required library was rejected.";
    else if (code == "game-not-found")
        reason = "The game folder was not found.";
    else if (code == "game-not-supported")
        reason = "The game program is not the original 1.66 A one. A repack "
                 "or a mod pack changes it, even if the menu shows 1.66 A.";
    else if (code == "game-not-local")
        reason = "The game folder is on a network or behind a link.";
    else if (code == "game-has-links")
        reason = "The game folder contains links.";
    else if (code == "game-running")
        reason = "Close the game and try again.";
    else if (code == "already-running")
        reason = "The preview is already running.";
    else if (code == "not-enough-space")
        reason = "Free up space on the installation drive.";
    else if (code == "not-installed")
        reason = "The preview is not installed here.";
    else if (code == "native-profile")
        reason = "The 64-bit trial needs a profile copy with a playable car.";
    else if (code == "native-failed")
        reason =
            "The 64-bit trial stopped. Check the profile copy and session log.";
    else if (code == "native-unavailable")
        reason = "The installed package does not include the 64-bit trial.";
    else if (code == "copy-damaged")
        reason = "The game copy needs repair.";
    else if (code == "copy-inventory")
        reason = "The game copy could not be verified.";
    else if (code == "program-damaged")
        reason = "The program files failed verification.";
    else if (code == "program-missing")
        reason = "Required program files are missing.";
    else if (code == "version-mismatch")
        reason = "The installed versions do not match.";
    else if (code == "options-refused")
        reason = "Update the preview or choose another language.";
    else if (code == "profile-has-links")
        reason = "The profile contains links.";
    else if (code == "documents-not-local")
        reason = "The Documents folder is on a network or behind a link.";
    else if (code == "root-not-private")
        reason = "The installation folder is not private.";
    else if (code == "root-refused")
        reason = "The installation folder was rejected.";
    else if (code == "trial-refused")
        reason = "Check the launcher logs before retrying.";
    else if (code == "no-root")
        reason = "About 8 GB free on a local drive is needed.";
    else if (code == "busy")
        reason =
            "Another preview operation is running. Try again when it ends.";
    else if (code == "record-root-mismatch")
        reason = "The preview folder was moved. Put it back where it was.";
    else if (code == "record-invalid")
        reason =
            "Uninstall the preview, keeping your progress, then reinstall it.";
    if (code.empty())
        return std::string(reason);
    return std::format("{} ({})", reason, code);
}

OwnedText session_line(std::string_view result, std::string_view code,
                       std::string_view message, std::string_view folder) {
    OwnedText line;
    if (result == "refused" && code != "startup-failed" &&
        code != "no-launcher-report") {
        // A session the player mode refused to start: its own words.
        line.fr = message.empty()
                      ? std::format("Dernière session refusée ({}).", code)
                      : std::format("Dernière session refusée : {}", message);
        line.en = "Last session refused. " + player_refusal_en(code);
    } else {
        const Text fixed = session_text(result, code);
        line.fr = fixed.fr;
        line.en = fixed.en;
    }
    // An unusual end: where the player mode keeps the record of the session.
    if (result != "ok" && result != "cancelled" && !folder.empty()) {
        line.fr += std::format(" Dossier : {}", folder);
        line.en += std::format(" Folder: {}", folder);
    }
    return line;
}

OwnedText trial_session_line(std::string_view result, std::string_view code,
                             std::string_view message) {
    OwnedText line;
    if (code == "trial-refused") {
        line.fr = message.empty()
                      ? std::string("Le dernier essai n'a pas pu démarrer.")
                      : std::format("Le dernier essai n'a pas pu démarrer : {}",
                                    message);
        line.en = "The last trial could not start. " + player_refusal_en(code);
        return line;
    }
    line.fr = message.empty() ? std::string(session_text(result, code).fr)
                              : std::format("Dernier essai : {}", message);
    line.en = result == "ok"        ? "Last trial: done, original saves intact."
              : result == "alarm"   ? "Last trial: done, points to examine."
              : result == "refused" ? "Last trial: the game did not start."
                                    : "Last trial: stopped without a result.";
    return line;
}

OwnedText uninstall_result_text(const UninstallOutcome& outcome,
                                std::string_view root) {
    OwnedText text;
    const auto& stage = outcome.stage;
    const auto& code = outcome.code;
    constexpr std::string_view kNeverTouched =
        " La désinstallation ne touche ni votre jeu d'origine ni vos "
        "sauvegardes d'origine.";
    constexpr std::string_view kNeverTouchedEn =
        " The uninstallation touches neither your original game nor your "
        "original saves.";
    // By hand: the folder goes, its profile aside when the player keeps it.
    const std::string by_hand = std::format(
        "Pour finir à la main, fermez Projet Oʻahu, puis supprimez le dossier "
        "{} ; gardez son dossier joueur si vous voulez garder votre "
        "progression.",
        root);
    const std::string by_hand_en = std::format(
        "To finish by hand, close Projet Oʻahu, then delete the folder {}; "
        "keep its joueur folder to keep your progress.",
        root);
    if (outcome.ok) {
        text.fr = "Projet Oʻahu est désinstallé.";
        text.en = "Projet Oʻahu is uninstalled.";
        if (outcome.progress_kept) {
            text.fr += std::format(
                " Votre progression est gardée dans {}\\joueur.", root);
            text.en +=
                std::format(" Your progress is kept in {}\\joueur.", root);
        }
        text.fr += kNeverTouched;
        text.en += kNeverTouchedEn;
    } else if (stage == "launcher") {
        // The player's part is gone; some of the launcher's is left: named,
        // a kept profile never among them.
        std::string left;
        for (const auto& item : outcome.left)
            left += (left.empty() ? "" : ", ") + item;
        text.fr = std::format("Projet Oʻahu est presque désinstallé : "
                              "supprimez à la main, dans {}, ce qui reste "
                              "({}).",
                              root, left);
        text.en = std::format("Projet Oʻahu is almost uninstalled: delete by "
                              "hand what is left in {} ({}).",
                              root, left);
        if (outcome.progress_kept) {
            text.fr += " Gardez le dossier joueur : c'est votre progression.";
            text.en += " Keep the joueur folder: it holds your progress.";
        }
    } else if (code == "game-running") {
        text.fr = "Le jeu tourne : fermez-le, puis relancez la désinstallation "
                  "depuis les Applications de Windows. Rien n'a été retiré.";
        text.en = "The game is running: close it, then start the "
                  "uninstallation again from the Apps of Windows. Nothing was "
                  "removed.";
    } else if (code == "launcher-open") {
        text.fr = "Projet Oʻahu est ouvert : fermez sa fenêtre, puis relancez "
                  "la désinstallation. Rien n'a été retiré.";
        text.en = "Projet Oʻahu is open: close its window, then start the "
                  "uninstallation again. Nothing was removed.";
    } else if (stage == "busy") {
        // Locked, a program of the root running, or its programs held.
        text.fr = "Un programme de Projet Oʻahu tourne encore : fermez-le, "
                  "puis relancez la désinstallation depuis les Applications de "
                  "Windows. Rien n'a été retiré.";
        text.en = "A program of Projet Oʻahu still runs: close it, then start "
                  "the uninstallation again from the Apps of Windows. Nothing "
                  "was removed.";
    } else if (stage == "player" &&
               (code == "player-missing" || code == "player-not-started" ||
                code == "player-no-report")) {
        // The player mode of this version cannot remove its files at all:
        // running it again changes nothing.
        text.fr = std::format("Le mode joueur de cette version ne sait pas "
                              "retirer la copie du jeu ({}) : rien n'a été "
                              "retiré. ",
                              code) +
                  by_hand;
        text.en = std::format("The player mode of this version cannot remove "
                              "the game copy ({}): nothing was removed. ",
                              code) +
                  by_hand_en;
    } else if (stage == "player") {
        const std::string why =
            outcome.message.empty() ? code : outcome.message;
        text.fr = std::format("Le mode joueur n'a pas retiré ses fichiers "
                              "({}) : rien de ce que le lanceur a posé n'est "
                              "retiré. Relancez la désinstallation depuis les "
                              "Applications de Windows.",
                              why);
        text.en = std::format("The player mode did not remove its files ({}): "
                              "nothing the launcher placed is removed. Start "
                              "the uninstallation again from the Apps of "
                              "Windows.",
                              code);
    } else if (code == "not-private") {
        text.fr =
            std::format("D'autres comptes de ce PC peuvent modifier {} : "
                        "Projet Oʻahu n'y lance rien et n'a rien retiré. ",
                        root) +
            by_hand;
        text.en = std::format("Other accounts of this PC can change {}: "
                              "Projet Oʻahu starts nothing there and removed "
                              "nothing. ",
                              root) +
                  by_hand_en;
    } else {
        // root (not an installation of the launcher), hand-over.
        text.fr = std::format("La désinstallation n'a rien retiré ({}). "
                              "Relancez-la depuis les Applications de Windows.",
                              code);
        text.en = std::format("The uninstallation removed nothing ({}). Start "
                              "it again from the Apps of Windows.",
                              code);
    }
    return text;
}

PlayGate play_gate(bool can_play, std::string_view reason,
                   std::string_view code) {
    if (can_play)
        return PlayGate::play;
    if (reason == "player-refused") {
        if (code == kNotPreparedCode)
            return PlayGate::prepare;
        // Installed, but the copy of the game is to be made again: the
        // preparation makes it again, profile and record kept.
        if (code == kCopyDamagedCode || code == kCopyInventoryCode)
            return PlayGate::repair;
        return PlayGate::refused;
    }
    if (reason == "player-missing")
        return PlayGate::no_player;
    if (reason == "player-without-play")
        return PlayGate::without_play;
    return PlayGate::retry;
}

PrepareEnd prepare_end(std::string_view result) {
    if (result == "ok")
        return PrepareEnd::check_again;
    // The player mode answers "cancelled" when its own progress window is
    // closed; the launcher's own stop is handled before.
    if (result == "cancelled")
        return PrepareEnd::offer_again;
    return PrepareEnd::failed;
}

Text play_label(const UiState& state) {
    if (state.trials)
        return state.game_running ? Text{"Essai en cours", "Trial under way"}
                                  : Text{"Jouer l'essai", "Play the trial"};
    if (state.game_running)
        return {"Jeu en cours", "Game running"};
    if (state.preparing)
        return {"Préparation du jeu", "Preparing the game"};
    if (state.prepare_needed)
        return {"Préparer le jeu", "Prepare the game"};
    if (state.play_available &&
        (state.update.phase == UpdatePhase::downloading ||
         state.update.phase == UpdatePhase::checking))
        return {"Mise à jour, puis lancement", "Updating, then playing"};
    return kPlay;
}

Language choose_language(std::string_view preference,
                         const std::vector<std::string>& preferred) {
    if (preference == "fr")
        return Language::french;
    if (preference == "en")
        return Language::english;
    // The first language of the list the launcher knows decides: French or
    // English, in the user's order.
    const auto is = [](std::string_view tag, char a, char b) {
        return tag.size() >= 2 && (tag[0] == a || tag[0] == a - 32) &&
               (tag[1] == b || tag[1] == b - 32) &&
               (tag.size() == 2 || tag[2] == '-');
    };
    for (const auto& tag : preferred) {
        if (is(tag, 'f', 'r'))
            return Language::french;
        if (is(tag, 'e', 'n'))
            return Language::english;
    }
    return Language::english;
}

} // namespace tdur::launcher
