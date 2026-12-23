// The guarded correction of the world streaming on a fake
// memory, its policy step by step, its lines at their widest and its ramp
// executed in front of functions of the test. No game: the game's routines
// are never called here, only the decisions that would call them.
#include "tdur/mod/stream_fix.hpp"

#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <array>
#include <bit>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {
using namespace tdur::mod::stream_fix;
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
};

bool FakeRead(void* context, std::uint32_t address, void* output,
              std::size_t size) noexcept {
    auto& memory = *static_cast<Memory*>(context);
    if (address < probe::ProtectedEnd && address + size > probe::ProtectedBegin)
        memory.protected_asked = true;
    const auto* source = memory.at(address, size);
    if (!source)
        return false;
    std::memcpy(output, source, size);
    return true;
}

constexpr std::uint32_t Gs = 0x20000000;
constexpr std::uint32_t Gsec = Gs + probe::SectorsOffset;
constexpr std::uint32_t GridAt = 0x31000000;
constexpr std::uint32_t AreasAt = 0x32000000;
constexpr std::uint32_t Instancing = 0x30000000;

std::uint32_t SectorBase(unsigned index) {
    return Gsec + index * probe::SectorStride;
}
std::uint32_t CaseBase(unsigned index) {
    return probe::FileQueue + probe::QueueCases + index * probe::CaseStride;
}

Memory World() {
    Memory memory;
    memory.region(probe::StreamingCell, 4);
    memory.region(probe::InstancingCell, 4);
    memory.region(Gs, probe::SectorsOffset + Grid + 0x100);
    memory.region(probe::FileQueue, probe::QueueDone + 0x10);
    memory.region(Instancing, probe::InstancingCount + 4);
    memory.region(GridAt, GridAreas + 8);
    memory.region(AreasAt, 8);
    memory.put<std::uint32_t>(probe::StreamingCell, Gs);
    memory.put<std::uint32_t>(probe::InstancingCell, Instancing);
    memory.put<std::int32_t>(Instancing + probe::InstancingCount, 12);
    memory.put<std::uint8_t>(Gsec + Enabled, 1);
    memory.put<std::uint8_t>(Gsec + Started, 1);
    memory.put<std::uint32_t>(Gsec + Grid, GridAt);
    memory.put<std::uint32_t>(GridAt + GridAreas, AreasAt);
    for (unsigned index = 0; index < probe::SectorCount; ++index) {
        memory.put<std::uint32_t>(SectorBase(index) + probe::SectorState, 1);
        const std::uint32_t slot = Slot(Gsec, index);
        memory.put<std::int32_t>(slot + SlotArea, 4);
        memory.put<std::int32_t>(slot + SlotArea + 4, 5);
        memory.put<std::int32_t>(slot + SlotSector, static_cast<int>(index));
        memory.put<std::int32_t>(slot + SlotSector + 4, 3);
    }
    return memory;
}

std::uint32_t Rel32Target(std::uint32_t call, const std::uint8_t* bytes) {
    std::int32_t rel = 0;
    std::memcpy(&rel, bytes, 4);
    return call + 5 + static_cast<std::uint32_t>(rel);
}

