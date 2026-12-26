// Contract tests of the launcher's options and window model: the
// table of options, availability per target with its reasons, stored values,
// the options passed to a target, navigation with keyboard or controller
// inputs, update lines and the launcher's language.

#include "../../src/launcher/shader_preparation.hpp"
#include "tdur/launcher/options.hpp"
#include "tdur/launcher/play_history.hpp"
#include "tdur/launcher/player.hpp"
#include "tdur/launcher/presence_session.hpp"
#include "tdur/launcher/system_preferences.hpp"
#include "tdur/launcher/ui_model.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <windows.h>

namespace {

using namespace tdur::launcher;

int failures = 0;
int checks = 0;

void expect(bool ok, const char* label) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", label);
    }
}

bool contains_em_dash(std::string_view text) {
    return text.find("\xE2\x80\x94") != std::string_view::npos;
}

void test_table() {
    std::set<std::string_view> ids;
    bool defaults_valid = true;
    bool texts_present = true;
    bool reasons_present = true;
    bool no_em_dash = true;
    for (const auto& option : option_table()) {
        ids.insert(option.id);
        bool found = false;
        for (const auto& choice : option.choices) {
            found = found || choice.value == option.default_value;
            no_em_dash = no_em_dash && !contains_em_dash(choice.label.fr) &&
                         !contains_em_dash(choice.label.en);
        }
        defaults_valid = defaults_valid && found;
        texts_present = texts_present && !option.label.fr.empty() &&
                        !option.label.en.empty() && !option.help.fr.empty() &&
                        !option.help.en.empty();
        no_em_dash = no_em_dash && !contains_em_dash(option.help.fr) &&
                     !contains_em_dash(option.help.en);
        for (const auto target : kTargets) {
            const auto& rule = option.rule(target);
            if (rule.availability != Availability::available &&
                rule.availability != Availability::not_applicable)
                reasons_present = reasons_present && !rule.reason.fr.empty() &&
                                  !rule.reason.en.empty();
        }
    }
    expect(ids.size() == option_table().size(), "options: unique identifiers");
    expect(defaults_valid, "options: every default is one of its choices");
    expect(texts_present, "options: labels and help in both languages");
    expect(reasons_present, "options: every greyed option has a reason");
    expect(no_em_dash, "options: no em dash in the texts");
    expect(find_option("display.mode") != nullptr &&
               find_option("nothing") == nullptr,
           "options: lookup");
}

void test_defaults_and_states() {
    const OptionValues values;
    const Capabilities none;
    const auto* mode = find_option("display.mode");
    const auto* preset = find_option("graphics.preset");
    const auto* hdr = find_option("display.hdr_output");
    const auto* rumble = find_option("controls.rumble");
    const auto* band = find_option("gameplay.finish_band");
    expect(values.value(*mode) == "borderless", "defaults: borderless");
    expect(values.value(*preset) == "maximum", "defaults: maximum graphics");
    expect(values.value(*hdr) == "off", "defaults: no HDR output");
    expect(values.value(*rumble) == "on", "defaults: vibration on");
    Capabilities playable;
    playable.names.push_back("play");
    const auto waiting = option_state(*mode, Target::retail_166a, none);
    expect(!waiting.enabled &&
               waiting.reason.en ==
                   std::string_view("Applies once Play is available."),
           "states: game options wait for Play, with the reason");
    expect(option_state(*mode, Target::retail_166a, playable).enabled,
           "states: display mode available once Play is");
    expect(option_state(*find_option("launcher.language"), Target::retail_166a,
                        none)
               .enabled,
           "states: launcher preferences work without Play");
    expect(!option_state(*find_option("launcher.close_on_play"),
                         Target::retail_166a, none)
                .enabled,
           "states: preferences about Play wait for it");
    const auto hdr_state = option_state(*hdr, Target::retail_166a, none);
    expect(!hdr_state.enabled && !hdr_state.reason.en.empty(),
           "states: HDR impossible on the original renderer, with reason");
    expect(!option_state(*mode, Target::native_x64, none).enabled,
           "states: native client options greyed");
    expect(!option_state(*band, Target::retail_166a, none).enabled,
           "states: finish band needs the capability");
    Capabilities with_band;
    with_band.names.push_back("finish-band");
    expect(option_state(*band, Target::retail_166a, with_band).enabled,
           "states: finish band with the capability");
}

void test_values() {
    std::string error;
    auto values = OptionValues::read(
        "{\"schema\": 1, \"values\": {\"display.mode\": \"windowed\", "
        "\"controls.rumble\": \"loud\", \"future.option\": \"x\"}}",
        error);
    const auto* mode = find_option("display.mode");
    const auto* rumble = find_option("controls.rumble");
    expect(values.value(*mode) == "windowed", "values: stored value read");
    expect(values.value(*rumble) == "on",
           "values: invalid value falls back to the default");
    expect(values.unknown_count() == 1, "values: unknown option kept");
    expect(!values.set("display.mode", "fullscreen"),
           "values: value outside the choices refused");
    expect(!values.set("nothing", "on"), "values: unknown option refused");
    expect(values.set("display.mode", "exclusive"), "values: change accepted");
    const auto written = values.write();
    expect(written.find("\"future.option\": \"x\"") != std::string::npos,
           "values: unknown option written back");
    std::string again_error;
    const auto again = OptionValues::read(written, again_error);
    expect(again.value(*mode) == "exclusive" && again_error.empty(),
           "values: round trip");
    std::string bad_error;
    const auto bad = OptionValues::read("[1]", bad_error);
    expect(!bad_error.empty() && bad.value(*mode) == "borderless",
           "values: unreadable file gives the defaults");
    std::string odd_error;
    const auto odd =
        OptionValues::read("{\"schema\": 1, \"values\": {\"display.mode\": 3, "
                           "\"controls.rumble\": \"off\"}}",
                           odd_error);
    expect(odd_error.empty() && odd.ignored_count() == 1 &&
               odd.value(*rumble) == "off" && odd.value(*mode) == "borderless",
           "values: a member that is not a string is ignored, not fatal");
    std::string schema_error;
    OptionValues::read("{\"schema\": 2, \"values\": {}}", schema_error);
    expect(!schema_error.empty(), "values: unknown schema is unreadable");
    // The vocabulary of the preparer and the mod, the values of earlier
    // versions read under their present name.
    std::string legacy_error;
    const auto legacy = OptionValues::read(
        "{\"schema\": 1, \"values\": {\"graphics.antialiasing\": \"x2\", "
        "\"display.frame_cap\": \"unlimited\"}}",
        legacy_error);
    const auto* antialiasing = find_option("graphics.antialiasing");
    const auto* cap = find_option("display.frame_cap");
    expect(legacy_error.empty() && legacy.value(*antialiasing) == "2x" &&
               legacy.value(*cap) == "off" &&
               legacy.write().find("\"display.frame_cap\": \"off\"") !=
                   std::string::npos,
           "values: earlier values read and written under their present name");
    std::string none_error;
    expect(OptionValues::read("{\"schema\": 1, \"values\": "
                              "{\"graphics.antialiasing\": \"off\"}}",
                              none_error)
                   .value(*antialiasing) == "none",
           "values: anti-aliasing off is now none");
}

void test_resolution() {
    OptionValues values;
    values.set("controls.rumble", "off");
    values.set("launcher.language", "fr");
    expect(resolve_for(Target::retail_166a, values, {}).empty(),
           "resolve: nothing passed before Play exists");
    Capabilities playable;
    playable.names.push_back("play");
    const auto resolved = resolve_for(Target::retail_166a, values, playable);
    bool rumble_off = false;
    bool preference = false;
    bool greyed = false;
    for (const auto& option : resolved) {
        rumble_off = rumble_off ||
                     (option.id == "controls.rumble" && option.value == "off");
        preference = preference || option.id.starts_with("launcher.");
        greyed = greyed || option.id == "display.hdr_output" ||
                 option.id == "gameplay.finish_band";
    }
    expect(rumble_off, "resolve: value passed to the target");
    expect(!preference, "resolve: launcher preferences never passed");
    expect(!greyed, "resolve: greyed options never passed");
    expect(resolve_for(Target::native_x64, values, {}).empty(),
           "resolve: nothing for the native client yet");
    const std::string_view changed[] = {"controls.rumble"};
    const auto text =
        write_target_options(Target::retail_166a, resolved, changed);
    expect(text.find("\"target\": \"retail-166a\"") != std::string::npos &&
               text.find("\"controls.rumble\": \"off\"") != std::string::npos &&
               text.find("\"changed\": [\"controls.rumble\"]") !=
                   std::string::npos,
           "resolve: file for the target, with the options changed");
    // A player that does not read "changed" refuses any member it does not
    // know: the file then stays without it.
    const auto plain = write_target_options(Target::retail_166a, resolved);
    expect(plain.find("\"changed\"") == std::string::npos &&
               plain.find("\"controls.rumble\": \"off\"") != std::string::npos,
           "resolve: without the capability, no list of changes");
}

    // Options applied by the player become active only once it declares
