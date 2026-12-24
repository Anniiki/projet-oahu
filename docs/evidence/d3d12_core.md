# Shared D3D12 core for the D3D9 device on D3D12

This work implements our own D3D9 device on D3D12 in place of D3D9On12. This module is platform code written for the project. It reconstructs no game routines and reads nothing from the executable. It builds for Win32 for the mod that will load it into the game process and for x64 for the native client.

## What exists

| Component | Files | Architectures |
| --- | --- | --- |
| Upload ring, dynamic buffer versions, constant shadow | `include/tdur/render/d3d12core/ring.hpp`, `src/render/d3d12core/ring.cpp` | All (no Windows headers) |
| Pipeline cache keys and file, DXIL cache paths | `pso_key.hpp`, `pso_key.cpp` | All |
| Device, root signature, GPU ring, dynamic buffers, pipeline cache, swap chain | `d3d12_core.hpp`, `d3d12_core.cpp` | Win32 and x64 |
| Tests | `tests/d3d12core_logic_test.cpp`, `tests/d3d12core_gpu_test.cpp` | Win32 and x64 |

The root targets are `tdur_d3d12_core_logic` and `tdur_d3d12_core` (`x64-offline` and `win32-offline`). Target `tdur_d3d12_core` in `mod/` (preset `mod-win32`) is not linked to the `dinput8.dll` proxy in this tree. That link arrives with the next mod update (see the [device note](d3d9_device.md)). CTest runs `d3d12_core_logic` and `d3d12_core_warp` at the root and `d3d12_core_logic_win32` and `d3d12_core_warp_win32` for the mod. `d3d12_core_hardware` requires `-DTDUR_D3D12_CORE_HARDWARE_TEST=ON` because the presets build no hardware GPU tests. No exception crosses the interface. Each failure returns a `CoreError` (HRESULT and named D3D12 step).

## Root signature binding contract

| Parameter | Register | Stage | Contents |
| --- | --- | --- | --- |
| 0 | `b0` | Vertex | Vertex program constants `c[N]` in the ring |
| 1 | `b1` | Pixel | Pixel program constants `c[N]` in the ring |
| 2 | `b2` | All | `FixedState` (160 bytes in a 256-byte slot) |
| 3 | `t0` to `t15` | Pixel | Texture view table |
| 4 | `s0` to `s15` | Pixel | Sampler table |

The signature uses version 1.1 when the driver supports it, otherwise 1.0. **New project policy.** Descriptors are volatile as in 1.0 because an unused D3D9 sampler can retain a stale descriptor. Root buffer data is static during execution (1.1 default) because the ring never overwrites an in-flight region. Vertex textures (`vs_3_0`) are unsupported. The inventory contains only `vs_2_0`.

## Rings and D3D9 semantics

All these rules are **new project policies** based on the public D3D9 API. They were not recovered from the game.

- **Upload ring** (`FencedRing`, `UploadRing`). A single upload buffer stays mapped for its lifetime. Allocations are contiguous with power-of-two alignment and wrap to 0 if the remaining space is insufficient (the skipped tail counts as occupied). `close(fence)` assigns frame allocations to work signalled by `fence` and `retire(completed)` frees them. Unassigned allocations are never freed. When full, `allocate_waiting` waits for the earliest fence that frees enough space. It refuses if unsubmitted data fills the ring.
- **Constants** (`ConstantShadow`). A copy of one stage's float registers rejects out-of-range `Set*ShaderConstantF` calls (like `D3DERR_INVALIDCALL`). Writing identical values leaves the version unchanged. At draw time only the `N` registers read (`constants_used`) go into the ring at 256-byte alignment, and only if changed since the previous upload. Otherwise the previous address is reused.
- **Dynamic buffers** (`DynamicVersions`, `DynamicBuffer`). Each version is a mapped upload buffer. It remains busy while its last-use fence exceeds the completed fence.

| D3D9 lock | Current version free | Current version busy |
| --- | --- | --- |
| `D3DLOCK_DISCARD` (dynamic buffer) | Write in place | Take a free version, otherwise create one (at most 8 in tests), otherwise wait for the oldest |
| `D3DLOCK_NOOVERWRITE` (dynamic buffer) | In place | In place (the caller promises to leave in-flight bytes alone) |
| No flags | In place | Copy contents into a free or new version, otherwise wait for the current one |
| `D3DLOCK_READONLY` alone | In place | In place (neither GPU nor CPU writes) |

