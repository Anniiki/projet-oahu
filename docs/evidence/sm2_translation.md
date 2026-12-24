# Translation of D3D9 programs (SM2) to HLSL and local DXIL cache

This work builds our own D3D9 device on D3D12 in place of D3D9On12. This project platform code follows the public Direct3D 9 token format. It reconstructs no game routines. It serves the mod. The native client does not use D3D9 command translation ([renderer plan](../native_renderer_plan.md)).

## What exists

| Part | Files | Architectures |
| --- | --- | --- |
| Bytecode reader | `include/tdur/render/d3d9sm2/sm2_program.hpp`, `src/render/d3d9sm2/sm2_program.cpp` | Win32 and x64 |
| Translator to HLSL | `sm2_hlsl.hpp`, `sm2_hlsl.cpp` | Win32 and x64 |
| DXC loader | `dxc_compiler.hpp`, `dxc_compiler.cpp` | x64 |
| Cache tool | `tools/sm2_cache/sm2_cache_main.cpp`, target `tdur_sm2_cache` | x64 |
| Tests | `tests/d3d9sm2_test.cpp` (CTest `d3d9_sm2_translation`), `tests/d3d9sm2_dxc_test.cpp` (CTest `d3d9_sm2_dxc_compile`), synthetic programs `tests/fixtures/d3d9sm2_programs.hpp` | x64 (the first one also in Win32) |

The test programs are written by hand, token by token. No game program and no byte of a commercial program is in the repository.

## Reader

- Recognized versions: `vs_1_1`, `vs_2_0`, `vs_2_x`, `vs_3_0`, `ps_1_1` to `ps_1_4`, `ps_2_0`, `ps_2_x`, `ps_3_0`.
- SM2 and SM3: instruction length read from the token. SM1: length deduced from the shape of each opcode (reader table). An unknown SM1 opcode is refused.
- Relative addressing: extra token in SM2 and SM3, implicit `a0.x` in `vs_1_1`.
- CTAB table of the first `CTAB` comment: creator, target (`ps_2_a`, `ps_2_b`...), entries (name, register set, index, count), every offset bounded.
- Named refusals: empty stream, unknown version, truncated stream, comment outside the stream, parameter without bit 31, CTAB out of bounds, missing end token.

## Translation

Target: shader model 6.0 (`vs_6_0`, `ps_6_0`), HLSL 2018 rules, compiled by DXC. Binding contract, **new policy of this project**:

| Register | Contents |
| --- | --- |
| `b0` | `float4 c[N]` of the vertex program |
| `b1` | `float4 c[N]` of the pixel program |
| `b2` | D3D9 fixed state (`FixedState`, 160 bytes, mirror C++ structure) |
| `t#`, `s#` | D3D9 sampler number kept |

