# Native client chase camera

## Status

Module `tdur_chase_camera` in `include/tdur/game/chase_camera.hpp` and `src/game/chase_camera.cpp`. **This is a new camera policy. The game camera has not been reconstructed.** The original settings for distances, springs, collisions and interior views remain unknown. The three views and their constants are inspection choices. The camera advances at fixed physics steps and is sampled as a timestamped pose ([fixed_step_pump.md](fixed_step_pump.md)). Its motion is independent of display rate.

## Contract

- `cycle_view` cycles through far chase (6.8 m behind, eye at 2.1 m), near chase (4.6 m, 1.55 m) and bumper (fixed to the body, 1.9 m ahead of the origin and 0.75 m high).
- Chase distance stays fixed. Only yaw follows body yaw with a 0.22 s time constant along the shortest path across ±pi. Eye height follows with a 0.15 s time constant and a maximum difference of 2 m. These exponential filters compose exactly. Two half steps equal one full step.
- The right stick looks up to ±90°. Rear view turns halfway around. The bumper view turns around the vertical body axis.
- The eye stays at least 0.5 m above the ground supplied by the `CameraGround` port (the client's terrain field).
- `reset` moves behind the body without smoothing at startup or on return to the road. Nonfinite arguments or a step outside (0, 1] s are rejected without changing anything.

## Tests

CTest `chase_camera_policy` (target `chase_camera_test`) checks placement after `reset`, exact distance at 70 m/s for 5 s, yaw time constant, catch-up, independence from time subdivision, crossing ±pi, rejection of a 10 s step, rear view, looking right, near and bumper views, cycling, vertical lag and its limit, clearance over a wall, rejection of a nonfinite target without side effects and linear pose blending.
