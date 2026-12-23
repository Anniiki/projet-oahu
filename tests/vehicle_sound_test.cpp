// Vehicle sound model of 0x007D33B0 / 0x007D2E20: synthetic configurations
// built with tests/fixtures/xmb_fixture.hpp (invented names and values).
// Expected values are computed by hand in the comments. Optional:
// --official-root <Euro/Bnk> reads every car audio bank, read-only.
#include "fixtures/xmb_fixture.hpp"
#include "tdur/assets/bank_archive.hpp"
#include "tdur/assets/xmb_document.hpp"
#include "tdur/audio/vehicle_sound.hpp"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
#include <map>
#include <string>
#include <vector>

using namespace tdur::audio;
using tdur::assets::XmbDocument;
using tdur::fixtures::Bytes;
using tdur::fixtures::XmbBuilder;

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
bool near_value(float a, double b, double tolerance = 1e-6) {
    return std::abs(double(a) - b) <= tolerance;
}

// ---- Synthetic CarVSTConfig documents ------------------------------------

struct LinkSpec {
    std::vector<std::int32_t> physic;
    std::int32_t audio{};
    std::vector<float> curve;
};
struct SampleSpec {
    std::int32_t bank = 2, id = 0, wave = 0;
    std::vector<LinkSpec> links;
    float volume = 1.0f;
    std::int32_t panel = 1;
    std::uint8_t trigger = 0, looped = 1;
    std::vector<std::array<float, 3>> positions{{0, 0, 2}};
    float clip_near = 2.0f, clip_far = 40.0f, refraction = 0.5f;
    float tracking_near = 4.0f, tracking_far = 8.0f, tracking_refraction = 0.5f;
    std::vector<float> tracking_factors{1.5f, 1.5f, 1, 2.5f, 2, 2, 1};
    std::vector<float> state_volume{1, 1, 1, 1, 1, 1};
    std::string name;
};

struct CarSchema {
    std::uint32_t int32, string, boolean, single, root, links, sample, position;
};
CarSchema car_schema(XmbBuilder& b, bool bank_as_single = false) {
    CarSchema s{};
    s.int32 = b.int32();
    s.string = b.string();
    s.boolean = b.boolean();
    s.single = b.single();
    constexpr auto A = XmbBuilder::Array;
    // Word layout: root (4 members) at 8, links (3) at 18, sample (18) at
    // 26, position (3) at 64: the order of the game's documents.
    s.root = b.next_word();
    s.links = s.root + 2 + 8;
    s.sample = s.links + 2 + 6;
    s.position = s.sample + 2 + 36;
    b.type("CCarConfigExport", XmbBuilder::structure(4, 24), 12,
           {{"SampleFiles", s.string | A},
            {"nCarID", s.int32},
            {"SamplesConfig", s.sample | A},
            {"nReverbInternal", s.int32}});
    b.type("PhysicsLinks", XmbBuilder::structure(3, 20), 10,
           {{"Physic", s.int32 | A},
            {"Audio", s.int32},
            {"CurveSet", s.single | A}});
    b.type("SampleCInfo", XmbBuilder::structure(18, 82), 41,
           {{"Bank", bank_as_single ? s.single : s.int32},
            {"SampleID", s.int32},
            {"nWaveIndex", s.int32},
            {"Links", s.links | A},
            {"fBaseVolume", s.single},
            {"PanelID", s.int32},
            {"bIsTrigger", s.boolean},
            {"nMustBeLooped", s.boolean},
            {"InstancePosition", s.position | A},
            {"fClipNear", s.single},
            {"fClipFar", s.single},
            {"fRefractionFactor", s.single},
            {"fTrackingClipNear", s.single},
            {"fTrackingClipFar", s.single},
            {"fTrackingRefractionFactor", s.single},
            {"TrackingClippingFactors", s.single | A},
            {"PlaybackStateVolume", s.single | A},
            {"sSampleName", s.string}});
    b.type("C3DPosition", XmbBuilder::structure(3, 12), 6,
           {{"fX", s.single}, {"fY", s.single}, {"fZ", s.single}});
    b.root_word = s.root;
    return s;
}

