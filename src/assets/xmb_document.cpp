#include "tdur/assets/xmb_document.hpp"

#include <bit>
#include <cstring>
#include <map>
#include <utility>

namespace tdur::assets {
namespace {

constexpr std::size_t HeaderBytes = 0x1C;
constexpr std::uint32_t ArrayBit = 0x80000000U;

std::unexpected<XmbError> fail(XmbErrorCode code, std::size_t offset,
                               std::string detail) {
    return std::unexpected(XmbError{code, offset, std::move(detail)});
}

std::uint16_t u16(std::span<const std::byte> b, std::size_t at) {
    return std::uint16_t(std::to_integer<unsigned>(b[at]) |
                         (std::to_integer<unsigned>(b[at + 1]) << 8));
}
std::uint32_t u32(std::span<const std::byte> b, std::size_t at) {
    return std::uint32_t(u16(b, at)) | (std::uint32_t(u16(b, at + 2)) << 16);
}

bool known_kind(unsigned kind) {
    switch (kind) {
    case 0:
    case 1:
    case 4:
    case 6:
    case 10:
    case 12:
        return true;
    default:
        return false;
    }
}
std::uint32_t primitive_size(XmbKind kind) {
    switch (kind) {
    case XmbKind::int32:
    case XmbKind::single:
        return 4;
    case XmbKind::boolean:
    case XmbKind::byte:
    case XmbKind::string: // A character: strings are stored by reference.
        return 1;
    case XmbKind::structure:
        break;
    }
    return 0;
}
const char* kind_name(XmbKind kind) {
    switch (kind) {
    case XmbKind::structure:
        return "structure";
    case XmbKind::boolean:
        return "Boolean";
    case XmbKind::int32:
        return "Int32";
    case XmbKind::byte:
        return "Byte";
    case XmbKind::single:
        return "Single";
    case XmbKind::string:
        return "String";
    }
    return "?";
}

// Recursive validation of every value reachable from the root.
class Validator {
  public:
    Validator(const XmbDocument& document, std::span<const std::byte> bytes,
              const XmbReadLimits& limits)
        : document_(document), bytes_(bytes), limits_(limits) {}

    std::expected<void, XmbError> value(std::size_t type, std::size_t at,
                                        std::size_t depth) {
        if (depth > limits_.max_depth)
            return fail(XmbErrorCode::resource_limit, at,
                        "Value nesting exceeds the configured depth");
        if (++elements_ > limits_.max_elements)
            return fail(XmbErrorCode::resource_limit, at,
                        "Value count exceeds the configured limit");
        const auto& t = document_.types()[type];
        if (t.kind != XmbKind::structure) {
            if (at + primitive_size(t.kind) > bytes_.size())
                return fail(XmbErrorCode::truncated, at,
                            "Primitive value runs past the document");
            return {};
        }
        std::size_t p = at;
        for (const auto& m : t.members) {
            const auto storage = document_.member_storage(m);
            if (p + storage > bytes_.size())
                return fail(XmbErrorCode::truncated, p,
                            "Member '" + m.name + "' runs past the document");
            const auto& mt = document_.types()[m.type];
            std::expected<void, XmbError> r;
            if (m.array)
                r = array(m.type, p, depth + 1);
            else if (mt.kind == XmbKind::string)
                r = string(p);
            else
                r = value(m.type, p, depth + 1);
            if (!r)
                return r;
            p += storage;
        }
        return {};
    }

