// Pure core of the guarded correction of the world streaming (new streaming
// policy). See stream_fix.hpp and
// docs/evidence/stream_fix.md. ASCII only.
#include "tdur/mod/stream_fix.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>

namespace tdur::mod::stream_fix {

namespace {

template <class T>
bool Get(probe::Reader read, void* context, std::uint32_t address,
         T& value) noexcept {
    if (probe::Forbidden(address, sizeof(T)))
        return false;
    return read(context, address, &value, sizeof(T));
}

bool ValidCoords(const SectorView& sector) noexcept {
    return std::all_of(sector.coords.begin(), sector.coords.end(),
                       [](std::int32_t value) {
                           return value >= 0 && value <= CoordinateLimit;
                       });
}

} // namespace

std::uint32_t Slot(std::uint32_t sectors, unsigned index) noexcept {
    return sectors + SlotOffset + index * probe::SectorStride;
}

bool ReadView(probe::Reader read, void* context, View& output) noexcept {
    const View previous = output;
    output = View{};
    output.argument = previous.argument;
    output.caller = previous.caller;
    if (!read || !Get(read, context, probe::StreamingCell, output.streaming))
        return false;
    output.readable = true;
    if (output.streaming == 0)
        return true;
    output.sectors = output.streaming + probe::SectorsOffset;
    const std::uint32_t sectors = output.sectors;
    bool ok = Get(read, context, sectors + Enabled, output.enabled);
    ok = Get(read, context, sectors + Started, output.started) && ok;
    for (unsigned index = 0; index < probe::SectorCount; ++index) {
        auto& sector = output.sector[index];
        const std::uint32_t base = sectors + index * probe::SectorStride;
        const std::uint32_t slot = Slot(sectors, index);
        ok = Get(read, context, base + probe::SectorState, sector.state) && ok;
        ok = Get(read, context, base + probe::SectorRequest, sector.request) &&
             ok;
        for (unsigned part = 0; part < 2; ++part) {
            ok = Get(read, context, slot + SlotArea + 4 * part,
                     sector.coords[part]) &&
                 ok;
            ok = Get(read, context, slot + SlotSector + 4 * part,
                     sector.coords[2 + part]) &&
                 ok;
        }
    }
    output.fault = !ok;
    // The grid 0x00705190 reads: its pointer, its two sizes, the areas
    // pointer and the two sizes behind it, and the two sizes of the sector
    // grid at gest_secteurs + 0 and + 4.
    std::uint32_t grid = 0, areas = 0;
    std::int32_t size = 0;
    output.grid = Get(read, context, sectors + Grid, grid) && grid != 0 &&
                  Get(read, context, grid, size) &&
                  Get(read, context, grid + 4, size) &&
                  Get(read, context, grid + GridAreas, areas) && areas != 0 &&
                  Get(read, context, areas, size) &&
                  Get(read, context, areas + 4, size) &&
                  Get(read, context, sectors, size) &&
                  Get(read, context, sectors + 4, size);
    bool queue = true;
    const std::uint32_t first_owner = sectors + probe::SectorOwner;
    for (unsigned index = 0; index < probe::CaseCount && queue; ++index) {
        const std::uint32_t base =
            probe::FileQueue + probe::QueueCases + index * probe::CaseStride;
        std::uint8_t used = 0;
        queue = Get(read, context, base + probe::CaseUsed, used);
        if (!queue || used == 0)
            continue;
        std::uint32_t owner = 0;
        queue = Get(read, context, base + probe::CaseOwner, owner);
        if (queue && owner >= first_owner &&
            (owner - first_owner) % probe::SectorStride == 0 &&
            (owner - first_owner) / probe::SectorStride < probe::SectorCount)
            output.sector[(owner - first_owner) / probe::SectorStride].owned =
                true;
    }
    output.queue_readable = queue;
    std::uint32_t instancing = 0;
    std::int32_t count = 0;
    if (Get(read, context, probe::InstancingCell, instancing) &&
        instancing != 0 &&
        Get(read, context, instancing + probe::InstancingCount, count))
        output.instancing = count;
    return true;
}

const char* ActionName(Action action) noexcept {
    switch (action) {
    case Action::none:
        return "none";
    case Action::retry:
        return "retry";
    case Action::reset:
        return "reset";
    case Action::skip:
        return "skip";
    }
    return "?";
}

const char* CauseName(Cause cause) noexcept {
    switch (cause) {
    case Cause::none:
        return "none";
    case Cause::unreadable:
        return "unreadable";
    case Cause::caller:
        return "caller";
    case Cause::inactive:
        return "inactive";
    case Cause::grid:
        return "grid";
    case Cause::coords:
        return "coords";
    case Cause::cooldown:
        return "cooldown";
    case Cause::spent:
        return "spent";
    case Cause::instancing:
        return "instancing";
    }
    return "?";
}

Decision Policy::observe(const View& view, std::uint64_t now_ms) noexcept {
    Decision decision{};
    if (!view.readable || view.streaming == 0) {
        tracked_.fill(false);
        retries_.fill(0);
        inst_known_ = false;
        return decision;
    }
    if (view.fault || !view.queue_readable) {
        // Nothing is known of the requests: no sector is judged lost, and
        // the episodes in progress keep their start.
        decision.cause = Cause::unreadable;
        return decision;
    }
    // The instancing queue: when its count last changed (its first sight
    // counts as a change: what came before is unknown).
    if (!inst_known_ || view.instancing != inst_last_) {
        inst_known_ = true;
        inst_last_ = view.instancing;
        inst_changed_ = now_ms;
    }
    int candidate = -1;
    std::uint64_t longest = 0;
    for (unsigned index = 0; index < probe::SectorCount; ++index) {
        const auto& sector = view.sector[index];
        if (sector.state != Loading) {
            tracked_[index] = false;
            retries_[index] = 0;
            continue;
        }
        if (sector.owned) {
            tracked_[index] = false; // a read is asked: not lost
            continue;
        }
        if (!tracked_[index]) {
            tracked_[index] = true;
            since_[index] = now_ms;
        }
        const std::uint64_t held =
            now_ms > since_[index] ? now_ms - since_[index] : 0;
        if (held >= StuckMs && (candidate < 0 || held > longest)) {
            candidate = static_cast<int>(index);
            longest = held;
        }
    }
    if (candidate < 0)
        return decision;
    const auto index = static_cast<unsigned>(candidate);
    decision.sector = candidate;
    decision.held_ms = longest;
    decision.action = Action::skip;
    if (view.argument != view.sectors || view.caller != CallerReturn) {
        decision.cause = Cause::caller;
        return decision;
    }
    if (view.enabled == 0 || view.started == 0) {
        decision.cause = Cause::inactive;
        return decision;
    }
    if (!view.grid) {
        decision.cause = Cause::grid;
        return decision;
    }
    // A served case may still wait for, or go through, the instancing of
    // this sector (state 2 kept by an unknown writer): nothing while the
    // count is unread, or not empty and moved during the last StuckMs. A
    // count stuck for StuckMs (case (d), full at 63) is acted upon.
    if (view.instancing < 0 ||
        (view.instancing != 0 && now_ms - inst_changed_ < StuckMs)) {
        decision.cause = Cause::instancing;
        return decision;
    }
    if (actions_ >= MaxActions) {
        decision.cause = Cause::spent;
        return decision;
    }
    // Coordinates outside the grid cannot be asked again: the reset of the
    // sectors, which needs none, is the only way back.
    const bool coords = ValidCoords(view.sector[index]);
    if (!coords)
        decision.cause = Cause::coords;
    if (coords && retries_[index] < MaxRetries) {
        ++retries_[index];
        ++actions_;
        since_[index] = now_ms; // the new request gets its own StuckMs
        decision.action = Action::retry;
        decision.attempt = retries_[index];
        return decision;
    }
    if (reset_done_ && now_ms - last_reset_ < ResetCooldownMs) {
        if (coords)
            decision.cause = Cause::cooldown;
        return decision;
    }
    reset_done_ = true;
    last_reset_ = now_ms;
    ++actions_;
    tracked_.fill(false);
    retries_.fill(0);
    decision.action = Action::reset;
    return decision;
}

namespace {

bool Append(std::span<char> output, std::size_t& used, const char* format,
            ...) noexcept {
    if (used >= output.size())
        return false;
    va_list arguments;
    va_start(arguments, format);
    const int written = std::vsnprintf(output.data() + used,
                                       output.size() - used, format, arguments);
    va_end(arguments);
    if (written < 0 ||
        static_cast<std::size_t>(written) >= output.size() - used)
        return false;
    used += static_cast<std::size_t>(written);
    return true;
}

} // namespace

bool FormatDecision(const Decision& decision, const View& before,
                    const View* after, std::uint64_t ms, std::uint32_t cost_us,
                    std::span<char> output, bool dry) noexcept {
    if (output.empty() || decision.sector < 0 ||
        decision.sector >= static_cast<int>(probe::SectorCount))
        return false;
    // Observation only: the decision of an action, never an `after`.
    if (dry && (after || (decision.action != Action::retry &&
                          decision.action != Action::reset)))
        return false;
    const auto& sector = before.sector[static_cast<unsigned>(decision.sector)];
    std::size_t used = 0;
    if (!Append(output, used,
                "stream-fix-%s%s ms=%llu sec=%d held_ms=%llu attempt=%u "
                "cause=%s state=%lu request=%u coords=%ld,%ld,%ld,%ld "
                "inst=%ld gs=0x%08lx",
                dry ? "dry-" : "", ActionName(decision.action),
                static_cast<unsigned long long>(ms), decision.sector,
                static_cast<unsigned long long>(decision.held_ms),
                decision.attempt, CauseName(decision.cause),
                static_cast<unsigned long>(sector.state),
                static_cast<unsigned>(sector.request),
                static_cast<long>(sector.coords[0]),
                static_cast<long>(sector.coords[1]),
                static_cast<long>(sector.coords[2]),
                static_cast<long>(sector.coords[3]),
                static_cast<long>(before.instancing),
                static_cast<unsigned long>(before.streaming)))
        return false;
    if (after) {
        const auto& now = after->sector[static_cast<unsigned>(decision.sector)];
        if (!Append(output, used, " after=%lu owned=%u states=",
                    static_cast<unsigned long>(now.state), now.owned ? 1U : 0U))
            return false;
        for (unsigned index = 0; index < probe::SectorCount; ++index)
            if (!Append(output, used, "%s%lu", index ? "," : "",
                        static_cast<unsigned long>(after->sector[index].state)))
                return false;
        if (!Append(output, used, " cost_us=%lu",
                    static_cast<unsigned long>(cost_us)))
            return false;
    }
    return true;
}

namespace {
void Put32(std::span<std::uint8_t, RampBytes> code, std::size_t at,
           std::uint32_t value) noexcept {
    for (std::size_t index = 0; index < 4; ++index)
        code[at + index] = static_cast<std::uint8_t>(value >> (8 * index));
}
} // namespace

void BuildRamp(std::span<std::uint8_t, RampBytes> code, std::uint32_t fix_cell,
               std::uint32_t trampoline_cell) noexcept {
    std::fill(code.begin(), code.end(), std::uint8_t{0xCC});
    code[0x00] = 0x9C; // pushfd
    code[0x01] = 0x60; // pushad
    code[0x02] = 0xFC; // cld (the C code expects DF clear)
    code[0x03] = 0x54; // push esp (the frame)
    code[0x04] = 0xFF; // call dword ptr [fix]
    code[0x05] = 0x15;
    Put32(code, 0x06, fix_cell);
    code[0x0A] = 0x83; // add esp, 4
    code[0x0B] = 0xC4;
    code[0x0C] = 0x04;
    code[0x0D] = 0x61; // popad
    code[0x0E] = 0x9D; // popfd
    code[0x0F] = 0xFF; // jmp dword ptr [trampoline]
    code[0x10] = 0x25;
    Put32(code, 0x11, trampoline_cell);
}

} // namespace tdur::mod::stream_fix
