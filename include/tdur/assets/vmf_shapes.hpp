#pragma once

#include "tdur/assets/vmf_movie.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tdur::assets {

// Visual definitions of a PC VMF film: pre-triangulated shapes
// (type2), bitmap fonts (type10), edit texts (type37) and image sizes
// (type20). The grammar is the one observed on the PC films; it is checked
// record by record and any other variant is refused rather than guessed.
// See docs/evidence/vmf_shapes.md. Xbox films are not decoded here.

struct VmfShapeLimits {
    std::size_t max_shapes = 65'535;
    std::size_t max_fills_per_shape = 256;
    std::size_t max_triangles = 4'000'000;
    std::size_t max_glyphs_per_font = 4'096;
};

struct VmfShapeBounds {
    float x_min{};
    float x_max{};
    float y_min{};
    float y_max{};
};

enum class VmfFillKind { solid, bitmap };

struct VmfFill {
    VmfFillKind kind{};
    // Stored type: 0 solid, 0x40..0x43 bitmap. In SWF terms 0x41/0x43 are
    // clipped and 0x42/0x43 unsmoothed; the client treats them so (declared).
    std::uint32_t raw_type{};
    // Bytes as stored: R, G, B, A.
    std::array<std::uint8_t, 4> rgba{};
    // Image character (type20) or 0xFFFF, observed for an unused first fill.
    std::uint32_t bitmap_id{};
    // Bitmap texel to shape coordinates, VMF order a, d, b, c, tx, ty:
    // x = a*u + c*v + tx, y = b*u + d*v + ty (u, v in texels).
    std::array<float, 6> matrix{};
};

struct VmfShapeVertex {
    std::int16_t x{};
    std::int16_t y{};
};

struct VmfTriangleGroup {
    // 1-based index into VmfShape::fills, as stored.
    std::uint16_t fill_index{};
    // Three vertices per triangle, in twips of the shape's local space.
    std::vector<VmfShapeVertex> vertices;
};

// Group tag 9: a polyline with its own width (twips) and colour.
struct VmfLineGroup {
    std::uint16_t width{};
    std::array<std::uint8_t, 4> rgba{};
    std::vector<VmfShapeVertex> points;
};

struct VmfShape {
    std::uint32_t character_id{};
    VmfShapeBounds bounds;
    std::vector<VmfFill> fills;
    std::vector<VmfTriangleGroup> groups;
    std::vector<VmfLineGroup> lines;
};

struct VmfGlyphCorner {
    float x{};
    float y{};
    float u{};
    float v{};
};

// One 60-byte glyph: advance, a textured quad given by two opposite corners
// (em units, y down; UV of the font's atlas image) and its texel matrix.
struct VmfGlyph {
    // False for a zero entry of the glyph table (no glyph for that code).
    bool present{true};
    std::uint32_t advance{};
    std::array<float, 4> matrix{}; // a, d, tx, ty
    VmfGlyphCorner first{};
    VmfGlyphCorner second{};
};

struct VmfFont {
    std::uint16_t character_id{};
    std::uint32_t atlas_image_id{};
    std::uint16_t ascent{};
    std::uint16_t descent{};
    std::uint32_t raw_14{};
    std::string name; // bytes up to the first NUL of the name field
    std::vector<VmfGlyph> glyphs;
};

struct VmfEditText {
    std::uint32_t character_id{};
    VmfShapeBounds bounds;
    std::uint16_t font_id{};
    std::uint16_t height{}; // twips
    std::array<std::uint8_t, 4> rgba{};
    std::uint32_t raw_24{};
    std::uint16_t raw_28{};
    std::uint16_t margin{}; // 40 in every observed record
    std::uint16_t height_copy{};
    std::uint16_t raw_flags{}; // meaning (alignment?) not established
    std::uint16_t raw_36{};
    std::string variable; // bytes up to the first NUL
    // Stored text from T+120 up to a NUL or the record end (records of 124
    // to 152 bytes observed: a fixed 120-byte prefix, then the text).
    std::string initial;
};

struct VmfImageSize {
    std::uint32_t character_id{};
    std::uint32_t width{};
    std::uint32_t height{};
};

struct VmfShapeError {
    std::uint32_t record_offset{};
    std::string detail;
};

class VmfVisuals {
  public:
    [[nodiscard]] static std::expected<VmfVisuals, VmfShapeError>
    decode(const VmfMovie& movie, VmfShapeLimits limits = {});

    [[nodiscard]] std::span<const VmfShape> shapes() const noexcept {
        return shapes_;
    }
    [[nodiscard]] std::span<const VmfFont> fonts() const noexcept {
        return fonts_;
    }
    [[nodiscard]] std::span<const VmfEditText> texts() const noexcept {
        return texts_;
    }
    [[nodiscard]] std::span<const VmfImageSize> images() const noexcept {
        return images_;
    }
    [[nodiscard]] const VmfShape* shape(std::uint32_t id) const noexcept;
    [[nodiscard]] const VmfFont* font(std::uint32_t id) const noexcept;
    [[nodiscard]] const VmfEditText* text(std::uint32_t id) const noexcept;
    [[nodiscard]] const VmfImageSize* image(std::uint32_t id) const noexcept;
    [[nodiscard]] std::size_t triangle_count() const noexcept {
        return triangles_;
    }

  private:
    std::vector<VmfShape> shapes_;
    std::vector<VmfFont> fonts_;
    std::vector<VmfEditText> texts_;
    std::vector<VmfImageSize> images_;
    std::size_t triangles_{};
};

// Glyph for a character code in a font whose glyphs follow printable ASCII
// from 32 (observed order, declared): nullptr outside the font.
[[nodiscard]] const VmfGlyph* vmf_ascii_glyph(const VmfFont& font,
                                              unsigned char code) noexcept;

} // namespace tdur::assets
