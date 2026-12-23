#pragma once

// Formats and memory layouts of the D3D9 resources of our D3D9 device on
// D3D12. New platform code written for the
// project from the public Direct3D 9 and Direct3D 12 APIs; no game routine.
// Built and tested in Win32 (observation mod) and x64 (native client).
//
// Every mapping here is a new policy of this project. A format outside the
// table is refused by name at creation (`format_entry` returns nullptr).

#include <dxgiformat.h>

#include <cstdint>
#include <span>

namespace tdur::render::d3d9res {

// D3DFORMAT values of the public D3D9 headers (checked against <d3d9.h> by
// the GPU trial).
namespace d3dfmt {
inline constexpr std::uint32_t fourcc(char a, char b, char c, char d) {
    return static_cast<std::uint32_t>(static_cast<unsigned char>(a)) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(b)) << 8) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(c)) << 16) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(d)) << 24);
}
inline constexpr std::uint32_t kUnknown = 0;
inline constexpr std::uint32_t kA8R8G8B8 = 21;
inline constexpr std::uint32_t kX8R8G8B8 = 22;
inline constexpr std::uint32_t kR5G6B5 = 23;
inline constexpr std::uint32_t kX1R5G5B5 = 24;
inline constexpr std::uint32_t kA1R5G5B5 = 25;
inline constexpr std::uint32_t kA4R4G4B4 = 26;
inline constexpr std::uint32_t kA8 = 28;
inline constexpr std::uint32_t kX4R4G4B4 = 30;
inline constexpr std::uint32_t kA2B10G10R10 = 31;
inline constexpr std::uint32_t kA8B8G8R8 = 32;
inline constexpr std::uint32_t kX8B8G8R8 = 33;
inline constexpr std::uint32_t kG16R16 = 34;
inline constexpr std::uint32_t kA2R10G10B10 = 35;
inline constexpr std::uint32_t kA16B16G16R16 = 36;
inline constexpr std::uint32_t kL8 = 50;
inline constexpr std::uint32_t kA8L8 = 51;
inline constexpr std::uint32_t kV8U8 = 60;
inline constexpr std::uint32_t kQ8W8V8U8 = 63;
inline constexpr std::uint32_t kV16U16 = 64;
inline constexpr std::uint32_t kD24S8 = 75;
inline constexpr std::uint32_t kD24X8 = 77;
inline constexpr std::uint32_t kD16 = 80;
inline constexpr std::uint32_t kL16 = 81;
inline constexpr std::uint32_t kIndex16 = 101;
inline constexpr std::uint32_t kIndex32 = 102;
inline constexpr std::uint32_t kR16F = 111;
inline constexpr std::uint32_t kG16R16F = 112;
inline constexpr std::uint32_t kA16B16G16R16F = 113;
inline constexpr std::uint32_t kR32F = 114;
inline constexpr std::uint32_t kG32R32F = 115;
inline constexpr std::uint32_t kA32B32G32R32F = 116;
inline constexpr std::uint32_t kDxt1 = fourcc('D', 'X', 'T', '1');
inline constexpr std::uint32_t kDxt2 = fourcc('D', 'X', 'T', '2');
inline constexpr std::uint32_t kDxt3 = fourcc('D', 'X', 'T', '3');
inline constexpr std::uint32_t kDxt4 = fourcc('D', 'X', 'T', '4');
inline constexpr std::uint32_t kDxt5 = fourcc('D', 'X', 'T', '5');
inline constexpr std::uint32_t kIntz = fourcc('I', 'N', 'T', 'Z');
inline constexpr std::uint32_t kDf24 = fourcc('D', 'F', '2', '4');
inline constexpr std::uint32_t kNull = fourcc('N', 'U', 'L', 'L');
} // namespace d3dfmt

// Shader4ComponentMapping of a view (the value of the D3D12 macro
// D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING, checked by the GPU trial):
// 0 to 3 read a component of memory, 4 forces 0, 5 forces 1.
inline constexpr std::uint32_t kFromR = 0;
inline constexpr std::uint32_t kFromG = 1;
inline constexpr std::uint32_t kFromB = 2;
inline constexpr std::uint32_t kFromA = 3;
inline constexpr std::uint32_t kForce0 = 4;
inline constexpr std::uint32_t kForce1 = 5;
[[nodiscard]] constexpr std::uint32_t component_mapping(std::uint32_t r,
                                                        std::uint32_t g,
                                                        std::uint32_t b,
                                                        std::uint32_t a) {
    return (r & 7U) | ((g & 7U) << 3) | ((b & 7U) << 6) | ((a & 7U) << 9) |
           (1U << 12);
}
inline constexpr std::uint32_t kIdentityMapping =
    component_mapping(kFromR, kFromG, kFromB, kFromA);

enum class FormatClass : std::uint8_t { colour, block, depth };

