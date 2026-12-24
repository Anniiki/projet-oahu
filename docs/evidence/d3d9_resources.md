# Resources and uploads for the D3D9 device on D3D12

This part of the 3D scene work covers resources for our D3D9 device on the D3D12 core. The project platform code follows the public Direct3D 9 and Direct3D 12 APIs. It reconstructs no game routines and reads nothing from the executable. It builds for Win32 (mod inside the game process) and x64 (native client and tests). The D3D9 device uses it ([d3d9_scene.md](d3d9_scene.md)).

## What exists

| Component | Files | Architectures |
| --- | --- | --- |
| Format table, lock layouts, boxes, multisampling | `include/tdur/render/d3d9res/res_format.hpp`, `src/render/d3d9res/res_format.cpp` | Win32 and x64, no GPU calls |
| Lock flags and contents, renaming, subresource states, version pool, address accounting, named rejections | `res_logic.hpp`, `res_logic.cpp` | Win32 and x64, no GPU calls |
| 2D textures, cubes, volumes, surfaces, buffers, locks, copies, readbacks, deferred materialisation, `Reset` | `resources.hpp`, `resources.cpp` | Win32 and x64 |
| Tests | `tests/d3d9res_logic_test.cpp`, `tests/d3d9res_gpu_test.cpp` | Win32 and x64 |

Root targets are `tdur_d3d9res_logic` and `tdur_d3d9res` (`x64-offline` and `win32-offline`). The mod build of these resources arrives with the next mod update. CTest runs `d3d9_res_logic` and `d3d9_res_warp` at the root and `d3d9_res_logic_win32` and `d3d9_res_warp_win32` for the mod. `d3d9_res_hardware` requires `-DTDUR_D3D9RES_HARDWARE_TEST=ON`. No exception crosses the interface. Each rejection returns a `ResError` (D3D9 code returned by the method, rejection name and D3D12 HRESULT if any).

## Device contract

- The device owns the command list lent through `CommandPort`. The layer records barriers and copies between draws in call order. When submission is needed (full ring, readback), it calls `CommandPort::submit()`, which reopens a list where the device rebinds all state. Device-initiated submissions are followed by `on_submitted(fence)`. `RingCommandPort` provides a simple implementation on the core's `CommandRing`.
- Before drawing, the device requests the desired state (`require`) for each bound texture, target and static buffer, then calls `flush_barriers()`. Dynamic buffers in upload memory need no state request. The device marks them read (`mark_used(core.pending())`) at each draw.
- One thread calls the layer, as with the core.
- **Manager destruction** (declared policy). Before freeing anything the manager waits `shutdown_wait_ms` (default 5 000 ms) for the GPU. If the wait fails without device removal, D3D12 memory still accessible to the GPU for reading or writing (deferred resources, pool pages, staging ring) is **deliberately leaked** rather than freed during GPU use. A process-wide count (`ResourceManager::shutdown_leaks()`) is logged by the device at shutdown. A removed device executes no further work, so its memory is freed.

## Formats

Twenty formats plus existing menu formats (`X1R5G5B5`, `X4R4G4B4`, `A2B10G10R10`, `A8B8G8R8`, `X8B8G8R8`, `G16R16`, `A2R10G10B10`, `A16B16G16R16`, `L16`, `Q8W8V8U8`, `V16U16`, `R16F`, `G32R32F`, `D24X8`) allow the new scene path to replace the earlier table without loss. All others including FOURCC (`INTZ`, `DF24`, `NULL`) and lockable depth formats receive a named creation rejection (`format-unknown`).

| D3D9 | Resource | View | Read swizzle |
| --- | --- | --- | --- |
| `A8R8G8B8` | Typeless `B8G8R8A8` | `B8G8R8A8_UNORM`, `_SRGB` | Identity |
| `X8R8G8B8` | Typeless `B8G8R8A8` | Same | Alpha forced to 1 |
| `R5G6B5`, `A1R5G5B5`, `A4R4G4B4` | `B5G6R5`, `B5G5R5A1`, `B4G4R4A4` | Same format | Identity |
| `L8`, `A8L8` | `R8`, `R8G8` | Same format | `(L, L, L, 1)`, `(L, L, L, A)` |
| `A8` | `A8_UNORM` | Same format | `(0, 0, 0, A)` |
| `V8U8` | `R8G8_SNORM` | Same format | `(U, V, 1, 1)` |
| `R32F`, `G16R16F` | `R32_FLOAT`, `R16G16_FLOAT` | Same format | `(R, 1, 1, 1)`, `(R, G, 1, 1)` |
| `A16B16G16R16F`, `A32B32G32R32F` | Same order | Same format | Identity |
| `DXT1`, `DXT2`-`DXT3`, `DXT4`-`DXT5` | Typeless `BC1`, `BC2`, `BC3` | `_UNORM`, `_SRGB` | Identity |
| `D24S8`, `D16` | Typeless `R24G8`, `R16` | `R24_UNORM_X8`, `R16_UNORM` and depth `D24_UNORM_S8_UINT`, `D16_UNORM` | Identity (depth sampling without comparison remains unknown and deferred to driving) |

