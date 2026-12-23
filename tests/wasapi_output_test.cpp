// WASAPI output on the default render endpoint: plays SILENCE for about
// 1.5 s and measures the stream (period, buffer, queue, wakeups) and the
// age of a control value when the render thread consumes it, published at
// 90 Hz by another thread like the client's physics steps. Exit code 77
// (CTest skip) when the machine has no render endpoint.
#include "tdur/audio/wasapi_output.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>

using namespace tdur::audio;
using Clock = std::chrono::steady_clock;

namespace {
unsigned checks = 0;
unsigned failures = 0;
void check(bool value, const char* description) {
    ++checks;
    if (!value) {
        ++failures;
        std::cerr << "FAIL " << description << '\n';
    }
}

class Probe final : public AudioRenderCallback {
  public:
    std::atomic<std::int64_t> published_ns{0};
    std::atomic<std::uint64_t> sequence{0};
    std::vector<double> age_ms, audible_ms, clock_ms;
    std::uint64_t calls{}, frames{};
    bool nonzero{};
    std::uint32_t channels{};

    void render(std::span<float> interleaved, const AudioFormat& format,
                const RenderTiming& timing) override {
        std::ranges::fill(interleaved, 0.0f);
        ++calls;
        frames += interleaved.size() / format.channels;
        channels = format.channels;
        const auto seq = sequence.load(std::memory_order_acquire);
        if (seq != seen_ && seq != 0) {
            seen_ = seq;
            const auto published =
                Clock::time_point(Clock::duration(published_ns.load()));
            const double age = std::chrono::duration<double, std::milli>(
                                   timing.now - published)
                                   .count();
            age_ms.push_back(age);
            audible_ms.push_back(age + 1000.0 * timing.queued_frames /
                                           format.sample_rate);
            if (timing.clock_queue_ms >= 0)
                clock_ms.push_back(age + timing.clock_queue_ms);
        }
    }

  private:
    std::uint64_t seen_{};
};

double percentile(std::vector<double> v, double q) {
    if (v.empty())
        return 0;
    std::ranges::sort(v);
    return v[std::min(v.size() - 1, std::size_t(q * double(v.size())))];
}
} // namespace

int main() {
    Probe probe;
    probe.age_ms.reserve(4096);
    probe.audible_ms.reserve(4096);
    probe.clock_ms.reserve(4096);
    auto output = WasapiOutput::start(probe);
    if (!output) {
        std::cout << "WASAPI not started: " << output.error() << '\n';
        if (output.error() == "No audio render endpoint")
            return 77;
        return 1;
    }
    std::atomic<bool> stop{false};
    std::thread producer([&] {
        // 90 Hz control updates, as the client's physics steps.
        auto next = Clock::now();
        while (!stop) {
            next += std::chrono::nanoseconds(11'111'111);
            std::this_thread::sleep_until(next);
            probe.published_ns.store(Clock::now().time_since_epoch().count());
            probe.sequence.fetch_add(1, std::memory_order_release);
        }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    stop = true;
    producer.join();
    (*output)->stop();
    const auto r = (*output)->report();
    const double seconds =
        double(r.frames_written) / std::max(1u, r.format.sample_rate);

    std::cout << "{\"wasapi\":{\"rate\":" << r.format.sample_rate
              << ",\"channels\":" << r.format.channels
              << ",\"float_mix\":" << (r.float_mix_format ? "true" : "false")
              << ",\"audio_client3\":" << (r.audio_client3 ? "true" : "false")
              << ",\"mmcss\":" << (r.mmcss ? "true" : "false")
              << ",\"period_frames\":" << r.period_frames
              << ",\"buffer_frames\":" << r.buffer_frames
              << ",\"default_period_ms\":" << r.default_period_ms
              << ",\"minimum_period_ms\":" << r.minimum_period_ms
              << ",\"stream_latency_ms\":" << r.stream_latency_ms
              << ",\"wakeups\":" << r.wakeups
              << ",\"frames_written\":" << r.frames_written
              << ",\"device_position_frames\":" << r.device_position_frames
              << ",\"empty_buffer_wakeups\":" << r.empty_buffer_wakeups
              << ",\"wake_interval_ms_p50\":" << r.wake_interval_ms.p50
              << ",\"wake_interval_ms_p99\":" << r.wake_interval_ms.p99
              << ",\"wake_interval_ms_max\":" << r.wake_interval_ms.max
              << ",\"callback_us_p99\":" << r.callback_us.p99
              << ",\"queued_after_write_ms_p50\":" << r.queued_after_ms.p50
              << ",\"queued_after_write_ms_max\":" << r.queued_after_ms.max
              << ",\"control_age_ms_p50\":" << percentile(probe.age_ms, 0.5)
              << ",\"control_age_ms_p99\":" << percentile(probe.age_ms, 0.99)
              << ",\"control_to_queue_end_ms_p50\":"
              << percentile(probe.audible_ms, 0.5)
              << ",\"control_to_queue_end_ms_p99\":"
              << percentile(probe.audible_ms, 0.99)
              << ",\"control_to_device_clock_ms_p50\":"
              << percentile(probe.clock_ms, 0.5)
              << ",\"control_to_device_clock_ms_p99\":"
              << percentile(probe.clock_ms, 0.99) << ",\"failure\":\""
              << r.failure << "\"}}\n";

    check(r.failure.empty(), "render thread ended without error");
    check(r.format.sample_rate >= 8000 && r.format.channels >= 1,
          "format read from the endpoint");
    check(r.buffer_frames > 0 && r.period_frames > 0 &&
              r.period_frames <= r.buffer_frames,
          "period within the buffer");
    check(probe.calls >= 2 && probe.frames == r.frames_written,
          "callback asked for every written frame");
    check(seconds > 1.2 && seconds < 2.5,
          "about 1.5 s of frames written (queue included)");
    check(r.device_position_frames <= r.frames_written,
          "device position never passes the written frames");
    check(!probe.age_ms.empty(), "control updates reached the render thread");
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