    std::expected<void, XmbError> array(std::size_t type, std::size_t at,
                                        std::size_t depth) {
        const auto count = u32(bytes_, at);
        const auto offset = u32(bytes_, at + 4);
        const auto& t = document_.types()[type];
        const std::uint64_t stride =
            t.kind == XmbKind::string ? 4 : t.element_size;
        const std::uint64_t first =
            std::uint64_t(document_.data_offset()) + offset;
        if (count == 0)
            return {};
        if (first + stride * count > bytes_.size())
            return fail(XmbErrorCode::invalid_data, at,
                        "Array runs past the document");
        if (t.kind != XmbKind::structure && t.kind != XmbKind::string) {
            elements_ += count;
            if (elements_ > limits_.max_elements)
                return fail(XmbErrorCode::resource_limit, at,
                            "Value count exceeds the configured limit");
            return {};
        }
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto p = std::size_t(first + stride * i);
            auto r = t.kind == XmbKind::string ? string(p)
                                               : value(type, p, depth + 1);
            if (!r)
                return r;
        }
        return {};
    }

    std::expected<void, XmbError> string(std::size_t at) {
        const std::uint64_t first =
            std::uint64_t(document_.data_offset()) + u32(bytes_, at);
        if (first >= bytes_.size())
            return fail(XmbErrorCode::invalid_data, at,
                        "String reference runs past the document");
        for (auto p = std::size_t(first); p < bytes_.size(); ++p)
            if (bytes_[p] == std::byte{0})
                return {};
        return fail(XmbErrorCode::invalid_data, at, "String is not terminated");
    }

  private:
    const XmbDocument& document_;
    std::span<const std::byte> bytes_;
    const XmbReadLimits& limits_;
    std::uint64_t elements_{};
};

} // namespace

std::uint32_t XmbDocument::member_storage(const XmbMember& m) const {
    if (m.array)
        return 8;
    const auto& t = types_[m.type];
    return t.kind == XmbKind::string ? 4 : t.element_size;
}

std::optional<std::size_t> XmbDocument::find_type(std::string_view name) const {
    for (std::size_t i = 0; i < types_.size(); ++i)
        if (types_[i].name == name)
            return i;
    return std::nullopt;
}

XmbNode XmbDocument::root() const {
    return XmbNode(this, root_type_, data_offset_, false, 0);
}

