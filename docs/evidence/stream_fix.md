# Guarded recovery for world streaming

The mod adds its own recovery policy for a fault seen during driving. Sections of the world stop loading, the terrain goes flat and the map loads indefinitely. **Disabled by default.** No in-game result has been validated.

Five possible causes are named below:

- (a) A sector stays in the loading state (state 2) without owning a read queue slot, so 0x007055B0 returns immediately on every frame. Recovery targets this case.
- (b) A read was canceled but its slot remains allocated.
- (c) A slot is allocated but never served.
- (d) Instancing is refused because its queue is full (63 entries).
- (e) The sector is in state 3 and its terrain stays flat.

The only direct write to game memory is a detour at the entry to 0x007055B0 in readable code. Recovery calls the game's own routines 0x00705190 and 0x00705120 with the arguments the game uses. It never reads 0x00401000 through 0x006DCFFF.

## Evidence from readable code above 0x006DD000

The review compared disassembly and call records with a read-only check of bytes in the reference executable (SHA-256 `3e371d49...`).

| Address | Observation | Implication |
| --- | --- | --- |
| 0x009B9665 | `lea eax,[esi+0x9C0] ; push eax ; mov eax,edi ; call 0x007055B0` | Only direct caller of 0x007055B0 in the call records. Returns to 0x009B9673 |
| 0x007055B0 | `sub esp,0x10 ; push ebx ; push ebp ; mov ebp,[esp+0x1C] ; push edi ; mov edi,eax`, `RET 4` | Stack argument `gest_secteurs` and an input in EAX. The stub saves all registers |
| 0x00705190 | 4 stack arguments (`gest_secteurs`, slot `gest_secteurs + 0x10 + i * 0x10E90`, area `int[2]`, sector `int[2]`), `RET 0x10`, EBX EBP ESI EDI restored | Callable as `__stdcall`. Only direct caller of 0x00706030 |
| 0x007051AE | `call 0x00705CB0` on the slot + 0x10 before any other operation | A request starts by resetting the sector |
| 0x00705E2B | End of 0x00705CB0. Clears `+0x04`, `+0x2C` and state `+0x2A4`, `RET 4` |  |
| 0x0070608B | 0x00706030 checks byte `+0x2C` and skips the read | Possible path to case (a) |
| 0x00705120 | `RET 4`, sets ESI = 0x010E80C0 before draining, restores EBX ESI EDI EBP | Callable as `__stdcall` |

**The call sequence weakens the original hypothesis.** The only direct caller of 0x00706030 is 0x00705190. Just before the call it runs 0x00705CB0, and 0x00705CB0 always clears `+0x2C`. Only 0x00706E30 (a read-only area lookup) and `sprintf` intervene. The `+0x2C` branch of 0x00706030 would require another thread to set the byte again in that interval (never observed) or an unknown indirect caller. Recovery handles any state 2 sector without an owned slot, whether the cause is the `+0x2C` path, a canceled and released slot or a drained queue. The write that changes state 2 to state 1 through a computed pointer remains unidentified.

A sector waiting for instancing or undergoing it after a completed read might still show state 2 without a slot. That would make it look lost. A retry resets the sector through 0x00705CB0, which also calls 0x006FA640 when `[0x010E7FA0]` is nonzero. A full reset clears all 7 sectors. If an instancing queue entry still refers to a sector, recovery could erase data in use. This risk explains the instancing check in step 3 and the plan to observe first.

## Enabling recovery

- Set `TDUR_STREAM_FIX=1` for recovery or `TDUR_STREAM_FIX=2` for **observation only**. Both use the same guards, detour and policy. Observation logs each decision (`stream-fix-dry-retry` or `stream-fix-dry-reset`) without invoking a game routine for recovery. An unset variable or `0` leaves the feature off. Other values log `stream-fix-invalid-selection` and leave it off.

- At DLL load, checks cover launcher verification, base 0x00400000, the i386 PE header, readable cells and **ten byte sequences** in `stream_fix.hpp` (caller, entry, request, its reset and both exits, end of 0x00705CB0, `+0x2C` check, sector reset and its exit). A mismatch logs `stream-fix-refused cause=identity|image-base|header|region|bytes|ramp got=<guard>:<bytes>` and leaves the hook detached. Otherwise a stub (`pushfd ; pushad ; cld ; push esp ; call [recovery] ; add esp,4 ; popad ; popfd ; jmp [trampoline]`) redirects the entry to 0x007055B0. The `stream-fix-armed` entry lists addresses, guards and thresholds.

