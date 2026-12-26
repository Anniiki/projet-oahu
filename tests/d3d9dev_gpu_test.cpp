// Trial of our D3D9 device on D3D12 against its witness, the
// D3D9On12 device of Windows, both on the same adapter (WARP with --warp).
// Never touches the game: the same D3D9 calls draw one menu-like frame on
// each device (programs written by hand from the public token format), the
// back buffers are read back by GetRenderTargetData and compared pixel by
// pixel with a criterion fixed before the first measurement:
//   mean absolute difference over R, G and B at most 0.5 (on 0 to 255), and
//   at least 99.5 % of the pixels within 2 on every channel.
// Then: semantic checks on our image alone (culling, clip plane, depth,
// alpha test, scissor), no refusal counted by our device, the fallback of
// our IDirect3D9 to D3D9On12 when our device refuses (before and after its
// swap chain took the window), Reset and Present, Reset with Windowed
// switched, a failed Reset and the lost state until the next one, a
// texture released while bound then drawn, the presentation and
// destruction callbacks, the last Release at 0 and, in Win32, the x87 and
// SSE words after CreateDevice, Reset and Present against the witness's.
//
// Programs: in x64 translated by the SM2 translator and compiled by the DXC of
// the workstation (--write-cache <dir> also writes them in the SM2 cache
// layout); in Win32 read from such a cache (--cache <dir>, or
// TDUR_D3D9DEV_CACHE with
// --cache-from-env). Exit code 77 when no program source is available.

#include "tdur/render/d3d12core/d3d12_core.hpp"
#include "tdur/render/d3d9dev/d3d9_device.hpp"
#include "tdur/render/d3d9dev/d3d9_state.hpp"
#include "tdur/render/d3d9res/res_format.hpp"
#include "tdur/render/d3d9sm2/sm2_hlsl.hpp"
#include "tdur/render/d3d9sm2/sm2_program.hpp"

#include "fixtures/d3d9sm2_programs.hpp"

#if TDUR_D3D9DEV_DXC
#include "tdur/render/d3d9sm2/dxc_compiler.hpp"
#endif

#include <d3d9on12.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace dev = tdur::render::d3d9dev;
namespace core = tdur::render::d3d12core;
namespace res = tdur::render::d3d9res;
namespace sm2 = tdur::render::d3d9sm2;
namespace fx = tdur::test::sm2;
using core::ComPtr;
using fx::RT;

// Criterion fixed before the first measurement (see the header).
constexpr double kMeanMax = 0.5;
constexpr double kWithinFraction = 0.995;
constexpr int kWithin = 2;

constexpr UINT kWidth = 320;
constexpr UINT kHeight = 240;

int failures = 0;
int checks = 0;

void check(bool passed, std::string_view what) {
    ++checks;
    if (!passed) {
        ++failures;
        std::printf("FAIL %.*s\n", static_cast<int>(what.size()), what.data());
    }
}

// --- Programs (hand-written, public token format) ---------------------------

// vs_2_0: m4x4 oPos, v0, c0; oT0.xy = v1; oD0 = v2.
fx::Tokens menu_vs() {
    return fx::join(
        {{fx::vs_version(2, 0)},
         fx::ctab("vs_2_0", {{"gScreen", sm2::RegisterSet::float4, 0, 4}}),
         {fx::instruction(sm2::opcode::dcl, 2), fx::usage_token(0, 0),
          fx::dst(RT::input, 0)},
         {fx::instruction(sm2::opcode::dcl, 2), fx::usage_token(5, 0),
          fx::dst(RT::input, 1)},
         {fx::instruction(sm2::opcode::dcl, 2), fx::usage_token(10, 0),
          fx::dst(RT::input, 2)},
         {fx::instruction(sm2::opcode::m4x4, 3), fx::dst(RT::rast_out, 0),
          fx::src(RT::input, 0), fx::src(RT::constant, 0)},
         {fx::instruction(sm2::opcode::mov, 2), fx::dst(RT::texcrd_out, 0, 0x3),
          fx::src(RT::input, 1)},
         {fx::instruction(sm2::opcode::mov, 2), fx::dst(RT::attr_out, 0),
          fx::src(RT::input, 2)},
         {fx::kEnd}});
}

// ps_2_0: texld r0, t0, s0; r0 *= v0; r0 *= c0; oC0 = r0.
fx::Tokens texture_ps() {
    return fx::join(
        {{fx::ps_version(2, 0)},
         fx::ctab("ps_2_0", {{"gTint", sm2::RegisterSet::float4, 0, 1},
                             {"sImage", sm2::RegisterSet::sampler, 0, 1}}),
         {fx::instruction(sm2::opcode::dcl, 2), 0x80000000U,
          fx::dst(RT::address_or_texture, 0, 0x3)},
         {fx::instruction(sm2::opcode::dcl, 2), 0x80000000U,
          fx::dst(RT::input, 0)},
         {fx::instruction(sm2::opcode::dcl, 2), fx::sampler_token(2),
          fx::dst(RT::sampler, 0)},
         {fx::instruction(sm2::opcode::tex, 3), fx::dst(RT::temp, 0),
          fx::src(RT::address_or_texture, 0), fx::src(RT::sampler, 0)},
         {fx::instruction(sm2::opcode::mul, 3), fx::dst(RT::temp, 0),
          fx::src(RT::temp, 0), fx::src(RT::input, 0)},
         {fx::instruction(sm2::opcode::mul, 3), fx::dst(RT::temp, 0),
          fx::src(RT::temp, 0), fx::src(RT::constant, 0)},
         {fx::instruction(sm2::opcode::mov, 2), fx::dst(RT::color_out, 0),
          fx::src(RT::temp, 0)},
         {fx::kEnd}});
}

// ps_2_0: oC0 = v0.
fx::Tokens colour_ps() {
    return fx::join({{fx::ps_version(2, 0)},
                     {fx::instruction(sm2::opcode::dcl, 2), 0x80000000U,
                      fx::dst(RT::input, 0)},
                     {fx::instruction(sm2::opcode::mov, 2),
                      fx::dst(RT::color_out, 0), fx::src(RT::input, 0)},
                     {fx::kEnd}});
}

// --- Program sources ---------------------------------------------------------

#if TDUR_D3D9DEV_DXC
template <class Compiler>
class CompiledSource final : public dev::ProgramSource {
  public:
    CompiledSource(Compiler dxc, std::filesystem::path write_root)
        : dxc_(std::move(dxc)), write_root_(std::move(write_root)) {}
    std::expected<std::vector<std::byte>, std::string>
    load(const core::ProgramRef& program,
         std::span<const std::uint32_t> tokens) override {
        if (program.variant == core::ProgramVariant::sprite) {
            auto blob = dxc_.compile(sm2::kPointSprite, "gs_6_0");
            if (blob && !write_root_.empty()) {
                const auto path = core::dxil_cache_path(
                    write_root_, sm2::kTranslatorVersion, program);
                std::ofstream out(path, std::ios::binary);
                out.write(reinterpret_cast<const char*>(blob->data()),
                          static_cast<std::streamsize>(blob->size()));
                if (!out)
                    return std::unexpected("write sprite cache");
            }
            return blob;
        }
        auto parsed = sm2::parse_program(tokens);
        if (!parsed) {
            return std::unexpected("parse " + parsed.error().detail);
        }
        auto translated = sm2::translate_to_hlsl(*parsed);
        if (!translated) {
            return std::unexpected("translate " + translated.error().detail);
        }
        std::vector<std::pair<std::string, std::string>> defines;
        if (program.variant == core::ProgramVariant::clip) {
            defines.emplace_back("D3D9_CLIP_PLANES", "1");
        } else if (program.variant == core::ProgramVariant::alpha) {
            defines.emplace_back("D3D9_ALPHA_TEST", "1");
        }
        for (unsigned slot = 0; slot < 16; ++slot)
            if (program.shadow_mask & (1u << slot))
                defines.emplace_back("D3D9_SHADOW_SLOT_" + std::to_string(slot),
                                     "1");
        auto blob = dxc_.compile(translated->hlsl, translated->target, defines);
        if (!blob) {
            return std::unexpected("shader " + blob.error());
        }
        ++compiled;
        if (!write_root_.empty()) {
            const auto path = core::dxil_cache_path(
                write_root_, sm2::kTranslatorVersion, program);
            std::error_code error;
            std::filesystem::create_directories(path.parent_path(), error);
            std::ofstream out(path, std::ios::binary);
            out.write(reinterpret_cast<const char*>(blob->data()),
                      static_cast<std::streamsize>(blob->size()));
            if (!out) {
                return std::unexpected("write " + path.string());
            }
        }
        return *blob;
    }
    int compiled = 0;

  private:
    Compiler dxc_;
    std::filesystem::path write_root_;
};
#endif

// --- Frame -------------------------------------------------------------------

struct Vertex {
    float x, y, z, w;
    float u, v;
    DWORD colour;
};
static_assert(sizeof(Vertex) == 28);

std::array<Vertex, 4> quad(float x0, float y0, float x1, float y1, float z,
                           DWORD colour, float u0 = 0.0F, float v0 = 0.0F,
                           float u1 = 1.0F, float v1 = 1.0F) {
    // Strip order (x0, y0), (x1, y0), (x0, y1), (x1, y1): clockwise on
    // screen, the front face of D3D9.
    return {Vertex{x0, y0, z, 1.0F, u0, v0, colour},
            Vertex{x1, y0, z, 1.0F, u1, v0, colour},
            Vertex{x0, y1, z, 1.0F, u0, v1, colour},
            Vertex{x1, y1, z, 1.0F, u1, v1, colour}};
}

void ortho(IDirect3DDevice9* d, float width, float height) {
    const float m[16] = {2.0F / width, 0.0F, 0.0F, -1.0F, 0.0F, -2.0F / height,
                         0.0F,         1.0F, 0.0F, 0.0F,  1.0F, 0.0F,
                         0.0F,         0.0F, 0.0F, 1.0F};
    d->SetVertexShaderConstantF(0, m, 4);
}

bool hr_ok(HRESULT hr, const char* what, std::string& why) {
    if (FAILED(hr)) {
        why = std::string(what) + " " +
              std::to_string(static_cast<unsigned long>(hr));
        return false;
    }
    return true;
}

template <class F>
bool fill_texture(IDirect3DTexture9* t, UINT level, UINT rows, F&& fill,
                  std::string& why) {
    D3DLOCKED_RECT locked{};
    if (!hr_ok(t->LockRect(level, &locked, nullptr, 0), "LockRect", why)) {
        return false;
    }
    for (UINT y = 0; y < rows; ++y) {
        fill(static_cast<std::byte*>(locked.pBits) +
                 static_cast<std::size_t>(y) * static_cast<UINT>(locked.Pitch),
             y);
    }
    return hr_ok(t->UnlockRect(level), "UnlockRect", why);
}

using Image = std::vector<std::uint32_t>;

bool read_back(IDirect3DDevice9* d, IDirect3DSurface9* target, UINT width,
               UINT height, Image& out, std::string& why) {
    ComPtr<IDirect3DSurface9> sys;
    if (!hr_ok(d->CreateOffscreenPlainSurface(width, height, D3DFMT_X8R8G8B8,
                                              D3DPOOL_SYSTEMMEM, &sys, nullptr),
               "CreateOffscreenPlainSurface", why) ||
        !hr_ok(d->GetRenderTargetData(target, sys.Get()), "GetRenderTargetData",
               why)) {
        return false;
    }
    D3DLOCKED_RECT locked{};
    if (!hr_ok(sys->LockRect(&locked, nullptr, D3DLOCK_READONLY),
               "LockRect readback", why)) {
        return false;
    }
    out.resize(static_cast<std::size_t>(width) * height);
    for (UINT y = 0; y < height; ++y) {
        std::memcpy(out.data() + static_cast<std::size_t>(y) * width,
                    static_cast<const std::byte*>(locked.pBits) +
                        static_cast<std::size_t>(y) *
                            static_cast<UINT>(locked.Pitch),
                    static_cast<std::size_t>(width) * 4);
    }
    sys->UnlockRect();
    return true;
}

// Our device only, once its refusals were counted: some are wanted here.
void lock_ways(IDirect3DDevice9* d) {
    d->BeginScene();
    // The other ways to lock them: nothing goes stale, and
    // a lock inside another one is of the same bytes or refused.
    ComPtr<IDirect3DVertexBuffer9> both;
    ComPtr<IDirect3DVertexBuffer9> dynamic;
    if (FAILED(
            d->CreateVertexBuffer(64, 0, 0, D3DPOOL_DEFAULT, &both, nullptr)) ||
        FAILED(d->CreateVertexBuffer(64, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY,
                                     0, D3DPOOL_DEFAULT, &dynamic, nullptr))) {
        check(false, "locked buffers");
        return;
    }
    const auto put = [&](DWORD flags, int value) {
        void* at = nullptr;
        const HRESULT locked = both->Lock(0, 64, &at, flags);
        if (SUCCEEDED(locked)) {
            std::memset(at, value, 64);
            both->Unlock();
        }
        return SUCCEEDED(locked);
    };
    bool wrote = true;
    for (int i = 1; i <= 6; ++i) {
        wrote = put(0, i) && wrote;
    }
    wrote = put(D3DLOCK_NO_DIRTY_UPDATE, 77) && wrote;
    void* first = nullptr;
    void* second = nullptr;
    both->Lock(0, 0, &first, D3DLOCK_READONLY);
    check(wrote && first != nullptr &&
              *static_cast<const unsigned char*>(first) == 77,
          "last bytes after a lock without dirty update");
    check(both->Lock(0, 0, &second, 0) == D3DERR_INVALIDCALL,
          "static lock inside a read-only one refused");
    both->Unlock();
    both->Lock(0, 0, &first, D3DLOCK_NO_DIRTY_UPDATE);
    check(both->Lock(0, 0, &second, 0) == D3DERR_INVALIDCALL,
          "static lock inside another refused");
    both->Unlock();
    for (const DWORD outer :
         {DWORD{0}, DWORD{D3DLOCK_READONLY}, DWORD{D3DLOCK_NOOVERWRITE},
          DWORD{D3DLOCK_DISCARD}}) {
        for (const DWORD inner :
             {DWORD{0}, DWORD{D3DLOCK_READONLY}, DWORD{D3DLOCK_NOOVERWRITE},
              DWORD{D3DLOCK_DISCARD}}) {
            // The GPU reads the version that is there.
            d->SetStreamSource(0, dynamic.Get(), 0, 16);
            d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
            first = second = nullptr;
            dynamic->Lock(0, 0, &first, outer);
            dynamic->Lock(0, 0, &second, inner);
            check(first != nullptr && first == second,
                  "dynamic lock inside another: the same bytes");
            dynamic->Unlock();
            dynamic->Unlock();
        }
    }
    // Large versions, all in the queue: the game must never wait for one.
    ComPtr<IDirect3DVertexBuffer9> large;
    dev::DirectStats before;
    dev::DirectStats after;
    if (FAILED(d->CreateVertexBuffer(300U << 10,
                                     D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0,
                                     D3DPOOL_DEFAULT, &large, nullptr))) {
        check(false, "large dynamic buffer");
        return;
    }
    d->SetStreamSource(0, large.Get(), 0, 16);
    dev::direct_device_stats(d, before);
    for (int i = 0; i < 64; ++i) {
        void* at = nullptr;
        if (SUCCEEDED(large->Lock(0, 0, &at, D3DLOCK_DISCARD))) {
            std::memset(at, i, 300U << 10);
            large->Unlock();
        }
        d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
    }
    dev::direct_device_stats(d, after);
    check(after.thread_waits <= before.thread_waits + 1,
          "64 large versions without waiting");
    // One page each, far more pages than megabytes.
    ComPtr<IDirect3DVertexBuffer9> single;
    if (FAILED(d->CreateVertexBuffer(100U << 10,
                                     D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0,
                                     D3DPOOL_DEFAULT, &single, nullptr))) {
        check(false, "dynamic buffer of one page");
        return;
    }
    d->SetStreamSource(0, single.Get(), 0, 16);
    dev::direct_device_stats(d, before);
    for (int i = 0; i < 500; ++i) {
        void* at = nullptr;
        if (SUCCEEDED(single->Lock(0, 0, &at, D3DLOCK_DISCARD))) {
            std::memset(at, i, 64);
            single->Unlock();
        }
        d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
    }
    dev::direct_device_stats(d, after);
    check(after.thread_waits <= before.thread_waits + 1,
          "500 pages of one block without waiting");
    d->SetStreamSource(0, nullptr, 0, 0);
    d->EndScene();
}

