#include "tdur/assets/road_network_ia.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <new>
#include <utility>

namespace tdur::assets {
namespace {

using Bytes = std::span<const std::byte>;

// Tags are stored as 32-bit little-endian integers of four characters:
// the bytes of "HEAD" read "DAEH" in the file.
constexpr std::uint32_t tag(char a, char b, char c, char d) {
    return (std::uint32_t(std::uint8_t(a)) << 24U) |
           (std::uint32_t(std::uint8_t(b)) << 16U) |
           (std::uint32_t(std::uint8_t(c)) << 8U) |
           std::uint32_t(std::uint8_t(d));
}
constexpr std::uint32_t tag_head = tag('H', 'E', 'A', 'D');
constexpr std::uint32_t tag_node = tag('N', 'O', 'D', 'E');
constexpr std::uint32_t tag_road = tag('R', 'O', 'A', 'D');
constexpr std::uint32_t tag_prof = tag('P', 'R', 'O', 'F');
constexpr std::uint32_t tag_name = tag('N', 'A', 'M', 'E');
constexpr std::uint32_t tag_enta = tag('E', 'N', 'T', 'A');
constexpr std::uint32_t tag_deta = tag('D', 'E', 'T', 'A');
constexpr std::uint32_t tag_jdet = tag('J', 'D', 'E', 'T');

// File magics, stored as plain characters.
constexpr std::array<char, 4> map_magic{'R', 'I', '1', '5'};
constexpr std::array<char, 4> detail_magic{'D', 'I', '1', '5'};

constexpr std::size_t road_record_bytes = 48;
constexpr std::size_t node_header_bytes = 28;
constexpr std::size_t profile_header_bytes = 36;
constexpr std::size_t profile_point_bytes = 12;
constexpr std::size_t section_header_bytes = 20;

std::unexpected<RoadIaError> fail(RoadIaErrorCode code, std::size_t offset,
                                  std::string detail) {
    return std::unexpected(RoadIaError{code, offset, std::move(detail)});
}

bool contains(Bytes bytes, std::size_t offset, std::size_t size) {
    return offset <= bytes.size() && size <= bytes.size() - offset;
}

std::uint8_t u8(Bytes b, std::size_t o) {
    return std::to_integer<std::uint8_t>(b[o]);
}
std::uint16_t u16(Bytes b, std::size_t o) {
    return static_cast<std::uint16_t>(u8(b, o) | (u8(b, o + 1) << 8U));
}
std::uint32_t u32(Bytes b, std::size_t o) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i)
        value |= std::uint32_t(u8(b, o + i)) << (i * 8U);
    return value;
}
float f32(Bytes b, std::size_t o) { return std::bit_cast<float>(u32(b, o)); }

bool magic_at(Bytes b, std::size_t o, const std::array<char, 4>& magic) {
    for (std::size_t i = 0; i < 4; ++i)
        if (u8(b, o + i) != std::uint8_t(magic[i]))
            return false;
    return true;
}

// A finite float, or a refusal.
std::expected<float, RoadIaError> finite(Bytes b, std::size_t o,
                                         const char* what) {
    const auto value = f32(b, o);
    if (!std::isfinite(value))
        return fail(RoadIaErrorCode::invalid_value, o,
                    std::string(what) + " is not finite");
    return value;
}

// Self-relative offset: the stored value is counted from its own field.
std::expected<std::size_t, RoadIaError> relative_offset(Bytes b,
                                                        std::size_t field) {
    const auto value = std::size_t(u32(b, field));
    if (value > b.size() || field > b.size() - value)
        return fail(RoadIaErrorCode::invalid_header, field,
                    "Section offset is outside the file");
    return field + value;
}

} // namespace

std::vector<RoadProfileLane> RoadProfile::lanes(std::uint32_t kind) const {
    std::vector<RoadProfileLane> result;
    for (std::size_t i = 0; i + 1 < points.size(); ++i) {
        if (points[i].kind != kind)
            continue;
        const auto a = points[i].x, b = points[i + 1].x;
        result.push_back({(a + b) / 2, std::abs(b - a)});
    }
    return result;
}

