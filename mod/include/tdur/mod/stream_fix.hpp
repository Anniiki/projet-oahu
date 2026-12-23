#pragma once

// Guarded correction of the world streaming, NEW STREAMING
// POLICY of the trials, never a routine found in the game, declared in
// docs/evidence/stream_fix.md. Off by default: armed only by
// TDUR_STREAM_FIX=1 (local --stream-fix option) on the audited
// retail image whose code bytes match every guard below; at the least gap
// (bytes, caller, argument, layout) nothing is done and the refusal is
// logged (modern refusal). TDUR_STREAM_FIX=2 (--stream-fix-dry) arms the
// same detour and the same policy in observation only: each decision is
// logged ("stream-fix-dry-retry", "stream-fix-dry-reset") and no routine
// of the game is ever called.
//
// Case (a) of docs/evidence/stream_fix.md: a sector stays "loading"
// (state 2) while no case of the file queue is owned by it (the read was
// never asked, as on the +0x2C path of 0x00706030, or it was lost), so
// that 0x007055B0 returns at once forever and the world stops streaming.
// The writer that turns a state 2 into a state 1 is unknown: a sector whose
// case was served and that waits for, or goes through, the instancing
// looks the same. So nothing is done while the instancing queue is not
// empty and its count moved during the last StuckMs (cause "instancing"),
// nor while that count is unread; a queue stuck at the same count (case
// (d), full at 63) stays covered.
// Policy: at the entry of 0x007055B0 (game's thread, the only caller
// 0x009B966E), when such a sector has stayed so for StuckMs, the game's
// own request routine 0x00705190 is called again on that slot with its
// own coordinates (it resets the sector through 0x00705CB0, which clears
// +0x2C and the state, then asks the read through 0x00706030): the lost
// request is launched again. After MaxRetries for the same episode, the
// game's own reset of the sectors 0x00705120 (drain of the file queue,
// reset of the 7 sectors) puts every sector back to wait; 0x007055B0 then
// starts the streaming again by itself (0x007053E0). Bounded: one action
// per sample, a reset at most every ResetCooldownMs, MaxActions in all.
//
// This header is the pure core: no Windows call, testable with a fake
// memory and fake routines. ASCII only: the DLL compiles its own files
// without /utf-8.
//
// Layout read in the game's readable code (beyond 0x006DD000), all
// addresses of the image at 0x400000 (docs/evidence/stream_fix.md):
// - 0x009B9665: lea eax,[esi+0x9C0] ; push eax ; mov eax,edi ;
//   call 0x007055B0 (return address 0x009B9673), its only direct caller;
// - 0x007055B0 (stdcall, argument gest_secteurs, EAX also read): returns
//   0 when the byte +0x0A is clear, at once while one sector is in state 2;
//   when +0x0B is clear it starts the streaming again (0x007053E0);
// - 0x00705190 (stdcall, 4 arguments: gest_secteurs, slot = gest_secteurs
//   + 0x10 + i * 0x10E90, int[2] area, int[2] sector in the area; RET
//   0x10): calls 0x00705CB0 on slot + 0x10 first, checks the coordinates
//   against the grid (gest_secteurs + 0x76608, + 0 and + 4) and calls
//   0x00706030 on the sector object (slot + 0x10);
// - 0x00705CB0 ends by clearing +0x04, +0x2C and the state +0x2A4 of the
//   sector object (RET 4);
// - 0x0070608B: 0x00706030 tests the byte +0x2C and skips the read;
// - 0x00705120 (stdcall, gest_secteurs; RET 4): drains the file queue
//   when a sector is in state 2, resets the 7 sectors, sets their
//   coordinates to -1 and clears +0x0B.

#include "tdur/mod/loading_probe.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace tdur::mod::stream_fix {

namespace probe = tdur::mod::loading_probe;

// --- Addresses, offsets and guards ------------------------------------------

inline constexpr std::uint32_t EntryAddress = 0x007055B0;
inline constexpr std::uint32_t RequestAddress = 0x00705190;
inline constexpr std::uint32_t ResetAddress = 0x00705120;
inline constexpr std::uint32_t CallerReturn = 0x009B9673;

// State "loading" of a sector (0x00706030), the one 0x007055B0 waits on.
inline constexpr std::uint32_t Loading = 2;

// From gest_secteurs.
inline constexpr std::uint32_t Enabled = 0x0A;       // byte, 0x007055B0 runs
inline constexpr std::uint32_t Started = 0x0B;       // byte, sectors started
inline constexpr std::uint32_t SlotOffset = 0x10;    // slot i, + i * stride
inline constexpr std::uint32_t SlotArea = 0x10E80;   // from the slot, int[2]
inline constexpr std::uint32_t SlotSector = 0x10E88; // from the slot, int[2]
inline constexpr std::uint32_t Grid = 0x76608;       // pointer
inline constexpr std::uint32_t GridAreas = 0x376C;   // from the grid
// Coordinates outside [0, CoordinateLimit] are refused before the call
// (0x00705190 checks them again against the grid).
inline constexpr std::int32_t CoordinateLimit = 255;

