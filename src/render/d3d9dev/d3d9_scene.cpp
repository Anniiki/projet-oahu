#include "tdur/render/d3d9dev/d3d9_scene.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace tdur::render::d3d9dev {

namespace {

// D3DTEXTUREFILTERTYPE values of the public <d3d9types.h>.
constexpr DWORD kFilterNone = 0;
constexpr DWORD kFilterPoint = 1;
constexpr DWORD kFilterLinear = 2;

} // namespace

std::optional<StretchFilter> stretch_filter(DWORD d3d9_filter) {
    switch (d3d9_filter) {
    case kFilterNone:
    case kFilterPoint:
        return StretchFilter::point;
    case kFilterLinear:
        return StretchFilter::linear;
    default:
        return std::nullopt;
    }
}

bool stretch_rect_valid(const RECT& rect, std::uint32_t width,
                        std::uint32_t height) {
    return rect.left >= 0 && rect.top >= 0 && rect.right > rect.left &&
           rect.bottom > rect.top &&
           static_cast<std::uint32_t>(rect.right) <= width &&
           static_cast<std::uint32_t>(rect.bottom) <= height;
}

StretchPath stretch_path(const StretchCase& c) {
    if (c.source_depth || c.dest_depth) {
        return c.source_depth && c.dest_depth && c.whole && c.same_extent &&
                       c.same_resource_format && c.same_target_format &&
                       c.source_samples == c.dest_samples
                   ? StretchPath::copy
                   : StretchPath::refuse_depth;
    }
    const bool single_dest = c.dest_samples <= 1;
    if (c.source_samples == c.dest_samples && c.same_extent &&
        c.same_resource_format && (single_dest || c.whole)) {
        return StretchPath::copy;
    }
    if (!single_dest && c.dest_samples != 4) {
        return StretchPath::refuse_multisampled_dest;
    }
    if (c.source_samples > 1) {
        return single_dest && c.same_extent && c.whole && c.same_target_format
                   ? StretchPath::resolve
                   : StretchPath::resolve_draw;
    }
    return StretchPath::draw;
}

const char* stretch_path_name(StretchPath path) {
    switch (path) {
    case StretchPath::copy:
        return "copy";
    case StretchPath::resolve:
        return "resolve";
    case StretchPath::draw:
        return "draw";
    case StretchPath::resolve_draw:
        return "resolve-draw";
    case StretchPath::refuse_depth:
        return "depth";
    case StretchPath::refuse_multisampled_dest:
        return "multisampled-destination";
    }
    return "unknown";
}

BlitConstants blit_constants(const RECT& source, std::uint32_t width,
                             std::uint32_t height) {
    const auto w = static_cast<float>(std::max<std::uint32_t>(width, 1));
    const auto h = static_cast<float>(std::max<std::uint32_t>(height, 1));
    BlitConstants c;
    c.u0 = static_cast<float>(source.left) / w;
    c.v0 = static_cast<float>(source.top) / h;
    c.du = static_cast<float>(source.right - source.left) / w;
    c.dv = static_cast<float>(source.bottom - source.top) / h;
    return c;
}

// The vertex program covers the viewport (the destination rectangle) with
// one triangle; t runs from 0 to 1 across the viewport.
const char kBlitHlsl[] = R"(
Texture2D<float4> source : register(t0);
SamplerState nearest : register(s0);
SamplerState bilinear : register(s1);
cbuffer Blit : register(b0) { float4 rect; float gamma; };
struct Vertex { float4 position : SV_Position; float2 t : TEXCOORD0; };
Vertex vsMain(uint id : SV_VertexID) {
    Vertex v;
    v.t = float2((id << 1) & 2, id & 2);
    v.position = float4(v.t.x * 2 - 1, 1 - v.t.y * 2, 0, 1);
    return v;
}
float4 psPoint(Vertex v) : SV_Target {
    float4 c = source.SampleLevel(nearest, rect.xy + v.t * rect.zw, 0);
    if (gamma != 1)
        c.rgb = pow(saturate(c.rgb), gamma);
    return c;
}
float4 psLinear(Vertex v) : SV_Target {
    return source.SampleLevel(bilinear, rect.xy + v.t * rect.zw, 0);
}
)";

double percentile(std::vector<double>& values, double fraction) {
    if (values.empty()) {
        return 0.0;
    }
    std::sort(values.begin(), values.end());
    const auto n = values.size();
    auto rank = static_cast<std::size_t>(
        std::ceil(std::clamp(fraction, 0.0, 1.0) * static_cast<double>(n)));
    rank = std::clamp<std::size_t>(rank, 1, n);
    return values[rank - 1];
}

