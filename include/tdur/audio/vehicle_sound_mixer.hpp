#pragma once

#include "tdur/audio/vehicle_sound.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::audio {

// Player of a vehicle's sound configuration (vehicle_sound_mixer.md).
//
// The volume and pitch of each sample instance are those of the original
// routine 0x007D2E20 (mix_sample_instance_7d2e20). Everything after that is
// a NEW POLICY of this project, because the game's voice code (0x00613640
// volume, 0x00613660 pitch, DirectSound buffers, 3D placement) lies in the
// protected range and is not read:
// - volume is a linear amplitude gain, pitch a playback-rate ratio;
// - a looped instance starts at frame (instance * length) / count, the
//   offset 0x007D2CD0 passes on its first play (0x00613EA0, not read);
// - resampling is linear interpolation; gain and rate move linearly across
//   each rendered block (no step between blocks), a stopped voice fades
//   out over one block and restarts from its start offset;
// - no 3D: a mono source goes equally to the first two output channels,
//   other channels stay silent; no distance gate unless the host gives a
//   listener distance; optional synthetic road mix (nReverbInternal is
//   ignored);
// - the sum is multiplied by master_gain and saturated to [-1, 1]; a NaN
//   left by an overflow becomes silence (counted);
// - a trigger whose pitch falls under 0.001 fades out like a stopped voice.
// Modern refusal: a block where a sounding voice has a volume, pitch or
// gain that is not finite is refused before any voice changes.
struct MixerWave {
    std::vector<float> samples; // Mono, nominally [-1, 1].
    std::uint32_t sample_rate{};
};

struct VehicleSoundMixerConfig {
    std::uint32_t output_rate = 48000;
    std::uint32_t output_channels = 2;
    float master_gain = 1.0f;
    // Parameter indices the host feeds. A sample (looped or trigger) whose
    // links read any other index is not played (no value is invented).
    std::vector<std::int32_t> supplied_parameters{ParameterEngineRpm,
                                                  ParameterEngineTorque};
    std::array<float, 4> panel_volumes{1, 1, 1, 1};
    bool tracking{};
    std::int32_t view{};
};

enum class MixerSampleStatus {
    looping,                // Played continuously, as 0x007D2E20 decides.
    trigger,                // One-shot on host request.
    common_bank_not_loaded, // Bank 1: Common.bnk waves are not loaded.
    parameter_not_supplied,
    no_instance,
    no_wave,
};

struct MixerSampleInfo {
    std::size_t index{}; // In VehicleSoundConfig::samples.
    std::string name;
    std::size_t wave{}; // In the car's SampleFiles.
    MixerSampleStatus status{};
};

// Native-client synthesis, independent of any bank's SampleFiles.
struct RoadSound {
    float speed{}, scrub{}, wind{}, traffic{}, traffic_hz{}, pan{}, impact{},
        room{};
    uint32_t event{};
};
struct MixerControls {
    RoadSound road{};
    std::array<float, ParameterCount> parameters{};
    std::array<std::uint32_t, MaxInstances> playback_flags{};
    float master_volume = 1.0f;
};

struct MixerStats {
    std::uint64_t frames{};
    std::uint64_t blocks{};
    std::uint64_t clipped_samples{};
    std::uint64_t non_finite_samples{}; // NaN sums written as silence.
    std::uint64_t voice_starts{};
    std::uint64_t voice_stops{};
    std::uint32_t max_active_voices{};
    float peak{};
};

// Volume and pitch of one voice for the last rendered block.
struct VoiceState {
    std::size_t sample{};
    std::size_t instance{};
    bool active{};
    float gain{};
    double rate{}; // Source frames per output frame.
    double position{};
};

class VehicleSoundMixer {
  public:
    // car_waves follow the car's SampleFiles order (bank other than 1).
    [[nodiscard]] static std::expected<VehicleSoundMixer, VehicleSoundError>
    create(const VehicleSoundConfig& config, std::vector<MixerWave> car_waves,
           VehicleSoundMixerConfig mixer = {});

    [[nodiscard]] std::span<const MixerSampleInfo> samples() const noexcept {
        return infos_;
    }
    [[nodiscard]] const VehicleSoundMixerConfig& config() const noexcept {
        return mixer_;
    }
    void set_controls(const MixerControls& controls) { controls_ = controls; }
    [[nodiscard]] const MixerControls& controls() const noexcept {
        return controls_;
    }
    // Starts a trigger sample (bIsTrigger) by its sSampleName from its
    // first frame; false when no such trigger sample has a wave.
    bool trigger(std::string_view name);

    // Adds nothing: overwrites `interleaved` (frames * output_channels).
    // On refusal the buffer is silent and no voice has changed.
    [[nodiscard]] std::expected<void, VehicleSoundError>
    render(std::span<float> interleaved);

    [[nodiscard]] const MixerStats& stats() const noexcept { return stats_; }
    [[nodiscard]] std::span<const VoiceState> voices() const noexcept {
        return voices_;
    }

  private:
    struct Voice {
        std::size_t info{}; // Index in infos_.
        std::size_t instance{};
        bool active{};
        bool stopping{};
        float gain{};
        double rate{};
        double position{};
        float target_gain{};
        double target_rate{};
    };
    VehicleSoundConfig config_;
    std::vector<MixerWave> waves_;
    VehicleSoundMixerConfig mixer_;
    std::vector<MixerSampleInfo> infos_;
    std::vector<Voice> voice_slots_;
    std::vector<VoiceState> voices_;
    std::vector<SampleMix> mixes_; // One per voice, filled by render().
    MixerControls controls_;
    MixerStats stats_;
    void add_road(std::span<float> out);
    std::vector<std::array<float, 2>> echoes_;
    size_t echo_at_{};
    uint32_t seed_ = 0x63214u, event_{};
    float breeze_{}, rolling_{}, thump_{}, strike_{}, phase_{}, squeal_{};
    float speed_{}, scrub_{}, wind_{}, other_{}, pan_{};
};

} // namespace tdur::audio