// that the whole chain applies them; defaults found on this computer.
void test_applied_options() {
    Capabilities playable;
    playable.names = {"play"};
    const auto* resolution = find_option("display.resolution");
    const auto* antialiasing = find_option("graphics.antialiasing");
    const auto* cap = find_option("display.frame_cap");
    const auto* language = find_option("gameplay.language");
    const auto* units = find_option("gameplay.units");
    expect(resolution && antialiasing && cap && language && units,
           "options present");
    if (!resolution || !antialiasing || !cap || !language || !units)
        return;
    expect(
        !option_state(*resolution, Target::retail_166a, playable).enabled &&
            !option_state(*antialiasing, Target::retail_166a, playable)
                 .enabled &&
            !option_state(*cap, Target::retail_166a, playable).enabled &&
            !option_state(*language, Target::retail_166a, playable).enabled &&
            option_state(*cap, Target::retail_166a, playable)
                    .reason.fr.find("prochaine version du mode joueur") !=
                std::string_view::npos,
        "greyed with the reason until the player mode applies them");
    Capabilities full = playable;
    full.names.insert(full.names.end(),
                      {"display-resolution", "graphics-settings",
                       "frame-cap-choice", "game-language"});
    expect(option_state(*antialiasing, Target::retail_166a, full).enabled &&
               option_state(*cap, Target::retail_166a, full).enabled,
           "active once the player mode declares them");
    // Before the computer gave its choices (no bank found, screen
    // unreadable): greyed with the reason, never the table's whole list,
    // never passed.
    OptionValues values;
    const auto no_language = option_state(*language, Target::retail_166a, full);
    const auto no_screen = option_state(*resolution, Target::retail_166a, full);
    const auto unknown = choices_of(*language, full);
    expect(!no_language.enabled &&
               no_language.reason.fr.find("n'ont pas pu être lues") !=
                   std::string_view::npos &&
               !no_screen.enabled &&
               no_screen.reason.en.find("could not be read") !=
                   std::string_view::npos &&
               unknown.size() == 1 &&
               unknown[0].label.fr == std::string_view("Celle de "
                                                       "l'installation"),
           "without the computer's choices, greyed with the reason");
    bool passed_unknown = false;
    for (const auto& option : resolve_for(Target::retail_166a, values, full))
        passed_unknown = passed_unknown || option.id == "gameplay.language" ||
                         option.id == "display.resolution";
    expect(!passed_unknown, "without the computer's choices, not passed");
    expect(effective_value(*cap, values, full) == "refresh",
           "the frame cap follows the display by default");
    // Choices found on this computer: the copy's languages, the screen.
    full.choices["gameplay.language"] = {{"fr", "Français", "Français"},
                                         {"us", "English", "English"}};
    full.defaults["gameplay.language"] = "fr";
    full.choices["display.resolution"] = {
        {"desktop", "Celle de l'écran", "The screen's"},
        {"1920x1080", "1920 x 1080", "1920 x 1080"}};
    full.screen_size = "2560x1440";
    expect(option_state(*resolution, Target::retail_166a, full).enabled &&
               option_state(*language, Target::retail_166a, full).enabled,
           "active with the computer's choices");
    expect(choices_of(*language, full).size() == 2 &&
               effective_value(*language, values, full) == "fr",
           "the game language offered by the copy, preferred by default");
    expect(!values.set("gameplay.language", "Fr!") &&
               values.set("gameplay.language", "ja") &&
               effective_value(*language, values, full) == "fr",
           "a language the copy lacks gives the default");
    values.set("gameplay.language", "us");
    values.set("graphics.antialiasing", "none");
    const auto resolved = resolve_for(Target::retail_166a, values, full);
    std::map<std::string, std::string, std::less<>> passed;
    for (const auto& option : resolved)
        passed.emplace(option.id, option.value);
    expect(passed["display.resolution"] == "2560x1440" &&
               passed["gameplay.language"] == "us" &&
               passed["display.frame_cap"] == "refresh" &&
               passed["graphics.antialiasing"] == "none" &&
               !passed.contains("gameplay.units"),
           "the screen's size passed, never the information on units");
    values.set("display.resolution", "1920x1080");
    const auto value_of = [&](std::string_view id) {
        for (const auto& option :
             resolve_for(Target::retail_166a, values, full))
            if (option.id == id)
                return option.value;
        return std::string();
    };
    expect(value_of("display.resolution") == "1920x1080",
           "a real mode of the screen is passed as it is");
    // A size the player mode would refuse is never passed: a desktop
    // spanning three 4K screens, a value not among the screen's modes.
    values.set("display.resolution", "desktop");
    Capabilities wide = full;
    wide.screen_size = "11520x2160";
    bool wide_passed = false;
    for (const auto& option : resolve_for(Target::retail_166a, values, wide))
        wide_passed = wide_passed || option.id == "display.resolution";
    values.set("display.resolution", "15360x8640");
    expect(!wide_passed && value_of("display.resolution") == "2560x1440",
           "a desktop beyond 7680 x 4320 is never passed, nor a size "
           "the screen does not offer");
    std::map<std::string, std::string, std::less<>> last = passed;
    last["graphics.antialiasing"] = "maximum";
    last.erase(std::string("gameplay.language"));
    const auto changed = changed_since(resolved, last);
    expect(changed.size() == 1 && changed[0] == "graphics.antialiasing",
           "the options changed since the last launch, up or down; one "
           "the last launch did not pass counts as unchanged");
    // The preset "game settings" writes nothing: the game keeps its own
    // anti-aliasing and lighting.
    const auto* hdri = find_option("graphics.hdri");
    values.set("graphics.preset", "game-defaults");
    const auto under_preset =
        option_state(*antialiasing, Target::retail_166a, full, values);
    bool preset_passed = false;
    for (const auto& option : resolve_for(Target::retail_166a, values, full))
        preset_passed = preset_passed || option.id == "graphics.antialiasing" ||
                        option.id == "graphics.hdri";
    expect(
        !under_preset.enabled &&
            !option_state(*hdri, Target::retail_166a, full, values).enabled &&
            under_preset.reason.fr.find("Réglages du jeu") !=
                std::string_view::npos &&
            !preset_passed,
        "under the game's settings, anti-aliasing and HDRI greyed");
    values.set("graphics.preset", "maximum");
    expect(
        option_state(*antialiasing, Target::retail_166a, full, values).enabled,
        "with the maximum preset, anti-aliasing active");
}