void Layout() {
    // Every guard lies in the readable code, never in the protected zone.
    for (const auto& guard : Guards) {
        CHECK(!guard.bytes.empty() && guard.bytes.size() <= 16);
        CHECK(!probe::Forbidden(guard.address,
                                static_cast<std::size_t>(guard.bytes.size())));
        CHECK(guard.address >= probe::ProtectedEnd);
    }
    // The caller's bytes call the entry and return to CallerReturn.
    CHECK(CallerBytes[9] == 0xE8);
    CHECK(Rel32Target(0x009B9665 + 9, CallerBytes.data() + 10) == EntryAddress);
    CHECK(0x009B9665 + 14 == CallerReturn);
    // lea eax,[esi+0x9C0]: the argument is gest_streaming + 0x9C0.
    CHECK(CallerBytes[2] == 0xC0 && CallerBytes[3] == 0x09 &&
          probe::SectorsOffset == 0x9C0);
    // The request resets the sector (call 0x00705CB0) before anything else.
    CHECK(RequestResetBytes[9] == 0xE8);
    CHECK(Rel32Target(0x007051AE + 9, RequestResetBytes.data() + 10) ==
          0x00705CB0);
    // Its stdcall cleanup of 4 arguments, the reset's of one.
    CHECK(RequestEndBytes[5] == 0xC2 && RequestEndBytes[6] == 0x10);
    CHECK(ResetEndBytes[8] == 0xC2 && ResetEndBytes[9] == 0x04);
    // 0x00705CB0 clears +0x2C and the state +0x2A4 (= +0x2C4 of the slot
    // table from gest_secteurs, through the object at + 0x20).
    CHECK(SectorResetEndBytes[3] == 0x88 && SectorResetEndBytes[5] == 0x2C);
    CHECK(SectorResetEndBytes[8] == 0xA4 && SectorResetEndBytes[9] == 0x02);
    CHECK(probe::SectorOwner + 0x2A4 == probe::SectorState);
    CHECK(probe::SectorOwner + 0x2C == probe::SectorRequest);
    // Slot + 0x10 is the sector object; its coordinates are the probe's.
    CHECK(Slot(Gsec, 0) + 0x10 == Gsec + probe::SectorOwner);
    CHECK(Slot(Gsec, 0) + SlotArea == Gsec + probe::SectorCoords);
    CHECK(Slot(Gsec, 6) == Gsec + 0x65770); // the current slot of 0x007053E0
}

void Reading() {
    Memory memory = World();
    memory.put<std::uint32_t>(SectorBase(2) + probe::SectorState, 2);
    memory.put<std::uint8_t>(SectorBase(2) + probe::SectorRequest, 1);
    // Case 5 owned by sector 4, case 9 by an unknown object.
    memory.put<std::uint8_t>(CaseBase(5) + probe::CaseUsed, 1);
    memory.put<std::uint32_t>(CaseBase(5) + probe::CaseOwner,
                              Gsec + probe::SectorOwner +
                                  4 * probe::SectorStride);
    memory.put<std::uint8_t>(CaseBase(9) + probe::CaseUsed, 1);
    memory.put<std::uint32_t>(CaseBase(9) + probe::CaseOwner, 0x12345678);
    View view;
    view.argument = Gsec;
    view.caller = CallerReturn;
    CHECK(ReadView(FakeRead, &memory, view));
    CHECK(view.readable && view.streaming == Gs && view.sectors == Gsec);
    CHECK(!view.fault && view.queue_readable && view.grid);
    CHECK(view.enabled == 1 && view.started == 1 && view.instancing == 12);
    CHECK(view.argument == Gsec && view.caller == CallerReturn);
    CHECK(view.sector[2].state == 2 && view.sector[2].request == 1);
    CHECK(view.sector[2].coords == (std::array<std::int32_t, 4>{4, 5, 2, 3}));
    CHECK(view.sector[4].owned && !view.sector[2].owned);
    int owned = 0;
    for (const auto& sector : view.sector)
        owned += sector.owned ? 1 : 0;
    CHECK(owned == 1);
    CHECK(!memory.protected_asked);
    // No grid: flagged, nothing else lost.
    memory.put<std::uint32_t>(GridAt + GridAreas, 0);
    CHECK(ReadView(FakeRead, &memory, view) && !view.grid && !view.fault);
    // Null gest_streaming: readable, nothing else read.
    memory.put<std::uint32_t>(probe::StreamingCell, 0);
    CHECK(ReadView(FakeRead, &memory, view) && view.readable &&
          view.streaming == 0 && view.sectors == 0);
    // Unreadable cell.
    Memory empty;
    CHECK(!ReadView(FakeRead, &empty, view) && !view.readable);
    CHECK(!ReadView(nullptr, &memory, view));
}

