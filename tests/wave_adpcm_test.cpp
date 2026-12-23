// RIFF WAVE / Microsoft ADPCM reader: synthetic resources only. The
// expected samples of the hand-made blocks are computed by hand in the
// comments (public algorithm). Optional: --official-root <Euro/Bnk> walks
// the local sound banks, read-only, and checks every '.wav' member.
#include "tdur/assets/bank_archive.hpp"
#include "tdur/assets/wave_adpcm.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <map>
#include <string>
#include <vector>

using namespace tdur::assets;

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

using Bytes = std::vector<std::byte>;
void put(Bytes& b, std::uint32_t v, int bytes) {
    for (int i = 0; i < bytes; ++i)
        b.push_back(std::byte((v >> (8 * i)) & 0xff));
}
void tag(Bytes& b, const char* id) {
    for (int i = 0; i < 4; ++i)
        b.push_back(std::byte(id[i]));
}
Bytes chunk(const char* id, const Bytes& body, bool pad = true) {
    Bytes b;
    tag(b, id);
    put(b, std::uint32_t(body.size()), 4);
    b.insert(b.end(), body.begin(), body.end());
    if (pad && (body.size() & 1))
        b.push_back(std::byte{0});
    return b;
}
Bytes riff(const std::vector<Bytes>& chunks) {
    Bytes body;
    tag(body, "WAVE");
    for (const auto& c : chunks)
        body.insert(body.end(), c.begin(), c.end());
    Bytes b;
    tag(b, "RIFF");
    put(b, std::uint32_t(body.size()), 4);
    b.insert(b.end(), body.begin(), body.end());
    return b;
}
Bytes bytes(std::initializer_list<int> values) {
    Bytes b;
    for (const int v : values)
        b.push_back(std::byte(v & 0xff));
    return b;
}
// Standard coefficient pairs of the public format.
const std::vector<std::pair<int, int>> Standard{
    {256, 0}, {512, -256}, {0, 0},     {192, 64},
    {240, 0}, {460, -208}, {392, -232}};

Bytes adpcm_fmt(std::uint16_t channels, std::uint16_t block_align,
                std::uint16_t samples_per_block,
                const std::vector<std::pair<int, int>>& coefs = Standard,
                std::uint16_t bits = 4) {
    Bytes f;
    put(f, 2, 2);
    put(f, channels, 2);
    put(f, 44100, 4);
    put(f, 22180, 4);
    put(f, block_align, 2);
    put(f, bits, 2);
    put(f, std::uint32_t(4 + 4 * coefs.size()), 2);
    put(f, samples_per_block, 2);
    put(f, std::uint32_t(coefs.size()), 2);
    for (const auto& [a, b] : coefs) {
        put(f, std::uint32_t(a) & 0xffff, 2);
        put(f, std::uint32_t(b) & 0xffff, 2);
    }
    return chunk("fmt ", f);
}
Bytes u32_body(std::uint32_t v) {
    Bytes b;
    put(b, v, 4);
    return b;
}

// Block A, mono, predictor 0 (256, 0), delta 16, s1 100, s2 50; nibbles
// 1, 7, 8, F (adaptation table: code 1 -> 230, 7 -> 614, 8 -> 768):
//   out 50, 100
//   1: p = 100,  s = 100 + 16 = 116,      delta = 230*16>>8 = 14 -> 16
//   7: p = 116,  s = 116 + 7*16 = 228,    delta = 614*16>>8 = 38
//   8: p = 228,  s = 228 - 8*38 = -76,    delta = 768*38>>8 = 114
//   F: p = -76,  s = -76 - 114 = -190,    delta = 230*114>>8 = 102
const Bytes BlockA = bytes({0, 16, 0, 100, 0, 50, 0, 0x17, 0x8F});
const std::vector<std::int16_t> SamplesA{50, 100, 116, 228, -76, -190};
// Block B, mono, predictor 5 (460, -208), delta 20, s1 -300, s2 -200;
// nibbles 2, 9 (floor shift: truncation would give -376 and -361):
//   2: p = (-138000 + 41600) >> 8 = -377, s = -377 + 40 = -337, delta 17
//   9: p = (-155020 + 62400) >> 8 = -362, s = -362 - 7*17 = -481
const Bytes BlockB = bytes({5, 20, 0, 0xD4, 0xFE, 0x38, 0xFF, 0x29});
const std::vector<std::int16_t> SamplesB{-200, -300, -337, -481};
// Block C, mono, predictor 1 (512, -256), delta 1000, s1 32000, s2 0;
// nibbles 7, 0: 64000 + 7000 and 33534 saturate to 32767.
const Bytes BlockC = bytes({1, 0xE8, 0x03, 0x00, 0x7D, 0, 0, 0x70});
const std::vector<std::int16_t> SamplesC{0, 32000, 32767, 32767};
// Block D, stereo: predictors 0/0, deltas 16/32, s1 10/-10, s2 5/-5;
// byte 1F: left 10 + 16 = 26, right -10 - 32 = -42.
const Bytes BlockD =
    bytes({0, 0, 16, 0, 32, 0, 10, 0, 0xF6, 0xFF, 5, 0, 0xFB, 0xFF, 0x1F});