// Every video setting of the game's
// OPTIONS > VIDEO shown, each at its maximum by default but the brightness;
// the level of detail and the brightness passed only to a player mode that
// declares graphics-detail.
void test_video_options() {
    const std::string_view game_video[] = {
        "display.resolution", "display.refresh",     "graphics.antialiasing",
        "graphics.hdri",      "graphics.brightness", "graphics.detail"};
    for (const auto id : game_video) {
        const auto* option = find_option(id);
        expect(option != nullptr && option->section == Section::graphics,
               "every video setting of the game in the graphics section");
    }
    const auto* detail = find_option("graphics.detail");
    const auto* brightness = find_option("graphics.brightness");
    const auto* refresh = find_option("display.refresh");
    if (!detail || !brightness || !refresh)
        return;
    OptionValues values;
    expect(values.value(*find_option("graphics.antialiasing")) == "maximum" &&
               values.value(*find_option("graphics.hdri")) == "on" &&
               values.value(*detail) == "high" &&
               values.value(*find_option("display.resolution")) == "desktop" &&
               values.value(*refresh) == "screen" &&
               values.value(*find_option("display.frame_cap")) == "refresh" &&
               values.value(*brightness) == "profile",
           "the maximum by default, the saved game's brightness");
    expect(refresh->information && !refresh->launcher_preference,
           "the refresh rate is a line of information");
    Capabilities older;
    older.names = {"play", "graphics-settings", "display-resolution",
                   "frame-cap-choice", "game-language"};
    const auto greyed = option_state(*detail, Target::retail_166a, older);
    bool older_passed = false;
    for (const auto& option : resolve_for(Target::retail_166a, values, older))
        older_passed = older_passed || option.id == "graphics.detail" ||
                       option.id == "graphics.brightness" ||
                       option.id == "display.refresh";
    expect(!greyed.enabled &&
               greyed.reason.fr.find("prochaine version du mode joueur") !=
                   std::string_view::npos &&
               !option_state(*brightness, Target::retail_166a, older).enabled &&
               !older_passed,
           "an older player mode never receives them");
    Capabilities current = older;
    current.names.push_back("graphics-detail");
    {
        auto capable = current;
        auto enabled = values;
        auto active = [&](const auto& caps) {
            const auto list = resolve_for(Target::retail_166a, enabled, caps);
            for (const auto& item : list)
                if (item.id == "display.direct")
                    return item.value == "on";
            return false;
        };
        auto trial = current;
        trial.names.push_back("native-client");
        const auto text = [&](const auto& caps) {
            const auto resolved =
                resolve_for(Target::retail_166a, enabled, caps);
            return write_target_options(Target::retail_166a, resolved);
        };
        const auto ordinary = text(current);
        expect(text(trial) == ordinary &&
                   enabled.set("gameplay.native", "on") &&
                   text(current) == ordinary,
               "native trial requires opt-in and capability");
        const auto selected = resolve_for(Target::retail_166a, enabled, trial);
        expect(selected.size() == 1 &&
                   selected.front().id == "gameplay.native" &&
                   selected.front().value == "on",
               "native trial alone");
        expect(enabled.set("gameplay.native", "off") && text(trial) == ordinary,
               "retail options unchanged");
        capable.names.push_back("direct-cache");
        expect(!active(capable), "direct disabled by default");
        expect(enabled.set("display.direct", "on") && !active(older) &&
                   active(capable),
               "direct requires compatible player and opt-in");
    }
    std::map<std::string, std::string, std::less<>> passed;
    for (const auto& option : resolve_for(Target::retail_166a, values, current))
        passed.emplace(option.id, option.value);
    expect(passed["graphics.detail"] == "high" &&
               passed["graphics.brightness"] == "profile" &&
               passed["graphics.antialiasing"] == "maximum" &&
               passed["graphics.hdri"] == "on" &&
               !passed.contains("display.refresh"),
           "the level of detail and the brightness passed, the refresh "
           "rate never");
    expect(values.set("graphics.detail", "low") &&
               values.set("graphics.brightness", "10") &&
               values.set("graphics.brightness", "0") &&
               !values.set("graphics.brightness", "11") &&
               !values.set("graphics.detail", "ultra"),
           "the player can lower them, never beyond the game's range");
    values.set("graphics.preset", "game-defaults");
    bool preset_passed = false;
    for (const auto& option : resolve_for(Target::retail_166a, values, current))
        preset_passed = preset_passed || option.id == "graphics.detail" ||
                        option.id == "graphics.brightness";
    expect(
        !option_state(*detail, Target::retail_166a, current, values).enabled &&
            !option_state(*brightness, Target::retail_166a, current, values)
                 .enabled &&
            !preset_passed,
        "under the game's settings, detail and brightness greyed");
}

// Texture filtering at its best by default, never sent to a player mode
// that does not know it, left to the game under its own preset.
void test_texture_filter() {
    const auto* filter = find_option("graphics.anisotropy");
    expect(filter != nullptr && filter->section == Section::graphics,
           "ui: texture filtering in the graphics section");
    if (!filter)
        return;
    OptionValues values;
    Capabilities older, current;
    older.names = {"play", "graphics-settings", "graphics-detail"};
    current.names = older.names;
    current.names.push_back("texture-filter");
    const auto passed = [&](const Capabilities& player) -> std::string {
        for (const auto& option :
             resolve_for(Target::retail_166a, values, player))
            if (option.id == "graphics.anisotropy")
                return option.value;
        return {};
    };
    expect(passed(older).empty() && passed(current) == "16",
           "ui: 16x by default, for the player modes that know it");
    expect(values.set("graphics.anisotropy", "off") &&
               passed(current) == "off" &&
               !values.set("graphics.anisotropy", "32"),
           "ui: the player can keep the game's filter");
    values.set("graphics.preset", "game-defaults");
    expect(passed(current).empty(), "ui: nothing under the game's settings");
}

// The view distance stays the game's own unless the player asks.
void test_view_distance() {
    OptionValues values;
    Capabilities older, current;
    older.names = {"play", "graphics-settings", "graphics-detail"};
    current.names = older.names;
    current.names.push_back("view-distance");
    const auto passed = [&](const Capabilities& player) -> std::string {
        for (const auto& option :
             resolve_for(Target::retail_166a, values, player))
            if (option.id == "graphics.view_distance")
                return option.value;
        return {};
    };
    expect(passed(current) == "off", "view distance: the game's own by default");
    expect(values.set("graphics.view_distance", "2") &&
               passed(current) == "2" && passed(older).empty() &&
               !values.set("graphics.view_distance", "4"),
           "view distance: told only to the player modes that know it");
    values.set("graphics.preset", "game-defaults");
    expect(passed(current).empty(), "view distance: nothing under the game's settings");
}

void test_system_preferences() {
    expect(game_code_of("fr-BE") == "fr" && game_code_of("en-US") == "us" &&
               game_code_of("de-DE") == "ge" && game_code_of("es-ES") == "sp" &&
               game_code_of("zh-Hant-TW") == "ch" &&
               game_code_of("pt-BR").empty(),
           "system: game codes of the user's languages");
    const std::vector<std::string> copy = {"fr", "us", "ge", "it",
                                           "sp", "ja", "ko", "ch"};
    const std::vector<std::string> belgian = {"fr-BE"};
    expect(default_game_language(belgian, "en-US", copy) == "fr",
           "system: Windows in English, applications in French: French");
    const std::vector<std::string> american = {"en-US"};
    expect(default_game_language(american, "en-US", copy) == "us",
           "system: United States: English");
    const std::vector<std::string> german = {"de-DE"};
    expect(default_game_language(german, "de-DE", copy) == "ge",
           "system: Germany: German");
    const std::vector<std::string> brazil = {"pt-BR"};
    expect(default_game_language(brazil, "de-DE", copy) == "ge",
           "system: a language without bank gives the display language");
    expect(default_game_language(brazil, "en-US", copy) == "us",
           "system: English displayed, English");
    const std::vector<std::string> no_english = {"ge", "it"};
    expect(default_game_language(brazil, "pt-BR", no_english) == "ge",
           "system: without English, the copy's first language");
    // The modes of a screen measured on a test computer: virtual
    // resolutions and other refresh rates are not offered.
    const ScreenMode desktop{2560, 1440, 160};
    const ScreenMode listed[] = {{3840, 2160, 160}, {3200, 1800, 160},
                                 {2560, 1440, 160}, {2560, 1440, 60},
                                 {1920, 1080, 160}, {1920, 1080, 60},
                                 {1128, 634, 160},  {1920, 1080, 159},
                                 {800, 600, 120},   {512, 384, 160}};
    const auto usable = usable_modes(listed, desktop);
    expect(usable.size() == 3 && usable[0] == ScreenMode{2560, 1440, 160} &&
               usable[1] == ScreenMode{1920, 1080, 160} &&
               usable[2] == ScreenMode{1128, 634, 160},
           "system: real modes of the screen at its refresh, largest first");
    expect(usable_modes({}, desktop).empty(), "system: no mode listed");
    expect(screen_size_of(desktop, usable) == ScreenMode{2560, 1440, 160},
           "system: the screen's size is the desktop's");
    // Three 4K screens as one desktop, and an 8K screen beyond: the size
    // passed stays within 7680 x 4320.
    const ScreenMode spanning{11520, 2160, 60};
    const ScreenMode spanning_listed[] = {{11520, 2160, 60},
                                          {7680, 1440, 60},
                                          {5760, 1080, 60},
                                          {3840, 2160, 60}};
    const auto spanning_usable = usable_modes(spanning_listed, spanning);
    expect(spanning_usable.size() == 3 &&
               screen_size_of(spanning, spanning_usable) ==
                   ScreenMode{7680, 1440, 60},
           "system: beyond 7680 x 4320, the largest admitted mode");
    expect(!screen_size_of(ScreenMode{15360, 8640, 60}, {}).has_value() &&
               admitted_size(640, 480) && admitted_size(7680, 4320) &&
               !admitted_size(639, 480) && !admitted_size(7680, 4321),
           "system: the sizes the player mode accepts");
}

