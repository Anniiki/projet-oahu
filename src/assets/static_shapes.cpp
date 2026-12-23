#include "tdur/assets/static_shapes.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <stdexcept>
#include <string_view>
#include <unordered_map>

namespace tdur::assets {
void StaticPack::localize(const ShapeKey& key, Point3 pivot) {
    const auto it = library.find(key);
    if (it == library.end())
        return;
    auto shift = [&](Point3& p) {
        for (int i = 0; i < 3; i++)
            p[i] -= pivot[i];
    };
    for (auto& shape : it->second) {
        if (shape.kind == StaticShape::Kind::box)
            shift(shape.centre);
        else {
            shift(shape.a);
            shift(shape.b);
            if (shape.kind == StaticShape::Kind::triangle)
                shift(shape.c);
        }
    }
}
Point3 Placement::vector(Point3 p) const {
    Point3 q{};
    for (int i = 0; i < 3; i++)
        q[i] = p[0] * x[i] + p[1] * y[i] + p[2] * z[i];
    return q;
}
Point3 Placement::point(Point3 p) const {
    auto q = vector(p);
    for (int i = 0; i < 3; i++)
        q[i] += origin[i];
    return q;
}
namespace {
void require(bool ok, const char* why) {
    if (!ok)
        throw std::runtime_error(why);
}
struct View {
    std::span<const std::byte> b;
    View part(size_t off, size_t size) const {
        require(off <= b.size() && size <= b.size() - off,
                "range outside member");
        return {b.subspan(off, size)};
    }
    template <class T> T get(size_t off) const {
        T v;
        std::memcpy(&v, part(off, sizeof(v)).b.data(), sizeof(v));
        return v;
    }
    size_t u(size_t off) const { return get<uint32_t>(off); }
    size_t h(size_t off) const { return get<uint16_t>(off); }
    float f(size_t off) const {
        const auto v = get<float>(off);
        require(std::isfinite(v) && std::abs(v) < 150000, "invalid coordinate");
        return v;
    }
    Point3 xyz(size_t off) const { return {f(off), f(off + 4), f(off + 8)}; }
    bool is(size_t off, std::string_view s) const {
        return !std::memcmp(part(off, s.size()).b.data(), s.data(), s.size());
    }
};
float norm(Point3 p) { return std::hypot(p[0], p[1], p[2]); }
Point3 scale(Point3 p, float s) {
    for (auto& x : p)
        x *= s;
    return p;
}
Point3 unit(Point3 p) {
    const auto len = norm(p);
    require(len > 0.0001f, "empty axis");
    return scale(p, 1 / len);
}
Placement matrix(View data, size_t off) {
    return {data.xyz(off), data.xyz(off + 16), data.xyz(off + 32),
            data.xyz(off + 48)};
}
struct Reader {
    View data{}, names{};
    std::unordered_map<size_t, size_t> local, global, types;
    size_t remaining = 500000;
    explicit Reader(View member) {
        require(member.b.size() <= 64 * 1024 * 1024 && member.h(0) == 0x202,
                "unknown pack");
        const auto bytes = member.u(24);
        auto p = member.part(member.b.size() - bytes, bytes);
        require(p.u(0) == 0x57e0e057 && p.u(4) == 0x10c0c010 && p.u(12) == 2 &&
                    p.u(16) == 0x01000104 && p.u(20) == 5 &&
                    p.is(64, "__classnames__") && p.is(208, "__data__"),
                "unknown pack layout");
        names = p.part(p.u(84), p.u(88));
        size_t l = p.u(232), g = p.u(236), v = p.u(240), e = p.u(248);
        require(l <= g && g <= v && v <= e && e - l <= 8 * 1024 * 1024,
                "pack sections");
        auto d = p.part(p.u(228), e);
        data = d.part(0, l);
        for (size_t i = l; i + 8 <= g; i += 8)
            if (d.u(i) != 0xffffffff)
                local.emplace(d.u(i), d.u(i + 4));
        for (size_t i = g; i + 12 <= v; i += 12)
            if (d.u(i + 4) == 3)
                global.emplace(d.u(i), d.u(i + 8));
        for (size_t i = v; i + 12 <= e; i += 12)
            if (d.u(i + 4) == 0)
                types.emplace(d.u(i), d.u(i + 8));
    }
    bool type(size_t i, std::string_view s) const {
        auto it = types.find(i);
        if (it == types.end() || it->second >= names.b.size() ||
            s.size() >= names.b.size() - it->second)
            return false;
        return names.is(it->second, s) &&
               names.b[it->second + s.size()] == std::byte{};
    }
    void mesh(Shapes& out, size_t shape, const Placement& pose) {
        require(type(shape, "hkStorageMeshShape") && data.u(shape + 40) == 1 &&
                    data.u(shape + 68) == 1,
                "mesh layout");
        const auto desc = local.at(shape + 36),
                   store = global.at(local.at(shape + 64));
        const auto n = data.u(desc + 8), count = data.u(desc + 24);
        require(n <= 65536 && count <= remaining && data.u(desc + 4) == 12 &&
                    data.h(desc + 20) == 6 && data.u(store + 4) == 3 * n &&
                    data.u(store + 16) == 3 * count,
                "invalid mesh size");
        remaining -= count;
        const auto vertices = data.part(local.at(store), 12 * n);
        const auto indices = data.part(local.at(store + 12), 6 * count);
        const auto vertex = [&](size_t i) {
            return pose.point(vertices.xyz(12 * indices.h(i)));
        };
        for (size_t i = 0; i < 6 * count; i += 6)
            out.push_back({StaticShape::Kind::triangle, vertex(i),
                           vertex(i + 2), vertex(i + 4)});
    }
    bool body(Shapes& out, size_t i) {
        require(type(0, "hkPhysicsSystem") && i < data.u(12),
                "invalid body index");
        const auto r = global.at(local.at(8) + 4 * i);
        if (!type(r, "hkRigidBody"))
            return false;
        const auto moving = global.at(r + 80), s = global.at(r + 20);
        if (!type(moving, "hkFixedRigidMotion"))
            return false;
        auto frame = matrix(data, moving + 16);
        for (auto axis : {frame.x, frame.y, frame.z})
            require(std::abs(norm(axis) - 1) < 0.001f, "invalid rigid frame");
        require(remaining > 0, "too many shapes");
        --remaining;
        if (type(s, "hkMoppBvTreeShape")) {
            mesh(out, global.at(s + 12), frame);
        } else if (type(s, "hkBoxShape")) {
            const auto v = data.xyz(s + 16);
            for (float extent : v)
                require(extent > 0 && extent < 2048, "invalid box");
            out.push_back({StaticShape::Kind::box, scale(frame.x, v[0]),
                           scale(frame.y, v[1]), scale(frame.z, v[2]),
                           frame.origin});
        } else if (type(s, "hkCapsuleShape") || type(s, "hkSphereShape")) {
            const float radius = data.f(s + 12);
            require(radius > 0 && radius < 512, "invalid capsule");
            bool sphere = type(s, "hkSphereShape");
            out.push_back(
                {StaticShape::Kind::capsule,
                 sphere ? frame.origin : frame.point(data.xyz(s + 16)),
                 sphere ? frame.origin : frame.point(data.xyz(s + 32)),
                 {},
                 {},
                 radius});
        } else
            return false;
        return true;
    }
};
} // namespace

std::expected<StaticPack, std::string>
read_fixed_shapes(std::span<const std::byte> bytes, bool library) try {
    View b{bytes};
    Reader reader(b);
    StaticPack pack;
    if (!library) {
        const auto n = reader.data.u(12);
        require(n <= 65535, "body limit");
        for (size_t i = 0; i < n; ++i)
            if (!reader.body(pack.shapes, i))
                ++pack.unsupported;
    } else {
        const auto count = b.h(2), limit = bytes.size() - b.u(24);
        size_t pos = 32 + count * 32;
        while (pos < limit) {
            const auto id = b.u(pos), n = b.u(pos + 48), h = b.u(pos + 52);
            require(id < count && b.u(32 + id * 32 + 12) == 1 && n <= 4096 &&
                        h <= 4096,
                    "invalid library entry");
            auto key = b.get<ShapeKey>(32 + id * 32);
            auto& out = pack.library[key];
            for (size_t k = 0; k < n; ++k) {
                auto ref = pos + 64 + k * 16;
                require(b.is(ref + 4, "Phys") && b.u(ref) > 0,
                        "library reference");
                if (!reader.body(out, b.u(ref) - 1))
                    ++pack.unsupported;
            }
            pos += 64 + 16 * (n + h);
        }
        require(pos == limit, "library end");
    }
    return pack;
} catch (const std::exception& e) {
    return std::unexpected(e.what());
}

std::expected<std::vector<PlacedItem>, std::string>
read_pmi(std::span<const std::byte> bytes) try {
    View b{bytes};
    require(bytes.size() >= 464 && b.u(0) == 0x60000 &&
                b.u(8) == bytes.size() && b.is(12, ".PMIMOBA") &&
                b.u(28) == 448,
            "unknown PMI");
    std::vector<PlacedItem> result;
    size_t off = 464;
    const auto lo = b.f(36), hi = b.f(40);
    const auto groups = b.u(32);
    require(groups <= 65536, "PMI group limit");
    for (size_t group = 0; group < groups; group++) {
        const auto key = b.get<ShapeKey>(off + 16);
        const auto count = b.h(off + 24),
                   stride = (47 + b.h(off + 26)) & ~size_t{15};
        const auto size = 32 + count * stride;
        require(b.is(off, "MOB.") && size == b.u(off + 8) &&
                    result.size() + count <= 100000,
                "PMI group");
        auto records = b.part(off + 32, size - 32);
        off += size;
        const auto fixed = [](size_t x) { return float(x) / 16384.0f; };
        const auto angle = [](size_t x) {
            return float(x) * std::numbers::pi_v<float> / 32768;
        };
        for (size_t j = 0; j < count; ++j) {
            auto v = records.part(j * stride, stride);
            auto rx = angle(v.h(12)), ry = angle(v.h(14)), rz = angle(v.h(16));
            const float a = std::cos(rx), b1 = std::sin(rx), c = std::cos(ry),
                        d = std::sin(ry), e = std::cos(rz), f = std::sin(rz);
            Placement w;
            w.origin = {float(v.h(0)) / 64 - 128,
                        lo + (hi - lo) * float(v.h(2)) / 65535,
                        float(v.h(4)) / 64 - 128};
            // Local Z, X then vertical Y. Tilt order is provisional.
            w.x = scale({c * e + d * b1 * f, a * f, -d * e + c * b1 * f},
                        fixed(v.h(6)));
            w.y = scale({-c * f + d * b1 * e, a * e, d * f + c * b1 * e},
                        fixed(v.h(8)));
            w.z = scale({d * a, -b1, c * a}, fixed(v.h(10)));
            result.push_back({key, w});
        }
    }
    require(off == bytes.size(), "PMI trailing data");
    return result;
} catch (const std::exception& e) {
    return std::unexpected(e.what());
}

std::expected<std::vector<SpotFrame>, std::string>
read_sector_spots(std::span<const std::byte> bytes) try {
    View b{bytes};
    require(b.is(0, ".SPT") && b.u(4) == 1 && b.is(16, "SPTA") &&
                b.u(20) + 16 == bytes.size() && bytes.size() >= 32 &&
                (bytes.size() - 32) % 240 == 0 &&
                bytes.size() < 4 * 1024 * 1024,
            "unknown sector spots");
    std::vector<SpotFrame> result;
    for (size_t i = 32; i < bytes.size(); i += 240) {
        const auto label = b.get<std::array<char, 16>>(i);
        // Only a bank stem from the fixed field, never an arbitrary path.
        const auto first = label.begin() + 8;
        std::string stem(first, std::find(first, label.end(), char{}));
        if (stem.empty() ||
            stem.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQ"
                                   "RSTUVWXYZ0123456789_") != std::string::npos)
            continue;
        auto frame = matrix(b, i + 112);
        frame.origin = b.xyz(i + 32);
        if (norm(frame.x) < 0.001f || norm(frame.y) < 0.001f ||
            norm(frame.z) < 0.001f)
            continue;
        frame.x = unit(frame.x);
        frame.y = unit(frame.y);
        frame.z = unit(frame.z);
        auto dot = [](Point3 a, Point3 c) {
            return a[0] * c[0] + a[1] * c[1] + a[2] * c[2];
        };
        if (std::abs(dot(frame.x, frame.z)) > 0.01f ||
            std::abs(dot(frame.x, frame.y)) > 0.01f ||
            std::abs(dot(frame.y, frame.z)) > 0.01f)
            continue;
        result.push_back({std::move(stem), frame});
    }
    return result;
} catch (const std::exception& e) {
    return std::unexpected(e.what());
}
} // namespace tdur::assets
