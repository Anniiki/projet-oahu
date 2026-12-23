// The world streaming probe without the game. A fake
// memory stands for the retail image: the snapshot at every offset of the
// layout, the protected zone never asked for (even through a pointer that
// leads into it), the decisions of the tracker (first, change, queue at
// most once a second, hold, beat, the scarce mode near the end of the
// quota; the busy and done flags of the file queue never compared), both
// lines at their widest, and the x86 ramp executed in front of
// functions of this test (registers, stack arguments and result kept).
#include "tdur/mod/loading_probe.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {
using namespace tdur::mod::loading_probe;
int failures = 0;
void check(bool condition, const char* what, int line) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL line " << line << ": " << what << '\n';
    }
}
#define CHECK(x) check((x), #x, __LINE__)

bool Has(const std::string& line, const std::string& part) {
    return line.find(part) != std::string::npos;
}

struct Memory {
    std::map<std::uint32_t, std::vector<std::uint8_t>> regions;
    bool protected_asked = false;
    unsigned reads = 0;

    std::uint8_t* at(std::uint32_t address, std::size_t size) {
        auto found = regions.upper_bound(address);
        if (found == regions.begin())
            return nullptr;
        --found;
        const std::uint64_t offset = address - found->first;
        if (offset + size > found->second.size())
            return nullptr;
        return found->second.data() + offset;
    }
    void region(std::uint32_t base, std::size_t size) {
        regions[base].assign(size, 0);
    }
    template <class T> void put(std::uint32_t address, T value) {
        auto* target = at(address, sizeof(T));
        CHECK(target != nullptr);
        if (target)
            std::memcpy(target, &value, sizeof(T));
    }
    void text(std::uint32_t address, const char* value, std::size_t size) {
        auto* target = at(address, size);
        CHECK(target != nullptr);
        if (target)
            std::memcpy(target, value, std::min(size, std::strlen(value)));
    }
};

bool FakeRead(void* context, std::uint32_t address, void* output,
              std::size_t size) noexcept {
    auto& memory = *static_cast<Memory*>(context);
    ++memory.reads;
    if (address < ProtectedEnd && address + size > ProtectedBegin)
        memory.protected_asked = true;
    const auto* source = memory.at(address, size);
    if (!source)
        return false;
    std::memcpy(output, source, size);
    return true;
}

constexpr std::uint32_t Gs = 0x20000000;
constexpr std::uint32_t Gsec = Gs + SectorsOffset;
constexpr std::uint32_t Instancing = 0x30000000;

std::uint32_t SectorBase(unsigned index) { return Gsec + index * SectorStride; }
std::uint32_t CaseBase(unsigned index) {
    return FileQueue + QueueCases + index * CaseStride;
}

Memory World() {
    Memory memory;
    memory.region(StreamingCell, 4);
    memory.region(InstancingCell, 4);
    memory.region(Gs, SectorsOffset + CurrentSector + 0x100);
    memory.region(FileQueue, QueueDone + 0x10);
    memory.region(Instancing, InstancingCount + 4);
    memory.put<std::uint32_t>(StreamingCell, Gs);
    memory.put<std::uint32_t>(InstancingCell, Instancing);
    for (unsigned index = 0; index < SectorCount; ++index) {
        memory.put<std::uint32_t>(SectorBase(index) + SectorState, 1);
        memory.put<std::int32_t>(SectorBase(index) + SectorCoords, -1);
        memory.put<std::int32_t>(SectorBase(index) + SectorCoords + 4, -1);
    }
    return memory;
}

void Layout() {
    CHECK(Forbidden(0x00401000, 1));
    CHECK(Forbidden(0x006DCFFF, 1));
    CHECK(Forbidden(0x00400FFF, 2));
    CHECK(!Forbidden(0x00400FFC, 4));
    CHECK(!Forbidden(0x006DD000, 4));
    CHECK(Forbidden(0xFFFFFFFE, 4));
    CHECK(Forbidden(0x00001000, 4));
    CHECK(Forbidden(0x00800000, 0));
    // Every fixed address of the layout lies beyond the protected zone.
    CHECK(!Forbidden(TickAddress, TickGuard.size()));
    CHECK(!Forbidden(StreamingCell, 4) && !Forbidden(FileQueue, 4) &&
          !Forbidden(InstancingCell, 4));
    // Sector i ends where the next begins; the current sector follows the
    // last one (0x007055B0).
    CHECK(SectorsOffset + 0x10 + SectorCount * SectorStride ==
          SectorsOffset + CurrentSector);
    CHECK(SectorState - SectorOwner == 0x2A4 &&
          SectorRequest - SectorOwner == 0x2C &&
          SectorName - SectorOwner == 0x10E00);
    CHECK(CaseUsed + QueueCases == 0x430 &&
          CaseCancelled + QueueCases == 0x544 &&
          CaseOwner + QueueCases == 0x42C);
}