`DISCARD` and `NOOVERWRITE` apply only to `D3DUSAGE_DYNAMIC` buffers as in D3D9. `DISCARD` takes precedence over `NOOVERWRITE`. Copying for a flagless lock reads write-combined memory. This is slow but never waits for the GPU while a version is free.

## Persistent pipeline cache

- **Key** (`PsoKey`). Translator version, vertex and pixel programs identified by their DXIL cache identities (SHA-256 of D3D9 tokens and variant, base, clip planes or alpha test), then all state fixed in a D3D12 pipeline (input layout, rasterisation, depth and stencil, blending, target formats, samples). Fields have canonical byte encodings. Two FNV-1a 64 passes give a 128-bit name. The name is noncryptographic. D3D12 catches a collision by refusing an entry with a different description.
- **DXIL index**. `dxil_cache_path(root, version, program)` returns `sm2-t<version>/<sha256>[.clip|.alpha].dxil`, the layout written by `tdur_sm2_cache`. `dxil_container_valid` checks the container (magic, size, bounded parts, `DXIL` part, nonzero hash). `program_sha256` (bcrypt) computes the key from tokens passed to `CreateVertexShader` and `CreatePixelShader`.
- **File**. A header (magic `TDURPSO1`, format version, identity, size, FNV-1a 64 of payload) precedes the serialised `ID3D12PipelineLibrary` library. Identity includes adapter vendor, model, subsystem and revision, driver version, process pointer size (32 or 64 bits), translator version and root signature version. Rejected files (truncated, different format or identity, damaged payload) or libraries rejected by the driver start with an empty library. Without device library support the cache stays in memory. Writes rename a temporary file. Cache folders inside a Git tree are rejected. The file derives from the player's copy and driver and is never committed or redistributed.
- **List of keys** (new policy). `<file>.keys` holds the magic `TDURKEY1`, a version, a count, an FNV-1a 64 and the bytes of each key, 2,048 at most, those of the last session first. It holds no program and no driver data, so it survives a driver update that rejects the library. A damaged list is ignored, and so is a key that does not write back to the same bytes.
- **Warm-up** (`warm_up`). A thread of lower priority builds the pipelines of the list. Each pipeline has one slot, so one thread builds it and a draw waits only for the one it needs. `save` and closing stop the thread after the current pipeline. Programs missing from the source are left to the draw. The thread stops when memory runs out or the device is lost.

## Direct swap chain

`DirectSwapChain` creates a flip chain (`FLIP_DISCARD`) for the application window on the core queue without an intermediate window or copy. It uses three buffers and waits on a latency object (`FRAME_LATENCY_WAITABLE_OBJECT`, default maximum latency 1) before preparing a frame. Tearing is allowed when DXGI supports it and the sync interval is 0. Alt+Enter stays with the game. The three `CommandRing` allocators follow the three buffers.

## D3D9 half pixel

`d3d9_half_pixel_offset(width, height)` returns `FixedState::half_pixel`. D3D9 places pixel centres at integers and D3D12 at half integers. A D3D9 position therefore shifts half a pixel right and down, or `(+1 / width, -1 / height)` in clip space per unit of `w`.

The earlier text (`sm2_hlsl.hpp`, `sm2_translation.md`) gave the opposite sign, `(-1 / width, 1 / height)`. The measurement below contradicts it and both texts have been corrected.

## Measurements (02/12/2026)

Tests used AMD Radeon RX 6950 XT (driver `0x2000005235714B`) and WARP (`Microsoft Basic Render Driver`). The requested D3D12 debug layer (`--debug`) was unavailable because graphics tools were absent. No validation checks ran.

| Build | Test | Result |
| --- | --- | --- |
| `x64-offline` | `d3d12_core_logic`, `d3d12_core_warp` plus `d3d9_sm2_translation` and `d3d9_sm2_dxc_compile` | 4 of 4 |
| `x64-offline` | `d3d12core_gpu_test --warp`, `--hardware` | 778 checks, 0 failures on each |
| `win32-offline` | `d3d12_core_logic`, `d3d12_core_warp` | 2 of 2 |
| `win32-offline` | `d3d12core_gpu_test --warp`, `--hardware` (32-bit process) | 747 checks, 0 failures on each |
| `mod-win32` | `d3d12_core_logic_win32`, `d3d12_core_warp_win32` and `tdur_observation_proxy` built | 2 of 2 |

