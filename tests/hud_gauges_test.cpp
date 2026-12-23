// MngHud values of the native HUD: hud.ini AddHud lines (6E4620),
// needle angle (6EA720), speed digits (6E7950), counters (6E7A80), gear
// text (6ED790 table), unit factors of 6EC8C0 and the stage mapping
// inverted from 9BED50. Synthetic values only.
#include "tdur/ui/hud_gauges.hpp"

#include <cmath>
#include <iostream>
#include <limits>

using namespace tdur::ui;

namespace {
unsigned checks = 0;
unsigned failures = 0;
void check(bool value, const char* description) {
    ++checks;
    if (!value) {
        ++failures;
        std::cerr << "FAIL " << description << '\n';
    }
}
bool near(float a, float b, float e = 1e-4f) { return std::abs(a - b) <= e; }

void ini() {
    const auto parsed = parse_hud_ini(
        "[HUD]\r\nStyle\t\"Synthetic_Style\"\r\n"
        "//AddHud type_compteur \t\tval_min\tval_max\tori_min ori_max\r\n"
        "AddHud \t\"interior_kmh\"\t\t0 \t300\t0\t270\t120\t135\r\n"
        "AddHud \t\"interior_mph\"\t\t0 \t200\t0\t270\r\n"
        "AddHud \t\"interior_rpm\"\t\t0 \t9000\t0\t-250\r\n"
        "AddHud \t\"exterior_rpm\"\t\t0 \t8000\t0\t240\r\n"
        "AddHud \t\"unknown_gauge\"\t\t0 \t1\t0\t1\r\n"
        "AddHud \t\"exterior_rpm\"\t\t0 \t1\t0\r\n");
    check(bool(parsed), "synthetic hud.ini parses");
    if (!parsed)
        return;
    check(parsed->style == "Synthetic_Style", "style without quotes");
    check(parsed->interior_kmh && parsed->interior_kmh->value_mid == 120 &&
              parsed->interior_kmh->angle_mid == 135,
          "seven arguments keep the middle breakpoint");
    check(parsed->interior_mph && parsed->interior_mph->value_mid == -1.0f &&
              parsed->interior_mph->angle_mid == -1.0f,
          "five arguments: breakpoint -1, -1 (DAT_00F41664)");
    check(parsed->interior_rpm && parsed->interior_rpm->angle_max == -250,
          "negative angle kept");
    check(parsed->exterior_rpm && parsed->exterior_rpm->value_max == 8000 &&
              parsed->exterior_rpm->angle_max == 240,
          "four-argument line is ignored, earlier line kept");
    check(parsed->ignored_lines.size() == 2, "unknown and short lines kept");
    check(!parse_hud_ini("[HUD]\nAddHud \"exterior_rpm\" 0 x 0 240\n"),
          "non-numeric value refused");
    check(!parse_hud_ini("[HUD]\nStyle\n"), "style without a name refused");
    const auto other = parse_hud_ini("[OTHER]\nStyle \"x\"\n");
    check(other && other->style.empty(), "only the [HUD] section is read");
    const auto lower =
        parse_hud_ini("[hud]\nstyle \"a\"\naddhud \"exterior_rpm\" 0 1 0 2\n");
    check(lower && lower->style == "a" && lower->exterior_rpm,
          "keywords compare without case");
}

void needle() {
    const HudGaugeRange linear{0, 8000, 0, 240};
    auto n = needle_6ea720(linear, 4000);
    check(n && n->angle == 120 && n->value == 4000, "linear middle");
    n = needle_6ea720(linear, -50);
    check(n && n->value == 0 && n->angle == 0, "clamped below");
    n = needle_6ea720(linear, 9000);
    check(n && n->value == 8000 && n->angle == 240, "clamped above");
    const HudGaugeRange broken{0, 300, 0, 270, 120, 135};
    n = needle_6ea720(broken, 60);
    check(n && n->angle == 67.5f, "first segment up to the breakpoint");
    n = needle_6ea720(broken, 120);
    check(n && n->angle == 135, "breakpoint itself starts the second segment");
    n = needle_6ea720(broken, 210);
    check(n && n->angle == 202.5f, "second segment");
    check(!needle_6ea720({5, 5, 0, 240}, 3), "equal values: no update");
    check(!needle_6ea720({0, 10, 7, 7}, 3), "equal angles: no update");
    const HudGaugeRange odd{0, 7000, 0, 235};
    n = needle_6ea720(odd, 1234.5f);
    const float t = (1234.5f - 0.0f) / (7000.0f - 0.0f);
    const float expected = (1.0f - t) * 0.0f + t * 235.0f;
    check(n && n->angle == expected, "binary32 order of 6EA720");
    const HudGaugeRange reversed{0, 9000, 0, -250};
    n = needle_6ea720(reversed, 4500);
    check(n && n->angle == -125, "negative sweep");
    n = needle_6ea720(linear, std::numeric_limits<float>::quiet_NaN());
    check(n && std::isnan(n->angle), "NaN passes as in the original");
}

void digits_and_counters() {
    auto d = speed_digits_6e7950(0);
    check(d[0] == '0' && d[1] == '0' && d[2] == '0', "zero writes 000");
    d = speed_digits_6e7950(7);
    check(d[0] == '7' && d[1] == '0' && d[2] == '0', "units first, zeros kept");
    d = speed_digits_6e7950(123);
    check(d[0] == '3' && d[1] == '2' && d[2] == '1', "three digits");
    d = speed_digits_6e7950(1000);
    check(d[0] == '9' && d[1] == '9' && d[2] == '9', "clamped to 999");
    d = speed_digits_6e7950(-12);
    check(d[0] == '0' && d[2] == '0', "clamped to 0");
    check(counter_text_6e7a80(1234, 0, 99999999, true, 8) == "00001234",
          "kilometres padded to eight digits");
    check(counter_text_6e7a80(123456789, 0, 99999999, true, 8) == "99999999",
          "kilometres clamped");
    check(counter_text_6e7a80(-3, 0, 99, true, 1) == "0", "tenths clamped");
    check(counter_text_6e7a80(42, 0, 99, false, 8) == "42", "no padding");
    const auto o = odometer_6ecdde(12.375f);
    check(o.kilometres == "00000012" && o.tenths == "3", "odometer split");
}

void gears_and_units() {
    check(gear_text_6ecbbb(0) == 'R', "index 0 reverse");
    check(gear_text_6ecbbb(1) == 'N', "index 1 neutral");
    check(gear_text_6ecbbb(2) == '1' && gear_text_6ecbbb(10) == '9',
          "indices 2..10 are gears 1..9");
    check(gear_text_6ecbbb(11) == 'N' && gear_text_6ecbbb(-1) == 'N',
          "other indices take the default N");
    check(hud_gear_index(-1) == 0 && hud_gear_index(0) == 1 &&
              hud_gear_index(1) == 2 && hud_gear_index(6) == 7,
          "client gears to the table index");
    check(hud_truncate(hud_speed_kmh(10.0f)) == 36, "10 m/s is 36 km/h");
    check(hud_truncate(hud_speed_kmh(27.7f)) == 99, "truncation, not rounding");
    check(near(hud_speed_mph(100.0f), 62.150406f), "miles factor");
    check(near(hud_rpm_from_rad_s(100.0f), 954.92963f, 1e-3f), "rpm factor");
    check(hud_truncate(std::numeric_limits<float>::quiet_NaN()) ==
              std::numeric_limits<std::int32_t>::min(),
          "CVTTSS2SI indefinite value");
}

void stage_mapping() {
    const HudStageMapping wide{true, 1280, 720};
    auto p = hud_stage_to_screen(wide, 0, 120 * 20);
    check(near(p.x, 0) && near(p.y, 0, 0.02f), "wide: stage y 120 is the top");
    p = hud_stage_to_screen(wide, 1280 * 20, 840 * 20);
    check(near(p.x, 1280) && near(p.y, 720, 0.02f),
          "wide: stage y 840 is the bottom");
    const HudStageMapping square{false, 1024, 768};
    p = hud_stage_to_screen(square, 640 * 20, 480 * 20);
    check(near(p.x, 512) && near(p.y, 384), "4:3: the whole stage");
    const auto back = hud_screen_to_stage(wide, 640, 360);
    p = hud_stage_to_screen(wide, back.x, back.y);
    check(near(back.x, 12800) && near(back.y, 9600, 0.5f) && near(p.x, 640) &&
              near(p.y, 360, 0.01f),
          "screen to stage inverts the mapping");
    check(hud_format_label(true) == "16_9" && hud_format_label(false) == "4_3",
          "WhatFormat labels");
    check(hud_wide_policy(1280, 720) && !hud_wide_policy(1024, 768) &&
              !hud_wide_policy(768, 768) && !hud_wide_policy(10, 0),
          "wide above 4:3");
}
} // namespace

int main() {
    ini();
    needle();
    digits_and_counters();
    gears_and_units();
    stage_mapping();
    std::cout << "hud_gauges: " << checks << " checks, " << failures
              << " failures\n";
    return failures == 0 ? 0 : 1;
}