void NullStreaming() {
    Memory memory = World();
    memory.put<std::uint32_t>(StreamingCell, 0);
    Snapshot snapshot;
    CHECK(Read(FakeRead, &memory, snapshot));
    CHECK(snapshot.streaming_readable && snapshot.streaming == 0);
    Tracker tracker;
    const auto decision = tracker.observe(snapshot, 5);
    CHECK(decision.write && decision.why == Why::first);
    std::array<char, LineBytes> line{};
    CHECK(FormatProbe(snapshot, decision, {"tick", 1, 5, 3}, line));
    const std::string text = line.data();
    CHECK(text == "loading-probe src=tick seq=1 ms=5 why=first ticks=3 "
                  "cost_us=0 cost_max_us=0 pres=0 "
                  "gs=0x00000000 gsec=0x00000000");
    // An unreadable cell: no snapshot at all.
    Memory empty;
    CHECK(!Read(FakeRead, &empty, snapshot));
    CHECK(!snapshot.streaming_readable);
}

void Snapshots() {
    Memory memory = World();
    memory.put<std::uint32_t>(Gsec + CurrentSector, SectorBase(4) + 0x10);
    memory.put<std::uint32_t>(SectorBase(2) + SectorState, 2);
    memory.put<std::uint8_t>(SectorBase(2) + SectorRequest, 1);
    memory.put<std::int32_t>(SectorBase(2) + SectorCoords, 5);
    memory.put<std::int32_t>(SectorBase(2) + SectorCoords + 4, 7);
    memory.text(SectorBase(2) + SectorName, "sector-0001-a x", 24);
    memory.put<std::uint32_t>(SectorBase(6) + SectorState, 3);
    memory.put<std::int32_t>(SectorBase(6) + SectorCoords, 12);
    memory.put<std::int32_t>(SectorBase(6) + SectorCoords + 4, 9);
    memory.put<std::uint32_t>(Gs + SpotState + SpotStride, 2);
    memory.put<std::uint8_t>(FileQueue + QueueBusy, 1);
    memory.put<std::uint32_t>(FileQueue + QueueCurrent, CaseBase(3));
    memory.put<std::uint8_t>(CaseBase(3) + CaseUsed, 1);
    memory.put<std::uint32_t>(CaseBase(3) + CaseOwner,
                              SectorBase(2) + SectorOwner);
    memory.put<std::uint8_t>(CaseBase(3) + CasePriority, 1);
    memory.text(CaseBase(3) + CaseName,
                "X:\\fixture\\level\\zone-a\\area-0001\\"
                "sector-0001-a.bnk",
                CaseNameBytes);
    memory.put<std::uint8_t>(CaseBase(5) + CaseUsed, 1);
    memory.put<std::uint8_t>(CaseBase(5) + CaseCancelled, 1);
    memory.put<std::uint32_t>(CaseBase(5) + CaseOwner, Gs + 0x1234);
    memory.put<std::uint8_t>(CaseBase(9) + CaseCancelled, 1); // unused
    memory.put<std::int32_t>(Instancing + InstancingCount, 63);
    Snapshot snapshot;
    CHECK(Read(FakeRead, &memory, snapshot));
    CHECK(!memory.protected_asked);
    CHECK(!snapshot.fault && snapshot.queue_readable &&
          snapshot.instancing_readable);
    CHECK(snapshot.sectors[2].state == 2 && snapshot.sectors[2].request == 1);
    CHECK(snapshot.sectors[2].x == 5 && snapshot.sectors[2].y == 7);
    CHECK(std::string(snapshot.sectors[2].name.data()) == "sector-0001-a?x");
    CHECK(snapshot.spots[1] == 2 && snapshot.instancing == 63);
    CHECK(snapshot.cases[3].used && !snapshot.cases[3].cancelled);
    CHECK(snapshot.cases[5].used && snapshot.cases[5].cancelled);
    CHECK(!snapshot.cases[9].used && !snapshot.cases[9].cancelled);
    CHECK(OwnerSector(snapshot, snapshot.cases[3].owner) == 2);
    CHECK(OwnerSector(snapshot, snapshot.cases[5].owner) == -1);
    CHECK(CurrentCase(snapshot) == 3);
    // End of the path, 31 characters.
    CHECK(std::string(snapshot.cases[3].name.data())
              .ends_with("\\area-0001\\sector-0001-a.bnk"));
    CHECK(std::strlen(snapshot.cases[3].name.data()) == CaseNameShown - 1);

    Tracker tracker;
    const auto decision = tracker.observe(snapshot, 1000);
    std::array<char, LineBytes> line{};
    CHECK(FormatProbe(snapshot, decision, {"present", 2, 1000, 0, 41, 17, 6},
                      line));
    std::string text = line.data();
    CHECK(text.starts_with("loading-probe src=present seq=2 ms=1000 "
                           "why=first ticks=0 cost_us=41 cost_max_us=17 "
                           "pres=6 gs=0x20000000 gsec=0x200009c0 "
                           "fault=0 cur=4 "));
    CHECK(Has(text, " sec2=2/1/5,7/sector-0001-a?x "));
    CHECK(Has(text, " sec6=3/0/12,9/- "));
    CHECK(Has(text, " sec0=1/0/-1,-1/- "));
    CHECK(Has(text, " sp=0,2,0 q=1/0/3 used=2 cancel=1 inst=63 s2ms=0"));
    CHECK(FormatQueue(snapshot, {"present", 2, 1000, 0}, line));
    text = line.data();
    CHECK(text.starts_with(
        "loading-probe-queue src=present seq=2 ms=1000 q=1/0/3 k3=0/s2/1/"));
    CHECK(text.ends_with("sector-0001-a.bnk k5=1/gs+0x1234/0/-"));
    CHECK(!Has(text, " k9="));

    // A failing read under gest_streaming: fault, the rest still read.
    memory.regions.erase(Gs);
    CHECK(Read(FakeRead, &memory, snapshot));
    CHECK(snapshot.fault && snapshot.queue_readable);
    // A pointer leading into the protected zone is never followed.
    memory = World();
    memory.put<std::uint32_t>(StreamingCell, 0x00500000);
    memory.put<std::uint32_t>(InstancingCell, 0x00600000);
    CHECK(Read(FakeRead, &memory, snapshot));
    CHECK(!memory.protected_asked);
    CHECK(snapshot.fault && !snapshot.instancing_readable);
}