const std::vector<std::int16_t> SamplesD{5, -5, 10, -10, 26, -42};

std::vector<MsAdpcmCoefficient> coefficients() {
    std::vector<MsAdpcmCoefficient> c;
    for (const auto& [a, b] : Standard)
        c.push_back({std::int16_t(a), std::int16_t(b)});
    return c;
}

bool samples_are(const std::vector<std::int16_t>& got,
                 const std::vector<std::int16_t>& want) {
    return got == want;
}

void blocks() {
    const auto coefs = coefficients();
    check(ms_adpcm_block_frames(9, 1) == 6 &&
              ms_adpcm_block_frames(1024, 1) == 2036 &&
              ms_adpcm_block_frames(15, 2) == 3 &&
              ms_adpcm_block_frames(6, 1) == 0 &&
              ms_adpcm_block_frames(7, 1) == 2,
          "frames per block: 2 + nibbles / channels");
    auto a = decode_ms_adpcm_block(BlockA, 1, coefs, 6);
    check(a && samples_are(*a, SamplesA), "block A decodes by hand");
    auto b = decode_ms_adpcm_block(BlockB, 1, coefs, 4);
    check(b && samples_are(*b, SamplesB),
          "block B: prediction shifts arithmetically (floor)");
    auto c = decode_ms_adpcm_block(BlockC, 1, coefs, 4);
    check(c && samples_are(*c, SamplesC), "block C saturates to 16 bits");
    auto d = decode_ms_adpcm_block(BlockD, 2, coefs, 3);
    check(d && samples_are(*d, SamplesD), "block D: stereo interleave");
    auto first = decode_ms_adpcm_block(BlockA, 1, coefs, 1);
    check(first && *first == std::vector<std::int16_t>{50},
          "one frame: the older history sample");
    auto none = decode_ms_adpcm_block(BlockA, 1, coefs, 0);
    check(none && none->empty(), "zero frames");
    auto partial = decode_ms_adpcm_block(BlockA, 1, coefs, 4);
    check(partial && *partial == std::vector<std::int16_t>(
                                     SamplesA.begin(), SamplesA.begin() + 4),
          "fewer frames than the block holds");
    check(!decode_ms_adpcm_block(BlockA, 1, coefs, 7),
          "more frames than the block holds is refused");
    Bytes bad = BlockA;
    bad[0] = std::byte{7};
    const auto refused = decode_ms_adpcm_block(bad, 1, coefs, 6);
    check(!refused && refused.error().code == WaveErrorCode::invalid_data,
          "predictor index past the table is refused");
    check(!decode_ms_adpcm_block(BlockA, 3, coefs, 2),
          "three channels are refused");
    // Delta stays at 16 or more: with delta -5 the first nibble still uses
    // it, the second uses 16.
    const Bytes negative = bytes({0, 0xFB, 0xFF, 0, 0, 0, 0, 0x11});
    auto n = decode_ms_adpcm_block(negative, 1, coefs, 4);
    check(n && *n == std::vector<std::int16_t>({0, 0, -5, 11}),
          "negative header delta: used once, then clamped to 16");
}

