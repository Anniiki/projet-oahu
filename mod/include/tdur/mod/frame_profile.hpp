#pragma once

// Diagnostic counters and block summaries. See docs/evidence/frame_profile.md.
//
// This header is the pure core: no Windows call, testable without a device.
// ASCII only: the DLL compiles its own files without /utf-8.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace tdur::mod::frame_profile {

// --- Time conversions -------------------------------------------------------

// Whole microseconds of `ticks` at `frequency` ticks per second, saturated
// to UINT32_MAX; 0 for a negative count or an invalid frequency.
[[nodiscard]] std::uint32_t TicksToUs(std::int64_t ticks,
                                      std::int64_t frequency) noexcept;
// Same for an unsigned count (thread cycles, GPU ticks) at `rate` per second.
[[nodiscard]] std::uint32_t CountToUs(std::uint64_t count,
                                      std::uint64_t rate) noexcept;
// Rate of a counter measured against QPC: `count` units during `qpc_ticks`
// ticks of a `qpc_frequency` clock, in units per second, without overflow
// for any session length. False when the interval is empty or invalid.
[[nodiscard]] bool RatePerSecond(std::uint64_t count, std::int64_t qpc_ticks,
                                 std::int64_t qpc_frequency,
                                 std::uint64_t& rate) noexcept;
// GPU timestamp `gpu` in QPC ticks, from one calibration pair of the same
// queue (GetClockCalibration): qpc = calibration_qpc + (gpu -
// calibration_gpu) * qpc_frequency / gpu_frequency. False on an invalid
// frequency or a distance from the calibration beyond one hour.
[[nodiscard]] bool GpuToQpc(std::uint64_t gpu, std::uint64_t calibration_gpu,
                            std::int64_t calibration_qpc,
                            std::uint64_t gpu_frequency,
                            std::int64_t qpc_frequency,
                            std::int64_t& qpc) noexcept;
// float32 bits times `scale`, rounded to the nearest integer, by integer
// arithmetic only (the FPU state of the game is never touched). False for a
// NaN, an infinity or a result beyond +-2^62; denormals give 0.
[[nodiscard]] bool ScaledFloat(std::uint32_t bits, std::int64_t scale,
                               std::int64_t& output) noexcept;

// --- One presentation -------------------------------------------------------

// Consecutive instants of one presentation (QPC ticks). Phase i runs from
// stamp i to stamp i + 1.
enum class Stamp : unsigned {
    entry,      // hook entry, before the trial capture check
    capture,    // after the trial capture check (virtual pad trials only)
    locked,     // device lock taken
    glyphs,     // after the glyph host's per-frame work
    backbuffer, // after TestCooperativeLevel and GetBackBuffer
    monitor,    // after monitor refresh, borderless upkeep, exclusive entry
    pacing,     // after the frame cap decision and its wait
    prepare,    // after the swap chain upkeep of present_surface9
    unwrap,     // after the D3D9On12 checkout (UnwrapUnderlyingResource)
    submit,     // after the copy list was executed, signaled and returned
    fence,      // after the CPU wait for the copy's fence
    dxgi,       // after IDXGISwapChain::Present
    exit,       // end of the hook, its frame-time bookkeeping included
    count
};
inline constexpr unsigned StampCount = static_cast<unsigned>(Stamp::count);
inline constexpr unsigned PhaseCount = StampCount - 1;
// Short names of the phases, in order: capt lock glyph bb mon cap prep
// unwrap submit fence dxgi post; nullptr out of range.
[[nodiscard]] const char* PhaseName(unsigned phase) noexcept;

// Where the presenting thread is. Site h is the game's work
// between two presentations; the others are the parts of our Present, marked
// by the hooks and the display backend as they go (one site at a time, each
// visited at most once per presentation in the current code). The waits of
// the presenting thread and the time of each presentation are accounted per
// site.
enum class Site : std::uint8_t {
    h,       // between two presentations (the game's work)
    hook,    // our hook outside the backend: capture, lock, glyphs, exit
    monitor, // monitor refresh, borderless upkeep, exclusive entry
    pace,    // frame cap wait (before the copy, or at the deadline in flux)
    prepare, // swap chain upkeep of present_surface9
    latency, // flux: frame latency waitable object of the swap chain
    ring,    // flux: CPU wait for the fence of the frame slot reused
    ret,     // ReturnUnderlyingResource
    stretch, // flux: D3D9 StretchRect of the back buffer into a slot
    unwrap,  // UnwrapUnderlyingResource
    record,  // our command list, its descriptors and resources
    exec,    // ExecuteCommandLists and Signal of our queue
    fence,   // synchronous CPU wait for the copy's fence
    dxgi,    // IDXGISwapChain::Present
    count
};
inline constexpr unsigned SiteCount = static_cast<unsigned>(Site::count);
// Short names, in order: h hook mon pace prep lat ring ret str unwrap rec
// exec fence dxgi; nullptr out of range.
[[nodiscard]] const char* SiteName(unsigned site) noexcept;

// What the frame cap did (DisplayBackend::wait_for_frame).
enum class Pacing : std::uint8_t {
    none,       // no cap, or the decision was not reached
    waited,     // the deadline was ahead: slept until it
    late,       // behind the deadline by less than a period: no wait, the
                // deadline advanced by one period
    reanchored, // first frame, or more than one period late: deadline reset
    count
};

