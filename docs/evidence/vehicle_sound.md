# Vehicle sound configuration and game calculations

## Sources

PC MC 1.66 A executable, SHA-256 `3e371d4918ff2b05ce9cb291162fcefee6378305227cefff2d367c4e132a9a30`. The vehicle sound code (source files named in strings `.\Sources\GSVehicleSound.cpp` at `0x00F2D48C` and `.\Sources\GSVehicleSoundModel.cpp` at `0x00F2D504`, “Vehicle Sound” service) lies **in the readable part** of the binary, beyond `0x6DD000`. The analysis used per-routine pseudocode and assembly from the reference executable dated 25/10/2026, with comparisons checked against the assembly. Constants read from `.rdata` in the read-only file were `0x00F416D4` = 0.01, `0x00F4167C` = 0.001 and `0x00F4165C` = 1.0. No reads in the protected area (`0x401000` to `0x6DCFFF`). The routines there (XMB reader `0x0045E9B0`, voice volume `0x00613640`, pitch `0x00613660`, distances `0x00612FE0`, position `0x00613EA0` and stop `0x006144B0`) were named from their calls without reading them.

| Routine | Observed role |
| --- | --- |
| `0x007D4310` | Loads `CarVSTConfig.xmb`, first the car's `SampleFiles` table, then calls `0x007D33B0` for each `SampleCInfo` |
| `0x007D3D60` | Fills shared table `0x010E7C50` from `CommonVSTConfig.xmb` |
| `0x007D33B0` | Copies a `SampleCInfo` into a 0x120-byte slot |
| `0x007D4C20` | Fills the parameter block the curves read |
| `0x007D45E0` | Update calls `0x007D29A0` (triggers) then `0x007D2E20` for the 0x2B slots except 0x26 |
| `0x007D2E20` | Volume and pitch of each instance, decision to play or stop |
| `0x007D2CD0` | Applies volume, pitch and distances to the voice (calls in the protected area) |

## Sound slot (`0x007D33B0`)

| Offset | Contents |
| --- | --- |
| `+00` | Wave from shared table `0x010E7C50[nWaveIndex]` if `Bank` = 1, otherwise from car table `[nWaveIndex]` (no bounds check in the original) |
| `+04` | `sSampleName` |
| `+0C`, `+0D` | `bIsTrigger`, `nMustBeLooped` (bytes) |
| `+10` | `fBaseVolume` |
| `+14`..`+28` | `fClipNear`, `fClipFar`, `fRefractionFactor`, then the three `fTracking*` fields |
| `+2C`, `+30` | Count and address of `TrackingClippingFactors` |
| `+34` | Instance count, with four 16-byte positions at `+50`..`+8F` |
| `+90`..`+9F` | State of each instance (1 play, 2 stop) |
| `+A0` | Link count. At `+A4 + 0x10 n` each link holds `Physic`, `Audio`, `CurveSet` / 2 points, `CurveSet` |
| `+F4` | Address of `PlaybackStateVolume` |
| `+FC` | `PanelID` |
| `+100`, `+104` | Computed volume and pitch |
| `+118` | Wave loaded (byte) |

A missing document field reads as 0 (node lookups return 0). A slot holds up to 4 instances and 5 links. Beyond that the original would write past the slot, so this project's reader rejects the input (modern safeguard). For `SampleID` 0x22, 0x23 and 0x24, two fixed instances (+1, 0, 0) and (-1, 0, 0) override `InstancePosition` (`0x007D3AA5`).

## Parameter block (`0x007D4C20`)

The curves read floats at `owner + 0x10 + 4 * Physic`. The following assignments were identified. The meanings of the vehicle fields were not determined as they come from physics in the protected area.

| Index | Source |
| --- | --- |
| 0 | Vehicle `+0x32C` |
| 1 | Vehicle `+0x338` |
| 2 | Vehicle `+0x330` |
| 3 | Vehicle `+0x334` |
| 4 | `(+0x428C - +0x4B4) / (+0x494 - +0x4B4)` |
| 5 | A value `* 0.7` (depending on flag `+0x323C`) |
| 14..17, 18..21, 22..25, 26..29, 30..33, 34..37 | Six quantities per wheel (`0x007D4B60`, `0x007D4A20`) |
| 38 | Engine `+0xC0` |
| 39, 40 | Engine `+0xB8`, `+0xBC` times 9.549296 (60 / 2 pi) |
| 41 | Average over the wheels |
| 42 | Vehicle `+0x32C` if gear is 0, otherwise 0 |
| 44..47 | Per-instance state flags (view and surface bits) |
| 48 | Master volume, set to 1.0 |

