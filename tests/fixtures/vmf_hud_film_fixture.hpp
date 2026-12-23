// Synthetic PC VMF films for the HUD tests. Independent encoders of
// the observed grammar (header, sprites, placements, shapes, fonts, edit
// texts, images, labels); no commercial data.
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace hudfix {

using Bytes = std::vector<std::byte>;

inline void Put(Bytes& b, std::size_t at, std::uint32_t v, std::size_t n) {
    if (b.size() < at + n)
        b.resize(at + n);
    for (std::size_t i = 0; i < n; ++i)
        b[at + i] = std::byte((v >> (8 * i)) & 0xffU);
}
inline void PutF(Bytes& b, std::size_t at, float v) {
    Put(b, at, std::bit_cast<std::uint32_t>(v), 4);
}
inline void Append(Bytes& b, const Bytes& x) {
    b.insert(b.end(), x.begin(), x.end());
}
inline void AppendValue(Bytes& b, std::uint32_t v, std::size_t n) {
    Put(b, b.size(), v, n);
}
inline void Align4(Bytes& b) {
    while (b.size() % 4)
        b.push_back(std::byte{});
}
inline Bytes Record(std::uint32_t type, std::size_t size = 8) {
    Bytes b(size);
    Put(b, 0, type, 4);
    Put(b, 4, std::uint32_t(size), 4);
    return b;
}
inline void Finish(Bytes& b) {
    Align4(b);
    Put(b, 4, std::uint32_t(b.size()), 4);
}

inline Bytes Image(std::uint32_t id, std::uint32_t w, std::uint32_t h) {
    auto b = Record(20, 40);
    Put(b, 8, id, 4);
    Put(b, 12, w, 4);
    Put(b, 16, h, 4);
    PutF(b, 28, 1.0f);
    PutF(b, 32, 1.0f);
    return b;
}

struct Fill {
    std::uint32_t type{}; // 0 solid, 0x40..0x43 bitmap
    std::array<std::uint8_t, 4> rgba{};
    std::uint32_t bitmap{};
    std::array<float, 6> matrix{20, 20, 0, 0, 0, 0};
};
struct Group {
    std::uint16_t fill{};
    std::vector<std::array<std::int16_t, 2>> vertices;
};
struct Line {
    std::uint16_t width{};
    std::array<std::uint8_t, 4> rgba{};
    std::vector<std::array<std::int16_t, 2>> points;
};

inline Bytes Shape(std::uint32_t id, std::array<float, 4> bounds,
                   const std::vector<Fill>& fills,
                   const std::vector<Group>& groups,
                   std::uint32_t group_tag = 8,
                   const std::vector<Line>& lines = {}) {
    Bytes b = Record(2, 32);
    Put(b, 8, id, 4);
    for (std::size_t i = 0; i < 4; ++i)
        PutF(b, 12 + 4 * i, bounds[i]);
    std::size_t at = 32 + 4 * fills.size();
    std::vector<std::size_t> offsets;
    for (const auto& f : fills) {
        offsets.push_back(at);
        at += f.type == 0 ? 8 : 32;
    }
    Put(b, 28, std::uint32_t(at - 4), 4);
    for (std::size_t i = 0; i < fills.size(); ++i)
        Put(b, 32 + 4 * i, std::uint32_t(offsets[i] - 4), 4);
    b.resize(32 + 4 * fills.size());
    for (const auto& f : fills) {
        AppendValue(b, f.type, 4);
        if (f.type == 0) {
            for (const auto c : f.rgba)
                b.push_back(std::byte(c));
        } else {
            AppendValue(b, f.bitmap, 4);
            for (const auto m : f.matrix)
                AppendValue(b, std::bit_cast<std::uint32_t>(m), 4);
        }
    }
    for (const auto& g : groups) {
        AppendValue(b, group_tag, 4);
        AppendValue(b,
                    (std::uint32_t(g.fill) << 16) |
                        std::uint32_t(g.vertices.size() / 3),
                    4);
        for (const auto& v : g.vertices)
            AppendValue(b,
                        std::uint16_t(v[0]) |
                            (std::uint32_t(std::uint16_t(v[1])) << 16),
                        4);
    }
    for (const auto& l : lines) {
        AppendValue(b, 9, 4);
        AppendValue(
            b, (std::uint32_t(l.width) << 16) | std::uint32_t(l.points.size()),
            4);
        for (const auto c : l.rgba)
            b.push_back(std::byte(c));
        for (const auto& v : l.points)
            AppendValue(b,
                        std::uint16_t(v[0]) |
                            (std::uint32_t(std::uint16_t(v[1])) << 16),
                        4);
    }
    AppendValue(b, 0, 4);
    Finish(b);
    return b;
}

struct Glyph {
    std::uint32_t advance{};
    float x0{}, y0{}, u0{}, v0{}, x1{}, y1{}, u1{}, v1{};
    std::uint32_t tag = 8;
};

inline Bytes Font(std::uint16_t id, std::uint32_t atlas, std::uint16_t ascent,
                  std::uint16_t descent, const std::string& name,
                  const std::vector<Glyph>& glyphs) {
    Bytes b = Record(10, 216);
    Put(b, 8, id, 2);
    Put(b, 10, std::uint32_t(glyphs.size()), 2);
    Put(b, 12, atlas, 4);
    Put(b, 16, ascent, 2);
    Put(b, 18, descent, 2);
    for (std::size_t i = 0; i < name.size() && i < 191; ++i)
        b[24 + i] = std::byte(static_cast<unsigned char>(name[i]));
    const std::size_t first = 216 + 4 * glyphs.size() + 4 * glyphs.size() + 896;
    b.resize(first);
    // A glyph with tag 0 is absent: a zero table entry; its slot remains.
    for (std::size_t g = 0; g < glyphs.size(); ++g)
        if (glyphs[g].tag != 0)
            Put(b, 216 + 4 * g, std::uint32_t(first + 60 * g - 4), 4);
    for (const auto& g : glyphs) {
        AppendValue(b, g.advance, 4);
        AppendValue(b, g.tag == 0 ? 8U : g.tag, 4);
        for (const float f : {20.0f, 20.0f, 0.0f, 0.0f, g.x0, g.y0, g.u0, g.v0,
                              g.x1, g.y1, g.u1, g.v1})
            AppendValue(b, std::bit_cast<std::uint32_t>(f), 4);
        AppendValue(b, 0, 4);
    }
    Put(b, 4, std::uint32_t(b.size()), 4);
    return b;
}

inline Bytes EditText(std::uint32_t id, std::array<float, 4> bounds,
                      std::uint16_t font, std::uint16_t height,
                      std::array<std::uint8_t, 4> rgba,
                      const std::string& variable, const std::string& initial,
                      std::size_t size = 124) {
    Bytes b = Record(37, size);
    Put(b, 8, id, 4);
    for (std::size_t i = 0; i < 4; ++i)
        PutF(b, 12 + 4 * i, bounds[i]);
    Put(b, 28, font, 2);
    Put(b, 30, height, 2);
    for (std::size_t i = 0; i < 4; ++i)
        b[32 + i] = std::byte(rgba[i]);
    Put(b, 42, 40, 2);
    Put(b, 44, height, 2);
    Put(b, 46, 0x12, 2);
    for (std::size_t i = 0; i < variable.size() && 50 + i < size; ++i)
        b[50 + i] = std::byte(static_cast<unsigned char>(variable[i]));
    for (std::size_t i = 0; i < initial.size() && i < 4 && 120 + i < size; ++i)
        b[120 + i] = std::byte(static_cast<unsigned char>(initial[i]));
    return b;
}

inline Bytes Label(const std::string& text) {
    Bytes b = Record(43, 8);
    for (const char c : text)
        b.push_back(std::byte(static_cast<unsigned char>(c)));
    b.push_back(std::byte{});
    Finish(b);
    return b;
}

struct Place {
    std::uint16_t depth{};
    std::optional<int> character;
    bool move{};
    std::optional<std::array<float, 2>> scale;     // flag 100
    std::optional<std::array<float, 2>> rotate;    // flag 80 (b, c)
    std::optional<std::array<float, 2>> translate; // flag 200
    std::optional<std::array<std::uint16_t, 8>> colors;
    std::optional<int> clip;
    std::string name;
};

inline Bytes Placement(const Place& p) {
    std::uint16_t flags = 0;
    if (p.move)
        flags |= 1;
    if (p.character)
        flags |= 2;
    if (p.scale || p.rotate || p.translate)
        flags |= 4;
    if (p.scale)
        flags |= 0x100;
    if (p.rotate)
        flags |= 0x80;
    if (p.translate)
        flags |= 0x200;
    if (p.colors)
        flags |= 8;
    if (p.clip)
        flags |= 0x40;
    if (!p.name.empty())
        flags |= 0x20;
    Bytes b = Record(26, 12);
    Put(b, 8, p.depth, 2);
    Put(b, 10, flags, 2);
    if (p.character)
        AppendValue(b, std::uint32_t(*p.character), 2);
    if (flags & 4) {
        Align4(b);
        for (const auto* pair : {&p.scale, &p.rotate, &p.translate})
            if (*pair)
                for (const float f : **pair)
                    AppendValue(b, std::bit_cast<std::uint32_t>(f), 4);
    }
    if (p.colors) {
        Align4(b);
        for (const auto w : *p.colors)
            AppendValue(b, w, 2);
    }
    if (p.clip)
        AppendValue(b, std::uint32_t(*p.clip), 2);
    if (!p.name.empty()) {
        for (const char c : p.name)
            b.push_back(std::byte(static_cast<unsigned char>(c)));
        b.push_back(std::byte{});
    }
    Finish(b);
    return b;
}

inline Bytes Removal(std::uint16_t depth) {
    Bytes b = Record(28, 12);
    Put(b, 8, depth, 2);
    return b;
}

using Frame = std::vector<Bytes>;

inline Bytes Sprite(std::uint32_t id, const std::vector<Frame>& frames,
                    std::uint16_t capacity = 0x4000) {
    const auto metadata = 24 + 4 * frames.size();
    Bytes b = Record(39, metadata);
    Put(b, 8, id, 4);
    Put(b, 12, std::uint32_t(frames.size()), 2);
    Put(b, 14, capacity, 2);
    Put(b, 20, std::uint32_t(metadata), 4);
    for (std::size_t i = 0; i < frames.size(); ++i) {
        for (const auto& item : frames[i])
            Append(b, item);
        Append(b, Record(1));
        Put(b, 24 + 4 * i, std::uint32_t(b.size()), 4);
    }
    auto ending = Record(0);
    Put(ending, 4, id == 0 ? 0U : 8U, 4);
    Append(b, ending);
    Put(b, 16, std::uint32_t(b.size()), 4);
    return b;
}

inline Bytes Wrap(const Bytes& root, std::uint16_t definitions) {
    Bytes b(72);
    b[0] = std::byte{'V'};
    b[1] = std::byte{'M'};
    b[2] = std::byte{'F'};
    b[4] = std::byte{0x51};
    b[5] = std::byte{2};
    Put(b, 6, 8, 2);
    b[8] = std::byte{2};
    PutF(b, 44, 0.0f);
    PutF(b, 48, 25600.0f);
    PutF(b, 52, 0.0f);
    PutF(b, 56, 19200.0f);
    Put(b, 60, 30, 2);
    Put(b, 62, definitions, 2);
    b[64] = root.at(14);
    b[65] = root.at(15);
    std::uint32_t crc = 0xffffffffU;
    for (std::size_t i = 0; i < 68; ++i) {
        crc ^= std::to_integer<std::uint32_t>(b[i]);
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1U) ? 0xedb88320U : 0U);
    }
    Put(b, 68, crc ^ 0xffffffffU, 4);
    Append(b, root);
    auto trailer = Record(0x54584958U);
    Put(trailer, 4, 0, 4);
    Append(b, trailer);
    return b;
}

} // namespace hudfix