Bytes car_document(const std::vector<std::string>& files,
                   const std::vector<SampleSpec>& samples,
                   bool bank_as_single = false) {
    XmbBuilder b;
    car_schema(b, bank_as_single);
    const auto files_count = b.hole();
    const auto files_at = b.hole();
    b.i32(417);
    const auto samples_count = b.hole();
    const auto samples_at = b.hole();
    b.i32(3);
    // SampleFiles references, then the strings.
    b.patch(files_count, std::uint32_t(files.size()));
    b.patch(files_at, b.data_size());
    std::vector<std::size_t> refs;
    for (std::size_t i = 0; i < files.size(); ++i)
        refs.push_back(b.hole());
    for (std::size_t i = 0; i < files.size(); ++i)
        b.patch(refs[i], b.text(files[i]));
    // SampleCInfo instances with holes for their arrays.
    struct Holes {
        std::size_t links_count, links_at, pos_count, pos_at, tf_count, tf_at,
            psv_count, psv_at, name;
    };
    std::vector<Holes> holes;
    b.patch(samples_count, std::uint32_t(samples.size()));
    b.patch(samples_at, b.data_size());
    for (const auto& s : samples) {
        Holes h{};
        if (bank_as_single)
            b.f32(float(s.bank));
        else
            b.i32(s.bank);
        b.i32(s.id);
        b.i32(s.wave);
        h.links_count = b.hole();
        h.links_at = b.hole();
        b.f32(s.volume);
        b.i32(s.panel);
        b.u8(s.trigger);
        b.u8(s.looped);
        h.pos_count = b.hole();
        h.pos_at = b.hole();
        b.f32(s.clip_near);
        b.f32(s.clip_far);
        b.f32(s.refraction);
        b.f32(s.tracking_near);
        b.f32(s.tracking_far);
        b.f32(s.tracking_refraction);
        h.tf_count = b.hole();
        h.tf_at = b.hole();
        h.psv_count = b.hole();
        h.psv_at = b.hole();
        h.name = b.hole();
        holes.push_back(h);
    }
    const auto floats = [&](std::size_t count_hole, std::size_t at_hole,
                            const std::vector<float>& v) {
        b.patch(count_hole, std::uint32_t(v.size()));
        b.patch(at_hole, b.data_size());
        for (const float f : v)
            b.f32(f);
    };
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const auto& s = samples[i];
        const auto& h = holes[i];
        // Links instances (20 bytes each), then their arrays.
        b.patch(h.links_count, std::uint32_t(s.links.size()));
        b.patch(h.links_at, b.data_size());
        std::vector<std::array<std::size_t, 4>> link_holes;
        for (const auto& l : s.links) {
            std::array<std::size_t, 4> lh{};
            lh[0] = b.hole();
            lh[1] = b.hole();
            b.i32(l.audio);
            lh[2] = b.hole();
            lh[3] = b.hole();
            link_holes.push_back(lh);
        }
        for (std::size_t k = 0; k < s.links.size(); ++k) {
            b.patch(link_holes[k][0], std::uint32_t(s.links[k].physic.size()));
            b.patch(link_holes[k][1], b.data_size());
            for (const auto p : s.links[k].physic)
                b.i32(p);
            floats(link_holes[k][2], link_holes[k][3], s.links[k].curve);
        }
        b.patch(h.pos_count, std::uint32_t(s.positions.size()));
        b.patch(h.pos_at, b.data_size());
        for (const auto& p : s.positions)
            for (const float c : p)
                b.f32(c);
        floats(h.tf_count, h.tf_at, s.tracking_factors);
        floats(h.psv_count, h.psv_at, s.state_volume);
        b.patch(h.name, b.text(s.name));
    }
    return b.build();
}

std::expected<VehicleSoundConfig, VehicleSoundError>
config_of(const Bytes& bytes) {
    const auto doc = XmbDocument::parse(bytes);
    if (!doc)
        return std::unexpected(VehicleSoundError{
            VehicleSoundErrorCode::document, doc.error().detail});
    return VehicleSoundConfig::from_document(*doc);
}

// ---- Tests -----------------------------------------------------------------