std::expected<RoadMapIA, RoadIaError> RoadMapIA::parse(Bytes b,
                                                       RoadIaLimits limits) {
    try {
        if (b.size() > limits.max_bytes)
            return fail(RoadIaErrorCode::resource_limit, 0,
                        "Road map exceeds the byte limit");
        if (!contains(b, 0, 0x2C))
            return fail(RoadIaErrorCode::truncated, 0,
                        "Road map header is truncated");
        if (!magic_at(b, 0, map_magic))
            return fail(RoadIaErrorCode::invalid_magic, 0,
                        "Expected the RI15 road map magic");
        if (u32(b, 4) != tag_head)
            return fail(RoadIaErrorCode::invalid_header, 4,
                        "Expected the HEAD tag");
        const std::size_t node_count = u32(b, 8);
        const std::size_t road_count = u32(b, 12);
        const std::size_t profile_count = u32(b, 16);
        if (node_count > limits.max_nodes || road_count > limits.max_roads ||
            profile_count > limits.max_profiles)
            return fail(RoadIaErrorCode::resource_limit, 8,
                        "Road map counts exceed the limits");
        std::array<std::size_t, 4> sections{};
        for (std::size_t i = 0; i < sections.size(); ++i) {
            const auto offset = relative_offset(b, 0x14 + 4 * i);
            if (!offset)
                return std::unexpected(offset.error());
            sections[i] = *offset;
        }
        RoadMapIA map;
        map.raw_header_24_ = u32(b, 0x24);
        const std::size_t speed_count = u32(b, 0x28);
        if (speed_count > limits.max_speeds)
            return fail(RoadIaErrorCode::resource_limit, 0x28,
                        "Speed count exceeds the limit");
        std::size_t o = 0x2C;
        if (!contains(b, o, 4 * speed_count))
            return fail(RoadIaErrorCode::truncated, o, "Speeds are truncated");
        for (std::size_t i = 0; i < speed_count; ++i, o += 4) {
            const auto speed = finite(b, o, "Speed");
            if (!speed)
                return std::unexpected(speed.error());
            if (!(*speed > 0))
                return fail(RoadIaErrorCode::invalid_value, o,
                            "Speed is not positive");
            map.speeds_.push_back(*speed);
        }
        if (!(o <= sections[0] && sections[0] <= sections[1] &&
              sections[1] <= sections[2] && sections[2] <= sections[3] &&
              sections[3] <= b.size()))
            return fail(RoadIaErrorCode::invalid_header, 0x14,
                        "Sections are not in file order");

        // Nodes fill the space up to the road section.
        map.nodes_.reserve(node_count);
        for (std::size_t n = 0; n < node_count; ++n) {
            if (!contains(b, o, node_header_bytes) ||
                o + node_header_bytes > sections[0])
                return fail(RoadIaErrorCode::truncated, o,
                            "Node record is truncated");
            if (u32(b, o) != tag_node)
                return fail(RoadIaErrorCode::invalid_record, o,
                            "Expected a NODE record");
            RoadMapNode node;
            node.index = u32(b, o + 4);
            if (node.index != n + 1)
                return fail(RoadIaErrorCode::invalid_record, o + 4,
                            "Node indices are not consecutive from 1");
            const std::size_t links = u8(b, o + 8);
            if (links > limits.max_links_per_node)
                return fail(RoadIaErrorCode::resource_limit, o + 8,
                            "Node link count exceeds the limit");
            node.raw_09 = {u8(b, o + 9), u8(b, o + 10), u8(b, o + 11)};
            for (std::size_t i = 0; i < 3; ++i) {
                const auto value = finite(b, o + 12 + 4 * i, "Node position");
                if (!value)
                    return std::unexpected(value.error());
                node.position[i] = *value;
            }
            node.raw_18 = u32(b, o + 24);
            const auto list = o + node_header_bytes;
            if (!contains(b, list, 4 * links) || list + 4 * links > sections[0])
                return fail(RoadIaErrorCode::truncated, list,
                            "Node road list is truncated");
            for (std::size_t i = 0; i < links; ++i) {
                const auto road = u32(b, list + 4 * i);
                if (road == 0 || road > road_count)
                    return fail(RoadIaErrorCode::invalid_reference,
                                list + 4 * i,
                                "Node lists a road outside the table");
                node.roads.push_back(road);
            }
            o = list + 4 * links;
            map.nodes_.push_back(std::move(node));
        }
        if (o != sections[0])
            return fail(RoadIaErrorCode::invalid_header, o,
                        "Nodes do not end at the road section");

        // Roads: fixed records up to the profile section.
        if (road_count * road_record_bytes != sections[1] - sections[0])
            return fail(RoadIaErrorCode::invalid_header, sections[0],
                        "Road section size differs from the road count");
        map.roads_.reserve(road_count);
        for (std::size_t r = 0; r < road_count; ++r) {
            const auto p = sections[0] + r * road_record_bytes;
            if (u32(b, p) != tag_road)
                return fail(RoadIaErrorCode::invalid_record, p,
                            "Expected a ROAD record");
            RoadMapRoad road;
            road.index = u32(b, p + 4);
            if (road.index != r + 1)
                return fail(RoadIaErrorCode::invalid_record, p + 4,
                            "Road indices are not consecutive from 1");
            road.backward_lanes = u8(b, p + 8);
            road.forward_lanes = u8(b, p + 9);
            road.raw_0a = {u8(b, p + 10), u8(b, p + 11)};
            road.raw_0c = u32(b, p + 12);
            road.length_m = u16(b, p + 16);
            road.raw_12 = u16(b, p + 18);
            road.raw_14 = u32(b, p + 20);
            road.raw_18 = u32(b, p + 24);
            road.start_node = u32(b, p + 28);
            road.end_node = u32(b, p + 32);
            road.raw_24 = {u32(b, p + 36), u32(b, p + 40), u32(b, p + 44)};
            if (road.start_node > node_count || road.end_node > node_count)
                return fail(RoadIaErrorCode::invalid_reference, p + 28,
                            "Road names a node outside the table");
            map.roads_.push_back(road);
        }

        // Profiles up to the name section.
        o = sections[1];
        map.profiles_.reserve(profile_count);
        for (std::size_t i = 0; i < profile_count; ++i) {
            if (!contains(b, o, profile_header_bytes) ||
                o + profile_header_bytes > sections[2])
                return fail(RoadIaErrorCode::truncated, o,
                            "Profile record is truncated");
            if (u32(b, o) != tag_prof)
                return fail(RoadIaErrorCode::invalid_record, o,
                            "Expected a PROF record");
            RoadProfile profile;
            profile.index = u32(b, o + 4);
            if (profile.index != i + 1)
                return fail(RoadIaErrorCode::invalid_record, o + 4,
                            "Profile indices are not consecutive from 1");
            profile.raw_08 = u32(b, o + 8);
            profile.raw_0c = f32(b, o + 12);
            const std::size_t points = u32(b, o + 16);
            profile.backward_lanes = u32(b, o + 20);
            profile.forward_lanes = u32(b, o + 24);
            const auto width = finite(b, o + 28, "Profile width");
            const auto total = finite(b, o + 32, "Profile total width");
            if (!width || !total)
                return std::unexpected(width ? total.error() : width.error());
            profile.width = *width;
            profile.total_width = *total;
            if (points < 2 || points > limits.max_profile_points)
                return fail(RoadIaErrorCode::resource_limit, o + 16,
                            "Profile point count is outside 2..limit");
            const auto list = o + profile_header_bytes;
            if (!contains(b, list, points * profile_point_bytes) ||
                list + points * profile_point_bytes > sections[2])
                return fail(RoadIaErrorCode::truncated, list,
                            "Profile points are truncated");
            for (std::size_t k = 0; k < points; ++k) {
                const auto q = list + k * profile_point_bytes;
                const auto x = finite(b, q, "Profile point");
                const auto y = finite(b, q + 4, "Profile point");
                if (!x || !y)
                    return std::unexpected(x ? y.error() : x.error());
                profile.points.push_back({*x, *y, u32(b, q + 8)});
            }
            // The header counts must equal the strips of kinds 2 and 3.
            if (profile.lanes(RoadProfile::backward_lane_kind).size() !=
                    profile.backward_lanes ||
                profile.lanes(RoadProfile::forward_lane_kind).size() !=
                    profile.forward_lanes)
                return fail(RoadIaErrorCode::invalid_value, o + 20,
                            "Profile lane counts differ from its strips");
            o = list + points * profile_point_bytes;
            map.profiles_.push_back(std::move(profile));
        }
        if (o != sections[2])
            return fail(RoadIaErrorCode::invalid_header, o,
                        "Profiles do not end at the name section");

        // Names: NUL-terminated printable strings up to the last section.
        if (!contains(b, o, 4) || u32(b, o) != tag_name)
            return fail(RoadIaErrorCode::invalid_record, o,
                        "Expected the NAME section");
        o += 4;
        std::string current;
        for (; o < sections[3]; ++o) {
            const auto c = u8(b, o);
            if (c == 0) {
                if (map.names_.size() >= limits.max_names)
                    return fail(RoadIaErrorCode::resource_limit, o,
                                "Name count exceeds the limit");
                map.names_.push_back(std::move(current));
                current.clear();
            } else if (c < 0x20 || c > 0x7e) {
                return fail(RoadIaErrorCode::invalid_value, o,
                            "Name byte is not printable");
            } else {
                current.push_back(char(c));
            }
        }
        if (!current.empty())
            return fail(RoadIaErrorCode::truncated, o,
                        "Last name is not terminated");
        if (!contains(b, sections[3], 4) || u32(b, sections[3]) != tag_enta)
            return fail(RoadIaErrorCode::invalid_record, sections[3],
                        "Expected the ENTA section");
        map.grid_offset_ = sections[3];
        return map;
    } catch (const std::bad_alloc&) {
        return fail(RoadIaErrorCode::resource_limit, 0,
                    "Insufficient memory for the road map");
    }
}

