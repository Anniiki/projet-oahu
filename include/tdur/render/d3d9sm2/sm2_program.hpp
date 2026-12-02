#pragma once

// Reader of Direct3D 9 shader bytecode (vs_1_1 to vs_3_0, ps_1_1 to ps_3_0).
//
// The token format is the public Direct3D 9 one (version, instruction,
// destination, source and comment tokens). This is new platform code written
// for the project, not a reconstructed game routine. The reader copies no
// program: it decodes a caller-provided stream, bounds every read and refuses
// truncated or inconsistent streams.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace tdur::render::d3d9sm2 {

enum class ShaderKind : std::uint8_t { vertex, pixel };

struct ShaderVersion {
    ShaderKind kind = ShaderKind::vertex;
    std::uint8_t major = 0;
    std::uint8_t minor = 0;

    // "vs_2_0", "ps_2_x", "ps_1_4"... (2_x for minor 1 of version 2).
    [[nodiscard]] std::string profile() const;
};

// D3D9 register types (five-bit type field of parameter tokens).
enum class RegisterType : std::uint8_t {
    temp = 0,
    input = 1,
    constant = 2,
    address_or_texture = 3, // a0 in VS, t# in PS
    rast_out = 4,           // oPos, oFog, oPts
    attr_out = 5,           // oD#
    texcrd_out = 6,         // oT# (VS < 3), o# (VS 3)
    const_int = 7,
    color_out = 8,
    depth_out = 9,
    sampler = 10,
    const2 = 11,
    const3 = 12,
    const4 = 13,
    const_bool = 14,
    loop = 15,
    temp_float16 = 16,
    misc = 17, // vPos, vFace
    label = 18,
    predicate = 19,
};

// Public D3D9 opcodes used by the reader and the translator.
namespace opcode {
inline constexpr std::uint16_t nop = 0;
inline constexpr std::uint16_t mov = 1;
inline constexpr std::uint16_t add = 2;
inline constexpr std::uint16_t sub = 3;
inline constexpr std::uint16_t mad = 4;
inline constexpr std::uint16_t mul = 5;
inline constexpr std::uint16_t rcp = 6;
inline constexpr std::uint16_t rsq = 7;
inline constexpr std::uint16_t dp3 = 8;
inline constexpr std::uint16_t dp4 = 9;
inline constexpr std::uint16_t min = 10;
inline constexpr std::uint16_t max = 11;
inline constexpr std::uint16_t slt = 12;
inline constexpr std::uint16_t sge = 13;
inline constexpr std::uint16_t exp = 14;
inline constexpr std::uint16_t log = 15;
inline constexpr std::uint16_t lit = 16;
inline constexpr std::uint16_t dst = 17;
inline constexpr std::uint16_t lrp = 18;
inline constexpr std::uint16_t frc = 19;
inline constexpr std::uint16_t m4x4 = 20;
inline constexpr std::uint16_t m4x3 = 21;
inline constexpr std::uint16_t m3x4 = 22;
inline constexpr std::uint16_t m3x3 = 23;
inline constexpr std::uint16_t m3x2 = 24;
inline constexpr std::uint16_t call = 25;
inline constexpr std::uint16_t callnz = 26;
inline constexpr std::uint16_t loop = 27;
inline constexpr std::uint16_t ret = 28;
inline constexpr std::uint16_t endloop = 29;
inline constexpr std::uint16_t label = 30;
inline constexpr std::uint16_t dcl = 31;
inline constexpr std::uint16_t pow = 32;
inline constexpr std::uint16_t crs = 33;
inline constexpr std::uint16_t sgn = 34;
inline constexpr std::uint16_t abs = 35;
inline constexpr std::uint16_t nrm = 36;
inline constexpr std::uint16_t sincos = 37;
inline constexpr std::uint16_t rep = 38;
inline constexpr std::uint16_t endrep = 39;
inline constexpr std::uint16_t if_ = 40;
inline constexpr std::uint16_t ifc = 41;
inline constexpr std::uint16_t else_ = 42;
inline constexpr std::uint16_t endif = 43;
inline constexpr std::uint16_t break_ = 44;
inline constexpr std::uint16_t breakc = 45;
inline constexpr std::uint16_t mova = 46;
inline constexpr std::uint16_t defb = 47;
inline constexpr std::uint16_t defi = 48;
inline constexpr std::uint16_t texcoord = 64;
inline constexpr std::uint16_t texkill = 65;
inline constexpr std::uint16_t tex = 66; // texld, texldp, texldb
inline constexpr std::uint16_t texbem = 67;
inline constexpr std::uint16_t texbeml = 68;
inline constexpr std::uint16_t texreg2ar = 69;
inline constexpr std::uint16_t texreg2gb = 70;
inline constexpr std::uint16_t texm3x2pad = 71;
inline constexpr std::uint16_t texm3x2tex = 72;
inline constexpr std::uint16_t texm3x3pad = 73;
inline constexpr std::uint16_t texm3x3tex = 74;
inline constexpr std::uint16_t texm3x3spec = 76;
inline constexpr std::uint16_t texm3x3vspec = 77;
inline constexpr std::uint16_t expp = 78;
inline constexpr std::uint16_t logp = 79;
inline constexpr std::uint16_t cnd = 80;
inline constexpr std::uint16_t def = 81;
inline constexpr std::uint16_t texreg2rgb = 82;
inline constexpr std::uint16_t texdp3tex = 83;
inline constexpr std::uint16_t texm3x2depth = 84;
inline constexpr std::uint16_t texdp3 = 85;
inline constexpr std::uint16_t texm3x3 = 86;
inline constexpr std::uint16_t texdepth = 87;
inline constexpr std::uint16_t cmp = 88;
inline constexpr std::uint16_t bem = 89;
inline constexpr std::uint16_t dp2add = 90;
inline constexpr std::uint16_t dsx = 91;
inline constexpr std::uint16_t dsy = 92;
inline constexpr std::uint16_t texldd = 93;
inline constexpr std::uint16_t setp = 94;
inline constexpr std::uint16_t texldl = 95;
inline constexpr std::uint16_t breakp = 96;
inline constexpr std::uint16_t phase = 0xfffd;
inline constexpr std::uint16_t comment = 0xfffe;
inline constexpr std::uint16_t end = 0xffff;
} // namespace opcode

