// Read-only inspection of a car audio bank (Sound/Vehicules/<car>_audio.bnk):
// decodes every '.wav' member, reads CarVSTConfig.xmb and lists what the
// player would do with each sample. Optional --sweep-wav renders a scripted
// engine-speed and torque sweep through VehicleSoundMixer into a NEW file
// (a measurement aid of this project; never written into the game copy).
#include "tdur/assets/bank_archive.hpp"
#include "tdur/assets/wave_adpcm.hpp"
#include "tdur/assets/xmb_document.hpp"
#include "tdur/audio/vehicle_sound_mixer.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace tdur;

namespace {

std::uint64_t fnv1a64(std::span<const std::int16_t> samples) {
    std::uint64_t h = 0xcbf29ce484222325ULL;
    for (const auto s : samples) {
        const auto u = std::uint16_t(s);
        for (const unsigned b : {unsigned(u & 0xff), unsigned(u >> 8)}) {
            h ^= b;
            h *= 0x100000001b3ULL;
        }
    }
    return h;
}

// Create-new only: the "x" mode (C11; _O_CREAT | _O_EXCL in the Microsoft
// CRT) fails when the file exists, with no window between that test and
// the creation.
void write_new_file(const std::filesystem::path& path,
                    std::span<const std::byte> bytes) {
    std::FILE* file = nullptr;
#ifdef _WIN32
    if (_wfopen_s(&file, path.c_str(), L"wbx") != 0)
        file = nullptr;
#else
    file = std::fopen(path.c_str(), "wbx");
#endif
    if (!file)
        throw std::runtime_error("Cannot create the new sweep file");
    const auto written = std::fwrite(bytes.data(), 1, bytes.size(), file);
    const auto closed = std::fclose(file);
    if (written != bytes.size() || closed != 0)
        throw std::runtime_error("Cannot write the sweep file");
}

std::string quoted(std::string_view s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\')
            out.push_back('\\');
        out.push_back(c);
    }
    return out + "\"";
}

const char* status_name(audio::MixerSampleStatus s) {
    switch (s) {
    case audio::MixerSampleStatus::looping:
        return "looping";
    case audio::MixerSampleStatus::trigger:
        return "trigger";
    case audio::MixerSampleStatus::common_bank_not_loaded:
        return "common-bank-not-loaded";
    case audio::MixerSampleStatus::parameter_not_supplied:
        return "parameter-not-supplied";
    case audio::MixerSampleStatus::no_instance:
        return "no-instance";
    case audio::MixerSampleStatus::no_wave:
        return "no-wave";
    }
    return "?";
}

// Scripted sweep: engine speed (rpm) and torque (N m) at time t.
std::pair<float, float> sweep_at(double t, float idle, float red,
                                 float torque) {
    if (t < 1.0)
        return {idle, 0.0f};
    if (t < 7.0) // Full load, rising engine speed.
        return {float(idle + (red - idle) * (t - 1.0) / 6.0), torque};
    if (t < 10.0) // Engine braking, falling engine speed.
        return {float(red - (red - 2000.0) * (t - 7.0) / 3.0), -0.12f * torque};
    return {idle, 0.0f};
}

