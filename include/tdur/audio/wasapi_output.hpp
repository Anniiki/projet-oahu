#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>

namespace tdur::audio {

// Shared-mode, event-driven WASAPI output of the native client
// (wasapi_output.md). New code of this project: the game plays through
// DirectSound from its protected range, which is not reproduced. One
// render thread, registered with MMCSS ("Pro Audio") when available, asks
// a callback for each period. Only 32-bit float samples are written: the
// engine's mix format when it is float, otherwise a float stereo stream
// converted by the engine (AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM).
struct AudioFormat {
    std::uint32_t sample_rate{};
    std::uint32_t channels{};
};

struct RenderTiming {
    std::chrono::steady_clock::time_point now;
    // Frames still queued in the endpoint buffer when this block is asked
    // for: the block starts playing after them.
    std::uint32_t queued_frames{};
    std::uint64_t frames_written{}; // Before this block.
    // Frames written before this block minus the device position of
    // IAudioClock just before the call, in milliseconds: the wait of the
    // block's first frame, engine pipeline included. Negative if the clock
    // could not be read.
    double clock_queue_ms = -1.0;
};

class AudioRenderCallback {
  public:
    virtual ~AudioRenderCallback() = default;
    // Fills `interleaved` (frames * channels floats) from the render
    // thread. Must not block.
    virtual void render(std::span<float> interleaved, const AudioFormat& format,
                        const RenderTiming& timing) = 0;
};

struct WasapiOptions {
    // IAudioClient3 with the engine's smallest shared period when the
    // endpoint offers it; otherwise IAudioClient with the default period.
    bool low_latency = true;
    std::chrono::milliseconds start_timeout{3000};
};

struct Distribution {
    double p50{}, p99{}, max{}, mean{};
    std::size_t count{};
};

struct WasapiReport {
    AudioFormat format;
    bool float_mix_format{};
    bool audio_client3{};
    bool mmcss{};
    std::uint32_t period_frames{};
    std::uint32_t buffer_frames{};
    double default_period_ms{};
    double minimum_period_ms{};
    double stream_latency_ms{}; // IAudioClient::GetStreamLatency.
    std::uint64_t wakeups{};
    std::uint64_t frames_written{};
    std::uint64_t empty_buffer_wakeups{}; // Queue found empty: starvation.
    std::uint64_t device_position_frames{};
    Distribution callback_us;      // Time spent in the callback.
    Distribution queued_after_ms;  // Queue right after each write.
    Distribution wake_interval_ms; // Between render-thread wakeups.
    std::string failure;           // Empty unless the thread stopped on error.
};

class WasapiOutput {
  public:
    // Opens the default render endpoint (console role), starts the stream
    // and returns once the first period is queued. The callback must
    // outlive the object.
    [[nodiscard]] static std::expected<std::unique_ptr<WasapiOutput>,
                                       std::string>
    start(AudioRenderCallback& callback, WasapiOptions options = {});

    ~WasapiOutput();
    WasapiOutput(const WasapiOutput&) = delete;
    WasapiOutput& operator=(const WasapiOutput&) = delete;

    // Stops the stream and joins the thread; idempotent.
    void stop();
    [[nodiscard]] AudioFormat format() const;
    // Complete once stopped; partial (format, sizes) while running.
    [[nodiscard]] WasapiReport report() const;

    struct State;

  private:
    explicit WasapiOutput(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

} // namespace tdur::audio
