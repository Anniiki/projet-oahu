#pragma once

#include "tdur/assets/xmb_document.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tdur::audio {

// Vehicle sound model of the game (vehicle_sound.md), read in the readable
// code of TestDriveUnlimited.exe PC MC 1.66 A (SHA-256 3e371d49...9a30):
//
// - 0x007D33B0 reads one SampleCInfo of CarVSTConfig.xmb into a sample
//   slot (0x120 bytes, 0x2B slots per vehicle);
// - 0x007D4C20 fills the parameter block the curves read (owner + 0x10);
// - 0x007D2E20 computes, for each instance of a sample, its volume and
//   pitch from that block and decides whether it plays (0x007D45E0 calls
//   it for every slot but 0x26 at each update).
//
// The final conversion of volume and pitch for the voice (0x00613640,
// 0x00613660), the 3D placement and the decoder lie in the protected range
// and are not read; the players of this project declare their own policy.

// Parameter block of 0x007D4C20 (float index = byte offset / 4 from owner
// + 0x10, the index a PhysicsLinks.Physic entry selects).
inline constexpr std::size_t ParameterCount = 49;
// Index 0: vehicle + 0x32C. Index 3: vehicle + 0x334. Their meaning is not
// read (vehicle physics, protected range); in the data, the largest |x| of
// the index-3 curves equals Torque_Nm of TDU_CarPhysicsData for 8 of 10
// cars checked and the index-0 curves end at Red_Line, so the clients feed
// engine speed (rpm) and engine torque (N m) there (corroboration, not a
// routine).
inline constexpr std::size_t ParameterEngineRpm = 0;
inline constexpr std::size_t ParameterEngineTorque = 3;
// Indices 44..47 hold the per-instance playback flags (owner + 0xC0, bit
// fields) and 48 the master volume (owner + 0xD0, set to 1.0 by
// 0x007D4C20); SampleMixInputs carries them apart from the float block.

// Limits of the original slot: 4 instances (+0x50..+0x8F), 5 links
// (+0xA4..+0xF3), 6 playback-state bits tested by 0x007D2E20.
inline constexpr std::size_t MaxInstances = 4;
inline constexpr std::size_t MaxLinks = 5;
inline constexpr std::size_t PlaybackStateBits = 6;
// SampleCInfo.Bank value that selects the common wave table (0x010E7C50,
// filled from Common.bnk by 0x007D3D60); any other value selects the car's
// own SampleFiles.
inline constexpr std::int32_t CommonBank = 1;

enum class VehicleSoundErrorCode {
    document,
    invalid_config,
    out_of_original_bounds,
    missing_input,
};

struct VehicleSoundError {
    VehicleSoundErrorCode code{};
    std::string detail;
};

// One PhysicsLinks record (slot + 0xA4 + 0x10 n: Physic, Audio, point
// count = CurveSet size / 2, CurveSet).
struct PhysicsLink {
    std::vector<std::int32_t> physic; // Parameter index, per instance.
    std::int32_t audio{};             // 0 multiplies pitch, else volume.
    std::vector<float> curve;         // x0, y0, x1, y1, ...
    [[nodiscard]] std::size_t points() const noexcept {
        return curve.size() / 2;
    }
};

// One SampleCInfo. A field missing from the document reads as zero or
// empty, as the DOM lookups of 0x007D33B0 return.
struct SampleConfig {
    std::int32_t bank{};
    std::int32_t sample_id{};
    std::int32_t wave_index{};
    std::vector<PhysicsLink> links;
    float base_volume{};
    std::int32_t panel_id{};
    std::uint8_t trigger{};
    std::uint8_t looped{};
    std::vector<std::array<float, 3>> instances;
    float clip_near{};
    float clip_far{};
    float refraction{};
    float tracking_clip_near{};
    float tracking_clip_far{};
    float tracking_refraction{};
    std::vector<float> tracking_clipping_factors;
    std::vector<float> playback_state_volume;
    std::string name;
};

// CCarConfigExport (CarVSTConfig.xmb of <car>_audio.bnk).
struct VehicleSoundConfig {
    std::vector<std::string> sample_files;
    std::int32_t car_id{};
    std::vector<SampleConfig> samples;
    std::int32_t reverb_internal{};

