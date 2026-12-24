// GPU trial of the D3D9 resources of our D3D9 device on D3D12, on
// WARP (--warp) or on the first hardware adapter (--hardware, exit code 77
// when there is none). Never touches the game; synthetic data only. Builds
// in Win32 and x64.
//
// Sections: every format of the table uploaded then read back (bytes) and
// read by a compute shader through its view (values); DXT levels whose size
// is not a multiple of 4; cube and volume; partial locks that keep the rest;
// these three under both MANAGED policies (copy kept, the default, and no
// copy); static, MANAGED, SYSTEMMEM and dynamic buffers; DISCARD that
// renames, NOOVERWRITE that does not, locks while the GPU still reads the
// previous work (held by a fence gate); 1 027 render targets of 1024 x 1024
// created without memory; MSAA, depth and refusals by name; Reset with live
// resources; full upload ring; bytes mapped in the process; CPU memory
// beyond the 32-bit process refused; manager destroyed while the GPU runs.

#include "tdur/render/d3d9res/resources.hpp"

#include <d3d9.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace core = tdur::render::d3d12core;
namespace res = tdur::render::d3d9res;
namespace fmt = res::d3dfmt;
using core::ComPtr;

static_assert(fmt::kA8R8G8B8 == D3DFMT_A8R8G8B8 &&
              fmt::kX8R8G8B8 == D3DFMT_X8R8G8B8 &&
              fmt::kA4R4G4B4 == D3DFMT_A4R4G4B4 && fmt::kA8 == D3DFMT_A8 &&
              fmt::kL8 == D3DFMT_L8 && fmt::kA8L8 == D3DFMT_A8L8 &&
              fmt::kV8U8 == D3DFMT_V8U8 && fmt::kD24S8 == D3DFMT_D24S8 &&
              fmt::kD16 == D3DFMT_D16 && fmt::kR32F == D3DFMT_R32F &&
              fmt::kA16B16G16R16F == D3DFMT_A16B16G16R16F &&
              fmt::kA32B32G32R32F == D3DFMT_A32B32G32R32F &&
              fmt::kDxt1 == D3DFMT_DXT1 && fmt::kDxt3 == D3DFMT_DXT3 &&
              fmt::kDxt5 == D3DFMT_DXT5 && fmt::kIndex16 == D3DFMT_INDEX16 &&
              fmt::kA2R10G10B10 == D3DFMT_A2R10G10B10 &&
              fmt::kQ8W8V8U8 == D3DFMT_Q8W8V8U8 && fmt::kL16 == D3DFMT_L16);
static_assert(res::d3dlock::kReadOnly == D3DLOCK_READONLY &&
              res::d3dlock::kDiscard == D3DLOCK_DISCARD &&
              res::d3dlock::kNoOverwrite == D3DLOCK_NOOVERWRITE &&
              res::d3dlock::kDoNotWait == D3DLOCK_DONOTWAIT &&
              res::d3dlock::kNoDirtyUpdate == D3DLOCK_NO_DIRTY_UPDATE);
static_assert(res::d3dusage::kDynamic == D3DUSAGE_DYNAMIC &&
              res::d3dusage::kRenderTarget == D3DUSAGE_RENDERTARGET &&
              res::d3dusage::kDepthStencil == D3DUSAGE_DEPTHSTENCIL &&
              res::d3dusage::kWriteOnly == D3DUSAGE_WRITEONLY &&
              res::d3dusage::kAutoGenMipmap == D3DUSAGE_AUTOGENMIPMAP);
static_assert(res::kD3dErrInvalidCall == D3DERR_INVALIDCALL &&
              res::kD3dErrNotAvailable == D3DERR_NOTAVAILABLE &&
              res::kD3dErrOutOfVideoMemory == D3DERR_OUTOFVIDEOMEMORY &&
              res::kD3dErrWasStillDrawing == D3DERR_WASSTILLDRAWING);
static_assert(static_cast<std::uint32_t>(res::Pool::managed) ==
                  D3DPOOL_MANAGED &&
              static_cast<std::uint32_t>(res::Pool::system_memory) ==
                  D3DPOOL_SYSTEMMEM);

std::size_t checks = 0;
std::size_t failures = 0;

void check(bool passed, std::string_view description) {
    ++checks;
    if (!passed) {
        ++failures;
        std::cerr << "FAIL: " << description << '\n';
    }
}

std::string hr_text(HRESULT hr) {
    char text[32];
    std::snprintf(text, sizeof(text), "0x%08lX",
                  static_cast<unsigned long>(hr));
    return text;
}

template <class T> T need(core::CoreResult<T> result, const char* what) {
    if (!result) {
        throw std::runtime_error(std::string(what) + ": " +
                                 core::describe(result.error()));
    }
    return std::move(*result);
}

void need(core::CoreResult<void> result, const char* what) {
    if (!result) {
        throw std::runtime_error(std::string(what) + ": " +
                                 core::describe(result.error()));
    }
}

template <class T> T need(res::ResResult<T> result, const char* what) {
    if (!result) {
        throw std::runtime_error(std::string(what) + ": refusal " +
                                 result.error().refusal + ", " +
                                 hr_text(result.error().result) + ", cause " +
                                 hr_text(result.error().cause));
    }
    return std::move(*result);
}

void need(res::ResResult<void> result, const char* what) {
    if (!result) {
        throw std::runtime_error(std::string(what) + ": refusal " +
                                 result.error().refusal + ", " +
                                 hr_text(result.error().result));
    }
}

void need_hr(HRESULT hr, const char* what) {
    if (FAILED(hr)) {
        throw std::runtime_error(std::string(what) + " (HRESULT " +
                                 hr_text(hr) + ")");
    }
}

std::uint64_t now_us() {
    LARGE_INTEGER f{};
    LARGE_INTEGER c{};
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return static_cast<std::uint64_t>(c.QuadPart) * 1000000ULL /
           static_cast<std::uint64_t>(f.QuadPart);
}

std::uint64_t virtual_in_use() {
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    GlobalMemoryStatusEx(&status);
    return status.ullTotalVirtual - status.ullAvailVirtual;
}

// Deterministic generator (xorshift32).
struct Random {
    std::uint32_t state;
    explicit Random(std::uint32_t seed)
        : state(seed == 0 ? 0x9E3779B9U : seed) {}
    std::uint32_t next() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }
};

bool is_half_format(std::uint32_t f) {
    return f == fmt::kR16F || f == fmt::kG16R16F || f == fmt::kA16B16G16R16F;
}
bool is_float_format(std::uint32_t f) {
    return f == fmt::kR32F || f == fmt::kG32R32F || f == fmt::kA32B32G32R32F;
}

// BC colour block whose texels only use the two endpoints, endpoints with
// components at 0 or at their maximum: decoded values are exactly 0 or 1.
void colour_block(Random& r, std::byte* out) {
    static constexpr std::uint16_t kPalette[] = {0xFFFF, 0xF800, 0x07E0, 0x001F,
                                                 0x0000};
    const auto i = r.next() % 4;
    const auto j = i + 1 + r.next() % (4 - i);
    const std::uint16_t c0 = kPalette[i]; // larger value: four-colour mode
    const std::uint16_t c1 = kPalette[j];
    std::uint32_t indices = 0;
    for (int t = 0; t < 16; ++t) {
        indices |= (r.next() & 1U) << (2 * t);
    }
    std::memcpy(out, &c0, 2);
    std::memcpy(out + 2, &c1, 2);
    std::memcpy(out + 4, &indices, 4);
}

// One unit (texel or block) of synthetic data.
void fill_unit(const res::FormatEntry& f, Random& r, std::byte* out) {
    if (f.kind == res::FormatClass::block) {
        if (f.unit_bytes == 8) {
            colour_block(r, out);
            return;
        }
        if (f.view == DXGI_FORMAT_BC2_UNORM) {
            for (int k = 0; k < 8; ++k) {
                out[k] = static_cast<std::byte>(r.next());
            }
        } else {
            // BC3 alpha: alpha0 > alpha1, indices 0 or 1 only.
            auto a0 = static_cast<std::uint8_t>(1 + r.next() % 255);
            auto a1 = static_cast<std::uint8_t>(r.next() % a0);
            out[0] = static_cast<std::byte>(a0);
            out[1] = static_cast<std::byte>(a1);
            std::uint64_t bits = 0;
            for (int t = 0; t < 16; ++t) {
                bits |= std::uint64_t{r.next() & 1U} << (3 * t);
            }
            for (int k = 0; k < 6; ++k) {
                out[2 + k] = static_cast<std::byte>(bits >> (8 * k));
            }
        }
        colour_block(r, out + 8);
        return;
    }
    if (is_half_format(f.d3d9)) {
        for (int k = 0; k < f.unit_bytes / 2; ++k) {
            const std::uint32_t sign = r.next() & 1U;
            const std::uint32_t exponent = 1 + r.next() % 30;
            const std::uint32_t mantissa = r.next() & 0x3FFU;
            const auto h = static_cast<std::uint16_t>(
                (sign << 15) | (exponent << 10) | mantissa);
            std::memcpy(out + 2 * k, &h, 2);
        }
        return;
    }
    if (is_float_format(f.d3d9)) {
        for (int k = 0; k < f.unit_bytes / 4; ++k) {
            const std::uint32_t sign = r.next() & 1U;
            const std::uint32_t exponent = 64 + r.next() % 127;
            const std::uint32_t mantissa = r.next() & 0x7FFFFFU;
            const std::uint32_t v = (sign << 31) | (exponent << 23) | mantissa;
            std::memcpy(out + 4 * k, &v, 4);
        }
        return;
    }
    for (int k = 0; k < f.unit_bytes; ++k) {
        out[k] = static_cast<std::byte>(r.next());
    }
}

// A level in the lock layout (tight pitch), as the test wrote it.
struct LevelData {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t depth = 1;
    std::uint32_t pitch = 0;
    std::uint32_t rows = 0;
    std::vector<std::byte> bytes;
    [[nodiscard]] std::uint64_t slice() const {
        return std::uint64_t{pitch} * rows;
    }
};

LevelData make_level(const res::FormatEntry& f, std::uint32_t w,
                     std::uint32_t h, std::uint32_t d, std::uint32_t seed) {
    LevelData level;
    level.width = w;
    level.height = h;
    level.depth = d;
    level.pitch = res::lock_pitch(f, w);
    level.rows = res::units(f, h);
    level.bytes.resize(static_cast<std::size_t>(level.slice() * d));
    Random r(seed);
    const auto count = level.bytes.size() / f.unit_bytes;
    for (std::size_t u = 0; u < count; ++u) {
        fill_unit(f, r, level.bytes.data() + u * f.unit_bytes);
    }
    return level;
}

// Writes or compares a box of `level` through a locked pointer.
void write_box(const res::FormatEntry& f, const LevelData& level,
               const res::Box& box, const res::LockedBox& locked) {
    const auto b = f.block;
    const auto rows = res::units(f, box.bottom) - box.top / b;
    const auto bytes = (res::units(f, box.right) - box.left / b) * f.unit_bytes;
    for (std::uint32_t z = 0; z < box.back - box.front; ++z) {
        for (std::uint32_t r = 0; r < rows; ++r) {
            const auto src =
                static_cast<std::size_t>((box.front + z) * level.slice()) +
                std::size_t{box.top / b + r} * level.pitch +
                std::size_t{box.left / b} * f.unit_bytes;
            std::memcpy(locked.bits +
                            static_cast<std::size_t>(z * locked.slice_pitch) +
                            std::size_t{r} * locked.row_pitch,
                        level.bytes.data() + src, bytes);
        }
    }
}

bool same_box(const res::FormatEntry& f, const LevelData& level,
              const res::Box& box, const res::LockedBox& locked) {
    const auto b = f.block;
    const auto rows = res::units(f, box.bottom) - box.top / b;
    const auto bytes = (res::units(f, box.right) - box.left / b) * f.unit_bytes;
    for (std::uint32_t z = 0; z < box.back - box.front; ++z) {
        for (std::uint32_t r = 0; r < rows; ++r) {
            const auto src =
                static_cast<std::size_t>((box.front + z) * level.slice()) +
                std::size_t{box.top / b + r} * level.pitch +
                std::size_t{box.left / b} * f.unit_bytes;
            if (std::memcmp(
                    locked.bits +
                        static_cast<std::size_t>(z * locked.slice_pitch) +
                        std::size_t{r} * locked.row_pitch,
                    level.bytes.data() + src, bytes) != 0) {
                return false;
            }
        }
    }
    return true;
}