// One menu-like frame: textures of four formats with blending, alpha test,
// clip plane, render to texture, depth, culling, dynamic and static buffers,
// fan, UP draws, scissor, MSAA resolve. `msaa` only when both devices have it.
bool render_frame(IDirect3DDevice9* d, bool msaa, Image& out,
                  std::string& why) {
    const auto vs_tokens = menu_vs();
    const auto ps_tokens = texture_ps();
    const auto colour_tokens = colour_ps();
    ComPtr<IDirect3DVertexShader9> vs;
    ComPtr<IDirect3DPixelShader9> ps;
    ComPtr<IDirect3DPixelShader9> cps;
    if (!hr_ok(d->CreateVertexShader(
                   reinterpret_cast<const DWORD*>(vs_tokens.data()), &vs),
               "CreateVertexShader", why) ||
        !hr_ok(d->CreatePixelShader(
                   reinterpret_cast<const DWORD*>(ps_tokens.data()), &ps),
               "CreatePixelShader", why) ||
        !hr_ok(d->CreatePixelShader(
                   reinterpret_cast<const DWORD*>(colour_tokens.data()), &cps),
               "CreatePixelShader colour", why)) {
        return false;
    }
    const D3DVERTEXELEMENT9 elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION,
         0},
        {0, 16, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT,
         D3DDECLUSAGE_TEXCOORD, 0},
        {0, 24, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,
         0},
        D3DDECL_END()};
    ComPtr<IDirect3DVertexDeclaration9> decl;
    if (!hr_ok(d->CreateVertexDeclaration(elements, &decl),
               "CreateVertexDeclaration", why)) {
        return false;
    }
    // Textures.
    ComPtr<IDirect3DTexture9> gradient;
    ComPtr<IDirect3DTexture9> dxt1;
    ComPtr<IDirect3DTexture9> luminance;
    ComPtr<IDirect3DTexture9> cutout;
    if (!hr_ok(d->CreateTexture(64, 64, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                &gradient, nullptr),
               "CreateTexture gradient", why) ||
        !fill_texture(
            gradient.Get(), 0, 64,
            [](std::byte* row, UINT y) {
                auto* p = reinterpret_cast<std::uint32_t*>(row);
                for (UINT x = 0; x < 64; ++x) {
                    p[x] = ((x * 4) << 24) | ((x * 4) << 16) | ((y * 4) << 8) |
                           0x80U;
                }
            },
            why)) {
        return false;
    }
    if (!hr_ok(d->CreateTexture(32, 32, 1, 0, D3DFMT_DXT1, D3DPOOL_MANAGED,
                                &dxt1, nullptr),
               "CreateTexture dxt1", why) ||
        !fill_texture(
            dxt1.Get(), 0, 8,
            [](std::byte* row, UINT by) {
                for (UINT bx = 0; bx < 8; ++bx) {
                    const std::uint16_t c0 = static_cast<std::uint16_t>(
                        0x8000U | ((bx * 4U) << 11) | (by << 5));
                    const std::uint16_t c1 =
                        static_cast<std::uint16_t>((by * 4U) | (bx << 6));
                    const std::uint32_t indices =
                        0xe4e4e4e4U ^ (bx * 0x01010101U) ^ (by << 3);
                    std::memcpy(row + bx * 8, &c0, 2);
                    std::memcpy(row + bx * 8 + 2, &c1, 2);
                    std::memcpy(row + bx * 8 + 4, &indices, 4);
                }
            },
            why)) {
        return false;
    }
    if (!hr_ok(d->CreateTexture(16, 16, 1, 0, D3DFMT_L8, D3DPOOL_MANAGED,
                                &luminance, nullptr),
               "CreateTexture l8", why) ||
        !fill_texture(
            luminance.Get(), 0, 16,
            [](std::byte* row, UINT y) {
                for (UINT x = 0; x < 16; ++x) {
                    row[x] = static_cast<std::byte>((x * 16 + y * 4) & 0xff);
                }
            },
            why)) {
        return false;
    }
    if (!hr_ok(d->CreateTexture(32, 32, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                &cutout, nullptr),
               "CreateTexture cutout", why) ||
        !fill_texture(
            cutout.Get(), 0, 32,
            [](std::byte* row, UINT y) {
                auto* p = reinterpret_cast<std::uint32_t*>(row);
                for (UINT x = 0; x < 32; ++x) {
                    const std::uint32_t a =
                        ((x / 4 + y / 4) % 2) != 0 ? 255U : (x * 8U) & 0xffU;
                    p[x] = (a << 24) | 0x0000ffffU;
                }
            },
            why)) {
        return false;
    }
    ComPtr<IDirect3DSurface9> backbuffer;
    ComPtr<IDirect3DSurface9> depth;
    if (!hr_ok(d->GetRenderTarget(0, &backbuffer), "GetRenderTarget", why) ||
        !hr_ok(d->GetDepthStencilSurface(&depth), "GetDepthStencilSurface",
               why)) {
        return false;
    }
    const float tint[4] = {1.0F, 1.0F, 1.0F, 1.0F};
    d->SetVertexDeclaration(decl.Get());
    d->SetVertexShader(vs.Get());
    d->SetPixelShaderConstantF(0, tint, 1);
    d->SetRenderState(D3DRS_LIGHTING, FALSE);
    d->BeginScene();
    d->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff203040U, 1.0F,
             0);
    d->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);

    // Render to texture.
    ComPtr<IDirect3DTexture9> target;
    ComPtr<IDirect3DSurface9> target_surface;
    if (!hr_ok(d->CreateTexture(128, 128, 1, D3DUSAGE_RENDERTARGET,
                                D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &target,
                                nullptr),
               "CreateTexture target", why) ||
        !hr_ok(target->GetSurfaceLevel(0, &target_surface), "GetSurfaceLevel",
               why) ||
        !hr_ok(d->SetRenderTarget(0, target_surface.Get()), "SetRenderTarget",
               why)) {
        return false;
    }
    ortho(d, 128.0F, 128.0F);
    d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff808000U, 1.0F, 0);
    d->SetPixelShader(cps.Get());
    const Vertex triangle[3] = {
        {8.25F, 8.25F, 0.5F, 1.0F, 0, 0, 0xffff0000U},
        {120.25F, 30.25F, 0.5F, 1.0F, 0, 0, 0xff00ff00U},
        {40.25F, 120.25F, 0.5F, 1.0F, 0, 0, 0xff0000ffU}};
    d->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, triangle, sizeof(Vertex));
    d->SetRenderTarget(0, backbuffer.Get());
    ortho(d, static_cast<float>(kWidth), static_cast<float>(kHeight));

    // A: gradient, linear, alpha blending.
    d->SetPixelShader(ps.Get());
    d->SetTexture(0, gradient.Get());
    d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    d->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    d->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    d->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    d->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    auto q = quad(8.25F, 8.25F, 136.25F, 72.25F, 0.5F, 0xffffffffU);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);

    // B: DXT1, point.
    d->SetTexture(0, dxt1.Get());
    d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    q = quad(144.25F, 8.25F, 208.25F, 72.25F, 0.5F, 0xffffffffU);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));

    // C: L8, linear, tinted by the vertex colour.
    d->SetTexture(0, luminance.Get());
    d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    q = quad(216.25F, 8.25F, 312.25F, 72.25F, 0.5F, 0xffffc080U);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));

    // D: alpha test GREATER 0x80 (variant .alpha of the pixel program).
    d->SetTexture(0, cutout.Get());
    d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    d->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
    d->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATER);
    d->SetRenderState(D3DRS_ALPHAREF, 0x80);
    q = quad(8.25F, 80.25F, 72.25F, 144.25F, 0.5F, 0xffffffffU);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);

    // F: the render target texture, point.
    d->SetTexture(0, target.Get());
    q = quad(80.25F, 80.25F, 144.25F, 144.25F, 0.5F, 0xffffffffU);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    d->SetTexture(0, nullptr);

    // E: clip plane x_clip >= 0.5, i.e. x >= 240 (variant .clip).
    d->SetPixelShader(cps.Get());
    const float plane[4] = {1.0F, 0.0F, 0.0F, -0.5F};
    d->SetClipPlane(0, plane);
    d->SetRenderState(D3DRS_CLIPPLANEENABLE, D3DCLIPPLANE0);
    q = quad(200.25F, 80.25F, 312.25F, 144.25F, 0.5F, 0xffff8000U);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    d->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);

    // Depth: green at z 0.5, then red at z 0.7 behind it.
    d->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
    q = quad(152.25F, 150.25F, 192.25F, 190.25F, 0.5F, 0xff00ff00U);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    q = quad(172.25F, 170.25F, 212.25F, 210.25F, 0.7F, 0xffff0000U);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    d->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);

    // Culling: counter-clockwise magenta quad culled, clockwise yellow drawn.
    q = quad(220.25F, 150.25F, 260.25F, 190.25F, 0.5F, 0xffff00ffU);
    std::swap(q[1], q[2]);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    q = quad(270.25F, 150.25F, 310.25F, 190.25F, 0.5F, 0xffffff00U);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));

    // Dynamic vertex buffer: DISCARD then NOOVERWRITE.
    ComPtr<IDirect3DVertexBuffer9> dynamic;
    if (!hr_ok(d->CreateVertexBuffer(16 * sizeof(Vertex),
                                     D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0,
                                     D3DPOOL_DEFAULT, &dynamic, nullptr),
               "CreateVertexBuffer dynamic", why)) {
        return false;
    }
    void* data = nullptr;
    q = quad(8.25F, 150.25F, 48.25F, 190.25F, 0.5F, 0xff40c0ffU);
    if (!hr_ok(dynamic->Lock(0, 4 * sizeof(Vertex), &data, D3DLOCK_DISCARD),
               "Lock discard", why)) {
        return false;
    }
    std::memcpy(data, q.data(), sizeof(q));
    dynamic->Unlock();
    d->SetStreamSource(0, dynamic.Get(), 0, sizeof(Vertex));
    d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
    q = quad(56.25F, 150.25F, 96.25F, 190.25F, 0.5F, 0xffc040ffU);
    if (!hr_ok(dynamic->Lock(4 * sizeof(Vertex), 4 * sizeof(Vertex), &data,
                             D3DLOCK_NOOVERWRITE),
               "Lock nooverwrite", why)) {
        return false;
    }
    std::memcpy(data, q.data(), sizeof(q));
    dynamic->Unlock();
    d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 4, 2);

    // Static buffers, indexed list with a base vertex.
    ComPtr<IDirect3DVertexBuffer9> statics;
    ComPtr<IDirect3DIndexBuffer9> indices;
    if (!hr_ok(d->CreateVertexBuffer(8 * sizeof(Vertex), D3DUSAGE_WRITEONLY, 0,
                                     D3DPOOL_MANAGED, &statics, nullptr),
               "CreateVertexBuffer static", why) ||
        !hr_ok(d->CreateIndexBuffer(6 * 2, D3DUSAGE_WRITEONLY, D3DFMT_INDEX16,
                                    D3DPOOL_MANAGED, &indices, nullptr),
               "CreateIndexBuffer", why)) {
        return false;
    }
    if (!hr_ok(statics->Lock(0, 0, &data, 0), "Lock static", why)) {
        return false;
    }
    q = quad(0.0F, 0.0F, 4.0F, 4.0F, 0.5F, 0xff000000U);
    std::memcpy(data, q.data(), sizeof(q));
    q = quad(104.25F, 150.25F, 144.25F, 190.25F, 0.5F, 0xff80ff80U);
    std::memcpy(static_cast<std::byte*>(data) + sizeof(q), q.data(), sizeof(q));
    statics->Unlock();
    if (!hr_ok(indices->Lock(0, 0, &data, 0), "Lock indices", why)) {
        return false;
    }
    const std::uint16_t list[6] = {0, 1, 2, 2, 1, 3};
    std::memcpy(data, list, sizeof(list));
    indices->Unlock();
    d->SetStreamSource(0, statics.Get(), 0, sizeof(Vertex));
    d->SetIndices(indices.Get());
    d->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 4, 0, 4, 0, 2);

    ComPtr<IDirect3DStateBlock9> all, pixel_block, vertex_block;
    d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    if (!hr_ok(d->CreateStateBlock(D3DSBT_ALL, &all), "all states", why) ||
        !hr_ok(d->CreateStateBlock(D3DSBT_PIXELSTATE, &pixel_block),
               "pixel states", why) ||
        !hr_ok(d->CreateStateBlock(D3DSBT_VERTEXSTATE, &vertex_block),
               "vertex states", why))
        return false;
    d->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_CW);
    pixel_block->Apply();
    DWORD z = 0, cull = 0;
    d->GetRenderState(D3DRS_ZWRITEENABLE, &z);
    d->GetRenderState(D3DRS_CULLMODE, &cull);
    check(z == FALSE && cull == D3DCULL_CW, "pixel state mask");
    vertex_block->Apply();
    d->GetRenderState(D3DRS_CULLMODE, &cull);
    check(cull == D3DCULL_NONE, "vertex state mask");
    d->SetStreamSource(0, nullptr, 0, 0);
    d->SetIndices(nullptr);
    all->Apply();
    if (!hr_ok(indices->Lock(0, 0, &data, 0), "fan lock", why))
        return false;
    const std::uint16_t ring[] = {0, 1, 0, 1, 3, 2};
    std::memcpy(data, ring, sizeof(ring));
    indices->Unlock();
    check(d->DrawIndexedPrimitive(D3DPT_TRIANGLEFAN, 0, 0, 4, 2, 2) == S_OK,
          "fan buffer");
    if (dev::is_direct_device(d)) {
        // Two instances of the same 40 x 40 quad. Stream 1 supplies the
        // final colour. The second matches the reference's single draw.
        D3DVERTEXELEMENT9 split[]{elements[0], elements[1], elements[2],
                                  D3DDECL_END()};
        split[2].Stream = 1;
        split[2].Offset = 0;
        ComPtr<IDirect3DVertexDeclaration9> instanced;
        ComPtr<IDirect3DVertexBuffer9> colours;
        ComPtr<IDirect3DQuery9> event, coverage;
        const DWORD values[] = {0xffff0000U, 0xff80ff80U};
        if (!hr_ok(d->CreateVertexDeclaration(split, &instanced),
                   "split declaration", why) ||
            !hr_ok(d->CreateVertexBuffer(sizeof(values), D3DUSAGE_WRITEONLY, 0,
                                         D3DPOOL_MANAGED, &colours, nullptr),
                   "colours", why) ||
            !hr_ok(colours->Lock(0, 0, &data, 0), "lock colours", why) ||
            !hr_ok(d->CreateQuery(D3DQUERYTYPE_EVENT, &event), "event", why) ||
            !hr_ok(d->CreateQuery(D3DQUERYTYPE_OCCLUSION, &coverage),
                   "occlusion", why))
            return false;
        std::memcpy(data, values, sizeof(values));
        colours->Unlock();
        d->SetVertexDeclaration(instanced.Get());
        d->SetStreamSource(1, colours.Get(), 0, sizeof(DWORD));
        check(d->SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | 2U) ==
                      S_OK &&
                  d->SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA |
                                                1U) == S_OK,
              "two streams");
        if (!hr_ok(indices->Lock(0, 0, &data, 0), "indices restore", why))
            return false;
        std::memcpy(data, list, sizeof(list));
        indices->Unlock();
        check(coverage->Issue(D3DISSUE_BEGIN) == S_OK &&
                  d->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 4, 0, 4, 0, 2) ==
                      S_OK &&
                  coverage->Issue(D3DISSUE_END) == S_OK &&
                  event->Issue(D3DISSUE_END) == S_OK,
              "instanced coverage");
        check(event->GetData(nullptr, 0, 0) == S_FALSE &&
                  coverage->GetData(nullptr, 0, 0) == S_FALSE,
              "no implicit flush");
        BOOL ready = FALSE;
        DWORD samples = 0;
        auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        HRESULT hr = event->GetData(&ready, sizeof(ready), D3DGETDATA_FLUSH);
        while (hr == S_FALSE && std::chrono::steady_clock::now() < until) {
            Sleep(1);
            hr = event->GetData(&ready, sizeof(ready), 0);
        }
        check(hr == S_OK && ready &&
                  coverage->GetData(&samples, sizeof(samples), 0) == S_OK &&
                  samples == 3200,
              "two instances of 1600 samples");
        std::printf("instance samples=%lu\n",
                    static_cast<unsigned long>(samples));
        d->SetStreamSourceFreq(0, 1);
        d->SetStreamSourceFreq(1, 1);
        d->SetStreamSource(1, nullptr, 0, 0);
        d->SetVertexDeclaration(decl.Get());
        coverage->Issue(D3DISSUE_BEGIN);
        d->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
        event->Issue(D3DISSUE_END);
        event->GetData(nullptr, 0, D3DGETDATA_FLUSH);
        d->DrawIndexedPrimitive(D3DPT_TRIANGLELIST, 0, 0, 4, 0, 2);
        coverage->Issue(D3DISSUE_END);
        until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        do {
            hr = coverage->GetData(&samples, sizeof(samples), D3DGETDATA_FLUSH);
        } while (hr == S_FALSE && std::chrono::steady_clock::now() < until);
        check(hr == S_OK && samples == 32, "split query on reset streams");
        coverage->Issue(D3DISSUE_BEGIN);
        coverage->Issue(D3DISSUE_END);
        coverage.Reset(); // heap and readback still in flight
    }

    // Static buffers rewritten between draws, as the game does at every frame:
    // each draw must see the bytes of its own turn.
    ComPtr<IDirect3DVertexBuffer9> again, kept, plain;
    if (!hr_ok(d->CreateVertexBuffer(8 * sizeof(Vertex), D3DUSAGE_WRITEONLY, 0,
                                     D3DPOOL_DEFAULT, &again, nullptr),
               "rewritten buffer", why) ||
        !hr_ok(d->CreateVertexBuffer(8 * sizeof(Vertex), 0, 0, D3DPOOL_MANAGED,
                                     &kept, nullptr),
               "rewritten managed buffer", why) ||
        !hr_ok(d->CreateVertexBuffer(8 * sizeof(Vertex),
                                     D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0,
                                     D3DPOOL_DEFAULT, &plain, nullptr),
               "dynamic buffer without flags", why) ||
        !hr_ok(plain->Lock(0, 0, &data, D3DLOCK_DISCARD), "plain fill", why)) {
        return false;
    }
    std::memset(data, 0, 8 * sizeof(Vertex));
    q = quad(8.25F, 208.25F, 18.25F, 214.25F, 0.5F, 0xffffffffU);
    std::memcpy(data, q.data(), sizeof(q));
    plain->Unlock();
    if (!hr_ok(again->Lock(0, 0, &data, 0), "rewritten fill", why)) {
        return false;
    }
    std::memset(data, 0, 8 * sizeof(Vertex));
    q = quad(8.25F, 196.25F, 18.25F, 204.25F, 0.5F, 0xffffffffU);
    std::memcpy(data, q.data(), sizeof(q));
    again->Unlock();
    d->SetStreamSource(0, again.Get(), 0, sizeof(Vertex));
    std::array<Vertex, 8> expected{};
    for (unsigned i = 0; i < 12; ++i) {
        const float x = 28.25F + 20.0F * static_cast<float>(i);
        q = quad(x, 196.25F, x + 10.0F, 204.25F, 0.5F,
                 0xff000000U | (0x15U * i << 16) | (0xffU - 0x13U * i));
        const UINT part = i % 2 == 0 ? 0 : 4;
        if (!hr_ok(
                again->Lock(4 * sizeof(Vertex), 4 * sizeof(Vertex), &data, 0),
                "rewritten lock", why)) {
            return false;
        }
        std::memcpy(data, q.data(), sizeof(q));
        again->Unlock();
        d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 4, 2);
        if (!hr_ok(
                kept->Lock(part * sizeof(Vertex), 4 * sizeof(Vertex), &data, 0),
                "rewritten managed lock", why)) {
            return false;
        }
        std::memcpy(data, q.data(), sizeof(q));
        std::ranges::copy(q, expected.begin() + part);
        kept->Unlock();
    }
    // The same without a flag on a dynamic buffer: the first four vertices
    // must be there in every version.
    d->SetStreamSource(0, plain.Get(), 0, sizeof(Vertex));
    for (unsigned i = 0; i < 12; ++i) {
        const float x = 28.25F + 20.0F * static_cast<float>(i);
        q = quad(x, 208.25F, x + 10.0F, 214.25F, 0.5F,
                 0xff000000U | (0x13U * i << 8) | (0xffU - 0x15U * i));
        if (!hr_ok(
                plain->Lock(4 * sizeof(Vertex), 4 * sizeof(Vertex), &data, 0),
                "plain lock", why)) {
            return false;
        }
        std::memcpy(data, q.data(), sizeof(q));
        plain->Unlock();
        d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 4, 2);
        d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
        if (i % 4 == 3) { // rewritten where no draw reads
            q = quad(8.25F, 208.25F, 18.25F, 214.25F, 0.5F,
                     0xff0000ffU + (i << 12));
            plain->Lock(0, 4 * sizeof(Vertex), &data, D3DLOCK_DISCARD);
            std::memcpy(data, q.data(), sizeof(q));
            plain->Unlock();
        }
    }
    d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
    d->SetStreamSource(0, again.Get(), 0, sizeof(Vertex));
    d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2); // never touched again
    if (!hr_ok(kept->Lock(0, 0, &data, D3DLOCK_READONLY), "read again", why)) {
        return false;
    }
    check(std::memcmp(data, expected.data(), sizeof(expected)) == 0,
          "rewritten bytes read again");
    kept->Unlock();

    q = quad(67.25F, 130.25F, 77.25F, 140.25F, 0.5F, 0xff5588aaU);
    const DWORD fan32[] = {0, 1, 3, 2};
    check(d->DrawIndexedPrimitiveUP(D3DPT_TRIANGLEFAN, 0, 4, 2, fan32,
                                    D3DFMT_INDEX32, q.data(),
                                    sizeof(Vertex)) == S_OK,
          "fan UP");
    if (dev::is_direct_device(d)) {
        d->SetRenderState(D3DRS_POINTSPRITEENABLE, TRUE);
        d->SetRenderState(D3DRS_POINTSIZE, std::bit_cast<DWORD>(10.0F));
        const Vertex point{210.25F, 135.25F, 0.5F, 1, 0, 0, 0xff00ffffU};
        check(d->DrawPrimitiveUP(D3DPT_POINTLIST, 1, &point, sizeof(Vertex)) ==
                  S_OK,
              "point sprite");
        d->SetRenderState(D3DRS_POINTSPRITEENABLE, FALSE);
        d->SetRenderState(D3DRS_POINTSIZE, std::bit_cast<DWORD>(1.0F));
    } else {
        const auto square =
            quad(205.25F, 130.25F, 215.25F, 140.25F, 0.5F, 0xff00ffffU);
        d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, square.data(),
                           sizeof(Vertex));
    }
    // A normal depth read is 0.25 in red. A comparison against the
    // vertex shader's zero reference must instead give white.
    if (dev::is_direct_device(d)) {
        ComPtr<IDirect3DTexture9> shadow;
        ComPtr<IDirect3DSurface9> zsurf;
        if (!hr_ok(d->CreateTexture(kWidth, kHeight, 1, D3DUSAGE_DEPTHSTENCIL,
                                    D3DFMT_D16, D3DPOOL_DEFAULT, &shadow,
                                    nullptr),
                   "shadow texture", why) ||
            !hr_ok(shadow->GetSurfaceLevel(0, &zsurf), "shadow plane", why) ||
            !hr_ok(d->SetDepthStencilSurface(zsurf.Get()), "bind shadow",
                   why) ||
            !hr_ok(d->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 0.25F, 0),
                   "clear shadow", why))
            return false;
        d->SetDepthStencilSurface(depth.Get());
        d->SetTexture(0, shadow.Get());
        d->SetPixelShader(ps.Get());
        const float white[4] = {1, 1, 1, 1};
        d->SetPixelShaderConstantF(0, white, 1);
    }
    const auto patch =
        quad(51.25F, 130.25F, 61.25F, 140.25F, 0.5F, 0xffffffffU);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, patch.data(), sizeof(Vertex));
    d->SetTexture(0, nullptr);
    d->SetPixelShader(cps.Get());
    // A raw zero/one colour would go dark if normalized as UNORM.
    struct RawVertex {
        short pos[4];
        short uv[2];
        BYTE colour[4];
    };
    const RawVertex raw[] = {{{-8, 130, 0, 1}, {-5, 0}, {1, 0, 1, 1}},
                             {{24, 130, 0, 1}, {1, 0}, {1, 0, 1, 1}},
                             {{-8, 140, 0, 1}, {0, 1}, {1, 0, 1, 1}},
                             {{24, 140, 0, 1}, {1, 1}, {1, 0, 1, 1}}};
    D3DVERTEXELEMENT9 raw_elements[]{elements[0], elements[1], elements[2],
                                     D3DDECL_END()};
    raw_elements[0].Type = D3DDECLTYPE_SHORT4;
    raw_elements[1].Type = D3DDECLTYPE_SHORT2;
    raw_elements[1].Offset = 8;
    raw_elements[2].Type = D3DDECLTYPE_UBYTE4;
    raw_elements[2].Offset = 12;
    ComPtr<IDirect3DVertexDeclaration9> raw_decl;
    if (!hr_ok(d->CreateVertexDeclaration(raw_elements, &raw_decl),
               "raw declaration", why))
        return false;
    d->SetVertexDeclaration(raw_decl.Get());
    if (dev::is_direct_device(d)) {
        // More than 128 sampler tables in the same scene. A rollover
        // inside draw preparation must not lose the converted streams.
        dev::DirectStats start, finish;
        dev::direct_device_stats(d, start);
        d->SetPixelShader(ps.Get());
        d->SetTexture(0, gradient.Get());
        for (int i = 1; i <= 130; ++i) {
            d->SetSamplerState(0, D3DSAMP_MIPMAPLODBIAS,
                               std::bit_cast<DWORD>(float(i) / 64.0F));
            if (FAILED(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, raw,
                                          sizeof(RawVertex))))
                return false;
        }
        dev::direct_device_stats(d, finish);
        check(finish.flushes > start.flushes &&
                  finish.draws - start.draws == 130 &&
                  finish.refusals == start.refusals,
              "raw input over sampler rollover");
        d->SetSamplerState(0, D3DSAMP_MIPMAPLODBIAS, 0);
        d->SetTexture(0, nullptr);
        d->SetPixelShader(cps.Get());
        ComPtr<IDirect3DVertexBuffer9> buffer;
        void* dst = nullptr;
        if (FAILED(d->CreateVertexBuffer(sizeof(raw), 0, 0, D3DPOOL_DEFAULT,
                                         &buffer, nullptr)) ||
            FAILED(buffer->Lock(0, 0, &dst, 0)))
            return false;
        std::memcpy(dst, raw, sizeof(raw));
        for (auto i = 0U; i < 4; ++i)
            static_cast<RawVertex*>(dst)[i].colour[0] = 0;
        if (FAILED(buffer->Unlock()) ||
            FAILED(d->SetStreamSource(0, buffer.Get(), 0, sizeof(RawVertex))))
            return false;
        dev::direct_device_stats(d, start);
        for (int i = 0; i < 1000; ++i) {
            if (FAILED(d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2)))
                return false;
        }
        dev::direct_device_stats(d, finish);
        check(finish.draws - start.draws == 1000 &&
                  finish.raw_conversions - start.raw_conversions == 3 &&
                  finish.raw_bytes - start.raw_bytes == 192 &&
                  finish.raw_readbacks - start.raw_readbacks == 1,
              "three raw streams, one readback over 1000 draws");
        if (FAILED(buffer->Lock(0, 0, &dst, D3DLOCK_READONLY)) ||
            FAILED(buffer->Unlock()) ||
            FAILED(d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2)))
            return false;
        dev::direct_device_stats(d, finish);
        check(finish.raw_conversions - start.raw_conversions == 3 &&
                  finish.raw_readbacks - start.raw_readbacks == 1,
              "read-only lock preserves converted streams");
        if (FAILED(buffer->Lock(0, 0, &dst, 0)))
            return false;
        std::memcpy(dst, raw, sizeof(raw));
        if (FAILED(buffer->Unlock()) ||
            FAILED(d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2)))
            return false;
        dev::direct_device_stats(d, finish);
        check(finish.raw_conversions - start.raw_conversions == 6 &&
                  finish.raw_bytes - start.raw_bytes == 384 &&
                  finish.raw_readbacks - start.raw_readbacks == 2,
              "write refreshes three streams with one readback");
        d->SetStreamSource(0, nullptr, 0, 0);
    } else {
        check(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, raw,
                                 sizeof(RawVertex)) == S_OK,
              "signed and unsigned raw inputs");
    }
    d->SetVertexDeclaration(decl.Get());
    // Fan through DrawPrimitiveUP.
    const auto f = quad(8.25F, 200.25F, 48.25F, 236.25F, 0.5F, 0xffffffffU);
    const Vertex fan[4] = {f[0], f[1], f[3], f[2]};
    d->DrawPrimitiveUP(D3DPT_TRIANGLEFAN, 2, fan, sizeof(Vertex));

    // Indexed UP with a minimum vertex index.
    const auto g = quad(56.25F, 200.25F, 96.25F, 236.25F, 0.5F, 0xff8080ffU);
    const Vertex up[6] = {g[0], g[0], g[0], g[1], g[2], g[3]};
    const std::uint16_t up_indices[6] = {2, 3, 4, 4, 3, 5};
    d->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 2, 4, 2, up_indices,
                              D3DFMT_INDEX16, up, sizeof(Vertex));

    // Scissor.
    d->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
    const RECT scissor{110, 200, 130, 236};
    d->SetScissorRect(&scissor);
    q = quad(104.25F, 200.25F, 144.25F, 236.25F, 0.5F, 0xffffffffU);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    d->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);

    // MSAA target resolved by StretchRect, then sampled.
    if (msaa) {
        ComPtr<IDirect3DSurface9> ms;
        ComPtr<IDirect3DTexture9> resolved;
        ComPtr<IDirect3DSurface9> resolved_surface;
        if (!hr_ok(d->CreateRenderTarget(64, 64, D3DFMT_A8R8G8B8,
                                         D3DMULTISAMPLE_4_SAMPLES, 0, FALSE,
                                         &ms, nullptr),
                   "CreateRenderTarget msaa", why) ||
            !hr_ok(d->CreateTexture(64, 64, 1, D3DUSAGE_RENDERTARGET,
                                    D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &resolved,
                                    nullptr),
                   "CreateTexture resolved", why) ||
            !hr_ok(resolved->GetSurfaceLevel(0, &resolved_surface),
                   "GetSurfaceLevel resolved", why)) {
            return false;
        }
        d->SetRenderTarget(0, ms.Get());
        d->SetDepthStencilSurface(nullptr);
        ortho(d, 64.0F, 64.0F);
        d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000U, 1.0F, 0);
        const Vertex tri[3] = {{2.0F, 2.0F, 0.5F, 1.0F, 0, 0, 0xffffffffU},
                               {62.0F, 20.0F, 0.5F, 1.0F, 0, 0, 0xffffffffU},
                               {10.0F, 62.0F, 0.5F, 1.0F, 0, 0, 0xffffffffU}};
        d->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, tri, sizeof(Vertex));
        d->SetRenderTarget(0, backbuffer.Get());
        d->SetDepthStencilSurface(depth.Get());
        if (!hr_ok(d->StretchRect(ms.Get(), nullptr, resolved_surface.Get(),
                                  nullptr, D3DTEXF_NONE),
                   "StretchRect resolve", why)) {
            return false;
        }
        if (dev::is_direct_device(d)) {
            ComPtr<IDirect3DSurface9> ms_copy, ds_a, ds_b;
            if (!hr_ok(d->CreateRenderTarget(64, 64, D3DFMT_A8R8G8B8,
                                             D3DMULTISAMPLE_4_SAMPLES, 99,
                                             FALSE, &ms_copy, nullptr),
                       "4x adapter quality", why) ||
                !hr_ok(d->StretchRect(resolved_surface.Get(), nullptr,
                                      ms_copy.Get(), nullptr, D3DTEXF_POINT),
                       "copy to 4x", why) ||
                !hr_ok(d->StretchRect(ms_copy.Get(), nullptr,
                                      resolved_surface.Get(), nullptr,
                                      D3DTEXF_NONE),
                       "copy from 4x", why) ||
                !hr_ok(d->CreateDepthStencilSurface(64, 64, D3DFMT_D16,
                                                    D3DMULTISAMPLE_NONE, 0,
                                                    FALSE, &ds_a, nullptr),
                       "depth source", why) ||
                !hr_ok(d->CreateDepthStencilSurface(64, 64, D3DFMT_D16,
                                                    D3DMULTISAMPLE_NONE, 0,
                                                    FALSE, &ds_b, nullptr),
                       "depth target", why) ||
                !hr_ok(d->StretchRect(ds_a.Get(), nullptr, ds_b.Get(), nullptr,
                                      D3DTEXF_NONE),
                       "copy depth", why))
                return false;
        }
        ortho(d, static_cast<float>(kWidth), static_cast<float>(kHeight));
        d->SetPixelShader(ps.Get());
        d->SetTexture(0, resolved.Get());
        q = quad(240.25F, 196.25F, 304.25F, 239.75F, 0.5F, 0xffffffffU, 0.0F,
                 0.0F, 1.0F, 0.68F);
        d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
        d->SetTexture(0, nullptr);
    }
    d->EndScene();
    d->SetStreamSource(0, nullptr, 0, 0);
    d->SetIndices(nullptr);
    d->SetVertexShader(nullptr);
    d->SetPixelShader(nullptr);
    d->SetVertexDeclaration(nullptr);
    return read_back(d, backbuffer.Get(), kWidth, kHeight, out, why);
}

