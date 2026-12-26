// Logic trial of D3D9 state translation on our D3D12 device.
// No device or game required. Formats, declarations, render states,
// variants of the SM2 cache, fixed state, samplers and draw shapes, against
// the public Direct3D 9 and Direct3D 12 definitions.

#include "tdur/render/d3d9dev/d3d9_scene.hpp"
#include "tdur/render/d3d9dev/d3d9_state.hpp"

#include "tdur/render/gamma_ramp.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace dev = tdur::render::d3d9dev;
namespace core = tdur::render::d3d12core;

int failures = 0;
int checks = 0;

void check(bool passed, std::string_view what) {
    ++checks;
    if (!passed) {
        ++failures;
        std::printf("FAIL %.*s\n", static_cast<int>(what.size()), what.data());
    }
}

void formats() {
    const auto argb = dev::format_info(D3DFMT_A8R8G8B8);
    check(argb && argb->resource == DXGI_FORMAT_B8G8R8A8_UNORM &&
              argb->render_target && argb->unit_bytes == 4,
          "A8R8G8B8 -> B8G8R8A8, render target, 4 bytes");
    const auto xrgb = dev::format_info(D3DFMT_X8R8G8B8);
    check(xrgb && xrgb->resource == DXGI_FORMAT_B8G8R8X8_UNORM,
          "X8R8G8B8 -> B8G8R8X8");
    const auto l8 = dev::format_info(D3DFMT_L8);
    check(l8 && l8->resource == DXGI_FORMAT_R8_UNORM && !l8->render_target &&
              l8->mapping ==
                  D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
                      0, 0, 0, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1),
          "L8 -> R8 read as (r, r, r, 1)");
    const auto dxt1 = dev::format_info(D3DFMT_DXT1);
    check(dxt1 && dxt1->block && dxt1->resource == DXGI_FORMAT_BC1_UNORM,
          "DXT1 -> BC1");
    check(dxt1 && dev::level_pitch(*dxt1, 64) == 128 &&
              dev::level_rows(*dxt1, 64) == 16 &&
              dev::level_pitch(*dxt1, 2) == 8 && dev::level_rows(*dxt1, 1) == 1,
          "BC1 level pitch and rows (4 x 4 blocks, 8 bytes)");
    const auto dxt5 = dev::format_info(D3DFMT_DXT5);
    check(dxt5 && dxt5->resource == DXGI_FORMAT_BC3_UNORM &&
              dev::level_pitch(*dxt5, 16) == 64,
          "DXT5 -> BC3, 16 bytes per block");
    const auto fp16 = dev::format_info(D3DFMT_A16B16G16R16F);
    check(fp16 && fp16->resource == DXGI_FORMAT_R16G16B16A16_FLOAT &&
              fp16->render_target && fp16->unit_bytes == 8,
          "A16B16G16R16F -> R16G16B16A16_FLOAT, render target");
    const auto d24 = dev::format_info(D3DFMT_D24S8);
    check(d24 && d24->depth && d24->target == DXGI_FORMAT_D24_UNORM_S8_UINT &&
              d24->resource == DXGI_FORMAT_R24G8_TYPELESS,
          "D24S8 -> D24_UNORM_S8_UINT on typeless resource");
    check(!dev::format_info(D3DFMT_P8) && !dev::format_info(D3DFMT_R8G8B8) &&
              !dev::format_info(
                  static_cast<D3DFORMAT>(MAKEFOURCC('I', 'N', 'T', 'Z'))),
          "P8, R8G8B8 and INTZ rejected");
    check(dev::full_mip_count(256, 64) == 9 && dev::full_mip_count(1, 1) == 1,
          "full mip chain");
    check(dev::level_extent(5, 1) == 2 && dev::level_extent(5, 4) == 1,
          "mip level dimensions");
}

