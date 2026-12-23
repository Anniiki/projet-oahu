#include "tdur/launcher/json.hpp"

#include <charconv>
#include <system_error>
#include <utility>

namespace tdur::launcher::json {
namespace {

bool is_digit(char c) { return c >= '0' && c <= '9'; }

void append_utf8(std::string& out, std::uint32_t code) {
    if (code < 0x80) {
        out.push_back(static_cast<char>(code));
    } else if (code < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (code >> 6)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else if (code < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (code >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (code >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
}

class Parser {
  public:
    Parser(std::string_view text, const Limits& limits)
        : text_(text), limits_(limits) {}

    ParseResult run() {
        ParseResult result;
        if (text_.size() > limits_.max_bytes) {
            result.error = "document too large";
            return result;
        }
        Value root;
        skip_space();
        if (!parse_value(root, 1)) {
            result.error = error_;
            result.offset = pos_;
            return result;
        }
        skip_space();
        if (pos_ != text_.size()) {
            result.error = "trailing data";
            result.offset = pos_;
            return result;
        }
        result.value = std::move(root);
        return result;
    }

  private:
    bool fail(const char* message) {
        if (error_.empty())
            error_ = message;
        return false;
    }

    bool at_end() const { return pos_ >= text_.size(); }
    char peek() const { return text_[pos_]; }

    void skip_space() {
        while (!at_end()) {
            const char c = peek();
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
                return;
            ++pos_;
        }
    }

    bool parse_value(Value& out, std::size_t depth) {
        if (depth > limits_.max_depth)
            return fail("nesting too deep");
        if (at_end())
            return fail("unexpected end");
        switch (peek()) {
        case '{':
            return parse_object(out, depth);
        case '[':
            return parse_array(out, depth);
        case '"':
            out.kind = Value::Kind::string;
            return parse_string(out.text);
        case 't':
            out.kind = Value::Kind::boolean;
            out.boolean = true;
            return parse_literal("true");
        case 'f':
            out.kind = Value::Kind::boolean;
            out.boolean = false;
            return parse_literal("false");
        case 'n':
            out.kind = Value::Kind::null;
            return parse_literal("null");
        default:
            out.kind = Value::Kind::number;
            return parse_number(out.text);
        }
    }

    bool parse_literal(std::string_view word) {
        if (text_.substr(pos_, word.size()) != word)
            return fail("invalid literal");
        pos_ += word.size();
        return true;
    }

    bool parse_object(Value& out, std::size_t depth) {
        out.kind = Value::Kind::object;
        ++pos_;
        skip_space();
        if (!at_end() && peek() == '}') {
            ++pos_;
            return true;
        }
        for (;;) {
            skip_space();
            if (at_end() || peek() != '"')
                return fail("expected member name");
            Member member;
            if (!parse_string(member.key))
                return false;
            for (const auto& existing : out.members) {
                if (existing.key == member.key)
                    return fail("duplicate member name");
            }
            skip_space();
            if (at_end() || peek() != ':')
                return fail("expected ':'");
            ++pos_;
            skip_space();
            if (!parse_value(member.value, depth + 1))
                return false;
            out.members.push_back(std::move(member));
            skip_space();
            if (at_end())
                return fail("unexpected end in object");
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            if (peek() == '}') {
                ++pos_;
                return true;
            }
            return fail("expected ',' or '}'");
        }
    }

    bool parse_array(Value& out, std::size_t depth) {
        out.kind = Value::Kind::array;
        ++pos_;
        skip_space();
        if (!at_end() && peek() == ']') {
            ++pos_;
            return true;
        }
        for (;;) {
            skip_space();
            Value item;
            if (!parse_value(item, depth + 1))
                return false;
            out.items.push_back(std::move(item));
            skip_space();
            if (at_end())
                return fail("unexpected end in array");
            if (peek() == ',') {
                ++pos_;
                continue;
            }
            if (peek() == ']') {
                ++pos_;
                return true;
            }
            return fail("expected ',' or ']'");
        }
    }

    bool parse_string(std::string& out) {
        ++pos_;
        out.clear();
        for (;;) {
            if (at_end())
                return fail("unterminated string");
            const auto c = static_cast<unsigned char>(text_[pos_]);
            if (c == '"') {
                ++pos_;
                return true;
            }
            if (c == '\\') {
                if (!parse_escape(out))
                    return false;
                continue;
            }
            if (c < 0x20)
                return fail("control character in string");
            if (c < 0x80) {
                out.push_back(static_cast<char>(c));
                ++pos_;
                continue;
            }
            if (!copy_utf8(out))
                return false;
        }
    }

    bool copy_utf8(std::string& out) {
        const auto lead = static_cast<unsigned char>(text_[pos_]);
        std::size_t length = 0;
        unsigned char low = 0x80;
        unsigned char high = 0xBF;
        if (lead >= 0xC2 && lead <= 0xDF) {
            length = 2;
        } else if (lead == 0xE0) {
            length = 3;
            low = 0xA0;
        } else if ((lead >= 0xE1 && lead <= 0xEC) || lead == 0xEE ||
                   lead == 0xEF) {
            length = 3;
        } else if (lead == 0xED) {
            length = 3;
            high = 0x9F;
        } else if (lead == 0xF0) {
            length = 4;
            low = 0x90;
        } else if (lead >= 0xF1 && lead <= 0xF3) {
            length = 4;
        } else if (lead == 0xF4) {
            length = 4;
            high = 0x8F;
        } else {
            return fail("invalid UTF-8");
        }
        if (text_.size() - pos_ < length)
            return fail("truncated UTF-8");
        for (std::size_t i = 1; i < length; ++i) {
            const auto next = static_cast<unsigned char>(text_[pos_ + i]);
            const unsigned char min =
                i == 1 ? low : static_cast<unsigned char>(0x80);
            const unsigned char max =
                i == 1 ? high : static_cast<unsigned char>(0xBF);
            if (next < min || next > max)
                return fail("invalid UTF-8");
        }
        out.append(text_.substr(pos_, length));
        pos_ += length;
        return true;
    }

    bool hex4(std::uint32_t& out) {
        if (text_.size() - pos_ < 4)
            return fail("truncated escape");
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[pos_++];
            std::uint32_t digit = 0;
            if (c >= '0' && c <= '9')
                digit = static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f')
                digit = static_cast<std::uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                digit = static_cast<std::uint32_t>(c - 'A' + 10);
            else
                return fail("invalid escape");
            out = (out << 4) | digit;
        }
        return true;
    }

    bool parse_escape(std::string& out) {
        ++pos_;
        if (at_end())
            return fail("unterminated escape");
        const char c = text_[pos_++];
        switch (c) {
        case '"':
            out.push_back('"');
            return true;
        case '\\':
            out.push_back('\\');
            return true;
        case '/':
            out.push_back('/');
            return true;
        case 'b':
            out.push_back('\b');
            return true;
        case 'f':
            out.push_back('\f');
            return true;
        case 'n':
            out.push_back('\n');
            return true;
        case 'r':
            out.push_back('\r');
            return true;
        case 't':
            out.push_back('\t');
            return true;
        case 'u':
            break;
        default:
            return fail("invalid escape");
        }
        std::uint32_t unit = 0;
        if (!hex4(unit))
            return false;
        std::uint32_t code = unit;
        if (unit >= 0xD800 && unit <= 0xDBFF) {
            if (text_.substr(pos_, 2) != "\\u")
                return fail("unpaired surrogate");
            pos_ += 2;
            std::uint32_t second = 0;
            if (!hex4(second))
                return false;
            if (second < 0xDC00 || second > 0xDFFF)
                return fail("unpaired surrogate");
            code = 0x10000 + ((unit - 0xD800) << 10) + (second - 0xDC00);
        } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
            return fail("unpaired surrogate");
        }
        if (code == 0)
            return fail("NUL character in string");
        append_utf8(out, code);
        return true;
    }

    bool parse_number(std::string& out) {
        const std::size_t start = pos_;
        if (!at_end() && peek() == '-')
            ++pos_;
        if (at_end())
            return fail("invalid number");
        if (peek() == '0') {
            ++pos_;
        } else if (peek() >= '1' && peek() <= '9') {
            while (!at_end() && is_digit(peek()))
                ++pos_;
        } else {
            return fail("invalid value");
        }
        if (!at_end() && peek() == '.') {
            ++pos_;
            if (at_end() || !is_digit(peek()))
                return fail("invalid number");
            while (!at_end() && is_digit(peek()))
                ++pos_;
        }
        if (!at_end() && (peek() == 'e' || peek() == 'E')) {
            ++pos_;
            if (!at_end() && (peek() == '+' || peek() == '-'))
                ++pos_;
            if (at_end() || !is_digit(peek()))
                return fail("invalid number");
            while (!at_end() && is_digit(peek()))
                ++pos_;
        }
        out.assign(text_.substr(start, pos_ - start));
        return true;
    }

    std::string_view text_;
    Limits limits_;
    std::size_t pos_ = 0;
    std::string error_;
};

} // namespace

ParseResult parse(std::string_view text, const Limits& limits) {
    return Parser(text, limits).run();
}

const Value* find(const Value& object, std::string_view key) {
    if (object.kind != Value::Kind::object)
        return nullptr;
    for (const auto& member : object.members) {
        if (member.key == key)
            return &member.value;
    }
    return nullptr;
}

std::optional<std::uint64_t> as_unsigned(const Value& value) {
    if (value.kind != Value::Kind::number)
        return std::nullopt;
    const auto& text = value.text;
    if (text.empty() || text.size() > 20)
        return std::nullopt;
    for (const char c : text) {
        if (!is_digit(c))
            return std::nullopt;
    }
    if (text.size() > 1 && text[0] == '0')
        return std::nullopt;
    std::uint64_t result = 0;
    const auto [end, error] =
        std::from_chars(text.data(), text.data() + text.size(), result);
    if (error != std::errc{} || end != text.data() + text.size())
        return std::nullopt;
    return result;
}

std::optional<std::string_view> as_string(const Value& value) {
    if (value.kind != Value::Kind::string)
        return std::nullopt;
    return std::string_view(value.text);
}

std::optional<bool> as_bool(const Value& value) {
    if (value.kind != Value::Kind::boolean)
        return std::nullopt;
    return value.boolean;
}

std::string quote(std::string_view utf8) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(utf8.size() + 2);
    out.push_back('"');
    for (const char ch : utf8) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        case '\b':
            out += "\\b";
            break;
        case '\f':
            out += "\\f";
            break;
        default:
            if (c < 0x20) {
                out += "\\u00";
                out.push_back(digits[c >> 4]);
                out.push_back(digits[c & 0xF]);
            } else {
                out.push_back(ch);
            }
        }
    }
    out.push_back('"');
    return out;
}

} // namespace tdur::launcher::json