int run(int argc, char** argv) {
    std::filesystem::path bank_path, sweep_path;
    float idle = 900, red = 6600, torque = 320;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto value = [&]() -> std::string {
            if (++i >= argc)
                throw std::invalid_argument("Missing value for " + a);
            return argv[i];
        };
        if (a == "--bank")
            bank_path = value();
        else if (a == "--sweep-wav")
            sweep_path = value();
        else if (a == "--idle-rpm")
            idle = std::stof(value());
        else if (a == "--red-line")
            red = std::stof(value());
        else if (a == "--torque")
            torque = std::stof(value());
        else
            throw std::invalid_argument("Unknown option " + a);
    }
    if (bank_path.empty())
        throw std::invalid_argument(
            "Usage: tdur_inspect_vehicle_sound --bank <car>_audio.bnk "
            "[--sweep-wav <new.wav> --idle-rpm 900 --red-line 6600 "
            "--torque 320]");
    if (!sweep_path.empty() && std::filesystem::exists(sweep_path))
        throw std::runtime_error("The sweep file already exists");
    const auto bank = assets::BankArchive::read_file(bank_path);
    if (!bank)
        throw std::runtime_error("Bank: " + bank.error().detail);

    std::map<std::string, assets::Wave> waves;
    std::optional<audio::VehicleSoundConfig> config;
    std::ostringstream out;
    out << std::setprecision(7)
        << "{\"bank\":" << quoted(bank_path.filename().string())
        << ",\"waves\":[";
    bool first = true;
    for (std::size_t i = 0; i < bank->entries().size(); ++i) {
        const auto& e = bank->entries()[i];
        const auto stored = bank->stored_bytes(i);
        if (!stored)
            throw std::runtime_error(e.name + ": " + stored.error().detail);
        if (e.name.ends_with(".wav")) {
            auto w = assets::Wave::parse(*stored);
            if (!w)
                throw std::runtime_error(e.name + ": " + w.error().detail);
            int peak = 0;
            for (const auto s : w->samples())
                peak = std::max(peak, std::abs(int(s)));
            out << (first ? "" : ",") << "{\"name\":" << quoted(e.name)
                << ",\"rate\":" << w->sample_rate()
                << ",\"channels\":" << w->channels()
                << ",\"frames\":" << w->frames()
                << ",\"decodable\":" << w->decodable_frames() << ",\"fact\":";
            if (w->fact_frames())
                out << *w->fact_frames();
            else
                out << "null";
            out << ",\"seconds\":" << double(w->frames()) / w->sample_rate()
                << ",\"peak\":" << peak << ",\"loops\":" << w->loops().size()
                << ",\"pcm16_fnv1a64\":\"" << std::hex << std::setw(16)
                << std::setfill('0') << fnv1a64(w->samples()) << std::dec
                << std::setfill(' ') << "\"}";
            first = false;
            waves.emplace(e.name, std::move(*w));
        } else if (e.name == "CarVSTConfig.xmb") {
            const auto doc = assets::XmbDocument::parse(*stored);
            if (!doc)
                throw std::runtime_error("CarVSTConfig: " + doc.error().detail);
            auto c = audio::VehicleSoundConfig::from_document(*doc);
            if (!c)
                throw std::runtime_error("CarVSTConfig: " + c.error().detail);
            config = std::move(*c);
        }
    }
    out << "]";
    if (!config)
        throw std::runtime_error("The bank has no CarVSTConfig.xmb");

    // Waves in SampleFiles order, as the mixer indexes them.
    std::vector<audio::MixerWave> mixer_waves;
    for (const auto& file : config->sample_files) {
        audio::MixerWave mw;
        const auto found = waves.find(file);
        if (found != waves.end() && found->second.channels() == 1) {
            mw.sample_rate = found->second.sample_rate();
            for (const auto s : found->second.samples())
                mw.samples.push_back(float(s) / 32768.0f);
        }
        mixer_waves.push_back(std::move(mw));
    }
    audio::VehicleSoundMixerConfig mc;
    mc.output_rate = 48000;
    auto mixer = audio::VehicleSoundMixer::create(*config, mixer_waves, mc);
    if (!mixer)
        throw std::runtime_error("Mixer: " + mixer.error().detail);

    out << ",\"car_id\":" << config->car_id
        << ",\"reverb_internal\":" << config->reverb_internal
        << ",\"sample_files\":[";
    for (std::size_t i = 0; i < config->sample_files.size(); ++i)
        out << (i ? "," : "") << quoted(config->sample_files[i]);
    out << "],\"samples\":[";
    for (std::size_t i = 0; i < config->samples.size(); ++i) {
        const auto& s = config->samples[i];
        out << (i ? "," : "") << "{\"name\":" << quoted(s.name)
            << ",\"id\":" << s.sample_id << ",\"bank\":" << s.bank
            << ",\"wave\":" << s.wave_index << ",\"panel\":" << s.panel_id
            << ",\"volume\":" << s.base_volume
            << ",\"trigger\":" << int(s.trigger)
            << ",\"looped\":" << int(s.looped)
            << ",\"instances\":" << s.instances.size() << ",\"parameters\":[";
        const auto params = audio::sample_parameters(s);
        for (std::size_t k = 0; k < params.size(); ++k)
            out << (k ? "," : "") << params[k];
        out << "],\"links\":" << s.links.size() << ",\"player\":\""
            << status_name(mixer->samples()[i].status) << "\"}";
    }
    out << "]";

    if (!sweep_path.empty()) {
        const double seconds = 11.0;
        const std::size_t block = 480; // 10 ms control steps.
        const auto total = std::size_t(seconds * mc.output_rate);
        std::vector<float> pcm(total * mc.output_channels);
        out << ",\"sweep\":{\"rate\":" << mc.output_rate
            << ",\"seconds\":" << seconds << ",\"idle_rpm\":" << idle
            << ",\"red_line\":" << red << ",\"torque\":" << torque
            << ",\"points\":[";
        bool first_point = true;
        for (std::size_t f = 0; f < total; f += block) {
            const double t = double(f) / mc.output_rate;
            const auto [rpm, nm] = sweep_at(t, idle, red, torque);
            audio::MixerControls controls;
            controls.parameters[audio::ParameterEngineRpm] = rpm;
            controls.parameters[audio::ParameterEngineTorque] = nm;
            mixer->set_controls(controls);
            const auto n = std::min(block, total - f);
            const auto r = mixer->render(std::span(pcm).subspan(
                f * mc.output_channels, n * mc.output_channels));
            if (!r)
                throw std::runtime_error("Render: " + r.error().detail);
            if (f % (block * 50) == 0) { // Every 0.5 s.
                out << (first_point ? "" : ",") << "{\"t\":" << t
                    << ",\"rpm\":" << rpm << ",\"torque\":" << nm
                    << ",\"voices\":[";
                bool first_voice = true;
                for (const auto& v : mixer->voices()) {
                    if (!v.active)
                        continue;
                    out << (first_voice ? "" : ",") << "{\"name\":"
                        << quoted(config->samples[v.sample].name)
                        << ",\"gain\":" << v.gain << ",\"rate\":" << v.rate
                        << "}";
                    first_voice = false;
                }
                out << "]}";
                first_point = false;
            }
        }
        const auto encoded = assets::encode_pcm16_wave(
            pcm, std::uint16_t(mc.output_channels), mc.output_rate);
        if (!encoded)
            throw std::runtime_error("WAVE: " + encoded.error().detail);
        write_new_file(sweep_path, *encoded);
        const auto& st = mixer->stats();
        out << "],\"peak\":" << st.peak
            << ",\"clipped_samples\":" << st.clipped_samples
            << ",\"non_finite_samples\":" << st.non_finite_samples
            << ",\"voice_starts\":" << st.voice_starts
            << ",\"voice_stops\":" << st.voice_stops
            << ",\"max_active_voices\":" << st.max_active_voices << "}";
    }
    out << ",\"game_executed\":false}\n";
    std::cout << out.str();
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << "tdur_inspect_vehicle_sound: " << e.what() << '\n';
        return 1;
    }
}
