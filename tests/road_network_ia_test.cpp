// Traffic road graph: RI15 road map and DI15 road detail
// readers on synthetic files written below (no game data), every
// truncation, the refusals, the cross-checks and the Bezier helpers. With
// <bank> (never in CTest): read the two members of a local level bank and
// print the counts and cross-checks, for a check by hand.

#include "tdur/assets/bank_archive.hpp"
#include "tdur/assets/road_network_ia.hpp"

#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace tdur::assets;

int checks = 0;
int failures = 0;

#define CHECK(condition)                                                       \
    do {                                                                       \
        ++checks;                                                              \
        if (!(condition)) {                                                    \
            ++failures;                                                        \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition);           \
        }                                                                      \
    } while (false)

class Writer {
  public:
    void u8(std::uint8_t v) { bytes.push_back(std::byte(v)); }
    void u16(std::uint16_t v) {
        u8(std::uint8_t(v & 0xff));
        u8(std::uint8_t(v >> 8));
    }
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i)
            u8(std::uint8_t((v >> (8 * i)) & 0xff));
    }
    void f32(float v) { u32(std::bit_cast<std::uint32_t>(v)); }
    void chars(const char* text) {
        for (; *text; ++text)
            u8(std::uint8_t(*text));
    }
    // Tags are 32-bit little-endian values of four characters.
    void tag(const char* t) {
        u32((std::uint32_t(std::uint8_t(t[0])) << 24) |
            (std::uint32_t(std::uint8_t(t[1])) << 16) |
            (std::uint32_t(std::uint8_t(t[2])) << 8) |
            std::uint32_t(std::uint8_t(t[3])));
    }
    void patch_u32(std::size_t at, std::uint32_t v) {
        for (int i = 0; i < 4; ++i)
            bytes[at + i] = std::byte((v >> (8 * i)) & 0xff);
    }
    std::size_t size() const { return bytes.size(); }
    std::vector<std::byte> bytes;
};

// Three nodes, a two-way road 1 (1 -> 2) and a one-way road 2 (2 -> 3).
std::vector<std::byte> make_map() {
    Writer w;
    w.chars("RI15");
    w.tag("HEAD");
    w.u32(3); // nodes
    w.u32(2); // roads
    w.u32(2); // profiles
    const auto offsets = w.size();
    for (int i = 0; i < 4; ++i)
        w.u32(0);
    w.u32(9); // raw
    w.u32(2); // speeds
    w.f32(8.0f);
    w.f32(20.0f);
    const auto node = [&](std::uint32_t index, float x, float z,
                          std::vector<std::uint32_t> roads) {
        w.tag("NODE");
        w.u32(index);
        w.u8(std::uint8_t(roads.size()));
        w.u8(3);
        w.u8(0); // one outline part
        w.u8(0);
        w.f32(x);
        w.f32(1.0f);
        w.f32(z);
        w.u32(0);
        for (const auto r : roads)
            w.u32(r);
    };
    node(1, 0, 0, {1});
    node(2, 100, 0, {1, 2});
    node(3, 100, 100, {2});
    w.patch_u32(offsets, std::uint32_t(w.size() - offsets));
    const auto road = [&](std::uint32_t index, std::uint8_t back,
                          std::uint8_t forward, std::uint16_t length,
                          std::uint32_t start, std::uint32_t end) {
        w.tag("ROAD");
        w.u32(index);
        w.u8(back);
        w.u8(forward);
        w.u8(7);
        w.u8(0);
        w.u32(0x0102);
        w.u16(length);
        w.u16(0x0408);
        w.u32(0x0705);
        w.u32(0);
        w.u32(start);
        w.u32(end);
        w.u32(0);
        w.u32(0);
        w.u32(0);
    };
    road(1, 1, 1, 90, 1, 2);
    road(2, 0, 2, 90, 2, 3);
    w.patch_u32(offsets + 4, std::uint32_t(w.size() - (offsets + 4)));
    const auto profile = [&](std::uint32_t index,
                             std::vector<std::pair<float, std::uint32_t>> pts,
                             std::uint32_t back, std::uint32_t forward) {
        w.tag("PROF");
        w.u32(index);
        w.u32(back ? 1 : 0);
        w.f32(2.8f);
        w.u32(std::uint32_t(pts.size()));
        w.u32(back);
        w.u32(forward);
        w.f32(10.0f);
        w.f32(11.0f);
        for (const auto& [x, kind] : pts) {
            w.f32(x);
            w.f32(0.2f);
            w.u32(kind);
        }
    };
    profile(1, {{-5.5f, 0}, {-5.0f, 2}, {0.0f, 3}, {5.0f, 1}, {5.5f, 0}}, 1, 1);
    profile(2, {{-4.5f, 0}, {-4.0f, 3}, {0.0f, 3}, {4.0f, 1}, {4.5f, 0}}, 0, 2);
    w.patch_u32(offsets + 8, std::uint32_t(w.size() - (offsets + 8)));
    w.tag("NAME");
    w.chars("FIRST ROAD");
    w.u8(0);
    w.chars("SECOND");
    w.u8(0);
    w.patch_u32(offsets + 12, std::uint32_t(w.size() - (offsets + 12)));
    w.tag("ENTA");
    w.f32(1024.0f);
    return w.bytes;
}

