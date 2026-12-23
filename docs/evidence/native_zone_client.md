# Native x64 client drawing an Oʻahu zone and vehicle directly in D3D12

## What the program does

`tdur_view_world` (source `src/world_viewer_main.cpp`, target in `tests/render`) is an x64 test application. It opens the player's local copy read-only and writes nothing to it.

1. It reads the level spot table ([world_spots.md](world_spots.md)) and selects a spot by suffix and index (first `EPH_L1A` by default) or uses a supplied centre.
2. It places sectors in the selected disc with reconstructed routine `705190` ([world_zone.md](world_zone.md)) and reads their terrain ([terrain_heightmap.md](terrain_heightmap.md)), material and roads (`-O.3DD/3DG/2DM`, [scene_3dd.md](scene_3dd.md)).
3. It assembles vehicle `Vehicules/TT_Cpe_QS.bnk` (Audi TT quattro sport) at the spot with materials and textures ([native_material_inspection.md](native_material_inspection.md)), then adds rims `Vehicules/Rim/Audi/TT_Cpe_QS_F_01.bnk`.
4. It draws everything with `NativeDevice` and `MeshViewer` in D3D12 without D3D9 commands or translation. It reads the offscreen render back to the CPU, then unless `--headless` is set, opens a window with a free camera or scripted orbit and measures frame times.

```powershell
tdur_view_world.exe --game-dir "<game copy>" --headless --size 1024 --output-bmp <new-file.bmp>
tdur_view_world.exe --game-dir "<game copy>" --fly --seconds 20 [--radius 1600] [--vsync]
tdur_view_world.exe --game-dir "<game copy>" --seconds 120
```

In the window, use W/S/A/D to move and strafe, Q/E to descend and rise, the arrow keys or a right-button drag to look around, Shift for speed and Escape to quit. `--camera X,Y,Z,yaw,pitch` sets the offscreen camera. The program creates the BMP only if it does not exist. The JSON report on standard output lists sectors, edges, parts, rejections, textures, load and upload times, image coverage and hash, and frame times.

## Declared inspection policies

None of these policies is claimed to be a recovered game rule.

- The viewer uses flat lighting based on derivatives, a single pipeline without transparency or alpha testing, LESS depth testing and no culling.
- The free camera has a 60° vertical field of view and planes at 0.25 and 8 000.
- For the vehicle, draw single-entry nodes except `D_*` objects and `*_LR` objects whose `*_HR` is drawn. For multi-entry nodes, use `*_HR` or skip the node (3 skipped on the TT). The game's LOD selection is absent.
- Place root instances from the rim bank at vehicle `D_RIM_*` nodes with their composed matrix, without mirroring on the right. Tyres are not drawn.
- Use a solid colour for parts without a resolved texture and a transparent border colour for border-mode samplers.
- Decode textures to RGBA8 (at most 1 024 per side, mips limited by the viewer budget).
- The DXIL cache is unused. The link between a material and a game program (two-key registry, VS/PS objects, [retail_shader_selection.md](retail_shader_selection.md)) is unproven. Choosing a program without it would be guesswork.

## Results on 02/12/2026

Local game copy (PC MC 1.66 A), RX 6950 XT, 64-bit process. Spot `EPH_L1A` number 0 is at (50 077.6, 46.45, 50 427.5), with terrain at 46.514 at that point.

| Measurement | Radius 800 | Radius 1 600 |
| --- | --- | --- |
| Sectors loaded | 9 | 22 |
| Triangles drawn | 1 245 369 | 2 998 285 |
| Draws | 212 | 325 |
| Textures (RGBA8) | 31 (52.2 MiB) | 48 (117.7 MiB) |
| Read and assembly / GPU upload | 181 / 185 ms | 378 / 341 ms |
| Frames in 20 s, 1 280 x 720 window, vsync off | 59 822 | 61 468 |
| Mean frames per second | 2 991 | 3 073 |
| Interval p50 / p95 / p99 | 0.346 / 0.425 / 0.469 ms | 0.306 / 0.426 / 0.474 ms |
| Maximum interval | 59.0 ms | 63.8 ms |

The interval is CPU time between two `present_async` calls with up to three submissions in flight. It bounds sustained throughput without isolating GPU time, which was not measured here. The first interval is discarded. The maximum remains unexplained. The camera followed a scripted orbit (`--fly`) around the vehicle with tearing allowed.

The default offscreen camera at 1 024 x 1 024 produced 721 571 nonblack pixels and hash `89bc2d99e8f4bc65`. WARP at 512 x 512 produced 180 390 pixels. Visual inspection showed terrain textured with its `-c` map and roads on the terrain aligned with the verges and plots on the map, including from above. The Audi TT was upright, to scale and on the ground, with windows, lights, plate, exhausts, callipers and rims. Roads accounted for 93 draws including 47 textured draws. The vehicle accounted for 106 draws including 48 textured draws, plus four textured rims. Unresolved stages retain a solid colour and are counted. As expected, the type 2 path (`MaterialTextureBindings`) rejects each terrain library before the type 1 policy textures it. At radius 1 600 the report lists three libraries rejected by `Material2DM` (two for nonempty MTPA or UVAA, one for PAR size) and one `-O` scene containing only `MBNA` and `REAL`. No substitutes are used.

## Limits

The driving client ([native_driving_client.md](native_driving_client.md)) now shares the loading code in `src/native_zone_scene.hpp`. The 1 024 x 1 024 reference image is unchanged (721 571 pixels, `89bc2d99e8f4bc65`). Measurements also put the TT rim centres only 0.113 above the model origin. At spot height this program draws the car about 0.2 m too low if the tyre radius is near 0.32 (it is not read).

This program is not the playable client. It lacks houses and placed objects (`Spots` banks, `.pmi` files), vegetation, water, sky, lighting, shadows, transparency, tyres, interior, physics and game inputs. The spot is a parameter. No house is read from a player profile. None of this rendering has been seen in the official game. The component was tested outside the game.