Win32 omits the translation tests because the DXC loader is x64, accounting for 31 fewer checks.

- **Root signature** version 1.1 was created on both adapters in 32 and 64 bits.
- **240 frames** used a 64 KiB ring with 40 KiB of padding per frame to force wrapping, dynamic buffer `DISCARD` then `NOOVERWRITE` and two draws per frame, reading back every frame. All configurations matched exactly on 240 of 240 frames. The ring wrapped 157 to 160 times and waited 234 to 239 times. There were 720 constant uploads and 240 reuses (unchanged vertex constants between draws in each frame). The dynamic buffer stayed at 2 versions with 236 to 239 renames. The first run had 3 exact frames out of 240 on WARP and 1 of 240 on hardware. Unchanged constants reused an address across frames after the ring recycled its memory. The fix restricts reuse to the open batch (before `close`), checked by `ConstantShadow::needs_upload(used, batch)`.
- **Deterministic versions**. `DISCARD` works in place on a fresh buffer and takes a new version on a busy one. A flagless lock on a busy buffer copies bytes exactly into a third version. After the fence, `DISCARD` reuses the current version in place.
- **Pipeline cache**. Both adapters supported `ID3D12PipelineLibrary` in 32 and 64 bits. With no cache the first device created and stored one pipeline. The second loaded the file and obtained the pipeline from the library (0 creations). Changing the last byte caused rejection (`checksum`) and recreation. A different driver version in the identity caused rejection (`identity`), as did a directory in a Git tree (`E_ACCESSDENIED`).
- **Swap chain**. A never-shown 160 x 120 window used three `FLIP_DISCARD` buffers with a latency object, maximum latency 1 and tearing allowed. All 12 presents succeeded without latency wait timeout (500 ms) or occlusion. All three buffer indices appeared. Resizing to 200 x 150 kept three buffers.
- **Translation path exercised** (x64, DXC 10.0.26100.0). Synthetic `vs_2_0` and `ps_2_0` programs were translated, compiled, written and read back in DXIL cache layout (valid containers). All four pairs (base or clip planes, base or alpha test) link in a D3D12 pipeline with the root signature. This resolves the earlier signature packing question (`FOG` and `SV_ClipDistance1`) for these programs. The D3D9 formula (`tex * c0` then `sat(r0 * v0)` on `rgb`) produced expected pixel `ff0f3c50`. A D3D9 quad from -0.5 to 63.5 pixels point-sampled a 64 x 64 texture with distinct texels. With `(+1 / width, -1 / height)`, 4 096 of 4 096 pixels hit their texel. With the opposite sign, 0 of 4 096 did. Alpha tests `NEVER` and `GREATER 255` discard alpha 255 while `ALWAYS` keeps it. Clip plane `x >= 0` draws only the right half. The same variant with `CLIPPLANEENABLE` set to 0 draws everything.

## Limits

These limits describe the core on its own. The device ([d3d9_scene.md](d3d9_scene.md)) and the resource layer ([d3d9_resources.md](d3d9_resources.md)) now handle descriptor rotation, suballocation and lock failures.

- Nothing is validated in game. No game call yet passes through this module. The missing D3D12 debug layer did not run, so API misuse tolerated by drivers could go unnoticed. Tests establish core behaviour on hand-written programs and two synthetic translated programs. They do not prove game image fidelity.
- Each dynamic buffer version is a committed buffer of at least 64 KiB, expensive for small buffers. A suballocator is still needed if the device creates many.
- There is no descriptor ring. Tests rewrite `t0` after waiting for the GPU. The device will need to rotate texture and sampler tables.
- A flagless lock copy reads write-combined memory. Actual cost per frame is unmeasured.
- A driver may reject a pipeline library after an update. The cache restarts empty with compilation stutters.
- Concurrent calls are unprotected. Only the rendering thread may call the module, apart from the internal warm-up thread of `PsoCache`.
- If allocation of a dynamic buffer version fails the buffer enters a fault state. All later locks are rejected and its address is 0. The device will need a fallback.
