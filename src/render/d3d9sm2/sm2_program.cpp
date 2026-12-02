// Reader of Direct3D 9 shader bytecode. New platform code written for the
// project from the public token format; not a reconstructed game routine.

#include "tdur/render/d3d9sm2/sm2_program.hpp"

#include <cstring>
#include <format>
#include <utility>

namespace tdur::render::d3d9sm2 {
namespace {

constexpr std::uint32_t kEndToken = 0x0000ffffU;
constexpr std::uint32_t kCtabFourcc = 0x42415443U; // "CTAB"
constexpr std::uint32_t kParameterBit = 0x80000000U;
constexpr std::uint32_t kRelativeBit = 0x00002000U;

std::unexpected<ParseError> fail(ParseErrorCode code, std::size_t offset,
                                 std::string detail) {
    return std::unexpected(ParseError{code, offset, std::move(detail)});
}

RegisterType register_type(std::uint32_t token) {
    const auto low = (token >> 28U) & 0x7U;
    const auto high = (token >> 8U) & 0x18U;
    return static_cast<RegisterType>(low | high);
}

struct Sm1Shape {
    bool has_dst = false;
    std::uint8_t sources = 0;
};

// Operand shapes of SM1 instructions, whose length field is reserved.
std::optional<Sm1Shape> sm1_shape(std::uint16_t code,
                                  const ShaderVersion& version) {
    const bool ps14 = version.kind == ShaderKind::pixel && version.major == 1 &&
                      version.minor >= 4;
    switch (code) {
    case opcode::nop:
    case opcode::phase:
        return Sm1Shape{false, 0};
    case opcode::mov:
    case opcode::rcp:
    case opcode::rsq:
    case opcode::exp:
    case opcode::log:
    case opcode::lit:
    case opcode::frc:
    case opcode::expp:
    case opcode::logp:
    case opcode::mova:
    case opcode::abs:
    case opcode::nrm:
        return Sm1Shape{true, 1};
    case opcode::add:
    case opcode::sub:
    case opcode::mul:
    case opcode::dp3:
    case opcode::dp4:
    case opcode::min:
    case opcode::max:
    case opcode::slt:
    case opcode::sge:
    case opcode::dst:
    case opcode::m4x4:
    case opcode::m4x3:
    case opcode::m3x4:
    case opcode::m3x3:
    case opcode::m3x2:
    case opcode::bem:
        return Sm1Shape{true, 2};
    case opcode::mad:
    case opcode::lrp:
    case opcode::cnd:
    case opcode::cmp:
        return Sm1Shape{true, 3};
    case opcode::texcoord:
    case opcode::tex:
        return Sm1Shape{true, static_cast<std::uint8_t>(ps14 ? 1 : 0)};
    case opcode::texkill:
    case opcode::texdepth:
        return Sm1Shape{true, 0};
    case opcode::texbem:
    case opcode::texbeml:
    case opcode::texreg2ar:
    case opcode::texreg2gb:
    case opcode::texreg2rgb:
    case opcode::texm3x2pad:
    case opcode::texm3x2tex:
    case opcode::texm3x3pad:
    case opcode::texm3x3tex:
    case opcode::texm3x3vspec:
    case opcode::texdp3tex:
    case opcode::texm3x2depth:
    case opcode::texdp3:
    case opcode::texm3x3:
        return Sm1Shape{true, 1};
    case opcode::texm3x3spec:
        return Sm1Shape{true, 2};
    default:
        return std::nullopt;
    }
}

bool has_destination(std::uint16_t code) {
    switch (code) {
    case opcode::nop:
    case opcode::call:
    case opcode::callnz:
    case opcode::loop:
    case opcode::ret:
    case opcode::endloop:
    case opcode::label:
    case opcode::rep:
    case opcode::endrep:
    case opcode::if_:
    case opcode::ifc:
    case opcode::else_:
    case opcode::endif:
    case opcode::break_:
    case opcode::breakc:
    case opcode::breakp:
    case opcode::phase:
        return false;
    default:
        return true;
    }
}

class Cursor {
  public:
    Cursor(std::span<const std::uint32_t> tokens, std::size_t begin,
           std::size_t end)
        : tokens_(tokens), position_(begin), end_(end) {}

    [[nodiscard]] bool done() const { return position_ >= end_; }
    [[nodiscard]] std::size_t position() const { return position_; }
    [[nodiscard]] std::size_t remaining() const { return end_ - position_; }

