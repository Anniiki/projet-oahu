#pragma once

// Driving HUD values of the original MngHud.cpp, read in the
// readable code of the PC MC 1.66 A binary (beyond 0x6DD000). Each routine
// carries its original address. See docs/evidence/hud_gauges.md.

#include "tdur/ui/vmf_static_scene.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::ui {

// One AddHud line of a gauge bank's hud.ini, as stored by 6E4620: value and
// angle ranges, plus a middle breakpoint (-1, -1 when the line has only five
// tokens; DAT_00F41664 = -1.0f).
struct HudGaugeRange {
    float value_min{};
    float value_max{};
    float angle_min{};
    float angle_max{};
    float value_mid{-1.0f};
    float angle_mid{-1.0f};
};

struct HudIni {
    std::string style; // Style "..." : frame label of /HUD/compteur_ext
    std::optional<HudGaugeRange> interior_kmh;
    std::optional<HudGaugeRange> interior_mph;
    std::optional<HudGaugeRange> interior_rpm;
    std::optional<HudGaugeRange> exterior_rpm;
    // Lines kept but not applied by 6E4620 (unknown gauge names or token
    // counts other than 5 and 7), for diagnostics.
    std::vector<std::string> ignored_lines;
};

struct HudIniError {
    std::size_t line{};
    std::string detail;
};

// Parses the [HUD] section of hud.ini. Keywords compare case-insensitively
// (the binary holds them upper case: STYLE, ADDHUD at F3BCB0); "//" starts a
// comment. Numbers that do not parse are refused (modern refusal: the
// original tokenizer's conversion of such text is not reconstructed).
[[nodiscard]] std::expected<HudIni, HudIniError>
parse_hud_ini(std::string_view text);

struct HudNeedle {
    float value{}; // clamped value, stored at +5C
    float angle{}; // degrees, stored at +60 and written to _rotation
};

// 6EA720: nothing when value_min == value_max or angle_min == angle_max;
// otherwise the value is clamped to the active segment and the angle
// interpolated in binary32 as (1 - t) * a_lo + t * a_hi.
[[nodiscard]] std::optional<HudNeedle> needle_6ea720(const HudGaugeRange& range,
                                                     float value) noexcept;

// 6E7950: the value clamped to [0, 999] (bounds set by 6E8250) is
// written digit by digit, units first: /:Speed_u, /:Speed_d, /:Speed_c.
// Leading zeros are written ("0").
[[nodiscard]] std::array<char, 3>
speed_digits_6e7950(std::int32_t value) noexcept;

// 6E7A80: counter text of /:Km and /:Centaine. The value is clamped to
// [minimum, maximum], printed with "%d" and, when pad is set, prefixed with
// zeros up to width characters.
[[nodiscard]] std::string counter_text_6e7a80(std::int32_t value,
                                              std::int32_t minimum,
                                              std::int32_t maximum, bool pad,
                                              std::int32_t width);

// 6EC8C0 at 6ECDDE: odometer kilometres (binary32) to /:Km (truncated,
// 0..99999999, eight digits, settings of 6E8250) and /:Centaine (tenths:
// (km - (float)(int)km) * 10.0f truncated, 0..99, one digit).
struct HudOdometer {
    std::string kilometres;
    std::string tenths;
};
[[nodiscard]] HudOdometer odometer_6ecdde(float kilometres);

// Jump table at 6ED790 used by 6EC8C0 for /:Gear: 0 'R', 1 'N', 2..10
// '1'..'9', any other index 'N'.
[[nodiscard]] char gear_text_6ecbbb(std::int32_t gear_index) noexcept;

// 6EC8C0 readings: speed = field +2BC * 3.6f, truncated (CVTTSS2SI) for the
// digits, times 0.6215041f first when the game is set to miles; engine
// speed = field +2A0 * 9.549296f (rad/s to rpm).
[[nodiscard]] float hud_speed_kmh(float metres_per_second) noexcept;
[[nodiscard]] float hud_speed_mph(float kmh) noexcept;
[[nodiscard]] float hud_rpm_from_rad_s(float radians_per_second) noexcept;
[[nodiscard]] std::int32_t hud_truncate(float value) noexcept;

