// Translator of decoded Direct3D 9 programs to HLSL. New platform code
// written for the project from the public D3D9 instruction semantics; not a
// reconstructed game routine. Every unsupported form is refused by name.

#include "tdur/render/d3d9sm2/sm2_hlsl.hpp"

#include <algorithm>
#include <bitset>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <utility>

namespace tdur::render::d3d9sm2 {
namespace {

constexpr const char* kComponents = "xyzw";

constexpr const char* kUsageNames[] = {
    "POSITION", "BLENDWEIGHT", "BLENDINDICES", "NORMAL",     "PSIZE",
    "TEXCOORD", "TANGENT",     "BINORMAL",     "TESSFACTOR", "POSITIONT",
    "COLOR",    "FOG",         "DEPTH",        "SAMPLE"};

std::unexpected<Refusal> refuse(RefusalKind kind, std::size_t offset,
                                std::string detail) {
    return std::unexpected(Refusal{kind, std::move(detail), offset});
}

std::string swizzle_suffix(std::uint8_t swizzle) {
    if (swizzle == 0xe4) {
        return {};
    }
    std::string text = ".";
    for (unsigned int i = 0; i < 4; ++i) {
        text.push_back(kComponents[(swizzle >> (2U * i)) & 3U]);
    }
    return text;
}

std::string mask_text(std::uint8_t mask) {
    std::string text;
    for (unsigned int i = 0; i < 4; ++i) {
        if ((mask & (1U << i)) != 0) {
            text.push_back(kComponents[i]);
        }
    }
    return text;
}

std::string register_label(RegisterType type, std::uint16_t number,
                           bool vertex) {
    switch (type) {
    case RegisterType::temp:
        return std::format("r{}", number);
    case RegisterType::input:
        return std::format("v{}", number);
    case RegisterType::constant:
        return std::format("c{}", number);
    case RegisterType::address_or_texture:
        return vertex ? std::format("a{}", number) : std::format("t{}", number);
    case RegisterType::rast_out:
        return number == 0   ? std::string("oPos")
               : number == 1 ? std::string("oFog")
                             : std::string("oPts");
    case RegisterType::attr_out:
        return std::format("oD{}", number);
    case RegisterType::texcrd_out:
        return std::format("oT{}", number);
    case RegisterType::const_int:
        return std::format("i{}", number);
    case RegisterType::color_out:
        return std::format("oC{}", number);
    case RegisterType::depth_out:
        return "oDepth";
    case RegisterType::sampler:
        return std::format("s{}", number);
    case RegisterType::const_bool:
        return std::format("b{}", number);
    case RegisterType::loop:
        return "aL";
    case RegisterType::misc:
        return number == 0 ? std::string("vPos") : std::string("vFace");
    case RegisterType::predicate:
        return std::format("p{}", number);
    default:
        return std::format("type{}:{}", static_cast<int>(type), number);
    }
}

struct SamplerUse {
    bool plain = false;
    bool bias = false;
    bool grad = false;
    bool level = false;
};

struct InputSlot {
    std::uint8_t usage = 0;
    std::uint8_t index = 0;
    bool centroid = false;
};

class Translator {
  public:
    explicit Translator(const Program& program)
        : program_(program),
          vertex_(program.version.kind == ShaderKind::vertex),
          major_(program.version.major) {
        if (vertex_) {
            constant_limit_ = 256;
        } else {
            constant_limit_ = major_ >= 3 ? 224 : 32;
        }
    }

    std::expected<Translation, Refusal> run();

  private:
    std::optional<Refusal> collect_declarations();
    std::optional<Refusal> emit_instruction(const Instruction& ins);
    std::expected<std::string, Refusal> source(const SourceOperand& src,
                                               std::size_t offset, int row = 0);
    std::expected<std::string, Refusal> base(const SourceOperand& src,
                                             std::size_t offset, int row);
    std::expected<std::string, Refusal> dest(const DestOperand& dst,
                                             std::size_t offset);
    std::string scalar(const SourceOperand& src, const std::string& text) const;
    std::expected<std::string, Refusal> sample(const Instruction& ins);
    std::string assemble();
    std::string sampler_functions() const;

    const Program& program_;
    bool vertex_;
    std::uint8_t major_;
    std::uint32_t constant_limit_ = 256;

    std::map<std::uint16_t, std::array<std::uint32_t, 4>> defs_;
    std::set<std::uint16_t> reads_;
    std::uint32_t relative_bound_ = 0;
    bool relative_ = false;
    int temp_max_ = -1;
    bool uses_address_ = false;

    std::map<std::uint16_t, InputSlot> inputs_;  // v# of VS, v# of PS 3
    std::map<std::uint16_t, InputSlot> outputs_; // o# of VS 3
    std::bitset<2> ps_colors_centroid_;
    std::bitset<8> ps_texcoords_centroid_;
    bool uses_vpos_ = false;
    bool uses_vface_ = false;
    std::array<std::uint8_t, 16> sampler_types_{};
    std::array<SamplerUse, 16> sampler_uses_{};

    std::bitset<2> written_colors_;
    std::bitset<8> written_texcoords_;
    std::bitset<4> written_targets_;
    bool writes_fog_ = false;
    bool writes_depth_ = false;
    bool writes_position_ = false;
    bool uses_texkill_ = false;
    bool uses_lit_ = false;
    bool uses_nrm_ = false;
    bool uses_project_ = false;