// The one fixed-function form drawn, and its refusals.
void fixed_function() {
    const auto glyph =
        dev::fvf_declaration(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    const auto flat =
        dev::fvf_declaration(D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    const auto bare = dev::fvf_declaration(D3DFVF_XYZRHW | D3DFVF_TEX1);
    dev::RenderStates states;
    states.values[D3DRS_LIGHTING] = FALSE;
    dev::StageStates stages{};
    stages[0][D3DTSS_COLOROP] = stages[0][D3DTSS_ALPHAOP] = D3DTOP_MODULATE;
    stages[0][D3DTSS_COLORARG1] = stages[0][D3DTSS_ALPHAARG1] = D3DTA_TEXTURE;
    stages[0][D3DTSS_COLORARG2] = stages[0][D3DTSS_ALPHAARG2] = D3DTA_DIFFUSE;
    stages[1][D3DTSS_COLOROP] = D3DTOP_DISABLE;
    if (!glyph || !flat || !bare) {
        check(false, "fixed-function declarations");
        return;
    }
    const auto screen = dev::fixed_function(states, stages, *glyph, true);
    const auto world = dev::fixed_function(states, stages, *flat, true);
    check(screen && screen->transformed && world && !world->transformed,
          "fixed function: modulated texture, vertices transformed or not");
    const auto refused = [&](const dev::RenderStates& s,
                             const dev::StageStates& t,
                             std::span<const D3DVERTEXELEMENT9> e,
                             bool textured, std::string_view name) {
        const auto got = dev::fixed_function(s, t, e, textured);
        return !got && got.error().starts_with(name);
    };
    auto lit = states;
    lit.values[D3DRS_LIGHTING] = TRUE;
    auto fog = states;
    fog.values[D3DRS_FOGENABLE] = TRUE;
    auto clipped = states;
    clipped.values[D3DRS_CLIPPLANEENABLE] = 1;
    auto added = stages;
    added[0][D3DTSS_COLOROP] = D3DTOP_ADD;
    auto second = stages;
    second[1][D3DTSS_COLOROP] = D3DTOP_MODULATE;
    auto stored = stages;
    stored[0][D3DTSS_RESULTARG] = D3DTA_TEMP;
    auto shiny = states;
    shiny.values[D3DRS_SPECULARENABLE] = TRUE;
    std::vector<D3DVERTEXELEMENT9> two_colors(glyph->begin(), glyph->end());
    two_colors.insert(two_colors.begin(),
                      {0, 28, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT,
                       D3DDECLUSAGE_COLOR, 1});
    check(refused(states, stored, *glyph, true, "fixed-function stages") &&
              refused(shiny, stages, two_colors, true,
                      "fixed-function specular") &&
              dev::fixed_function(shiny, stages, *glyph, true).has_value(),
          "result outside the current register and specular colour refused");
    check(refused(lit, stages, *flat, true, "fixed-function lighting") &&
              refused(fog, stages, *glyph, true, "fixed-function fog") &&
              refused(clipped, stages, *flat, true,
                      "fixed-function clip planes") &&
              refused(states, added, *glyph, true, "fixed-function stages") &&
              refused(states, second, *glyph, true, "fixed-function stages") &&
              refused(states, stages, *glyph, false, "fixed-function stages") &&
              refused(states, stages, *bare, true, "fixed-function vertex"),
          "fixed function: any other state refused by its name");
    check(dev::fixed_function(lit, stages, *glyph, true).has_value(),
          "lighting without effect on transformed vertices");
    D3DMATRIX world_matrix{};
    world_matrix._11 = 2;
    world_matrix._22 = world_matrix._33 = world_matrix._44 = 1;
    world_matrix._41 = 3;
    D3DMATRIX scale{};
    scale._11 = scale._22 = scale._33 = 10;
    scale._44 = 1;
    const D3DVIEWPORT9 viewport{8, 4, 200, 100, 0.25F, 0.75F};
    const auto c =
        dev::fixed_vertex_constants(world_matrix, scale, scale, viewport);
    check(c.transform[0][0] == 200 && c.transform[3][0] == 300 &&
              c.transform[3][3] == 1 &&
              c.viewport == std::array<float, 4>{8, 4, 0.01F, 0.02F} &&
              c.depth == std::array<float, 4>{0.25F, 2, 0, 0},
          "constants: world, view, projection in rows; viewport");
    auto mask = states;
    mask.values[D3DRS_COLORWRITEENABLE] = 0;
    auto tested = mask;
    tested.values[D3DRS_ALPHATESTENABLE] = TRUE;
    tested.values[D3DRS_ALPHAFUNC] = D3DCMP_GREATER;
    check(dev::depth_only(mask, true) && !dev::depth_only(mask, false) &&
              !dev::depth_only(states, true) && !dev::depth_only(tested, true),
          "mask pass: no colour, one target, no alpha test");
    check(dev::half_program(true, states, 0)
              .starts_with("vertex program only fvf=0 write=f"),
          "draw with a single program: refusal described");
}

void declarations() {
    check(dev::vertex_format(D3DDECLTYPE_D3DCOLOR) ==
              DXGI_FORMAT_B8G8R8A8_UNORM,
          "D3DCOLOR -> B8G8R8A8 (D3D9 BGRA order)");
    check(!dev::vertex_format(D3DDECLTYPE_UBYTE4) &&
              !dev::vertex_format(D3DDECLTYPE_SHORT2),
          "UBYTE4 and SHORT2 rejected (unnormalized floats in D3D9)");
    // DEC3N, normals of the game: x = 511, y = -511, z = 0, then the bounds.
    const auto dec3n = [](int x, int y, int z, std::uint32_t top) {
        const std::uint32_t v =
            (static_cast<std::uint32_t>(x) & 1023U) |
            ((static_cast<std::uint32_t>(y) & 1023U) << 10) |
            ((static_cast<std::uint32_t>(z) & 1023U) << 20) | (top << 30);
        std::array<std::byte, 4> bytes{};
        std::memcpy(bytes.data(), &v, sizeof(v));
        return dev::convert_vertex_value(bytes.data(), D3DDECLTYPE_DEC3N);
    };
    check(dec3n(511, -511, 0, 0) == std::array<float, 4>{1, -1, 0, 1} &&
              dec3n(0, 0, -512, 3) == std::array<float, 4>{0, 0, -1, 1} &&
              dec3n(73, -1, 256, 2) == std::array<float, 4>{73.0F / 511.0F,
                                                            -1.0F / 511.0F,
                                                            256.0F / 511.0F, 1},
          "DEC3N: ten signed bits over 511, w = 1");
    check(dev::converted_vertex_type(D3DDECLTYPE_DEC3N) &&
              dev::converted_vertex_type(D3DDECLTYPE_UBYTE4) &&
              !dev::converted_vertex_type(D3DDECLTYPE_UDEC3) &&
              !dev::converted_vertex_type(D3DDECLTYPE_FLOAT3),
          "types converted by the device");
    const D3DVERTEXELEMENT9 world[] = {
        {0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION,
         0},
        {1, 0, D3DDECLTYPE_DEC3N, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL,
         0},
        D3DDECL_END()};
    const auto world_layout = dev::convert_declaration(world);
    check(world_layout && world_layout->size() == 2 &&
              (*world_layout)[1].format == DXGI_FORMAT_R32G32B32A32_FLOAT,
          "scenery declaration with DEC3N normals accepted");
    const auto fvf =
        dev::fvf_declaration(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    check(fvf && fvf->size() == 4 &&
              (*fvf)[0].Usage == D3DDECLUSAGE_POSITIONT &&
              (*fvf)[1].Offset == 16 && (*fvf)[1].Usage == D3DDECLUSAGE_COLOR &&
              (*fvf)[2].Offset == 20 && (*fvf)[2].Type == D3DDECLTYPE_FLOAT2 &&
              (*fvf)[3].Stream == 0xff,
          "FVF XYZRHW | DIFFUSE | TEX1 to declaration");
    check(!dev::fvf_declaration(D3DFVF_XYZB1), "blend weight FVF rejected");
    const D3DVERTEXELEMENT9 elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION,
         0},
        {1, 4, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD,
         1},
        D3DDECL_END()};
    const auto converted = dev::convert_declaration(elements);
    check(converted && converted->size() == 2 && (*converted)[1].stream == 1 &&
              (*converted)[1].offset == 4 && (*converted)[1].usage_index == 1 &&
              (*converted)[1].format == DXGI_FORMAT_R32G32_FLOAT,
          "two-stream declaration converted");
    const D3DVERTEXELEMENT9 bad[] = {
        {0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_UV, D3DDECLUSAGE_POSITION, 0},
        D3DDECL_END()};
    check(!dev::convert_declaration(bad), "UV method rejected");
    auto layout = *converted;
    constexpr auto kPosition = static_cast<std::uint8_t>(D3DDECLUSAGE_POSITION);
    constexpr auto kColour = static_cast<std::uint8_t>(D3DDECLUSAGE_COLOR);
    constexpr std::uint8_t kFirst = 0;
    const std::pair<std::uint8_t, std::uint8_t> inputs[] = {{kPosition, kFirst},
                                                            {kColour, kFirst}};
    dev::add_missing_inputs(layout, inputs);
    check(layout.size() == 3 && layout[2].usage == D3DDECLUSAGE_COLOR &&
              layout[2].stream == dev::kMissingInputSlot,
          "missing input added in the never-bound slot");
}

void render_states() {
    dev::RenderStates s;
    check(s[D3DRS_CULLMODE] == D3DCULL_CCW &&
              s[D3DRS_ZFUNC] == D3DCMP_LESSEQUAL &&
              s[D3DRS_COLORWRITEENABLE] == 0x0f &&
              s.as_float(D3DRS_FOGEND) == 1.0F,
          "D3D9 defaults");
    dev::TargetFormats t;
    t.colour[0] = DXGI_FORMAT_B8G8R8A8_UNORM;
    t.colour_count = 1;
    t.depth = DXGI_FORMAT_D24_UNORM_S8_UINT;
    core::PipelineState p;
    check(dev::apply_render_states(s, t, p).has_value() &&
              p.cull_mode == D3D12_CULL_MODE_BACK && p.front_ccw == 0 &&
              p.depth_enable == 1 && p.depth_write == 1 &&
              p.depth_func == D3D12_COMPARISON_FUNC_LESS_EQUAL &&
              p.blend_enable == 0 && p.render_target_count == 1 &&
              p.render_target_formats[0] == DXGI_FORMAT_B8G8R8A8_UNORM &&
              p.depth_format == DXGI_FORMAT_D24_UNORM_S8_UINT,
          "default state: back faces culled, LESSEQUAL depth");
    s.values[D3DRS_CULLMODE] = D3DCULL_CW;
    s.values[D3DRS_ALPHABLENDENABLE] = TRUE;
    s.values[D3DRS_SRCBLEND] = D3DBLEND_SRCALPHA;
    s.values[D3DRS_DESTBLEND] = D3DBLEND_INVSRCALPHA;
    s.values[D3DRS_ZWRITEENABLE] = FALSE;
    check(dev::apply_render_states(s, t, p).has_value() &&
              p.cull_mode == D3D12_CULL_MODE_FRONT && p.blend_enable == 1 &&
              p.src_blend == D3D12_BLEND_SRC_ALPHA &&
              p.dest_blend == D3D12_BLEND_INV_SRC_ALPHA &&
              p.src_blend_alpha == D3D12_BLEND_SRC_ALPHA && p.depth_write == 0,
          "CULL_CW culls clockwise faces, alpha blending");
    s.values[D3DRS_SRCBLEND] = D3DBLEND_SRCCOLOR;
    s.values[D3DRS_DESTBLEND] = D3DBLEND_INVDESTCOLOR;
    check(dev::apply_render_states(s, t, p).has_value() &&
              p.src_blend == D3D12_BLEND_SRC_COLOR &&
              p.src_blend_alpha == D3D12_BLEND_SRC_ALPHA &&
              p.dest_blend_alpha == D3D12_BLEND_INV_DEST_ALPHA,
          "color factors mapped to alpha for the alpha channel");
    s.values[D3DRS_SRCBLEND] = D3DBLEND_BOTHSRCALPHA;
    check(dev::apply_render_states(s, t, p).has_value() &&
              p.src_blend == D3D12_BLEND_SRC_ALPHA &&
              p.dest_blend == D3D12_BLEND_INV_SRC_ALPHA,
          "BOTHSRCALPHA expanded");
    s.values[D3DRS_DEPTHBIAS] = std::bit_cast<DWORD>(-1.0F / 16777216.0F);
    check(dev::apply_render_states(s, t, p).has_value() && p.depth_bias == -1,
          "D3D9 depth bias in D24 units");
    s.values[D3DRS_STENCILENABLE] = TRUE;
    s.values[D3DRS_STENCILPASS] = D3DSTENCILOP_REPLACE;
    s.values[D3DRS_TWOSIDEDSTENCILMODE] = TRUE;
    s.values[D3DRS_CCW_STENCILPASS] = D3DSTENCILOP_INCR;
    check(dev::apply_render_states(s, t, p).has_value() &&
              p.stencil_enable == 1 &&
              p.stencil_front[2] == D3D12_STENCIL_OP_REPLACE &&
              p.stencil_back[2] == D3D12_STENCIL_OP_INCR,
          "two-sided stencil");
    dev::TargetFormats none = t;
    none.depth = DXGI_FORMAT_UNKNOWN;
    check(dev::apply_render_states(s, none, p).has_value() &&
              p.depth_enable == 0 && p.stencil_enable == 0 &&
              p.depth_format == 0,
          "no depth surface bound, no depth or stencil test");
    s.values[D3DRS_FILLMODE] = D3DFILL_POINT;
    check(!dev::apply_render_states(s, t, p), "point FILLMODE rejected");
    s.values[D3DRS_FILLMODE] = D3DFILL_SOLID;
    // SRGBWRITEENABLE is carried by the sRGB target format the
    // device passes; the state itself no longer refuses the draw.
    s.values[D3DRS_SRGBWRITEENABLE] = TRUE;
    dev::TargetFormats srgb = t;
    srgb.colour[0] = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    check(dev::apply_render_states(s, srgb, p).has_value() &&
              p.render_target_formats[0] == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
          "SRGBWRITEENABLE uses the sRGB target format in the pipeline");
    s.values[D3DRS_SRGBWRITEENABLE] = FALSE;
    // Against an X target, destination alpha reads one.
    s.values[D3DRS_STENCILENABLE] = FALSE;
    s.values[D3DRS_SRCBLEND] = D3DBLEND_DESTALPHA;
    s.values[D3DRS_DESTBLEND] = D3DBLEND_INVDESTALPHA;
    dev::TargetFormats x = t;
    x.alpha_ignored = true;
    check(dev::apply_render_states(s, x, p).has_value() &&
              p.src_blend == D3D12_BLEND_ONE &&
              p.dest_blend == D3D12_BLEND_ZERO &&
              p.src_blend_alpha == D3D12_BLEND_ONE &&
              p.dest_blend_alpha == D3D12_BLEND_ZERO,
          "X target: DESTALPHA reads 1, INVDESTALPHA reads 0");
    check(dev::apply_render_states(s, t, p).has_value() &&
              p.src_blend == D3D12_BLEND_DEST_ALPHA &&
              p.dest_blend == D3D12_BLEND_INV_DEST_ALPHA,
          "A target: DESTALPHA unchanged");
    s.values[D3DRS_SRCBLEND] = D3DBLEND_SRCALPHASAT;
    s.values[D3DRS_DESTBLEND] = D3DBLEND_ONE;
    check(dev::apply_render_states(s, x, p).has_value() &&
              p.src_blend == D3D12_BLEND_ZERO,
          "X target: SRCALPHASAT (min(As, 1 - Ad)) reads 0");
}

// How a StretchRect is carried out, the coordinates of a drawn
// one, the census of blocks of frames.
void scene_logic() {
    check(dev::stretch_filter(D3DTEXF_NONE) == dev::StretchFilter::point &&
              dev::stretch_filter(D3DTEXF_POINT) == dev::StretchFilter::point &&
              dev::stretch_filter(D3DTEXF_LINEAR) ==
                  dev::StretchFilter::linear &&
              !dev::stretch_filter(D3DTEXF_ANISOTROPIC) &&
              !dev::stretch_filter(D3DTEXF_GAUSSIANQUAD),
          "StretchRect filters: NONE and POINT use nearest, LINEAR "
          "uses bilinear, others rejected");
    check(dev::stretch_rect_valid({0, 0, 640, 360}, 640, 360) &&
              !dev::stretch_rect_valid({0, 0, 641, 360}, 640, 360) &&
              !dev::stretch_rect_valid({10, 10, 10, 20}, 640, 360) &&
              !dev::stretch_rect_valid({-1, 0, 10, 10}, 640, 360),
          "StretchRect rectangles nonempty and inside the surface");
    dev::StretchCase c;
    c.same_extent = true;
    c.whole = true;
    c.same_resource_format = true;
    c.same_target_format = true;
    check(dev::stretch_path(c) == dev::StretchPath::copy,
          "same size and format: copy");
    c.source_samples = 4;
    check(dev::stretch_path(c) == dev::StretchPath::resolve,
          "4x source, whole surfaces of equal size: resolve");
    c.whole = false;
    check(dev::stretch_path(c) == dev::StretchPath::resolve_draw,
          "partial 4x source: resolve then draw");
    c.whole = true;
    c.same_extent = false;
    check(dev::stretch_path(c) == dev::StretchPath::resolve_draw,
          "downscaled 4x source: resolve then draw");
    c.source_samples = 1;
    check(dev::stretch_path(c) == dev::StretchPath::draw, "downscale: draw");
    c.same_extent = true;
    c.same_resource_format = false;
    check(dev::stretch_path(c) == dev::StretchPath::draw,
          "format conversion: draw");
    c.dest_samples = 4;
    check(dev::stretch_path(c) == dev::StretchPath::draw, "4x colour draw");
    c.source_samples = 4;
    c.same_resource_format = true;
    check(dev::stretch_path(c) == dev::StretchPath::copy,
          "whole 4x to 4x in the same format: copy");
    c.dest_depth = true;
    check(dev::stretch_path(c) == dev::StretchPath::refuse_depth,
          "depth rejected");
    c.source_depth = true;
    check(dev::stretch_path(c) == dev::StretchPath::copy, "whole depth copy");
    c.whole = false;
    check(dev::stretch_path(c) == dev::StretchPath::refuse_depth,
          "partial depth");
    const auto k = dev::blit_constants({160, 90, 480, 270}, 640, 360);
    check(k.u0 == 0.25F && k.v0 == 0.25F && k.du == 0.5F && k.dv == 0.5F,
          "draw constants: normalized source corner and size");
    std::vector<double> v{5.0, 1.0, 4.0, 2.0, 3.0};
    check(dev::percentile(v, 0.5) == 3.0 && dev::percentile(v, 0.95) == 5.0 &&
              dev::percentile(v, 0.0) == 1.0,
          "nearest-rank percentile");
    std::vector<double> none;
    check(dev::percentile(none, 0.5) == 0.0, "empty list percentile");
    dev::CensusBlock block;
    block.add_frame(-1.0, 10, true);
    for (std::uint32_t i = 1; i < dev::kCensusFrames; ++i) {
        block.add_frame(6250.0 + static_cast<double>(i % 3), 100 + i % 2,
                        i < 128);
    }
    block.add_gpu(3000.0);
    block.add_gpu(4000.0);
    check(block.full(), "block full at 256 frames");
    dev::FrameCounters d;
    d.refusals = 0;
    d.pipelines = 7;
    const auto line = block.take_line(3, d, 2048, 300);
    dev::WaitCensus waits;
    waits.add(-1, {});
    for (int i = 0; i < 253; ++i)
        waits.add(6600, {.cap = 2000});
    waits.add(12300, {.cap = 100,
                      .dxgi = 1100,
                      .latency = 5100,
                      .capture = 500,
                      .resource = 400,
                      .pipeline = 20});
    waits.add(14000, {.resource = 7000});
    waits.add(20000, {.pipeline = 8000});
    check(waits.take(7) ==
              "block=7 intervals=256 p99_us=12300 cap_us=100 dxgi_us=1100 "
              "latency_us=5100 work_us=6000 capture_us=500 resource_us=400 "
              "pipeline_us=20 begin_us=0 flush_us=0",
          "p99 selects one whole interval, preserving its own waits");
    check(waits.take(8).empty(), "interval samples cleared");
    dev::CensusBlock methods;
    for (int i = 1; i <= 100; ++i)
        methods.add_frame(100, 0, true, double(i));
    check(methods.take_line(0, d, 0, 0).find("dev_p50_us=50 dev_p95_us=95") !=
              std::string::npos,
          "method percentiles");
    methods.add_frame(2, 0, false, 3);
    check(methods.take_line(1, d, 0, 0).find("dev_p50_us=3 dev_p95_us=3") !=
              std::string::npos,
          "method block reset");
    // Not measured: no method sample. The wait is taken out of the work.
    methods.add_frame(12500, 0, false, -1.0, 6000);
    check(methods.take_line(2, d, 0, 0)
                  .find("dev_p50_us=0 dev_p95_us=0 present_p50_us=6000 "
                        "present_p99_us=6000 work_p50_us=6500 "
                        "work_p99_us=6500") != std::string::npos,
          "presentation apart from the work");
    check(line.find("block=3 frames=256 intervals=255 span_us=1594005 "
                    "fg_pct=50 ") == 0 &&
              line.find(" iv_p50_us=6251 ") != std::string::npos &&
              line.find(" draws_p50=100 ") != std::string::npos &&
              line.find(" gpu_frames=2 gpu_p50_us=3000 ") !=
                  std::string::npos &&
              line.find(" pipelines=7 ") != std::string::npos &&
              line.find(" mapped_kib=2048 video_mib=300") != std::string::npos,
          "census line contains block fields");
    check(block.frames() == 0 && !block.full(), "block reset after output");
}

void variants_and_fixed_state() {
    dev::RenderStates s;
    check(dev::vertex_variant(s) == core::ProgramVariant::base &&
              dev::pixel_variant(s) == core::ProgramVariant::base,
          "base variants by default");
    s.values[D3DRS_ALPHATESTENABLE] = TRUE;
    check(dev::pixel_variant(s) == core::ProgramVariant::base,
          "ALPHATESTENABLE with ALPHAFUNC ALWAYS: base variant");
    s.values[D3DRS_ALPHAFUNC] = D3DCMP_GREATER;
    s.values[D3DRS_ALPHAREF] = 0x180;
    check(dev::pixel_variant(s) == core::ProgramVariant::alpha,
          "ALPHATESTENABLE and GREATER: .alpha variant");
    s.values[D3DRS_CLIPPLANEENABLE] = 0x41; // bit 6 lies outside the six planes
    check(dev::vertex_variant(s) == core::ProgramVariant::clip,
          "CLIPPLANEENABLE: .clip variant");
    std::array<std::array<float, 4>, 6> planes{};
    planes[0] = {1.0F, 0.0F, 0.0F, -0.25F};
    s.values[D3DRS_FOGENABLE] = TRUE;
    s.values[D3DRS_FOGTABLEMODE] = D3DFOG_LINEAR;
    s.values[D3DRS_FOGSTART] = std::bit_cast<DWORD>(0.25F);
    s.values[D3DRS_FOGEND] = std::bit_cast<DWORD>(0.75F);
    s.values[D3DRS_FOGCOLOR] = 0x80ff4000U;
    const auto f = dev::fixed_state(s, 640, 480, planes);
    check(f.half_pixel[0] == 1.0F / 640.0F && f.half_pixel[1] == -1.0F / 480.0F,
          "measured half-pixel offset (+1 / width, -1 / height)");
    check(f.clip_mask == 1 && f.clip_planes[0][3] == -0.25F,
          "clip mask limited to six planes");
    check(f.alpha_func == D3DCMP_GREATER && f.alpha_ref == 128.0F,
          "alpha test: function and 8-bit reference");
    check(f.fog_mode == 2 && f.fog_params[3] == 2.0F &&
              f.fog_color[0] == 1.0F &&
              std::fabs(f.fog_color[3] - 128.0F / 255.0F) < 1e-6F,
          "linear table fog");
    s.values[D3DRS_ALPHATESTENABLE] = FALSE;
    check(dev::fixed_state(s, 1, 1, planes).alpha_func == 0,
          "alpha test disabled: function 0");
}

void samplers_and_shapes() {
    dev::SamplerStates s;
    auto d = dev::sampler_desc(s);
    check(d.Filter == D3D12_FILTER_MIN_MAG_MIP_POINT && d.MaxLOD == 0.0F &&
              d.AddressU == D3D12_TEXTURE_ADDRESS_MODE_WRAP,
          "default sampler: point, no mipmaps");
    s.values[D3DSAMP_MINFILTER] = D3DTEXF_LINEAR;
    s.values[D3DSAMP_MAGFILTER] = D3DTEXF_LINEAR;
    s.values[D3DSAMP_MIPFILTER] = D3DTEXF_LINEAR;
    s.values[D3DSAMP_ADDRESSU] = D3DTADDRESS_CLAMP;
    s.values[D3DSAMP_MAXMIPLEVEL] = 2;
    s.values[D3DSAMP_BORDERCOLOR] = 0xff0000ffU;
    d = dev::sampler_desc(s);
    check(d.Filter == D3D12_FILTER_MIN_MAG_MIP_LINEAR && d.MinLOD == 2.0F &&
              d.MaxLOD > 1000.0F &&
              d.AddressU == D3D12_TEXTURE_ADDRESS_MODE_CLAMP &&
              d.BorderColor[2] == 1.0F && d.BorderColor[3] == 1.0F,
          "linear, MAXMIPLEVEL as MinLOD, ARGB border");
    s.values[D3DSAMP_MINFILTER] = D3DTEXF_ANISOTROPIC;
    s.values[D3DSAMP_MAXANISOTROPY] = 99;
    d = dev::sampler_desc(s);
    check(d.Filter == D3D12_FILTER_ANISOTROPIC && d.MaxAnisotropy == 16,
          "anisotropy capped at 16");
    const auto strip = dev::draw_shape(D3DPT_TRIANGLESTRIP, 4);
    check(strip && strip->vertices == 6 &&
              strip->topology == D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP,
          "strip of 4 triangles: 6 vertices");
    const auto fan = dev::draw_shape(D3DPT_TRIANGLEFAN, 2);
    check(fan && fan->fan && fan->vertices == 4 &&
              fan->topology == D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
          "fan emitted as a list");
    std::uint16_t idx[6]{};
    dev::fan_indices(2, idx);
    check(idx[0] == 0 && idx[1] == 1 && idx[2] == 2 && idx[3] == 0 &&
              idx[4] == 2 && idx[5] == 3,
          "fan indices in D3D9 order");
    check(!dev::draw_shape(D3DPT_TRIANGLELIST, 0) &&
              !dev::draw_shape(static_cast<D3DPRIMITIVETYPE>(9), 1),
          "empty draw or unknown type rejected");
}

// Rectangle of LockRect: offsets of D3D9, refusals instead of a pointer
// outside the copy of the level.
void lock_rectangles() {
    const auto argb = dev::format_info(D3DFMT_A8R8G8B8);
    const auto dxt1 = dev::format_info(D3DFMT_DXT1);
    if (!argb || !dxt1) {
        check(false, "lock formats");
        return;
    }
    check(dev::lock_offset(*argb, 64, 32, nullptr) == std::size_t{0},
          "lock without rectangle: zero offset");
    const RECT inside{8, 2, 16, 4};
    check(dev::lock_offset(*argb, 64, 32, &inside) ==
              std::size_t{2 * 256 + 8 * 4},
          "A8R8G8B8 lock: row 2, column 8");
    const RECT whole{0, 0, 64, 32};
    check(dev::lock_offset(*argb, 64, 32, &whole) == std::size_t{0},
          "full level lock");
    const RECT negative{-1, 0, 4, 4};
    const RECT beyond{60, 0, 65, 4};
    const RECT below{0, 30, 4, 33};
    const RECT empty{4, 4, 4, 8};
    const RECT inverted{8, 4, 4, 8};
    check(!dev::lock_offset(*argb, 64, 32, &negative) &&
              !dev::lock_offset(*argb, 64, 32, &beyond) &&
              !dev::lock_offset(*argb, 64, 32, &below) &&
              !dev::lock_offset(*argb, 64, 32, &empty) &&
              !dev::lock_offset(*argb, 64, 32, &inverted),
          "negative, out-of-bounds, empty or reversed lock rejected");
    const RECT block{4, 8, 12, 16};
    check(dev::lock_offset(*dxt1, 32, 32, &block) ==
              std::size_t{2 * 64 + 1 * 8},
          "aligned BC1 lock: block row 2, block 1");
    const RECT off_grid{2, 0, 8, 4};
    check(!dev::lock_offset(*dxt1, 32, 32, &off_grid),
          "misaligned BC1 lock rejected");
    const RECT edge{0, 0, 2, 2};
    check(dev::lock_offset(*dxt1, 2, 2, &edge) == std::size_t{0},
          "BC1 lock to the edge of a small level");
}

} // namespace

