# Translation of D3D9 programs (SM2) to HLSL and local DXIL cache

First step of the mod rendering path that writes its own Direct3D 9 device on
top of Direct3D 12, in place of D3D9On12. This module is platform code
written for the project from the public Direct3D 9 token format; it does not
reconstruct any game routine. It serves the mod; the native client still has
no translation of D3D9 commands ([renderer plan](../native_renderer_plan.md)).

## What exists

| Part | Files | Architectures |
| --- | --- | --- |
| Bytecode reader | `include/tdur/render/d3d9sm2/sm2_program.hpp`, `src/render/d3d9sm2/sm2_program.cpp` | Win32 and x64 |
| Translator to HLSL | `sm2_hlsl.hpp`, `sm2_hlsl.cpp` | Win32 and x64 |
| DXC loader | `dxc_compiler.hpp`, `dxc_compiler.cpp` | x64 |
| Cache tool | `tools/sm2_cache/sm2_cache_main.cpp`, target `tdur_sm2_cache` | x64 |
| Tests | `tests/d3d9sm2_test.cpp` (CTest `d3d9_sm2_translation`), `tests/d3d9sm2_dxc_test.cpp` (CTest `d3d9_sm2_dxc_compile`), synthetic programs `tests/fixtures/d3d9sm2_programs.hpp` | x64 (the first one also in Win32) |

The test programs are written by hand, token by token. No game program and
no byte of a commercial program is in the repository.

## Reader

- Recognized versions: `vs_1_1`, `vs_2_0`, `vs_2_x`, `vs_3_0`, `ps_1_1` to
  `ps_1_4`, `ps_2_0`, `ps_2_x`, `ps_3_0`.
- SM2 and SM3: instruction length read from the token. SM1: length deduced
  from the shape of each opcode (reader table); an unknown SM1 opcode is
  refused.
- Relative addressing: extra token in SM2 and SM3, implicit `a0.x` in
  `vs_1_1`.
- CTAB table of the first `CTAB` comment: creator, target (`ps_2_a`,
  `ps_2_b`...), entries (name, register set, index, count), every offset
  bounded.
- Named refusals: empty stream, unknown version, truncated stream, comment
  outside the stream, parameter without bit 31, CTAB out of bounds, missing
  end token.

## Translation

Target: shader model 6.0 (`vs_6_0`, `ps_6_0`), HLSL 2018 rules, compiled by
DXC. Binding contract, **new policy of this project**:

| Register | Contents |
| --- | --- |
| `b0` | `float4 c[N]` of the vertex program |
| `b1` | `float4 c[N]` of the pixel program |
| `b2` | D3D9 fixed state (`FixedState`, 160 bytes, mirror C++ structure) |
| `t#`, `s#` | D3D9 sampler number kept |

- **Constants actually read**: `N` is the highest register read directly
  plus one, or the end of the CTAB entry that covers a relative read
  (`c[a0.x + n]`), bounded to 256 (VS), 32 (`ps_2_*`) or 224 (`ps_3_0`). A
  relative read outside `[0, N)` returns zero. `def` instructions become
  local constants exact to the bit (`asfloat`). The list of registers read
  outside CTAB and outside `def` is reported (in D3D9 they would read the
  state left by another program).
- **D3D9 half pixel**: after the clip planes,
  `pos.xy += d3d9_half_pixel.xy * pos.w`, the host providing
  `(-1 / width, 1 / height)` of the viewport.
- **Clip planes**: six planes in clip space, `SV_ClipDistance0` (four) and
  `SV_ClipDistance1` (two), enabled by `d3d9_clip_mask`. Variant
  `D3D9_CLIP_PLANES` (0 by default): without it, the vertex program writes
  no clip distance, so eight fewer values per vertex for the rasterizer.
- **Alpha test**: on `oC0.a` saturated and rounded to 1/255, compared with
  `ALPHAREF` according to `ALPHAFUNC` (0 = off), by `discard`. Variant
  `D3D9_ALPHA_TEST` (0 by default): on most GPUs a program that can
  `discard` loses early depth testing, so the default variant contains none,
  except `texkill`. **New policy of this project**: the host chooses the
  variant from the `ALPHATESTENABLE` and `CLIPPLANEENABLE` state of the draw;
  the real cost per frame is not measured.
- **Fixed fog** of SM2 pixel programs: vertex factor (`oFog`) or linear,
  exponential or squared exponential table on depth, blended into
  `oC0.rgb` before the alpha test.
