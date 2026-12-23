# Native x64 client driving HUD (gauges, gear, minimap)

## What the client does

`tdur_drive_world` ([native_driving_client.md](native_driving_client.md)) now draws the driving HUD over the scene directly in D3D12 using game interface data opened read-only (`src/native_hud.hpp`).

1. `FrontEnd/HiRes/GAUGES.bnk` contains movie `GAUGES.vmf` (external gauges for all cars, one labeled frame per style) and its `fla_*.2db` images including the `Digital` font atlas.
2. `FrontEnd/HiRes/Gauges/<car>.bnk` (`TT_Cpe_QS.bnk` for the Audi TT, otherwise `Hud01.bnk`, as in `6EC270`) contains `hud.ini` (style, needle ranges), `NEEDLE.2db` and `EXT_RPM.2db`.
3. `FrontEnd/HiRes/hud.bnk` contains movie `hud.vmf`. Only its `/HUD/minimap` subtree is drawn.

For each client frame the vehicle provides speed, rpm, gear, distance, position and heading. The `MngHud.cpp` routines implemented in [hud_gauges.md](hud_gauges.md) calculate text, angle and frames. [vmf_static_scene.md](vmf_static_scene.md) evaluates the movies (shapes and fonts from [vmf_shapes.md](vmf_shapes.md)). [hud_overlay.md](hud_overlay.md) draws triangles after the scene in the same frame.

```powershell
tdur_drive_world.exe --game-dir "<game copy>" [--no-hud] [--no-minimap]
tdur_drive_world.exe --game-dir "<game copy>" --headless --autodrive --seconds 20 --size 720 --width 1280 --output-bmp <new.bmp>
tdur_inspect_hud.exe --bank-root "<copy>\Euro\Bnk" --corpus
tdur_inspect_hud.exe --bank-root "<copy>\Euro\Bnk" --car TT_Cpe_QS --rpm 3500 --speed-kmh 87 --gear 3
```

## Placement read from the movies

Positions come from movie placements composed up to the root and mapped to the screen by the inverse of projection `9BED50`. The client does not choose them. For the Audi TT the `GAUGES.vmf` root uses frame `on_stop`, `/HUD` uses frame `16_9` (window wider than 4:3) or `4_3`, and `/HUD/compteur_ext` uses the frame labeled `TT_Cpe_QS` (frame 62 of sprite 751), as the movie does when the game sets the style read from `hud.ini`.

## Declared policies

The policies in [hud_gauges.md](hud_gauges.md) and [vmf_static_scene.md](vmf_static_scene.md) apply with these additions.

- **Minimap**. The frame, shadow and cursor come from `hud.vmf`. The native map the game draws in `mmap_lure` (`6E7000`, zoom levels, GPS layers) has not been reconstructed. In its place the client draws road triangles from the loaded area, viewed from above with vehicle heading up, extending 150 m on either side of center, on a dark background clipped to the `mmap_lure` rectangle. The movie cursor sits at the center (properties `_x`, `_y`). Mission markers, distances and GPS arrows are hidden (no data).
- `HiRes` banks are selected at load time (default window width of 1 280 or the requested width in headless mode).

## Results on 02/12/2026

Game copy (PC MC 1.66 A, read-only), RX 6950 XT, 64-bit process, spot `EPH_L1A` number 0, Audi TT.

**TT layout** (`tdur_inspect_hud --car TT_Cpe_QS`, 1 280 x 720, 16:9). Bank `TT_Cpe_QS.bnk` (no fallback), style `TT_Cpe_QS`, `exterior_rpm` = `0, 7000, 0, 235, -1, -1`. `NEEDLE`, `EXT_RPM` and `INT_RPM` present. The gauges are at bottom right. Dial `c_ext` at `x 998.3..1 213.8`, `y 443.3..658.7`, speed digits at `x 1 078.7..1 127.6`, `y 605..640`, gear at `x 1 093.6..1 106.1`, `y 494.4..529.4` and odometer strip at `y 659.8..687.8`. There are 156 vertices, 11 draws, movie images 14, 19, 21 and 845 (`Digital` font atlas), substitutions `EXT_RPM` and `NEEDLE`, no missing glyphs or textures.

**Offscreen images checked** (`--headless --autodrive --size 720 --width 1280`, visual inspection)

| Time | Speed | Engine speed | Needle | Text | Hash |
| --- | --- | --- | --- | --- | --- |
| 8 s | 99.97 km/h | 4 741 rpm | 159.18 degrees | `099`, `3`, `00000000` and `1` | `d67ba1a857cdad0c` |
| 20 s | 11.14 km/h | 1 750 rpm | 58.75 degrees | `011`, `1`, `00000000` and `2` | `88858db19c7ed1cd` |

In both images the needle points to the `EXT_RPM` dial mark corresponding to engine speed (about 47 and 17.5 in hundreds of rpm). The `hud.ini` range, `6EA720` interpolation, `442D40` rotation and starting orientation set in the movie agree. Digits and gear are readable in their boxes. The minimap shows its frame, a road and the centered cursor. The 20 s image is bit-identical across runs.

**Windowed** (1 280 x 720, 12 s, `--autodrive`, no vsync). 15 256 frames, 1 278 per second, interval p50 / p95 / p99 / max of 0.705 / 1.052 / 1.120 / 1.783 ms. Building the HUD (two movies, road map, 75 946 road triangles in the grid) took 0.40 ms at p50, 0.69 ms at p99 and 0.84 ms maximum per frame. An early version traversed all of `hud.vmf` and lowercased paths on every comparison, taking 2.9 ms at p50. The second version prunes branches outside the requested subtree and lowercases keys once.

**Nothing changes without the HUD**. `tdur_drive_world --headless --autodrive --seconds 60 --no-hud` returns its previous hash `972f7e847a4fdbb6` and `tdur_view_world --headless --size 1024` returns its previous hash `89bc2d99e8f4bc65` (721 571 pixels) with the `MeshViewer` hook in place.

**Corpus**. Visual definitions from all 20 PC movies in `FrontEnd/HiRes` decode without rejection ([vmf_shapes.md](vmf_shapes.md)).

**CTest runs** (x64, Release). `vmf_shapes_definitions`, `hud_gauges_mnghud`, `vmf_static_scene_frames`, `d3d12_hud_overlay_hardware`, `d3d12_hud_overlay_warp` and the reused tests `vmf_display_data`, `vmf_transform`, `native_drive_loop_frame_rates`, `d3d12_mesh_hardware`, `d3d12_mesh_warp`, `d3d12_textured_mesh_hardware` and `d3d12_textured_mesh_warp` passed, 12 out of 12.

## Limits

Component tested outside the game. Nothing was observed in the official game. The HUD differs from the original movie player's output. No scripts run, masks are not applied, text is left-aligned, the minimap differs from the game's map and cockpit gauges are unsupported (no interior view in this client).