// The game's ramps, seen in its journal, and those that are not a curve.
void gamma_logic() {
    using Ramp = std::array<std::uint16_t, 256>;
    const auto curve = [](double e) {
        Ramp r{};
        for (std::size_t i = 0; i < r.size(); ++i)
            r[i] = static_cast<std::uint16_t>(
                65535.0 * std::pow(static_cast<double>(i) / 255.0, e));
        return r;
    };
    const auto of = [](const Ramp& r) {
        return tdur::render::gamma_ramp_exponent(r, r, r);
    };
    const auto game = curve(1.0 / 1.3);
    const auto found = of(game);
    check(game[128] == 38567 && found && std::abs(*found - 1.0 / 1.3) < 0.001,
          "ramp of the game: exponent 1/1.3 at the default setting");
    const auto dark = of(curve(5.0 / 3.0));
    check(dark && std::abs(*dark - 5.0 / 3.0) < 0.001,
          "dark ramp: its exponent");
    Ramp shifted{};
    for (std::size_t i = 0; i < shifted.size(); ++i)
        shifted[i] = static_cast<std::uint16_t>(i << 8);
    check(of(curve(1.0)) == 1.0F && of(shifted) == 1.0F,
          "neutral ramps: exponent exactly 1");
    auto broken = game;
    broken[40] = 0;
    check(!of(broken) && !of(Ramp{}) &&
              !tdur::render::gamma_ramp_exponent(game, game, curve(1.0)),
          "ramp with a gap, black or tinted: rejected");
}

int main() {
    formats();
    lock_rectangles();
    declarations();
    fixed_function();
    render_states();
    variants_and_fixed_state();
    samplers_and_shapes();
    scene_logic();
    gamma_logic();
    std::printf("d3d9dev_logic: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