void Decisions() {
    Memory memory = World();
    Snapshot snapshot;
    const auto observe = [&](Tracker& tracker, std::uint64_t ms,
                             bool scarce = false) {
        CHECK(Read(FakeRead, &memory, snapshot));
        return tracker.observe(snapshot, ms, scarce);
    };
    Tracker tracker;
    auto decision = observe(tracker, 0);
    CHECK(decision.write && decision.why == Why::first && decision.queue);
    CHECK(!observe(tracker, 500).write);
    // A sector starts loading: change, without the queue line.
    memory.put<std::uint32_t>(SectorBase(1) + SectorState, 2);
    decision = observe(tracker, 600);
    CHECK(decision.write && decision.why == Why::change && !decision.queue);
    CHECK(decision.loading_ms == 0);
    decision = observe(tracker, 1500);
    CHECK(!decision.write && decision.loading_ms == 900);
    decision = observe(tracker, 1600);
    CHECK(decision.write && decision.why == Why::hold && decision.queue);
    CHECK(decision.loading_ms == 1000);
    // The busy and done flags and the current case, which change at nearly
    // every read of the game, are never a change.
    memory.put<std::uint8_t>(FileQueue + QueueBusy, 1);
    memory.put<std::uint8_t>(FileQueue + QueueDone, 1);
    memory.put<std::uint32_t>(FileQueue + QueueCurrent, CaseBase(0));
    CHECK(!observe(tracker, 1650).write);
    // Loading over: a change.
    memory.put<std::uint32_t>(SectorBase(1) + SectorState, 1);
    decision = observe(tracker, 1700);
    CHECK(decision.write && decision.why == Why::change && !decision.queue &&
          decision.loading_ms == 0);
    // The instancing count alone is nothing; its fullness is a queue
    // change, written 1 s after the last queue line (1600) at the soonest.
    memory.put<std::int32_t>(Instancing + InstancingCount, 10);
    CHECK(!observe(tracker, 1750).write);
    memory.put<std::int32_t>(Instancing + InstancingCount, 63);
    CHECK(!observe(tracker, 1800).write);
    CHECK(!observe(tracker, 2599).write);
    decision = observe(tracker, 2600);
    CHECK(decision.write && decision.why == Why::queue && decision.queue);
    // A case taken: a queue change, again 1 s after the last one.
    memory.put<std::uint8_t>(CaseBase(0) + CaseUsed, 1);
    CHECK(!observe(tracker, 2700).write);
    decision = observe(tracker, 3600);
    CHECK(decision.write && decision.why == Why::queue && decision.queue);
    // Scarce: neither the queue changes nor the beats.
    memory.put<std::uint8_t>(CaseBase(1) + CaseUsed, 1);
    CHECK(!observe(tracker, 4700, true).write);
    CHECK(!observe(tracker, 13700, true).write);
    // No longer scarce: the queue change kept waiting is written.
    decision = observe(tracker, 13800);
    CHECK(decision.write && decision.why == Why::queue && decision.queue);
    // Nothing more: the next line after 10 s (beat).
    CHECK(!observe(tracker, 23799).write);
    decision = observe(tracker, 23800);
    CHECK(decision.write && decision.why == Why::beat && !decision.queue);
    // A spot in state 2 is a change, and holds even when scarce.
    memory.put<std::uint32_t>(Gs + SpotState, 2);
    CHECK(observe(tracker, 23900, true).why == Why::change);
    decision = observe(tracker, 24900, true);
    CHECK(decision.write && decision.why == Why::hold &&
          decision.loading_ms == 1000 && decision.queue);
    CHECK(std::string(WhyName(Why::queue)) == "queue");
}

