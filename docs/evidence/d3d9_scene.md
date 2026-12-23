# The 3D scene on our D3D9 device

This work covers the pipeline, targets and first 3D game image (garage showcase) on our `IDirect3DDevice9` built on the D3D12 core. It connects the menu device (`d3d9_device.md`) to the resource layer (`d3d9_resources.md`). This project platform code follows the public Direct3D 9 and Direct3D 12 APIs. It reconstructs no game routines and reads nothing from the executable. It builds for Win32 (mod) and x64 (native client and tests).

A later change ([d3d9_drive.md](d3d9_drive.md)) added volumes, instancing, queries, predefined state blocks, integer inputs, point sprites, indexed fans, depth comparison and copy draws to 4x colour targets, with a test running two threads on one device. This note describes the earlier state.

**Status of this tree.** The renderer, its tests and this note are published first. The part that connects them to the mod (startup option, hooks, their tests) arrives with the next mod update. Passages about the mod describe that version. In-game checks use a local trial tool.

**New project policy, off by default.** All of this requires `TDUR_D3D12_DIRECT=menus` (unchanged observer option `--d3d12-direct menus`). The same device handles menus and the 3D scene. Without the option the mod follows the usual D3D9On12 path. Both declared resource policies (targets materialised on first use and `MANAGED` textures without a copy) remain off (`DirectOptions`).

## What exists

| Component | Files | Architectures |
| --- | --- | --- |
| GPU-independent scene logic for `StretchRect` path, draw coordinates, filter and census in blocks of 256 frames | `include/tdur/render/d3d9dev/d3d9_scene.hpp`, `src/render/d3d9dev/d3d9_scene.cpp` | Win32 and x64 |
| Device with resources connected, drawn `StretchRect`, sRGB reads and writes, X targets, recorded state blocks, native census and GPU time, presented frame copy | `src/render/d3d9dev/d3d9_device.cpp`, `d3d9_device.hpp`, `d3d9_state.cpp` | Win32 and x64 |
| Uploading a box from memory (`UpdateSurface`, `UpdateTexture`) | `ResourceManager::write`, `src/render/d3d9res/resources.cpp` | Win32 and x64 |
| Existing on-demand capture on our device (next mod update) | Mod display hooks | Win32 |
| Tests | `tests/d3d9dev_logic_test.cpp`, `tests/d3d9dev_gpu_test.cpp` | Win32 and x64 |

Target `tdur_d3d9dev` links to `tdur_d3d9res` and `d3dcompiler`. The existing CTest tests (`d3d9_dev_logic`, `d3d9_dev_warp` and their Win32 mod counterparts) are unchanged, with `observation_d3d12_direct_g1_check` added for the mod.

## Connecting the resource layer

Each game texture, surface and buffer uses the resource layer with 34 formats (typeless resources, linear and sRGB views, swizzles), D3D9 locks and flags, copies recorded on the device list at `Unlock`, state tracked per subresource, static buffers in video memory, dynamic buffers in upload pool blocks, counted synchronous readbacks and `Reset` rejected while any game `D3DPOOL_DEFAULT` resource lives. The device lends its list to the layer (`Device::Port`). When the layer submits (full staging ring or readback), the list reopens and all device state is rebound. When the device submits, it notifies the layer (`on_submitted`). The device retains swap chain buffers and tracks their state itself.

The following changes affect the game compared with the menu device.

- **Formats**. The resource table replaces the earlier table (same menu formats plus `X1R5G5B5`, `A2R10G10B10` and the others in the resource list). FOURCC formats such as `INTZ` still receive named rejections at creation.
- **Static buffers** now use video memory instead of upload memory read across the bus. Dynamic buffers use suballocation instead of a committed buffer of at least 64 KiB per version.
- **Textures and surfaces** track per-subresource states so one level or face can be rendered while another is read. The layer creates volumes but the device does not yet expose them (`CreateVolumeTexture` is still rejected by name).
- **Reset**. The device first releases everything it holds (textures, streams, programs, targets), waits for the GPU and applies the D3D9 rule. Rejection (`reset-with-default-resources`) leaves the device awaiting reset (`D3DERR_DEVICENOTRESET`) as in D3D9.
- **`D3DUSAGE_AUTOGENMIPMAP`** is reduced to one level with a counted rejection as before. The device strips the flag before the layer can reject it.
- **Shutdown**. The `d3d12-direct-resources-closed leaks=N` line (resource criterion R4) includes mapped and video memory peaks, readbacks, forced submissions, pool waits, renames and layer rejections.

## `StretchRect`

