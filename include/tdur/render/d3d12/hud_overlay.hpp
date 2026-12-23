// Native D3D12 2D overlay of the native client: alpha-blended,
// textured or plain triangles in pixel coordinates, recorded after the 3D
// scene through MeshViewer's overlay hook. New platform code, not a
// reconstructed game routine. See docs/evidence/hud_overlay.md.

#pragma once

#include "tdur/render/d3d12/mesh_viewer.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

namespace tdur::render::d3d12 {

struct HudVertex {
    float x{}; // pixels, origin top-left, y down
    float y{};
    float u{};
    float v{};
    std::array<float, 4> multiply{1, 1, 1, 1};
    std::array<float, 4> add{0, 0, 0, 0};
};

// Tight RGBA8 rows (straight alpha), one level.
struct HudImage {
    uint32_t width{};
    uint32_t height{};
    std::span<const std::byte> pixels;
};

struct HudDraw {
    uint32_t first_vertex{};
    uint32_t vertex_count{}; // multiple of 3
    std::optional<uint32_t> texture;
    bool clamp{true};
    bool point{};
    // Coverage taken from the texel's red channel, colour white (fonts).
    bool luminance_alpha{};
};

// colour = saturate(texel * multiply + add), texel = 1 without a texture,
// texel = (1, 1, 1, red) for a luminance_alpha draw;
// blended as straight alpha (SRC_ALPHA, INV_SRC_ALPHA), no depth test.
class HudOverlay final : public MeshOverlay {
  public:
    static constexpr uint32_t MaxVertices = 131'072;
    static constexpr uint32_t MaxDraws = 16'384;
    static constexpr uint32_t MaxTextures = 64;

    explicit HudOverlay(NativeDevice& device);
    ~HudOverlay() override;
    HudOverlay(const HudOverlay&) = delete;
    HudOverlay& operator=(const HudOverlay&) = delete;

    // Synchronous upload; replaces the collection. Needs an idle device.
    void upload_textures(std::span<const HudImage> images);
    // Copies the frame's geometry; recorded by the next present/readback.
    void set_frame(std::span<const HudVertex> vertices,
                   std::span<const HudDraw> draws);
    void record(ID3D12GraphicsCommandList* commands, uint32_t width,
                uint32_t height) override;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace tdur::render::d3d12
