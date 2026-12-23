# Driving HUD values (MngHud.cpp)

## Role

`tdur_hud_gauges` (`include/tdur/ui/hud_gauges.hpp`, `src/ui/hud_gauges.cpp`) implements in C++ the calculations in the game's HUD manager (`MngHud.cpp`, source name read at `F3BE80`) that feed the driving gauges. These include reading `hud.ini` from the car's gauge bank, needle angle, speed digits, current gear, odometer, unit factors and mapping the movie stage (1 280 x 960) to the screen. It also builds the two scene requests (gauges and minimap) the client ([native_hud_client.md](native_hud_client.md)) passes to [vmf_static_scene.md](vmf_static_scene.md).

## Source

Official PC MC 1.66 A binary (SHA-256 `3e371d49...e132a9a30`), opened read-only. Only the readable part beyond `0x6DD000` was examined. The range `0x401000` to `0x6DCFFF` was neither read nor written. The region from `0x6DD000` to the end of `.data` was loaded as a raw binary at its original address and disassembled. Constants were read from `.data`. No pseudocode was copied. The C++ implements the observed effects with addresses in the names.

| Address | Effect retained |
| --- | --- |
| `6E4620` | The `AddHud` line takes 5 or 7 arguments after the keyword. `interior_kmh`, `interior_mph`, `interior_rpm` and `exterior_rpm` are compared over 13 bytes. With 5 arguments the midpoint is `-1, -1` (`DAT_00F41664` = `-1.0f`). |
| `6EA720` | No angle if `val_min == val_max` or `ori_min == ori_max` (ordered equality, `UCOMISS`, `LAHF`, `TEST AH,44`, `JNP`). The midpoint selects the segment (negative means a single segment). The value is clamped to that segment. `t = (v - lo) / (hi - lo)` gives angle `(1 - t) * a_lo + t * a_hi` in binary32, written to property 10 (`_rotation`) of `/hud/compteur_ext/aiguille`. |
| `6E7950` | Speed is clamped to `[0, 999]` (`+2A4` and `+2A8` set by `6E8250`) and written digit by digit, units first, to `/:Speed_u`, `/:Speed_d` and `/:Speed_c` (format `%s/:%s`, `F391E4`). Leading zeros are written. |
| `6E7A80` | Counters `/:Km` (0 to 99 999 999, padded to 8 digits) and `/:Centaine` (0 to 99, 1 digit), settings from `6E8250`. |
| `6EC8C0` | Speed = field `+2BC` x `3.6f` (`F41768`), truncated by `CVTTSS2SI`, x `0.6215041f` (`F418C0`) if the game uses miles. Engine speed = `+2A0` x `9.549296f` (`F41698`). `/:Gear` comes from jump table `6ED790` indexed by `+2F0`. Odometer tenths = `(km - (float)(int)km) x 10.0f` (`F4166C`). |
| `6ED790` | Gear 0 maps to `R`, 1 to `N`, 2 through 10 to `1` through `9` (strings `F05448`, `F0540C`, `F05CE4` and others). Any other index gives `N`. |
| `6E8250` | `/:WhatFormat` = `16_9` (`F3C038`) if byte `01140390` is set, otherwise `4_3` (`F3C050`). Variable and needle paths. |
| `9BED50` | Stage projection uses `x = (ndc_x + 1) x 0.5 x 1280` and, on widescreen, `y = ((1 - ndc_y) + 0.33334) x 0.375 x 960` (`F41DB8`, `F41DB4`), otherwise `(1 - ndc_y) x 0.5 x 960`. Its inverse places the stage on screen. At 16:9 the stage strip `y = 120..840` fills the screen. |
| `6EC270` | Gauge bank `FrontEnd/<HiRes or LowRes>/Gauges/<car>.bnk`, `HiRes` above 640 (`F41F84`), otherwise `Hud01.bnk`. |
| `6E5230` | Texture `NEEDLE` in this bank replaces the one at `.../aiguille/aiguille_speed`. |
| `6E8B30`, `6E77E0`, `6E4CD0` | The movie does not draw `c_ext`. A native callback places texture `EXT_RPM` (otherwise `INT_RPM`) on its rectangle with UV `0..1` (`0..0.8359375` at widths of 640 or less), white, with the `HUD` sprite's alpha. The quad follows `u0..u1` across `x0..x1` and `v0..v1` across `y0..y1`. |

## Declared policies

- The client passes the absolute longitudinal speed of its vehicle (the precise meaning of field `+2BC` has no assigned type) and engine speed. Gear `-1` (reverse) gives index 0, neutral gives 1 and gear `n` gives index `n + 1`.
- The odometer receives the distance traveled in the session. No player profile is read.
- The source of byte `01140390` (widescreen) has not been read. The client sets it when the window is wider than 4:3.
- The view is external. The cockpit gauges (`/HUD/compteur_int`, `speed_cokpit*`) are hidden because the movie's visibility script does not run.
- The reader compares `hud.ini` keywords without regard to case and rejects unreadable numbers. The original line parser has not been reconstructed.

## Tests

`hud_gauges_mnghud` (no framework, synthetic values) covers lines with 5 and 7 arguments, ignored lines, rejections, needle segments, bounds, equalities, binary32 operation order, NaN, digits, counters, gears, factors, truncation and the indefinite value of `CVTTSS2SI`, and stage-to-screen mapping.
