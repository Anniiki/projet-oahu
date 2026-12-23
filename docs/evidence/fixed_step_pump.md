# Native client fixed-step loop and timestamped poses

## Status

Module `tdur_fixed_step_pump` in `include/tdur/game/fixed_step_pump.hpp` and `src/game/fixed_step_pump.cpp`. **This is new project policy. It is not a game routine.** It feeds the existing `FixedStepScheduler` ([fixed_step.md](fixed_step.md)) from native client frames without changing its schedule. Physics runs at **exactly 90 Hz** by design (90.909 Hz, a period of 11 ms, is rejected). Logic runs at 60 Hz and precedes physics at shared deadlines.

## Contract

`FixedStepPump::pump(interval, pause, sink)` passes the interval from a single monotonic clock to the scheduler, then runs up to `max_ticks_per_pump` due ticks (24 by default), calling `FixedStepSink::logic_tick` or `physics_tick` in schedule order. Remaining ticks stay due and visible in the snapshot. No time is dropped or clamped. A rejected interval (negative or overflow) changes nothing and runs no tick. Each tick is reserved before the call. If the sink throws, the tick remains consumed as required by the scheduler contract and is never replayed.

The counters (`stats()`) give the call count, ticks in each domain, maximum physics ticks per call, calls leaving a backlog, largest physics backlog and a histogram of physics ticks per call (0 through 6, then 7 or more).

`PoseHistory<Pose, N>` keeps an object's timestamped poses in an N-slot ring (time is the tick deadline in seconds). `sample(time, blend)` interpolates between the two poses bracketing the time. Outside the stored range it holds and flags the nearest pose (`held`) without extrapolation. A timestamp that does not advance, or `invalidate()`, starts a new history (teleport or return to the road). Presentation samples the poses at the scheduler's shared `presentation_seconds` time and never writes to the simulation.

## Tests

CTest `fixed_step_pump_service` (target `fixed_step_pump_test`) uses synthetic integrators only.

- Running for 120 s at 20, 60, 144, 240, 500 and 1 000 frames per second gives 10 800 physics and 7 200 logic ticks at each rate, exact k/90 s deadlines (2k quanta out of 180), schedule order and bitwise identical final states across rates.
- Linear motion sampled at presentation time is accurate to 1e-9 every frame with no held pose.
- At 60 frames per second, frames have one or two physics steps in equal numbers. At 144 they have zero or one.
- Running 91 frames of 11 ms (1.001 s) produces 90 ticks rather than 91. The first deadline is beyond 11 111 111 ns and reached at 11 111 112 ns.
- Irregular frames from 2 to 37 ms over 60 s yield 5 400 physics ticks.
- A 2 s stall with a budget of 8 runs 8 ticks, leaving 292 visibly due and no presentation time while behind. Catch-up takes 38 calls without adding time. Only wall time advances during pause.
- Tests also cover rejection (zero budget, zero frequency, negative interval without side effects), a sink exception and the pose ring (bracketing, holding, capacity, reset).

See [native_driving_client.md](native_driving_client.md) for measured results.
