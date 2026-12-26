# Our D3D9 device on D3D12 for menus

This work implements our `IDirect3D9` and `IDirect3DDevice9` on the D3D12 core in place of D3D9On12. This project platform code follows the public Direct3D 9 API. It reconstructs no game routines and reads nothing from the executable. It builds for Win32 (mod in the game process) and x64 (native client and tests).

A later change (`d3d9_scene.md`) connected resources to this device and removed some rejections below (scaled or converting `StretchRect`, `SRGBTEXTURE`, `SRGBWRITEENABLE` and recorded state blocks). This note describes the earlier menu implementation.

A later change ([d3d9_drive.md](d3d9_drive.md)) added volumes, instancing, queries, predefined state blocks, integer inputs, point sprites, indexed fans, depth comparison and copy draws to 4x colour targets, with a test running two threads on one device.

**Status of this tree.** The renderer, its tests and this note are published first. The part that connects them to the mod (startup option, hooks, their tests) arrives with the next mod update. Passages about the mod describe that version. In-game checks use a local trial tool.

**New project policy, off by default.** The mod uses it only with `TDUR_D3D12_DIRECT=menus` (observer option `--d3d12-direct menus` with `--sm2-cache`). Otherwise nothing changes.

## What exists

| Component | Files | Architectures |
| --- | --- | --- |
| D3D9 state translation (formats, declarations, render states, samplers, variants, fixed state, draw shapes) | `include/tdur/render/d3d9dev/d3d9_state.hpp`, `src/render/d3d9dev/d3d9_state.cpp` | Win32 and x64 |
| `IDirect3D9`, device, 2D and cube textures, surfaces, buffers, declarations, programs, swap chain | `d3d9_device.hpp`, `d3d9_device.cpp` | Win32 and x64 |
| Mod integration (next mod update) | Startup option, hooks and tests through the actual hooks | Win32 |
| Tests | `tests/d3d9dev_logic_test.cpp`, `tests/d3d9dev_gpu_test.cpp` | Win32 and x64 |

Target `tdur_d3d9dev` builds at the root (`x64-offline`) and in `mod/` (`mod-win32`, linked to the proxy display hooks). Root CTest tests are `d3d9_dev_logic` and `d3d9_dev_warp`. Mod tests are `d3d9_dev_logic_win32`, `d3d9_dev_warp_win32`, `observation_d3d12_direct_option`, `observation_d3d12_direct_captures`, `observation_d3d12_direct_off`, `_nocache` and `_invalid`.

## Programs and variants

The device reads tokens from `CreateVertexShader` and `CreatePixelShader` through the end token (SM2 and SM3 only, since SM1 tokens lack instruction lengths and are rejected). It decodes and translates them with the existing translator to obtain the constant count read, samplers and vertex program inputs. HLSL text is discarded. DXIL comes through a `ProgramSource` port.

- In the mod, `CacheProgramSource` reads `<cache>/sm2-t<version>/<sha256>[.clip|.alpha].dxil` in the layout written by `tdur_sm2_cache` and checks the container. It writes nothing.
- The x64 test translates programs and compiles them with the local DXC. It can write them in the same layout (`--write-cache`) for Win32 tests.

**Per-draw variant selection (new translation policy decided here)** uses vertex program `.clip.dxil` when any of the six `CLIPPLANEENABLE` bits is set and pixel program `.alpha.dxil` when `ALPHATESTENABLE` is true and `ALPHAFUNC` differs from `ALWAYS`. Otherwise it uses the base variant. The base is read at program creation. Other variants incur a file read on first use.

## What the device does