// Raw measures of one presentation, gathered by the runtime.
struct FrameRaw {
    std::array<std::int64_t, StampCount> qpc{}; // 0: not reached
    // Previous presentation of the same device: entry, exit, and end of the
    // profile's own work (0: none, first frame or after a discontinuity).
    std::int64_t previous_entry{}, previous_exit{}, previous_done{};
    // Thread cycles of the presenting thread (QueryThreadCycleTime).
    bool cycles_valid{};
    std::uint64_t cycles_entry{}, cycles_exit{};
    std::uint64_t cycles_previous_exit{}, cycles_previous_done{};
    bool unwrap_cycles_valid{}, dxgi_cycles_valid{};
    std::uint64_t unwrap_cycles{}, dxgi_cycles{};
    // GPU timestamps of our copy list (GPU ticks) and the CPU instant right
    // before ExecuteCommandLists.
    bool gpu_valid{};
    std::uint64_t gpu_begin{}, gpu_end{};
    std::int64_t execute_qpc{};
    // Frame cap.
    Pacing pacing{};
    std::int64_t pacing_remaining{}; // ticks to the deadline, before waiting
    std::uint32_t refresh_millihz{}, cap_millihz{};
    bool foreground_known{}, foreground{};
    bool monitor_reread{};
    std::uint32_t sync_interval{}, present_flags{};
    // Physics steps published by the step tap, during H (since the previous
    // exit) and during this Present; age of the last step at entry (TSC).
    bool steps_valid{};
    std::uint32_t steps_h{}, steps_p{};
    bool step_age_valid{};
    std::uint64_t step_age_tsc{};
    // Submissions of the other D3D12 queues (D3D9On12's), during H and P.
    std::uint32_t submits_h{}, submits_p{}, submits_main{};
    std::uint64_t submit_ticks{};
    // Waits of the presenting thread through the waiting APIs: during H
    // (outside our Present) and during this Present (ours included).
    std::uint32_t waits_h{}, sleeps_h{};
    std::uint64_t wait_h_ticks{}, sleep_h_ticks{}, wait_h_max_ticks{};
    std::uint64_t wait_p_ticks{};
    bool failed{}, occluded{};
    // QPC ticks spent at each site of this Present (bit i of
    // `site_seen` set when site i was reached), and the flux presentation.
    std::array<std::uint64_t, SiteCount> site_ticks{};
    std::uint32_t site_seen{};
    bool flux{};         // presented by the flux policy (TDUR_PRESENT_FLUX)
    bool flux_skipped{}; // flux: nothing to show yet, DXGI not called
    bool gpu_deferred{}; // GPU timestamps of an earlier frame of the ring
    bool ring_blocked{}, latency_waited{}, latency_timeout{};
};

struct Clocks {
    std::int64_t qpc_frequency{}; // QPC ticks per second
    std::uint64_t tsc_hz{};       // thread cycles and TSC; 0: unknown
    std::uint64_t gpu_frequency{};
    bool calibrated{};
    std::uint64_t calibration_gpu{};
    std::int64_t calibration_qpc{};
};

// One presentation in whole microseconds. H is the time between the end of
// the previous presentation's own profile work and this entry: the game's
// work between two Present calls.
struct FrameValues {
    bool interval_valid{}, h_valid{}, h_cpu_valid{}, own_valid{};
    bool cpu_valid{}, partial{};
    std::uint32_t interval_us{}, h_us{}, h_cpu_us{}, p_us{}, p_cpu_us{};
    std::uint32_t own_us{};
    std::array<std::uint32_t, PhaseCount> phase_us{};
    bool unwrap_cpu_valid{}, dxgi_cpu_valid{};
    std::uint32_t unwrap_cpu_us{}, dxgi_cpu_us{};
    bool gpu_valid{};
    std::uint32_t gpu_tail_us{}, gpu_copy_us{}, gpu_wake_us{};
    Pacing pacing{};
    std::uint32_t pacing_late_us{};
    std::uint32_t refresh_millihz{}, cap_millihz{};
    bool foreground_known{}, foreground{}, monitor_reread{};
    std::uint32_t sync_interval{}, present_flags{};
    bool steps_valid{};
    std::uint32_t steps_h{}, steps_p{};
    bool step_age_valid{};
    std::uint32_t step_age_us{};
    std::uint32_t submits_h{}, submits_p{}, submits_main{}, submit_us{};
    std::uint32_t waits_h{}, sleeps_h{}, wait_h_us{}, sleep_h_us{};
    std::uint32_t wait_h_max_us{}, wait_p_us{};
    bool failed{}, occluded{};
    // Presentation counters.
    bool gpu_wake_valid{};
    std::array<std::uint32_t, SiteCount> site_us{};
    std::uint32_t site_seen{};
    bool flux{}, flux_skipped{}, gpu_deferred{};
    bool ring_blocked{}, latency_waited{}, latency_timeout{};
};

[[nodiscard]] FrameValues MakeValues(const FrameRaw& raw,
                                     const Clocks& clocks) noexcept;

// --- Block of 256 presentations ---------------------------------------------

// Nearest-rank percentiles, as the frame-time recorder.
struct Stat {
    std::uint32_t count{}, p50{}, p99{}, max{};
};

