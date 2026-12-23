# Native x64 client driving the Audi TT in the Oʻahu zone

## What the program does

`tdur_drive_world` (source `src/drive_world_main.cpp`, target in `tests/render`, built only with SDL3) takes the zone and vehicle from [native_zone_client.md](native_zone_client.md) and lets the vehicle drive. It opens the player's local copy read-only, writes nothing to it and connects the following components.

1. **Input** uses the SDL3 transport ([sdl_gamepads.md](sdl_gamepads.md)) and Xbox 360 profile ([controller_bindings.md](controller_bindings.md)) read by [drive_commands.md](drive_commands.md), plus keyboard fallback.
2. **Fixed-step simulation** uses the existing schedule ([fixed_step.md](fixed_step.md)) served by [fixed_step_pump.md](fixed_step_pump.md). Physics runs at **exactly 90 Hz** and logic at 60 Hz, independently of display rate. Logic ticks publish commands. Physics ticks advance the vehicle and camera.
3. **Vehicle** uses the inspection model in [drive_vehicle.md](drive_vehicle.md) (new policy, original vehicle port not reconstructed) on the rendered ground ([terrain_field.md](terrain_field.md)), with wheels measured on `D_RIM_*` nodes and the `AdaptiveAutomatic` gearbox.
4. **Camera** offers the three views in [chase_camera.md](chase_camera.md).
5. **Presentation** samples timestamped poses of the body, wheels (rotation, steering, travel) and camera at the shared schedule time. `NativeDevice` and `MeshViewer` render directly in D3D12.

The loading code shared by both clients (banks, sectors, terrain, roads, vehicle, textures, JSON) moved to `src/native_zone_scene.hpp` from `src/world_viewer_main.cpp` without changing behaviour. The vehicle can now be assembled in its own coordinate system.

```powershell
tdur_drive_world.exe --game-dir "<game copy>" [--seconds 600] [--vsync]
tdur_drive_world.exe --game-dir "<game copy>" --autodrive --seconds 30
tdur_drive_world.exe --game-dir "<game copy>" --virtual-pad --seconds 30
tdur_drive_world.exe --game-dir "<game copy>" --headless --autodrive --sim-fps 144 --seconds 60 --output-bmp <new.bmp>
```

Gamepad controls use Xbox 360 positions on Xbox or PlayStation pads. The left stick steers, RT accelerates, LT brakes then reverses, X applies the handbrake, Y/B shift gears (manual until stopped), RB changes view, LB looks back, the right stick looks around, Back returns to the start and Start pauses. Keyboard equivalents are W/S or arrows, A/D or arrows, Space, E/Q, C, B, R and P. Escape quits.

The driving HUD (speedometer, gear, minimap) now overlays the scene. See [native_hud_client.md](native_hud_client.md) for `--no-hud`, `--no-minimap` and `--width` for headless images.

## Declared policies

None is claimed to be a recovered game rule.

