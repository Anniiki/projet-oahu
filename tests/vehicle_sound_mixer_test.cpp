// Player policy of VehicleSoundMixer on synthetic sines (no game data):
// pitch measured by zero crossings, gains, ramps, stops, triggers, refusals.
#include "tdur/audio/vehicle_sound_mixer.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <vector>

using namespace tdur::audio;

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

// One second of a 441 Hz sine at 44.1 kHz: 441 whole periods, so the loop
// is seamless.
MixerWave sine(double frequency = 441.0, float amplitude = 1.0f) {
    MixerWave w;
    w.sample_rate = 44100;
    w.samples.resize(44100);
    for (std::size_t i = 0; i < w.samples.size(); ++i)
        w.samples[i] =
            amplitude * float(std::sin(2 * std::numbers::pi * frequency *
                                       double(i) / 44100.0));
    return w;
}

SampleConfig looping(std::int32_t wave = 0) {
    SampleConfig s;
    s.bank = 2;
    s.wave_index = wave;
    s.base_volume = 0.5f;
    s.panel_id = 1;
    s.looped = 1;
    s.instances = {{0, 0, 2}};
    s.playback_state_volume = {1, 1, 1, 1, 1, 1};
    s.name = "Engine";
    s.links = {{{0}, 0, {0, 0, 4000, 4}}, // pitch = rpm / 1000
               {{3}, 1, {-1, 0, 1, 1}}};  // torque -1 silences
    return s;
}

std::size_t crossings(const std::vector<float>& v, std::size_t channels,
                      std::size_t first) {
    std::size_t n = 0;
    for (std::size_t f = first + 1; f < v.size() / channels; ++f) {
        const float a = v[(f - 1) * channels], b = v[f * channels];
        if ((a < 0 && b >= 0) || (a >= 0 && b < 0))
            ++n;
    }
    return n;
}
float peak(const std::vector<float>& v, std::size_t channels,
           std::size_t first) {
    float p = 0;
    for (std::size_t f = first; f < v.size() / channels; ++f)
        p = std::max(p, std::abs(v[f * channels]));
    return p;
}

MixerControls controls(float rpm, float torque) {
    MixerControls c;
    c.parameters[ParameterEngineRpm] = rpm;
    c.parameters[ParameterEngineTorque] = torque;
    return c;
}

std::vector<float> render(VehicleSoundMixer& m, std::size_t frames,
                          std::size_t block = 441) {
    std::vector<float> out(frames * m.config().output_channels);
    for (std::size_t f = 0; f < frames; f += block) {
        const auto n = std::min(block, frames - f);
        const auto r = m.render(std::span(out).subspan(
            f * m.config().output_channels, n * m.config().output_channels));
        if (!r)
            std::cerr << r.error().detail << '\n';
    }
    return out;
}

void pitch_and_gain() {
    VehicleSoundConfig config;
    config.samples = {looping()};
    VehicleSoundMixerConfig mc;
    mc.output_rate = 44100;
    auto m = VehicleSoundMixer::create(config, {sine()}, mc);
    check(bool(m), "mixer accepts a looping engine sample");
    if (!m)
        return;
    check(m->samples().size() == 1 &&
              m->samples()[0].status == MixerSampleStatus::looping,
          "status: looping");
    m->set_controls(controls(1000, 1)); // pitch 1, volume 0.5
    auto out = render(*m, 44100);
    // 441 Hz: 882 sign changes a second, about 873 after the ramp block.
    const auto c1 = crossings(out, 2, 441);
    check(c1 >= 868 && c1 <= 878, "rpm 1000: 441 Hz (pitch 1.0)");
    check(std::abs(peak(out, 2, 441) - 0.5f) < 0.01f,
          "steady gain 0.5 = base volume * curves");
    check(std::abs(out[0]) < 0.01f, "first block ramps from silence");
    bool equal = true;
    for (std::size_t f = 0; f < out.size() / 2; ++f)
        equal = equal && out[2 * f] == out[2 * f + 1];
    check(equal, "mono source on both channels");
    m->set_controls(controls(2000, 1));
    out = render(*m, 44100);
    // 882 Hz over the 43 659 frames after the ramp block: about 1 746.
    const auto c2 = crossings(out, 2, 441);
    check(c2 >= 1740 && c2 <= 1752, "rpm 2000: 882 Hz (pitch 2.0)");
    check(m->stats().clipped_samples == 0 && m->stats().voice_starts == 1,
          "no clipping, one start");

    // Stop: torque -1 makes the volume curve 0, below 0.01.
    m->set_controls(controls(2000, -1));
    out = render(*m, 441);
    check(m->voices()[0].active == false && m->stats().voice_stops == 1,
          "stop decided by 0x007D2E20 fades out over one block");
    check(std::abs(out.back()) < 0.02f, "fade ends near silence");
    out = render(*m, 441);
    check(peak(out, 2, 0) == 0.0f, "stopped voice is silent");
    m->set_controls(controls(1000, 1));
    out = render(*m, 441);
    check(m->voices()[0].active && m->stats().voice_starts == 2 &&
              std::abs(out[0]) < 0.01f,
          "restart from the start offset, ramped");
}

