#include "tdur/audio/vehicle_sound_mixer.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace tdur::audio {
namespace {

std::unexpected<VehicleSoundError> fail(VehicleSoundErrorCode code,
                                        std::string detail) {
    return std::unexpected(VehicleSoundError{code, std::move(detail)});
}

constexpr double MaxRate = 64.0;

} // namespace

std::expected<VehicleSoundMixer, VehicleSoundError>
VehicleSoundMixer::create(const VehicleSoundConfig& config,
                          std::vector<MixerWave> car_waves,
                          VehicleSoundMixerConfig mixer) {
    if (mixer.output_rate < 8000 || mixer.output_rate > 384000)
        return fail(VehicleSoundErrorCode::invalid_config,
                    "Output rate outside 8000..384000");
    if (mixer.output_channels < 1 || mixer.output_channels > 8)
        return fail(VehicleSoundErrorCode::invalid_config,
                    "Output channels outside 1..8");
    if (!(mixer.master_gain >= 0.0f) || !std::isfinite(mixer.master_gain))
        return fail(VehicleSoundErrorCode::invalid_config,
                    "Master gain must be finite and not negative");
    for (const auto p : mixer.supplied_parameters)
        if (p < 0 || std::size_t(p) >= ParameterCount)
            return fail(VehicleSoundErrorCode::invalid_config,
                        "Supplied parameter outside the block");
    VehicleSoundMixer out;
    out.config_ = config;
    out.waves_ = std::move(car_waves);
    out.mixer_ = std::move(mixer);
    out.echoes_.resize(size_t(out.mixer_.output_rate) * 43 / 1000);
    const auto supplied = [&](std::int32_t p) {
        return std::ranges::find(out.mixer_.supplied_parameters, p) !=
               out.mixer_.supplied_parameters.end();
    };
    for (std::size_t i = 0; i < out.config_.samples.size(); ++i) {
        const auto& s = out.config_.samples[i];
        MixerSampleInfo info;
        info.index = i;
        info.name = s.name;
        info.wave = s.wave_index >= 0 ? std::size_t(s.wave_index) : 0;
        std::size_t instances = 0;
        // Looped or trigger, a sample whose links read a parameter the host
        // does not feed is not played: no value is invented for it.
        const bool all_supplied =
            std::ranges::all_of(sample_parameters(s), supplied);
        if (s.bank == CommonBank) {
            info.status = MixerSampleStatus::common_bank_not_loaded;
        } else if (s.wave_index < 0 || info.wave >= out.waves_.size() ||
                   out.waves_[info.wave].samples.empty() ||
                   out.waves_[info.wave].sample_rate == 0) {
            info.status = MixerSampleStatus::no_wave;
        } else if (s.trigger) {
            instances = s.instances.empty() ? 0 : 1;
            if (!instances)
                info.status = MixerSampleStatus::no_instance;
            else if (!all_supplied)
                info.status = MixerSampleStatus::parameter_not_supplied;
            else
                info.status = MixerSampleStatus::trigger;
        } else {
            instances = active_instances_7d2e20(s, out.mixer_.tracking);
            if (instances == 0)
                info.status = MixerSampleStatus::no_instance;
            else if (!all_supplied)
                info.status = MixerSampleStatus::parameter_not_supplied;
            else
                info.status = MixerSampleStatus::looping;
        }
        if (info.status != MixerSampleStatus::looping &&
            info.status != MixerSampleStatus::trigger)
            instances = 0;
        for (std::size_t k = 0; k < instances; ++k) {
            Voice v;
            v.info = out.infos_.size();
            v.instance = k;
            out.voice_slots_.push_back(v);
        }
        out.infos_.push_back(std::move(info));
    }
    out.voices_.resize(out.voice_slots_.size());
    out.mixes_.resize(out.voice_slots_.size());
    return out;
}

bool VehicleSoundMixer::trigger(std::string_view name) {
    bool started = false;
    for (auto& v : voice_slots_) {
        const auto& info = infos_[v.info];
        if (info.status != MixerSampleStatus::trigger || info.name != name)
            continue;
        v.active = true;
        v.stopping = false;
        v.position = 0;
        v.gain = 0;
        v.rate = double(waves_[info.wave].sample_rate) / mixer_.output_rate;
        ++stats_.voice_starts;
        started = true;
    }
    return started;
}

