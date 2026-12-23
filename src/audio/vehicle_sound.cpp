#include "tdur/audio/vehicle_sound.hpp"

#include <algorithm>
#include <utility>

namespace tdur::audio {
namespace {

using assets::XmbKind;
using assets::XmbNode;

std::unexpected<VehicleSoundError> fail(VehicleSoundErrorCode code,
                                        std::string detail) {
    return std::unexpected(VehicleSoundError{code, std::move(detail)});
}
std::unexpected<VehicleSoundError> from_xmb(const assets::XmbError& e,
                                            const std::string& where) {
    return fail(VehicleSoundErrorCode::document,
                where + ": " + e.detail + " (offset " +
                    std::to_string(e.offset) + ")");
}

// Field readers: an absent field reads as zero or empty (the DOM lookups
// of 0x007D33B0 return 0 when the node is missing); a present field of
// another type is refused.
template <class T, class Read>
std::expected<T, VehicleSoundError> scalar(const XmbNode& node,
                                           const char* name, Read read) {
    if (!node.has_field(name))
        return T{};
    const auto field = node.field(name);
    if (!field)
        return from_xmb(field.error(), name);
    const auto value = read(*field);
    if (!value)
        return from_xmb(value.error(), name);
    return T(*value);
}
std::expected<std::int32_t, VehicleSoundError> int32(const XmbNode& node,
                                                     const char* name) {
    return scalar<std::int32_t>(node, name,
                                [](const XmbNode& n) { return n.as_int32(); });
}
std::expected<float, VehicleSoundError> single(const XmbNode& node,
                                               const char* name) {
    return scalar<float>(node, name,
                         [](const XmbNode& n) { return n.as_single(); });
}
std::expected<std::uint8_t, VehicleSoundError> boolean(const XmbNode& node,
                                                       const char* name) {
    return scalar<std::uint8_t>(
        node, name, [](const XmbNode& n) { return n.as_boolean(); });
}
std::expected<std::string, VehicleSoundError> text(const XmbNode& node,
                                                   const char* name) {
    if (!node.has_field(name))
        return std::string{};
    const auto field = node.field(name);
    if (!field)
        return from_xmb(field.error(), name);
    const auto value = field->as_string();
    if (!value)
        return from_xmb(value.error(), name);
    return std::string(*value);
}
std::expected<std::optional<XmbNode>, VehicleSoundError>
array(const XmbNode& node, const char* name) {
    if (!node.has_field(name))
        return std::optional<XmbNode>{};
    const auto field = node.field(name);
    if (!field)
        return from_xmb(field.error(), name);
    if (!field->is_array())
        return fail(VehicleSoundErrorCode::invalid_config,
                    std::string(name) + " is not an array");
    return std::optional<XmbNode>(*field);
}
template <class T, class Read>
std::expected<std::vector<T>, VehicleSoundError>
scalars(const XmbNode& node, const char* name, Read read) {
    const auto a = array(node, name);
    if (!a)
        return std::unexpected(a.error());
    std::vector<T> out;
    if (!*a)
        return out;
    for (std::size_t i = 0; i < (*a)->size(); ++i) {
        const auto element = (*a)->at(i);
        if (!element)
            return from_xmb(element.error(), name);
        const auto value = read(*element);
        if (!value)
            return from_xmb(value.error(), name);
        out.push_back(T(*value));
    }
    return out;
}

std::expected<SampleConfig, VehicleSoundError> sample(const XmbNode& node) {
    SampleConfig s;
    const auto get = [&](auto&& value, auto& into) -> bool {
        if (!value)
            return false;
        into = std::move(*value);
        return true;
    };
    std::optional<VehicleSoundError> error;
    const auto take = [&](auto&& value, auto& into) {
        if (!error && !get(value, into))
            error = value.error();
    };
    take(int32(node, "Bank"), s.bank);
    take(int32(node, "SampleID"), s.sample_id);
    take(int32(node, "nWaveIndex"), s.wave_index);
    take(single(node, "fBaseVolume"), s.base_volume);
    take(int32(node, "PanelID"), s.panel_id);
    take(boolean(node, "bIsTrigger"), s.trigger);
    take(boolean(node, "nMustBeLooped"), s.looped);
    take(single(node, "fClipNear"), s.clip_near);
    take(single(node, "fClipFar"), s.clip_far);
    take(single(node, "fRefractionFactor"), s.refraction);
    take(single(node, "fTrackingClipNear"), s.tracking_clip_near);
    take(single(node, "fTrackingClipFar"), s.tracking_clip_far);
    take(single(node, "fTrackingRefractionFactor"), s.tracking_refraction);
    const auto read_single = [](const XmbNode& n) { return n.as_single(); };
    take(scalars<float>(node, "TrackingClippingFactors", read_single),
         s.tracking_clipping_factors);
    take(scalars<float>(node, "PlaybackStateVolume", read_single),
         s.playback_state_volume);
    take(text(node, "sSampleName"), s.name);
    if (error)
        return std::unexpected(*error);

    const auto positions = array(node, "InstancePosition");
    if (!positions)
        return std::unexpected(positions.error());
    if (*positions) {
        for (std::size_t i = 0; i < (*positions)->size(); ++i) {
            const auto p = (*positions)->at(i);
            if (!p)
                return from_xmb(p.error(), "InstancePosition");
            std::array<float, 3> xyz{};
            const char* names[] = {"fX", "fY", "fZ"};
            for (std::size_t c = 0; c < 3; ++c) {
                const auto v = single(*p, names[c]);
                if (!v)
                    return std::unexpected(v.error());
                xyz[c] = *v;
            }
            s.instances.push_back(xyz);
        }
    }
    // 0x007D3AA5: SampleIDs 0x22, 0x23 and 0x24 get two fixed instances.
    if (s.sample_id >= 0x22 && s.sample_id <= 0x24)
        s.instances = {{1.0f, 0.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}};
    if (s.instances.size() > MaxInstances)
        return fail(VehicleSoundErrorCode::out_of_original_bounds,
                    "Sample " + std::to_string(s.sample_id) +
                        " has more instances than the slot holds");

    const auto links = array(node, "Links");
    if (!links)
        return std::unexpected(links.error());
    if (*links) {
        if ((*links)->size() > MaxLinks)
            return fail(VehicleSoundErrorCode::out_of_original_bounds,
                        "Sample " + std::to_string(s.sample_id) +
                            " has more links than the slot holds");
        for (std::size_t i = 0; i < (*links)->size(); ++i) {
            const auto l = (*links)->at(i);
            if (!l)
                return from_xmb(l.error(), "Links");
            PhysicsLink link;
            auto physic = scalars<std::int32_t>(
                *l, "Physic", [](const XmbNode& n) { return n.as_int32(); });
            if (!physic)
                return std::unexpected(physic.error());
            link.physic = std::move(*physic);
            const auto audio = int32(*l, "Audio");
            if (!audio)
                return std::unexpected(audio.error());
            link.audio = *audio;
            auto curve = scalars<float>(*l, "CurveSet", read_single);
            if (!curve)
                return std::unexpected(curve.error());
            link.curve = std::move(*curve);
            s.links.push_back(std::move(link));
        }
    }
    return s;
}

} // namespace

std::expected<VehicleSoundConfig, VehicleSoundError>
VehicleSoundConfig::from_document(const assets::XmbDocument& document) {
    const auto root = document.root();
    if (root.type().name != "CCarConfigExport")
        return fail(VehicleSoundErrorCode::invalid_config,
                    "Root is " + root.type().name + ", not CCarConfigExport");
    VehicleSoundConfig config;
    auto files = scalars<std::string>(
        root, "SampleFiles", [](const XmbNode& n) { return n.as_string(); });
    if (!files)
        return std::unexpected(files.error());
    config.sample_files = std::move(*files);
    const auto car = int32(root, "nCarID");
    if (!car)
        return std::unexpected(car.error());
    config.car_id = *car;
    const auto reverb = int32(root, "nReverbInternal");
    if (!reverb)
        return std::unexpected(reverb.error());
    config.reverb_internal = *reverb;
    const auto samples = array(root, "SamplesConfig");
    if (!samples)
        return std::unexpected(samples.error());
    if (*samples) {
        for (std::size_t i = 0; i < (*samples)->size(); ++i) {
            const auto node = (*samples)->at(i);
            if (!node)
                return from_xmb(node.error(), "SamplesConfig");
            if (node->type().kind != XmbKind::structure)
                return fail(VehicleSoundErrorCode::invalid_config,
                            "SamplesConfig elements are not structures");
            auto s = sample(*node);
            if (!s)
                return std::unexpected(s.error());
            config.samples.push_back(std::move(*s));
        }
    }
    return config;
}

std::expected<float, VehicleSoundError>
evaluate_curve_7d31a0(std::span<const float> curve, std::size_t points,
                      float x) {
    if (points == 0 || curve.size() < points * 2)
        return fail(VehicleSoundErrorCode::out_of_original_bounds,
                    "Curve has no point to read");
    const auto X = [&](std::size_t k) { return curve[2 * k]; };
    const auto Y = [&](std::size_t k) { return curve[2 * k + 1]; };
    for (std::size_t k = 0; k + 1 < points; ++k) {
        // COMISS x, X[k]; JC: skip when x < X[k] or unordered.
        if (!(x >= X(k)))
            continue;
        // COMISS X[k+1], x; JA: interpolate when X[k+1] > x.
        if (X(k + 1) > x) {
            const float slope = (Y(k + 1) - Y(k)) / (X(k + 1) - X(k));
            const float run = x - X(k);
            const float scaled = slope * run;
            return scaled + Y(k);
        }
    }
    // COMISS X[0], x; JBE: below the first point only when X[0] > x.
    if (X(0) > x)
        return Y(0);
    // COMISS x, X[n-1]; JC: 1.0 when x < X[n-1] or unordered.
    if (!(x >= X(points - 1)))
        return 1.0f;
    return Y(points - 1);
}

SampleClip select_clip_7d2e20(const SampleConfig& sample, bool tracking,
                              std::int32_t view) {
    if (!tracking)
        return {sample.clip_near, sample.clip_far, sample.refraction, 1.0f};
    SampleClip clip = view == 6 ? SampleClip{sample.clip_near, sample.clip_far,
                                             sample.refraction, 1.0f}
                                : SampleClip{sample.tracking_clip_near,
                                             sample.tracking_clip_far,
                                             sample.tracking_refraction, 0.0f};
    // CMP view, count; JGE: signed. A negative view would index before the
    // factors in the original; it is not applied here.
    if (view >= 0 &&
        std::size_t(view) < sample.tracking_clipping_factors.size()) {
        const float factor =
            sample.tracking_clipping_factors[std::size_t(view)];
        clip.near_distance = clip.near_distance * factor;
        clip.far_distance = clip.far_distance * factor;
    }
    return clip;
}

std::expected<SampleMix, VehicleSoundError>
mix_sample_instance_7d2e20(const SampleConfig& sample, std::size_t instance,
                           const SampleMixInputs& inputs) {
    if (instance >= sample.instances.size() || instance >= MaxInstances)
        return fail(VehicleSoundErrorCode::out_of_original_bounds,
                    "Instance index past the sample's instances");
    SampleMix mix;
    if (inputs.distance_squared) {
        const auto clip =
            select_clip_7d2e20(sample, inputs.tracking, inputs.view);
        const float far2 = clip.far_distance * clip.far_distance;
        // COMISS far2, d2; JBE: closed when far2 <= d2 or unordered.
        if (!(far2 > *inputs.distance_squared)) {
            mix.distance_gated = true;
            return mix;
        }
    }
    const float panel = sample.panel_id >= 0 && sample.panel_id < 4
                            ? inputs.panel_volumes[std::size_t(sample.panel_id)]
                            : 0.0f;
    float volume = sample.base_volume * panel;
    float pitch = 1.0f;
    const std::uint32_t flags = inputs.playback_flags[instance];
    for (std::size_t bit = 0; bit < PlaybackStateBits; ++bit) {
        if (!(flags & (1U << bit)))
            continue;
        if (bit >= sample.playback_state_volume.size())
            return fail(VehicleSoundErrorCode::out_of_original_bounds,
                        "Playback flag past PlaybackStateVolume");
        volume = sample.playback_state_volume[bit] * volume;
    }
    // MOVSS XMM3, [0x00F416D4] (0.01); COMISS volume, XMM3; JBE skips.
    if (volume > 0.01f) {
        for (const auto& link : sample.links) {
            if (instance >= link.physic.size())
                return fail(VehicleSoundErrorCode::out_of_original_bounds,
                            "Link has no Physic entry for the instance");
            const auto index = link.physic[instance];
            if (index < 0 || std::size_t(index) >= inputs.parameters.size())
                return fail(VehicleSoundErrorCode::missing_input,
                            "Parameter " + std::to_string(index) +
                                " is not supplied");
            const auto y =
                evaluate_curve_7d31a0(link.curve, link.points(),
                                      inputs.parameters[std::size_t(index)]);
            if (!y)
                return std::unexpected(y.error());
            if (link.audio == 0)
                pitch = pitch * *y;
            else
                volume = volume * *y;
        }
        volume = inputs.master_volume * volume;
    }
    mix.volume = volume;
    mix.pitch = pitch;
    // COMISS 0.01, volume; JA stop. COMISS [0x00F4167C] (0.001), pitch.
    if (!sample.trigger)
        mix.plays = !(0.01f > volume) && !(0.001f > pitch);
    return mix;
}

std::size_t active_instances_7d2e20(const SampleConfig& sample, bool tracking) {
    // 0x007D2E20 returns at once when slot + 0xF4 (PlaybackStateVolume) is
    // null; an empty array is taken as null here.
    if (sample.playback_state_volume.empty())
        return 0;
    const auto count = std::min(sample.instances.size(), MaxInstances);
    return tracking ? count : std::min<std::size_t>(count, 1);
}

std::vector<std::int32_t> sample_parameters(const SampleConfig& sample) {
    std::vector<std::int32_t> out;
    for (const auto& link : sample.links)
        out.insert(out.end(), link.physic.begin(), link.physic.end());
    std::ranges::sort(out);
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

} // namespace tdur::audio