void statuses_and_triggers() {
    VehicleSoundConfig config;
    auto common = looping();
    common.bank = CommonBank;
    auto speed = looping();
    speed.links.push_back({{1}, 1, {0, 1, 300, 1}});
    auto start = looping(1);
    start.trigger = 1;
    start.looped = 0;
    start.links.clear();
    start.name = "StartEngine";
    start.base_volume = 1.0f;
    auto nowave = looping(5);
    auto noinstance = looping();
    noinstance.instances.clear();
    config.samples = {common, speed, start, nowave, noinstance};
    VehicleSoundMixerConfig mc;
    mc.output_rate = 44100;
    auto shortwave = sine();
    shortwave.samples.resize(4410); // 0.1 s one-shot.
    auto m = VehicleSoundMixer::create(config, {sine(), shortwave}, mc);
    check(bool(m), "mixer with every status");
    if (!m)
        return;
    const auto st = [&](std::size_t i) { return m->samples()[i].status; };
    check(st(0) == MixerSampleStatus::common_bank_not_loaded &&
              st(1) == MixerSampleStatus::parameter_not_supplied &&
              st(2) == MixerSampleStatus::trigger &&
              st(3) == MixerSampleStatus::no_wave &&
              st(4) == MixerSampleStatus::no_instance,
          "statuses: common bank, parameter, trigger, wave, instance");
    m->set_controls(controls(1000, 1));
    auto out = render(*m, 4410);
    check(peak(out, 2, 0) == 0.0f, "nothing plays without a trigger");
    check(m->trigger("StartEngine") && !m->trigger("Klaxon"),
          "trigger by sSampleName");
    out = render(*m, 4410 + 441);
    check(peak(out, 2, 441) > 0.9f, "trigger plays at base volume 1.0");
    check(!m->voices()[0].active, "one-shot ends at the end of its wave");
}

void instances_and_channels() {
    VehicleSoundConfig config;
    auto two = looping();
    two.instances = {{1, 0, 0}, {-1, 0, 0}};
    two.links = {{{0, 0}, 0, {0, 0, 4000, 4}}};
    config.samples = {two};
    VehicleSoundMixerConfig mc;
    mc.output_rate = 44100;
    mc.output_channels = 6;
    mc.tracking = true;
    auto m = VehicleSoundMixer::create(config, {sine()}, mc);
    check(m && m->voices().size() == 2, "tracking: one voice per instance");
    if (!m)
        return;
    m->set_controls(controls(1000, 0));
    auto out = render(*m, 1);
    check(m->voices()[0].position < 2.0 &&
              std::abs(m->voices()[1].position - 22050.0) < 2.0,
          "looped instance i starts at i * length / count");
    out = render(*m, 4410);
    float side = 0;
    for (std::size_t f = 0; f < out.size() / 6; ++f)
        for (std::size_t c = 2; c < 6; ++c)
            side = std::max(side, std::abs(out[f * 6 + c]));
    check(side == 0.0f, "channels past the first two stay silent");
    // Opposite phases (half a second of a 441 Hz sine is 220.5 periods)
    // cancel: the sum stays near zero.
    check(peak(out, 6, 441) < 0.02f, "two instances half a loop apart");

    mc.tracking = false;
    mc.output_channels = 1;
    auto one = VehicleSoundMixer::create(config, {sine()}, mc);
    check(one && one->voices().size() == 1,
          "not tracking: only the first instance");
}

