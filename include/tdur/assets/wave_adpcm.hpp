#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tdur::assets {

// RIFF WAVE members of the PC sound banks (Euro/Bnk/Sound/**/*.bnk, '.wav'
// extension group). Every one of the 1 439 members of the tested copy is
// Microsoft ADPCM, mono, 44 100 Hz, 1 024-byte blocks (wave_adpcm.md).
// This reader also accepts 16-bit PCM and stereo ADPCM, which the public
// formats define, so that synthetic fixtures can cover them. Decoding
// follows the public Microsoft ADPCM algorithm; the game's own decoder
// (sound driver code in the protected range) is not read.
struct WaveReadLimits {
    std::size_t max_file_bytes = 64U * 1024U * 1024U;
    std::uint64_t max_frames = 1ULL << 26;
    std::size_t max_chunks = 256;
    std::size_t max_coefficients = 256;
};

enum class WaveErrorCode {
    resource_limit,
    truncated,
    invalid_header,
    invalid_chunk,
    unsupported_format,
    invalid_format,
    invalid_data,
};

struct WaveError {
    WaveErrorCode code{};
    std::size_t offset{};
    std::string detail;
};

enum class WaveEncoding : std::uint16_t {
    pcm = 1,      // 16-bit little-endian PCM only.
    ms_adpcm = 2, // Microsoft ADPCM, 4 bits per sample.
};

struct WaveChunk {
    std::array<char, 4> id{};
    std::size_t offset{}; // Offset of the chunk body in the RIFF bytes.
    std::uint32_t size{}; // Declared body size.
};

// One loop of a 'smpl' chunk, fields as stored (positions in frames).
// Exposed only: no player of this project applies them yet.
struct WaveSampleLoop {
    std::uint32_t cue_point_id{};
    std::uint32_t type{};
    std::uint32_t start{};
    std::uint32_t end{};
    std::uint32_t fraction{};
    std::uint32_t play_count{};
};

struct MsAdpcmCoefficient {
    std::int16_t first{};
    std::int16_t second{};
};

class Wave {
  public:
    // Validates the whole RIFF structure, then decodes every frame to
    // interleaved 16-bit samples. Frame count: the 'fact' value when it
    // does not exceed the decodable frames; a 'fact' larger by exactly one
    // frame (418 game members) is tolerated and the decodable count is
    // kept; any larger excess is refused. An odd-sized last chunk without
    // its pad byte (217 game members) is accepted and reported.
    [[nodiscard]] static std::expected<Wave, WaveError>
    parse(std::span<const std::byte> bytes, WaveReadLimits limits = {});

    [[nodiscard]] WaveEncoding encoding() const noexcept { return encoding_; }
    [[nodiscard]] std::uint16_t channels() const noexcept { return channels_; }
    [[nodiscard]] std::uint32_t sample_rate() const noexcept {
        return sample_rate_;
    }
    [[nodiscard]] std::uint32_t average_bytes_per_second() const noexcept {
        return average_bytes_per_second_;
    }
    [[nodiscard]] std::uint16_t block_align() const noexcept {
        return block_align_;
    }
    [[nodiscard]] std::uint16_t bits_per_sample() const noexcept {
        return bits_per_sample_;
    }
    // Frames of a full block (ADPCM); 1 for PCM.
    [[nodiscard]] std::uint16_t samples_per_block() const noexcept {
        return samples_per_block_;
    }
    [[nodiscard]] std::span<const MsAdpcmCoefficient>
    coefficients() const noexcept {
        return coefficients_;
    }
    [[nodiscard]] std::optional<std::uint32_t> fact_frames() const noexcept {
        return fact_frames_;
    }
    // Frames the data chunk holds, partial last block included.
    [[nodiscard]] std::uint64_t decodable_frames() const noexcept {
        return decodable_frames_;
    }
    [[nodiscard]] std::uint64_t frames() const noexcept {
        return samples_.size() / channels_;
    }
    // Interleaved samples, frames() * channels() values.
    [[nodiscard]] std::span<const std::int16_t> samples() const noexcept {
        return samples_;
    }
    [[nodiscard]] std::span<const WaveSampleLoop> loops() const noexcept {
        return loops_;
    }
    [[nodiscard]] std::span<const WaveChunk> chunks() const noexcept {
        return chunks_;
    }
    [[nodiscard]] bool final_pad_missing() const noexcept {
        return final_pad_missing_;
    }

  private:
    WaveEncoding encoding_{WaveEncoding::pcm};
    std::uint16_t channels_{1};
    std::uint32_t sample_rate_{};
    std::uint32_t average_bytes_per_second_{};
    std::uint16_t block_align_{};
    std::uint16_t bits_per_sample_{};
    std::uint16_t samples_per_block_{1};
    std::vector<MsAdpcmCoefficient> coefficients_;
    std::optional<std::uint32_t> fact_frames_;
    std::uint64_t decodable_frames_{};
    std::vector<std::int16_t> samples_;
    std::vector<WaveSampleLoop> loops_;
    std::vector<WaveChunk> chunks_;
    bool final_pad_missing_{};
};

// Frames held by one ADPCM block of `bytes` bytes, partial last blocks
// included; 0 when the block is too short for its header (7 bytes per
// channel).
[[nodiscard]] std::uint32_t ms_adpcm_block_frames(std::size_t bytes,
                                                  std::uint16_t channels);

// Decodes one Microsoft ADPCM block into `frames` interleaved frames
// (public algorithm: per-channel header of predictor index, delta and two
// history samples, then signed nibbles, high nibble first; prediction
// (s1 * c1 + s2 * c2) >> 8; delta adapted by the standard table and kept
// at 16 or more; samples saturated to 16 bits). Refused when the block is
// shorter than its frames need or a predictor index has no coefficient.
[[nodiscard]] std::expected<std::vector<std::int16_t>, WaveError>
decode_ms_adpcm_block(std::span<const std::byte> block, std::uint16_t channels,
                      std::span<const MsAdpcmCoefficient> coefficients,
                      std::uint32_t frames);

// Measurement output of this project (not a game format): interleaved
// floats to a 16-bit PCM RIFF WAVE, each value saturated to [-1, 1] and
// rounded to the nearest of 32767 steps. Refused for 0 or more than 8
// channels, a rate outside 1..384000, a partial frame or more than 4 GiB.
[[nodiscard]] std::expected<std::vector<std::byte>, WaveError>
encode_pcm16_wave(std::span<const float> interleaved, std::uint16_t channels,
                  std::uint32_t sample_rate);

} // namespace tdur::assets