View Lost(unsigned index) {
    Memory memory = World();
    memory.put<std::uint32_t>(SectorBase(index) + probe::SectorState, 2);
    View view;
    view.argument = Gsec;
    view.caller = CallerReturn;
    CHECK(ReadView(FakeRead, &memory, view));
    return view;
}

void Retries() {
    Policy policy;
    View view = Lost(3);
    CHECK(policy.observe(view, 1000).action == Action::none);
    CHECK(policy.observe(view, 5999).action == Action::none);
    Decision decision = policy.observe(view, 6000);
    CHECK(decision.action == Action::retry && decision.sector == 3 &&
          decision.attempt == 1 && decision.held_ms == 5000);
    // The new request: asked (owned), then lost again. The episode is the
    // unbroken state 2: the owned case does not clear the retries, the
    // second loss gets the second retry, then the reset (declared).
    View asked = view;
    asked.sector[3].owned = true;
    CHECK(policy.observe(asked, 6100).action == Action::none);
    CHECK(policy.observe(view, 7000).action == Action::none);
    CHECK(policy.observe(view, 11999).action == Action::none);
    decision = policy.observe(view, 12000);
    CHECK(decision.action == Action::retry && decision.attempt == 2 &&
          decision.held_ms == 5000);
    CHECK(policy.observe(view, 16999).action == Action::none);
    decision = policy.observe(view, 17000);
    CHECK(decision.action == Action::reset && decision.sector == 3 &&
          decision.cause == Cause::none);
    CHECK(policy.actions() == 3);
    // After the reset, a new episode starts from zero.
    CHECK(policy.observe(view, 17100).action == Action::none);
    CHECK(policy.observe(view, 22100).action == Action::retry);
    CHECK(policy.observe(view, 27100).action == Action::retry);
    decision = policy.observe(view, 32100);
    CHECK(decision.action == Action::skip && decision.cause == Cause::cooldown);
    CHECK(policy.observe(view, 76999).action == Action::skip);
    CHECK(policy.observe(view, 77000).action == Action::reset);
    CHECK(policy.actions() == 6);
}

void Recovery() {
    Policy policy;
    View view = Lost(1);
    CHECK(policy.observe(view, 0).action == Action::none);
    CHECK(policy.observe(view, 5000).action == Action::retry);
    // The read is served: the sector leaves state 2, the episode ends.
    View served = view;
    served.sector[1].state = 1;
    CHECK(policy.observe(served, 5500).action == Action::none);
    // Lost again later: a first retry again, not the reset.
    CHECK(policy.observe(view, 6000).action == Action::none);
    const Decision decision = policy.observe(view, 11000);
    CHECK(decision.action == Action::retry && decision.attempt == 1);
}

void Owned() {
    // A read is asked for the sector (left unserved or slow): never touched.
    Policy policy;
    View view = Lost(0);
    view.sector[0].owned = true;
    for (std::uint64_t ms = 0; ms <= 120000; ms += 100)
        CHECK(policy.observe(view, ms).action == Action::none);
    CHECK(policy.actions() == 0);
    // The episode starts when the case disappears, not at state 2.
    view.sector[0].owned = false;
    CHECK(policy.observe(view, 120100).action == Action::none);
    CHECK(policy.observe(view, 125099).action == Action::none);
    CHECK(policy.observe(view, 125100).action == Action::retry);
}