std::expected<XmbDocument, XmbError>
XmbDocument::parse(std::span<const std::byte> bytes, XmbReadLimits limits) {
    if (bytes.size() > limits.max_file_bytes)
        return fail(XmbErrorCode::resource_limit, 0,
                    "Document exceeds the configured size");
    if (bytes.size() < HeaderBytes)
        return fail(XmbErrorCode::truncated, 0, "XMBF header is truncated");
    if (std::memcmp(bytes.data(), "XMBF", 4) != 0)
        return fail(XmbErrorCode::invalid_header, 0, "Magic is not XMBF");
    if (u32(bytes, 4) != 0x00000101U)
        return fail(XmbErrorCode::unsupported_format, 4,
                    "Only XMBF version bytes 01 01 00 00 are read");
    const std::size_t strings = u32(bytes, 8);
    const std::size_t schema = u32(bytes, 12);
    const std::size_t data = u32(bytes, 16);
    if (strings != HeaderBytes || schema < strings || data < schema ||
        data > bytes.size() || schema % 4 != 0)
        return fail(XmbErrorCode::invalid_header, 8,
                    "Section offsets are out of order");
    XmbDocument doc;
    doc.schema_offset_ = schema;
    doc.data_offset_ = data;
    doc.opaque_header_word_ = u32(bytes, 20);

    const auto name_at =
        [&](std::uint32_t offset,
            std::size_t where) -> std::expected<std::string, XmbError> {
        const std::uint64_t first = std::uint64_t(strings) + offset;
        if (first >= schema)
            return fail(XmbErrorCode::invalid_schema, where,
                        "Name lies outside the string table");
        for (auto p = std::size_t(first); p < schema; ++p)
            if (bytes[p] == std::byte{0})
                return std::string(
                    reinterpret_cast<const char*>(bytes.data() + first),
                    p - std::size_t(first));
        return fail(XmbErrorCode::invalid_schema, where,
                    "Name is not terminated in the string table");
    };

    // Schema records.
    struct RawMember {
        std::string name;
        std::uint32_t type{};
        std::size_t at{};
    };
    std::vector<std::vector<RawMember>> raw;
    std::map<std::uint32_t, std::size_t> by_word;
    std::size_t members_total = 0;
    for (std::size_t at = schema; at < data;) {
        if (data - at < 8)
            return fail(XmbErrorCode::invalid_schema, at,
                        "Type record is truncated");
        if (doc.types_.size() >= limits.max_types)
            return fail(XmbErrorCode::resource_limit, at, "Too many types");
        XmbType t;
        t.word = std::uint32_t((at - schema) / 4);
        t.info = u16(bytes, at);
        t.half_size = u16(bytes, at + 2);
        auto name = name_at(u32(bytes, at + 4), at + 4);
        if (!name)
            return std::unexpected(name.error());
        t.name = std::move(*name);
        const unsigned kind = t.info & 0x0FU;
        if (!known_kind(kind))
            return fail(XmbErrorCode::unsupported_format, at,
                        "Unknown kind " + std::to_string(kind) + " of type " +
                            t.name);
        t.kind = XmbKind(kind);
        t.element_size = 2U * t.half_size + (t.info >> 15);
        const std::size_t count = (t.info & 0x7FFFU) >> 4;
        members_total += count;
        if (members_total > limits.max_members)
            return fail(XmbErrorCode::resource_limit, at, "Too many members");
        if (count * 8 > data - at - 8)
            return fail(XmbErrorCode::invalid_schema, at,
                        "Member records run past the schema");
        if ((t.kind == XmbKind::structure) != (count > 0))
            return fail(XmbErrorCode::invalid_schema, at,
                        "Type " + t.name +
                            ": only structures have members, and need them");
        if (t.kind != XmbKind::structure &&
            t.element_size != primitive_size(t.kind))
            return fail(XmbErrorCode::invalid_schema, at,
                        "Primitive " + t.name + " has an unexpected size");
        std::vector<RawMember> members;
        for (std::size_t i = 0; i < count; ++i) {
            const auto mo = at + 8 + 8 * i;
            auto member_name = name_at(u32(bytes, mo), mo);
            if (!member_name)
                return std::unexpected(member_name.error());
            members.push_back(
                {std::move(*member_name), u32(bytes, mo + 4), mo});
        }
        by_word.emplace(t.word, doc.types_.size());
        doc.types_.push_back(std::move(t));
        raw.push_back(std::move(members));
        at += 8 + 8 * count;
    }
    for (std::size_t i = 0; i < doc.types_.size(); ++i) {
        for (const auto& m : raw[i]) {
            const auto found = by_word.find(m.type & ~ArrayBit);
            if (found == by_word.end())
                return fail(XmbErrorCode::invalid_schema, m.at,
                            "Member '" + m.name + "' names no type record");
            doc.types_[i].members.push_back(
                {m.name, found->second, (m.type & ArrayBit) != 0});
        }
    }
    for (auto& t : doc.types_) {
        if (t.kind != XmbKind::structure)
            continue;
        std::uint64_t sum = 0;
        for (const auto& m : t.members)
            sum += doc.member_storage(m);
        if (sum != t.element_size)
            return fail(
                XmbErrorCode::invalid_schema, schema + std::size_t(t.word) * 4,
                "Structure " + t.name + " size disagrees with its members");
    }
    const auto root = by_word.find(u32(bytes, 24));
    if (root == by_word.end() ||
        doc.types_[root->second].kind != XmbKind::structure)
        return fail(XmbErrorCode::invalid_header, 24,
                    "Root type is not a structure record");
    doc.root_type_ = root->second;
    if (std::uint64_t(data) + doc.types_[doc.root_type_].element_size >
        bytes.size())
        return fail(XmbErrorCode::truncated, data,
                    "Root instance runs past the document");

    doc.bytes_.assign(bytes.begin(), bytes.end());
    Validator validator(doc, doc.bytes_, limits);
    if (auto checked = validator.value(doc.root_type_, data, 0); !checked)
        return std::unexpected(checked.error());
    return doc;
}