struct Summary {
    std::uint32_t frames{}, partial{}, failed{}, occluded{};
    std::uint32_t refresh_millihz{}, cap_millihz{};
    std::uint32_t sync_interval{}, present_flags{};
    Stat interval;
    std::uint64_t span_us{};
    // Intervals beyond 1.5 and 2 periods of the screen, and under 0.8.
    std::uint32_t over_1_5{}, over_2{}, under_0_8{};
    Stat h, h_cpu, h_blocked, p, p_cpu, own;
    std::array<Stat, PhaseCount> phase;
    Stat unwrap_cpu, dxgi_cpu;
    Stat gpu_tail, gpu_copy, gpu_wake;
    std::array<std::uint32_t, static_cast<unsigned>(Pacing::count)> pacing{};
    Stat pacing_late;
    std::uint32_t foreground{}, background{}, focus_changes{};
    std::uint32_t monitor_rereads{};
    std::uint32_t steps_frames{}, steps_h{}, steps_p{};
    Stat step_age;
    std::uint32_t submits_h{}, submits_p{}, submits_main{};
    std::uint32_t submit_frames_h{}, submit_max_frame{};
    std::uint64_t submit_us{};
    std::uint32_t waits_h{}, sleeps_h{}, wait_h_max_us{};
    std::uint64_t wait_h_us{}, sleep_h_us{}, wait_p_us{};
    // Time per site of the frames that reached it, and the flux.
    std::array<Stat, SiteCount> site;
    std::uint32_t flux{}, flux_skipped{}, gpu_deferred{};
    std::uint32_t ring_blocked{}, latency_waited{}, latency_timeouts{};
    // The sum of H over the frames with a valid H (h.count).
    std::uint64_t h_total_us{};
};

// Fixed storage; callers serialize one block per presentation device.
class Block {
  public:
    static constexpr std::uint32_t capacity = 256;
    // False when the block is already full (the frame is not recorded).
    bool record(const FrameValues& frame) noexcept;
    [[nodiscard]] bool full() const noexcept { return frames_ == capacity; }
    [[nodiscard]] std::uint32_t frames() const noexcept { return frames_; }
    // The summary of the recorded frames; false when there is none. The
    // block is emptied; the focus state carries over to the next block.
    bool flush(Summary& output) noexcept;

  private:
    enum Series : unsigned {
        interval,
        h,
        h_cpu,
        h_blocked,
        p,
        p_cpu,
        own,
        unwrap_cpu,
        dxgi_cpu,
        gpu_tail,
        gpu_copy,
        gpu_wake,
        pacing_late,
        step_age,
        phases, // PhaseCount series follow
        sites = phases + PhaseCount, // SiteCount series follow
        series_count = sites + SiteCount
    };
    void add(unsigned series, std::uint32_t value) noexcept;
    void stat(unsigned series, Stat& output) noexcept;

    std::array<std::array<std::uint32_t, capacity>, series_count> values_{};
    std::array<std::uint32_t, series_count> counts_{};
    Summary summary_{};
    std::uint32_t frames_{};
    bool last_known_{}, last_foreground_{};
};

// --- PhysicsLock statistics -------------------------------------------------

// One reading of a CRITICAL_SECTION (LockCount, OwningThread): bit 0 of
// LockCount clear means held; the bits above bit 1 are the one's complement
// of the number of waiting threads (documented layout since Windows Server
// 2003 SP1).
struct LockClass {
    bool held{}, waiters{}, by_main{};
};
[[nodiscard]] LockClass ClassifyLock(std::int32_t lock_count,
                                     std::uint32_t owning_thread,
                                     std::uint32_t main_thread) noexcept;

// Samples of the sampler thread, cumulative; a block reports differences.
struct LockCounts {
    std::uint32_t samples{}, unreadable{}, free{};
    std::uint32_t main{}, main_in_present{}, main_waited{};
    std::uint32_t other{}, other_waited{}, other_main_in_present{};
    // The first two other owners seen, with their own counts.
    std::array<std::uint32_t, 2> owner{}, owner_held{}, owner_waited{};
};
// Adds one sample (the sampler thread's own copy).
void AddLockSample(LockCounts& counts, bool readable, const LockClass& sample,
                   std::uint32_t owning_thread, bool main_in_present) noexcept;
// Counts of `now` since `before` (wrapping); owners are taken from `now`.
[[nodiscard]] LockCounts LockDifference(const LockCounts& now,
                                        const LockCounts& before) noexcept;

// Native physics cells read at each block:
// PhysicsLock acquisitions and held seconds, callback cost (last, mean of
// 100), integrator entries, admitted callbacks, sum of the deltas.
struct PhysicsCells {
    bool valid{};
    std::uint32_t lock_acquisitions{};
    std::uint32_t lock_held_bits{}; // float32 seconds
    std::uint32_t cost_last_bits{}, cost_mean_bits{};
    std::uint32_t integrator_entries{};
    std::uint64_t callbacks{};
    std::uint32_t delta_sum_bits{}; // float32 seconds
    std::uint32_t worker_thread{};
};

struct PhysicsSummary {
    std::uint32_t steps_frames{}, steps_h{}, steps_p{};
    Stat step_age;
    bool lock_armed{};
    LockCounts lock;
    bool cells_valid{};
    std::uint32_t acquisitions{}, integrator_entries{};
    std::uint64_t callbacks{};
    bool held_valid{}, delta_valid{}, cost_valid{};
    std::int64_t held_us{}, delta_us{}, cost_last_e6{}, cost_mean_e6{};
    std::uint32_t worker_thread{};
};
// Differences of two readings (wrapping), costs of the latest one.
[[nodiscard]] PhysicsSummary PhysicsDifference(const PhysicsCells& now,
                                               const PhysicsCells& before,
                                               const Summary& frames) noexcept;

// --- Lines ------------------------------------------------------------------

struct LineHeader {
    std::uint64_t device{};
    std::uint32_t block{};
    const char* boundary{}; // periodic, reset, cleanup
    std::uint32_t blocks_left{};
};

// Three lines per block, each under LineBytes even with every value at its
// maximum: "frame-profile" (intervals, H, P and its phases, CPU),
// "frame-profile-gpu" (GPU tail and copy, frame cap, focus, presentation
// policy, D3D9On12 submissions, waits) and "frame-profile-physics" (steps,
// PhysicsLock samples, native cells). False when `output` is too small.
inline constexpr std::size_t LineBytes = 2048;
bool FormatTimeLine(const Summary& summary, const LineHeader& header,
                    std::span<char> output) noexcept;
