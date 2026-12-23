// Contract tests of what Discord shows of a session: the
// text of each mode in French and English, the car only while driving,
// "playing" before the mod publishes, never an image, texts cut on a
// character boundary, JSON escaping, and nothing about the player.

#include "tdur/presence/activity.hpp"

#include <cstdio>
#include <string>
#include <string_view>

namespace {

using namespace tdur::presence;

int failures = 0;
int checks = 0;

void expect(bool ok, const char* label) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", label);
    }
}

    // Check each row in French and English.
void test_table() {
    struct Row {
        int mode;
        std::string_view fr;
        std::string_view en;
    };
    constexpr Row kRows[] = {
        {1, "Conduite libre", "Free ride"},
        {2, "Sur la carte", "On the map"},
        {4, "En boutique (concession ou location)", "Shopping for a car"},
        {5, "En épreuve", "In a race"},
        {7, "En boutique", "Shopping"},
        {8, "Défi instantané", "Instant challenge"},
        {9, "Essai d'une voiture", "Test drive"},
        {10, "Au garage", "In the garage"},
        {11, "À la maison", "At home"},
        {16, "En boutique", "Shopping"},
        {17, "En boutique", "Shopping"},
        {21, "En boutique", "Shopping"},
        {24, "Dans les menus", "In the menus"},
        {26, "Dans les menus", "In the menus"},
        {18, "Dans les menus", "In the menus"},
        {0, "Dans les menus", "In the menus"},
    };
    bool all = true;
    for (const auto& row : kRows) {
        const bool ok = mode_text(row.mode, Language::french) == row.fr &&
                        mode_text(row.mode, Language::english) == row.en;
        if (!ok)
            std::printf("mode %d differs from the table\n", row.mode);
        all = all && ok;
    }
    expect(all, "table: every row in French and English");
}

void test_modes() {
    expect(mode_text(1, Language::french) == "Conduite libre" &&
               mode_text(1, Language::english) == "Free ride",
           "modes: free ride");
    expect(mode_text(2, Language::french) == "Sur la carte" &&
               mode_text(5, Language::english) == "In a race" &&
               mode_text(8, Language::french) == "Défi instantané" &&
               mode_text(9, Language::english) == "Test drive" &&
               mode_text(10, Language::french) == "Au garage" &&
               mode_text(11, Language::english) == "At home",
           "modes: the table's texts");
    expect(mode_text(4, Language::french) ==
                   "En boutique (concession ou location)" &&
               mode_text(16, Language::english) == "Shopping",
           "modes: shops");
    expect(mode_text(24, Language::french) == "Dans les menus" &&
               mode_text(26, Language::english) == "In the menus" &&
               mode_text(99, Language::french) == "Dans les menus",
           "modes: menus and any unknown mode");
    // Nothing published: playing, never a guessed mode, never the car.
    GameState unpublished;
    unpublished.mode = kUnknownMode;
    unpublished.car_id = 204;
    unpublished.car_name = "SLK 55";
    const auto playing = activity_for(unpublished, Language::french, 1);
    expect(mode_text(kUnknownMode, Language::french) == "En jeu" &&
               mode_text(kUnknownMode, Language::english) == "Playing" &&
               !shows_car(kUnknownMode) && playing.details == "En jeu" &&
               playing.state.empty(),
           "modes: a state not published yet");
}

void test_car() {
    const GameState driving{1, 204, "Mercedes-Benz SLK 55 AMG"};
    const auto shown = activity_for(driving, Language::french, 1000);
    expect(shown.details == "Conduite libre" &&
               shown.state == "Mercedes-Benz SLK 55 AMG" &&
               shown.start_ms == 1000,
           "car: named while driving");
    for (const int mode : {5, 8, 9}) {
        GameState state = driving;
        state.mode = mode;
        expect(!activity_for(state, Language::english, 0).state.empty(),
               "car: named in races, challenges and test drives");
    }
    for (const int mode : {4, 7}) {
        GameState shop = driving;
        shop.mode = mode;
        expect(activity_for(shop, Language::french, 0).state.empty(),
               "car: never named in a shop, where it may be the car on show");
    }
    GameState none = driving;
    none.car_id = 0;
    expect(activity_for(none, Language::french, 0).state.empty(),
           "car: none without its identifier");
}

void test_json() {
    const GameState driving{1, 204, "SLK \"55\""};
    const auto json = activity_json(activity_for(driving, Language::french, 0));
    expect(json == "{\"details\":\"Conduite libre\",\"state\":\"SLK "
                   "\\\"55\\\"\"}",
           "json: escaped texts, no time without a start");
    const auto timed =
        activity_json(activity_for(driving, Language::english, 1763290000000));
    expect(timed.find("\"timestamps\":{\"start\":1763290000000}") !=
               std::string::npos,
           "json: the start in milliseconds");
    // No image: the project has no logo of its own yet.
    for (const auto& text : {json, timed}) {
        expect(text.find("assets") == std::string::npos &&
                   text.find("image") == std::string::npos &&
                   text.find("http") == std::string::npos,
               "json: never an image");
    }
    expect(json_string("a\nb") == "\"a\\u000ab\"",
           "json: control characters escaped");
    expect(json_string("SLK \xFF\xC3") == "\"SLK \xEF\xBF\xBD\xEF\xBF\xBD\"" &&
               json_string("\xE2\x82") == "\"\xEF\xBF\xBD\xEF\xBF\xBD\"" &&
               json_string("\xED\xA0\x80") ==
                   "\"\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\"" &&
               json_string("Défi \xF0\x9F\x8F\x8E") ==
                   "\"Défi \xF0\x9F\x8F\x8E\"",
           "json: invalid UTF-8 replaced, valid sequences kept");
    // A name of 200 bytes, accented: cut on a character boundary.
    std::string longer;
    while (longer.size() < 200)
        longer += "é";
    const GameState wide{1, 1, longer};
    const auto cut = activity_for(wide, Language::french, 0);
    expect(cut.state.size() <= 128 && cut.state.size() % 2 == 0,
           "json: long texts cut on a character boundary");
    for (const auto& text : {json, timed}) {
        expect(text.find("profile") == std::string::npos &&
                   text.find("money") == std::string::npos,
               "json: nothing about the player");
    }
}

} // namespace

int main() {
    test_table();
    test_modes();
    test_car();
    test_json();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