## Recovery policy and thresholds set before the trial

At entry to 0x007055B0, the policy samples at most once every 100 ms on a single calling thread. Calls on another thread log `stream-fix-skip cause=thread` and take no action.

1. Guarded reads (`VirtualQuery`, excluding guard pages) cover all 7 states, byte `+0x2C`, the four coordinates of each slot, bytes `+0x0A` and `+0x0B`, the grid used by 0x00705190 and the owners of the 32 read queue slots.
2. A sector is **lost** if it is in state 2 and owns no occupied slot. Timing starts when it becomes lost. A slow read that still owns its slot is left alone regardless of time in state 2.
3. After **5 s** lost (`StuckMs`), the intercepted argument must equal `*(0x00FA48B0) + 0x9C0` and the return address must be 0x009B9673 (otherwise `cause=caller`). Bytes `+0x0A` and `+0x0B` must both be nonzero (`cause=inactive`), and the grid must be readable (`cause=grid`). The instancing count must be readable and either zero or unchanged for at least 5 s (`cause=instancing`). An accepted entry could still refer to the sector. A queue stuck at 63 in case (d) remains eligible. Fewer than 24 actions must have occurred (`cause=spent`). Sampling every 100 ms can miss a change and reversal between samples.
   - **Retry** up to 2 times per episode. Call 0x00705190 on the sector slot with copies of its own coordinates if they fall within [0, 255]. The game resets the sector (including `+0x2C`) and requests the read. The recovery timer starts over.
   - Otherwise **reset all sectors to pending** through 0x00705120 at most once every 60 s (`cause=cooldown`). Then 0x007055B0 resumes streaming on its own through 0x007053E0. The game reads the current sector synchronously. Out-of-grid coordinates lead directly to a reset (`cause=coords`).
4. Each sample allows one action, starting with the sector lost the longest. An episode ends when the sector leaves state 2 or a reset occurs. Retries accumulate across uninterrupted state 2, even if the sector owns a slot between losses. Repeated losses in state 2 therefore lead to a full reset after two retries.

A retry requests an asynchronous read. A reset drains the queue synchronously and causes a visible hitch of unknown duration. This trade-off is why recovery defaults to off.

## Limits

- A **spot** in state 2 makes 0x009B9640 skip 0x007055B0, so execution never reaches the detour.
- In (b), a canceled slot remains allocated. In (c), a slot remains unserved. The sector still owns the slot in both cases and recovery leaves it alone.
- Case (d), instancing refused with the queue at 63, relies on retry and reset once the count has held steady for 5 s. A full queue can cause another failure. An entry could still refer to the sector being reset. Only an observation run can help estimate this risk.
- Case (e), a sector in state 3 with flat terrain, falls outside state 2. A retry can itself lead to state 3 if the game refuses the read request.

## Log

- The `stream-fix-call` line records the action and sector just before a game routine runs, leaving a trace if the call fails.
- The `stream-fix-retry` and `stream-fix-reset` lines record `ms`, sector, time lost, attempt, cause, prior state and byte `+0x2C`, coordinates and instancing count. They also give the resulting state, slot ownership, all 7 resulting states and call cost (`cost_us` measured with QPC).
- In observation mode `stream-fix-dry-retry` and `stream-fix-dry-reset` record the decision and sector without a call or resulting state.
- The `stream-fix-skip` line reports each cause at most once every 10 s.
- The log allows 2 000 lines before `stream-fix-quota-spent`.

## Synthetic tests outside the game

The `mod/tests/stream_fix_test.cpp` tests (CTest `observation_stream_fix`) check that guards lie outside the protected range, that bytes agree (call target at 0x009B966E, call to 0x00705CB0 and stack cleanup) and that offsets match the loading probe. Synthetic memory covers slot ownership, a missing grid, a null pointer, an unreadable cell and exclusion of the protected range. Policy checks cover the 5 s delay, two retries, reset, the 60 s cooldown, clearing the count after service, retaining retries between losses, leaving owned slots alone, an unexpected caller, inactive streaming, the grid, coordinates and an unreadable queue. They also cover changing, unreadable or zero instancing counts and a count stalled at 63, clearing history when `gest_streaming` disappears, longest loss first and the 24-action limit. Other checks cover maximum log widths and observation lines. A test function reads EAX and a stack argument through the stub to check registers, stack, direction flag, return address and the argument seen by recovery.

Recovery is experimental. In-game behavior remains unverified.
