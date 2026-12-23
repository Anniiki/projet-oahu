#include "tdur/launcher/basics.hpp"

#include <charconv>
#include <system_error>

namespace tdur::launcher {
namespace {

constexpr std::string_view kBase64Url =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

int sextet(char c) {
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '-')
        return 62;
    if (c == '_')
        return 63;
    return -1;
}

int hex_digit(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

bool is_ascii_alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9');
}

bool is_device_name(std::string_view component) {
    const auto stem = ascii_lower(component.substr(0, component.find('.')));
    for (const std::string_view name : {"con", "prn", "aux", "nul"}) {
        if (stem == name)
            return true;
    }
    return stem.size() == 4 &&
           (stem.starts_with("com") || stem.starts_with("lpt")) &&
           stem[3] >= '0' && stem[3] <= '9';
}

std::optional<std::uint32_t> parse_version_part(std::string_view text) {
    if (text.empty() || text.size() > 6)
        return std::nullopt;
    if (text.size() > 1 && text[0] == '0')
        return std::nullopt;
    std::uint32_t value = 0;
    const auto [end, error] =
        std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size())
        return std::nullopt;
    return value;
}

} // namespace

std::optional<std::vector<std::uint8_t>>
decode_base64url(std::string_view text) {
    if (text.size() % 4 == 1)
        return std::nullopt;
    std::vector<std::uint8_t> out;
    out.reserve(text.size() * 3 / 4);
    std::uint32_t buffer = 0;
    int bits = 0;
    for (const char c : text) {
        const int value = sextet(c);
        if (value < 0)
            return std::nullopt;
        buffer = (buffer << 6) | static_cast<std::uint32_t>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>((buffer >> bits) & 0xFF));
        }
    }
    if (bits > 0 && (buffer & ((1u << bits) - 1u)) != 0)
        return std::nullopt;
    return out;
}

std::string encode_base64url(std::span<const std::uint8_t> bytes) {
    std::string out;
    out.reserve((bytes.size() * 4 + 2) / 3);
    std::uint32_t buffer = 0;
    int bits = 0;
    for (const auto byte : bytes) {
        buffer = (buffer << 8) | byte;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            out.push_back(kBase64Url[(buffer >> bits) & 0x3F]);
        }
    }
    if (bits > 0)
        out.push_back(kBase64Url[(buffer << (6 - bits)) & 0x3F]);
    return out;
}

std::optional<std::vector<std::uint8_t>> decode_hex(std::string_view text) {
    if (text.size() % 2 != 0)
        return std::nullopt;
    std::vector<std::uint8_t> out;
    out.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const int high = hex_digit(text[i]);
        const int low = hex_digit(text[i + 1]);
        if (high < 0 || low < 0)
            return std::nullopt;
        out.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return out;
}

std::string encode_hex(std::span<const std::uint8_t> bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const auto byte : bytes) {
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 0xF]);
    }
    return out;
}

bool is_lower_hex(std::string_view text, std::size_t length) {
    if (text.size() != length)
        return false;
    for (const char c : text) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    }
    return true;
}

std::string ascii_lower(std::string_view text) {
    std::string out(text);
    for (auto& c : out) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::optional<Sha256> parse_sha256(std::string_view lower_hex) {
    if (!is_lower_hex(lower_hex, 64))
        return std::nullopt;
    const auto bytes = decode_hex(lower_hex);
    if (!bytes || bytes->size() != 32)
        return std::nullopt;
    Sha256 digest;
    for (std::size_t i = 0; i < 32; ++i)
        digest.bytes[i] = (*bytes)[i];
    return digest;
}

std::string to_hex(const Sha256& digest) { return encode_hex(digest.bytes); }

std::optional<Version> parse_version(std::string_view text) {
    const auto first = text.find('.');
    if (first == std::string_view::npos)
        return std::nullopt;
    const auto second = text.find('.', first + 1);
    if (second == std::string_view::npos ||
        text.find('.', second + 1) != std::string_view::npos)
        return std::nullopt;
    const auto major = parse_version_part(text.substr(0, first));
    const auto minor =
        parse_version_part(text.substr(first + 1, second - first - 1));
    const auto patch = parse_version_part(text.substr(second + 1));
    if (!major || !minor || !patch)
        return std::nullopt;
    return Version{*major, *minor, *patch};
}

std::string to_string(const Version& version) {
    return std::to_string(version.major) + "." + std::to_string(version.minor) +
           "." + std::to_string(version.patch);
}

namespace {

// is_safe_component, with '+' also admitted when plus is set.
bool safe_name(std::string_view name, bool plus) {
    if (name.empty() || name.size() > 64)
        return false;
    if (name.front() == '.' || name.back() == '.')
        return false;
    for (const char c : name) {
        if (!is_ascii_alnum(c) && c != '.' && c != '_' && c != '-' &&
            !(plus && c == '+'))
            return false;
    }
    return !is_device_name(name);
}

// Up to four safe names separated by '/', 128 characters at most; '+' in
// the last name only when plus_in_name is set.
bool safe_path(std::string_view path, bool plus_in_name) {
#if defined(TDUR_LAUNCHER_FIXTURE)
    if (mutant_active("accept-unsafe-path") &&
        path.find("..") != std::string_view::npos)
        return true;
#endif
    if (path.empty() || path.size() > 128)
        return false;
    std::size_t count = 0;
    std::size_t start = 0;
    for (;;) {
        const auto slash = path.find('/', start);
        const bool last = slash == std::string_view::npos;
        const auto part =
            path.substr(start, last ? std::string_view::npos : slash - start);
        if (!safe_name(part, plus_in_name && last) || ++count > 4)
            return false;
        if (last)
            return true;
        start = slash + 1;
    }
}

} // namespace

bool is_safe_component(std::string_view name) { return safe_name(name, false); }

bool is_safe_relative_path(std::string_view path) {
    return safe_path(path, false);
}

bool is_safe_release_path(std::string_view path) {
    return safe_path(path, true);
}

} // namespace tdur::launcher