std::expected<void, VehicleSoundError>
VehicleSoundMixer::render(std::span<float> interleaved) {
    std::ranges::fill(interleaved, 0.0f); // Silent also when refused.
    const std::size_t channels = mixer_.output_channels;
    if (interleaved.size() % channels)
        return fail(VehicleSoundErrorCode::invalid_config,
                    "Buffer is not a whole number of frames");
    const auto& road = controls_.road;
    for (auto v : {road.speed, road.scrub, road.wind, road.traffic,
                   road.traffic_hz, road.pan, road.impact, road.room})
        if (!std::isfinite(v))
            return fail(VehicleSoundErrorCode::missing_input,
                        "Non-finite road sound");
    const std::size_t frames = interleaved.size() / channels;
    for (const auto p : mixer_.supplied_parameters)
        if (!std::isfinite(controls_.parameters[std::size_t(p)]))
            return fail(VehicleSoundErrorCode::missing_input,
                        "Parameter " + std::to_string(p) + " is not finite");
    if (!std::isfinite(controls_.master_volume))
        return fail(VehicleSoundErrorCode::missing_input,
                    "Master volume is not finite");
    SampleMixInputs inputs;
    inputs.parameters = controls_.parameters;
    inputs.playback_flags = controls_.playback_flags;
    inputs.master_volume = controls_.master_volume;
    inputs.panel_volumes = mixer_.panel_volumes;
    inputs.tracking = mixer_.tracking;
    inputs.view = mixer_.view;
    const std::size_t out_channels = std::min<std::size_t>(channels, 2);
    std::uint32_t active = 0;

    // First pass: volume and pitch of every voice (0x007D2E20), checked
    // before any voice changes, so that a refused block leaves the player
    // as it was and the buffer silent.
    for (std::size_t n = 0; n < voice_slots_.size(); ++n) {
        const auto& v = voice_slots_[n];
        const auto& info = infos_[v.info];
        const auto mix = mix_sample_instance_7d2e20(config_.samples[info.index],
                                                    v.instance, inputs);
        if (!mix)
            return std::unexpected(mix.error());
        // Modern refusal: a voice that would sound with a volume, pitch or
        // gain that is not finite (NaN or infinite curve point or base
        // volume, overflow) is refused. 0x007D2E20 asks such a voice to
        // play (NaN fails its comparisons) and hands the value to the voice
        // code of the protected range, whose effect is not read.
        const bool used =
            info.status == MixerSampleStatus::looping ? mix->plays : v.active;
        if (used &&
            (!std::isfinite(mix->volume) || !std::isfinite(mix->pitch) ||
             !std::isfinite(mix->volume * mixer_.master_gain)))
            return fail(VehicleSoundErrorCode::invalid_config,
                        "Sample " + std::to_string(info.index) + " (" +
                            info.name + ") instance " +
                            std::to_string(v.instance) +
                            ": volume or pitch is not finite");
        mixes_[n] = *mix;
    }

    for (std::size_t n = 0; n < voice_slots_.size(); ++n) {
        auto& v = voice_slots_[n];
        const auto& info = infos_[v.info];
        const auto& sample = config_.samples[info.index];
        const auto& wave = waves_[info.wave];
        const double rate_ratio = double(wave.sample_rate) / mixer_.output_rate;
        const auto* mix = &mixes_[n];
        const bool looped =
            info.status == MixerSampleStatus::looping && sample.looped != 0;
        if (info.status == MixerSampleStatus::looping) {
            if (mix->plays) {
                v.target_gain = mix->volume * mixer_.master_gain;
                // Guard of this player: at most MaxRate source frames per
                // output frame (the TT curves stay at or below 2.0).
                v.target_rate =
                    std::min(double(mix->pitch) * rate_ratio, MaxRate);
                v.stopping = false;
                if (!v.active) {
                    const auto count = std::max<std::size_t>(
                        active_instances_7d2e20(sample, mixer_.tracking), 1);
                    v.active = true;
                    v.gain = 0;
                    v.rate = v.target_rate;
                    v.position =
                        looped
                            ? double(v.instance * wave.samples.size() / count)
                            : 0.0;
                    ++stats_.voice_starts;
                }
            } else if (v.active) {
                v.target_gain = 0;
                v.target_rate = v.rate;
                v.stopping = true;
            }
        } else if (v.active) {
            // Trigger: volume and pitch of 0x007D2E20, its links reading
            // supplied parameters only. Policy of this player: under the
            // pitch threshold 0x007D2E20 applies to the other samples
            // (0.001), the voice fades out, as a stopped looped voice (a
            // rate of zero or less would hold or rewind the wave).
            if (mix->pitch >= 0.001f) {
                v.target_gain = mix->volume * mixer_.master_gain;
                v.target_rate =
                    std::min(double(mix->pitch) * rate_ratio, MaxRate);
            } else {
                v.target_gain = 0;
                v.target_rate = v.rate;
                v.stopping = true;
            }
        }
        if (!v.active) {
            voices_[n] = {info.index, v.instance, false, 0.0f, 0.0, 0.0};
            continue;
        }
        ++active;
        const auto& s = wave.samples;
        const double length = double(s.size());
        const float g0 = v.gain, g1 = v.target_gain;
        const double r0 = v.rate, r1 = v.target_rate;
        for (std::size_t f = 0; f < frames; ++f) {
            const double t = double(f + 1) / double(frames);
            const float g = g0 + (g1 - g0) * float(t);
            const double r = r0 + (r1 - r0) * t;
            const auto i = std::size_t(v.position);
            const double frac = v.position - double(i);
            const float a = s[i];
            const float b =
                i + 1 < s.size() ? s[i + 1] : (looped ? s[0] : 0.0f);
            const float value = (a + (b - a) * float(frac)) * g;
            for (std::size_t c = 0; c < out_channels; ++c)
                interleaved[f * channels + c] += value;
            v.position += r;
            if (v.position >= length) {
                if (looped) {
                    v.position = std::fmod(v.position, length);
                } else {
                    v.active = false;
                    ++stats_.voice_stops;
                    break;
                }
            }
        }
        v.gain = g1;
        v.rate = r1;
        if (v.active && v.stopping) {
            v.active = false;
            v.stopping = false;
            ++stats_.voice_stops;
        }
        voices_[n] = {info.index, v.instance, v.active,
                      v.gain,     v.rate,     v.position};
    }
    if (frames)
        add_road(interleaved);
    for (auto& x : interleaved) {
        // Last guard: finite gains can still overflow in a ramp or a sum
        // (inf - inf); such a sample leaves as silence and is counted, an
        // infinity is saturated below. Nothing non-finite leaves.
        if (std::isnan(x)) {
            x = 0.0f;
            ++stats_.non_finite_samples;
            continue;
        }
        const float a = std::abs(x);
        stats_.peak = std::max(stats_.peak, std::min(a, 1.0f));
        if (a > 1.0f) {
            x = x > 0 ? 1.0f : -1.0f;
            ++stats_.clipped_samples;
        }
    }
    stats_.frames += frames;
    ++stats_.blocks;
    stats_.max_active_voices = std::max(stats_.max_active_voices, active);
    return {};
}