bool all_zero(const res::FormatEntry& f, const res::Box& box,
              const res::LockedBox& locked) {
    const auto b = f.block;
    const auto rows = res::units(f, box.bottom) - box.top / b;
    const auto bytes = (res::units(f, box.right) - box.left / b) * f.unit_bytes;
    for (std::uint32_t z = 0; z < box.back - box.front; ++z) {
        for (std::uint32_t r = 0; r < rows; ++r) {
            const auto* p = locked.bits +
                            static_cast<std::size_t>(z * locked.slice_pitch) +
                            std::size_t{r} * locked.row_pitch;
            for (std::uint32_t k = 0; k < bytes; ++k) {
                if (p[k] != std::byte{0}) {
                    return false;
                }
            }
        }
    }
    return true;
}

// Values a D3D9 sampler reads (public D3D9 format rules, D3D10 SNORM rule).
float half_to_float(std::uint16_t h) {
    const std::uint32_t sign = (h >> 15) & 1U;
    const std::uint32_t exponent = (h >> 10) & 31U;
    const std::uint32_t mantissa = h & 0x3FFU;
    std::uint32_t bits = 0;
    if (exponent == 0) {
        bits = sign << 31; // the generator makes no denormal
    } else {
        bits = (sign << 31) | ((exponent + 112) << 23) | (mantissa << 13);
    }
    float f = 0;
    std::memcpy(&f, &bits, 4);
    return f;
}
float unorm(std::uint32_t v, std::uint32_t bits) {
    return static_cast<float>(v) / static_cast<float>((1U << bits) - 1);
}
float snorm(std::int32_t v, std::uint32_t bits) {
    const float scale = static_cast<float>((1 << (bits - 1)) - 1);
    return std::max(static_cast<float>(v) / scale, -1.0F);
}

using Texel = std::array<float, 4>;

Texel bc_colour(const std::byte* block, std::uint32_t tx, std::uint32_t ty) {
    std::uint16_t c[2];
    std::uint32_t indices = 0;
    std::memcpy(c, block, 4);
    std::memcpy(&indices, block + 4, 4);
    const auto index = (indices >> (2 * (ty * 4 + tx))) & 3U;
    const auto v = c[index & 1U];
    return {((v >> 11) & 31U) != 0 ? 1.0F : 0.0F,
            ((v >> 5) & 63U) != 0 ? 1.0F : 0.0F, (v & 31U) != 0 ? 1.0F : 0.0F,
            1.0F};
}

Texel expected(const res::FormatEntry& f, const LevelData& level,
               std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    const auto b = f.block;
    const std::byte* p =
        level.bytes.data() + static_cast<std::size_t>(z * level.slice()) +
        std::size_t{y / b} * level.pitch + std::size_t{x / b} * f.unit_bytes;
    std::uint8_t u8[16];
    std::memcpy(u8, p, f.unit_bytes);
    auto u16 = [&](int i) {
        std::uint16_t v;
        std::memcpy(&v, p + 2 * i, 2);
        return v;
    };
    auto i16 = [&](int i) {
        std::int16_t v;
        std::memcpy(&v, p + 2 * i, 2);
        return v;
    };
    auto u32 = [&](int i) {
        std::uint32_t v;
        std::memcpy(&v, p + 4 * i, 4);
        return v;
    };
    auto f32 = [&](int i) {
        float v;
        std::memcpy(&v, p + 4 * i, 4);
        return v;
    };
    const auto s8 = [&](int i) { return static_cast<std::int8_t>(u8[i]); };
    switch (f.d3d9) {
    case fmt::kA8R8G8B8:
        return {unorm(u8[2], 8), unorm(u8[1], 8), unorm(u8[0], 8),
                unorm(u8[3], 8)};
    case fmt::kX8R8G8B8:
        return {unorm(u8[2], 8), unorm(u8[1], 8), unorm(u8[0], 8), 1.0F};
    case fmt::kR5G6B5: {
        const auto v = u16(0);
        return {unorm(v >> 11, 5), unorm((v >> 5) & 63U, 6), unorm(v & 31U, 5),
                1.0F};
    }
    case fmt::kA1R5G5B5:
    case fmt::kX1R5G5B5: {
        const auto v = u16(0);
        return {unorm((v >> 10) & 31U, 5), unorm((v >> 5) & 31U, 5),
                unorm(v & 31U, 5),
                f.d3d9 == fmt::kA1R5G5B5 ? static_cast<float>(v >> 15) : 1.0F};
    }
    case fmt::kA4R4G4B4:
    case fmt::kX4R4G4B4: {
        const auto v = u16(0);
        return {unorm((v >> 8) & 15U, 4), unorm((v >> 4) & 15U, 4),
                unorm(v & 15U, 4),
                f.d3d9 == fmt::kA4R4G4B4 ? unorm(v >> 12, 4) : 1.0F};
    }
    case fmt::kA8:
        return {0.0F, 0.0F, 0.0F, unorm(u8[0], 8)};
    case fmt::kA2B10G10R10: {
        const auto v = u32(0);
        return {unorm(v & 1023U, 10), unorm((v >> 10) & 1023U, 10),
                unorm((v >> 20) & 1023U, 10), unorm(v >> 30, 2)};
    }
    case fmt::kA2R10G10B10: {
        const auto v = u32(0);
        return {unorm((v >> 20) & 1023U, 10), unorm((v >> 10) & 1023U, 10),
                unorm(v & 1023U, 10), unorm(v >> 30, 2)};
    }
    case fmt::kA8B8G8R8:
        return {unorm(u8[0], 8), unorm(u8[1], 8), unorm(u8[2], 8),
                unorm(u8[3], 8)};
    case fmt::kX8B8G8R8:
        return {unorm(u8[0], 8), unorm(u8[1], 8), unorm(u8[2], 8), 1.0F};
    case fmt::kG16R16:
        return {unorm(u16(0), 16), unorm(u16(1), 16), 1.0F, 1.0F};
    case fmt::kA16B16G16R16:
        return {unorm(u16(0), 16), unorm(u16(1), 16), unorm(u16(2), 16),
                unorm(u16(3), 16)};
    case fmt::kL8: {
        const auto l = unorm(u8[0], 8);
        return {l, l, l, 1.0F};
    }
    case fmt::kA8L8: {
        const auto l = unorm(u8[0], 8);
        return {l, l, l, unorm(u8[1], 8)};
    }
    case fmt::kL16: {
        const auto l = unorm(u16(0), 16);
        return {l, l, l, 1.0F};
    }
    case fmt::kV8U8:
        return {snorm(s8(0), 8), snorm(s8(1), 8), 1.0F, 1.0F};
    case fmt::kQ8W8V8U8:
        return {snorm(s8(0), 8), snorm(s8(1), 8), snorm(s8(2), 8),
                snorm(s8(3), 8)};
    case fmt::kV16U16:
        return {snorm(i16(0), 16), snorm(i16(1), 16), 1.0F, 1.0F};
    case fmt::kR16F:
        return {half_to_float(u16(0)), 1.0F, 1.0F, 1.0F};
    case fmt::kG16R16F:
        return {half_to_float(u16(0)), half_to_float(u16(1)), 1.0F, 1.0F};
    case fmt::kA16B16G16R16F:
        return {half_to_float(u16(0)), half_to_float(u16(1)),
                half_to_float(u16(2)), half_to_float(u16(3))};
    case fmt::kR32F:
        return {f32(0), 1.0F, 1.0F, 1.0F};
    case fmt::kG32R32F:
        return {f32(0), f32(1), 1.0F, 1.0F};
    case fmt::kA32B32G32R32F:
        return {f32(0), f32(1), f32(2), f32(3)};
    default:
        break;
    }
    if (f.kind == res::FormatClass::block) {
        const auto tx = x % 4;
        const auto ty = y % 4;
        if (f.unit_bytes == 8) {
            return bc_colour(p, tx, ty);
        }
        Texel t = bc_colour(p + 8, tx, ty);
        if (f.view == DXGI_FORMAT_BC2_UNORM) {
            std::uint64_t alpha = 0;
            std::memcpy(&alpha, p, 8);
            t[3] = unorm(static_cast<std::uint32_t>(
                             (alpha >> (4 * (ty * 4 + tx))) & 15U),
                         4);
        } else {
            std::uint64_t bits = 0;
            std::memcpy(&bits, p + 2, 6);
            const auto index = (bits >> (3 * (ty * 4 + tx))) & 7U;
            t[3] = unorm(index == 0 ? u8[0] : u8[1], 8);
        }
        return t;
    }
    return {0, 0, 0, 0};
}

bool close_enough(const Texel& got, const Texel& want) {
    for (int c = 0; c < 4; ++c) {
        const float tolerance = 1e-6F + 1e-6F * std::fabs(want[c]);
        if (!(std::fabs(got[c] - want[c]) <= tolerance)) {
            return false;
        }
    }
    return true;
}

// Fence gate: the queue waits on it, so GPU work submitted after `close`
// stays pending until `open` (CPU signal).
class Gate {
  public:
    explicit Gate(core::CoreDevice& device) : device_(device) {
        need_hr(device.device()->CreateFence(0, D3D12_FENCE_FLAG_NONE,
                                             IID_PPV_ARGS(&fence_)),
                "CreateFence(gate)");
    }
    ~Gate() { open(); }
    void close() {
        ++value_;
        need_hr(device_.queue()->Wait(fence_.Get(), value_), "Queue::Wait");
        closed_ = true;
    }
    void open() {
        if (closed_) {
            fence_->Signal(value_);
            closed_ = false;
        }
    }

  private:
    core::CoreDevice& device_;
    ComPtr<ID3D12Fence> fence_;
    std::uint64_t value_ = 0;
    bool closed_ = false;
};

ComPtr<ID3D12Resource> plain_buffer(ID3D12Device* device, D3D12_HEAP_TYPE type,
                                    std::uint64_t bytes,
                                    D3D12_RESOURCE_FLAGS flags,
                                    D3D12_RESOURCE_STATES state) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = type;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;
    ComPtr<ID3D12Resource> buffer;
    need_hr(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                            state, nullptr,
                                            IID_PPV_ARGS(&buffer)),
            "CreateCommittedResource(test buffer)");
    return buffer;
}

std::vector<std::byte> map_bytes(ID3D12Resource* buffer, std::size_t bytes) {
    void* mapped = nullptr;
    const D3D12_RANGE whole{0, bytes};
    need_hr(buffer->Map(0, &whole, &mapped), "Map(test readback)");
    std::vector<std::byte> out(bytes);
    std::memcpy(out.data(), mapped, bytes);
    const D3D12_RANGE nothing{0, 0};
    buffer->Unmap(0, &nothing);
    return out;
}

// Compute shader that loads texels through a view (with its component
// mapping) and writes them out: the GPU's own reading of the uploads.
constexpr char kProbeSource[] = R"(
#if KIND == 0
Texture2D<float4> tex : register(t0);
#elif KIND == 1
Texture2DArray<float4> tex : register(t0);
#else
Texture3D<float4> tex : register(t0);
#endif
StructuredBuffer<uint4> probes : register(t1);
RWStructuredBuffer<float4> results : register(u0);
[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint count, stride;
    probes.GetDimensions(count, stride);
    if (id.x >= count) {
        return;
    }
    uint4 p = probes[id.x];
#if KIND == 0
    results[id.x] = tex.Load(int3(p.x, p.y, p.w));
#else
    results[id.x] = tex.Load(int4(p.x, p.y, p.z, p.w));
#endif
}
)";

struct Probe {
    std::uint32_t x = 0;
    std::uint32_t y = 0;
    std::uint32_t z = 0; // array slice (cube face) or volume slice
    std::uint32_t mip = 0;
};

class Prober {
  public:
    static constexpr std::uint32_t kMaxProbes = 1024;

