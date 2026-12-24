#include "ui_art.hpp"

#include <wrl/client.h>

#include <initializer_list>
#include <span>

namespace tdur::launcher {
namespace {
using Microsoft::WRL::ComPtr;

struct Stop {
    float at;
    UINT32 rgb;
    float alpha = 1;
};

// Everything is placed in shares of the area, so the drawing follows any
// size of the window. A resource that is refused leaves its part out.
class Canvas {
  public:
    Canvas(ID2D1Factory* factory, ID2D1RenderTarget* target, D2D1_RECT_F area)
        : factory_(factory), target_(target), area_(area) {}

    [[nodiscard]] D2D1_POINT_2F at(float x, float y) const {
        return {area_.left + x * width(), area_.top + y * height()};
    }
    [[nodiscard]] float width() const { return area_.right - area_.left; }
    [[nodiscard]] float height() const { return area_.bottom - area_.top; }

    [[nodiscard]] ComPtr<ID2D1GradientStopCollection>
    stops(std::initializer_list<Stop> list) const {
        D2D1_GRADIENT_STOP values[8]{};
        UINT32 count = 0;
        for (const auto& stop : list)
            values[count++] = {stop.at, D2D1::ColorF(stop.rgb, stop.alpha)};
        ComPtr<ID2D1GradientStopCollection> result;
        target_->CreateGradientStopCollection(values, count, &result);
        return result;
    }
    // From the top to the bottom of a band.
    void band(float top, float bottom, std::initializer_list<Stop> list) {
        ComPtr<ID2D1LinearGradientBrush> brush;
        const auto collection = stops(list);
        if (!collection ||
            FAILED(target_->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(at(0, top), at(0, bottom)),
                collection.Get(), &brush)))
            return;
        const auto first = at(0, top), last = at(1, bottom);
        target_->FillRectangle({first.x, first.y, last.x, last.y}, brush.Get());
    }
    void side(float from, float to, std::initializer_list<Stop> list) {
        ComPtr<ID2D1LinearGradientBrush> brush;
        const auto collection = stops(list);
        if (!collection ||
            FAILED(target_->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(at(from, 0), at(to, 0)),
                collection.Get(), &brush)))
            return;
        const auto first = at(from, 0), last = at(to, 1);
        target_->FillRectangle({first.x, first.y, last.x, last.y}, brush.Get());
    }
    // `radius` in shares of the height, so that a disc stays round.
    void glow(float x, float y, float radius, std::initializer_list<Stop> list,
              float flat = 1) {
        ComPtr<ID2D1RadialGradientBrush> brush;
        const auto collection = stops(list);
        const float size = radius * height();
        if (!collection || FAILED(target_->CreateRadialGradientBrush(
                               D2D1::RadialGradientBrushProperties(
                                   at(x, y), {0, 0}, size, size * flat),
                               collection.Get(), &brush)))
            return;
        target_->FillEllipse({at(x, y), size, size * flat}, brush.Get());
    }
    void disc(float x, float y, float radius, UINT32 rgb, float alpha = 1) {
        ComPtr<ID2D1SolidColorBrush> brush;
        if (FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(rgb, alpha),
                                                  &brush)))
            return;
        const float size = radius * height();
        target_->FillEllipse({at(x, y), size, size}, brush.Get());
    }
    // Closed shape of curves: a start, then triples (two handles, an end).
    void shape(std::initializer_list<D2D1_POINT_2F> points, UINT32 rgb,
               float alpha = 1) {
        ComPtr<ID2D1PathGeometry> path;
        ComPtr<ID2D1GeometrySink> sink;
        ComPtr<ID2D1SolidColorBrush> brush;
        if (points.size() < 4 || FAILED(factory_->CreatePathGeometry(&path)) ||
            FAILED(path->Open(&sink)) ||
            FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(rgb, alpha),
                                                  &brush)))
            return;
        const std::span list(points.begin(), points.size());
        const auto place = [&](std::size_t i) {
            return at(list[i].x, list[i].y);
        };
        sink->BeginFigure(place(0), D2D1_FIGURE_BEGIN_FILLED);
        for (std::size_t i = 1; i + 2 < list.size(); i += 3)
            sink->AddBezier({place(i), place(i + 1), place(i + 2)});
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (SUCCEEDED(sink->Close()))
            target_->FillGeometry(path.Get(), brush.Get());
    }
    void stroke(D2D1_POINT_2F from, D2D1_POINT_2F first, D2D1_POINT_2F second,
                D2D1_POINT_2F to, UINT32 rgb, float share, float alpha = 1) {
        ComPtr<ID2D1PathGeometry> path;
        ComPtr<ID2D1GeometrySink> sink;
        ComPtr<ID2D1SolidColorBrush> brush;
        if (FAILED(factory_->CreatePathGeometry(&path)) ||
            FAILED(path->Open(&sink)) ||
            FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(rgb, alpha),
                                                  &brush)))
            return;
        sink->BeginFigure(at(from.x, from.y), D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddBezier(
            {at(first.x, first.y), at(second.x, second.y), at(to.x, to.y)});
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        if (SUCCEEDED(sink->Close()))
            target_->DrawGeometry(path.Get(), brush.Get(), share * height());
    }
    void line(float left, float right, float y, float thick, UINT32 rgb,
              float alpha) {
        ComPtr<ID2D1SolidColorBrush> brush;
        if (FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(rgb, alpha),
                                                  &brush)))
            return;
        const float half = thick * height() / 2;
        const auto from = at(left, y), to = at(right, y);
        target_->FillRoundedRectangle(
            {{from.x, from.y - half, to.x, to.y + half}, half, half},
            brush.Get());
    }

  private:
    ID2D1Factory* factory_;
    ID2D1RenderTarget* target_;
    D2D1_RECT_F area_;
};