// The worst steady case of a trial: the file queue changes at every
// sample (100 ms) for 30 min while sectors load and settle. The lines
// stay far under the quota of 20,000 (two lines per written sample).
void Budget() {
    Memory memory = World();
    Snapshot snapshot;
    Tracker tracker;
    unsigned lines = 0;
    for (std::uint64_t ms = 0; ms <= 30ULL * 60 * 1000; ms += 100) {
        const auto step = static_cast<std::uint32_t>(ms / 100);
        memory.put<std::uint8_t>(FileQueue + QueueBusy,
                                 static_cast<std::uint8_t>(step & 1));
        memory.put<std::uint32_t>(FileQueue + QueueCurrent,
                                  CaseBase(step % CaseCount));
        for (unsigned index = 0; index < CaseCount; ++index)
            memory.put<std::uint8_t>(
                CaseBase(index) + CaseUsed,
                static_cast<std::uint8_t>(index == step % CaseCount ? 1 : 0));
        // One sector of 7 loads for 3 s in every 10 s.
        memory.put<std::uint32_t>(SectorBase(step / 100 % SectorCount) +
                                      SectorState,
                                  step % 100 < 30 ? 2U : 1U);
        CHECK(Read(FakeRead, &memory, snapshot));
        const auto decision = tracker.observe(snapshot, ms);
        lines += decision.write ? (decision.queue ? 2U : 1U) : 0U;
    }
    std::cout << "lines for 30 min of the worst queue: " << lines << '\n';
    CHECK(lines < 20000 - 4000);
}