std::span<const float> RoadMapIA::speeds() const noexcept { return speeds_; }
std::uint32_t RoadMapIA::raw_header_24() const noexcept {
    return raw_header_24_;
}
std::span<const RoadMapNode> RoadMapIA::nodes() const noexcept {
    return nodes_;
}
std::span<const RoadMapRoad> RoadMapIA::roads() const noexcept {
    return roads_;
}
std::span<const RoadProfile> RoadMapIA::profiles() const noexcept {
    return profiles_;
}
std::span<const std::string> RoadMapIA::names() const noexcept {
    return names_;
}
std::size_t RoadMapIA::raw_grid_offset() const noexcept { return grid_offset_; }
const RoadMapNode* RoadMapIA::node(std::uint32_t index) const noexcept {
    return index == 0 || index > nodes_.size() ? nullptr : &nodes_[index - 1];
}
const RoadMapRoad* RoadMapIA::road(std::uint32_t index) const noexcept {
    return index == 0 || index > roads_.size() ? nullptr : &roads_[index - 1];
}
const RoadProfile* RoadMapIA::profile(std::uint32_t index) const noexcept {
    return index == 0 || index > profiles_.size() ? nullptr
                                                  : &profiles_[index - 1];
}

std::expected<RoadDetailIA, RoadIaError>
RoadDetailIA::parse(Bytes b, RoadIaLimits limits) {
    try {
        if (b.size() > limits.max_bytes)
            return fail(RoadIaErrorCode::resource_limit, 0,
                        "Road detail exceeds the byte limit");
        if (!contains(b, 0, 12))
            return fail(RoadIaErrorCode::truncated, 0,
                        "Road detail header is truncated");
        if (!magic_at(b, 0, detail_magic))
            return fail(RoadIaErrorCode::invalid_magic, 0,
                        "Expected the DI15 road detail magic");
        if (u32(b, 4) != tag_head)
            return fail(RoadIaErrorCode::invalid_header, 4,
                        "Expected the HEAD tag");
        const std::size_t road_count = u32(b, 8);
        if (road_count > limits.max_roads)
            return fail(RoadIaErrorCode::resource_limit, 8,
                        "Road count exceeds the limit");
        RoadDetailIA detail;
        detail.roads_.reserve(road_count);
        std::size_t o = 12;
        for (std::size_t r = 0; r < road_count; ++r) {
            if (!contains(b, o, 12))
                return fail(RoadIaErrorCode::truncated, o,
                            "Detail record is truncated");
            if (u32(b, o) != tag_deta)
                return fail(RoadIaErrorCode::invalid_record, o,
                            "Expected a DETA record");
            RoadDetail road;
            road.road = u32(b, o + 4);
            if (road.road != r + 1)
                return fail(RoadIaErrorCode::invalid_record, o + 4,
                            "Detail indices are not consecutive from 1");
            const std::size_t count = u32(b, o + 8);
            if (count == 0 || count > limits.max_sections_per_road)
                return fail(RoadIaErrorCode::resource_limit, o + 8,
                            "Section count is outside 1..limit");
            if (!contains(b, o + 12, 4 * count))
                return fail(RoadIaErrorCode::truncated, o + 12,
                            "Section table is truncated");
            // Sections follow the table without gaps; offsets count from
            // the record start.
            std::size_t next = o + 12 + 4 * count;
            for (std::size_t s = 0; s < count; ++s) {
                const std::size_t relative = u32(b, o + 12 + 4 * s);
                if (o + relative != next)
                    return fail(RoadIaErrorCode::invalid_record, o + 12 + 4 * s,
                                "Section offset is not contiguous");
                const auto p = next;
                if (!contains(b, p, section_header_bytes))
                    return fail(RoadIaErrorCode::truncated, p,
                                "Section header is truncated");
                const std::size_t points = u16(b, p);
                if (points < 4 || (points - 1) % 3 != 0 ||
                    points > limits.max_section_points)
                    return fail(RoadIaErrorCode::invalid_value, p,
                                "Section point count is not 1 + 3k");
                RoadDetailSection section;
                section.raw_02 = u16(b, p + 2);
                section.profile = u32(b, p + 4);
                section.backward_lanes = u8(b, p + 8);
                section.forward_lanes = u8(b, p + 9);
                section.raw_0a = u16(b, p + 10);
                section.raw_0c = u32(b, p + 12);
                section.raw_10 = u32(b, p + 16);
                const std::size_t segments = (points - 1) / 3;
                const std::size_t bytes = 16 + segments * 40;
                const auto q0 = p + section_header_bytes;
                if (!contains(b, q0, bytes))
                    return fail(RoadIaErrorCode::truncated, q0,
                                "Section points are truncated");
                std::size_t q = q0;
                const auto point = [&](std::size_t at)
                    -> std::expected<std::array<float, 3>, RoadIaError> {
                    std::array<float, 3> v{};
                    for (std::size_t i = 0; i < 3; ++i) {
                        const auto value =
                            finite(b, at + 4 * i, "Section control point");
                        if (!value)
                            return std::unexpected(value.error());
                        v[i] = *value;
                    }
                    return v;
                };
                // P0 and its value, then per segment three points and one
                // value.
                for (std::size_t g = 0; g <= segments; ++g) {
                    const std::size_t in_group = g == 0 ? 1 : 3;
                    for (std::size_t k = 0; k < in_group; ++k) {
                        const auto v = point(q);
                        if (!v)
                            return std::unexpected(v.error());
                        section.points.push_back(*v);
                        q += 12;
                    }
                    const auto value = finite(b, q, "Section point value");
                    if (!value)
                        return std::unexpected(value.error());
                    section.raw_point_values.push_back(*value);
                    q += 4;
                }
                next = q;
                road.sections.push_back(std::move(section));
            }
            o = next;
            detail.roads_.push_back(std::move(road));
        }
        // Junction outlines, one per node.
        if (!contains(b, o, 4))
            return fail(RoadIaErrorCode::truncated, o,
                        "Junction count is missing");
        const std::size_t junctions = u32(b, o);
        if (junctions > limits.max_nodes)
            return fail(RoadIaErrorCode::resource_limit, o,
                        "Junction count exceeds the limit");
        o += 4;
        detail.junctions_.reserve(junctions);
        for (std::size_t j = 0; j < junctions; ++j) {
            if (!contains(b, o, 12))
                return fail(RoadIaErrorCode::truncated, o,
                            "Junction record is truncated");
            if (u32(b, o) != tag_jdet)
                return fail(RoadIaErrorCode::invalid_record, o,
                            "Expected a JDET record");
            JunctionOutline outline;
            outline.node = u32(b, o + 4);
            if (outline.node != j + 1)
                return fail(RoadIaErrorCode::invalid_record, o + 4,
                            "Junction indices are not consecutive from 1");
            std::size_t total = 0;
            for (std::size_t i = 0; i < 4; ++i) {
                outline.part_points[i] = u8(b, o + 8 + i);
                total += outline.part_points[i];
            }
            if (total > limits.max_junction_points)
                return fail(RoadIaErrorCode::resource_limit, o + 8,
                            "Junction point count exceeds the limit");
            if (!contains(b, o + 12, 8 * total))
                return fail(RoadIaErrorCode::truncated, o + 12,
                            "Junction points are truncated");
            for (std::size_t k = 0; k < total; ++k) {
                const auto x = finite(b, o + 12 + 8 * k, "Junction point");
                const auto z = finite(b, o + 16 + 8 * k, "Junction point");
                if (!x || !z)
                    return std::unexpected(x ? z.error() : x.error());
                outline.points.push_back({*x, *z});
            }
            o += 12 + 8 * total;
            detail.junctions_.push_back(std::move(outline));
        }
        if (o != b.size())
            return fail(RoadIaErrorCode::invalid_record, o,
                        "Bytes follow the last junction");
        return detail;
    } catch (const std::bad_alloc&) {
        return fail(RoadIaErrorCode::resource_limit, 0,
                    "Insufficient memory for the road detail");
    }
}

