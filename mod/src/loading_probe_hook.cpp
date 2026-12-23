// Runtime of the world streaming probe (new diagnostic
// policy of the trials). See loading_probe.hpp and
// docs/evidence/loading_probe.md.
//
// Armed once, at the process attach, by TDUR_LOADING_PROBE=1 on the audited
// retail image: the probe point 0x009A62F0 must start with its 5 guard
// bytes, else nothing is attached and the refusal is logged. Its Detours
// detour is a ramp that saves every register and the flags, calls OnTick
// and jumps to the trampoline: the game's arguments, stack and results are
// untouched whatever its calling convention. OnTick samples at most every
// 100 ms, on the game's thread; the presentations of the display bridge
// sample instead when the probe point has not run for 2 s. Every read of
// the game's memory goes through a guarded copy that refuses the protected
// zone 0x00401000 to 0x006DCFFF and any region not committed, not readable
// or with a guard page (VirtualQuery, once per region and sample), so that
// a stale pointer never consumes a guard page of the game. Nothing is
// written to the game's memory but the detour itself. Its own cost (QPC
// around each call of the probe point and each presentation) is written
// in every line. ASCII only.
#include "tdur/mod/loading_probe.hpp"

#include "tdur/mod/observation_hooks.hpp"

#include <detours.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstring>