void test_navigation() {
    OptionValues values;
    // The player mode is installed in this test: game options are active.
    Capabilities none;
    none.names.push_back("play");
    UiState state;
    state.play_available = true;
    expect(rows_of(state).size() == 2 &&
               rows_of(state)[0].kind == RowKind::play,
           "ui: home shows Play first");
    expect(handle_input(state, Input::activate, values, none).kind ==
               EffectKind::play,
           "ui: A on Play plays");
    expect(handle_input(state, Input::play, values, none).kind ==
               EffectKind::play,
           "ui: Start plays from anywhere");
    state.play_available = false;
    expect(handle_input(state, Input::activate, values, none).kind ==
               EffectKind::none,
           "ui: greyed Play does nothing");
    handle_input(state, Input::next_page, values, none);
    expect(state.page == Page::graphics && state.focus == 0, "ui: next page");
    handle_input(state, Input::down, values, none);
    expect(state.focus == 1, "ui: down moves the focus");
    const auto changed = handle_input(state, Input::right, values, none);
    expect(changed.kind == EffectKind::option_changed &&
               changed.option_id == "display.mode" &&
               changed.value == "windowed",
           "ui: right changes the option");
    handle_input(state, Input::left, values, none);
    // The arrows beside a value never leave the row.
    expect(step_option(state, -1, values, none).kind == EffectKind::none &&
               !state.rail_focus && state.focus == 1,
           "ui: arrow before the first choice stays on the row");
    const auto stepped = step_option(state, 1, values, none);
    expect(stepped.kind == EffectKind::option_changed &&
               stepped.value == "windowed",
           "ui: arrow changes the focused option");
    handle_input(state, Input::left, values, none);
    const auto at_start = handle_input(state, Input::left, values, none);
    expect(at_start.kind == EffectKind::none && state.rail_focus,
           "ui: left past the first choice goes to the page list");
    handle_input(state, Input::down, values, none);
    expect(state.page == Page::gameplay && state.rail_focus,
           "ui: down on the page list changes page");
    handle_input(state, Input::activate, values, none);
    expect(!state.rail_focus && state.focus == 0, "ui: back into the rows");
    // Greyed option: focusable for its reason, never changed.
    state.page = Page::graphics;
    // display.hdr_output, after the game's video settings.
    const auto graphics_rows = rows_of(state);
    state.focus = 0;
    while (state.focus + 1 < graphics_rows.size() &&
           (graphics_rows[state.focus].option == nullptr ||
            graphics_rows[state.focus].option->id != "display.hdr_output"))
        ++state.focus;
    const auto row = rows_of(state)[state.focus];
    expect(row.option != nullptr && row.option->id == "display.hdr_output",
           "ui: HDR row");
    expect(handle_input(state, Input::right, values, none).kind ==
               EffectKind::none,
           "ui: greyed option not changed");
    // Game options are greyed while the game runs; preferences are not.
    state.game_running = true;
    state.focus = 1;
    expect(handle_input(state, Input::right, values, none).kind ==
               EffectKind::none,
           "ui: game option frozen while playing");
    state.page = Page::preferences;
    state.focus = 0;
    expect(handle_input(state, Input::right, values, none).kind ==
               EffectKind::option_changed,
           "ui: preference changes while playing");
    state.page = Page::home;
    state.focus = 0;
    state.play_available = true;
    expect(handle_input(state, Input::activate, values, none).kind ==
               EffectKind::none,
           "ui: no second game while one runs");
    for (std::size_t i = 0; i < std::size(kPages) * 2; ++i)
        handle_input(state, Input::previous_page, values, none);
    expect(state.page == Page::home, "ui: pages wrap around");
}

// The playtester's report: last row of the preferences, also while
// the game runs; its label then says what became of it.
void test_report_row() {
    OptionValues values;
    UiState state;
    state.page = Page::preferences;
    state.game_running = true;
    auto rows = rows_of(state);
    expect(rows.size() > 1 && rows.back().kind == RowKind::test_report &&
               rows.back().enabled &&
               rows[rows.size() - 2].kind == RowKind::open_logs,
           "ui: test report row last on the preferences page");
    state.focus = rows.size() - 1;
    expect(handle_input(state, Input::activate, values, {}).kind ==
               EffectKind::make_test_report,
           "ui: the test report row asks for the report");
    state.test_report = {"Rapport créé", "Report created"};
    expect(rows_of(state).back().label.en == "Report created",
           "ui: the test report row says what became of it");
}

// The wheel page: nothing to set up without a device, then the
// assistant with its three buttons side by side.
void test_wheel_page() {
    OptionValues values;
    UiState state;
    state.page = Page::wheel;
    const auto press = [&](Input input) {
        return handle_input(state, input, values, {}).kind;
    };
    expect(rows_of(state).size() == 1 &&
               rows_of(state)[0].kind == RowKind::text &&
               press(Input::activate) == EffectKind::none,
           "ui: no wheel, no setup");
    state.wheel_devices = {"Wheel"};
    expect(press(Input::activate) == EffectKind::start_wheel,
           "ui: a wheel can be set up");
    state.game_running = true;
    expect(press(Input::activate) == EffectKind::none,
           "ui: no setup while the game runs");
    state.game_running = false;
    state.wheel_running = true;
    expect(rows_of(state).size() == 3 &&
               press(Input::activate) == EffectKind::none,
           "ui: a needed step is not skipped");
    state.wheel_can_skip = true;
    expect(press(Input::activate) == EffectKind::skip_wheel,
           "ui: another one is");
    press(Input::right);
    expect(press(Input::activate) == EffectKind::none,
           "ui: nothing before the first step");
    state.wheel_can_back = true;
    expect(press(Input::activate) == EffectKind::back_wheel,
           "ui: the step before");
    press(Input::left);
    press(Input::right);
    press(Input::right);
    press(Input::right);
    expect(state.focus == 2 && press(Input::activate) == EffectKind::stop_wheel,
           "ui: the assistant stops");
    expect(press(Input::back) == EffectKind::stop_wheel && !state.rail_focus,
           "ui: back closes the assistant first");
    press(Input::next_page);
    expect(!state.wheel_running, "ui: another page closes the assistant");
    state.page = Page::wheel;
    state.wheel_ready = true;
    state.wheel_force = 30;
    state.focus = 0;
    press(Input::right);
    expect(state.focus == 1 &&
               press(Input::activate) == EffectKind::force_wheel &&
               state.wheel_force == 45,
           "ui: the forces, one step up");
    state.wheel_force = 100;
    expect(press(Input::activate) == EffectKind::force_wheel &&
               state.wheel_force == 0,
           "ui: after the whole strength, none");
    state.focus = 2;
    expect(rows_of(state).size() == 3 &&
               press(Input::activate) == EffectKind::forget_wheel &&
               state.focus == 0,
           "ui: the setup can be forgotten");
}

// The games page: a list, then one game with its four buttons and
// its log, scrolled without leaving the lines there are.
void test_games_page() {
    OptionValues values;
    UiState state;
    state.page = Page::games;
    const auto press = [&](Input input) {
        return handle_input(state, input, values, {}).kind;
    };
    expect(rows_of(state).size() == 1 &&
               rows_of(state)[0].kind == RowKind::text,
           "ui: no game played yet");
    state.games = {{"a", "a"}, {"b", "b"}, {"c", "c"}};
    press(Input::down);
    expect(press(Input::activate) == EffectKind::open_game && state.game == 1 &&
               state.game_open && rows_of(state).size() == 5 &&
               state.focus == 4,
           "ui: a game opens on its log");
    state.log_lines = 100;
    state.log_visible = 20;
    state.log_top = 100;
    press(Input::down);
    expect(state.log_top == 80, "ui: the log stops at its last lines");
    press(Input::up);
    expect(state.log_top == 77 && state.focus == 4, "ui: the log scrolls");
    press(Input::scroll_up);
    expect(state.log_top == 58, "ui: the log scrolls by a screen");
    for (int i = 0; i < 40; ++i)
        press(Input::up);
    expect(state.log_top == 0 && state.focus == 0,
           "ui: above the log, its buttons");
    press(Input::right);
    expect(press(Input::activate) == EffectKind::filter_log &&
               state.trouble_only,
           "ui: the trouble only");
    press(Input::right);
    expect(press(Input::activate) == EffectKind::share_game,
           "ui: the file of this game");
    press(Input::right);
    expect(press(Input::activate) == EffectKind::open_game_folder,
           "ui: the folder of this game");
    press(Input::right);
    expect(state.focus == 3, "ui: no button after the last one");
    press(Input::back);
    expect(!state.game_open && state.focus == 1 && !state.rail_focus,
           "ui: back to the game in the list");
    press(Input::activate);
    press(Input::next_page);
    expect(state.page == Page::preferences && !state.game_open,
           "ui: another page closes the game");
}