void guards() {
    VehicleSoundConfig config;
    auto loud = looping();
    loud.base_volume = 4.0f;
    config.samples = {loud};
    VehicleSoundMixerConfig mc;
    mc.output_rate = 44100;
    auto m = VehicleSoundMixer::create(config, {sine()}, mc);
    m->set_controls(controls(1000, 1));
    const auto out = render(*m, 4410);
    check(m->stats().clipped_samples > 0 && peak(out, 2, 0) <= 1.0f,
          "sum saturates to [-1, 1] and is counted");
    std::vector<float> odd(3);
    check(!m->render(odd), "partial frame buffer is refused");
    auto bad = controls(std::numeric_limits<float>::quiet_NaN(), 1);
    m->set_controls(bad);
    std::vector<float> block(882);
    check(!m->render(block), "non-finite supplied parameter is refused");
    mc.output_rate = 1000;
    check(!VehicleSoundMixer::create(config, {sine()}, mc),
          "output rate below 8000 is refused");
    mc.output_rate = 44100;
    mc.supplied_parameters = {99};
    check(!VehicleSoundMixer::create(config, {sine()}, mc),
          "supplied parameter past the block is refused");

    // Determinism: same inputs, same output.
    mc.supplied_parameters = {ParameterEngineRpm, ParameterEngineTorque};
    config.samples = {looping()};
    auto a = VehicleSoundMixer::create(config, {sine()}, mc);
    auto b = VehicleSoundMixer::create(config, {sine()}, mc);
    a->set_controls(controls(1234, 0.5f));
    b->set_controls(controls(1234, 0.5f));
    check(render(*a, 9000) == render(*b, 9000), "deterministic output");
}

bool all_finite(const std::vector<float>& v) {
    return std::ranges::all_of(v, [](float x) { return std::isfinite(x); });
}
bool all_zero(const std::vector<float>& v) {
    return std::ranges::all_of(v, [](float x) { return x == 0.0f; });
}

// Non-finite volumes and pitches from the data: refused before any voice
// changes, buffer silent; nothing non-finite ever leaves render().
void non_finite_values() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    VehicleSoundMixerConfig mc;
    mc.output_rate = 44100;
    const auto refused_silent = [&](const SampleConfig& s, float rpm,
                                    float torque, const char* what) {
        VehicleSoundConfig config;
        config.samples = {s};
        auto m = VehicleSoundMixer::create(config, {sine()}, mc);
        if (!m) {
            check(false, what);
            return;
        }
        m->set_controls(controls(rpm, torque));
        std::vector<float> block(882, 0.5f);
        const auto r = m->render(block);
        check(!r && r.error().code == VehicleSoundErrorCode::invalid_config &&
                  all_zero(block) && m->stats().voice_starts == 0 &&
                  m->stats().blocks == 0,
              what);
    };
    // A NaN y on the pitch curve: 0x007D2E20 yields pitch NaN and asks the
    // instance to play (NaN fails 0.001 > pitch).
    auto pitch_nan = looping();
    pitch_nan.links[0].curve = {0, nan, 4000, nan};
    {
        std::array<float, ParameterCount> p{};
        p[ParameterEngineRpm] = 1000;
        p[ParameterEngineTorque] = 1;
        SampleMixInputs in;
        in.parameters = p;
        const auto mix = mix_sample_instance_7d2e20(pitch_nan, 0, in);
        check(mix && mix->plays && std::isnan(mix->pitch),
              "y NaN: 0x007D2E20 plays with pitch NaN (as the game)");
    }
    refused_silent(pitch_nan, 1000, 1, "pitch curve y NaN: block refused");
    // inf then inf: the slope (inf - inf) / dx is NaN.
    auto volume_inf = looping();
    volume_inf.links[1].curve = {-1, inf, 1, inf};
    refused_silent(volume_inf, 1000, 0, "volume curve +inf, +inf: refused");
    auto base_nan = looping();
    base_nan.base_volume = nan;
    refused_silent(base_nan, 1000, 1, "fBaseVolume NaN: block refused");
    auto base_inf = looping();
    base_inf.base_volume = inf;
    refused_silent(base_inf, 1000, 1, "fBaseVolume +inf: block refused");
    // Finite volume, gain overflow: 3e38 * master_gain 4 is +inf.
    auto huge = looping();
    huge.base_volume = 3e38f;
    mc.master_gain = 4.0f;
    refused_silent(huge, 1000, 1, "gain overflowing to +inf: refused");
    mc.master_gain = 1.0f;

    // A voice that does not sound is not refused: torque -1 makes the
    // volume 0 (stop) while the pitch curve gives NaN.
    VehicleSoundConfig config;
    config.samples = {pitch_nan};
    auto quiet = VehicleSoundMixer::create(config, {sine()}, mc);
    quiet->set_controls(controls(1000, -1));
    std::vector<float> block(882);
    check(bool(quiet->render(block)) && all_zero(block) &&
              quiet->stats().voice_starts == 0,
          "stopped instance with pitch NaN: not refused, silent");

    // A refusal leaves every voice as it was, the first one included, and
    // the next valid block plays on. The second sample's pitch is NaN only
    // above 3000 rpm.
    auto high_nan = looping();
    high_nan.links[0].curve = {0, 0, 3000, 3, 4000, nan};
    config.samples = {looping(), high_nan};
    auto m = VehicleSoundMixer::create(config, {sine()}, mc);
    m->set_controls(controls(1000, 1));
    auto out = render(*m, 4410);
    const auto position = m->voices()[0].position;
    const auto starts = m->stats().voice_starts;
    m->set_controls(controls(3500, 1));
    check(!m->render(block) && all_zero(block) &&
              m->voices()[0].position == position &&
              m->stats().voice_starts == starts && starts == 2,
          "refused block: silent, every voice unchanged");
    m->set_controls(controls(1000, 1));
    out = render(*m, 441);
    check(all_finite(out) && m->voices()[0].active && peak(out, 2, 0) > 0.4f,
          "next valid block plays on");
}

