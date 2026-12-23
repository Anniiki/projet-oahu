// Pure core of the world streaming probe. See
// loading_probe.hpp and docs/evidence/loading_probe.md. ASCII only.
#include "tdur/mod/loading_probe.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace tdur::mod::loading_probe {

bool Forbidden(std::uint32_t address, std::size_t size) noexcept {
    if (size == 0 || size > 0x100000)
        return true;
    const std::uint64_t begin = address;
    const std::uint64_t end = begin + size;
    if (end > 0x100000000ULL || begin < 0x10000)
        return true;
    return begin < ProtectedEnd && end > ProtectedBegin;
}

void Sanitize(std::span<const char> source, std::span<char> output,
              bool keep_end) noexcept {
    if (output.empty())
        return;
    std::size_t length = 0;
    while (length < source.size() && source[length] != '\0')
        ++length;
    const std::size_t room = output.size() - 1;
    const std::size_t count = std::min(length, room);
    const std::size_t first = keep_end ? length - count : 0;
    for (std::size_t index = 0; index < count; ++index) {
        const char c = source[first + index];
        const bool kept = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                          (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                          c == '.' || c == '\\' || c == '/';
        output[index] = kept ? c : '?';
    }
    output[count] = '\0';
}

namespace {

template <class T>
bool Get(Reader read, void* context, std::uint32_t address, T& value) noexcept {
    if (Forbidden(address, sizeof(T)))
        return false;
    return read(context, address, &value, sizeof(T));
}

bool GetBytes(Reader read, void* context, std::uint32_t address, char* output,
              std::size_t size) noexcept {
    if (Forbidden(address, size))
        return false;
    return read(context, address, output, size);
}

std::uint32_t Sectors(const Snapshot& snapshot) noexcept {
    return snapshot.streaming + SectorsOffset;
}

} // namespace

bool Read(Reader read, void* context, Snapshot& output) noexcept {
    output = Snapshot{};
    if (!read || !Get(read, context, StreamingCell, output.streaming))
        return false;
    output.streaming_readable = true;
    if (output.streaming != 0) {
        const std::uint32_t sectors = Sectors(output);
        bool ok =
            Get(read, context, sectors + CurrentSector, output.current_sector);
        for (unsigned index = 0; index < SectorCount; ++index) {
            auto& sector = output.sectors[index];
            const std::uint32_t base = sectors + index * SectorStride;
            ok = Get(read, context, base + SectorState, sector.state) && ok;
            ok = Get(read, context, base + SectorRequest, sector.request) && ok;
            ok = Get(read, context, base + SectorCoords, sector.x) && ok;
            ok = Get(read, context, base + SectorCoords + 4, sector.y) && ok;
            std::array<char, SectorNameBytes> raw{};
            if (GetBytes(read, context, base + SectorName, raw.data(),
                         raw.size()))
                Sanitize(raw, sector.name, false);
            else
                ok = false;
        }
        for (unsigned index = 0; index < SpotCount; ++index)
            ok = Get(read, context,
                     output.streaming + SpotState + index * SpotStride,
                     output.spots[index]) &&
                 ok;
        output.fault = !ok;
    }
    bool queue = Get(read, context, FileQueue + QueueBusy, output.busy);
    queue = Get(read, context, FileQueue + QueueDone, output.done) && queue;
    queue = Get(read, context, FileQueue + QueueCurrent, output.current_case) &&
            queue;
    for (unsigned index = 0; index < CaseCount && queue; ++index) {
        auto& item = output.cases[index];
        const std::uint32_t base = FileQueue + QueueCases + index * CaseStride;
        std::uint8_t used = 0;
        queue = Get(read, context, base + CaseUsed, used);
        if (!queue || used == 0)
            continue;
        item.used = true;
        std::uint8_t cancelled = 0;
        queue = Get(read, context, base + CaseOwner, item.owner) &&
                Get(read, context, base + CaseCancelled, cancelled) &&
                Get(read, context, base + CasePriority, item.priority);
        item.cancelled = cancelled != 0;
        std::array<char, CaseNameBytes> raw{};
        if (queue &&
            GetBytes(read, context, base + CaseName, raw.data(), raw.size()))
            Sanitize(raw, item.name, true);
    }
    output.queue_readable = queue;
    std::uint32_t instancing = 0;
    output.instancing_readable =
        Get(read, context, InstancingCell, instancing) && instancing != 0 &&
        Get(read, context, instancing + InstancingCount, output.instancing);
    return true;
}

int OwnerSector(const Snapshot& snapshot, std::uint32_t owner) noexcept {
    if (snapshot.streaming == 0)
        return -1;
    const std::uint32_t first = Sectors(snapshot) + SectorOwner;
    for (unsigned index = 0; index < SectorCount; ++index)
        if (owner == first + index * SectorStride)
            return static_cast<int>(index);
    return -1;
}

int CurrentCase(const Snapshot& snapshot) noexcept {
    const std::uint32_t first = FileQueue + QueueCases;
    const std::uint32_t at = snapshot.current_case;
    if (at < first || (at - first) % CaseStride != 0 ||
        (at - first) / CaseStride >= CaseCount)
        return -1;
    return static_cast<int>((at - first) / CaseStride);
}

const char* WhyName(Why why) noexcept {
    switch (why) {
    case Why::first:
        return "first";
    case Why::change:
        return "change";
    case Why::queue:
        return "queue";
    case Why::hold:
        return "hold";
    case Why::beat:
        return "beat";
    }
    return "?";
}

Tracker::World Tracker::WorldOf(const Snapshot& snapshot) noexcept {
    World world;
    world.streaming = snapshot.streaming;
    world.current_sector = snapshot.current_sector;
    world.streaming_readable = snapshot.streaming_readable;
    world.fault = snapshot.fault;
    for (unsigned index = 0; index < SectorCount; ++index) {
        world.state[index] = snapshot.sectors[index].state;
        world.request[index] = snapshot.sectors[index].request;
        world.x[index] = snapshot.sectors[index].x;
        world.y[index] = snapshot.sectors[index].y;
    }
    world.spots = snapshot.spots;
    return world;
}

// The busy and done flags and the current case change at nearly every
// read of the game: shown in the lines, never compared.
Tracker::Queue Tracker::QueueOf(const Snapshot& snapshot) noexcept {
    Queue queue;
    queue.queue_readable = snapshot.queue_readable;
    for (unsigned index = 0; index < CaseCount; ++index) {
        const auto& item = snapshot.cases[index];
        if (!item.used)
            continue;
        queue.used |= 1U << index;
        if (item.cancelled)
            queue.cancelled |= 1U << index;
        queue.owners[index] = item.owner;
    }
    queue.instancing_full =
        snapshot.instancing_readable && snapshot.instancing >= InstancingFull;
    return queue;
}

Decision Tracker::observe(const Snapshot& snapshot, std::uint64_t now_ms,
                          bool scarce) noexcept {
    Decision decision;
    // Instants are stored plus one, so that 0 always means "none".
    const std::uint64_t stamp = now_ms + 1;
    bool loading = false;
    for (unsigned index = 0; index < SectorCount + SpotCount; ++index) {
        const std::uint32_t state = snapshot.streaming == 0 ? 0
                                    : index < SectorCount
                                        ? snapshot.sectors[index].state
                                        : snapshot.spots[index - SectorCount];
        auto& since = loading_since_[index];
        if (state != 2) {
            since = 0;
            continue;
        }
        loading = true;
        if (since == 0)
            since = stamp;
        const std::uint64_t held = stamp - since;
        decision.loading_ms = std::max(
            decision.loading_ms,
            static_cast<std::uint32_t>(std::min<std::uint64_t>(held, ~0U)));
    }
    const World world = WorldOf(snapshot);
    const Queue queue = QueueOf(snapshot);
    const auto since = [now_ms](std::uint64_t at) {
        return now_ms >= at ? now_ms - at : 0;
    };
    const bool queue_changed = !(queue == queue_);
    if (!known_) {
        decision.write = true;
        decision.why = Why::first;
        decision.queue = true;
    } else if (!(world == world_)) {
        decision.write = true;
        decision.why = Why::change;
        decision.queue = queue_changed;
    } else if (queue_changed && !scarce &&
               since(last_queue_write_) >= queue_ms) {
        decision.write = true;
        decision.why = Why::queue;
        decision.queue = true;
    } else if (loading && since(last_write_) >= hold_ms) {
        decision.write = true;
        decision.why = Why::hold;
        decision.queue = true;
    } else if (!scarce && since(last_write_) >= beat_ms) {
        decision.write = true;
        decision.why = Why::beat;
    }
    if (decision.write) {
        known_ = true;
        world_ = world;
        last_write_ = now_ms;
        if (decision.queue) {
            queue_ = queue;
            last_queue_write_ = now_ms;
        }
    }
    return decision;
}

namespace {

// Appends to `output` at `used`; false (and `used` past the end) on
// truncation.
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
        static_cast<std::size_t>(written) >= output.size() - used) {
        used = output.size();
        return false;
    }
    used += static_cast<std::size_t>(written);
    return true;
}