    explicit Prober(core::CoreDevice& core) : core_(core) {
        auto* device = core.device();
        std::array<D3D12_DESCRIPTOR_RANGE, 1> range{};
        range[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        range[0].NumDescriptors = 1;
        std::array<D3D12_ROOT_PARAMETER, 3> params{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[0].DescriptorTable.NumDescriptorRanges = 1;
        params[0].DescriptorTable.pDescriptorRanges = range.data();
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[1].Descriptor.ShaderRegister = 1;
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        params[2].Descriptor.ShaderRegister = 0;
        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = static_cast<UINT>(params.size());
        desc.pParameters = params.data();
        ComPtr<ID3DBlob> blob;
        ComPtr<ID3DBlob> errors;
        need_hr(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1,
                                            &blob, &errors),
                "D3D12SerializeRootSignature(probe)");
        need_hr(device->CreateRootSignature(0, blob->GetBufferPointer(),
                                            blob->GetBufferSize(),
                                            IID_PPV_ARGS(&root_)),
                "CreateRootSignature(probe)");
        for (int kind = 0; kind < 3; ++kind) {
            const char value[2] = {static_cast<char>('0' + kind), 0};
            const D3D_SHADER_MACRO defines[] = {{"KIND", value},
                                                {nullptr, nullptr}};
            ComPtr<ID3DBlob> code;
            const HRESULT hr =
                D3DCompile(kProbeSource, sizeof(kProbeSource) - 1, "probe",
                           defines, nullptr, "main", "cs_5_0",
                           D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
            if (FAILED(hr) && errors) {
                std::cerr << static_cast<const char*>(
                                 errors->GetBufferPointer())
                          << '\n';
            }
            need_hr(hr, "D3DCompile(probe)");
            D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
            pso.pRootSignature = root_.Get();
            pso.CS = {code->GetBufferPointer(), code->GetBufferSize()};
            need_hr(
                device->CreateComputePipelineState(
                    &pso, IID_PPV_ARGS(&pso_[static_cast<std::size_t>(kind)])),
                "CreateComputePipelineState(probe)");
        }
        D3D12_DESCRIPTOR_HEAP_DESC heap{};
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heap.NumDescriptors = 1;
        heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        need_hr(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&heap_)),
                "CreateDescriptorHeap(probe)");
        probes_ = plain_buffer(device, D3D12_HEAP_TYPE_UPLOAD, kMaxProbes * 16,
                               D3D12_RESOURCE_FLAG_NONE,
                               D3D12_RESOURCE_STATE_GENERIC_READ);
        results_ =
            plain_buffer(device, D3D12_HEAP_TYPE_DEFAULT, kMaxProbes * 16,
                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                         D3D12_RESOURCE_STATE_COMMON);
        readback_ = plain_buffer(device, D3D12_HEAP_TYPE_READBACK,
                                 kMaxProbes * 16, D3D12_RESOURCE_FLAG_NONE,
                                 D3D12_RESOURCE_STATE_COPY_DEST);
    }