void section(Writer& w, std::uint32_t profile, std::uint8_t back,
             std::uint8_t forward, std::vector<std::array<float, 3>> points) {
    w.u16(std::uint16_t(points.size()));
    w.u16(2);
    w.u32(profile);
    w.u8(back);
    w.u8(forward);
    w.u16(0);
    w.u32(0x19812ac4);
    w.u32(0x00300200);
    for (std::size_t i = 0; i < points.size(); ++i) {
        w.f32(points[i][0]);
        w.f32(points[i][1]);
        w.f32(points[i][2]);
        if (i % 3 == 0)
            w.f32(0.0f);
    }
}

std::vector<std::byte> make_detail() {
    Writer w;
    w.chars("DI15");
    w.tag("HEAD");
    w.u32(2);
    // Road 1: one straight section along +X.
    auto start = w.size();
    w.tag("DETA");
    w.u32(1);
    w.u32(1);
    w.u32(16);
    (void)start;
    section(w, 1, 1, 1, {{5, 1, 0}, {35, 1, 0}, {65, 1, 0}, {95, 1, 0}});
    // Road 2: two sections along +Z.
    start = w.size();
    w.tag("DETA");
    w.u32(2);
    w.u32(2);
    const auto table = w.size();
    w.u32(0);
    w.u32(0);
    w.patch_u32(table, std::uint32_t(w.size() - start));
    section(w, 2, 0, 2,
            {{100, 1, 5}, {100, 1, 20}, {100, 1, 35}, {100, 1, 50}});
    w.patch_u32(table + 4, std::uint32_t(w.size() - start));
    section(w, 2, 0, 2,
            {{100, 1, 50}, {100, 1, 65}, {100, 1, 80}, {100, 1, 95}});
    w.u32(3);
    for (std::uint32_t j = 1; j <= 3; ++j) {
        w.tag("JDET");
        w.u32(j);
        w.u8(3);
        w.u8(0);
        w.u8(0);
        w.u8(0);
        for (int k = 0; k < 3; ++k) {
            w.f32(float(k));
            w.f32(float(j));
        }
    }
    return w.bytes;
}