bool FormatGpuLine(const Summary& summary, const LineHeader& header,
                   std::uint32_t gpu_status, std::span<char> output) noexcept;
bool FormatPhysicsLine(const PhysicsSummary& summary, const LineHeader& header,
                       std::span<char> output) noexcept;
// "frame-profile-present", the time of each site of our Present
// (p50/p99/max/frames that reached it) and the flux counters.
bool FormatPresentLine(const Summary& summary, const LineHeader& header,
                       std::span<char> output) noexcept;

// --- Waits of the presenting thread by site, caller and object -----

// Module slots of the callers: slot 0 gathers the callers outside the named
// slots (unknown address, or more modules than slots).
inline constexpr unsigned ModuleSlots = 16;
inline constexpr std::size_t ModuleNameBytes = 17; // 16 characters and NUL
using ModuleName = std::array<char, ModuleNameBytes>;

// What the presenting thread waited on.
enum class WaitKind : std::uint8_t {
    unknown,        // a handle no registration identifies
    copy_fence,     // the event of our own copy fence
    fence_ours,     // an event given to SetEventOnCompletion of our fence
    fence_other,    // an event given to SetEventOnCompletion of another
                    // fence (D3D9On12's)
    fence_blocking, // SetEventOnCompletion without an event (blocking)
    pacing,         // our frame cap timer
    latency,        // the swap chain's frame latency waitable object
    sleep,          // Sleep or SleepEx
    count
};
[[nodiscard]] const char* WaitKindName(WaitKind kind) noexcept;

struct WaitCell {
    std::uint32_t count{};
    std::uint64_t ticks{}, max_ticks{};
};

// Waits of one block per (site, module slot), and the 16 first objects
// waited on, with their own totals. Written by the presenting thread only.
class WaitTable {
  public:
    static constexpr unsigned object_slots = 16;
    struct Object {
        std::uint32_t handle{}; // the handle value (a fence address for
                                // fence_blocking), 0 for a sleep
        WaitKind kind{};
        std::uint8_t site{}, module{};
        bool multiple{}; // first handle of a WaitForMultipleObjects
        WaitCell totals;
    };
    // The index of the object accounted, -1 when the 16 slots are taken;
    // `inserted` tells a new object (the runtime then reads its type).
    int add(unsigned site, unsigned module, std::uint32_t handle, WaitKind kind,
            bool multiple, std::uint64_t ticks,
            bool* inserted = nullptr) noexcept;
    void clear() noexcept;
    [[nodiscard]] const WaitCell& cell(unsigned site,
                                       unsigned module) const noexcept {
        return cells_[site < SiteCount ? site : 0]
                     [module < ModuleSlots ? module : 0];
    }
    [[nodiscard]] std::span<const Object> objects() const noexcept {
        return std::span(objects_).first(object_count_);
    }
    [[nodiscard]] std::uint32_t object_overflow() const noexcept {
        return overflow_;
    }
    [[nodiscard]] std::uint64_t overflow_ticks() const noexcept {
        return overflow_ticks_;
    }
    // Indices of the objects by decreasing time, at most `output.size()`.
    std::size_t top_objects(std::span<std::uint8_t> output) const noexcept;

  private:
    std::array<std::array<WaitCell, ModuleSlots>, SiteCount> cells_{};
    std::array<Object, object_slots> objects_{};
    std::uint32_t object_count_{}, overflow_{};
    std::uint64_t overflow_ticks_{};
};

// Type names of objects, as the runtime resolves them (NtQueryObject) for
// the shown objects of a block; empty for "?".
using ObjectTypeName = std::array<char, 16>;

// "frame-profile-waits": the 24 cells of most time as
// "site.module=count/us/max_us", with their number and the time of the
// others; "frame-profile-wait-objects": the 8 objects of most time as
// "o<i>=kind/type/site/module/count/us/max_us" (handles in hex at "h<i>").
// Both under LineBytes with every value at its maximum.
inline constexpr std::size_t WaitCellsShown = 24;
inline constexpr std::size_t WaitObjectsShown = 8;
bool FormatWaitLine(const WaitTable& table,
                    std::span<const ModuleName, ModuleSlots> modules,
                    std::int64_t qpc_frequency, const LineHeader& header,
                    std::span<char> output) noexcept;
bool FormatWaitObjectLine(const WaitTable& table,
                          std::span<const ModuleName, ModuleSlots> modules,
                          std::span<const ObjectTypeName> types,
                          std::span<const std::uint8_t> shown,
                          std::int64_t qpc_frequency, const LineHeader& header,
                          std::span<char> output) noexcept;

// --- D3D9 census ------------------------------------------------------------

// Methods of IDirect3DDevice9, in vtable order (d3d9.h).
inline constexpr unsigned DeviceSlots = 119;
[[nodiscard]] const char* DeviceMethodName(unsigned slot) noexcept;

using CensusCounters = std::array<std::uint32_t, DeviceSlots>;
struct CensusSnapshot {
    CensusCounters game{}, other{};
};

// Calls per method of one census block: per frame from one snapshot of the
// cumulative counters to the next. Callers serialize.
class CensusBlock {
  public:
    void start(const CensusSnapshot& baseline) noexcept;
    void frame(const CensusSnapshot& now) noexcept;
    [[nodiscard]] bool active() const noexcept { return active_; }
    [[nodiscard]] std::uint32_t frames() const noexcept { return frames_; }