// Draws inside a rounded rectangle.
template <typename Draw>
void rounded(ID2D1Factory* factory, ID2D1RenderTarget* target, D2D1_RECT_F area,
             float radius, Draw draw) {
    ComPtr<ID2D1RoundedRectangleGeometry> cut;
    ComPtr<ID2D1Layer> layer;
    if (FAILED(factory->CreateRoundedRectangleGeometry({area, radius, radius},
                                                       &cut)) ||
        FAILED(target->CreateLayer(nullptr, &layer)))
        return;
    target->PushLayer(D2D1::LayerParameters(area, cut.Get()), layer.Get());
    draw();
    target->PopLayer();
}

void palm(Canvas& c, float x, float foot, float top, float lean) {
    constexpr UINT32 dark = 0x0A0F1C;
    const float share = c.height() / c.width();
    c.stroke({x, foot}, {x + lean * 0.1f, foot - (foot - top) * 0.4f},
             {x + lean * 0.6f, foot - (foot - top) * 0.8f}, {x + lean, top},
             dark, 0.013f);
    const float cx = x + lean;
    struct Frond {
        float dx, dy, rise;
    };
    constexpr Frond fronds[] = {
        {-0.21f, 0.05f, -0.09f},  {-0.17f, 0.13f, -0.05f},
        {-0.12f, -0.08f, -0.09f}, {0.05f, -0.13f, -0.05f},
        {0.15f, -0.05f, -0.10f},  {0.20f, 0.06f, -0.08f},
        {0.13f, 0.14f, -0.03f},   {-0.05f, 0.16f, 0.02f}};
    for (const auto& f : fronds) {
        const float ex = cx + f.dx * share, ey = top + f.dy;
        const float mx = cx + f.dx * share * 0.5f;
        const float my = top + f.dy * 0.4f + f.rise;
        c.shape({{cx, top},
                 {mx, my},
                 {mx, my},
                 {ex, ey},
                 {mx, my + 0.035f},
                 {mx, my + 0.045f},
                 {cx, top + 0.012f}},
                dark);
    }
}

