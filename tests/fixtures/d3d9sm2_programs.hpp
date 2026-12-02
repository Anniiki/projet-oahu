#pragma once

// Synthetic Direct3D 9 programs written by hand for the SM2 translator tests,
// token by token from the public format. None comes from a game.

#include "tdur/render/d3d9sm2/sm2_program.hpp"

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace tdur::test::sm2 {

using Tokens = std::vector<std::uint32_t>;
using tdur::render::d3d9sm2::RegisterSet;
using tdur::render::d3d9sm2::RegisterType;
namespace op = tdur::render::d3d9sm2::opcode;

inline constexpr std::uint32_t kEnd = 0x0000ffffU;
inline constexpr std::uint8_t kXyzw = 0xe4;
inline constexpr std::uint8_t kXxxx = 0x00;
inline constexpr std::uint8_t kYyyy = 0x55;
inline constexpr std::uint8_t kZzzz = 0xaa;
inline constexpr std::uint8_t kWwww = 0xff;

constexpr std::uint32_t vs_version(std::uint32_t major, std::uint32_t minor) {
    return 0xfffe0000U | (major << 8U) | minor;
}

constexpr std::uint32_t ps_version(std::uint32_t major, std::uint32_t minor) {
    return 0xffff0000U | (major << 8U) | minor;
}

constexpr std::uint32_t instruction(std::uint16_t code, std::uint32_t length,
                                    std::uint32_t control = 0) {
    return code | (control << 16U) | (length << 24U);
}

constexpr std::uint32_t reg(RegisterType type, std::uint32_t number) {
    const auto t = static_cast<std::uint32_t>(type);
    return 0x80000000U | ((t & 7U) << 28U) | ((t & 0x18U) << 8U) | number;
}

constexpr std::uint32_t dst(RegisterType type, std::uint32_t number,
                            std::uint32_t mask = 0xf,
                            std::uint32_t modifier = 0) {
    return reg(type, number) | (mask << 16U) | (modifier << 20U);
}

constexpr std::uint32_t src(RegisterType type, std::uint32_t number,
                            std::uint32_t swizzle = kXyzw,
                            std::uint32_t modifier = 0, bool relative = false) {
    return reg(type, number) | (swizzle << 16U) | (modifier << 24U) |
           (relative ? 0x2000U : 0U);
}

inline std::uint32_t bits(float value) {
    std::uint32_t result = 0;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

struct CtabEntry {
    std::string name;
    RegisterSet set;
    std::uint16_t index;
    std::uint16_t count;
};

// Comment token holding a CTAB table with the given entries.
inline Tokens ctab(const std::string& target,
                   std::initializer_list<CtabEntry> entries) {
    std::vector<unsigned char> table(28 + 20 * entries.size());
    auto put32 = [&](std::size_t at, std::uint32_t v) {
        for (std::size_t i = 0; i < 4; ++i) {
            table[at + i] = static_cast<unsigned char>((v >> (8U * i)) & 0xffU);
        }
    };
    auto put16 = [&](std::size_t at, std::uint32_t v) {
        table[at] = static_cast<unsigned char>(v & 0xffU);
        table[at + 1] = static_cast<unsigned char>((v >> 8U) & 0xffU);
    };
    auto add_string = [&](const std::string& text) {
        const auto at = static_cast<std::uint32_t>(table.size());
        table.insert(table.end(), text.begin(), text.end());
        table.push_back(0);
        return at;
    };
    put32(0, 28);
    put32(4, add_string("synthetic test fixture"));
    put32(8, 0xfffe0200U);
    put32(12, static_cast<std::uint32_t>(entries.size()));
    put32(16, 28);
    put32(20, 0);
    std::size_t i = 0;
    for (const auto& e : entries) {
        const std::size_t at = 28 + 20 * i++;
        put32(at, add_string(e.name));
        put16(at + 4, static_cast<std::uint32_t>(e.set));
        put16(at + 6, e.index);
        put16(at + 8, e.count);
    }
    put32(24, add_string(target));
    while (table.size() % 4 != 0) {
        table.push_back(0);
    }
    Tokens tokens;
    const auto words = table.size() / 4;
    tokens.push_back(0xfffeU | (static_cast<std::uint32_t>(words + 1) << 16U));
    tokens.push_back(0x42415443U); // "CTAB"
    for (std::size_t w = 0; w < words; ++w) {
        std::uint32_t v = 0;
        std::memcpy(&v, table.data() + 4 * w, 4);
        tokens.push_back(v);
    }
    return tokens;
}

inline Tokens join(std::initializer_list<Tokens> parts) {
    Tokens all;
    for (const auto& p : parts) {
        all.insert(all.end(), p.begin(), p.end());
    }
    return all;
}

constexpr std::uint32_t usage_token(std::uint32_t usage, std::uint32_t index) {
    return 0x80000000U | usage | (index << 16U);
}

constexpr std::uint32_t sampler_token(std::uint32_t type) {
    return 0x80000000U | (type << 27U);
}

using RT = RegisterType;

// vs_2_0: transform, constant colour, texcoord copy and fog.
inline Tokens vertex_transform_vs20() {
    return join(
        {{vs_version(2, 0)},
         ctab("vs_2_0", {{"gWorldViewProj", RegisterSet::float4, 0, 4},
                         {"gColor", RegisterSet::float4, 4, 1}}),
         {instruction(op::dcl, 2), usage_token(0, 0), dst(RT::input, 0)},
         {instruction(op::dcl, 2), usage_token(5, 0), dst(RT::input, 1)},
         {instruction(op::def, 5), dst(RT::constant, 10), bits(0.5F),
          bits(1.0F), bits(0.0F), bits(-2.0F)},
         {instruction(op::m4x4, 3), dst(RT::rast_out, 0), src(RT::input, 0),
          src(RT::constant, 0)},
         {instruction(op::mul, 3), dst(RT::attr_out, 0), src(RT::constant, 4),
          src(RT::constant, 10, kYyyy)},
         {instruction(op::mov, 2), dst(RT::texcrd_out, 0, 0x3),
          src(RT::input, 1)},
         {instruction(op::mov, 2), dst(RT::rast_out, 1, 0x1),
          src(RT::constant, 10, kXxxx)},
         {kEnd}});
}

// vs_2_0 with mova and relative constant reads over a CTAB array.
inline Tokens skinned_vs20() {
    const auto a0x = reg(RT::address_or_texture, 0) | (kXxxx << 16U);
    return join(
        {{vs_version(2, 0)},
         ctab("vs_2_0", {{"gBones", RegisterSet::float4, 20, 30}}),
         {instruction(op::dcl, 2), usage_token(0, 0), dst(RT::input, 0)},
         {instruction(op::dcl, 2), usage_token(2, 0), dst(RT::input, 1)},
         {instruction(op::mova, 2), dst(RT::address_or_texture, 0, 0x1),
          src(RT::input, 1, kXxxx)},
         {instruction(op::dp4, 4), dst(RT::rast_out, 0, 0x1), src(RT::input, 0),
          src(RT::constant, 20, kXyzw, 0, true), a0x},
         {instruction(op::dp4, 4), dst(RT::rast_out, 0, 0x2), src(RT::input, 0),
          src(RT::constant, 21, kXyzw, 0, true), a0x},
         {instruction(op::mov, 2), dst(RT::rast_out, 0, 0xc),
          src(RT::input, 0)},
         {kEnd}});
}

// ps_2_0: one 2D texture tinted by a constant, saturated output.
inline Tokens textured_ps20() {
    return join(
        {{ps_version(2, 0)},
         ctab("ps_2_0", {{"gTint", RegisterSet::float4, 0, 1},
                         {"sColor", RegisterSet::sampler, 0, 1}}),
         {instruction(op::dcl, 2), 0x80000000U,
          dst(RT::address_or_texture, 0, 0x3)},
         {instruction(op::dcl, 2), 0x80000000U, dst(RT::input, 0)},
         {instruction(op::dcl, 2), sampler_token(2), dst(RT::sampler, 0)},
         {instruction(op::tex, 3), dst(RT::temp, 0),
          src(RT::address_or_texture, 0), src(RT::sampler, 0)},
         {instruction(op::mul, 3), dst(RT::temp, 0), src(RT::temp, 0),
          src(RT::constant, 0)},
         {instruction(op::mul, 3), dst(RT::temp, 0, 0x7, 1), src(RT::temp, 0),
          src(RT::input, 0)},
         {instruction(op::mov, 2), dst(RT::color_out, 0), src(RT::temp, 0)},
         {kEnd}});
}

// ps_2_x (CTAB target ps_2_b): every arithmetic opcode and source modifier
// the translator accepts, cube and bias sampling, texkill.
inline Tokens arithmetic_ps2x() {
    const auto r = [](std::uint32_t n, std::uint32_t mask = 0xf,
                      std::uint32_t mod = 0) {
        return dst(RT::temp, n, mask, mod);
    };
    const auto t0 = src(RT::address_or_texture, 0);
    const auto c0 = src(RT::constant, 0);
    return join(
        {{ps_version(2, 1)},
         ctab("ps_2_b", {{"gParams", RegisterSet::float4, 0, 2},
                         {"sColor", RegisterSet::sampler, 0, 1},
                         {"sEnv", RegisterSet::sampler, 1, 1}}),
         {instruction(op::dcl, 2), 0x80000000U, dst(RT::address_or_texture, 0)},
         {instruction(op::dcl, 2), sampler_token(2), dst(RT::sampler, 0)},
         {instruction(op::dcl, 2), sampler_token(3), dst(RT::sampler, 1)},
         {instruction(op::def, 5), dst(RT::constant, 5), bits(0.0F), bits(1.0F),
          bits(0.25F), bits(2.0F)},
         {instruction(op::tex, 3, 2), r(0), t0, src(RT::sampler, 0)},
         {instruction(op::tex, 3, 1), r(1), t0, src(RT::sampler, 0)},
         {instruction(op::tex, 3), r(2), t0, src(RT::sampler, 1, 0x1b)},
         {instruction(op::add, 3), r(3), src(RT::temp, 0, kXyzw, 2),
          src(RT::temp, 1, kXyzw, 4)},
         {instruction(op::sub, 3), r(3), src(RT::temp, 3, kXyzw, 6),
          src(RT::temp, 2, kXyzw, 7)},
         {instruction(op::mad, 4), r(3), src(RT::temp, 3, kXyzw, 1), c0,
          src(RT::temp, 3, kXyzw, 11)},
         {instruction(op::cmp, 4), r(4), src(RT::temp, 3, kXyzw, 12),
          src(RT::temp, 0, kXyzw, 3), src(RT::temp, 1, kXyzw, 5)},
         {instruction(op::lrp, 4), r(4), src(RT::constant, 1, kWwww), t0,
          src(RT::temp, 4, kXyzw, 8)},
         {instruction(op::dp2add, 4), r(5, 0x1), t0, c0,
          src(RT::constant, 5, kZzzz)},
         {instruction(op::nrm, 2), r(6, 0x7), src(RT::temp, 4)},
         {instruction(op::pow, 3), r(6, 0x8), src(RT::temp, 5, kXxxx),
          src(RT::constant, 5, kWwww)},
         {instruction(op::rcp, 2), r(7, 0x1), src(RT::temp, 6, kWwww)},
         {instruction(op::rsq, 2), r(7, 0x2), src(RT::temp, 6, kXxxx)},
         {instruction(op::exp, 2), r(7, 0x4), src(RT::temp, 6, kYyyy)},
         {instruction(op::log, 2), r(7, 0x8), src(RT::temp, 6, kZzzz)},
         {instruction(op::frc, 2), r(8), src(RT::temp, 7)},
         {instruction(op::abs, 2), r(8), src(RT::temp, 8, kXyzw, 1)},
         {instruction(op::sincos, 4), r(9, 0x3), src(RT::temp, 8, kXxxx),
          src(RT::constant, 0), src(RT::constant, 1)},
         {instruction(op::min, 3), r(9, 0xc), src(RT::temp, 8), c0},
         {instruction(op::max, 3), r(10), src(RT::temp, 9), src(RT::temp, 7)},
         {instruction(op::texkill, 1), dst(RT::temp, 10, 0x7)},
         {instruction(op::mov, 2), dst(RT::color_out, 0, 0xf, 1),
          src(RT::temp, 10)},
         {kEnd}});
}

// vs_1_1 with SM1 instruction tokens (no length) and relative addressing
// through a0.x without an extra token.
inline Tokens relative_vs11() {
    return join(
        {{vs_version(1, 1)},
         ctab("vs_1_1", {{"gTable", RegisterSet::float4, 2, 8}}),
         {instruction(op::dcl, 0), usage_token(0, 0), dst(RT::input, 0)},
         {instruction(op::def, 0), dst(RT::constant, 0), bits(3.0F), bits(0.0F),
          bits(0.0F), bits(1.0F)},
         {instruction(op::mov, 0), dst(RT::address_or_texture, 0, 0x1),
          src(RT::constant, 0, kXxxx)},
         {instruction(op::mov, 0), dst(RT::rast_out, 0),
          src(RT::constant, 2, kXyzw, 0, true)},
         {instruction(op::rcp, 0), dst(RT::attr_out, 0, 0x1),
          src(RT::input, 0)},
         {kEnd}});
}

// ps_1_1: parsed, then refused by the translator as a profile.
inline Tokens texture_ps11() {
    return {ps_version(1, 1),
            instruction(op::tex, 0),
            dst(RT::address_or_texture, 0),
            instruction(op::mov, 0),
            dst(RT::temp, 0),
            src(RT::address_or_texture, 0),
            kEnd};
}

// vs_3_0 and ps_3_0 pair linked by semantics, with vPos and texldl.
inline Tokens passthrough_vs30() {
    return join(
        {{vs_version(3, 0)},
         ctab("vs_3_0", {}),
         {instruction(op::dcl, 2), usage_token(0, 0), dst(RT::input, 0)},
         {instruction(op::dcl, 2), usage_token(0, 0), dst(RT::texcrd_out, 0)},
         {instruction(op::dcl, 2), usage_token(5, 0),
          dst(RT::texcrd_out, 1, 0x3)},
         {instruction(op::dcl, 2), sampler_token(2), dst(RT::sampler, 0)},
         {instruction(op::texldl, 3), dst(RT::temp, 0), src(RT::input, 0),
          src(RT::sampler, 0)},
         {instruction(op::mov, 2), dst(RT::texcrd_out, 0), src(RT::input, 0)},
         {instruction(op::mov, 2), dst(RT::texcrd_out, 1, 0x3),
          src(RT::temp, 0)},
         {kEnd}});
}

inline Tokens screen_ps30() {
    return join(
        {{ps_version(3, 0)},
         ctab("ps_3_0", {}),
         {instruction(op::dcl, 2), usage_token(5, 0), dst(RT::input, 0, 0x3)},
         {instruction(op::dcl, 2), 0x80000000U, dst(RT::misc, 0, 0x3)},
         {instruction(op::dcl, 2), sampler_token(2), dst(RT::sampler, 0)},
         {instruction(op::tex, 3), dst(RT::temp, 0), src(RT::input, 0),
          src(RT::sampler, 0)},
         {instruction(op::add, 3), dst(RT::temp, 0, 0x3), src(RT::temp, 0),
          src(RT::misc, 0)},
         {instruction(op::mov, 2), dst(RT::color_out, 0), src(RT::temp, 0)},
         {kEnd}});
}

// vs_3_0 with a rep loop: refused by opcode.
inline Tokens loop_vs30() {
    return join(
        {{vs_version(3, 0)},
         {instruction(op::dcl, 2), usage_token(0, 0), dst(RT::texcrd_out, 0)},
         {instruction(op::rep, 1), src(RT::const_int, 0)},
         {instruction(op::endrep, 0)},
         {kEnd}});
}

// vs_2_0 writing the point size: refused by register.
inline Tokens point_size_vs20() {
    return {vs_version(2, 0), instruction(op::mov, 2),
            dst(RT::rast_out, 2, 0x1), src(RT::constant, 0, kXxxx), kEnd};
}

// ps_2_x with a predicated mov: refused by opcode.
inline Tokens predicated_ps2x() {
    return {ps_version(2, 1),      instruction(op::mov, 3) | 0x10000000U,
            dst(RT::color_out, 0), src(RT::predicate, 0),
            src(RT::constant, 0),  kEnd};
}

} // namespace tdur::test::sm2