void trigger_links() {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    VehicleSoundMixerConfig mc;
    mc.output_rate = 44100;
    auto start = looping();
    start.trigger = 1;
    start.looped = 0;
    start.name = "Start";
    start.links = {{{1}, 1, {0, 1, 300, 1}}}; // Index 1: not supplied.
    auto horn = start;
    horn.name = "Horn";
    horn.links = {{{0}, 0, {0, 0, 4000, 4}}}; // pitch = rpm / 1000
    auto broken = start;
    broken.name = "Broken";
    broken.links = {{{3}, 1, {-1, nan, 1, nan}}};
    VehicleSoundConfig config;
    config.samples = {start, horn, broken};
    auto m = VehicleSoundMixer::create(config, {sine()}, mc);
    check(bool(m), "mixer with trigger links");
    if (!m)
        return;
    check(m->samples()[0].status == MixerSampleStatus::parameter_not_supplied &&
              !m->trigger("Start"),
          "trigger reading an unsupplied parameter is not played");
    check(m->samples()[1].status == MixerSampleStatus::trigger &&
              m->samples()[2].status == MixerSampleStatus::trigger,
          "triggers on supplied parameters keep the trigger status");

    // pitch = rpm / 1000 at 2000 rpm: 882 Hz while the one-shot sounds,
    // about 159 sign changes over the 3 969 frames after the ramp block.
    m->set_controls(controls(2000, 1));
    check(m->trigger("Horn"), "trigger with a pitch link starts");
    auto out = render(*m, 4410);
    const auto c = crossings(out, 2, 441);
    check(c >= 154 && c <= 164, "trigger pitch follows its link (882 Hz)");
    // rpm 0: pitch 0 under 0.001, the voice fades out over one block.
    m->set_controls(controls(0, 1));
    const auto stops = m->stats().voice_stops;
    out = render(*m, 441);
    check(!m->voices()[0].active && m->stats().voice_stops == stops + 1 &&
              all_finite(out),
          "trigger pitch under 0.001 fades out");

    // A NaN volume curve on a trigger: not refused while idle, refused once
    // it sounds.
    m->set_controls(controls(1000, 1));
    std::vector<float> block(882);
    check(bool(m->render(block)), "idle trigger with a NaN curve: not used");
    check(m->trigger("Broken"), "broken trigger starts");
    check(!m->render(block) && all_zero(block),
          "sounding trigger with volume NaN: refused, silent");
}