    // kind 0: 2D view of the texture; 1: cube read as a 2D array; 2: volume.
    std::vector<Texel> run(res::ResourceManager& m, res::CommandPort& port,
                           res::Texture& texture,
                           const std::vector<Probe>& probes, int kind) {
        const auto count = static_cast<UINT>(probes.size());
        if (count == 0 || count > kMaxProbes) {
            throw std::runtime_error("probe count");
        }
        need(m.require(texture, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
             "probe texture state");
        m.flush_barriers();
        auto view = texture.srv_desc(false);
        if (kind == 1) {
            view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
            view.Texture2DArray = {};
            view.Texture2DArray.MipLevels = texture.levels();
            view.Texture2DArray.ArraySize = texture.faces();
        }
        core_.device()->CreateShaderResourceView(
            texture.resource(), &view,
            heap_->GetCPUDescriptorHandleForHeapStart());
        void* mapped = nullptr;
        const D3D12_RANGE none{0, 0};
        need_hr(probes_->Map(0, &none, &mapped), "Map(probes)");
        std::memcpy(mapped, probes.data(), probes.size() * sizeof(Probe));
        probes_->Unmap(0, nullptr);
        auto* list = port.list();
        list->SetComputeRootSignature(root_.Get());
        ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetComputeRootDescriptorTable(
            0, heap_->GetGPUDescriptorHandleForHeapStart());
        list->SetComputeRootShaderResourceView(1,
                                               probes_->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            2, results_->GetGPUVirtualAddress());
        list->SetPipelineState(pso_[static_cast<std::size_t>(kind)].Get());
        list->Dispatch((count + 63) / 64, 1, 1);
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = results_.Get();
        barrier.Transition.Subresource =
            D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        list->ResourceBarrier(1, &barrier);
        list->CopyBufferRegion(readback_.Get(), 0, results_.Get(), 0,
                               std::uint64_t{count} * 16);
        const auto fence = need(m.submit(), "probe submit");
        need(core_.wait(fence), "probe wait");
        const auto bytes = map_bytes(readback_.Get(), std::size_t{count} * 16);
        std::vector<Texel> texels(count);
        std::memcpy(texels.data(), bytes.data(), bytes.size());
        return texels;
    }

  private:
    core::CoreDevice& core_;
    ComPtr<ID3D12RootSignature> root_;
    std::array<ComPtr<ID3D12PipelineState>, 3> pso_;
    ComPtr<ID3D12DescriptorHeap> heap_;
    ComPtr<ID3D12Resource> probes_;
    ComPtr<ID3D12Resource> results_;
    ComPtr<ID3D12Resource> readback_;
};

// Probes of a level: corners, centre, last texel of a partial block, and a
// few pseudo-random texels.
void add_probes(std::vector<Probe>& out, std::uint32_t w, std::uint32_t h,
                std::uint32_t z, std::uint32_t mip, std::uint32_t seed) {
    out.push_back({0, 0, z, mip});
    out.push_back({w - 1, 0, z, mip});
    out.push_back({0, h - 1, z, mip});
    out.push_back({w - 1, h - 1, z, mip});
    out.push_back({w / 2, h / 2, z, mip});
    Random r(seed);
    for (int k = 0; k < 3; ++k) {
        out.push_back({r.next() % w, r.next() % h, z, mip});
    }
}

struct Context {
    core::CoreDevice& core;
    res::CommandPort& port;
    Prober& prober;
    bool warp = false;
};

// Probes `texture` against the data of each subresource; returns the number
// of probes that matched and counts one check per texture.
void probe_texture(Context& c, res::ResourceManager& m, res::Texture& texture,
                   const std::vector<LevelData>& data, std::uint32_t seed,
                   std::string_view what) {
    const auto& f = texture.format();
    const int kind = texture.desc().kind == res::TextureKind::cube     ? 1
                     : texture.desc().kind == res::TextureKind::volume ? 2
                                                                       : 0;
    std::vector<Probe> probes;
    std::vector<Texel> want;
    for (std::uint32_t face = 0; face < texture.faces(); ++face) {
        for (std::uint32_t level = 0; level < texture.levels(); ++level) {
            const auto& d = data[texture.subresource(level, face)];
            const auto first = probes.size();
            for (std::uint32_t z = 0; z < d.depth;
                 z += std::max(d.depth - 1, 1U)) {
                add_probes(probes, d.width, d.height, kind == 2 ? z : face,
                           level, seed + level * 7 + face * 131 + z);
                if (d.depth == 1) {
                    break;
                }
            }
            for (auto i = first; i < probes.size(); ++i) {
                want.push_back(expected(f, d, probes[i].x, probes[i].y,
                                        kind == 2 ? probes[i].z : 0));
            }
        }
    }
    const auto got = c.prober.run(m, c.port, texture, probes, kind);
    std::size_t matched = 0;
    for (std::size_t i = 0; i < got.size(); ++i) {
        if (close_enough(got[i], want[i])) {
            ++matched;
        } else if (matched + 4 > i) {
            std::cerr << "  " << f.name << " probe (" << probes[i].x << ", "
                      << probes[i].y << ", " << probes[i].z << ") mip "
                      << probes[i].mip << ": got " << got[i][0] << ' '
                      << got[i][1] << ' ' << got[i][2] << ' ' << got[i][3]
                      << ", want " << want[i][0] << ' ' << want[i][1] << ' '
                      << want[i][2] << ' ' << want[i][3] << '\n';
        }
    }
    check(matched == got.size(),
          std::string(what) + ": GPU reads the uploaded values through the " +
              "view (" + std::to_string(matched) + "/" +
              std::to_string(got.size()) + ")");
}

// Fills every subresource through lock and unlock; returns the data written.
std::vector<LevelData> fill_texture(res::Texture& texture, std::uint32_t seed,
                                    bool expect_zero, std::string_view what) {
    const auto& f = texture.format();
    std::vector<LevelData> data(texture.subresource_count());
    bool zero = true;
    for (std::uint32_t face = 0; face < texture.faces(); ++face) {
        for (std::uint32_t level = 0; level < texture.levels(); ++level) {
            const auto sub = texture.subresource(level, face);
            data[sub] = make_level(
                f, texture.level_width(level), texture.level_height(level),
                texture.level_depth(level), seed + sub * 977);
            const res::Box whole{
                0, 0, 0, data[sub].width, data[sub].height, data[sub].depth};
            const auto locked =
                need(texture.lock(level, face, nullptr, 0), "lock for upload");
            zero = zero && all_zero(f, whole, locked);
            write_box(f, data[sub], whole, locked);
            need(texture.unlock(level, face), "unlock upload");
        }
    }
    if (expect_zero) {
        check(zero, std::string(what) + ": a new texture locks as zeros");
    }
    return data;
}

bool read_back_equal(res::Texture& texture,
                     const std::vector<LevelData>& data) {
    const auto& f = texture.format();
    bool equal = true;
    for (std::uint32_t face = 0; face < texture.faces(); ++face) {
        for (std::uint32_t level = 0; level < texture.levels(); ++level) {
            const auto sub = texture.subresource(level, face);
            const res::Box whole{
                0, 0, 0, data[sub].width, data[sub].height, data[sub].depth};
            const auto locked = need(
                texture.lock(level, face, nullptr, res::d3dlock::kReadOnly),
                "read-only lock");
            equal = equal && same_box(f, data[sub], whole, locked);
            need(texture.unlock(level, face), "unlock read-only");
        }
    }
    return equal;
}

// MANAGED textures keep their CPU copy (default policy) or not.
bool keeps_copy(const res::ResourceManager& m) {
    return !m.policy().managed_textures_without_copy;
}

std::string mode_tag(const res::ResourceManager& m) {
    return keeps_copy(m) ? " [copy]" : "";
}

// Box of a subresource read by the manager (from the CPU copy when the
// texture keeps one, from the GPU otherwise), compared with the data.
bool manager_box_equal(res::ResourceManager& m, res::Texture& texture,
                       std::uint32_t sub, const LevelData& level,
                       const res::Box& box) {
    const auto& f = texture.format();
    const auto b = f.block;
    const auto rows = res::units(f, box.bottom) - box.top / b;
    const auto pitch = (res::units(f, box.right) - box.left / b) * f.unit_bytes;
    const auto slice = std::uint64_t{pitch} * rows;
    std::vector<std::byte> out(
        static_cast<std::size_t>(slice * (box.back - box.front)));
    need(m.read_back(texture, sub, box, out.data(), pitch, slice),
         "manager read back");
    return same_box(f, level, box, res::LockedBox{out.data(), pitch, slice});
}

bool manager_read_back_equal(res::ResourceManager& m, res::Texture& texture,
                             const std::vector<LevelData>& data) {
    bool equal = true;
    for (std::uint32_t face = 0; face < texture.faces(); ++face) {
        for (std::uint32_t level = 0; level < texture.levels(); ++level) {
            const auto sub = texture.subresource(level, face);
            const res::Box whole{
                0, 0, 0, data[sub].width, data[sub].height, data[sub].depth};
            equal =
                equal && manager_box_equal(m, texture, sub, data[sub], whole);
        }
    }
    return equal;
}

// Section: every format, uploaded, read back and read by the GPU.
void formats(Context& c, res::ResourceManager& m) {
    const bool copy = keeps_copy(m);
    std::uint32_t tested = 0;
    std::uint32_t skipped = 0;
    for (const auto& f : res::format_table()) {
        if (f.kind == res::FormatClass::depth) {
            continue;
        }
        const bool block = f.kind == res::FormatClass::block;
        res::TextureDesc desc;
        desc.width = block ? 64 : 37;
        desc.height = block ? 32 : 19;
        desc.levels = 0;
        desc.format = f.d3d9;
        desc.pool = res::Pool::managed;
        auto created = m.create_texture(desc);
        if (!created) {
            const bool adapter = std::string_view(created.error().refusal) ==
                                 res::refusal::kFormatAdapter;
            check(adapter, std::string(f.name) +
                               ": only an adapter refusal may skip a format");
            std::cout << "  " << f.name << ": refused by the adapter\n";
            ++skipped;
            continue;
        }
        auto& texture = **created;
        const std::string name = std::string(f.name) + mode_tag(m);
        check(texture.has_shadow() == copy &&
                  texture.levels() == (block ? 7U : 6U),
              name + (copy ? ": MANAGED with its copy, full chain"
                           : ": MANAGED without copy, full chain"));
        const auto seed = f.d3d9 * 2654435761U;
        auto data = fill_texture(texture, seed, true, name);
        const auto readbacks = m.stats().readbacks;
        check(read_back_equal(texture, data),
              name + ": every level read back bit for bit");
        check(m.stats().readbacks == readbacks + (copy ? 0U : texture.levels()),
              name + (copy ? ": read-only locks read the copy, not the GPU"
                           : ": read-only locks read the GPU back"));
        check(manager_read_back_equal(m, texture, data),
              name + ": every level read back by the manager");
        probe_texture(c, m, texture, data, seed, name);

        // Partial lock of level 0: shows the uploaded bytes, keeps the rest.
        const res::Box box = block ? res::Box{16, 8, 0, 48, 24, 1}
                                   : res::Box{5, 3, 0, 21, 11, 1};
        auto locked = need(texture.lock(0, 0, &box, 0), "partial lock");
        check(same_box(f, data[0], box, locked),
              name + ": partial lock shows the current contents");
        auto patch =
            make_level(f, data[0].width, data[0].height, 1, seed ^ 0xA5A5A5A5U);
        write_box(f, patch, box, locked);
        need(texture.unlock(0, 0), "partial unlock");
        // Expected level 0: the patch inside the box, the data outside.
        auto merged = data[0];
        {
            const auto b = f.block;
            const auto rows = res::units(f, box.bottom) - box.top / b;
            const auto bytes =
                (res::units(f, box.right) - box.left / b) * f.unit_bytes;
            for (std::uint32_t r = 0; r < rows; ++r) {
                const auto at = std::size_t{box.top / b + r} * merged.pitch +
                                std::size_t{box.left / b} * f.unit_bytes;
                std::memcpy(merged.bytes.data() + at, patch.bytes.data() + at,
                            bytes);
            }
        }
        data[0] = merged;
        check(read_back_equal(texture, data),
              name + ": partial update keeps the rest of the level");
        check(manager_box_equal(m, texture, 0, data[0], box),
              name + ": the manager reads the updated box back");
        probe_texture(c, m, texture, data, seed + 1,
                      name + " after the partial update");
        ++tested;
    }
    std::cout << "formats" << mode_tag(m) << ": " << tested << " tested, "
              << skipped << " refused by the adapter\n";
}

// Section: DXT levels whose size is not a multiple of 4.
void unaligned_blocks(Context& c, res::ResourceManager& m) {
    struct Case {
        std::uint32_t format;
        std::uint32_t width;
        std::uint32_t height;
    };
    const Case cases[] = {{fmt::kDxt1, 6, 6},
                          {fmt::kDxt5, 2, 2},
                          {fmt::kDxt3, 10, 5},
                          {fmt::kDxt1, 1, 1}};
    std::cout << "unaligned block textures" << mode_tag(m) << ": "
              << (m.unaligned_blocks() ? "supported" : "not supported")
              << " by the adapter\n";
    for (const auto& k : cases) {
        res::TextureDesc desc;
        desc.width = k.width;
        desc.height = k.height;
        desc.levels = 0;
        desc.format = k.format;
        desc.pool = res::Pool::managed;
        const std::string name =
            std::string(res::format_entry(k.format)->name) + " " +
            std::to_string(k.width) + "x" + std::to_string(k.height) +
            mode_tag(m);
        auto created = m.create_texture(desc);
        if (!m.unaligned_blocks()) {
            check(!created && std::string_view(created.error().refusal) ==
                                  res::refusal::kBlockUnaligned,
                  name + ": refused by name without adapter support");
            continue;
        }
        if (!created) {
            check(false, name + ": created");
            continue;
        }
        auto& texture = **created;
        check(texture.has_shadow() == keeps_copy(m),
              name + ": CPU copy as the policy says");
        const auto seed = k.width * 7919U + k.height;
        auto data = fill_texture(texture, seed, true, name);
        check(read_back_equal(texture, data),
              name + ": every level read back bit for bit");
        check(manager_read_back_equal(m, texture, data),
              name + ": every level read back by the manager");
        probe_texture(c, m, texture, data, seed, name);
        if (k.width == 10) {
            // Box reaching the right and bottom edges off a block.
            const res::Box box{8, 4, 0, 10, 5, 1};
            const auto& f = texture.format();
            auto locked = need(texture.lock(0, 0, &box, 0), "edge lock");
            check(same_box(f, data[0], box, locked),
                  name + ": edge box shows the current block");
            auto patch = make_level(f, 10, 5, 1, seed + 1);
            write_box(f, patch, box, locked);
            need(texture.unlock(0, 0), "edge unlock");
            const auto at = std::size_t{1} * data[0].pitch + 2 * f.unit_bytes;
            std::memcpy(data[0].bytes.data() + at, patch.bytes.data() + at,
                        f.unit_bytes);
            check(read_back_equal(texture, data),
                  name + ": edge block replaced, rest kept");
            check(manager_box_equal(m, texture, 0, data[0], box),
                  name + ": the manager reads the edge block back");
            probe_texture(c, m, texture, data, seed + 2, name + " after edge");
        }
    }
}

// Section: cube and volume.
void cube_and_volume(Context& c, res::ResourceManager& m) {
    const std::string tag = mode_tag(m);
    {
        res::TextureDesc desc;
        desc.kind = res::TextureKind::cube;
        desc.width = 16;
        desc.height = 16;
        desc.levels = 0;
        desc.format = fmt::kA8R8G8B8;
        desc.pool = res::Pool::managed;
        auto texture = need(m.create_texture(desc), "cube");
        check(texture->faces() == 6 && texture->levels() == 5 &&
                  texture->subresource_count() == 30 &&
                  texture->has_shadow() == keeps_copy(m),
              "cube" + tag + ": 6 faces of 5 levels");
        auto data = fill_texture(*texture, 4242, true, "cube" + tag);
        check(read_back_equal(*texture, data),
              "cube" + tag + ": every face and level read back");
        check(manager_read_back_equal(m, *texture, data),
              "cube" + tag + ": every face and level read by the manager");
        // Box of level 1 of face 3: offsets face, then level, then box.
        const auto sub = texture->subresource(1, 3);
        check(manager_box_equal(m, *texture, sub, data[sub],
                                res::Box{2, 1, 0, 6, 7, 1}),
              "cube" + tag + ": box of one face and level read back");
        probe_texture(c, m, *texture, data, 4242, "cube" + tag);
        const auto srv = texture->srv_desc(false);
        check(srv.ViewDimension == D3D12_SRV_DIMENSION_TEXTURECUBE &&
                  srv.TextureCube.MipLevels == 5,
              "cube" + tag + ": cube view");
    }
    {
        res::TextureDesc desc;
        desc.kind = res::TextureKind::volume;
        desc.width = 8;
        desc.height = 8;
        desc.depth = 4;
        desc.levels = 0;
        desc.format = fmt::kA8R8G8B8;
        desc.pool = res::Pool::managed;
        auto texture = need(m.create_texture(desc), "volume");
        check(texture->levels() == 4 && texture->level_depth(1) == 2 &&
                  texture->level_depth(3) == 1 &&
                  texture->has_shadow() == keeps_copy(m),
              "volume" + tag + ": 4 levels, depth halved");
        auto data = fill_texture(*texture, 777, true, "volume" + tag);
        check(read_back_equal(*texture, data),
              "volume" + tag + ": every level read back");
        check(manager_read_back_equal(m, *texture, data),
              "volume" + tag + ": every level read by the manager");
        probe_texture(c, m, *texture, data, 777, "volume" + tag);
        const res::Box box{1, 2, 1, 7, 8, 3};
        const auto& f = texture->format();
        auto locked = need(texture->lock(0, 0, &box, 0), "volume box lock");
        check(same_box(f, data[0], box, locked),
              "volume" + tag + ": box lock shows the current slices");
        auto patch = make_level(f, 8, 8, 4, 778);
        write_box(f, patch, box, locked);
        need(texture->unlock(0, 0), "volume box unlock");
        for (std::uint32_t z = box.front; z < box.back; ++z) {
            for (std::uint32_t y = box.top; y < box.bottom; ++y) {
                const auto at = static_cast<std::size_t>(z * data[0].slice()) +
                                std::size_t{y} * data[0].pitch +
                                std::size_t{box.left} * 4;
                std::memcpy(data[0].bytes.data() + at, patch.bytes.data() + at,
                            std::size_t{box.right - box.left} * 4);
            }
        }
        check(read_back_equal(*texture, data),
              "volume" + tag + ": box update keeps the other texels");
        check(manager_box_equal(m, *texture, 0, data[0], box),
              "volume" + tag + ": the manager reads the box back");
        // The GPU reads the updated slices 1 and 2 (the copy alone is not
        // proof when the texture keeps one).
        std::vector<Probe> inside;
        std::vector<Texel> want;
        const std::uint32_t xs[] = {1, 6, 3};
        const std::uint32_t ys[] = {2, 7, 5};
        for (std::uint32_t z = box.front; z < box.back; ++z) {
            for (std::size_t k = 0; k < 3; ++k) {
                inside.push_back({xs[k], ys[k], z, 0});
                want.push_back(expected(f, data[0], xs[k], ys[k], z));
            }
        }
        const auto got = c.prober.run(m, c.port, *texture, inside, 2);
        bool gpu_same = got.size() == want.size();
        for (std::size_t i = 0; gpu_same && i < got.size(); ++i) {
            gpu_same = close_enough(got[i], want[i]);
        }
        check(gpu_same, "volume" + tag + ": the GPU reads the updated slices");
        const res::Box flat{0, 0, 1, 8, 8, 2};
        check(!texture->lock(0, 0, &flat, 0) ? false : true,
              "volume" + tag + ": one-slice box accepted");
        need(texture->unlock(0, 0), "volume slice unlock");
    }
}

// Section: MANAGED texture with its CPU copy (default policy).
void shadow_texture(Context& c, res::ResourceManager& m) {
    res::TextureDesc desc;
    desc.width = 64;
    desc.height = 64;
    desc.levels = 0;
    desc.format = fmt::kA8R8G8B8;
    desc.pool = res::Pool::managed;
    auto texture = need(m.create_texture(desc), "shadow texture");
    check(texture->has_shadow(), "default policy: MANAGED keeps a copy");
    auto data = fill_texture(*texture, 99, true, "shadow");
    const auto readbacks = m.stats().readbacks;
    check(read_back_equal(*texture, data), "shadow: read from the copy");
    check(m.stats().readbacks == readbacks,
          "shadow: read-only locks never wait for the GPU");
    probe_texture(c, m, *texture, data, 99, "shadow");
}

// Section: buffers.
std::vector<std::byte> pattern(std::size_t bytes, std::uint32_t seed) {
    std::vector<std::byte> out(bytes);
    Random r(seed);
    for (auto& b : out) {
        b = static_cast<std::byte>(r.next());
    }
    return out;
}

std::vector<std::byte> gpu_buffer_bytes(Context& c, res::ResourceManager& m,
                                        res::Buffer& buffer) {
    const auto bytes = buffer.desc().bytes;
    auto readback =
        plain_buffer(c.core.device(), D3D12_HEAP_TYPE_READBACK, bytes,
                     D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    m.require(buffer, D3D12_RESOURCE_STATE_COPY_SOURCE);
    m.flush_barriers();
    c.port.list()->CopyBufferRegion(readback.Get(), 0, buffer.resource(),
                                    buffer.resource_offset(), bytes);
    const auto fence = need(m.submit(), "buffer readback submit");
    need(c.core.wait(fence), "buffer readback wait");
    return map_bytes(readback.Get(), bytes);
}

void buffers(Context& c, res::ResourceManager& m) {
    constexpr std::uint32_t kBytes = 100000;
    res::BufferDesc desc;
    desc.bytes = kBytes;
    desc.usage = res::d3dusage::kWriteOnly;
    auto vb = need(m.create_buffer(desc), "static buffer");
    check(!vb->dynamic() && !vb->has_shadow() && vb->gpu_address() != 0,
          "static buffer in video memory");
    auto data = pattern(kBytes, 1);
    auto* bits = need(vb->lock(0, 0, 0), "static lock");
    bool zero = true;
    for (std::uint32_t i = 0; i < kBytes; ++i) {
        zero = zero && bits[i] == std::byte{0};
    }
    check(zero, "new static buffer locks as zeros");
    std::memcpy(bits, data.data(), kBytes);
    need(vb->unlock(), "static unlock");
    auto readbacks = m.stats().readbacks;
    bits = need(vb->lock(0, 0, res::d3dlock::kReadOnly), "read-only lock");
    check(std::memcmp(bits, data.data(), kBytes) == 0,
          "static buffer read back bit for bit");
    need(vb->unlock(), "read-only unlock");
    check(m.stats().readbacks == readbacks + 1,
          "read-only lock of a static buffer reads the GPU back");
    bits = need(vb->lock(1000, 5000, 0), "partial lock");
    check(std::memcmp(bits, data.data() + 1000, 5000) == 0,
          "partial lock shows the current bytes");
    auto patch = pattern(5000, 2);
    std::memcpy(bits, patch.data(), 5000);
    check(!vb->lock(0, 16, 0) &&
              m.refusals().count(res::refusal::kLockNested) == 1,
          "nested lock of a static buffer refused by name");
    need(vb->unlock(), "partial unlock");
    std::memcpy(data.data() + 1000, patch.data(), 5000);
    check(gpu_buffer_bytes(c, m, *vb) == data,
          "partial update keeps the rest of the buffer on the GPU");
    check(!vb->lock(kBytes, 0, 0) && !vb->lock(99000, 2000, 0) &&
              m.refusals().count(res::refusal::kLockBounds) >= 2,
          "lock beyond the buffer refused");
    check(!vb->unlock(), "unlock without lock refused");

    // The policy is off here, the next writing lock waits again.
    readbacks = m.stats().readbacks;
    (void)need(vb->lock(1000, 5000, 0), "second partial lock");
    need(vb->unlock(), "second partial unlock");
    check(m.stats().readbacks == readbacks + 1 && !vb->has_shadow(),
          "without the policy every writing lock reads back");

    desc.pool = res::Pool::managed;
    auto managed = need(m.create_buffer(desc), "managed buffer");
    check(managed->has_shadow(), "MANAGED buffer keeps a copy");
    bits = need(managed->lock(0, 0, 0), "managed lock");
    std::memcpy(bits, data.data(), kBytes);
    need(managed->unlock(), "managed unlock");
    readbacks = m.stats().readbacks;
    bits = need(managed->lock(64, 128, res::d3dlock::kReadOnly),
                "managed read lock");
    check(std::memcmp(bits, data.data() + 64, 128) == 0 &&
              m.stats().readbacks == readbacks,
          "MANAGED buffer reads from its copy, no GPU wait");
    need(managed->unlock(), "managed read unlock");
    check(gpu_buffer_bytes(c, m, *managed) == data,
          "MANAGED buffer uploaded to the GPU");

    desc.pool = res::Pool::system_memory;
    auto system = need(m.create_buffer(desc), "system buffer");
    check(system->cpu_only() && system->gpu_address() == 0 &&
              system->resource() == nullptr,
          "SYSTEMMEM buffer lives in CPU memory only");

    res::BufferDesc index;
    index.bytes = 600;
    index.format = fmt::kIndex16;
    auto ib = need(m.create_buffer(index), "index buffer");
    check(res::index_format(ib->desc().format) == DXGI_FORMAT_R16_UINT,
          "index buffer format");
    index.format = fmt::kA8R8G8B8;
    check(!m.create_buffer(index), "index buffer of a colour format refused");
}

// Section: dynamic buffers, DISCARD and NOOVERWRITE, and in-order updates,
// while the GPU is held by a gate.
void gated(Context& c, res::ResourceManager& m) {
    auto* device = c.core.device();
    constexpr std::uint32_t kBytes = 4096;
    res::BufferDesc desc;
    desc.bytes = kBytes;
    desc.usage = res::d3dusage::kDynamic | res::d3dusage::kWriteOnly;
    auto dyn = need(m.create_buffer(desc), "dynamic buffer");
    check(dyn->dynamic(), "dynamic buffer in the upload pool");

    res::BufferDesc sdesc;
    sdesc.bytes = kBytes;
    sdesc.pool = res::Pool::managed;
    auto stat = need(m.create_buffer(sdesc), "managed static buffer");
    auto x = pattern(kBytes, 10);
    auto* bits = need(stat->lock(0, 0, 0), "static X");
    std::memcpy(bits, x.data(), kBytes);
    need(stat->unlock(), "static X unlock");

    // Dynamic texture: DISCARD never reads back, so nothing waits on the
    // GPU while the gate holds it.
    res::TextureDesc tdesc;
    tdesc.width = 64;
    tdesc.height = 64;
    tdesc.format = fmt::kA8R8G8B8;
    tdesc.usage = res::d3dusage::kDynamic;
    auto tex = need(m.create_texture(tdesc), "gated texture");
    const auto& tf = tex->format();
    auto tx = make_level(tf, 64, 64, 1, 11);
    auto ty = make_level(tf, 64, 64, 1, 12);
    {
        auto locked =
            need(tex->lock(0, 0, nullptr, res::d3dlock::kDiscard), "texture X");
        write_box(tf, tx, {0, 0, 0, 64, 64, 1}, locked);
        need(tex->unlock(0, 0), "texture X unlock");
    }
    need(c.core.wait(need(m.submit(), "setup submit")), "setup wait");

    std::array<ComPtr<ID3D12Resource>, 8> rb;
    for (auto& r : rb) {
        r = plain_buffer(device, D3D12_HEAP_TYPE_READBACK, 64 * 256,
                         D3D12_RESOURCE_FLAG_NONE,
                         D3D12_RESOURCE_STATE_COPY_DEST);
    }
    auto list = [&] { return c.port.list(); };
    auto copy_dyn = [&](ID3D12Resource* to, std::uint32_t bytes) {
        list()->CopyBufferRegion(to, 0, dyn->resource(), dyn->resource_offset(),
                                 bytes);
        dyn->mark_used(c.core.pending());
    };
    auto a = pattern(kBytes, 20);
    auto b = pattern(kBytes, 21);
    auto cc = pattern(1024, 22);
    auto d = pattern(16, 23);

    Gate gate(c.core);
    // 1. DISCARD on an idle buffer writes in place.
    bits = need(dyn->lock(0, 0, res::d3dlock::kDiscard), "dynamic A");
    std::byte* first = bits;
    std::memcpy(bits, a.data(), kBytes);
    need(dyn->unlock(), "dynamic A unlock");
    check(dyn->renames() == 0, "DISCARD on an idle buffer stays in place");
    copy_dyn(rb[0].Get(), kBytes);
    // In-order static and texture updates around GPU reads.
    m.require(*stat, D3D12_RESOURCE_STATE_COPY_SOURCE);
    m.flush_barriers();
    list()->CopyBufferRegion(rb[4].Get(), 0, stat->resource(), 0, kBytes);
    need(m.require(*tex, 0, D3D12_RESOURCE_STATE_COPY_SOURCE), "tex src");
    m.flush_barriers();
    auto copy_tex = [&](ID3D12Resource* to) {
        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource = to;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Footprint = {DXGI_FORMAT_B8G8R8A8_TYPELESS, 64, 64,
                                         1, 256};
        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource = tex->resource();
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list()->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    };
    copy_tex(rb[6].Get());
    gate.close();
    const auto f1 = need(m.submit(), "gated submit 1");

    // 2. The GPU has not read A yet: DISCARD renames.
    bits = need(dyn->lock(0, 0, res::d3dlock::kDiscard), "dynamic B");
    check(bits != first && dyn->renames() == 1,
          "DISCARD while the GPU reads renames to a new version");
    std::memcpy(bits, b.data(), kBytes);
    need(dyn->unlock(), "dynamic B unlock");
    copy_dyn(rb[1].Get(), 2048);
    // 3. NOOVERWRITE writes in place, outside the bytes in flight.
    auto* again =
        need(dyn->lock(2048, 1024, res::d3dlock::kNoOverwrite), "dynamic C");
    check(again == bits + 2048 && dyn->renames() == 1,
          "NOOVERWRITE does not rename");
    std::memcpy(again, cc.data(), 1024);
    need(dyn->unlock(), "dynamic C unlock");
    copy_dyn(rb[2].Get(), kBytes);
    // 4. No flag while in use: copy on write.
    auto* copied = need(dyn->lock(0, 16, 0), "dynamic D");
    check(copied != bits && dyn->renames() == 2 && dyn->rename_copies() == 1,
          "lock without flag while the GPU reads copies to a new version");
    std::memcpy(copied, d.data(), 16);
    need(dyn->unlock(), "dynamic D unlock");
    copy_dyn(rb[3].Get(), kBytes);
    // Static buffer and texture updated in order with the reads.
    auto y = pattern(kBytes, 13);
    bits = need(stat->lock(0, 0, 0), "static Y");
    std::memcpy(bits, y.data(), kBytes);
    need(stat->unlock(), "static Y unlock");
    m.require(*stat, D3D12_RESOURCE_STATE_COPY_SOURCE);
    m.flush_barriers();
    list()->CopyBufferRegion(rb[5].Get(), 0, stat->resource(), 0, kBytes);
    {
        auto locked =
            need(tex->lock(0, 0, nullptr, res::d3dlock::kDiscard), "texture Y");
        write_box(tf, ty, {0, 0, 0, 64, 64, 1}, locked);
        need(tex->unlock(0, 0), "texture Y unlock");
    }
    need(m.require(*tex, 0, D3D12_RESOURCE_STATE_COPY_SOURCE), "tex src 2");
    m.flush_barriers();
    copy_tex(rb[7].Get());
    const auto f2 = need(m.submit(), "gated submit 2");
    check(c.core.completed() < f1,
          "every lock above happened while the GPU was still held");
    gate.open();
    need(c.core.wait(f2), "gated wait");

    check(map_bytes(rb[0].Get(), kBytes) == a,
          "the GPU read A, untouched by the later DISCARD");
    const auto r1 = map_bytes(rb[1].Get(), 2048);
    check(std::equal(r1.begin(), r1.end(), b.begin()),
          "the GPU read B from the renamed version");
    auto bc = b;
    std::copy(cc.begin(), cc.end(), bc.begin() + 2048);
    check(map_bytes(rb[2].Get(), kBytes) == bc,
          "NOOVERWRITE bytes added to the same version");
    auto bcd = bc;
    std::copy(d.begin(), d.end(), bcd.begin());
    check(map_bytes(rb[3].Get(), kBytes) == bcd,
          "copy on write kept the contents and added D");
    check(map_bytes(rb[4].Get(), kBytes) == x &&
              map_bytes(rb[5].Get(), kBytes) == y,
          "static buffer: the read before the update sees X, after sees Y");
    const auto t6 = map_bytes(rb[6].Get(), 64 * 256);
    const auto t7 = map_bytes(rb[7].Get(), 64 * 256);
    check(t6 == tx.bytes && t7 == ty.bytes,
          "texture: the read before the update sees X, after sees Y");
}

// Section: 1 027 render targets of 1024 x 1024 without memory.
void deferred_targets(Context& c, res::CommandPort& port) {
    res::ResourcePolicy policy;
    policy.defer_targets = true;
    auto m = need(res::ResourceManager::create(c.core, port, policy),
                  "deferred manager");
    const auto va_before = virtual_in_use();
    const auto mapped_before = m->ledger().total();
    std::vector<std::unique_ptr<res::Texture>> targets;
    targets.reserve(1027);
    const auto start = now_us();
    std::uint32_t created = 0;
    for (int i = 0; i < 1027; ++i) {
        res::TextureDesc desc;
        desc.kind = res::TextureKind::surface;
        desc.width = 1024;
        desc.height = 1024;
        desc.format = fmt::kA8R8G8B8;
        desc.usage = res::d3dusage::kRenderTarget;
        auto t = m->create_texture(desc);
        if (t) {
            ++created;
            targets.push_back(std::move(*t));
        }
    }
    const auto elapsed = now_us() - start;
    const auto va_after = virtual_in_use();
    const auto va_growth = va_after > va_before ? va_after - va_before : 0;
    std::cout << "deferred targets: " << created << " created in " << elapsed
              << " us, address space +" << va_growth / 1024
              << " KiB, video bytes " << m->stats().video_bytes << '\n';
    check(created == 1027, "1 027 render targets created");
    check(elapsed < 1000000, "created in less than one second");
    check(m->stats().video_bytes == 0 && m->stats().targets_deferred == 1027,
          "no video memory taken");
    check(m->ledger().total() == mapped_before && va_growth < (16U << 20),
          "no memory mapped in the process");
    bool none = true;
    for (const auto& t : targets) {
        none = none && !t->materialised();
    }
    check(none, "no D3D12 resource before first use");

    // First use of two of them: clear, then read back.
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hd.NumDescriptors = 2;
    ComPtr<ID3D12DescriptorHeap> rtv;
    need_hr(c.core.device()->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtv)),
            "RTV heap");
    const auto step = c.core.device()->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    const float colours[2][4] = {{0.2F, 0.4F, 0.6F, 1.0F},
                                 {1.0F, 0.0F, 0.2F, 0.4F}};
    for (int k = 0; k < 2; ++k) {
        auto& t = *targets[static_cast<std::size_t>(k * 500)];
        need(m->require(t, 0, D3D12_RESOURCE_STATE_RENDER_TARGET), "bind");
        m->flush_barriers();
        auto handle = rtv->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<SIZE_T>(k) * step;
        const auto view = t.rtv_desc(0, 0, false);
        c.core.device()->CreateRenderTargetView(t.resource(), &view, handle);
        c.port.list()->ClearRenderTargetView(handle, colours[k], 0, nullptr);
    }
    check(m->stats().targets_materialised == 2 && targets[0]->materialised() &&
              targets[500]->materialised() && !targets[1]->materialised(),
          "only the targets used get a resource");
    std::vector<std::byte> pixels(1024 * 4);
    need(m->read_back(*targets[0], 0, {0, 0, 0, 1024, 1, 1}, pixels.data(),
                      1024 * 4, 1024 * 4),
         "read back target 0");
    const std::byte want0[4] = {std::byte{153}, std::byte{102}, std::byte{51},
                                std::byte{255}};
    need(m->read_back(*targets[500], 0, {512, 1023, 0, 1024, 1024, 1},
                      pixels.data(), 4096, 4096),
         "read back target 500");
    const std::byte want1[4] = {std::byte{51}, std::byte{0}, std::byte{255},
                                std::byte{102}};
    check(std::memcmp(pixels.data(), want1, 4) == 0,
          "materialised target 500 holds its clear colour");
    need(m->read_back(*targets[0], 0, {0, 0, 0, 1024, 1, 1}, pixels.data(),
                      1024 * 4, 1024 * 4),
         "read back target 0 again");
    check(std::memcmp(pixels.data(), want0, 4) == 0 &&
              std::memcmp(pixels.data() + 4092, want0, 4) == 0,
          "materialised target 0 holds its clear colour");

