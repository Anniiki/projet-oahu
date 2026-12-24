#pragma once

// D3D9 state translation of our D3D9 device on D3D12.
// New platform code written for the project from the
// public Direct3D 9 and Direct3D 12 APIs; no game routine. Built and tested
// in Win32 (observation mod) and x64 (native client).
//
// Every mapping here is a new policy of this project. What a mapping cannot
// express is refused by name: the device then refuses the call instead of
// inventing an effect.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d12.h>
#include <d3d9.h>

#include "tdur/render/d3d12core/pso_key.hpp"
#include "tdur/render/d3d9sm2/sm2_hlsl.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tdur::render::d3d9dev {

// D3D9 surface format seen through D3D12.
struct FormatInfo {
    D3DFORMAT d3d9 = D3DFMT_UNKNOWN;
    DXGI_FORMAT resource = DXGI_FORMAT_UNKNOWN; // texture resource
    DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN;     // shader view
    DXGI_FORMAT target = DXGI_FORMAT_UNKNOWN;   // render target or depth view
    UINT mapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    std::uint32_t unit_bytes = 0; // bytes per pixel, or per 4x4 block
    bool block = false;           // BC1 to BC3
    bool depth = false;
    bool render_target = false; // usable as a colour target
};

// Formats of the plan's inventory and of 2D menus. Unknown, palettised,
// X1R5G5B5, A2R10G10B10 and the depth formats D3D9 samples as textures
// (INTZ, DF24...) are refused: nullopt.
[[nodiscard]] std::optional<FormatInfo> format_info(D3DFORMAT format);

// Row pitch and row count of one level as D3D9 lays it out in LockRect
// (a row of blocks for BC formats).
[[nodiscard]] std::uint32_t level_pitch(const FormatInfo& format,
                                        std::uint32_t width);
[[nodiscard]] std::uint32_t level_rows(const FormatInfo& format,
                                       std::uint32_t height);
[[nodiscard]] constexpr std::uint32_t level_extent(std::uint32_t size,
                                                   std::uint32_t level) {
    const std::uint32_t v = size >> level;
    return v == 0 ? 1U : v;
}
// Full mip chain length of D3D9 for Levels = 0.
[[nodiscard]] std::uint32_t full_mip_count(std::uint32_t width,
                                           std::uint32_t height);
// Byte offset of the rectangle of LockRect in the copy of one level of
// `width` x `height` (null rectangle: 0). D3D9 validates this rectangle:
// empty, negative or outside the level is refused, and so is a BC
// rectangle off the 4 x 4 grid unless it ends at the edge of the level
// (nullopt), instead of a pointer outside the copy.
[[nodiscard]] std::optional<std::size_t> lock_offset(const FormatInfo& format,
                                                     std::uint32_t width,
                                                     std::uint32_t height,
                                                     const RECT* rect);

// D3DDECLTYPE to an input-assembler format that gives the shader the same
// float4 as D3D9. UBYTE4, SHORT2, SHORT4 and UDEC3 (unnormalised floats in
// D3D9) and DEC3N (no signed ten-bit format in D3D12) have none: nullopt.
[[nodiscard]] std::optional<DXGI_FORMAT> vertex_format(BYTE decl_type);

// Types the device converts itself, one float4 per vertex, before the input
// assembler: UBYTE4, SHORT2, SHORT4, DEC3N. UDEC3 stays refused.
[[nodiscard]] bool converted_vertex_type(BYTE decl_type);
// One value of such a type (eight bytes for SHORT4, four for the others).
// DEC3N: (x, y, z) / 511 bounded at -1, w = 1.
[[nodiscard]] std::array<float, 4> convert_vertex_value(const std::byte* value,
                                                        BYTE decl_type);

// Vertex declaration of an FVF code (position, normal, colours, texture
// coordinates). Blend weights, point size and texture formats other than
// FLOAT1 to FLOAT4 are refused by name.
[[nodiscard]] std::expected<std::vector<D3DVERTEXELEMENT9>, std::string>
fvf_declaration(DWORD fvf);

// D3D9 vertex declaration to the input layout of the core.
[[nodiscard]] std::expected<std::vector<d3d12core::VertexElement>, std::string>
convert_declaration(std::span<const D3DVERTEXELEMENT9> elements);

// Inputs read by a vertex program (usage, index) missing from the layout are
// added on slot kMissingInputSlot, never bound: the input assembler reads
// zero, where D3D9 left the value undefined (new policy).
inline constexpr std::uint8_t kMissingInputSlot = 16;
void add_missing_inputs(
    std::vector<d3d12core::VertexElement>& elements,
    std::span<const std::pair<std::uint8_t, std::uint8_t>> program_inputs);

inline constexpr std::size_t kRenderStateCount = 256;

// D3D9 render states with the documented defaults of a new device.
struct RenderStates {
    std::array<DWORD, kRenderStateCount> values{};
    RenderStates();
    [[nodiscard]] DWORD operator[](D3DRENDERSTATETYPE state) const {
        return values[static_cast<std::size_t>(state)];
    }
    [[nodiscard]] float as_float(D3DRENDERSTATETYPE state) const;
};