struct Guard {
    std::uint32_t address;
    std::span<const std::uint8_t> bytes;
    const char* name;
};

inline constexpr std::array<std::uint8_t, 14> CallerBytes{
    0x8D, 0x86, 0xC0, 0x09, 0x00, 0x00, 0x50,
    0x8B, 0xC7, 0xE8, 0x3D, 0xBF, 0xD4, 0xFF};
inline constexpr std::array<std::uint8_t, 12> EntryBytes{
    0x83, 0xEC, 0x10, 0x53, 0x55, 0x8B, 0x6C, 0x24, 0x1C, 0x57, 0x8B, 0xF8};
inline constexpr std::array<std::uint8_t, 16> RequestBytes{
    0x81, 0xEC, 0x14, 0x01, 0x00, 0x00, 0x53, 0x8B,
    0x9C, 0x24, 0x24, 0x01, 0x00, 0x00, 0x55, 0x8B};
inline constexpr std::array<std::uint8_t, 14> RequestResetBytes{
    0x8D, 0x46, 0x10, 0x57, 0x50, 0x89, 0x44,
    0x24, 0x1C, 0xE8, 0xF4, 0x0A, 0x00, 0x00};
inline constexpr std::array<std::uint8_t, 8> RequestEndBytes{
    0xC4, 0x14, 0x01, 0x00, 0x00, 0xC2, 0x10, 0x00};
inline constexpr std::array<std::uint8_t, 16> SectorResetEndBytes{
    0x89, 0x5D, 0x04, 0x88, 0x5D, 0x2C, 0x89, 0x9D,
    0xA4, 0x02, 0x00, 0x00, 0x5D, 0x5B, 0xC2, 0x04};
inline constexpr std::array<std::uint8_t, 16> RequestByteBytes{
    0x8A, 0x4E, 0x2C, 0x8B, 0x86, 0xB4, 0x02, 0x00,
    0x00, 0x83, 0xC4, 0x14, 0x84, 0xC9, 0x75, 0x46};
inline constexpr std::array<std::uint8_t, 16> ResetBytes{
    0x55, 0x8B, 0x6C, 0x24, 0x08, 0x8A, 0x45, 0x0B,
    0x84, 0xC0, 0x74, 0x5C, 0x53, 0x56, 0x33, 0xC9};
inline constexpr std::array<std::uint8_t, 11> ResetEndBytes{
    0x5F, 0x5E, 0xC6, 0x45, 0x0B, 0x00, 0x5B, 0x5D, 0xC2, 0x04, 0x00};

// Every byte the policy relies on, checked before the detour is attached.
inline constexpr std::array<Guard, 10> Guards{{
    {0x009B9665, CallerBytes, "caller"},
    {EntryAddress, EntryBytes, "entry"},
    {RequestAddress, RequestBytes, "request"},
    {0x007051AE, RequestResetBytes, "request-reset"},
    {0x00705394, RequestEndBytes, "request-end1"},
    {0x007053CD, RequestEndBytes, "request-end2"},
    {0x00705E2B, SectorResetEndBytes, "sector-reset-end"},
    {0x0070608B, RequestByteBytes, "request-byte"},
    {ResetAddress, ResetBytes, "reset"},
    {0x00705181, ResetEndBytes, "reset-end"},
}};

// --- View
// ----------------------------------------------------------------------

struct SectorView {
    std::uint32_t state{};
    std::uint8_t request{}; // byte + 0x2C of the 0x00706030 object
    // Area x, y then sector x, y in the area (0x00705190's arguments).
    std::array<std::int32_t, 4> coords{-1, -1, -1, -1};
    bool owned{}; // a used case of the file queue is owned by it
};

struct View {
    bool readable{};           // the cell 0x00FA48B0 was read
    std::uint32_t streaming{}; // gest_streaming (0: none yet)
    std::uint32_t sectors{};   // gest_secteurs
    bool fault{};              // a read under the pointer failed
    std::uint8_t enabled{}, started{};
    bool grid{}; // grid descriptor and its areas readable, non-null
    bool queue_readable{};
    std::array<SectorView, probe::SectorCount> sector{};
    std::int32_t instancing{-1}; // count of the instancing queue, -1 unread
    // Filled by the runtime from the detoured call: its stack argument and
    // its return address.
    std::uint32_t argument{}, caller{};
};