    // A lockable render target, locked before its first use.
    res::TextureDesc ldesc;
    ldesc.kind = res::TextureKind::surface;
    ldesc.width = 64;
    ldesc.height = 64;
    ldesc.format = fmt::kA8R8G8B8;
    ldesc.usage = res::d3dusage::kRenderTarget;
    ldesc.lockable = true;
    auto lockable = need(m->create_texture(ldesc), "lockable target");
    check(!lockable->materialised(), "lockable target deferred too");
    auto data = fill_texture(*lockable, 31, true, "lockable target");
    check(lockable->materialised() && read_back_equal(*lockable, data),
          "lockable target materialised by its first unlock, read back");
    targets.clear();
    lockable.reset();
    need(c.core.wait(need(m->submit(), "deferred submit")), "deferred wait");
    m->retire();
    check(m->live_default_resources() == 0 && m->stats().video_bytes == 0,
          "every target released");
}

void eager_targets(Context& c, res::ResourceManager& m) {
    std::vector<std::unique_ptr<res::Texture>> targets;
    const auto start = now_us();
    for (int i = 0; i < 64; ++i) {
        res::TextureDesc desc;
        desc.kind = res::TextureKind::surface;
        desc.width = 1024;
        desc.height = 1024;
        desc.format = fmt::kA8R8G8B8;
        desc.usage = res::d3dusage::kRenderTarget;
        targets.push_back(need(m.create_texture(desc), "eager target"));
    }
    const auto elapsed = now_us() - start;
    const auto video = m.stats().video_bytes;
    std::cout << "eager targets: 64 created in " << elapsed
              << " us, video bytes " << video << '\n';
    check(video >= 64ULL * 4 * 1024 * 1024,
          "without the policy, each target takes its memory at creation");
    targets.clear();
    need(c.core.wait(need(m.submit(), "eager submit")), "eager wait");
    m.retire();
}