    std::expected<std::uint32_t, ParseError> next() {
        if (position_ >= end_) {
            return fail(ParseErrorCode::truncated, position_,
                        "operand past the instruction end");
        }
        return tokens_[position_++];
    }

  private:
    std::span<const std::uint32_t> tokens_;
    std::size_t position_;
    std::size_t end_;
};

std::expected<std::uint32_t, ParseError> parameter(Cursor& cursor) {
    const auto offset = cursor.position();
    auto token = cursor.next();
    if (!token) {
        return std::unexpected(token.error());
    }
    if ((*token & kParameterBit) == 0) {
        return fail(
            ParseErrorCode::bad_parameter, offset,
            std::format("parameter token 0x{:08x} without bit 31", *token));
    }
    return *token;
}

std::expected<DestOperand, ParseError> read_dest(Cursor& cursor,
                                                 const ShaderVersion& v) {
    auto token = parameter(cursor);
    if (!token) {
        return std::unexpected(token.error());
    }
    DestOperand dst;
    dst.type = register_type(*token);
    dst.number = static_cast<std::uint16_t>(*token & 0x7ffU);
    dst.write_mask = static_cast<std::uint8_t>((*token >> 16U) & 0xfU);
    dst.result_modifier = static_cast<std::uint8_t>((*token >> 20U) & 0xfU);
    dst.shift = static_cast<std::uint8_t>((*token >> 24U) & 0xfU);
    dst.relative = (*token & kRelativeBit) != 0;
    if (dst.relative && v.major >= 3) {
        auto rel = parameter(cursor);
        if (!rel) {
            return std::unexpected(rel.error());
        }
    }
    return dst;
}

std::expected<SourceOperand, ParseError> read_source(Cursor& cursor,
                                                     const ShaderVersion& v) {
    auto token = parameter(cursor);
    if (!token) {
        return std::unexpected(token.error());
    }
    SourceOperand src;
    src.type = register_type(*token);
    src.number = static_cast<std::uint16_t>(*token & 0x7ffU);
    src.swizzle = static_cast<std::uint8_t>((*token >> 16U) & 0xffU);
    src.modifier = static_cast<std::uint8_t>((*token >> 24U) & 0xfU);
    if ((*token & kRelativeBit) != 0) {
        RelativeAddress rel;
        if (v.major >= 2) {
            auto extra = parameter(cursor);
            if (!extra) {
                return std::unexpected(extra.error());
            }
            rel.type = register_type(*extra);
            rel.number = static_cast<std::uint16_t>(*extra & 0x7ffU);
            rel.component = static_cast<std::uint8_t>((*extra >> 16U) & 0x3U);
        }
        src.relative = rel;
    }
    return src;
}

std::string table_string(std::span<const std::byte> table,
                         std::uint32_t offset) {
    std::string text;
    for (std::size_t i = offset; i < table.size(); ++i) {
        const auto c = std::to_integer<char>(table[i]);
        if (c == '\0') {
            return text;
        }
        text.push_back(c);
    }
    return {};
}

std::uint32_t read_u32(std::span<const std::byte> bytes, std::size_t at) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        value |= std::to_integer<std::uint32_t>(bytes[at + i]) << (8U * i);
    }
    return value;
}

std::uint16_t read_u16(std::span<const std::byte> bytes, std::size_t at) {
    return static_cast<std::uint16_t>(
        std::to_integer<std::uint32_t>(bytes[at]) |
        (std::to_integer<std::uint32_t>(bytes[at + 1]) << 8U));
}

std::expected<ConstantTable, ParseError>
parse_constant_table(std::span<const std::uint32_t> body, std::size_t offset) {
    // body[0] is the fourcc; the table follows, offsets relative to it.
    const auto words = body.subspan(1);
    std::vector<std::byte> bytes(words.size() * 4);
    if (!bytes.empty()) {
        std::memcpy(bytes.data(), words.data(), bytes.size());
    }
    const std::span<const std::byte> table(bytes);
    if (table.size() < 28) {
        return fail(ParseErrorCode::bad_constant_table, offset,
                    "CTAB header shorter than 28 bytes");
    }
    ConstantTable ctab;
    ctab.present = true;
    const auto creator = read_u32(table, 4);
    ctab.version = read_u32(table, 8);
    const auto count = read_u32(table, 12);
    const auto info = read_u32(table, 16);
    const auto target = read_u32(table, 24);
    ctab.creator = table_string(table, creator);
    ctab.target = table_string(table, target);
    if (count > 4096 || info > table.size() ||
        static_cast<std::size_t>(count) * 20U > table.size() - info) {
        return fail(
            ParseErrorCode::bad_constant_table, offset,
            std::format("CTAB entries out of bounds ({} at {})", count, info));
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::size_t at = info + static_cast<std::size_t>(i) * 20U;
        ConstantEntry entry;
        entry.name = table_string(table, read_u32(table, at));
        const auto set = read_u16(table, at + 4);
        if (set > 3) {
            return fail(ParseErrorCode::bad_constant_table, offset,
                        std::format("CTAB register set {}", set));
        }
        entry.set = static_cast<RegisterSet>(set);
        entry.index = read_u16(table, at + 6);
        entry.count = read_u16(table, at + 8);
        ctab.entries.push_back(std::move(entry));
    }
    return ctab;
}

} // namespace

