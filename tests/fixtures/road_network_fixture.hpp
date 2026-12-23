#pragma once

// Synthetic RI15 road map and DI15 road detail files for the traffic tests.
// Written by hand from the layout of road_network_ia.md. No byte
// of the game. Two profiles: 1 is two-way (one lane each way, centres at
// -2.5 and +2.5), 2 is one-way (two forward lanes, centres -2 and +2).

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace tdur::fixtures {

struct RoadFixtureNode {
    float x{};
    float z{};
};

struct RoadFixtureRoad {
    std::uint8_t backward{};
    std::uint8_t forward{};
    std::uint32_t start{};
    std::uint32_t end{};
    std::uint32_t profile{};
    // Sections of 1 + 3k control points.
    std::vector<std::vector<std::array<float, 3>>> sections;
};

class RoadFixtureWriter {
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

// A straight section between two points, 4 control points.
inline std::vector<std::array<float, 3>>
straight_section(std::array<float, 3> a, std::array<float, 3> b) {
    std::vector<std::array<float, 3>> points;
    for (int k = 0; k <= 3; ++k) {
        const float t = float(k) / 3.0f;
        points.push_back({a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t,
                          a[2] + (b[2] - a[2]) * t});
    }
    return points;
}

inline std::vector<std::byte>
build_road_map(const std::vector<RoadFixtureNode>& nodes,
               const std::vector<RoadFixtureRoad>& roads) {
    RoadFixtureWriter w;
    w.chars("RI15");
    w.tag("HEAD");
    w.u32(std::uint32_t(nodes.size()));
    w.u32(std::uint32_t(roads.size()));
    w.u32(2);
    const auto offsets = w.size();
    for (int i = 0; i < 4; ++i)
        w.u32(0);
    w.u32(9);
    w.u32(1);
    w.f32(15.0f);
    for (std::uint32_t n = 1; n <= nodes.size(); ++n) {
        std::vector<std::uint32_t> listed;
        for (std::uint32_t r = 1; r <= roads.size(); ++r)
            if (roads[r - 1].start == n || roads[r - 1].end == n)
                listed.push_back(r);
        w.tag("NODE");
        w.u32(n);
        w.u8(std::uint8_t(listed.size()));
        w.u8(3);
        w.u8(0);
        w.u8(0);
        w.f32(nodes[n - 1].x);
        w.f32(0.0f);
        w.f32(nodes[n - 1].z);
        w.u32(0);
        for (const auto r : listed)
            w.u32(r);
    }
    w.patch_u32(offsets, std::uint32_t(w.size() - offsets));
    for (std::uint32_t r = 1; r <= roads.size(); ++r) {
        const auto& road = roads[r - 1];
        double length = 0;
        for (const auto& section : road.sections)
            for (std::size_t i = 1; i < section.size(); ++i)
                length += std::hypot(section[i][0] - section[i - 1][0],
                                     section[i][2] - section[i - 1][2]);
        w.tag("ROAD");
        w.u32(r);
        w.u8(road.backward);
        w.u8(road.forward);
        w.u8(0);
        w.u8(0);
        w.u32(0);
        w.u16(std::uint16_t(length));
        w.u16(0);
        w.u32(0);
        w.u32(0);
        w.u32(road.start);
        w.u32(road.end);
        w.u32(0);
        w.u32(0);
        w.u32(0);
    }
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
    w.chars("FIXTURE");
    w.u8(0);
    w.patch_u32(offsets + 12, std::uint32_t(w.size() - (offsets + 12)));
    w.tag("ENTA");
    return w.bytes;
}

inline std::vector<std::byte>
build_road_detail(const std::vector<RoadFixtureNode>& nodes,
                  const std::vector<RoadFixtureRoad>& roads) {
    RoadFixtureWriter w;
    w.chars("DI15");
    w.tag("HEAD");
    w.u32(std::uint32_t(roads.size()));
    for (std::uint32_t r = 1; r <= roads.size(); ++r) {
        const auto& road = roads[r - 1];
        const auto start = w.size();
        w.tag("DETA");
        w.u32(r);
        w.u32(std::uint32_t(road.sections.size()));
        const auto table = w.size();
        for (std::size_t s = 0; s < road.sections.size(); ++s)
            w.u32(0);
        for (std::size_t s = 0; s < road.sections.size(); ++s) {
            w.patch_u32(table + 4 * s, std::uint32_t(w.size() - start));
            const auto& points = road.sections[s];
            w.u16(std::uint16_t(points.size()));
            w.u16(2);
            w.u32(road.profile);
            w.u8(road.backward);
            w.u8(road.forward);
            w.u16(0);
            w.u32(0);
            w.u32(0);
            for (std::size_t i = 0; i < points.size(); ++i) {
                w.f32(points[i][0]);
                w.f32(points[i][1]);
                w.f32(points[i][2]);
                if (i % 3 == 0)
                    w.f32(0.0f);
            }
        }
    }
    w.u32(std::uint32_t(nodes.size()));
    for (std::uint32_t n = 1; n <= nodes.size(); ++n) {
        w.tag("JDET");
        w.u32(n);
        w.u8(4);
        w.u8(0);
        w.u8(0);
        w.u8(0);
        const float x = nodes[n - 1].x, z = nodes[n - 1].z;
        for (const auto& [dx, dz] : std::array<std::array<float, 2>, 4>{
                 {{-5, -5}, {5, -5}, {5, 5}, {-5, 5}}}) {
            w.f32(x + dx);
            w.f32(z + dz);
        }
    }
    return w.bytes;
}

// A square loop of side `side` (four two-way roads between the corner
// nodes, cut 5 m before each junction) and a one-way spur from node 2 to a
// dead-end node 5.
struct RoadFixtureNetwork {
    std::vector<RoadFixtureNode> nodes;
    std::vector<RoadFixtureRoad> roads;
};
inline RoadFixtureNetwork loop_network(float side) {
    RoadFixtureNetwork net;
    net.nodes = {{0, 0}, {side, 0}, {side, side}, {0, side}, {side + 60, 0}};
    const auto road = [&](std::uint32_t a, std::uint32_t b, std::uint8_t back,
                          std::uint8_t forward, std::uint32_t profile) {
        const auto& p = net.nodes[a - 1];
        const auto& q = net.nodes[b - 1];
        const float dx = q.x - p.x, dz = q.z - p.z;
        const float length = std::hypot(dx, dz);
        const float ux = dx / length, uz = dz / length;
        RoadFixtureRoad r;
        r.backward = back;
        r.forward = forward;
        r.start = a;
        r.end = b;
        r.profile = profile;
        const std::array<float, 3> from{p.x + 5 * ux, 1.0f, p.z + 5 * uz};
        const std::array<float, 3> mid{p.x + length / 2 * ux, 1.0f,
                                       p.z + length / 2 * uz};
        const std::array<float, 3> to{q.x - 5 * ux, 1.0f, q.z - 5 * uz};
        r.sections = {straight_section(from, mid), straight_section(mid, to)};
        net.roads.push_back(std::move(r));
    };
    road(1, 2, 1, 1, 1);
    road(2, 3, 1, 1, 1);
    road(3, 4, 1, 1, 1);
    road(4, 1, 1, 1, 1);
    road(2, 5, 0, 2, 2);
    return net;
}

} // namespace tdur::fixtures