    std::string body_;
};

std::optional<Refusal> Translator::collect_declarations() {
    for (const auto& ins : program_.instructions) {
        if (ins.code == opcode::def) {
            if (!ins.dst || ins.dst->type != RegisterType::constant ||
                ins.dst->number >= constant_limit_) {
                return Refusal{RefusalKind::declaration, "def target",
                               ins.token_offset};
            }
            defs_[ins.dst->number] = ins.literal;
            continue;
        }
        if (ins.code != opcode::dcl || !ins.dst) {
            continue;
        }
        const auto& d = *ins.dst;
        const auto& decl = ins.declaration;
        const bool centroid =
            (d.result_modifier & result_modifier::centroid) != 0;
        if (d.type == RegisterType::sampler) {
            if (d.number >= 16 || decl.texture_type < 2 ||
                decl.texture_type > 4) {
                return Refusal{RefusalKind::declaration,
                               std::format("dcl sampler s{} type {}", d.number,
                                           decl.texture_type),
                               ins.token_offset};
            }
            sampler_types_[d.number] = decl.texture_type;
            continue;
        }
        if (vertex_ && d.type == RegisterType::input && d.number < 16) {
            if (decl.usage >= std::size(kUsageNames)) {
                return Refusal{RefusalKind::declaration,
                               std::format("dcl usage {}", decl.usage),
                               ins.token_offset};
            }
            inputs_[d.number] = {decl.usage, decl.usage_index, false};
            continue;
        }
        if (vertex_ && major_ >= 3 && d.type == RegisterType::texcrd_out &&
            d.number < 12) {
            if (decl.usage >= std::size(kUsageNames)) {
                return Refusal{RefusalKind::declaration,
                               std::format("dcl usage {}", decl.usage),
                               ins.token_offset};
            }
            outputs_[d.number] = {decl.usage, decl.usage_index, false};
            continue;
        }
        if (!vertex_ && major_ < 3 && d.type == RegisterType::input &&
            d.number < 2) {
            ps_colors_centroid_[d.number] = centroid;
            continue;
        }
        if (!vertex_ && major_ < 3 &&
            d.type == RegisterType::address_or_texture && d.number < 8) {
            ps_texcoords_centroid_[d.number] = centroid;
            continue;
        }
        if (!vertex_ && major_ >= 3 && d.type == RegisterType::input &&
            d.number < 10) {
            if (decl.usage >= std::size(kUsageNames)) {
                return Refusal{RefusalKind::declaration,
                               std::format("dcl usage {}", decl.usage),
                               ins.token_offset};
            }
            inputs_[d.number] = {decl.usage, decl.usage_index, centroid};
            continue;
        }
        if (!vertex_ && major_ >= 3 && d.type == RegisterType::misc &&
            d.number < 2) {
            continue;
        }
        return Refusal{
            RefusalKind::declaration,
            std::format("dcl {}", register_label(d.type, d.number, vertex_)),
            ins.token_offset};
    }
    return std::nullopt;
}

std::expected<std::string, Refusal>
Translator::base(const SourceOperand& src, std::size_t offset, int row) {
    const auto number = static_cast<std::uint32_t>(src.number) +
                        static_cast<std::uint32_t>(row);
    const auto label = register_label(src.type, src.number, vertex_);
    if (src.relative && src.type != RegisterType::constant) {
        return refuse(RefusalKind::addressing, offset,
                      std::format("relative {}", label));
    }
    switch (src.type) {
    case RegisterType::temp:
        if (number >= 32) {
            return refuse(RefusalKind::register_, offset, label);
        }
        temp_max_ = std::max(temp_max_, static_cast<int>(number));
        return std::format("r{}", number);
    case RegisterType::input:
        if (vertex_) {
            if (!inputs_.contains(static_cast<std::uint16_t>(number))) {
                return refuse(RefusalKind::register_, offset,
                              std::format("undeclared input v{}", number));
            }
            return std::format("i.v{}", number);
        }
        if (major_ >= 3) {
            if (!inputs_.contains(static_cast<std::uint16_t>(number))) {
                return refuse(RefusalKind::register_, offset,
                              std::format("undeclared input v{}", number));
            }
            return std::format("i.v{}", number);
        }
        if (number >= 2) {
            return refuse(RefusalKind::register_, offset, label);
        }
        return std::format("i.d{}", number);
    case RegisterType::constant: {
        if (number >= constant_limit_) {
            return refuse(RefusalKind::register_, offset,
                          std::format("c{}", number));
        }
        if (src.relative) {
            const auto& rel = *src.relative;
            if (!vertex_ || rel.type != RegisterType::address_or_texture ||
                rel.number != 0) {
                return refuse(
                    RefusalKind::addressing, offset,
                    std::format("c[{} + {}]",
                                register_label(rel.type, rel.number, vertex_),
                                number));
            }
            relative_ = true;
            uses_address_ = true;
            std::uint32_t bound = constant_limit_;
            for (const auto& e : program_.constants.entries) {
                if (e.set == RegisterSet::float4 && e.index <= number &&
                    number < static_cast<std::uint32_t>(e.index) + e.count) {
                    bound = static_cast<std::uint32_t>(e.index) + e.count;
                    break;
                }
            }
            bound = std::min(bound, constant_limit_);
            for (const auto& [index, value] : defs_) {
                if (index >= number && index < bound) {
                    return refuse(
                        RefusalKind::addressing, offset,
                        std::format("relative read over def c{}", index));
                }
            }
            relative_bound_ = std::max(relative_bound_, bound);
            return std::format("d3d9_c(a0.{} + {})",
                               kComponents[rel.component & 3U], number);
        }
        if (defs_.contains(static_cast<std::uint16_t>(number))) {
            return std::format("k{}", number);
        }
        reads_.insert(static_cast<std::uint16_t>(number));
        return std::format("c[{}]", number);
    }
    case RegisterType::address_or_texture:
        if (vertex_) {
            if (number != 0) {
                return refuse(RefusalKind::register_, offset, label);
            }
            uses_address_ = true;
            return std::string("float4(a0)");
        }
        if (major_ >= 3 || number >= 8) {
            return refuse(RefusalKind::register_, offset, label);
        }
        return std::format("i.t{}", number);
    case RegisterType::misc:
        if (vertex_ || major_ < 3) {
            return refuse(RefusalKind::register_, offset, label);
        }
        if (number == 0) {
            uses_vpos_ = true;
            return std::string("float4(i.pos.xy - 0.5, 0.0, 0.0)");
        }
        if (number == 1) {
            uses_vface_ = true;
            return std::string("(d3d9_front ? 1.0 : -1.0).xxxx");
        }
        return refuse(RefusalKind::register_, offset, label);
    default:
        return refuse(RefusalKind::register_, offset,
                      std::format("source {}", label));
    }
}

std::expected<std::string, Refusal>
Translator::source(const SourceOperand& src, std::size_t offset, int row) {
    auto b = base(src, offset, row);
    if (!b) {
        return b;
    }
    const auto x = *b + swizzle_suffix(src.swizzle);
    switch (src.modifier) {
    case 0:
        return x;
    case 1:
        return std::format("(-{})", x);
    case 2:
        return std::format("({} - 0.5)", x);
    case 3:
        return std::format("(0.5 - {})", x);
    case 4:
        return std::format("(2.0 * {} - 1.0)", x);
    case 5:
        return std::format("(1.0 - 2.0 * {})", x);
    case 6:
        return std::format("(1.0 - {})", x);
    case 7:
        return std::format("(2.0 * {})", x);
    case 8:
        return std::format("(-2.0 * {})", x);
    case 11:
        return std::format("abs({})", x);
    case 12:
        return std::format("(-abs({}))", x);
    default: {
        static constexpr const char* kNames[] = {
            "",   "neg",   "bias", "biasneg", "sign", "signneg", "comp",
            "x2", "x2neg", "dz",   "dw",      "abs",  "absneg",  "not"};
        const auto name = src.modifier < std::size(kNames)
                              ? std::string(kNames[src.modifier])
                              : std::format("{}", src.modifier);
        return refuse(RefusalKind::modifier, offset,
                      std::format("source modifier {}", name));
    }
    }
}

std::string Translator::scalar(const SourceOperand& src,
                               const std::string& text) const {
    // SM1 scalar operations without swizzle read w; later models always
    // carry a replicate swizzle, so the first component is the operand.
    if (major_ < 2 && src.swizzle == 0xe4) {
        return std::format("({}).w", text);
    }
    return std::format("({}).x", text);
}

std::expected<std::string, Refusal> Translator::dest(const DestOperand& dst,
                                                     std::size_t offset) {
    const auto label = register_label(dst.type, dst.number, vertex_);
    if (dst.relative) {
        return refuse(RefusalKind::addressing, offset,
                      std::format("relative destination {}", label));
    }
    if (dst.shift != 0) {
        return refuse(RefusalKind::modifier, offset,
                      std::format("shift {} on {}", dst.shift, label));
    }
    if ((dst.result_modifier & ~(result_modifier::saturate |
                                 result_modifier::partial_precision)) != 0) {
        return refuse(RefusalKind::modifier, offset,
                      std::format("result modifier {} on {}",
                                  dst.result_modifier, label));
    }
    switch (dst.type) {
    case RegisterType::temp:
        if (dst.number >= 32) {
            break;
        }
        temp_max_ = std::max(temp_max_, static_cast<int>(dst.number));
        return std::format("r{}", dst.number);
    case RegisterType::rast_out:
        if (!vertex_ || major_ >= 3) {
            break;
        }
        if (dst.number == 0) {
            writes_position_ = true;
            return std::string("o_pos");
        }
        if (dst.number == 1) {
            writes_fog_ = true;
            return std::string("o_fog");
        }
        return refuse(RefusalKind::register_, offset,
                      "oPts (point size has no D3D12 equivalent)");
    case RegisterType::attr_out:
        if (!vertex_ || major_ >= 3 || dst.number >= 2) {
            break;
        }
        written_colors_[dst.number] = true;
        return std::format("o_d{}", dst.number);
    case RegisterType::texcrd_out:
        if (!vertex_) {
            break;
        }
        if (major_ >= 3) {
            if (!outputs_.contains(dst.number)) {
                return refuse(RefusalKind::register_, offset,
                              std::format("undeclared output o{}", dst.number));
            }
            return std::format("o_o{}", dst.number);
        }
        if (dst.number >= 8) {
            break;
        }
        written_texcoords_[dst.number] = true;
        return std::format("o_t{}", dst.number);
    case RegisterType::color_out:
        if (vertex_ || dst.number >= 4) {
            break;
        }
        written_targets_[dst.number] = true;
        return std::format("o_c{}", dst.number);
    case RegisterType::depth_out:
        if (vertex_) {
            break;
        }
        writes_depth_ = true;
        return std::string("o_depth");
    case RegisterType::address_or_texture:
        if (vertex_ && dst.number == 0) {
            uses_address_ = true;
            return std::string("a0");
        }
        break;
    default:
        break;
    }
    return refuse(RefusalKind::register_, offset,
                  std::format("destination {}", label));
}

std::expected<std::string, Refusal> Translator::sample(const Instruction& ins) {
    const bool grad = ins.code == opcode::texldd;
    const std::size_t needed = grad ? 4 : 2;
    if (ins.src.size() != needed) {
        return refuse(RefusalKind::opcode, ins.token_offset,
                      std::format("{} with {} sources",
                                  opcode_name(ins.code, ins.control),
                                  ins.src.size()));
    }
    const auto& smp = ins.src[1];
    if (smp.type != RegisterType::sampler || smp.number >= 16 ||
        smp.modifier != 0) {
        return refuse(
            RefusalKind::register_, ins.token_offset,
            std::format("sampler operand {}",
                        register_label(smp.type, smp.number, vertex_)));
    }
    if (sampler_types_[smp.number] == 0) {
        return refuse(RefusalKind::register_, ins.token_offset,
                      std::format("undeclared sampler s{}", smp.number));
    }
    auto coord = source(ins.src[0], ins.token_offset);
    if (!coord) {
        return coord;
    }
    auto& use = sampler_uses_[smp.number];
    std::string call;
    if (ins.code == opcode::texldl) {
        use.level = true;
        call = std::format("d3d9_tex{}_level({})", smp.number, *coord);
    } else if (grad) {
        auto dx = source(ins.src[2], ins.token_offset);
        if (!dx) {
            return dx;
        }
        auto dy = source(ins.src[3], ins.token_offset);
        if (!dy) {
            return dy;
        }
        use.grad = true;
        call = std::format("d3d9_tex{}_grad({}, {}, {})", smp.number, *coord,
                           *dx, *dy);
    } else if (vertex_) {
        return refuse(RefusalKind::opcode, ins.token_offset,
                      std::format("{} in a vertex program",
                                  opcode_name(ins.code, ins.control)));
    } else if (ins.control == 0) {
        use.plain = true;
        call = std::format("d3d9_tex{}({})", smp.number, *coord);
    } else if (ins.control == 1) {
        use.plain = true;
        uses_project_ = true;
        call = std::format("d3d9_tex{}(d3d9_project({}))", smp.number, *coord);
    } else if (ins.control == 2) {
        use.bias = true;
        call = std::format("d3d9_tex{}_bias({})", smp.number, *coord);
    } else {
        return refuse(RefusalKind::opcode, ins.token_offset,
                      std::format("texld control {}", ins.control));
    }
    const auto swz = swizzle_suffix(smp.swizzle);
    if (swz.empty()) {
        return call;
    }
    return std::format("({}){}", call, swz);
}

std::optional<Refusal> Translator::emit_instruction(const Instruction& ins) {
    const auto offset = ins.token_offset;
    const auto name = opcode_name(ins.code, ins.control);
    if (ins.predicated) {
        return Refusal{RefusalKind::opcode, std::format("predicated {}", name),
                       offset};
    }
    switch (ins.code) {
    case opcode::nop:
    case opcode::dcl:
    case opcode::def:
    case opcode::defi:
    case opcode::defb:
        return std::nullopt;
    case opcode::mov:
    case opcode::add:
    case opcode::sub:
    case opcode::mad:
    case opcode::mul:
    case opcode::rcp:
    case opcode::rsq:
    case opcode::dp3:
    case opcode::dp4:
    case opcode::min:
    case opcode::max:
    case opcode::slt:
    case opcode::sge:
    case opcode::exp:
    case opcode::log:
    case opcode::lit:
    case opcode::dst:
    case opcode::lrp:
    case opcode::frc:
    case opcode::m4x4:
    case opcode::m4x3:
    case opcode::m3x4:
    case opcode::m3x3:
    case opcode::m3x2:
    case opcode::pow:
    case opcode::crs:
    case opcode::sgn:
    case opcode::abs:
    case opcode::nrm:
    case opcode::sincos:
    case opcode::mova:
    case opcode::texkill:
    case opcode::tex:
    case opcode::expp:
    case opcode::logp:
    case opcode::cnd:
    case opcode::cmp:
    case opcode::dp2add:
    case opcode::dsx:
    case opcode::dsy:
    case opcode::texldd:
    case opcode::texldl:
        break;
    default:
        return Refusal{RefusalKind::opcode, std::format("opcode {}", name),
                       offset};
    }

    if (ins.code == opcode::texkill) {
        if (!ins.dst) {
            return Refusal{RefusalKind::opcode, "texkill without operand",
                           offset};
        }
        SourceOperand reg;
        reg.type = ins.dst->type;
        reg.number = ins.dst->number;
        auto x = source(reg, offset);
        if (!x) {
            return x.error();
        }
        const auto mask =
            ins.dst->write_mask == 0 ? std::uint8_t{0xf} : ins.dst->write_mask;
        uses_texkill_ = true;
        body_ += std::format("    if (any(({}).{} < 0.0)) {{\n"
                             "        discard;\n    }}\n",
                             *x, mask_text(mask));
        return std::nullopt;
    }

    std::vector<std::string> s;
    const bool texture_op = ins.code == opcode::tex ||
                            ins.code == opcode::texldd ||
                            ins.code == opcode::texldl;
    if (!texture_op) {
        for (const auto& src : ins.src) {
            auto x = source(src, offset);
            if (!x) {
                return x.error();
            }
            s.push_back(std::move(*x));
        }
    }
    auto expect = [&](std::size_t n) -> std::optional<Refusal> {
        if (ins.src.size() != n) {
            return Refusal{
                RefusalKind::opcode,
                std::format("{} with {} sources", name, ins.src.size()),
                offset};
        }
        return std::nullopt;
    };

    std::string value;
    switch (ins.code) {
    case opcode::mov:
    case opcode::mova:
        if (auto r = expect(1)) {
            return r;
        }
        value = s[0];
        break;
    case opcode::add:
    case opcode::sub:
    case opcode::mul:
    case opcode::min:
    case opcode::max:
    case opcode::slt:
    case opcode::sge:
    case opcode::dp3:
    case opcode::dp4:
    case opcode::dst:
    case opcode::crs:
    case opcode::pow: {
        if (auto r = expect(2)) {
            return r;
        }
        const auto& a = s[0];
        const auto& b = s[1];
        switch (ins.code) {
        case opcode::add:
            value = std::format("({} + {})", a, b);
            break;
        case opcode::sub:
            value = std::format("({} - {})", a, b);
            break;
        case opcode::mul:
            value = std::format("({} * {})", a, b);
            break;
        case opcode::min:
            value = std::format("min({}, {})", a, b);
            break;
        case opcode::max:
            value = std::format("max({}, {})", a, b);
            break;
        case opcode::slt:
            value = std::format("float4({} < {})", a, b);
            break;
        case opcode::sge:
            value = std::format("float4({} >= {})", a, b);
            break;
        case opcode::dp3:
            value = std::format("(dot(({}).xyz, ({}).xyz)).xxxx", a, b);
            break;
        case opcode::dp4:
            value = std::format("(dot({}, {})).xxxx", a, b);
            break;
        case opcode::dst:
            value = std::format("float4(1.0, ({}).y * ({}).y, ({}).z, ({}).w)",
                                a, b, a, b);
            break;
        case opcode::crs:
            value = std::format("float4(cross(({}).xyz, ({}).xyz), 0.0)", a, b);
            break;
        default: // pow
            value = std::format("(pow(abs({}), {})).xxxx",
                                scalar(ins.src[0], a), scalar(ins.src[1], b));
            break;
        }
        break;
    }
    case opcode::mad:
    case opcode::lrp:
    case opcode::cmp:
    case opcode::cnd:
    case opcode::dp2add: {
        if (auto r = expect(3)) {
            return r;
        }
        const auto& a = s[0];
        const auto& b = s[1];
        const auto& c = s[2];
        switch (ins.code) {
        case opcode::mad:
            value = std::format("({} * {} + {})", a, b, c);
            break;
        case opcode::lrp:
            value = std::format("lerp({}, {}, {})", c, b, a);
            break;
        case opcode::cmp:
            value = std::format("({} >= 0.0 ? {} : {})", a, b, c);
            break;
        case opcode::cnd:
            value = std::format("({} > 0.5 ? {} : {})", a, b, c);
            break;
        default: // dp2add
            value = std::format("(dot(({}).xy, ({}).xy) + {}).xxxx", a, b,
                                scalar(ins.src[2], c));
            break;
        }
        break;
    }
    case opcode::rcp:
    case opcode::rsq:
    case opcode::exp:
    case opcode::log:
    case opcode::expp:
    case opcode::logp:
    case opcode::frc:
    case opcode::abs:
    case opcode::nrm:
    case opcode::lit:
    case opcode::dsx:
    case opcode::dsy: {
        if (auto r = expect(1)) {
            return r;
        }
        const auto& a = s[0];
        const auto x = scalar(ins.src[0], a);
        switch (ins.code) {
        case opcode::rcp:
            value = std::format("(1.0 / {}).xxxx", x);
            break;
        case opcode::rsq:
            value = std::format("(rsqrt(abs({}))).xxxx", x);
            break;
        case opcode::exp:
            value = std::format("(exp2({})).xxxx", x);
            break;
        case opcode::log:
            value = std::format("(log2(abs({}))).xxxx", x);
            break;
        case opcode::expp:
            value = major_ < 2
                        ? std::format("float4(exp2(floor({0})), frac({0}), "
                                      "exp2({0}), 1.0)",
                                      x)
                        : std::format("(exp2({})).xxxx", x);
            break;
        case opcode::logp:
            value = major_ < 2 ? std::format("d3d9_logp_sm1(log2(abs({})))", x)
                               : std::format("(log2(abs({}))).xxxx", x);
            break;
        case opcode::frc:
            value = std::format("frac({})", a);
            break;
        case opcode::abs:
            value = std::format("abs({})", a);
            break;
        case opcode::nrm:
            uses_nrm_ = true;
            value = std::format("d3d9_nrm({})", a);
            break;
        case opcode::lit:
            uses_lit_ = true;
            value = std::format("d3d9_lit({})", a);
            break;
        case opcode::dsx:
            value = std::format("ddx({})", a);
            break;
        default: // dsy
            value = std::format("ddy({})", a);
            break;
        }
        break;
    }
    case opcode::sgn:
        if (ins.src.size() != 1 && ins.src.size() != 3) {
            return expect(3);
        }
        value = std::format("float4(sign({}))", s[0]);
        break;
    case opcode::sincos: {
        if (ins.src.size() != 1 && ins.src.size() != 3) {
            return expect(3);
        }
        const auto x = scalar(ins.src[0], s[0]);
        value = std::format("float4(cos({0}), sin({0}), 0.0, 0.0)", x);
        break;
    }
    case opcode::m4x4:
    case opcode::m4x3:
    case opcode::m3x4:
    case opcode::m3x3:
    case opcode::m3x2: {
        if (auto r = expect(2)) {
            return r;
        }
        const bool four = ins.code == opcode::m4x4 || ins.code == opcode::m4x3;
        const int rows = ins.code == opcode::m4x4 || ins.code == opcode::m3x4
                             ? 4
                         : ins.code == opcode::m3x2 ? 2
                                                    : 3;
        std::string parts;
        for (int row = 0; row < 4; ++row) {
            if (row > 0) {
                parts += ", ";
            }
            if (row >= rows) {
                parts += "0.0";
                continue;
            }
            auto m = source(ins.src[1], offset, row);
            if (!m) {
                return m.error();
            }
            parts += four ? std::format("dot({}, {})", s[0], *m)
                          : std::format("dot(({}).xyz, ({}).xyz)", s[0], *m);
        }
        value = std::format("float4({})", parts);
        break;
    }
    case opcode::tex:
    case opcode::texldd:
    case opcode::texldl: {
        if (major_ < 2) {
            return Refusal{RefusalKind::opcode, std::format("SM1 {}", name),
                           offset};
        }
        auto x = sample(ins);
        if (!x) {
            return x.error();
        }
        value = std::move(*x);
        break;
    }
    default:
        return Refusal{RefusalKind::opcode, std::format("opcode {}", name),
                       offset};
    }

    if (!ins.dst) {
        return Refusal{RefusalKind::opcode,
                       std::format("{} without destination", name), offset};
    }
    auto lhs = dest(*ins.dst, offset);
    if (!lhs) {
        return lhs.error();
    }
    const auto mask = ins.dst->write_mask;
    if (mask == 0) {
        return Refusal{RefusalKind::modifier,
                       std::format("{} with an empty write mask", name),
                       offset};
    }
    if ((ins.dst->result_modifier & result_modifier::saturate) != 0) {
        value = std::format("saturate({})", value);
    }
    if (*lhs == "a0") {
        // vs_1_1 mov to a0 truncates toward minus infinity; mova of later
        // models rounds to the nearest integer.
        value = ins.code == opcode::mova
                    ? std::format("int4(floor({} + 0.5))", value)
                    : std::format("int4(floor({}))", value);
    }
    if (mask == 0xf) {
        body_ += std::format("    {} = {};\n", *lhs, value);
    } else {
        const auto m = mask_text(mask);
        body_ += std::format("    {}.{} = ({}).{};\n", *lhs, m, value, m);
    }
    return std::nullopt;
}

std::string Translator::sampler_functions() const {
    std::string text;
    for (std::size_t n = 0; n < sampler_types_.size(); ++n) {
        const auto type = sampler_types_[n];
        const auto& use = sampler_uses_[n];
        if (type == 0 || (!use.plain && !use.bias && !use.grad && !use.level)) {
            continue;
        }
        const char* texture = type == 2   ? "Texture2D"
                              : type == 3 ? "TextureCube"
                                          : "Texture3D";
        const char* coord = type == 2 ? "xy" : "xyz";
        std::string normal;
        normal += std::format("{}<float4> d3d9_t{} : register(t{});\n", texture,
                              n, n);
        normal += std::format("SamplerState d3d9_s{} : register(s{});\n", n, n);
        if (use.plain) {
            normal += std::format(
                "float4 d3d9_tex{0}(float4 c) {{\n"
                "    return d3d9_t{0}.Sample(d3d9_s{0}, c.{1});\n}}\n",
                n, coord);
        }
        if (use.bias) {
            normal += std::format(
                "float4 d3d9_tex{0}_bias(float4 c) {{\n"
                "    return d3d9_t{0}.SampleBias(d3d9_s{0}, c.{1}, c.w);\n}}\n",
                n, coord);
        }
        if (use.grad) {
            normal += std::format(
                "float4 d3d9_tex{0}_grad(float4 c, float4 x, float4 y) {{\n"
                "    return d3d9_t{0}.SampleGrad(d3d9_s{0}, c.{1}, x.{1}, "
                "y.{1});\n}}\n",
                n, coord);
        }
        if (use.level) {
            normal += std::format("float4 d3d9_tex{0}_level(float4 c) {{\n"
                                  "    return d3d9_t{0}.SampleLevel(d3d9_s{0}, "
                                  "c.{1}, c.w);\n}}\n",
                                  n, coord);
        }
        if (type != 2) {
            text += normal;
            continue;
        }
        std::string shadow;
        shadow +=
            std::format("Texture2D<float> d3d9_t{} : register(t{});\n", n, n);
        shadow += std::format(
            "SamplerComparisonState d3d9_s{} : register(s{});\n", n, n);
        shadow += std::format(
            "float4 d3d9_tex{0}_cmp(float4 c) {{\n"
            "    return (d3d9_t{0}.SampleCmpLevelZero(d3d9_s{0}, c.xy, c.z))"
            ".xxxx;\n}}\n",
            n);
        if (use.plain) {
            shadow += std::format("float4 d3d9_tex{0}(float4 c) {{\n"
                                  "    return d3d9_tex{0}_cmp(c);\n}}\n",
                                  n);
        }
        if (use.bias) {
            shadow += std::format("float4 d3d9_tex{0}_bias(float4 c) {{\n"
                                  "    return d3d9_tex{0}_cmp(c);\n}}\n",
                                  n);
        }
        if (use.grad) {
            shadow += std::format(
                "float4 d3d9_tex{0}_grad(float4 c, float4 x, float4 y) {{\n"
                "    return d3d9_tex{0}_cmp(c);\n}}\n",
                n);
        }
        if (use.level) {
            shadow += std::format("float4 d3d9_tex{0}_level(float4 c) {{\n"
                                  "    return d3d9_tex{0}_cmp(c);\n}}\n",
                                  n);
        }
        text += std::format("#if (D3D9_SHADOW_SAMPLERS & (1 << {})) != 0\n{}"
                            "#else\n{}#endif\n",
                            n, shadow, normal);
    }
    return text;
}

std::uint32_t constants_used(const std::set<std::uint16_t>& reads,
                             std::uint32_t relative_bound) {
    std::uint32_t used = relative_bound;
    if (!reads.empty()) {
        used = std::max(used, static_cast<std::uint32_t>(*reads.rbegin()) + 1);
    }
    return used;
}

std::string usage_semantic(const InputSlot& slot) {
    return std::format("{}{}", kUsageNames[slot.usage], slot.index);
}

std::string Translator::assemble() {
    std::string t;
    const auto used = constants_used(reads_, relative_bound_);
    t += std::format("// D3D9 {} translated for {}, translator {}\n",
                     program_.version.profile(), vertex_ ? "vs_6_0" : "ps_6_0",
                     kTranslatorVersion);
    t += "#ifndef D3D9_SHADOW_SAMPLERS\n#define D3D9_SHADOW_SAMPLERS 0\n"
         "#endif\n";
    // Fixed-function features that cost every draw are variants, off by
    // default: clip distances widen each vertex, a possible discard loses
    // early depth testing on most GPUs.
    t += vertex_ ? "#ifndef D3D9_CLIP_PLANES\n#define D3D9_CLIP_PLANES 0\n"
                   "#endif\n"
                 : "#ifndef D3D9_ALPHA_TEST\n#define D3D9_ALPHA_TEST 0\n"
                   "#endif\n";
    if (used > 0) {
        t += std::format("cbuffer d3d9_{}_constants : register({}) {{\n"
                         "    float4 c[{}];\n}};\n",
                         vertex_ ? "vs" : "ps", vertex_ ? "b0" : "b1", used);
    }
    t += "cbuffer d3d9_fixed_state : register(b2) {\n"
         "    float4 d3d9_half_pixel;\n"
         "    float4 d3d9_clip_planes[6];\n"
         "    uint d3d9_clip_mask;\n"
         "    uint d3d9_alpha_func;\n"
         "    float d3d9_alpha_ref;\n"
         "    uint d3d9_fog_mode;\n"
         "    float4 d3d9_fog_color;\n"
         "    float4 d3d9_fog_params;\n"
         "};\n";
    for (const auto& [index, v] : defs_) {
        t += std::format("static const float4 k{} = asfloat(uint4(0x{:08x}u, "
                         "0x{:08x}u, 0x{:08x}u, 0x{:08x}u));\n",
                         index, v[0], v[1], v[2], v[3]);
    }
    if (relative_) {
        t += std::format("float4 d3d9_c(int index) {{\n"
                         "    return (index >= 0 && index < {0}) ? c[index] "
                         ": float4(0.0, 0.0, 0.0, 0.0);\n}}\n",
                         used);
    }
    if (uses_lit_) {
        t += "float4 d3d9_lit(float4 s) {\n"
             "    float4 r = float4(1.0, 0.0, 0.0, 1.0);\n"
             "    if (s.x > 0.0) {\n"
             "        r.y = s.x;\n"
             "        if (s.y > 0.0) {\n"
             "            r.z = pow(s.y, clamp(s.w, -127.9961, 127.9961));\n"
             "        }\n"
             "    }\n"
             "    return r;\n}\n";
    }
    if (uses_nrm_) {
        t += "float4 d3d9_nrm(float4 s) {\n"
             "    return s * rsqrt(dot(s.xyz, s.xyz));\n}\n";
    }
    if (uses_project_) {
        t += "float4 d3d9_project(float4 c) {\n"
             "    return float4(c.xyz / c.w, c.w);\n}\n";
    }
    if (major_ < 2) {
        t += "float4 d3d9_logp_sm1(float l) {\n"
             "    return float4(floor(l), exp2(l - floor(l)), l, 1.0);\n}\n";
    }
    t += sampler_functions();

    std::string temps;
    for (int r = 0; r <= temp_max_; ++r) {
        temps += std::format("    float4 r{} = 0.0;\n", r);
    }
    if (uses_address_) {
        temps += "    int4 a0 = 0;\n";
    }

    if (vertex_) {
        if (!inputs_.empty()) {
            t += "struct d3d9_vs_in {\n";
            for (const auto& [n, slot] : inputs_) {
                t += std::format("    float4 v{} : {};\n", n,
                                 usage_semantic(slot));
            }
            t += "};\n";
        }
        t += "struct d3d9_vs_out {\n";
        if (major_ < 3) {
            t += "    float4 pos : SV_Position;\n"
                 "    float4 d0 : COLOR0;\n"
                 "    float4 d1 : COLOR1;\n";
            for (int n = 0; n < 8; ++n) {
                t += std::format("    float4 t{0} : TEXCOORD{0};\n", n);
            }
            t += "    float fog : FOG;\n";
        } else {
            for (const auto& [n, slot] : outputs_) {
                t += std::format("    float4 o{} : {};\n", n,
                                 slot.usage == 0 && slot.index == 0
                                     ? std::string("SV_Position")
                                     : usage_semantic(slot));
            }
        }
        t += "#if D3D9_CLIP_PLANES\n"
             "    float4 clip0 : SV_ClipDistance0;\n"
             "    float2 clip1 : SV_ClipDistance1;\n"
             "#endif\n"
             "};\n";
        t += "#if D3D9_CLIP_PLANES\n"
             "float d3d9_clip(uint index, float4 position) {\n"
             "    return ((d3d9_clip_mask >> index) & 1u) != 0u\n"
             "               ? dot(d3d9_clip_planes[index], position)\n"
             "               : 0.0;\n}\n"
             "#endif\n";
        t += inputs_.empty() ? "d3d9_vs_out main() {\n"
                             : "d3d9_vs_out main(d3d9_vs_in i) {\n";
        t += temps;
        std::string position = "o_pos";
        if (major_ < 3) {
            t += "    float4 o_pos = float4(0.0, 0.0, 0.0, 1.0);\n"
                 "    float4 o_fog = 1.0;\n"
                 "    float4 o_d0 = 0.0;\n"
                 "    float4 o_d1 = 0.0;\n";
            for (int n = 0; n < 8; ++n) {
                t += std::format("    float4 o_t{} = 0.0;\n", n);
            }
        } else {
            for (const auto& [n, slot] : outputs_) {
                t += std::format("    float4 o_o{} = 0.0;\n", n);
                if (slot.usage == 0 && slot.index == 0) {
                    position = std::format("o_o{}", n);
                }
            }
        }
        t += body_;
        t += "    d3d9_vs_out o;\n";
        if (major_ < 3) {
            t += "    o.pos = o_pos;\n"
                 "    o.d0 = saturate(o_d0);\n"
                 "    o.d1 = saturate(o_d1);\n";
            for (int n = 0; n < 8; ++n) {
                t += std::format("    o.t{0} = o_t{0};\n", n);
            }
            t += "    o.fog = o_fog.x;\n";
        } else {
            for (const auto& [n, slot] : outputs_) {
                t += std::format("    o.o{0} = o_o{0};\n", n);
            }
        }
        t += std::format(
            "#if D3D9_CLIP_PLANES\n"
            "    o.clip0 = float4(d3d9_clip(0u, {0}), d3d9_clip(1u, {0}),\n"
            "                     d3d9_clip(2u, {0}), d3d9_clip(3u, {0}));\n"
            "    o.clip1 = float2(d3d9_clip(4u, {0}), d3d9_clip(5u, {0}));\n"
            "#endif\n",
            position);
        const auto out_pos =
            major_ < 3 ? std::string("o.pos") : "o." + position.substr(2);
        t += std::format("    {}.xy += d3d9_half_pixel.xy * {}.w;\n", out_pos,
                         position);
        t += "    return o;\n}\n";
        return t;
    }

    // Pixel program.
    t += "#if D3D9_ALPHA_TEST\n"
         "bool d3d9_alpha_pass(float alpha) {\n"
         "    const uint f = d3d9_alpha_func;\n"
         "    const float a = round(saturate(alpha) * 255.0);\n"
         "    const float r = d3d9_alpha_ref;\n"
         "    if (f == 0u || f == 8u) {\n        return true;\n    }\n"
         "    if (f == 1u) {\n        return false;\n    }\n"
         "    if (f == 2u) {\n        return a < r;\n    }\n"
         "    if (f == 3u) {\n        return a == r;\n    }\n"
         "    if (f == 4u) {\n        return a <= r;\n    }\n"
         "    if (f == 5u) {\n        return a > r;\n    }\n"
         "    if (f == 6u) {\n        return a != r;\n    }\n"
         "    return a >= r;\n}\n"
         "#endif\n";
    t += "struct d3d9_ps_in {\n    float4 pos : SV_Position;\n";
    if (major_ < 3) {
        for (int n = 0; n < 2; ++n) {
            t += std::format("    {}float4 d{} : COLOR{};\n",
                             ps_colors_centroid_[n] ? "centroid " : "", n, n);
        }
        for (int n = 0; n < 8; ++n) {
            t +=
                std::format("    {}float4 t{} : TEXCOORD{};\n",
                            ps_texcoords_centroid_[n] ? "centroid " : "", n, n);
        }
        t += "    float fog : FOG;\n";
    } else {
        for (const auto& [n, slot] : inputs_) {
            t += std::format("    {}float4 v{} : {};\n",
                             slot.centroid ? "centroid " : "", n,
                             usage_semantic(slot));
        }
    }
    t += "};\n";
    t += "struct d3d9_ps_out {\n";
    for (int n = 0; n < 4; ++n) {
        if (n == 0 || written_targets_[n]) {
            t += std::format("    float4 c{0} : SV_Target{0};\n", n);
        }
    }
    if (writes_depth_) {
        t += "    float depth : SV_Depth;\n";
    }
    t += "};\n";
    if (major_ < 3) {
        t += "float d3d9_fog_factor(float vertex_fog, float depth) {\n"
             "    const uint m = d3d9_fog_mode;\n"
             "    if (m == 1u) {\n        return saturate(vertex_fog);\n    }\n"
             "    if (m == 2u) {\n"
             "        return saturate((d3d9_fog_params.y - depth) * "
             "d3d9_fog_params.w);\n    }\n"
             "    const float d = d3d9_fog_params.z * depth;\n"
             "    if (m == 3u) {\n        return saturate(exp(-d));\n    }\n"
             "    return saturate(exp(-d * d));\n}\n";
    }
    t += uses_vface_ ? "d3d9_ps_out main(d3d9_ps_in i, bool d3d9_front : "
                       "SV_IsFrontFace) {\n"
                     : "d3d9_ps_out main(d3d9_ps_in i) {\n";
    t += temps;
    for (int n = 0; n < 4; ++n) {
        if (n == 0 || written_targets_[n]) {
            t += std::format("    float4 o_c{} = 0.0;\n", n);
        }
    }
    if (writes_depth_) {
        t += "    float4 o_depth = i.pos.z;\n";
    }
    t += body_;
    if (major_ < 3) {
        t += "    if (d3d9_fog_mode != 0u) {\n"
             "        o_c0.rgb = lerp(d3d9_fog_color.rgb, o_c0.rgb,\n"
             "                        d3d9_fog_factor(i.fog, i.pos.z));\n"
             "    }\n";
    }
    t += "#if D3D9_ALPHA_TEST\n"
         "    if (!d3d9_alpha_pass(o_c0.a)) {\n        discard;\n    }\n"
         "#endif\n";
    t += "    d3d9_ps_out o;\n";
    for (int n = 0; n < 4; ++n) {
        if (n == 0 || written_targets_[n]) {
            t += std::format("    o.c{0} = o_c{0};\n", n);
        }
    }
    if (writes_depth_) {
        t += "    o.depth = o_depth.x;\n";
    }
    t += "    return o;\n}\n";
    return t;
}

std::expected<Translation, Refusal> Translator::run() {
    const auto& v = program_.version;
    if (v.kind == ShaderKind::pixel && v.major < 2) {
        return refuse(RefusalKind::profile, 0,
                      std::format("profile {}", v.profile()));
    }
    if (auto r = collect_declarations()) {
        return std::unexpected(*r);
    }
    if (vertex_ && major_ >= 3 &&
        std::ranges::none_of(outputs_, [](const auto& entry) {
            return entry.second.usage == 0 && entry.second.index == 0;
        })) {
        return refuse(RefusalKind::declaration, 0,
                      "vs_3_0 without a position0 output");
    }
    for (const auto& ins : program_.instructions) {
        if (auto r = emit_instruction(ins)) {
            return std::unexpected(*r);
        }
    }
    Translation out;
    out.target = vertex_ ? "vs_6_0" : "ps_6_0";
    out.constants_used = constants_used(reads_, relative_bound_);
    out.constants_read.assign(reads_.begin(), reads_.end());
    out.relative_constants = relative_;
    for (const auto index : reads_) {
        bool covered = false;
        for (const auto& e : program_.constants.entries) {
            if (e.set == RegisterSet::float4 && e.index <= index &&
                index < static_cast<std::uint32_t>(e.index) + e.count) {
                covered = true;
                break;
            }
        }
        if (!covered) {
            out.constants_outside_table.push_back(index);
        }
    }
    for (std::size_t n = 0; n < sampler_types_.size(); ++n) {
        if (sampler_types_[n] != 0) {
            out.sampler_mask |= 1U << n;
        }
    }
    out.sampler_types = sampler_types_;
    out.writes_fog = writes_fog_;
    out.writes_depth = writes_depth_;
    out.uses_texkill = uses_texkill_;
    out.temp_count = static_cast<std::uint32_t>(temp_max_ + 1);
    out.instruction_count = program_.instructions.size();
    out.hlsl = assemble();
    return out;
}

} // namespace

const char* refusal_kind_name(RefusalKind kind) {
    switch (kind) {
    case RefusalKind::profile:
        return "profile";
    case RefusalKind::opcode:
        return "opcode";
    case RefusalKind::register_:
        return "register";
    case RefusalKind::modifier:
        return "modifier";
    case RefusalKind::addressing:
        return "addressing";
    case RefusalKind::declaration:
        return "declaration";
    }
    return "unknown";
}

std::expected<Translation, Refusal> translate_to_hlsl(const Program& program) {
    Translator translator(program);
    return translator.run();
}

} // namespace tdur::render::d3d9sm2
