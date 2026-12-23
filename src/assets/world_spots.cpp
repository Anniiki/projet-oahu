#include "tdur/assets/world_spots.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <new>

namespace tdur::assets {
namespace {
constexpr std::size_t HeaderBytes = 16;
constexpr std::size_t ChunkHeaderBytes = 16;
constexpr std::size_t RecordBytes = 64;

std::uint32_t word(std::span<const std::byte> bytes, std::size_t offset) {
    std::uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i)
        value |= std::to_integer<std::uint32_t>(bytes[offset + i]) << (i * 8);
    return value;
}

std::unexpected<WorldSpotsError> error(WorldSpotsErrorCode code,
                                       std::size_t offset, const char* detail) {
    return std::unexpected(WorldSpotsError{code, offset, detail});
}
} // namespace

std::string WorldSpot::label() const {
    std::string result;
    for (const auto value : name_bytes) {
        if (value == std::byte{0})
            break;
        result.push_back(static_cast<char>(value));
    }
    return result;
}

bool WorldSpot::label_ends_with(std::string_view suffix) const {
    const auto text = label();
    return text.size() >= suffix.size() &&
           std::equal(suffix.rbegin(), suffix.rend(), text.rbegin());
}

std::expected<WorldSpots, WorldSpotsError>
WorldSpots::parse(std::span<const std::byte> bytes, WorldSpotsLimits limits) {
    if (bytes.size() > limits.max_file_bytes || bytes.size() > UINT32_MAX)
        return error(WorldSpotsErrorCode::resource_limit, 0,
                     "Spot file exceeds byte budget");
    if (bytes.size() < HeaderBytes + ChunkHeaderBytes)
        return error(WorldSpotsErrorCode::truncated, bytes.size(),
                     "Spot file is shorter than its headers");
    if (std::memcmp(bytes.data(), ".SPT", 4) != 0)
        return error(WorldSpotsErrorCode::unsupported_layout, 0,
                     "Missing .SPT marker");
    if (word(bytes, 4) != 1)
        return error(WorldSpotsErrorCode::unsupported_version, 4,
                     "Unsupported spot version");
    if (std::memcmp(bytes.data() + HeaderBytes, "SPTA", 4) != 0)
        return error(WorldSpotsErrorCode::unsupported_layout, HeaderBytes,
                     "Missing SPTA chunk");
    const auto size = std::size_t(word(bytes, HeaderBytes + 4));
    if (size < ChunkHeaderBytes || size > bytes.size() - HeaderBytes)
        return error(WorldSpotsErrorCode::truncated, HeaderBytes + 4,
                     "SPTA chunk exceeds the file");
    if (HeaderBytes + size != bytes.size() ||
        (size - ChunkHeaderBytes) % RecordBytes)
        return error(WorldSpotsErrorCode::unsupported_layout, HeaderBytes + 4,
                     "SPTA is not a whole table of 64-byte records");
    const auto count = (size - ChunkHeaderBytes) / RecordBytes;
    if (count > limits.max_spots)
        return error(WorldSpotsErrorCode::resource_limit, HeaderBytes,
                     "Spot count exceeds budget");
    WorldSpots result;
    result.header_word_ = word(bytes, 8);
    try {
        result.spots_.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto offset =
                HeaderBytes + ChunkHeaderBytes + i * RecordBytes;
            WorldSpot spot;
            spot.source_offset = std::uint32_t(offset);
            std::memcpy(spot.name_bytes.data(), bytes.data() + offset, 16);
            for (std::size_t axis = 0; axis < 3; ++axis) {
                const auto value =
                    std::bit_cast<float>(word(bytes, offset + 16 + axis * 4));
                if (!std::isfinite(value))
                    return error(WorldSpotsErrorCode::non_finite_position,
                                 offset + 16 + axis * 4,
                                 "Non-finite spot position");
                spot.position[axis] = value;
            }
            std::memcpy(spot.opaque_tail.data(), bytes.data() + offset + 28,
                        spot.opaque_tail.size());
            result.spots_.push_back(spot);
        }
    } catch (const std::bad_alloc&) {
        return error(WorldSpotsErrorCode::resource_limit, 0,
                     "Spot allocation failed");
    }
    return result;
}

std::vector<std::size_t>
WorldSpots::find_suffix(std::string_view suffix) const {
    std::vector<std::size_t> result;
    for (std::size_t i = 0; i < spots_.size(); ++i)
        if (spots_[i].label_ends_with(suffix))
            result.push_back(i);
    return result;
}

} // namespace tdur::assets