- These choices include the vehicle model, camera, dead zones, keyboard, reverse by holding the brake, manual shifting and return to the start (teleport to the spot instead of the game's return to the road).
- Start or P pauses outside the simulation so it can resume. Losing focus does not pause the client. Gamepads remain active in the background (the client explicitly sets `SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS` to `"1"`). Only held keys are released on focus loss.
- Each frame runs at most 24 ticks. Any backlog remains visible and is caught up.
- The last active gamepad drives, otherwise the first recognised one. Keyboard input is combined by taking the larger value.
- `--autodrive` and `--virtual-pad` use a repeating 30 s scripted drive for hands-free measurement (return to start, full throttle, slalom, braking, turn, view change). `--virtual-pad` feeds it through a virtual SDL gamepad (events, transport, profile), sampled each frame like player input. `--autodrive` timestamps it on scheduled logic ticks so display rates can be compared.
- `--headless` uses a simulated clock (no window, exact intervals of `1/sim-fps` s), then renders one offscreen camera image.
- `--trace <new.csv>` records one row per physics step for measurement (position, ground, tilt, speed, gear, engine speed, contacts, compression, commands).
- Wheel names `D_RIM_F*`/`D_RIM_R*` identify front and rear. Rendered geometry identifies left and right. Rolling radius comes from `--wheel-radius`, otherwise the centre height if plausible, otherwise 0.32 m for inspection (see measurements).

## Results on 02/12/2026

Local game copy (PC MC 1.66 A, read-only), RX 6950 XT, 64-bit process, `EPH_L1A` spot number 0, radius 1 200. The client loaded 15 sectors and 15 terrain tiles with 279 draws. Loading took 255 to 286 ms and GPU upload took 177 to 361 ms.

**TT wheels** (`D_RIM_*` nodes in `TT_Cpe_QS.3DD`, model space) have centres at x = ±0.725, y = 0.113, z = +1.105 (front) and -1.218 (rear), giving a wheelbase of 2.323 and track of 1.451. The model faces +Z. The `D_RIM_*L` nodes lie on the +X side, so left and right in their names are reversed relative to rendered coordinates (observation only, no interpretation). The centres are only 0.113 above the model origin. The origin is off the ground, the centre height gives no plausible radius and the inspection radius of 0.32 m is used (`radius_source: "inspection"`). The earlier viewer placed the origin at spot height, drawing the car about 0.2 m too low if the actual radius is near 0.32 (tyre radius is not read).

**Step counts met.** Simulating 60 s without a window gave 5 400 physics and 3 600 logic ticks at 30, 144 and 1 000 frames per second, or 90.000000 physics ticks per active second, with no final backlog. At 30 frames per second there were 2, 3 or 4 physics ticks per frame (600 frames each), at 144 zero or one and at 1 000 zero or one. With `--autodrive`, position, orientation and **final image hash were bitwise identical** at all three rates. Hashes were `972f7e847a4fdbb6` at 60 s (ending on return to start) and `75380f4c2bd3c141` at 59 s (moving, 755.5 m travelled). Step time for vehicle and camera was 1.1 to 1.3 µs at p50, 2.2 to 2.9 µs at p99 and 15 µs maximum.

**Windowed results** (1 280 x 720, 30 s, real clock)

| Measurement | Vsync off, `--autodrive` | Vsync on, `--virtual-pad` |
| --- | --- | --- |
| Frames | 89 204 (2 987 per second) | 4 790 (160 per second) |
| Interval p50 / p95 / p99 | 0.316 / 0.438 / 0.479 ms | 6.250 / 6.278 / 6.300 ms |
| Maximum interval | 1.32 ms | 6.40 ms |
| CPU time per frame, p50 / p99 | 0.316 / 0.479 ms | 6.250 / 6.300 ms |
| Physics steps / expected (active time) | 2 699 / 2 699 (29.9998 s) | 2 699 / 2 699 (29.9945 s) |
| Physics steps per frame | 0 or 1, 12 on the first | 0 or 1, 6 on the first |
| Step time, p50 / p99 | 2.9 / 5.3 µs | 3.2 / 5.2 µs |

The interval runs between frame starts, discarding the first interval. CPU time runs from frame start until `present_async` returns, with up to three submissions in flight. GPU time was not measured. The first frame (swap chain and pipeline creation, 134 ms and 68 ms CPU) catches up all due ticks at once with no subsequent backlog. The tick count equals `floor(active time x 90)` in both cases.

**Gamepad.** With `--virtual-pad`, the virtual SDL device "TDU-Recompilation scripted pad" was recognised, selected for driving and read each frame (8 640 of 8 640 frames headless, 4 792 windowed, with 5 868 and 3 248 SDL events). The car travelled 943.5 m headless and 404.7 m in 30 s windowed. RB (view) and Back (return) were received and counted once each per cycle.

**Driving on terrain.** In 60 s of `--autodrive` the car covered 756 m, peaked at 109.5 km/h and changed gears 21 times (`AdaptiveAutomatic` and reverse). All four wheels touched ground on 82% of steps and none on 5% (off-road jumps over crests above 90 km/h). There were no edge rejections or rollovers. An earlier version without righting assistance or a load cap ended upside down. The trace showed a jump off a crest at 93 km/h, 0.6 s airborne and a one-wheel landing at 25° tilt. The two safeguards described in [drive_vehicle.md](drive_vehicle.md) followed that measurement. Visual inspection of offscreen images showed the body upright on its wheels at rolling height with rims in place. Far and bumper views were inspected.

**Viewer regression check.** After moving the shared code, `tdur_view_world --headless --size 1024` rendered the same image as before, 721 571 nonblack pixels with hash `89bc2d99e8f4bc65`.

**CTest tests** (x64, Release) passed 11 of 11. These included `fixed_step_pump_service` (235 749 checks), `native_drive_loop_frame_rates` (10, full loop on synthetic terrain, bitwise identical at 24, 60, 144, 500 and 1 000 frames per second and with irregular frames of 1 to 46 ms), `drive_vehicle_inspection_model` (66), `chase_camera_policy` (26), `terrain_field_ground` (24), `drive_commands_bindings` (35) and existing tests `fixed_step_simulation_calendar`, `adaptive_automatic_driving_policy`, `world_zone_assembly`, `controller_context_bindings` and `sdl_gamepads_virtual`.

## Car data

The client now tunes the model with the row for `--vehicle` in `TDU_CarPhysicsData`, its `.btrq` torque curve and tyres ([car_tuning.md](car_tuning.md), [car_physics.md](car_physics.md)). Options `--strict-data`, `--inspection-tuning`, `--drag-reading`, `--car-id` and `--db-language` change that choice. The JSON report includes a `car_data` section (status, fields and sources, notes). Only the sixteen bytes of the format constant are read from the executable. `--inspection-tuning` reproduces the headless 144 frames per second test above bit for bit. See [car_tuning.md](car_tuning.md) for measurements using car data (TT, Alfa_GT, F430_Cpe).

## Engine sound

The client opens `Sound/Vehicules/<vehicle>_audio.bnk` read-only (`--audio-bank` for another path). The client constructs the name. The strings `Sound\Vehicules\`, `_audio` and `.bnk` occur in the game's `.rdata` but the code assembling them has not been read. The bank provides `CarVSTConfig.xmb` ([xmb_document.md](xmb_document.md), [vehicle_sound.md](vehicle_sound.md)) and its ADPCM waves ([wave_adpcm.md](wave_adpcm.md)). Each physics step feeds inspection vehicle rpm and torque to curve indices 0 and 3. The added telemetry field `engine_torque_nm` holds engine torque for the step, negative under engine braking and zero during shifts. Volume and pitch of the eight engine sounds come from `0x007D2E20`. Playback uses the policy in [vehicle_sound_mixer.md](vehicle_sound_mixer.md) and output in [wasapi_output.md](wasapi_output.md). The client plays the starter (`StartEngine`) once at launch and holds the last sound values during pause. With no output endpoint, driving continues silently and the report gives the reason. The same applies if the bank inferred from `--vehicle` is missing or rejected (`audio.enabled` false, `audio.error` gives the reason). Failure with an explicit `--audio-bank` or requested `--audio-wav` remains fatal. A block rejected by the reader for a nonfinite value is silent, counted in `render_errors` and its first error reported in `first_render_error`. Options include `--audio-gain` (default 1) and `--no-audio`. Output files (`--audio-wav`, `--trace` and `--output-bmp`) use `CREATE_NEW` for new files only. Existing files are never overwritten, even if they appear during the run.

Without a window, sound is rendered after the drive without playback. Each physics step holds one value over its share of samples at 48 kHz. `--audio-wav <new.wav>` writes the result.

Measurements on 02/12/2026 used the local copy read-only.

- Sound loading took 4 ms and decoded 575 796 samples. Of the TT's 38 sounds, 8 looped (engine), 1 was triggered and 29 belonged to the unloaded shared bank.
- Headless, 60 s of `--autodrive` gave 5 400 ticks, 2 880 000 stereo samples, **the same WAVE hash at 30, 144 and 1 000 frames per second** (`e929fc1717f11aca`) and the same image as before (`972f7e847a4fdbb6`, 755.99 m travelled, adding torque telemetry does not change driving). Peak was 0.792 with no clipping, 87 voice starts, 85 stops and at most 5 voices. Energy per 100 ms window followed the throttle trace (correlation 0.74).
- In the final windowed build, WASAPI playback (2.67 ms period) kept up with physics (1 799 of 1 799 ticks in 20 s, 1 349 of 1 349 in 15 s). The starter played without empty buffers or errors. From command (rpm and torque for one step) to device clock, p50 ranged from 7.1 to 14.2 ms across four launches with a maximum of 17.3 ms. At the standard 10 ms period p50 was 16.7 ms (details in [wasapi_output.md](wasapi_output.md)). With `--virtual-pad` the virtual pad drove while sound followed.
- After hardening (rejecting nonfinite values, nonfatal default bank, file creation with `CREATE_NEW`), headless tests gave the same WAVE hash (`e929fc1717f11aca`) and image (`972f7e847a4fdbb6`) at 30, 144 and 1 000 frames per second. WAVE, BMP and trace were byte-for-byte identical to earlier outputs. No sample was nonfinite. Existing `--audio-wav` and `--trace` files were rejected. With a bank root lacking `Sound` (junctions to the local copy except `Sound`), the client drove silently and reported `Bank Sound/Vehicules/TT_Cpe_QS_audio.bnk: Cannot open bank for reading`. A missing `--audio-bank` or `--audio-wav` without a bank stopped the client (code 1).

No listening comparison with the game was made in this work. Only the measured path above is established.

## Car data and sound together

The sound measurements above used its inspection values, restored by `--inspection-tuning`. After integration, the model tuned with car data supplies rpm and torque for sound by default. Headless tests on 02/12/2026 used 60 s of `--autodrive` with the TT and the local copy read-only. Criteria were set before measurement.

- With `--inspection-tuning` at 144 frames per second the image (`972f7e847a4fdbb6`, 755.99 m) and WAVE hash (`e929fc1717f11aca`) matched the earlier sound test.
- With data (`car_data.status` = `car-data`), the image matched the earlier car data test (`63399ea806eb2c63`, 989.17 m), with 5 400 ticks and sound rendered. The WAVE hash `44d67c50f1667836` was identical at 30, 144 and 1 000 frames per second. No sample was nonfinite or clipped.

## Limits

This program is not the game. Vehicle behaviour differs from TDU because the original Havok integration, tyres, transmission and cameras have not been reconstructed. It lacks object collisions, physical roads distinct from terrain, traffic outside the `--traffic` option (new policy) and any interface beyond the HUD. Sound is limited to the car engine without 3D or reverb. The zone is fixed without streaming. A rejection stops the car at the edge of loaded ground. Nobody operated a physical gamepad during these tests. The virtual pad exercises the SDL path. None of this program has been seen in the official game. This component was tested outside the game.