// Targets bound when a draw is recorded.
struct TargetFormats {
    std::array<DXGI_FORMAT, 4> colour{DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN,
                                      DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN};
    std::uint32_t colour_count = 0;
    DXGI_FORMAT depth = DXGI_FORMAT_UNKNOWN;
    std::uint32_t depth_bits = 24; // for the D3D9 depth bias scale
    std::uint32_t samples = 1;
    // The first colour target is an X format (X8R8G8B8): D3D9 reads its
    // destination alpha as one (the resource layer stores it with a
    // fourth byte in memory).
    bool alpha_ignored = false;
};

// Fills the blend, rasteriser, depth and stencil fields and the target
// formats of the pipeline state. Refused by name: FILLMODE point, a blend
// factor D3D12 does not have. SRGBWRITEENABLE is carried by the target
// formats the device passes (sRGB views). Against an X target, the
// factors that read destination alpha read one (DESTALPHA as ONE,
// INVDESTALPHA as ZERO, SRCALPHASAT as ZERO).
[[nodiscard]] std::expected<void, std::string>
apply_render_states(const RenderStates& states, const TargetFormats& targets,
                    d3d12core::PipelineState& pipeline);

// SM2 cache variant selected for a draw by the new translation policy.
// the vertex program with user clip planes when CLIPPLANEENABLE is non zero,
// the pixel program with the alpha test when ALPHATESTENABLE is set.
[[nodiscard]] d3d12core::ProgramVariant
vertex_variant(const RenderStates& states);
[[nodiscard]] d3d12core::ProgramVariant
pixel_variant(const RenderStates& states);

// Root constant buffer b2 of the SM2 contract for a draw: half-pixel offset of
// the viewport, clip planes and mask, alpha test, fog of SM2 pixel programs.
[[nodiscard]] d3d9sm2::FixedState
fixed_state(const RenderStates& states, std::uint32_t viewport_width,
            std::uint32_t viewport_height,
            const std::array<std::array<float, 4>, 6>& clip_planes);

inline constexpr std::size_t kSamplerStateCount = 14;

// D3D9 sampler states of one stage, defaults of a new device.
struct SamplerStates {
    std::array<DWORD, kSamplerStateCount> values{};
    SamplerStates();
};

// D3D12 sampler of a stage. A filter of D3D9 without a D3D12 counterpart
// (pyramidal, gaussian) is treated as linear (declared new policy).
[[nodiscard]] D3D12_SAMPLER_DESC sampler_desc(const SamplerStates& states);

struct DrawShape {
    D3D_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    std::uint8_t topology_type = 0; // D3D12_PRIMITIVE_TOPOLOGY_TYPE
    std::uint32_t vertices = 0;     // vertices or indices consumed
    bool fan = false;               // emitted as a list of 3 * primitives
};
// Shape of a D3D9 draw; nullopt for a count of 0 or an unknown type.
[[nodiscard]] std::optional<DrawShape> draw_shape(D3DPRIMITIVETYPE type,
                                                  std::uint32_t primitives);
// Indices of a triangle fan of `primitives` triangles as a list.
void fan_indices(std::uint32_t primitives, std::uint16_t* out);

// Fixed-function draws. One form is drawn: a transformed or an
// untransformed position with a diffuse colour and one texture, stage 0
// modulating the texture by the diffuse colour, stage 1 off, no lighting,
// no fog, no clip plane. Any other state is refused by name.
using StageStates = std::array<std::array<DWORD, 33>, 8>;
struct FixedFunction {
    bool transformed = false; // D3DDECLUSAGE_POSITIONT
};
[[nodiscard]] std::expected<FixedFunction, std::string>
fixed_function(const RenderStates& states, const StageStates& stages,
               std::span<const D3DVERTEXELEMENT9> elements, bool textured);

// A vertex program without pixel program is drawn when the fixed pixel stage
// cannot show: no colour written on the only target, no alpha test. The game
// makes such stencil passes in its cockpits.
[[nodiscard]] bool depth_only(const RenderStates& states, bool one_target);

// Refusal of any other draw with one program only: which one, and the states
// that say what such a draw writes.
[[nodiscard]] std::string half_program(bool vertex, const RenderStates& states,
                                       DWORD fvf);

// Constants of the fixed vertex programs (register b0).
struct FixedVertexConstants {
    // World * view * projection, in rows (D3D9 row vectors).
    std::array<std::array<float, 4>, 4> transform{};
    std::array<float, 4> viewport{}; // x, y, 2 / width, 2 / height
    std::array<float, 4> depth{};    // MinZ, 1 / (MaxZ - MinZ), unused
};
static_assert(sizeof(FixedVertexConstants) == 96);
[[nodiscard]] FixedVertexConstants
fixed_vertex_constants(const D3DMATRIX& world, const D3DMATRIX& view,
                       const D3DMATRIX& projection,
                       const D3DVIEWPORT9& viewport);

// HLSL of the fixed programs: vsTransformed, vsPosition, psModulate
// (D3D9_ALPHA_TEST 0 or 1). Same fixed state (b2) as the translated ones.
extern const char kFixedFunctionHlsl[];

} // namespace tdur::render::d3d9dev
