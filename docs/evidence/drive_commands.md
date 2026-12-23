# Native client driving controls

## Status and sources

Module `tdur_drive_commands` in `include/tdur/input/drive_commands.hpp` and `src/input/drive_commands.cpp` builds only with SDL3 (transport headers). It connects the SDL transport ([sdl_gamepads.md](sdl_gamepads.md)) and control profile ([controller_bindings.md](controller_bindings.md)), both already built and tested, to the simulation. It reads the profile's `basic_driving` context from the Xbox 360 manual. **Dead zones, combining sources, keyboard layout and gamepad selection are new project policies.** No game calibration or dispatcher has been recovered here.

## Contract

- `evaluate_pad(profile, controls)` takes the source with the largest magnitude for each action (scale for a button, value times scale for an axis). It removes dead zones and rescales the range, using 0.10 for steering, 0.03 for triggers and 0.20 for looking around. Pedals use only positive input. A negative value neither brakes nor accelerates. An action rejected by the context raises an error instead of silently returning zero.
- The default profile uses left stick X for steering, RT for throttle, LT for brake and reverse, X for handbrake, Y and B for shifting up and down, RB for view, LB for rear view, right stick X to look around, Back to return to the road and Start to pause. Custom settings (`with_overrides`) apply exactly, including unbound actions.
- `evaluate_keyboard(keys)` provides fallback controls for the test client. W/S or arrows operate pedals, A/D or arrows steer, Space applies the handbrake, E/Q shift gears, C changes view, B looks back, R returns to the road and P pauses.
- `combine(a, b)` keeps the largest values and all presses.
- `select_driving_pad(snapshot)` selects the last pad to receive deliberate input if still connected and recognised, otherwise the first recognised pad.
- `DriveCommandLatch` calls `observe` each frame and `publish` at each logical step of the fixed schedule. Held controls use the latest reading. Each rising edge of a press action counts once even if released before the step. `neutralize` clears everything on disconnect or remapping.

## Tests

CTest `drive_commands_bindings` (target `drive_commands_test`) uses synthetic controls without opening any SDL device. It checks the Xbox 360 profile action by action, dead zones and rescaling, rejection of a 0.99 dead zone, a custom profile (throttle on A, handbrake unbound), two steering sources, ignored negative pedal input, keyboard, combination, pad selection (last active, unrecognised, disconnected) and latch (short press delivered once, held press counted once, three quick presses, neutralisation).

The client tests the real SDL path including events with a virtual SDL gamepad ([native_driving_client.md](native_driving_client.md)).
