#pragma once

#include "tdur/mod/perf_panel_core.hpp"

namespace tdur::mod::perf_panel {

// The letters of the panel, drawn once by Windows from its own fonts
// (Bahnschrift, else the one Windows puts in its place) at `scale`. No font
// is shipped. False when Windows refuses; the panel then stays hidden.
[[nodiscard]] bool load_fonts(double scale, Fonts& fonts);

} // namespace tdur::mod::perf_panel
