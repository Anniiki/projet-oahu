#pragma once

// Static evaluation of a PC VMF film at chosen frames, turned into 2D
// triangles. It replays the place/remove events of each sprite's
// timeline from frame 0 to the requested frame, composes the transforms
// with the reconstructed 442E80 (vmf_transform) and emits the shapes,
// edit texts and host-drawn instances of the resulting display list.
//
// This is a client policy, declared as such: it is neither the original
// frame player nor its renderer. No script runs; frames, rotations and text
// values come from the host (MngHud values of hud_gauges). Masks are not
// applied (counted), child sprites stand at frame 0 unless the host names a
// frame. See docs/evidence/vmf_static_scene.md.

#include "tdur/assets/vmf_display_data.hpp"
#include "tdur/assets/vmf_movie.hpp"
#include "tdur/assets/vmf_shapes.hpp"
#include "tdur/ui/vmf_transform.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace tdur::ui {

struct VmfSceneVertex {
    float x{}; // output units (screen pixels with the host's mapping)
    float y{};
    float u{};
    float v{};
    std::array<float, 4> multiply{1, 1, 1, 1};
    std::array<float, 4> add{0, 0, 0, 0};
};

enum class VmfSceneTexture {
    none,       // solid colour
    film_image, // type20 image of the film (bitmap fill or font atlas)
    substitute, // texture named by the host (substitution or callback)
};

struct VmfSceneBatch {
    std::uint32_t first_vertex{};
    std::uint32_t vertex_count{};
    VmfSceneTexture texture{};
    std::uint32_t image_id{}; // film_image
    std::string substitute;   // substitute
    bool clamp{};             // clipped bitmap fill (0x41/0x43)
    bool point{};             // unsmoothed bitmap fill (0x42/0x43)
    // Font atlas: the texel red channel is the coverage (declared: the
    // atlases are opaque DXT1, white glyphs on black).
    bool luminance_alpha{};
};

// A frame selection, by label (preferred) or index.
struct VmfFrameChoice {
    std::string label;
    std::optional<std::uint16_t> index;
};

// Host-drawn instance: the instance is not drawn from the film; a quad with
// the named texture covers its screen bounds (UV 0..u_max, 0..v_max), white,
// with the composed alpha of alpha_path (an instance evaluated before it;
// empty or absent: opaque).
struct VmfHostQuad {
    std::string path;
    std::string texture;
    float u_max{1.0f};
    float v_max{1.0f};
    std::string alpha_path;
};

struct VmfSceneRequest {
    VmfFrameChoice root_frame;
    // Instance path (case-insensitive, "/A/b") -> frame of that sprite.
    std::vector<std::pair<std::string, VmfFrameChoice>> frames;
    // Instance path -> _rotation in degrees (442D40 math of vmf_transform).
    std::vector<std::pair<std::string, float>> rotations;
    // Instance path -> translation (tx, ty) in twips of the parent space,
    // the effect of properties 0/1 (_x, _y times 20).
    std::vector<std::pair<std::string, std::array<float, 2>>> positions;
    // Text variable ("/:Speed_u") -> text. Absent: the record's stored text.
    std::vector<std::pair<std::string, std::string>> texts;
    // Instance path -> host texture replacing every bitmap fill below it.
    std::vector<std::pair<std::string, std::string>> substitutions;
    std::vector<VmfHostQuad> host_quads;
    // Only the subtree of this instance path is emitted when not empty.
    std::string subtree;
    std::vector<std::string> hidden;
    // Stage twips -> output units.
    std::function<std::array<float, 2>(float, float)> map;
};

struct VmfSceneInstance {
    std::string path;
    std::uint32_t character_id{};
    std::uint32_t record_type{};
    std::uint16_t frame{};
    VmfTransform composed;
    // Output-space bounds of what the instance drew (or would draw).
    std::array<float, 4> bounds{}; // x_min, y_min, x_max, y_max
    bool drew{};
};

struct VmfScene {
    std::vector<VmfSceneVertex> vertices;
    std::vector<VmfSceneBatch> batches;
    std::vector<VmfSceneInstance> instances;
    std::uint32_t masks_ignored{};
    std::uint32_t placeholder_fills{};
    std::uint32_t missing_glyphs{};
};

struct VmfSceneError {
    std::string detail;
};

class VmfStaticScene {
  public:
    // Borrows the three inputs; they must outlive the scene object.
    VmfStaticScene(const assets::VmfMovie& movie,
                   const assets::VmfDisplayData& display,
                   const assets::VmfVisuals& visuals);

    [[nodiscard]] std::expected<VmfScene, VmfSceneError>
    evaluate(const VmfSceneRequest& request) const;

    // Frame index of a label in a sprite (sprite index of movie.sprites()).
    [[nodiscard]] std::optional<std::uint16_t>
    label_frame(std::size_t sprite_index, std::string_view label) const;

  private:
    const assets::VmfMovie& movie_;
    const assets::VmfDisplayData& display_;
    const assets::VmfVisuals& visuals_;
};

} // namespace tdur::ui
