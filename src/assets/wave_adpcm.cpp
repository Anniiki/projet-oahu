#include "tdur/assets/wave_adpcm.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <utility>

namespace tdur::assets {
namespace {

// Public Microsoft ADPCM step adaptation table.
constexpr std::array<std::int64_t, 16> AdaptationTable{
    230, 230, 230, 230, 307, 409, 512, 614,
    768, 614, 512, 409, 307, 230, 230, 230};
constexpr std::int64_t MinimumDelta = 16;
// Guard of this reader: a hostile stream cannot grow the step without
// bound. It never binds on the game's members (wave_adpcm.md).
constexpr std::int64_t MaximumDelta = std::numeric_limits<std::int32_t>::max();
constexpr std::uint32_t MaxSampleRate = 384000;

std::unexpected<WaveError> fail(WaveErrorCode code, std::size_t offset,
                                std::string detail) {
    return std::unexpected(WaveError{code, offset, std::move(detail)});
}

std::uint16_t u16(std::span<const std::byte> b, std::size_t at) {
    return std::uint16_t(std::to_integer<unsigned>(b[at]) |
                         (std::to_integer<unsigned>(b[at + 1]) << 8));
}
std::int16_t s16(std::span<const std::byte> b, std::size_t at) {
    return std::bit_cast<std::int16_t>(u16(b, at));
}
std::uint32_t u32(std::span<const std::byte> b, std::size_t at) {
    return std::uint32_t(u16(b, at)) | (std::uint32_t(u16(b, at + 2)) << 16);
}
bool id_is(std::span<const std::byte> b, std::size_t at, const char* id) {
    for (std::size_t i = 0; i < 4; ++i)
        if (std::to_integer<char>(b[at + i]) != id[i])
            return false;
    return true;
}

std::int16_t saturate(std::int64_t v) {
    return std::int16_t(
        std::clamp<std::int64_t>(v, std::numeric_limits<std::int16_t>::min(),
                                 std::numeric_limits<std::int16_t>::max()));
}

} // namespace

std::uint32_t ms_adpcm_block_frames(std::size_t bytes, std::uint16_t channels) {
    if (channels == 0 || bytes < std::size_t(7) * channels)
        return 0;
    const std::size_t nibbles = (bytes - std::size_t(7) * channels) * 2;
    const std::size_t frames = 2 + nibbles / channels;
    return frames > std::numeric_limits<std::uint32_t>::max()
               ? std::numeric_limits<std::uint32_t>::max()
               : std::uint32_t(frames);
}

std::expected<std::vector<std::int16_t>, WaveError>
decode_ms_adpcm_block(std::span<const std::byte> block, std::uint16_t channels,
                      std::span<const MsAdpcmCoefficient> coefficients,
                      std::uint32_t frames) {
    if (channels < 1 || channels > 2)
        return fail(WaveErrorCode::unsupported_format, 0,
                    "MS ADPCM channel count must be 1 or 2");
    if (frames == 0)
        return std::vector<std::int16_t>{};
    if (frames > ms_adpcm_block_frames(block.size(), channels))
        return fail(WaveErrorCode::truncated, 0,
                    "MS ADPCM block is shorter than its frames");
    struct State {
        std::int64_t c1{}, c2{}, delta{}, s1{}, s2{};
    };
    std::array<State, 2> state{};
    for (std::uint16_t c = 0; c < channels; ++c) {
        const auto predictor = std::to_integer<std::size_t>(block[c]);
        if (predictor >= coefficients.size())
            return fail(WaveErrorCode::invalid_data, c,
                        "MS ADPCM predictor index has no coefficient");
        state[c].c1 = coefficients[predictor].first;
        state[c].c2 = coefficients[predictor].second;
        state[c].delta = s16(block, channels + std::size_t(2) * c);
        state[c].s1 = s16(block, std::size_t(3) * channels + 2 * c);
        state[c].s2 = s16(block, std::size_t(5) * channels + 2 * c);
    }
    std::vector<std::int16_t> out;
    out.reserve(std::size_t(frames) * channels);
    for (std::uint16_t c = 0; c < channels; ++c)
        out.push_back(std::int16_t(state[c].s2));
    if (frames >= 2)
        for (std::uint16_t c = 0; c < channels; ++c)
            out.push_back(std::int16_t(state[c].s1));
    const std::size_t total = std::size_t(frames) * channels;
    std::size_t nibble = 0;
    const std::size_t first = std::size_t(7) * channels;
    while (out.size() < total) {
        const auto byte = std::to_integer<unsigned>(block[first + nibble / 2]);
        const unsigned code = (nibble % 2 == 0) ? (byte >> 4) : (byte & 0x0f);
        auto& s = state[nibble % channels];
        const std::int64_t predicted = (s.s1 * s.c1 + s.s2 * s.c2) >> 8;
        const std::int64_t signed_code =
            (code & 8) ? std::int64_t(code) - 16 : std::int64_t(code);
        const std::int16_t sample = saturate(predicted + signed_code * s.delta);
        out.push_back(sample);
        s.s2 = s.s1;
        s.s1 = sample;
        s.delta = std::clamp<std::int64_t>(
            (AdaptationTable[code] * s.delta) >> 8, MinimumDelta, MaximumDelta);
        ++nibble;
    }
    return out;
}

std::expected<std::vector<std::byte>, WaveError>
encode_pcm16_wave(std::span<const float> interleaved, std::uint16_t channels,
                  std::uint32_t sample_rate) {
    if (channels < 1 || channels > 8)
        return fail(WaveErrorCode::unsupported_format, 0,
                    "Channel count outside 1..8");
    if (sample_rate < 1 || sample_rate > MaxSampleRate)
        return fail(WaveErrorCode::invalid_format, 0,
                    "Sample rate outside 1..384000");
    if (interleaved.size() % channels)
        return fail(WaveErrorCode::invalid_data, 0, "Partial frame");
    const std::uint64_t data = std::uint64_t(interleaved.size()) * 2;
    if (data + 36 > std::numeric_limits<std::uint32_t>::max())
        return fail(WaveErrorCode::resource_limit, 0, "WAVE exceeds 4 GiB");
    std::vector<std::byte> out;
    out.reserve(std::size_t(data) + 44);
    const auto put = [&](std::uint32_t v, int bytes) {
        for (int i = 0; i < bytes; ++i)
            out.push_back(std::byte((v >> (8 * i)) & 0xff));
    };
    const auto tag = [&](const char* id) {
        for (int i = 0; i < 4; ++i)
            out.push_back(std::byte(id[i]));
    };
    tag("RIFF");
    put(std::uint32_t(data + 36), 4);
    tag("WAVE");
    tag("fmt ");
    put(16, 4);
    put(1, 2);
    put(channels, 2);
    put(sample_rate, 4);
    put(sample_rate * 2U * channels, 4);
    put(2U * channels, 2);
    put(16, 2);
    tag("data");
    put(std::uint32_t(data), 4);
    for (const float v : interleaved) {
        const float clamped = std::isnan(v) ? 0.0f : std::clamp(v, -1.0f, 1.0f);
        const auto s = std::int16_t(std::lround(double(clamped) * 32767.0));
        put(std::uint16_t(s), 2);
    }
    return out;
}

std::expected<Wave, WaveError> Wave::parse(std::span<const std::byte> bytes,
                                           WaveReadLimits limits) {
    if (bytes.size() > limits.max_file_bytes)
        return fail(WaveErrorCode::resource_limit, 0,
                    "RIFF size exceeds the configured limit");
    if (bytes.size() < 12)
        return fail(WaveErrorCode::truncated, 0, "RIFF header is truncated");
    if (!id_is(bytes, 0, "RIFF") || !id_is(bytes, 8, "WAVE"))
        return fail(WaveErrorCode::invalid_header, 0,
                    "Not a RIFF WAVE resource");
    const std::uint64_t riff_end = std::uint64_t(u32(bytes, 4)) + 8;
    if (riff_end > bytes.size())
        return fail(WaveErrorCode::truncated, 4,
                    "RIFF size runs past the resource");
    if (riff_end != bytes.size())
        return fail(WaveErrorCode::invalid_header, 4,
                    "RIFF size leaves trailing bytes");

    Wave wave;
    std::optional<std::size_t> fmt_index, data_index, fact_index, smpl_index;
    std::size_t at = 12;
    while (at < riff_end) {
        if (riff_end - at < 8)
            return fail(WaveErrorCode::truncated, at,
                        "Chunk header is truncated");
        if (wave.chunks_.size() >= limits.max_chunks)
            return fail(WaveErrorCode::resource_limit, at,
                        "Too many RIFF chunks");
        WaveChunk chunk;
        for (std::size_t i = 0; i < 4; ++i)
            chunk.id[i] = std::to_integer<char>(bytes[at + i]);
        chunk.size = u32(bytes, at + 4);
        chunk.offset = at + 8;
        const std::uint64_t body_end = std::uint64_t(chunk.offset) + chunk.size;
        if (body_end > riff_end)
            return fail(WaveErrorCode::truncated, at,
                        "Chunk body runs past the RIFF end");
        std::uint64_t next = body_end + (chunk.size & 1U);
        if (next > riff_end) {
            // Odd last chunk without its pad byte.
            wave.final_pad_missing_ = true;
            next = riff_end;
        }
        const auto index = wave.chunks_.size();
        const auto claim =
            [&](std::optional<std::size_t>& slot,
                const char* what) -> std::expected<void, WaveError> {
            if (slot)
                return fail(WaveErrorCode::invalid_chunk, at,
                            std::string("Duplicate ") + what + " chunk");
            slot = index;
            return {};
        };
        std::expected<void, WaveError> claimed;
        if (id_is(bytes, at, "fmt "))
            claimed = claim(fmt_index, "fmt");
        else if (id_is(bytes, at, "data"))
            claimed = claim(data_index, "data");
        else if (id_is(bytes, at, "fact"))
            claimed = claim(fact_index, "fact");
        else if (id_is(bytes, at, "smpl"))
            claimed = claim(smpl_index, "smpl");
        if (!claimed)
            return std::unexpected(claimed.error());
        wave.chunks_.push_back(chunk);
        at = std::size_t(next);
    }
    if (!fmt_index || !data_index)
        return fail(WaveErrorCode::invalid_chunk, 12,
                    "WAVE needs one fmt and one data chunk");
    if (*fmt_index > *data_index)
        return fail(WaveErrorCode::invalid_chunk,
                    wave.chunks_[*fmt_index].offset,
                    "fmt chunk follows the data chunk");

    // Format.
    const auto& fmt = wave.chunks_[*fmt_index];
    const auto f = bytes.subspan(fmt.offset, fmt.size);
    if (f.size() < 16)
        return fail(WaveErrorCode::invalid_format, fmt.offset,
                    "fmt chunk is shorter than 16 bytes");
    const auto tag = u16(f, 0);
    wave.channels_ = u16(f, 2);
    wave.sample_rate_ = u32(f, 4);
    wave.average_bytes_per_second_ = u32(f, 8);
    wave.block_align_ = u16(f, 12);
    wave.bits_per_sample_ = u16(f, 14);
    if (tag != std::uint16_t(WaveEncoding::pcm) &&
        tag != std::uint16_t(WaveEncoding::ms_adpcm))
        return fail(WaveErrorCode::unsupported_format, fmt.offset,
                    "Only PCM and Microsoft ADPCM are read");
    wave.encoding_ = WaveEncoding(tag);
    if (wave.channels_ < 1 || wave.channels_ > 2)
        return fail(WaveErrorCode::unsupported_format, fmt.offset + 2,
                    "Only mono and stereo are read");
    if (wave.sample_rate_ < 1 || wave.sample_rate_ > MaxSampleRate)
        return fail(WaveErrorCode::invalid_format, fmt.offset + 4,
                    "Sample rate outside 1..384000");
    if (wave.encoding_ == WaveEncoding::pcm) {
        if (wave.bits_per_sample_ != 16)
            return fail(WaveErrorCode::unsupported_format, fmt.offset + 14,
                        "Only 16-bit PCM is read");
        if (wave.block_align_ != 2 * wave.channels_)
            return fail(WaveErrorCode::invalid_format, fmt.offset + 12,
                        "PCM block align disagrees with the channels");
        wave.samples_per_block_ = 1;
    } else {
        if (f.size() < 22)
            return fail(WaveErrorCode::invalid_format, fmt.offset,
                        "MS ADPCM fmt has no extension");
        const auto extension = u16(f, 16);
        if (f.size() < std::size_t(18) + extension || extension < 4)
            return fail(WaveErrorCode::invalid_format, fmt.offset + 16,
                        "MS ADPCM extension size is invalid");
        wave.samples_per_block_ = u16(f, 18);
        const std::size_t count = u16(f, 20);
        if (count < 1 || count > limits.max_coefficients ||
            std::size_t(4) + 4 * count > extension)
            return fail(WaveErrorCode::invalid_format, fmt.offset + 20,
                        "MS ADPCM coefficient table is invalid");
        for (std::size_t i = 0; i < count; ++i)
            wave.coefficients_.push_back(
                {s16(f, 22 + 4 * i), s16(f, 24 + 4 * i)});
        if (wave.bits_per_sample_ != 4)
            return fail(WaveErrorCode::invalid_format, fmt.offset + 14,
                        "MS ADPCM needs 4 bits per sample");
        if (wave.block_align_ < 7 * wave.channels_)
            return fail(WaveErrorCode::invalid_format, fmt.offset + 12,
                        "MS ADPCM block is shorter than its header");
        if (wave.samples_per_block_ !=
            ms_adpcm_block_frames(wave.block_align_, wave.channels_))
            return fail(WaveErrorCode::invalid_format, fmt.offset + 18,
                        "MS ADPCM samples per block disagree with the "
                        "block align");
    }

    // Optional frame count and loops.
    if (fact_index) {
        const auto& fact = wave.chunks_[*fact_index];
        if (fact.size < 4)
            return fail(WaveErrorCode::invalid_chunk, fact.offset,
                        "fact chunk is shorter than 4 bytes");
        wave.fact_frames_ = u32(bytes, fact.offset);
    }
    if (smpl_index) {
        const auto& smpl = wave.chunks_[*smpl_index];
        if (smpl.size < 36)
            return fail(WaveErrorCode::invalid_chunk, smpl.offset,
                        "smpl chunk is shorter than its header");
        const std::uint32_t count = u32(bytes, smpl.offset + 28);
        if (std::uint64_t(36) + std::uint64_t(count) * 24 > smpl.size)
            return fail(WaveErrorCode::invalid_chunk, smpl.offset + 28,
                        "smpl loops run past the chunk");
        for (std::uint32_t i = 0; i < count; ++i) {
            const std::size_t o = smpl.offset + 36 + std::size_t(24) * i;
            wave.loops_.push_back({u32(bytes, o), u32(bytes, o + 4),
                                   u32(bytes, o + 8), u32(bytes, o + 12),
                                   u32(bytes, o + 16), u32(bytes, o + 20)});
        }
    }

    // Data.
    const auto& data = wave.chunks_[*data_index];
    const auto d = bytes.subspan(data.offset, data.size);
    const std::size_t block = wave.block_align_;
    const std::size_t full = d.size() / block;
    const std::size_t rest = d.size() % block;
    std::uint64_t decodable = 0;
    if (wave.encoding_ == WaveEncoding::pcm) {
        if (rest)
            return fail(WaveErrorCode::invalid_data, data.offset,
                        "PCM data ends inside a frame");
        decodable = full;
    } else {
        const auto tail = ms_adpcm_block_frames(rest, wave.channels_);
        if (rest && tail == 0)
            return fail(WaveErrorCode::invalid_data, data.offset + full * block,
                        "Last MS ADPCM block is shorter than its header");
        decodable = std::uint64_t(full) * wave.samples_per_block_ + tail;
    }
    wave.decodable_frames_ = decodable;
    std::uint64_t frames = decodable;
    if (wave.fact_frames_) {
        if (*wave.fact_frames_ <= decodable)
            frames = *wave.fact_frames_;
        else if (*wave.fact_frames_ - decodable > 1)
            return fail(WaveErrorCode::invalid_data,
                        wave.chunks_[*fact_index].offset,
                        "fact exceeds the decodable frames by more than one");
    }
    if (frames > limits.max_frames)
        return fail(WaveErrorCode::resource_limit, data.offset,
                    "Frame count exceeds the configured limit");

    wave.samples_.reserve(std::size_t(frames) * wave.channels_);
    if (wave.encoding_ == WaveEncoding::pcm) {
        for (std::size_t i = 0; i < std::size_t(frames) * wave.channels_; ++i)
            wave.samples_.push_back(s16(d, 2 * i));
    } else {
        std::uint64_t left = frames;
        for (std::size_t offset = 0; left > 0; offset += block) {
            const auto bytes_here = std::min(block, d.size() - offset);
            const auto here = std::uint32_t(std::min<std::uint64_t>(
                left, ms_adpcm_block_frames(bytes_here, wave.channels_)));
            auto decoded =
                decode_ms_adpcm_block(d.subspan(offset, bytes_here),
                                      wave.channels_, wave.coefficients_, here);
            if (!decoded) {
                decoded.error().offset += data.offset + offset;
                return std::unexpected(decoded.error());
            }
            wave.samples_.insert(wave.samples_.end(), decoded->begin(),
                                 decoded->end());
            left -= here;
        }
    }
    return wave;
}

} // namespace tdur::assets