// The last guard: finite gains whose ramp overflows (3e38 to -3e38) give
// -inf, and -inf times a zero sample is NaN; it leaves as silence, counted.
void overflow_guard() {
    MixerWave square;
    square.sample_rate = 44100;
    square.samples.resize(44100);
    for (std::size_t i = 0; i < square.samples.size(); ++i)
        square.samples[i] = (i % 4 == 0) ? 0.0f : (i % 4 == 2 ? -0.5f : 0.5f);
    auto loud = looping();
    loud.trigger = 1;
    loud.looped = 0;
    loud.name = "Loud";
    loud.base_volume = 3e38f;
    loud.links = {{{3}, 1, {-1, -1, 1, 1}}}; // volume * torque
    VehicleSoundConfig config;
    config.samples = {loud};
    VehicleSoundMixerConfig mc;
    mc.output_rate = 44100;
    auto m = VehicleSoundMixer::create(config, {square}, mc);
    check(bool(m), "mixer with a huge trigger");
    if (!m)
        return;
    m->set_controls(controls(1000, 1));
    (void)m->trigger("Loud");
    auto out = render(*m, 441);
    m->set_controls(controls(1000, -1));
    const auto more = render(*m, 441);
    out.insert(out.end(), more.begin(), more.end());
    check(all_finite(out) && peak(out, 2, 0) <= 1.0f,
          "overflowing ramp: every sample finite, within [-1, 1]");
    check(m->stats().non_finite_samples > 0 && m->stats().clipped_samples > 0,
          "NaN sums counted as silence, infinities saturated");
}
void road_mix() {
    auto signal = [](RoadSound r, size_t block = 256) {
        auto m = VehicleSoundMixer::create({}, {}).value();
        MixerControls c;
        c.road = r;
        m.set_controls(c);
        return render(m, 9600, block);
    };
    const auto silence = signal({});
    check(peak(silence, 2, 0) == 0, "no road controls are silent");
    const auto roll = signal({.speed = 1});
    const auto wind = signal({.wind = 1});
    const auto skid = signal({.scrub = 1});
    check(peak(roll, 2, 0) > .005f && peak(wind, 2, 0) > .005f &&
              peak(skid, 2, 0) > .005f && roll != wind && skid != roll,
          "three distinct dry sounds");
    const auto pass = signal({.traffic = 1, .traffic_hz = 175, .pan = 1});
    double left = 0, right = 0;
    for (size_t i = 0; i < pass.size(); i += 2) {
        left += pass[i] * pass[i];
        right += pass[i + 1] * pass[i + 1];
    }
    check(right > 10 * left && left > 0, "passing traffic on right");
    const auto dry = signal({.impact = .85f, .event = 1});
    const auto wet = signal({.impact = .85f, .room = 1, .event = 1});
    check(peak(dry, 2, 0) > .02f && dry != wet &&
              std::equal(dry.begin(), dry.begin() + 4128, wet.begin()),
          "first reflection after 43 ms");
    check(dry == signal({.impact = .85f, .event = 1}, 128),
          "same event never retriggers on block boundaries");
    auto run = [](int fps) {
        auto mixer = VehicleSoundMixer::create({}, {}).value();
        std::vector<float> out(2 * 48000);
        int tick = 0;
        for (int frame = 1; frame <= fps; frame++) {
            while (tick < 90 * frame / fps) {
                MixerControls c;
                c.road = {float(tick) / 90,
                          tick > 48 ? .3f : 0.f,
                          .2f,
                          .45f,
                          97.f,
                          float(tick) / 45 - 1,
                          .55f,
                          .45f,
                          tick >= 40 ? 1u : 0u};
                mixer.set_controls(c);
                const auto a = size_t(tick) * 48000 / 90,
                           b = size_t(tick + 1) * 48000 / 90;
                check(bool(mixer.render(
                          std::span(out).subspan(2 * a, 2 * (b - a)))),
                      "one physics block");
                ++tick;
            }
        }
        check(tick == 90 && mixer.stats().frames == 48000 &&
                  !mixer.stats().non_finite_samples &&
                  !mixer.stats().clipped_samples,
              "road output limits");
        return out;
    };
    auto mix = run(30);
    check(mix == run(144) && mix == run(1000), "identical PCM at three rates");
    auto bad = VehicleSoundMixer::create({}, {}).value();
    MixerControls c;
    c.road.wind = std::numeric_limits<float>::quiet_NaN();
    bad.set_controls(c);
    check(!bad.render(mix) && peak(mix, 2, 0) == 0 && !bad.stats().frames,
          "bad road controls refused before time advances");
}
} // namespace

int main() {
    pitch_and_gain();
    statuses_and_triggers();
    instances_and_channels();
    guards();
    non_finite_values();
    trigger_links();
    overflow_guard();
    road_mix();
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