// Section: MSAA, depth and refusals by name.
void targets_and_refusals(Context& c, res::ResourceManager& m) {
    (void)c;
    res::TextureDesc fp16;
    fp16.kind = res::TextureKind::surface;
    fp16.width = 256;
    fp16.height = 144;
    fp16.format = fmt::kA16B16G16R16F;
    fp16.usage = res::d3dusage::kRenderTarget;
    fp16.multisample = 4;
    auto msaa = m.create_texture(fp16);
    if (msaa) {
        check((*msaa)->samples() == 4 && (*msaa)->materialised(),
              "FP16 render target with MSAA 4x");
        check((*msaa)->rtv_desc(0, 0, false).ViewDimension ==
                  D3D12_RTV_DIMENSION_TEXTURE2DMS,
              "MSAA target view");
        auto locked = (*msaa)->lock(0, 0, nullptr, 0);
        check(!locked && std::string_view(locked.error().refusal) ==
                             res::refusal::kLockMultisample,
              "MSAA surface lock refused by name");
    } else {
        check(std::string_view(msaa.error().refusal) ==
                  res::refusal::kMultisampleAdapter,
              "MSAA FP16 only refused for lack of adapter support");
    }
    res::TextureDesc depth;
    depth.kind = res::TextureKind::surface;
    depth.width = 256;
    depth.height = 144;
    depth.format = fmt::kD24S8;
    depth.usage = res::d3dusage::kDepthStencil;
    depth.multisample = 4;
    auto ds = need(m.create_texture(depth), "D24S8 MSAA 4x");
    check(ds->dsv_desc(0, 0).Format == DXGI_FORMAT_D24_UNORM_S8_UINT &&
              ds->dsv_desc(0, 0).ViewDimension ==
                  D3D12_DSV_DIMENSION_TEXTURE2DMS,
          "depth view of a D24S8 MSAA surface");
    auto dslock = ds->lock(0, 0, nullptr, 0);
    check(!dslock && std::string_view(dslock.error().refusal) ==
                         res::refusal::kLockDepth,
          "depth lock refused by name");
    res::TextureDesc shadow;
    shadow.width = 128;
    shadow.height = 128;
    shadow.format = fmt::kD16;
    shadow.usage = res::d3dusage::kDepthStencil;
    auto st = need(m.create_texture(shadow), "D16 depth texture");
    check(st->srv_desc(false).Format == DXGI_FORMAT_R16_UNORM &&
              st->dsv_desc(0, 0).Format == DXGI_FORMAT_D16_UNORM,
          "D16 texture sampled as R16 and bound as depth");
    res::TextureDesc rtt;
    rtt.width = 640;
    rtt.height = 360;
    rtt.format = fmt::kA16B16G16R16F;
    rtt.usage = res::d3dusage::kRenderTarget;
    auto rt = need(m.create_texture(rtt), "FP16 render target texture");
    check(rt->rtv_desc(0, 0, false).Format == DXGI_FORMAT_R16G16B16A16_FLOAT &&
              rt->srv_desc(false).Format == DXGI_FORMAT_R16G16B16A16_FLOAT,
          "FP16 texture as target and as texture");
    check(!rt->lock(0, 0, nullptr, 0), "render target texture not lockable");
    res::TextureDesc srgb;
    srgb.width = 16;
    srgb.height = 16;
    srgb.format = fmt::kA8R8G8B8;
    srgb.usage = res::d3dusage::kRenderTarget;
    auto sr = need(m.create_texture(srgb), "sRGB-capable target");
    check(sr->srv_desc(true).Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB &&
              sr->rtv_desc(0, 0, true).Format ==
                  DXGI_FORMAT_B8G8R8A8_UNORM_SRGB &&
              sr->srv_desc(false).Format == DXGI_FORMAT_B8G8R8A8_UNORM,
          "linear and sRGB views of one A8R8G8B8 resource");

    struct Refused {
        res::TextureDesc desc;
        const char* name;
        HRESULT result;
    };
    std::vector<Refused> refused;
    auto base = [] {
        res::TextureDesc d;
        d.width = 64;
        d.height = 64;
        d.format = fmt::kA8R8G8B8;
        return d;
    };
    {
        auto d = base();
        d.format = fmt::kIntz;
        refused.push_back(
            {d, res::refusal::kFormatUnknown, res::kD3dErrNotAvailable});
    }
    {
        auto d = base();
        d.format = fmt::kDxt1;
        d.usage = res::d3dusage::kRenderTarget;
        refused.push_back(
            {d, res::refusal::kFormatUsage, res::kD3dErrInvalidCall});
    }
    {
        auto d = base();
        d.usage = res::d3dusage::kRenderTarget;
        d.pool = res::Pool::managed;
        refused.push_back(
            {d, res::refusal::kPoolUsage, res::kD3dErrInvalidCall});
    }
    {
        auto d = base();
        d.usage = res::d3dusage::kDynamic;
        d.pool = res::Pool::managed;
        refused.push_back(
            {d, res::refusal::kPoolUsage, res::kD3dErrInvalidCall});
    }
    {
        auto d = base();
        d.usage = res::d3dusage::kAutoGenMipmap;
        refused.push_back(
            {d, res::refusal::kAutoGenMipmap, res::kD3dErrNotAvailable});
    }
    {
        auto d = base();
        d.usage = res::d3dusage::kRenderTarget;
        d.multisample = 4;
        refused.push_back(
            {d, res::refusal::kMultisample, res::kD3dErrInvalidCall});
    }
    {
        auto d = base();
        d.kind = res::TextureKind::surface;
        d.usage = res::d3dusage::kRenderTarget;
        d.multisample = 1;
        refused.push_back(
            {d, res::refusal::kMultisample, res::kD3dErrNotAvailable});
    }
    {
        auto d = base();
        d.format = fmt::kD24S8;
        refused.push_back(
            {d, res::refusal::kFormatUsage, res::kD3dErrInvalidCall});
    }
    {
        auto d = base();
        d.levels = 8;
        refused.push_back({d, res::refusal::kSize, res::kD3dErrInvalidCall});
    }
    {
        auto d = base();
        d.kind = res::TextureKind::cube;
        d.height = 32;
        refused.push_back({d, res::refusal::kSize, res::kD3dErrInvalidCall});
    }
    for (const auto& r : refused) {
        const auto before = m.refusals().count(r.name);
        auto t = m.create_texture(r.desc);
        check(!t && std::string_view(t.error().refusal) == r.name &&
                  t.error().result == r.result &&
                  m.refusals().count(r.name) == before + 1,
              std::string("creation refused by name: ") + r.name);
    }

    res::TextureDesc plain = base();
    auto def = need(m.create_texture(plain), "DEFAULT texture");
    auto nl = def->lock(0, 0, nullptr, 0);
    check(!nl && std::string_view(nl.error().refusal) ==
                     res::refusal::kLockNotLockable,
          "DEFAULT non-dynamic texture not lockable");
    plain.pool = res::Pool::managed;
    auto man = need(m.create_texture(plain), "MANAGED texture");
    need(man->lock(0, 0, nullptr, 0), "first lock");
    auto twice = man->lock(0, 0, nullptr, 0);
    check(!twice && std::string_view(twice.error().refusal) ==
                        res::refusal::kLockTwice,
          "second lock of a level refused");
    need(man->unlock(0, 0), "unlock");
    auto unlocked = man->unlock(0, 0);
    check(!unlocked && std::string_view(unlocked.error().refusal) ==
                           res::refusal::kNotLocked,
          "unlock without lock refused");
    const res::Box outside{0, 0, 0, 65, 10, 1};
    auto ob = man->lock(0, 0, &outside, 0);
    check(!ob &&
              std::string_view(ob.error().refusal) == res::refusal::kLockBounds,
          "box beyond the level refused");
    auto nd = man->lock(0, 0, nullptr, res::d3dlock::kNoDirtyUpdate);
    check(!nd && std::string_view(nd.error().refusal) ==
                     res::refusal::kLockNoDirtyUpdate,
          "NO_DIRTY_UPDATE on MANAGED refused by name");
    res::TextureDesc dxt = base();
    dxt.format = fmt::kDxt5;
    dxt.pool = res::Pool::managed;
    auto bc = need(m.create_texture(dxt), "DXT5");
    const res::Box off{2, 0, 0, 8, 8, 1};
    auto mis = bc->lock(0, 0, &off, 0);
    check(!mis && std::string_view(mis.error().refusal) ==
                      res::refusal::kLockMisaligned,
          "DXT box off the blocks refused");
}

