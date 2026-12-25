#include "perf_panel_font.hpp"
#include "tdur/mod/perf_panel_core.hpp"

#include <cmath>
#include <fstream>
#include <iostream>

using namespace tdur::mod::perf_panel;

namespace {
int failures = 0;
void check(bool condition, const char* what) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}
bool near(double a, double b, double within) {
    return std::abs(a - b) <= within;
}

void window() {
    FrameWindow frames;
    std::vector<std::uint32_t> scratch;
    check(!figures(frames, scratch).valid, "nothing measured, nothing shown");
    for (int i = 0; i < 6000; ++i)
        frames.add(10'000);
    check(frames.size() == 6000, "one minute kept");
    frames.add(10'000);
    check(frames.size() == 6000, "older than a minute dropped");
    for (int i = 0; i < 6; ++i)
        frames.add(50'000);
    for (int i = 0; i < 200; ++i)
        frames.add(10'000);
    const auto f = figures(frames, scratch);
    check(f.valid && near(f.fps, 100, 0.01) && near(f.frame_ms, 10, 0.001),
          "mean of the last second only");
    check(near(f.longest_ms, 50, 0.001), "longest interval");
    check(near(f.low_01, 20, 0.5), "0.1 % low: the slowest intervals");
    // 59 intervals of 5970, six of 50 ms and 53 of 10 ms: 71 per second.
    check(f.low_1 > 60 && f.low_1 < 80, "1 % low between both");
    std::array<std::uint32_t, 3> last{};
    frames.add(1);
    check(frames.last(last) == 3 && last[2] == 1 && last[1] == 10'000,
          "last intervals, oldest first");
    for (std::size_t i = 0; i < FrameWindow::capacity + 10; ++i)
        frames.add(1);
    check(frames.size() == FrameWindow::capacity, "bounded");
    frames.clear();
    check(frames.size() == 0, "cleared");
    frames.add(90'000'000);
    check(frames.size() == 1, "a very long stop keeps one interval");
}

void limits() {
    FrameFigures f;
    Machine m;
    check(limit_of(f, m) == Limit::unknown, "unknown without frames");
    f.valid = true;
    f.fps = 100;
    check(limit_of(f, m) == Limit::unknown, "unknown without measures");
    m.gpu = 0.4;
    m.cpu = 0.14;
    m.busiest_thread = 0.96;
    check(limit_of(f, m) == Limit::thread, "one thread full: the game");
    m.cpu = 0.97;
    check(limit_of(f, m) == Limit::cpu, "every core full: the processor");
    m.gpu = 0.95;
    check(limit_of(f, m) == Limit::gpu, "card full");
    m.cap_fps = 100;
    check(limit_of(f, m) == Limit::cap, "the cap first");
    m.vram_gb = 8.1;
    m.vram_budget_gb = 8;
    check(limit_of(f, m) == Limit::vram, "past the budget first");
    m = {.busiest_thread = 0.3, .cpu = 0.1, .gpu = 0.3};
    check(limit_of(f, m) == Limit::wait, "nothing full: the game waits");
    check(near(working_share(0.96, 1000, 250), 0.72, 1e-9),
          "the wait in the presentation is not work");
    check(near(working_share(0.96, 1000, 0), 0.96, 1e-9) &&
              near(working_share(0.96, 0, 5), 0.96, 1e-9),
          "nothing measured: the load as Windows gives it");
    check(working_share(0.96, 10, 20) == 0.0 &&
              working_share(1.2, 10, 0) == 1.0,
          "never out of its bounds");
    Verdict verdict;
    verdict.add(Limit::gpu);
    check(verdict.shown() == Limit::gpu, "first verdict at once");
    verdict.add(Limit::wait);
    verdict.add(Limit::wait);
    check(verdict.shown() == Limit::gpu, "no change for two seconds");
    verdict.add(Limit::wait);
    check(verdict.shown() == Limit::wait && verdict.seconds() == 4 &&
              near(verdict.share(Limit::wait), 0.75, 1e-9),
          "a lasting verdict, and its share of time");
    check(next_view(View::hidden) == View::simple &&
              next_view(View::simple) == View::full &&
              next_view(View::full) == View::hidden,
          "views in turn");
}

void sizes() {
    constexpr std::uint32_t dxt1 = 0x31545844, dxt5 = 0x35545844;
    check(picture_bytes(21, 256, 128, 1, 1, 1) == 256 * 128 * 4, "32 bits");
    check(picture_bytes(21, 4, 4, 1, 0, 1) == (16 + 4 + 1) * 4, "all levels");
    check(picture_bytes(dxt1, 8, 8, 1, 0, 1) == 32 + 8 + 8 + 8, "DXT1 levels");
    check(picture_bytes(dxt5, 5, 5, 1, 1, 1) == 64, "DXT5 whole blocks");
    check(picture_bytes(75, 2560, 1440, 1, 1, 8) == 2560ull * 1440 * 4 * 8,
          "every sample of the depth");
    check(picture_bytes(21, 4, 4, 2, 2, 1) == 4 * 4 * 2 * 4 + 2 * 2 * 4,
          "volume");
    check(picture_bytes(0, 64, 64, 1, 1, 1) == 0, "unknown format");
}

Content sample(bool french) {
    Content content;
    FrameWindow frames;
    std::vector<std::uint32_t> scratch;
    for (int i = 0; i < 4000; ++i)
        frames.add(i % 1300 == 1250 ? 27'800u : 12'000u + (i * 7919) % 900u);
    content.frames = figures(frames, scratch);
    content.graph.resize(150);
    content.graph.resize(frames.last(content.graph));
    content.machine = {.busiest_thread = 0.96,
                       .cpu = 0.14,
                       .gpu = 0.41,
                       .ram_gb = 1.6,
                       .ram_limit_gb = 4,
                       .vram_gb = 2.3,
                       .vram_budget_gb = 14.9,
                       .shared_gb = 0.3,
                       .uses = VideoUses{0.9, 0.7, 0.2, 0.004},
                       .cap_fps = std::nullopt,
                       .screen_hz = 160,
                       .vrr_possible = true};
    for (int i = 0; i < 4; ++i)
        content.verdict.add(limit_of(content.frames, content.machine));
    content.version = U"0.1.1";
    content.renderer = U"D3D12";
    content.picture = U"2560 \u00D7 1440 \u00B7 MSAA 8x";
    content.french = french;
    return content;
}

void picture(const char* folder) {
    Fonts fonts;
    check(load_fonts(2, fonts), "letters from Windows");
    Image image;
    for (const auto view : {View::simple, View::full}) {
        draw(sample(view == View::full), view, 2, fonts, image);
        const auto size = panel_size(view, 2);
        check(image.width == size.width && image.height == size.height,
              "size of the panel");
        check(image.pixels.front() == 0 && image.pixels.back() == 0,
              "rounded corners are clear");
        bool premultiplied = true;
        std::size_t white = 0;
        for (const auto pixel : image.pixels) {
            const auto alpha = pixel >> 24;
            for (unsigned shift = 0; shift < 24; shift += 8)
                premultiplied =
                    premultiplied && ((pixel >> shift) & 255u) <= alpha + 1;
            white += (pixel & 0xFFFFFF) == 0xF0F7FC;
        }
        check(premultiplied, "colours never above their alpha");
        check(white > 500, "the figure is drawn");
        if (folder) {
            std::ofstream out(std::string(folder) + (view == View::full
                                                         ? "/full.raw"
                                                         : "/simple.raw"),
                              std::ios::binary);
            out.write(reinterpret_cast<const char*>(image.pixels.data()),
                      static_cast<std::streamsize>(image.pixels.size() * 4));
        }
    }
    draw(sample(false), View::hidden, 1, fonts, image);
    draw({}, View::full, 0.75, fonts, image); // nothing measured: no crash
    auto over = sample(true);
    over.machine.vram_gb = 16;
    over.machine.uses = VideoUses{20, 0, 0, 0}; // estimate past the total
    draw(over, View::full, 1, fonts, image);
}

void text() {
    const auto known = report(sample(false));
    {
        const auto content = sample(false);
        Verdict verdict;
        for (int i = 0; i < 9; ++i)
            verdict.add(Limit::thread);
        verdict.add(Limit::gpu);
        const auto line = minute_line(content.frames, content.machine, verdict,
                                      "mode=17 world=1 car=TT_Cpe_QS");
        check(line.starts_with("fps=") &&
                  line.find(" limit=thread limit_pct=90 mode=17 world=1 ") !=
                      std::string::npos &&
                  line.size() < 240,
              "one minute of play on one line");
        check(minute_line({}, {}, {}, "").empty(), "nothing measured, no line");
    }
    check(known.find("Busiest game thread: 96%") != std::string::npos &&
              known.find("Verdict: Limited by the game: one core") !=
                  std::string::npos &&
              known.find("Picture: 2560 x 1440 - MSAA 8x") != std::string::npos,
          "report");
    check(report({}).find("GPU: not measured") != std::string::npos,
          "an absent measure is said");
}
} // namespace

int main(int count, char** arguments) {
    window();
    limits();
    sizes();
    text();
    picture(count > 1 ? arguments[1] : nullptr);
    std::cout << (failures ? "failed" : "ok") << '\n';
    return failures ? 1 : 0;
}
