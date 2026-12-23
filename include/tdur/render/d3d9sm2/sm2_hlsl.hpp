#pragma once

// Translator of decoded Direct3D 9 programs to HLSL for DXC (shader model
// 6.0, HLSL 2018 rules). New platform code written for the project; it emits
// text derived from the caller's program and keeps nothing of it.
//
// Binding contract of the generated text (new policy of this project):
//   b0  float4 c[N] of a vertex program, N = constants_used
//   b1  float4 c[N] of a pixel program
//   b2  FixedState below, shared by both stages
//   t#, s# keep the D3D9 sampler number.
// D3D9 fixed-function semantics emulated in the text: half-pixel offset,
// user clip planes as SV_ClipDistance, alpha test, fog of SM2 pixel programs,
// saturation of SM2 vertex colors. The macro D3D9_SHADOW_SAMPLERS (bit per
// 2D sampler, default 0) turns a sampler into a depth comparison. Alpha test
// (D3D9_ALPHA_TEST) and clip planes (D3D9_CLIP_PLANES) are variants, 0 by
// default: the default pixel program has no discard unless it uses texkill,
// the default vertex program writes no clip distance.

#include "tdur/render/d3d9sm2/sm2_program.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <vector>

namespace tdur::render::d3d9sm2 {

// SM2 point sprites expand after the vertex program, in screen space.
// b2.xy is the signed half-pixel correction, b2.z the clamped point size.
inline constexpr char kPointSprite[] = R"(
cbuffer parameters : register(b2){float4 pixel;}
struct V{
 float4 pos:SV_Position;
 float4 c0:COLOR0;
 float4 c1:COLOR1;
 float4 tex[8]:TEXCOORD0;
 float fog:FOG;
};
[maxvertexcount(4)]
void main(point V input[1],inout TriangleStream<V> output){
 [unroll]for(uint i=0;i<4;i++){
    V p=input[0];
    float2 uv=float2(i&1,i>>1);
    p.pos.xy+=(uv*2-1)*pixel.xy*pixel.z*p.pos.w;
    p.tex[0]=float4(uv,0,1);
    output.Append(p);
 }
}
)";

// Bumped whenever the generated text changes; part of every cache path.
inline constexpr std::uint32_t kTranslatorVersion = 2;

// Root constant buffer b2. Layout mirrored by the generated cbuffer.
struct FixedState {
    // xy: clip-space offset per unit of w, (+1 / width, -1 / height) of the
    // viewport for the D3D9 half-pixel rule (measured in the shared core,
    // d3d9_half_pixel_offset of the D3D12 core); zw unused.
    std::array<float, 4> half_pixel{};
    // D3D9 user clip planes, in clip space as with any vertex program.
    std::array<std::array<float, 4>, 6> clip_planes{};
    std::uint32_t clip_mask = 0;  // D3DRS_CLIPPLANEENABLE
    std::uint32_t alpha_func = 0; // D3DCMPFUNC, 0 = alpha test disabled
    float alpha_ref = 0.0F;       // D3DRS_ALPHAREF, 0 to 255
    std::uint32_t fog_mode = 0;   // 0 off, 1 vertex, 2 linear, 3 exp, 4 exp2
    std::array<float, 4> fog_color{};
    // start, end, density, 1 / (end - start) for table fog on depth.
    std::array<float, 4> fog_params{};
};
static_assert(sizeof(FixedState) == 16 * 10);

enum class RefusalKind {
    profile,     // unsupported shader model
    opcode,      // instruction without a translation
    register_,   // register type or number
    modifier,    // source, result or shift modifier
    addressing,  // relative addressing form
    declaration, // dcl form
};

struct Refusal {
    RefusalKind kind = RefusalKind::opcode;
    std::string detail; // "opcode loop", "register oPts"...
    std::size_t token_offset = 0;
};

[[nodiscard]] const char* refusal_kind_name(RefusalKind kind);

struct Translation {
    std::string hlsl;
    std::string target; // "vs_6_0" or "ps_6_0"
    // Float constants: c[0] .. c[constants_used - 1] are uploaded.
    std::uint32_t constants_used = 0;
    std::vector<std::uint16_t> constants_read; // direct reads, sorted
    bool relative_constants = false;
    // Registers read but neither declared by CTAB nor defined by def. In
    // D3D9 they read device state left by another program.
    std::vector<std::uint16_t> constants_outside_table;
    std::uint32_t sampler_mask = 0;
    std::array<std::uint8_t, 16> sampler_types{}; // 2 2D, 3 cube, 4 volume
    bool writes_fog = false;
    bool writes_depth = false;
    bool uses_texkill = false;
    std::uint32_t temp_count = 0;
    std::size_t instruction_count = 0;
};

[[nodiscard]] std::expected<Translation, Refusal>
translate_to_hlsl(const Program& program);

} // namespace tdur::render::d3d9sm2
