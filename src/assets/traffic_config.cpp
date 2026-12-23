#include "tdur/assets/traffic_config.hpp"

#include <charconv>
#include <cmath>
#include <new>
#include <string_view>
#include <utility>

namespace tdur::assets {
namespace {

std::unexpected<TrafficConfigError>
fail(TrafficConfigErrorCode code, std::size_t offset, std::string detail) {
    return std::unexpected(TrafficConfigError{code, offset, std::move(detail)});
}

struct Attribute {
    std::string_view name;
    std::string_view value;
};

bool name_start(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}
bool name_char(char c) {
    return name_start(c) || (c >= '0' && c <= '9') || c == '-' || c == '.' ||
           c == ':';
}
bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

struct Parsed {
    std::uint32_t version_{};
    std::vector<TrafficZone> zones_;
    std::vector<TrafficDistributionPoint> speed_;
    std::vector<TrafficDistributionPoint> safety_;
    std::size_t other_elements_{};
};

// Minimal well-formedness reader for the subset used by the file: prolog,
// comments, elements with quoted attributes, ignored text.
class Reader {
  public:
    Reader(std::string_view text, const TrafficConfigLimits& limits)
        : text_(text), limits_(limits) {}

    std::expected<Parsed, TrafficConfigError> run();

  private:
    std::expected<void, TrafficConfigError>
    element_open(std::string_view name,
                 const std::vector<Attribute>& attributes, std::size_t at);
    std::expected<void, TrafficConfigError> element_close();

    std::string_view text_;
    const TrafficConfigLimits& limits_;
    std::vector<std::string_view> stack_;
    std::size_t elements_{};
    Parsed config_;
    bool root_seen_{};
    std::optional<std::size_t> declared_zones_;
};

std::expected<double, TrafficConfigError>
number(std::string_view text, std::size_t at, bool allow_negative) {
    double value{};
    const auto [end, error] =
        std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() ||
        !std::isfinite(value) || (!allow_negative && value < 0))
        return fail(TrafficConfigErrorCode::invalid_value, at,
                    "Invalid number: " + std::string(text));
    return value;
}

std::expected<std::uint32_t, TrafficConfigError>
unsigned_number(std::string_view text, std::size_t at) {
    std::uint32_t value{};
    const auto [end, error] =
        std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size())
        return fail(TrafficConfigErrorCode::invalid_value, at,
                    "Invalid integer: " + std::string(text));
    return value;
}

const Attribute* find(const std::vector<Attribute>& attributes,
                      std::string_view name) {
    for (const auto& attribute : attributes)
        if (attribute.name == name)
            return &attribute;
    return nullptr;
}