void Skips() {
    {
        Policy policy;
        View view = Lost(2);
        view.argument = Gsec + 4;
        CHECK(policy.observe(view, 0).action == Action::none);
        const Decision decision = policy.observe(view, 5000);
        CHECK(decision.action == Action::skip &&
              decision.cause == Cause::caller && policy.actions() == 0);
        view.argument = Gsec;
        view.caller = CallerReturn + 1;
        CHECK(policy.observe(view, 5100).cause == Cause::caller);
    }
    {
        Policy policy;
        View view = Lost(2);
        view.started = 0;
        policy.observe(view, 0);
        CHECK(policy.observe(view, 5000).cause == Cause::inactive);
        view.started = 1;
        view.enabled = 0;
        CHECK(policy.observe(view, 5100).cause == Cause::inactive);
        view.enabled = 1;
        view.grid = false;
        CHECK(policy.observe(view, 5200).cause == Cause::grid);
        CHECK(policy.actions() == 0);
        view.grid = true;
        CHECK(policy.observe(view, 5300).action == Action::retry);
    }
    {
        // Coordinates outside the grid: no retry, the reset only.
        Policy policy;
        View view = Lost(5);
        view.sector[5].coords[2] = -1;
        policy.observe(view, 0);
        Decision decision = policy.observe(view, 5000);
        CHECK(decision.action == Action::reset &&
              decision.cause == Cause::coords);
        policy.observe(view, 5100);
        decision = policy.observe(view, 10100);
        CHECK(decision.action == Action::skip &&
              decision.cause == Cause::coords);
        view.sector[5].coords[2] = CoordinateLimit + 1;
        CHECK(policy.observe(view, 65000).action == Action::reset);
    }
    {
        // Unreadable queue or memory: nothing is judged lost.
        Policy policy;
        View view = Lost(4);
        view.queue_readable = false;
        for (std::uint64_t ms = 0; ms <= 20000; ms += 1000)
            CHECK(policy.observe(view, ms).action == Action::none);
        view.queue_readable = true;
        view.fault = true;
        CHECK(policy.observe(view, 21000).cause == Cause::unreadable);
        // gest_streaming gone: every episode forgotten.
        View none;
        none.readable = true;
        CHECK(policy.observe(none, 22000).action == Action::none);
    }
}

void InstancingQueue() {
    {
        // The instancing count moves: a served case may still be instanced
        // for the sector, nothing until it has stood still for StuckMs.
        Policy policy;
        View view = Lost(3);
        CHECK(view.instancing == 12);
        CHECK(policy.observe(view, 0).action == Action::none);
        view.instancing = 13;
        CHECK(policy.observe(view, 3000).action == Action::none);
        Decision decision = policy.observe(view, 5000);
        CHECK(decision.action == Action::skip &&
              decision.cause == Cause::instancing && decision.sector == 3 &&
              policy.actions() == 0);
        view.instancing = 12;
        CHECK(policy.observe(view, 6000).cause == Cause::instancing);
        CHECK(policy.observe(view, 10999).cause == Cause::instancing);
        decision = policy.observe(view, 11000);
        CHECK(decision.action == Action::retry && decision.attempt == 1);
    }
    {
        // Unread count: never acted upon.
        Policy policy;
        View view = Lost(2);
        view.instancing = -1;
        policy.observe(view, 0);
        for (std::uint64_t ms = 5000; ms <= 80000; ms += 5000)
            CHECK(policy.observe(view, ms).cause == Cause::instancing);
        CHECK(policy.actions() == 0);
    }
    {
        // An empty queue does not wait, even right after a change.
        Policy policy;
        View view = Lost(1);
        policy.observe(view, 0);
        view.instancing = 0;
        CHECK(policy.observe(view, 4900).action == Action::none);
        CHECK(policy.observe(view, 5000).action == Action::retry);
    }
    {
        // Case (d): the queue stuck full at 63 is acted upon after StuckMs
        // of stillness.
        Policy policy;
        View view = Lost(4);
        view.instancing = 63;
        policy.observe(view, 0);
        CHECK(policy.observe(view, 5000).action == Action::retry);
    }
    {
        // gest_streaming gone and back: the count is unknown again.
        Policy policy;
        View view = Lost(5);
        policy.observe(view, 0);
        View none;
        none.readable = true;
        policy.observe(none, 1000);
        CHECK(policy.observe(view, 2000).action == Action::none);
        CHECK(policy.observe(view, 6999).action == Action::none);
        CHECK(policy.observe(view, 7000).action == Action::retry);
    }
}

