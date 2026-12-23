// Formats and memory layouts of the D3D9 resources. New platform
// code; see docs/evidence/d3d9_resources.md.

#include "tdur/render/d3d9res/res_format.hpp"

#include <algorithm>
#include <array>

namespace tdur::render::d3d9res {

namespace {

constexpr std::uint32_t kRGB1 =
    component_mapping(kFromR, kFromG, kFromB, kForce1);
constexpr std::uint32_t kRG11 =
    component_mapping(kFromR, kFromG, kForce1, kForce1);
constexpr std::uint32_t kR111 =
    component_mapping(kFromR, kForce1, kForce1, kForce1);
constexpr std::uint32_t kRRR1 =
    component_mapping(kFromR, kFromR, kFromR, kForce1);
constexpr std::uint32_t kRRRG =
    component_mapping(kFromR, kFromR, kFromR, kFromG);
constexpr std::uint32_t kBGRA =
    component_mapping(kFromB, kFromG, kFromR, kFromA);

constexpr FormatEntry colour(std::uint32_t d3d9, const char* name,
                             DXGI_FORMAT format, std::uint8_t bytes,
                             bool target, std::uint32_t mapping, bool plan,
                             bool alpha_ignored = false) {
    FormatEntry e;
    e.d3d9 = d3d9;
    e.name = name;
    e.resource = format;
    e.view = format;
    e.target = target ? format : DXGI_FORMAT_UNKNOWN;
    e.mapping = mapping;
    e.unit_bytes = bytes;
    e.block = 1;
    e.kind = FormatClass::colour;
    e.alpha_ignored = alpha_ignored;
    e.plan = plan;
    return e;
}

constexpr FormatEntry srgb_colour(std::uint32_t d3d9, const char* name,
                                  DXGI_FORMAT typeless, DXGI_FORMAT linear,
                                  DXGI_FORMAT srgb, std::uint32_t mapping,
                                  bool plan, bool alpha_ignored) {
    FormatEntry e =
        colour(d3d9, name, linear, 4, true, mapping, plan, alpha_ignored);
    e.resource = typeless;
    e.view_srgb = srgb;
    e.target_srgb = srgb;
    return e;
}

constexpr FormatEntry block(std::uint32_t d3d9, const char* name,
                            DXGI_FORMAT typeless, DXGI_FORMAT linear,
                            DXGI_FORMAT srgb, std::uint8_t bytes) {
    FormatEntry e;
    e.d3d9 = d3d9;
    e.name = name;
    e.resource = typeless;
    e.view = linear;
    e.view_srgb = srgb;
    e.unit_bytes = bytes;
    e.block = 4;
    e.kind = FormatClass::block;
    e.plan = true;
    return e;
}

constexpr FormatEntry depth(std::uint32_t d3d9, const char* name,
                            DXGI_FORMAT typeless, DXGI_FORMAT view,
                            DXGI_FORMAT target, std::uint8_t bytes, bool plan) {
    FormatEntry e;
    e.d3d9 = d3d9;
    e.name = name;
    e.resource = typeless;
    e.view = view;
    e.target = target;
    e.unit_bytes = bytes;
    e.block = 1;
    e.kind = FormatClass::depth;
    e.plan = plan;
    return e;
}

namespace f = d3dfmt;

constexpr std::array kTable{
    srgb_colour(f::kA8R8G8B8, "A8R8G8B8", DXGI_FORMAT_B8G8R8A8_TYPELESS,
                DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
                kIdentityMapping, true, false),
    srgb_colour(f::kX8R8G8B8, "X8R8G8B8", DXGI_FORMAT_B8G8R8A8_TYPELESS,
                DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
                kRGB1, true, true),
    colour(f::kR5G6B5, "R5G6B5", DXGI_FORMAT_B5G6R5_UNORM, 2, true,
           kIdentityMapping, true),
    colour(f::kX1R5G5B5, "X1R5G5B5", DXGI_FORMAT_B5G5R5A1_UNORM, 2, true, kRGB1,
           false, true),
    colour(f::kA1R5G5B5, "A1R5G5B5", DXGI_FORMAT_B5G5R5A1_UNORM, 2, true,
           kIdentityMapping, true),
    colour(f::kA4R4G4B4, "A4R4G4B4", DXGI_FORMAT_B4G4R4A4_UNORM, 2, true,
           kIdentityMapping, true),
    colour(f::kX4R4G4B4, "X4R4G4B4", DXGI_FORMAT_B4G4R4A4_UNORM, 2, true, kRGB1,
           false, true),
    colour(f::kA8, "A8", DXGI_FORMAT_A8_UNORM, 1, true, kIdentityMapping, true),
    colour(f::kA2B10G10R10, "A2B10G10R10", DXGI_FORMAT_R10G10B10A2_UNORM, 4,
           true, kIdentityMapping, false),
    srgb_colour(f::kA8B8G8R8, "A8B8G8R8", DXGI_FORMAT_R8G8B8A8_TYPELESS,
                DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                kIdentityMapping, false, false),
    srgb_colour(f::kX8B8G8R8, "X8B8G8R8", DXGI_FORMAT_R8G8B8A8_TYPELESS,
                DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                kRGB1, false, true),
    colour(f::kG16R16, "G16R16", DXGI_FORMAT_R16G16_UNORM, 4, true, kRG11,
           false),
    // Red and blue swapped through the view: sampling is right, a render
    // target would write them swapped, so none is offered.
    colour(f::kA2R10G10B10, "A2R10G10B10", DXGI_FORMAT_R10G10B10A2_UNORM, 4,
           false, kBGRA, false),
    colour(f::kA16B16G16R16, "A16B16G16R16", DXGI_FORMAT_R16G16B16A16_UNORM, 8,
           true, kIdentityMapping, false),
    colour(f::kL8, "L8", DXGI_FORMAT_R8_UNORM, 1, false, kRRR1, true),
    colour(f::kA8L8, "A8L8", DXGI_FORMAT_R8G8_UNORM, 2, false, kRRRG, true),
    colour(f::kL16, "L16", DXGI_FORMAT_R16_UNORM, 2, false, kRRR1, false),
    colour(f::kV8U8, "V8U8", DXGI_FORMAT_R8G8_SNORM, 2, false, kRG11, true),
    colour(f::kQ8W8V8U8, "Q8W8V8U8", DXGI_FORMAT_R8G8B8A8_SNORM, 4, false,
           kIdentityMapping, false),
    colour(f::kV16U16, "V16U16", DXGI_FORMAT_R16G16_SNORM, 4, false, kRG11,
           false),
    colour(f::kR16F, "R16F", DXGI_FORMAT_R16_FLOAT, 2, true, kR111, false),
    colour(f::kG16R16F, "G16R16F", DXGI_FORMAT_R16G16_FLOAT, 4, true, kRG11,
           true),
    colour(f::kA16B16G16R16F, "A16B16G16R16F", DXGI_FORMAT_R16G16B16A16_FLOAT,
           8, true, kIdentityMapping, true),
    colour(f::kR32F, "R32F", DXGI_FORMAT_R32_FLOAT, 4, true, kR111, true),
    colour(f::kG32R32F, "G32R32F", DXGI_FORMAT_R32G32_FLOAT, 8, true, kRG11,
           false),
    colour(f::kA32B32G32R32F, "A32B32G32R32F", DXGI_FORMAT_R32G32B32A32_FLOAT,
           16, true, kIdentityMapping, true),
    block(f::kDxt1, "DXT1", DXGI_FORMAT_BC1_TYPELESS, DXGI_FORMAT_BC1_UNORM,
          DXGI_FORMAT_BC1_UNORM_SRGB, 8),
    block(f::kDxt2, "DXT2", DXGI_FORMAT_BC2_TYPELESS, DXGI_FORMAT_BC2_UNORM,
          DXGI_FORMAT_BC2_UNORM_SRGB, 16),
    block(f::kDxt3, "DXT3", DXGI_FORMAT_BC2_TYPELESS, DXGI_FORMAT_BC2_UNORM,
          DXGI_FORMAT_BC2_UNORM_SRGB, 16),
    block(f::kDxt4, "DXT4", DXGI_FORMAT_BC3_TYPELESS, DXGI_FORMAT_BC3_UNORM,
          DXGI_FORMAT_BC3_UNORM_SRGB, 16),
    block(f::kDxt5, "DXT5", DXGI_FORMAT_BC3_TYPELESS, DXGI_FORMAT_BC3_UNORM,
          DXGI_FORMAT_BC3_UNORM_SRGB, 16),
    depth(f::kD24S8, "D24S8", DXGI_FORMAT_R24G8_TYPELESS,
          DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, 4,
          true),
    depth(f::kD24X8, "D24X8", DXGI_FORMAT_R24G8_TYPELESS,
          DXGI_FORMAT_R24_UNORM_X8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, 4,
          false),
    depth(f::kD16, "D16", DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_UNORM,
          DXGI_FORMAT_D16_UNORM, 2, true),
};

} // namespace

const FormatEntry* format_entry(std::uint32_t d3d9_format) {
    for (const auto& entry : kTable) {
        if (entry.d3d9 == d3d9_format) {
            return &entry;
        }
    }
    return nullptr;
}

std::span<const FormatEntry> format_table() { return kTable; }

DXGI_FORMAT index_format(std::uint32_t d3d9_format) {
    switch (d3d9_format) {
    case d3dfmt::kIndex16:
        return DXGI_FORMAT_R16_UINT;
    case d3dfmt::kIndex32:
        return DXGI_FORMAT_R32_UINT;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

std::uint32_t full_mip_count(std::uint32_t width, std::uint32_t height,
                             std::uint32_t depth) {
    std::uint32_t largest = std::max({width, height, depth, 1U});
    std::uint32_t levels = 1;
    while (largest > 1) {
        largest >>= 1;
        ++levels;
    }
    return levels;
}

BoxCheck check_box(const FormatEntry& format, const Box& box,
                   std::uint32_t width, std::uint32_t height,
                   std::uint32_t depth) {
    if (box.left >= box.right || box.top >= box.bottom ||
        box.front >= box.back) {
        return BoxCheck::empty;
    }
    if (box.right > width || box.bottom > height || box.back > depth) {
        return BoxCheck::out_of_bounds;
    }
    if (format.block > 1) {
        const std::uint32_t b = format.block;
        if (box.left % b != 0 || box.top % b != 0 ||
            (box.right % b != 0 && box.right != width) ||
            (box.bottom % b != 0 && box.bottom != height)) {
            return BoxCheck::misaligned;
        }
    }
    return BoxCheck::ok;
}

std::uint32_t sample_count(std::uint32_t d3d9_type, std::uint32_t quality) {
    if (d3d9_type == 0) {
        return quality == 0 ? 1U : 0U;
    }
    if (d3d9_type >= 2 && d3d9_type <= 16) {
        return d3d9_type;
    }
    return 0;
}

} // namespace tdur::render::d3d9res