// --- Comparison --------------------------------------------------------------

struct Comparison {
    double mean = 0.0;
    double within = 0.0;
    int max = 0;
};

Comparison compare(const Image& a, const Image& b) {
    Comparison c;
    std::uint64_t sum = 0;
    std::size_t close_count = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        int worst = 0;
        for (int shift = 0; shift < 24; shift += 8) {
            const int da = static_cast<int>((a[i] >> shift) & 0xff);
            const int db = static_cast<int>((b[i] >> shift) & 0xff);
            const int diff = std::abs(da - db);
            sum += static_cast<std::uint64_t>(diff);
            worst = std::max(worst, diff);
        }
        c.max = std::max(c.max, worst);
        if (worst <= kWithin) {
            ++close_count;
        }
    }
    c.mean = static_cast<double>(sum) / (3.0 * static_cast<double>(a.size()));
    c.within = static_cast<double>(close_count) / static_cast<double>(a.size());
    return c;
}

void write_ppm(const std::filesystem::path& path, const Image& image,
               UINT width, UINT height, int scale = 1) {
    auto raw_path = path;
    raw_path += ".rgba";
    std::ofstream raw(raw_path, std::ios::binary);
    raw.write(reinterpret_cast<const char*>(image.data()),
              static_cast<std::streamsize>(image.size() * sizeof(image[0])));
    std::ofstream out(path, std::ios::binary);
    out << "P6\n" << width << ' ' << height << "\n255\n";
    for (const auto p : image) {
        const unsigned char rgb[3] = {
            static_cast<unsigned char>(std::min(
                255U, ((p >> 16) & 0xff) * static_cast<unsigned>(scale))),
            static_cast<unsigned char>(std::min(
                255U, ((p >> 8) & 0xff) * static_cast<unsigned>(scale))),
            static_cast<unsigned char>(
                std::min(255U, (p & 0xff) * static_cast<unsigned>(scale)))};
        out.write(reinterpret_cast<const char*>(rgb), 3);
    }
}

Image difference(const Image& a, const Image& b) {
    Image d(a.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        std::uint32_t v = 0;
        for (int shift = 0; shift < 24; shift += 8) {
            const int da = static_cast<int>((a[i] >> shift) & 0xff);
            const int db = static_cast<int>((b[i] >> shift) & 0xff);
            v |= static_cast<std::uint32_t>(std::abs(da - db)) << shift;
        }
        d[i] = v;
    }
    return d;
}

std::uint32_t at(const Image& image, int x, int y) {
    return image[static_cast<std::size_t>(y) * kWidth +
                 static_cast<std::size_t>(x)] &
           0x00ffffffU;
}

// Semantics of our frame alone (independent of the witness).
void semantics(const Image& ours) {
    const auto background = at(ours, 4, 4);
    check(at(ours, 12, 135) == 0xff00ffU, "raw integer assembly");
    check(at(ours, 210, 135) == 0x00ffffU && at(ours, 202, 135) == background &&
              at(ours, 213, 138) == 0x00ffffU,
          "point coverage");
    check(at(ours, 56, 135) == 0xffffffU, "depth comparison");
    check(at(ours, 72, 135) == 0x5588aaU, "32-bit fan coverage");
    check(background == 0x203040U, "background cleared to 0x203040");
    check(at(ours, 240, 170) == background,
          "counterclockwise quad culled (CULL_CCW)");
    check(at(ours, 290, 170) == 0xffff00U, "clockwise quad drawn");
    check(at(ours, 210, 110) == background && at(ours, 280, 110) == 0xff8000U,
          "clip plane cuts left half and draws right half");
    check(at(ours, 182, 180) == 0x00ff00U, "depth test hides red behind green");
    check(at(ours, 205, 205) == 0xff0000U, "red visible outside green");
    check(at(ours, 106, 220) == background && at(ours, 120, 220) == 0xffffffU,
          "scissor draws only inside the rectangle");
    check(at(ours, 28, 218) == 0xffffffU, "fan drawn");
    check(at(ours, 76, 218) == 0x8080ffU, "indexed UP draw with minimum index");
    check(at(ours, 28, 170) == 0x40c0ffU && at(ours, 76, 170) == 0xc040ffU,
          "dynamic buffer DISCARD then NOOVERWRITE");
    check(at(ours, 124, 170) == 0x80ff80U, "static buffers, base vertex 4");
    // Alpha test: cell (0, 0) of the cutout has alpha 0 (cut), cell (1, 0)
    // alpha 255 (kept, cyan).
    check(at(ours, 10, 82) == background && at(ours, 18, 82) == 0x00ffffU,
          "GREATER 0x80 alpha test discards and keeps texels");
}

// --- 3D scene ---------------------------------------------------

// Criterion for the synthetic scene, set before the first measurement.
// Mean absolute difference over R, G and B at
// most 1/255, and at most 0.1 % of the pixels with a channel more than 8/255
// away from the witness.
constexpr double kSceneMeanMax = 1.0;
constexpr double kSceneFarMax = 0.001;
constexpr int kSceneFar = 8;

// Fraction of pixels with a channel more than `limit` away.
double far_fraction(const Image& a, const Image& b, int limit) {
    std::size_t count = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        for (int shift = 0; shift < 24; shift += 8) {
            const int da = static_cast<int>((a[i] >> shift) & 0xff);
            const int db = static_cast<int>((b[i] >> shift) & 0xff);
            if (std::abs(da - db) > limit) {
                ++count;
                break;
            }
        }
    }
    return a.empty()
               ? 0.0
               : static_cast<double>(count) / static_cast<double>(a.size());
}

struct SceneOptions {
    bool msaa = false;        // FP16 and D24S8 with 4 samples on both devices
    bool msaa_scaled = false; // the witness takes a scaled multisampled copy
};

// What a scene reported, compared between the devices.
struct SceneCalls {
    std::array<HRESULT, 6> stretch{};
};