    // Refused when the root is not CCarConfigExport, a field has another
    // type, or a sample exceeds the slot (more than 4 instances or 5 links:
    // the original writes past it, modern refusal). SampleIDs 0x22..0x24
    // get the two instances (+1, 0, 0) and (-1, 0, 0) that 0x007D3AA5
    // writes over InstancePosition.
    [[nodiscard]] static std::expected<VehicleSoundConfig, VehicleSoundError>
    from_document(const assets::XmbDocument& document);
};

// Curve lookup of 0x007D31A0..0x007D322C, single precision as the
// original: the first segment k with x[k] <= x < x[k+1] interpolates
// ((y[k+1] - y[k]) / (x[k+1] - x[k])) * (x - x[k]) + y[k]; otherwise
// y[0] if x[0] > x, 1.0 unless x >= x[n-1], else y[n-1]. A finite x in
// [x[0], x[n-1]) always meets a rising segment, so 1.0 is only reached by
// a NaN input. points == 0 is refused (the original reads before the
// array).
[[nodiscard]] std::expected<float, VehicleSoundError>
evaluate_curve_7d31a0(std::span<const float> curve, std::size_t points,
                      float x);

// Clip distances chosen by 0x007D2E20 into slot + 0x108..+0x114.
struct SampleClip {
    float near_distance{};
    float far_distance{};
    float refraction{};
    float weight{}; // +0x114: 1.0, or 0.0 for the tracking distances.
};
// tracking: params + 0x124 (non-zero); view: params + 0x120.
[[nodiscard]] SampleClip select_clip_7d2e20(const SampleConfig& sample,
                                            bool tracking, std::int32_t view);

struct SampleMixInputs {
    // The float parameter block from owner + 0x10 (index = Physic value).
    std::span<const float> parameters;
    // Owner + 0xC0 + 4 i: playback flags of instance i (bits 0..5).
    std::array<std::uint32_t, MaxInstances> playback_flags{};
    // Owner + 0xD0.
    float master_volume = 1.0f;
    // Owner + 0x160: one volume per PanelID 0..3; other ids read 0.
    std::array<float, 4> panel_volumes{1, 1, 1, 1};
    // Squared distance from the listener to the instance; empty skips the
    // distance gate (no listener position given).
    std::optional<float> distance_squared;
    bool tracking{};
    std::int32_t view{};
};

struct SampleMix {
    float volume{}; // slot + 0x100
    float pitch{};  // slot + 0x104
    bool distance_gated{};
    // 0x007D2E20 asks this non-trigger instance to play (state 1); false
    // means stop (state 2). Always false for a trigger sample, whose state
    // is set elsewhere (0x007D29A0).
    bool plays{};
};

// One instance of one sample, as 0x007D2E20 computes it: volume =
// fBaseVolume * panel volume, times PlaybackStateVolume[k] for each flag
// bit k (0..5) of playback_flags[instance]; then, only if volume > 0.01,
// volume or pitch times each link's curve at parameters[Physic[instance]],
// then volume times master_volume. A non-trigger instance stops if volume
// < 0.01 or pitch < 0.001, or if the distance gate (far distance squared
// <= distance squared) closes it first. Indexing past the arrays
// (instance, Physic, PlaybackStateVolume, parameters) is refused instead
// of read.
[[nodiscard]] std::expected<SampleMix, VehicleSoundError>
mix_sample_instance_7d2e20(const SampleConfig& sample, std::size_t instance,
                           const SampleMixInputs& inputs);

// Instances 0x007D2E20 evaluates: none without InstancePosition (its loop
// runs InstancePosition-count times) or without PlaybackStateVolume (it
// returns when slot + 0xF4 is null; an empty array counts as null here),
// all of them while tracking (params + 0x124 non-zero), otherwise only the
// first; the others are stopped.
[[nodiscard]] std::size_t active_instances_7d2e20(const SampleConfig& sample,
                                                  bool tracking);

// Parameter indices a sample's links read (sorted, unique).
[[nodiscard]] std::vector<std::int32_t>
sample_parameters(const SampleConfig& sample);

} // namespace tdur::audio