void curves() {
    const std::vector<float> ramp{0, 0, 10, 1};
    check(evaluate_curve_7d31a0(ramp, 2, 5.0f) == 0.5f,
          "inside a segment: (1-0)/(10-0)*(5-0)+0 = 0.5");
    check(evaluate_curve_7d31a0(ramp, 2, -1.0f) == 0.0f,
          "before the first point: y[0]");
    check(evaluate_curve_7d31a0(ramp, 2, 10.0f) == 1.0f &&
              evaluate_curve_7d31a0(ramp, 2, 99.0f) == 1.0f,
          "at and after the last point: y[n-1]");
    const std::vector<float> three{0, 0.2f, 10, 0.8f, 20, 0.4f};
    // (0.4-0.8)/(20-10)*(15-10)+0.8 in single precision.
    const float expected =
        ((0.4f - 0.8f) / (20.0f - 10.0f)) * (15.0f - 10.0f) + 0.8f;
    check(evaluate_curve_7d31a0(three, 3, 15.0f) == expected &&
              near_value(*evaluate_curve_7d31a0(three, 3, 15.0f), 0.6),
          "second segment, single precision order of the original");
    check(evaluate_curve_7d31a0(three, 3, 10.0f) == 0.8f,
          "a point starts its segment (x[k] <= x)");
    const std::vector<float> step{0, 0.2f, 300, 0.9f, 300, 0.95f};
    check(evaluate_curve_7d31a0(step, 3, 300.0f) == 0.95f,
          "repeated x: the empty segment is skipped, y[n-1]");
    check(near_value(*evaluate_curve_7d31a0(step, 3, 150.0f),
                     0.2 + (0.9 - 0.2) / 2, 1e-6),
          "repeated x: earlier segment still interpolates");
    const std::vector<float> falling{0.5f, 0.75f, -4.0f, 1.25f};
    check(evaluate_curve_7d31a0(falling, 2, -1.0f) == 0.75f &&
              evaluate_curve_7d31a0(falling, 2, 0.6f) == 1.25f,
          "decreasing x: y[0] below x[0], y[n-1] otherwise");
    const float nan = std::numeric_limits<float>::quiet_NaN();
    check(evaluate_curve_7d31a0(ramp, 2, nan) == 1.0f,
          "NaN matches no comparison: 1.0");
    const std::vector<float> single_point{3, 0.25f};
    check(evaluate_curve_7d31a0(single_point, 1, 0.0f) == 0.25f &&
              evaluate_curve_7d31a0(single_point, 1, 9.0f) == 0.25f,
          "one point: its y on both sides");
    check(!evaluate_curve_7d31a0(ramp, 0, 1.0f) &&
              !evaluate_curve_7d31a0(ramp, 3, 1.0f),
          "no point, or more points than values, is refused");
}

SampleConfig engine_sample() {
    SampleConfig s;
    s.bank = 2;
    s.sample_id = 14;
    s.base_volume = 0.8f;
    s.panel_id = 1;
    s.looped = 1;
    s.instances = {{0, 0, 2}};
    s.clip_far = 40;
    s.playback_state_volume = {1, 0.5f, 1, 1, 1, 0.25f};
    s.links = {{{0}, 0, {0, 0, 4000, 2}},    // pitch = rpm / 2000
               {{0}, 1, {0, 0, 2000, 1}},    // volume up to 2000 rpm
               {{3}, 1, {-100, 0, 100, 1}}}; // load: torque -100..100
    return s;
}