Bytes standard_wave(std::optional<std::uint32_t> fact) {
    std::vector<Bytes> chunks{adpcm_fmt(1, 9, 6)};
    if (fact)
        chunks.push_back(chunk("fact", u32_body(*fact)));
    Bytes data = BlockA;
    data.insert(data.end(), BlockB.begin(), BlockB.end());
    chunks.push_back(chunk("data", data));
    return riff(chunks);
}

std::vector<std::int16_t> concat(std::vector<std::int16_t> a,
                                 const std::vector<std::int16_t>& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

void waves() {
    const auto all = concat(SamplesA, SamplesB);
    {
        const auto w = Wave::parse(standard_wave(10));
        check(bool(w), "ADPCM wave with a partial last block parses");
        if (w) {
            check(w->encoding() == WaveEncoding::ms_adpcm &&
                      w->channels() == 1 && w->sample_rate() == 44100 &&
                      w->block_align() == 9 && w->samples_per_block() == 6 &&
                      w->coefficients().size() == 7 &&
                      w->bits_per_sample() == 4,
                  "format fields are exposed");
            check(w->decodable_frames() == 10 && w->frames() == 10 &&
                      std::ranges::equal(w->samples(), all),
                  "full and partial blocks decode in order");
            check(w->chunks().size() == 3 && !w->final_pad_missing(),
                  "chunk list is kept");
        }
    }
    {
        const auto w = Wave::parse(standard_wave(8));
        check(w && w->frames() == 8 && w->decodable_frames() == 10 &&
                  std::ranges::equal(
                      w->samples(),
                      std::vector<std::int16_t>(all.begin(), all.begin() + 8)),
              "a smaller fact trims the frames");
    }
    {
        const auto w = Wave::parse(standard_wave(11));
        check(w && w->frames() == 10 && w->fact_frames() == 11u,
              "fact larger by one frame is tolerated, decodable kept");
        const auto r = Wave::parse(standard_wave(12));
        check(!r && r.error().code == WaveErrorCode::invalid_data,
              "fact larger by two frames is refused");
        const auto n = Wave::parse(standard_wave(std::nullopt));
        check(n && n->frames() == 10 && !n->fact_frames(),
              "no fact: all decodable frames");
    }
    {
        // Odd data (9 bytes) as the last chunk, without its pad byte.
        const Bytes odd = BlockA;
        const auto w =
            Wave::parse(riff({adpcm_fmt(1, 9, 6), chunk("data", odd, false)}));
        check(w && w->final_pad_missing() && w->frames() == 6,
              "missing final pad byte is accepted and reported");
        const auto padded =
            Wave::parse(riff({adpcm_fmt(1, 9, 6), chunk("data", odd)}));
        check(padded && !padded->final_pad_missing(),
              "padded odd chunk is normal");
    }
    {
        Bytes smpl;
        for (int i = 0; i < 7; ++i)
            put(smpl, 0, 4);
        put(smpl, 1, 4); // loops
        put(smpl, 0, 4); // sampler data
        put(smpl, 3, 4);
        put(smpl, 0, 4);
        put(smpl, 2, 4);
        put(smpl, 9, 4);
        put(smpl, 0, 4);
        put(smpl, 0, 4);
        const auto w = Wave::parse(riff(
            {adpcm_fmt(1, 9, 6), chunk("data", BlockA), chunk("smpl", smpl)}));
        check(w && w->loops().size() == 1 && w->loops()[0].cue_point_id == 3 &&
                  w->loops()[0].start == 2 && w->loops()[0].end == 9,
              "smpl loops are exposed");
        Bytes short_smpl = smpl;
        short_smpl.resize(40);
        check(!Wave::parse(riff({adpcm_fmt(1, 9, 6), chunk("data", BlockA),
                                 chunk("smpl", short_smpl)})),
              "smpl loops past the chunk are refused");
    }
    {
        Bytes f;
        put(f, 1, 2);
        put(f, 2, 2);
        put(f, 48000, 4);
        put(f, 192000, 4);
        put(f, 4, 2);
        put(f, 16, 2);
        const auto w = Wave::parse(riff(
            {chunk("fmt ", f),
             chunk("data", bytes({1, 0, 0xFF, 0xFF, 0, 0x80, 0xFF, 0x7F}))}));
        check(w && w->encoding() == WaveEncoding::pcm && w->frames() == 2 &&
                  std::ranges::equal(
                      w->samples(),
                      std::vector<std::int16_t>{1, -1, -32768, 32767}),
              "16-bit stereo PCM");
        check(!Wave::parse(
                  riff({chunk("fmt ", f), chunk("data", bytes({1, 0, 2}))})),
              "PCM data ending inside a frame is refused");
        Bytes f8 = f;
        f8[14] = std::byte{8};
        f8[12] = std::byte{2};
        check(!Wave::parse(riff({chunk("fmt ", f8), chunk("data", Bytes{})})),
              "8-bit PCM is refused");
        Bytes fl = f;
        fl[0] = std::byte{3};
        const auto r =
            Wave::parse(riff({chunk("fmt ", fl), chunk("data", Bytes{})}));
        check(!r && r.error().code == WaveErrorCode::unsupported_format,
              "float WAVE is refused");
    }
    {
        const auto d =
            Wave::parse(riff({adpcm_fmt(2, 15, 3), chunk("data", BlockD)}));
        check(d && d->channels() == 2 && d->frames() == 3 &&
                  std::ranges::equal(d->samples(), SamplesD),
              "stereo ADPCM wave");
    }
}

bool refused(const Bytes& b, WaveErrorCode code, WaveReadLimits limits = {}) {
    const auto w = Wave::parse(b, limits);
    if (w) {
        std::cerr << "  accepted\n";
        return false;
    }
    if (w.error().code != code)
        std::cerr << "  got " << int(w.error().code) << ": " << w.error().detail
                  << '\n';
    return w.error().code == code;
}

void refusals() {
    const auto good = standard_wave(10);
    Bytes magic = good;
    magic[0] = std::byte{'X'};
    check(refused(magic, WaveErrorCode::invalid_header), "magic");
    Bytes trailing = good;
    trailing.push_back(std::byte{0});
    check(refused(trailing, WaveErrorCode::invalid_header),
          "bytes after the RIFF size");
    Bytes cut = good;
    cut.resize(cut.size() - 1);
    check(refused(cut, WaveErrorCode::truncated), "truncated resource");
    check(refused(Bytes(8), WaveErrorCode::truncated), "short header");
    check(refused(riff({adpcm_fmt(1, 9, 6), adpcm_fmt(1, 9, 6),
                        chunk("data", BlockA)}),
                  WaveErrorCode::invalid_chunk),
          "duplicate fmt");
    check(refused(riff({adpcm_fmt(1, 9, 6)}), WaveErrorCode::invalid_chunk),
          "missing data");
    check(refused(riff({chunk("data", BlockA), adpcm_fmt(1, 9, 6)}),
                  WaveErrorCode::invalid_chunk),
          "fmt after data");
    check(refused(riff({adpcm_fmt(1, 9, 5), chunk("data", BlockA)}),
                  WaveErrorCode::invalid_format),
          "samples per block disagree with the block align");
    check(refused(riff({adpcm_fmt(1, 9, 6, {}), chunk("data", BlockA)}),
                  WaveErrorCode::invalid_format),
          "empty coefficient table");
    check(
        refused(riff({adpcm_fmt(1, 9, 6, Standard, 8), chunk("data", BlockA)}),
                WaveErrorCode::invalid_format),
        "ADPCM with 8 bits per sample");
    check(refused(riff({adpcm_fmt(1, 6, 0), chunk("data", BlockA)}),
                  WaveErrorCode::invalid_format),
          "block align shorter than the header");
    check(refused(riff({adpcm_fmt(3, 30, 6), chunk("data", Bytes{})}),
                  WaveErrorCode::unsupported_format),
          "three channels");
    Bytes predictor = BlockA;
    predictor[0] = std::byte{9};
    check(refused(riff({adpcm_fmt(1, 9, 6), chunk("data", predictor)}),
                  WaveErrorCode::invalid_data),
          "predictor index without a coefficient");
    Bytes tail = BlockA;
    tail.insert(tail.end(), {std::byte{0}, std::byte{0}, std::byte{0}});
    check(refused(riff({adpcm_fmt(1, 9, 6), chunk("data", tail)}),
                  WaveErrorCode::invalid_data),
          "last block shorter than its header");
    Bytes big_chunk = good;
    big_chunk[16] = std::byte{0xFF}; // fmt size
    check(refused(big_chunk, WaveErrorCode::truncated),
          "chunk past the RIFF end");
    WaveReadLimits small;
    small.max_file_bytes = 16;
    check(refused(good, WaveErrorCode::resource_limit, small), "size limit");
    WaveReadLimits frames;
    frames.max_frames = 9;
    check(refused(good, WaveErrorCode::resource_limit, frames), "frame limit");
    Bytes short_fact = riff(
        {adpcm_fmt(1, 9, 6), chunk("fact", bytes({1})), chunk("data", BlockA)});
    check(refused(short_fact, WaveErrorCode::invalid_chunk), "short fact");
}

void writer() {
    const std::vector<float> values{0.0f, 1.0f, -1.0f, 0.5f, 2.0f, -3.0f};
    const auto encoded = encode_pcm16_wave(values, 2, 48000);
    check(bool(encoded) && encoded->size() == 44 + 12,
          "PCM16 writer: header and data");
    if (encoded) {
        const auto w = Wave::parse(*encoded);
        check(w && w->channels() == 2 && w->sample_rate() == 48000 &&
                  std::ranges::equal(w->samples(),
                                     std::vector<std::int16_t>{0, 32767, -32767,
                                                               16384, 32767,
                                                               -32767}),
              "PCM16 writer output reads back (saturated, rounded)");
    }
    check(!encode_pcm16_wave(values, 4, 48000), "partial frame is refused");
    check(!encode_pcm16_wave(values, 0, 48000), "zero channels refused");
    check(!encode_pcm16_wave(values, 2, 0), "zero rate refused");
}

void official(const std::filesystem::path& root) {
    std::size_t banks = 0, waves = 0, refused_waves = 0, excess = 0,
                missing_pad = 0;
    std::map<std::string, std::size_t> formats;
    for (const auto& entry :
         std::filesystem::recursive_directory_iterator(root / "Sound")) {
        if (!entry.is_regular_file() || entry.path().extension() != ".bnk")
            continue;
        const auto bank = BankArchive::read_file(entry.path());
        if (!bank)
            continue;
        ++banks;
        for (std::size_t i = 0; i < bank->entries().size(); ++i) {
            const auto& e = bank->entries()[i];
            if (e.tree_path.find("/.wav/") == std::string::npos)
                continue;
            ++waves;
            const auto stored = bank->stored_bytes(i);
            const auto w = stored ? Wave::parse(*stored)
                                  : std::expected<Wave, WaveError>(
                                        std::unexpected(WaveError{}));
            if (!w) {
                ++refused_waves;
                std::cerr << entry.path().filename().string() << ' ' << e.name
                          << ": " << w.error().detail << '\n';
                continue;
            }
            if (w->fact_frames() && *w->fact_frames() > w->decodable_frames())
                ++excess;
            if (w->final_pad_missing())
                ++missing_pad;
            formats[std::to_string(int(w->encoding())) + "/" +
                    std::to_string(w->channels()) + "/" +
                    std::to_string(w->sample_rate()) + "/" +
                    std::to_string(w->block_align())]++;
        }
    }
    std::cout << "official sound banks " << banks << ", wav members " << waves
              << ", refused " << refused_waves << ", fact+1 " << excess
              << ", missing pad " << missing_pad << '\n';
    for (const auto& [f, n] : formats)
        std::cout << "  format " << f << ": " << n << '\n';
    check(waves > 0 && refused_waves == 0,
          "every official wav member parses and decodes");
}
} // namespace

int main(int argc, char** argv) {
    blocks();
    waves();
    refusals();
    writer();
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--official-root")
            official(argv[i + 1]);
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
