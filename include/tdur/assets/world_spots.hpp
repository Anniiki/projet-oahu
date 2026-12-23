#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::assets {

struct WorldSpotsLimits {
    std::size_t max_file_bytes = 16U * 1024U * 1024U;
    std::size_t max_spots = 100'000;
};

enum class WorldSpotsErrorCode {
    truncated,
    unsupported_version,
    unsupported_layout,
    non_finite_position,
    resource_limit,
};

struct WorldSpotsError {
    WorldSpotsErrorCode code{};
    std::size_t offset{};
    std::string detail;
};

struct WorldSpot {
    std::uint32_t source_offset{};
    // Record +00..+0F, raw. Some records start with four non-text bytes
    // before their name; nothing is decoded or trimmed here.
    std::array<std::byte, 16> name_bytes{};
    // World position at +10..+1B: X, Y (height), Z, as stored.
    std::array<float, 3> position{};
    // Record +1C..+3F, uninterpreted.
    std::array<std::byte, 36> opaque_tail{};

    // Raw bytes up to the first NUL (at most 16), not guaranteed text.
    [[nodiscard]] std::string label() const;
    [[nodiscard]] bool label_ends_with(std::string_view suffix) const;
};

// Level spot table (Level/Hawai/HawaiSpt.bnk, member Hawai.spt): ".SPT"
// version 1, then one SPTA chunk of 64-byte records. Observed PC layout of
// that member only. The per-sector .spt members use another record form:
// 380 of 381 are refused by size, but one of 992 bytes passes the size check
// and must not be read with this reader.
class WorldSpots {
  public:
    [[nodiscard]] static std::expected<WorldSpots, WorldSpotsError>
    parse(std::span<const std::byte> bytes, WorldSpotsLimits limits = {});

    // File +08, uninterpreted.
    [[nodiscard]] std::uint32_t header_word() const noexcept {
        return header_word_;
    }
    [[nodiscard]] std::span<const WorldSpot> spots() const noexcept {
        return spots_;
    }
    // Records whose label ends with suffix, in source order.
    [[nodiscard]] std::vector<std::size_t>
    find_suffix(std::string_view suffix) const;

  private:
    std::uint32_t header_word_{};
    std::vector<WorldSpot> spots_;
};

} // namespace tdur::assets