The project declares the following new policies.

- **`X8R8G8B8` shares the resource used by `A8R8G8B8`** for copies compatible with the back buffer. The view forces alpha to 1 and `alpha_ignored` tells the scene path to read 1 for destination alpha in blending.
- **Tight pitch**. `LockRect` and `LockBox` return natural D3D9 pitch (width in units times bytes per unit, no padding). Copying to D3D12 realigns rows to 256 bytes. Loading an entire DXT level in one block still works.
- **DXT top level not a multiple of 4**. Use actual dimensions if the adapter allows (`UnalignedBlockTexturesSupported`, D3D12 options 8), otherwise reject with `dxt-unaligned-top-level`. The planned rounding to a multiple of 4 was dropped because a larger resource changes texture coordinate mapping to texels and therefore the image.
- Formats the adapter cannot read, render or multisample receive named rejections (`format-unsupported-by-adapter`, `multisample-unsupported-by-adapter`). Menu and scene device `CheckDeviceFormat` can use `format_supports`.

## Locks and uploads

Flags follow the public API. `DISCARD` and `NOOVERWRITE` apply only to `D3DUSAGE_DYNAMIC` resources, `DISCARD` takes precedence and `READONLY` stands alone. With `DONOTWAIT` the layer still waits and counts it (`do_not_wait_waits`, a new policy giving the game the lock it would have obtained on retry). `NO_DIRTY_UPDATE` on a `MANAGED` resource is rejected by name because D3D9 dirty regions are not reproduced. `NOSYSLOCK` has no effect.

| Resource | Lock memory | Visible contents | On unlock |
| --- | --- | --- | --- |
| `SYSTEMMEM` or `SCRATCH` texture or buffer | Process memory, only copy | Resource | Nothing |
| `MANAGED` texture (default) | Copy retained in process | Copy | Copy box to GPU |
| `MANAGED` texture with `managed_textures_without_copy` policy | Lock workspace | Zeros if never written, otherwise counted synchronous GPU readback | Copy box |
| Dynamic `DEFAULT` texture, lockable surface | Workspace | Zeros, readback or nothing with `DISCARD` | Copy box |
| `MANAGED` buffer | Retained copy | Copy | Copy range |
| Static `DEFAULT` buffer | Workspace | Zeros if never written, otherwise counted readback | Copy range |
| Static `DEFAULT` buffer with the `kept_buffer_bytes` policy, from the second write lock after a fill | Retained copy, read back once | Copy | Copy range |
| Dynamic buffer | Current version in upload memory | Version | Nothing |

- **Ordered copies**. Each copy enters the device list at the `Unlock` call. A draw recorded before it reads old contents and one after it reads new contents. Textures and static buffers therefore need no renaming copy.
- **Bounded staging** uses the core upload ring (32 MiB by default). Copies split into pieces at most a quarter of the ring. If unsubmitted copies fill it, the layer submits the list (`transit_submits`) and waits for the earliest fence freeing enough space (`UploadRing::waits`). A row larger than one piece is rejected by name (`transit-row-too-large`).
- **Dynamic buffers**. This new policy replaces the core's committed buffer of at least 64 KiB per version. Each version is a block suballocated from a mapped upload memory pool (classes in powers of 2 from 256 bytes to 64 KiB in 1 MiB pages, then one page the size of the class). `DISCARD` on a version still read by the GPU takes a new block. `NOOVERWRITE` writes in place. No flags means copying to a new block. A released block returns to its class after its last-use fence passes. The pool is bounded (default 192 MiB). Beyond that it counts a wait (`pool_waits`) for the oldest pending fence, then rejects by name (`dynamic-pool-exhausted`). The planned frame ring slice for renaming would not survive `NOOVERWRITE` appends across frames, hence fence-retired blocks. Released page numbers (budget pressure, `Reset`, failed creation) are reused after page destruction. Page tables stay bounded by peak concurrent live pages regardless of session duration.
- **Subresource states**. Texture states change only through explicit barriers tracked per subresource and grouped before copying or drawing. A buffer returns to `COMMON` at the end of each `ExecuteCommandLists` (D3D12 rule). First use in a list promotes it implicitly without a barrier. A write state (target, depth, copy) marks the subresource written.
- **Deferred destruction** keeps a released resource until the next submission's fence.