void Longest() {
    Policy policy;
    View view = Lost(1);
    view.sector[6].state = 2;
    View only_six = Lost(6);
    CHECK(policy.observe(only_six, 0).action == Action::none);
    CHECK(policy.observe(view, 2000).action == Action::none);
    const Decision decision = policy.observe(view, 5000);
    CHECK(decision.action == Action::retry && decision.sector == 6);
    const Decision next = policy.observe(view, 7000);
    CHECK(next.action == Action::retry && next.sector == 1 &&
          next.held_ms == 5000);
}

void Budget() {
    Policy policy;
    std::uint64_t ms = 0;
    unsigned done = 0;
    for (unsigned round = 0; round < 40; ++round) {
        View view = Lost(round % probe::SectorCount);
        for (unsigned step = 0; step < 20; ++step, ms += 1000) {
            const Decision decision = policy.observe(view, ms);
            if (decision.action == Action::retry ||
                decision.action == Action::reset)
                ++done;
        }
        ms += 61000;
    }
    CHECK(done == Policy::MaxActions && policy.actions() == done);
    View view = Lost(0);
    policy.observe(view, ms);
    const Decision decision = policy.observe(view, ms + 5000);
    CHECK(decision.action == Action::skip && decision.cause == Cause::spent);
}

void Lines() {
    View before = Lost(3);
    before.sector[3].request = 255;
    View after = before;
    after.sector[3].owned = true;
    Decision decision{Action::retry, Cause::none, 3, 5000, 1};
    std::array<char, LineBytes> line{};
    CHECK(FormatDecision(decision, before, &after, 6000, 812, line));
    const std::string text(line.data());
    CHECK(text.rfind("stream-fix-retry ms=6000 sec=3 held_ms=5000 attempt=1 "
                     "cause=none state=2 request=255 coords=4,5,3,3 inst=12",
                     0) == 0);
    CHECK(Has(text, " after=2 owned=1 states=1,1,1,2,1,1,1 cost_us=812"));
    std::array<char, LineBytes> skip{};
    decision = {Action::skip, Cause::grid, 3, 5000, 0};
    CHECK(FormatDecision(decision, before, nullptr, 6000, 0, skip));
    CHECK(Has(skip.data(), "stream-fix-skip ") &&
          Has(skip.data(), "cause=grid") && !Has(skip.data(), "after="));
    // Observation only: the decision of an action, no call, no `after`.
    std::array<char, LineBytes> dry{};
    decision = {Action::retry, Cause::none, 3, 5000, 1};
    CHECK(FormatDecision(decision, before, nullptr, 6000, 0, dry, true));
    CHECK(std::string(dry.data())
              .rfind("stream-fix-dry-retry ms=6000 sec=3 held_ms=5000 ", 0) ==
          0);
    CHECK(!Has(dry.data(), "after=") && !Has(dry.data(), "cost_us="));
    decision.action = Action::reset;
    CHECK(FormatDecision(decision, before, nullptr, 6000, 0, dry, true));
    CHECK(std::string(dry.data()).rfind("stream-fix-dry-reset ms=", 0) == 0);
    CHECK(!FormatDecision(decision, before, &after, 6000, 0, dry, true));
    decision.action = Action::skip;
    CHECK(!FormatDecision(decision, before, nullptr, 6000, 0, dry, true));
    CHECK(std::string(CauseName(Cause::instancing)) == "instancing");
    // Every value at its widest still fits.
    View wide = before;
    wide.streaming = 0xFFFFFFFF;
    wide.instancing = INT32_MIN;
    for (auto& sector : wide.sector) {
        sector.state = 0xFFFFFFFF;
        sector.request = 0xFF;
        sector.coords = {INT32_MIN, INT32_MIN, INT32_MIN, INT32_MIN};
    }
    decision = {Action::reset, Cause::coords, 6, ~0ULL, ~0U};
    CHECK(FormatDecision(decision, wide, &wide, ~0ULL, ~0U, line));
    CHECK(std::strlen(line.data()) < LineBytes);
    // Refused: a sector out of range, a too small output.
    decision.sector = 7;
    CHECK(!FormatDecision(decision, wide, &wide, 0, 0, line));
    decision.sector = 0;
    std::array<char, 16> small{};
    CHECK(!FormatDecision(decision, wide, &wide, 0, 0, small));
    CHECK(std::string(ActionName(Action::reset)) == "reset" &&
          std::string(CauseName(Cause::cooldown)) == "cooldown");
}