void Widest() {
    Snapshot snapshot;
    snapshot.streaming_readable = true;
    snapshot.streaming = 0xFFFFFFF0;
    snapshot.fault = true;
    snapshot.current_sector = 0;
    for (auto& sector : snapshot.sectors) {
        sector.state = 0xFFFFFFFF;
        sector.request = 0xFF;
        sector.x = INT_MIN;
        sector.y = INT_MIN;
        std::fill(sector.name.begin(), sector.name.end() - 1, 'W');
    }
    snapshot.spots = {0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
    snapshot.queue_readable = true;
    snapshot.busy = snapshot.done = 0xFF;
    snapshot.current_case = 0;
    for (auto& item : snapshot.cases) {
        item.used = item.cancelled = true;
        item.owner = 0x12345678;
        item.priority = 0xFF;
        std::fill(item.name.begin(), item.name.end() - 1, 'W');
    }
    snapshot.instancing_readable = true;
    snapshot.instancing = INT_MIN;
    Decision decision{true, Why::change, true, 0xFFFFFFFF};
    const LineHeader header{"present",  0xFFFFFFFF, ~0ULL,     0xFFFFFFFF,
                            0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
    std::array<char, LineBytes> line{};
    CHECK(FormatProbe(snapshot, decision, header, line));
    std::cout << "widest probe line: " << std::strlen(line.data()) << '\n';
    CHECK(FormatQueue(snapshot, header, line));
    std::cout << "widest queue line: " << std::strlen(line.data()) << '\n';
    std::array<char, 200> narrow{};
    CHECK(!FormatProbe(snapshot, decision, header, narrow));
    CHECK(!FormatQueue(snapshot, header, narrow));
}

#if defined(_M_IX86)
int probe_calls = 0;
void* probe_cell = nullptr;
void* trampoline_cell = nullptr;

// Clobbers every register the C conventions let a callee clobber, and the
// direction flag; the ramp must give them back.
__declspec(naked) void Clobber() {
    __asm {
        inc dword ptr [probe_calls]
        mov eax, 0xDEAD0001
        mov ecx, 0xDEAD0002
        mov edx, 0xDEAD0003
        std
        ret
    }
}

__declspec(noinline) int __fastcall FastTarget(int a, int b) {
    return a * 100 + b;
}
__declspec(noinline) int __stdcall StackTarget(int a, int b, int c) {
    return a * 10000 + b * 100 + c;
}
// Takes EAX as an argument (as some routines of the game do).
__declspec(naked) int EaxTarget() {
    __asm {
        add eax, 7
        ret
    }
}

void Ramp() {
    auto* code = static_cast<std::uint8_t*>(VirtualAlloc(
        nullptr, 3 * RampBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    CHECK(code != nullptr);
    if (!code)
        return;
    probe_cell = std::bit_cast<void*>(&Clobber);
    static void* fast_cell = std::bit_cast<void*>(&FastTarget);
    static void* stack_cell = std::bit_cast<void*>(&StackTarget);
    static void* eax_cell = std::bit_cast<void*>(&EaxTarget);
    const auto address = [](const void* pointer) {
        return static_cast<std::uint32_t>(
            reinterpret_cast<std::uintptr_t>(pointer));
    };
    BuildRamp(std::span<std::uint8_t, RampBytes>(code, RampBytes),
              address(&probe_cell), address(&fast_cell));
    BuildRamp(std::span<std::uint8_t, RampBytes>(code + RampBytes, RampBytes),
              address(&probe_cell), address(&stack_cell));
    BuildRamp(
        std::span<std::uint8_t, RampBytes>(code + 2 * RampBytes, RampBytes),
        address(&probe_cell), address(&eax_cell));
    CHECK(code[0] == 0x9C && code[1] == 0x60 && code[2] == 0xFC &&
          code[3] == 0xFF && code[4] == 0x15 && code[9] == 0x61 &&
          code[10] == 0x9D && code[11] == 0xFF && code[12] == 0x25 &&
          code[17] == 0xCC);
    DWORD previous = 0;
    CHECK(VirtualProtect(code, 3 * RampBytes, PAGE_EXECUTE_READ, &previous) &&
          FlushInstructionCache(GetCurrentProcess(), code, 3 * RampBytes));
    const auto fast =
        std::bit_cast<int(__fastcall*)(int, int)>(static_cast<void*>(code));
    const auto stack = std::bit_cast<int(__stdcall*)(int, int, int)>(
        static_cast<void*>(code + RampBytes));
    CHECK(fast(3, 4) == 304 && probe_calls == 1);
    CHECK(stack(1, 2, 3) == 10203 && probe_calls == 2);
    // Twice in a row: the stdcall cleanup and the stack stay balanced.
    CHECK(stack(4, 5, 6) == 40506 && stack(7, 8, 9) == 70809);
    int eax_result = 0;
    unsigned direction = 0;
    void* eax_ramp = code + 2 * RampBytes;
    __asm {
        mov eax, 35
        call dword ptr [eax_ramp]
        mov eax_result, eax
        pushfd
        pop eax
        shr eax, 10
        and eax, 1
        mov direction, eax
    }
    CHECK(eax_result == 42 && direction == 0 && probe_calls == 5);
    VirtualFree(code, 0, MEM_RELEASE);
}
#endif

} // namespace

int main() {
    Layout();
    NullStreaming();
    Snapshots();
    Decisions();
    Budget();
    Widest();
#if defined(_M_IX86)
    Ramp();
#endif
    if (failures)
        std::cerr << failures << " failure(s)\n";
    else
        std::cout << "loading probe checks passed\n";
    return failures ? 1 : 0;
}