| Case | Path |
| --- | --- |
| Same extent, resource format and sample count (whole surface for 4x) | Copy (`CopyTextureRegion`, `CopyResource`) |
| 4x source to single-sample target of same format, whole equal-sized surfaces | Resolve (`ResolveSubresource`) |
| Downscaling, upscaling, format conversion | **Draw** |
| Downscaled or partial 4x source | Resolve to a device texture, then draw |
| Depth on either side | Named rejection `StretchRect depth` |
| Draw or resolve to a 4x target | Named rejection `StretchRect multisampled-destination` |
| Filter other than `NONE`, `POINT` or `LINEAR` | Named rejection `StretchRect filter` |

For the draw (**new declared policy**), a triangle covers the viewport set to the destination rectangle. A pixel at normalised position `t` in this rectangle reads the source at `(left + t.x × width, top + t.y × height) / source size` (destination pixel centres mapped to source by the ratio of the rectangles). Sampling is nearest for `NONE` and `POINT`, bilinear for `LINEAR`. System `D3DCompile` compiles `vs_5_0` and `ps_5_0` programs once as in the mod display bridge. They use a separate root signature and one pipeline per target format and filter. Blending, depth and culling are disabled. D3D9 render states do not apply. A source other than level 0 of a 2D texture (another level, cube face, swap chain buffer) is first copied in full to a device texture of matching size. At most eight sizes are retained, counted as device surfaces and released on `Reset`. The device then rebinds all state on the list.

## sRGB reads and writes and X targets

- `D3DSAMP_SRGBTEXTURE` selects the bound texture's sRGB view when the format offers one, otherwise the linear view. Previously this was ignored with a counted rejection.
- `D3DRS_SRGBWRITEENABLE` selects sRGB views for targets offering one (including the back buffer) and their pipeline formats. Previously this was rejected.
- For `X8R8G8B8` targets (**new declared policy**) the layer stores a fourth byte. Blending reads destination alpha as one (`DESTALPHA` becomes `ONE`, `INVDESTALPHA` and `SRCALPHASAT` become `ZERO`), as in D3D9.
- An image bound as both texture and target for one draw is not read (null view, counted in `hazards`). D3D9 leaves this undefined and D3D12 forbids simultaneous states.

## State blocks

`BeginStateBlock` and `EndStateBlock` record by key the values of intervening `Set` calls (render, sampler and stage states, textures, streams and frequencies, indices, declaration or FVF, programs, constants, viewport, scissor, clip planes, matrices, material, lights) without applying them to the device, as in D3D9. Internal references hold objects. `Apply` replays values through device `Set` methods. `Capture` rereads current values for recorded keys. Targets and depth are excluded as in D3D9. `CreateStateBlock` (predefined sets) remains rejected by name because it was not observed in the game during design.

## Native census and GPU time

One `d3d12-direct-census` line covers each block of 256 presents without warm-up. It reports `block`, `frames`, `span_us` (block duration), `fg_pct` (fraction of frames with the device window in the foreground), `iv_p50_us`, `iv_p95_us`, `iv_p99_us`, `iv_max_us` (intervals between `Present` calls), `draws_p50`, `draws_max`, `gpu_frames`, `gpu_p50_us` and `gpu_p95_us` (frame GPU time). Block counters follow for skipped draws, rejections, pipelines created and creation time, submissions, barriers (layer and swap chain), copied view tables, uploaded bytes, readbacks, drawn copies and binding hazards. Mapped bytes and video memory are reported at block end.

Frame GPU time uses timestamps at the start of the first frame list and before presentation. They resolve into a readback buffer mapped once and are read when the frame fence passes (at most sixteen frames in flight, skipping measurement if the slot is busy). The interval covers frame list execution including GPU waits between lists.

Time in our methods (`dev`, one block in 16) is left for later measurement.

## Copying the presented frame

For G1-F comparison, the existing on-demand capture (`TDUR_VIRTUAL_PAD=1`, a request file checked every 30 presents) now works on our device. At the host's request the device copies the pending back buffer into a readback buffer, waits on the copy fence and hands it to the host. The host writes `tdur-capture-<n>.bmp` (24 bits, halved above 1 600 pixels wide) and logs `display-capture-written ... device=direct`. The reference pass retains D3D9On12 bridge capture.

## Tests outside the game

`d3d9dev_gpu_test` creates the Windows D3D9On12 reference device and ours on the same adapter, plays the same D3D9 calls on each and compares readback images. These tests extend it.

