#include "perf_panel_font.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>

namespace tdur::mod::perf_panel {
namespace {

struct Screen {
    HDC dc = CreateCompatibleDC(nullptr);
    ~Screen() {
        if (dc)
            DeleteDC(dc);
    }
};

bool load(HDC dc, char32_t letter, Glyph& glyph) {
    constexpr MAT2 identity{{0, 1}, {0, 0}, {0, 0}, {0, 1}};
    GLYPHMETRICS metrics{};
    const DWORD size =
        GetGlyphOutlineW(dc, static_cast<UINT>(letter), GGO_GRAY8_BITMAP,
                         &metrics, 0, nullptr, &identity);
    if (size == GDI_ERROR || size > 1u << 20)
        return false;
    glyph.advance = metrics.gmCellIncX;
    if (size == 0) // a space
        return true;
    std::vector<BYTE> bytes(size);
    if (GetGlyphOutlineW(dc, static_cast<UINT>(letter), GGO_GRAY8_BITMAP,
                         &metrics, size, bytes.data(), &identity) == GDI_ERROR)
        return false;
    const std::size_t width = metrics.gmBlackBoxX, height = metrics.gmBlackBoxY;
    const std::size_t pitch = (width + 3) & ~std::size_t{3};
    if (pitch * height > bytes.size())
        return false;
    glyph.width = static_cast<int>(width);
    glyph.height = static_cast<int>(height);
    glyph.left = metrics.gmptGlyphOrigin.x;
    glyph.top = metrics.gmptGlyphOrigin.y;
    glyph.coverage.resize(width * height);
    for (std::size_t y = 0; y < height; ++y)
        for (std::size_t x = 0; x < width; ++x)
            glyph.coverage[y * width + x] = static_cast<std::uint8_t>(
                std::min<unsigned>(bytes[y * pitch + x], 64u) * 255u / 64u);
    return true;
}

} // namespace

bool load_fonts(double scale, Fonts& fonts) {
    std::u32string letters = U"\u02BB\u00B7\u00D7éèàêçœùôîûÉÈÀÊŒ";
    for (char32_t letter = U' '; letter <= U'~'; ++letter)
        letters += letter;
    const Screen screen;
    if (!screen.dc)
        return false;
    for (std::size_t i = 0; i < fonts.size(); ++i) {
        const auto wanted = face_size(static_cast<Face>(i));
        const HFONT font = CreateFontW(
            -static_cast<int>(std::lround(wanted.height * scale)), 0, 0, 0,
            wanted.weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
            VARIABLE_PITCH | FF_SWISS, L"Bahnschrift");
        if (!font)
            return false;
        const HGDIOBJ before = SelectObject(screen.dc, font);
        TEXTMETRICW metrics{};
        bool good = before && GetTextMetricsW(screen.dc, &metrics);
        auto& target = fonts[i];
        target.glyphs.clear();
        target.ascent = metrics.tmAscent;
        for (const auto letter : letters) {
            if (!good)
                break;
            Glyph glyph;
            good = load(screen.dc, letter, glyph);
            if (good)
                target.glyphs.emplace(letter, std::move(glyph));
        }
        if (good)
            target.capital = target.glyphs[U'H'].top;
        if (before)
            SelectObject(screen.dc, before);
        DeleteObject(font);
        if (!good)
            return false;
    }
    return true;
}

} // namespace tdur::mod::perf_panel