## Targets, depth, MSAA and deferred materialisation

Supported operations include `CreateRenderTarget`, `CreateDepthStencilSurface`, textures with `RENDERTARGET` or `DEPTHSTENCIL` usage and multisampling from 2 to 16 (quality checked with the adapter). `NONMASKABLE` is rejected by name. Views include `srv_desc` (linear or sRGB), `rtv_desc` (per level and face) and `dsv_desc`. Locking depth or an MSAA surface receives a named rejection as in D3D9.

**New declared policy, off by default** (`defer_targets`). A target or depth surface receives its D3D12 resource only on first use (state request, lock or copy). This addresses the 1 027 `CreateRenderTarget` calls at startup (game memory estimate). It changes the sequence of successes and failures visible to the game if D3D9On12 failed these creations. Measurements must settle this risk before enabling it in game.

## `Reset`

As in D3D9, reset is rejected (`reset-with-default-resources`, `D3DERR_INVALIDCALL`) while any application-created `D3DPOOL_DEFAULT` resource lives. Implicit device surfaces (`device_owned`) do not count. Otherwise the layer submits, waits for the GPU, frees deferred resources, empties the staging ring and returns empty pool pages. `MANAGED` and `SYSTEMMEM` resources retain contents because D3D12 retains resources.

## Address space

`AddressLedger` counts bytes kept mapped in the process by kind (staging ring, pool pages, readback buffers mapped for a single read, lock workspaces, `MANAGED` copies and `SYSTEMMEM` resources). `video_bytes` counts live D3D12 resources using sizes from `GetResourceAllocationInfo`.

**CPU memory limit** (modern rejection). No `MANAGED` copy, `SYSTEMMEM` or `SCRATCH` resource, lock workspace or readback buffer may exceed `kMaxCpuBytes`, equal to `PTRDIFF_MAX`. That is 2 GiB minus one byte in the game's 32-bit process (2 GiB address space), with no practical bound on x64. Beyond that the 32-bit `std::size_t` would truncate the size (2^32 bytes would allocate 0). The call is rejected as `size` before allocation, with `E_OUTOFMEMORY` at creation (documented `CreateTexture` code, same as allocation failure) and `D3DERR_INVALIDCALL` on lock or readback (only documented failure of `LockRect` and `LockBox` apart from `WASSTILLDRAWING`). A texture with its D3D12 resource is already bounded by D3D12. This limit mainly protects resources without a D3D12 resource (`SYSTEMMEM`, `SCRATCH`, lockable deferred target).

## Measurements (02/12/2026)

AMD Radeon RX 6950 XT and WARP (`Microsoft Basic Render Driver`). The requested D3D12 debug layer (`--debug`) was absent as in earlier core and device tests. No validation checks ran. Both adapters report `UnalignedBlockTexturesSupported`.

| Build | Test | Result |
| --- | --- | --- |
| `x64-offline` | `d3d9_res_logic`, `d3d9_res_warp`, `d3d12_core_logic`, `d3d12_core_warp` | 4 of 4 |
| `x64-offline` | `d3d9res_gpu_test --warp`, `--hardware` | 798 checks, 0 failures each |
| `win32-offline` | Same four CTest tests | 4 of 4 |
| `win32-offline` | `d3d9res_gpu_test --warp`, `--hardware` (32-bit process) | 804 checks, 0 failures each |
| `mod-win32` | `d3d9_res_logic_win32`, `d3d9_res_warp_win32`, `d3d12_core_logic_win32`, `d3d12_core_warp_win32` and `tdur_d3d9res_gpu_test --hardware` with `tdur_observation_proxy` built | 4 of 4, 804 checks, 0 failures |
| `mod-win32-gamepad` | `d3d9_res_logic_win32` with `tdur_observation_proxy` built | 1 of 1 |
| All three | `d3d9res_logic_test` | 258 checks, 0 failures |