std::expected<void, TrafficConfigError>
Reader::element_open(std::string_view name,
                     const std::vector<Attribute>& attributes, std::size_t at) {
    const auto depth = stack_.size();
    const auto parent = depth ? stack_.back() : std::string_view{};
    const auto grand = depth > 1 ? stack_[depth - 2] : std::string_view{};
    const auto required = [&](std::string_view attribute)
        -> std::expected<std::string_view, TrafficConfigError> {
        const auto* found = find(attributes, attribute);
        if (!found)
            return fail(TrafficConfigErrorCode::missing_element, at,
                        std::string(name) + " lacks " + std::string(attribute));
        return found->value;
    };
    if (depth == 0) {
        if (root_seen_)
            return fail(TrafficConfigErrorCode::malformed, at,
                        "Second root element");
        root_seen_ = true;
        if (name != "AICONFIG")
            return fail(TrafficConfigErrorCode::missing_element, at,
                        "Root element is not AICONFIG");
        const auto version = required("version");
        if (!version)
            return std::unexpected(version.error());
        const auto parsed = unsigned_number(*version, at);
        if (!parsed)
            return std::unexpected(parsed.error());
        config_.version_ = *parsed;
        return {};
    }
    if (depth == 1 && name == "VEHICLE_REPARTITION") {
        if (declared_zones_)
            return fail(TrafficConfigErrorCode::malformed, at,
                        "Second VEHICLE_REPARTITION");
        const auto zones = required("nb_zones");
        if (!zones)
            return std::unexpected(zones.error());
        const auto parsed = unsigned_number(*zones, at);
        if (!parsed)
            return std::unexpected(parsed.error());
        if (*parsed > limits_.max_zones)
            return fail(TrafficConfigErrorCode::resource_limit, at,
                        "Zone count exceeds the limit");
        declared_zones_ = *parsed;
        return {};
    }
    if (depth == 2 && parent == "VEHICLE_REPARTITION") {
        if (name != "ZONE")
            return fail(TrafficConfigErrorCode::malformed, at,
                        "VEHICLE_REPARTITION holds a non-ZONE element");
        if (config_.zones_.size() >= limits_.max_zones)
            return fail(TrafficConfigErrorCode::resource_limit, at,
                        "Zone count exceeds the limit");
        const auto density = required("nb_traffic_per_lane_kilometer");
        if (!density)
            return std::unexpected(density.error());
        const auto parsed = number(*density, at, false);
        if (!parsed)
            return std::unexpected(parsed.error());
        config_.zones_.push_back({*parsed, {}});
        return {};
    }
    if (depth == 3 && parent == "ZONE" && grand == "VEHICLE_REPARTITION") {
        if (name != "VEHICLE")
            return fail(TrafficConfigErrorCode::malformed, at,
                        "ZONE holds a non-VEHICLE element");
        auto& zone = config_.zones_.back();
        if (zone.vehicles.size() >= limits_.max_vehicles_per_zone)
            return fail(TrafficConfigErrorCode::resource_limit, at,
                        "Vehicle count exceeds the limit");
        const auto id = required("database_id");
        const auto frequency = required("frequency");
        if (!id || !frequency)
            return std::unexpected(id ? frequency.error() : id.error());
        const auto parsed_id = unsigned_number(*id, at);
        const auto parsed_frequency = number(*frequency, at, false);
        if (!parsed_id || !parsed_frequency)
            return std::unexpected(parsed_id ? parsed_frequency.error()
                                             : parsed_id.error());
        zone.vehicles.push_back({*parsed_id, *parsed_frequency});
        return {};
    }
    if (depth == 2 && name == "POINT" &&
        (parent == "SPEED_DISTRIB" || parent == "SECDIST_DISTRIB")) {
        auto& points =
            parent == "SPEED_DISTRIB" ? config_.speed_ : config_.safety_;
        if (points.size() >= limits_.max_points)
            return fail(TrafficConfigErrorCode::resource_limit, at,
                        "Distribution point count exceeds the limit");
        const auto value = required("val");
        const auto frequency = required("freq");
        if (!value || !frequency)
            return std::unexpected(value ? frequency.error() : value.error());
        const auto v = number(*value, at, true);
        const auto f = number(*frequency, at, false);
        if (!v || !f)
            return std::unexpected(v ? f.error() : v.error());
        points.push_back({*v, *f});
        return {};
    }
    if (depth == 1 && (name == "SPEED_DISTRIB" || name == "SECDIST_DISTRIB"))
        return {};
    ++config_.other_elements_;
    return {};
}

