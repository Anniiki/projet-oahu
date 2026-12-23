#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace tdur::assets {
using Point3 = std::array<float, 3>;
using ShapeKey = std::array<std::byte, 8>;
struct Placement {
    Point3 x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1}, origin{};
    Point3 point(Point3 p) const;
    Point3 vector(Point3 p) const;
};
struct PlacedItem {
    ShapeKey key;
    Placement frame;
};
struct StaticShape {
    enum class Kind { triangle, box, capsule } kind{};
    // Triangle corners, box half axes around centre, or capsule endpoints.
    Point3 a{}, b{}, c{}, centre{};
    float radius{};
};
using Shapes = std::vector<StaticShape>;
struct StaticPack {
    Shapes shapes;
    std::map<ShapeKey, Shapes> library;
    size_t unsupported{};
    // Library bodies share the modelling origin of their INS. node.
    void localize(const ShapeKey& key, Point3 pivot);
};
// Only the measured little-endian PC layouts. Offsets never become pointers.
std::expected<StaticPack, std::string>
read_fixed_shapes(std::span<const std::byte> bytes, bool library = false);
std::expected<std::vector<PlacedItem>, std::string>
read_pmi(std::span<const std::byte> bytes);
struct SpotFrame {
    std::string bank;
    Placement frame;
};
std::expected<std::vector<SpotFrame>, std::string>
read_sector_spots(std::span<const std::byte> bytes);
} // namespace tdur::assets
