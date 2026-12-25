#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The performance panel of the mod. NEW POLICY, no routine of the
// game: what it computes and draws is declared in
// docs/evidence/perf_panel.md. No Direct3D, no window, no clock here.
namespace tdur::mod::perf_panel {

// Times between two presentations, over the last minute. One writer.
class FrameWindow {
  public:
    static constexpr std::uint64_t span_us = 60'000'000;
    static constexpr std::size_t capacity = 1u << 15; // 546 per second
    void add(std::uint32_t interval_us) noexcept;
    void clear() noexcept;
    [[nodiscard]] std::size_t size() const noexcept { return count_; }
    // The last `out.size()` intervals, oldest first; the number written.
    std::size_t last(std::span<std::uint32_t> out) const noexcept;

  private:
    std::vector<std::uint32_t> ring_ = std::vector<std::uint32_t>(capacity);
    std::size_t next_{}, count_{};
    std::uint64_t total_us_{};
};

struct FrameFigures {
    double fps{};        // mean rate of the last second
    double frame_ms{};   // mean interval of the last second
    double low_1{};      // rate of the slowest 1 % of the last minute, mean
    double low_01{};     // same, 0.1 %
    double longest_ms{}; // longest interval of the last minute
    bool valid{};
};
// `scratch` avoids an allocation per call.
[[nodiscard]] FrameFigures figures(const FrameWindow& window,
                                   std::vector<std::uint32_t>& scratch);

// What takes the video memory. The sizes are estimated by the mod from what
// the game creates; only the total comes from Windows.
enum class Use { textures, targets, geometry, overlay, count };
constexpr std::size_t use_count = static_cast<std::size_t>(Use::count);
using VideoUses = std::array<double, use_count>; // GB

// Measures of the machine; an absent one is shown as such, never guessed.
struct Machine {
    std::optional<double> busiest_thread; // of the game, 0 to 1, one core
    std::optional<double> cpu;            // 0 to 1, whole processor
    std::optional<double> gpu;            // 0 to 1
    std::optional<double> ram_gb, ram_limit_gb;
    // Budget: what Windows grants the game at this moment.
    std::optional<double> vram_gb, vram_budget_gb;
    std::optional<double> shared_gb; // graphics memory taken from the RAM
    std::optional<VideoUses> uses;
    std::optional<double> cap_fps; // the mod's frame cap, when it has one
    std::optional<double> screen_hz;
    bool vrr_possible{}; // presentation allows it; Windows never says "on"
};

// Load of a thread, 0 to 1, without the part of its `cycles` that it spent
// waiting in the presentation.
[[nodiscard]] double working_share(double busy, std::uint64_t cycles,
                                   std::uint64_t waited) noexcept;

// `thread` and `wait` are the game's own fault, not the hardware's: one core
// full while the others rest, or nothing full at all.
enum class Limit { unknown, vram, cap, gpu, cpu, thread, wait, count };
[[nodiscard]] Limit limit_of(const FrameFigures&, const Machine&) noexcept;

// One measure per second. The verdict shown changes only after three equal
// ones in a row; the share of time of each goes to the report.
class Verdict {
  public:
    void add(Limit limit) noexcept;
    [[nodiscard]] Limit shown() const noexcept { return shown_; }
    [[nodiscard]] double share(Limit limit) const noexcept;
    [[nodiscard]] unsigned seconds() const noexcept { return total_; }

  private:
    std::array<unsigned, static_cast<std::size_t>(Limit::count)> seconds_{};
    unsigned total_{}, same_{};
    Limit shown_{Limit::unknown}, last_{Limit::unknown};
};

// Bytes of one picture with `levels` levels (0: down to one pixel); 0 for a
// format this table does not know. `format`: a D3DFORMAT.
[[nodiscard]] std::uint64_t
picture_bytes(std::uint32_t format, std::uint32_t width, std::uint32_t height,
              std::uint32_t depth, std::uint32_t levels,
              std::uint32_t samples) noexcept;

struct Glyph {
    int width{}, height{}, left{}, top{}; // top: from the baseline, upwards
    int advance{};
    std::vector<std::uint8_t> coverage; // 0 to 255, width x height
};
struct Font {
    int ascent{}, capital{}; // capital: height of a capital letter
    std::map<char32_t, Glyph> glyphs;
    [[nodiscard]] int width(std::u32string_view text) const noexcept;
};
enum class Face { figure, title, value, label, fine, count };
using Fonts = std::array<Font, static_cast<std::size_t>(Face::count)>;
// Height of each face at scale 1, in pixels, and its weight.
struct FaceSize {
    int height, weight;
};
[[nodiscard]] FaceSize face_size(Face face) noexcept;

enum class View { hidden, simple, full };
[[nodiscard]] View next_view(View view) noexcept;

struct Content {
    FrameFigures frames;
    Machine machine;
    Verdict verdict;
    std::vector<std::uint32_t> graph;          // last intervals, oldest first
    std::u32string version, renderer, picture; // "0.1.1", "D3D12", ...
    std::u32string notice; // replaces the picture line when not empty
    bool french{};
};

struct Image {
    int width{}, height{};
    std::vector<std::uint32_t> pixels; // A8R8G8B8, alpha premultiplied
};
struct Size {
    int width, height;
};
// Size of a view at `scale` (1 for a 720-line picture, 2 for 1440).
[[nodiscard]] Size panel_size(View view, double scale) noexcept;
void draw(const Content& content, View view, double scale, const Fonts& fonts,
          Image& image);

// The report written by the player's key: plain text, no path, no name.
[[nodiscard]] std::string report(const Content& content);
// One minute of play on one line of the journal, `key=value` fields;
// what is not measured is left out. `frames` covers the last minute.
[[nodiscard]] std::string minute_line(const FrameFigures& frames,
                                      const Machine& machine,
                                      const Verdict& verdict,
                                      std::string_view place);

} // namespace tdur::mod::perf_panel
