# Preparing and presenting the direct renderer

The direct renderer is our own Direct3D 9 device on Direct3D 12
([d3d9_device.md](d3d9_device.md), [d3d9_drive.md](d3d9_drive.md)). This page
covers its preparation on the player's computer and the end of each frame.
Everything here is a policy of this project, not a routine of the game.

## Preparation of the programs

- The launcher option is off by default. When on, the launcher translates the
  graphics programs of the player's own copy before the first game and shows
  its progress. Cancelling keeps the finished work; this game then uses the
  usual renderer, as after an error. The saved choice stays for the next game.
- `prepare_cache` reads the page of the PE headers, then only `.rdata` and
  `.data`. It refuses protected addresses, the folder of the game, Documents
  and Git trees. Nothing derived from the game is distributed.
- The programs are compiled by `d3dcompiler_47.dll`, which comes with Windows.
  Developers can still use DXC through `tdur_sm2_cache` without `--fxc`.
- The result is one indexed file, `programs.bin`, written last by an atomic
  rename. Its table holds names, offsets, sizes and SHA-256 digests. An
  interrupted preparation resumes after checking every finished block. A
  single damaged block is replaced on its own. The digests find accidental
  damage; they do not authenticate anyone.
- A valid cache is reused when the version of the translator and the identity
  of the files (volume, identifier, length, times) are unchanged. Otherwise
  the complete check runs again.

Measured on one computer on 24 December 2026, x64 Release, 4,470 programs and
39,275 entries: 96.0 s for a first preparation with the compiler of Windows,
then 15 to 19 ms for each reuse. Eight pictures drawn by both compilers on the
software adapter are identical byte for byte. These synthetic scenes do not
cover every program of the game.

## End of a frame

1. The host prepares its overlay outside the lock of the device (`overlay`).
2. The device submits the frame and finishes a capture when one is asked.
3. The frame cap waits (`pace`), under the lock. It must not call the device.
4. The time is read, then the frame is presented by a single `Present1`,
   full frame, never repeated after an error.

One clock drives the frame cap, the performance panel and the log: the entry
into the presentation. The interval between two entries holds the previous
presentation and its wait for a place in the queue, then the work and the cap
of the current frame. The panel shows the last finished measure, one frame
late.

The swap chain allows two frames in the queue. The device waits on its latency
object before the first frame too, as DXGI asks.

## Reading the log

`d3d12-direct-interval` gives, for each block of 256 frames, the parts of the
one frame found at the 99th percentile. It pairs with `d3d12-direct-census`
by `block`.

- `dxgi_us` and `latency_us`: the previous presentation and its wait.
- `cap_us`: the frame cap. `work_us`: the rest of the interval.
- `capture_us`, `resource_us`, `pipeline_us`, `begin_us` and `flush_us` detail
  a part of that rest. Do not add them to the total.

## In the game

On 24 December 2026, on a trial copy at 2560 x 1440, the menus, the garage,
the road, the map and a race were faithful on this renderer. OBS 33.0.1, opened
after the game, captured it complete. On the road, with the first wait added,
the median frame went from 6.86 to 6.64 ms and the 99th percentile from 13.9 to
12.4 ms. This is one drive on each side, an indication and not a benchmark.

Still to be checked: OBS opened before the game, other overlays, a change of
size during a capture, other graphics cards.

## Tests

`sm2_cache_recovery`, `d3d9_dev_logic`, `d3d9_dev_warp`, `d3d12_core_logic`,
`d3d12_core_warp` and `launcher_ui_model`. None of them starts the game.
