#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::assets {

// Self-describing binary documents of magic "XMBF" (xmb_document.md): the
// CarVSTConfig.xmb member of every car audio bank, CommonVSTConfig.xmb of
// Sound/Vehicules/Common.bnk and Sound/Ambiance/Common.xmb. Layout observed
// on the 126 documents of the tested copy, all decoded by this reader:
//
//   +00 "XMBF", +04 bytes 01 01 00 00, +08 string table offset (0x1C),
//   +0C schema offset, +10 data offset, +14 opaque word, +18 root type.
//
// The schema is a run of type records {u16 info, u16 half_size, u32 name}
// each followed by (info & 0x7FFF) >> 4 member records {u32 name, u32 type}.
// A type is designated by its record offset in 32-bit words from the schema
// start; bit 31 of a member type marks an array. info & 0xF is the kind
// (0 structure, 1 Boolean, 4 Int32, 6 Byte, 10 Single, 12 String); the
// element size is 2 * half_size + (info >> 15). In the data, instances are
// packed: arrays are {u32 count, u32 offset}, strings {u32 offset}, both
// relative to the data start; a structure is the run of its members. The
// kind codes 1, 4 and 10 are those the game's reader 0x007D33B0 tests on
// the values it fetches; the reader itself (0x0045E9B0, protected range) is
// not read.
struct XmbReadLimits {
    std::size_t max_file_bytes = 64U * 1024U * 1024U;
    std::size_t max_types = 4096;
    std::size_t max_members = 65536;
    std::size_t max_depth = 32;
    std::uint64_t max_elements = 1ULL << 24;
};

enum class XmbErrorCode {
    resource_limit,
    truncated,
    invalid_header,
    unsupported_format,
    invalid_schema,
    invalid_data,
    type_mismatch,
    missing_field,
    index_out_of_range,
};

struct XmbError {
    XmbErrorCode code{};
    std::size_t offset{};
    std::string detail;
};

enum class XmbKind : std::uint8_t {
    structure = 0,
    boolean = 1,
    int32 = 4,
    byte = 6,
    single = 10,
    string = 12,
};

struct XmbMember {
    std::string name;
    std::size_t type{}; // Index in XmbDocument::types().
    bool array{};
};

struct XmbType {
    std::string name;
    std::uint32_t word{}; // Record offset in words from the schema start.
    std::uint16_t info{};
    std::uint16_t half_size{};
    XmbKind kind{};
    std::uint32_t element_size{};
    std::vector<XmbMember> members;
};

class XmbDocument;

// View of one value of a document: a structure instance, an array or a
// primitive. Valid while its document lives and is not moved from.
class XmbNode {
  public:
    [[nodiscard]] const XmbType& type() const;
    [[nodiscard]] bool is_array() const noexcept { return array_; }
    [[nodiscard]] std::size_t size() const noexcept { return count_; }
    // Absolute offset of the value (array: of its first element).
    [[nodiscard]] std::size_t offset() const noexcept { return offset_; }

    [[nodiscard]] std::expected<XmbNode, XmbError> at(std::size_t i) const;
    [[nodiscard]] std::expected<XmbNode, XmbError>
    field(std::string_view name) const;
    [[nodiscard]] bool has_field(std::string_view name) const;

    [[nodiscard]] std::expected<std::int32_t, XmbError> as_int32() const;
    [[nodiscard]] std::expected<float, XmbError> as_single() const;
    [[nodiscard]] std::expected<std::uint8_t, XmbError> as_boolean() const;
    [[nodiscard]] std::expected<std::uint8_t, XmbError> as_byte() const;
    [[nodiscard]] std::expected<std::string_view, XmbError> as_string() const;
    // Byte[] contents.
    [[nodiscard]] std::expected<std::span<const std::byte>, XmbError>
    byte_array() const;

  private:
    friend class XmbDocument;
    XmbNode(const XmbDocument* document, std::size_t type, std::size_t offset,
            bool array, std::size_t count)
        : document_(document), type_(type), offset_(offset), array_(array),
          count_(count) {}
    const XmbDocument* document_{};
    std::size_t type_{};
    std::size_t offset_{};
    bool array_{};
    std::size_t count_{};
};

class XmbDocument {
  public:
    // Copies the bytes, then validates the header, the whole schema and
    // every value reachable from the root (ranges, string terminators,
    // nesting depth, element budget) before returning.
    [[nodiscard]] static std::expected<XmbDocument, XmbError>
    parse(std::span<const std::byte> bytes, XmbReadLimits limits = {});

    [[nodiscard]] std::span<const XmbType> types() const noexcept {
        return types_;
    }
    [[nodiscard]] std::optional<std::size_t>
    find_type(std::string_view name) const;
    [[nodiscard]] XmbNode root() const;
    [[nodiscard]] std::size_t schema_offset() const noexcept {
        return schema_offset_;
    }
    [[nodiscard]] std::size_t data_offset() const noexcept {
        return data_offset_;
    }
    // Header word +14, meaning unknown (42 in every CarVSTConfig.xmb, 0 in
    // Sound/Ambiance/Common.xmb).
    [[nodiscard]] std::uint32_t opaque_header_word() const noexcept {
        return opaque_header_word_;
    }
    [[nodiscard]] std::size_t byte_size() const noexcept {
        return bytes_.size();
    }

    // Storage of a member in an instance: 8 for an array, 4 for a string
    // reference, otherwise the element size of its type.
    [[nodiscard]] std::uint32_t member_storage(const XmbMember& m) const;

  private:
    friend class XmbNode;
    std::vector<std::byte> bytes_;
    std::vector<XmbType> types_;
    std::size_t schema_offset_{};
    std::size_t data_offset_{};
    std::size_t root_type_{};
    std::uint32_t opaque_header_word_{};
};

} // namespace tdur::assets
