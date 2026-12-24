#pragma once

// Discord status for a game session.
// Show the player's activity and, while
// driving, the car, with the time since the start. Never a profile name, a
// place or money, and no image. The application's name comes from the
// Discord application whose identifier the launcher uses.

#include <cstdint>
#include <string>
#include <string_view>

namespace tdur::presence {

enum class Language { french, english, spanish, italian, german, russian };

// The mode of a game whose state the mod has not published (or not for this
// process): shown as "playing", never guessed.
inline constexpr int kUnknownMode = -1;

// What the mod publishes of the game: the mode of the game, the
// car the player drives and its name as the launcher read it.
struct GameState {
    int mode = 0;
    std::uint32_t car_id = 0;
    std::string car_name;
};

struct Activity {
    std::string details;        // first line: what the player does
    std::string state;          // second line: the car, when shown
    std::uint64_t start_ms = 0; // start of the session, Unix time in ms
    friend bool operator==(const Activity&, const Activity&) = default;
};

// The text of a game mode.
std::string_view mode_text(int mode, Language language);
// The car is named only while driving (modes 1, 5, 8 and 9), where the
// mod's reading is the player's car; elsewhere it may be a car on show.
bool shows_car(int mode);

// The activity of a game state.
Activity activity_for(const GameState& state, Language language,
                      std::uint64_t start_ms);

// The activity as the JSON object Discord takes, empty fields left out;
// texts cut to 128 bytes on a character boundary.
std::string activity_json(const Activity& activity);

// A JSON string with its quotes; a byte that is not valid UTF-8 becomes
// U+FFFD.
std::string json_string(std::string_view text);

} // namespace tdur::presence