void mixes() {
    std::array<float, ParameterCount> p{};
    p[ParameterEngineRpm] = 2000;
    p[ParameterEngineTorque] = 0;
    SampleMixInputs in;
    in.parameters = p;
    const auto s = engine_sample();
    auto m = mix_sample_instance_7d2e20(s, 0, in);
    // volume 0.8 * 1 (panel) * 1 (rpm) * 0.5 (torque) * 1 (master).
    check(m && m->plays && near_value(m->volume, 0.4) && m->pitch == 1.0f,
          "volume = base * panel * curves * master, pitch = curve");
    in.panel_volumes[1] = 0.5f;
    m = mix_sample_instance_7d2e20(s, 0, in);
    check(m && near_value(m->volume, 0.2), "panel volume of PanelID");
    in.panel_volumes[1] = 1;
    in.playback_flags[0] = 0b10'0010; // bits 1 and 5: 0.5 * 0.25.
    m = mix_sample_instance_7d2e20(s, 0, in);
    check(m && near_value(m->volume, 0.4 * 0.125, 1e-6),
          "playback flag bits multiply PlaybackStateVolume");
    in.playback_flags[0] = 1U << 6; // Bit 6 is not tested by the original.
    m = mix_sample_instance_7d2e20(s, 0, in);
    check(m && near_value(m->volume, 0.4), "bit 6 is ignored");
    in.playback_flags[0] = 0;
    in.master_volume = 0.5f;
    m = mix_sample_instance_7d2e20(s, 0, in);
    check(m && near_value(m->volume, 0.2), "master volume (owner + 0xD0)");
    in.master_volume = 1;

    // Volume gate at 0.01: links and master are skipped at or below it.
    auto quiet = s;
    quiet.base_volume = 0.01f;
    in.master_volume = 0.5f;
    m = mix_sample_instance_7d2e20(quiet, 0, in);
    check(m && m->volume == 0.01f && m->pitch == 1.0f && m->plays,
          "volume == 0.01: no curve, no master, still plays (not < 0.01)");
    in.master_volume = 1;
    quiet.base_volume = 0.009f;
    m = mix_sample_instance_7d2e20(quiet, 0, in);
    check(m && !m->plays, "volume < 0.01 stops");
    p[ParameterEngineTorque] = -100; // load curve 0
    m = mix_sample_instance_7d2e20(s, 0, in);
    check(m && m->volume == 0.0f && !m->plays,
          "a curve at zero stops the instance");
    p[ParameterEngineTorque] = 0;
    p[ParameterEngineRpm] = 1; // pitch 1/2000 = 0.0005 < 0.001
    m = mix_sample_instance_7d2e20(s, 0, in);
    check(m && !m->plays && m->pitch < 0.001f, "pitch < 0.001 stops");
    p[ParameterEngineRpm] = 2000;

    auto other_panel = s;
    other_panel.panel_id = 7;
    m = mix_sample_instance_7d2e20(other_panel, 0, in);
    check(m && m->volume == 0.0f && !m->plays, "PanelID outside 0..3 is 0");
    auto trig = s;
    trig.trigger = 1;
    m = mix_sample_instance_7d2e20(trig, 0, in);
    check(m && !m->plays && near_value(m->volume, 0.4),
          "a trigger is computed but never asked to play here");

    // Distance gate: far 40, so 1600 closes and 1599 opens.
    in.distance_squared = 1600.0f;
    m = mix_sample_instance_7d2e20(s, 0, in);
    check(m && m->distance_gated && !m->plays, "far^2 <= d^2 closes");
    in.distance_squared = 1599.0f;
    m = mix_sample_instance_7d2e20(s, 0, in);
    check(m && !m->distance_gated && m->plays, "far^2 > d^2 plays");
    in.distance_squared.reset();

    // Refusals instead of reads past the original arrays.
    check(!mix_sample_instance_7d2e20(s, 1, in), "instance past the list");
    auto short_physic = s;
    short_physic.instances.push_back({1, 0, 0});
    in.tracking = true;
    check(!mix_sample_instance_7d2e20(short_physic, 1, in),
          "link without a Physic entry for the instance");
    in.tracking = false;
    auto far_param = s;
    far_param.links[0].physic[0] = 60;
    const auto r = mix_sample_instance_7d2e20(far_param, 0, in);
    check(!r && r.error().code == VehicleSoundErrorCode::missing_input,
          "parameter past the supplied block");
    auto few_states = s;
    few_states.playback_state_volume = {1};
    in.playback_flags[0] = 2;
    check(!mix_sample_instance_7d2e20(few_states, 0, in),
          "flag bit past PlaybackStateVolume");
    in.playback_flags[0] = 0;
}

