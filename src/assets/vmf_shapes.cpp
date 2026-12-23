#include "tdur/assets/vmf_shapes.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

namespace tdur::assets {
namespace {

// Record offsets below are relative to the tag start T (type u32 at T+0,
// size u32 at T+4). Internal offsets stored in a record are relative to T+4.
constexpr std::uint32_t ShapeFillListOffset = 32;
constexpr std::uint32_t FontNameOffset = 24;
constexpr std::uint32_t FontNameBytes = 192;
constexpr std::uint32_t FontTableOffset = 216;
constexpr std::uint32_t GlyphBytes = 60;
constexpr std::uint32_t EditTextPrefix = 120;
constexpr std::uint32_t GroupTag = 8;
constexpr std::uint32_t LineTag = 9;
constexpr std::uint32_t StyleTag = 3;

class Reader {
  public:
    Reader(std::span<const std::byte> bytes, std::uint32_t tag,
           std::uint32_t size)
        : bytes_(bytes), tag_(tag), size_(size) {}

    [[nodiscard]] bool has(std::uint64_t at, std::uint64_t n) const {
        return at + n <= size_;
    }
    [[nodiscard]] std::uint32_t u32(std::uint32_t at) const {
        std::uint32_t v{};
        std::memcpy(&v, bytes_.data() + tag_ + at, 4);
        return v;
    }
    [[nodiscard]] std::uint16_t u16(std::uint32_t at) const {
        std::uint16_t v{};
        std::memcpy(&v, bytes_.data() + tag_ + at, 2);
        return v;
    }
    [[nodiscard]] float f32(std::uint32_t at) const {
        return std::bit_cast<float>(u32(at));
    }
    [[nodiscard]] std::uint8_t u8(std::uint32_t at) const {
        return std::to_integer<std::uint8_t>(bytes_[tag_ + at]);
    }
    [[nodiscard]] std::string text(std::uint32_t at, std::uint32_t n) const {
        std::string out;
        for (std::uint32_t i = 0; i < n; ++i) {
            const char c = static_cast<char>(u8(at + i));
            if (c == '\0')
                break;
            out.push_back(c);
        }
        return out;
    }
    [[nodiscard]] std::uint32_t size() const { return size_; }