// The game folder on the gameplay page: its row says the folder or
// why there is none, and asks for it; never while the game runs.
void test_game_folder_row() {
    OptionValues values;
    UiState state;
    state.page = Page::gameplay;
    const auto without = rows_of(state);
    expect(std::none_of(
               without.begin(), without.end(),
               [](const Row& row) { return row.kind == RowKind::game_folder; }),
           "ui: no game folder row before the search");
    state.game_folder = {"Dossier du jeu introuvable : le choisir",
                         "Game folder not found: choose it"};
    const auto rows = rows_of(state);
    expect(!rows.empty() && rows.back().kind == RowKind::game_folder &&
               rows.back().enabled,
           "ui: game folder row last on the gameplay page");
    state.focus = rows.size() - 1;
    expect(handle_input(state, Input::activate, values, {}).kind ==
               EffectKind::choose_game_folder,
           "ui: the game folder row asks for the folder");
    state.game_running = true;
    expect(!rows_of(state).back().enabled &&
               handle_input(state, Input::activate, values, {}).kind ==
                   EffectKind::none,
           "ui: game folder unchanged while the game runs");
    state.game_running = false;
    state.page = Page::graphics;
    const auto graphics = rows_of(state);
    expect(std::none_of(
               graphics.begin(), graphics.end(),
               [](const Row& row) { return row.kind == RowKind::game_folder; }),
           "ui: game folder on the gameplay page only");
}

void test_update_lines() {
    UiState state;
    state.language = Language::french;
    state.update.installed = "0.1.0";
    state.update.available = "0.2.0";
    state.update.phase = UpdatePhase::up_to_date;
    expect(update_line(state) == "Version 0.1.0, à jour", "update: up to date");
    state.update.phase = UpdatePhase::downloading;
    state.update.done_bytes = 50;
    state.update.total_bytes = 200;
    expect(update_line(state) == "Téléchargement de la version 0.2.0 : 25 %",
           "update: download progress");
    state.language = Language::english;
    state.update.phase = UpdatePhase::refused;
    expect(update_line(state) ==
               "Update refused by verification: version 0.1.0 kept",
           "update: refusal keeps the version");
    state.update.phase = UpdatePhase::rolled_back;
    state.update.available = "0.3.0";
    expect(update_line(state) ==
               "Update 0.3.0 did not start: version 0.1.0 restored",
           "update: rollback explained");
    state.language = Language::french;
    expect(update_line(state) ==
               "La mise à jour 0.3.0 n'a pas démarré : version 0.1.0 rétablie",
           "update: rollback explained in French");
    state.language = Language::english;
    state.update.available = "0.2.0";
    state.update.phase = UpdatePhase::available;
    expect(rows_of(state)[1].label.en == std::string_view("Update"),
           "update: row offers the update");
    OptionValues values;
    state.focus = 1;
    expect(handle_input(state, Input::activate, values, {}).kind ==
               EffectKind::apply_update,
           "update: A applies it");
    state.update.phase = UpdatePhase::downloading;
    expect(play_label(state).en == std::string_view("Play"),
           "update: a greyed Play does not promise to play");
    expect(!rows_of(state)[1].enabled &&
               rows_of(state)[1].label.en ==
                   std::string_view("Update in progress") &&
               handle_input(state, Input::activate, values, {}).kind ==
                   EffectKind::none,
           "update: the update row waits during a download");
    state.play_available = true;
    expect(play_label(state).en == std::string_view("Updating, then playing"),
           "update: Play waits for the update");
    // During a game, no update is looked for or applied from the window.
    state.update.phase = UpdatePhase::available;
    state.game_running = true;
    expect(!rows_of(state)[1].enabled &&
               rows_of(state)[1].label.en ==
                   std::string_view("Updates after the game") &&
               handle_input(state, Input::activate, values, {}).kind ==
                   EffectKind::none,
           "update: nothing during a game");
    state.game_running = false;
}

void test_prepare() {
    UiState state;
    state.prepare_needed = true;
    state.play_available = true;
    expect(play_label(state).fr == std::string_view("Préparer le jeu"),
           "prepare: Play prepares the game first");
    OptionValues values;
    expect(handle_input(state, Input::activate, values, {}).kind ==
               EffectKind::play,
           "prepare: A on the button starts the preparation");
    state.preparing = true;
    state.play_available = false;
    expect(play_label(state).en == std::string_view("Preparing the game"),
           "prepare: shown while the player mode prepares");
}

void test_gates() {
    expect(play_gate(true, "", "") == PlayGate::play, "gate: playable");
    expect(play_gate(false, "player-refused", "not-installed") ==
               PlayGate::prepare,
           "gate: not prepared yet, Play prepares");
    expect(play_gate(false, "player-refused", "copy-damaged") ==
                   PlayGate::repair &&
               play_gate(false, "player-refused", "copy-inventory") ==
                   PlayGate::repair,
           "gate: a copy to make again, Play makes it again");
    expect(play_gate(false, "player-refused", "root-shared") ==
               PlayGate::refused,
           "gate: any other refusal keeps the player's reason");
    expect(play_gate(false, "player-missing", "") == PlayGate::no_player &&
               play_gate(false, "player-without-play", "") ==
                   PlayGate::without_play,
           "gate: no player, or a player without play");
    expect(play_gate(false, "player-busy", "busy") == PlayGate::retry &&
               play_gate(false, "player-timeout", "") == PlayGate::retry,
           "gate: busy or silent, asked again");
    expect(prepare_end("ok") == PrepareEnd::check_again,
           "prepare end: prepared, the player is asked again");
    // The player answers "cancelled" when its progress window is closed;
    // Play must offer the preparation again.
    expect(prepare_end("cancelled") == PrepareEnd::offer_again,
           "prepare end: cancelled in the player's window, offered again");
    expect(prepare_end("refused") == PrepareEnd::failed &&
               prepare_end("error") == PrepareEnd::failed,
           "prepare end: anything else failed");
}

