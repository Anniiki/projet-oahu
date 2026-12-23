// Pure core of the frame profile (see frame_profile.hpp). No Windows
// call. ASCII only: the DLL compiles its own files without /utf-8.
#include "tdur/mod/frame_profile.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>

namespace tdur::mod::frame_profile {
namespace {

constexpr std::uint64_t Micro = 1000000;
constexpr std::uint64_t MaxFrequency = 1000000000000ULL; // 1 THz

std::uint32_t Saturate(std::uint64_t value) noexcept {
    return value > std::numeric_limits<std::uint32_t>::max()
               ? std::numeric_limits<std::uint32_t>::max()
               : static_cast<std::uint32_t>(value);
}

std::uint64_t Elapsed(std::uint32_t later, std::uint32_t earlier) noexcept {
    return static_cast<std::uint32_t>(later - earlier); // wraps modulo 2^32
}

// Bounded text builder: every field is formatted with a fixed type, and the
// line is emptied when it does not fit.
class Writer {
  public:
    explicit Writer(std::span<char> output) noexcept
        : output_(output), ok_(!output.empty()) {
        if (ok_)
            output_[0] = '\0';
    }
    void text(const char* value) noexcept {
        append("%s", value ? value : "none");
    }
    void field(const char* name, std::uint64_t value) noexcept {
        append(" %s=%llu", name, static_cast<unsigned long long>(value));
    }
    void signed_field(const char* name, std::int64_t value) noexcept {
        append(" %s=%lld", name, static_cast<long long>(value));
    }
    void hex(const char* name, std::uint32_t value) noexcept {
        append(" %s=0x%08lx", name, static_cast<unsigned long>(value));
    }
    void stat(const char* name, const Stat& value) noexcept {
        append(" %s=%lu/%lu/%lu", name, static_cast<unsigned long>(value.p50),
               static_cast<unsigned long>(value.p99),
               static_cast<unsigned long>(value.max));
    }
    void triple(const char* name, std::uint32_t a, std::uint32_t b,
                std::uint32_t c) noexcept {
        append(" %s=%lu/%lu/%lu", name, static_cast<unsigned long>(a),
               static_cast<unsigned long>(b), static_cast<unsigned long>(c));
    }
    void pair(const char* name, std::uint32_t a, std::uint32_t b) noexcept {
        append(" %s=%lu/%lu", name, static_cast<unsigned long>(a),
               static_cast<unsigned long>(b));
    }
    // P50/p99/max/count of one statistic.
    void quad(const char* name, const Stat& value) noexcept {
        append(" %s=%lu/%lu/%lu/%lu", name,
               static_cast<unsigned long>(value.p50),
               static_cast<unsigned long>(value.p99),
               static_cast<unsigned long>(value.max),
               static_cast<unsigned long>(value.count));
    }
    // " <prefix><index>=" then the caller's parts.
    void key(const char* prefix, unsigned index) noexcept {
        append(" %s%u=", prefix, index);
    }
    void raw(const char* value) noexcept { append("%s", value ? value : ""); }
    void indexed_hex(const char* prefix, unsigned index,
                     std::uint32_t value) noexcept {
        append(" %s%u=0x%08lx", prefix, index,
               static_cast<unsigned long>(value));
    }
    void number(std::uint64_t value) noexcept {
        append("%llu", static_cast<unsigned long long>(value));
    }
    [[nodiscard]] std::size_t used() const noexcept { return used_; }
    bool finish() noexcept {
        if (!ok_ && !output_.empty())
            output_[0] = '\0';
        return ok_;
    }

  private:
    template <class... Values>
    void append(const char* format, Values... values) noexcept {
        if (!ok_)
            return;
        const auto room = output_.size() - used_;
        const int length =
            std::snprintf(output_.data() + used_, room, format, values...);
        if (length < 0 || static_cast<std::size_t>(length) >= room) {
            ok_ = false;
            return;
        }
        used_ += static_cast<std::size_t>(length);
    }

