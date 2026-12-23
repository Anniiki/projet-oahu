#include "tdur/audio/wasapi_output.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <mmreg.h>

#include <ksmedia.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <future>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace tdur::audio {

using Microsoft::WRL::ComPtr;

struct WasapiOutput::State {
    AudioRenderCallback* callback{};
    WasapiOptions options;
    std::thread thread;
    std::atomic<bool> stop{false};
    bool joined{};
    mutable std::mutex mutex;
    WasapiReport report;
    std::vector<double> callback_us, queued_ms, wake_ms;
};

namespace {

using Clock = std::chrono::steady_clock;

std::string hresult(const char* what, HRESULT hr) {
    char text[96];
    std::snprintf(text, sizeof(text), "%s failed (HRESULT 0x%08lX)", what,
                  static_cast<unsigned long>(hr));
    return text;
}

Distribution summarize(std::vector<double> values) {
    Distribution d;
    d.count = values.size();
    if (values.empty())
        return d;
    std::ranges::sort(values);
    const auto at = [&](double q) {
        return values[std::min(values.size() - 1,
                               std::size_t(q * double(values.size())))];
    };
    d.p50 = at(0.50);
    d.p99 = at(0.99);
    d.max = values.back();
    double total = 0;
    for (const auto v : values)
        total += v;
    d.mean = total / double(values.size());
    return d;
}

bool is_float32(const WAVEFORMATEX* f) {
    if (f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT)
        return f->wBitsPerSample == 32;
    if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE && f->cbSize >= 22) {
        const auto* x = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(f);
        return x->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT &&
               f->wBitsPerSample == 32;
    }
    return false;
}

double ms_of(REFERENCE_TIME t) { return double(t) / 10000.0; }

void record(std::vector<double>& values, double value) {
    if (values.size() < values.capacity())
        values.push_back(value);
}

