#pragma once

// Synthetic XMBF documents for the reader tests. The layout follows
// docs/evidence/xmb_document.md; names and values are invented by the
// tests. No game data.

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace tdur::fixtures {

using Bytes = std::vector<std::byte>;

class XmbBuilder {
  public:
    static constexpr std::uint32_t Array = 0x80000000U;

    // Declares a type record; returns its word index. Members name types
    // by the word index returned earlier or reserved with next_word().
    std::uint32_t
    type(const std::string& name, std::uint16_t info, std::uint16_t half_size,
         std::vector<std::pair<std::string, std::uint32_t>> members = {}) {
        const auto word = next_word_;
        records_.push_back({name, info, half_size, std::move(members)});
        next_word_ += 2 + 2 * std::uint32_t(records_.back().members.size());
        return word;
    }
    // Word index the next type() call will get.
    std::uint32_t next_word() const { return next_word_; }

    // Standard primitives of the game's documents.
    std::uint32_t int32() { return type("Int32", 0x0004, 2); }
    std::uint32_t string() { return type("String", 0x800C, 0); }
    std::uint32_t boolean() { return type("Boolean", 0x8001, 0); }
    std::uint32_t single() { return type("Single", 0x000A, 2); }
    std::uint32_t byte() { return type("Byte", 0x8006, 0); }
    // Structure info: member count in bits 4..14, bit 15 = odd size.
    static std::uint16_t structure(std::size_t members, std::uint32_t size) {
        return std::uint16_t((members << 4) | ((size & 1U) << 15));
    }

    // Data section, offsets relative to its start. The root instance must
    // be written first (it starts at offset 0).
    std::uint32_t data_size() const { return std::uint32_t(data_.size()); }
    void u8(std::uint8_t v) { data_.push_back(std::byte(v)); }
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i)
            data_.push_back(std::byte((v >> (8 * i)) & 0xff));
    }
    void i32(std::int32_t v) { u32(std::bit_cast<std::uint32_t>(v)); }
    void f32(float v) { u32(std::bit_cast<std::uint32_t>(v)); }
    // Placeholder to patch later (an array or string reference).
    std::size_t hole() {
        const auto at = data_.size();
        u32(0);
        return at;
    }
    void patch(std::size_t at, std::uint32_t v) {
        for (int i = 0; i < 4; ++i)
            data_[at + std::size_t(i)] = std::byte((v >> (8 * i)) & 0xff);
    }
    // Appends a NUL-terminated string; returns its data offset.
    std::uint32_t text(const std::string& s) {
        const auto at = data_size();
        for (const char c : s)
            data_.push_back(std::byte(c));
        data_.push_back(std::byte{0});
        return at;
    }

    std::uint32_t opaque_word = 42;
    std::uint32_t root_word = 0;

    Bytes build() const {
        std::string table;
        std::map<std::string, std::uint32_t> names;
        const auto name = [&](const std::string& n) {
            const auto found = names.find(n);
            if (found != names.end())
                return found->second;
            const auto at = std::uint32_t(table.size());
            table += n;
            table.push_back('\0');
            names.emplace(n, at);
            return at;
        };
        Bytes schema;
        const auto put = [](Bytes& out, std::uint32_t v, int bytes) {
            for (int i = 0; i < bytes; ++i)
                out.push_back(std::byte((v >> (8 * i)) & 0xff));
        };
        for (const auto& r : records_) {
            put(schema, r.info, 2);
            put(schema, r.half_size, 2);
            put(schema, name(r.name), 4);
            for (const auto& [member, type] : r.members) {
                put(schema, name(member), 4);
                put(schema, type, 4);
            }
        }
        const std::uint32_t strings = 0x1C;
        std::uint32_t schema_at = strings + std::uint32_t(table.size());
        schema_at = (schema_at + 3U) & ~3U;
        const std::uint32_t data_at = schema_at + std::uint32_t(schema.size());
        Bytes out;
        for (const char c : std::string("XMBF"))
            out.push_back(std::byte(c));
        put(out, 0x00000101U, 4);
        put(out, strings, 4);
        put(out, schema_at, 4);
        put(out, data_at, 4);
        put(out, opaque_word, 4);
        put(out, root_word, 4);
        for (const char c : table)
            out.push_back(std::byte(c));
        out.resize(schema_at, std::byte{0});
        out.insert(out.end(), schema.begin(), schema.end());
        out.insert(out.end(), data_.begin(), data_.end());
        return out;
    }

  private:
    struct Record {
        std::string name;
        std::uint16_t info{};
        std::uint16_t half_size{};
        std::vector<std::pair<std::string, std::uint32_t>> members;
    };
    std::vector<Record> records_;
    std::uint32_t next_word_ = 0;
    Bytes data_;
};

} // namespace tdur::fixtures