// Stage of the HUD films (header rectangle 0..25600 x 0..19200 twips, i.e.
// 1280 x 960) to the screen. 9BED50 projects a world point to the stage as
// x = (ndc_x + 1) * 0.5 * 1280 and, with the wide-screen flag (byte
// 01140390), y = ((1 - ndc_y) + 0.33334) * 0.375 * 960, otherwise
// (1 - ndc_y) * 0.5 * 960. Its inverse maps the stage to the screen.
struct HudStageMapping {
    bool wide{};
    float screen_width{};
    float screen_height{};
};
struct HudPoint {
    float x{};
    float y{};
};
[[nodiscard]] HudPoint hud_stage_to_screen(const HudStageMapping& mapping,
                                           float stage_x_twips,
                                           float stage_y_twips) noexcept;

// Inverse of hud_stage_to_screen: screen pixels to stage twips.
[[nodiscard]] HudPoint hud_screen_to_stage(const HudStageMapping& mapping,
                                           float screen_x,
                                           float screen_y) noexcept;

// Value written to /:WhatFormat by 6E8250 and frame label of the HUD
// sprites: "16_9" with the wide-screen flag, "4_3" otherwise.
[[nodiscard]] std::string_view hud_format_label(bool wide) noexcept;

// Which flag the client sets: the source of byte 01140390 is not read in
// this implementation. Declared policy: wide when the window is wider than 4:3.
[[nodiscard]] bool hud_wide_policy(std::uint32_t width,
                                   std::uint32_t height) noexcept;

// Values the client hands to the HUD each frame.
struct HudGaugeValues {
    float speed_mps{};   // speed fed to field +2BC (client: |forward speed|)
    float engine_rpm{};  // engine speed in rpm
    std::int32_t gear{}; // -1 reverse, 0 neutral, 1..n forward
    float odometer_km{}; // fed to /:Km and /:Centaine
};
struct HudGaugeTexts {
    std::string speed; // hundreds, tens, units
    std::string gear;
    std::string kilometres;
    std::string tenths;
    std::optional<float> needle; // degrees, absent when 6EA720 refuses
};

// Scene request of the exterior gauge of GAUGES.vmf: root at "on_stop",
// /HUD at hud_format_label, /HUD/compteur_ext at the hud.ini style, the
// MngHud texts and needle rotation, NEEDLE substituted under
// /HUD/compteur_ext/aiguille/aiguille_speed (6E5230) and c_ext drawn by the
// host with EXT_RPM (6E8B30, 6E77E0; UV 0.8359375 when width <= 640). The
// cockpit gauge (/HUD/compteur_int, speed_cokpit*) is hidden: exterior view,
// declared, the film's visibility script is not run.
[[nodiscard]] VmfSceneRequest
gauge_scene_request(const HudIni& ini, const HudGaugeValues& values,
                    std::uint32_t width, std::uint32_t height, bool hires,
                    HudGaugeTexts* texts = nullptr);

// Scene request of the minimap frame of hud.vmf (root "hud", /HUD at the
// format label, subtree /HUD/minimap). Mission markers, distances and GPS
// arrows are hidden for lack of data; mmap_lure (native map 6E7000) is not
// reconstructed and draws its film placeholder.
[[nodiscard]] VmfSceneRequest minimap_scene_request(std::uint32_t width,
                                                    std::uint32_t height);

// Gear index of 6ECBBB for a gearbox that numbers reverse -1, neutral 0 and
// forward gears 1..n (client vehicle, declared mapping).
[[nodiscard]] std::int32_t hud_gear_index(std::int32_t gear) noexcept;

} // namespace tdur::ui
