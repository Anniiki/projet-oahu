#include "tdur/ui/hud_gauges.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <limits>

namespace tdur::ui {
namespace {

bool SameKeyword(std::string_view a, std::string_view b) {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::toupper(static_cast<unsigned char>(x)) ==
                      std::toupper(static_cast<unsigned char>(y));
           });
}

std::vector<std::string_view> Tokens(std::string_view line) {
    std::vector<std::string_view> out;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() &&
               std::isspace(static_cast<unsigned char>(line[i])))
            ++i;
        if (i >= line.size())
            break;
        if (line[i] == '"') {
            const auto end = line.find('"', i + 1);
            const auto stop = end == std::string_view::npos ? line.size() : end;
            out.push_back(line.substr(i + 1, stop - i - 1));
            i = stop == line.size() ? stop : stop + 1;
            continue;
        }
        const auto start = i;
        while (i < line.size() &&
               !std::isspace(static_cast<unsigned char>(line[i])))
            ++i;
        out.push_back(line.substr(start, i - start));
    }
    return out;
}

std::optional<float> Number(std::string_view token) {
    float value{};
    const auto* first = token.data();
    const auto* last = token.data() + token.size();
    const auto [end, error] = std::from_chars(first, last, value);
    if (error != std::errc{} || end != last || !std::isfinite(value))
        return std::nullopt;
    return value;
}

} // namespace

std::expected<HudIni, HudIniError> parse_hud_ini(std::string_view text) {
    HudIni ini;
    std::size_t line_number = 0;
    bool in_hud = false;
    while (!text.empty()) {
        ++line_number;
        const auto eol = text.find('\n');
        auto line = text.substr(0, eol);
        text = eol == std::string_view::npos ? std::string_view{}
                                             : text.substr(eol + 1);
        if (!line.empty() && line.back() == '\r')
            line.remove_suffix(1);
        const auto comment = line.find("//");
        if (comment != std::string_view::npos)
            line = line.substr(0, comment);
        const auto tokens = Tokens(line);
        if (tokens.empty())
            continue;
        if (tokens[0].starts_with('[')) {
            in_hud = SameKeyword(tokens[0], "[HUD]");
            continue;
        }
        if (!in_hud)
            continue;
        if (SameKeyword(tokens[0], "STYLE")) {
            if (tokens.size() != 2)
                return std::unexpected(
                    HudIniError{line_number, "Style needs one name"});
            ini.style = std::string(tokens[1]);
            continue;
        }
        if (!SameKeyword(tokens[0], "ADDHUD")) {
            ini.ignored_lines.emplace_back(line);
            continue;
        }
        // 6E4620 acts only on 5 or 7 arguments after the keyword.
        const auto arguments = tokens.size() - 1;
        if (arguments != 5 && arguments != 7) {
            ini.ignored_lines.emplace_back(line);
            continue;
        }
        HudGaugeRange range;
        std::array<float, 6> values{0, 0, 0, 0, -1.0f, -1.0f};
        for (std::size_t i = 0; i + 1 < arguments; ++i) {
            const auto value = Number(tokens[2 + i]);
            if (!value)
                return std::unexpected(
                    HudIniError{line_number, "AddHud value is not a number"});
            values[i] = *value;
        }
        range = {values[0], values[1], values[2],
                 values[3], values[4], values[5]};
        const auto name = tokens[1];
        if (name == "interior_kmh")
            ini.interior_kmh = range;
        else if (name == "interior_mph")
            ini.interior_mph = range;
        else if (name == "interior_rpm")
            ini.interior_rpm = range;
        else if (name == "exterior_rpm")
            ini.exterior_rpm = range;
        else
            ini.ignored_lines.emplace_back(line);
    }
    return ini;
}