// A D3D9 format seen through D3D12. `resource` is typeless when the views
// need another type (sRGB, depth sampled as colour).
struct FormatEntry {
    std::uint32_t d3d9 = 0;
    const char* name = "";
    DXGI_FORMAT resource = DXGI_FORMAT_UNKNOWN;
    DXGI_FORMAT view = DXGI_FORMAT_UNKNOWN;        // shader view, linear
    DXGI_FORMAT view_srgb = DXGI_FORMAT_UNKNOWN;   // shader view, sRGB
    DXGI_FORMAT target = DXGI_FORMAT_UNKNOWN;      // render target or depth
    DXGI_FORMAT target_srgb = DXGI_FORMAT_UNKNOWN; // render target, sRGB
    std::uint32_t mapping = kIdentityMapping;
    std::uint8_t unit_bytes = 0; // bytes per texel, or per 4x4 block
    std::uint8_t block = 1;      // texels per block side: 1 or 4
    FormatClass kind = FormatClass::colour;
    // X formats: memory keeps a fourth byte that sampling ignores (forced to
    // 1 by `mapping`); blending against such a target must read destination
    // alpha as one (left to the pipeline).
    bool alpha_ignored = false;
    // In the planned format list. The others are
    // the menu formats already exposed by the device.
    bool plan = false;
};

// Entry of a D3D9 format, nullptr when refused (unknown, palettised, FOURCC
// such as INTZ, DF24 or NULL, lockable depth formats, R8G8B8...).
[[nodiscard]] const FormatEntry* format_entry(std::uint32_t d3d9_format);
// Every entry of the table, in a fixed order.
[[nodiscard]] std::span<const FormatEntry> format_table();

// D3D9 index formats: R16_UINT or R32_UINT; UNKNOWN otherwise.
[[nodiscard]] DXGI_FORMAT index_format(std::uint32_t d3d9_format);

// Extent of a level, at least 1 (D3D9 halves and truncates each dimension
// independently).
[[nodiscard]] constexpr std::uint32_t level_extent(std::uint32_t size,
                                                   std::uint32_t level) {
    if (level >= 32) {
        return 1;
    }
    const std::uint32_t value = size >> level;
    return value == 0 ? 1U : value;
}

// Length of the full chain down to 1 x 1 x 1 (Levels = 0 of CreateTexture).
[[nodiscard]] std::uint32_t full_mip_count(std::uint32_t width,
                                           std::uint32_t height,
                                           std::uint32_t depth = 1);

// Units (texels or blocks) along one dimension.
[[nodiscard]] constexpr std::uint32_t units(const FormatEntry& format,
                                            std::uint32_t extent) {
    return (extent + format.block - 1U) / format.block;
}

// Pitch of a row of units as LockRect and LockBox give it: no padding, the
// natural D3D9 layout (new policy of this project: a tight pitch, which also
// serves loaders that copy a DXT level in one block).
[[nodiscard]] constexpr std::uint32_t lock_pitch(const FormatEntry& format,
                                                 std::uint32_t width) {
    return units(format, width) * format.unit_bytes;
}

// Row pitch of an upload or read-back footprint (multiple of 256 bytes).
[[nodiscard]] constexpr std::uint32_t copy_pitch(const FormatEntry& format,
                                                 std::uint32_t width) {
    return (lock_pitch(format, width) + 255U) & ~255U;
}

// Bytes of one level of one face, in the lock layout.
[[nodiscard]] constexpr std::uint64_t level_bytes(const FormatEntry& format,
                                                  std::uint32_t width,
                                                  std::uint32_t height,
                                                  std::uint32_t depth = 1) {
    return std::uint64_t{lock_pitch(format, width)} * units(format, height) *
           depth;
}

// Box of a level, in texels; `back` and `front` are slices of a volume.
struct Box {
    std::uint32_t left = 0;
    std::uint32_t top = 0;
    std::uint32_t front = 0;
    std::uint32_t right = 0;
    std::uint32_t bottom = 0;
    std::uint32_t back = 1;
};

enum class BoxCheck { ok, empty, out_of_bounds, misaligned };

// D3D9 rules for a lock box: inside the level and not empty; for block
// formats, every edge on a multiple of 4 unless it is the edge of the level.
[[nodiscard]] BoxCheck check_box(const FormatEntry& format, const Box& box,
                                 std::uint32_t width, std::uint32_t height,
                                 std::uint32_t depth);

// Byte offset of the first unit of `box` in a level laid out with
// `lock_pitch` and `slice_pitch`.
[[nodiscard]] constexpr std::uint64_t box_offset(const FormatEntry& format,
                                                 const Box& box,
                                                 std::uint32_t pitch,
                                                 std::uint64_t slice_pitch) {
    return box.front * slice_pitch +
           std::uint64_t{box.top / format.block} * pitch +
           std::uint64_t{box.left / format.block} * format.unit_bytes;
}

// D3D9 multisample type and quality to a D3D12 sample count: NONE gives 1
// (quality 0 only), 2 to 16 give that count; NONMASKABLE (1), whose meaning
// depends on the driver, and anything else give 0 (refused).
[[nodiscard]] std::uint32_t sample_count(std::uint32_t d3d9_type,
                                         std::uint32_t quality);

} // namespace tdur::render::d3d9res