    std::span<char> output_;
    std::size_t used_{};
    bool ok_{};
};

void Header(Writer& line, const char* event, const LineHeader& header) {
    line.text(event);
    line.field("device", header.device);
    line.field("block", header.block);
    line.text(" boundary=");
    line.text(header.boundary);
}

constexpr std::array<const char*, PhaseCount> PhaseNames{
    "capt", "lock",   "glyph",  "bb",    "mon",  "cap",
    "prep", "unwrap", "submit", "fence", "dxgi", "post"};

constexpr std::array<const char*, SiteCount> SiteNames{
    "h",   "hook", "mon",    "pace", "prep", "lat",   "ring",
    "ret", "str",  "unwrap", "rec",  "exec", "fence", "dxgi"};

constexpr std::array<const char*, static_cast<unsigned>(WaitKind::count)>
    WaitKindNames{"unknown",    "copyfence", "fenceours", "fenceother",
                  "fenceblock", "pacing",    "latency",   "sleep"};

constexpr std::array<const char*, DeviceSlots> MethodNames{
    "QueryInterface",
    "AddRef",
    "Release",
    "TestCooperativeLevel",
    "GetAvailableTextureMem",
    "EvictManagedResources",
    "GetDirect3D",
    "GetDeviceCaps",
    "GetDisplayMode",
    "GetCreationParameters",
    "SetCursorProperties",
    "SetCursorPosition",
    "ShowCursor",
    "CreateAdditionalSwapChain",
    "GetSwapChain",
    "GetNumberOfSwapChains",
    "Reset",
    "Present",
    "GetBackBuffer",
    "GetRasterStatus",
    "SetDialogBoxMode",
    "SetGammaRamp",
    "GetGammaRamp",
    "CreateTexture",
    "CreateVolumeTexture",
    "CreateCubeTexture",
    "CreateVertexBuffer",
    "CreateIndexBuffer",
    "CreateRenderTarget",
    "CreateDepthStencilSurface",
    "UpdateSurface",
    "UpdateTexture",
    "GetRenderTargetData",
    "GetFrontBufferData",
    "StretchRect",
    "ColorFill",
    "CreateOffscreenPlainSurface",
    "SetRenderTarget",
    "GetRenderTarget",
    "SetDepthStencilSurface",
    "GetDepthStencilSurface",
    "BeginScene",
    "EndScene",
    "Clear",
    "SetTransform",
    "GetTransform",
    "MultiplyTransform",
    "SetViewport",
    "GetViewport",
    "SetMaterial",
    "GetMaterial",
    "SetLight",
    "GetLight",
    "LightEnable",
    "GetLightEnable",
    "SetClipPlane",
    "GetClipPlane",
    "SetRenderState",
    "GetRenderState",
    "CreateStateBlock",
    "BeginStateBlock",
    "EndStateBlock",
    "SetClipStatus",
    "GetClipStatus",
    "GetTexture",
    "SetTexture",
    "GetTextureStageState",
    "SetTextureStageState",
    "GetSamplerState",
    "SetSamplerState",
    "ValidateDevice",
    "SetPaletteEntries",
    "GetPaletteEntries",
    "SetCurrentTexturePalette",
    "GetCurrentTexturePalette",
    "SetScissorRect",
    "GetScissorRect",
    "SetSoftwareVertexProcessing",
    "GetSoftwareVertexProcessing",
    "SetNPatchMode",
    "GetNPatchMode",
    "DrawPrimitive",
    "DrawIndexedPrimitive",
    "DrawPrimitiveUP",
    "DrawIndexedPrimitiveUP",
    "ProcessVertices",
    "CreateVertexDeclaration",
    "SetVertexDeclaration",
    "GetVertexDeclaration",
    "SetFVF",
    "GetFVF",
    "CreateVertexShader",
    "SetVertexShader",
    "GetVertexShader",
    "SetVertexShaderConstantF",
    "GetVertexShaderConstantF",
    "SetVertexShaderConstantI",
    "GetVertexShaderConstantI",
    "SetVertexShaderConstantB",
    "GetVertexShaderConstantB",
    "SetStreamSource",
    "GetStreamSource",
    "SetStreamSourceFreq",
    "GetStreamSourceFreq",
    "SetIndices",
    "GetIndices",
    "CreatePixelShader",
    "SetPixelShader",
    "GetPixelShader",
    "SetPixelShaderConstantF",
    "GetPixelShaderConstantF",
    "SetPixelShaderConstantI",
    "GetPixelShaderConstantI",
    "SetPixelShaderConstantB",
    "GetPixelShaderConstantB",
    "DrawRectPatch",
    "DrawTriPatch",
    "DeletePatch",
    "CreateQuery"};

void Put32(std::span<std::uint8_t, ThunkBytes> code, std::size_t at,
           std::uint32_t value) noexcept {
    for (std::size_t index = 0; index < 4; ++index)
        code[at + index] = static_cast<std::uint8_t>(value >> (8 * index));
}

// Stat of the first `count` values (sorted in place), nearest rank.
Stat Distribution(std::span<std::uint32_t> values) noexcept {
    Stat result;
    if (values.empty())
        return result;
    std::sort(values.begin(), values.end());
    const auto rank = [&](std::size_t percent) {
        return values[(values.size() * percent + 99) / 100 - 1];
    };
    result.count = static_cast<std::uint32_t>(values.size());
    result.p50 = rank(50);
    result.p99 = rank(99);
    result.max = values.back();
    return result;
}

} // namespace

std::uint32_t TicksToUs(std::int64_t ticks, std::int64_t frequency) noexcept {
    if (ticks < 0 || frequency <= 0 ||
        static_cast<std::uint64_t>(frequency) > MaxFrequency)
        return 0;
    return CountToUs(static_cast<std::uint64_t>(ticks),
                     static_cast<std::uint64_t>(frequency));
}

std::uint32_t CountToUs(std::uint64_t count, std::uint64_t rate) noexcept {
    if (rate == 0 || rate > MaxFrequency)
        return 0;
    const auto seconds = count / rate;
    if (seconds > std::numeric_limits<std::uint32_t>::max() / Micro)
        return std::numeric_limits<std::uint32_t>::max();
    return Saturate(seconds * Micro + (count % rate) * Micro / rate);
}

bool RatePerSecond(std::uint64_t count, std::int64_t qpc_ticks,
                   std::int64_t qpc_frequency, std::uint64_t& rate) noexcept {
    if (qpc_ticks <= 0 || qpc_frequency <= 0 ||
        static_cast<std::uint64_t>(qpc_frequency) > MaxFrequency)
        return false;
    auto ticks = static_cast<std::uint64_t>(qpc_ticks);
    const auto frequency = static_cast<std::uint64_t>(qpc_frequency);
    const auto whole = count / ticks;
    auto remainder = count % ticks;
    if (whole > std::numeric_limits<std::uint64_t>::max() / frequency)
        return false;
    // remainder < ticks: halve both until remainder * frequency fits.
    while (remainder > std::numeric_limits<std::uint64_t>::max() / frequency) {
        remainder >>= 1;
        ticks >>= 1;
    }
    if (ticks == 0)
        return false;
    rate = whole * frequency + remainder * frequency / ticks;
    return true;
}

bool GpuToQpc(std::uint64_t gpu, std::uint64_t calibration_gpu,
              std::int64_t calibration_qpc, std::uint64_t gpu_frequency,
              std::int64_t qpc_frequency, std::int64_t& qpc) noexcept {
    if (gpu_frequency == 0 || gpu_frequency > MaxFrequency ||
        qpc_frequency <= 0 ||
        static_cast<std::uint64_t>(qpc_frequency) > MaxFrequency)
        return false;
    const bool ahead = gpu >= calibration_gpu;
    const std::uint64_t distance =
        ahead ? gpu - calibration_gpu : calibration_gpu - gpu;
    const std::uint64_t seconds = distance / gpu_frequency;
    if (seconds > 3600)
        return false;
    const std::uint64_t remainder = distance % gpu_frequency;
    const auto frequency = static_cast<std::uint64_t>(qpc_frequency);
    if (remainder > std::numeric_limits<std::uint64_t>::max() / frequency)
        return false;
    const std::uint64_t converted =
        seconds * frequency + remainder * frequency / gpu_frequency;
    const auto signed_converted = static_cast<std::int64_t>(converted);
    qpc = ahead ? calibration_qpc + signed_converted
                : calibration_qpc - signed_converted;
    return true;
}

bool ScaledFloat(std::uint32_t bits, std::int64_t scale,
                 std::int64_t& output) noexcept {
    const bool negative_value = (bits >> 31) != 0;
    const unsigned exponent = (bits >> 23) & 0xFFU;
    if (exponent == 0xFFU)
        return false; // infinity or NaN
    if (exponent == 0 || scale == 0) {
        output = 0; // zero or denormal
        return true;
    }
    constexpr std::uint64_t Limit = 1ULL << 62;
    const bool negative_scale = scale < 0;
    const std::uint64_t magnitude =
        negative_scale ? static_cast<std::uint64_t>(-(scale + 1)) + 1
                       : static_cast<std::uint64_t>(scale);
    if (magnitude > (1ULL << 38))
        return false;
    const std::uint64_t mantissa = (bits & 0x7FFFFFU) | 0x800000U;
    const std::uint64_t product = mantissa * magnitude; // < 2^62
    const int shift = static_cast<int>(exponent) - 150;
    std::uint64_t result = 0;
    if (shift >= 0) {
        if (shift > 62 || product > (Limit >> shift))
            return false;
        result = product << shift;
    } else if (-shift < 64) {
        const int right = -shift;
        result = (product + (1ULL << (right - 1))) >> right;
    }
    if (result > Limit)
        return false;
    const auto value = static_cast<std::int64_t>(result);
    output = negative_value != negative_scale ? -value : value;
    return true;
}

const char* PhaseName(unsigned phase) noexcept {
    return phase < PhaseNames.size() ? PhaseNames[phase] : nullptr;
}

const char* SiteName(unsigned site) noexcept {
    return site < SiteNames.size() ? SiteNames[site] : nullptr;
}

const char* WaitKindName(WaitKind kind) noexcept {
    const auto index = static_cast<unsigned>(kind);
    return index < WaitKindNames.size() ? WaitKindNames[index] : nullptr;
}

const char* DeviceMethodName(unsigned slot) noexcept {
    return slot < MethodNames.size() ? MethodNames[slot] : nullptr;
}

FrameValues MakeValues(const FrameRaw& raw, const Clocks& clocks) noexcept {
    FrameValues values;
    const auto frequency = clocks.qpc_frequency;
    const auto& stamps = raw.qpc;
    const auto entry = stamps[static_cast<unsigned>(Stamp::entry)];
    const auto leave = stamps[static_cast<unsigned>(Stamp::exit)];
    const bool clocked = entry > 0 && leave >= entry;
    // A stamp that was not reached (or not after the previous one) leaves
    // its phase at 0; the next stamp reached measures from the last one.
    std::int64_t last = entry;
    for (unsigned index = 1; clocked && index < StampCount; ++index) {
        const auto stamp = stamps[index];
        if (stamp == 0 || stamp < last) {
            values.partial = true;
            continue;
        }
        values.phase_us[index - 1] = TicksToUs(stamp - last, frequency);
        last = stamp;
    }
    values.partial = values.partial || !clocked;
    if (clocked)
        values.p_us = TicksToUs(leave - entry, frequency);
    if (clocked && raw.previous_entry > 0 && entry >= raw.previous_entry) {
        values.interval_valid = true;
        values.interval_us = TicksToUs(entry - raw.previous_entry, frequency);
    }
    if (clocked && raw.previous_done > 0 && entry >= raw.previous_done) {
        values.h_valid = true;
        values.h_us = TicksToUs(entry - raw.previous_done, frequency);
    }
    if (raw.previous_exit > 0 && raw.previous_done >= raw.previous_exit) {
        values.own_valid = true;
        values.own_us =
            TicksToUs(raw.previous_done - raw.previous_exit, frequency);
    }
    if (raw.cycles_valid && clocks.tsc_hz != 0 && clocked &&
        raw.cycles_exit >= raw.cycles_entry) {
        values.cpu_valid = true;
        values.p_cpu_us =
            CountToUs(raw.cycles_exit - raw.cycles_entry, clocks.tsc_hz);
        if (values.h_valid && raw.cycles_previous_done != 0 &&
            raw.cycles_entry >= raw.cycles_previous_done) {
            values.h_cpu_valid = true;
            values.h_cpu_us = CountToUs(
                raw.cycles_entry - raw.cycles_previous_done, clocks.tsc_hz);
        }
    }
    if (raw.unwrap_cycles_valid && clocks.tsc_hz != 0) {
        values.unwrap_cpu_valid = true;
        values.unwrap_cpu_us = CountToUs(raw.unwrap_cycles, clocks.tsc_hz);
    }
    if (raw.dxgi_cycles_valid && clocks.tsc_hz != 0) {
        values.dxgi_cpu_valid = true;
        values.dxgi_cpu_us = CountToUs(raw.dxgi_cycles, clocks.tsc_hz);
    }
    std::int64_t begin = 0, end = 0;
    if (raw.gpu_valid && clocks.calibrated && raw.gpu_end >= raw.gpu_begin &&
        raw.execute_qpc > 0 &&
        GpuToQpc(raw.gpu_begin, clocks.calibration_gpu, clocks.calibration_qpc,
                 clocks.gpu_frequency, frequency, begin) &&
        GpuToQpc(raw.gpu_end, clocks.calibration_gpu, clocks.calibration_qpc,
                 clocks.gpu_frequency, frequency, end)) {
        values.gpu_valid = true;
        // Calibration error can put the GPU a few ticks before the CPU.
        values.gpu_tail_us = begin > raw.execute_qpc
                                 ? TicksToUs(begin - raw.execute_qpc, frequency)
                                 : 0;
        values.gpu_copy_us =
            CountToUs(raw.gpu_end - raw.gpu_begin, clocks.gpu_frequency);
        // Timestamps of an earlier frame of the flux ring were
        // read after its fence, long after it ended: no wake.
        values.gpu_wake_valid = !raw.gpu_deferred;
        const auto fence = stamps[static_cast<unsigned>(Stamp::fence)];
        values.gpu_wake_us = values.gpu_wake_valid && fence > end
                                 ? TicksToUs(fence - end, frequency)
                                 : 0;
    }
    values.pacing = raw.pacing;
    if (raw.pacing == Pacing::late && raw.pacing_remaining <= 0)
        values.pacing_late_us = TicksToUs(-raw.pacing_remaining, frequency);
    values.refresh_millihz = raw.refresh_millihz;
    values.cap_millihz = raw.cap_millihz;
    values.foreground_known = raw.foreground_known;
    values.foreground = raw.foreground;
    values.monitor_reread = raw.monitor_reread;
    values.sync_interval = raw.sync_interval;
    values.present_flags = raw.present_flags;
    values.steps_valid = raw.steps_valid;
    values.steps_h = raw.steps_h;
    values.steps_p = raw.steps_p;
    if (raw.step_age_valid && clocks.tsc_hz != 0) {
        values.step_age_valid = true;
        values.step_age_us = CountToUs(raw.step_age_tsc, clocks.tsc_hz);
    }
    values.submits_h = raw.submits_h;
    values.submits_p = raw.submits_p;
    values.submits_main = raw.submits_main;
    values.submit_us = CountToUs(raw.submit_ticks,
                                 frequency > 0 ? std::uint64_t(frequency) : 0);
    const auto us = [&](std::uint64_t ticks) {
        return CountToUs(ticks, frequency > 0 ? std::uint64_t(frequency) : 0);
    };
    values.waits_h = raw.waits_h;
    values.sleeps_h = raw.sleeps_h;
    values.wait_h_us = us(raw.wait_h_ticks);
    values.sleep_h_us = us(raw.sleep_h_ticks);
    values.wait_h_max_us = us(raw.wait_h_max_ticks);
    values.wait_p_us = us(raw.wait_p_ticks);
    // Sites of this Present and the flux presentation.
    for (unsigned site = 0; site < SiteCount; ++site)
        if ((raw.site_seen >> site) & 1U)
            values.site_us[site] = us(raw.site_ticks[site]);
    values.site_seen = raw.site_seen;
    values.flux = raw.flux;
    values.flux_skipped = raw.flux_skipped;
    values.gpu_deferred = raw.gpu_deferred;
    values.ring_blocked = raw.ring_blocked;
    values.latency_waited = raw.latency_waited;
    values.latency_timeout = raw.latency_timeout;
    values.failed = raw.failed;
    values.occluded = raw.occluded;
    return values;
}

void Block::add(unsigned series, std::uint32_t value) noexcept {
    auto& count = counts_[series];
    if (count < capacity)
        values_[series][count++] = value;
}

void Block::stat(unsigned series, Stat& output) noexcept {
    output = Distribution(std::span(values_[series]).first(counts_[series]));
}

bool Block::record(const FrameValues& frame) noexcept {
    if (full())
        return false;
    ++frames_;
    auto& s = summary_;
    s.partial += frame.partial ? 1U : 0U;
    s.failed += frame.failed ? 1U : 0U;
    s.occluded += frame.occluded ? 1U : 0U;
    s.refresh_millihz = frame.refresh_millihz;
    s.cap_millihz = frame.cap_millihz;
    s.sync_interval = frame.sync_interval;
    s.present_flags = frame.present_flags;
    if (frame.interval_valid) {
        add(interval, frame.interval_us);
        s.span_us += frame.interval_us;
        if (frame.refresh_millihz != 0) {
            // interval / period = interval_us * millihz / 10^9.
            const std::uint64_t scaled =
                std::uint64_t{frame.interval_us} * frame.refresh_millihz;
            s.over_1_5 += 2 * scaled > 3000000000ULL ? 1U : 0U;
            s.over_2 += scaled > 2000000000ULL ? 1U : 0U;
            s.under_0_8 += 10 * scaled < 8000000000ULL ? 1U : 0U;
        }
    }
    if (frame.h_valid) {
        add(h, frame.h_us);
        s.h_total_us += frame.h_us;
        if (frame.h_cpu_valid) {
            add(h_cpu, frame.h_cpu_us);
            add(h_blocked,
                frame.h_us > frame.h_cpu_us ? frame.h_us - frame.h_cpu_us : 0);
        }
    }
    add(p, frame.p_us);
    if (frame.cpu_valid)
        add(p_cpu, frame.p_cpu_us);
    if (frame.own_valid)
        add(own, frame.own_us);
    for (unsigned index = 0; index < PhaseCount; ++index)
        add(phases + index, frame.phase_us[index]);
    if (frame.unwrap_cpu_valid)
        add(unwrap_cpu, frame.unwrap_cpu_us);
    if (frame.dxgi_cpu_valid)
        add(dxgi_cpu, frame.dxgi_cpu_us);
    if (frame.gpu_valid) {
        add(gpu_tail, frame.gpu_tail_us);
        add(gpu_copy, frame.gpu_copy_us);
        if (frame.gpu_wake_valid)
            add(gpu_wake, frame.gpu_wake_us);
    }
    for (unsigned site = 0; site < SiteCount; ++site)
        if ((frame.site_seen >> site) & 1U)
            add(sites + site, frame.site_us[site]);
    s.flux += frame.flux ? 1U : 0U;
    s.flux_skipped += frame.flux_skipped ? 1U : 0U;
    s.gpu_deferred += frame.gpu_deferred ? 1U : 0U;
    s.ring_blocked += frame.ring_blocked ? 1U : 0U;
    s.latency_waited += frame.latency_waited ? 1U : 0U;
    s.latency_timeouts += frame.latency_timeout ? 1U : 0U;
    const auto action = static_cast<unsigned>(frame.pacing);
    if (action < s.pacing.size())
        ++s.pacing[action];
    if (frame.pacing == Pacing::late)
        add(pacing_late, frame.pacing_late_us);
    if (frame.foreground_known) {
        if (frame.foreground)
            ++s.foreground;
        else
            ++s.background;
        if (last_known_ && last_foreground_ != frame.foreground)
            ++s.focus_changes;
        last_known_ = true;
        last_foreground_ = frame.foreground;
    }
    s.monitor_rereads += frame.monitor_reread ? 1U : 0U;
    if (frame.steps_valid) {
        ++s.steps_frames;
        s.steps_h += frame.steps_h;
        s.steps_p += frame.steps_p;
    }
    if (frame.step_age_valid)
        add(step_age, frame.step_age_us);
    s.submits_h += frame.submits_h;
    s.submits_p += frame.submits_p;
    s.submits_main += frame.submits_main;
    s.submit_frames_h += frame.submits_h != 0 ? 1U : 0U;
    s.submit_max_frame =
        std::max(s.submit_max_frame, frame.submits_h + frame.submits_p);
    s.submit_us += frame.submit_us;
    s.waits_h += frame.waits_h;
    s.sleeps_h += frame.sleeps_h;
    s.wait_h_us += frame.wait_h_us;
    s.sleep_h_us += frame.sleep_h_us;
    s.wait_h_max_us = std::max(s.wait_h_max_us, frame.wait_h_max_us);
    s.wait_p_us += frame.wait_p_us;
    return true;
}

bool Block::flush(Summary& output) noexcept {
    if (frames_ == 0)
        return false;
    auto& s = summary_;
    s.frames = frames_;
    stat(interval, s.interval);
    stat(h, s.h);
    stat(h_cpu, s.h_cpu);
    stat(h_blocked, s.h_blocked);
    stat(p, s.p);
    stat(p_cpu, s.p_cpu);
    stat(own, s.own);
    stat(unwrap_cpu, s.unwrap_cpu);
    stat(dxgi_cpu, s.dxgi_cpu);
    stat(gpu_tail, s.gpu_tail);
    stat(gpu_copy, s.gpu_copy);
    stat(gpu_wake, s.gpu_wake);
    stat(pacing_late, s.pacing_late);
    stat(step_age, s.step_age);
    for (unsigned index = 0; index < PhaseCount; ++index)
        stat(phases + index, s.phase[index]);
    for (unsigned site = 0; site < SiteCount; ++site)
        stat(sites + site, s.site[site]);
    output = s;
    summary_ = {};
    counts_ = {};
    frames_ = 0;
    return true;
}

LockClass ClassifyLock(std::int32_t lock_count, std::uint32_t owning_thread,
                       std::uint32_t main_thread) noexcept {
    const auto bits = static_cast<std::uint32_t>(lock_count);
    LockClass result;
    result.held = (bits & 1U) == 0;
    result.waiters = result.held && (~bits >> 2) != 0;
    result.by_main =
        result.held && main_thread != 0 && owning_thread == main_thread;
    return result;
}

void AddLockSample(LockCounts& counts, bool readable, const LockClass& sample,
                   std::uint32_t owning_thread, bool main_in_present) noexcept {
    ++counts.samples;
    if (!readable) {
        ++counts.unreadable;
        return;
    }
    if (!sample.held) {
        ++counts.free;
        return;
    }
    if (sample.by_main) {
        ++counts.main;
        counts.main_in_present += main_in_present ? 1U : 0U;
        counts.main_waited += sample.waiters ? 1U : 0U;
        return;
    }
    ++counts.other;
    counts.other_waited += sample.waiters ? 1U : 0U;
    counts.other_main_in_present += main_in_present ? 1U : 0U;
    for (std::size_t index = 0; index < counts.owner.size(); ++index) {
        if (counts.owner[index] == 0)
            counts.owner[index] = owning_thread;
        if (counts.owner[index] == owning_thread) {
            ++counts.owner_held[index];
            counts.owner_waited[index] += sample.waiters ? 1U : 0U;
            return;
        }
    }
}

LockCounts LockDifference(const LockCounts& now,
                          const LockCounts& before) noexcept {
    LockCounts result;
    const auto minus = [](std::uint32_t later, std::uint32_t earlier) {
        return static_cast<std::uint32_t>(later - earlier);
    };
    result.samples = minus(now.samples, before.samples);
    result.unreadable = minus(now.unreadable, before.unreadable);
    result.free = minus(now.free, before.free);
    result.main = minus(now.main, before.main);
    result.main_in_present = minus(now.main_in_present, before.main_in_present);
    result.main_waited = minus(now.main_waited, before.main_waited);
    result.other = minus(now.other, before.other);
    result.other_waited = minus(now.other_waited, before.other_waited);
    result.other_main_in_present =
        minus(now.other_main_in_present, before.other_main_in_present);
    for (std::size_t index = 0; index < now.owner.size(); ++index) {
        result.owner[index] = now.owner[index];
        const bool same = before.owner[index] == now.owner[index];
        result.owner_held[index] =
            minus(now.owner_held[index], same ? before.owner_held[index] : 0);
        result.owner_waited[index] = minus(
            now.owner_waited[index], same ? before.owner_waited[index] : 0);
    }
    return result;
}

PhysicsSummary PhysicsDifference(const PhysicsCells& now,
                                 const PhysicsCells& before,
                                 const Summary& frames) noexcept {
    PhysicsSummary result;
    result.steps_frames = frames.steps_frames;
    result.steps_h = frames.steps_h;
    result.steps_p = frames.steps_p;
    result.step_age = frames.step_age;
    result.worker_thread = now.worker_thread;
    std::int64_t earlier = 0, later = 0;
    if (now.valid && before.valid) {
        result.cells_valid = true;
        result.acquisitions = static_cast<std::uint32_t>(
            Elapsed(now.lock_acquisitions, before.lock_acquisitions));
        result.integrator_entries = static_cast<std::uint32_t>(
            Elapsed(now.integrator_entries, before.integrator_entries));
        result.callbacks = now.callbacks - before.callbacks;
        if (ScaledFloat(now.lock_held_bits, 1000000, later) &&
            ScaledFloat(before.lock_held_bits, 1000000, earlier)) {
            result.held_valid = true;
            result.held_us = later - earlier;
        }
        if (ScaledFloat(now.delta_sum_bits, 1000000, later) &&
            ScaledFloat(before.delta_sum_bits, 1000000, earlier)) {
            result.delta_valid = true;
            result.delta_us = later - earlier;
        }
    }
    if (now.valid && ScaledFloat(now.cost_last_bits, 1000000, later) &&
        ScaledFloat(now.cost_mean_bits, 1000000, earlier)) {
        result.cost_valid = true;
        result.cost_last_e6 = later;
        result.cost_mean_e6 = earlier;
    }
    return result;
}

bool FormatTimeLine(const Summary& s, const LineHeader& header,
                    std::span<char> output) noexcept {
    Writer line(output);
    Header(line, "frame-profile", header);
    line.field("frames", s.frames);
    line.field("partial", s.partial);
    line.field("failed", s.failed);
    line.field("occluded", s.occluded);
    line.field("refresh_mhz", s.refresh_millihz);
    line.field("cap_mhz", s.cap_millihz);
    line.stat("iv", s.interval);
    line.field("ivn", s.interval.count);
    line.field("span_us", s.span_us);
    line.field("over15", s.over_1_5);
    line.field("over2", s.over_2);
    line.field("under08", s.under_0_8);
    line.stat("h", s.h);
    line.field("hn", s.h.count);
    line.stat("hcpu", s.h_cpu);
    line.stat("hblk", s.h_blocked);
    line.stat("p", s.p);
    line.stat("pcpu", s.p_cpu);
    line.stat("own", s.own);
    for (unsigned index = 0; index < PhaseCount; ++index)
        line.stat(PhaseName(index), s.phase[index]);
    line.stat("unwrap_cpu", s.unwrap_cpu);
    line.stat("dxgi_cpu", s.dxgi_cpu);
    line.field("blocks_left", header.blocks_left);
    return line.finish();
}

bool FormatGpuLine(const Summary& s, const LineHeader& header,
                   std::uint32_t gpu_status, std::span<char> output) noexcept {
    Writer line(output);
    Header(line, "frame-profile-gpu", header);
    line.field("frames", s.frames);
    line.field("gpu", s.gpu_tail.count);
    line.hex("gpu_status", gpu_status);
    line.stat("tail", s.gpu_tail);
    line.stat("copy", s.gpu_copy);
    line.stat("wake", s.gpu_wake);
    line.field("cap_none", s.pacing[static_cast<unsigned>(Pacing::none)]);
    line.field("cap_waited", s.pacing[static_cast<unsigned>(Pacing::waited)]);
    line.field("cap_late", s.pacing[static_cast<unsigned>(Pacing::late)]);
    line.field("cap_reanchored",
               s.pacing[static_cast<unsigned>(Pacing::reanchored)]);
    line.stat("late", s.pacing_late);
    line.field("fg", s.foreground);
    line.field("bg", s.background);
    line.field("focus_changes", s.focus_changes);
    line.field("monitor_rereads", s.monitor_rereads);
    line.field("sync", s.sync_interval);
    line.hex("flags", s.present_flags);
    line.field("submits_h", s.submits_h);
    line.field("submits_p", s.submits_p);
    line.field("submit_frames_h", s.submit_frames_h);
    line.field("submit_max", s.submit_max_frame);
    line.field("submits_main", s.submits_main);
    line.field("submit_us", s.submit_us);
    line.field("waits_h", s.waits_h);
    line.field("wait_h_us", s.wait_h_us);
    line.field("wait_h_max_us", s.wait_h_max_us);
    line.field("sleeps_h", s.sleeps_h);
    line.field("sleep_h_us", s.sleep_h_us);
    line.field("wait_p_us", s.wait_p_us);
    return line.finish();
}

bool FormatPhysicsLine(const PhysicsSummary& s, const LineHeader& header,
                       std::span<char> output) noexcept {
    Writer line(output);
    Header(line, "frame-profile-physics", header);
    line.field("steps_frames", s.steps_frames);
    line.field("steps_h", s.steps_h);
    line.field("steps_p", s.steps_p);
    line.stat("step_age", s.step_age);
    line.field("step_age_n", s.step_age.count);
    line.field("lock", s.lock_armed ? 1U : 0U);
    line.field("lock_samples", s.lock.samples);
    line.field("lock_unreadable", s.lock.unreadable);
    line.field("lock_free", s.lock.free);
    line.field("lock_main", s.lock.main);
    line.field("lock_main_p", s.lock.main_in_present);
    line.field("lock_main_waited", s.lock.main_waited);
    line.field("lock_other", s.lock.other);
    line.field("lock_other_waited", s.lock.other_waited);
    line.field("lock_other_main_p", s.lock.other_main_in_present);
    line.triple("lock_owner1", s.lock.owner[0], s.lock.owner_held[0],
                s.lock.owner_waited[0]);
    line.triple("lock_owner2", s.lock.owner[1], s.lock.owner_held[1],
                s.lock.owner_waited[1]);
    line.field("worker_tid", s.worker_thread);
    line.field("cells", s.cells_valid ? 1U : 0U);
    line.field("acq", s.acquisitions);
    line.field("integ", s.integrator_entries);
    line.field("callbacks", s.callbacks);
    line.signed_field("held_us", s.held_valid ? s.held_us : -1);
    line.signed_field("sim_us", s.delta_valid ? s.delta_us : -1);
    line.signed_field("cost_last_e6", s.cost_valid ? s.cost_last_e6 : -1);
    line.signed_field("cost_mean_e6", s.cost_valid ? s.cost_mean_e6 : -1);
    return line.finish();
}

bool FormatPresentLine(const Summary& s, const LineHeader& header,
                       std::span<char> output) noexcept {
    Writer line(output);
    Header(line, "frame-profile-present", header);
    line.field("frames", s.frames);
    line.field("flux", s.flux);
    line.field("skipped", s.flux_skipped);
    line.field("gpu_deferred", s.gpu_deferred);
    line.field("ring_blocked", s.ring_blocked);
    line.field("lat_waited", s.latency_waited);
    line.field("lat_timeouts", s.latency_timeouts);
    // Site h is H, already in the time line.
    for (unsigned site = 1; site < SiteCount; ++site)
        line.quad(SiteName(site), s.site[site]);
    return line.finish();
}

// --- Waits by site, caller and object ------------------------------

int WaitTable::add(unsigned site, unsigned module, std::uint32_t handle,
                   WaitKind kind, bool multiple, std::uint64_t ticks,
                   bool* inserted) noexcept {
    if (inserted)
        *inserted = false;
    if (site >= SiteCount)
        site = 0;
    if (module >= ModuleSlots)
        module = 0;
    const auto account = [ticks](WaitCell& cell) {
        ++cell.count;
        cell.ticks += ticks;
        cell.max_ticks = std::max(cell.max_ticks, ticks);
    };
    account(cells_[site][module]);
    for (std::uint32_t index = 0; index < object_count_; ++index) {
        auto& object = objects_[index];
        if (object.handle == handle && object.kind == kind &&
            object.site == site && object.module == module) {
            account(object.totals);
            return static_cast<int>(index);
        }
    }
    if (object_count_ == object_slots) {
        ++overflow_;
        overflow_ticks_ += ticks;
        return -1;
    }
    const auto index = object_count_++;
    auto& object = objects_[index];
    object.handle = handle;
    object.kind = kind;
    object.site = static_cast<std::uint8_t>(site);
    object.module = static_cast<std::uint8_t>(module);
    object.multiple = multiple;
    object.totals = {};
    account(object.totals);
    if (inserted)
        *inserted = true;
    return static_cast<int>(index);
}

void WaitTable::clear() noexcept {
    cells_ = {};
    objects_ = {};
    object_count_ = overflow_ = 0;
    overflow_ticks_ = 0;
}

std::size_t
WaitTable::top_objects(std::span<std::uint8_t> output) const noexcept {
    std::array<std::uint8_t, object_slots> order{};
    for (std::uint32_t index = 0; index < object_count_; ++index)
        order[index] = static_cast<std::uint8_t>(index);
    const auto used = std::span(order).first(object_count_);
    std::stable_sort(
        used.begin(), used.end(), [this](std::uint8_t a, std::uint8_t b) {
            return objects_[a].totals.ticks > objects_[b].totals.ticks;
        });
    const auto shown = std::min<std::size_t>(used.size(), output.size());
    std::copy_n(used.begin(), shown, output.begin());
    return shown;
}

namespace {

const char* ModuleText(std::span<const ModuleName, ModuleSlots> modules,
                       unsigned module) noexcept {
    if (module >= ModuleSlots || modules[module][0] == '\0')
        return "other";
    return modules[module].data();
}

} // namespace

bool FormatWaitLine(const WaitTable& table,
                    std::span<const ModuleName, ModuleSlots> modules,
                    std::int64_t qpc_frequency, const LineHeader& header,
                    std::span<char> output) noexcept {
    const auto rate = qpc_frequency > 0 ? std::uint64_t(qpc_frequency) : 0;
    struct Entry {
        std::uint8_t site{}, module{};
        std::uint64_t ticks{};
    };
    std::array<Entry, SiteCount * ModuleSlots> entries{};
    std::size_t used = 0;
    std::uint64_t total = 0;
    std::uint32_t waits = 0;
    for (unsigned site = 0; site < SiteCount; ++site)
        for (unsigned module = 0; module < ModuleSlots; ++module) {
            const auto& cell = table.cell(site, module);
            if (cell.count == 0)
                continue;
            entries[used++] = {static_cast<std::uint8_t>(site),
                               static_cast<std::uint8_t>(module), cell.ticks};
            total += cell.ticks;
            waits += cell.count;
        }
    const auto all = std::span(entries).first(used);
    std::stable_sort(
        all.begin(), all.end(),
        [](const Entry& a, const Entry& b) { return a.ticks > b.ticks; });
    const auto shown = std::min(used, WaitCellsShown);
    std::uint64_t rest = 0;
    for (std::size_t index = shown; index < used; ++index)
        rest += all[index].ticks;
    Writer line(output);
    Header(line, "frame-profile-waits", header);
    line.field("waits", waits);
    line.field("wait_us", CountToUs(total, rate));
    line.field("cells", used);
    line.field("shown", shown);
    line.field("rest_us", CountToUs(rest, rate));
    for (std::size_t index = 0; index < shown; ++index) {
        const auto& entry = all[index];
        const auto& cell = table.cell(entry.site, entry.module);
        line.raw(" ");
        line.raw(SiteName(entry.site));
        line.raw(".");
        line.raw(ModuleText(modules, entry.module));
        line.raw("=");
        line.number(cell.count);
        line.raw("/");
        line.number(CountToUs(cell.ticks, rate));
        line.raw("/");
        line.number(CountToUs(cell.max_ticks, rate));
    }
    return line.finish();
}

bool FormatWaitObjectLine(const WaitTable& table,
                          std::span<const ModuleName, ModuleSlots> modules,
                          std::span<const ObjectTypeName> types,
                          std::span<const std::uint8_t> shown,
                          std::int64_t qpc_frequency, const LineHeader& header,
                          std::span<char> output) noexcept {
    const auto rate = qpc_frequency > 0 ? std::uint64_t(qpc_frequency) : 0;
    const auto objects = table.objects();
    Writer line(output);
    Header(line, "frame-profile-wait-objects", header);
    line.field("objects", objects.size());
    line.field("overflow", table.object_overflow());
    line.field("overflow_us", CountToUs(table.overflow_ticks(), rate));
    const auto count = std::min(shown.size(), WaitObjectsShown);
    for (std::size_t index = 0; index < count; ++index) {
        if (shown[index] >= objects.size())
            continue;
        const auto& object = objects[shown[index]];
        const bool typed = index < types.size() && types[index][0] != '\0';
        line.key("o", static_cast<unsigned>(index + 1));
        line.raw(WaitKindName(object.kind));
        line.raw(object.multiple ? "+" : "");
        line.raw("/");
        line.raw(typed ? types[index].data() : "?");
        line.raw("/");
        line.raw(SiteName(object.site));
        line.raw("/");
        line.raw(ModuleText(modules, object.module));
        line.raw("/");
        line.number(object.totals.count);
        line.raw("/");
        line.number(CountToUs(object.totals.ticks, rate));
        line.raw("/");
        line.number(CountToUs(object.totals.max_ticks, rate));
        line.indexed_hex("h", static_cast<unsigned>(index + 1), object.handle);
    }
    return line.finish();
}

void CensusBlock::start(const CensusSnapshot& baseline) noexcept {
    last_ = baseline;
    result_ = {};
    frames_ = 0;
    active_ = true;
}

void CensusBlock::frame(const CensusSnapshot& now) noexcept {
    if (!active_)
        return;
    std::array<std::uint32_t, series_count> sums{};
    for (unsigned slot = 0; slot < DeviceSlots; ++slot) {
        const auto game =
            static_cast<std::uint32_t>(now.game[slot] - last_.game[slot]);
        const auto other =
            static_cast<std::uint32_t>(now.other[slot] - last_.other[slot]);
        result_.game_total[slot] += game;
        result_.game_max[slot] = std::max(result_.game_max[slot], game);
        result_.other_total[slot] += other;
        sums[calls] += game;
        sums[other_calls] += other;
        if (slot >= 81 && slot <= 84)
            sums[draws] += game;
        if (slot == 57 || slot == 67 || slot == 69)
            sums[states] += game;
        if (slot == 94 || slot == 96 || slot == 98 || slot == 109 ||
            slot == 111 || slot == 113)
            sums[constants] += game;
        if (slot == 65)
            sums[textures] += game;
        if (slot == 87 || slot == 89 || slot == 100 || slot == 102 ||
            slot == 104)
            sums[streams] += game;
        if (slot == 92 || slot == 107)
            sums[shaders] += game;
    }
    last_ = now;
    if (frames_ < values_[0].size()) {
        for (unsigned series = 0; series < series_count; ++series)
            values_[series][frames_] = sums[series];
        ++frames_;
    }
}

bool CensusBlock::finish(Result& output) noexcept {
    if (!active_)
        return false;
    active_ = false;
    if (frames_ == 0)
        return false;
    const auto distribution = [&](unsigned series) {
        return Distribution(std::span(values_[series]).first(frames_));
    };
    result_.frames = frames_;
    result_.calls = distribution(calls);
    result_.draws = distribution(draws);
    result_.states = distribution(states);
    result_.constants = distribution(constants);
    result_.textures = distribution(textures);
    result_.streams = distribution(streams);
    result_.shaders = distribution(shaders);
    result_.other_calls = distribution(other_calls);
    output = result_;
    return true;
}

std::size_t FormatCensus(const CensusBlock::Result& result,
                         const LineHeader& header,
                         std::span<const bool, DeviceSlots> counted,
                         std::span<CensusLine> lines) noexcept {
    std::size_t written = 0;
    // Each line keeps room for one more entry (the longest name is 27
    // characters, two 10-digit numbers and three separators).
    constexpr std::size_t Margin = 64;
    for (const bool game : {true, false}) {
        unsigned slot = 0;
        unsigned part = 1;
        do {
            if (written == lines.size())
                return 0;
            Writer line(lines[written]);
            line.text(game ? "frame-census" : "frame-census-other");
            line.field("device", header.device);
            line.field("block", header.block);
            line.field("part", part);
            if (game && part == 1) {
                line.field("frames", result.frames);
                line.stat("calls", result.calls);
                line.stat("draws", result.draws);
                line.stat("states", result.states);
                line.stat("consts", result.constants);
                line.stat("textures", result.textures);
                line.stat("streams", result.streams);
                line.stat("shaders", result.shaders);
                line.stat("other_calls", result.other_calls);
            }
            line.text(" :");
            for (; slot < DeviceSlots; ++slot) {
                if (line.used() + Margin >= CensusLineBytes)
                    break;
                const auto total =
                    game ? result.game_total[slot] : result.other_total[slot];
                if (!counted[slot] || total == 0)
                    continue;
                if (game)
                    line.pair(DeviceMethodName(slot), total,
                              result.game_max[slot]);
                else
                    line.field(DeviceMethodName(slot), total);
            }
            if (!line.finish())
                return 0;
            ++written;
            ++part;
        } while (slot < DeviceSlots);
    }
    return written;
}

void BuildThunk(std::span<std::uint8_t, ThunkBytes> code,
                const ThunkTargets& targets) noexcept {
    std::fill(code.begin(), code.end(), std::uint8_t{0xCC});
    // 0x00 cmp byte ptr [flag],0
    code[0x00] = 0x80;
    code[0x01] = 0x3D;
    Put32(code, 0x02, targets.flag);
    code[0x06] = 0x00;
    // 0x07 jne 0x0F (count)
    code[0x07] = 0x75;
    code[0x08] = 0x06;
    // 0x09 jmp dword ptr [trampoline]
    code[0x09] = 0xFF;
    code[0x0A] = 0x25;
    Put32(code, 0x0B, targets.trampoline);
    // 0x0F count: cmp dword ptr [esp],begin
    code[0x0F] = 0x81;
    code[0x10] = 0x3C;
    code[0x11] = 0x24;
    Put32(code, 0x12, targets.game_begin);
    // 0x16 jb 0x2E (other)
    code[0x16] = 0x72;
    code[0x17] = 0x16;
    // 0x18 cmp dword ptr [esp],end
    code[0x18] = 0x81;
    code[0x19] = 0x3C;
    code[0x1A] = 0x24;
    Put32(code, 0x1B, targets.game_end);
    // 0x1F jae 0x2E (other)
    code[0x1F] = 0x73;
    code[0x20] = 0x0D;
    // 0x21 lock inc dword ptr [game]
    code[0x21] = 0xF0;
    code[0x22] = 0xFF;
    code[0x23] = 0x05;
    Put32(code, 0x24, targets.game_counter);
    // 0x28 jmp dword ptr [trampoline]
    code[0x28] = 0xFF;
    code[0x29] = 0x25;
    Put32(code, 0x2A, targets.trampoline);
    // 0x2E other: lock inc dword ptr [other]
    code[0x2E] = 0xF0;
    code[0x2F] = 0xFF;
    code[0x30] = 0x05;
    Put32(code, 0x31, targets.other_counter);
    // 0x35 jmp dword ptr [trampoline]
    code[0x35] = 0xFF;
    code[0x36] = 0x25;
    Put32(code, 0x37, targets.trampoline);
}

// --- Scope of the D3D9 work ---------------------------------

namespace {

constexpr std::array<std::uint32_t, 64> ShaRounds{
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

std::uint32_t Rotate(std::uint32_t value, unsigned count) noexcept {
    return (value >> count) | (value << (32 - count));
}

void ShaBlock(std::array<std::uint32_t, 8>& state,
              const std::uint8_t* block) noexcept {
    std::array<std::uint32_t, 64> w{};
    for (unsigned i = 0; i < 16; ++i)
        w[i] = (std::uint32_t{block[4 * i]} << 24) |
               (std::uint32_t{block[4 * i + 1]} << 16) |
               (std::uint32_t{block[4 * i + 2]} << 8) |
               std::uint32_t{block[4 * i + 3]};
    for (unsigned i = 16; i < 64; ++i) {
        const auto s0 =
            Rotate(w[i - 15], 7) ^ Rotate(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const auto s1 =
            Rotate(w[i - 2], 17) ^ Rotate(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    auto v = state;
    for (unsigned i = 0; i < 64; ++i) {
        const auto s1 = Rotate(v[4], 6) ^ Rotate(v[4], 11) ^ Rotate(v[4], 25);
        const auto choice = (v[4] & v[5]) ^ (~v[4] & v[6]);
        const auto t1 = v[7] + s1 + choice + ShaRounds[i] + w[i];
        const auto s0 = Rotate(v[0], 2) ^ Rotate(v[0], 13) ^ Rotate(v[0], 22);
        const auto majority = (v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]);
        const auto t2 = s0 + majority;
        v[7] = v[6];
        v[6] = v[5];
        v[5] = v[4];
        v[4] = v[3] + t1;
        v[3] = v[2];
        v[2] = v[1];
        v[1] = v[0];
        v[0] = t1 + t2;
    }
    for (unsigned i = 0; i < 8; ++i)
        state[i] += v[i];
}

} // namespace

Digest Sha256(std::span<const std::uint8_t> data) noexcept {
    std::array<std::uint32_t, 8> state{0x6a09e667, 0xbb67ae85, 0x3c6ef372,
                                       0xa54ff53a, 0x510e527f, 0x9b05688c,
                                       0x1f83d9ab, 0x5be0cd19};
    std::size_t offset = 0;
    for (; offset + 64 <= data.size(); offset += 64)
        ShaBlock(state, data.data() + offset);
    std::array<std::uint8_t, 128> tail{};
    const std::size_t rest = data.size() - offset;
    std::copy(data.begin() + static_cast<std::ptrdiff_t>(offset), data.end(),
              tail.begin());
    tail[rest] = 0x80;
    const std::size_t blocks = rest + 1 + 8 <= 64 ? 1 : 2;
    const std::uint64_t bits = static_cast<std::uint64_t>(data.size()) * 8;
    for (unsigned i = 0; i < 8; ++i)
        tail[blocks * 64 - 1 - i] = static_cast<std::uint8_t>(bits >> (8 * i));
    for (std::size_t block = 0; block < blocks; ++block)
        ShaBlock(state, tail.data() + 64 * block);
    Digest digest{};
    for (unsigned i = 0; i < 8; ++i)
        for (unsigned j = 0; j < 4; ++j)
            digest[4 * i + j] =
                static_cast<std::uint8_t>(state[i] >> (24 - 8 * j));
    return digest;
}

std::size_t ShaderTokens(std::span<const std::uint32_t> code) noexcept {
    if (code.empty())
        return 0;
    const std::uint32_t version = code[0];
    if ((version >> 16) != 0xFFFE && (version >> 16) != 0xFFFF)
        return 0;
    const bool lengths = ((version >> 8) & 0xFF) >= 2;
    std::size_t at = 1;
    while (at < code.size()) {
        const std::uint32_t token = code[at];
        if (token == 0x0000FFFF)
            return at + 1;
        if ((token & 0xFFFF) == 0xFFFE) {
            at += 1 + ((token >> 16) & 0x7FFF);
            continue;
        }
        at += 1 + (lengths ? ((token >> 24) & 0x0F) : 0);
    }
    return 0;
}

bool DistinctStates::add(std::uint8_t kind, std::uint16_t key,
                         std::uint32_t value) noexcept {
    const std::uint64_t packed =
        (1ULL << 63) | (static_cast<std::uint64_t>(kind) << 48) |
        (static_cast<std::uint64_t>(key) << 32) | value;
    std::size_t slot =
        static_cast<std::size_t>((packed * 0x9E3779B97F4A7C15ULL) >> 51) &
        (buckets - 1);
    for (std::size_t probe = 0; probe < buckets; ++probe) {
        auto& cell = table_[slot];
        if (cell == packed)
            return false;
        if (cell == 0) {
            if (count_ == capacity) {
                ++overflow_;
                return false;
            }
            cell = packed;
            order_[count_++] = {kind, key, value};
            return true;
        }
        slot = (slot + 1) & (buckets - 1);
    }
    ++overflow_;
    return false;
}

bool FormatStates(const DistinctStates& states, std::size_t first,
                  const LineHeader& header, std::span<char> output,
                  std::size_t& next) noexcept {
    next = first;
    Writer line(output);
    Header(line, "d3d9-scope-states", header);
    line.field("total", states.count());
    line.field("overflow", states.overflow());
    line.field("from", first);
    if (!line.finish())
        return false;
    const std::size_t used = std::strlen(output.data());
    // Room for " shown=NNNN", " rs=" and " ss=" and the terminator.
    if (output.size() < used + 32)
        return false;
    const std::size_t budget = output.size() - used - 32;
    std::array<char, LineBytes> render{}, sampler{};
    std::size_t render_used = 0, sampler_used = 0;
    std::size_t index = first;
    for (; index < states.count(); ++index) {
        const auto entry = states.at(index);
        std::array<char, 32> item{};
        const int size =
            entry.kind == 0
                ? std::snprintf(item.data(), item.size(), "%s%u:%lx",
                                render_used ? "," : "",
                                static_cast<unsigned>(entry.key),
                                static_cast<unsigned long>(entry.value))
                : std::snprintf(item.data(), item.size(), "%s%u.%u:%lx",
                                sampler_used ? "," : "",
                                static_cast<unsigned>(entry.key >> 8),
                                static_cast<unsigned>(entry.key & 0xFF),
                                static_cast<unsigned long>(entry.value));
        if (size <= 0)
            break;
        const auto length = static_cast<std::size_t>(size);
        if (render_used + sampler_used + length > budget ||
            render_used + length >= render.size() ||
            sampler_used + length >= sampler.size())
            break;
        auto& target = entry.kind == 0 ? render : sampler;
        auto& target_used = entry.kind == 0 ? render_used : sampler_used;
        std::memcpy(target.data() + target_used, item.data(), length + 1);
        target_used += length;
    }
    next = index;
    Writer tail(output.subspan(used));
    tail.field("shown", index - first);
    tail.raw(" rs=");
    tail.raw(render_used ? render.data() : "-");
    tail.raw(" ss=");
    tail.raw(sampler_used ? sampler.data() : "-");
    return tail.finish();
}

const char* ResourceKindName(unsigned kind) noexcept {
    constexpr std::array<const char*, ResourceKinds> names{"vb", "ib", "tex",
                                                           "surf", "cube"};
    return kind < ResourceKinds ? names[kind] : nullptr;
}

void CountLockFlags(LockCounters& counters, std::uint32_t flags,
                    bool failed) noexcept {
    constexpr std::uint32_t ReadOnly = 0x10, NoSysLock = 0x800;
    constexpr std::uint32_t NoOverwrite = 0x1000, Discard = 0x2000;
    constexpr std::uint32_t DoNotWait = 0x4000;
    ++counters.calls;
    counters.readonly += (flags & ReadOnly) ? 1U : 0U;
    counters.nosyslock += (flags & NoSysLock) ? 1U : 0U;
    counters.nooverwrite += (flags & NoOverwrite) ? 1U : 0U;
    counters.discard += (flags & Discard) ? 1U : 0U;
    counters.donotwait += (flags & DoNotWait) ? 1U : 0U;
    counters.other_flags +=
        (flags & ~(ReadOnly | NoSysLock | NoOverwrite | Discard | DoNotWait))
            ? 1U
            : 0U;
    counters.failed += failed ? 1U : 0U;
}

bool FormatLocks(std::span<const LockCounters, ResourceKinds> counters,
                 std::uint32_t frames, const LineHeader& header,
                 std::span<char> output) noexcept {
    Writer line(output);
    Header(line, "d3d9-scope-locks", header);
    line.field("frames", frames);
    for (unsigned kind = 0; kind < ResourceKinds; ++kind) {
        const auto& c = counters[kind];
        line.raw(" ");
        line.raw(ResourceKindName(kind));
        line.raw("=");
        const std::array<std::uint32_t, 10> values{
            c.calls,     c.discard,      c.nooverwrite, c.readonly,
            c.donotwait, c.nosyslock,    c.other_flags, c.failed,
            c.unlocks,   c.other_callers};
        for (std::size_t index = 0; index < values.size(); ++index) {
            if (index)
                line.raw("/");
            line.number(values[index]);
        }
    }
    return line.finish();
}

bool FormatQueries(const QueryCounters& counters, std::uint32_t frames,
                   bool hooked, const LineHeader& header,
                   std::span<char> output) noexcept {
    Writer line(output);
    Header(line, "d3d9-scope-queries", header);
    line.field("frames", frames);
    line.raw(hooked ? " hooks=getdata" : " hooks=none");
    std::uint64_t total = 0;
    for (const auto count : counters.created)
        total += count;
    line.field("created", total);
    line.raw(" types=");
    bool first = true;
    for (unsigned type = 0; type <= QueryTypes; ++type) {
        if (counters.created[type] == 0)
            continue;
        if (!first)
            line.raw(",");
        first = false;
        if (type == QueryTypes)
            line.raw("other");
        else
            line.number(type);
        line.raw(":");
        line.number(counters.created[type]);
    }
    if (first)
        line.raw("-");
    line.field("created_other", counters.created_other);
    line.field("checks", counters.checks);
    line.field("failed", counters.failed);
    line.field("unhooked", counters.unhooked);
    line.field("issue", counters.issue);
    line.field("getdata", counters.getdata);
    line.field("false", counters.getdata_false);
    line.field("flush", counters.getdata_flush);
    line.field("getdata_failed", counters.getdata_failed);
    line.field("other_callers", counters.other_callers);
    return line.finish();
}

std::uint32_t FirstInRanges(std::span<const std::uint32_t> stack,
                            std::span<const AddressRange> ranges) noexcept {
    for (const auto word : stack)
        for (const auto& range : ranges)
            if (word >= range.begin && word < range.end)
                return word;
    return 0;
}

void CallerTable::add(std::uint32_t caller, unsigned module, WaitKind kind,
                      std::uint64_t wait_ticks) noexcept {
    ++waits;
    ticks += wait_ticks;
    if (caller == 0) {
        ++unattributed;
        unattributed_ticks += wait_ticks;
        return;
    }
    const auto slot =
        static_cast<std::uint8_t>(module < ModuleSlots ? module : 0);
    for (std::uint32_t index = 0; index < count_; ++index) {
        auto& cell = cells_[index];
        if (cell.caller == caller && cell.module == slot && cell.kind == kind) {
            ++cell.count;
            cell.ticks += wait_ticks;
            cell.max_ticks = std::max(cell.max_ticks, wait_ticks);
            return;
        }
    }
    if (count_ == slots) {
        ++overflow;
        overflow_ticks += wait_ticks;
        return;
    }
    cells_[count_++] = {caller, slot, kind, 1, wait_ticks, wait_ticks};
}

void CallerTable::clear() noexcept { *this = CallerTable{}; }

bool FormatCallers(const CallerTable& table,
                   std::span<const ModuleName, ModuleSlots> modules,
                   std::int64_t qpc_frequency, const LineHeader& header,
                   std::span<char> output) noexcept {
    const auto rate = qpc_frequency > 0 ? std::uint64_t(qpc_frequency) : 0;
    std::array<std::uint8_t, CallerTable::slots> order{};
    const auto cells = table.cells();
    for (std::size_t index = 0; index < cells.size(); ++index)
        order[index] = static_cast<std::uint8_t>(index);
    const auto shown = std::span(order).first(cells.size());
    std::stable_sort(shown.begin(), shown.end(),
                     [&](std::uint8_t a, std::uint8_t b) {
                         return cells[a].ticks > cells[b].ticks;
                     });
    Writer line(output);
    Header(line, "frame-profile-wait-callers", header);
    line.field("waits", table.waits);
    line.field("wait_us", CountToUs(table.ticks, rate));
    line.field("attributed_us",
               CountToUs(table.ticks - table.unattributed_ticks, rate));
    line.field("unattributed", table.unattributed);
    line.field("unattributed_us", CountToUs(table.unattributed_ticks, rate));
    line.field("overflow", table.overflow);
    line.field("overflow_us", CountToUs(table.overflow_ticks, rate));
    line.field("cells", cells.size());
    for (std::size_t index = 0; index < shown.size(); ++index) {
        const auto& cell = cells[shown[index]];
        line.indexed_hex("c", static_cast<unsigned>(index), cell.caller);
        line.raw("/");
        line.raw(ModuleText(modules, cell.module));
        line.raw("/");
        line.raw(WaitKindName(cell.kind));
        line.raw("/");
        line.number(cell.count);
        line.raw("/");
        line.number(CountToUs(cell.ticks, rate));
        line.raw("/");
        line.number(CountToUs(cell.max_ticks, rate));
    }
    return line.finish();
}

// --- Complementary measures --------------------------------

void DrawBlock::record(std::uint32_t draws) noexcept {
    if (count_ < capacity)
        values_[count_++] = draws;
    total_ += draws;
}

bool DrawBlock::flush(Result& output) noexcept {
    if (count_ == 0)
        return false;
    output = {};
    output.per_frame = Distribution(std::span(values_).first(count_));
    output.total = total_;
    count_ = 0;
    total_ = 0;
    return true;
}

bool FormatDrawLine(const DrawBlock::Result& result, const LineHeader& header,
                    std::span<char> output) noexcept {
    Writer line(output);
    Header(line, "frame-profile-draws", header);
    line.field("frames", result.per_frame.count);
    line.field("total", result.total);
    line.stat("draws", result.per_frame);
    return line.finish();
}

void KeyCounts::add(std::uint64_t key, std::uint32_t count) noexcept {
    std::size_t slot =
        static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ULL) >> 54) &
        (buckets - 1);
    for (std::size_t probe = 0; probe < buckets; ++probe) {
        const auto cell = slots_[slot];
        if (cell == 0)
            break;
        if (entries_[cell - 1U].key == key) {
            entries_[cell - 1U].count += count;
            return;
        }
        slot = (slot + 1) & (buckets - 1);
    }
    // `slot` is empty here: the table holds at most half its buckets.
    if (count_ == capacity) {
        ++overflow_;
        return;
    }
    entries_[count_] = {key, count};
    slots_[slot] = static_cast<std::uint16_t>(++count_);
}

void KeyCounts::clear() noexcept {
    slots_ = {};
    count_ = 0;
    overflow_ = 0;
}

void ConstantCounters::clear() noexcept {
    calls = {};
    max_end = {};
    registers = {};
    other_callers = 0;
    ranges.clear();
}

std::uint64_t ConstantKey(unsigned kind, std::uint32_t start,
                          std::uint32_t count) noexcept {
    constexpr std::uint32_t Max = 0xFFFFF;
    return (static_cast<std::uint64_t>(kind & 0xFF) << 40) |
           (static_cast<std::uint64_t>(std::min(start, Max)) << 20) |
           std::min(count, Max);
}

void CountConstants(ConstantCounters& counters, unsigned kind,
                    std::uint32_t start, std::uint32_t count) noexcept {
    if (kind > 1)
        return;
    ++counters.calls[kind];
    counters.registers[kind] += count;
    const std::uint64_t end = std::uint64_t{start} + count;
    counters.max_end[kind] = std::max(counters.max_end[kind], Saturate(end));
    counters.ranges.add(ConstantKey(kind, start, count));
}

bool FormatConstants(const ConstantCounters& counters, std::uint32_t frames,
                     const LineHeader& header,
                     std::span<char> output) noexcept {
    Writer line(output);
    Header(line, "d3d9-census-constants", header);
    line.field("frames", frames);
    line.triple("vs", counters.calls[0], Saturate(counters.registers[0]),
                counters.max_end[0]);
    line.triple("ps", counters.calls[1], Saturate(counters.registers[1]),
                counters.max_end[1]);
    line.field("other_callers", counters.other_callers);
    const auto ranges = counters.ranges.entries();
    line.field("distinct", ranges.size());
    line.field("overflow", counters.ranges.overflow());
    if (!line.finish())
        return false;
    // The ranges by decreasing calls, as many as fit.
    std::array<std::uint16_t, KeyCounts::capacity> order{};
    for (std::size_t index = 0; index < ranges.size(); ++index)
        order[index] = static_cast<std::uint16_t>(index);
    const auto sorted = std::span(order).first(ranges.size());
    std::stable_sort(sorted.begin(), sorted.end(),
                     [&](std::uint16_t a, std::uint16_t b) {
                         return ranges[a].count > ranges[b].count;
                     });
    std::size_t used = std::strlen(output.data());
    // Room for " shown=NNN top=" (and "-") and the terminator.
    constexpr std::size_t Tail = 24;
    if (output.size() < used + Tail)
        return false;
    std::array<char, LineBytes> top{};
    std::size_t top_used = 0, shown = 0;
    const std::size_t budget = output.size() - used - Tail;
    for (const auto index : sorted) {
        const auto key = ranges[index].key;
        std::array<char, 48> item{};
        const int size = std::snprintf(
            item.data(), item.size(), "%s%s.%lu.%lu:%lu", shown ? "," : "",
            ((key >> 40) & 0xFF) == 0 ? "vs" : "ps",
            static_cast<unsigned long>((key >> 20) & 0xFFFFF),
            static_cast<unsigned long>(key & 0xFFFFF),
            static_cast<unsigned long>(ranges[index].count));
        if (size <= 0)
            break;
        const auto length = static_cast<std::size_t>(size);
        if (top_used + length > budget || top_used + length >= top.size())
            break;
        std::memcpy(top.data() + top_used, item.data(), length + 1);
        top_used += length;
        ++shown;
    }
    Writer tail(output.subspan(used));
    tail.field("shown", shown);
    tail.raw(" top=");
    tail.raw(top_used ? top.data() : "-");
    return tail.finish();
}

const char* PassKindName(PassKind kind) noexcept {
    switch (kind) {
    case PassKind::stretch:
        return "stretch";
    case PassKind::clear:
        return "clear";
    case PassKind::target:
        return "target";
    default:
        return nullptr;
    }
}

std::uint32_t Pack16(std::uint32_t high, std::uint32_t low) noexcept {
    return (std::min<std::uint32_t>(high, 0xFFFF) << 16) |
           std::min<std::uint32_t>(low, 0xFFFF);
}

int PassTable::add(const PassKey& key, bool& fresh) noexcept {
    fresh = false;
    for (std::uint32_t index = 0; index < count_; ++index)
        if (keys_[index] == key)
            return static_cast<int>(index);
    if (count_ == capacity) {
        ++overflow_;
        ++block_overflow;
        return -1;
    }
    keys_[count_] = key;
    calls_[count_] = 0;
    fresh = true;
    return static_cast<int>(count_++);
}

void PassTable::count(int index) noexcept {
    if (index >= 0 && static_cast<std::uint32_t>(index) < count_)
        ++calls_[static_cast<std::size_t>(index)];
}

void PassTable::clear_counts() noexcept {
    calls_ = {};
    block_overflow = 0;
}

namespace {

// "w x h" of a packed size.
void Size(Writer& line, const char* name, std::uint32_t packed) {
    if (packed == NoRect) {
        line.raw(" ");
        line.raw(name);
        line.raw("=-");
        return;
    }
    line.pair(name, packed >> 16, packed & 0xFFFF);
}

} // namespace

bool FormatPassKey(const PassKey& key, std::size_t id,
                   std::span<char> output) noexcept {
    Writer line(output);
    line.text("d3d9-census-pass");
    line.field("id", id);
    line.raw(" kind=");
    line.raw(PassKindName(key.kind));
    const auto& v = key.v;
    switch (key.kind) {
    case PassKind::stretch:
        line.field("src_fmt", v[0]);
        line.field("src_ms", v[1]);
        Size(line, "src", v[2]);
        line.hex("src_usage", v[3]);
        line.field("dst_fmt", v[4]);
        line.field("dst_ms", v[5]);
        Size(line, "dst", v[6]);
        line.hex("dst_usage", v[7]);
        Size(line, "srect", v[8]);
        line.field("srect_origin", v[9]);
        Size(line, "drect", v[10]);
        line.field("drect_origin", v[11]);
        line.field("filter", v[12]);
        line.hex("hr", v[13]);
        break;
    case PassKind::clear:
        line.hex("flags", v[0]);
        line.field("rects", v[1]);
        Size(line, "rect", v[2]);
        line.field("full", v[3]);
        line.field("rt_fmt", v[4]);
        line.field("rt_ms", v[5]);
        Size(line, "rt", v[6]);
        line.hex("z", v[7]);
        line.field("stencil", v[8]);
        line.hex("hr", v[9]);
        break;
    case PassKind::target:
        line.field("index", v[0]);
        line.field("null", v[1]);
        line.field("fmt", v[2]);
        line.field("ms", v[3]);
        Size(line, "size", v[4]);
        line.hex("usage", v[5]);
        line.hex("hr", v[6]);
        break;
    default:
        return false;
    }
    return line.finish();
}

bool FormatPasses(const PassTable& table, std::uint32_t frames,
                  const LineHeader& header, std::span<char> output) noexcept {
    Writer line(output);
    Header(line, "d3d9-census-passes", header);
    line.field("frames", frames);
    line.field("distinct", table.size());
    line.field("overflow", table.overflow());
    line.field("block_overflow", table.block_overflow);
    for (unsigned kind = 0; kind < static_cast<unsigned>(PassKind::count);
         ++kind) {
        line.raw(" ");
        line.raw(PassKindName(static_cast<PassKind>(kind)));
        line.raw("=");
        bool first = true;
        for (std::size_t index = 0; index < table.size(); ++index) {
            if (static_cast<unsigned>(table.key(index).kind) != kind ||
                table.calls(index) == 0)
                continue;
            if (!first)
                line.raw(",");
            first = false;
            line.number(index);
            line.raw(":");
            line.number(table.calls(index));
        }
        if (first)
            line.raw("-");
    }
    return line.finish();
}

void PrimitiveCounters::clear() noexcept {
    types = {};
    other_draws = instanced = frequency_odd = frequency_calls = 0;
    instances = 0;
    frequencies.clear();
    apply = capture = block_other = 0;
}

void FrequencyState::set(std::uint32_t stream,
                         std::uint32_t frequency) noexcept {
    if (stream < FrequencyStreams)
        value[stream] = frequency;
}

unsigned FrequencyState::classify(std::uint32_t& instances) const noexcept {
    constexpr std::uint32_t Indexed = 0x40000000, Instance = 0x80000000;
    instances = 0;
    unsigned indexed = 0;
    bool odd = false, any = false;
    for (const auto frequency : value) {
        if (frequency == 1)
            continue;
        any = true;
        if ((frequency & (Indexed | Instance)) == Indexed &&
            (frequency & ~Indexed) != 0) {
            ++indexed;
            instances = frequency & ~Indexed;
        } else if (frequency != (Instance | 1U)) {
            odd = true;
        }
    }
    if (!any)
        return 0;
    if (odd || indexed != 1) {
        instances = 0;
        return 2;
    }
    return 1;
}

void CountDraw(PrimitiveCounters& counters, unsigned method, std::uint32_t type,
               const FrequencyState& frequency) noexcept {
    if (method >= DrawMethods)
        return;
    ++counters.types[method][type >= 1 && type <= 6 ? type : 0];
    std::uint32_t instances = 0;
    switch (frequency.classify(instances)) {
    case 1:
        if (instances > 1) {
            ++counters.instanced;
            counters.instances += instances;
        }
        break;
    case 2:
        ++counters.frequency_odd;
        break;
    default:
        break;
    }
}

bool FormatPrimitives(const PrimitiveCounters& counters, std::uint32_t frames,
                      const LineHeader& header,
                      std::span<char> output) noexcept {
    constexpr std::array<const char*, DrawMethods> Names{"dp", "dip", "dpup",
                                                         "dipup"};
    Writer line(output);
    Header(line, "d3d9-census-prims", header);
    line.field("frames", frames);
    for (unsigned method = 0; method < DrawMethods; ++method) {
        line.raw(" ");
        line.raw(Names[method]);
        line.raw("=");
        const auto& cells = counters.types[method];
        for (unsigned type = 1; type <= PrimitiveCells; ++type) {
            if (type > 1)
                line.raw("/");
            line.number(cells[type % PrimitiveCells]);
        }
    }
    line.field("other_draws", counters.other_draws);
    line.field("instanced", counters.instanced);
    line.field("instances", counters.instances);
    line.field("freq_odd", counters.frequency_odd);
    line.field("freq_calls", counters.frequency_calls);
    line.field("freq_overflow", counters.frequencies.overflow());
    line.raw(" freq=");
    const auto entries = counters.frequencies.entries();
    // At most 32 distinct values shown; the count says how many there were.
    const std::size_t shown = std::min<std::size_t>(entries.size(), 32);
    for (std::size_t index = 0; index < shown; ++index) {
        if (index)
            line.raw(",");
        line.number(entries[index].key >> 32);
        char value[16]{};
        std::snprintf(
            value, sizeof(value), ":%lx:",
            static_cast<unsigned long>(entries[index].key & 0xFFFFFFFFULL));
        line.raw(value);
        line.number(entries[index].count);
    }
    if (shown == 0)
        line.raw("-");
    line.field("freq_distinct", entries.size());
    line.field("sb_apply", counters.apply);
    line.field("sb_capture", counters.capture);
    line.field("sb_other", counters.block_other);
    return line.finish();
}

std::size_t DeclarationLength(std::span<const DeclElement> raw) noexcept {
    const std::size_t limit = std::min(raw.size(), MaxDeclElements + 1);
    for (std::size_t index = 0; index < limit; ++index)
        if (raw[index].stream == 0xFF && raw[index].type == 17)
            return index;
    return 0;
}

std::uint64_t DeclarationHash(std::span<const DeclElement> elements) noexcept {
    std::uint64_t hash = 0xCBF29CE484222325ULL;
    const auto mix = [&](std::uint32_t value, unsigned bytes) {
        for (unsigned index = 0; index < bytes; ++index) {
            hash ^= (value >> (8 * index)) & 0xFF;
            hash *= 0x100000001B3ULL;
        }
    };
    for (const auto& element : elements) {
        mix(element.stream, 2);
        mix(element.offset, 2);
        mix(element.type, 1);
        mix(element.method, 1);
        mix(element.usage, 1);
        mix(element.index, 1);
    }
    return hash;
}

bool DeclarationHasIntegers(std::span<const DeclElement> elements) noexcept {
    return std::any_of(elements.begin(), elements.end(),
                       [](const DeclElement& element) {
                           return element.type >= 5 && element.type <= 7;
                       });
}

bool FormatDeclaration(std::span<const DeclElement> elements,
                       std::uint32_t serial, const char* where,
                       std::uint32_t result, std::uint32_t caller, bool game,
                       std::span<char> output) noexcept {
    Writer line(output);
    line.text("d3d9-census-decl");
    line.field("n", serial);
    line.field("elems", elements.size());
    line.field("int", DeclarationHasIntegers(elements) ? 1U : 0U);
    line.raw(" where=");
    line.raw(where);
    line.hex("hr", result);
    line.hex("caller", caller);
    line.field("game", game ? 1U : 0U);
    line.raw(" e=");
    for (std::size_t index = 0; index < elements.size(); ++index) {
        const auto& element = elements[index];
        char item[48]{};
        std::snprintf(item, sizeof(item), "%s%u.%u.%u.%u.%u.%u",
                      index ? "," : "", static_cast<unsigned>(element.stream),
                      static_cast<unsigned>(element.offset),
                      static_cast<unsigned>(element.type),
                      static_cast<unsigned>(element.method),
                      static_cast<unsigned>(element.usage),
                      static_cast<unsigned>(element.index));
        line.raw(item);
    }
    if (elements.empty())
        line.raw("-");
    return line.finish();
}

bool FormatHex(std::span<const std::uint8_t> bytes,
               std::span<char> output) noexcept {
    constexpr char Digits[] = "0123456789abcdef";
    if (output.size() < 2 * bytes.size() + 1) {
        if (!output.empty())
            output[0] = '\0';
        return false;
    }
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        output[2 * index] = Digits[bytes[index] >> 4];
        output[2 * index + 1] = Digits[bytes[index] & 0x0F];
    }
    output[2 * bytes.size()] = '\0';
    return true;
}

namespace {

constexpr std::array<const char*, CodeClasses> CodeClassNames{
    "game", "crt",    "d3d9", "d3d9on12", "d3d12",   "driver",
    "dxgi", "system", "mod",  "other",    "nomodule"};

bool StartsWith(const ModuleName& name, const char* prefix) noexcept {
    const std::size_t length = std::strlen(prefix);
    return length < name.size() &&
           std::strncmp(name.data(), prefix, length) == 0;
}

bool Is(const ModuleName& name, const char* value) noexcept {
    return std::strncmp(name.data(), value, name.size()) == 0;
}

} // namespace

const char* CodeClassName(unsigned code_class) noexcept {
    return code_class < CodeClasses ? CodeClassNames[code_class] : nullptr;
}

CodeClass ClassifyModule(const ModuleName& name) noexcept {
    if (Is(name, "game"))
        return CodeClass::game;
    if (Is(name, "mod"))
        return CodeClass::mod;
    if (StartsWith(name, "msvcr") || StartsWith(name, "msvcp") ||
        StartsWith(name, "vcruntime") || Is(name, "ucrtbase"))
        return CodeClass::crt;
    if (Is(name, "d3d9"))
        return CodeClass::d3d9;
    if (Is(name, "d3d9on12"))
        return CodeClass::d3d9on12;
    if (Is(name, "d3d12") || Is(name, "d3d12core") ||
        Is(name, "d3d12sdklayers"))
        return CodeClass::d3d12;
    for (const char* prefix :
         {"nvwgf", "nvd3d", "nvldumd", "nvgpucomp", "nvumd", "amdxc", "atidxx",
          "aticfx", "amdxx", "igd", "igc", "igxe"})
        if (StartsWith(name, prefix))
            return CodeClass::driver;
    if (Is(name, "dxgi") || Is(name, "dxcore"))
        return CodeClass::dxgi;
    for (const char* system :
         {"ntdll",    "kernel32",  "kernelbase", "win32u",  "user32",
          "gdi32",    "gdi32full", "advapi32",   "sechost", "rpcrt4",
          "combase",  "ole32",     "msvcp_win",  "bcrypt",  "bcryptprimitives",
          "cfgmgr32", "dwmapi",    "winmm",      "uxtheme", "imm32",
          "shell32",  "shlwapi"})
        if (Is(name, system))
            return CodeClass::system;
    return CodeClass::other;
}

int FindCodeRange(std::span<const CodeRange> ranges,
                  std::uint32_t address) noexcept {
    const auto found =
        std::upper_bound(ranges.begin(), ranges.end(), address,
                         [](std::uint32_t value, const CodeRange& r) {
                             return value < r.begin;
                         });
    if (found == ranges.begin())
        return -1;
    const auto& range = *(found - 1);
    if (address >= range.end)
        return -1;
    return static_cast<int>(found - 1 - ranges.begin());
}

SamplerCounts SamplerDifference(const SamplerCounts& now,
                                const SamplerCounts& before) noexcept {
    SamplerCounts d;
    d.ticks = now.ticks - before.ticks;
    d.skipped_p = now.skipped_p - before.skipped_p;
    d.failed = now.failed - before.failed;
    d.samples_h = now.samples_h - before.samples_h;
    d.samples_p = now.samples_p - before.samples_p;
    d.stall_ticks = now.stall_ticks - before.stall_ticks;
    d.stall_max_ticks = now.stall_max_ticks;
    for (unsigned index = 0; index < CodeClasses; ++index)
        d.classes[index] = now.classes[index] - before.classes[index];
    for (unsigned index = 0; index < SamplerModules; ++index)
        d.modules[index] = now.modules[index] - before.modules[index];
    return d;
}

bool FormatSamplerLine(const SamplerCounts& block, SamplerState state,
                       const char* reason, std::span<const ModuleName> names,
                       std::uint64_t h_total_us, std::uint32_t h_frames,
                       std::int64_t qpc_frequency, const LineHeader& header,
                       std::span<char> output) noexcept {
    constexpr std::array<const char*, 4> States{"unarmed", "off", "on",
                                                "stopped"};
    const auto rate = qpc_frequency > 0 ? std::uint64_t(qpc_frequency) : 0;
    Writer line(output);
    Header(line, "frame-profile-sampler", header);
    line.raw(" state=");
    line.raw(States[static_cast<unsigned>(state) < States.size()
                        ? static_cast<unsigned>(state)
                        : 0]);
    line.raw(" cause=");
    line.raw(reason ? reason : "none");
    line.field("ticks", block.ticks);
    line.field("samples_h", block.samples_h);
    line.field("samples_p", block.samples_p);
    line.field("skipped_p", block.skipped_p);
    line.field("failed", block.failed);
    line.field("stall_us", CountToUs(block.stall_ticks, rate));
    line.field("stall_max_us", CountToUs(block.stall_max_ticks, rate));
    line.field("h_total_us", h_total_us);
    line.field("h_frames", h_frames);
    for (unsigned index = 0; index < CodeClasses; ++index)
        line.field(CodeClassNames[index], block.classes[index]);
    // The modules of most samples.
    std::array<std::uint16_t, SamplerModules> order{};
    std::size_t count = 0;
    for (unsigned index = 0; index < SamplerModules; ++index)
        if (block.modules[index] != 0)
            order[count++] = static_cast<std::uint16_t>(index);
    const auto sorted = std::span(order).first(count);
    std::stable_sort(sorted.begin(), sorted.end(),
                     [&](std::uint16_t a, std::uint16_t b) {
                         return block.modules[a] > block.modules[b];
                     });
    const std::size_t shown = std::min(count, SamplerModulesShown);
    for (std::size_t index = 0; index < shown; ++index) {
        const auto module = sorted[index];
        line.key("m", static_cast<unsigned>(index));
        line.raw(module < names.size() && names[module][0] != '\0'
                     ? names[module].data()
                     : "?");
        line.raw(":");
        line.number(block.modules[module]);
    }
    return line.finish();
}

} // namespace tdur::mod::frame_profile