The following findings apply to each adapter and architecture. The 6 extra Win32 checks cover size rejections relevant only in a 32-bit process.

- **Every format** (all 31 colour and compressed formats in the table, none rejected by either adapter) ran **under both `MANAGED` texture policies**, keeping a copy (default planned for the game) and without a copy. Chains were complete (37 x 19 over 6 levels, 64 x 32 over 7 levels for DXT, including 2 x 2 and 1 x 1). The first lock showed zeros. Each uploaded level read back **bit for bit** through a read-only lock (from the copy without GPU readback by default, through GPU readback without a copy) and through manager `read_back` (copy path including offsets or GPU path). A compute program then read 8 texels per level through the view (`Load` including swizzle), matching D3D9 values within 1e-6 (public formulas, D3D10 SNORM rule). A partial lock showed current contents. Updating it preserved the rest of the level. The manager read back the box and the GPU read the updated level through the view.
- **DXT at 6 x 6, 2 x 2, 10 x 5 and 1 x 1** (top level not a multiple of 4) used actual dimensions under both policies. Each level read back bitwise through locks and the manager. The GPU read texels from the last partial block correctly. A box on the 10 x 5 texture touching the right and bottom edges off block boundaries replaced only that block.
- **Cube** 16 x 16 (6 faces, 5 levels) and **volume** 8 x 8 x 4 (4 levels) under both policies read back bitwise by lock and manager (including a box on level 1 of face 3, with copy offsets ordered by face then level). The GPU read both, treating the cube as a 2D array. A volume box spanning two slices preserved all other data. The manager read back the box and the GPU read both updated slices.
- **Buffers**. Static `DEFAULT` started at zero and read back bitwise (one readback). A partial lock showed and preserved the rest on the GPU. Nested and out-of-range locks were rejected by name. `MANAGED` read from its copy without waiting. `SYSTEMMEM` had no GPU address. Index buffer format was `INDEX16`.
- **GPU held by a fence**. The queue waited on a fence signalled by the CPU only at the end. The completed fence was verified to remain below the first submission throughout all locks. `DISCARD` on an idle buffer stayed in place. `DISCARD` during GPU reading renamed it (GPU read A intact then B). `NOOVERWRITE` kept the same address and appended to the same version. Without flags a new version received a copy preserving contents. Updating a static buffer and texture between GPU reads gave X before and Y after.
- **1 027 `A8R8G8B8` targets at 1024 x 1024** with `defer_targets` took 207 to 269 µs to create (two run series), adding +0 KiB of process address space (`GlobalMemoryStatusEx`), with no mapped or video bytes. Two received resources on first use, cleared and read back in their colours. A lockable target received its resource on first unlock. Without this policy 64 targets immediately took 268 435 456 bytes (WARP) or 272 629 760 bytes (hardware) at creation in 2.7 to 3.5 ms (WARP) and 48 to 56 ms (hardware).
- **MSAA and depth**. A 256 x 144 FP16 MSAA 4x target and D24S8 MSAA 4x depth surface were created. Locks were rejected by name. Tests covered a D16 texture viewed as `R16_UNORM` and `D16_UNORM`, a 640 x 360 FP16 target texture, linear and sRGB views of the same `A8R8G8B8` resource, ten creation failures with individual names and D3D9 codes (`INTZ`, DXT target, `MANAGED` target, dynamic `MANAGED`, `AUTOGENMIPMAP`, MSAA texture, `NONMASKABLE`, depth without usage, too many levels, nonsquare cube), then six lock rejections checked the same way.
- **Dynamic texture**. Two `DISCARD` locks needed no readback. A subsequent flagless lock read the latest contents.
- **`Reset`** was rejected while a target and dynamic `DEFAULT` buffer lived, then accepted with a live `MANAGED` texture and buffer, `SYSTEMMEM` texture and device surface. The ring emptied with no pending blocks. The `MANAGED` texture (no copy) read back bitwise and was read by the GPU. The `MANAGED` buffer read back on the GPU and the `SYSTEMMEM` texture remained intact. A texture created afterwards uploaded successfully.
- **256 KiB ring**. Uploading a 4 MiB texture and 40 at 32 x 32 took 104 copies, 17 forced submissions and 17 counted waits. All read back bitwise. A 256 KiB row (16384 `A32B32G32R32F` texels) was rejected by name.
- **Mapped bytes** ended with the staging ring alone (32 MiB). Peaks were 2 MiB of pool pages (returned by `Reset`), 256 KiB of lock workspace and 100 000 readback bytes. No lock workspace or readback buffer remained mapped.
- **CPU memory limit** (Win32 only, since these sizes fit on x64 and would actually allocate, as the test section states before skipping them). `SCRATCH` 16384 x 16384 `A32B32G32R32F` (2^32 bytes), `SCRATCH` volume 2048 x 2048 x 1024 `L8` (2^32), `SYSTEMMEM` 16384 x 8192 `A32B32G32R32F` (2^31) and `MANAGED` copy 16384 x 16384 `A16B16G16R16F` (2^31) each failed as `size` with `E_OUTOFMEMORY` and no bytes allocated. Locking a deferred lockable 16384 x 16384 `A32B32G32R32F` target (4 GiB workspace, no D3D12 resource) failed as `size` with `D3DERR_INVALIDCALL` without creating workspace or resource.
- **Destruction with the GPU held** (closed fence, copies submitted behind it, 0 ms wait). A deferred texture, pool page and staging ring were leaked and counted, 3 objects. Managers previously destroyed with the GPU idle leaked nothing. Once released, the GPU completed its copies without device removal.
- **Pool** (logic test). Creating 1 000 pages alternating two classes under a one-page budget made each evict the other. No number was assigned while its old page awaited destruction. Only two page numbers were used in total. The number of a failed page creation was reused.

