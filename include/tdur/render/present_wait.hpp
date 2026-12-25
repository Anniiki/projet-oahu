#pragma once

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>

// Processor cycles spent inside the presentation, by thread. The AMD driver
// waits there with short sleeps in a loop, which Windows counts as work of the
// thread: the performance panel takes them out of its load (NEW POLICY,
// docs/evidence/perf_panel.md).
namespace tdur::render {

class PresentWait {
  public:
    PresentWait() noexcept { QueryThreadCycleTime(GetCurrentThread(), &from_); }
    ~PresentWait() {
        ULONG64 now{};
        if (from_ == 0 || !QueryThreadCycleTime(GetCurrentThread(), &now) ||
            now < from_)
            return;
        const DWORD mine = GetCurrentThreadId();
        for (auto& slot : slots_) {
            DWORD owner = slot.thread.load();
            if (owner == 0 && slot.thread.compare_exchange_strong(owner, mine))
                owner = mine;
            if (owner == mine) {
                slot.cycles += now - from_;
                return;
            }
        }
    }
    PresentWait(const PresentWait&) = delete;
    PresentWait& operator=(const PresentWait&) = delete;

    // Since the start, by thread number; 0 when it never presented. The reader
    // takes differences while it holds the thread open.
    [[nodiscard]] static std::uint64_t cycles(DWORD thread) noexcept {
        if (thread == 0)
            return 0; // the mark of a free slot
        for (const auto& slot : slots_)
            if (slot.thread.load() == thread)
                return slot.cycles.load();
        return 0;
    }

  private:
    struct Slot {
        std::atomic<DWORD> thread;
        std::atomic<std::uint64_t> cycles;
    };
    // A few devices per process at most; past that, nothing is taken out.
    static inline std::array<Slot, 8> slots_{};
    ULONG64 from_{};
};

} // namespace tdur::render
