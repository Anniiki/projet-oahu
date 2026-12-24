# Driving draws on the D3D12 device

This platform code ports no game routines. Tests compare two devices on the same adapter in hidden windows. D3D9On12 is the reference.

**Status of this tree.** The renderer, its tests and this note are published first. The part that connects them to the mod (startup option, hooks, their tests) arrives with the next mod update. Passages about the mod describe that version. In-game checks use a local trial tool.

## In-game test procedure

Prepare a fresh folder outside the repository with `tdur_sm2_cache --game <exe> --cache <folder> --jobs 1 --shadows`. Keep the report. This option adds depth comparison variants with and without alpha testing and the point geometry shader. The `drive-v1.ready` marker is written after a full compilation. Already marked directories are rejected so a partial rebuild cannot appear complete.

On an isolated copy with a separate test save, add `--d3d12-display --d3d12-direct drive --sm2-cache <folder>` to the test protocol. Without the option the child process inherits no selection. Mode `menus` remains available. Selection `drive` checks the marker and point program container before device creation. Rejection at creation takes the existing D3D9On12 path. After creation COM objects and their GPU contents cannot be replaced in place. Rejections remain logged and require repeating the test without direct mode.

Compare the stationary, camera, driving, pause and map phases with the reference pass. Check shadows, vegetation, transparency, point effects and image stability on resuming. Record D3D12 errors, rejections, skipped draws, resolution, samples and frame intervals. Per block of 256 frames, `dev_p50_us` and `dev_p95_us` measure time in methods instrumented by the guard after lock acquisition, excluding Present and counting nested calls only once. They include GPU readback waits and measurement overhead. The cadence log gives cumulative counters and the number of 4x requests reduced to standard quality, checked on the adapter at surface creation.

## Scope and limits

- Indexed instancing uses stream 0 with per-instance data at step 1, then returns to normal stepping. The test measures 1 600 samples twice. EVENT and OCCLUSION queries are read after the GPU fence. Submission during a query ends and resumes measurement. Tests cover two draws of 16 samples separated by a flush and early release. Each query is limited to 8 192 segments.
- Predefined blocks use capture and restoration from recorded blocks. Tests check depth and face masks, streams and indices. They do not cover all inherited states.
- The resource layer handles volumes, levels, box locks, binding and slice copies. A level box retains its parent. System textures are not sampled directly.
- UBYTE4, SHORT2, SHORT4 and DEC3N expand to floats in streams 17 through 31. Indexed fans expand on the CPU. Reading a buffer without a host copy may wait for the GPU. Expansion is limited to 8 MiB per draw. Cost in dense driving remains unmeasured.
- SM2 points have fixed size after transformation and coordinates on the first unit. Per-vertex size, distance attenuation, clip planes on these points and vertex programs 3.0 remain outside this path.
- Depth comparison uses LESS_EQUAL. The generator prepares one depth unit at a time. Multiple simultaneous units would require another variant. Unfiltered depth copies require whole surfaces of matching format and sample count. A 4x colour target can receive a copy draw.
- Two test threads each run 1 000 iterations on the same multithreaded device. They exercise frequencies and queries without attempting to reproduce game scheduling.

## In the original game

On 24 December 2026, with a trial profile, a virtual controller, 2560 x 1440, 4x and HDR, this renderer drew the menus, the house, the garage, the cockpit, the road, the map and a race. The pictures were compared by eye with those of the D3D9On12 path. No pixel comparison was made. Preparation, presentation and measurements are described in [direct_presentation.md](direct_presentation.md).

- **Fixed function (new policy)**. One form is drawn, the one the overlays of the mod use: transformed or untransformed position, colour, one texture multiplied by the colour, no lighting, fog, specular colour or clip plane. The other recognised forms are refused by name.
- **Vertex program without a pixel program**. Drawn without a pixel program when nothing of the fixed stage can be seen (no colour written, one target, no alpha test). The game makes such mask passes in its cockpits.
- **Kept buffers (new policy)**. The game reopens three static write-only buffers at each frame while driving. From the second write lock they keep a copy in memory (`kept_buffer_bytes`, 64 MiB at most) instead of waiting for the card.
- **Warm-up**. The pipelines met in earlier sessions are built in the background once the first pictures are shown. The very first game has no list yet.
- **Lighter draws**. The pipeline key is recognised by its bytes, unchanged bindings are not sent again, and the sixteen views are copied in one call. One frame in sixteen carries the detailed timing, since timing every call slowed all frames down.

## Validation

Both stream reference fixes were included, with rendering identical to the previous revision. MSVC Release /W4 /WX built with no final warnings. The initial compilation failure due to variable shadowing was fixed. Pixel checks then exposed a background probe placed on another shape and an actual null depth view. The probe moved to plain background and the simple depth texture now supplies its typed view. Comparison thresholds are unchanged.

- On x64, six CTest tests covered DXC translation, core logic and WARP, device logic and WARP and WARP resources. Win32 ran logic and WARP with the synthetic x64 cache. Five cases passed (option, off, missing, invalid value, incomplete cache). Interop and stream checks passed. None was skipped.
- The WARP, hardware and Win32 hardware runs passed 100, 102 and 107 checks respectively. Both comparison scenes recorded 157 then 11 draws, no rejections and no skipped draws. The 130-filter-table case forces renewal during vertex conversion. Expanded streams bind after renewal.
- Images were read back at 320 x 240. RX 6950 XT on x64 and Win32 showed zero maximum difference from the reference. On WARP x64, 99.8711% of test pattern pixels were within two units (mean 0.1270, maximum 73) and the FP16 4x scene was within one unit (mean 0.0042). Both motion frames on the 4x target at steps 45 and 90 had identical hashes across all three simulated rates (30, 144, 1 000) on both architectures. This covers 1 174 draws with resolve and presentation without real-time synchronisation.
- Hardware benchmark `--hardware --bench` took the median of 200 frames of 2 000 draws. D3D9On12 then direct times in ms were 1.865 then 1.931 on x64 and 2.858 then 2.500 on Win32. In Win32 block 1 instrumented methods took 1 507 µs at the median and 1 917 µs at the 95th percentile. These test pattern measurements do not predict game frame rate.
- Earlier measurements supply counts only, without a replayable list. Scenes are synthetic. Still to be measured in the game: the driving protocol, absence of rejections while driving, loading times, absence of spikes and sustained 160 Hz at 2 560 x 1 440 with 4x. The official game was never launched.