const char* Shown(const char* text) noexcept {
    return text[0] != '\0' ? text : "-";
}

int CurrentSectorIndex(const Snapshot& snapshot) noexcept {
    const std::uint32_t first = Sectors(snapshot) + 0x10;
    const std::uint32_t at = snapshot.current_sector;
    if (at < first || (at - first) % SectorStride != 0 ||
        (at - first) / SectorStride >= SectorCount)
        return -1;
    return static_cast<int>((at - first) / SectorStride);
}

bool Header(const char* event, const LineHeader& header, std::span<char> output,
            std::size_t& used) noexcept {
    return Append(output, used, "%s src=%s seq=%lu ms=%llu", event,
                  header.source ? header.source : "?",
                  static_cast<unsigned long>(header.sequence),
                  static_cast<unsigned long long>(header.ms));
}

} // namespace

bool FormatProbe(const Snapshot& snapshot, const Decision& decision,
                 const LineHeader& header, std::span<char> output) noexcept {
    std::size_t used = 0;
    if (!Header("loading-probe", header, output, used) ||
        !Append(output, used,
                " why=%s ticks=%lu cost_us=%lu cost_max_us=%lu pres=%lu",
                WhyName(decision.why), static_cast<unsigned long>(header.ticks),
                static_cast<unsigned long>(header.cost_us),
                static_cast<unsigned long>(header.cost_max_us),
                static_cast<unsigned long>(header.presents)))
        return false;
    if (!snapshot.streaming_readable)
        return Append(output, used, " gs=unreadable gsec=unreadable");
    if (snapshot.streaming == 0)
        return Append(output, used, " gs=0x00000000 gsec=0x00000000");
    if (!Append(output, used, " gs=0x%08lx gsec=0x%08lx fault=%u cur=%d",
                static_cast<unsigned long>(snapshot.streaming),
                static_cast<unsigned long>(Sectors(snapshot)),
                snapshot.fault ? 1U : 0U, CurrentSectorIndex(snapshot)))
        return false;
    for (unsigned index = 0; index < SectorCount; ++index) {
        const auto& sector = snapshot.sectors[index];
        if (!Append(output, used, " sec%u=%lu/%u/%ld,%ld/%s", index,
                    static_cast<unsigned long>(sector.state),
                    static_cast<unsigned>(sector.request),
                    static_cast<long>(sector.x), static_cast<long>(sector.y),
                    Shown(sector.name.data())))
            return false;
    }
    if (!Append(output, used, " sp=%lu,%lu,%lu",
                static_cast<unsigned long>(snapshot.spots[0]),
                static_cast<unsigned long>(snapshot.spots[1]),
                static_cast<unsigned long>(snapshot.spots[2])))
        return false;
    if (snapshot.queue_readable) {
        unsigned cases = 0, cancelled = 0;
        for (const auto& item : snapshot.cases) {
            cases += item.used ? 1U : 0U;
            cancelled += item.used && item.cancelled ? 1U : 0U;
        }
        if (!Append(output, used, " q=%u/%u/%d used=%u cancel=%u",
                    static_cast<unsigned>(snapshot.busy),
                    static_cast<unsigned>(snapshot.done), CurrentCase(snapshot),
                    cases, cancelled))
            return false;
    } else if (!Append(output, used, " q=unreadable")) {
        return false;
    }
    if (snapshot.instancing_readable) {
        if (!Append(output, used, " inst=%ld",
                    static_cast<long>(snapshot.instancing)))
            return false;
    } else if (!Append(output, used, " inst=none")) {
        return false;
    }
    return Append(output, used, " s2ms=%lu",
                  static_cast<unsigned long>(decision.loading_ms));
}