- **Synthetic 3D scene** (`render_scene`). A 320 x 240 `A16B16G16R16F` 4x target and `D24S8` 4x depth surface match those created by the game engine. The scene uses depth-tested quads with values above one, a slanted triangle (antialiased edges), alpha-tested texture (`.alpha` variant), clip plane (`.clip` variant) and sRGB read. It resolves through `StretchRect`, draws two bilinear reductions and makes a downscaled copy from the 4x target (resolve then draw) when the reference accepts it. It composites onto the `X8R8G8B8` buffer, converts FP16 into this buffer with twofold enlargement and writes sRGB. **Criterion set before the first measurement**. Mean RGB difference at most 1/255, with at most 0.1% of pixels beyond 8/255.
- **`StretchRect` probes** reduce a target of 16 distinct columns to 8 and 5 columns and enlarge it to 32 using nearest and bilinear filters. Readback texels are compared with the reference.
- **Table fog probe** uses linear fog from 0.2 to 0.9 on a quad with depth 0 to 1, first w = 1 then w = 2.
- **State blocks** follow the same sequence on both devices (recording, `Apply`, `Capture`, nested `BeginStateBlock`). Values read by `Get` calls are compared.
- **Presented frame copy** matches the buffer read by `GetRenderTargetData` immediately before it. **Census** covers 300 presents with one log line and measured GPU time.

Two scene changes followed the first measurement. (1) The initial WARP pass had mean difference 6.33 with 18.3% of pixels beyond 8. Regional inspection showed integer coordinates put pixel centres exactly on texel edges (rounding differences, alpha test and clip plane at edges) and table fog differed throughout. Geometry shifted a quarter pixel as in the earlier menu image. Fog moved to a separate probe. (2) In the first hardware pass only the nearest-upscale region differed (the reference filters bilinearly there, see below). This copy switched to bilinear filtering. Probes still test nearest filtering.

## Measurements (02/12/2026)

AMD Radeon RX 6950 XT and WARP. The D3D12 debug layer was absent as in earlier core, device and resource tests. Each CTest test or pass below used the final revision of this work.

| Build | Test | Result |
| --- | --- | --- |
| `x64-offline` | `d3d9_dev_logic`, `d3d9_dev_warp`, `d3d9_res_logic`, `d3d9_res_warp` (CTest) | 4 of 4 |
| `x64-offline` | `d3d9dev_gpu_test --warp` (DXC, cache written) and `--hardware --bench` | 73 checks, 0 failures and 74, 0 failures |
| `x64-offline` | `d3d9res_gpu_test --warp --debug`, `--hardware --debug` (resource layer with `ResourceManager::write`) | 798 checks, 0 failures each |
| `win32-offline` | `d3d9_dev_logic`, `d3d9_res_logic`, `d3d9_res_warp` (CTest) and `d3d9dev_gpu_test --warp --cache` | 3 of 3, 78 checks, 0 failures |
| `mod-win32` | 17 CTest tests covering `d3d9_dev_logic_win32`, `d3d9_dev_warp_win32`, `d3d9_res_*_win32`, `d3d12_core_logic_win32`, `display_classic_hooks_*`, `observation_d3d12_direct_*` (including `_g1_check`), `observation_present_flux_*` | 17 of 17 |
| `mod-win32` | `tdur_d3d9dev_gpu_test --warp`, `--hardware --bench` (32-bit process) | 78 checks, 0 failures and 79, 0 failures |
| `mod-win32-gamepad` | `d3d9_dev_logic_win32` with `tdur_observation_proxy` built | 1 of 1 |
| Lightweight run | Test of the local checker | 14 tests, 0 failures |

- **Menu image** stayed unchanged after resource integration. WARP mean difference 0.1270, 99.8711% of pixels within 2 (same as before). Hardware difference 0.
- **3D scene** met the criterion. WARP (x64, Win32, mod) showed mean difference 0.0056, no pixel beyond 8/255 and maximum difference 1. Hardware (x64 and Win32) showed difference 0. Our device recorded 11 draws, 4 drawn copies, 0 rejections, 0 skipped draws and 0 binding hazards. All five `StretchRect` calls returned the same result as the reference including a downscaled copy of a 4x target accepted by the reference on both adapters.
- **Bilinear `StretchRect`** matched reference texels on both adapters for reductions from 16 to 8 and 16 to 5 and enlargement from 16 to 32.
- **Nearest `StretchRect`** matched the reference on WARP. **On hardware the D3D9On12 reference filters bilinearly** (16 to 8 gives `8 40 72 ... 232`, averages of column pairs, where we return `16 48 80 ... 240`), despite reporting nearest filtering (measured `StretchRectFilterCaps` 0x03000300 on both adapters). We keep the filter documented by D3D9. The G1 image may differ from the reference where the game downsamples with nearest filtering. The test must settle this.
- **Table fog**. On hardware both devices return the same values (`0 21 66 112`, fog on depth z, w has no effect). On WARP the reference returns fog colour everywhere (`128` at every point with both w = 1 and w = 2). The G1 reference runs on hardware.
- **State blocks** matched (state unapplied during recording, `Apply`, `Capture`, nested `BeginStateBlock` rejected).
- **Census** (300 cleared frames, hidden window). WARP logged `block=0 frames=256 ... gpu_frames=255 gpu_p50_us=15`, hardware `gpu_p50_us=5` and the hidden window gave `fg_pct=0`.
- **Shutdown** logged `d3d12-direct-resources-closed leaks=0` for each device. Peak mapped bytes counted by the resource layer reached 34 420 KiB (32 MiB staging ring, pool pages, readbacks). The device upload ring (32 MiB for constants, fixed state and UP draws) is additional and excluded from this count.
- **Benchmark** (200 frames of 2 000 textured draws, one pass, no criterion). In a 64-bit process D3D9On12 took 0.899 ms and ours 1.120 ms. In a 32-bit process D3D9On12 took 1.272 ms and ours 1.125 ms (previously 0.878 and 1.050, then 1.392 and 1.099).