void test_map() {
    const auto bytes = make_map();
    const auto map = RoadMapIA::parse(bytes);
    CHECK(map.has_value());
    if (!map)
        return;
    CHECK(map->speeds().size() == 2 && map->speeds()[1] == 20.0f);
    CHECK(map->raw_header_24() == 9);
    CHECK(map->nodes().size() == 3);
    CHECK(map->node(2)->roads.size() == 2 && map->node(2)->roads[1] == 2);
    CHECK(map->node(3)->position[2] == 100.0f);
    CHECK(map->node(4) == nullptr && map->node(0) == nullptr);
    CHECK(map->roads().size() == 2);
    const auto* road = map->road(2);
    CHECK(road && road->backward_lanes == 0 && road->forward_lanes == 2);
    CHECK(road->length_m == 90 && road->start_node == 2 && road->end_node == 3);
    CHECK(road->raw_0a[0] == 7 && road->raw_0c == 0x0102 &&
          road->raw_12 == 0x0408 && road->raw_14 == 0x0705);
    CHECK(map->profiles().size() == 2);
    const auto* two_way = map->profile(1);
    CHECK(two_way->backward_lanes == 1 && two_way->forward_lanes == 1);
    const auto forward = two_way->lanes(RoadProfile::forward_lane_kind);
    CHECK(forward.size() == 1 && forward[0].centre == 2.5f &&
          forward[0].width == 5.0f);
    const auto backward = two_way->lanes(RoadProfile::backward_lane_kind);
    CHECK(backward.size() == 1 && backward[0].centre == -2.5f);
    CHECK(map->profile(2)->lanes(RoadProfile::forward_lane_kind).size() == 2);
    CHECK(map->names().size() == 2 && map->names()[0] == "FIRST ROAD");
    CHECK(map->raw_grid_offset() + 8 == bytes.size());

    // Every truncation is refused.
    std::size_t refused = 0;
    for (std::size_t n = 0; n < bytes.size(); ++n) {
        const std::span<const std::byte> cut(bytes.data(), n);
        // The ENTA section is not parsed beyond its tag: only cuts before
        // its end can be refused.
        if (!RoadMapIA::parse(cut))
            ++refused;
    }
    CHECK(refused + 4 == bytes.size());

    const auto refuse = [&](std::size_t at, std::uint8_t value,
                            RoadIaErrorCode code) {
        auto copy = bytes;
        copy[at] = std::byte(value);
        const auto result = RoadMapIA::parse(copy);
        return !result && result.error().code == code;
    };
    CHECK(refuse(0, 'X', RoadIaErrorCode::invalid_magic));
    CHECK(refuse(4, 'X', RoadIaErrorCode::invalid_header));
    // Node 2 renumbered 5.
    const std::size_t node2 = 0x2C + 8 + 28 + 4;
    CHECK(refuse(node2 + 4, 5, RoadIaErrorCode::invalid_record));
    // Node 1 lists road 9.
    CHECK(refuse(0x2C + 8 + 28, 9, RoadIaErrorCode::invalid_reference));
    // Road 2 ends at node 4.
    const std::size_t roads = 0x14 + std::size_t(std::uint8_t(bytes[0x14])) +
                              (std::size_t(std::uint8_t(bytes[0x15])) << 8);
    CHECK(refuse(roads + 48 + 32, 4, RoadIaErrorCode::invalid_reference));
    // Profile 1 declares two forward lanes against one strip.
    const std::size_t profiles = 0x18 + std::size_t(std::uint8_t(bytes[0x18])) +
                                 (std::size_t(std::uint8_t(bytes[0x19])) << 8);
    CHECK(refuse(profiles + 24, 2, RoadIaErrorCode::invalid_value));
    // A non-finite node position.
    {
        auto copy = bytes;
        const std::size_t x = 0x2C + 8 + 12;
        copy[x + 3] = std::byte(0x7f);
        copy[x + 2] = std::byte(0x80);
        copy[x + 1] = std::byte(0);
        copy[x] = std::byte(0);
        const auto result = RoadMapIA::parse(copy);
        CHECK(!result && result.error().code == RoadIaErrorCode::invalid_value);
    }
    // An unprintable name byte.
    {
        auto copy = bytes;
        const std::size_t names = 0x1C +
                                  std::size_t(std::uint8_t(bytes[0x1C])) +
                                  (std::size_t(std::uint8_t(bytes[0x1D])) << 8);
        copy[names + 4] = std::byte(0x01);
        const auto result = RoadMapIA::parse(copy);
        CHECK(!result && result.error().code == RoadIaErrorCode::invalid_value);
    }
    // An offset past the end.
    {
        auto copy = bytes;
        copy[0x23] = std::byte(0x7f);
        const auto result = RoadMapIA::parse(copy);
        CHECK(!result &&
              result.error().code == RoadIaErrorCode::invalid_header);
    }
    // Limits.
    RoadIaLimits small;
    small.max_nodes = 2;
    CHECK(!RoadMapIA::parse(bytes, small));
}

void test_detail() {
    const auto bytes = make_detail();
    const auto detail = RoadDetailIA::parse(bytes);
    CHECK(detail.has_value());
    if (!detail)
        return;
    CHECK(detail->roads().size() == 2);
    const auto* two = detail->road(2);
    CHECK(two && two->sections.size() == 2);
    CHECK(two->sections[1].points.size() == 4 &&
          two->sections[1].segment_count() == 1);
    CHECK(two->sections[0].profile == 2 && two->sections[0].forward_lanes == 2);
    CHECK(two->sections[0].raw_point_values.size() == 2);
    CHECK(two->sections[0].raw_0c == 0x19812ac4);
    CHECK(detail->junctions().size() == 3);
    CHECK(detail->junctions()[2].points.size() == 3 &&
          detail->junctions()[2].points[0][1] == 3.0f);

    std::size_t refused = 0;
    for (std::size_t n = 0; n < bytes.size(); ++n)
        if (!RoadDetailIA::parse(std::span<const std::byte>(bytes.data(), n)))
            ++refused;
    CHECK(refused == bytes.size());
    {
        auto copy = bytes;
        copy.push_back(std::byte(0));
        CHECK(!RoadDetailIA::parse(copy));
    }
    {
        // The first section offset of road 2 is not contiguous.
        auto copy = bytes;
        // Header, then road 1: record head, table, one section of one
        // segment (20 + 16 + 40 bytes).
        const std::size_t road2 = 12 + 12 + 4 + 20 + 16 + 40;
        copy[road2 + 12] = std::byte(0x30);
        const auto result = RoadDetailIA::parse(copy);
        CHECK(!result &&
              result.error().code == RoadIaErrorCode::invalid_record);
    }
    {
        // Five control points: not 1 + 3k.
        auto copy = bytes;
        copy[12 + 16] = std::byte(5);
        const auto result = RoadDetailIA::parse(copy);
        CHECK(!result && result.error().code == RoadIaErrorCode::invalid_value);
    }

    const auto map = RoadMapIA::parse(make_map());
    const auto check = check_road_network(*map, *detail);
    CHECK(check.has_value());
    if (check) {
        CHECK(check->sections == 3);
        CHECK(check->sections_with_unknown_profile == 0);
        CHECK(check->sections_with_other_lanes == 0);
        CHECK(check->roads_with_other_end_lanes == 0);
        CHECK(check->road_ends_not_listed == 0);
        CHECK(check->node_links_not_touching == 0);
        CHECK(check->junctions_with_other_parts == 0);
    }
}

