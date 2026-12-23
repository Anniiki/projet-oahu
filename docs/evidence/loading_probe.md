# World streaming probe

This observation mod diagnostic runs in controlled trials, outside normal player sessions. It investigates a failure seen during driving. Sections of the world stop loading, then opening the map leaves the game loading indefinitely. A player also reported the problem in the original game and Platinum without the mod. The probe makes no correction.

The probe is designed to preserve game behavior and the rendered image. Its only change to game memory is a detour at the entry to 0x009A62F0. Control returns to the original code with registers, flags, stack and arguments intact. The probe never reads 0x00401000 through 0x006DCFFF, even indirectly. Before following a game pointer it checks the region with `VirtualQuery` once per region per sample. It skips uncommitted, unreadable and guard pages so a stale pointer cannot consume a guard page such as one on another thread's stack. Exception handling covers regions freed between the query and the copy.

## Enabling the probe

- Use `TDUR_LOADING_PROBE=1`. An unset variable or `0` leaves the probe off. Any other value logs `loading-probe-invalid-selection` and the game continues without the probe.

- At DLL load (`DllMain`), the probe checks launcher verification (`TDUR_RETAIL_EXECUTABLE_VERIFIED=1`), base 0x00400000, the i386 PE header and readable regions. The first five bytes at 0x009A62F0 must be `A1 38 72 0E 01` (`mov eax,[0x010E7238]`). A mismatch logs `loading-probe-refused cause=identity|image-base|header|region|bytes|ramp` with the observed bytes and leaves the probe detached. Otherwise a 32-byte x86 stub (`pushfd ; pushad ; cld ; call [probe] ; popad ; popfd ; jmp [trampoline]`) redirects the entry at 0x009A62F0. The `loading-probe-armed` line records the address, guard bytes, periods and quota.
- The game thread samples at entry to 0x009A62F0 at most once every 100 ms. If the entry has not run for 2 s, successful bridge presentations provide a fallback (`src=present`) so the trial can still collect data.

## Data read from the game (readable code above 0x006DD000)

The offsets come from comparing disassembly across routines. The core tests check the relationships below.

| Object | Address | Evidence |
| --- | --- | --- |
| `gest_streaming` | `*(0x00FA48B0)` | 16 bytes checked in memory during a session |
| `gest_secteurs` | `gest_streaming + 0x9C0` | 0x009B9640 (`in_EAX + 0x9C0`) |
| Sector i state (7 sectors) | `gest_secteurs + 0x2C4 + i * 0x10E90` | 0x007055B0 |
| Byte `+0x2C` in 0x00706030 | `gest_secteurs + 0x4C + i * 0x10E90` | 0x00706030 (object in ESI = `gest_secteurs + 0x20 + i * 0x10E90`, state at `ESI + 0x2A4`) |
| Sector read owner | `gest_secteurs + 0x20 + i * 0x10E90` | 0x00706030 (sixth argument to 0x009A4D40) |
| Sector name | `gest_secteurs + 0x10E20 + i * 0x10E90` | Inferred from 0x00706030 (copy to `ESI + 0x10E00`) |
| Coordinates (-1 if absent) | `gest_secteurs + 0x10E90 + i * 0x10E90`, `+ 4` | 0x007055B0 (`+0x10E80` and `+0x10E84` within the sector) |
| Current sector | `gest_secteurs + 0x76600` | 0x007055B0 |
| Spot j state (3 spots) | `gest_streaming + 0x2C4 + j * 0x330` | 0x009B9640 |
| Read queue | Object 0x010E80C0, 32 slots of 0x538 bytes starting at `+0x1C` | 0x009A2BD0, 0x009A4D40 |
| Slot owner, in use, name, canceled, priority | `+0x410`, `+0x414`, `+0x415`, `+0x528`, `+0x530` | 0x009A4D40, 0x009A2A90, 0x009A29F0, 0x009A2BD0 |
| Queue current slot, busy, done | `+0x56590`, `+0x56594`, `+0x56595` | 0x009A2BD0 |
| Instancing queue | `*(0x010E7238) + 0x314`, requests refused from 63 onward | 0x009B4490 and its callers (`mov esi,[0x010E7238]`) |

The offsets for the 4 zones and the current zone remain unknown. The probe skips them and logs `zones=missing` at startup.

## Log entries

- The sample format is `loading-probe src=tick|present seq ms why=first|change|queue|hold|beat ticks cost_us cost_max_us pres gs gsec fault cur sec0..sec6 sp q used cancel inst s2ms`. The sector field is `sec<i>=state/byte+0x2C/x,y/name`. The three spots appear in `sp=` and the queue in `q=busy/done/current-slot`. Fields `used` and `cancel` count used and canceled slots, `inst` counts instancing entries and `s2ms` gives the longest ongoing state 2 duration. Since the previous line, `ticks` counts entry calls, `cost_us` and `cost_max_us` give total and maximum probe time in µs and `pres` counts bridge presentations. A null `gest_streaming` leaves only the two pointers in the snapshot.
- The queue line `loading-probe-queue ... q k<slot>=canceled/owner/priority/name` lists each occupied slot. The owner is `s<i>` for a sector, `gs+0x...` within the manager or the address otherwise. The name is the last 31 characters of the path.
- World changes (pointers, states, bytes, coordinates or spots) produce `why=change`. Changes in slot use, cancellation, ownership or instancing queue fullness produce `why=queue` with a queue line at most once per second. A sector or spot holding state 2 produces a sample with the queue every second. Otherwise the interval is 10 s. Busy, done and current slot are logged but excluded from comparisons. During driving the queue serves all game reads and can change almost every 100 ms sample.
- The budget is 20 000 lines. With fewer than 4 000 left, `loading-probe-scarce` appears once. Only world changes and state 2 holds continue, reserving space for states 2 and 3. Logging ends with `loading-probe-quota-spent ms lines`. The `observation_loading_probe` test simulates sustained activity over 30 min, with queue changes at every sample and a sector loading for 3 s out of every 10. It stays below 16 000 lines and leaves the reserve intact.

## Overhead

Two QPC readings bracket each probe call at 0x009A62F0, including sampling and logging, and each presentation callback. Every line reports total and longest call time since the previous line (`cost_us` and `cost_max_us`), plus the presentation count (`pres`). The synchronous cost of writing a line appears in the next line. The two QPC reads themselves are excluded.

## Tests outside the game

- The `observation_loading_probe` test uses synthetic memory to check each offset and ensure the protected range is never requested, even indirectly. It covers the first sample, changes, holds, heartbeats, full instancing queue, queue logging at most once per second, exclusion of busy and done from comparisons and reserve mode with holds but no queue or heartbeat. It checks the 30 min budget below 16 000 lines, cost fields and both lines at maximum width. The stub runs ahead of test functions (`__fastcall`, three-argument `__stdcall`, argument in EAX) to verify register and direction flag restoration.

## Limits

- The tests never touch the game. Only an in-game trial can confirm attachment to the game image, the frequency of calls to 0x009A62F0 and offset accuracy.
- The sector name and ownership of spot reads are inferred. Zones are not sampled.
- Fallback reads from the presentation callback are unsynchronized if streaming runs on another thread.