void clips() {
    SampleConfig s;
    s.clip_near = 2;
    s.clip_far = 40;
    s.refraction = 0.5f;
    s.tracking_clip_near = 4;
    s.tracking_clip_far = 8;
    s.tracking_refraction = 0.25f;
    s.tracking_clipping_factors = {1.5f, 1.5f, 1, 2.5f, 2, 2, 1};
    auto c = select_clip_7d2e20(s, false, 3);
    check(c.far_distance == 40 && c.weight == 1.0f,
          "not tracking: standard distances, weight 1");
    c = select_clip_7d2e20(s, true, 3);
    check(c.near_distance == 10.0f && c.far_distance == 20.0f &&
              c.refraction == 0.25f && c.weight == 0.0f,
          "tracking view 3: tracking distances times factor 2.5");
    c = select_clip_7d2e20(s, true, 6);
    check(c.far_distance == 40.0f && c.weight == 1.0f,
          "tracking view 6: standard distances, factor[6] = 1 applies");
    c = select_clip_7d2e20(s, true, 9);
    check(c.far_distance == 8.0f, "view past the factors: no factor");
    c = select_clip_7d2e20(s, true, -1);
    check(c.far_distance == 8.0f, "negative view: not applied");
}

void documents() {
    SampleSpec engine;
    engine.id = 14;
    engine.wave = 1;
    engine.volume = 0.75f;
    engine.name = "LoopLow";
    engine.links = {{{0}, 0, {0, 0, 4000, 1.5f}},
                    {{3}, 1, {-20, 0.01f, 250, 0.98f}}};
    SampleSpec door;
    door.id = 0x23;
    door.trigger = 1;
    door.looped = 0;
    door.panel = 3;
    door.positions = {{0, 0, 0}};
    door.name = "OneShot";
    SampleSpec common;
    common.bank = 1;
    common.id = 2;
    common.wave = 9;
    common.positions = {{1, 0, 2}, {-1, 0, 2}, {1, 0, -2}, {-1, 0, -2}};
    common.links = {{{1, 1, 1, 1}, 1, {0, 0, 250, 1}}};
    const auto config = config_of(
        car_document({"loop_a.wav", "loop_b.wav"}, {engine, door, common}));
    check(bool(config), "synthetic CarVSTConfig reads");
    if (!config) {
        std::cerr << config.error().detail << '\n';
        return;
    }
    check(config->car_id == 417 && config->reverb_internal == 3 &&
              config->sample_files ==
                  std::vector<std::string>{"loop_a.wav", "loop_b.wav"},
          "root fields");
    check(config->samples.size() == 3, "three samples");
    const auto& e = config->samples[0];
    check(e.bank == 2 && e.sample_id == 14 && e.wave_index == 1 &&
              e.name == "LoopLow" && near_value(e.base_volume, 0.75) &&
              e.panel_id == 1 && e.looped == 1 && e.trigger == 0,
          "sample fields");
    check(e.links.size() == 2 && e.links[0].audio == 0 &&
              e.links[0].points() == 2 && e.links[1].physic == std::vector{3},
          "links: Physic, Audio, CurveSet / 2 points");
    check(e.instances.size() == 1 && e.instances[0][2] == 2.0f &&
              e.tracking_clipping_factors.size() == 7 &&
              e.playback_state_volume.size() == 6 && e.clip_far == 40.0f,
          "instances, factors, playback volumes, clip distances");
    const auto& d = config->samples[1];
    check(d.instances.size() == 2 && d.instances[0][0] == 1.0f &&
              d.instances[1][0] == -1.0f,
          "SampleID 0x23: the two fixed instances of 0x007D3AA5");
    check(sample_parameters(config->samples[2]) == std::vector<std::int32_t>{1},
          "parameter list is sorted and unique");
    check(active_instances_7d2e20(config->samples[2], true) == 4 &&
              active_instances_7d2e20(config->samples[2], false) == 1 &&
              active_instances_7d2e20(SampleConfig{}, true) == 0,
          "instances evaluated: all tracking, one otherwise, none if empty");
    auto no_states = config->samples[2];
    no_states.playback_state_volume.clear();
    check(active_instances_7d2e20(no_states, true) == 0,
          "no PlaybackStateVolume: the sample is never updated");

    SampleSpec five = engine;
    five.positions.assign(5, {0, 0, 0});
    const auto too_many = config_of(car_document({"x.wav"}, {five}));
    check(!too_many && too_many.error().code ==
                           VehicleSoundErrorCode::out_of_original_bounds,
          "five instances overflow the slot: refused");
    SampleSpec six = engine;
    six.links.assign(6, engine.links[0]);
    check(!config_of(car_document({"x.wav"}, {six})),
          "six links overflow the slot: refused");
    const auto typed = config_of(car_document({"x.wav"}, {engine}, true));
    check(!typed && typed.error().code == VehicleSoundErrorCode::document,
          "Bank stored as Single is a type mismatch");

    // Missing fields read as zero: a structure without most members.
    XmbBuilder b;
    const auto i32 = b.int32();
    const auto str = b.string();
    const auto sample = b.next_word() + 2 + 4;
    b.root_word = b.type(
        "CCarConfigExport", XmbBuilder::structure(2, 12), 6,
        {{"nCarID", i32}, {"SamplesConfig", sample | XmbBuilder::Array}});
    b.type("SampleCInfo", XmbBuilder::structure(2, 8), 4,
           {{"SampleID", i32}, {"sSampleName", str}});
    b.i32(5);
    const auto count = b.hole();
    const auto at = b.hole();
    b.patch(count, 1);
    b.patch(at, b.data_size());
    b.i32(7);
    const auto name = b.hole();
    b.patch(name, b.text("Sparse"));
    const auto sparse = config_of(b.build());
    check(
        sparse && sparse->car_id == 5 && sparse->sample_files.empty() &&
            sparse->samples.size() == 1 && sparse->samples[0].sample_id == 7 &&
            sparse->samples[0].bank == 0 && sparse->samples[0].links.empty() &&
            sparse->samples[0].instances.empty() &&
            sparse->samples[0].name == "Sparse",
        "absent fields read as zero or empty, as the DOM lookups");

    XmbBuilder other;
    const auto oi = other.int32();
    other.root_word =
        other.type("ASTExport", XmbBuilder::structure(1, 4), 2, {{"x", oi}});
    other.i32(0);
    const auto wrong_root = config_of(other.build());
    check(!wrong_root &&
              wrong_root.error().code == VehicleSoundErrorCode::invalid_config,
          "another root is refused");
}