void test_bezier() {
    const std::array<std::array<float, 3>, 4> p{
        {{0, 0, 0}, {10, 0, 0}, {20, 0, 0}, {30, 0, 0}}};
    const auto mid = bezier_point(p, 0.5);
    CHECK(std::abs(mid[0] - 15) < 1e-9 && mid[1] == 0);
    const auto tangent = bezier_tangent(p, 0.25);
    CHECK(std::abs(tangent[0] - 30) < 1e-9);
    const auto end = bezier_point(p, 1.0);
    CHECK(end[0] == 30);
}

std::vector<std::byte> member(const BankArchive& bank, const std::string& n) {
    for (std::size_t i = 0; i < bank.entries().size(); ++i)
        if (bank.entries()[i].name == n) {
            const auto bytes = bank.extract(i);
            if (bytes)
                return *bytes;
        }
    return {};
}

int manual(const char* path, const char* level) {
    const auto bank = BankArchive::read_file(path);
    if (!bank) {
        std::printf("bank: %s\n", bank.error().detail.c_str());
        return 1;
    }
    const auto map_bytes = member(*bank, std::string(level) + "_ROAD_MAP.IA");
    const auto detail_bytes =
        member(*bank, std::string(level) + "_ROAD_DETAIL.IA");
    const auto map = RoadMapIA::parse(map_bytes);
    const auto detail = RoadDetailIA::parse(detail_bytes);
    if (!map || !detail) {
        std::printf("refused: %s\n", map ? detail.error().detail.c_str()
                                         : map.error().detail.c_str());
        return 1;
    }
    std::size_t one_way = 0, lanes = 0;
    double length = 0;
    for (const auto& road : map->roads()) {
        one_way += road.backward_lanes == 0 || road.forward_lanes == 0;
        lanes += road.backward_lanes + road.forward_lanes;
        length +=
            road.length_m * double(road.backward_lanes + road.forward_lanes);
    }
    const auto check = check_road_network(*map, *detail);
    std::printf("{\"bytes\":[%zu,%zu],\"nodes\":%zu,\"roads\":%zu,"
                "\"profiles\":%zu,\"names\":%zu,\"speeds_kmh\":[",
                map_bytes.size(), detail_bytes.size(), map->nodes().size(),
                map->roads().size(), map->profiles().size(),
                map->names().size());
    for (std::size_t i = 0; i < map->speeds().size(); ++i)
        std::printf("%s%.3f", i ? "," : "", map->speeds()[i] * 3.6);
    std::printf("],\"one_way_roads\":%zu,\"lanes\":%zu,\"lane_km\":%.1f,"
                "\"junctions\":%zu",
                one_way, lanes, length / 1000, detail->junctions().size());
    if (check)
        std::printf(",\"sections\":%zu,\"unknown_profile\":%zu,"
                    "\"other_lanes\":%zu,\"other_end_lanes\":%zu,"
                    "\"ends_not_listed\":%zu,\"links_not_touching\":%zu,"
                    "\"junction_parts_differ\":%zu",
                    check->sections, check->sections_with_unknown_profile,
                    check->sections_with_other_lanes,
                    check->roads_with_other_end_lanes,
                    check->road_ends_not_listed, check->node_links_not_touching,
                    check->junctions_with_other_parts);
    std::printf("}\n");
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 3)
        return manual(argv[1], argv[2]);
    test_map();
    test_detail();
    test_bezier();
    std::printf("road_network_ia: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