bool FormatQueue(const Snapshot& snapshot, const LineHeader& header,
                 std::span<char> output) noexcept {
    std::size_t used = 0;
    if (!Header("loading-probe-queue", header, output, used))
        return false;
    if (!snapshot.queue_readable)
        return Append(output, used, " q=unreadable");
    if (!Append(output, used, " q=%u/%u/%d",
                static_cast<unsigned>(snapshot.busy),
                static_cast<unsigned>(snapshot.done), CurrentCase(snapshot)))
        return false;
    for (unsigned index = 0; index < CaseCount; ++index) {
        const auto& item = snapshot.cases[index];
        if (!item.used)
            continue;
        char owner[24]{};
        const int sector = OwnerSector(snapshot, item.owner);
        if (sector >= 0)
            std::snprintf(owner, sizeof(owner), "s%d", sector);
        else if (snapshot.streaming != 0 && item.owner >= snapshot.streaming &&
                 item.owner - snapshot.streaming < 0x100000)
            std::snprintf(
                owner, sizeof(owner), "gs+0x%lx",
                static_cast<unsigned long>(item.owner - snapshot.streaming));
        else
            std::snprintf(owner, sizeof(owner), "0x%08lx",
                          static_cast<unsigned long>(item.owner));
        if (!Append(output, used, " k%u=%u/%s/%u/%s", index,
                    item.cancelled ? 1U : 0U, owner,
                    static_cast<unsigned>(item.priority),
                    Shown(item.name.data())))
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

void BuildRamp(std::span<std::uint8_t, RampBytes> code,
               std::uint32_t probe_cell,
               std::uint32_t trampoline_cell) noexcept {
    std::fill(code.begin(), code.end(), std::uint8_t{0xCC});
    code[0x00] = 0x9C; // pushfd
    code[0x01] = 0x60; // pushad
    code[0x02] = 0xFC; // cld (the C code expects DF clear)
    code[0x03] = 0xFF; // call dword ptr [probe]
    code[0x04] = 0x15;
    Put32(code, 0x05, probe_cell);
    code[0x09] = 0x61; // popad
    code[0x0A] = 0x9D; // popfd
    code[0x0B] = 0xFF; // jmp dword ptr [trampoline]
    code[0x0C] = 0x25;
    Put32(code, 0x0D, trampoline_cell);
}

} // namespace tdur::mod::loading_probe