- **Pipelines** use the core key (programs, variants, input layout, rasterisation, depth, stencil, blending, target formats, samples), recomputed only when relevant state changes. Lookup uses an in-memory table then the core persistent library (`<cache>/pso-direct-win32.bin` in the mod). The library derives from game programs. The mod never writes it if the cache folder or any ancestor has a `.git` entry (memory-only pipelines, log line `d3d12-direct-pso-cache-off cache-in-git-tree`). The program source only reads.
- **Bindings** use the core constant ring for `b0` and `b1`, uploaded only when changed in the open batch. `b2` carries fixed state (viewport half pixel, clip planes, alpha test, fog). Tables hold 16 views (fence-retired descriptor ring) and 16 samplers (blocks cached by content, up to 2 048 descriptors, full GPU wait when exhausted). Only samplers read by the pixel program count.
- **Resources** include 2D and cube textures (memory copy in `LockRect` format, uploaded through the ring on unlock), MSAA render targets, depth, system memory surfaces and vertex and index buffers using core versions (`DISCARD`, `NOOVERWRITE`, copy on write). Released resources retire after the fence for recorded work.
- **Drawing** supports `DrawPrimitive`, `DrawIndexedPrimitive`, `DrawPrimitiveUP` and `DrawIndexedPrimitiveUP`. Non-indexed fans become indexed lists. `Clear` respects viewport and scissor bounds. `StretchRect` performs full MSAA resolve or same-size copy. The device supports `GetRenderTargetData` and whole-resource `ColorFill`, `UpdateSurface` and `UpdateTexture`.
- **Presentation** uses the core `FLIP_DISCARD` chain on the game window with latency 2 and interval from `PresentationInterval`. `Reset` resizes the chain and restores defaults. Every 600 presents a `d3d12-direct-cadence` line reports mean and maximum interval, draws per frame and rejections. After each displayed frame (`S_OK`, unoccluded), the host `presented` callback runs outside the lock and flags the first frame since creation or the last successful `Reset`. On destruction `destroyed` runs once the chain leaves the window.

## Public D3D9 contracts met

These rules come from public Direct3D 9 documentation, independently of the game.

- **`D3DCREATE_MULTITHREADED`**. A recursive device lock covers every method reading or changing shared state, including `Set*` and `Get*`, object reference counts and bindings (`AddRef`, `Release`, binding, unbinding and destruction), returning released resources to the device and counting rejections. Without the flag there is no lock. The `d3d12-direct-created` line logs requested behaviour flags (`behavior 0x...`). An in-game test will show which ones the game sets.
- **`D3DCREATE_FPU_PRESERVE`** (Win32). Without the flag, creation and each successful `Reset` set the calling thread's x87 word to single precision and round-to-nearest (precision and rounding fields only, SSE unchanged). No action is needed on x64, which has no x87 precision to set. Measured against D3D9On12 (see below).
- **Device loss**. A `Reset` failure after releasing buffers (swap chain, view or automatic depth rejected) leaves the device awaiting reset. `TestCooperativeLevel` returns `D3DERR_DEVICENOTRESET` until the next successful `Reset`. D3D12 device removal (detected by `GetDeviceRemovedReason` after a failed submission, present or list) is permanent. The result is `D3DERR_DEVICELOST`, including from `Reset`. In either state `Clear`, draws (counted as skipped), `StretchRect` and `ColorFill` succeed without doing anything, as in D3D9. `Present` and `GetRenderTargetData` return `D3DERR_DEVICELOST`. An unsupported automatic depth format is rejected by `Reset` before destroying anything (`D3DERR_INVALIDCALL`, device intact).
- **`LockRect` rectangle**. An empty, negative or out-of-level rectangle, or a BC rectangle off the 4 x 4 grid without ending at the level edge, is rejected (`D3DERR_INVALIDCALL`, named rejection) instead of returning a pointer outside the memory copy.

## Rejections and fallback