// The 3D-like frame of the vitrine's passes, in miniature: a FP16 target
// with 4 samples and a D24S8 depth of 4 samples (as the retail renderer
// creates them), depth-tested overlapping quads with values above one, an
// alpha-tested texture, a clip plane, a sRGB read, the resolve by
// StretchRect, two reductions drawn by StretchRect (linear), a scaled copy
// of the multisampled target when the witness takes it, then the
// composition on the X8R8G8B8 back buffer, a converting StretchRect from
// FP16 into it (linear, enlarged twice) and a sRGB write. Geometry off the
// pixel centres (no rasterisation ties); the table fog and the point
// filter of StretchRect, first parts of this scene, are measured apart
// (fog_probe, stretch_probe) since the first measurements.
bool render_scene(IDirect3DDevice9* d, const SceneOptions& o, Image& out,
                  SceneCalls& calls, std::string& why) {
    const auto vs_tokens = menu_vs();
    const auto ps_tokens = texture_ps();
    const auto colour_tokens = colour_ps();
    ComPtr<IDirect3DVertexShader9> vs;
    ComPtr<IDirect3DPixelShader9> ps;
    ComPtr<IDirect3DPixelShader9> cps;
    ComPtr<IDirect3DVertexDeclaration9> decl;
    const D3DVERTEXELEMENT9 elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION,
         0},
        {0, 16, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT,
         D3DDECLUSAGE_TEXCOORD, 0},
        {0, 24, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,
         0},
        D3DDECL_END()};
    if (!hr_ok(d->CreateVertexShader(
                   reinterpret_cast<const DWORD*>(vs_tokens.data()), &vs),
               "CreateVertexShader", why) ||
        !hr_ok(d->CreatePixelShader(
                   reinterpret_cast<const DWORD*>(ps_tokens.data()), &ps),
               "CreatePixelShader", why) ||
        !hr_ok(d->CreatePixelShader(
                   reinterpret_cast<const DWORD*>(colour_tokens.data()), &cps),
               "CreatePixelShader colour", why) ||
        !hr_ok(d->CreateVertexDeclaration(elements, &decl),
               "CreateVertexDeclaration", why)) {
        return false;
    }
    ComPtr<IDirect3DTexture9> gradient;
    ComPtr<IDirect3DTexture9> cutout;
    if (!hr_ok(d->CreateTexture(32, 32, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                &gradient, nullptr),
               "CreateTexture gradient", why) ||
        !fill_texture(
            gradient.Get(), 0, 32,
            [](std::byte* row, UINT y) {
                auto* p = reinterpret_cast<std::uint32_t*>(row);
                for (UINT x = 0; x < 32; ++x) {
                    p[x] =
                        0xff000000U | ((x * 8) << 16) | ((y * 8) << 8) | 0x40U;
                }
            },
            why) ||
        !hr_ok(d->CreateTexture(32, 32, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                &cutout, nullptr),
               "CreateTexture cutout", why) ||
        !fill_texture(
            cutout.Get(), 0, 32,
            [](std::byte* row, UINT y) {
                auto* p = reinterpret_cast<std::uint32_t*>(row);
                for (UINT x = 0; x < 32; ++x) {
                    const std::uint32_t a =
                        ((x / 8 + y / 8) % 2) != 0 ? 255U : 0U;
                    p[x] = (a << 24) | 0x00ffc000U;
                }
            },
            why)) {
        return false;
    }
    const D3DFORMAT hdr_format = D3DFMT_A16B16G16R16F;
    const D3DMULTISAMPLE_TYPE samples =
        o.msaa ? D3DMULTISAMPLE_4_SAMPLES : D3DMULTISAMPLE_NONE;
    ComPtr<IDirect3DSurface9> scene;
    ComPtr<IDirect3DSurface9> scene_depth;
    ComPtr<IDirect3DTexture9> resolved;
    ComPtr<IDirect3DTexture9> half;
    ComPtr<IDirect3DTexture9> quarter;
    ComPtr<IDirect3DTexture9> quarter_ms;
    ComPtr<IDirect3DSurface9> resolved_s;
    ComPtr<IDirect3DSurface9> half_s;
    ComPtr<IDirect3DSurface9> quarter_s;
    ComPtr<IDirect3DSurface9> quarter_ms_s;
    if (!hr_ok(d->CreateRenderTarget(kWidth, kHeight, hdr_format, samples, 0,
                                     FALSE, &scene, nullptr),
               "CreateRenderTarget scene", why) ||
        !hr_ok(d->CreateDepthStencilSurface(kWidth, kHeight, D3DFMT_D24S8,
                                            samples, 0, TRUE, &scene_depth,
                                            nullptr),
               "CreateDepthStencilSurface scene", why) ||
        !hr_ok(d->CreateTexture(kWidth, kHeight, 1, D3DUSAGE_RENDERTARGET,
                                hdr_format, D3DPOOL_DEFAULT, &resolved,
                                nullptr),
               "CreateTexture resolved", why) ||
        !hr_ok(d->CreateTexture(kWidth / 2, kHeight / 2, 1,
                                D3DUSAGE_RENDERTARGET, hdr_format,
                                D3DPOOL_DEFAULT, &half, nullptr),
               "CreateTexture half", why) ||
        !hr_ok(d->CreateTexture(kWidth / 4, kHeight / 4, 1,
                                D3DUSAGE_RENDERTARGET, hdr_format,
                                D3DPOOL_DEFAULT, &quarter, nullptr),
               "CreateTexture quarter", why) ||
        !hr_ok(d->CreateTexture(kWidth / 4, kHeight / 4, 1,
                                D3DUSAGE_RENDERTARGET, hdr_format,
                                D3DPOOL_DEFAULT, &quarter_ms, nullptr),
               "CreateTexture quarter ms", why) ||
        !hr_ok(resolved->GetSurfaceLevel(0, &resolved_s), "level resolved",
               why) ||
        !hr_ok(half->GetSurfaceLevel(0, &half_s), "level half", why) ||
        !hr_ok(quarter->GetSurfaceLevel(0, &quarter_s), "level quarter", why) ||
        !hr_ok(quarter_ms->GetSurfaceLevel(0, &quarter_ms_s),
               "level quarter ms", why)) {
        return false;
    }
    ComPtr<IDirect3DSurface9> backbuffer;
    ComPtr<IDirect3DSurface9> depth;
    if (!hr_ok(d->GetRenderTarget(0, &backbuffer), "GetRenderTarget", why) ||
        !hr_ok(d->GetDepthStencilSurface(&depth), "GetDepthStencilSurface",
               why)) {
        return false;
    }
    d->SetVertexDeclaration(decl.Get());
    d->SetVertexShader(vs.Get());
    d->SetRenderState(D3DRS_LIGHTING, FALSE);
    d->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    d->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    d->BeginScene();

    // The scene: FP16 with 4 samples, D24S8 of 4 samples.
    d->SetRenderTarget(0, scene.Get());
    d->SetDepthStencilSurface(scene_depth.Get());
    ortho(d, static_cast<float>(kWidth), static_cast<float>(kHeight));
    d->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL,
             0xff102030U, 1.0F, 0);
    d->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
    d->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    // Depth-tested quads, values above one by the tint.
    d->SetPixelShader(ps.Get());
    d->SetTexture(0, gradient.Get());
    d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    const float bright[4] = {2.0F, 1.5F, 1.25F, 1.0F};
    d->SetPixelShaderConstantF(0, bright, 1);
    auto q = quad(16.25F, 16.25F, 176.25F, 136.25F, 0.6F, 0xffffffffU);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    // A slanted triangle in front of it (edges for the 4 samples).
    d->SetPixelShader(cps.Get());
    const Vertex slanted[3] = {
        {40.25F, 120.25F, 0.3F, 1.0F, 0, 0, 0xffff4020U},
        {200.25F, 40.25F, 0.3F, 1.0F, 0, 0, 0xff20ff40U},
        {150.25F, 200.25F, 0.3F, 1.0F, 0, 0, 0xff4020ffU}};
    d->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, slanted, sizeof(Vertex));
    // Behind both: hidden where they cover it.
    q = quad(120.25F, 80.25F, 300.25F, 220.25F, 0.8F, 0xffffff00U);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    // Alpha-tested texture (variant .alpha).
    d->SetPixelShader(ps.Get());
    d->SetTexture(0, cutout.Get());
    d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    const float unit[4] = {1.0F, 1.0F, 1.0F, 1.0F};
    d->SetPixelShaderConstantF(0, unit, 1);
    d->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
    d->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
    d->SetRenderState(D3DRS_ALPHAREF, 0x80);
    q = quad(200.25F, 10.25F, 296.25F, 74.25F, 0.2F, 0xffffffffU);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    // Clip plane x_clip <= -0.5 kept (variant .clip): left quarter only.
    d->SetPixelShader(cps.Get());
    const float plane[4] = {-1.0F, 0.0F, 0.0F, -0.5F};
    d->SetClipPlane(0, plane);
    d->SetRenderState(D3DRS_CLIPPLANEENABLE, D3DCLIPPLANE0);
    q = quad(8.25F, 150.25F, 160.25F, 232.25F, 0.1F, 0xffff8000U);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    d->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
    // sRGB read of the gradient.
    d->SetPixelShader(ps.Get());
    d->SetTexture(0, gradient.Get());
    d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    d->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, TRUE);
    q = quad(8.25F, 8.25F, 72.25F, 72.25F, 0.05F, 0xffffffffU);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    d->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
    d->SetTexture(0, nullptr);
    d->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);

    // Resolve, reductions, scaled copy of the multisampled target.
    d->SetRenderTarget(0, backbuffer.Get());
    d->SetDepthStencilSurface(depth.Get());
    calls.stretch[0] = d->StretchRect(scene.Get(), nullptr, resolved_s.Get(),
                                      nullptr, D3DTEXF_NONE);
    calls.stretch[1] = d->StretchRect(resolved_s.Get(), nullptr, half_s.Get(),
                                      nullptr, D3DTEXF_LINEAR);
    calls.stretch[2] = d->StretchRect(half_s.Get(), nullptr, quarter_s.Get(),
                                      nullptr, D3DTEXF_LINEAR);
    if (o.msaa_scaled) {
        calls.stretch[3] = d->StretchRect(
            scene.Get(), nullptr, quarter_ms_s.Get(), nullptr, D3DTEXF_LINEAR);
    }
    // Composition on the back buffer.
    ortho(d, static_cast<float>(kWidth), static_cast<float>(kHeight));
    d->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0xff000000U, 1.0F,
             0);
    d->SetPixelShader(ps.Get());
    d->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    d->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    const float tone[4] = {0.5F, 0.5F, 0.5F, 1.0F};
    d->SetPixelShaderConstantF(0, tone, 1);
    d->SetTexture(0, resolved.Get());
    q = quad(0.0F, 0.0F, 160.0F, 120.0F, 0.5F, 0xffffffffU);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    d->SetTexture(0, half.Get());
    q = quad(160.0F, 0.0F, 320.0F, 120.0F, 0.5F, 0xffffffffU);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    d->SetTexture(0, quarter.Get());
    q = quad(0.0F, 120.0F, 80.0F, 180.0F, 0.5F, 0xffffffffU);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    if (o.msaa_scaled) {
        d->SetTexture(0, quarter_ms.Get());
        q = quad(80.0F, 120.0F, 160.0F, 180.0F, 0.5F, 0xffffffffU);
        d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    }
    d->SetTexture(0, nullptr);
    // FP16 into the X8R8G8B8 back buffer, scaled twice (converting copy).
    const RECT into{160, 120, 320, 240};
    calls.stretch[4] = d->StretchRect(quarter_s.Get(), nullptr,
                                      backbuffer.Get(), &into, D3DTEXF_LINEAR);
    // sRGB write of a flat colour.
    d->SetPixelShader(cps.Get());
    d->SetRenderState(D3DRS_SRGBWRITEENABLE, TRUE);
    q = quad(8.25F, 188.25F, 72.25F, 236.25F, 0.5F, 0xff406080U);
    d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(), sizeof(Vertex));
    d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    d->EndScene();
    d->SetVertexShader(nullptr);
    d->SetPixelShader(nullptr);
    d->SetVertexDeclaration(nullptr);
    return read_back(d, backbuffer.Get(), kWidth, kHeight, out, why);
}

// Red channel of row `row` of a render target surface of `width` x `height`
// (A8R8G8B8 or X8R8G8B8), read back through a SYSTEMMEM surface.
std::vector<int> red_row(IDirect3DDevice9* d, IDirect3DSurface9* surface,
                         UINT width, UINT height, UINT row) {
    std::vector<int> out;
    ComPtr<IDirect3DSurface9> sys;
    if (FAILED(d->CreateOffscreenPlainSurface(width, height, D3DFMT_A8R8G8B8,
                                              D3DPOOL_SYSTEMMEM, &sys,
                                              nullptr)) ||
        FAILED(d->GetRenderTargetData(surface, sys.Get()))) {
        return out;
    }
    D3DLOCKED_RECT locked{};
    if (FAILED(sys->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
        return out;
    }
    const auto* line = reinterpret_cast<const std::uint32_t*>(
        static_cast<const std::byte*>(locked.pBits) +
        static_cast<std::size_t>(row) * static_cast<UINT>(locked.Pitch));
    for (UINT x = 0; x < width; ++x) {
        out.push_back(static_cast<int>((line[x] >> 16) & 0xff));
    }
    sys->UnlockRect();
    return out;
}

// StretchRect conventions against the witness: a 16 x 4 render target
// texture whose columns hold distinct values (ColorFill per column),
// stretched to 8, 32 and 5 columns with POINT and LINEAR; the red channel
// of row 1 of each destination, in that order.
std::vector<std::vector<int>> stretch_probe(IDirect3DDevice9* d) {
    std::vector<std::vector<int>> rows;
    ComPtr<IDirect3DTexture9> source;
    ComPtr<IDirect3DSurface9> source_s;
    if (FAILED(d->CreateTexture(16, 4, 1, D3DUSAGE_RENDERTARGET,
                                D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &source,
                                nullptr)) ||
        FAILED(source->GetSurfaceLevel(0, &source_s))) {
        return rows;
    }
    for (LONG i = 0; i < 16; ++i) {
        const RECT column{i, 0, i + 1, 4};
        const auto r = static_cast<DWORD>(i * 16);
        d->ColorFill(source_s.Get(), &column,
                     0xff000000U | (r << 16) | ((255U - r) << 8));
    }
    for (const UINT width : {8U, 32U, 5U}) {
        for (const auto filter : {D3DTEXF_POINT, D3DTEXF_LINEAR}) {
            ComPtr<IDirect3DTexture9> dest;
            ComPtr<IDirect3DSurface9> dest_s;
            if (FAILED(d->CreateTexture(width, 4, 1, D3DUSAGE_RENDERTARGET,
                                        D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &dest,
                                        nullptr)) ||
                FAILED(dest->GetSurfaceLevel(0, &dest_s)) ||
                FAILED(d->StretchRect(source_s.Get(), nullptr, dest_s.Get(),
                                      nullptr, filter))) {
                rows.emplace_back();
                continue;
            }
            rows.push_back(red_row(d, dest_s.Get(), width, 4, 1));
        }
    }
    return rows;
}

// Linear table fog (start 0.2, end 0.9, fog colour 0x8090a0) on a quad of
// colour 0x00c0ff whose depth runs from 0 to 1 across a 64 x 8 target: rows
// 0 to 3 with w = 1, rows 4 to 7 with the same positions given with w = 2
// (z-based and w-based fog differ there). Red channel at x = 4, 20, 36, 52
// of rows 1 then 5.
std::vector<int> fog_probe(IDirect3DDevice9* d) {
    std::vector<int> out;
    const auto vs_tokens = menu_vs();
    const auto colour_tokens = colour_ps();
    ComPtr<IDirect3DVertexShader9> vs;
    ComPtr<IDirect3DPixelShader9> cps;
    ComPtr<IDirect3DVertexDeclaration9> decl;
    ComPtr<IDirect3DTexture9> target;
    ComPtr<IDirect3DSurface9> target_s;
    ComPtr<IDirect3DSurface9> backbuffer;
    const D3DVERTEXELEMENT9 elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION,
         0},
        {0, 16, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT,
         D3DDECLUSAGE_TEXCOORD, 0},
        {0, 24, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,
         0},
        D3DDECL_END()};
    if (FAILED(d->CreateVertexShader(
            reinterpret_cast<const DWORD*>(vs_tokens.data()), &vs)) ||
        FAILED(d->CreatePixelShader(
            reinterpret_cast<const DWORD*>(colour_tokens.data()), &cps)) ||
        FAILED(d->CreateVertexDeclaration(elements, &decl)) ||
        FAILED(d->CreateTexture(64, 8, 1, D3DUSAGE_RENDERTARGET,
                                D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &target,
                                nullptr)) ||
        FAILED(target->GetSurfaceLevel(0, &target_s)) ||
        FAILED(d->GetRenderTarget(0, &backbuffer))) {
        return out;
    }
    d->SetRenderTarget(0, target_s.Get());
    d->SetVertexDeclaration(decl.Get());
    d->SetVertexShader(vs.Get());
    d->SetPixelShader(cps.Get());
    d->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    ortho(d, 64.0F, 8.0F);
    d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000U, 1.0F, 0);
    d->SetRenderState(D3DRS_FOGENABLE, TRUE);
    d->SetRenderState(D3DRS_FOGTABLEMODE, D3DFOG_LINEAR);
    d->SetRenderState(D3DRS_FOGCOLOR, 0xff8090a0U);
    d->SetRenderState(D3DRS_FOGSTART, std::bit_cast<DWORD>(0.2F));
    d->SetRenderState(D3DRS_FOGEND, std::bit_cast<DWORD>(0.9F));
    for (int half = 0; half < 2; ++half) {
        const float w = half == 0 ? 1.0F : 2.0F;
        const float y0 = half == 0 ? 0.0F : 4.0F;
        const Vertex quad_w[4] = {
            {0.0F * w, y0 * w, 0.0F * w, w, 0, 0, 0xff00c0ffU},
            {64.0F * w, y0 * w, 1.0F * w, w, 0, 0, 0xff00c0ffU},
            {0.0F * w, (y0 + 4.0F) * w, 0.0F * w, w, 0, 0, 0xff00c0ffU},
            {64.0F * w, (y0 + 4.0F) * w, 1.0F * w, w, 0, 0, 0xff00c0ffU}};
        d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad_w, sizeof(Vertex));
    }
    d->SetRenderState(D3DRS_FOGENABLE, FALSE);
    d->SetRenderTarget(0, backbuffer.Get());
    d->SetVertexShader(nullptr);
    d->SetPixelShader(nullptr);
    d->SetVertexDeclaration(nullptr);
    for (const UINT row : {1U, 5U}) {
        const auto red = red_row(d, target_s.Get(), 64, 8, row);
        for (const UINT x : {4U, 20U, 36U, 52U}) {
            out.push_back(x < red.size() ? red[x] : -1);
        }
    }
    return out;
}

std::string join_values(const std::vector<int>& values) {
    std::string text;
    for (const int v : values) {
        text += (text.empty() ? "" : " ") + std::to_string(v);
    }
    return text;
}

// Whether a device takes a scaled StretchRect out of a multisampled target.
bool takes_msaa_scaled(IDirect3DDevice9* d) {
    ComPtr<IDirect3DSurface9> ms;
    ComPtr<IDirect3DTexture9> reduced;
    ComPtr<IDirect3DSurface9> reduced_s;
    if (FAILED(d->CreateRenderTarget(64, 64, D3DFMT_A16B16G16R16F,
                                     D3DMULTISAMPLE_4_SAMPLES, 0, FALSE, &ms,
                                     nullptr)) ||
        FAILED(d->CreateTexture(16, 16, 1, D3DUSAGE_RENDERTARGET,
                                D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &reduced,
                                nullptr)) ||
        FAILED(reduced->GetSurfaceLevel(0, &reduced_s))) {
        return false;
    }
    return SUCCEEDED(d->StretchRect(ms.Get(), nullptr, reduced_s.Get(), nullptr,
                                    D3DTEXF_LINEAR));
}