std::string ShaderVersion::profile() const {
    const char* prefix = kind == ShaderKind::vertex ? "vs" : "ps";
    if (major == 2 && minor == 1) {
        return std::format("{}_2_x", prefix);
    }
    return std::format("{}_{}_{}", prefix, major, minor);
}

std::string opcode_name(std::uint16_t code, std::uint8_t control) {
    static constexpr const char* kNames[] = {
        "nop",  "mov",     "add",    "sub",    "mad",    "mul",    "rcp",
        "rsq",  "dp3",     "dp4",    "min",    "max",    "slt",    "sge",
        "exp",  "log",     "lit",    "dst",    "lrp",    "frc",    "m4x4",
        "m4x3", "m3x4",    "m3x3",   "m3x2",   "call",   "callnz", "loop",
        "ret",  "endloop", "label",  "dcl",    "pow",    "crs",    "sgn",
        "abs",  "nrm",     "sincos", "rep",    "endrep", "if",     "ifc",
        "else", "endif",   "break",  "breakc", "mova",   "defb",   "defi"};
    static constexpr const char* kTexNames[] = {
        "texcoord",     "texkill",      "texld",      "texbem",
        "texbeml",      "texreg2ar",    "texreg2gb",  "texm3x2pad",
        "texm3x2tex",   "texm3x3pad",   "texm3x3tex", "reserved0",
        "texm3x3spec",  "texm3x3vspec", "expp",       "logp",
        "cnd",          "def",          "texreg2rgb", "texdp3tex",
        "texm3x2depth", "texdp3",       "texm3x3",    "texdepth",
        "cmp",          "bem",          "dp2add",     "dsx",
        "dsy",          "texldd",       "setp",       "texldl",
        "breakp"};
    if (code < std::size(kNames)) {
        return kNames[code];
    }
    if (code == opcode::tex) {
        if (control == 1) {
            return "texldp";
        }
        if (control == 2) {
            return "texldb";
        }
    }
    if (code >= opcode::texcoord &&
        code < opcode::texcoord + std::size(kTexNames)) {
        return kTexNames[code - opcode::texcoord];
    }
    if (code == opcode::phase) {
        return "phase";
    }
    return std::format("op{}", code);
}

std::optional<ShaderVersion> decode_version(std::uint32_t token) {
    ShaderVersion v;
    const auto kind = token >> 16U;
    if (kind == 0xfffeU) {
        v.kind = ShaderKind::vertex;
    } else if (kind == 0xffffU) {
        v.kind = ShaderKind::pixel;
    } else {
        return std::nullopt;
    }
    v.major = static_cast<std::uint8_t>((token >> 8U) & 0xffU);
    v.minor = static_cast<std::uint8_t>(token & 0xffU);
    const bool known =
        v.kind == ShaderKind::vertex
            ? ((v.major == 1 && v.minor == 1) ||
               (v.major == 2 && v.minor <= 1) || (v.major == 3 && v.minor == 0))
            : ((v.major == 1 && v.minor >= 1 && v.minor <= 4) ||
               (v.major == 2 && v.minor <= 1) ||
               (v.major == 3 && v.minor == 0));
    if (!known) {
        return std::nullopt;
    }
    return v;
}