std::span<const RoadDetail> RoadDetailIA::roads() const noexcept {
    return roads_;
}
std::span<const JunctionOutline> RoadDetailIA::junctions() const noexcept {
    return junctions_;
}
const RoadDetail* RoadDetailIA::road(std::uint32_t index) const noexcept {
    return index == 0 || index > roads_.size() ? nullptr : &roads_[index - 1];
}

std::expected<RoadNetworkCheck, RoadIaError>
check_road_network(const RoadMapIA& map, const RoadDetailIA& detail) {
    if (map.roads().size() != detail.roads().size())
        return fail(RoadIaErrorCode::invalid_reference, 0,
                    "Road counts of the two files differ");
    if (map.nodes().size() != detail.junctions().size())
        return fail(RoadIaErrorCode::invalid_reference, 0,
                    "Node and junction counts differ");
    RoadNetworkCheck check;
    for (const auto& road : map.roads()) {
        const auto& sections = detail.roads()[road.index - 1].sections;
        for (const auto& section : sections) {
            ++check.sections;
            const auto* profile = map.profile(section.profile);
            if (!profile) {
                ++check.sections_with_unknown_profile;
                continue;
            }
            if (profile->backward_lanes != section.backward_lanes ||
                profile->forward_lanes != section.forward_lanes)
                ++check.sections_with_other_lanes;
        }
        const auto& first = sections.front();
        const auto& last = sections.back();
        if (first.backward_lanes != road.backward_lanes ||
            first.forward_lanes != road.forward_lanes ||
            last.backward_lanes != road.backward_lanes ||
            last.forward_lanes != road.forward_lanes)
            ++check.roads_with_other_end_lanes;
        for (const auto end : {road.start_node, road.end_node}) {
            if (end == 0)
                continue;
            const auto& listed = map.node(end)->roads;
            if (std::ranges::find(listed, road.index) == listed.end())
                ++check.road_ends_not_listed;
        }
    }
    for (const auto& node : map.nodes()) {
        for (const auto index : node.roads) {
            const auto* road = map.road(index);
            if (road->start_node != node.index && road->end_node != node.index)
                ++check.node_links_not_touching;
        }
        const auto& outline = detail.junctions()[node.index - 1];
        const auto parts = std::ranges::count_if(
            outline.part_points, [](std::uint8_t n) { return n != 0; });
        if (parts != std::ptrdiff_t(node.extra_outline_parts()) + 1)
            ++check.junctions_with_other_parts;
    }
    return check;
}

std::array<double, 3> bezier_point(std::span<const std::array<float, 3>, 4> p,
                                   double t) noexcept {
    const double u = 1 - t;
    const double a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t,
                 d = t * t * t;
    std::array<double, 3> r{};
    for (std::size_t i = 0; i < 3; ++i)
        r[i] = a * p[0][i] + b * p[1][i] + c * p[2][i] + d * p[3][i];
    return r;
}

std::array<double, 3> bezier_tangent(std::span<const std::array<float, 3>, 4> p,
                                     double t) noexcept {
    const double u = 1 - t;
    std::array<double, 3> r{};
    for (std::size_t i = 0; i < 3; ++i)
        r[i] = 3 * u * u * (double(p[1][i]) - p[0][i]) +
               6 * u * t * (double(p[2][i]) - p[1][i]) +
               3 * t * t * (double(p[3][i]) - p[2][i]);
    return r;
}

} // namespace tdur::assets