  private:
    std::span<const std::byte> bytes_;
    std::uint32_t tag_;
    std::uint32_t size_;
};

std::unexpected<VmfShapeError> Fail(std::uint32_t offset, const char* what) {
    return std::unexpected(VmfShapeError{offset, what});
}

bool Finite(std::span<const float> values) {
    return std::ranges::all_of(values,
                               [](float v) { return std::isfinite(v); });
}

VmfShapeBounds Bounds(const Reader& r, std::uint32_t at) {
    return {r.f32(at), r.f32(at + 4), r.f32(at + 8), r.f32(at + 12)};
}

// A fill list: at points to a u32 offset of the triangle section; the fill
// offsets follow up to the first fill record; the fills are contiguous and
// end at the triangle section. On return at is that section.
std::optional<VmfShapeError> ParseFills(const Reader& r, std::uint32_t offset,
                                        std::uint64_t& at,
                                        const VmfShapeLimits& limits,
                                        std::vector<VmfFill>& fills) {
    const auto fail = [&](const char* what) {
        return std::optional<VmfShapeError>(VmfShapeError{offset, what});
    };
    if (!r.has(at, 4))
        return fail("type2 fill list leaves the record");
    const std::uint64_t list = at + 4;
    const std::uint64_t triangles_at =
        std::uint64_t(r.u32(std::uint32_t(at))) + 4;
    if (triangles_at < list || triangles_at >= r.size())
        return fail("type2 triangle offset outside the record");
    std::vector<std::uint64_t> fill_at;
    std::uint64_t list_end = triangles_at;
    for (std::uint64_t p = list; p < list_end; p += 4) {
        if (!r.has(p, 4))
            return fail("type2 fill list leaves the record");
        const std::uint64_t f = std::uint64_t(r.u32(std::uint32_t(p))) + 4;
        if (fill_at.empty())
            list_end = f;
        fill_at.push_back(f);
        if (fills.size() + fill_at.size() > limits.max_fills_per_shape)
            return fail("type2 fill count over the limit");
    }
    std::uint64_t p = fill_at.empty() ? triangles_at : fill_at.front();
    if (!fill_at.empty() && p != list + 4 * std::uint64_t(fill_at.size()))
        return fail("type2 first fill does not follow its list");
    for (const auto f : fill_at) {
        if (f != p || !r.has(p, 8))
            return fail("type2 fills are not contiguous");
        VmfFill fill;
        fill.raw_type = r.u32(std::uint32_t(p));
        if (fill.raw_type == 0 || fill.raw_type == 0x10 ||
            fill.raw_type == 0x12) {
            // 0x10/0x12 (gradients in SWF) are stored with one colour on PC.
            fill.kind = VmfFillKind::solid;
            for (std::uint32_t i = 0; i < 4; ++i)
                fill.rgba[i] = r.u8(std::uint32_t(p) + 4 + i);
            p += 8;
        } else if (fill.raw_type >= 0x40 && fill.raw_type <= 0x43) {
            if (!r.has(p, 32))
                return fail("type2 bitmap fill leaves the record");
            fill.kind = VmfFillKind::bitmap;
            fill.bitmap_id = r.u32(std::uint32_t(p) + 4);
            for (std::uint32_t i = 0; i < 6; ++i)
                fill.matrix[i] = r.f32(std::uint32_t(p) + 8 + 4 * i);
            if (!Finite(fill.matrix))
                return fail("type2 bitmap matrix is not finite");
            p += 32;
        } else {
            return fail("type2 fill type not observed on PC");
        }
        fills.push_back(fill);
    }
    if (p != triangles_at)
        return fail("type2 fills do not end at the triangles");
    at = triangles_at;
    return std::nullopt;
}

std::expected<VmfShape, VmfShapeError>
DecodeShape(const Reader& r, std::uint32_t offset, std::uint32_t id,
            const VmfShapeLimits& limits, std::size_t& triangles) {
    if (!r.has(0, ShapeFillListOffset))
        return Fail(offset, "type2 record shorter than its header");
    VmfShape shape;
    shape.character_id = id;
    shape.bounds = Bounds(r, 12);
    const std::array<float, 4> b{shape.bounds.x_min, shape.bounds.x_max,
                                 shape.bounds.y_min, shape.bounds.y_max};
    if (!Finite(b))
        return Fail(offset, "type2 bounds are not finite");
    std::uint64_t at = 28;
    std::size_t base = 0; // fill index base of the current style list
    if (auto error = ParseFills(r, offset, at, limits, shape.fills))
        return std::unexpected(*error);
    for (;;) {
        if (!r.has(at, 4))
            return Fail(offset, "type2 triangle list has no terminator");
        const auto tag = r.u32(std::uint32_t(at));
        if (tag == 0) {
            at += 4;
            break;
        }
        if (tag == LineTag && r.has(at, 12)) {
            const auto packed = r.u32(std::uint32_t(at) + 4);
            VmfLineGroup line;
            line.width = std::uint16_t(packed >> 16);
            const std::uint32_t count = packed & 0xFFFFu;
            for (std::uint32_t i = 0; i < 4; ++i)
                line.rgba[i] = r.u8(std::uint32_t(at) + 8 + i);
            if (!r.has(at + 12, 4ull * count))
                return Fail(offset, "type2 line points leave the record");
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto v = r.u32(std::uint32_t(at) + 12 + 4 * i);
                line.points.push_back(
                    {std::int16_t(v & 0xFFFFu), std::int16_t(v >> 16)});
            }
            shape.lines.push_back(std::move(line));
            at += 12 + 4ull * count;
            continue;
        }
        if (tag == StyleTag) {
            // A new fill list, laid out as the header's, replaces the
            // current one for the following groups.
            base = shape.fills.size();
            at += 4;
            if (auto error = ParseFills(r, offset, at, limits, shape.fills))
                return std::unexpected(*error);
            continue;
        }
        if (tag != GroupTag || !r.has(at, 8))
            return Fail(offset, "type2 triangle group tag not observed");
        const auto packed = r.u32(std::uint32_t(at) + 4);
        VmfTriangleGroup group;
        const std::size_t stored = packed >> 16;
        const std::uint32_t count = packed & 0xFFFFu;
        if (stored == 0 || base + stored > shape.fills.size())
            return Fail(offset, "type2 group names no fill");
        group.fill_index = std::uint16_t(base + stored);
        if (!r.has(at + 8, 12ull * count))
            return Fail(offset, "type2 triangles leave the record");
        triangles += count;
        if (triangles > limits.max_triangles)
            return Fail(offset, "type2 triangle count over the limit");
        group.vertices.reserve(std::size_t(count) * 3);
        for (std::uint32_t i = 0; i < count * 3; ++i) {
            const auto v = r.u32(std::uint32_t(at) + 8 + 4 * i);
            group.vertices.push_back(
                {std::int16_t(v & 0xFFFFu), std::int16_t(v >> 16)});
        }
        shape.groups.push_back(std::move(group));
        at += 8 + 12ull * count;
    }
    if (at != r.size())
        return Fail(offset, "type2 record does not end after its triangles");
    return shape;
}

std::expected<VmfFont, VmfShapeError> DecodeFont(const Reader& r,
                                                 std::uint32_t offset,
                                                 const VmfShapeLimits& limits) {
    if (!r.has(0, FontTableOffset))
        return Fail(offset, "type10 record shorter than its header");
    VmfFont font;
    font.character_id = r.u16(8);
    const std::uint32_t count = r.u16(10);
    font.atlas_image_id = r.u32(12);
    font.ascent = r.u16(16);
    font.descent = r.u16(18);
    font.raw_14 = r.u32(20);
    font.name = r.text(FontNameOffset, FontNameBytes);
    if (count > limits.max_glyphs_per_font)
        return Fail(offset, "type10 glyph count over the limit");
    if (!r.has(FontTableOffset, 4ull * count))
        return Fail(offset, "type10 glyph table leaves the record");
    // The glyph data are count slots of 60 bytes ending the record; each
    // non-zero table entry names one slot, a zero entry has no glyph.
    const std::uint64_t slots = std::uint64_t(GlyphBytes) * count;
    if (slots > r.size() || r.size() - slots < FontTableOffset + 4ull * count)
        return Fail(offset, "type10 glyph slots do not end the record");
    const std::uint64_t data_begin = r.size() - slots;
    for (std::uint32_t g = 0; g < count; ++g) {
        const auto stored = r.u32(FontTableOffset + 4 * g);
        if (stored == 0) {
            VmfGlyph absent;
            absent.present = false;
            font.glyphs.push_back(absent);
            continue;
        }
        const std::uint64_t at = std::uint64_t(stored) + 4;
        if (at < data_begin || (at - data_begin) % GlyphBytes != 0 ||
            !r.has(at, GlyphBytes))
            return Fail(offset, "type10 glyph outside its slots");
        const auto a = std::uint32_t(at);
        if (r.u32(a + 4) != GroupTag || r.u32(a + 56) != 0)
            return Fail(offset, "type10 glyph layout not observed");
        VmfGlyph glyph;
        glyph.advance = r.u32(a);
        for (std::uint32_t i = 0; i < 4; ++i)
            glyph.matrix[i] = r.f32(a + 8 + 4 * i);
        glyph.first = {r.f32(a + 24), r.f32(a + 28), r.f32(a + 32),
                       r.f32(a + 36)};
        glyph.second = {r.f32(a + 40), r.f32(a + 44), r.f32(a + 48),
                        r.f32(a + 52)};
        const std::array<float, 12> all{
            glyph.matrix[0], glyph.matrix[1], glyph.matrix[2], glyph.matrix[3],
            glyph.first.x,   glyph.first.y,   glyph.first.u,   glyph.first.v,
            glyph.second.x,  glyph.second.y,  glyph.second.u,  glyph.second.v};
        if (!Finite(all))
            return Fail(offset, "type10 glyph values are not finite");
        font.glyphs.push_back(glyph);
    }
    return font;
}

std::expected<VmfEditText, VmfShapeError>
DecodeText(const Reader& r, std::uint32_t offset, std::uint32_t id) {
    if (r.size() < EditTextPrefix || r.size() % 4 != 0)
        return Fail(offset, "type37 size not observed on PC");
    VmfEditText text;
    text.character_id = id;
    text.bounds = Bounds(r, 12);
    const std::array<float, 4> b{text.bounds.x_min, text.bounds.x_max,
                                 text.bounds.y_min, text.bounds.y_max};
    if (!Finite(b))
        return Fail(offset, "type37 bounds are not finite");
    text.font_id = r.u16(28);
    text.height = r.u16(30);
    for (std::uint32_t i = 0; i < 4; ++i)
        text.rgba[i] = r.u8(32 + i);
    text.raw_24 = r.u32(36);
    text.raw_28 = r.u16(40);
    text.margin = r.u16(42);
    text.height_copy = r.u16(44);
    text.raw_flags = r.u16(46);
    text.raw_36 = r.u16(48);
    text.variable = r.text(50, 70);
    text.initial = r.text(EditTextPrefix, r.size() - EditTextPrefix);
    return text;
}

template <class T>
const T* Find(const std::vector<T>& items, std::uint32_t id) {
    const auto it = std::ranges::lower_bound(
        items, id, {}, [](const T& item) { return item.character_id; });
    return it != items.end() && it->character_id == id ? &*it : nullptr;
}

template <class T> void SortById(std::vector<T>& items) {
    std::ranges::sort(items, {},
                      [](const T& item) { return item.character_id; });
}

} // namespace