- **Vertex colors** `oD0`, `oD1` saturated in SM2, as in D3D9.
- **Fixed SM2 interface**: every SM2 vertex program outputs position,
  `COLOR0`, `COLOR1`, `TEXCOORD0` to `TEXCOORD7`, `FOG`, then the clip
  distances; every SM2 pixel program reads the same elements in the same
  order. Any pair should therefore link without a variant, which remains to
  be proven: the signature layout chosen by DXC is not compared (for
  example `FOG` and `SV_ClipDistance1` of the clip plane variant could share
  a register on the vertex side). SM3: binding by declared semantic.
- **Shadows**: the `D3D9_SHADOW_SAMPLERS` macro (one bit per 2D sampler, 0
  by default) turns the sampler into a depth comparison
  (`SampleCmpLevelZero` on `c.z`), for the depth targets that D3D9 sampled
  with comparison. Variant 0 is the cached one; compiling the others is
  left to the host, which is not written yet.
- Translated opcodes: `mov`, `add`, `sub`, `mad`, `mul`, `rcp`, `rsq` (on
  `|x|`), `dp3`, `dp4`, `min`, `max`, `slt`, `sge`, `exp`, `log` (on
  `|x|`), `lit`, `dst`, `lrp`, `frc`, `m4x4`, `m4x3`, `m3x4`, `m3x3`,
  `m3x2`, `pow` (on `|x|`), `crs`, `sgn`, `abs`, `nrm`, `sincos`, `mova`
  (rounded to nearest; `mov a0` of `vs_1_1` truncates), `expp`, `logp`,
  `cnd`, `cmp`, `dp2add`, `dsx`, `dsy`, `texkill` (token mask), `texld`,
  `texldp`, `texldb`, `texldd`, `texldl`. Source modifiers: negation, bias,
  sign, complement, x2, abs and their negations; result saturation; `_pp`
  ignored (full precision).
- **Named refusals** (`Refusal`, kind and detail): `ps_1_x` profiles, flow
  control (`if`, `loop`, `rep`, `call`...), predicated instruction, `setp`,
  SM1 texture opcodes, `dz`, `dw` and `not` modifiers, SM1 shift, relative
  destination, integer, boolean, loop and predicate registers, `oPts` (no
  D3D12 equivalent), undeclared input or sampler, relative read covering a
  `def`.

## Local cache

`tdur_sm2_cache --game <exe> --cache <directory> [--dxc <directory>]
[--jobs <n>] [--no-compile]`:

1. reads the first 4,096 bytes of the file for the PE headers (each offset
   bounded to that page), then only the `.rdata` and `.data` sections of
   the player's executable, read-only; refuses any section that overlaps
   the protected range `0x401000` to `0x6DCFFF` by its address or by its
   file bytes, or that runs past the file; does not read the rest of the
   file; refuses a `--cache` placed in the game folder or in a Git work
   tree. The first page is not checked against the section table: on the
   reference executable the PE header starts at file offset `0xD90`, so the
   headers fill that page and no section data begins before `0x1000`; an
   executable laid out otherwise is not covered by this guarantee. The
   identity of the copy is read from the file size and the headers
   (timestamp, image size, PE checksum): the SHA-256 of the whole file is
   not computed, since it would read the protected range;
2. keeps each version token followed by a `CTAB` comment that reads up to
   its end token, the SHA-256 of the tokens of each program, then the
   distinct programs;
3. translates, writes `sm2-t<version>/<sha256>.hlsl` and `.meta` (profile,
   target, `N`, samplers, fog, depth), compiles with DXC
   (`-T vs_6_0|ps_6_0 -E main -HV 2018 -O3 -Qstrip_debug -Qstrip_reflect`),
   writes `<sha256>.dxil` and checks the container signature (non-zero hash,
   set by `dxil.dll`); also compiles the clip plane variant
   (`<sha256>.clip.dxil`) or the alpha test variant (`<sha256>.alpha.dxil`);
4. writes `report.txt` and `report.json`: identity of the executable, the
   sections read, the DXC folder used, then per profile (CTAB target, so
   `ps_2_a` and `ps_2_b` apart), programs, distinct, translated, compiled,
   signed, compiled variants, failed writes, and each refusal, DXC failure
   or failed write by name. A failed write of a `.meta`, `.dxil` or report
   file returns code 1; a failed write of a `.hlsl` file stops the tool
   with code 2, without a report.

The cache is neither committed nor redistributed: it derives from the
player's copy. DXC is loaded from the workstation (`dxil.dll` first, by
path, then `dxcompiler.dll`); without `--dxc`, the most recent
`Windows Kits/10/bin/<version>/x64` that contains both.