const XmbType& XmbNode::type() const { return document_->types_[type_]; }

std::expected<XmbNode, XmbError> XmbNode::at(std::size_t i) const {
    if (!array_)
        return fail(XmbErrorCode::type_mismatch, offset_,
                    "Element access on a value that is not an array");
    if (i >= count_)
        return fail(XmbErrorCode::index_out_of_range, offset_,
                    "Array index out of range");
    const auto& t = type();
    const std::size_t stride = t.kind == XmbKind::string ? 4 : t.element_size;
    return XmbNode(document_, type_, offset_ + stride * i, false, 0);
}

bool XmbNode::has_field(std::string_view name) const {
    if (array_ || type().kind != XmbKind::structure)
        return false;
    for (const auto& m : type().members)
        if (m.name == name)
            return true;
    return false;
}

std::expected<XmbNode, XmbError> XmbNode::field(std::string_view name) const {
    if (array_ || type().kind != XmbKind::structure)
        return fail(XmbErrorCode::type_mismatch, offset_,
                    "Field access on a value that is not a structure");
    std::size_t p = offset_;
    const std::span<const std::byte> b = document_->bytes_;
    for (const auto& m : type().members) {
        if (m.name == name) {
            if (m.array)
                return XmbNode(document_, m.type,
                               document_->data_offset_ + u32(b, p + 4), true,
                               u32(b, p));
            return XmbNode(document_, m.type, p, false, 0);
        }
        p += document_->member_storage(m);
    }
    return fail(XmbErrorCode::missing_field, offset_,
                "Structure " + type().name + " has no field " +
                    std::string(name));
}

namespace {
std::unexpected<XmbError> mismatch(const XmbNode& node, XmbKind wanted) {
    return fail(
        XmbErrorCode::type_mismatch, node.offset(),
        std::string("Value is ") +
            (node.is_array() ? "an array" : kind_name(node.type().kind)) +
            ", not " + kind_name(wanted));
}
} // namespace

std::expected<std::int32_t, XmbError> XmbNode::as_int32() const {
    if (array_ || type().kind != XmbKind::int32)
        return mismatch(*this, XmbKind::int32);
    return std::bit_cast<std::int32_t>(u32(document_->bytes_, offset_));
}
std::expected<float, XmbError> XmbNode::as_single() const {
    if (array_ || type().kind != XmbKind::single)
        return mismatch(*this, XmbKind::single);
    return std::bit_cast<float>(u32(document_->bytes_, offset_));
}
std::expected<std::uint8_t, XmbError> XmbNode::as_boolean() const {
    if (array_ || type().kind != XmbKind::boolean)
        return mismatch(*this, XmbKind::boolean);
    return std::to_integer<std::uint8_t>(document_->bytes_[offset_]);
}
std::expected<std::uint8_t, XmbError> XmbNode::as_byte() const {
    if (array_ || type().kind != XmbKind::byte)
        return mismatch(*this, XmbKind::byte);
    return std::to_integer<std::uint8_t>(document_->bytes_[offset_]);
}
std::expected<std::string_view, XmbError> XmbNode::as_string() const {
    if (array_ || type().kind != XmbKind::string)
        return mismatch(*this, XmbKind::string);
    const auto& b = document_->bytes_;
    const auto first = document_->data_offset_ + u32(b, offset_);
    std::size_t end = first;
    while (b[end] != std::byte{0}) // Terminator checked at parse.
        ++end;
    return std::string_view(reinterpret_cast<const char*>(b.data() + first),
                            end - first);
}
std::expected<std::span<const std::byte>, XmbError>
XmbNode::byte_array() const {
    if (!array_ || type().kind != XmbKind::byte)
        return fail(XmbErrorCode::type_mismatch, offset_,
                    "Value is not a Byte array");
    return std::span<const std::byte>(document_->bytes_)
        .subspan(count_ ? offset_ : 0, count_);
}

} // namespace tdur::assets
