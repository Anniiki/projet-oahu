#include "tdur/presence/activity.hpp"

#include <format>

namespace tdur::presence {
namespace {

struct ModeText {
    int mode;
    std::string_view fr;
    std::string_view en;
    std::string_view es;
    std::string_view it;
    std::string_view de;
    std::string_view ru;
};

// Current display policy.
constexpr ModeText kModes[] = {
    {1, "Conduite libre", "Free ride", "Carrera libre", "Free ride",
     "Freie Fahrt", "Свободная езда"},
    {2, "Sur la carte", "On the map", "En el mapa", "Sulla mappa",
     "Auf der Karte", "На карте"},
    {4, "En boutique (concession ou location)", "Shopping for a car",
     "Buscando coche", "Cerca un'auto", "Beim Autokauf", "Выбирает машину"},
    {5, "En épreuve", "In a race", "En carrera", "In gara", "Im Rennen",
     "В гонке"},
    {7, "En boutique", "Shopping", "De compras", "In negozio", "Beim Einkaufen",
     "В магазине"},
    {8, "Défi instantané", "Instant challenge", "Reto instantáneo",
     "Sfida immediata", "Sofort-Herausforderung", "Мгновенный вызов"},
    {9, "Essai d'une voiture", "Test drive", "Prueba de coche", "Prova auto",
     "Probefahrt", "Тест-драйв"},
    {10, "Au garage", "In the garage", "En el garaje", "In garage",
     "In der Garage", "В гараже"},
    {11, "À la maison", "At home", "En casa", "A casa", "Zu Hause", "Дома"},
    {16, "En boutique", "Shopping", "De compras", "In negozio",
     "Beim Einkaufen", "В магазине"},
    {17, "En boutique", "Shopping", "De compras", "In negozio",
     "Beim Einkaufen", "В магазине"},
    {21, "En boutique", "Shopping", "De compras", "In negozio",
     "Beim Einkaufen", "В магазине"},
};
constexpr ModeText kMenus{
    0,          "Dans les menus", "In the menus", "En los menús",
    "Nei menu", "In den Menüs",   "В меню"};
constexpr ModeText kPlaying{kUnknownMode, "En jeu",   "Playing", "Jugando",
                            "In gioco",   "Im Spiel", "В игре"};

const ModeText& text_of(int mode) {
    if (mode == kUnknownMode)
        return kPlaying;
    for (const auto& entry : kModes) {
        if (entry.mode == mode)
            return entry;
    }
    return kMenus;
}

// At most 128 bytes, cut on a UTF-8 character boundary.
std::string cut(std::string_view text) {
    if (text.size() <= 128)
        return std::string(text);
    std::size_t end = 128;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80)
        --end;
    return std::string(text.substr(0, end));
}

} // namespace

std::string_view mode_text(int mode, Language language) {
    const auto& entry = text_of(mode);
    switch (language) {
    case Language::french:
        return entry.fr;
    case Language::english:
        return entry.en;
    case Language::spanish:
        return entry.es;
    case Language::italian:
        return entry.it;
    case Language::german:
        return entry.de;
    case Language::russian:
        return entry.ru;
    }
    return entry.en;
}

bool shows_car(int mode) {
    return mode == 1 || mode == 5 || mode == 8 || mode == 9;
}

Activity activity_for(const GameState& state, Language language,
                      std::uint64_t start_ms) {
    Activity activity;
    activity.details = std::string(mode_text(state.mode, language));
    if (shows_car(state.mode) && state.car_id != 0 &&
        state.car_name.size() >= 2)
        activity.state = cut(state.car_name);
    activity.start_ms = start_ms;
    return activity;
}

namespace {

// The length of the valid UTF-8 sequence at text[at] (RFC 3629), 0 when it
// is not one.
std::size_t sequence_length(std::string_view text, std::size_t at) {
    const auto byte = [&](std::size_t i) {
        return static_cast<unsigned char>(text[i]);
    };
    const unsigned char lead = byte(at);
    if (lead < 0x80)
        return 1;
    std::size_t length = 0;
    unsigned char low = 0x80;
    unsigned char high = 0xBF;
    if (lead >= 0xC2 && lead <= 0xDF) {
        length = 2;
    } else if (lead == 0xE0) {
        length = 3;
        low = 0xA0;
    } else if ((lead >= 0xE1 && lead <= 0xEC) || lead == 0xEE || lead == 0xEF) {
        length = 3;
    } else if (lead == 0xED) {
        length = 3;
        high = 0x9F;
    } else if (lead == 0xF0) {
        length = 4;
        low = 0x90;
    } else if (lead >= 0xF1 && lead <= 0xF3) {
        length = 4;
    } else if (lead == 0xF4) {
        length = 4;
        high = 0x8F;
    } else {
        return 0;
    }
    if (text.size() - at < length)
        return 0;
    for (std::size_t i = 1; i < length; ++i) {
        const auto next = byte(at + i);
        if (next < (i == 1 ? low : 0x80) || next > (i == 1 ? high : 0xBF))
            return 0;
    }
    return length;
}

} // namespace

std::string json_string(std::string_view text) {
    std::string out = "\"";
    for (std::size_t at = 0; at < text.size();) {
        const auto byte = static_cast<unsigned char>(text[at]);
        if (byte < 0x80) {
            if (byte == '"' || byte == '\\') {
                out += '\\';
                out += static_cast<char>(byte);
            } else if (byte < 0x20) {
                out += std::format("\\u{:04x}", byte);
            } else {
                out += static_cast<char>(byte);
            }
            ++at;
            continue;
        }
        // Invalid UTF-8 (a name read wrong) would make Discord refuse the
        // whole frame: each bad byte becomes U+FFFD.
        const auto length = sequence_length(text, at);
        if (length == 0) {
            out += "\xEF\xBF\xBD";
            ++at;
            continue;
        }
        out.append(text.substr(at, length));
        at += length;
    }
    out += '"';
    return out;
}

std::string activity_json(const Activity& activity) {
    std::string out = "{";
    const auto field = [&](std::string_view name, std::string_view value) {
        if (value.empty())
            return;
        if (out.size() > 1)
            out += ',';
        out += json_string(name) + ':' + json_string(cut(value));
    };
    field("details", activity.details);
    field("state", activity.state);
    if (activity.start_ms != 0) {
        if (out.size() > 1)
            out += ',';
        out +=
            std::format("\"timestamps\":{{\"start\":{}}}", activity.start_ms);
    }
    out += '}';
    return out;
}

} // namespace tdur::presence