void test_sessions() {
    expect(session_text("ok", "played").en ==
               std::string_view("Last session: ended normally."),
           "session: normal end");
    expect(
        session_text("refused", "startup-failed").fr ==
            std::string_view("Dernière session : le jeu n'a pas pu démarrer."),
        "session: failed start");
    expect(
        session_text("alarm", "originals-changed").en.find("original saves") !=
            std::string_view::npos,
        "session: original saves changed");
    expect(session_text("error", "unexpected").en ==
               std::string_view("Last session: interrupted."),
           "session: anything else is an interruption");
    // The line under Play: the player's own words for a refusal, and the
    // folder of the session for an unusual end.
    const auto refused =
        session_line("refused", "dll-refused", "La DLL est refusée.",
                     "D:\\ProjetOahu\\joueur\\sessions\\s1");
    expect(refused.fr == "Dernière session refusée : La DLL est refusée. "
                         "Dossier : D:\\ProjetOahu\\joueur\\sessions\\s1" &&
               refused.en == "Last session refused. A required library was "
                             "rejected. (dll-refused) Folder: "
                             "D:\\ProjetOahu\\joueur\\sessions\\s1",
           "session: a refusal gives the player's reason and the folder");
    expect(session_line("refused", "dll-refused", "", "").fr ==
               "Dernière session refusée (dll-refused).",
           "session: a refusal without words gives its code");
    expect(player_refusal_en("") == "Check the launcher logs for details.",
           "empty refusal: no empty parentheses");
    expect(session_line("refused", "new-code", "Motif", "").en ==
               "Last session refused. Check the launcher logs for details. "
               "(new-code)",
           "unknown refusal: keep the code without guessing");
    expect(session_line("refused", "no-launcher-report", "", "").en ==
                   "Last session: stopped without a record." &&
               session_line("refused", "startup-failed", "", "").en ==
                   "Last session: the game could not start.",
           "fixed session messages still take precedence");
    expect(player_refusal_en("player-missing") ==
               "The player app is missing. (player-missing)",
           "player refusal: player-missing");
    expect(player_refusal_en("player-not-started") ==
               "The player app could not start. (player-not-started)",
           "player refusal: player-not-started");
    expect(player_refusal_en("player-no-report") ==
               "The player app sent no report. (player-no-report)",
           "player refusal: player-no-report");
    expect(player_refusal_en("dll-refused") ==
               "A required library was rejected. (dll-refused)",
           "player refusal: dll-refused");
    expect(player_refusal_en("game-not-found") ==
               "The game folder was not found. (game-not-found)",
           "player refusal: game-not-found");
    expect(player_refusal_en("game-not-supported") ==
               "The game program is not the original 1.66 A one. A repack or a "
               "mod pack changes it, even if the menu shows 1.66 A. "
               "(game-not-supported)",
           "player refusal: game-not-supported");
    expect(player_refusal_en("game-not-local") ==
               "The game folder is on a network or behind a link. "
               "(game-not-local)",
           "player refusal: game-not-local");
    expect(player_refusal_en("game-has-links") ==
               "The game folder contains links. (game-has-links)",
           "player refusal: game-has-links");
    expect(player_refusal_en("game-running") ==
               "Close the game and try again. (game-running)",
           "player refusal: game-running");
    expect(player_refusal_en("already-running") ==
               "The preview is already running. (already-running)",
           "player refusal: already-running");
    expect(player_refusal_en("not-enough-space") ==
               "Free up space on the installation drive. (not-enough-space)",
           "player refusal: not-enough-space");
    expect(player_refusal_en("not-installed") ==
               "The preview is not installed here. (not-installed)",
           "player refusal: not-installed");
    expect(player_refusal_en("copy-damaged") ==
               "The game copy needs repair. (copy-damaged)",
           "player refusal: copy-damaged");
    expect(player_refusal_en("copy-inventory") ==
               "The game copy could not be verified. (copy-inventory)",
           "player refusal: copy-inventory");
    expect(player_refusal_en("program-damaged") ==
               "The program files failed verification. (program-damaged)",
           "player refusal: program-damaged");
    expect(player_refusal_en("program-missing") ==
               "Required program files are missing. (program-missing)",
           "player refusal: program-missing");
    expect(player_refusal_en("version-mismatch") ==
               "The installed versions do not match. (version-mismatch)",
           "player refusal: version-mismatch");
    expect(
        player_refusal_en("options-refused") ==
            "Update the preview or choose another language. (options-refused)",
        "player refusal: options-refused");
    expect(player_refusal_en("profile-has-links") ==
               "The profile contains links. (profile-has-links)",
           "player refusal: profile-has-links");
    expect(player_refusal_en("documents-not-local") ==
               "The Documents folder is on a network or behind a link. "
               "(documents-not-local)",
           "player refusal: documents-not-local");
    expect(player_refusal_en("root-not-private") ==
               "The installation folder is not private. (root-not-private)",
           "player refusal: root-not-private");
    expect(player_refusal_en("root-refused") ==
               "The installation folder was rejected. (root-refused)",
           "player refusal: root-refused");
    expect(player_refusal_en("trial-refused") ==
               "Check the launcher logs before retrying. (trial-refused)",
           "player refusal: trial-refused");
    expect(player_refusal_en("no-root") ==
               "About 8 GB free on a local drive is needed. (no-root)",
           "player refusal: no-root");
    expect(player_refusal_en("busy") == "Another preview operation is running. "
                                        "Try again when it ends. (busy)",
           "player refusal: busy");
    expect(player_refusal_en("record-root-mismatch") ==
               "The preview folder was moved. Put it back where it was. "
               "(record-root-mismatch)",
           "player refusal: record-root-mismatch");
    expect(player_refusal_en("record-invalid") ==
               "Uninstall the preview, keeping your progress, then reinstall "
               "it. (record-invalid)",
           "player refusal: record-invalid");
    const auto alarm = session_line("alarm", "originals-changed", "Alarme.",
                                    "D:\\ProjetOahu\\joueur\\sessions\\s2");
    expect(alarm.fr.find("sauvegardes d'origine") != std::string::npos &&
               alarm.fr.ends_with(
                   "Dossier : D:\\ProjetOahu\\joueur\\sessions\\s2"),
           "session: the alarm names the folder that keeps the record");
    expect(session_line("ok", "played", "", "D:\\ProjetOahu\\x").en ==
               "Last session: ended normally.",
           "session: a normal end names no folder");
    expect(session_line("refused", "startup-failed", "Échec.", "").fr ==
               "Dernière session : le jeu n'a pas pu démarrer.",
           "session: a failed start keeps its own line");
    Capabilities playable;
    playable.names.push_back("play");
    expect(option_state(*find_option("launcher.close_on_play"),
                        Target::retail_166a, playable)
                   .enabled &&
               !option_state(*find_option("launcher.play_on_open"),
                             Target::retail_166a, playable)
                    .enabled,
           "session: close on play works with Play, play on start is coming");
    // The Discord status: on by default, offered only by a build
    // that has its Discord application, whatever the target.
    const auto* discord = find_option("launcher.discord_status");
    Capabilities with_discord;
    with_discord.names.push_back("launcher-discord");
    expect(
        discord != nullptr && discord->launcher_preference &&
            discord->default_value == "on" &&
            !option_state(*discord, Target::retail_166a, playable).enabled &&
            option_state(*discord, Target::retail_166a, with_discord).enabled &&
            option_state(*discord, Target::native_x64, with_discord).enabled,
        "session: Discord status with the build's application only");
    expect(option_state(*discord, Target::retail_166a, playable).reason.fr ==
               std::string_view("Arrive avec une prochaine version du "
                                "lanceur."),
           "session: Discord status greyed with its reason");
}

void test_uninstall_page() {
    UiState state;
    state.page = Page::uninstall;
    state.uninstall = UninstallPhase::confirm;
    OptionValues values;
    auto rows = rows_of(state);
    expect(rows.size() == 4 && rows[0].kind == RowKind::text &&
               rows[1].kind == RowKind::purge_progress &&
               rows[2].kind == RowKind::uninstall &&
               rows[3].kind == RowKind::close,
           "uninstall: what goes, the progress, confirm, cancel");
    expect(!state.purge_progress &&
               rows[1].label.en.find("kept") != std::string_view::npos,
           "uninstall: the progress is kept by default");
    expect(handle_input(state, Input::next_page, values, {}).kind ==
                   EffectKind::none &&
               state.page == Page::uninstall &&
               handle_input(state, Input::play, values, {}).kind ==
                   EffectKind::none,
           "uninstall: no other page and no Play from its page");
    state.focus = 1;
    handle_input(state, Input::activate, values, {});
    expect(state.purge_progress && rows_of(state)[1].label.en.find("removed") !=
                                       std::string_view::npos,
           "uninstall: the progress removed only when selected");
    state.focus = 2;
    expect(handle_input(state, Input::activate, values, {}).kind ==
               EffectKind::uninstall,
           "uninstall: confirmed");
    state.uninstall = UninstallPhase::running;
    expect(rows_of(state).size() == 1 &&
               handle_input(state, Input::back, values, {}).kind ==
                   EffectKind::none,
           "uninstall: no leaving during the removal");
    state.uninstall = UninstallPhase::done;
    state.focus = 1;
    expect(handle_input(state, Input::activate, values, {}).kind ==
               EffectKind::quit,
           "uninstall: closed once done");
    expect(page_title(Page::uninstall).fr == std::string_view("Désinstaller"),
           "uninstall: title");
    const auto outcome = [](bool ok, std::string stage, std::string code) {
        UninstallOutcome made;
        made.ok = ok;
        made.stage = std::move(stage);
        made.code = std::move(code);
        return made;
    };
    auto done = outcome(true, "", "");
    done.progress_kept = true;
    const auto kept = uninstall_result_text(done, "C:\\ProjetOahu");
    expect(kept.fr.find("C:\\ProjetOahu\\joueur") != std::string::npos &&
               kept.en.find("kept") != std::string::npos,
           "uninstall: the end page says where the progress stays");
    auto busy = outcome(false, "player", "busy");
    busy.message = "La préversion tourne.";
    const auto refused = uninstall_result_text(busy, "C:\\ProjetOahu");
    expect(refused.fr.find("rien de ce que le lanceur a posé") !=
                   std::string::npos &&
               refused.fr.find("La préversion tourne.") != std::string::npos &&
               refused.en.find("préversion") == std::string::npos,
           "uninstall: a refusal of the player removes nothing of the "
           "launcher's, the player's French words in French only");
    const auto missing = uninstall_result_text(
        outcome(false, "player", "player-missing"), "C:\\ProjetOahu");
    expect(missing.fr.find("ne sait pas retirer") != std::string::npos &&
               missing.fr.find("gardez son dossier joueur") !=
                   std::string::npos &&
               missing.fr.find("Relancez") == std::string::npos,
           "uninstall: a player mode that cannot remove its files says how "
           "to finish by hand, never to run it again");
    // The progress kept is never among what is deleted by hand.
    auto partly = outcome(false, "launcher", "left");
    partly.progress_kept = true;
    partly.left = {"programme.retire-1"};
    const auto left = uninstall_result_text(partly, "C:\\ProjetOahu");
    expect(left.fr.find("programme.retire-1") != std::string::npos &&
               left.fr.find("Gardez le dossier joueur") != std::string::npos &&
               left.fr.find("supprimez le dossier") == std::string::npos,
           "uninstall: what is left is named, the kept profile kept");
    bool dashes = false;
    for (const auto& text :
         {kept, refused, missing, left,
          uninstall_result_text(outcome(false, "busy", "game-running"), "C:"),
          uninstall_result_text(outcome(false, "busy", "launcher-open"), "C:"),
          uninstall_result_text(outcome(false, "busy", "in-use"), "C:"),
          uninstall_result_text(outcome(false, "root", "not-private"), "C:"),
          uninstall_result_text(outcome(false, "root", "not-a-root"), "C:")})
        dashes =
            dashes || contains_em_dash(text.fr) || contains_em_dash(text.en);
    expect(!dashes, "uninstall: no em dash in its texts");
}