std::expected<Parsed, TrafficConfigError> Reader::run() {
    std::size_t i = 0;
    const auto n = text_.size();
    while (i < n) {
        const char c = text_[i];
        if (c != '<') {
            if (stack_.empty() && !space(c))
                return fail(TrafficConfigErrorCode::malformed, i,
                            "Text outside the root element");
            if (c == '&' || c == '>')
                return fail(TrafficConfigErrorCode::malformed, i,
                            "Unsupported character in text");
            ++i;
            continue;
        }
        const auto at = i;
        if (text_.substr(i, 4) == "<!--") {
            const auto end = text_.find("-->", i + 4);
            if (end == std::string_view::npos)
                return fail(TrafficConfigErrorCode::malformed, i,
                            "Unterminated comment");
            i = end + 3;
            continue;
        }
        if (text_.substr(i, 2) == "<?") {
            if (root_seen_)
                return fail(TrafficConfigErrorCode::malformed, i,
                            "Processing instruction after the root");
            const auto end = text_.find("?>", i + 2);
            if (end == std::string_view::npos)
                return fail(TrafficConfigErrorCode::malformed, i,
                            "Unterminated processing instruction");
            i = end + 2;
            continue;
        }
        const bool closing = text_.substr(i, 2) == "</";
        i += closing ? 2 : 1;
        const auto name_begin = i;
        if (i >= n || !name_start(text_[i]))
            return fail(TrafficConfigErrorCode::malformed, i,
                        "Invalid element name");
        while (i < n && name_char(text_[i]))
            ++i;
        const auto name = text_.substr(name_begin, i - name_begin);
        if (closing) {
            while (i < n && space(text_[i]))
                ++i;
            if (i >= n || text_[i] != '>')
                return fail(TrafficConfigErrorCode::malformed, i,
                            "Invalid closing tag");
            ++i;
            if (stack_.empty() || stack_.back() != name)
                return fail(TrafficConfigErrorCode::malformed, at,
                            "Closing tag does not match");
            stack_.pop_back();
            continue;
        }
        std::vector<Attribute> attributes;
        bool empty = false;
        while (true) {
            const auto before = i;
            while (i < n && space(text_[i]))
                ++i;
            if (i >= n)
                return fail(TrafficConfigErrorCode::malformed, i,
                            "Unterminated tag");
            if (text_[i] == '>') {
                ++i;
                break;
            }
            if (text_.substr(i, 2) == "/>") {
                i += 2;
                empty = true;
                break;
            }
            if (i == before || !name_start(text_[i]))
                return fail(TrafficConfigErrorCode::malformed, i,
                            "Invalid attribute");
            const auto attribute_begin = i;
            while (i < n && name_char(text_[i]))
                ++i;
            const auto attribute =
                text_.substr(attribute_begin, i - attribute_begin);
            if (i >= n || text_[i] != '=' || i + 1 >= n ||
                (text_[i + 1] != '"' && text_[i + 1] != '\''))
                return fail(TrafficConfigErrorCode::malformed, i,
                            "Attribute without a quoted value");
            const char quote = text_[i + 1];
            const auto end = text_.find(quote, i + 2);
            if (end == std::string_view::npos)
                return fail(TrafficConfigErrorCode::malformed, i,
                            "Unterminated attribute value");
            const auto value = text_.substr(i + 2, end - i - 2);
            if (value.find_first_of("<&") != std::string_view::npos)
                return fail(TrafficConfigErrorCode::malformed, i,
                            "Unsupported character in an attribute");
            if (find(attributes, attribute))
                return fail(TrafficConfigErrorCode::malformed, i,
                            "Repeated attribute");
            attributes.push_back({attribute, value});
            i = end + 1;
        }
        if (++elements_ > limits_.max_elements)
            return fail(TrafficConfigErrorCode::resource_limit, at,
                        "Element count exceeds the limit");
        if (stack_.empty() && root_seen_)
            return fail(TrafficConfigErrorCode::malformed, at,
                        "Second root element");
        const auto opened = element_open(name, attributes, at);
        if (!opened)
            return std::unexpected(opened.error());
        if (!empty) {
            if (stack_.size() >= limits_.max_depth)
                return fail(TrafficConfigErrorCode::resource_limit, at,
                            "Element depth exceeds the limit");
            stack_.push_back(name);
        }
    }
    if (!stack_.empty() || !root_seen_)
        return fail(TrafficConfigErrorCode::malformed, n,
                    "Document ends inside an element");
    if (!declared_zones_)
        return fail(TrafficConfigErrorCode::missing_element, n,
                    "VEHICLE_REPARTITION is missing");
    if (*declared_zones_ != config_.zones_.size())
        return fail(TrafficConfigErrorCode::count_mismatch, n,
                    "nb_zones differs from the ZONE elements");
    return std::move(config_);
}

template <class Item>
std::optional<std::size_t> pick(std::span<const Item> items, double u,
                                double Item::* weight) {
    double total = 0;
    for (const auto& item : items)
        total += item.*weight;
    if (!(total > 0) || !(u >= 0) || !(u < 1))
        return std::nullopt;
    const double wanted = u * total;
    double sum = 0;
    std::optional<std::size_t> last;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (!(items[i].*weight > 0))
            continue;
        sum += items[i].*weight;
        last = i;
        if (wanted < sum)
            return i;
    }
    return last;
}

} // namespace

