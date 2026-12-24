# Reusing raw vertex attributes

This change concerns the project's device. It reconstructs no game routines.

**Status of this tree.** The renderer, its tests and this note are published first. The part that connects them to the mod (startup option, hooks, their tests) arrives with the next mod update. Passages about the mod describe that version. In-game checks use a local trial tool.

## Lifetime

UBYTE4, SHORT2 and SHORT4 elements are read as integers and expanded to four floats without normalisation. DEC3N is normalised: three signed ten-bit fields divided by 511, with w at 1. The field -512 is bounded to -1 as in the SNORM formats of D3D12 (declared policy, 0.002 away from the published formula). Each buffer has its own revision. A successful write lock, even a partial one, increments it and destroys all entries. Flags use the resource's decoding rules. No entry is served during any lock, including read-only locks. Read-only access preserves the revision.

Within a revision, byte offset (stream plus element), stride and type identify a converted stream. Only static buffers without a host copy retain a CPU copy shared across elements. Dynamic or managed buffers already provide host access. First access to a written static buffer may wait for the GPU. Application locks remain independent. UP draws retain their transient lifetime.

Each entry owns a transfer buffer from the resource manager. A draw retains a reference until binding on the final list, even across sampler heap rotation or eviction. Return to the pool waits for the GPU fence. Each source is limited to 32 entries and 8 MiB of converted data, evicting least recently used entries. The 8 MiB per-draw limit is unchanged. The CPU copy adds the source buffer size. Pressure on the shared pool and Win32 address space still needs measurement while driving.

## Reading the log

Subtract values between two `d3d12-direct-cadence` lines for the same device for `raw_conversions` (attributes), `raw_bytes` (bytes produced) and `raw_readbacks` (conversion GPU reads). These counters exclude UP. Add `--frametime-diagnostics --frame-profile` to time methods. Without profiling the guard neither calls the high-resolution counter nor updates nesting depth. Zeros in `total_method_us`, `total_calls` and `dev_*` percentiles then mean measurement is off. Frame census and GPU timestamps remain independent. Stream frequency rejection reports the number and D3D9 setting.

## Checks outside the game

- A synthetic D3D9 scene uses a four-vertex default buffer without a host copy. A thousand consecutive draws produce three conversions, 192 bytes and one GPU read. A read-only lock followed by a draw leaves the counters unchanged. Rewriting red and drawing again gives 6, 384 and 2 respectively. The reference draws the final colour directly. UP draws with heap rotation are still tested separately.
- WARP x64 with profiling passed 102 checks with nonzero method time. Hardware without profiling passed 104 x64 and 109 Win32 checks with no timed calls. No draw was rejected or skipped. Both hardware comparisons with D3D9On12 showed zero maximum difference. WARP mean differences were 0.1270 and 0.0042. Images were read back including the magenta area after rewriting. Each position 45 and 90 had the same hash across all six hardware outputs (30, 144, 1 000 Hz on x64 and Win32).
- Over 200 frames of 2 000 ordinary draws without raw attributes, reference then direct medians were 1.179 and 1.675 ms on x64 and 2.353 and 7.381 ms on Win32 in this pass. Direct mode showed overhead. This benchmark measures neither cache benefit nor driving. The official game still needs measurement on an isolated copy.
