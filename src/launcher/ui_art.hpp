#pragma once

// Drawings of the launcher's window, made by the code itself: no
// picture file, nothing from the game.

#include <windows.h>

#include <d2d1.h>

namespace tdur::launcher {

// A stylised coast at sunset, cut to a rounded rectangle.
void draw_coast(ID2D1Factory* factory, ID2D1RenderTarget* target,
                D2D1_RECT_F area, float radius);
// The mark of the project: the same sun and ridge in a small square.
void draw_mark(ID2D1Factory* factory, ID2D1RenderTarget* target,
               D2D1_RECT_F area);
// The blue light at the foot of the rail.
void draw_rail_light(ID2D1RenderTarget* target, D2D1_RECT_F area);

} // namespace tdur::launcher
