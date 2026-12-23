// XMBF reader: synthetic documents from tests/fixtures/xmb_fixture.hpp.
// Optional: --official-root <Euro/Bnk> parses, read-only, every XMBF
// document of the local banks (bank members and loose .xmb files).
#include "fixtures/xmb_fixture.hpp"
#include "tdur/assets/bank_archive.hpp"
#include "tdur/assets/xmb_document.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <string>

using namespace tdur::assets;
using tdur::fixtures::Bytes;
using tdur::fixtures::XmbBuilder;

namespace {
unsigned checks = 0;
unsigned failures = 0;
void check(bool value, const char* description) {
    ++checks;
    if (!value) {
        ++failures;
        std::cerr << "FAIL " << description << '\n';
    }
}

// Root { Name: String, Values: Single[], Items: Item[], Flag: Boolean,
//        Count: Int32, Raw: Byte[] }
// Item { Id: Int32, Where: Vec, Tags: String[] }   Vec { X, Y, Z: Single }
struct Sample {
    XmbBuilder b;
    std::uint32_t int32{}, string{}, boolean{}, single{}, byte{}, vec{}, item{},
        root{};
};
Sample sample_schema() {
    Sample s;
    auto& b = s.b;
    s.int32 = b.int32();
    s.string = b.string();
    s.boolean = b.boolean();
    s.byte = b.byte();
    s.single = b.single();
    s.vec = b.type("Vec", XmbBuilder::structure(3, 12), 6,
                   {{"X", s.single}, {"Y", s.single}, {"Z", s.single}});
    // Item: 4 + 12 + 8 = 24.
    s.item = b.type("Item", XmbBuilder::structure(3, 24), 12,
                    {{"Id", s.int32},
                     {"Where", s.vec},
                     {"Tags", s.string | XmbBuilder::Array}});
    // Root: 4 + 8 + 8 + 1 + 4 + 8 = 33 (odd).
    s.root = b.type("Root", XmbBuilder::structure(6, 33), 16,
                    {{"Name", s.string},
                     {"Values", s.single | XmbBuilder::Array},
                     {"Items", s.item | XmbBuilder::Array},
                     {"Flag", s.boolean},
                     {"Count", s.int32},
                     {"Raw", s.byte | XmbBuilder::Array}});
    b.root_word = s.root;
    return s;
}
Bytes sample_document() {
    auto s = sample_schema();
    auto& b = s.b;
    const auto name = b.hole();
    const auto values_count = b.hole();
    const auto values_at = b.hole();
    const auto items_count = b.hole();
    const auto items_at = b.hole();
    b.u8(1);
    b.i32(-7);
    const auto raw_count = b.hole();
    const auto raw_at = b.hole();
    b.patch(name, b.text("engine"));
    b.patch(values_count, 3);
    b.patch(values_at, b.data_size());
    b.f32(0.5f);
    b.f32(-2.0f);
    b.f32(1000.0f);
    b.patch(items_count, 2);
    b.patch(items_at, b.data_size());
    std::size_t tags[2][2]{};
    for (int i = 0; i < 2; ++i) {
        b.i32(10 + i);
        b.f32(float(i));
        b.f32(0.0f);
        b.f32(2.0f);
        tags[i][0] = b.hole();
        tags[i][1] = b.hole();
    }
    // Item 0: two tags; item 1: none.
    b.patch(tags[0][0], 2);
    const auto refs = b.data_size();
    b.patch(tags[0][1], refs);
    const auto r0 = b.hole();
    const auto r1 = b.hole();
    b.patch(r0, b.text("front"));
    b.patch(r1, b.text("left"));
    b.patch(raw_count, 4);
    b.patch(raw_at, b.data_size());
    for (const int v : {0x52, 0x49, 0x46, 0x46})
        b.u8(std::uint8_t(v));
    return b.build();
}

void reads() {
    const auto bytes = sample_document();
    const auto doc = XmbDocument::parse(bytes);
    check(bool(doc), "synthetic document parses");
    if (!doc) {
        std::cerr << doc.error().detail << " at " << doc.error().offset << '\n';
        return;
    }
    check(doc->types().size() == 8, "eight type records");
    check(doc->opaque_header_word() == 42, "opaque header word is kept");
    const auto root = doc->root();
    check(root.type().name == "Root" && root.type().element_size == 33,
          "root type and odd size (2 * half + bit 15)");
    const auto string_type = doc->find_type("String");
    check(string_type && doc->types()[*string_type].kind == XmbKind::string &&
              doc->types()[*string_type].element_size == 1,
          "String kind 12, element of one byte");
    check(root.field("Name") && root.field("Name")->as_string() == "engine",
          "string member");
    const auto values = root.field("Values");
    check(values && values->is_array() && values->size() == 3, "Single array");
    if (values && values->size() == 3)
        check(values->at(0)->as_single() == 0.5f &&
                  values->at(1)->as_single() == -2.0f &&
                  values->at(2)->as_single() == 1000.0f,
              "array elements in order");
    check(root.field("Flag")->as_boolean() == 1u &&
              root.field("Count")->as_int32() == -7,
          "Boolean and Int32 after packed members");
    const auto items = root.field("Items");
    check(items && items->size() == 2, "structure array");
    if (items && items->size() == 2) {
        const auto first = items->at(0);
        const auto second = items->at(1);
        check(first->field("Id")->as_int32() == 10 &&
                  second->field("Id")->as_int32() == 11,
              "structure elements at a 24-byte stride");
        check(second->field("Where")->field("X")->as_single() == 1.0f &&
                  second->field("Where")->field("Z")->as_single() == 2.0f,
              "nested structure member");
        const auto tags = first->field("Tags");
        check(tags && tags->size() == 2 &&
                  tags->at(0)->as_string() == "front" &&
                  tags->at(1)->as_string() == "left",
              "String array: four-byte references");
        check(second->field("Tags")->size() == 0, "empty array");
    }
    const auto raw = root.field("Raw");
    check(raw && raw->byte_array() && raw->byte_array()->size() == 4 &&
              (*raw->byte_array())[0] == std::byte{0x52},
          "Byte array as a span");
    check(root.has_field("Count") && !root.has_field("Missing"), "has_field");
    const auto missing = root.field("Missing");
    check(!missing && missing.error().code == XmbErrorCode::missing_field,
          "missing field is an error");
    const auto wrong = root.field("Count")->as_single();
    check(!wrong && wrong.error().code == XmbErrorCode::type_mismatch,
          "Int32 read as Single is a type mismatch");
    check(!values->as_single() && !root.at(0) && !values->field("X"),
          "array and structure accessors are not mixed");
    const auto past = values->at(3);
    check(!past && past.error().code == XmbErrorCode::index_out_of_range,
          "index past the array");
}

bool refused(const Bytes& b, XmbErrorCode code, XmbReadLimits limits = {}) {
    const auto doc = XmbDocument::parse(b, limits);
    if (doc) {
        std::cerr << "  accepted\n";
        return false;
    }
    if (doc.error().code != code)
        std::cerr << "  got " << int(doc.error().code) << ": "
                  << doc.error().detail << '\n';
    return doc.error().code == code;
}

std::uint32_t read32(const Bytes& b, std::size_t at) {
    return std::to_integer<std::uint32_t>(b[at]) |
           (std::to_integer<std::uint32_t>(b[at + 1]) << 8) |
           (std::to_integer<std::uint32_t>(b[at + 2]) << 16) |
           (std::to_integer<std::uint32_t>(b[at + 3]) << 24);
}
void write32(Bytes& b, std::size_t at, std::uint32_t v) {
    for (int i = 0; i < 4; ++i)
        b[at + std::size_t(i)] = std::byte((v >> (8 * i)) & 0xff);
}

// Single-structure documents for the schema refusals.
Bytes one_struct(std::uint16_t info, std::uint16_t half,
                 std::vector<std::pair<std::string, std::uint32_t>> members,
                 std::uint32_t primitive_info = 0x0004,
                 std::uint16_t primitive_half = 2) {
    XmbBuilder b;
    const auto p = b.type("P", std::uint16_t(primitive_info), primitive_half);
    for (auto& m : members)
        if (m.second == 0xFFFF)
            m.second = p;
    b.root_word = b.type("R", info, half, members);
    for (int i = 0; i < 16; ++i)
        b.u8(0);
    return b.build();
}

void refusals() {
    const auto good = sample_document();
    Bytes magic = good;
    magic[0] = std::byte{'Y'};
    check(refused(magic, XmbErrorCode::invalid_header), "magic");
    Bytes version = good;
    version[5] = std::byte{2};
    check(refused(version, XmbErrorCode::unsupported_format), "version");
    Bytes order = good;
    write32(order, 12, read32(good, 16) + 4);
    check(refused(order, XmbErrorCode::invalid_header),
          "schema after the data");
    check(refused(Bytes(10), XmbErrorCode::truncated), "short header");
    Bytes root = good;
    write32(root, 24, 1);
    check(refused(root, XmbErrorCode::invalid_header),
          "root word inside a record");
    Bytes primitive_root = good;
    write32(primitive_root, 24, 0);
    check(refused(primitive_root, XmbErrorCode::invalid_header),
          "root on a primitive");
    // Data: array past the end. Values count is the second u32 of root.
    const std::size_t data = read32(good, 16);
    Bytes array_past = good;
    write32(array_past, data + 4, 1000);
    check(refused(array_past, XmbErrorCode::invalid_data), "array past end");
    Bytes string_past = good;
    write32(string_past, data, 0x10000);
    check(refused(string_past, XmbErrorCode::invalid_data),
          "string reference past end");
    Bytes unterminated = good;
    unterminated.back() = std::byte{0x41};
    // The last bytes are the Byte array; point Name at them instead.
    write32(unterminated, data, std::uint32_t(good.size() - data - 1));
    check(refused(unterminated, XmbErrorCode::invalid_data),
          "unterminated string");

    check(refused(one_struct(XmbBuilder::structure(1, 4), 2, {{"a", 0xFFFF}},
                             0x0003, 2),
                  XmbErrorCode::unsupported_format),
          "unknown kind 3");
    check(refused(one_struct(XmbBuilder::structure(1, 4), 2, {{"a", 0xFFFF}},
                             0x0004, 3),
                  XmbErrorCode::invalid_schema),
          "Int32 of six bytes");
    check(refused(one_struct(XmbBuilder::structure(1, 6), 3, {{"a", 0xFFFF}}),
                  XmbErrorCode::invalid_schema),
          "structure size disagrees with its members");
    check(refused(one_struct(XmbBuilder::structure(1, 4), 2, {{"a", 7}}),
                  XmbErrorCode::invalid_schema),
          "member type is not a record start");
    check(refused(one_struct(0, 0, {}), XmbErrorCode::invalid_schema),
          "structure without members");
    {
        XmbBuilder b;
        const auto p = b.int32();
        b.type("Bad", 0x0014, 2, {{"x", p}}); // Int32 kind with a member.
        b.root_word = b.type("R", XmbBuilder::structure(1, 4), 2, {{"a", p}});
        for (int i = 0; i < 8; ++i)
            b.u8(0);
        check(refused(b.build(), XmbErrorCode::invalid_schema),
              "primitive with members");
    }
    {
        // Self-containing structure: sizes agree, nesting never ends.
        XmbBuilder b;
        const auto self = b.next_word();
        b.root_word =
            b.type("Loop", XmbBuilder::structure(1, 8), 4, {{"next", self}});
        for (int i = 0; i < 16; ++i)
            b.u8(0);
        check(refused(b.build(), XmbErrorCode::resource_limit),
              "endless nesting stops at the depth limit");
    }
    XmbReadLimits elements;
    elements.max_elements = 4;
    check(refused(good, XmbErrorCode::resource_limit, elements),
          "element budget");
    XmbReadLimits size;
    size.max_file_bytes = 32;
    check(refused(good, XmbErrorCode::resource_limit, size), "size limit");
    Bytes name = good;
    write32(name, 0x1C + (read32(good, 12) - 0x1C) + 4, 0xFFFF);
    check(refused(name, XmbErrorCode::invalid_schema),
          "type name outside the string table");
}

void official(const std::filesystem::path& root) {
    std::size_t documents = 0, refused_documents = 0;
    std::map<std::string, std::size_t> roots;
    const auto parse = [&](std::span<const std::byte> bytes,
                           const std::string& where) {
        ++documents;
        const auto doc = XmbDocument::parse(bytes);
        if (!doc) {
            ++refused_documents;
            std::cerr << where << ": " << doc.error().detail << '\n';
            return;
        }
        roots[doc->root().type().name]++;
    };
    for (const auto& entry :
         std::filesystem::recursive_directory_iterator(root)) {
        if (!entry.is_regular_file())
            continue;
        const auto ext = entry.path().extension().string();
        if (ext == ".xmb") {
            std::ifstream in(entry.path(), std::ios::binary);
            const std::vector<char> raw((std::istreambuf_iterator<char>(in)),
                                        std::istreambuf_iterator<char>());
            parse(std::as_bytes(std::span(raw)),
                  entry.path().filename().string());
        } else if (ext == ".bnk") {
            const auto bank = BankArchive::read_file(entry.path());
            if (!bank)
                continue;
            for (std::size_t i = 0; i < bank->entries().size(); ++i) {
                const auto stored = bank->stored_bytes(i);
                if (stored && stored->size() >= 4 &&
                    std::memcmp(stored->data(), "XMBF", 4) == 0)
                    parse(*stored, entry.path().filename().string() + " " +
                                       bank->entries()[i].name);
            }
        }
    }
    std::cout << "official XMBF documents " << documents << ", refused "
              << refused_documents << '\n';
    for (const auto& [name, n] : roots)
        std::cout << "  root " << name << ": " << n << '\n';
    check(documents > 0 && refused_documents == 0,
          "every official XMBF document parses");
}
} // namespace

int main(int argc, char** argv) {
    reads();
    refusals();
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--official-root")
            official(argv[i + 1]);
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