std::optional<HudNeedle> needle_6ea720(const HudGaugeRange& range,
                                       float value) noexcept {
    // UCOMISS then LAHF/TEST AH,44/JNP: return only on an ordered equality.
    if (range.value_max == range.value_min)
        return std::nullopt;
    if (range.angle_max == range.angle_min)
        return std::nullopt;
    float lo{}, hi{}, angle_lo{}, angle_hi{};
    if (0.0f > range.value_mid) {
        lo = range.value_min;
        angle_lo = range.angle_min;
        hi = range.value_max;
        angle_hi = range.angle_max;
    } else if (range.value_mid > value) {
        lo = range.value_min;
        angle_lo = range.angle_min;
        hi = range.value_mid;
        angle_hi = range.angle_mid;
    } else {
        // Also taken when value_mid or value is unordered (COMISS + JBE).
        lo = range.value_mid;
        angle_lo = range.angle_mid;
        hi = range.value_max;
        angle_hi = range.angle_max;
    }
    if (lo > value)
        value = lo;
    else if (value > hi)
        value = hi;
    const float span = hi - lo;
    const float t = (value - lo) / span;
    const float a = (1.0f - t) * angle_lo;
    const float b = t * angle_hi;
    return HudNeedle{value, a + b};
}

std::array<char, 3> speed_digits_6e7950(std::int32_t value) noexcept {
    constexpr std::int32_t minimum = 0;   // +2A4 set by 6E8250
    constexpr std::int32_t maximum = 999; // +2A8 set by 6E8250
    if (value < minimum)
        value = minimum;
    else if (value > maximum)
        value = maximum;
    std::array<char, 3> digits{};
    for (auto& digit : digits) {
        digit = static_cast<char>('0' + value % 10);
        value /= 10;
    }
    return digits;
}

std::string counter_text_6e7a80(std::int32_t value, std::int32_t minimum,
                                std::int32_t maximum, bool pad,
                                std::int32_t width) {
    std::int32_t clamped = value <= maximum ? value : maximum;
    if (clamped < minimum)
        clamped = minimum;
    std::string text = std::to_string(clamped);
    if (pad) {
        const auto zeros = width - std::int32_t(text.size());
        if (zeros > 0)
            text.insert(0, std::size_t(zeros), '0');
    }
    return text;
}

HudOdometer odometer_6ecdde(float kilometres) {
    const auto whole = hud_truncate(kilometres);
    const float fraction = (kilometres - float(whole)) * 10.0f;
    return {counter_text_6e7a80(whole, 0, 99'999'999, true, 8),
            counter_text_6e7a80(hud_truncate(fraction), 0, 99, true, 1)};
}

char gear_text_6ecbbb(std::int32_t gear_index) noexcept {
    if (gear_index == 0)
        return 'R';
    if (gear_index >= 2 && gear_index <= 10)
        return static_cast<char>('1' + (gear_index - 2));
    return 'N';
}

float hud_speed_kmh(float metres_per_second) noexcept {
    return metres_per_second * 3.5999999f; // DAT_00F41768 = 0x40666666
}

float hud_speed_mph(float kmh) noexcept {
    return kmh * 0.62150407f; // DAT_00F418C0 = 0x3F1F1AE4
}

float hud_rpm_from_rad_s(float radians_per_second) noexcept {
    return radians_per_second * 9.5492964f; // DAT_00F41698 = 0x4118C9EB
}

std::int32_t hud_truncate(float value) noexcept {
    // CVTTSS2SI: truncation; NaN and out-of-range give 0x80000000.
    if (!(value > -2147483648.0f && value < 2147483648.0f))
        return std::numeric_limits<std::int32_t>::min();
    return static_cast<std::int32_t>(value);
}

HudPoint hud_stage_to_screen(const HudStageMapping& mapping,
                             float stage_x_twips,
                             float stage_y_twips) noexcept {
    constexpr float stage_width = 1280.0f; // 25600 / 20, integer in 9BED50
    constexpr float stage_height = 960.0f; // 19200 / 20
    const float x = stage_x_twips / 20.0f;
    const float y = stage_y_twips / 20.0f;
    HudPoint p;
    p.x = x / stage_width * mapping.screen_width;
    if (mapping.wide) {
        // Inverse of ((1 - ndc_y) + DAT_00F41DB8) * DAT_00F41DB4 * height.
        const float one_minus_ndc = y / (0.375f * stage_height) - 0.33333999f;
        p.y = one_minus_ndc * 0.5f * mapping.screen_height;
    } else {
        p.y = y / stage_height * mapping.screen_height;
    }
    return p;
}

HudPoint hud_screen_to_stage(const HudStageMapping& mapping, float screen_x,
                             float screen_y) noexcept {
    constexpr float stage_width = 1280.0f;
    constexpr float stage_height = 960.0f;
    HudPoint p;
    p.x = screen_x / mapping.screen_width * stage_width * 20.0f;
    if (mapping.wide)
        p.y = (screen_y / (0.5f * mapping.screen_height) + 0.33333999f) *
              (0.375f * stage_height) * 20.0f;
    else
        p.y = screen_y / mapping.screen_height * stage_height * 20.0f;
    return p;
}