## G1 test defined in advance

Criteria were set before any in-game measurement and implemented by a local checker with constant thresholds.

- **Protocol**. Use only the local trial tool, this build's DLL, `--d3d12-display --d3d12-direct menus --sm2-cache <DXIL cache> --virtual-pad`, maximum launcher settings and a separate test profile. Go through the menus to the garage showcase. The virtual gamepad marks phases with `wait 201` on arrival (leave the camera alone for three minutes), `wait 202` when moving the camera with the right stick and `wait 203` at the end. Take five captures one second apart starting ten seconds after arrival (HDR adaptation stable). Repeat the reference pass that day under D3D9On12 without `--d3d12-direct` using the same markers and captures.
- **G1-R** (our log). Require `d3d12-direct-created`, no `d3d12-direct-refused`, no `d3d12-direct-refusal`, no `d3d12-direct-device-removed`, then `d3d12-direct-resources-closed leaks=0` and `d3d12-direct-released` (device released, normal game exit). Each rejection identifies missing coverage.
- **G1-F** (captures). Reduce luminance (0.299 R + 0.587 G + 0.114 B) to 640 x 360 by box averaging. Average SSIM over non-overlapping 8 x 8 windows (C1 = (0.01 × 255)², C2 = (0.03 × 255)²). Compute mean absolute RGB difference on captures as written. Pass if a reference and test pair reaches SSIM at least 0.97 and mean difference at most 4 (range 0 to 255). Visual judgement of missing or incorrect elements takes precedence.
- **G1-T** (our log). Among device census blocks entirely in the showcase phase with at least 90% foreground frames, require median `iv_p50_us` at most 6 300 µs (reference block 480 measured 8 203). Fewer than 8 such blocks gives no verdict.
- **Reported without verdict** are median GPU time, draws per frame, pipeline creations and creation time, readbacks and forced submissions, mapped byte peaks and resource criteria R1 through R4.

Known differences between passes do not affect the verdict but matter when judging G1-F. Our device presents on the game window at the game interval without the bridge's frame cap or borderless window. The glyph host's controller icons (device hooks) are not applied to our device, so our image lacks them where the reference displays them.

## Limits

- Nothing is validated in game.
- Named rejections cover volumes, instancing (`SetStreamSourceFreq` other than 1), queries, `CreateStateBlock`, integer vertex inputs (`UBYTE4`, `SHORT2`, `SHORT4`), point sprites, indexed fans and `StretchRect` involving depth or a 4x destination. Later work will use scope and scene measurements.
- Capability answers (`CheckDeviceFormat` and others) remain those of D3D9On12. A format advertised by D3D9On12 but rejected by our table (FOURCC such as `INTZ`) gets a named rejection at creation. The game receives the same capability response as in the reference pass and the rejection appears in the log.
- With nearest `StretchRect`, D3D9On12 on hardware filters bilinearly while we use nearest (measured above).
- Sampled depth textures (`D24S8` created as a texture) are read without comparison. The shadow variant is not connected.
- The resource layer passes requested multisample quality to D3D12 unchanged. Unsupported quality gets a named rejection (`multisample-unsupported-by-adapter`) where the earlier device reduced it to 0. `D3DMULTISAMPLE_NONMASKABLE` is rejected by name (previously treated as 4 samples).
- `D3DUSAGE_AUTOGENMIPMAP` uses one level with a counted rejection as before.
- Time spent in our methods (`dev`) is unmeasured.
- The D3D12 debug layer is absent. Invalid barriers or copies tolerated by the driver could pass unnoticed.