// What a device shows of state blocks (D3D9 public behaviour), the same
// sequence on the witness and on ours.
struct BlockSight {
    DWORD cull_while_recording = 0;
    DWORD cull_after_apply = 0;
    DWORD zfunc_after_apply = 0;
    float constant_after_apply = 0.0F;
    bool texture_after_apply = false;
    DWORD cull_after_capture = 0;
    HRESULT begin_twice = S_OK;
    bool made = false;
};

BlockSight state_blocks(IDirect3DDevice9* d) {
    BlockSight s;
    ComPtr<IDirect3DTexture9> texture;
    if (FAILED(d->CreateTexture(4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                &texture, nullptr))) {
        return s;
    }
    d->SetTexture(0, nullptr);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    if (FAILED(d->BeginStateBlock())) {
        return s;
    }
    s.begin_twice = d->BeginStateBlock();
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_CW);
    d->SetRenderState(D3DRS_ZFUNC, D3DCMP_GREATER);
    const float c[4] = {1.0F, 2.0F, 3.0F, 4.0F};
    d->SetVertexShaderConstantF(10, c, 1);
    d->SetTexture(0, texture.Get());
    d->GetRenderState(D3DRS_CULLMODE, &s.cull_while_recording);
    ComPtr<IDirect3DStateBlock9> block;
    if (FAILED(d->EndStateBlock(&block)) || !block) {
        return s;
    }
    s.made = true;
    block->Apply();
    d->GetRenderState(D3DRS_CULLMODE, &s.cull_after_apply);
    d->GetRenderState(D3DRS_ZFUNC, &s.zfunc_after_apply);
    float read[4] = {};
    d->GetVertexShaderConstantF(10, read, 1);
    s.constant_after_apply = read[2];
    ComPtr<IDirect3DBaseTexture9> bound;
    d->GetTexture(0, &bound);
    s.texture_after_apply = bound.Get() == texture.Get();
    bound.Reset();
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW);
    block->Capture();
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    block->Apply();
    d->GetRenderState(D3DRS_CULLMODE, &s.cull_after_capture);
    d->SetTexture(0, nullptr);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW);
    d->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    return s;
}

// --- Bench (measure only, no criterion) --------------------------------------

// Median CPU time of one frame of `draws` textured quads, the vertex and
// pixel constants set before each draw, then Present (interval immediate).
double bench(IDirect3DDevice9* d, int frames, int draws) {
    const auto vs_tokens = menu_vs();
    const auto ps_tokens = texture_ps();
    ComPtr<IDirect3DVertexShader9> vs;
    ComPtr<IDirect3DPixelShader9> ps;
    ComPtr<IDirect3DVertexDeclaration9> decl;
    ComPtr<IDirect3DTexture9> texture;
    ComPtr<IDirect3DVertexBuffer9> buffer;
    const D3DVERTEXELEMENT9 elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION,
         0},
        {0, 16, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT,
         D3DDECLUSAGE_TEXCOORD, 0},
        {0, 24, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,
         0},
        D3DDECL_END()};
    std::string why;
    if (FAILED(d->CreateVertexShader(
            reinterpret_cast<const DWORD*>(vs_tokens.data()), &vs)) ||
        FAILED(d->CreatePixelShader(
            reinterpret_cast<const DWORD*>(ps_tokens.data()), &ps)) ||
        FAILED(d->CreateVertexDeclaration(elements, &decl)) ||
        FAILED(d->CreateTexture(64, 64, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                &texture, nullptr)) ||
        FAILED(d->CreateVertexBuffer(4 * sizeof(Vertex), D3DUSAGE_WRITEONLY, 0,
                                     D3DPOOL_MANAGED, &buffer, nullptr))) {
        return -1.0;
    }
    if (!fill_texture(
            texture.Get(), 0, 64,
            [](std::byte* row, UINT y) {
                auto* p = reinterpret_cast<std::uint32_t*>(row);
                for (UINT x = 0; x < 64; ++x) {
                    p[x] = 0xff000000U | ((x * 4) << 16) | ((y * 4) << 8);
                }
            },
            why)) {
        return -1.0;
    }
    void* data = nullptr;
    if (FAILED(buffer->Lock(0, 0, &data, 0))) {
        return -1.0;
    }
    const auto q = quad(0.0F, 0.0F, 8.0F, 8.0F, 0.5F, 0xffffffffU);
    std::memcpy(data, q.data(), sizeof(q));
    buffer->Unlock();
    d->SetVertexDeclaration(decl.Get());
    d->SetVertexShader(vs.Get());
    d->SetPixelShader(ps.Get());
    d->SetTexture(0, texture.Get());
    d->SetStreamSource(0, buffer.Get(), 0, sizeof(Vertex));
    d->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    std::vector<double> times;
    for (int f = 0; f < frames + 20; ++f) {
        const auto start = std::chrono::steady_clock::now();
        d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000U, 1.0F, 0);
        d->BeginScene();
        for (int i = 0; i < draws; ++i) {
            const float x = static_cast<float>(i % 40) * 8.0F;
            const float y = static_cast<float>((i / 40) % 30) * 8.0F;
            const float m[16] = {2.0F / kWidth, 0.0F,
                                 0.0F,          x * 2.0F / kWidth - 1.0F,
                                 0.0F,          -2.0F / kHeight,
                                 0.0F,          1.0F - y * 2.0F / kHeight,
                                 0.0F,          0.0F,
                                 1.0F,          0.0F,
                                 0.0F,          0.0F,
                                 0.0F,          1.0F};
            const float tint[4] = {static_cast<float>(i % 7) / 6.0F, 1.0F, 1.0F,
                                   1.0F};
            d->SetVertexShaderConstantF(0, m, 4);
            d->SetPixelShaderConstantF(0, tint, 1);
            d->DrawPrimitive(D3DPT_TRIANGLESTRIP, 0, 2);
        }
        d->EndScene();
        d->Present(nullptr, nullptr, nullptr, nullptr);
        const auto end = std::chrono::steady_clock::now();
        if (f >= 20) {
            times.push_back(
                std::chrono::duration<double, std::milli>(end - start).count());
        }
    }
    d->SetTexture(0, nullptr);
    d->SetStreamSource(0, nullptr, 0, 0);
    d->SetVertexShader(nullptr);
    d->SetPixelShader(nullptr);
    d->SetVertexDeclaration(nullptr);
    std::sort(times.begin(), times.end());
    return times.empty() ? -1.0 : times[times.size() / 2];
}

// Synthetic clock. Exercise every intervening submission, then compare
// resolved pixels at common times. No wall-clock pacing or game data.
bool motion(IDirect3DDevice9* d, const std::filesystem::path& dump,
            std::string& why) {
    const auto vs_tokens = menu_vs();
    const auto colour_tokens = colour_ps();
    ComPtr<IDirect3DVertexShader9> vs;
    ComPtr<IDirect3DPixelShader9> cps;
    ComPtr<IDirect3DVertexDeclaration9> decl;
    const D3DVERTEXELEMENT9 elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION,
         0},
        {0, 16, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT,
         D3DDECLUSAGE_TEXCOORD, 0},
        {0, 24, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,
         0},
        D3DDECL_END()};
    if (!hr_ok(d->CreateVertexShader(
                   reinterpret_cast<const DWORD*>(vs_tokens.data()), &vs),
               "CreateVertexShader", why) ||
        !hr_ok(d->CreatePixelShader(
                   reinterpret_cast<const DWORD*>(colour_tokens.data()), &cps),
               "CreatePixelShader colour", why) ||
        !hr_ok(d->CreateVertexDeclaration(elements, &decl),
               "CreateVertexDeclaration", why)) {
        return false;
    }
    ComPtr<IDirect3DSurface9> ms, back, depth;
    if (!hr_ok(d->CreateRenderTarget(kWidth, kHeight, D3DFMT_X8R8G8B8,
                                     D3DMULTISAMPLE_4_SAMPLES, 0, FALSE, &ms,
                                     nullptr),
               "motion 4x", why) ||
        FAILED(d->GetRenderTarget(0, &back)) ||
        FAILED(d->GetDepthStencilSurface(&depth)) ||
        FAILED(d->SetDepthStencilSurface(nullptr)) ||
        FAILED(d->SetVertexDeclaration(decl.Get())) ||
        FAILED(d->SetVertexShader(vs.Get())) ||
        FAILED(d->SetPixelShader(cps.Get())))
        return false;
    d->SetRenderState(D3DRS_ZENABLE, FALSE);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    d->SetRenderState(D3DRS_FOGENABLE, FALSE);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 15);
    d->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    ortho(d, float(kWidth), float(kHeight));
    Image ref[2];
    for (int rate : {30, 144, 1000}) {
        for (int frame = 1; frame <= rate; ++frame) {
            const int tick = frame * 90 / rate;
            const auto x = static_cast<float>(tick * 2 + 32);
            const auto box = quad(x, 90, x + 40, 136, 0.5F, 0xff55aaeeU);
            if (FAILED(d->SetRenderTarget(0, ms.Get())) ||
                FAILED(
                    d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff223344U, 1, 0)) ||
                FAILED(d->BeginScene()) ||
                FAILED(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, box.data(),
                                          sizeof(Vertex))) ||
                FAILED(d->EndScene()) ||
                FAILED(d->SetRenderTarget(0, back.Get())) ||
                FAILED(d->StretchRect(ms.Get(), nullptr, back.Get(), nullptr,
                                      D3DTEXF_NONE)))
                return false;
            if (frame == rate / 2 || frame == rate) {
                Image image;
                if (!read_back(d, back.Get(), kWidth, kHeight, image, why) ||
                    at(image, tick * 2 + 52, 115) != 0x55aaeeU ||
                    at(image, 10, 115) != 0x223344U)
                    return false;
                auto& expected = ref[frame == rate ? 1 : 0];
                if (rate == 30)
                    expected = image;
                else if (expected != image)
                    return false;
                if (!dump.empty())
                    write_ppm(dump / ("motion_" + std::to_string(rate) + "_" +
                                      std::to_string(tick) + ".ppm"),
                              image, kWidth, kHeight);
            }
            if (FAILED(d->Present(nullptr, nullptr, nullptr, nullptr)))
                return false;
        }
    }
    d->SetDepthStencilSurface(depth.Get());
    d->SetVertexShader(nullptr);
    d->SetPixelShader(nullptr);
    d->SetVertexDeclaration(nullptr);
    return ref[0] != ref[1];
}

// --- Devices -----------------------------------------------------------------

HWND make_window(const wchar_t* title) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"TDUR.D3D9Dev.Trial";
    RegisterClassW(&wc);
    RECT r{0, 0, static_cast<LONG>(kWidth), static_cast<LONG>(kHeight)};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    return CreateWindowExW(0, wc.lpszClassName, title, WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left,
                           r.bottom - r.top, nullptr, nullptr, wc.hInstance,
                           nullptr);
}

D3DPRESENT_PARAMETERS parameters(HWND window) {
    D3DPRESENT_PARAMETERS p{};
    p.BackBufferWidth = kWidth;
    p.BackBufferHeight = kHeight;
    p.BackBufferFormat = D3DFMT_X8R8G8B8;
    p.BackBufferCount = 1;
    p.SwapEffect = D3DSWAPEFFECT_DISCARD;
    p.hDeviceWindow = window;
    p.Windowed = TRUE;
    p.EnableAutoDepthStencil = TRUE;
    p.AutoDepthStencilFormat = D3DFMT_D24S8;
    p.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    return p;
}

// Census lines of our device and the last one seen.
int census_lines = 0;
std::string paired_interval;
std::string last_census;
void trial_log(const char* event, const char* detail, void*) noexcept {
    std::printf("  [%s] %s\n", event, detail);
    if (std::string_view(event) == "d3d12-direct-interval")
        paired_interval = detail;
    if (std::string_view(event) == "d3d12-direct-census") {
        ++census_lines;
        last_census = detail;
    }
}

struct FrameOrder {
    int overlays = 0, waits = 0;
    std::int64_t previous = 0, wait_start = 0;
    bool ordered = true;
    bool captured = false;
};
FrameOrder frame_order;
void trial_overlay(HWND, std::int64_t previous, void*) noexcept {
    auto& order = frame_order;
    if (order.overlays)
        order.ordered &= order.waits == order.overlays &&
                         previous >= order.wait_start &&
                         previous > order.previous;
    order.previous = previous;
    ++order.overlays;
}
void trial_pace(HWND, void*) noexcept {
    auto& order = frame_order;
    ++order.waits;
    order.ordered &= order.overlays == order.waits;
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    order.wait_start = now.QuadPart;
}

int resets_begun = 0, resets_ended = 0;
void trial_before_reset(IDirect3DDevice9*, void*) noexcept { ++resets_begun; }
void trial_after_reset(IDirect3DDevice9*, void*) noexcept { ++resets_ended; }

// Copy of the presented image: asked once, then kept.
bool capture_armed = false;
Image captured;
UINT captured_width = 0;
UINT captured_height = 0;
bool trial_capture_wanted(void*) noexcept {
    return std::exchange(capture_armed, false);
}
void trial_capture_ready(const std::byte* bgra, UINT width, UINT height,
                         UINT pitch, void*) noexcept {
    captured.assign(static_cast<std::size_t>(width) * height, 0);
    for (UINT y = 0; y < height; ++y) {
        std::memcpy(captured.data() + static_cast<std::size_t>(y) * width,
                    bgra + static_cast<std::size_t>(y) * pitch,
                    static_cast<std::size_t>(width) * 4);
    }
    frame_order.captured = frame_order.overlays == frame_order.waits + 1;
    captured_width = width;
    captured_height = height;
}

// A field `name=value` of a census line, -1 when absent.
long long census_field(const std::string& line, const std::string& name) {
    const auto at = line.find(name + "=");
    if (at == std::string::npos) {
        return -1;
    }
    return std::atoll(line.c_str() + at + name.size() + 1);
}

// What a Get method answers right after the calls, told as numbers
// so that two devices compare. Objects are named by their number.
std::vector<DWORD> state_answers(IDirect3DDevice9* d) {
    std::vector<DWORD> said;
    ComPtr<IDirect3DTexture9> made[2];
    ComPtr<IDirect3DVertexBuffer9> buffer;
    for (auto& t : made) {
        if (FAILED(d->CreateTexture(4, 4, 1, 0, D3DFMT_A8R8G8B8,
                                    D3DPOOL_MANAGED, &t, nullptr))) {
            return said;
        }
    }
    if (FAILED(d->CreateVertexBuffer(256, D3DUSAGE_WRITEONLY, 0,
                                     D3DPOOL_MANAGED, &buffer, nullptr))) {
        return said;
    }
    IDirect3DTexture9* const names[2] = {made[0].Get(), made[1].Get()};
    const auto texture = [&](DWORD stage) {
        ComPtr<IDirect3DBaseTexture9> t;
        said.push_back(static_cast<DWORD>(d->GetTexture(stage, &t)));
        said.push_back(t.Get() == names[0]   ? 1
                       : t.Get() == names[1] ? 2
                       : t                   ? 3
                                             : 0);
    };
    const auto states = [&] {
        DWORD v = 0;
        for (auto s : {D3DRS_ZENABLE, D3DRS_CULLMODE, D3DRS_ALPHABLENDENABLE}) {
            said.push_back(static_cast<DWORD>(d->GetRenderState(s, &v)));
            said.push_back(v);
        }
        said.push_back(
            static_cast<DWORD>(d->GetSamplerState(2, D3DSAMP_MINFILTER, &v)));
        said.push_back(v);
        said.push_back(
            static_cast<DWORD>(d->GetTextureStageState(1, D3DTSS_COLOROP, &v)));
        said.push_back(v);
        said.push_back(static_cast<DWORD>(d->GetFVF(&v)));
        said.push_back(v);
        ComPtr<IDirect3DVertexBuffer9> bound;
        UINT offset = 0, stride = 0;
        said.push_back(static_cast<DWORD>(
            d->GetStreamSource(0, &bound, &offset, &stride)));
        said.push_back(bound == buffer ? 1 : bound ? 2 : 0);
        ComPtr<IDirect3DSurface9> target, depth;
        said.push_back(static_cast<DWORD>(d->GetRenderTarget(0, &target)));
        said.push_back(static_cast<DWORD>(d->GetDepthStencilSurface(&depth)));
        said.push_back(target ? 1 : 0);
    };
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW);
    states();
    ComPtr<IDirect3DStateBlock9> whole, recorded;
    said.push_back(static_cast<DWORD>(d->CreateStateBlock(D3DSBT_ALL, &whole)));
    d->SetTexture(0, names[0]);
    d->SetTexture(3, names[1]);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_CW);
    d->SetSamplerState(2, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_MODULATE);
    d->SetStreamSource(0, buffer.Get(), 16, 24);
    d->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE);
    texture(0);
    texture(3);
    states();
    whole->Capture();
    // Given back while bound, then asked again: the same object, alive.
    made[1].Reset();
    texture(3);
    {
        ComPtr<IDirect3DBaseTexture9> again;
        d->GetTexture(3, &again);
        D3DSURFACE_DESC desc{};
        said.push_back(again && again->GetType() == D3DRTYPE_TEXTURE &&
                       static_cast<IDirect3DTexture9*>(again.Get())
                               ->GetLevelDesc(0, &desc) == S_OK &&
                       desc.Width == 4);
    }
    d->SetTexture(3, nullptr);
    d->SetTexture(0, nullptr);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_ZENABLE, FALSE);
    d->SetFVF(D3DFVF_XYZRHW);
    texture(3);
    states();
    // A recorded block changes nothing until applied.
    d->BeginStateBlock();
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW);
    d->SetTexture(0, names[0]);
    // Neither applied nor captured into the state of the device meanwhile.
    said.push_back(static_cast<DWORD>(whole->Apply()));
    said.push_back(static_cast<DWORD>(whole->Capture()));
    d->EndStateBlock(&recorded);
    texture(0);
    states();
    if (recorded) {
        recorded->Apply();
    }
    texture(0);
    states();
    whole->Apply();
    texture(0);
    texture(3);
    states();
    // The draw from memory unbinds the stream.
    const float corners[3][4] = {{0, 0, 0, 1}, {1, 0, 0, 1}, {0, 1, 0, 1}};
    d->SetFVF(D3DFVF_XYZRHW);
    d->SetTexture(0, nullptr);
    d->SetTexture(3, nullptr);
    d->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, corners, 16);
    states();
    d->SetStreamSource(0, nullptr, 0, 0);
    // Surfaces the device does not bind are never given back.
    ComPtr<IDirect3DSurface9> level, target;
    if (SUCCEEDED(made[0]->GetSurfaceLevel(0, &level))) {
        said.push_back(static_cast<DWORD>(d->SetRenderTarget(0, level.Get())));
        said.push_back(static_cast<DWORD>(d->SetRenderTarget(0, nullptr)));
        said.push_back(
            static_cast<DWORD>(d->SetDepthStencilSurface(level.Get())));
        d->GetRenderTarget(0, &target);
        said.push_back(target && target != level ? 1 : 0);
        states();
    }
    // The device given back is the one the application has.
    ComPtr<IDirect3DDevice9> same;
    d->QueryInterface(IID_PPV_ARGS(&same));
    said.push_back(same.Get() == d ? 1 : 0);
    return said;
}