std::string_view hud_format_label(bool wide) noexcept {
    return wide ? "16_9" : "4_3"; // F3C038 and F3C050
}

bool hud_wide_policy(std::uint32_t width, std::uint32_t height) noexcept {
    return height > 0 && std::uint64_t(width) * 3 > std::uint64_t(height) * 4;
}

namespace {
std::function<std::array<float, 2>(float, float)>
StageMapping(std::uint32_t width, std::uint32_t height) {
    const HudStageMapping mapping{hud_wide_policy(width, height), float(width),
                                  float(height)};
    return [mapping](float x, float y) {
        const auto p = hud_stage_to_screen(mapping, x, y);
        return std::array<float, 2>{p.x, p.y};
    };
}
} // namespace

VmfSceneRequest gauge_scene_request(const HudIni& ini,
                                    const HudGaugeValues& values,
                                    std::uint32_t width, std::uint32_t height,
                                    bool hires, HudGaugeTexts* texts) {
    VmfSceneRequest r;
    const bool wide = hud_wide_policy(width, height);
    r.root_frame.label = "on_stop";
    r.frames.push_back({"/HUD", {std::string(hud_format_label(wide)), {}}});
    r.frames.push_back({"/HUD/compteur_ext", {ini.style, {}}});
    r.hidden = {"/HUD/compteur_int", "/HUD/speed_cokpit",
                "/HUD/speed_cokpit_sh"};
    const float kmh = hud_speed_kmh(values.speed_mps);
    const auto digits = speed_digits_6e7950(hud_truncate(kmh));
    r.texts.push_back({"/:Speed_u", std::string(1, digits[0])});
    r.texts.push_back({"/:Speed_d", std::string(1, digits[1])});
    r.texts.push_back({"/:Speed_c", std::string(1, digits[2])});
    const char gear = gear_text_6ecbbb(hud_gear_index(values.gear));
    r.texts.push_back({"/:Gear", std::string(1, gear)});
    const auto odometer = odometer_6ecdde(values.odometer_km);
    r.texts.push_back({"/:Km", odometer.kilometres});
    r.texts.push_back({"/:Centaine", odometer.tenths});
    std::optional<float> needle;
    if (ini.exterior_rpm) {
        const auto n = needle_6ea720(*ini.exterior_rpm, values.engine_rpm);
        if (n && std::isfinite(n->angle)) {
            r.rotations.push_back({"/HUD/compteur_ext/aiguille", n->angle});
            needle = n->angle;
        }
    }
    r.substitutions.push_back(
        {"/HUD/compteur_ext/aiguille/aiguille_speed", "NEEDLE"});
    const float uv = hires ? 1.0f : 0.8359375f;
    // 6E77E0: white, alpha of the "HUD" instance (F0A9E8).
    r.host_quads.push_back(
        {"/HUD/compteur_ext/c_ext", "EXT_RPM", uv, uv, "/HUD"});
    r.map = StageMapping(width, height);
    if (texts)
        *texts = {{digits[2], digits[1], digits[0]},
                  std::string(1, gear),
                  odometer.kilometres,
                  odometer.tenths,
                  needle};
    return r;
}

VmfSceneRequest minimap_scene_request(std::uint32_t width,
                                      std::uint32_t height) {
    VmfSceneRequest r;
    const bool wide = hud_wide_policy(width, height);
    r.root_frame.label = "hud";
    r.frames.push_back({"/HUD", {std::string(hud_format_label(wide)), {}}});
    r.subtree = "/HUD/minimap";
    r.hidden = {"/HUD/minimap/distance", "/HUD/minimap/gps",
                "/HUD/minimap/gps_track"};
    for (int i = 1; i <= 8; ++i)
        r.hidden.push_back("/HUD/minimap/objectif_0" + std::to_string(i));
    r.map = StageMapping(width, height);
    return r;
}

std::int32_t hud_gear_index(std::int32_t gear) noexcept {
    if (gear < 0)
        return 0;
    if (gear == 0)
        return 1;
    return gear + 1;
}

} // namespace tdur::ui