void run(WasapiOutput::State& s, std::promise<std::string> ready) {
    bool announced = false;
    const auto announce = [&](std::string message) {
        if (!announced) {
            announced = true;
            ready.set_value(std::move(message));
        }
    };
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::string failure;
    HANDLE event = nullptr;
    HANDLE mmcss = nullptr;
    WAVEFORMATEX* mix = nullptr;
    {
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> device;
        ComPtr<IAudioClient> client;
        ComPtr<IAudioClient3> client3;
        ComPtr<IAudioRenderClient> render;
        ComPtr<IAudioClock> clock;
        WasapiReport report;
        do {
            HRESULT hr = com;
            if (FAILED(hr)) {
                failure = hresult("CoInitializeEx", hr);
                break;
            }
            hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                                  CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
            if (FAILED(hr)) {
                failure = hresult("MMDeviceEnumerator", hr);
                break;
            }
            hr =
                enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
            if (FAILED(hr)) {
                failure = hr == E_NOTFOUND
                              ? std::string("No audio render endpoint")
                              : hresult("GetDefaultAudioEndpoint", hr);
                break;
            }
            const auto activate = [&]() {
                client.Reset();
                return device->Activate(__uuidof(IAudioClient), CLSCTX_ALL,
                                        nullptr, &client);
            };
            hr = activate();
            if (FAILED(hr)) {
                failure = hresult("IAudioClient activation", hr);
                break;
            }
            hr = client->GetMixFormat(&mix);
            if (FAILED(hr)) {
                failure = hresult("GetMixFormat", hr);
                break;
            }
            report.float_mix_format = is_float32(mix);
            WAVEFORMATEXTENSIBLE own{};
            const WAVEFORMATEX* format = mix;
            DWORD convert = 0;
            if (!report.float_mix_format) {
                own.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
                own.Format.nChannels = 2;
                own.Format.nSamplesPerSec = mix->nSamplesPerSec;
                own.Format.wBitsPerSample = 32;
                own.Format.nBlockAlign = 8;
                own.Format.nAvgBytesPerSec = mix->nSamplesPerSec * 8;
                own.Format.cbSize = 22;
                own.Samples.wValidBitsPerSample = 32;
                own.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
                own.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
                format = &own.Format;
                convert = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                          AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
            }
            report.format = {format->nSamplesPerSec, format->nChannels};
            const double rate = double(format->nSamplesPerSec);
            REFERENCE_TIME default_period = 0, minimum_period = 0;
            if (SUCCEEDED(client->GetDevicePeriod(&default_period,
                                                  &minimum_period))) {
                report.default_period_ms = ms_of(default_period);
                report.minimum_period_ms = ms_of(minimum_period);
            }
            bool initialized = false;
            if (s.options.low_latency && report.float_mix_format &&
                SUCCEEDED(client.As(&client3))) {
                UINT32 def = 0, fundamental = 0, minimum = 0, maximum = 0;
                if (SUCCEEDED(client3->GetSharedModeEnginePeriod(
                        format, &def, &fundamental, &minimum, &maximum)) &&
                    SUCCEEDED(client3->InitializeSharedAudioStream(
                        AUDCLNT_STREAMFLAGS_EVENTCALLBACK, minimum, format,
                        nullptr))) {
                    initialized = true;
                    report.audio_client3 = true;
                    report.period_frames = minimum;
                    report.minimum_period_ms = 1000.0 * minimum / rate;
                    report.default_period_ms = 1000.0 * def / rate;
                }
                client3.Reset();
                if (!initialized) {
                    hr = activate();
                    if (FAILED(hr)) {
                        failure = hresult("IAudioClient reactivation", hr);
                        break;
                    }
                }
            }
            if (!initialized) {
                hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                        AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                            convert,
                                        0, 0, format, nullptr);
                if (FAILED(hr)) {
                    failure = hresult("IAudioClient::Initialize", hr);
                    break;
                }
                report.period_frames =
                    std::uint32_t(double(default_period) * rate / 1e7 + 0.5);
            }
            event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!event) {
                failure =
                    hresult("CreateEvent", HRESULT_FROM_WIN32(GetLastError()));
                break;
            }
            if (FAILED(hr = client->SetEventHandle(event))) {
                failure = hresult("SetEventHandle", hr);
                break;
            }
            UINT32 buffer_frames = 0;
            if (FAILED(hr = client->GetBufferSize(&buffer_frames))) {
                failure = hresult("GetBufferSize", hr);
                break;
            }
            report.buffer_frames = buffer_frames;
            REFERENCE_TIME latency = 0;
            if (SUCCEEDED(client->GetStreamLatency(&latency)))
                report.stream_latency_ms = ms_of(latency);
            if (FAILED(hr = client->GetService(IID_PPV_ARGS(&render)))) {
                failure = hresult("IAudioRenderClient", hr);
                break;
            }
            if (FAILED(hr = client->GetService(IID_PPV_ARGS(&clock)))) {
                failure = hresult("IAudioClock", hr);
                break;
            }
            UINT64 frequency = 0;
            if (FAILED(hr = clock->GetFrequency(&frequency)) || !frequency) {
                failure = hresult("IAudioClock::GetFrequency", hr);
                break;
            }
            const AudioFormat out = report.format;
            std::uint64_t written = 0;
            // One block: the callback fills what the buffer can take.
            const auto fill = [&](UINT32 padding) -> HRESULT {
                const UINT32 frames = buffer_frames - padding;
                if (!frames)
                    return S_OK;
                BYTE* data = nullptr;
                HRESULT r = render->GetBuffer(frames, &data);
                if (FAILED(r))
                    return r;
                RenderTiming timing{Clock::now(), padding, written};
                UINT64 at = 0;
                if (SUCCEEDED(clock->GetPosition(&at, nullptr)))
                    timing.clock_queue_ms = std::max(
                        0.0, 1000.0 *
                                 (double(written) -
                                  double(at) * rate / double(frequency)) /
                                 rate);
                const auto before = Clock::now();
                s.callback->render(
                    std::span<float>(reinterpret_cast<float*>(data),
                                     std::size_t(frames) * out.channels),
                    out, timing);
                record(s.callback_us, std::chrono::duration<double, std::micro>(
                                          Clock::now() - before)
                                          .count());
                r = render->ReleaseBuffer(frames, 0);
                if (FAILED(r))
                    return r;
                written += frames;
                UINT64 position = 0;
                if (SUCCEEDED(clock->GetPosition(&position, nullptr))) {
                    const double played =
                        double(position) * rate / double(frequency);
                    record(s.queued_ms,
                           1000.0 * (double(written) - played) / rate);
                }
                return S_OK;
            };
            if (FAILED(hr = fill(0))) {
                failure = hresult("First buffer", hr);
                break;
            }
            DWORD task = 0;
            mmcss = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
            report.mmcss = mmcss != nullptr;
            if (FAILED(hr = client->Start())) {
                failure = hresult("IAudioClient::Start", hr);
                break;
            }
            {
                std::scoped_lock lock(s.mutex);
                s.report = report;
            }
            announce({});
            auto last_wake = Clock::now();
            while (!s.stop.load(std::memory_order_acquire)) {
                const DWORD waited = WaitForSingleObject(event, 200);
                if (waited == WAIT_TIMEOUT)
                    continue;
                if (waited != WAIT_OBJECT_0) {
                    failure = hresult("WaitForSingleObject",
                                      HRESULT_FROM_WIN32(GetLastError()));
                    break;
                }
                const auto wake = Clock::now();
                record(s.wake_ms, std::chrono::duration<double, std::milli>(
                                      wake - last_wake)
                                      .count());
                last_wake = wake;
                ++report.wakeups;
                UINT32 padding = 0;
                if (FAILED(hr = client->GetCurrentPadding(&padding))) {
                    failure = hresult("GetCurrentPadding", hr);
                    break;
                }
                if (padding == 0)
                    ++report.empty_buffer_wakeups;
                if (FAILED(hr = fill(padding))) {
                    failure = hresult("Render block", hr);
                    break;
                }
            }
            client->Stop();
            UINT64 position = 0;
            if (SUCCEEDED(clock->GetPosition(&position, nullptr)))
                report.device_position_frames = std::uint64_t(
                    double(position) * rate / double(frequency) + 0.5);
            report.frames_written = written;
        } while (false);
        report.failure = failure;
        {
            std::scoped_lock lock(s.mutex);
            s.report = report;
        }
    }
    if (mmcss)
        AvRevertMmThreadCharacteristics(mmcss);
    if (event)
        CloseHandle(event);
    if (mix)
        CoTaskMemFree(mix);
    if (SUCCEEDED(com))
        CoUninitialize();
    announce(failure.empty() ? std::string("Audio thread ended early")
                             : failure);
}

} // namespace