    struct Result {
        std::uint32_t frames{};
        CensusCounters game_total{}, game_max{}, other_total{};
        // Per frame, game callers: all calls, draws (81 to 84), states
        // (57, 67, 69), shader constants (94, 96, 98, 109, 111, 113),
        // texture bindings (65), streams and declarations (87, 89, 100, 102,
        // 104), shaders (92, 107); and all calls of the other callers.
        Stat calls, draws, states, constants, textures, streams, shaders;
        Stat other_calls;
    };
    // The result of the frames since start(); false when there is none.
    // The block becomes inactive.
    bool finish(Result& output) noexcept;

  private:
    enum Series : unsigned {
        calls,
        draws,
        states,
        constants,
        textures,
        streams,
        shaders,
        other_calls,
        series_count
    };
    CensusSnapshot last_{};
    Result result_{};
    std::array<std::array<std::uint32_t, 256>, series_count> values_{};
    std::uint32_t frames_{};
    bool active_{};
};

// Census lines of one block: "frame-census" with the per-frame statistics
// and "Name=total/max" for each method called by the game, then
// "frame-census-other" with "Name=total" for the other callers (our own
// calls, D3D9On12's, the system's), each split in parts of at most
// `width` bytes. `counted` says which slots carry a counter (the leaders of
// their groups). Returns the number of lines written in `lines`, 0 when a
// line does not fit.
inline constexpr std::size_t CensusLineBytes = 1800;
using CensusLine = std::array<char, CensusLineBytes>;
std::size_t FormatCensus(const CensusBlock::Result& result,
                         const LineHeader& header,
                         std::span<const bool, DeviceSlots> counted,
                         std::span<CensusLine> lines) noexcept;

// x86 counting ramp of the census, 64 bytes, placed as the Detours detour of
// one D3D9On12 method (registers, stack and arguments untouched; flags are
// not preserved across a call by the x86 conventions):
//   cmp byte ptr [flag],0 ; jne count ; jmp dword ptr [trampoline]
//   count: cmp dword ptr [esp],begin ; jb other
//          cmp dword ptr [esp],end ; jae other
//          lock inc dword ptr [game] ; jmp dword ptr [trampoline]
//   other: lock inc dword ptr [other] ; jmp dword ptr [trampoline]
// The return address is compared as a number to the main image range and
// never dereferenced.
inline constexpr std::size_t ThunkBytes = 64;
struct ThunkTargets {
    std::uint32_t flag{};       // address of the census switch (one byte)
    std::uint32_t game_begin{}; // main image range [begin, end)
    std::uint32_t game_end{};
    std::uint32_t game_counter{};  // 32-bit counter of the game's calls
    std::uint32_t other_counter{}; // 32-bit counter of the other calls
    std::uint32_t trampoline{};    // variable holding the trampoline
};
void BuildThunk(std::span<std::uint8_t, ThunkBytes> code,
                const ThunkTargets& targets) noexcept;

// --- Scope of the D3D9 work, trials only ------------------
//
// Frame counters (docs/evidence/frame_profile.md) for estimating what a
// D3D9 device of our own
// would have to cover. The shader programs created (SHA-256), the device
// creation flags, the resource formats created, the distinct render and
// sampler state values, the locks of buffers, textures and surfaces with
// their flags, and the game's code that called each wait of H. Counted
// during the census blocks only (one block in CensusPeriod), except the
// creations, which are rare. Reads the game's memory only for the shader
// programs it hands to D3D9, never in 0x00401000 to 0x006DCFFF.

using Digest = std::array<std::uint8_t, 32>;
// SHA-256 (FIPS 180-4) of `data`.
[[nodiscard]] Digest Sha256(std::span<const std::uint8_t> data) noexcept;

// Length in DWORD tokens of a D3D9 shader program, end token included, by
// its own structure: version token (0xFFFE vertex, 0xFFFF pixel), comments
// (0xFFFE, length in bits 16 to 30) and, from shader model 2 on, the
// instruction lengths in bits 24 to 27; before model 2, the first end token
// 0x0000FFFF outside a comment. 0 when the first token is no version or no
// end lies within `code`. Never reads past the end token.
[[nodiscard]] std::size_t
ShaderTokens(std::span<const std::uint32_t> code) noexcept;

// Distinct (kind, key, value) of the states set by the game, in the order
// first seen (kind 0: render state, key the state; kind 1: sampler state,
// key sampler * 256 + type). One writer.
class DistinctStates {
  public:
    static constexpr std::size_t capacity = 4096;
    struct Entry {
        std::uint8_t kind{};
        std::uint16_t key{};
        std::uint32_t value{};
    };
    // True when new; a full table counts an overflow.
    bool add(std::uint8_t kind, std::uint16_t key,
             std::uint32_t value) noexcept;
    [[nodiscard]] std::uint32_t count() const noexcept { return count_; }
    [[nodiscard]] std::uint32_t overflow() const noexcept { return overflow_; }
    [[nodiscard]] Entry at(std::size_t index) const noexcept {
        return index < count_ ? order_[index] : Entry{};
    }

  private:
    static constexpr std::size_t buckets = 2 * capacity;
    std::array<std::uint64_t, buckets> table_{};
    std::array<Entry, capacity> order_{};
    std::uint32_t count_{}, overflow_{};
};

// "d3d9-scope-states": the distinct values first seen from `first` on, as
// "rs=state:value,..." and "ss=sampler.type:value,..." (values in hex),
// as many as fit; `next` receives the index of the first one left out.
bool FormatStates(const DistinctStates& states, std::size_t first,
                  const LineHeader& header, std::span<char> output,
                  std::size_t& next) noexcept;

