#pragma once

// What the launcher reads of Windows and of the game copy to choose its
// defaults without any setting: the user's
// preferred languages, the languages of the copy, a screen and its real
// modes. The rules are pure functions; the readings only ask Windows and
// look for files.

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher {

// Windows' preferred languages (the language of applications), most
// preferred first, as BCP 47 tags; the preferred UI languages when they
// cannot be read.
std::vector<std::string> preferred_languages();
// The display language of Windows, as a BCP 47 tag; empty when unknown.
std::string display_language();

// The game's code for a BCP 47 tag (fr fr, en us, de ge, it it, es sp,
// ja ja, ko ko, zh ch); empty for a language the game has no bank for.
std::string game_code_of(std::string_view tag);
// The game codes whose text bank the copy holds
// (Euro\Bnk\DataBase\DB_<CODE>.bnk), in the order of the game's banks.
std::vector<std::string> game_languages_in(const std::filesystem::path& game);
// The default game language: the first preferred language, then the
// display language, that the copy holds; then English when it holds it,
// else its first language.
std::string default_game_language(std::span<const std::string> preferred,
                                  std::string_view display,
                                  std::span<const std::string> available);

struct ScreenMode {
    unsigned width = 0;
    unsigned height = 0;
    unsigned refresh_hz = 0;
    friend bool operator==(const ScreenMode&, const ScreenMode&) = default;
};
struct Screen {
    std::wstring device; // \\.\DISPLAY1
    ScreenMode desktop;
    std::vector<ScreenMode> modes; // every 32-bit mode Windows lists
};
// The screen a window is on (the main screen without a window).
std::optional<Screen> screen_of_window(void* window);

// The sizes the launcher's contract with the player mode allows, from
// 640 x 480 to 7680 x 4320.
inline constexpr unsigned kMinScreenWidth = 640;
inline constexpr unsigned kMinScreenHeight = 480;
inline constexpr unsigned kMaxScreenWidth = 7680;
inline constexpr unsigned kMaxScreenHeight = 4320;
bool admitted_size(unsigned width, unsigned height);
// The modes offered: at the desktop's refresh rate (1 Hz apart at most),
// never larger than the desktop (the driver's virtual resolutions are not
// real), within the sizes admitted, each size once, the largest first.
std::vector<ScreenMode> usable_modes(std::span<const ScreenMode> modes,
                                     const ScreenMode& desktop);
// The size "the screen's resolution" stands for: the desktop when it is
// admitted, else the largest usable mode (a desktop spanning several
// screens, a screen larger than 8K); nothing without one.
std::optional<ScreenMode> screen_size_of(const ScreenMode& desktop,
                                         std::span<const ScreenMode> usable);

} // namespace tdur::launcher