WasapiOutput::WasapiOutput(std::unique_ptr<State> state)
    : state_(std::move(state)) {}

WasapiOutput::~WasapiOutput() { stop(); }

std::expected<std::unique_ptr<WasapiOutput>, std::string>
WasapiOutput::start(AudioRenderCallback& callback, WasapiOptions options) {
    auto state = std::make_unique<State>();
    state->callback = &callback;
    state->options = options;
    // Measurements stop at the reserved size: the render thread never
    // allocates (8 minutes or more at the smallest period).
    state->callback_us.reserve(1 << 18);
    state->queued_ms.reserve(1 << 18);
    state->wake_ms.reserve(1 << 18);
    std::promise<std::string> ready;
    auto started = ready.get_future();
    State* raw = state.get();
    raw->thread = std::thread([raw, promise = std::move(ready)]() mutable {
        run(*raw, std::move(promise));
    });
    if (started.wait_for(options.start_timeout) != std::future_status::ready) {
        raw->stop = true;
        raw->thread.join();
        return std::unexpected(std::string("Audio start timed out"));
    }
    auto message = started.get();
    if (!message.empty()) {
        raw->stop = true;
        raw->thread.join();
        return std::unexpected(std::move(message));
    }
    return std::unique_ptr<WasapiOutput>(new WasapiOutput(std::move(state)));
}

void WasapiOutput::stop() {
    if (!state_ || state_->joined)
        return;
    state_->stop = true;
    if (state_->thread.joinable())
        state_->thread.join();
    state_->joined = true;
    std::scoped_lock lock(state_->mutex);
    state_->report.callback_us = summarize(state_->callback_us);
    state_->report.queued_after_ms = summarize(state_->queued_ms);
    // The first interval runs from the start, not from a wakeup.
    auto wakes = state_->wake_ms;
    if (!wakes.empty())
        wakes.erase(wakes.begin());
    state_->report.wake_interval_ms = summarize(std::move(wakes));
}

AudioFormat WasapiOutput::format() const {
    std::scoped_lock lock(state_->mutex);
    return state_->report.format;
}

WasapiReport WasapiOutput::report() const {
    std::scoped_lock lock(state_->mutex);
    return state_->report;
}

} // namespace tdur::audio