#if defined(_M_IX86)
const std::uint32_t* seen_frame = nullptr;
std::uint32_t seen_argument = 0, seen_return = 0, seen_eax = 0;
std::uint32_t target_return = 0;
int fix_calls = 0;
void* fix_cell = nullptr;
void* target_cell = nullptr;

void __cdecl Fix(const std::uint32_t* frame) {
    ++fix_calls;
    seen_frame = frame;
    seen_argument = frame[FrameArgument];
    seen_return = frame[FrameReturn];
    seen_eax = frame[7]; // pushad: EAX is the last register pushed first
}

// Like 0x007055B0: one stack argument (stdcall) and EAX read on entry.
__declspec(naked) int Target() {
    __asm {
        mov ecx, [esp]
        mov target_return, ecx
        add eax, [esp + 4]
        ret 4
    }
}

void Ramp() {
    auto* code = static_cast<std::uint8_t*>(VirtualAlloc(
        nullptr, RampBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    CHECK(code != nullptr);
    if (!code)
        return;
    fix_cell = std::bit_cast<void*>(&Fix);
    target_cell = std::bit_cast<void*>(&Target);
    const auto address = [](const void* pointer) {
        return static_cast<std::uint32_t>(
            reinterpret_cast<std::uintptr_t>(pointer));
    };
    BuildRamp(std::span<std::uint8_t, RampBytes>(code, RampBytes),
              address(&fix_cell), address(&target_cell));
    CHECK(code[0] == 0x9C && code[1] == 0x60 && code[2] == 0xFC &&
          code[3] == 0x54 && code[4] == 0xFF && code[5] == 0x15 &&
          code[10] == 0x83 && code[11] == 0xC4 && code[12] == 0x04 &&
          code[13] == 0x61 && code[14] == 0x9D && code[15] == 0xFF &&
          code[16] == 0x25 && code[21] == 0xCC);
    DWORD previous = 0;
    CHECK(VirtualProtect(code, RampBytes, PAGE_EXECUTE_READ, &previous) &&
          FlushInstructionCache(GetCurrentProcess(), code, RampBytes));
    void* ramp = code;
    int result = 0;
    std::uint32_t esp_before = 0, esp_after = 0, direction = 0;
    __asm {
        mov esp_before, esp
        mov eax, 35
        push 7
        call dword ptr [ramp]
        mov result, eax
        mov esp_after, esp
        pushfd
        pop eax
        shr eax, 10
        and eax, 1
        mov direction, eax
    }
    CHECK(fix_calls == 1 && result == 42);
    CHECK(esp_before == esp_after && direction == 0);
    CHECK(seen_argument == 7 && seen_eax == 35);
    CHECK(seen_return == target_return && seen_return != 0);
    __asm {
        mov eax, 100
        push 0x20000
        call dword ptr [ramp]
        mov result, eax
    }
    CHECK(fix_calls == 2 && result == 0x20000 + 100 &&
          seen_argument == 0x20000);
    VirtualFree(code, 0, MEM_RELEASE);
}
#endif

} // namespace

int main() {
    Layout();
    Reading();
    Retries();
    Recovery();
    Owned();
    Skips();
    InstancingQueue();
    Longest();
    Budget();
    Lines();
#if defined(_M_IX86)
    Ramp();
#endif
    if (failures)
        std::cerr << failures << " failure(s)\n";
    else
        std::cout << "stream fix checks passed\n";
    return failures ? 1 : 0;
}