**Supporting data** (independent of the routines). In `CarVSTConfig.xmb` files the curves for index 3 reach |x| = 320 for the TT. For 8 out of 10 cars checked, the largest |x| equals the `Torque_Nm` column of `TDU_CarPhysicsData` (read from memory, [database.md](database.md)). Curves for index 0 end at or beyond `Red_Line`.

| Car | max \|x\| at index 3 | `Torque_Nm` | end of index 0 | `Red_Line` |
| --- | ---: | ---: | ---: | ---: |
| TT_Cpe_QS | 320 | 320 | 6 593.8 | 6 600 |
| Ford_GT | 678 | 678 | 6 500 | 6 500 |
| F430_Cpe | 465 | 465 | 8 991.5 | 8 500 |
| Alfa_GT | 300 | 300 | 7 000 | 7 000 |
| Murc_Cpe | 650 | 650 | 7 989.8 | 7 500 |
| Golf_R32 | 320 | 320 | 6 500 | 6 500 |
| A3_V6 | 320 | 320 | 6 500 | 6 500 |
| Viper_SR | 678 | 678 | 6 250 | 6 250 |
| Enzo | 589 | 657 | 8 192.2 | 8 200 |
| Z1000 | 96 | 97 | 11 000 | 11 000 |

This is why the clients in this project use index 0 for engine speed (rpm) and index 3 for engine torque (N m, negative under engine braking). This is a supported inference, explicitly marked as such (`ParameterEngineRpm`, `ParameterEngineTorque`).

## Calculation for one instance (`0x007D2E20`)

This applies to each loaded slot with nonzero `+F4` and at least one instance. Outside tracking mode (zero at `parameters + 0x124`), only the first instance is evaluated and the others stop.

1. Outside tracking mode the distances use `fClipNear/Far/Refraction` and weight 1. Tracking uses the same values for view (`+0x120`) 6, otherwise `fTracking*` and weight 0. In tracking mode the near and far distances are multiplied by `TrackingClippingFactors[view]` if the view index is below the factor count (signed comparison).
2. Stop if `far² <= distance²` or the comparison is unordered.
3. `volume = fBaseVolume * panel_volume[PanelID]` (0 outside 0..3, panels at `owner[0] + 0x160`), `pitch = 1`.
4. For each set bit k from 0 to 5 in the instance flags, `volume = PlaybackStateVolume[k] * volume`.
5. Only if `volume > 0.01`, evaluate `y = curve(parameters[Physic[instance]])` for each link. If `Audio` = 0 apply `pitch *= y`, otherwise `volume *= y`. Then apply `volume *= parameters[48]`.
6. For sounds other than triggers, stop if `0.01 > volume` or `0.001 > pitch`, otherwise play. Triggers get their state elsewhere (`0x007D29A0`).

**Curve** (`0x007D31A0`..`0x007D322C`, single precision). Use the first segment k where `x[k] <= x < x[k+1]` and return `((y[k+1] - y[k]) / (x[k+1] - x[k])) * (x - x[k]) + y[k]`. Otherwise return `y[0]` if `x[0] > x`, 1.0 if `x` does not satisfy `>= x[n-1]`, or `y[n-1]` in all other cases. A finite value between `x[0]` and `x[n-1]` always meets a rising segment. Only NaN reaches the 1.0 fallback.

On the first play request for a looping instance, `0x007D2CD0` requests position `(instance * duration) / count` (`0x00613EA0`, unread).

## The TT (`TT_Cpe_QS_audio.bnk`)

309 248 bytes, SHA-256 `0bc7beed20ed5cc9182eb96e327a188cd23ce58ead4a9b89a25594c75835ad7f`, nine members including eight ADPCM WAVE files (44 100 Hz, mono) and `CarVSTConfig.xmb` (`nCarID` 236, `nReverbInternal` 2, 38 sounds). The engine sounds use `PanelID` 1, the car bank and looping, with one instance at (0, 0, 2).