// Keep the phases, filters and cross-fed delay between audio requests.
// No allocation, locks, files or host random generator on this path.
void VehicleSoundMixer::add_road(std::span<float> out) {
    const auto& r = controls_.road;
    auto unit = [](float v) { return std::clamp(v, 0.f, 1.f); };
    if (r.event != event_) {
        event_ = r.event;
        strike_ = unit(r.impact);
    }
    const auto channels = mixer_.output_channels;
    const float dt = 1.f / float(mixer_.output_rate);
    const float decay = std::exp(-13.f * dt);
    const float gain = mixer_.master_gain * unit(controls_.master_volume);
    const float wet = unit(r.room);
    const auto approach = [dt](float& a, float b) { a += (b - a) * (80 * dt); };
    const auto wave = [](float& phase, float step) {
        phase += step;
        phase -= std::floor(phase);
        return std::sin(6.283185307f * phase);
    };
    for (size_t base = 0; base < out.size(); base += channels) {
        approach(speed_, unit(r.speed));
        approach(wind_, unit(r.wind));
        approach(scrub_, unit(r.scrub));
        approach(other_, unit(r.traffic));
        approach(pan_, std::clamp(r.pan, -1.f, 1.f));
        seed_ = 1664525u * seed_ + 1013904223u;
        const float noise = float(seed_ >> 8) / 8388608.f - 1.f;
        breeze_ += (noise - breeze_) * 1150.f * dt;
        rolling_ += (noise - rolling_) * 6100.f * dt;
        thump_ += (noise - thump_) * 730.f * dt;
        const float tyres =
            .095f * speed_ * (rolling_ - breeze_) +
            .047f * scrub_ *
                wave(squeal_, dt * (720.f + 115.f * rolling_ + 185.f * speed_));
        const float crash = strike_ * (1.15f * thump_ + .22f * rolling_);
        strike_ *= decay;
        if (strike_ < 1.e-7f)
            strike_ = 0;
        const float fundamental =
            wave(phase_, dt * std::clamp(r.traffic_hz, 35.f, 420.f));
        const float traffic = .061f * other_ * fundamental *
                              (.75f + .25f * std::cos(12.5663706f * phase_));
        const auto delayed = echoes_[echo_at_];
        for (unsigned c = 0; c < std::min(channels, 2u); ++c) {
            const auto idx = base + c;
            const float p = channels == 1 ? 0.f : (c ? pan_ : -pan_);
            out[idx] += gain * (tyres + .28f * wind_ * breeze_ + crash +
                                traffic * (1.f + p));
            const float tail = delayed[channels == 1 ? 0u : 1u - c];
            const float dry =
                std::isfinite(out[idx]) ? std::clamp(out[idx], -1.f, 1.f) : 0.f;
            echoes_[echo_at_][c] = dry + tail * .37f;
            out[idx] += unit(controls_.master_volume) * wet * .21f * tail;
        }
        if (++echo_at_ == echoes_.size())
            echo_at_ = 0;
    }
}

} // namespace tdur::audio