- **Constants actually read**: `N` is the highest register read directly plus one, or the end of the CTAB entry that covers a relative read (`c[a0.x + n]`), bounded to 256 (VS), 32 (`ps_2_*`) or 224 (`ps_3_0`). A relative read outside `[0, N)` returns zero. `def` instructions become local constants exact to the bit (`asfloat`). The list of registers read outside CTAB and outside `def` is reported (in D3D9 they would read the state left by another program).
- **D3D9 half pixel**. After clip planes, apply `pos.xy += d3d9_half_pixel.xy * pos.w` with the host supplying `(+1 / width, -1 / height)` for the viewport. The sign was measured on WARP and hardware (see `d3d12_core.md`). This text originally gave the opposite sign, which shifts every pixel by one texel.
- **Clip planes**: six planes in clip space, `SV_ClipDistance0` (four) and `SV_ClipDistance1` (two), enabled by `d3d9_clip_mask`. Variant `D3D9_CLIP_PLANES` (0 by default): without it, the vertex program writes no clip distance, so eight fewer values per vertex for the rasterizer.
- **Alpha test**: on `oC0.a` saturated and rounded to 1/255, compared with `ALPHAREF` according to `ALPHAFUNC` (0 = off), by `discard`. Variant `D3D9_ALPHA_TEST` (0 by default): on most GPUs a program that can `discard` loses early depth testing, so the default variant contains none, except `texkill`. **New policy of this project**: the host chooses the variant from the `ALPHATESTENABLE` and `CLIPPLANEENABLE` state of the draw. The real cost per frame is not measured.
- **Fixed fog** of SM2 pixel programs: vertex factor (`oFog`) or linear, exponential or squared exponential table on depth, blended into `oC0.rgb` before the alpha test.
- **Vertex colors** `oD0`, `oD1` saturated in SM2, as in D3D9.
- **Fixed SM2 interface**: every SM2 vertex program outputs position, `COLOR0`, `COLOR1`, `TEXCOORD0` to `TEXCOORD7`, `FOG`, then the clip distances. Every SM2 pixel program reads the same elements in the same order. Any pair should therefore link without a variant. The four pairs tried by [d3d12_core.md](d3d12_core.md) link in a D3D12 pipeline; the signature layout chosen by DXC is not compared for every pair. SM3: binding by declared semantic.
- **Shadows**. Each `D3D9_SHADOW_SLOT_<n>` macro, one per 2D sampler and undefined by default, switches sampler `n` to depth comparison (`SampleCmpLevelZero` on `c.z`) for depth targets sampled with comparison in D3D9. Variant 0 is cached. `--shadows` also compiles the depth comparison variants and the point program in advance, then marks the folder as complete ([d3d9_drive.md](d3d9_drive.md)).
- Translated opcodes: `mov`, `add`, `sub`, `mad`, `mul`, `rcp`, `rsq` (on `|x|`), `dp3`, `dp4`, `min`, `max`, `slt`, `sge`, `exp`, `log` (on `|x|`), `lit`, `dst`, `lrp`, `frc`, `m4x4`, `m4x3`, `m3x4`, `m3x3`, `m3x2`, `pow` (on `|x|`), `crs`, `sgn`, `abs`, `nrm`, `sincos`, `mova` (rounded to nearest. `mov a0` of `vs_1_1` truncates), `expp`, `logp`, `cnd`, `cmp`, `dp2add`, `dsx`, `dsy`, `texkill` (token mask), `texld`, `texldp`, `texldb`, `texldd`, `texldl`. Source modifiers: negation, bias, sign, complement, x2, abs and their negations. Result saturation. `_pp` ignored (full precision).
- **Named refusals** (`Refusal`, kind and detail): `ps_1_x` profiles, flow control (`if`, `loop`, `rep`, `call`...), predicated instruction, `setp`, SM1 texture opcodes, `dz`, `dw` and `not` modifiers, SM1 shift, relative destination, integer, boolean, loop and predicate registers, `oPts` (no D3D12 equivalent), undeclared input or sampler, relative read covering a `def`.

## Local cache

`tdur_sm2_cache --game <exe> --cache <folder> [--dxc <folder>] [--jobs <n>] [--no-compile] [--shadows] [--indexed] [--fxc] [--retail]`

`--indexed` writes one checked file, `programs.bin`, instead of one file per program. `--fxc` compiles with the `d3dcompiler_47.dll` of Windows instead of DXC and needs `--indexed` and `--shadows`. `--retail` accepts only the reference executable. The launcher uses the three together ([direct_presentation.md](direct_presentation.md)).

1. Read the PE headers (each offset bounded by the page read), then only the `.rdata` and `.data` sections of the player's executable, read-only. Reject any section overlapping `0x401000` to `0x6DCFFF` by address or file bytes or extending past the file. Leave the rest unread. Reject `--cache` inside the game directory or a Git tree. Identify the copy from the headers (file size, timestamp, image size, PE checksum). Computing a whole-file SHA-256 would read the protected region and is avoided.
2. Keep each version token followed by a `CTAB` comment that can be read through the end token, the SHA-256 of each program's tokens, then the distinct programs.
3. Translate and write `sm2-t<version>/<sha256>.hlsl` and `.meta` (profile, target, `N`, samplers, fog, depth). Compile with DXC (`-T vs_6_0|ps_6_0 -E main -HV 2018 -O3 -Qstrip_debug -Qstrip_reflect`), write `<sha256>.dxil` and check the container signature (nonzero hash set by `dxil.dll`). Also compile the clip plane variant (`<sha256>.clip.dxil`) or alpha test variant (`<sha256>.alpha.dxil`).
4. Write `report.txt` and `report.json` with counts per profile (CTAB target, separating `ps_2_a` and `ps_2_b`) for programs, distinct programs, translated, compiled, signed, compiled variants and failed writes. Name each rejection, DXC failure or failed write. A failed HLSL write stops processing with exit code 2 before reports are written. A failed metadata, DXIL or report write makes the final status 1.

The cache is neither committed nor redistributed: it derives from the player's copy. DXC is loaded from the workstation (`dxil.dll` first, by path, then `dxcompiler.dll`). Without `--dxc`, the most recent `Windows Kits/10/bin/<version>/x64` that contains both.

## Measurements (01/12/2026)