// Callbacks of our device: presentations shown (first since creation or
// Reset) and destruction.
int presented_calls = 0;
int presented_firsts = 0;
int destroyed_calls = 0;
void trial_presented(bool first, void*) noexcept {
    ++presented_calls;
    if (first) {
        ++presented_firsts;
    }
}
void trial_destroyed(HWND, void*) noexcept { ++destroyed_calls; }

// One whole-target clear, read back; true when every pixel is `colour`.
bool cleared_to(IDirect3DDevice9* d, UINT width, UINT height,
                std::uint32_t colour) {
    ComPtr<IDirect3DSurface9> bb;
    if (FAILED(d->GetRenderTarget(0, &bb)) ||
        FAILED(d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000U | colour, 1.0F,
                        0))) {
        return false;
    }
    Image image;
    std::string why;
    if (!read_back(d, bb.Get(), width, height, image, why)) {
        return false;
    }
    return std::all_of(image.begin(), image.end(), [colour](std::uint32_t p) {
        return (p & 0xffffffU) == colour;
    });
}

// A texture released while bound stays alive for the draw (internal
// reference of the device, public count 0), then goes with its binding.
bool released_texture_draw(IDirect3DDevice9* d, UINT width, UINT height,
                           std::string& why) {
    const auto vs_tokens = menu_vs();
    const auto ps_tokens = texture_ps();
    ComPtr<IDirect3DVertexShader9> vs;
    ComPtr<IDirect3DPixelShader9> ps;
    ComPtr<IDirect3DVertexDeclaration9> decl;
    const D3DVERTEXELEMENT9 elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION,
         0},
        {0, 16, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT,
         D3DDECLUSAGE_TEXCOORD, 0},
        {0, 24, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,
         0},
        D3DDECL_END()};
    ComPtr<IDirect3DTexture9> texture;
    if (!hr_ok(d->CreateVertexShader(
                   reinterpret_cast<const DWORD*>(vs_tokens.data()), &vs),
               "CreateVertexShader", why) ||
        !hr_ok(d->CreatePixelShader(
                   reinterpret_cast<const DWORD*>(ps_tokens.data()), &ps),
               "CreatePixelShader", why) ||
        !hr_ok(d->CreateVertexDeclaration(elements, &decl),
               "CreateVertexDeclaration", why) ||
        !hr_ok(d->CreateTexture(4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                &texture, nullptr),
               "CreateTexture", why) ||
        !fill_texture(
            texture.Get(), 0, 4,
            [](std::byte* row, UINT) {
                auto* p = reinterpret_cast<std::uint32_t*>(row);
                for (UINT x = 0; x < 4; ++x) {
                    p[x] = 0xff3366ccU;
                }
            },
            why)) {
        return false;
    }
    d->SetTexture(0, texture.Get());
    const ULONG left = texture.Detach()->Release();
    if (left != 0) {
        why = "public count after Release " + std::to_string(left);
        return false;
    }
    const float tint[4] = {1.0F, 1.0F, 1.0F, 1.0F};
    d->SetVertexDeclaration(decl.Get());
    d->SetVertexShader(vs.Get());
    d->SetPixelShader(ps.Get());
    d->SetPixelShaderConstantF(0, tint, 1);
    d->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    ortho(d, static_cast<float>(width), static_cast<float>(height));
    d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000U, 1.0F, 0);
    const auto q = quad(0.0F, 0.0F, static_cast<float>(width),
                        static_cast<float>(height), 0.5F, 0xffffffffU);
    if (!hr_ok(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q.data(),
                                  sizeof(Vertex)),
               "DrawPrimitiveUP", why)) {
        return false;
    }
    d->SetTexture(0, nullptr); // the last reference: the texture goes
    d->SetVertexShader(nullptr);
    d->SetPixelShader(nullptr);
    d->SetVertexDeclaration(nullptr);
    ComPtr<IDirect3DSurface9> bb;
    Image image;
    if (!hr_ok(d->GetRenderTarget(0, &bb), "GetRenderTarget", why) ||
        !read_back(d, bb.Get(), width, height, image, why)) {
        return false;
    }
    const auto centre =
        image[static_cast<std::size_t>(height / 2) * width + width / 2] &
        0xffffffU;
    if (centre != 0x3366ccU) {
        why = "centre " + std::to_string(centre);
        return false;
    }
    return true;
}

// Overlays are drawn without any program. A quad of
// transformed vertices covers the left half of the target: its texture is
// modulated by the diffuse colour, to the pixel; alpha test applies.
bool fixed_function_draw(IDirect3DDevice9* d, UINT width, UINT height,
                         std::string& why) {
    ComPtr<IDirect3DTexture9> texture;
    if (!hr_ok(d->CreateTexture(4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                &texture, nullptr),
               "CreateTexture", why) ||
        !fill_texture(
            texture.Get(), 0, 4,
            [](std::byte* row, UINT) {
                auto* p = reinterpret_cast<std::uint32_t*>(row);
                for (UINT x = 0; x < 4; ++x) {
                    p[x] = 0x80ff8040U;
                }
            },
            why)) {
        return false;
    }
    struct Corner {
        float x, y, z, rhw;
        DWORD colour;
        float u, v;
    };
    const float right = static_cast<float>(width / 2) - 0.5F;
    const float bottom = static_cast<float>(height) - 0.5F;
    const Corner corners[4] = {{-0.5F, -0.5F, 0.5F, 1, 0xffffffffU, 0, 0},
                               {right, -0.5F, 0.5F, 1, 0xffffffffU, 1, 0},
                               {-0.5F, bottom, 0.5F, 1, 0xffffffffU, 0, 1},
                               {right, bottom, 0.5F, 1, 0xffffffffU, 1, 1}};
    d->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    d->SetVertexShader(nullptr);
    d->SetPixelShader(nullptr);
    d->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    d->SetTexture(0, texture.Get());
    d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    bool passed = true;
    for (int pass = 0; pass < 2 && passed; ++pass) {
        // Second pass: alpha 128 fails GREATEREQUAL 200, nothing is drawn.
        d->SetRenderState(D3DRS_ALPHATESTENABLE, pass);
        d->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
        d->SetRenderState(D3DRS_ALPHAREF, 200);
        d->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000011U, 1.0F, 0);
        ComPtr<IDirect3DSurface9> bb;
        Image image;
        if (!hr_ok(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, corners,
                                      sizeof(Corner)),
                   "DrawPrimitiveUP", why) ||
            !hr_ok(d->GetRenderTarget(0, &bb), "GetRenderTarget", why) ||
            !read_back(d, bb.Get(), width, height, image, why)) {
            passed = false;
            break;
        }
        for (std::size_t i = 0; i < image.size(); ++i) {
            const bool inside = pass == 0 && i % width < width / 2;
            if ((image[i] & 0xffffffU) != (inside ? 0xff8040U : 0x000011U)) {
                why = "pass " + std::to_string(pass) + " pixel " +
                      std::to_string(i) + " " + std::to_string(image[i]);
                passed = false;
                break;
            }
        }
    }
    d->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    d->SetTexture(0, nullptr);
    d->SetVertexDeclaration(nullptr);
    return passed;
}

// A COM object as private data is held by the resource until it is
// replaced, freed, or the resource dies.
struct Counted final : IUnknown {
    ULONG references = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references; }
    ULONG STDMETHODCALLTYPE Release() override { return --references; }
};

bool private_object(IDirect3DDevice9* d, std::string& why) {
    constexpr GUID id{0x1f2e3d4c, 1, 2, {3, 4, 5, 6, 7, 8, 9, 10}};
    Counted first;
    Counted second;
    ComPtr<IDirect3DTexture9> texture;
    if (!hr_ok(d->CreateTexture(4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                &texture, nullptr),
               "CreateTexture", why)) {
        return false;
    }
    const auto set = [&](Counted& object, DWORD size) {
        return texture->SetPrivateData(id, static_cast<IUnknown*>(&object),
                                       size, D3DSPD_IUNKNOWN);
    };
    const bool held = set(first, 1) == D3DERR_INVALIDCALL &&
                      set(first, sizeof(IUnknown*)) == D3D_OK &&
                      first.references == 2;
    IUnknown* read = nullptr;
    DWORD size = sizeof(read);
    const bool given = texture->GetPrivateData(id, &read, &size) == D3D_OK &&
                       read == &first && first.references == 3;
    first.Release();
    const bool replaced = set(second, sizeof(IUnknown*)) == D3D_OK &&
                          first.references == 1 && second.references == 2;
    const bool freed =
        texture->FreePrivateData(id) == D3D_OK && second.references == 1;
    const bool again = set(first, sizeof(IUnknown*)) == D3D_OK;
    texture.Reset();
    const bool ended = again && first.references == 1;
    if (!(held && given && replaced && freed && ended)) {
        why = "held " + std::to_string(held) + " given " +
              std::to_string(given) + " replaced " + std::to_string(replaced) +
              " freed " + std::to_string(freed) + " ended " +
              std::to_string(ended);
        return false;
    }
    return true;
}

// A stencil pass with a vertex program and no pixel program, colour
// writes off, then a full quad kept where the stencil is set.
bool stencil_mask_draw(IDirect3DDevice9* d, UINT width, UINT height,
                       std::string& why) {
    const auto vs_tokens = menu_vs();
    const auto ps_tokens = texture_ps();
    ComPtr<IDirect3DVertexShader9> vs;
    ComPtr<IDirect3DPixelShader9> ps;
    ComPtr<IDirect3DVertexDeclaration9> decl;
    ComPtr<IDirect3DTexture9> white;
    ComPtr<IDirect3DSurface9> depth;
    const D3DVERTEXELEMENT9 elements[] = {
        {0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION,
         0},
        {0, 16, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT,
         D3DDECLUSAGE_TEXCOORD, 0},
        {0, 24, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,
         0},
        D3DDECL_END()};
    if (!hr_ok(d->CreateVertexShader(
                   reinterpret_cast<const DWORD*>(vs_tokens.data()), &vs),
               "CreateVertexShader", why) ||
        !hr_ok(d->CreatePixelShader(
                   reinterpret_cast<const DWORD*>(ps_tokens.data()), &ps),
               "CreatePixelShader", why) ||
        !hr_ok(d->CreateVertexDeclaration(elements, &decl),
               "CreateVertexDeclaration", why) ||
        !hr_ok(d->CreateDepthStencilSurface(width, height, D3DFMT_D24S8,
                                            D3DMULTISAMPLE_NONE, 0, FALSE,
                                            &depth, nullptr),
               "CreateDepthStencilSurface", why) ||
        !hr_ok(d->CreateTexture(4, 4, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                &white, nullptr),
               "CreateTexture", why) ||
        !fill_texture(
            white.Get(), 0, 4,
            [](std::byte* row, UINT) { std::memset(row, 0xff, 16); }, why)) {
        return false;
    }
    ComPtr<IDirect3DSurface9> before;
    (void)d->GetDepthStencilSurface(&before);
    d->SetDepthStencilSurface(depth.Get());
    const float tint[4] = {1.0F, 1.0F, 1.0F, 1.0F};
    d->SetVertexDeclaration(decl.Get());
    d->SetVertexShader(vs.Get());
    d->SetPixelShader(nullptr);
    d->SetPixelShaderConstantF(0, tint, 1);
    d->SetTexture(0, white.Get());
    d->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    d->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    ortho(d, static_cast<float>(width), static_cast<float>(height));
    d->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL,
             0xff000011U, 1.0F, 0);
    d->SetRenderState(D3DRS_STENCILENABLE, TRUE);
    d->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
    d->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
    d->SetRenderState(D3DRS_STENCILREF, 1);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
    const auto left = quad(0.0F, 0.0F, static_cast<float>(width / 2),
                           static_cast<float>(height), 0.5F, 0xffffffffU);
    const auto full = quad(0.0F, 0.0F, static_cast<float>(width),
                           static_cast<float>(height), 0.5F, 0xffffffffU);
    bool passed = hr_ok(
        d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, left.data(), sizeof(Vertex)),
        "DrawPrimitiveUP mask", why);
    d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xf);
    d->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_EQUAL);
    d->SetPixelShader(ps.Get());
    passed = passed && hr_ok(d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2,
                                                full.data(), sizeof(Vertex)),
                             "DrawPrimitiveUP", why);
    ComPtr<IDirect3DSurface9> bb;
    Image image;
    passed = passed &&
             hr_ok(d->GetRenderTarget(0, &bb), "GetRenderTarget", why) &&
             read_back(d, bb.Get(), width, height, image, why);
    for (std::size_t i = 0; passed && i < image.size(); ++i) {
        const bool inside = i % width < width / 2;
        if ((image[i] & 0xffffffU) != (inside ? 0xffffffU : 0x000011U)) {
            why = "pixel " + std::to_string(i) + " " + std::to_string(image[i]);
            passed = false;
        }
    }
    d->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    d->SetTexture(0, nullptr);
    d->SetVertexShader(nullptr);
    d->SetPixelShader(nullptr);
    d->SetVertexDeclaration(nullptr);
    d->SetDepthStencilSurface(before.Get());
    return passed;
}

#if defined(_M_IX86)
// x87 and SSE control words of this thread.
struct FpuWords {
    unsigned int x87 = 0;
    unsigned int sse = 0;
};
FpuWords fpu_words() {
    FpuWords w;
    (void)__control87_2(0, 0, &w.x87, &w.sse);
    return w;
}
// A precision and a rounding no D3D9 contract chooses, before each call.
void fpu_probe() {
    unsigned int x87 = 0;
    (void)__control87_2(_PC_64 | _RC_UP, _MCW_PC | _MCW_RC, &x87, nullptr);
}
// The words after CreateDevice, Reset and Present without
// D3DCREATE_FPU_PRESERVE, then after CreateDevice with it.
struct FpuPoints {
    std::array<FpuWords, 4> words{};
    bool ours = false; // the device made was ours (not a fallback)
};
FpuPoints fpu_points(IDirect3D9* factory, HWND window, HWND preserve_window) {
    FpuPoints r;
    {
        auto p = parameters(window);
        ComPtr<IDirect3DDevice9> d;
        fpu_probe();
        const HRESULT created =
            factory->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                                  D3DCREATE_HARDWARE_VERTEXPROCESSING, &p, &d);
        r.words[0] = fpu_words();
        if (SUCCEEDED(created)) {
            r.ours = dev::is_direct_device(d.Get());
            auto again = parameters(window);
            fpu_probe();
            (void)d->Reset(&again);
            r.words[1] = fpu_words();
            fpu_probe();
            (void)d->Present(nullptr, nullptr, nullptr, nullptr);
            r.words[2] = fpu_words();
        }
    }
    {
        auto p = parameters(preserve_window);
        ComPtr<IDirect3DDevice9> d;
        fpu_probe();
        const HRESULT created = factory->CreateDevice(
            D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, preserve_window,
            D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &p,
            &d);
        r.words[3] = fpu_words();
        r.ours = r.ours && SUCCEEDED(created) && dev::is_direct_device(d.Get());
    }
    return r;
}
#endif

} // namespace

int main(int argc, char** argv) {
    bool warp = false;
    bool threaded = false;
    bool hardware = false;
    bool run_bench = false, run_motion = false, fxc = false;
    std::filesystem::path cache;
    std::filesystem::path write_cache;
    std::filesystem::path dump;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--thread") {
            // The same comparison, our calls on their own thread.
            threaded = true;
        } else if (a == "--warp") {
            warp = true;
        } else if (a == "--hardware") {
            hardware = true;
        } else if (a == "--cache" && i + 1 < argc) {
            cache = argv[++i];
        } else if (a == "--cache-from-env") {
            char* value = nullptr;
            std::size_t length = 0;
            if (_dupenv_s(&value, &length, "TDUR_D3D9DEV_CACHE") == 0 &&
                value != nullptr) {
                cache = value;
                std::free(value);
            }
        } else if (a == "--write-cache" && i + 1 < argc) {
            write_cache = argv[++i];
        } else if (a == "--fxc") {
            fxc = true;
        } else if (a == "--motion") {
            run_motion = true;
        } else if (a == "--bench") {
            run_bench = true;
        } else if (a == "--dump" && i + 1 < argc) {
            dump = argv[++i];
        }
    }
    if (warp == hardware ||
        (fxc && (!warp || !cache.empty() || !write_cache.empty()))) {
        std::printf("usage: d3d9dev_gpu_test --warp|--hardware [--cache DIR] "
                    "[--write-cache DIR] [--dump DIR] [--motion] [--fxc]\n");
        return 2;
    }
    std::shared_ptr<dev::ProgramSource> programs;
#if TDUR_D3D9DEV_DXC
    if (fxc) {
        auto compiler = sm2::FxcCompiler::load();
        if (!compiler)
            return 2;
        programs = std::make_shared<CompiledSource<sm2::FxcCompiler>>(
            std::move(*compiler), write_cache);
    } else if (cache.empty()) {
        const auto dxc_dir = sm2::find_windows_kit_dxc();
        if (!dxc_dir) {
            std::printf("DXC unavailable, test skipped\n");
            return 77;
        }
        auto dxc = sm2::DxcCompiler::load(*dxc_dir);
        if (!dxc) {
            std::printf("DXC failed (%s), test skipped\n", dxc.error().c_str());
            return 77;
        }
        programs = std::make_shared<CompiledSource<sm2::DxcCompiler>>(
            std::move(*dxc), write_cache);
    }
