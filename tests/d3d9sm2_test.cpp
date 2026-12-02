#include "fixtures/d3d9sm2_programs.hpp"
#include "tdur/render/d3d9sm2/sm2_hlsl.hpp"
#include "tdur/render/d3d9sm2/sm2_program.hpp"

#include <cstddef>
#include <iostream>
#include <string>
#include <string_view>

namespace {

namespace sm2 = tdur::render::d3d9sm2;
namespace fx = tdur::test::sm2;

std::size_t checks = 0;
std::size_t failures = 0;

void check(bool passed, std::string_view description) {
    ++checks;
    if (!passed) {
        ++failures;
        std::cerr << "FAIL: " << description << '\n';
    }
}

bool contains(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

sm2::Program parse(const fx::Tokens& tokens, std::string_view name) {
    auto program = sm2::parse_program(tokens);
    check(program.has_value(), std::string(name) + " parses");
    if (!program) {
        std::cerr << "  " << program.error().detail << '\n';
        return {};
    }
    check(program->token_count == tokens.size(),
          std::string(name) + " length up to the end token");
    return *program;
}

sm2::Translation translate(const sm2::Program& program, std::string_view name) {
    auto translation = sm2::translate_to_hlsl(program);
    check(translation.has_value(), std::string(name) + " translates");
    if (!translation) {
        std::cerr << "  " << translation.error().detail << '\n';
        return {};
    }
    return *translation;
}

void expect_refusal(const fx::Tokens& tokens, sm2::RefusalKind kind,
                    std::string_view detail, std::string_view name) {
    auto program = sm2::parse_program(tokens);
    check(program.has_value(), std::string(name) + " parses before refusal");
    if (!program) {
        return;
    }
    auto translation = sm2::translate_to_hlsl(*program);
    check(!translation.has_value(), std::string(name) + " is refused");
    if (translation) {
        return;
    }
    check(translation.error().kind == kind,
          std::string(name) + " refusal kind " +
              sm2::refusal_kind_name(translation.error().kind));
    check(contains(translation.error().detail, detail),
          std::string(name) + " refusal names " + std::string(detail) +
              " (got " + translation.error().detail + ")");
}

void test_versions_and_names() {
    check(sm2::decode_version(fx::vs_version(2, 0))->profile() == "vs_2_0",
          "vs_2_0 profile");
    check(sm2::decode_version(fx::ps_version(2, 1))->profile() == "ps_2_x",
          "ps_2_x profile");
    check(sm2::decode_version(fx::ps_version(1, 4))->profile() == "ps_1_4",
          "ps_1_4 profile");
    check(!sm2::decode_version(fx::vs_version(1, 0)).has_value(),
          "vs_1_0 is not a valid version");
    check(!sm2::decode_version(fx::ps_version(4, 0)).has_value(),
          "ps_4_0 is not a D3D9 version");
    check(!sm2::decode_version(0x12345678U).has_value(), "random token");
    check(sm2::opcode_name(sm2::opcode::tex, 0) == "texld", "texld name");
    check(sm2::opcode_name(sm2::opcode::tex, 1) == "texldp", "texldp name");
    check(sm2::opcode_name(sm2::opcode::tex, 2) == "texldb", "texldb name");
    check(sm2::opcode_name(sm2::opcode::dp2add) == "dp2add", "dp2add name");
    check(sm2::opcode_name(sm2::opcode::breakp) == "breakp", "breakp name");
    check(sm2::opcode_name(200) == "op200", "unknown opcode name");
}

void test_vertex_transform() {
    const auto tokens = fx::vertex_transform_vs20();
    const auto program = parse(tokens, "vs_2_0 transform");
    check(program.version.kind == sm2::ShaderKind::vertex &&
              program.version.major == 2 && program.version.minor == 0,
          "vs_2_0 version fields");
    check(program.constants.present, "CTAB found");
    check(program.constants.target == "vs_2_0", "CTAB target");
    check(program.constants.creator == "synthetic test fixture",
          "CTAB creator");
    check(program.constants.entries.size() == 2, "two CTAB entries");
    if (program.constants.entries.size() == 2) {
        const auto& e = program.constants.entries[0];
        check(e.name == "gWorldViewProj" && e.index == 0 && e.count == 4 &&
                  e.set == sm2::RegisterSet::float4,
              "first CTAB entry");
    }
    check(program.instructions.size() == 7, "seven instructions");
    if (program.instructions.size() == 7) {
        const auto& dcl = program.instructions[1];
        check(dcl.code == sm2::opcode::dcl && dcl.declaration.usage == 5 &&
                  dcl.dst && dcl.dst->number == 1,
              "dcl_texcoord0 v1");
        const auto& def = program.instructions[2];
        check(def.literal[1] == fx::bits(1.0F), "def literal kept bit-exact");
        const auto& mul = program.instructions[4];
        check(mul.src.size() == 2 && mul.src[1].swizzle == fx::kYyyy,
              "replicate swizzle decoded");
    }

    const auto t = translate(program, "vs_2_0 transform");
    check(t.target == "vs_6_0", "vertex target");
    check(t.constants_used == 5, "c0 to c4 uploaded, def c10 is local");
    check(t.constants_read.size() == 5, "five direct constant reads");
    check(t.constants_outside_table.empty(), "every read is in the CTAB");
    check(t.writes_fog, "oFog written");
    check(!t.relative_constants, "no relative reads");
    check(contains(t.hlsl, "float4 c[5];"), "cbuffer sized from reads");
    check(contains(t.hlsl, "register(b0)"), "vertex constants in b0");
    check(contains(t.hlsl, "float4 v0 : POSITION0;"), "position input");
    check(contains(t.hlsl, "float4 v1 : TEXCOORD0;"), "texcoord input");
    check(contains(t.hlsl, "static const float4 k10 = asfloat(uint4("
                           "0x3f000000u, 0x3f800000u, 0x00000000u, "
                           "0xc0000000u));"),
          "def emitted bit-exact");
    check(contains(t.hlsl, "dot(i.v0, c[3])"), "m4x4 fourth row");
    check(contains(t.hlsl, "o_d0 = (c[4] * k10.yyyy);"), "mul with def");
    check(contains(t.hlsl, "o_t0.xy = (i.v1).xy;"), "masked texcoord write");
    check(contains(t.hlsl, "o.d0 = saturate(o_d0);"),
          "SM2 vertex colours saturated");
    check(contains(t.hlsl, "SV_ClipDistance0"), "clip distances");
    check(contains(t.hlsl, "#define D3D9_CLIP_PLANES 0"),
          "clip planes off by default");
    check(t.hlsl.find("#if D3D9_CLIP_PLANES") < t.hlsl.find("SV_ClipDistance0"),
          "clip distances only in the clip-plane variant");
    check(!contains(t.hlsl, "D3D9_ALPHA_TEST"), "no alpha test in a VS");
    check(contains(t.hlsl, "d3d9_half_pixel.xy * o_pos.w"),
          "half-pixel offset after clipping");
    check(t.hlsl.find("o.clip0") < t.hlsl.find("d3d9_half_pixel.xy *"),
          "clip planes see the unshifted position");
}

void test_skinning() {
    const auto program = parse(fx::skinned_vs20(), "skinned vs_2_0");
    const auto t = translate(program, "skinned vs_2_0");
    check(t.relative_constants, "relative reads flagged");
    check(t.constants_used == 50, "array end of the CTAB entry bounds c");
    check(contains(t.hlsl, "float4 c[50];"), "cbuffer covers the array");
    check(contains(t.hlsl, "d3d9_c(a0.x + 20)"), "relative read text");
    check(contains(t.hlsl, "index < 50"), "relative read bounded");
    check(contains(t.hlsl, "a0.x = (int4(floor(i.v1.xxxx + 0.5))).x;"),
          "mova rounds to nearest");
}

void test_textured_pixel() {
    const auto program = parse(fx::textured_ps20(), "ps_2_0 textured");
    const auto t = translate(program, "ps_2_0 textured");
    check(t.target == "ps_6_0", "pixel target");
    check(t.sampler_mask == 1 && t.sampler_types[0] == 2, "one 2D sampler");
    check(t.constants_used == 1, "c0 only");
    check(contains(t.hlsl, "register(b1)"), "pixel constants in b1");
    check(contains(t.hlsl, "r0 = d3d9_tex0(i.t0);"), "texld");
    check(contains(t.hlsl, "r0.xyz = (saturate((r0 * i.d0))).xyz;"),
          "saturate and mask");
    check(contains(t.hlsl, "SampleCmpLevelZero"), "shadow variant present");
    check(contains(t.hlsl, "#define D3D9_SHADOW_SAMPLERS 0"),
          "shadow variant off by default");
    check(contains(t.hlsl, "d3d9_alpha_pass(o_c0.a)"), "alpha test");
    check(contains(t.hlsl, "#define D3D9_ALPHA_TEST 0"),
          "alpha test off by default");
    check(t.hlsl.find("#if D3D9_ALPHA_TEST") < t.hlsl.find("discard;") &&
              t.hlsl.find("discard;") != std::string::npos,
          "the only discard of a program without texkill is in the variant");
    check(!contains(t.hlsl, "D3D9_CLIP_PLANES"), "no clip planes in a PS");
    check(contains(t.hlsl, "d3d9_fog_factor(i.fog, i.pos.z)"), "fog");
    check(contains(t.hlsl, "float4 t7 : TEXCOORD7;"),
          "fixed SM2 interface for any vertex program");
}

void test_arithmetic() {
    const auto program = parse(fx::arithmetic_ps2x(), "ps_2_x arithmetic");
    check(program.constants.target == "ps_2_b", "ps_2_b CTAB target");
    const auto t = translate(program, "ps_2_x arithmetic");
    check(t.uses_texkill, "texkill");
    check(t.sampler_types[1] == 3, "cube sampler");
    check(contains(t.hlsl, "TextureCube<float4> d3d9_t1"), "cube texture");
    check(contains(t.hlsl, "r0 = d3d9_tex0_bias(i.t0);"), "texldb");
    check(contains(t.hlsl, "r1 = d3d9_tex0(d3d9_project(i.t0));"), "texldp");
    check(contains(t.hlsl, "r2 = (d3d9_tex1(i.t0)).wzyx;"),
          "sampler swizzle on the result");
    check(contains(t.hlsl, "r3 = ((r0 - 0.5) + (2.0 * r1 - 1.0));"),
          "bias and sign modifiers");
    check(contains(t.hlsl, "r3 = ((1.0 - r3) - (2.0 * r2));"),
          "complement and x2 modifiers");
    check(contains(t.hlsl, "r3 = ((-r3) * c[0] + abs(r3));"),
          "negate and abs modifiers");
    check(contains(t.hlsl,
                   "r4 = ((-abs(r3)) >= 0.0 ? (0.5 - r0) : (1.0 - 2.0 * r1));"),
          "cmp, absneg, biasneg, signneg");
    check(contains(t.hlsl, "r4 = lerp((-2.0 * r4), i.t0, c[1].wwww);"),
          "lrp and x2neg");
    check(contains(t.hlsl, "(dot((i.t0).xy, (c[0]).xy) + (k5.zzzz).x)"),
          "dp2add");
    check(contains(t.hlsl, "d3d9_nrm(r4)"), "nrm");
    check(contains(t.hlsl, "pow(abs((r5.xxxx).x), (k5.wwww).x)"),
          "pow on the absolute base");
    check(contains(t.hlsl, "(1.0 / (r6.wwww).x)"), "rcp");
    check(contains(t.hlsl, "rsqrt(abs((r6.xxxx).x))"), "rsq absolute");
    check(contains(t.hlsl, "log2(abs((r6.zzzz).x))"), "log absolute");
    check(contains(t.hlsl, "float4(cos((r8.xxxx).x), sin((r8.xxxx).x)"),
          "sincos");
    check(contains(t.hlsl, "if (any((r10).xyz < 0.0))"), "texkill mask");
    check(contains(t.hlsl, "o_c0 = saturate(r10);"), "saturated output");
}

void test_vs11() {
    const auto tokens = fx::relative_vs11();
    const auto program = parse(tokens, "vs_1_1 relative");
    check(program.instructions.size() == 5, "SM1 lengths from opcode shapes");
    if (program.instructions.size() == 5) {
        const auto& mov = program.instructions[3];
        check(mov.src.size() == 1 && mov.src[0].relative.has_value(),
              "SM1 relative read without extra token");
    }
    const auto t = translate(program, "vs_1_1 relative");
    check(contains(t.hlsl, "a0.x = (int4(floor(k0.xxxx))).x;"),
          "vs_1_1 mov to a0 floors");
    check(contains(t.hlsl, "o_pos = d3d9_c(a0.x + 2);"), "relative c2");
    check(t.constants_used == 10, "CTAB array end bounds c");
    check(contains(t.hlsl, "(1.0 / (i.v0).w)"), "SM1 scalar reads w");
}

void test_sm3() {
    const auto vs =
        translate(parse(fx::passthrough_vs30(), "vs_3_0"), "vs_3_0");
    check(contains(vs.hlsl, "float4 o0 : SV_Position;"), "vs_3_0 position");
    check(contains(vs.hlsl, "float4 o1 : TEXCOORD0;"), "vs_3_0 texcoord");
    check(contains(vs.hlsl, "d3d9_tex0_level(i.v0)"), "texldl");
    check(contains(vs.hlsl, "o.o0.xy += d3d9_half_pixel.xy * o_o0.w;"),
          "half pixel on the declared position");
    const auto ps = translate(parse(fx::screen_ps30(), "ps_3_0"), "ps_3_0");
    check(contains(ps.hlsl, "float4 v0 : TEXCOORD0;"), "ps_3_0 input");
    check(contains(ps.hlsl, "float4(i.pos.xy - 0.5, 0.0, 0.0)"),
          "vPos at D3D9 pixel corners");
    check(!contains(ps.hlsl, "d3d9_fog_factor"), "no fixed fog in ps_3_0");
}

void test_refusals() {
    expect_refusal(fx::texture_ps11(), sm2::RefusalKind::profile, "ps_1_1",
                   "ps_1_1");
    expect_refusal(fx::loop_vs30(), sm2::RefusalKind::opcode, "opcode rep",
                   "rep loop");
    expect_refusal(fx::point_size_vs20(), sm2::RefusalKind::register_, "oPts",
                   "point size");
    expect_refusal(fx::predicated_ps2x(), sm2::RefusalKind::opcode,
                   "predicated mov", "predication");

    // Undeclared input register.
    expect_refusal(
        {fx::vs_version(2, 0), fx::instruction(sm2::opcode::mov, 2),
         fx::dst(fx::RT::rast_out, 0), fx::src(fx::RT::input, 3), fx::kEnd},
        sm2::RefusalKind::register_, "undeclared input v3", "undeclared input");
    // ps_1_4 dz modifier inside a ps_2_0 stream is refused by name.
    expect_refusal({fx::ps_version(2, 0), fx::instruction(sm2::opcode::mov, 2),
                    fx::dst(fx::RT::color_out, 0),
                    fx::src(fx::RT::constant, 0, fx::kXyzw, 9), fx::kEnd},
                   sm2::RefusalKind::modifier, "source modifier dz",
                   "dz modifier");
    // Undeclared sampler.
    expect_refusal({fx::ps_version(2, 0), fx::instruction(sm2::opcode::tex, 3),
                    fx::dst(fx::RT::temp, 0), fx::src(fx::RT::temp, 0),
                    fx::src(fx::RT::sampler, 2), fx::kEnd},
                   sm2::RefusalKind::register_, "undeclared sampler s2",
                   "undeclared sampler");
}

void test_parse_errors() {
    auto tokens = fx::vertex_transform_vs20();
    tokens.pop_back();
    auto missing = sm2::parse_program(tokens);
    check(!missing && missing.error().code == sm2::ParseErrorCode::missing_end,
          "missing end token refused");

    const fx::Tokens truncated = {fx::vs_version(2, 0),
                                  fx::instruction(sm2::opcode::mad, 4),
                                  fx::dst(fx::RT::temp, 0)};
    auto t = sm2::parse_program(truncated);
    check(!t && t.error().code == sm2::ParseErrorCode::truncated,
          "length past the stream refused");

    const fx::Tokens long_comment = {fx::vs_version(2, 0), 0x0100fffeU, 0,
                                     fx::kEnd};
    auto c = sm2::parse_program(long_comment);
    check(!c && c.error().code == sm2::ParseErrorCode::bad_comment,
          "comment past the stream refused");

    const fx::Tokens bad_param = {fx::vs_version(2, 0),
                                  fx::instruction(sm2::opcode::mov, 2),
                                  0x00000000U, 0x00000000U, fx::kEnd};
    auto b = sm2::parse_program(bad_param);
    check(!b && b.error().code == sm2::ParseErrorCode::bad_parameter,
          "parameter without bit 31 refused");

    const fx::Tokens bad_ctab = {
        fx::vs_version(2, 0), 0x0003fffeU, 0x42415443U, 28, 0, fx::kEnd};
    auto bc = sm2::parse_program(bad_ctab);
    check(!bc && bc.error().code == sm2::ParseErrorCode::bad_constant_table,
          "short CTAB refused");

    const fx::Tokens unknown_sm1 = {
        fx::vs_version(1, 1), fx::instruction(sm2::opcode::if_, 0), fx::kEnd};
    auto u = sm2::parse_program(unknown_sm1);
    check(!u && u.error().code == sm2::ParseErrorCode::unknown_sm1_opcode,
          "unknown SM1 opcode refused");

    check(!sm2::parse_program({}).has_value(), "empty stream refused");
    const fx::Tokens bad_version = {0x00000200U, fx::kEnd};
    auto v = sm2::parse_program(bad_version);
    check(!v && v.error().code == sm2::ParseErrorCode::bad_version,
          "bad version refused");

    const fx::Tokens trailing = {fx::vs_version(2, 0), fx::kEnd, 0xdeadbeefU};
    auto tr = sm2::parse_program(trailing);
    check(tr && tr->token_count == 2, "tokens after the end are ignored");
}

} // namespace

int main() {
    test_versions_and_names();
    test_vertex_transform();
    test_skinning();
    test_textured_pixel();
    test_arithmetic();
    test_vs11();
    test_sm3();
    test_refusals();
    test_parse_errors();
    std::cout << checks - failures << '/' << checks << " checks passed\n";
    return failures == 0 ? 0 : 1;
}