// Locks of one resource class during a census block.
enum class ResourceKind : std::uint8_t { vb, ib, tex, surf, cube, count };
inline constexpr unsigned ResourceKinds =
    static_cast<unsigned>(ResourceKind::count);
[[nodiscard]] const char* ResourceKindName(unsigned kind) noexcept;
struct LockCounters {
    std::uint32_t calls{}, discard{}, nooverwrite{}, readonly{}, donotwait{};
    std::uint32_t nosyslock{}, other_flags{}, failed{}, unlocks{};
    std::uint32_t other_callers{}; // calls from outside the game's image
};
// The flags of one game lock into `counters`.
void CountLockFlags(LockCounters& counters, std::uint32_t flags,
                    bool failed) noexcept;
// "d3d9-scope-locks": frames of the census block, then per class
// "calls/discard/nooverwrite/readonly/donotwait/nosyslock/other/failed/
// unlocks/other_callers".
bool FormatLocks(std::span<const LockCounters, ResourceKinds> counters,
                 std::uint32_t frames, const LineHeader& header,
                 std::span<char> output) noexcept;

// The queries (IDirect3DQuery9) of the game: CreateQuery counted at every
// call from the game's code since the scope's arming, by D3DQUERYTYPE (0
// to 19, d3d9.h; the last cell holds any other value), the other callers'
// creations apart; Issue and GetData during the census block,
// from the game's code (other callers counted apart). `hooked`: the
// detours of Issue and GetData are in place (read on a dummy query).
inline constexpr unsigned QueryTypes = 20;
struct QueryCounters {
    std::array<std::uint32_t, QueryTypes + 1> created{};
    std::uint32_t created_other{}; // CreateQuery from outside the game
    std::uint32_t checks{};   // CreateQuery without an output (support test)
    std::uint32_t failed{};   // CreateQuery failed
    std::uint32_t unhooked{}; // queries created whose GetData is not ours
    std::uint32_t issue{}, getdata{}, getdata_false{}, getdata_flush{},
        getdata_failed{}, other_callers{};
};
// "d3d9-scope-queries": frames of the census block, hooks=getdata|none,
// created=total, types=type:count,... ("-" for none), created_other,
// checks, failed,
// unhooked, then the block's issue, getdata, false (S_FALSE), flush
// (D3DGETDATA_FLUSH), getdata_failed and other_callers.
bool FormatQueries(const QueryCounters& counters, std::uint32_t frames,
                   bool hooked, const LineHeader& header,
                   std::span<char> output) noexcept;

// First word of `stack` inside one of the [begin, end) `ranges`; 0 when
// none. The words are compared as numbers, never dereferenced.
struct AddressRange {
    std::uint32_t begin{}, end{};
};
[[nodiscard]] std::uint32_t
FirstInRanges(std::span<const std::uint32_t> stack,
              std::span<const AddressRange> ranges) noexcept;

// Waits of H during a census block by the game's caller (the first return
// address into the game's code found on the stack), the module of the code
// that called the waiting API and the kind of object. One writer.
class CallerTable {
  public:
    static constexpr unsigned slots = 24;
    struct Cell {
        std::uint32_t caller{};
        std::uint8_t module{};
        WaitKind kind{};
        std::uint32_t count{};
        std::uint64_t ticks{}, max_ticks{};
    };
    // `caller` 0: no game address found (unattributed).
    void add(std::uint32_t caller, unsigned module, WaitKind kind,
             std::uint64_t ticks) noexcept;
    void clear() noexcept;
    [[nodiscard]] std::span<const Cell> cells() const noexcept {
        return std::span(cells_).first(count_);
    }
    std::uint32_t waits{}, unattributed{}, overflow{};
    std::uint64_t ticks{}, unattributed_ticks{}, overflow_ticks{};

  private:
    std::array<Cell, slots> cells_{};
    std::uint32_t count_{};
};
// "frame-profile-wait-callers": totals, attributed and unattributed time,
// then "c<i>=0xcaller/module/kind/count/us/max_us" by decreasing time.
bool FormatCallers(const CallerTable& table,
                   std::span<const ModuleName, ModuleSlots> modules,
                   std::int64_t qpc_frequency, const LineHeader& header,
                   std::span<char> output) noexcept;

// --- Complementary measures for a D3D9 device on D3D12 ----
//
// Additional read-only frame counters (docs/evidence/frame_profile.md):
// the draws of the game per image on every block, the ranges sent to
// Set*ShaderConstantF, the distinct cases of StretchRect, Clear and
// SetRenderTarget, the primitive types per draw method, the vertex
// declarations created, the stream frequencies and the draws made while
// one is not 1, the state blocks applied and captured, the feature
// answers of D3D9On12, and a sampler of the module where the presenting
// thread is during H.

// Draws of the game per image over one block of 256 presentations.
class DrawBlock {
  public:
    static constexpr std::uint32_t capacity = 256;
    void record(std::uint32_t draws) noexcept;
    struct Result {
        Stat per_frame;
        std::uint64_t total{};
    };
    // False when no frame was recorded; the block is emptied.
    bool flush(Result& output) noexcept;

  private:
    std::array<std::uint32_t, capacity> values_{};
    std::uint32_t count_{};
    std::uint64_t total_{};
};
// "frame-profile-draws": frames, total and draws per image p50/p99/max.
bool FormatDrawLine(const DrawBlock::Result& result, const LineHeader& header,
                    std::span<char> output) noexcept;