#endif
    if (!programs) {
        if (fxc)
            return 77;
        if (cache.empty() || !dev::program_cache_present(cache)) {
            std::printf("no shader cache (--cache), test skipped\n");
            return 77;
        }
        programs = std::make_shared<dev::CacheProgramSource>(cache);
    }

    HMODULE d3d9 = LoadLibraryW(L"d3d9.dll");
    const auto create9on12 =
        d3d9 != nullptr
            ? reinterpret_cast<PFN_Direct3DCreate9On12>(reinterpret_cast<void*>(
                  GetProcAddress(d3d9, "Direct3DCreate9On12")))
            : nullptr;
    if (create9on12 == nullptr) {
        std::printf("Direct3DCreate9On12 unavailable, test skipped\n");
        return 77;
    }
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<ID3D12Device> d12;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) {
        std::printf("DXGI unavailable\n");
        return 1;
    }
    if (warp) {
        factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter));
    } else {
        ComPtr<IDXGIAdapter1> a1;
        for (UINT i = 0; factory->EnumAdapters1(i, &a1) != DXGI_ERROR_NOT_FOUND;
             ++i) {
            DXGI_ADAPTER_DESC1 desc{};
            a1->GetDesc1(&desc);
            if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
                adapter = a1;
                break;
            }
        }
        if (!adapter) {
            std::printf("no adapter, test skipped\n");
            return 77;
        }
    }
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0,
                                 IID_PPV_ARGS(&d12)))) {
        std::printf("D3D12CreateDevice failed\n");
        return 1;
    }
    D3D9ON12_ARGS args{};
    args.Enable9On12 = TRUE;
    args.pD3D12Device = d12.Get();
    ComPtr<IDirect3D9> inner;
    inner.Attach(create9on12(D3D_SDK_VERSION, &args, 1));
    if (!inner) {
        std::printf("Direct3DCreate9On12 failed\n");
        return 1;
    }

    dev::DirectOptions options;
    options.warp = warp;
    options.render_thread = threaded;
    options.measure_methods = warp;
    options.programs = programs;
    options.log = trial_log;
    options.presented = trial_presented;
    options.overlay = trial_overlay;
    options.pace = trial_pace;
    options.before_reset = trial_before_reset;
    options.after_reset = trial_after_reset;
    options.destroyed = trial_destroyed;
    options.capture_wanted = trial_capture_wanted;
    options.capture_ready = trial_capture_ready;
    ComPtr<IDirect3D9> ours;
    ours.Attach(dev::create_direct3d9(inner.Get(), options));

    const HWND w1 = make_window(L"D3D9On12 reference");
    const HWND w2 = make_window(L"our device");
    const HWND w3 = make_window(L"fallback");
    const HWND w4 = make_window(L"fallback after swap chain creation");
    auto p1 = parameters(w1);
    auto p2 = parameters(w2);
    ComPtr<IDirect3DDevice9> witness;
    ComPtr<IDirect3DDevice9> device;
    const DWORD behavior = D3DCREATE_HARDWARE_VERTEXPROCESSING |
                           D3DCREATE_FPU_PRESERVE | D3DCREATE_MULTITHREADED;
    if (FAILED(inner->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, w1,
                                   behavior, &p1, &witness))) {
        std::printf("D3D9On12 reference creation failed\n");
        return 1;
    }
    // One caller at a time with our thread, as the game creates its device.
    const DWORD ours_behavior =
        threaded ? behavior & ~DWORD{D3DCREATE_MULTITHREADED} : behavior;
    const HRESULT created = ours->CreateDevice(
        D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, w2, ours_behavior, &p2, &device);
    check(SUCCEEDED(created) && dev::is_direct_device(device.Get()),
          "our IDirect3D9 creates our device");
    if (FAILED(created) || !dev::is_direct_device(device.Get())) {
        std::printf("d3d9dev_gpu: %d checks, %d failures\n", checks, failures);
        return 1;
    }
    DWORD quality = 0;
    const bool msaa = SUCCEEDED(inner->CheckDeviceMultiSampleType(
        D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, D3DFMT_A8R8G8B8, TRUE,
        D3DMULTISAMPLE_4_SAMPLES, &quality));
    std::printf("adapter %s, 4x MSAA %s\n", warp ? "WARP" : "hardware",
                msaa ? "yes" : "no");

    {
        ComPtr<IDirect3DVolumeTexture9> volume;
        ComPtr<IDirect3DVolume9> level;
        D3DLOCKED_BOX locked{};
        if (SUCCEEDED(device->CreateVolumeTexture(
                8, 4, 4, 0, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &volume,
                nullptr)) &&
            SUCCEEDED(volume->GetVolumeLevel(1, &level)) &&
            SUCCEEDED(volume->LockBox(1, &locked, nullptr, 0))) {
            D3DVOLUME_DESC desc{};
            check(level->GetDesc(&desc) == S_OK && desc.Width == 4 &&
                      desc.Height == 2 && desc.Depth == 2,
                  "volume mip");
            static_cast<unsigned char*>(locked.pBits)[locked.SlicePitch] = 83;
            check(level->UnlockBox() == S_OK, "volume upload");
            device->SetTexture(10, volume.Get());
            ComPtr<IDirect3DBaseTexture9> bound;
            check(device->GetTexture(10, &bound) == S_OK &&
                      bound.Get() == volume.Get(),
                  "volume binding");
            device->SetTexture(10, nullptr);
            volume.Reset();
            bound.Reset();
            D3DBOX region{0, 0, 4, 2, 1, 2};
            if (SUCCEEDED(level->LockBox(&locked, &region, D3DLOCK_READONLY))) {
                check(*static_cast<unsigned char*>(locked.pBits) == 83,
                      "volume slice survives parent");
                level->UnlockBox();
            } else
                check(false, "volume slice lock");
        } else
            check(false, "volume creation");
    }
    std::atomic<unsigned> bad{0};
    auto worker = [&](UINT index) {
        for (UINT n = 0; n < 1000; ++n) {
            UINT f = 0;
            ComPtr<IDirect3DQuery9> q;
            if (FAILED(device->SetStreamSourceFreq(index, 1)) ||
                FAILED(device->GetStreamSourceFreq(index, &f)) || f != 1 ||
                FAILED(device->CreateQuery(D3DQUERYTYPE_EVENT, &q)) ||
                q->GetDataSize() != sizeof(DWORD))
                ++bad;
        }
    };
    if (threaded) {
        worker(2);
    } else {
        std::jthread one(worker, 2), two(worker, 3);
    }
    check(bad == 0, "two callers on one multithreaded device");
    Image a;
    Image b;
    std::string why;
    const auto t0 = std::chrono::steady_clock::now();
    const bool rendered_a = render_frame(witness.Get(), msaa, a, why);
    check(rendered_a, "reference frame: " + why);
    const auto t1 = std::chrono::steady_clock::now();
    why.clear();
    const bool rendered_b = render_frame(device.Get(), msaa, b, why);
    check(rendered_b, "our device frame: " + why);
    const auto t2 = std::chrono::steady_clock::now();
    if (rendered_a && rendered_b) {
        const auto c = compare(a, b);
        std::printf("comparison: mean error %.4f, %.4f %% of pixels within %d, "
                    "max error %d\n",
                    c.mean, 100.0 * c.within, kWithin, c.max);
        check(c.mean <= kMeanMax, "mean error at most 0.5");
        check(c.within >= kWithinFraction,
              "at least 99.5 % differ by at most 2");
        semantics(b);
        if (!dump.empty()) {
            std::error_code error;
            std::filesystem::create_directories(dump, error);
            write_ppm(dump / "reference_d3d9on12.ppm", a, kWidth, kHeight);
            write_ppm(dump / "own_device.ppm", b, kWidth, kHeight);
            write_ppm(dump / "difference_x16.ppm", difference(a, b), kWidth,
                      kHeight, 16);
        }
    }
    std::printf(
        "time: reference %lld ms, ours %lld ms (including "
        "shader creation)\n",
        static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0)
                .count()),
        static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1)
                .count()));
    dev::DirectStats stats;
    check(dev::direct_device_stats(device.Get(), stats), "statistics read");
    check(threaded ? stats.front_writes >= 18 : stats.front_writes == 0,
          "static buffers rewritten without waiting");
    if (threaded) {
        // What the panel asks at every frame: the same objects, at once.
        ComPtr<IDirect3DSurface9> one, two;
        ComPtr<IDirect3DSwapChain9> swap;
        check(SUCCEEDED(
                  device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &one)) &&
                  SUCCEEDED(device->GetSwapChain(0, &swap)) &&
                  SUCCEEDED(
                      swap->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &two)) &&
                  one == two &&
                  device->GetBackBuffer(0, 1, D3DBACKBUFFER_TYPE_MONO, &two) ==
                      D3DERR_INVALIDCALL &&
                  device->GetSwapChain(1, &swap) == D3DERR_INVALIDCALL,
              "back buffer and swap chain given without waiting");
    }
    std::printf("our device: %llu draws, %llu skipped, %llu rejections "
                "(%s), %llu pipelines, %llu shaders, %llu variants\n",
                static_cast<unsigned long long>(stats.draws),
                static_cast<unsigned long long>(stats.skipped_draws),
                static_cast<unsigned long long>(stats.refusals),
                stats.first_refusal.c_str(),
                static_cast<unsigned long long>(stats.pipelines_created),
                static_cast<unsigned long long>(stats.shaders),
                static_cast<unsigned long long>(stats.variants_loaded));
    check(stats.refusals == 0 && stats.skipped_draws == 0,
          "no rejections or skipped draws");
    lock_ways(device.Get());
    check((warp ? stats.method_ticks && stats.method_calls
                : !stats.method_ticks && !stats.method_calls) &&
              (!msaa || stats.msaa_standard),
          "method timing and MSAA");
    std::printf("method_ticks=%llu calls=%llu standard_msaa=%llu\n",
                static_cast<unsigned long long>(stats.method_ticks),
                static_cast<unsigned long long>(stats.method_calls),
                static_cast<unsigned long long>(stats.msaa_standard));
    check(stats.variants_loaded >= 5,
          ".alpha and .clip variants loaded alongside the three base shaders");

    // The synthetic 3D scene against the witness.
    {
        DWORD fp16_quality = 0;
        SceneOptions so;
        so.msaa = msaa &&
                  SUCCEEDED(inner->CheckDeviceMultiSampleType(
                      D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, D3DFMT_A16B16G16R16F,
                      TRUE, D3DMULTISAMPLE_4_SAMPLES, &fp16_quality)) &&
                  SUCCEEDED(inner->CheckDeviceMultiSampleType(
                      D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, D3DFMT_D24S8, TRUE,
                      D3DMULTISAMPLE_4_SAMPLES, &fp16_quality));
        const bool witness_scaled = so.msaa && takes_msaa_scaled(witness.Get());
        const bool ours_scaled = so.msaa && takes_msaa_scaled(device.Get());
        std::printf("scene: 4x FP16 %s, scaled copy from 4x target, "
                    "reference %s, ours %s\n",
                    so.msaa ? "yes" : "no", witness_scaled ? "yes" : "no",
                    ours_scaled ? "yes" : "no");
        check(!witness_scaled || ours_scaled,
              "scaled 4x copy accepted when the reference accepts it");
        so.msaa_scaled = witness_scaled && ours_scaled;
        dev::DirectStats before;
        dev::direct_device_stats(device.Get(), before);
        Image sa;
        Image sb;
        SceneCalls ca;
        SceneCalls cb;
        std::string reason;
        const bool scene_a = render_scene(witness.Get(), so, sa, ca, reason);
        check(scene_a, "reference scene: " + reason);
        reason.clear();
        const bool scene_b = render_scene(device.Get(), so, sb, cb, reason);
        check(scene_b, "our device scene: " + reason);
        for (std::size_t i = 0; i < ca.stretch.size(); ++i) {
            check(ca.stretch[i] == cb.stretch[i],
                  "StretchRect " + std::to_string(i) +
                      ": same result as the reference");
        }
        if (scene_a && scene_b) {
            const auto c = compare(sa, sb);
            const double away = far_fraction(sa, sb, kSceneFar);
            std::printf("scene: mean error %.4f, %.4f %% of pixels off "
                        "by more than %d, max error %d\n",
                        c.mean, 100.0 * away, kSceneFar, c.max);
            check(c.mean <= kSceneMeanMax, "scene mean error at most 1/255");
            check(away <= kSceneFarMax,
                  "scene: at most 0.1 % differ by more than 8/255");
            if (!dump.empty()) {
                std::error_code error;
                std::filesystem::create_directories(dump, error);
                write_ppm(dump / "scene_reference.ppm", sa, kWidth, kHeight);
                write_ppm(dump / "scene_own.ppm", sb, kWidth, kHeight);
                write_ppm(dump / "scene_difference_x16.ppm", difference(sa, sb),
                          kWidth, kHeight, 16);
            }
        }
        dev::DirectStats after;
        dev::direct_device_stats(device.Get(), after);
        std::printf(
            "scene on our device: %llu draws, %llu copies "
            "drawn, %llu rejected, %llu skipped, %llu conflicts\n",
            static_cast<unsigned long long>(after.draws - before.draws),
            static_cast<unsigned long long>(after.stretch_draws -
                                            before.stretch_draws),
            static_cast<unsigned long long>(after.refusals - before.refusals),
            static_cast<unsigned long long>(after.skipped_draws -
                                            before.skipped_draws),
            static_cast<unsigned long long>(after.hazards - before.hazards));
        check(after.refusals == before.refusals &&
                  after.skipped_draws == before.skipped_draws,
              "scene: no rejections or skipped draws");
        check(after.stretch_draws >= before.stretch_draws + 3,
              "scene: downscales and converted copy drawn");
    }

    // StretchRect conventions and table fog against the witness.
    {
        D3DCAPS9 caps{};
        inner->GetDeviceCaps(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, &caps);
        std::printf("reference StretchRectFilterCaps: 0x%08lx\n",
                    caps.StretchRectFilterCaps);
        const auto w = stretch_probe(witness.Get());
        const auto o = stretch_probe(device.Get());
        const char* names[6] = {"16->8 POINT",  "16->8 LINEAR",
                                "16->32 POINT", "16->32 LINEAR",
                                "16->5 POINT",  "16->5 LINEAR"};
        check(w.size() == 6 && o.size() == 6, "StretchRect probes completed");
        for (std::size_t i = 0; i < 6 && i < w.size() && i < o.size(); ++i) {
            std::printf("StretchRect %s: reference [%s], ours [%s]\n", names[i],
                        join_values(w[i]).c_str(), join_values(o[i]).c_str());
            // Point filter (even rows): the witness on the card of this
            // workstation filters bilinear (measured); ours samples the
            // nearest texel as D3D9 documents it, which is what the witness
            // does on WARP. Where the witness gives unblended texels, ours
            // must equal it; elsewhere ours must give unblended texels.
            const bool point = i % 2 == 0;
            const auto texel = [](int v) { return v % 16 == 0; };
            const bool witness_nearest =
                std::all_of(w[i].begin(), w[i].end(), texel);
            bool same = w[i].size() == o[i].size() && !w[i].empty();
            for (std::size_t k = 0; same && k < w[i].size(); ++k) {
                same = point && !witness_nearest
                           ? texel(o[i][k])
                           : std::abs(w[i][k] - o[i][k]) <= 1;
            }
            check(same, std::string("StretchRect ") + names[i] +
                            (point && !witness_nearest
                                 ? ": unblended texels (reference uses "
                                   "bilinear filtering)"
                                 : ": within 1 of reference texels"));
        }
        const auto fw = fog_probe(witness.Get());
        const auto fo = fog_probe(device.Get());
        std::printf("table fog (red, w = 1 then w = 2): reference "
                    "[%s], ours [%s]\n",
                    join_values(fw).c_str(), join_values(fo).c_str());
    }

    // Recorded state blocks behave as the witness's.
    {
        const BlockSight w = state_blocks(witness.Get());
        const BlockSight o = state_blocks(device.Get());
        std::printf("state blocks: reference cull %lu/%lu/%lu zfunc %lu, ours "
                    "cull %lu/%lu/%lu zfunc %lu\n",
                    w.cull_while_recording, w.cull_after_apply,
                    w.cull_after_capture, w.zfunc_after_apply,
                    o.cull_while_recording, o.cull_after_apply,
                    o.cull_after_capture, o.zfunc_after_apply);
        check(w.made && o.made, "state block recorded on both devices");
        check(w.begin_twice == o.begin_twice,
              "BeginStateBlock during recording matches reference");
        check(w.cull_while_recording == o.cull_while_recording &&
                  w.cull_after_apply == o.cull_after_apply &&
                  w.zfunc_after_apply == o.zfunc_after_apply &&
                  w.constant_after_apply == o.constant_after_apply &&
                  w.texture_after_apply == o.texture_after_apply &&
                  w.cull_after_capture == o.cull_after_capture,
              "state block Apply and Capture match reference");
        check(o.cull_after_apply == D3DCULL_CW &&
                  o.zfunc_after_apply == D3DCMP_GREATER &&
                  o.constant_after_apply == 3.0F && o.texture_after_apply &&
                  o.cull_after_capture == D3DCULL_CCW,
              "state block values recorded, applied and captured");
    }

    // The copy of the presented image equals the back buffer.
    {
        ComPtr<IDirect3DSurface9> bb;
        Image before_present;
        std::string reason;
        device->GetRenderTarget(0, &bb);
        device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff3366ccU, 1.0F, 0);
        const RECT box{10, 10, 60, 40};
        device->ColorFill(bb.Get(), &box, 0xffc08040U);
        const bool read = read_back(device.Get(), bb.Get(), kWidth, kHeight,
                                    before_present, reason);
        frame_order = {};
        capture_armed = true;
        captured.clear();
        check(SUCCEEDED(device->Present(nullptr, nullptr, nullptr, nullptr)),
              "Present with capture");
        if (threaded) { // the statistics wait for the rendering thread
            dev::DirectStats rested;
            dev::direct_device_stats(device.Get(), rested);
        }
        // With our thread the cap is on the application's side.
        check((frame_order.captured || threaded) && frame_order.waits == 1,
              "capture completed before pacing");
        bool same = read && captured_width == kWidth &&
                    captured_height == kHeight &&
                    captured.size() == before_present.size();
        for (std::size_t i = 0; same && i < captured.size(); ++i) {
            same = (captured[i] & 0xffffffU) == (before_present[i] & 0xffffffU);
        }
        check(same, "presented frame capture matches buffer readback");
    }

    // The gamma ramp of the game: applied to the image shown, back to the
    // exact image with a neutral one.
    for (const double exponent : {1.0 / 1.3, 1.0}) {
        D3DGAMMARAMP ramp{};
        for (std::size_t i = 0; i < 256; ++i) {
            ramp.red[i] = ramp.green[i] = ramp.blue[i] =
                static_cast<WORD>(65535.0 * std::pow(i / 255.0, exponent));
        }
        device->SetGammaRamp(0, 0, &ramp);
        D3DGAMMARAMP back{};
        device->GetGammaRamp(0, &back);
        check(std::memcmp(&ramp, &back, sizeof(ramp)) == 0, "ramp read back");
        ComPtr<IDirect3DSurface9> bb;
        device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
        const D3DCOLOR colour = 0xff2040c0U;
        device->ColorFill(bb.Get(), nullptr, colour);
        capture_armed = true;
        captured.clear();
        const bool shown =
            SUCCEEDED(device->Present(nullptr, nullptr, nullptr, nullptr));
        if (threaded) {
            dev::DirectStats rested;
            dev::direct_device_stats(device.Get(), rested);
        }
        bool same = shown && !captured.empty();
        for (std::size_t i = 0; same && i < captured.size(); ++i) {
            for (int shift = 0; shift < 24; shift += 8) {
                const double wanted =
                    255.0 *
                    std::pow(((colour >> shift) & 0xff) / 255.0, exponent);
                same &= std::abs(((captured[i] >> shift) & 0xff) - wanted) <=
                        (exponent == 1.0 ? 0.0 : 1.0);
            }
        }
        check(same, "image shown with the ramp of the game");
    }

    // One census line per block of 256 presentations, GPU time.
    {
        const int lines_before = census_lines;
        for (int f = 0; f < 300; ++f) {
            device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000U | (f & 0xff),
                          1.0F, 0);
            device->Present(nullptr, nullptr, nullptr, nullptr);
        }
        // 300 here, one for the capture and two for the ramps above.
        check((frame_order.ordered || threaded) &&
                  frame_order.overlays == 303 && frame_order.waits == 303,
              "one overlay, one pacing call, one DXGI entry per frame");
        check(census_lines > lines_before,
              "d3d12-direct-census line after 256 presents");
        std::printf("census: %s\n", last_census.c_str());
        check(census_field(last_census, "frames") == 256 &&
                  census_field(last_census, "iv_p50_us") > 0,
              "census: 256 frames, median interval measured");
        check(paired_interval.size() < 440 &&
                  census_field(paired_interval, "block") ==
                      census_field(last_census, "block") &&
                  census_field(paired_interval, "p99_us") ==
                      census_field(last_census, "iv_p99_us") &&
                  census_field(paired_interval, "latency_us") >= 0,
              "paired p99 interval for this census");
        check(census_field(last_census, "gpu_frames") > 0,
              "census: GPU time measured with timestamps");
    }

    if (run_bench) {
        constexpr int kFrames = 200;
        constexpr int kDraws = 2000;
        const double w = bench(witness.Get(), kFrames, kDraws);
        const double o = bench(device.Get(), kFrames, kDraws);
        std::printf("benchmark (%d frames of %d draws, median): reference "
                    "D3D9On12 %.3f ms, ours %.3f ms per frame\n",
                    kFrames, kDraws, w, o);
        check(w > 0.0 && o > 0.0, "benchmark ran on both devices");
    }

    if (run_bench || run_motion) {
        dev::DirectStats start, finish;
        dev::direct_device_stats(device.Get(), start);
        std::string detail;
        const bool same = motion(device.Get(), dump, detail);
        dev::direct_device_stats(device.Get(), finish);
        check(same && finish.refusals == start.refusals &&
                  finish.skipped_draws == start.skipped_draws &&
                  finish.draws - start.draws == 1174,
              "motion 4x at 30, 144, 1000 Hz: " + detail);
    }
    // Present, then Reset at another size and a cleared frame.
    check(SUCCEEDED(device->Present(nullptr, nullptr, nullptr, nullptr)),
          "Present");
    auto p3 = parameters(w2);
    p3.BackBufferWidth = 200;
    p3.BackBufferHeight = 150;
    check(SUCCEEDED(device->Reset(&p3)), "Reset to 200 x 150");
    {
        ComPtr<IDirect3DSurface9> bb;
        device->GetRenderTarget(0, &bb);
        device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff00ff00U, 1.0F, 0);
        ComPtr<IDirect3DSurface9> sys;
        bool green = false;
        if (SUCCEEDED(device->CreateOffscreenPlainSurface(
                200, 150, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr)) &&
            SUCCEEDED(device->GetRenderTargetData(bb.Get(), sys.Get()))) {
            D3DLOCKED_RECT locked{};
            if (SUCCEEDED(sys->LockRect(&locked, nullptr, D3DLOCK_READONLY))) {
                green = true;
                for (UINT y = 0; y < 150 && green; ++y) {
                    const auto* row = reinterpret_cast<const std::uint32_t*>(
                        static_cast<const std::byte*>(locked.pBits) +
                        static_cast<std::size_t>(y) *
                            static_cast<UINT>(locked.Pitch));
                    for (UINT x = 0; x < 200; ++x) {
                        green = green && (row[x] & 0xffffffU) == 0x00ff00U;
                    }
                }
                sys->UnlockRect();
            }
        }
        check(green, "green frame after Reset, 200 x 150");
        check(SUCCEEDED(device->Present(nullptr, nullptr, nullptr, nullptr)),
              "Present after Reset");
    }
    int resets = 1; // successful Resets since creation
    check(device->TestCooperativeLevel() == D3D_OK,
          "TestCooperativeLevel D3D_OK after Reset");

    // Reset with Windowed switched (the game's Alt+Enter): our device keeps
    // its flip swap chain on the window and goes on presenting.
    {
        auto full = parameters(w2);
        full.BackBufferWidth = 200;
        full.BackBufferHeight = 150;
        full.Windowed = FALSE;
        full.FullScreen_RefreshRateInHz = 60;
        const bool reset = SUCCEEDED(device->Reset(&full));
        resets += reset ? 1 : 0;
        check(
            reset && cleared_to(device.Get(), 200, 150, 0x0000ffU) &&
                SUCCEEDED(device->Present(nullptr, nullptr, nullptr, nullptr)),
            "Reset toggled Windowed, cleared and presented frame");
        auto back = parameters(w2);
        back.BackBufferWidth = 200;
        back.BackBufferHeight = 150;
        const bool returned = SUCCEEDED(device->Reset(&back));
        resets += returned ? 1 : 0;
        check(returned && SUCCEEDED(device->Present(nullptr, nullptr, nullptr,
                                                    nullptr)),
              "Reset to windowed mode, Present");
    }

    // Refused parameters: the device keeps working, the host is not told.
    {
        auto refused = parameters(w2);
        refused.MultiSampleType = D3DMULTISAMPLE_4_SAMPLES;
        const int begun = resets_begun;
        check(device->Reset(&refused) == D3DERR_INVALIDCALL &&
                  resets_begun == begun && resets_begun == resets_ended &&
                  device->TestCooperativeLevel() == D3D_OK,
              "Reset rejected: nothing changes");
    }

    // A state block still open: dropped by Reset, with the texture it holds.
    {
        ComPtr<IDirect3DTexture9> held;
        device->CreateTexture(4, 4, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
                              D3DPOOL_DEFAULT, &held, nullptr);
        const bool open = SUCCEEDED(device->BeginStateBlock());
        device->SetTexture(0, held.Get());
        held.Reset();
        auto again = parameters(w2);
        again.BackBufferWidth = 200;
        again.BackBufferHeight = 150;
        const bool reset = SUCCEEDED(device->Reset(&again));
        resets += reset ? 1 : 0;
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_CW);
        DWORD cull = 0;
        device->GetRenderState(D3DRS_CULLMODE, &cull);
        ComPtr<IDirect3DStateBlock9> none;
        check(open && reset && cull == D3DCULL_CW &&
                  device->EndStateBlock(&none) == D3DERR_INVALIDCALL,
              "Reset during a state block: block dropped");
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_CCW);
        check(SUCCEEDED(device->Present(nullptr, nullptr, nullptr, nullptr)),
              "Present after the dropped block");
    }

    // A Reset that fails after the buffers are released (injected for the
    // trial: neither WARP nor the D3D12 runtime refuses an oversized swap
    // chain, measured at 20000 x 150): the device waits for another Reset,
    // refuses nothing and draws nothing meanwhile, then a good Reset brings
    // it back.
    {
        auto failing = parameters(w2);
        failing.BackBufferWidth = 200;
        failing.BackBufferHeight = 150;
        check(SUCCEEDED(dev::direct_device_fail_next_reset(device.Get())) &&
                  FAILED(device->Reset(&failing)),
              "Reset failed after releasing buffers");
        check(device->TestCooperativeLevel() == D3DERR_DEVICENOTRESET,
              "TestCooperativeLevel D3DERR_DEVICENOTRESET after failure");
        const Vertex point[3] = {};
        check(device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xffff0000U, 1.0F,
                            0) == D3D_OK &&
                  device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, point,
                                          sizeof(Vertex)) == D3D_OK,
              "lost: Clear and draw succeed without effect as in D3D9");
        const int overlays = frame_order.overlays, waits = frame_order.waits;
        check(device->Present(nullptr, nullptr, nullptr, nullptr) ==
                      D3DERR_DEVICELOST &&
                  frame_order.overlays == overlays &&
                  frame_order.waits == waits,
              "lost: Present returns D3DERR_DEVICELOST, without panel or "
              "wait");
        ComPtr<IDirect3DQuery9> query;
        device->CreateQuery(D3DQUERYTYPE_EVENT, &query);
        DWORD seen = 0;
        check(query && query->Issue(D3DISSUE_END) == D3DERR_DEVICELOST &&
                  query->GetData(&seen, sizeof(seen), 0) == D3DERR_DEVICELOST,
              "lost: a query returns D3DERR_DEVICELOST");
        query.Reset();
        ComPtr<IDirect3DSurface9> bb;
        ComPtr<IDirect3DSurface9> sys;
        device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
        device->CreateOffscreenPlainSurface(200, 150, D3DFMT_X8R8G8B8,
                                            D3DPOOL_SYSTEMMEM, &sys, nullptr);
        check(bb && sys &&
                  device->GetRenderTargetData(bb.Get(), sys.Get()) ==
                      D3DERR_DEVICELOST,
              "lost: GetRenderTargetData returns D3DERR_DEVICELOST");
        bb.Reset();
        auto good = parameters(w2);
        good.BackBufferWidth = 200;
        good.BackBufferHeight = 150;
        const bool reset = SUCCEEDED(device->Reset(&good));
        resets += reset ? 1 : 0;
        check(reset && device->TestCooperativeLevel() == D3D_OK,
              "next Reset succeeded, TestCooperativeLevel D3D_OK");
        check(
            cleared_to(device.Get(), 200, 150, 0x00ff00U) &&
                SUCCEEDED(device->Present(nullptr, nullptr, nullptr, nullptr)),
            "cleared frame read back and presented after Reset recovery");
    }

    // Lifetime: a texture released while bound, then drawn.
    {
        dev::DirectStats before;
        dev::direct_device_stats(device.Get(), before);
        std::string reason;
        const bool drawn =
            released_texture_draw(device.Get(), 200, 150, reason);
        check(drawn, "texture released while bound then drawn: " + reason);
        dev::DirectStats after;
        dev::direct_device_stats(device.Get(), after);
        check(after.draws == before.draws + 1 &&
                  after.refusals == before.refusals,
              "released texture draw counted without rejection");
        reason.clear();
        const bool fixed = fixed_function_draw(device.Get(), 200, 150, reason);
        check(fixed,
              "fixed function: texture modulated to the pixel: " + reason);
        dev::DirectStats last;
        dev::direct_device_stats(device.Get(), last);
        check(last.draws == after.draws + 2 && last.refusals == after.refusals,
              "two fixed-function draws counted, no refusal");
        reason.clear();
        const bool object = private_object(device.Get(), reason);
        check(object, "COM object as private data of a texture: " + reason);
        reason.clear();
        const bool masked = stencil_mask_draw(device.Get(), 200, 150, reason);
        check(masked, "mask pass without a pixel program: " + reason);
        dev::DirectStats end;
        dev::direct_device_stats(device.Get(), end);
        check(end.draws == last.draws + 2 && end.refusals == last.refusals,
              "mask pass and draw counted, no refusal");
        // Presentation relay: one call per frame shown, `first` once per
        // cycle (creation, then each successful Reset) that showed a frame.
        std::printf("callback: %d calls, %d first frames, %llu presents, "
                    "%llu shown, %d successful Resets\n",
                    presented_calls, presented_firsts,
                    static_cast<unsigned long long>(after.presents),
                    static_cast<unsigned long long>(after.presents_shown),
                    resets);
        // With our thread the last one may still be on its way.
        const auto told = static_cast<std::uint64_t>(presented_calls);
        check(told == after.presents_shown ||
                  (threaded && told + 1 == after.presents_shown),
              "present callback once per displayed frame");
        check(after.presents_shown != after.presents ||
                  presented_firsts == resets + 1 ||
                  (threaded && told + 1 == after.presents_shown &&
                   presented_firsts == resets),
              "present callback gets one first frame per cycle");
        check(presented_firsts <= resets + 1 &&
                  (after.presents_shown == 0 || presented_firsts >= 1),
              "present callback first frame count within bounds");
    }
    {
        // Same answers as Direct3D 9, twice: from scratch, then with state.
        for (int turn = 0; turn < 2; ++turn) {
            const auto theirs = state_answers(witness.Get());
            const auto ours_said = state_answers(device.Get());
            for (std::size_t i = 0; i < theirs.size() && i < ours_said.size();
                 ++i) {
                if (theirs[i] != ours_said[i]) {
                    std::printf("answer %zu: reference 0x%lx, ours 0x%lx\n", i,
                                theirs[i], ours_said[i]);
                }
            }
            check(!theirs.empty() && theirs == ours_said,
                  "state reads: the answers of the reference");
        }
        {
            // A lock inside another one: the same version of the buffer.
            ComPtr<IDirect3DVertexBuffer9> moving;
            std::byte *first = nullptr, *second = nullptr;
            bool nested = SUCCEEDED(device->CreateVertexBuffer(
                256, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT,
                &moving, nullptr));
            for (int f = 0; nested && f < 3; ++f) {
                nested =
                    SUCCEEDED(moving->Lock(0, 64,
                                           reinterpret_cast<void**>(&first),
                                           D3DLOCK_DISCARD)) &&
                    SUCCEEDED(moving->Lock(64, 64,
                                           reinterpret_cast<void**>(&second),
                                           D3DLOCK_NOOVERWRITE)) &&
                    second == first + 64 && SUCCEEDED(moving->Unlock()) &&
                    SUCCEEDED(moving->Unlock());
            }
            check(nested, "lock within a lock: same version of the buffer");
        }
        // Closed with a frame still queued by the application's thread: the
        // texture it drew with is already given back.
        for (int f = 0; f < 3; ++f) {
            ComPtr<IDirect3DTexture9> last;
            device->CreateTexture(8, 8, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                  &last, nullptr);
            device->SetTexture(0, last.Get());
            device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff102030U, 1.0F, 0);
            device->SetTexture(0, nullptr);
            // Never seen before: its declaration is made while closing.
            device->SetFVF(
                D3DFVF_XYZ | D3DFVF_NORMAL |
                (static_cast<DWORD>(f + 1) << D3DFVF_TEXCOUNT_SHIFT));
            last.Reset();
            device->Present(nullptr, nullptr, nullptr, nullptr);
        }
        const ULONG left = device.Detach()->Release();
        check(left == 0, "final Release of our device returns 0");
        check(destroyed_calls == 1,
              "destruction callback called once after swap chain");
    }
    witness.Reset();

    // Fallback: our IDirect3D9 without program source gives D3D9On12.
    {
        dev::DirectOptions none;
        none.warp = warp;
        none.log = trial_log;
        ComPtr<IDirect3D9> fallback;
        fallback.Attach(dev::create_direct3d9(inner.Get(), none));
        auto p4 = parameters(w3);
        ComPtr<IDirect3DDevice9> other;
        const HRESULT hr = fallback->CreateDevice(
            D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, w3, behavior, &p4, &other);
        check(SUCCEEDED(hr) && other && !dev::is_direct_device(other.Get()),
              "fallback: our device rejects, D3D9On12 is created");
    }

    // Fallback after our swap chain took the window: an automatic depth
    // format D3D9On12 takes and our table does not, refused after the swap
    // chain and the back buffers; D3D9On12 is then made on the same window
    // and must present and read back.
    {
        D3DFORMAT outside = D3DFMT_UNKNOWN;
        const D3DFORMAT candidates[] = {
            D3DFMT_D32,
            D3DFMT_D24FS8,
            D3DFMT_D16_LOCKABLE,
            D3DFMT_D24X4S4,
            D3DFMT_D15S1,
            D3DFMT_D32_LOCKABLE,
            static_cast<D3DFORMAT>(MAKEFOURCC('I', 'N', 'T', 'Z'))};
        for (const D3DFORMAT f : candidates) {
            const auto* info = res::format_entry(static_cast<std::uint32_t>(f));
            if ((info != nullptr && info->kind == res::FormatClass::depth) ||
                FAILED(inner->CheckDeviceFormat(
                    D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
                    D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_SURFACE, f)) ||
                FAILED(inner->CheckDepthStencilMatch(
                    D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
                    D3DFMT_X8R8G8B8, f))) {
                continue;
            }
            outside = f;
            break;
        }
        if (outside == D3DFMT_UNKNOWN) {
            std::printf("all D3D9On12 depth formats in our table, "
                        "post-swap-chain fallback untested\n");
        } else {
            std::printf("fallback after swap chain creation: depth %d\n",
                        static_cast<int>(outside));
            auto p5 = parameters(w4);
            p5.AutoDepthStencilFormat = outside;
            ComPtr<IDirect3DDevice9> other;
            const HRESULT hr = ours->CreateDevice(
                D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, w4, behavior, &p5, &other);
            const bool made =
                SUCCEEDED(hr) && other && !dev::is_direct_device(other.Get());
            check(made, "fallback after swap chain: D3D9On12 on window");
            check(made && cleared_to(other.Get(), kWidth, kHeight, 0x00ff00U) &&
                      SUCCEEDED(
                          other->Present(nullptr, nullptr, nullptr, nullptr)),
                  "post-chain fallback: clear, readback and present");
        }
    }

