# Performance panel

A new feature of the mod, not a routine of the game. It draws over the picture
of the game: the frame rate, the memory of the card and what limits the game.

This repository holds the part that decides and draws, `perf_panel_core` and
`perf_panel_font`, with its test. The part that joins it to the game (texture,
keys, measuring thread) is not published here yet.

## What the player sees

- `F9` changes the view (hidden, simple, full). `Shift+F9` writes a text
  report on the computer. Both are read only while the game is in front.
- `TDUR_PERF_PANEL` (`off`, `simple`, `full`) gives the view at the start.
  Absent, nothing is installed: no hook, no thread, no work per frame. The
  launcher offers it as `display.performance_panel`.
- The figures are taken once per second and the picture of the panel changes
  four times per second.

## Where the figures come from

| Figure | Source |
|---|---|
| Frames per second, 1 % low, longest frame | time between two presentations asked by the game |
| Video memory used and its limit | `QueryVideoMemoryInfo`, local group: `CurrentUsage` and `Budget`, what Windows grants the game now, not the size of the card |
| Memory shared with the card | same call, non-local group |
| Shares of the bar | estimates: dimensions, format, levels and samples of each resource at its creation |
| "Driver, other" | used memory minus the shares; never hidden when the sum is off |
| Card load | Windows counters `GPU Engine` of the process |
| Busiest thread | thread times of the process |
| "VRR possible" | the presentation allows it; Windows does not confirm that the screen follows, so the panel never says "active" |

A measure that is missing is shown as such, never invented.

## The wait in the presentation

Measured in the game on 25 December 2026, direct renderer, no cap: the game
thread took 95 % of a core, but 23 % of its samples were in short sleeps made
in a loop by the AMD driver under `Present1`. Windows counts them as work. The
direct renderer counts the cycles of each `Present1` (`present_wait.hpp`) and
the panel takes them out of the load of the thread. The bridge (D3D9On12) is
not corrected: its presentation also does real work.

## One line per minute

While the panel is armed, shown or hidden, the journal of the game gets one
`play-minute` line per minute: frames per second, 1 % and 0.1 % lows, longest
frame, busiest thread, processor, card, memory, what held the frames back most
of the time, game mode and car model. Never the profile, a place or money.
Hidden, the machine is read every five seconds and nothing is drawn. The
line stays on the computer of the player, who alone may post the report made
by the launcher.

## Order at the end of the device

The panel holds references on the game's device. At the last `Release` of the
game, and before every `Reset`, it lets them go first, then the glyph atlas
and the flip-model presentation follow their existing rules.

## Limits

- Seen in the game on 24 December 2026 with the full view, on the usual
  renderer and on the direct one, through the home, the garage, the road, the
  map, a race, the pause, the options and QUIT, with a virtual controller.
  Video memory: 0.7 GB in the panel, 720 MB in Windows.
- Criteria set before the measurement and still open: at most 0.2 ms more at
  the median with the full view, frame rate within 2 % of an independent tool.
- Resources created by the game before the hooks are installed fall under
  "driver, other".

## Test

`observation_perf_panel`: figures, verdict held over several measures, sizes by
format, video memory over its budget, drawing with the letters of Windows.
