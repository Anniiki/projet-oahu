// Runtime of the guarded correction of the world streaming (new streaming
// policy, off by default). See stream_fix.hpp and
// docs/evidence/stream_fix.md.
//
// Armed once, at the process attach, by TDUR_STREAM_FIX=1 on the audited
// retail image: every guard of stream_fix.hpp (caller, entry, request,
// resets, the +0x2C test) must match byte for byte, else nothing is
// attached and the refusal is logged. The Detours detour of 0x007055B0 is
// a ramp that saves every register and the flags, hands the frame to
// OnEntry and jumps to the trampoline: the game's arguments, stack and
// results are untouched. OnEntry runs on the game's thread only (the
// first thread seen; another one is refused), samples at most every
// 100 ms, reads the game's memory through a guarded copy (VirtualQuery,
// never the protected zone 0x00401000 to 0x006DCFFF) and, when the policy
// says so, calls the game's own routines 0x00705190 (request of one
// sector) or 0x00705120 (reset of the sectors) with the arguments the game
// itself gives them. It writes nothing to the game's memory itself but the
// detour. TDUR_STREAM_FIX=2 arms the same detour, guards and policy in
// observation only: the decisions are logged, no routine is ever called.
// ASCII only.
#include "tdur/mod/stream_fix.hpp"

#include "tdur/mod/observation_hooks.hpp"

#include <detours.h>

#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstring>