// The view through `read`. False only when the cell of gest_streaming is
// unreadable; the other parts carry their own flags.
bool ReadView(probe::Reader read, void* context, View& output) noexcept;

// Slot and sector object of sector `index`.
[[nodiscard]] std::uint32_t Slot(std::uint32_t sectors,
                                 unsigned index) noexcept;

// --- Policy ------------------------------------------------------------------

enum class Action : std::uint8_t { none, retry, reset, skip };
// Why nothing is done (skip), or what was seen (none).
enum class Cause : std::uint8_t {
    none,
    unreadable, // view or queue unreadable
    caller,     // argument or return address not the expected ones
    inactive,   // 0x007055B0 would not stream (+0x0A or +0x0B clear)
    grid,       // grid descriptor unreadable
    coords,     // coordinates outside [0, CoordinateLimit]: reset only
    cooldown,   // retries spent, reset not yet allowed
    spent,      // MaxActions reached
    instancing, // instancing count unread, or not empty and moving
};
[[nodiscard]] const char* ActionName(Action action) noexcept;
[[nodiscard]] const char* CauseName(Cause cause) noexcept;

struct Decision {
    Action action{};
    Cause cause{};
    int sector{-1};
    std::uint64_t held_ms{}; // how long the sector has been lost
    unsigned attempt{};      // retry number in the episode (1-based)
};

// One writer, the game's thread at the entry of 0x007055B0.
// An episode is one unbroken state 2 of a sector: its retries are counted
// until it leaves state 2 (or a reset), even when a case of the file queue
// is owned by it for a while in between; requests lost again and again in
// the same state 2 thus lead to the reset of the sectors (declared).
class Policy {
  public:
    static constexpr std::uint64_t StuckMs = 5000;
    static constexpr unsigned MaxRetries = 2;
    static constexpr std::uint64_t ResetCooldownMs = 60000;
    static constexpr unsigned MaxActions = 24;
    // The decision for this sample; a retry or a reset is counted as done
    // (the runtime performs it right after).
    Decision observe(const View& view, std::uint64_t now_ms) noexcept;
    [[nodiscard]] unsigned actions() const noexcept { return actions_; }

  private:
    // Start of the current lost state 2 of each sector; tracked_ false:
    // not lost.
    std::array<std::uint64_t, probe::SectorCount> since_{};
    std::array<bool, probe::SectorCount> tracked_{};
    std::array<unsigned, probe::SectorCount> retries_{};
    // Last count of the instancing queue seen and when it last changed
    // (inst_known_ false: none seen since gest_streaming appeared).
    std::int32_t inst_last_{};
    std::uint64_t inst_changed_{};
    bool inst_known_{};
    std::uint64_t last_reset_{};
    bool reset_done_{};
    unsigned actions_{};
};

// --- Lines -------------------------------------------------------------------

inline constexpr std::size_t LineBytes = 512;
// "stream-fix-retry", "stream-fix-reset" or "stream-fix-skip": the
// decision, the sector as seen before and the states after (`after` is the
// view read again after the call; null for a skip). `dry`: observation
// only, "stream-fix-dry-retry" or "stream-fix-dry-reset" (no call, no
// `after`).
bool FormatDecision(const Decision& decision, const View& before,
                    const View* after, std::uint64_t ms, std::uint32_t cost_us,
                    std::span<char> output, bool dry = false) noexcept;

// --- Ramp --------------------------------------------------------------------

// x86 ramp placed as the Detours detour of 0x007055B0: registers, flags,
// stack and arguments untouched:
//   pushfd ; pushad ; cld ; push esp ; call dword ptr [fix] ; add esp,4 ;
//   popad ; popfd ; jmp dword ptr [trampoline]
// `fix` holds a void __cdecl (const std::uint32_t* frame) function; frame
// points to the pushad block: frame[FrameReturn] is the return address of
// the detoured call and frame[FrameArgument] its first stack argument.
inline constexpr std::size_t RampBytes = 32;
inline constexpr std::size_t FrameReturn = 9;
inline constexpr std::size_t FrameArgument = 10;
void BuildRamp(std::span<std::uint8_t, RampBytes> code, std::uint32_t fix_cell,
               std::uint32_t trampoline_cell) noexcept;

} // namespace tdur::mod::stream_fix

// --- Runtime (stream_fix_hook.cpp, observation DLL) --------------------------

// Process attach: arms the correction for TDUR_STREAM_FIX=1, the
// observation only for TDUR_STREAM_FIX=2 (absent or "0": nothing, anything
// else: a logged refusal). Never fails the attach; true when armed.
bool TdurInstallStreamFix() noexcept;
[[nodiscard]] bool TdurStreamFixArmed() noexcept;