void official(const std::filesystem::path& root) {
    std::size_t cars = 0, refused = 0, engine_samples = 0;
    std::map<std::int32_t, std::size_t> parameters;
    for (const auto& entry :
         std::filesystem::directory_iterator(root / "Sound" / "Vehicules")) {
        const auto file = entry.path().filename().string();
        if (!file.ends_with("_audio.bnk"))
            continue;
        const auto bank = tdur::assets::BankArchive::read_file(entry.path());
        if (!bank)
            continue;
        for (std::size_t i = 0; i < bank->entries().size(); ++i) {
            if (bank->entries()[i].name != "CarVSTConfig.xmb")
                continue;
            ++cars;
            const auto stored = bank->stored_bytes(i);
            const auto doc = XmbDocument::parse(*stored);
            const auto config =
                doc ? VehicleSoundConfig::from_document(*doc)
                    : std::expected<VehicleSoundConfig, VehicleSoundError>(
                          std::unexpected(VehicleSoundError{}));
            if (!config) {
                ++refused;
                std::cerr << file << ": " << config.error().detail << '\n';
                continue;
            }
            for (const auto& s : config->samples) {
                if (s.panel_id == 1)
                    ++engine_samples;
                for (const auto p : sample_parameters(s))
                    parameters[p]++;
            }
        }
    }
    std::cout << "official car configurations " << cars << ", refused "
              << refused << ", PanelID 1 samples " << engine_samples << '\n';
    std::cout << "  parameter indices read:";
    for (const auto& [p, n] : parameters)
        std::cout << ' ' << p << 'x' << n;
    std::cout << '\n';
    check(cars > 0 && refused == 0, "every official car configuration reads");
}
} // namespace

int main(int argc, char** argv) {
    curves();
    mixes();
    clips();
    documents();
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--official-root")
            official(argv[i + 1]);
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