namespace {
using namespace tdur::mod::stream_fix;

constexpr std::int64_t SampleMs = 100;
constexpr std::uint32_t LineQuota = 2000;
// A skip of the same cause is written at most this often.
constexpr std::uint64_t SkipEveryMs = 10000;

using RequestRoutine = void(__stdcall*)(std::uint32_t, std::uint32_t,
                                        const std::int32_t*,
                                        const std::int32_t*);
using ResetRoutine = void(__stdcall*)(std::uint32_t);

constinit std::atomic<bool> armed{false};
constinit std::atomic<DWORD> game_thread{0};
// Observation only (TDUR_STREAM_FIX=2): set once before the detour is
// attached, read on the game's thread afterwards.
bool dry_run = false;
// Detours variables: the entry, then its trampoline; the function the ramp
// calls. Fixed addresses for the process lifetime.
void* entry_trampoline = nullptr;
void* fix_function = nullptr;

// State of the game's thread only (OnEntry refuses any other thread).
bool inside = false;
bool other_thread_logged = false;
std::int64_t frequency = 1;
std::int64_t armed_at = 0;
std::int64_t last_sample = 0;
std::uint32_t lines_left = LineQuota;
bool quota_logged = false;
// One slot per Cause (instancing is the last one).
constexpr std::size_t CauseCount =
    static_cast<std::size_t>(Cause::instancing) + 1;
std::array<std::uint64_t, CauseCount> skip_written{};
std::array<bool, CauseCount> skip_seen{};
Policy policy;
View view;
View after;
std::array<char, LineBytes> line{};

std::int64_t Qpc() noexcept {
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

void Record(const char* event, DWORD error = ERROR_SUCCESS) noexcept {
    TdurObservationRecord(event, error);
}

// Regions found readable during the current sample (reset by Step).
struct Region {
    std::uintptr_t begin{}, end{};
};
std::array<Region, 8> regions{};
std::size_t region_count = 0;

bool ReadableRegion(std::uintptr_t address, std::uintptr_t& end) noexcept {
    for (std::size_t index = 0; index < region_count; ++index)
        if (address >= regions[index].begin && address < regions[index].end) {
            end = regions[index].end;
            return true;
        }
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(reinterpret_cast<const void*>(address), &info,
                     sizeof(info)) != sizeof(info) ||
        info.State != MEM_COMMIT ||
        (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0 ||
        (info.Protect &
         (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
          PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) == 0)
        return false;
    const auto begin = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
    end = begin + info.RegionSize;
    if (region_count < regions.size())
        regions[region_count++] = {begin, end};
    return true;
}

bool CopyGuarded(std::uintptr_t address, void* output,
                 std::size_t size) noexcept {
    __try {
        std::memcpy(output, reinterpret_cast<const void*>(address), size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Copy of game memory; an unreadable region or a fault reads as
// unreadable, a guard page is never touched, the protected zone never
// asked (Forbidden, in the core and here).
bool GuardedRead(void*, std::uint32_t address, void* output,
                 std::size_t size) noexcept {
    if (tdur::mod::loading_probe::Forbidden(address, size))
        return false;
    const auto begin = static_cast<std::uintptr_t>(address);
    std::uintptr_t at = begin;
    for (unsigned crossed = 0; at < begin + size; ++crossed) {
        std::uintptr_t end = 0;
        if (crossed == 4 || !ReadableRegion(at, end))
            return false;
        at = end;
    }
    return CopyGuarded(begin, output, size);
}

std::uint64_t Milliseconds(std::int64_t now) noexcept {
    return static_cast<std::uint64_t>(
        now > armed_at ? (now - armed_at) * 1000 / frequency : 0);
}

void Write(const char* text) noexcept {
    if (lines_left == 0) {
        if (!quota_logged) {
            quota_logged = true;
            Record("stream-fix-quota-spent");
        }
        return;
    }
    --lines_left;
    Record(text);
}

void Step(const std::uint32_t* frame, std::int64_t now) noexcept {
    region_count = 0;
    view.argument = frame[FrameArgument];
    view.caller = frame[FrameReturn];
    (void)ReadView(GuardedRead, nullptr, view);
    const std::uint64_t ms = Milliseconds(now);
    const Decision decision = policy.observe(view, ms);
    if (decision.action == Action::none)
        return;
    if (decision.action == Action::skip) {
        const auto cause = static_cast<std::size_t>(decision.cause);
        if (cause < skip_written.size() &&
            (!skip_seen[cause] || ms - skip_written[cause] >= SkipEveryMs)) {
            skip_seen[cause] = true;
            skip_written[cause] = ms;
            if (FormatDecision(decision, view, nullptr, ms, 0, line))
                Write(line.data());
        }
        return;
    }
    if (dry_run) {
        // Observation only: the decision, never a call.
        if (FormatDecision(decision, view, nullptr, ms, 0, line, true))
            Write(line.data());
        else
            Record("stream-fix-format-failed");
        return;
    }
    const auto sector = static_cast<unsigned>(decision.sector);
    // Written before the call: a fault inside the game's routine still
    // leaves its trace in the log. Only while the line of the action fits
    // after it.
    if (lines_left >= 2) {
        char text[96]{};
        std::snprintf(text, sizeof(text),
                      "stream-fix-call ms=%llu action=%s sec=%u",
                      static_cast<unsigned long long>(ms),
                      ActionName(decision.action), sector);
        Write(text);
    }
    const auto start = Qpc();
    if (decision.action == Action::retry) {
        // Copies: the routine rewrites the slot's coordinates from them.
        const auto& seen = view.sector[sector];
        const std::array<std::int32_t, 2> area{seen.coords[0], seen.coords[1]};
        const std::array<std::int32_t, 2> place{seen.coords[2], seen.coords[3]};
        const auto request = reinterpret_cast<RequestRoutine>(
            static_cast<std::uintptr_t>(RequestAddress));
        request(view.sectors, Slot(view.sectors, sector), area.data(),
                place.data());
    } else {
        const auto reset = reinterpret_cast<ResetRoutine>(
            static_cast<std::uintptr_t>(ResetAddress));
        reset(view.sectors);
    }
    const auto spent = Qpc() - start;
    const auto cost_us =
        static_cast<std::uint32_t>(spent > 0 ? spent * 1000000 / frequency : 0);
    region_count = 0;
    after.argument = view.argument;
    after.caller = view.caller;
    (void)ReadView(GuardedRead, nullptr, after);
    if (FormatDecision(decision, view, &after, ms, cost_us, line))
        Write(line.data());
    else
        Record("stream-fix-format-failed");
}

// Called by the ramp at each entry of 0x007055B0 (game's thread).
void __cdecl OnEntry(const std::uint32_t* frame) noexcept {
    const DWORD thread = GetCurrentThreadId();
    DWORD expected = 0;
    if (!game_thread.compare_exchange_strong(expected, thread,
                                             std::memory_order_relaxed) &&
        expected != thread) {
        if (!other_thread_logged) {
            other_thread_logged = true;
            Record("stream-fix-skip cause=thread", ERROR_INVALID_DATA);
        }
        return;
    }
    if (inside)
        return;
    inside = true;
    const DWORD saved = GetLastError();
    const auto now = Qpc();
    if (now - last_sample >= SampleMs * frequency / 1000) {
        last_sample = now;
        Step(frame, now);
    }
    SetLastError(saved);
    inside = false;
}

void Refuse(const char* cause, const char* got = "none") noexcept {
    char text[192]{};
    std::snprintf(text, sizeof(text), "stream-fix-refused cause=%s got=%s",
                  cause, got);
    Record(text, ERROR_INVALID_DATA);
}

// Committed and readable, wholly inside one region.
bool Readable(std::uintptr_t address, std::size_t size,
              bool executable) noexcept {
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(reinterpret_cast<const void*>(address), &info,
                     sizeof(info)) != sizeof(info) ||
        info.State != MEM_COMMIT || (info.Protect & PAGE_GUARD) != 0)
        return false;
    const DWORD readable =
        executable ? (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                      PAGE_EXECUTE_WRITECOPY)
                   : (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                      PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                      PAGE_EXECUTE_WRITECOPY);
    const auto end =
        reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize;
    return (info.Protect & readable) != 0 && address + size <= end;
}

bool RetailHeader() noexcept {
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS32 nt{};
    return GuardedRead(nullptr, 0x00400000, &dos, sizeof(dos)) &&
           dos.e_magic == IMAGE_DOS_SIGNATURE && dos.e_lfanew > 0 &&
           dos.e_lfanew <= 4096 &&
           GuardedRead(nullptr,
                       0x00400000 + static_cast<std::uint32_t>(dos.e_lfanew),
                       &nt, sizeof(nt)) &&
           nt.Signature == IMAGE_NT_SIGNATURE &&
           nt.FileHeader.Machine == IMAGE_FILE_MACHINE_I386;
}

std::uint32_t Address(const void* pointer) noexcept {
    return static_cast<std::uint32_t>(
        reinterpret_cast<std::uintptr_t>(pointer));
}

// Every guard, byte for byte; the first gap names the guard and its bytes.
bool GuardsMatch() noexcept {
    for (const auto& guard : Guards) {
        std::array<std::uint8_t, 16> seen{};
        if (guard.bytes.size() > seen.size() ||
            !Readable(guard.address, guard.bytes.size(), true) ||
            !GuardedRead(nullptr, guard.address, seen.data(),
                         guard.bytes.size())) {
            Refuse("region", guard.name);
            return false;
        }
        if (std::memcmp(seen.data(), guard.bytes.data(), guard.bytes.size()) !=
            0) {
            // Name, colon, then the bytes seen in hexadecimal.
            char got[24 + 2 * 16 + 1]{};
            std::snprintf(got, sizeof(got), "%.23s:", guard.name);
            std::size_t used = std::strlen(got);
            for (std::size_t index = 0;
                 index < guard.bytes.size() && used + 3 <= sizeof(got);
                 ++index, used += 2)
                std::snprintf(got + used, sizeof(got) - used, "%02x",
                              static_cast<unsigned>(seen[index]));
            Refuse("bytes", got);
            return false;
        }
    }
    return true;
}

bool Arm() noexcept {
    std::array<wchar_t, 4> verified{};
    if (GetEnvironmentVariableW(L"TDUR_RETAIL_EXECUTABLE_VERIFIED",
                                verified.data(),
                                static_cast<DWORD>(verified.size())) != 1 ||
        verified[0] != L'1') {
        Refuse("identity");
        return false;
    }
    if (GetModuleHandleW(nullptr) != reinterpret_cast<HMODULE>(0x00400000)) {
        Refuse("image-base");
        return false;
    }
    if (!RetailHeader()) {
        Refuse("header");
        return false;
    }
    if (!Readable(tdur::mod::loading_probe::StreamingCell, 4, false) ||
        !Readable(tdur::mod::loading_probe::FileQueue, 4, false) ||
        !Readable(tdur::mod::loading_probe::InstancingCell, 4, false)) {
        Refuse("region", "cells");
        return false;
    }
    if (!GuardsMatch())
        return false;
    auto* ramp = static_cast<std::uint8_t*>(VirtualAlloc(
        nullptr, RampBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!ramp) {
        Refuse("ramp");
        return false;
    }
    fix_function = std::bit_cast<void*>(&OnEntry);
    entry_trampoline =
        reinterpret_cast<void*>(static_cast<std::uintptr_t>(EntryAddress));
    BuildRamp(std::span<std::uint8_t, RampBytes>(ramp, RampBytes),
              Address(&fix_function), Address(&entry_trampoline));
    DWORD previous = 0;
    if (!VirtualProtect(ramp, RampBytes, PAGE_EXECUTE_READ, &previous) ||
        !FlushInstructionCache(GetCurrentProcess(), ramp, RampBytes)) {
        VirtualFree(ramp, 0, MEM_RELEASE);
        Refuse("ramp");
        return false;
    }
    LARGE_INTEGER rate{};
    QueryPerformanceFrequency(&rate);
    frequency = rate.QuadPart > 0 ? rate.QuadPart : 1;
    armed_at = Qpc();
    // Process attach: the only thread of the process runs this code, as for
    // the other detours of the game's code (menu trace, loading probe).
    LONG result = DetourTransactionBegin();
    if (result == NO_ERROR)
        result = DetourUpdateThread(GetCurrentThread());
    if (result == NO_ERROR)
        result = DetourAttach(&entry_trampoline, ramp);
    if (result == NO_ERROR) {
        result = DetourTransactionCommit();
    } else {
        DetourTransactionAbort();
    }
    if (result != NO_ERROR) {
        // The ramp stays allocated: a failed transaction may still name it.
        char text[96]{};
        std::snprintf(text, sizeof(text), "stream-fix-hook-failed error=%ld",
                      static_cast<long>(result));
        Record(text, static_cast<DWORD>(result));
        return false;
    }
    armed.store(true, std::memory_order_release);
    char text[320]{};
    std::snprintf(
        text, sizeof(text),
        "stream-fix-armed mode=%s entry=0x%08lx request=0x%08lx "
        "reset=0x%08lx guards=%u sample_ms=%lld stuck_ms=%llu retries=%u "
        "cooldown_ms=%llu actions=%u lines=%lu policy=new",
        dry_run ? "dry" : "act", static_cast<unsigned long>(EntryAddress),
        static_cast<unsigned long>(RequestAddress),
        static_cast<unsigned long>(ResetAddress),
        static_cast<unsigned>(Guards.size()), static_cast<long long>(SampleMs),
        static_cast<unsigned long long>(Policy::StuckMs), Policy::MaxRetries,
        static_cast<unsigned long long>(Policy::ResetCooldownMs),
        Policy::MaxActions, static_cast<unsigned long>(LineQuota));
    Record(text);
    return true;
}

} // namespace

bool TdurInstallStreamFix() noexcept {
    static bool done = false;
    if (done)
        return armed.load(std::memory_order_acquire);
    done = true;
    std::array<wchar_t, 4> value{};
    SetLastError(ERROR_SUCCESS);
    const DWORD length = GetEnvironmentVariableW(
        L"TDUR_STREAM_FIX", value.data(), static_cast<DWORD>(value.size()));
    if (length == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND)
        return false;
    if (length == 1 && value[0] == L'0')
        return false;
    if (length != 1 || (value[0] != L'1' && value[0] != L'2')) {
        Record("stream-fix-invalid-selection", ERROR_INVALID_DATA);
        return false;
    }
    dry_run = value[0] == L'2';
    return Arm();
}

bool TdurStreamFixArmed() noexcept {
    return armed.load(std::memory_order_acquire);
}