std::expected<VmfVisuals, VmfShapeError>
VmfVisuals::decode(const VmfMovie& movie, VmfShapeLimits limits) {
    if (movie.header().profile != VmfProfile::pc_2_8)
        return Fail(0, "only the PC VMF profile is decoded");
    const auto bytes = movie.source_bytes();
    VmfVisuals out;
    for (const auto& record : movie.records()) {
        if (record.type != 2 && record.type != 10 && record.type != 20 &&
            record.type != 37)
            continue;
        const auto offset = record.source_offset;
        const auto size = record.full_size;
        if (std::uint64_t(offset) + size > bytes.size() || size < 12)
            return Fail(offset, "record outside the film");
        const Reader r(bytes, offset, size);
        const std::uint32_t id = record.type == 10 ? r.u16(8) : r.u32(8);
        if (record.type == 2) {
            if (out.shapes_.size() >= limits.max_shapes)
                return Fail(offset, "shape count over the limit");
            auto shape = DecodeShape(r, offset, id, limits, out.triangles_);
            if (!shape)
                return std::unexpected(shape.error());
            out.shapes_.push_back(std::move(*shape));
        } else if (record.type == 10) {
            auto font = DecodeFont(r, offset, limits);
            if (!font)
                return std::unexpected(font.error());
            out.fonts_.push_back(std::move(*font));
        } else if (record.type == 37) {
            auto text = DecodeText(r, offset, id);
            if (!text)
                return std::unexpected(text.error());
            out.texts_.push_back(std::move(*text));
        } else {
            if (size != 40 && size != 44)
                return Fail(offset, "type20 size not observed on PC");
            out.images_.push_back({id, r.u32(12), r.u32(16)});
        }
    }
    SortById(out.shapes_);
    SortById(out.fonts_);
    SortById(out.texts_);
    SortById(out.images_);
    return out;
}

const VmfShape* VmfVisuals::shape(std::uint32_t id) const noexcept {
    return Find(shapes_, id);
}
const VmfFont* VmfVisuals::font(std::uint32_t id) const noexcept {
    return Find(fonts_, id);
}
const VmfEditText* VmfVisuals::text(std::uint32_t id) const noexcept {
    return Find(texts_, id);
}
const VmfImageSize* VmfVisuals::image(std::uint32_t id) const noexcept {
    return Find(images_, id);
}

const VmfGlyph* vmf_ascii_glyph(const VmfFont& font,
                                unsigned char code) noexcept {
    if (code < 32 || std::size_t(code - 32) >= font.glyphs.size() ||
        !font.glyphs[code - 32].present)
        return nullptr;
    return &font.glyphs[code - 32];
}

} // namespace tdur::assets