// Public opcode name ("mad", "texld"...), or "op<number>" when unknown.
// `control` separates texld, texldp and texldb.
[[nodiscard]] std::string opcode_name(std::uint16_t code,
                                      std::uint8_t control = 0);

struct RelativeAddress {
    RegisterType type = RegisterType::address_or_texture;
    std::uint16_t number = 0;
    std::uint8_t component = 0; // 0 = x ... 3 = w
};

struct SourceOperand {
    RegisterType type = RegisterType::temp;
    std::uint16_t number = 0;
    std::uint8_t swizzle = 0xe4; // two bits per component, xyzw = 0xe4
    std::uint8_t modifier = 0;   // D3DSPSM_* >> 24
    std::optional<RelativeAddress> relative;
};

struct DestOperand {
    RegisterType type = RegisterType::temp;
    std::uint16_t number = 0;
    std::uint8_t write_mask = 0xf;    // bit 0 = x ... bit 3 = w
    std::uint8_t result_modifier = 0; // 1 saturate, 2 pp, 4 centroid
    std::uint8_t shift = 0;           // SM1 only, signed four bits
    bool relative = false;            // SM3 only
};

namespace result_modifier {
inline constexpr std::uint8_t saturate = 1;
inline constexpr std::uint8_t partial_precision = 2;
inline constexpr std::uint8_t centroid = 4;
} // namespace result_modifier

struct Declaration {
    std::uint8_t usage = 0; // D3DDECLUSAGE_*
    std::uint8_t usage_index = 0;
    std::uint8_t texture_type = 0; // 2 = 2D, 3 = cube, 4 = volume
};

struct Instruction {
    std::uint16_t code = 0;
    std::uint8_t control = 0; // bits 16 to 23 of the instruction token
    bool predicated = false;
    bool coissue = false;
    std::size_t token_offset = 0; // token position in the stream
    std::optional<DestOperand> dst;
    std::vector<SourceOperand> src;
    Declaration declaration;                // dcl only
    std::array<std::uint32_t, 4> literal{}; // def, defi, defb
};

// Register sets of the CTAB table (D3DXREGISTER_SET).
enum class RegisterSet : std::uint16_t {
    boolean = 0,
    int4 = 1,
    float4 = 2,
    sampler = 3,
};

struct ConstantEntry {
    std::string name;
    RegisterSet set = RegisterSet::float4;
    std::uint16_t index = 0;
    std::uint16_t count = 0;
};

struct ConstantTable {
    bool present = false;
    std::string creator;
    std::string target; // "vs_2_0", "ps_2_a"...
    std::uint32_t version = 0;
    std::vector<ConstantEntry> entries;
};

struct Program {
    ShaderVersion version;
    std::vector<Instruction> instructions;
    ConstantTable constants;
    std::size_t token_count = 0; // including the end token
};

enum class ParseErrorCode {
    empty,
    bad_version,
    truncated,
    bad_comment,
    bad_parameter,
    bad_constant_table,
    missing_end,
    unknown_sm1_opcode,
};

struct ParseError {
    ParseErrorCode code = ParseErrorCode::empty;
    std::size_t token_offset = 0;
    std::string detail;
};

// Recognizes a version token (vs_1_1 to vs_3_0, ps_1_1 to ps_3_0).
[[nodiscard]] std::optional<ShaderVersion> decode_version(std::uint32_t token);

// Decodes a complete program. Tokens after the end token are ignored;
// `token_count` gives the effective length.
[[nodiscard]] std::expected<Program, ParseError>
parse_program(std::span<const std::uint32_t> tokens);

} // namespace tdur::render::d3d9sm2
