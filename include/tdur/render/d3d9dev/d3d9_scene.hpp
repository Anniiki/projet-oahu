#pragma once

// Logic for 3D scenes on our D3D9 device on D3D12,
// including how a StretchRect is carried out, the coordinates of a drawn
// StretchRect, and the native census of blocks of 256 frames. New platform
// code written for the project from the public Direct3D 9 and Direct3D 12
// APIs; no game routine. No GPU call here: built and tested in Win32 and x64
// without a device.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tdur::render::d3d9dev {

// Filter of StretchRect: D3DTEXF_NONE and D3DTEXF_POINT sample the nearest
// texel, D3DTEXF_LINEAR filters between the four nearest (public D3D9
// documentation); any other value is refused (nullopt).
enum class StretchFilter : std::uint8_t { point, linear };
[[nodiscard]] std::optional<StretchFilter> stretch_filter(DWORD d3d9_filter);

// A rectangle of StretchRect: not empty and inside the surface.
[[nodiscard]] bool stretch_rect_valid(const RECT& rect, std::uint32_t width,
                                      std::uint32_t height);

// How the device carries out a StretchRect.
enum class StretchPath : std::uint8_t {
    copy,         // same extent, same resource format, same samples
    resolve,      // multisampled source to a single-sample destination of the
                  // same format, whole surfaces of the same size
    draw,         // scaled or converting: a rectangle drawn with the filter
    resolve_draw, // multisampled source otherwise: resolved, then drawn
    refuse_depth, // mixed, scaled or partial depth
    refuse_multisampled_dest, // unsupported destination count
};
struct StretchCase {
    bool source_depth = false;
    bool dest_depth = false;
    std::uint32_t source_samples = 1;
    std::uint32_t dest_samples = 1;
    bool same_extent = false; // rectangles of the same width and height
    bool whole = false;       // both rectangles cover surfaces of one size
    bool same_resource_format = false; // DXGI resource formats equal
    bool same_target_format = false;   // render target formats equal
};
[[nodiscard]] StretchPath stretch_path(const StretchCase& c);
[[nodiscard]] const char* stretch_path_name(StretchPath path);

// Constants of the drawn StretchRect: the viewport covers the destination
// rectangle; a pixel at normalised position t in it samples the source at
// (u0 + t.x * du, v0 + t.y * dv). Pixel centres of the destination map to
// the source by the ratio of the two rectangles.
struct BlitConstants {
    float u0 = 0.0F;
    float v0 = 0.0F;
    float du = 1.0F;
    float dv = 1.0F;
};
[[nodiscard]] BlitConstants
blit_constants(const RECT& source, std::uint32_t width, std::uint32_t height);

// HLSL of the drawn StretchRect (vs_5_0 and ps_5_0, compiled by the
// D3DCompile of the system at the first use; root signature: one table of
// one view, five root constants, two static samplers). The last constant is
// the exponent of the gamma ramp, 1 except for the draw of the presentation.
extern const char kBlitHlsl[];

// Census of blocks of frames: one line per block of
// kCensusFrames presentations, without ramp.
inline constexpr std::uint32_t kCensusFrames = 256;
// The methods are timed on one frame out of these: two clock readings around
// each of 24,000 calls cost almost a millisecond per frame.
inline constexpr std::uint32_t kMethodFrames = 16;

struct FrameCounters {
    std::uint64_t draws = 0;
    std::uint64_t skipped = 0;
    std::uint64_t refusals = 0;
    std::uint64_t pipelines = 0;
    std::uint64_t pipeline_us = 0; // time spent creating pipelines
    std::uint64_t flushes = 0;
    std::uint64_t barriers = 0;
    std::uint64_t view_tables = 0;
    std::uint64_t upload_bytes = 0;
    std::uint64_t readbacks = 0;
    std::uint64_t stretch_draws = 0;
    std::uint64_t hazards = 0; // sampled image bound as target: null view
};

// Durations inside a single interval from one DXGI entry to the next.
// Resource readbacks and pipeline creation are subsets of the work.
struct FrameParts {
    double cap{}, dxgi{}, latency{}, capture{}, resource{}, pipeline{};
    double begin{}, flush{};
};
class WaitCensus {
  public:
    void add(double interval, const FrameParts& parts);
    [[nodiscard]] std::string take(std::uint64_t block);

  private:
    struct Sample {
        double interval;
        FrameParts parts;
    };
    std::array<Sample, kCensusFrames> samples_{};
    std::size_t count_ = 0;
};

class CensusBlock {
  public:
    // One presentation: interval since the previous one (negative for the
    // first), draws of the frame, the device's window in the foreground.
    // `dev_us` is the time inside the device, negative when not measured.
    // `present_us` is the part of the interval spent in the presentation:
    // frame cap, DXGI call and wait for a place in its queue.
    void add_frame(double interval_us, std::uint64_t draws, bool foreground,
                   double dev_us = 0.0, double present_us = 0.0);
    // GPU time of an earlier frame, measured by timestamps (arrives late).
    void add_gpu(double gpu_us);
    [[nodiscard]] std::uint32_t frames() const {
        return static_cast<std::uint32_t>(draws_.size());
    }
    [[nodiscard]] bool full() const { return frames() >= kCensusFrames; }
    // Text of the journal line (fields `name=value`), then the block is
    // emptied. `delta` are the counters of the block; `mapped_kib` and
    // `video_mib` the bytes held at its end.
    [[nodiscard]] std::string take_line(std::uint64_t block,
                                        const FrameCounters& delta,
                                        std::uint64_t mapped_kib,
                                        std::uint64_t video_mib);

  private:
    std::vector<double> intervals_;
    std::vector<double> draws_;
    std::vector<double> gpu_, dev_, present_, work_;
    double span_us_ = 0.0;
    std::uint32_t foreground_ = 0;
};

// Nearest-rank percentile of `values` (sorted in place); 0 when empty.
[[nodiscard]] double percentile(std::vector<double>& values, double fraction);

} // namespace tdur::render::d3d9dev
