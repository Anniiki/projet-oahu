#pragma once

// Probe of the world streaming, NEW DIAGNOSTIC POLICY of
// the trials, never part of a player's session, declared in
// docs/evidence/loading_probe.md. Armed only by TDUR_LOADING_PROBE=1
// (local --loading-probe option) on the audited retail image.
// It reads, on the game's thread, the states of the 7 sectors and of the 3
// spots of the streaming, the file queue and the instancing queue, and
// writes one bounded line at each change of the world (sectors, spots,
// pointers), at most one a second for a change of the file queue's cases
// or of the instancing queue's fullness (the queue serves every read of
// the game: its busy and done flags and current case are shown, never
// compared), one per second while a sector or a spot stays "loading"
// (state 2) and one every 10 s otherwise. Near the end of its line quota
// ("scarce"), only the world changes and the holds are written.
// It writes nothing to the game's memory and never reads 0x00401000 to
// 0x006DCFFF.
//
// This header is the pure core: no Windows call, testable with a fake
// memory. ASCII only: the DLL compiles its own files without /utf-8.
//
// Layout, read in the game's readable code (see
// docs/evidence/loading_probe.md), all addresses of the image at 0x400000:
// - 0x009B9640 skips the sector streaming 0x007055B0 while one of the 3
//   spots is in state 2 (gest_streaming + 0x2C4 + j * 0x330);
// - 0x007055B0 (argument gest_secteurs = gest_streaming + 0x9C0) returns at
//   once while one of the 7 sectors is in state 2 (gest_secteurs + 0x2C4 +
//   i * 0x10E90); coordinates of sector i at gest_secteurs + 0x10E90 +
//   i * 0x10E90 (-1: none), current sector pointer at + 0x76600;
// - 0x00706030 (sector object in ESI = gest_secteurs + 0x20 + i * 0x10E90,
//   state at ESI + 0x2A4) asks no read when ESI + 0x2C is set and still
//   puts the sector in state 2; it copies the sector name to ESI + 0x10E00
//   and gives ESI as the owner of its read;
// - file queue object 0x010E80C0: 32 cases of 0x538 bytes from + 0x1C,
//   owner + 0x410, used + 0x414, name + 0x415, cancelled + 0x528, priority
//   + 0x530; current case pointer + 0x56590, busy + 0x56594, done
//   + 0x56595 (0x009A2BD0, 0x009A4D40, 0x009A2A90, 0x009A29F0);
// - instancing queue *(0x010E7238): count + 0x314, refused from 63 on
//   (0x009B4490 and its callers);
// - probe point 0x009A62F0, which starts with mov eax,[0x010E7238].

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace tdur::mod::loading_probe {

// --- Addresses and offsets ---------------------------------------------------

inline constexpr std::uint32_t TickAddress = 0x009A62F0;
inline constexpr std::array<std::uint8_t, 5> TickGuard{0xA1, 0x38, 0x72, 0x0E,
                                                       0x01};
inline constexpr std::uint32_t StreamingCell = 0x00FA48B0;
inline constexpr std::uint32_t FileQueue = 0x010E80C0;
inline constexpr std::uint32_t InstancingCell = 0x010E7238;

inline constexpr unsigned SectorCount = 7;
inline constexpr unsigned SpotCount = 3;
inline constexpr unsigned CaseCount = 32;

inline constexpr std::uint32_t SectorsOffset = 0x9C0; // from gest_streaming
inline constexpr std::uint32_t SectorStride = 0x10E90;
// From gest_secteurs.
inline constexpr std::uint32_t SectorState = 0x2C4;
inline constexpr std::uint32_t SectorRequest = 0x4C;
inline constexpr std::uint32_t SectorOwner = 0x20;
inline constexpr std::uint32_t SectorName = 0x10E20;
inline constexpr std::uint32_t SectorCoords = 0x10E90;
inline constexpr std::uint32_t CurrentSector = 0x76600;
// From gest_streaming.
inline constexpr std::uint32_t SpotState = 0x2C4;
inline constexpr std::uint32_t SpotStride = 0x330;
// File queue.
inline constexpr std::uint32_t QueueCases = 0x1C;
inline constexpr std::uint32_t CaseStride = 0x538;
inline constexpr std::uint32_t CaseOwner = 0x410;
inline constexpr std::uint32_t CaseUsed = 0x414;
inline constexpr std::uint32_t CaseName = 0x415;
inline constexpr std::uint32_t CaseNameBytes = 0x104;
inline constexpr std::uint32_t CaseCancelled = 0x528;
inline constexpr std::uint32_t CasePriority = 0x530;
inline constexpr std::uint32_t QueueCurrent = 0x56590;
inline constexpr std::uint32_t QueueBusy = 0x56594;
inline constexpr std::uint32_t QueueDone = 0x56595;
// Instancing queue.
inline constexpr std::uint32_t InstancingCount = 0x314;
inline constexpr std::int32_t InstancingFull = 63;

// The protected zone of the image, never read (whatever a pointer says).
inline constexpr std::uint32_t ProtectedBegin = 0x00401000;
inline constexpr std::uint32_t ProtectedEnd = 0x006DD000;
// True when [address, address + size) touches the protected zone, the
// first 64 KiB or wraps.
[[nodiscard]] bool Forbidden(std::uint32_t address, std::size_t size) noexcept;

// --- Snapshot ----------------------------------------------------------------

// Reads `size` bytes at `address` into `output`; false when unreadable.
using Reader = bool (*)(void* context, std::uint32_t address, void* output,
                        std::size_t size) noexcept;

inline constexpr std::size_t SectorNameBytes = 24; // NUL included
inline constexpr std::size_t CaseNameShown = 32;   // NUL included

struct Sector {
    std::uint32_t state{};
    std::uint8_t request{}; // byte + 0x2C of the 0x00706030 object
    std::int32_t x{-1}, y{-1};
    std::array<char, SectorNameBytes> name{}; // sanitized
};

struct Case {
    bool used{}, cancelled{};
    std::uint32_t owner{};
    std::uint8_t priority{};
    std::array<char, CaseNameShown> name{}; // end of the path, sanitized
};

struct Snapshot {
    bool streaming_readable{}; // the cell 0x00FA48B0 was read
    std::uint32_t streaming{}; // gest_streaming (0: none yet)
    bool fault{};              // a read under a non-null pointer failed
    std::uint32_t current_sector{};
    std::array<Sector, SectorCount> sectors{};
    std::array<std::uint32_t, SpotCount> spots{};
    bool queue_readable{};
    std::uint8_t busy{}, done{};
    std::uint32_t current_case{}; // pointer
    std::array<Case, CaseCount> cases{};
    bool instancing_readable{};
    std::int32_t instancing{};
};

// The snapshot through `read`. False only when the cell of gest_streaming
// is unreadable; the other parts carry their own flags.
bool Read(Reader read, void* context, Snapshot& output) noexcept;

// Sector index whose 0x00706030 object is `owner`, -1 otherwise.
[[nodiscard]] int OwnerSector(const Snapshot& snapshot,
                              std::uint32_t owner) noexcept;
// Index of the current case of the file queue, -1 when none or misaligned.
[[nodiscard]] int CurrentCase(const Snapshot& snapshot) noexcept;
// Copy of a NUL-terminated (or full) game string, keeping its last
// characters, letters, digits and "-_.\\/" only (others become '?').
void Sanitize(std::span<const char> source, std::span<char> output,
              bool keep_end) noexcept;

// --- Decisions ---------------------------------------------------------------

// change: the world; queue: the cases of the file queue or the fullness
// of the instancing queue only, at most every queue_ms.
enum class Why : std::uint8_t { first, change, queue, hold, beat };
[[nodiscard]] const char* WhyName(Why why) noexcept;

struct Decision {
    bool write{};
    Why why{};
    bool queue{}; // also the queue line
    // Longest current state 2 of a sector or a spot, in ms.
    std::uint32_t loading_ms{};
};

// Change detection and holds of the probe (one writer, the sampling side).
// `scarce`: the line quota nears its end; queue changes and beats are no
// longer written, the world changes and the holds still are.
class Tracker {
  public:
    static constexpr std::uint64_t hold_ms = 1000;
    static constexpr std::uint64_t beat_ms = 10000;
    static constexpr std::uint64_t queue_ms = 1000;
    Decision observe(const Snapshot& snapshot, std::uint64_t now_ms,
                     bool scarce = false) noexcept;

  private:
    struct World {
        std::uint32_t streaming{}, current_sector{};
        bool streaming_readable{}, fault{};
        std::array<std::uint32_t, SectorCount> state{};
        std::array<std::uint8_t, SectorCount> request{};
        std::array<std::int32_t, SectorCount> x{}, y{};
        std::array<std::uint32_t, SpotCount> spots{};
        bool operator==(const World&) const = default;
    };
    struct Queue {
        bool queue_readable{};
        std::uint32_t used{}, cancelled{};
        std::array<std::uint32_t, CaseCount> owners{};
        bool instancing_full{};
        bool operator==(const Queue&) const = default;
    };
    static World WorldOf(const Snapshot& snapshot) noexcept;
    static Queue QueueOf(const Snapshot& snapshot) noexcept;
    bool known_{};
    World world_{};
    Queue queue_{}; // as last written with a queue line
    std::uint64_t last_write_{}, last_queue_write_{};
    // Start of the current state 2 of each sector and spot (0: none).
    std::array<std::uint64_t, SectorCount + SpotCount> loading_since_{};
};

// --- Lines -------------------------------------------------------------------

struct LineHeader {
    const char* source{}; // tick or present
    std::uint32_t sequence{};
    std::uint64_t ms{};    // since arming
    std::uint32_t ticks{}; // calls of the probe point since the last line
    // Own cost since the last line (QPC, measured around the probe point's
    // call and each presentation's): total and longest call, in us, and
    // the presentations of the display bridge counted meanwhile.
    std::uint32_t cost_us{}, cost_max_us{}, presents{};
};

// "loading-probe": the two pointers, sectors, spots, queue summary and
// instancing count; only the two pointers when gest_streaming is null.
// "loading-probe-queue": each used case. Both under LineBytes with every
// value at its widest; false when `output` is too small.
inline constexpr std::size_t LineBytes = 2048;
bool FormatProbe(const Snapshot& snapshot, const Decision& decision,
                 const LineHeader& header, std::span<char> output) noexcept;
bool FormatQueue(const Snapshot& snapshot, const LineHeader& header,
                 std::span<char> output) noexcept;

// --- Ramp --------------------------------------------------------------------

// x86 ramp placed as the Detours detour of the probe point: registers,
// flags, stack and arguments untouched, whatever the calling convention:
//   pushfd ; pushad ; cld ; call dword ptr [probe] ; popad ; popfd ;
//   jmp dword ptr [trampoline]
// `probe` holds a void __cdecl (void) function.
inline constexpr std::size_t RampBytes = 32;
void BuildRamp(std::span<std::uint8_t, RampBytes> code,
               std::uint32_t probe_cell,
               std::uint32_t trampoline_cell) noexcept;

} // namespace tdur::mod::loading_probe

// --- Runtime (loading_probe_hook.cpp, observation DLL)
// ------------------------

// Process attach: arms the probe for TDUR_LOADING_PROBE=1 (absent or "0":
// nothing, anything else: a logged refusal). Never fails the attach; true
// when armed.
bool TdurInstallLoadingProbe() noexcept;
[[nodiscard]] bool TdurLoadingProbeArmed() noexcept;
// Each successful presentation of the display bridge: samples when the
// probe point has not run for 2 s (the probe point may not run per image).
void TdurLoadingProbePresented() noexcept;