Timings come from a single run per adapter. They indicate orders of magnitude only and do not measure performance.

## In-game evidence criteria set in advance

No separate in-game test is planned for this layer. It enters the game with scene integration in the same G1 test. The following requirements were set before measurement. Read them from counters to be logged for each inventory block and at shutdown.

- **R1, verdict**. From device creation to exit require zero named layer rejections (`format-*`, `multisample-*`, `pool-usage`, `size`, `autogen-mipmap`, `lock-*`, `buffer-nested-lock`, `unlock-not-locked`, `dynamic-pool-exhausted`, `transit-row-too-large`, `reset-with-default-resources`, `dxt-*`, `device-error`). Each rejection identifies missing coverage and fails the in-game resource test.
- **R2, verdict**. Every `Reset` requested by the game must succeed with no rejection.
- **R3, report only**. Report synchronous readbacks and waits, forced staging ring submissions and waits, pool waits, renames, peaks by mapped byte category and `video_bytes`. These inform the choice of copy-free `MANAGED` texture policy and ring sizes.
- **R4, verdict**. `ResourceManager::shutdown_leaks()` must be 0 at game shutdown (no memory leaked because the GPU failed to idle).

## Limits

- Nothing is validated in game. In-game evidence must wait for the mod integration.
- The machine lacks the D3D12 debug layer (graphics tools not installed). An invalid barrier or copy tolerated by the driver could pass unnoticed. In particular, copies of DXT textures whose top level is not a multiple of 4 extend to the physical block boundary (box and footprint rounded to 4, beyond the logical subresource size). Only bitwise accuracy on WARP and the RX 6950 XT supports this. Another driver might reject them or remove the device. `d3d9res_gpu_test --debug` can run with the layer (this requires installing the Windows graphics tools).
- The formats, locks and flags actually seen by the game still need to be read from scope measurements (`d3d9-scope-format`, `d3d9-scope-locks`). The table covers the design alone.
- `GenerateMipSubLevels` and `D3DUSAGE_AUTOGENMIPMAP` are rejected by name.
- A static `DEFAULT` buffer locked again after writing, or a texture under the no-copy policy, waits for the GPU on each lock (synchronous readback). In-game cost will depend on the measured frequency.
- Dynamic buffers above 1 GiB are rejected. Each version retains the entire buffer size (one `DISCARD` takes a full version).

## Rejected list after submission (23/12/2026)

A large transfer submits the current list and opens another. If the driver refuses to open it (allocator or list failure, lost adapter), the previous submission fence remains valid and `CommandPort::list()` returns null. The layer rejects the next recording by name (`kDevice`) instead of writing to a missing list. The test is section `no_list_after_submit` of `d3d9res_gpu_test`.
