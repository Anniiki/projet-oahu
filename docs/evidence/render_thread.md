# Direct renderer on its own thread

Declared new policy of this project: the original game makes all of its
Direct3D 9 calls on a single thread. It is on with the direct renderer of the
launcher, itself off by default (`DirectOptions::render_thread`). The launcher
asks for it with `TDUR_D3D12_QUEUE=3,2,thread`, read by the part of the mod
that is not published here.

## Why

Profile of the game thread while driving, direct renderer, 24 December 2026:
35% game code, 21% our renderer, 11.5% graphics driver. Around 3,900 draws
and 3 ms of D3D9 methods per 6 ms frame.

## Measured in the game

25 December 2026, same straight road, no frame cap, 2560 x 1440, 4x, one run of
each, game in the background: one thread, 120 frames per second (median 7.5
ms); two threads, 179 (median 5.1 ms). Work of the game thread per frame: 8.1
ms, then 3.3 ms. The same day, a complete run with a simulated controller
(menus, garage, road, map, race, options, exit) showed no picture defect to the
eye. One computer only, with an AMD card.

## How it works

- `CallQueue`: an 8 MiB ring buffer, single producer, single consumer. Calls
  execute in the order the game made them.
- `ThreadedDevice` is given to the game. It queues states, constants, draws,
  `Clear`, `StretchRect`, `UpdateSurface`, `UpdateTexture`, `ColorFill` and
  `Present`. Several `Get` methods answer from the state last set, without
  waiting. The others first wait for the queue to drain, then run on the game
  thread with the rendering thread at rest.
- The game runs at most one frame ahead.
- Dynamic buffer locked with `DISCARD` or `NOOVERWRITE`: the game writes
  directly into the next version; the renderer adopts it in order.
- Rewritten static buffer (at most 1 MiB): starting from the third write lock,
  the game keeps its own copy (at most 16 MiB in total); the bytes of the
  locked range follow in the queue, in order. A driving trial showed three of
  these locks per frame: three waits.
- Block pool of the dynamic buffers: with two threads, every `DISCARD` takes a
  new block, and those waiting in the queue are not free yet. The game thread
  makes the missing page itself, within the same budget. It used to wait for
  the renderer, which freed blocks without ever growing the pool: nearly one
  wait per frame while driving (25 December 2026).
- `GetBackBuffer`, `GetSwapChain` and `GetDisplayMode` answer without waiting:
  the panel requests the first one on every frame, right before `Present`.
- A query (occlusion, event) answers "not ready" until the renderer has
  executed it; it never causes a wait.
- The final release of an object goes through the queue: no queued call can
  reference a destroyed object.
- A queued call that fails from lack of memory is dropped on its own and
  counted (`thrown`); the game continues.
- `Apply` and `Capture` on a state block are refused while another block is
  being recorded, as in Direct3D 9.
- Panel, frame cap and host policies stay on the game thread; test capture
  moves to the rendering thread.

## Declared limits

- A queued call always returns `D3D_OK`; a refusal is still counted and named.
- Ignored with `D3DCREATE_MULTITHREADED` (the game does not request it).
- The frame timestamp given to the panel is that of the second-to-last frame.
- Window left then resumed (Alt+Tab): the chain stays windowed and the device
  is not lost.
- Lost device: no panel and no frame wait. Rejected `Reset` parameters change
  nothing. A state block still open is dropped. A query answers
  `D3DERR_DEVICELOST` at once.
- A `Present` rejected by DXGI without losing the card is not reported to the
  game. The next frame is tried.

## Tests

- `d3d9_dev_call_queue`: ordering, payload data, full ring buffer, one-frame
  lead.
- `d3d9_dev_warp_thread`: the frame-by-frame comparison of `d3d9_dev_warp`
  against D3D9On12, with rendering on its own thread.

## Log

`d3d12-direct-thread`, every 256 frames: queued calls, full ring buffer
(`full`), wait due to the one-frame lead (`ahead_us`), flushes and their
duration, then the six methods that cause the longest waits
(`Name=flushes/microseconds`). A buffer lock reports its kind: `LockStatic`,
`LockVideo` (without copy), `LockSystem`, and for a dynamic buffer the cause:
`LockFirst`, `LockPlain` (no hint), `LockRoom` (pool budget reached),
`LockBounds`.
