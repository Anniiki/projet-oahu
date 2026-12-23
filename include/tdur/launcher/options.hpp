#pragma once

// Options of the launcher: the table of
// every option with its default value and its availability per target, the
// player's stored values and the set passed to a target when playing.
//
// Defaults give the best experience without any setting. An option that does
// not work yet on a target is shown greyed with its reason, never as active.

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher {

enum class Target { retail_166a, native_x64, x360_port };
inline constexpr Target kTargets[] = {Target::retail_166a, Target::native_x64,
                                      Target::x360_port};
std::string_view target_id(Target target);

enum class Section { graphics, gameplay, controls, preferences };

enum class Language { french, english };

// Text in both languages of the launcher.
struct Text {
    std::string_view fr;
    std::string_view en;
    std::string_view in(Language language) const {
        return language == Language::french ? fr : en;
    }
};

struct Choice {
    std::string_view value;
    Text label;
};

enum class Availability {
    available,
    // Works with a capability of the installed mod (see Capabilities).
    needs_capability,
    coming,     // planned for this target, not written yet
    impossible, // cannot exist on this target (for example DLSS on D3D9)
    not_applicable,
};

struct TargetRule {
    Availability availability = Availability::coming;
    Text reason;
    // For needs_capability: the capability name reported by the mod.
    std::string_view capability;
};

struct OptionSpec {
    std::string_view id;
    Section section;
    Text label;
    Text help;
    std::span<const Choice> choices;
    std::string_view default_value;
    TargetRule retail;
    TargetRule native;
    TargetRule x360;
    // Launcher preferences do not depend on the target.
    bool launcher_preference = false;
    // A line of information, without choice: never passed to a target.
    bool information = false;
    // Its choices are known at run time (the screen's modes, the languages
    // of the game copy): any short value is kept, the choices offered
    // decide (choices_of).
    bool runtime_choices = false;
    // Without the choices of this computer (no bank found, screen
    // unreadable): the option is greyed with this reason, shows this value
    // and is never passed.
    Text unknown_value;
    Text unknown_reason;
    const TargetRule& rule(Target target) const;
};

std::span<const OptionSpec> option_table();
const OptionSpec* find_option(std::string_view id);

// A choice known at run time, its texts owned here.
struct RuntimeChoice {
    std::string value;
    std::string fr;
    std::string en;
};

// Capabilities reported by the installed player mode for the retail target,
// for example "finish-band" or "button-glyphs", and what the launcher found
// on this computer: the choices it offers for some options (the screen's
// modes, the languages of the game copy), their defaults, and the size of
// the screen that "the screen's resolution" stands for.
struct Capabilities {
    std::vector<std::string> names;
    std::map<std::string, std::vector<RuntimeChoice>, std::less<>> choices;
    std::map<std::string, std::string, std::less<>> defaults;
    std::string screen_size; // "2560x1440", empty when unknown
    bool has(std::string_view name) const;
};

// The choices of an option: those of the table, or for choices known at run
// time those found on this computer, and without them its unknown value
// alone. Views into the option or into capabilities.
std::vector<Choice> choices_of(const OptionSpec& option,
                               const Capabilities& capabilities);

struct OptionState {
    bool enabled = false;
    Text reason; // empty when enabled
};
class OptionValues;
// Whether an option acts on the target: its rule, the capabilities of the
// player mode and, for choices known at run time, whether this computer
// gave them.
OptionState option_state(const OptionSpec& option, Target target,
                         const Capabilities& capabilities);
// The same, with the values chosen: under the preset "game settings", the
// game keeps its own anti-aliasing and lighting.
OptionState option_state(const OptionSpec& option, Target target,
                         const Capabilities& capabilities,
                         const OptionValues& values);

// The player's values, stored in etat\options.json. Unknown members holding
// a short string are kept as they are, so that a version restored after a
// rollback does not erase the settings of a newer one.
class OptionValues {
  public:
    // error is set only when the whole file is unreadable (not a JSON
    // object, no schema 1 values): the caller then keeps the file aside
    // instead of writing over it. A member that is not a short string is
    // ignored and counted.
    static OptionValues read(std::string_view json_text, std::string& error);
    std::string write() const;
    // The stored value when it is one of the option's choices, else the
    // default value.
    std::string_view value(const OptionSpec& option) const;
    // The stored value when it is one of the option's choices, nothing when
    // the player never chose one.
    std::optional<std::string_view> stored(const OptionSpec& option) const;
    bool set(std::string_view id, std::string_view value);
    std::size_t unknown_count() const { return unknown_.size(); }
    std::size_t ignored_count() const { return ignored_; }

  private:
    std::map<std::string, std::string, std::less<>> values_;
    // String values of members this version does not know.
    std::map<std::string, std::string, std::less<>> unknown_;
    std::size_t ignored_ = 0;
};

// The value an option takes: the stored one when it is among the choices
// offered, else the default found on this computer, else the table's.
std::string effective_value(const OptionSpec& option,
                            const OptionValues& values,
                            const Capabilities& capabilities);

// The options passed to a target when playing: only the enabled ones, with
// their value. Launcher preferences and information are never passed; "the
// screen's resolution" is passed as the screen's size, and a size outside
// those of the contract with the player mode never.
struct ResolvedOption {
    std::string_view id;
    std::string value;
};
std::vector<ResolvedOption> resolve_for(Target target,
                                        const OptionValues& values,
                                        const Capabilities& capabilities);
// The options the target could take, their capability declared, that are
// not passed this time (greyed under the preset "game settings", without
// the computer's choices, a size refused): the last launch records them
// empty, so that they count as changed once passed again.
std::vector<std::string_view>
retained_options(Target target, const OptionValues& values,
                 const Capabilities& capabilities);
// The options whose value differs from the one passed at the last launch,
// in the order of options. An option the last launch did not hold at all
// (a capability of the player mode declared since) counts as unchanged: on
// a profile already made, the game keeps what the player chose in it.
std::vector<std::string_view>
changed_since(std::span<const ResolvedOption> options,
              const std::map<std::string, std::string, std::less<>>& last);
// The options file of a session. With changed, it also lists the options
// changed since the last launch: only for a player that declares the
// capability "launch-changes", since an earlier one refuses any member it
// does not know.
std::string write_target_options(Target target,
                                 std::span<const ResolvedOption> options);
std::string write_target_options(Target target,
                                 std::span<const ResolvedOption> options,
                                 std::span<const std::string_view> changed);

} // namespace tdur::launcher