// Distinct 64-bit keys with a count each, in the order first seen. One
// writer.
class KeyCounts {
  public:
    static constexpr std::size_t capacity = 512;
    struct Entry {
        std::uint64_t key{};
        std::uint32_t count{};
    };
    // Adds `count` to the key; a full table counts the call as overflow.
    void add(std::uint64_t key, std::uint32_t count = 1) noexcept;
    void clear() noexcept;
    [[nodiscard]] std::span<const Entry> entries() const noexcept {
        return std::span(entries_).first(count_);
    }
    [[nodiscard]] std::uint32_t overflow() const noexcept { return overflow_; }

  private:
    static constexpr std::size_t buckets = 2 * capacity;
    std::array<Entry, capacity> entries_{};
    std::array<std::uint16_t, buckets> slots_{}; // entry index + 1, 0 empty
    std::uint32_t count_{}, overflow_{};
};

// Set*ShaderConstantF of a census block (game callers): calls, registers
// and the highest register end per kind (0 vertex, 1 pixel), and the
// distinct (kind, start, count) ranges with their calls.
struct ConstantCounters {
    std::array<std::uint32_t, 2> calls{}, max_end{};
    std::array<std::uint64_t, 2> registers{};
    std::uint32_t other_callers{};
    KeyCounts ranges;
    void clear() noexcept; // without a temporary on the caller's stack
};
// Key of one range: kind, start and count saturated to 20 bits each.
[[nodiscard]] std::uint64_t ConstantKey(unsigned kind, std::uint32_t start,
                                        std::uint32_t count) noexcept;
void CountConstants(ConstantCounters& counters, unsigned kind,
                    std::uint32_t start, std::uint32_t count) noexcept;
// "d3d9-census-constants": frames, per kind calls/registers/max_end, the
// number of distinct ranges and the overflow, then
// "top=vs.start.count:calls,..." by decreasing calls, as many as fit.
bool FormatConstants(const ConstantCounters& counters, std::uint32_t frames,
                     const LineHeader& header, std::span<char> output) noexcept;

// Distinct cases of StretchRect, Clear and SetRenderTarget.
enum class PassKind : std::uint8_t { stretch, clear, target, count };
[[nodiscard]] const char* PassKindName(PassKind kind) noexcept;
// Packing of two 16-bit values (saturated).
[[nodiscard]] std::uint32_t Pack16(std::uint32_t high,
                                   std::uint32_t low) noexcept;
inline constexpr std::uint32_t NoRect = 0xFFFFFFFF;
// The fields of each kind (see FormatPassKey):
// stretch: src format, src multisample, src size, src usage, dst format,
//   dst multisample, dst size, dst usage, src rect size (NoRect: none),
//   src rect at the origin, dst rect size, dst rect at the origin, filter,
//   result;
// clear: flags, rectangles, first rectangle size, rectangle covers the
//   target, target format, target multisample, target size, depth (float
//   bits), stencil, result;
// target: index, null surface, format, multisample, size, usage, result.
struct PassKey {
    PassKind kind{};
    std::array<std::uint32_t, 14> v{};
    bool operator==(const PassKey&) const = default;
};
class PassTable {
  public:
    static constexpr std::size_t capacity = 192;
    // The index of the case (-1 when the table is full: overflow counted);
    // `fresh` tells a case seen for the first time.
    int add(const PassKey& key, bool& fresh) noexcept;
    // One call of case `index` in the current census block.
    void count(int index) noexcept;
    void clear_counts() noexcept;
    [[nodiscard]] std::size_t size() const noexcept { return count_; }
    [[nodiscard]] const PassKey& key(std::size_t index) const noexcept {
        return keys_[index < count_ ? index : 0];
    }
    [[nodiscard]] std::uint32_t calls(std::size_t index) const noexcept {
        return index < count_ ? calls_[index] : 0;
    }
    [[nodiscard]] std::uint32_t overflow() const noexcept { return overflow_; }
    std::uint32_t block_overflow{};

  private:
    std::array<PassKey, capacity> keys_{};
    std::array<std::uint32_t, capacity> calls_{};
    std::uint32_t count_{}, overflow_{};
};
// "d3d9-census-pass id=... kind=..." with the named fields of the case.
bool FormatPassKey(const PassKey& key, std::size_t id,
                   std::span<char> output) noexcept;
// "d3d9-census-passes": frames, distinct cases, overflow, then
// "stretch=id:calls,...", "clear=..." and "target=..." for the cases
// called in the block ("-" for none).
bool FormatPasses(const PassTable& table, std::uint32_t frames,
                  const LineHeader& header, std::span<char> output) noexcept;

// Draws of a census block by method (0 DrawPrimitive, 1 DrawIndexed, 2
// DrawPrimitiveUP, 3 DrawIndexedPrimitiveUP) and primitive type (1 to 6;
// cell 0 any other value), the draws made while a stream frequency is not
// 1, the stream frequencies set and the state blocks applied and captured.
inline constexpr unsigned DrawMethods = 4;
inline constexpr unsigned PrimitiveCells = 7;
struct PrimitiveCounters {
    std::array<std::array<std::uint32_t, PrimitiveCells>, DrawMethods> types{};
    std::uint32_t other_draws{};   // draws from outside the game's code
    std::uint32_t instanced{};     // draws with INDEXEDDATA|n, n > 1
    std::uint64_t instances{};     // sum of n
    std::uint32_t frequency_odd{}; // draws with another frequency set
    std::uint32_t frequency_calls{};
    KeyCounts frequencies; // stream << 32 | value
    std::uint32_t apply{}, capture{}, block_other{};
    void clear() noexcept; // without a temporary on the caller's stack
};
// Stream frequencies of the device as the game set them (16 streams).
inline constexpr unsigned FrequencyStreams = 16;
struct FrequencyState {
    std::array<std::uint32_t, FrequencyStreams> value{};
    FrequencyState() noexcept { value.fill(1); }
    void set(std::uint32_t stream, std::uint32_t frequency) noexcept;
    // 0: every stream at 1; else 1 for the instancing form (one stream
    // INDEXEDDATA|n, the others 1 or INSTANCEDATA|1) with `instances` = n,
    // 2 for any other combination.
    [[nodiscard]] unsigned classify(std::uint32_t& instances) const noexcept;
};
void CountDraw(PrimitiveCounters& counters, unsigned method, std::uint32_t type,
               const FrequencyState& frequency) noexcept;