// A low coupe seen from the side, no make in particular.
void coupe(Canvas& c, float x, float y, float size) {
    const float w = size * c.height() / c.width();
    const auto p = [&](float dx, float dy) {
        return D2D1_POINT_2F{x + dx * w, y + dy * size};
    };
    c.glow(x + 0.98f * w, y - 0.15f * size, size * 0.5f,
           {{0, 0xFFE9B0, 0.55f}, {1, 0xFFE9B0, 0}}, 0.45f);
    c.shape(
        {p(0.00f, -0.09f), p(0.00f, -0.19f), p(0.01f, -0.24f), p(0.06f, -0.26f),
         p(0.16f, -0.28f), p(0.25f, -0.41f), p(0.43f, -0.41f), p(0.56f, -0.41f),
         p(0.64f, -0.31f), p(0.71f, -0.27f), p(0.86f, -0.25f), p(0.97f, -0.22f),
         p(1.00f, -0.12f), p(1.00f, -0.08f), p(0.99f, -0.06f), p(0.96f, -0.06f),
         p(0.70f, -0.05f), p(0.30f, -0.05f), p(0.04f, -0.06f), p(0.02f, -0.06f),
         p(0.00f, -0.07f), p(0.00f, -0.09f)},
        0x0D1322);
    // Glass, with the sky in it.
    c.shape({p(0.24f, -0.28f), p(0.29f, -0.37f), p(0.37f, -0.38f),
             p(0.44f, -0.38f), p(0.53f, -0.38f), p(0.59f, -0.32f),
             p(0.64f, -0.27f), p(0.52f, -0.27f), p(0.36f, -0.27f),
             p(0.24f, -0.28f)},
            0xD98A5B, 0.55f);
    c.stroke(p(0.05f, -0.235f), p(0.30f, -0.27f), p(0.60f, -0.25f),
             p(0.93f, -0.20f), 0xFFB877, 0.006f * size / 0.3f, 0.8f);
    for (const float wheel : {0.20f, 0.79f}) {
        const auto centre = p(wheel, -0.075f);
        c.disc(centre.x, centre.y, 0.085f * size, 0x05070D);
        c.disc(centre.x, centre.y, 0.052f * size, 0x5B6478);
        c.disc(centre.x, centre.y, 0.030f * size, 0x1B2233);
    }
    const auto tail = p(0.015f, -0.19f);
    c.disc(tail.x, tail.y, 0.020f * size, 0xFF4C3B);
    const auto lamp = p(0.965f, -0.165f);
    c.disc(lamp.x, lamp.y, 0.020f * size, 0xFFF3CF);
}

void sunset(Canvas& c, float horizon, float sun_x, float sun_y, float sun) {
    c.band(0, horizon,
           {{0, 0x0A1A38},
            {0.42f, 0x27497C},
            {0.70f, 0x9A5A7E},
            {0.88f, 0xF0884E},
            {1, 0xFFC878}});
    c.glow(sun_x, sun_y, sun * 5.5f,
           {{0, 0xFFD489, 0.75f}, {0.35f, 0xFFA45C, 0.35f}, {1, 0xFF8A4A, 0}});
    c.disc(sun_x, sun_y, sun, 0xFFF0C4);
    c.band(
        horizon, 1,
        {{0, 0xF5A666}, {0.12f, 0xA2607A}, {0.45f, 0x23406B}, {1, 0x0B1A30}});
}
} // namespace