void WaitCensus::add(double interval, const FrameParts& parts) {
    if (interval >= 0 && count_ < samples_.size())
        samples_[count_++] = {interval, parts};
}

std::string WaitCensus::take(std::uint64_t block) {
    if (!count_)
        return {};
    const auto rank = (99 * count_ + 99) / 100 - 1;
    auto first = samples_.begin();
    auto last = first + count_;
    std::nth_element(first, first + rank, last,
                     [](const Sample& a, const Sample& b) {
                         return a.interval < b.interval;
                     });
    const auto& s = samples_[rank];
    const auto& p = s.parts;
    const auto work = std::max(0.0, s.interval - p.cap - p.dxgi - p.latency);
    auto line = std::format(
        "block={} intervals={} p99_us={:.0f} cap_us={:.0f} dxgi_us={:.0f} "
        "latency_us={:.0f} work_us={:.0f} capture_us={:.0f} "
        "resource_us={:.0f} pipeline_us={:.0f} "
        "begin_us={:.0f} flush_us={:.0f}",
        block, count_, s.interval, p.cap, p.dxgi, p.latency, work, p.capture,
        p.resource, p.pipeline, p.begin, p.flush);
    count_ = 0;
    return line;
}

void CensusBlock::add_frame(double interval_us, std::uint64_t draws,
                            bool foreground, double dev_us, double present_us) {
    present_.push_back(present_us);
    if (dev_us >= 0.0) {
        dev_.push_back(dev_us);
    }
    if (interval_us >= 0.0) {
        intervals_.push_back(interval_us);
        work_.push_back(std::max(0.0, interval_us - present_us));
        span_us_ += interval_us;
    }
    draws_.push_back(static_cast<double>(draws));
    foreground_ += foreground ? 1U : 0U;
}

void CensusBlock::add_gpu(double gpu_us) {
    if (gpu_us >= 0.0) {
        gpu_.push_back(gpu_us);
    }
}

std::string CensusBlock::take_line(std::uint64_t block, const FrameCounters& d,
                                   std::uint64_t mapped_kib,
                                   std::uint64_t video_mib) {
    const auto frames = draws_.size();
    const auto intervals = intervals_.size();
    const auto gpu_frames = gpu_.size();
    const double iv50 = percentile(intervals_, 0.50);
    const double iv95 = percentile(intervals_, 0.95);
    const double iv99 = percentile(intervals_, 0.99);
    const double ivmax = intervals_.empty() ? 0.0 : intervals_.back();
    const double dr50 = percentile(draws_, 0.50);
    const double drmax = draws_.empty() ? 0.0 : draws_.back();
    const double gpu50 = percentile(gpu_, 0.50);
    const double gpu95 = percentile(gpu_, 0.95);
    const auto fg_pct =
        frames == 0 ? 0U
                    : static_cast<std::uint32_t>(foreground_ * 100U / frames);
    auto line = std::format(
        "block={} frames={} intervals={} span_us={:.0f} fg_pct={} "
        "iv_p50_us={:.0f} iv_p95_us={:.0f} iv_p99_us={:.0f} iv_max_us={:.0f} "
        "draws_p50={:.0f} draws_max={:.0f} gpu_frames={} gpu_p50_us={:.0f} "
        "gpu_p95_us={:.0f} skipped={} refusals={} pipelines={} "
        "pipeline_us={} flushes={} barriers={} view_tables={} upload_kib={} "
        "readbacks={} stretch_draws={} hazards={} mapped_kib={} video_mib={} "
        "dev_p50_us={:.0f} dev_p95_us={:.0f} "
        "present_p50_us={:.0f} present_p99_us={:.0f} work_p50_us={:.0f} "
        "work_p99_us={:.0f}",
        block, frames, intervals, span_us_, fg_pct, iv50, iv95, iv99, ivmax,
        dr50, drmax, gpu_frames, gpu50, gpu95, d.skipped, d.refusals,
        d.pipelines, d.pipeline_us, d.flushes, d.barriers, d.view_tables,
        d.upload_bytes / 1024, d.readbacks, d.stretch_draws, d.hazards,
        mapped_kib, video_mib, percentile(dev_, 0.5), percentile(dev_, 0.95),
        percentile(present_, 0.5), percentile(present_, 0.99),
        percentile(work_, 0.5), percentile(work_, 0.99));
    dev_.clear();
    present_.clear();
    work_.clear();
    intervals_.clear();
    draws_.clear();
    gpu_.clear();
    span_us_ = 0.0;
    foreground_ = 0;
    return line;
}

} // namespace tdur::render::d3d9dev