// Section: a dynamic texture locked with DISCARD reads nothing back.
void dynamic_texture(res::ResourceManager& m) {
    res::TextureDesc desc;
    desc.width = 64;
    desc.height = 64;
    desc.format = fmt::kA8R8G8B8;
    desc.usage = res::d3dusage::kDynamic;
    auto t = need(m.create_texture(desc), "dynamic texture");
    const auto& f = t->format();
    auto one = make_level(f, 64, 64, 1, 51);
    auto two = make_level(f, 64, 64, 1, 52);
    const res::Box whole{0, 0, 0, 64, 64, 1};
    const auto readbacks = m.stats().readbacks;
    auto locked = need(t->lock(0, 0, nullptr, res::d3dlock::kDiscard), "d1");
    write_box(f, one, whole, locked);
    need(t->unlock(0, 0), "d1 unlock");
    locked = need(t->lock(0, 0, nullptr, res::d3dlock::kDiscard), "d2");
    write_box(f, two, whole, locked);
    need(t->unlock(0, 0), "d2 unlock");
    check(m.stats().readbacks == readbacks,
          "DISCARD on a dynamic texture reads nothing back");
    locked = need(t->lock(0, 0, nullptr, 0), "d3");
    check(same_box(f, two, whole, locked) &&
              m.stats().readbacks == readbacks + 1,
          "lock without DISCARD reads the written level back");
    need(t->unlock(0, 0), "d3 unlock");
}

// Section: Reset with live resources.
void reset(Context& c, res::ResourceManager& m) {
    const auto live_before = m.live_default_resources();
    res::TextureDesc tdesc;
    tdesc.width = 32;
    tdesc.height = 32;
    tdesc.levels = 0;
    tdesc.format = fmt::kA8R8G8B8;
    tdesc.pool = res::Pool::managed;
    auto managed = need(m.create_texture(tdesc), "reset managed texture");
    auto data = fill_texture(*managed, 61, false, "reset");
    tdesc.pool = res::Pool::system_memory;
    auto system = need(m.create_texture(tdesc), "reset system texture");
    auto sdata = fill_texture(*system, 62, false, "reset system");
    res::BufferDesc bdesc;
    bdesc.bytes = 2048;
    bdesc.pool = res::Pool::managed;
    auto buffer = need(m.create_buffer(bdesc), "reset managed buffer");
    auto bytes = pattern(2048, 63);
    auto* bits = need(buffer->lock(0, 0, 0), "reset buffer lock");
    std::memcpy(bits, bytes.data(), 2048);
    need(buffer->unlock(), "reset buffer unlock");

    res::TextureDesc rdesc;
    rdesc.kind = res::TextureKind::surface;
    rdesc.width = 128;
    rdesc.height = 128;
    rdesc.format = fmt::kA8R8G8B8;
    rdesc.usage = res::d3dusage::kRenderTarget;
    auto target = need(m.create_texture(rdesc), "reset target");
    rdesc.device_owned = true;
    auto back = need(m.create_texture(rdesc), "device-owned surface");
    res::BufferDesc ddesc;
    ddesc.bytes = 8192;
    ddesc.usage = res::d3dusage::kDynamic;
    auto dyn = need(m.create_buffer(ddesc), "reset dynamic buffer");
    check(m.live_default_resources() == live_before + 2,
          "two application DEFAULT resources alive");
    auto refused = m.reset();
    check(!refused &&
              std::string_view(refused.error().refusal) ==
                  res::refusal::kResetDefault &&
              refused.error().result == res::kD3dErrInvalidCall,
          "Reset refused while DEFAULT resources are alive");
    target.reset();
    dyn.reset();
    check(m.live_default_resources() == live_before,
          "DEFAULT resources released");
    if (live_before != 0) {
        return;
    }
    need(m.reset(), "Reset");
    check(m.stats().resets == 1, "Reset done with MANAGED, SYSTEMMEM and a "
                                 "device-owned surface alive");
    check(m.transit().logic().used() == 0, "upload ring empty after Reset");
    check(m.pool().pending() == 0, "no pending pool block after Reset");
    check(read_back_equal(*managed, data),
          "MANAGED texture keeps its contents across Reset");
    probe_texture(c, m, *managed, data, 61, "MANAGED after Reset");
    check(read_back_equal(*system, sdata),
          "SYSTEMMEM texture keeps its contents across Reset");
    check(gpu_buffer_bytes(c, m, *buffer) == bytes,
          "MANAGED buffer keeps its contents across Reset");
    tdesc.pool = res::Pool::managed;
    auto fresh = need(m.create_texture(tdesc), "texture after Reset");
    (void)fill_texture(*fresh, 64, true, "after Reset");
    back.reset();
}

// Section: static buffers locked for writing again and again keep a
// CPU copy, within the bytes of the policy, exact on both sides.
void kept_buffers(Context& c) {
    constexpr std::uint32_t kBytes = 40000;
    res::ResourcePolicy policy;
    policy.kept_buffer_bytes = 60000;
    auto m = need(res::ResourceManager::create(c.core, c.port, policy),
                  "manager with kept buffers");
    res::BufferDesc desc;
    desc.bytes = kBytes;
    desc.usage = res::d3dusage::kWriteOnly;
    auto first = need(m->create_buffer(desc), "kept buffer");
    auto second = need(m->create_buffer(desc), "buffer over the bytes");
    auto data = pattern(kBytes, 3);
    std::memcpy(need(first->lock(0, 0, 0), "first fill"), data.data(), kBytes);
    need(first->unlock(), "first fill unlock");
    std::memcpy(need(second->lock(0, 0, 0), "second fill"), data.data(),
                kBytes);
    need(second->unlock(), "second fill unlock");
    check(m->stats().readbacks == 0, "a new buffer is not read back");
    (void)need(first->lock(0, 0, res::d3dlock::kReadOnly), "read-only");
    need(first->unlock(), "read-only unlock");
    bool exact = true;
    for (std::uint32_t turn = 0; turn < 6; ++turn) {
        const auto patch = pattern(864, 10 + turn);
        const std::uint32_t at = 500 * turn + 128;
        auto* bits = need(first->lock(at, 864, 0), "writing lock");
        exact = exact && std::memcmp(bits, data.data() + at, 864) == 0;
        // Half of the locked range only: the rest must survive.
        std::memcpy(bits, patch.data(), 432);
        std::memcpy(data.data() + at, patch.data(), 432);
        need(first->unlock(), "writing unlock");
        check(first->has_shadow() == (turn >= 1),
              "the copy comes with the second writing lock");
    }
    check(exact, "every lock shows the current bytes");
    check(m->stats().readbacks == 3 && m->stats().buffers_kept == 1 &&
              m->stats().buffer_bytes_kept == kBytes,
          "one read-only, one writing lock, one copy, then no wait");
    auto* all = need(first->lock(0, 0, 0), "whole lock of the kept buffer");
    check(std::memcmp(all, data.data(), kBytes) == 0 &&
              m->stats().readbacks == 3,
          "the copy holds every write, the one before it included");
    need(first->unlock(), "whole unlock of the kept buffer");
    check(gpu_buffer_bytes(c, *m, *first) == data,
          "the GPU holds every write of the kept buffer");
    for (int turn = 0; turn < 3; ++turn) {
        (void)need(second->lock(0, 64, 0), "over the bytes");
        need(second->unlock(), "over the bytes unlock");
    }
    check(!second->has_shadow() && m->stats().readbacks == 6,
          "past the bytes of the policy a buffer still reads back");
    first.reset();
    check(m->stats().buffer_bytes_kept == 0 &&
              m->ledger().current(res::Mapping::shadow) == 0,
          "the copy goes with its buffer");
    const auto waits = m->stats().do_not_wait_waits;
    (void)need(second->lock(0, 64, res::d3dlock::kDoNotWait),
               "bytes free again");
    check(m->stats().do_not_wait_waits == waits + 1,
          "a DONOTWAIT lock that takes the copy is counted");
    need(second->unlock(), "bytes free again unlock");
    check(second->has_shadow(), "and leaves its bytes to the next one");
    // The last copy is still in the open list: run it before its manager goes,
    // as the device does at closing.
    const auto fence = need(m->submit(), "kept buffers submit");
    need(c.core.wait(fence), "kept buffers wait");
}

// Section: tiny upload ring, chunked copies and forced submissions.
void transit_pressure(Context& c) {
    res::ResourcePolicy policy;
    policy.transit_bytes = 256U << 10;
    policy.managed_textures_without_copy = true;
    auto m = need(res::ResourceManager::create(c.core, c.port, policy),
                  "tiny ring manager");
    res::TextureDesc desc;
    desc.width = 1024;
    desc.height = 1024;
    desc.format = fmt::kA8R8G8B8;
    desc.pool = res::Pool::managed;
    auto big = need(m->create_texture(desc), "4 MiB texture");
    auto data = fill_texture(*big, 71, true, "4 MiB");
    std::vector<std::unique_ptr<res::Texture>> tiny;
    std::vector<std::vector<LevelData>> tiny_data;
    for (int i = 0; i < 40; ++i) {
        desc.width = 32;
        desc.height = 32;
        tiny.push_back(need(m->create_texture(desc), "small texture"));
        tiny_data.push_back(fill_texture(
            *tiny.back(), 100 + static_cast<std::uint32_t>(i), false, "small"));
    }
    std::cout << "transit 256 KiB: " << m->stats().upload_copies << " copies, "
              << m->stats().transit_submits << " forced submissions, "
              << m->transit().waits() << " waits\n";
    check(m->stats().upload_copies >= 64 && m->stats().transit_submits > 0 &&
              m->transit().waits() > 0,
          "a full ring submits the copies and waits (counted)");
    check(read_back_equal(*big, data), "4 MiB texture read back bit for bit");
    bool all = true;
    for (std::size_t i = 0; i < tiny.size(); ++i) {
        all = all && read_back_equal(*tiny[i], tiny_data[i]);
    }
    check(all, "40 small textures read back");
    res::TextureDesc wide;
    wide.width = 16384;
    wide.height = 1;
    wide.format = fmt::kA32B32G32R32F;
    wide.pool = res::Pool::managed;
    auto row = need(m->create_texture(wide), "wide texture");
    need(row->lock(0, 0, nullptr, 0), "wide lock");
    auto up = row->unlock(0, 0);
    check(!up &&
              std::string_view(up.error().refusal) == res::refusal::kTransitRow,
          "a row larger than a ring chunk refused by name");
    row.reset();
    big.reset();
    tiny.clear();
    need(c.core.wait(need(m->submit(), "tiny ring submit")), "tiny wait");
}