## Measurements (1 December 2026)

Component tests (x64, `x64-offline`): `d3d9_sm2_translation` and
`d3d9_sm2_dxc_compile` pass; the second compiles with DXC 1.9.2602 (Windows
Kits 10.0.26100.0, x64) the HLSL translated from seven synthetic programs
(thirteen compilations, including two depth comparison variants, two clip
plane variants and two alpha test variants) and checks their signature. In Win32
(`win32-offline`), `tdur_d3d9sm2` builds and `d3d9_sm2_translation` passes.

Cache on the local copy of the game (PC MC 1.66 A, PE timestamp
`0x468E36BE`), `.rdata` (`0x9EC000`, 5,607,424 bytes) and `.data`
(`0xF45000`, 425,984 bytes) read, 25 s with four threads:

| Profile (CTAB target) | Programs | Distinct | Translated | Compiled | Signed DXIL | Relative addressing |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `vs_2_0` | 1,173 | 1,163 | 1,163 | 1,163 | 1,163 | 203 |
| `ps_2_0` | 1,706 | 1,695 | 1,695 | 1,695 | 1,695 | 0 |
| `ps_2_a` | 804 | 804 | 804 | 804 | 804 | 0 |
| `ps_2_b` | 808 | 808 | 808 | 808 | 808 | 0 |
| **Total** | **4,491** | **4,470** | **4,470** | **4,470** | **4,470** | 203 |

- Target set before the measurement (4,470 distinct programs translated
  and compiled, every refusal named): **met, 4,470 of 4,470, no refusal,
  no DXC failure.**
- No constant read outside CTAB and outside `def`.
- Cross-checks with an independent inventory of the same executable: same
  counts per profile; 2 programs with `texkill`, 43 with `texldb`, 1,082
  with a cube sampler, 1 with a volume; maximum `N` 248 (VS up to `c247`).
  8 vertex programs write `oFog`, no pixel program writes `oDepth`.
- The cache stays on the local machine. The report holds hashes,
  addresses, profiles, counts, the identity of the executable, the text of
  refusals and DXC errors, and the path of the DXC folder: check it before
  sharing it, since that path can name a local user folder.

Translator version 2 (variants, same day): same counts per profile, 4,470
distinct programs translated, compiled and signed, **4,470 variants
compiled** (clip planes for 1,163 vertex programs, alpha test for 3,307 pixel
programs), no failed write, 42 s with four threads. Identity read from the
file size and the headers: 16,797,696 bytes, image size `0x01BB0000`, PE
checksum zero.
Disassembly of the whole cache with `dxc -dumpbin`: `dx.op.discard` in 2 of
3,307 default pixel programs (the two with `texkill`) and in 3,307 of 3,307
of the alpha test variant; `SV_ClipDistance` in 0 of 1,163 default vertex
programs and in 1,163 of 1,163 of the clip plane variant. Component tests:
155 checks for `d3d9_sm2_translation`, 53 for `d3d9_sm2_dxc_compile`
(including two clip plane variants and two alpha test variants).

## Limits

- Nothing is validated in game or on a GPU: DXIL compilation proves that the
  text is valid HLSL, not that the image is faithful. Linking the VS and PS
  signatures in a D3D12 PSO is not tried yet (next step, on WARP: create a
  PSO with a translated pair, or compare the registers of the DXIL
  signatures).
- The translator tests look for fragments of the HLSL text; none executes
  the semantics (values of SM1 `lrp`, `cmp`, `dst`, `lit`, `logp` and
  `expp`, rounding of `mova`, sign of the half pixel). An operand swap
  consistent between the code and the test would pass. To do on WARP: a few
  synthetic programs executed, outputs compared with the public D3D9
  formulas.
- Unmeasured, declared choices: unwritten vertex outputs set to zero
  (position `w` to 1, `oFog` to 1); alpha test rounded to 1/255; table fog
  on `SV_Position.z`; no emulation of the `0 * inf = 0` of older GPUs; `nrm`
  of a zero vector returns NaN as in the D3D9 definition; component read by
  an SM1 scalar operation without swizzle: `w`.
- Vertex inputs declared as `float4`: the `UBYTE4` and `D3DCOLOR` (BGRA
  order) formats are handled in the input layout by the host.
- Flat `SHADEMODE`, `oPts`, SM1 pixel programs and flow control are not
  covered; the measurement above shows that the programs of the executable
  use none of them.
- The programs actually created in game are not yet compared with this
  inventory: a program outside `.rdata` would not be in the cache.