void test_language() {
    expect(choose_language("fr", {"en-US"}) == Language::french,
           "language: forced French");
    expect(choose_language("en", {"fr-FR"}) == Language::english,
           "language: forced English");
    expect(choose_language("auto", {"fr-BE", "en-US"}) == Language::french,
           "language: French first among the user's languages");
    expect(choose_language("auto", {"en-GB", "fr-FR"}) == Language::english,
           "language: the first language the launcher knows decides");
    expect(choose_language("auto", {"de-DE", "fr-CH", "en-US"}) ==
               Language::french,
           "language: a language the launcher lacks is passed over");
    expect(choose_language("auto", {"en-US"}) == Language::english,
           "language: English otherwise");
    expect(choose_language("auto", {"fry-NL"}) == Language::english,
           "language: Frisian is not French");
}

std::string file_text(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream),
            std::istreambuf_iterator<char>()};
}

void write_text(const std::filesystem::path& path, std::string_view text) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
}

// The session's options become the last launch's only once its report says
// it ended normally; the next options file counts the
// changes from them.
void test_launch_record() {
    namespace fs = std::filesystem;
    const fs::path root =
        fs::temp_directory_path() /
        ("tdur-launcher-record-" +
         std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ignored;
    fs::create_directories(report_folder(root), ignored);
    Capabilities caps;
    caps.names = {"play", "launch-changes", "graphics-settings"};
    OptionValues values;
    values.set("graphics.antialiasing", "none");
    std::string error;
    const auto changed_list = [&] {
        const auto file =
            write_play_options(root, Target::retail_166a, values, caps, error);
        if (!file)
            return std::string("unwritten");
        const auto text = file_text(*file);
        const auto at = text.find("\"changed\": [");
        return at == std::string::npos
                   ? std::string("absent")
                   : text.substr(at + 12, text.find(']', at) - at - 12);
    };
    // The player's report of a session: result, code and, when given, the
    // options the mod applied; its command is play unless said otherwise.
    const auto session = [&](std::string_view result, std::string_view code,
                             std::string_view applied = "",
                             std::string_view command = "play") {
        const auto file =
            write_play_options(root, Target::retail_166a, values, caps, error);
        const auto report = new_report_path(root, "play");
        const auto retained =
            retained_options(Target::retail_166a, values, caps);
        const bool held =
            file && hold_launched_options(root, Target::retail_166a, *file,
                                          retained, report, error);
        if (!result.empty())
            write_text(report,
                       std::string("{\"command\": \"") + std::string(command) +
                           "\", \"result\": \"" + std::string(result) +
                           "\", \"code\": \"" + std::string(code) + "\"" +
                           (applied.empty() ? std::string()
                                            : ", \"details\": {\"applied\": [" +
                                                  std::string(applied) + "]}") +
                           "}");
        return held ? settle_launched_options(root, Target::retail_166a, true,
                                              error)
                    : LaunchSettled::nothing;
    };
    expect(changed_list().empty(), "record: no last launch, nothing changed");
    {
        // The player may still write its report after the game closed: the
        // options wait until the player is known to have ended.
        const auto file =
            write_play_options(root, Target::retail_166a, values, caps, error);
        const auto report = new_report_path(root, "play");
        const bool held =
            file && hold_launched_options(root, Target::retail_166a, *file, {},
                                          report, error);
        expect(held &&
                   settle_launched_options(root, Target::retail_166a, false,
                                           error) == LaunchSettled::waiting &&
                   settle_launched_options(root, Target::retail_166a, true,
                                           error) == LaunchSettled::dropped,
               "record: without its report, waiting until the player ended");
    }
    expect(session("", "") == LaunchSettled::dropped,
           "record: a session ended without report is not recorded");
    expect(session("refused", "startup-failed") == LaunchSettled::dropped &&
               session("alarm", "originals-changed") ==
                   LaunchSettled::dropped &&
               session("busy", "busy") == LaunchSettled::dropped &&
               session("ok", "check-only") == LaunchSettled::dropped &&
               session("ok", "played", "", "install") == LaunchSettled::dropped,
           "record: refused, alarm, busy, another code or command is not "
           "recorded");
    values.set("graphics.antialiasing", "2x");
    expect(changed_list().empty(),
           "record: still no last launch after sessions that did not end "
           "normally");
    expect(session("ok", "played") == LaunchSettled::recorded,
           "record: a session ended normally is recorded");
    values.set("graphics.antialiasing", "none");
    expect(changed_list() == "\"graphics.antialiasing\"",
           "record: the next launch counts the change from it");
    // The mod applied the lighting only: anti-aliasing keeps its value of
    // the last launch and counts again; a new HDRI value applied does not.
    values.set("graphics.hdri", "off");
    expect(session("ok", "played", "\"graphics.hdri\"") ==
               LaunchSettled::recorded,
           "record: a session that names what it applied is recorded");
    expect(changed_list() == "\"graphics.antialiasing\"",
           "record: an option passed but not applied counts again");
    expect(session("ok", "played",
                   "\"graphics.hdri\", \"graphics.antialiasing\"") ==
                   LaunchSettled::recorded &&
               changed_list().empty(),
           "record: once applied, nothing counts any more");
    // Under the game's settings, anti-aliasing and lighting are retained:
    // passed again under the maximum preset, they count as changed even
    // with the value they had before.
    values.set("graphics.preset", "game-defaults");
    const auto retained = retained_options(Target::retail_166a, values, caps);
    expect(std::find(retained.begin(), retained.end(),
                     "graphics.antialiasing") != retained.end() &&
               std::find(retained.begin(), retained.end(), "graphics.hdri") !=
                   retained.end() &&
               session("ok", "played") == LaunchSettled::recorded,
           "record: a session under the game's settings retains them");
    values.set("graphics.preset", "maximum");
    expect(retained_options(Target::retail_166a, values, caps).empty() &&
               changed_list() == "\"graphics.preset\", "
                                 "\"graphics.antialiasing\", \"graphics.hdri\"",
           "record: retained options count as changed once passed again");
    expect(settle_launched_options(root, Target::retail_166a, true, error) ==
               LaunchSettled::nothing,
           "record: nothing left waiting");
    const auto file =
        write_play_options(root, Target::retail_166a, values, caps, error);
    expect(file && !hold_launched_options(root, Target::retail_166a, *file, {},
                                          root / L"elsewhere.json", error),
           "record: a report outside the reports folder is refused");
    fs::remove_all(root, ignored);
}

// Optional trial page: the trial in place of updates on the home
// page, its stage while it runs, no preference about updates or closing,
// the verdict of the last trial in the trial launcher's words.
void test_trials_model() {
    UiState state;
    state.trials = true;
    state.play_available = true;
    state.trial_welcome = {"Nouvel essai prêt : Demo", "New trial ready: Demo"};
    auto rows = rows_of(state);
    expect(rows.size() == 2 && rows[0].kind == RowKind::play &&
               rows[0].enabled &&
               rows[0].label.fr == std::string_view("Jouer l'essai") &&
               rows[1].kind == RowKind::text &&
               rows[1].label.fr == std::string_view("Nouvel essai prêt : Demo"),
           "trials: Play the trial, then the trial ready, no update row");
    // The verdict of the last trial on a row of its own, even with Play
    // greyed.
    state.play_available = false;
    state.last_session = {"Dernier essai : intactes : oui.", "Last trial."};
    rows = rows_of(state);
    expect(rows.size() == 3 && !rows[0].enabled &&
               rows[1].label.fr ==
                   std::string_view("Dernier essai : intactes : oui.") &&
               rows[2].label.fr == std::string_view("Nouvel essai prêt : Demo"),
           "trials: the verdict stays with Play greyed");
    state.play_available = true;
    state.game_running = true;
    state.trial_stage = {"Lancement du jeu...", "Starting the game..."};
    rows = rows_of(state);
    expect(rows.size() == 3 && !rows[0].enabled &&
               rows[0].label.fr == std::string_view("Essai en cours") &&
               rows[1].label.fr == std::string_view("Lancement du jeu..."),
           "trials: the stage of the trial under way");
    const auto ids_of = [](const UiState& shown) {
        std::set<std::string_view> ids;
        for (const auto& row : rows_of(shown))
            if (row.option != nullptr)
                ids.insert(row.option->id);
        return ids;
    };
    state.page = Page::preferences;
    const auto trials_ids = ids_of(state);
    UiState player;
    player.page = Page::preferences;
    const auto player_ids = ids_of(player);
    expect(!trials_ids.contains("launcher.check_updates") &&
               !trials_ids.contains("launcher.install_updates") &&
               !trials_ids.contains("launcher.close_on_play") &&
               trials_ids.contains("launcher.language") &&
               trials_ids.contains("launcher.discord_status") &&
               player_ids.contains("launcher.check_updates") &&
               player_ids.contains("launcher.close_on_play") &&
               player_ids.contains("launcher.discord_status"),
           "trials: no preference about updates or closing");
    const auto done =
        trial_session_line("ok", "trial-done",
                           "Le jeu s'est fermé normalement. Sauvegardes "
                           "d'origine intactes : oui.");
    expect(done.fr == "Dernier essai : Le jeu s'est fermé normalement. "
                      "Sauvegardes d'origine intactes : oui." &&
               done.en == "Last trial: done, original saves intact.",
           "trials: the verdict of the last trial");
    const auto refused = trial_session_line("refused", "trial-refused",
                                            "un essai est encore en cours");
    expect(refused.fr == "Le dernier essai n'a pas pu démarrer : un essai est "
                         "encore en cours" &&
               refused.en == "The last trial could not start. Check the "
                             "launcher logs before retrying. "
                             "(trial-refused)",
           "trials: a refusal in the trial launcher's words");
}

// The games played: their days, their total, what is refused.
void test_play_history() {
    constexpr std::uint64_t kDay = 86400000ull;
    constexpr std::uint64_t now = 1798146000000ull; // 2026-12-24, 21:00 UTC
    PlayHistory history;
    expect(!history.add({now, 59, "x"}) && history.last() == nullptr,
           "history: under a minute is not a game");
    history.add({now - 8 * kDay, 3600, "Old"});
    history.add({now - kDay, 1800, "Yesterday \"GT\""});
    history.add({now - 3600000, 4500, "Zo\xC3\xA9"});
    const auto days = history.last_days(now, 0);
    expect(days[6] == 4500 && days[5] == 1800 && days[0] == 0 &&
               history.total_seconds == 9900,
           "history: seven days, today last, everything in the total");
    // 21:00 UTC is already the next day three hours further east.
    expect(history.last_days(now, 180)[6] == 0 &&
               history.last_days(now, 180)[5] == 4500 + 1800 &&
               weekday_of(local_day(now, 0)) == 4 &&
               weekday_of(local_day(now, 180)) == 5,
           "history: days follow the computer's clock");
    const auto read = PlayHistory::read(history.write());
    expect(read && read->write() == history.write() &&
               read->games.size() == 3 && read->last()->car == "Zo\xC3\xA9",
           "history: read back as written");
    for (const std::string_view bad :
         {"", "[]", R"({"schema":2,"total_seconds":0,"games":[]})",
          R"({"schema":1,"games":[]})",
          R"({"schema":1,"total_seconds":0,"games":[{"start_ms":1}]})",
          R"({"schema":1,"total_seconds":-1,"games":[]})"})
        expect(!PlayHistory::read(bad), "history: another file is refused");
    PlayHistory many;
    for (std::size_t i = 0; i < kPlayHistoryLimit + 5; ++i)
        many.add({now + i, 60, std::string(200, 'a')});
    const auto text = many.write();
    expect(many.games.size() == kPlayHistoryLimit &&
               many.games.front().start_ms == now + 5 &&
               many.total_seconds == (kPlayHistoryLimit + 5) * 60 &&
               text.size() <= kPlayHistoryBytes && PlayHistory::read(text),
           "history: bounded, and its fullest file is read back");
    expect(duration_text(59) == "0 min" && duration_text(720) == "12 min" &&
               duration_text(3900) == "1 h 05",
           "history: durations");
    expect(day_text(now, now, 0, true) == "aujourd'hui" &&
               day_text(now - kDay, now, 0, true) == "hier" &&
               day_text(now - 3 * kDay, now, 0, false) == "3 days ago",
           "history: days in words");
}

// The presence speaks the user's language, whatever the launcher speaks.
void test_presence_language() {
    using tdur::presence::Language;
    const std::vector<std::string> spanish{"es-ES", "en-US"};
    const std::vector<std::string> dutch{"nl-BE", "de-DE"};
    expect(
        presence_language("fr", spanish) == Language::french &&
            presence_language("auto", spanish) == Language::spanish &&
            presence_language("auto", dutch) == Language::german &&
            presence_language("auto", {}) == Language::english &&
            presence_language("auto", std::vector<std::string>{"RU", "fr"}) ==
                Language::russian,
        "presence: its language");
}

// The project's links are reached without a mouse.
void test_about_links() {
    UiState state;
    state.page = Page::about;
    OptionValues values;
    Capabilities capabilities;
    const auto rows = rows_of(state);
    expect(rows.size() == 3 && rows[1].kind == RowKind::community &&
               rows[2].kind == RowKind::source_code,
           "about: the two links");
    handle_input(state, Input::down, values, capabilities);
    expect(handle_input(state, Input::activate, values, capabilities).kind ==
               EffectKind::open_community,
           "about: the community from a controller");
    handle_input(state, Input::down, values, capabilities);
    expect(handle_input(state, Input::activate, values, capabilities).kind ==
               EffectKind::open_source_code,
           "about: the source code from a controller");
}

LRESULT CALLBACK record_progress(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_APP + 2) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, static_cast<LONG_PTR>(w));
        return 0;
    }
    return DefWindowProcW(hwnd, message, w, l);
}

