#pragma once

// Traffic population data of `DataBase/AIConfig.xml`: density per
// zone, vehicle mix and the two distributions, read from the decoded text
// (the file uses the resource encoding of the .db tables, decoded by
// decode_database_resource). The mapping of a vehicle database id to its
// traffic bank comes from TDU_CarPhysicsData. Only the elements below are
// interpreted; the other elements must be well formed and are counted.
// See docs/evidence/traffic_config.md. No game data is embedded.

#include "tdur/assets/database.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tdur::assets {

struct TrafficConfigLimits {
    std::size_t max_bytes = 4U * 1024U * 1024U;
    std::size_t max_depth = 32;
    std::size_t max_zones = 64;
    std::size_t max_vehicles_per_zone = 256;
    std::size_t max_points = 256;
    std::size_t max_elements = 100'000;
};

enum class TrafficConfigErrorCode {
    resource_limit,
    malformed,
    missing_element,
    invalid_value,
    count_mismatch,
};

struct TrafficConfigError {
    TrafficConfigErrorCode code{};
    std::size_t offset{};
    std::string detail;
};

struct TrafficVehicleSlot {
    std::uint32_t database_id{};
    double frequency{};
};

struct TrafficZone {
    double traffic_per_lane_km{}; // attribute nb_traffic_per_lane_kilometer
    std::vector<TrafficVehicleSlot> vehicles;
};

struct TrafficDistributionPoint {
    double value{};
    double frequency{};
};

class TrafficConfig {
  public:
    // Text after decoding; trailing NUL bytes of the last block are allowed.
    [[nodiscard]] static std::expected<TrafficConfig, TrafficConfigError>
    parse(std::span<const std::byte> text, TrafficConfigLimits limits = {});

    [[nodiscard]] std::uint32_t version() const noexcept { return version_; }
    [[nodiscard]] std::span<const TrafficZone> zones() const noexcept {
        return zones_;
    }
    [[nodiscard]] std::span<const TrafficDistributionPoint>
    speed_distribution() const noexcept {
        return speed_;
    }
    [[nodiscard]] std::span<const TrafficDistributionPoint>
    safety_distance_distribution() const noexcept {
        return safety_;
    }
    // Elements outside the interpreted ones (well formed, not read).
    [[nodiscard]] std::size_t other_elements() const noexcept {
        return other_elements_;
    }

  private:
    std::uint32_t version_{};
    std::vector<TrafficZone> zones_;
    std::vector<TrafficDistributionPoint> speed_;
    std::vector<TrafficDistributionPoint> safety_;
    std::size_t other_elements_{};
};

// Weighted choice, a policy of this project (the original draw is not
// reconstructed): the slot whose cumulative frequency first exceeds
// u * total, u in [0, 1). Nothing when every frequency is zero.
[[nodiscard]] std::optional<std::size_t>
pick_weighted(std::span<const TrafficVehicleSlot> slots, double u) noexcept;
[[nodiscard]] std::optional<std::size_t>
pick_weighted(std::span<const TrafficDistributionPoint> points,
              double u) noexcept;

// Bank stem of a traffic vehicle: the texts of its Car_Model and
// Car_Version tokens joined, as the readable routine 9AB590 joins two text
// fields of the car record into "%sVehicules\Traffic\%s%s.bnk".
struct TrafficModelName {
    std::uint32_t database_id{};
    std::string bank_stem;
};
[[nodiscard]] std::expected<std::vector<TrafficModelName>, std::string>
traffic_model_names(const DatabaseTable& cars, const DatabaseStrings& texts,
                    std::span<const std::uint32_t> database_ids);

} // namespace tdur::assets
