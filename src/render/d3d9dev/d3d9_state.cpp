#include "tdur/render/d3d9dev/d3d9_state.hpp"

#include "tdur/render/d3d12core/d3d12_core.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>

namespace tdur::render::d3d9dev {

namespace {

constexpr UINT map4(UINT r, UINT g, UINT b, UINT a) {
    return D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(r, g, b, a);
}
constexpr UINT kOne = D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1;

FormatInfo colour(D3DFORMAT d3d9, DXGI_FORMAT format, std::uint32_t bytes,
                  bool target, UINT mapping = map4(0, 1, 2, 3)) {
    FormatInfo info;
    info.d3d9 = d3d9;
    info.resource = format;
    info.view = format;
    info.target = target ? format : DXGI_FORMAT_UNKNOWN;
    info.mapping = mapping;
    info.unit_bytes = bytes;
    info.render_target = target;
    return info;
}

FormatInfo block(D3DFORMAT d3d9, DXGI_FORMAT format, std::uint32_t bytes) {
    FormatInfo info = colour(d3d9, format, bytes, false);
    info.block = true;
    return info;
}

FormatInfo depth(D3DFORMAT d3d9, DXGI_FORMAT resource, DXGI_FORMAT view,
                 DXGI_FORMAT target, std::uint32_t bytes) {
    FormatInfo info;
    info.d3d9 = d3d9;
    info.resource = resource;
    info.view = view;
    info.target = target;
    info.unit_bytes = bytes;
    info.depth = true;
    return info;
}

D3D12_BLEND colour_blend(DWORD value) {
    // D3DBLEND 1 to 11, 14 and 15 share the numbers of D3D12_BLEND.
    return static_cast<D3D12_BLEND>(value);
}

// Same factor for the alpha channel: D3D12 refuses colour factors there.
std::uint8_t alpha_factor(std::uint8_t factor) {
    switch (factor) {
    case D3D12_BLEND_SRC_COLOR:
        return D3D12_BLEND_SRC_ALPHA;
    case D3D12_BLEND_INV_SRC_COLOR:
        return D3D12_BLEND_INV_SRC_ALPHA;
    case D3D12_BLEND_DEST_COLOR:
        return D3D12_BLEND_DEST_ALPHA;
    case D3D12_BLEND_INV_DEST_COLOR:
        return D3D12_BLEND_INV_DEST_ALPHA;
    default:
        return factor;
    }
}

bool valid_blend(DWORD value) {
    return (value >= D3DBLEND_ZERO && value <= D3DBLEND_SRCALPHASAT) ||
           value == D3DBLEND_BLENDFACTOR || value == D3DBLEND_INVBLENDFACTOR;
}

// Source and destination factors of D3D9, BOTHSRCALPHA forms expanded.
std::expected<std::pair<std::uint8_t, std::uint8_t>, std::string>
blend_pair(DWORD src, DWORD dst, const char* which) {
    constexpr auto kSrcAlpha = static_cast<std::uint8_t>(D3D12_BLEND_SRC_ALPHA);
    constexpr auto kInvSrcAlpha =
        static_cast<std::uint8_t>(D3D12_BLEND_INV_SRC_ALPHA);
    if (src == D3DBLEND_BOTHSRCALPHA) {
        return std::pair<std::uint8_t, std::uint8_t>{kSrcAlpha, kInvSrcAlpha};
    }
    if (src == D3DBLEND_BOTHINVSRCALPHA) {
        return std::pair<std::uint8_t, std::uint8_t>{kInvSrcAlpha, kSrcAlpha};
    }
    if (!valid_blend(src) || !valid_blend(dst) || dst == D3DBLEND_SRCALPHASAT) {
        return std::unexpected(std::format("{} {} {}", which, src, dst));
    }
    return std::pair<std::uint8_t, std::uint8_t>{
        static_cast<std::uint8_t>(colour_blend(src)),
        static_cast<std::uint8_t>(colour_blend(dst))};
}

std::uint8_t blend_op(DWORD value) {
    const DWORD v = value >= D3DBLENDOP_ADD && value <= D3DBLENDOP_MAX
                        ? value
                        : static_cast<DWORD>(D3D12_BLEND_OP_ADD);
    return static_cast<std::uint8_t>(v);
}

std::uint8_t compare(DWORD value) {
    // D3DCMPFUNC 1 to 8 share the numbers of D3D12_COMPARISON_FUNC.
    const DWORD v = value >= D3DCMP_NEVER && value <= D3DCMP_ALWAYS
                        ? value
                        : static_cast<DWORD>(D3D12_COMPARISON_FUNC_ALWAYS);
    return static_cast<std::uint8_t>(v);
}

std::uint8_t stencil_op(DWORD value) {
    // D3DSTENCILOP 1 to 8 share the numbers of D3D12_STENCIL_OP.
    const DWORD v = value >= D3DSTENCILOP_KEEP && value <= D3DSTENCILOP_DECR
                        ? value
                        : static_cast<DWORD>(D3D12_STENCIL_OP_KEEP);
    return static_cast<std::uint8_t>(v);
}

std::array<float, 4> argb(DWORD value) {
    return {static_cast<float>((value >> 16) & 0xff) / 255.0F,
            static_cast<float>((value >> 8) & 0xff) / 255.0F,
            static_cast<float>(value & 0xff) / 255.0F,
            static_cast<float>((value >> 24) & 0xff) / 255.0F};
}

D3D12_FILTER_TYPE filter_type(DWORD value) {
    return value == D3DTEXF_POINT || value == D3DTEXF_NONE
               ? D3D12_FILTER_TYPE_POINT
               : D3D12_FILTER_TYPE_LINEAR;
}

} // namespace

std::optional<FormatInfo> format_info(D3DFORMAT format) {
    switch (format) {
    case D3DFMT_A8R8G8B8:
        return colour(format, DXGI_FORMAT_B8G8R8A8_UNORM, 4, true);
    case D3DFMT_X8R8G8B8:
        return colour(format, DXGI_FORMAT_B8G8R8X8_UNORM, 4, true);
    case D3DFMT_R5G6B5:
        return colour(format, DXGI_FORMAT_B5G6R5_UNORM, 2, true);
    case D3DFMT_X1R5G5B5:
        return colour(format, DXGI_FORMAT_B5G5R5A1_UNORM, 2, false,
                      map4(0, 1, 2, kOne));
    case D3DFMT_A1R5G5B5:
        return colour(format, DXGI_FORMAT_B5G5R5A1_UNORM, 2, true);
    case D3DFMT_A4R4G4B4:
        return colour(format, DXGI_FORMAT_B4G4R4A4_UNORM, 2, true);
    case D3DFMT_X4R4G4B4:
        return colour(format, DXGI_FORMAT_B4G4R4A4_UNORM, 2, false,
                      map4(0, 1, 2, kOne));
    case D3DFMT_A8:
        return colour(format, DXGI_FORMAT_A8_UNORM, 1, false);
    case D3DFMT_A2B10G10R10:
        return colour(format, DXGI_FORMAT_R10G10B10A2_UNORM, 4, true);
    case D3DFMT_A2R10G10B10:
        return colour(format, DXGI_FORMAT_R10G10B10A2_UNORM, 4, false,
                      map4(2, 1, 0, 3));
    case D3DFMT_A8B8G8R8:
        return colour(format, DXGI_FORMAT_R8G8B8A8_UNORM, 4, true);
    case D3DFMT_X8B8G8R8:
        return colour(format, DXGI_FORMAT_R8G8B8A8_UNORM, 4, false,
                      map4(0, 1, 2, kOne));
    case D3DFMT_G16R16:
        return colour(format, DXGI_FORMAT_R16G16_UNORM, 4, true,
                      map4(0, 1, kOne, kOne));
    case D3DFMT_A16B16G16R16:
        return colour(format, DXGI_FORMAT_R16G16B16A16_UNORM, 8, true);
    case D3DFMT_L8:
        return colour(format, DXGI_FORMAT_R8_UNORM, 1, false,
                      map4(0, 0, 0, kOne));
    case D3DFMT_A8L8:
        return colour(format, DXGI_FORMAT_R8G8_UNORM, 2, false,
                      map4(0, 0, 0, 1));
    case D3DFMT_L16:
        return colour(format, DXGI_FORMAT_R16_UNORM, 2, false,
                      map4(0, 0, 0, kOne));
    case D3DFMT_V8U8:
        return colour(format, DXGI_FORMAT_R8G8_SNORM, 2, false,
                      map4(0, 1, kOne, kOne));
    case D3DFMT_Q8W8V8U8:
        return colour(format, DXGI_FORMAT_R8G8B8A8_SNORM, 4, false);
    case D3DFMT_V16U16:
        return colour(format, DXGI_FORMAT_R16G16_SNORM, 4, false,
                      map4(0, 1, kOne, kOne));
    case D3DFMT_R16F:
        return colour(format, DXGI_FORMAT_R16_FLOAT, 2, true,
                      map4(0, kOne, kOne, kOne));
    case D3DFMT_G16R16F:
        return colour(format, DXGI_FORMAT_R16G16_FLOAT, 4, true,
                      map4(0, 1, kOne, kOne));
    case D3DFMT_A16B16G16R16F:
        return colour(format, DXGI_FORMAT_R16G16B16A16_FLOAT, 8, true);
    case D3DFMT_R32F:
        return colour(format, DXGI_FORMAT_R32_FLOAT, 4, true,
                      map4(0, kOne, kOne, kOne));
    case D3DFMT_G32R32F:
        return colour(format, DXGI_FORMAT_R32G32_FLOAT, 8, true,
                      map4(0, 1, kOne, kOne));
    case D3DFMT_A32B32G32R32F:
        return colour(format, DXGI_FORMAT_R32G32B32A32_FLOAT, 16, true);
    case D3DFMT_DXT1:
        return block(format, DXGI_FORMAT_BC1_UNORM, 8);
    case D3DFMT_DXT2:
    case D3DFMT_DXT3:
        return block(format, DXGI_FORMAT_BC2_UNORM, 16);
    case D3DFMT_DXT4:
    case D3DFMT_DXT5:
        return block(format, DXGI_FORMAT_BC3_UNORM, 16);
    case D3DFMT_D16:
        return depth(format, DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_UNORM,
                     DXGI_FORMAT_D16_UNORM, 2);
    case D3DFMT_D24S8:
    case D3DFMT_D24X8:
        return depth(format, DXGI_FORMAT_R24G8_TYPELESS,
                     DXGI_FORMAT_R24_UNORM_X8_TYPELESS,
                     DXGI_FORMAT_D24_UNORM_S8_UINT, 4);
    case D3DFMT_D32F_LOCKABLE:
        return depth(format, DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT,
                     DXGI_FORMAT_D32_FLOAT, 4);
    default:
        return std::nullopt;
    }
}

std::uint32_t level_pitch(const FormatInfo& format, std::uint32_t width) {
    if (format.block) {
        return std::max(1U, (width + 3) / 4) * format.unit_bytes;
    }
    return width * format.unit_bytes;
}

std::uint32_t level_rows(const FormatInfo& format, std::uint32_t height) {
    return format.block ? std::max(1U, (height + 3) / 4) : height;
}

std::optional<std::size_t> lock_offset(const FormatInfo& format,
                                       std::uint32_t width,
                                       std::uint32_t height, const RECT* rect) {
    if (rect == nullptr) {
        return std::size_t{0};
    }
    if (rect->left < 0 || rect->top < 0 || rect->right <= rect->left ||
        rect->bottom <= rect->top ||
        static_cast<std::uint32_t>(rect->right) > width ||
        static_cast<std::uint32_t>(rect->bottom) > height) {
        return std::nullopt;
    }
    const auto left = static_cast<std::uint32_t>(rect->left);
    const auto top = static_cast<std::uint32_t>(rect->top);
    if (format.block) {
        const auto right = static_cast<std::uint32_t>(rect->right);
        const auto bottom = static_cast<std::uint32_t>(rect->bottom);
        if (left % 4 != 0 || top % 4 != 0 ||
            (right % 4 != 0 && right != width) ||
            (bottom % 4 != 0 && bottom != height)) {
            return std::nullopt;
        }
        return static_cast<std::size_t>(top / 4) * level_pitch(format, width) +
               static_cast<std::size_t>(left / 4) * format.unit_bytes;
    }
    return static_cast<std::size_t>(top) * level_pitch(format, width) +
           static_cast<std::size_t>(left) * format.unit_bytes;
}

std::uint32_t full_mip_count(std::uint32_t width, std::uint32_t height) {
    std::uint32_t levels = 1;
    std::uint32_t size = std::max(width, height);
    while (size > 1) {
        size >>= 1;
        ++levels;
    }
    return levels;
}

std::optional<DXGI_FORMAT> vertex_format(BYTE decl_type) {
    switch (decl_type) {
    case D3DDECLTYPE_FLOAT1:
        return DXGI_FORMAT_R32_FLOAT;
    case D3DDECLTYPE_FLOAT2:
        return DXGI_FORMAT_R32G32_FLOAT;
    case D3DDECLTYPE_FLOAT3:
        return DXGI_FORMAT_R32G32B32_FLOAT;
    case D3DDECLTYPE_FLOAT4:
        return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case D3DDECLTYPE_D3DCOLOR:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    case D3DDECLTYPE_UBYTE4N:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case D3DDECLTYPE_SHORT2N:
        return DXGI_FORMAT_R16G16_SNORM;
    case D3DDECLTYPE_SHORT4N:
        return DXGI_FORMAT_R16G16B16A16_SNORM;
    case D3DDECLTYPE_USHORT2N:
        return DXGI_FORMAT_R16G16_UNORM;
    case D3DDECLTYPE_USHORT4N:
        return DXGI_FORMAT_R16G16B16A16_UNORM;
    case D3DDECLTYPE_FLOAT16_2:
        return DXGI_FORMAT_R16G16_FLOAT;
    case D3DDECLTYPE_FLOAT16_4:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    default:
        return std::nullopt;
    }
}

std::expected<std::vector<D3DVERTEXELEMENT9>, std::string>
fvf_declaration(DWORD fvf) {
    std::vector<D3DVERTEXELEMENT9> out;
    WORD offset = 0;
    const auto add = [&](int type, int usage, int index, int size) {
        D3DVERTEXELEMENT9 e{};
        e.Stream = 0;
        e.Offset = offset;
        e.Type = static_cast<BYTE>(type);
        e.Method = static_cast<BYTE>(D3DDECLMETHOD_DEFAULT);
        e.Usage = static_cast<BYTE>(usage);
        e.UsageIndex = static_cast<BYTE>(index);
        out.push_back(e);
        offset = static_cast<WORD>(offset + size);
    };
    switch (fvf & D3DFVF_POSITION_MASK) {
    case 0:
        break;
    case D3DFVF_XYZ:
        add(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_POSITION, 0, 12);
        break;
    case D3DFVF_XYZRHW:
        add(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITIONT, 0, 16);
        break;
    case D3DFVF_XYZW:
        add(D3DDECLTYPE_FLOAT4, D3DDECLUSAGE_POSITION, 0, 16);
        break;
    default:
        return std::unexpected(
            std::format("fvf position 0x{:x}", fvf & D3DFVF_POSITION_MASK));
    }
    if ((fvf & D3DFVF_NORMAL) != 0) {
        add(D3DDECLTYPE_FLOAT3, D3DDECLUSAGE_NORMAL, 0, 12);
    }
    if ((fvf & D3DFVF_PSIZE) != 0) {
        return std::unexpected(std::string("fvf psize"));
    }
    if ((fvf & D3DFVF_DIFFUSE) != 0) {
        add(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 0, 4);
    }
    if ((fvf & D3DFVF_SPECULAR) != 0) {
        add(D3DDECLTYPE_D3DCOLOR, D3DDECLUSAGE_COLOR, 1, 4);
    }
    const DWORD sets = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    if (sets > 8) {
        return std::unexpected(std::format("fvf texcount {}", sets));
    }
    for (DWORD i = 0; i < sets; ++i) {
        const DWORD size = (fvf >> (16 + 2 * i)) & 3U;
        static constexpr int kTypes[4] = {
            D3DDECLTYPE_FLOAT2, D3DDECLTYPE_FLOAT3, D3DDECLTYPE_FLOAT4,
            D3DDECLTYPE_FLOAT1};
        static constexpr int kBytes[4] = {8, 12, 16, 4};
        add(kTypes[size], D3DDECLUSAGE_TEXCOORD, static_cast<int>(i),
            kBytes[size]);
    }
    D3DVERTEXELEMENT9 end{};
    end.Stream = 0xff;
    end.Type = static_cast<BYTE>(D3DDECLTYPE_UNUSED);
    out.push_back(end);
    return out;
}

bool converted_vertex_type(BYTE type) {
    switch (type) {
    case D3DDECLTYPE_UBYTE4:
    case D3DDECLTYPE_SHORT2:
    case D3DDECLTYPE_SHORT4:
    case D3DDECLTYPE_DEC3N:
        return true;
    default:
        return false;
    }
}

std::array<float, 4> convert_vertex_value(const std::byte* p, BYTE type) {
    std::array<float, 4> dst;
    if (type == D3DDECLTYPE_UBYTE4) {
        for (std::size_t j = 0; j < 4; ++j)
            dst[j] = float(std::to_integer<unsigned char>(p[j]));
    } else if (type == D3DDECLTYPE_DEC3N) {
        // Three signed ten-bit fields over 511, w is 1.
        std::uint32_t v = 0;
        std::memcpy(&v, p, sizeof(v));
        for (std::size_t j = 0; j < 3; ++j) {
            const auto field =
                static_cast<std::int32_t>((v >> (10 * j)) & 1023U);
            const auto value = field >= 512 ? field - 1024 : field;
            dst[j] = std::max(float(value) / 511.0F, -1.0F);
        }
        dst[3] = 1.0F;
    } else {
        std::int16_t v[4]{0, 0, 0, 1};
        std::memcpy(v, p, type == D3DDECLTYPE_SHORT4 ? 8U : 4U);
        for (std::size_t j = 0; j < 4; ++j)
            dst[j] = float(v[j]);
    }
    return dst;
}

std::expected<std::vector<d3d12core::VertexElement>, std::string>
convert_declaration(std::span<const D3DVERTEXELEMENT9> elements) {
    std::vector<d3d12core::VertexElement> out;
    for (const auto& e : elements) {
        if (e.Stream == 0xff) {
            return out;
        }
        if (e.Stream >= 16) {
            return std::unexpected(std::format("decl stream {}", e.Stream));
        }
        if (e.Method != D3DDECLMETHOD_DEFAULT) {
            return std::unexpected(std::format("decl method {}", e.Method));
        }
        // These integer formats need an explicit conversion into float4.
        const bool raw = converted_vertex_type(e.Type);
        const auto format = raw ? std::optional{DXGI_FORMAT_R32G32B32A32_FLOAT}
                                : vertex_format(e.Type);
        if (!format) {
            return std::unexpected(std::format("decl type {}", e.Type));
        }
        if (e.Usage > D3DDECLUSAGE_SAMPLE) {
            return std::unexpected(std::format("decl usage {}", e.Usage));
        }
        d3d12core::VertexElement v;
        v.usage = e.Usage;
        v.usage_index = e.UsageIndex;
        v.stream = static_cast<std::uint8_t>(e.Stream);
        v.format = static_cast<std::uint8_t>(*format);
        v.offset = e.Offset;
        out.push_back(v);
    }
    return std::unexpected(std::string("decl without end"));
}

void add_missing_inputs(
    std::vector<d3d12core::VertexElement>& elements,
    std::span<const std::pair<std::uint8_t, std::uint8_t>> program_inputs) {
    for (const auto& [usage, index] : program_inputs) {
        const bool present = std::ranges::any_of(elements, [&](const auto& e) {
            return e.usage == usage && e.usage_index == index;
        });
        if (!present) {
            d3d12core::VertexElement v;
            v.usage = usage;
            v.usage_index = index;
            v.stream = kMissingInputSlot;
            v.format =
                static_cast<std::uint8_t>(DXGI_FORMAT_R32G32B32A32_FLOAT);
            v.offset = 0;
            elements.push_back(v);
        }
    }
}

RenderStates::RenderStates() {
    const auto set = [this](D3DRENDERSTATETYPE s, DWORD v) {
        values[static_cast<std::size_t>(s)] = v;
    };
    const auto setf = [&](D3DRENDERSTATETYPE s, float v) {
        set(s, std::bit_cast<DWORD>(v));
    };
    set(D3DRS_ZENABLE, D3DZB_TRUE);
    set(D3DRS_FILLMODE, D3DFILL_SOLID);
    set(D3DRS_SHADEMODE, D3DSHADE_GOURAUD);
    set(D3DRS_ZWRITEENABLE, TRUE);
    set(D3DRS_LASTPIXEL, TRUE);
    set(D3DRS_SRCBLEND, D3DBLEND_ONE);
    set(D3DRS_DESTBLEND, D3DBLEND_ZERO);
    set(D3DRS_CULLMODE, D3DCULL_CCW);
    set(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    set(D3DRS_ALPHAFUNC, D3DCMP_ALWAYS);
    setf(D3DRS_FOGEND, 1.0F);
    setf(D3DRS_FOGDENSITY, 1.0F);
    set(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
    set(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
    set(D3DRS_STENCILPASS, D3DSTENCILOP_KEEP);
    set(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
    set(D3DRS_STENCILMASK, 0xffffffffU);
    set(D3DRS_STENCILWRITEMASK, 0xffffffffU);
    set(D3DRS_TEXTUREFACTOR, 0xffffffffU);
    set(D3DRS_CLIPPING, TRUE);
    set(D3DRS_LIGHTING, TRUE);
    set(D3DRS_COLORVERTEX, TRUE);
    set(D3DRS_LOCALVIEWER, TRUE);
    set(D3DRS_DIFFUSEMATERIALSOURCE, D3DMCS_COLOR1);
    set(D3DRS_SPECULARMATERIALSOURCE, D3DMCS_COLOR2);
    setf(D3DRS_POINTSIZE, 1.0F);
    setf(D3DRS_POINTSIZE_MIN, 1.0F);
    setf(D3DRS_POINTSCALE_A, 1.0F);
    set(D3DRS_MULTISAMPLEANTIALIAS, TRUE);
    set(D3DRS_MULTISAMPLEMASK, 0xffffffffU);
    setf(D3DRS_POINTSIZE_MAX, 64.0F);
    set(D3DRS_COLORWRITEENABLE, 0x0f);
    set(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    set(D3DRS_POSITIONDEGREE, D3DDEGREE_CUBIC);
    set(D3DRS_NORMALDEGREE, D3DDEGREE_LINEAR);
    setf(D3DRS_MINTESSELLATIONLEVEL, 1.0F);
    setf(D3DRS_MAXTESSELLATIONLEVEL, 1.0F);
    setf(D3DRS_ADAPTIVETESS_W, 1.0F);
    set(D3DRS_CCW_STENCILFAIL, D3DSTENCILOP_KEEP);
    set(D3DRS_CCW_STENCILZFAIL, D3DSTENCILOP_KEEP);
    set(D3DRS_CCW_STENCILPASS, D3DSTENCILOP_KEEP);
    set(D3DRS_CCW_STENCILFUNC, D3DCMP_ALWAYS);
    set(D3DRS_COLORWRITEENABLE1, 0x0f);
    set(D3DRS_COLORWRITEENABLE2, 0x0f);
    set(D3DRS_COLORWRITEENABLE3, 0x0f);
    set(D3DRS_BLENDFACTOR, 0xffffffffU);
    set(D3DRS_SRCBLENDALPHA, D3DBLEND_ONE);
    set(D3DRS_DESTBLENDALPHA, D3DBLEND_ZERO);
    set(D3DRS_BLENDOPALPHA, D3DBLENDOP_ADD);
}

float RenderStates::as_float(D3DRENDERSTATETYPE state) const {
    return std::bit_cast<float>(values[static_cast<std::size_t>(state)]);
}

std::expected<void, std::string>
apply_render_states(const RenderStates& s, const TargetFormats& targets,
                    d3d12core::PipelineState& p) {
    // Destination alpha of an X target reads as one (D3D9).
    const auto alpha_one = [](std::uint8_t factor) -> std::uint8_t {
        switch (factor) {
        case D3D12_BLEND_DEST_ALPHA:
            return static_cast<std::uint8_t>(D3D12_BLEND_ONE);
        case D3D12_BLEND_INV_DEST_ALPHA:
        case D3D12_BLEND_SRC_ALPHA_SAT:
            return static_cast<std::uint8_t>(D3D12_BLEND_ZERO);
        default:
            return factor;
        }
    };
    if (s[D3DRS_FILLMODE] == D3DFILL_POINT) {
        return std::unexpected(std::string("fillmode point"));
    }
    p.fill_mode = static_cast<std::uint8_t>(
        s[D3DRS_FILLMODE] == D3DFILL_WIREFRAME ? D3D12_FILL_MODE_WIREFRAME
                                               : D3D12_FILL_MODE_SOLID);
    switch (s[D3DRS_CULLMODE]) {
    case D3DCULL_CW:
        p.cull_mode = D3D12_CULL_MODE_FRONT;
        break;
    case D3DCULL_CCW:
        p.cull_mode = D3D12_CULL_MODE_BACK;
        break;
    default:
        p.cull_mode = D3D12_CULL_MODE_NONE;
        break;
    }
    p.front_ccw = 0; // D3D9: clockwise triangles face the viewer

    const bool has_depth = targets.depth != DXGI_FORMAT_UNKNOWN;
    p.depth_format = static_cast<std::uint16_t>(targets.depth);
    p.depth_enable = static_cast<std::uint8_t>(
        has_depth && s[D3DRS_ZENABLE] != D3DZB_FALSE ? 1 : 0);
    p.depth_write = static_cast<std::uint8_t>(
        p.depth_enable != 0 && s[D3DRS_ZWRITEENABLE] != 0 ? 1 : 0);
    p.depth_func = compare(s[D3DRS_ZFUNC]);
    const double scale = std::ldexp(1.0, static_cast<int>(targets.depth_bits));
    p.depth_bias = has_depth ? static_cast<std::int32_t>(std::lround(
                                   s.as_float(D3DRS_DEPTHBIAS) * scale))
                             : 0;
    p.slope_scaled_depth_bias =
        has_depth ? s.as_float(D3DRS_SLOPESCALEDEPTHBIAS) : 0.0F;
    p.stencil_enable = static_cast<std::uint8_t>(
        has_depth && s[D3DRS_STENCILENABLE] != 0 ? 1 : 0);
    p.stencil_read_mask = static_cast<std::uint8_t>(s[D3DRS_STENCILMASK]);
    p.stencil_write_mask = static_cast<std::uint8_t>(s[D3DRS_STENCILWRITEMASK]);
    p.stencil_front = {
        stencil_op(s[D3DRS_STENCILFAIL]), stencil_op(s[D3DRS_STENCILZFAIL]),
        stencil_op(s[D3DRS_STENCILPASS]), compare(s[D3DRS_STENCILFUNC])};
    p.stencil_back =
        s[D3DRS_TWOSIDEDSTENCILMODE] != 0
            ? std::array<std::uint8_t, 4>{stencil_op(s[D3DRS_CCW_STENCILFAIL]),
                                          stencil_op(s[D3DRS_CCW_STENCILZFAIL]),
                                          stencil_op(s[D3DRS_CCW_STENCILPASS]),
                                          compare(s[D3DRS_CCW_STENCILFUNC])}
            : p.stencil_front;

    p.blend_enable =
        static_cast<std::uint8_t>(s[D3DRS_ALPHABLENDENABLE] != 0 ? 1 : 0);
    if (p.blend_enable != 0) {
        const auto colour_pair =
            blend_pair(s[D3DRS_SRCBLEND], s[D3DRS_DESTBLEND], "blend");
        if (!colour_pair) {
            return std::unexpected(colour_pair.error());
        }
        p.src_blend = colour_pair->first;
        p.dest_blend = colour_pair->second;
        if (targets.alpha_ignored) {
            p.src_blend = alpha_one(p.src_blend);
            p.dest_blend = alpha_one(p.dest_blend);
        }
        p.blend_op = blend_op(s[D3DRS_BLENDOP]);
        if (s[D3DRS_SEPARATEALPHABLENDENABLE] != 0) {
            const auto alpha_pair = blend_pair(
                s[D3DRS_SRCBLENDALPHA], s[D3DRS_DESTBLENDALPHA], "blend alpha");
            if (!alpha_pair) {
                return std::unexpected(alpha_pair.error());
            }
            p.src_blend_alpha = alpha_factor(alpha_pair->first);
            p.dest_blend_alpha = alpha_factor(alpha_pair->second);
            if (targets.alpha_ignored) {
                p.src_blend_alpha = alpha_one(p.src_blend_alpha);
                p.dest_blend_alpha = alpha_one(p.dest_blend_alpha);
            }
            p.blend_op_alpha = blend_op(s[D3DRS_BLENDOPALPHA]);
        } else {
            p.src_blend_alpha = alpha_factor(p.src_blend);
            p.dest_blend_alpha = alpha_factor(p.dest_blend);
            p.blend_op_alpha = p.blend_op;
        }
    } else {
        p.src_blend = D3D12_BLEND_ONE;
        p.dest_blend = D3D12_BLEND_ZERO;
        p.blend_op = D3D12_BLEND_OP_ADD;
        p.src_blend_alpha = D3D12_BLEND_ONE;
        p.dest_blend_alpha = D3D12_BLEND_ZERO;
        p.blend_op_alpha = D3D12_BLEND_OP_ADD;
    }
    p.write_mask = static_cast<std::uint8_t>(s[D3DRS_COLORWRITEENABLE] & 0x0f);
    p.alpha_to_coverage = 0;
    p.render_target_count = static_cast<std::uint8_t>(targets.colour_count);
    for (std::size_t i = 0; i < 4; ++i) {
        p.render_target_formats[i] = static_cast<std::uint16_t>(
            i < targets.colour_count ? targets.colour[i] : DXGI_FORMAT_UNKNOWN);
    }
    p.sample_count = static_cast<std::uint8_t>(std::max(1U, targets.samples));
    p.sample_quality = 0;
    return {};
}

d3d12core::ProgramVariant vertex_variant(const RenderStates& states) {
    return (states[D3DRS_CLIPPLANEENABLE] & 0x3fU) != 0
               ? d3d12core::ProgramVariant::clip
               : d3d12core::ProgramVariant::base;
}

d3d12core::ProgramVariant pixel_variant(const RenderStates& states) {
    return states[D3DRS_ALPHATESTENABLE] != 0 &&
                   states[D3DRS_ALPHAFUNC] != D3DCMP_ALWAYS
               ? d3d12core::ProgramVariant::alpha
               : d3d12core::ProgramVariant::base;
}

d3d9sm2::FixedState
fixed_state(const RenderStates& s, std::uint32_t viewport_width,
            std::uint32_t viewport_height,
            const std::array<std::array<float, 4>, 6>& clip_planes) {
    d3d9sm2::FixedState f{};
    const auto half =
        d3d12core::d3d9_half_pixel_offset(viewport_width, viewport_height);

    const auto size = std::min(
        s.as_float(D3DRS_POINTSIZE_MAX),
        std::max(s.as_float(D3DRS_POINTSIZE_MIN), s.as_float(D3DRS_POINTSIZE)));
    f.half_pixel = {half[0], half[1], size, 0.0F};
    f.clip_planes = clip_planes;
    f.clip_mask = s[D3DRS_CLIPPLANEENABLE] & 0x3fU;
    f.alpha_func = s[D3DRS_ALPHATESTENABLE] != 0 ? s[D3DRS_ALPHAFUNC] : 0U;
    f.alpha_ref = static_cast<float>(s[D3DRS_ALPHAREF] & 0xffU);
    if (s[D3DRS_FOGENABLE] != 0) {
        switch (s[D3DRS_FOGTABLEMODE]) {
        case D3DFOG_LINEAR:
            f.fog_mode = 2;
            break;
        case D3DFOG_EXP:
            f.fog_mode = 3;
            break;
        case D3DFOG_EXP2:
            f.fog_mode = 4;
            break;
        default:
            f.fog_mode = 1;
            break;
        }
    }
    f.fog_color = argb(s[D3DRS_FOGCOLOR]);
    const float start = s.as_float(D3DRS_FOGSTART);
    const float end = s.as_float(D3DRS_FOGEND);
    f.fog_params = {start, end, s.as_float(D3DRS_FOGDENSITY),
                    end != start ? 1.0F / (end - start) : 0.0F};
    return f;
}

SamplerStates::SamplerStates() {
    values[D3DSAMP_ADDRESSU] = D3DTADDRESS_WRAP;
    values[D3DSAMP_ADDRESSV] = D3DTADDRESS_WRAP;
    values[D3DSAMP_ADDRESSW] = D3DTADDRESS_WRAP;
    values[D3DSAMP_MAGFILTER] = D3DTEXF_POINT;
    values[D3DSAMP_MINFILTER] = D3DTEXF_POINT;
    values[D3DSAMP_MIPFILTER] = D3DTEXF_NONE;
    values[D3DSAMP_MAXANISOTROPY] = 1;
}

D3D12_SAMPLER_DESC sampler_desc(const SamplerStates& states) {
    const auto& v = states.values;
    D3D12_SAMPLER_DESC d{};
    const auto address = [](DWORD a) {
        // D3DTEXTUREADDRESS 1 to 5 share the numbers of D3D12.
        return a >= D3DTADDRESS_WRAP && a <= D3DTADDRESS_MIRRORONCE
                   ? static_cast<D3D12_TEXTURE_ADDRESS_MODE>(a)
                   : D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    };
    d.AddressU = address(v[D3DSAMP_ADDRESSU]);
    d.AddressV = address(v[D3DSAMP_ADDRESSV]);
    d.AddressW = address(v[D3DSAMP_ADDRESSW]);
    const bool anisotropic = v[D3DSAMP_MINFILTER] == D3DTEXF_ANISOTROPIC ||
                             v[D3DSAMP_MAGFILTER] == D3DTEXF_ANISOTROPIC;
    const bool no_mip = v[D3DSAMP_MIPFILTER] == D3DTEXF_NONE;
    if (anisotropic) {
        d.Filter = D3D12_FILTER_ANISOTROPIC;
    } else {
        d.Filter = D3D12_ENCODE_BASIC_FILTER(
            filter_type(v[D3DSAMP_MINFILTER]),
            filter_type(v[D3DSAMP_MAGFILTER]),
            no_mip ? D3D12_FILTER_TYPE_POINT
                   : filter_type(v[D3DSAMP_MIPFILTER]),
            D3D12_FILTER_REDUCTION_TYPE_STANDARD);
    }
    d.MaxAnisotropy = std::clamp<UINT>(v[D3DSAMP_MAXANISOTROPY], 1, 16);
    d.MipLODBias = std::clamp(std::bit_cast<float>(v[D3DSAMP_MIPMAPLODBIAS]),
                              -16.0F, 15.99F);
    if (!std::isfinite(d.MipLODBias)) {
        d.MipLODBias = 0.0F;
    }
    d.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    const auto border = argb(v[D3DSAMP_BORDERCOLOR]);
    for (std::size_t i = 0; i < 4; ++i) {
        d.BorderColor[i] = border[i];
    }
    d.MinLOD = static_cast<float>(v[D3DSAMP_MAXMIPLEVEL]);
    d.MaxLOD = no_mip ? d.MinLOD : D3D12_FLOAT32_MAX;
    return d;
}

std::optional<DrawShape> draw_shape(D3DPRIMITIVETYPE type,
                                    std::uint32_t primitives) {
    if (primitives == 0) {
        return std::nullopt;
    }
    DrawShape s;
    switch (type) {
    case D3DPT_POINTLIST:
        s.topology = D3D_PRIMITIVE_TOPOLOGY_POINTLIST;
        s.topology_type = D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
        s.vertices = primitives;
        break;
    case D3DPT_LINELIST:
        s.topology = D3D_PRIMITIVE_TOPOLOGY_LINELIST;
        s.topology_type = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
        s.vertices = primitives * 2;
        break;
    case D3DPT_LINESTRIP:
        s.topology = D3D_PRIMITIVE_TOPOLOGY_LINESTRIP;
        s.topology_type = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
        s.vertices = primitives + 1;
        break;
    case D3DPT_TRIANGLELIST:
        s.topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        s.topology_type = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        s.vertices = primitives * 3;
        break;
    case D3DPT_TRIANGLESTRIP:
        s.topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
        s.topology_type = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        s.vertices = primitives + 2;
        break;
    case D3DPT_TRIANGLEFAN:
        s.topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        s.topology_type = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        s.vertices = primitives + 2;
        s.fan = true;
        break;
    default:
        return std::nullopt;
    }
    return s;
}

void fan_indices(std::uint32_t primitives, std::uint16_t* out) {
    for (std::uint32_t i = 0; i < primitives; ++i) {
        out[3 * i] = 0;
        out[3 * i + 1] = static_cast<std::uint16_t>(i + 1);
        out[3 * i + 2] = static_cast<std::uint16_t>(i + 2);
    }
}

std::expected<FixedFunction, std::string>
fixed_function(const RenderStates& states, const StageStates& stages,
               std::span<const D3DVERTEXELEMENT9> elements, bool textured) {
    const auto refused = [](std::string detail) {
        return std::unexpected("fixed-function " + std::move(detail));
    };
    FixedFunction result;
    bool position = false;
    bool diffuse = false;
    bool texcoord = false;
    bool specular = false;
    for (const auto& e : elements) {
        if (e.Stream != 0 || e.UsageIndex != 0) {
            specular =
                specular || (e.Stream != 0xff && e.Usage == D3DDECLUSAGE_COLOR);
            continue;
        }
        switch (e.Usage) {
        case D3DDECLUSAGE_POSITIONT:
            result.transformed = true;
            position = e.Type == D3DDECLTYPE_FLOAT4;
            break;
        case D3DDECLUSAGE_POSITION:
            position = e.Type == D3DDECLTYPE_FLOAT3;
            break;
        case D3DDECLUSAGE_COLOR:
            diffuse = e.Type == D3DDECLTYPE_D3DCOLOR;
            break;
        case D3DDECLUSAGE_TEXCOORD:
            texcoord = e.Type == D3DDECLTYPE_FLOAT2;
            break;
        default:
            break;
        }
    }
    if (!position || !diffuse || !texcoord) {
        return refused(std::format("vertex position={} diffuse={} texcoord={}",
                                   position, diffuse, texcoord));
    }
    const auto& s0 = stages[0];
    const auto diffuse_argument = [](DWORD argument) {
        // At stage 0 the current colour is the diffuse colour.
        return argument == D3DTA_DIFFUSE || argument == D3DTA_CURRENT;
    };
    const auto modulates = [&](DWORD operation, DWORD first, DWORD second) {
        return operation == D3DTOP_MODULATE &&
               ((first == D3DTA_TEXTURE && diffuse_argument(second)) ||
                (second == D3DTA_TEXTURE && diffuse_argument(first)));
    };
    if (!textured ||
        !modulates(s0[D3DTSS_COLOROP], s0[D3DTSS_COLORARG1],
                   s0[D3DTSS_COLORARG2]) ||
        !modulates(s0[D3DTSS_ALPHAOP], s0[D3DTSS_ALPHAARG1],
                   s0[D3DTSS_ALPHAARG2]) ||
        s0[D3DTSS_TEXCOORDINDEX] != 0 ||
        s0[D3DTSS_TEXTURETRANSFORMFLAGS] != D3DTTFF_DISABLE ||
        s0[D3DTSS_RESULTARG] == D3DTA_TEMP ||
        stages[1][D3DTSS_COLOROP] != D3DTOP_DISABLE) {
        return refused(std::format(
            "stages texture={} color={}/{}/{} alpha={}/{}/{} next={}", textured,
            s0[D3DTSS_COLOROP], s0[D3DTSS_COLORARG1], s0[D3DTSS_COLORARG2],
            s0[D3DTSS_ALPHAOP], s0[D3DTSS_ALPHAARG1], s0[D3DTSS_ALPHAARG2],
            stages[1][D3DTSS_COLOROP]));
    }
    if (!result.transformed && states[D3DRS_LIGHTING] != 0) {
        return refused("lighting");
    }
    if (states[D3DRS_FOGENABLE] != 0) {
        return refused("fog");
    }
    if (specular && states[D3DRS_SPECULARENABLE] != 0) {
        return refused("specular");
    }
    if (!result.transformed && (states[D3DRS_CLIPPLANEENABLE] & 0x3fU) != 0) {
        return refused("clip planes");
    }
    return result;
}

bool depth_only(const RenderStates& states, bool one_target) {
    return one_target && (states[D3DRS_COLORWRITEENABLE] & 0xfU) == 0 &&
           pixel_variant(states) == d3d12core::ProgramVariant::base;
}

std::string half_program(bool vertex, const RenderStates& states, DWORD fvf) {
    return std::format(
        "{} program only fvf={:x} write={:x} z={}/{} stencil={} blend={}",
        vertex ? "vertex" : "pixel", fvf, states[D3DRS_COLORWRITEENABLE],
        states[D3DRS_ZENABLE], states[D3DRS_ZWRITEENABLE],
        states[D3DRS_STENCILENABLE], states[D3DRS_ALPHABLENDENABLE]);
}

FixedVertexConstants fixed_vertex_constants(const D3DMATRIX& world,
                                            const D3DMATRIX& view,
                                            const D3DMATRIX& projection,
                                            const D3DVIEWPORT9& viewport) {
    const auto product = [](const D3DMATRIX& a, const D3DMATRIX& b) {
        D3DMATRIX r{};
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 4; ++j) {
                for (int k = 0; k < 4; ++k) {
                    r.m[i][j] += a.m[i][k] * b.m[k][j];
                }
            }
        }
        return r;
    };
    const auto all = product(product(world, view), projection);
    FixedVertexConstants c;
    for (std::size_t i = 0; i < 4; ++i) {
        for (std::size_t j = 0; j < 4; ++j) {
            c.transform[i][j] = all.m[i][j];
        }
    }
    const float range = viewport.MaxZ - viewport.MinZ;
    c.viewport = {static_cast<float>(viewport.X),
                  static_cast<float>(viewport.Y),
                  viewport.Width != 0 ? 2.0F / viewport.Width : 0.0F,
                  viewport.Height != 0 ? 2.0F / viewport.Height : 0.0F};
    c.depth = {viewport.MinZ, range > 0.0F ? 1.0F / range : 0.0F, 0.0F, 0.0F};
    return c;
}

const char kFixedFunctionHlsl[] = R"(
#ifndef D3D9_ALPHA_TEST
#define D3D9_ALPHA_TEST 0
#endif
cbuffer fixed_vertex : register(b0) {
    float4 transform[4];
    float4 view;
    float4 depth;
};
cbuffer d3d9_fixed_state : register(b2) {
    float4 d3d9_half_pixel;
    float4 d3d9_clip_planes[6];
    uint d3d9_clip_mask;
    uint d3d9_alpha_func;
    float d3d9_alpha_ref;
    uint d3d9_fog_mode;
    float4 d3d9_fog_color;
    float4 d3d9_fog_params;
};
struct Varying {
    float4 pos : SV_Position;
    float4 colour : COLOR0;
    float2 uv : TEXCOORD0;
};
Varying vsTransformed(float4 p : POSITIONT, float4 colour : COLOR0,
                      float2 uv : TEXCOORD0) {
    Varying o;
    const float w = p.w != 0.0 ? 1.0 / p.w : 1.0;
    const float x = (p.x - view.x) * view.z - 1.0;
    const float y = 1.0 - (p.y - view.y) * view.w;
    o.pos = float4(x, y, saturate((p.z - depth.x) * depth.y), 1.0) * w;
    o.pos.xy += d3d9_half_pixel.xy * o.pos.w;
    o.colour = colour;
    o.uv = uv;
    return o;
}
Varying vsPosition(float3 p : POSITION, float4 colour : COLOR0,
                   float2 uv : TEXCOORD0) {
    Varying o;
    o.pos = p.x * transform[0] + p.y * transform[1] + p.z * transform[2] +
            transform[3];
    o.pos.xy += d3d9_half_pixel.xy * o.pos.w;
    o.colour = colour;
    o.uv = uv;
    return o;
}
Texture2D<float4> image : register(t0);
SamplerState image_sampler : register(s0);
#if D3D9_ALPHA_TEST
bool alpha_pass(float alpha) {
    const uint f = d3d9_alpha_func;
    const float a = round(saturate(alpha) * 255.0);
    const float r = d3d9_alpha_ref;
    bool kept = a >= r;
    if (f == 0u || f == 8u) {
        kept = true;
    } else if (f == 1u) {
        kept = false;
    } else if (f == 2u) {
        kept = a < r;
    } else if (f == 3u) {
        kept = a == r;
    } else if (f == 4u) {
        kept = a <= r;
    } else if (f == 5u) {
        kept = a > r;
    } else if (f == 6u) {
        kept = a != r;
    }
    return kept;
}
#endif
float4 psModulate(Varying i) : SV_Target0 {
    const float4 result = image.Sample(image_sampler, i.uv) * i.colour;
#if D3D9_ALPHA_TEST
    if (!alpha_pass(result.a)) {
        discard;
    }
#endif
    return result;
}
)";

} // namespace tdur::render::d3d9dev