void test_shader_messages() {
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = record_progress;
    cls.lpszClassName = L"PreparationMessageTest";
    expect(RegisterClassW(&cls) != 0, "register message-only class");
    HWND hwnd = CreateWindowExW(0, cls.lpszClassName, nullptr, 0, 0, 0, 0, 0,
                                HWND_MESSAGE, nullptr, cls.hInstance, nullptr);
    expect(hwnd && PostMessageW(hwnd, WM_APP + 2, 71, 0), "queue notification");
    expect(pump_preparation_messages() &&
               GetWindowLongPtrW(hwnd, GWLP_USERDATA) == 71,
           "dispatch owner messages while preparing");
    PostQuitMessage(27);
    MSG msg{};
    expect(!pump_preparation_messages() &&
               PeekMessageW(&msg, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE) &&
               msg.wParam == 27,
           "keep quit for outer loop");
    DestroyWindow(hwnd);
    UnregisterClassW(cls.lpszClassName, cls.hInstance);
    // CLI must not enter the UI loop or initialize an apartment, even when
    // called from a thread with a pending quit message.
    PostQuitMessage(31);
    expect(!prepare_direct_renderer({}, nullptr), "CLI rejects missing source");
    expect(PeekMessageW(&msg, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE) &&
               msg.wParam == 31,
           "CLI does not run a dialog loop");
}
} // namespace

int main() {
    test_shader_messages();
    test_table();
    test_defaults_and_states();
    test_values();
    test_resolution();
    test_applied_options();
    test_video_options();
    test_texture_filter();
    test_view_distance();
    test_system_preferences();
    test_report_row();
    test_games_page();
    test_wheel_page();
    test_launch_record();
    test_trials_model();
    test_navigation();
    test_game_folder_row();
    test_update_lines();
    test_prepare();
    test_gates();
    test_sessions();
    test_uninstall_page();
    test_language();
    test_play_history();
    test_presence_language();
    test_about_links();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