namespace {
using namespace tdur::mod::loading_probe;

constexpr std::uint32_t LineQuota = 20000;
// Below this many lines left, only the world changes and the holds.
constexpr std::uint32_t LineReserve = 4000;
constexpr std::int64_t SampleMs = 100;
constexpr std::int64_t FallbackMs = 2000;

constinit std::atomic<bool> armed{false};
constinit std::atomic<std::uint32_t> ticks{0};
constinit std::atomic<std::int64_t> last_tick{0};
// Own cost since the last line, in QPC ticks; presentations counted.
constinit std::atomic<std::uint64_t> cost_total{0};
constinit std::atomic<std::uint64_t> cost_max{0};
constinit std::atomic<std::uint32_t> presents{0};
// Detours variables: the probe point, then its trampoline; the function the
// ramp calls. Fixed addresses for the process lifetime.
void* tick_trampoline = nullptr;
void* probe_function = nullptr;

// Sampling state, under sample_lock (the tick and the presentations of the
// same thread, or another thread for a bridge on another one).
SRWLOCK sample_lock = SRWLOCK_INIT;
std::int64_t frequency = 1;
std::int64_t armed_at = 0;
std::int64_t last_sample = 0;
std::uint32_t sequence = 0;
std::uint32_t lines_left = LineQuota;
std::uint32_t ticks_reported = 0;
bool quota_logged = false;
bool scarce_logged = false;
Tracker tracker;
Snapshot snapshot;
std::array<char, LineBytes> line{};

std::int64_t Qpc() noexcept {
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

void Record(const char* event, DWORD error = ERROR_SUCCESS) noexcept {
    TdurObservationRecord(event, error);
}

void AddCost(std::int64_t start, std::int64_t end) noexcept {
    const auto spent =
        static_cast<std::uint64_t>(end > start ? end - start : 0);
    cost_total.fetch_add(spent, std::memory_order_relaxed);
    auto longest = cost_max.load(std::memory_order_relaxed);
    while (spent > longest && !cost_max.compare_exchange_weak(
                                  longest, spent, std::memory_order_relaxed)) {
    }
}

std::uint32_t Microseconds(std::uint64_t qpc) noexcept {
    const auto us = qpc * 1000000 / static_cast<std::uint64_t>(frequency);
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(us, ~0U));
}

// Regions found readable during the current sample (reset by Sample).
struct Region {
    std::uintptr_t begin{}, end{};
};
std::array<Region, 8> regions{};
std::size_t region_count = 0;

// Committed, readable, without a guard page: the region holding `address`
// (and its end), cached for the sample.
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

// The copy itself, under a fault guard (no object with a destructor here):
// a region freed between the query and the copy reads as unreadable.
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
// unreadable, and a guard page is never touched. The core never asks for
// the protected zone (Forbidden).
bool GuardedRead(void*, std::uint32_t address, void* output,
                 std::size_t size) noexcept {
    const auto begin = static_cast<std::uintptr_t>(address);
    std::uintptr_t at = begin;
    for (unsigned regions_crossed = 0; at < begin + size; ++regions_crossed) {
        std::uintptr_t end = 0;
        if (regions_crossed == 4 || !ReadableRegion(at, end))
            return false;
        at = end;
    }
    return CopyGuarded(begin, output, size);
}

// Under sample_lock.
void Sample(const char* source, std::int64_t now) noexcept {
    last_sample = now;
    const auto ms = static_cast<std::uint64_t>(
        now > armed_at ? (now - armed_at) * 1000 / frequency : 0);
    region_count = 0;
    (void)Read(GuardedRead, nullptr, snapshot);
    const bool scarce = lines_left <= LineReserve;
    if (scarce && !scarce_logged) {
        scarce_logged = true;
        char text[96]{};
        std::snprintf(text, sizeof(text),
                      "loading-probe-scarce ms=%llu lines_left=%lu",
                      static_cast<unsigned long long>(ms),
                      static_cast<unsigned long>(lines_left));
        Record(text);
    }
    const Decision decision = tracker.observe(snapshot, ms, scarce);
    if (!decision.write)
        return;
    if (lines_left == 0) {
        if (!quota_logged) {
            quota_logged = true;
            char text[96]{};
            std::snprintf(text, sizeof(text),
                          "loading-probe-quota-spent ms=%llu lines=%lu",
                          static_cast<unsigned long long>(ms),
                          static_cast<unsigned long>(LineQuota));
            Record(text);
        }
        return;
    }
    const auto counted = ticks.load(std::memory_order_relaxed);
    LineHeader header{source, ++sequence, ms, counted - ticks_reported};
    ticks_reported = counted;
    // The cost up to the previous call; this one's (and its writes) goes
    // to the next line.
    header.cost_us =
        Microseconds(cost_total.exchange(0, std::memory_order_relaxed));
    header.cost_max_us =
        Microseconds(cost_max.exchange(0, std::memory_order_relaxed));
    header.presents = presents.exchange(0, std::memory_order_relaxed);
    if (FormatProbe(snapshot, decision, header, line)) {
        Record(line.data());
        --lines_left;
    } else {
        Record("loading-probe-format-failed");
    }
    if (decision.queue && lines_left != 0) {
        if (FormatQueue(snapshot, header, line)) {
            Record(line.data());
            --lines_left;
        } else {
            Record("loading-probe-format-failed");
        }
    }
}

// Called by the ramp at each entry of the probe point (game's thread).
void __cdecl ProbeTick() noexcept {
    const DWORD saved = GetLastError();
    ticks.fetch_add(1, std::memory_order_relaxed);
    const auto now = Qpc();
    last_tick.store(now, std::memory_order_relaxed);
    if (TryAcquireSRWLockExclusive(&sample_lock)) {
        if (now - last_sample >= SampleMs * frequency / 1000)
            Sample("tick", now);
        ReleaseSRWLockExclusive(&sample_lock);
    }
    AddCost(now, Qpc());
    SetLastError(saved);
}

void Refuse(const char* cause, const char* got = "none") noexcept {
    char text[160]{};
    std::snprintf(text, sizeof(text), "loading-probe-refused cause=%s got=%s",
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
    if (!Readable(TickAddress, TickGuard.size(), true) ||
        !Readable(StreamingCell, 4, false) || !Readable(FileQueue, 4, false) ||
        !Readable(FileQueue + QueueCurrent, 8, false) ||
        !Readable(InstancingCell, 4, false)) {
        Refuse("region");
        return false;
    }
    std::array<std::uint8_t, TickGuard.size()> seen{};
    if (!GuardedRead(nullptr, TickAddress, seen.data(), seen.size()) ||
        seen != TickGuard) {
        char hex[2 * TickGuard.size() + 1]{};
        for (std::size_t index = 0; index < seen.size(); ++index)
            std::snprintf(hex + 2 * index, 3, "%02x", seen[index]);
        Refuse("bytes", hex);
        return false;
    }
    auto* ramp = static_cast<std::uint8_t*>(VirtualAlloc(
        nullptr, RampBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!ramp) {
        Refuse("ramp");
        return false;
    }
    probe_function = std::bit_cast<void*>(&ProbeTick);
    tick_trampoline =
        reinterpret_cast<void*>(static_cast<std::uintptr_t>(TickAddress));
    BuildRamp(std::span<std::uint8_t, RampBytes>(ramp, RampBytes),
              Address(&probe_function), Address(&tick_trampoline));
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
    // the other detours of the game's code (menu trace).
    LONG result = DetourTransactionBegin();
    if (result == NO_ERROR)
        result = DetourUpdateThread(GetCurrentThread());
    if (result == NO_ERROR)
        result = DetourAttach(&tick_trampoline, ramp);
    if (result == NO_ERROR) {
        result = DetourTransactionCommit();
    } else {
        DetourTransactionAbort();
    }
    if (result != NO_ERROR) {
        // The ramp stays allocated: a failed transaction may still name it.
        char text[96]{};
        std::snprintf(text, sizeof(text), "loading-probe-hook-failed error=%ld",
                      static_cast<long>(result));
        Record(text, static_cast<DWORD>(result));
        return false;
    }
    armed.store(true, std::memory_order_release);
    char text[256]{};
    std::snprintf(text, sizeof(text),
                  "loading-probe-armed tick=0x%08lx guard=a138720e01 "
                  "sample_ms=%lld fallback_ms=%lld hold_ms=%llu beat_ms=%llu "
                  "queue_ms=%llu lines=%lu reserve=%lu cost=qpc "
                  "zones=missing",
                  static_cast<unsigned long>(TickAddress),
                  static_cast<long long>(SampleMs),
                  static_cast<long long>(FallbackMs),
                  static_cast<unsigned long long>(Tracker::hold_ms),
                  static_cast<unsigned long long>(Tracker::beat_ms),
                  static_cast<unsigned long long>(Tracker::queue_ms),
                  static_cast<unsigned long>(LineQuota),
                  static_cast<unsigned long>(LineReserve));
    Record(text);
    return true;
}

} // namespace

bool TdurInstallLoadingProbe() noexcept {
    static bool done = false;
    if (done)
        return armed.load(std::memory_order_acquire);
    done = true;
    std::array<wchar_t, 4> value{};
    SetLastError(ERROR_SUCCESS);
    const DWORD length = GetEnvironmentVariableW(
        L"TDUR_LOADING_PROBE", value.data(), static_cast<DWORD>(value.size()));
    if (length == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND)
        return false;
    if (length == 1 && value[0] == L'0')
        return false;
    if (length != 1 || value[0] != L'1') {
        Record("loading-probe-invalid-selection", ERROR_INVALID_DATA);
        return false;
    }
    return Arm();
}

bool TdurLoadingProbeArmed() noexcept {
    return armed.load(std::memory_order_acquire);
}

void TdurLoadingProbePresented() noexcept {
    if (!armed.load(std::memory_order_acquire))
        return;
    const auto now = Qpc();
    presents.fetch_add(1, std::memory_order_relaxed);
    if (now - last_tick.load(std::memory_order_relaxed) >=
            FallbackMs * frequency / 1000 &&
        TryAcquireSRWLockExclusive(&sample_lock)) {
        if (now - last_sample >= SampleMs * frequency / 1000)
            Sample("present", now);
        ReleaseSRWLockExclusive(&sample_lock);
    }
    AddCost(now, Qpc());
}
