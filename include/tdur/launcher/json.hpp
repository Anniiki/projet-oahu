#pragma once

// Strict, bounded JSON reader for the launcher's signed documents.
// New policy of the launcher (not a reconstructed routine): RFC 8259 without
// extensions, valid UTF-8 only, no duplicate member names, bounded size and
// depth, numbers kept as written.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher::json {

struct Member;

struct Value {
    enum class Kind { null, boolean, number, string, array, object };

    Kind kind = Kind::null;
    bool boolean = false;
    // Number literal as written, or decoded UTF-8 string.
    std::string text;
    std::vector<Value> items;
    std::vector<Member> members;
};

struct Member {
    std::string key;
    Value value;
};

struct Limits {
    std::size_t max_bytes = 256 * 1024;
    std::size_t max_depth = 16;
};

struct ParseResult {
    std::optional<Value> value;
    std::string error;
    std::size_t offset = 0;
};

ParseResult parse(std::string_view text, const Limits& limits = {});

const Value* find(const Value& object, std::string_view key);
// Non-negative integer written without sign, fraction or exponent.
std::optional<std::uint64_t> as_unsigned(const Value& value);
std::optional<std::string_view> as_string(const Value& value);
std::optional<bool> as_bool(const Value& value);

// JSON string literal, quotes included, for deterministic output.
std::string quote(std::string_view utf8);

} // namespace tdur::launcher::json