std::expected<TrafficConfig, TrafficConfigError>
TrafficConfig::parse(std::span<const std::byte> bytes,
                     TrafficConfigLimits limits) {
    try {
        if (bytes.size() > limits.max_bytes)
            return fail(TrafficConfigErrorCode::resource_limit, 0,
                        "Traffic configuration exceeds the byte limit");
        std::size_t size = bytes.size();
        // Up to one block of NUL bytes ends the decoded text.
        std::size_t nuls = 0;
        while (size > 0 && bytes[size - 1] == std::byte{0} && nuls < 8) {
            --size;
            ++nuls;
        }
        std::string_view text(reinterpret_cast<const char*>(bytes.data()),
                              size);
        for (std::size_t i = 0; i < text.size(); ++i) {
            const auto c = static_cast<unsigned char>(text[i]);
            if (c == 0 || (c < 0x20 && c != '\t' && c != '\r' && c != '\n'))
                return fail(TrafficConfigErrorCode::malformed, i,
                            "Control byte in the text");
        }
        Reader reader(text, limits);
        auto parsed = reader.run();
        if (!parsed)
            return std::unexpected(parsed.error());
        TrafficConfig config;
        config.version_ = parsed->version_;
        config.zones_ = std::move(parsed->zones_);
        config.speed_ = std::move(parsed->speed_);
        config.safety_ = std::move(parsed->safety_);
        config.other_elements_ = parsed->other_elements_;
        return config;
    } catch (const std::bad_alloc&) {
        return fail(TrafficConfigErrorCode::resource_limit, 0,
                    "Insufficient memory for the traffic configuration");
    }
}

std::optional<std::size_t>
pick_weighted(std::span<const TrafficVehicleSlot> slots, double u) noexcept {
    return pick(slots, u, &TrafficVehicleSlot::frequency);
}

std::optional<std::size_t>
pick_weighted(std::span<const TrafficDistributionPoint> points,
              double u) noexcept {
    return pick(points, u, &TrafficDistributionPoint::frequency);
}

std::expected<std::vector<TrafficModelName>, std::string>
traffic_model_names(const DatabaseTable& cars, const DatabaseStrings& texts,
                    std::span<const std::uint32_t> database_ids) {
    const auto id_column = cars.unique_column("ID_Car");
    const auto model_column = cars.unique_column("Car_Model");
    const auto version_column = cars.unique_column("Car_Version");
    if (!id_column || !model_column || !version_column)
        return std::unexpected(
            "TDU_CarPhysicsData lacks ID_Car, Car_Model or Car_Version");
    std::vector<TrafficModelName> result;
    for (const auto wanted : database_ids) {
        std::optional<std::size_t> found;
        for (std::size_t row = 0; row < cars.rows().size(); ++row) {
            const auto id = cars.integer_value(row, *id_column);
            if (!id || *id != std::int64_t(wanted))
                continue;
            if (found)
                return std::unexpected("Database id " + std::to_string(wanted) +
                                       " names several rows");
            found = row;
        }
        if (!found)
            return std::unexpected("Database id " + std::to_string(wanted) +
                                   " has no row");
        const auto model_token = cars.value(*found, *model_column);
        const auto version_token = cars.value(*found, *version_column);
        if (!model_token || !version_token)
            return std::unexpected("Car_Model or Car_Version is unreadable");
        const auto model = texts.unique_value(*model_token);
        const auto version = texts.unique_value(*version_token);
        if (!model || !version)
            return std::unexpected("Database id " + std::to_string(wanted) +
                                   ": model or version text not unique");
        std::string stem(*model);
        stem += *version;
        if (stem.empty() || stem.size() > 64 ||
            stem.find_first_of("/\\:.") != std::string::npos)
            return std::unexpected("Database id " + std::to_string(wanted) +
                                   ": unusable bank stem");
        for (const char c : stem)
            if (static_cast<unsigned char>(c) < 0x20 ||
                static_cast<unsigned char>(c) > 0x7e)
                return std::unexpected("Database id " + std::to_string(wanted) +
                                       ": non-ASCII bank stem");
        result.push_back({wanted, std::move(stem)});
    }
    return result;
}

} // namespace tdur::assets