#if defined(_M_IX86)
    // x87 contract of D3DCREATE_FPU_PRESERVE (processus 32 bits). Criterion
    // fixed before the measurement: at each of the four points (CreateDevice,
    // Reset, Present without the flag, CreateDevice with it), our precision
    // and rounding fields of the x87 word and our whole SSE word equal the
    // witness's.
    {
        const FpuWords saved = fpu_words();
        const HWND f1 = make_window(L"FPU reference");
        const HWND f2 = make_window(L"FPU reference preserve");
        const HWND f3 = make_window(L"FPU ours");
        const HWND f4 = make_window(L"FPU ours preserve");
        const FpuPoints wit = fpu_points(inner.Get(), f1, f2);
        const FpuPoints our = fpu_points(ours.Get(), f3, f4);
        unsigned int restored = 0;
        (void)__control87_2(saved.x87, _MCW_PC | _MCW_RC, &restored, nullptr);
        check(our.ours, "FPU measurements use our devices");
        const char* names[4] = {"CreateDevice", "Reset", "Present",
                                "CreateDevice FPU_PRESERVE"};
        for (std::size_t i = 0; i < 4; ++i) {
            const unsigned int mask = _MCW_PC | _MCW_RC;
            std::printf("FPU %s: reference x87 0x%08x sse 0x%08x, ours x87 "
                        "0x%08x sse 0x%08x\n",
                        names[i], wit.words[i].x87, wit.words[i].sse,
                        our.words[i].x87, our.words[i].sse);
            check((wit.words[i].x87 & mask) == (our.words[i].x87 & mask) &&
                      wit.words[i].sse == our.words[i].sse,
                  std::string("FPU matches reference after ") + names[i]);
        }
        DestroyWindow(f1);
        DestroyWindow(f2);
        DestroyWindow(f3);
        DestroyWindow(f4);
    }
#endif
#if TDUR_D3D9DEV_DXC
    if (auto* source =
            dynamic_cast<CompiledSource<sm2::DxcCompiler>*>(programs.get())) {
        std::printf("shaders compiled by DXC: %d%s\n", source->compiled,
                    write_cache.empty() ? "" : " (cache written)");
    }
#endif
    DestroyWindow(w1);
    DestroyWindow(w2);
    DestroyWindow(w3);
    DestroyWindow(w4);
    std::printf("d3d9dev_gpu: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