These measurements precede translator version 3, which changes the shadow macros. The times of version 3 are in [direct_presentation.md](direct_presentation.md).

Component tests on x64 (`x64-offline`) pass `d3d9_sm2_translation` and `d3d9_sm2_dxc_compile`. The DXC test (DXC 1.9.2602, Windows Kits 10.0.26100.0, x64) compiles seven synthetic programs in thirteen configurations, including two depth comparison, two clip plane and two alpha test variants, and checks their signatures. On Win32 (`win32-offline`), `tdur_d3d9sm2` builds and `d3d9_sm2_translation` passes.

Cache on the local copy of the game (PC MC 1.66 A, PE timestamp `0x468E36BE`), `.rdata` (`0x9EC000`, 5 607 424 bytes) and `.data` (`0xF45000`, 425 984 bytes) read, 25 s with four threads:

| Profile (CTAB target) | Programs | Distinct | Translated | Compiled | Signed DXIL | Relative addressing |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `vs_2_0` | 1 173 | 1 163 | 1 163 | 1 163 | 1 163 | 203 |
| `ps_2_0` | 1 706 | 1 695 | 1 695 | 1 695 | 1 695 | 0 |
| `ps_2_a` | 804 | 804 | 804 | 804 | 804 | 0 |
| `ps_2_b` | 808 | 808 | 808 | 808 | 808 | 0 |
| **Total** | **4 491** | **4 470** | **4 470** | **4 470** | **4 470** | 203 |

- Target set before the measurement (4 470 distinct programs translated and compiled, every refusal named): **met, 4 470 of 4 470, no refusal, no DXC failure.**
- No constant read outside CTAB and outside `def`.
- Cross-checks against an independent inventory of the same executable give the same counts per profile. There are 2 programs with `texkill`, 43 with `texldb`, 1 082 with a cube sampler and 1 with a volume. Maximum `N` is 248 (VS up to `c247`). Of the vertex programs 8 write `oFog`. No pixel program writes `oDepth`.
- The cache stays outside the repository. Reports can include a local DXC path and diagnostic text alongside hashes, addresses, profiles and counts. Check them for personal information before sharing.

Translator version 2 (variants, same day): same counts per profile, 4 470 distinct programs translated, compiled and signed, **4 470 variants compiled** (clip planes for 1 163 vertex programs, alpha test for 3 307 pixel programs), no failed write, 42 s with four threads. Identity read from the file size and the headers: 16 797 696 bytes, image size `0x01BB0000`, PE checksum zero. Disassembly of the whole cache with `dxc -dumpbin`: `dx.op.discard` in 2 of 3 307 default pixel programs (the two with `texkill`) and in 3 307 of 3 307 of the alpha test variant. `SV_ClipDistance` in 0 of 1 163 default vertex programs and in 1 163 of 1 163 of the clip plane variant. Component tests: 155 checks for `d3d9_sm2_translation`, 53 for `d3d9_sm2_dxc_compile` (including two clip plane variants and two alpha test variants).

## Limits

- Nothing is validated in game. Two synthetic programs are executed on WARP and hardware ([d3d12_core.md](d3d12_core.md)); the game's programs are only compiled. DXIL compilation proves that the text is valid HLSL, not that the image is faithful. Linking VS and PS signatures in a D3D12 pipeline is measured on four pairs only ([d3d12_core.md](d3d12_core.md)).
- The translator tests look for fragments of the HLSL text. They do not execute the semantics (values of SM1 `lrp`, `cmp`, `dst`, `lit`, `logp` and `expp`, rounding of `mova`, sign of the half pixel). An operand swap consistent between the code and the test would pass. Still to do: execute more synthetic programs that cover the remaining opcodes, with outputs compared with the public D3D9 formulas.
- Unmeasured, declared choices: unwritten vertex outputs set to zero (position `w` to 1, `oFog` to 1). Alpha test rounded to 1/255. Table fog on `SV_Position.z`. No emulation of the `0 * inf = 0` of older GPUs. `nrm` of a zero vector returns NaN as in the D3D9 definition. Component read by an SM1 scalar operation without swizzle: `w`.
- Vertex inputs declared as `float4`: the `UBYTE4` and `D3DCOLOR` (BGRA order) formats are handled in the input layout by the host.
- Flat `SHADEMODE`, `oPts`, SM1 pixel programs and flow control are not covered. The measurement above shows that the programs of the executable use none of them.
- The programs actually created in game are not yet compared with this inventory: a program outside `.rdata` would not be in the cache.