| Sound | Wave | Pitch by engine speed | Volume by engine speed (rpm) | Volume by torque |
| --- | --- | --- | --- | --- |
| EngineLoad_0 | audi_idle | 0 → 0.92 (176) → 1.02 (937.5) → 1.85 → 2.0 (2 562.5) | 66 → 2 344 | rises from -21 to 320 N m |
| EngineUnLoad_0 | audi_idle | same (slightly offset) | 138 → 2 338 | falls from -320 to 24.7 N m |
| EngineLoad_1 | audi_onlow | 0 → 1.4318 (4 262.5) | 1 044 → 3 619 | rises |
| EngineUnLoad_1 | audi_offlow | 0 → 1.3977 (4 262.5) | 1 318 → 3 656 | falls |
| EngineLoad_2 | audi_onmid | 0 → 1.6136 (6 268.75) | 2 769 → 5 119 | rises |
| EngineUnLoad_2 | audi_offmid | same | 2 943 → 4 991 | falls |
| EngineLoad_3 | audi_onhigh | 0 → 1.0455 (6 593.75) | 4 288 → 6 594 | rises |
| EngineUnLoad_3 | audi_offhigh | 0 → 1.0568 (6 593.75) | 4 452 → 6 594 | falls |

`fBaseVolume` is 0.66 for all eight. The game crossfades four rpm bands, each with two versions (load and engine braking) weighted by torque. `StartEngine` (trigger, wave `audi_startup_Starter`) is the starter. The other 29 sounds (transmission, turbo, aerodynamics, tires, doors, horn, headlights, landing) read other parameters or the shared bank. This implementation does not play them.

FNV-1a 64 hashes of the decoded 16-bit samples match between the independent Python decoder and `tdur_inspect_vehicle_sound`.

| Wave | Samples | Duration (s) | FNV-1a 64 |
| --- | ---: | ---: | --- |
| audi_idle | 87 016 | 1.973 | `a94fbe733534c10d` |
| audi_offhigh | 79 420 | 1.801 | `5961e0750d41f2a8` |
| audi_offlow | 77 160 | 1.750 | `f10199d2f092e9b7` |
| audi_offmid | 84 746 | 1.922 | `60ef84009c919fce` |
| audi_onhigh | 58 608 | 1.329 | `d2350f2c2b5197a3` |
| audi_onlow | 75 898 | 1.721 | `9c3942b1412a3172` |
| audi_onmid | 96 680 | 2.192 | `15326131f017afe7` |
| audi_startup_Starter | 16 268 | 0.369 | `da1b00ad2b99e510` |

## Contract (`tdur_vehicle_sound`)

`VehicleSoundConfig::from_document()` reads `CCarConfigExport` as `0x007D33B0` does. `evaluate_curve_7d31a0()`, `select_clip_7d2e20()`, `mix_sample_instance_7d2e20()` and `active_instances_7d2e20()` reproduce the calculation above in single precision, in the original order of operations. The code rejects inputs that would make the original read past its arrays (instance, `Physic`, `PlaybackStateVolume`, missing parameter, curve without points, negative view). Document floats are read as stored, including NaNs and infinities, just as in `0x007D33B0`. Like the original, `mix_sample_instance_7d2e20()` can then return a NaN volume or pitch and a decision to play. The player rejects any voice that would sound with a nonfinite value ([vehicle_sound_mixer.md](vehicle_sound_mixer.md)).

## Evidence

Test `vehicle_sound_7d2e20` (`tests/vehicle_sound_test.cpp`) uses synthetic configurations (invented names and values). It covers curves (segment, before, after, repeated x, decreasing x, NaN, one point, rejection), volume and pitch (panel, state bits, bit 6 ignored, master, exact 0.01 threshold, stops, trigger, distance), tracking distances, reading a full document, fixed door instances, rejection of slot overflows and wrong types, and missing fields read as zero. `--official-root` reads all 124 car configurations with no rejections and 889 sounds on `PanelID` 1. Parameter indices read by links (link counts) are 0 (980), 1 (1 851), 2 (58), 3 (922), 4 (202), 5 (101), 14 to 17 (1 435, then 1 212 each), 22 to 25 (808 each), 26 (505), 27 to 29 (404 each), 38 and 39 (21), 41 (99), 42 (96). The client does not supply index 2 (meaning unknown) and does not play sounds that read it. An independent Python curve evaluator (separate XMB decoder, single-precision floats) reproduces the voice gains and pitches printed by `tdur_inspect_vehicle_sound --sweep-wav` (see [vehicle_sound_mixer.md](vehicle_sound_mixer.md)).

## Limits

None of these calculations have been observed in the running game. They come from reading the accessible code and data. The physical meanings of the parameters, including indices 0 and 3, have not been established from the code. Panel volumes, tracking mode, view, state flags, reverb (`nReverbInternal`, `0x007D3EC0`) and triggers (`0x007D29A0`) depend on game states that have not been reconstructed. Conversion of volume and pitch for the voice lies in the protected area.