// "d3d9-census-prims": frames, per method its draws by type
// "dip=t1/t2/t3/t4/t5/t6/other", the other callers' draws, the instancing
// counters, the frequencies "freq=stream:value:calls,..." and the state
// blocks.
bool FormatPrimitives(const PrimitiveCounters& counters, std::uint32_t frames,
                      const LineHeader& header,
                      std::span<char> output) noexcept;

// D3DVERTEXELEMENT9 (8 bytes each, d3d9types.h).
struct DeclElement {
    std::uint16_t stream{}, offset{};
    std::uint8_t type{}, method{}, usage{}, index{};
};
static_assert(sizeof(DeclElement) == 8);
inline constexpr std::size_t MaxDeclElements = 64; // MAXD3DDECLLENGTH
// The elements before D3DDECL_END (stream 0xFF, type 17) in `raw`; 0 when
// no end lies within the first MaxDeclElements + 1 entries of `raw`.
[[nodiscard]] std::size_t
DeclarationLength(std::span<const DeclElement> raw) noexcept;
// FNV-1a 64 of the elements.
[[nodiscard]] std::uint64_t
DeclarationHash(std::span<const DeclElement> elements) noexcept;
// True when an element has a D3D9 integer type read as float by D3D9 and
// by no DXGI format (UBYTE4 5, SHORT2 6, SHORT4 7).
[[nodiscard]] bool
DeclarationHasIntegers(std::span<const DeclElement> elements) noexcept;
// "d3d9-census-decl n=... elems=... int=0|1 where=... hr=... caller=...
// game=... e=stream.offset.type.method.usage.index,..."
bool FormatDeclaration(std::span<const DeclElement> elements,
                       std::uint32_t serial, const char* where,
                       std::uint32_t result, std::uint32_t caller, bool game,
                       std::span<char> output) noexcept;

// Lowercase hexadecimal of `bytes`; false when it does not fit.
bool FormatHex(std::span<const std::uint8_t> bytes,
               std::span<char> output) noexcept;

// --- Module sampler of the presenting thread during H ------------

enum class CodeClass : std::uint8_t {
    game,     // the main image
    crt,      // msvcr*, msvcp*, msvcrt, ucrtbase, vcruntime*
    d3d9,     // d3d9
    d3d9on12, // d3d9on12
    d3d12,    // d3d12, d3d12core, d3d12sdklayers
    driver,   // known user-mode drivers (nvwgf*, nvd3d*, amdxc*, igd*...)
    dxgi,     // dxgi, dxcore
    system,   // ntdll, kernel32, kernelbase, win32u, user32, gdi32...
    mod,      // our own image
    other,    // any other module of the snapshot
    nomodule, // an address in no module of the snapshot
    count
};
inline constexpr unsigned CodeClasses = static_cast<unsigned>(CodeClass::count);
[[nodiscard]] const char* CodeClassName(unsigned code_class) noexcept;
// The class of a module by its short name (ShortName of the runtime:
// lowercase, without extension; "game" and "mod" are the role names).
[[nodiscard]] CodeClass ClassifyModule(const ModuleName& name) noexcept;

struct CodeRange {
    std::uint32_t begin{}, end{}; // [begin, end)
    std::uint16_t module{};       // index in the snapshot
    CodeClass code_class{};
};
// The index of the range holding `address` in `ranges` (sorted by begin,
// disjoint); -1 when none.
[[nodiscard]] int FindCodeRange(std::span<const CodeRange> ranges,
                                std::uint32_t address) noexcept;

inline constexpr unsigned SamplerModules = 256;
// Cumulative counts of the sampler (wrapping); a block reports differences.
struct SamplerCounts {
    std::uint32_t ticks{};           // wake-ups while the sampler was on
    std::uint32_t skipped_p{};       // the thread was inside Present: no sample
    std::uint32_t failed{};          // suspension or context refused
    std::uint32_t samples_h{};       // samples taken during H
    std::uint32_t samples_p{};       // Present entered before the context
    std::uint64_t stall_ticks{};     // QPC ticks between suspend and resume
    std::uint64_t stall_max_ticks{}; // longest of the block (not a sum)
    std::array<std::uint32_t, CodeClasses> classes{};
    std::array<std::uint32_t, SamplerModules> modules{};
};
[[nodiscard]] SamplerCounts
SamplerDifference(const SamplerCounts& now,
                  const SamplerCounts& before) noexcept;
enum class SamplerState : std::uint8_t { unarmed, off, on, stopped };
// "frame-profile-sampler": state and cause, the counts of the block, the
// stall of the presenting thread, the H of the block (sum and frames), the
// samples by class, then "m<i>=module:samples" for the 12 modules of most
// samples.
inline constexpr std::size_t SamplerModulesShown = 12;
bool FormatSamplerLine(const SamplerCounts& block, SamplerState state,
                       const char* reason, std::span<const ModuleName> names,
                       std::uint64_t h_total_us, std::uint32_t h_frames,
                       std::int64_t qpc_frequency, const LineHeader& header,
                       std::span<char> output) noexcept;

} // namespace tdur::mod::frame_profile