// Port whose host cannot open the list that follows a submission.
class NoListPort final : public res::CommandPort {
  public:
    explicit NoListPort(res::CommandPort& port) : port_(port) {}
    [[nodiscard]] ID3D12GraphicsCommandList* list() override {
        return submits_ == 0 ? port_.list() : nullptr;
    }
    [[nodiscard]] core::CoreResult<std::uint64_t> submit() override {
        ++submits_;
        return port_.submit();
    }
    [[nodiscard]] unsigned submits() const { return submits_; }

  private:
    res::CommandPort& port_;
    unsigned submits_ = 0;
};

// Section: a full ring submits the copies, then no list opens (allocator or
// list Reset refused by the driver): the upload stops with a named refusal
// instead of recording into nothing.
void no_list_after_submit(Context& c) {
    NoListPort port(c.port);
    res::ResourcePolicy policy;
    policy.transit_bytes = 256U << 10;
    policy.managed_textures_without_copy = true;
    auto m =
        need(res::ResourceManager::create(c.core, port, policy), "list-less");
    res::TextureDesc desc;
    desc.width = 1024;
    desc.height = 1024;
    desc.format = fmt::kA8R8G8B8;
    desc.pool = res::Pool::managed;
    auto big = need(m->create_texture(desc), "texture without a list");
    need(big->lock(0, 0, nullptr, 0), "lock without a list");
    const auto up = big->unlock(0, 0);
    check(port.submits() > 0, "the full ring submitted");
    check(!up && std::string_view(up.error().refusal) == res::refusal::kDevice,
          "upload refused by name once no list opens");
    res::BufferDesc bdesc;
    bdesc.bytes = 4096;
    bdesc.pool = res::Pool::managed;
    if (auto buffer = m->create_buffer(bdesc)) {
        std::vector<std::byte> out(4096);
        const auto back = m->read_back(**buffer, 0, 4096, out.data());
        check(back.has_value() || std::string_view(back.error().refusal) ==
                                      res::refusal::kDevice,
              "buffer read back never records without a list");
    }
    big.reset();
    (void)c.core.wait_idle();
}

// Section: release of a texture whose copy is still recorded.
void release_in_flight(Context& c, res::ResourceManager& m) {
    res::TextureDesc desc;
    desc.width = 256;
    desc.height = 256;
    desc.format = fmt::kA8R8G8B8;
    desc.pool = res::Pool::managed;
    auto t = need(m.create_texture(desc), "in-flight texture");
    (void)fill_texture(*t, 81, false, "in flight");
    const auto deferred = m.stats().deferred_releases;
    t.reset();
    check(m.stats().deferred_releases == deferred + 1,
          "released texture kept until its copy completes");
    need(c.core.wait(need(m.submit(), "in-flight submit")), "in-flight wait");
    m.retire();
}

// Section: CPU memory beyond what the 32-bit process can hold. Refused by
// name before any allocation (a size of 2^32 would allocate 0 bytes once
// cut to std::size_t). Not run in x64, where these sizes fit and would be
// allocated for real.
void process_bounds(Context& c) {
    (void)c;
    if constexpr (sizeof(void*) == 8) {
        std::cout << "process bounds: 64-bit process, sizes beyond 4 GiB fit; "
                     "the refusals run in the 32-bit build\n";
    } else {
        res::ResourcePolicy policy;
        policy.defer_targets = true;
        auto m = need(res::ResourceManager::create(c.core, c.port, policy),
                      "bounds manager");
        const auto mapped = m->ledger().total();
        struct Case {
            res::TextureKind kind;
            std::uint32_t width;
            std::uint32_t height;
            std::uint32_t depth;
            std::uint32_t format;
            res::Pool pool;
            const char* what;
        };
        const Case cases[] = {
            {res::TextureKind::texture, 16384, 16384, 1, fmt::kA32B32G32R32F,
             res::Pool::scratch, "SCRATCH 16384 x 16384 A32B32G32R32F (2^32)"},
            {res::TextureKind::volume, 2048, 2048, 1024, fmt::kL8,
             res::Pool::scratch, "SCRATCH volume 2048 x 2048 x 1024 L8 (2^32)"},
            {res::TextureKind::texture, 16384, 8192, 1, fmt::kA32B32G32R32F,
             res::Pool::system_memory,
             "SYSTEMMEM 16384 x 8192 A32B32G32R32F (2^31)"},
            {res::TextureKind::texture, 16384, 16384, 1, fmt::kA16B16G16R16F,
             res::Pool::managed, "MANAGED copy 16384 x 16384 FP16 (2^31)"},
        };
        for (const auto& k : cases) {
            res::TextureDesc desc;
            desc.kind = k.kind;
            desc.width = k.width;
            desc.height = k.height;
            desc.depth = k.depth;
            desc.levels = 1;
            desc.format = k.format;
            desc.pool = k.pool;
            const auto before = m->refusals().count(res::refusal::kSize);
            auto t = m->create_texture(desc);
            check(!t &&
                      std::string_view(t.error().refusal) ==
                          res::refusal::kSize &&
                      t.error().result == E_OUTOFMEMORY &&
                      m->refusals().count(res::refusal::kSize) == before + 1,
                  std::string("Win32: ") + k.what + " refused by name");
        }
        check(m->ledger().total() == mapped,
              "Win32: nothing allocated for the refused copies");
        res::TextureDesc ldesc;
        ldesc.kind = res::TextureKind::surface;
        ldesc.width = 16384;
        ldesc.height = 16384;
        ldesc.format = fmt::kA32B32G32R32F;
        ldesc.usage = res::d3dusage::kRenderTarget;
        ldesc.lockable = true;
        auto target = need(m->create_texture(ldesc), "large lockable target");
        auto locked = target->lock(0, 0, nullptr, 0);
        check(!locked &&
                  std::string_view(locked.error().refusal) ==
                      res::refusal::kSize &&
                  locked.error().result == res::kD3dErrInvalidCall &&
                  !target->locked(0, 0) && !target->materialised() &&
                  m->ledger().current(res::Mapping::scratch) == 0,
              "Win32: lock of a 4 GiB deferred target refused by name");
    }
}

// Section: manager destroyed while the GPU still runs its copies: the D3D12
// memory is leaked on purpose and counted, never freed under the GPU.
void shutdown_while_busy(Context& c) {
    const auto before = res::ResourceManager::shutdown_leaks();
    check(before == 0, "managers destroyed with an idle GPU leak nothing");
    Gate gate(c.core);
    {
        res::ResourcePolicy policy;
        policy.transit_bytes = 256U << 10;
        policy.shutdown_wait_ms = 0;
        auto m = need(res::ResourceManager::create(c.core, c.port, policy),
                      "busy manager");
        res::TextureDesc desc;
        desc.width = 64;
        desc.height = 64;
        desc.format = fmt::kA8R8G8B8;
        desc.pool = res::Pool::managed;
        auto texture = need(m->create_texture(desc), "busy texture");
        (void)fill_texture(*texture, 91, false, "busy");
        res::BufferDesc bdesc;
        bdesc.bytes = 4096;
        bdesc.usage = res::d3dusage::kDynamic;
        auto buffer = need(m->create_buffer(bdesc), "busy dynamic buffer");
        gate.close();
        const auto fence = need(m->submit(), "busy submit");
        check(c.core.completed() < fence, "the GPU is held after the copies");
        texture.reset();
        buffer.reset();
    }
    const auto leaked = res::ResourceManager::shutdown_leaks() - before;
    std::cout << "shutdown while busy: " << leaked << " objects leaked\n";
    check(leaked == 3, "texture, pool page and upload ring leaked, counted");
    gate.open();
    need(c.core.wait_idle(), "wait after the gate");
}

void ledger(res::ResourceManager& m) {
    const auto& l = m.ledger();
    std::cout << "ledger: total " << l.total() << " bytes, peak "
              << l.peak_total() << "; transit "
              << l.current(res::Mapping::transit) << ", pool "
              << l.current(res::Mapping::pool) << " (peak "
              << l.peak(res::Mapping::pool) << "), shadow "
              << l.current(res::Mapping::shadow) << ", peak scratch "
              << l.peak(res::Mapping::scratch) << ", peak readback "
              << l.peak(res::Mapping::readback) << '\n';
    check(l.current(res::Mapping::scratch) == 0 &&
              l.current(res::Mapping::readback) == 0,
          "no lock memory nor read-back buffer left mapped");
    check(l.current(res::Mapping::transit) == m.transit().logic().capacity(),
          "upload ring mapped once");
    check(l.current(res::Mapping::pool) == m.pool().bytes_in_pages(),
          "pool pages counted as mapped");
    const auto& s = m.stats();
    std::cout << "stats: " << s.textures_created << " textures, "
              << s.buffers_created << " buffers, " << s.locks << " locks, "
              << s.uploads << " uploads (" << s.upload_bytes << " bytes, "
              << s.upload_copies << " copies), " << s.readbacks
              << " read backs (" << s.readback_wait_us << " us), " << s.renames
              << " renames, " << s.rename_copies << " copies on write, "
              << s.barriers << " barriers, " << m.refusals().total()
              << " refusals\n";
}

} // namespace

int main(int argc, char** argv) {
    bool warp = false;
    bool hardware = false;
    bool debug = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        warp = warp || a == "--warp";
        hardware = hardware || a == "--hardware";
        debug = debug || a == "--debug";
    }
    if (warp == hardware) {
        std::cerr << "usage: d3d9res_gpu_test --warp|--hardware [--debug]\n";
        return 2;
    }
    try {
        auto created = core::CoreDevice::create({warp, debug});
        if (!created) {
            if (hardware && created.error().result == DXGI_ERROR_NOT_FOUND) {
                std::cout << "SKIP: no hardware D3D12 adapter\n";
                return 77;
            }
            std::cerr << "FAIL: " << core::describe(created.error()) << '\n';
            return 1;
        }
        auto& device = **created;
        char name[128] = {};
        WideCharToMultiByte(CP_UTF8, 0, device.adapter().Description, -1, name,
                            static_cast<int>(sizeof(name) - 1), nullptr,
                            nullptr);
        std::cout << "adapter: " << name << ", " << sizeof(void*) * 8
                  << "-bit process, debug layer "
                  << (device.debug_layer_active() ? "on" : "off") << '\n';
        auto port = need(res::RingCommandPort::create(device, 8), "port");
        Prober prober(device);
        Context c{device, *port, prober, warp};
        {
            res::ResourcePolicy without_copy;
            without_copy.managed_textures_without_copy = true;
            auto m =
                need(res::ResourceManager::create(device, *port, without_copy),
                     "manager");
            formats(c, *m);
            unaligned_blocks(c, *m);
            cube_and_volume(c, *m);
            buffers(c, *m);
            gated(c, *m);
            eager_targets(c, *m);
            targets_and_refusals(c, *m);
            dynamic_texture(*m);
            release_in_flight(c, *m);
            reset(c, *m);
            ledger(*m);
            need(device.wait(need(m->submit(), "final submit")), "final wait");
        }
        {
            // Default policy, the one the game will run: MANAGED textures
            // keep their CPU copy.
            auto m = need(res::ResourceManager::create(device, *port, {}),
                          "default manager");
            formats(c, *m);
            unaligned_blocks(c, *m);
            cube_and_volume(c, *m);
            shadow_texture(c, *m);
            need(device.wait(need(m->submit(), "shadow submit")), "wait");
        }
        deferred_targets(c, *port);
        kept_buffers(c);
        transit_pressure(c);
        no_list_after_submit(c);
        process_bounds(c);
        shutdown_while_busy(c);
        const auto errors = device.debug_errors();
        if (device.debug_layer_active()) {
            if (errors != 0) {
                device.print_debug_messages();
            }
            check(errors == 0, "no error from the D3D12 debug layer");
        }
        check(SUCCEEDED(device.device()->GetDeviceRemovedReason()),
              "device not removed");
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