void draw_coast(ID2D1Factory* factory, ID2D1RenderTarget* target,
                D2D1_RECT_F area, float radius) {
    rounded(factory, target, area, radius, [&] {
        Canvas c(factory, target, area);
        constexpr float horizon = 0.60f, sun = 0.66f;
        sunset(c, horizon, sun, 0.50f, 0.065f);
        // Long evening clouds.
        struct Cloud {
            float x, y, size, flat, alpha;
        };
        constexpr Cloud clouds[] = {{0.30f, 0.20f, 0.42f, 0.07f, 0.30f},
                                    {0.52f, 0.27f, 0.50f, 0.05f, 0.35f},
                                    {0.86f, 0.18f, 0.40f, 0.08f, 0.32f},
                                    {0.78f, 0.36f, 0.46f, 0.04f, 0.45f},
                                    {0.46f, 0.41f, 0.34f, 0.04f, 0.40f}};
        for (const auto& cloud : clouds)
            c.glow(cloud.x, cloud.y, cloud.size,
                   {{0, 0xFFB38A, cloud.alpha}, {1, 0xFF9A7A, 0}}, cloud.flat);
        // Light of the sun on the water, narrower far away.
        for (int i = 0; i < 17; ++i) {
            const float depth = static_cast<float>(i) / 16;
            const float y = horizon + 0.012f + depth * depth * 0.30f;
            const float half =
                (0.018f + 0.075f * depth) * (i % 3 == 1 ? 0.55f : 1.0f);
            const float shift = (i % 2 == 0 ? 0.010f : -0.012f) * depth;
            c.line(sun + shift - half, sun + shift + half, y,
                   0.004f + 0.007f * depth, 0xFFE0A2, 0.85f - 0.55f * depth);
        }
        // Far ridges, then the crater of the island.
        c.shape({{0, 0.61f},
                 {0, 0.45f},
                 {0.05f, 0.36f},
                 {0.12f, 0.38f},
                 {0.18f, 0.40f},
                 {0.20f, 0.31f},
                 {0.27f, 0.33f},
                 {0.36f, 0.36f},
                 {0.40f, 0.50f},
                 {0.56f, 0.605f},
                 {0.4f, 0.612f},
                 {0.2f, 0.612f},
                 {0, 0.61f}},
                0x6B4B70);
        c.shape({{0.72f, 0.606f},
                 {0.80f, 0.575f},
                 {0.82f, 0.455f},
                 {0.875f, 0.44f},
                 {0.91f, 0.435f},
                 {0.93f, 0.475f},
                 {1.00f, 0.47f},
                 {1.0f, 0.52f},
                 {1.0f, 0.57f},
                 {1.0f, 0.61f},
                 {0.9f, 0.612f},
                 {0.8f, 0.612f},
                 {0.72f, 0.606f}},
                0x4A3A62);
        c.shape({{0, 0.63f},
                 {0, 0.55f},
                 {0.06f, 0.47f},
                 {0.13f, 0.49f},
                 {0.20f, 0.51f},
                 {0.27f, 0.585f},
                 {0.40f, 0.622f},
                 {0.3f, 0.64f},
                 {0.1f, 0.64f},
                 {0, 0.63f}},
                0x33305A);
        // The coast road.
        c.shape({{0, 1.01f},
                 {0, 0.95f},
                 {0, 0.90f},
                 {0, 0.86f},
                 {0.25f, 0.83f},
                 {0.45f, 0.875f},
                 {0.62f, 0.865f},
                 {0.78f, 0.855f},
                 {0.92f, 0.80f},
                 {1.0f, 0.79f},
                 {1.0f, 0.88f},
                 {1.0f, 0.95f},
                 {1.0f, 1.01f},
                 {0.7f, 1.01f},
                 {0.3f, 1.01f},
                 {0, 1.01f}},
                0x101629);
        c.stroke({0, 0.875f}, {0.25f, 0.845f}, {0.45f, 0.89f}, {0.62f, 0.88f},
                 0xF7A36A, 0.005f, 0.55f);
        c.stroke({0.62f, 0.88f}, {0.78f, 0.87f}, {0.92f, 0.815f}, {1, 0.805f},
                 0xF7A36A, 0.005f, 0.55f);
        for (int i = 0; i < 12; ++i) {
            const float x = 0.02f + static_cast<float>(i) * 0.085f;
            c.line(x, x + 0.04f, 0.962f, 0.007f, 0xE8D9B8, 0.45f);
        }
        coupe(c, 0.60f, 0.935f, 0.30f);
        palm(c, 0.945f, 0.86f, 0.24f, -0.030f);
        palm(c, 0.985f, 0.86f, 0.38f, 0.012f);
        // Shade under the words, at the left and at the bottom.
        c.side(0, 0.62f, {{0, 0x070C16, 0.86f}, {1, 0x070C16, 0}});
        c.band(0.62f, 1, {{0, 0x070C16, 0}, {1, 0x070C16, 0.55f}});
    });
}

void draw_mark(ID2D1Factory* factory, ID2D1RenderTarget* target,
               D2D1_RECT_F area) {
    rounded(factory, target, area, (area.right - area.left) * 0.24f, [&] {
        Canvas c(factory, target, area);
        sunset(c, 0.64f, 0.56f, 0.45f, 0.20f);
        c.shape({{0, 0.66f},
                 {0.05f, 0.50f},
                 {0.14f, 0.40f},
                 {0.26f, 0.42f},
                 {0.40f, 0.44f},
                 {0.48f, 0.62f},
                 {0.72f, 0.66f},
                 {0.5f, 0.68f},
                 {0.2f, 0.68f},
                 {0, 0.66f}},
                0x2A2850);
        c.stroke({-0.1f, 1.02f}, {0.30f, 0.98f}, {0.34f, 0.74f}, {1.1f, 0.74f},
                 0xF6F9FF, 0.10f);
    });
}

void draw_rail_light(ID2D1RenderTarget* target, D2D1_RECT_F area) {
    Canvas c(nullptr, target, area);
    c.band(
        0, 1,
        {{0, 0x0C131E}, {0.45f, 0x0C1826}, {0.78f, 0x0C3350}, {1, 0x0C1B33}});
    c.side(0, 1, {{0, 0x0C131E, 0}, {1, 0x0C131E, 0.55f}});
}

} // namespace tdur::launcher