std::expected<Program, ParseError>
parse_program(std::span<const std::uint32_t> tokens) {
    if (tokens.empty()) {
        return fail(ParseErrorCode::empty, 0, "empty token stream");
    }
    const auto version = decode_version(tokens[0]);
    if (!version) {
        return fail(ParseErrorCode::bad_version, 0,
                    std::format("version token 0x{:08x}", tokens[0]));
    }
    Program program;
    program.version = *version;
    const bool sm1 = version->major < 2;

    std::size_t p = 1;
    while (p < tokens.size()) {
        const auto token = tokens[p];
        if (token == kEndToken) {
            program.token_count = p + 1;
            return program;
        }
        const auto code = static_cast<std::uint16_t>(token & 0xffffU);
        if (code == opcode::comment) {
            const std::size_t length = (token >> 16U) & 0x7fffU;
            if ((token & kParameterBit) != 0 ||
                length > tokens.size() - p - 1) {
                return fail(ParseErrorCode::bad_comment, p,
                            std::format("comment of {} tokens", length));
            }
            const auto body = tokens.subspan(p + 1, length);
            if (!program.constants.present && length >= 1 &&
                body[0] == kCtabFourcc) {
                auto ctab = parse_constant_table(body, p);
                if (!ctab) {
                    return std::unexpected(ctab.error());
                }
                program.constants = std::move(*ctab);
            }
            p += 1 + length;
            continue;
        }
        if ((token & kParameterBit) != 0) {
            return fail(
                ParseErrorCode::bad_parameter, p,
                std::format("instruction token 0x{:08x} with bit 31", token));
        }

        Instruction ins;
        ins.code = code;
        ins.control = static_cast<std::uint8_t>((token >> 16U) & 0xffU);
        ins.predicated = (token & 0x10000000U) != 0;
        ins.coissue = (token & 0x40000000U) != 0;
        ins.token_offset = p;
        std::size_t length = (token >> 24U) & 0xfU;

        if (sm1 && length == 0 && code != opcode::dcl && code != opcode::def) {
            const auto shape = sm1_shape(code, *version);
            if (!shape) {
                return fail(ParseErrorCode::unknown_sm1_opcode, p,
                            std::format("SM1 opcode {}",
                                        opcode_name(code, ins.control)));
            }
            // Count tokens of the known shape, with no relative token in
            // SM1, so the generic reader below handles the operands.
            length = (shape->has_dst ? 1U : 0U) + shape->sources;
        } else if (sm1 && length == 0 && code == opcode::dcl) {
            length = 2;
        } else if (sm1 && length == 0 && code == opcode::def) {
            length = 5;
        }
        if (length > tokens.size() - p - 1) {
            return fail(ParseErrorCode::truncated, p,
                        std::format("{} needs {} tokens",
                                    opcode_name(code, ins.control), length));
        }
        Cursor cursor(tokens, p + 1, p + 1 + length);
        if (code == opcode::dcl) {
            auto d0 = parameter(cursor);
            if (!d0) {
                return std::unexpected(d0.error());
            }
            ins.declaration.usage = static_cast<std::uint8_t>(*d0 & 0x1fU);
            ins.declaration.usage_index =
                static_cast<std::uint8_t>((*d0 >> 16U) & 0xfU);
            ins.declaration.texture_type =
                static_cast<std::uint8_t>((*d0 >> 27U) & 0xfU);
            auto dst = read_dest(cursor, *version);
            if (!dst) {
                return std::unexpected(dst.error());
            }
            ins.dst = *dst;
        } else if (code == opcode::def || code == opcode::defi ||
                   code == opcode::defb) {
            auto dst = read_dest(cursor, *version);
            if (!dst) {
                return std::unexpected(dst.error());
            }
            ins.dst = *dst;
            const std::size_t literals = code == opcode::defb ? 1 : 4;
            for (std::size_t i = 0; i < literals; ++i) {
                auto value = cursor.next();
                if (!value) {
                    return std::unexpected(value.error());
                }
                ins.literal[i] = *value;
            }
        } else {
            if (has_destination(code) && !cursor.done()) {
                auto dst = read_dest(cursor, *version);
                if (!dst) {
                    return std::unexpected(dst.error());
                }
                ins.dst = *dst;
            }
            while (!cursor.done()) {
                auto src = read_source(cursor, *version);
                if (!src) {
                    return std::unexpected(src.error());
                }
                ins.src.push_back(std::move(*src));
            }
        }
        if (!cursor.done()) {
            return fail(ParseErrorCode::bad_parameter, cursor.position(),
                        std::format("{} leaves {} unread tokens",
                                    opcode_name(code, ins.control),
                                    cursor.remaining()));
        }
        program.instructions.push_back(std::move(ins));
        p += 1 + length;
    }
    return fail(ParseErrorCode::missing_end, tokens.size(),
                "no end token before the stream end");
}

} // namespace tdur::render::d3d9sm2