- **At creation** (`create_direct_device`), rejection covers missing window or program source, a multisampled back buffer or a format other than `X8R8G8B8` or `A8R8G8B8`, and failure of the D3D12 device, root signature, heap, swap chain or automatic depth. Our `IDirect3D9` then creates the D3D9On12 device through its inner `IDirect3D9`. The mod likewise continues on its usual D3D9On12 path. The log records `d3d12-direct-refused <reason>`.
- **After creation**, calls fail (`D3DERR_INVALIDCALL` or `D3DERR_NOTAVAILABLE`) or draws are skipped. Rejections are counted and logged once per name (`d3d12-direct-refusal <name>`). Named rejections cover fixed-function draws other than the form in [d3d9_drive.md](d3d9_drive.md), instancing (`SetStreamSourceFreq`), vertex textures, volume textures, state blocks, queries, scaled or converting `StretchRect`, formats outside `d3d9_state.cpp`, `UDEC3`, point `FILLMODE`, `SRGBWRITEENABLE`, SM1 programs, patches and palettes.
- Gamma ramp (the game's BRIGHTNESS slider). `SetGammaRamp` only acts in exclusive full screen. Both renderers present in a window, so they apply the ramp themselves in the last draw. Seen in the game on 25 December 2026: one power curve, the same on the three channels, with exponent 1/1.3 at the default setting. A ramp of another shape is rejected and counted.
- Ignored and reported with a counted rejection but no failure are `SRGBTEXTURE`, automatic mip generation (a single level 0 texture) and hardware cursor.

An exception during creation releases our device including D3D12 objects and swap chain before fallback on the same window.

**There is no fallback after creation.** The game retains our objects. Switching back to D3D9On12 during play would require recreating every resource on the other device under the D3D9 device loss contract. A rejection during play therefore shows in the image and log.

## Bridge policies applied to our device

With `TDUR_D3D12_DIRECT=menus`, `HookCreateDevice` tries our device before D3D9On12. Our device and D3D9On12 share the following policies.

- Window owner thread checks and one presenter per window. While our device holds a window the D3D9On12 path cannot use it, and vice versa.
- `on_device_created` runs on our device (background policy `TDUR_RETAIL_BACKGROUND`, `TDUR_RETAIL_FINISH_BAND` fix, language, graphics). Failure returns the error to the game without a device as on D3D9On12.
- `on_first_frame` (language and graphics seals) and `on_presented_frame` (physics context flush for graphics) are relayed through `presented`.
- Screen modes offered to the game use factory hooks rather than device hooks.

The `d3d12-direct-policies` creation line lists exclusions. They include `DisplayBackend` and `RenderParameters` (borderless window, exclusive mode, separate rendering window, immediate interval and frame cap, since our device presents on the game window at the game's `PresentationInterval`), window subclassing (cursor policy, window diagnostics) and device hooks (controller icons, resource metadata, frame profiling, `Reset` and `Present` instrumentation).

## Test outside the game with D3D9On12 as reference on WARP

`d3d9dev_gpu_test --warp` creates both the Windows D3D9On12 reference device and ours (through our `IDirect3D9` wrapping the same D3D9On12) on the same WARP adapter. It plays exactly the same D3D9 calls for a menu-like frame (320 x 240) on each, reads both buffers with `GetRenderTargetData` and compares them.

The frame includes linearly filtered alpha-blended `A8R8G8B8` textures, `DXT1`, `L8`, alpha test `GREATER 0x80` (variant `.alpha`), clip plane (variant `.clip`), render to texture followed by sampling, depth, face culling, a dynamic buffer with `DISCARD` then `NOOVERWRITE`, indexed static buffers with base vertex, a fan, indexed UP draw, scissor and a 4x MSAA target resolved with `StretchRect`. Programs were hand-written in the public token format.

**Criterion set in the test before the first measurement.** Mean RGB difference must be at most 0.5 (range 0 to 255), with at least 99.5% of pixels within 2 on every channel. Additional checks on our image alone cover counterclockwise face culling, half clipped by the plane, depth, scissor and texels discarded by alpha testing. Tests require zero rejections and skipped draws, fallback by our `IDirect3D9` to D3D9On12 without a program source, `Present`, `Reset` to 200 x 150 and readback of a cleared frame. Further checks toggle `Windowed` and back with `Reset`. A `Reset` failure is forced immediately after buffer release (`direct_device_fail_next_reset`, test injection never called by the mod, because measurements show neither WARP nor the D3D12 runtime rejects a 20000 x 150 swap chain). The test verifies reset-required state (`TestCooperativeLevel`, `Clear` and draw without effect, `Present` and `GetRenderTargetData` lost), then successful `Reset` and image readback. A texture released while bound (public count 0) is drawn and read back. The `presented` relay runs once per displayed frame with one first frame per cycle. Final `Release` reaches 0 and `destroyed` runs once. Fallback after our swap chain is created on the window uses an automatic depth accepted by D3D9On12 but absent from our table. The fallback D3D9On12 device clears, reads back and presents on that window. On Win32, x87 and SSE words after `CreateDevice`, `Reset` and `Present` without `FPU_PRESERVE` and after `CreateDevice` with it are compared with the reference. The preset criterion requires matching x87 precision and rounding fields and SSE word at all four points. Before each call the probe sets 64-bit precision and upward rounding.

## Measurements (02/12/2026)

Tests used AMD Radeon RX 6950 XT and WARP. As in the core tests, the D3D12 debug layer was missing and no validation checks ran. Rows were measured again on the final version except the core and translator row (code unchanged since the first pass).

| Build | Test | Result |
| --- | --- | --- |
| `x64-offline` | `d3d9_dev_logic`, `d3d9_dev_warp` (CTest) | 2 of 2 |
| `x64-offline` | `d3d9dev_logic_test` | 51 checks, 0 failures |
| `x64-offline` | `d3d9dev_gpu_test --warp` (DXC, cache written) | 44 checks, 0 failures |
| `x64-offline` | `d3d9dev_gpu_test --hardware --bench` | 45 checks, 0 failures |
| `x64-offline` | `d3d12_core_logic`, `d3d12_core_warp`, `d3d9_sm2_translation`, `d3d9_sm2_dxc_compile` (first pass) | 4 of 4 |
| `mod-win32` | `d3d9_dev_logic_win32`, `d3d9_dev_warp_win32` (cache from x64 test), `d3d12_core_logic_win32` | 3 of 3 |
| `mod-win32` | `d3d9dev_gpu_test --warp`, `--hardware --bench` (32-bit process including FPU measurement) | 49 and 50 checks, 0 failures |
| `mod-win32` | `display_classic_hooks_reset_identity`, `display_classic_hooks_wiring` | 2 of 2 |
| `mod-win32` | `observation_d3d12_direct_off`, `_nocache`, `_invalid` (actual DLL injected into the startup fixture, local D3D9On12) | 3 of 3 |
| `mod-win32` | `observation_present_flux_on`, `_profile`, `_invalid`, `_option` | 4 of 4 |
| `mod-win32` | `observation_d3d12_direct_option` (7 cases), `observation_d3d12_direct_captures` (6 cases) | 2 of 2 |
| `mod-win32`, `mod-win32-gamepad` | `tdur_observation_proxy` built |  |

- **Measured FPU contract** (Win32, same on WARP and hardware). Before each call the probe set x87 word `0x0008021f`, 64-bit precision, upward rounding. After `CreateDevice` and `Reset` without `FPU_PRESERVE` both D3D9On12 and our device left `0x000a001f` (single precision, nearest). Neither changed it on `Present`. With `FPU_PRESERVE` both left the word unchanged. SSE word `0x0008001f` was unchanged throughout. All four points met the criterion.
- **Loss and fallback** passed. Injected `Reset` failure produced `D3DERR_DEVICENOTRESET`. `Clear` and draw had no effect, `Present` and `GetRenderTargetData` reported loss, then `Reset` succeeded and the image was read back. After swap chain creation we rejected depth `D16_LOCKABLE` (WARP) and `D24FS8` (hardware). D3D9On12 accepted them, cleared, read back and presented on the same window.
- **Lifetime and relay**. A texture released while bound (public count 0) was drawn and read back. Final `Release` returned 0 and `destroyed` ran once. `presented` ran 5 times for 5 displayed frames and flagged 5 first frames for 5 cycles (creation and 4 successful `Reset` calls). With the benchmark the counts were 225 and 5.
- **Mod, `nocache`**. The log showed `d3d12-direct-requested ... cache=absent`, then `d3d12-direct-refused no-sm2-cache`, then `display-device-on12-created`, leaving the rest of the bridge test unchanged. With `off` there was no `d3d12-direct` line. With `invalid` the log showed `d3d12-direct-invalid-selection error=13` and the bridge was refused.
- **WARP comparison** (identical x64 and Win32 results). Mean difference 0.1270, 99.8711% of pixels within 2 and maximum difference 73 met the criterion. All 99 pixels beyond 2 lie on the antialiased triangle edge of the resolved MSAA target. WARP D3D9On12 produces 137, 188 and 225 where we produce 64, 128 and 191. These correspond to coverages 1/4, 2/4 and 3/4 averaged linearly on our device and encoded in sRGB on the reference (interpretation of values only, cause not investigated).
- **Hardware comparison** (x64 and Win32). Mean difference 0, maximum 0, including MSAA resolve.
- **Image behaviour checks** all passed (counterclockwise face culled, clip plane, depth, scissor, fan, indexed UP draw, dynamic and static buffers, alpha test).
- **Our device** recorded 19 draws, 0 skipped, 0 rejections, 8 pipelines, 3 programs and 5 variants loaded (3 base, `.alpha` for textured pixel program, `.clip` for vertex program).
- **Fallback**. Without a program source our `IDirect3D9` logs `d3d12-direct-refused no program source` then creates the D3D9On12 device.
- **Reset** to 200 x 150 and full readback of a cleared frame passed, as did `Present` before and after.
- **Single hardware benchmark pass**. Median CPU time per frame over 200 frames of 2 000 textured draws, setting vertex and pixel constants before each draw with immediate `Present` on a hidden window, was 0.878 ms for D3D9On12 and 1.050 ms for ours in a 64-bit process, 1.392 ms for D3D9On12 and 1.099 ms in a 32-bit process (after fixes, devices created without `MULTITHREADED`, first pass 0.866 and 1.023 ms, 1.269 and 1.080 ms). This synthetic measurement has no pass criterion. It says nothing about in-game cost (game programs, states and textures, work D3D9On12 defers beyond its calls).

## In-game evidence criteria set in advance

Test only through the local trial tool with this device's DLL and `--d3d12-display --d3d12-direct menus --sm2-cache <DXIL cache>`. Use the same copy, seed and options as a reference pass without `--d3d12-direct`. Presentation differs. The reference uses `DisplayBackend` (borderless, separate render window, immediate interval and frame cap). Our device presents on the game window at the game's interval without a cap. Both use background, finish-line, language and graphics policies and display modes (see above). Go from startup to the main menu and then Options without driving.

- **G1, creation**. The log must contain `d3d12-direct-created` and no `d3d12-direct-refused`. The startup menu must be seen on screen.
- **G2, no menu rejections**. No `d3d12-direct-refusal` line may occur between creation and leaving the menus. Any rejection identifies missing work for the next stage and fails this in-game test.
- **G3, image**. Capture the same static Options screen in both passes at the same game buffer resolution. The reference borderless window may differ in size. Compare the game images independently of the windows. Require mean RGB difference at most 2.0 and at least 98% of pixels within 8. Thresholds are wider than on WARP because these are screen captures on hardware. Use a local comparison script (8-bit RGB or RGBA PNG, code 0 on success, 1 on failure, 2 for unreadable or differently sized captures, synthetic test `observation_d3d12_direct_captures`).
- **G4, frame rate**. Menu `d3d12-direct-cadence` lines must show mean interval at most 6.40 ms (160 frames/s within 2.5%) and 0 skipped draws (all unrecorded draws count, including rejection, submission failure and device loss). Our device has no frame cap. This criterion only tests whether our menus sustain 160 frames/s at the game interval. It does not compare rates with the reference.

The later criterion (garage, driving, `iv` p50 at most 6.25 ms in dense driving) is outside this scope.

## Limits

- Nothing is validated in game. A component test cannot prove that the game displays. Even during loading the game calls paths outside the test (pending inventory of `CreateDevice` flags, programs created outside `.rdata` and locks per frame).
- At startup the renderer creates FP16 MSAA targets and D24S8 MSAA depth (`retail_render_targets.md`). Creation is covered. The scaled `StretchRect` reducing the image to a quarter is rejected and remains future work.
- There is no fallback after creation (see above).
- Each buffer version is a committed buffer of at least 64 KiB in the core. This is expensive for many small static buffers. Static buffers remain in upload memory read by the GPU across the bus.
- A memory copy of each lockable texture is kept as with D3D9 `MANAGED`, consuming 32-bit address space.
- `D3DCREATE_MULTITHREADED` uses a recursive device lock (see contracts). Private data, priority and detail level remain per-object outside this lock. The two-thread test came with the driving draws ([d3d9_drive.md](d3d9_drive.md)).
- Tests induce loss only after a failed `Reset`. They do not induce removal (lost D3D12 device).
- Exclusive fullscreen games are presented in a flip-model window on their own window without the D3D9On12 bridge's window management or frame cap (see bridge policies).
