#pragma once

// Small building blocks of the launcher's update path: encodings, versions,
// digests and the rules for relative paths written by an update. New policy
// of the launcher, not a reconstructed routine.

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher {

// Base64url without padding, canonical form only (unused bits must be zero).
std::optional<std::vector<std::uint8_t>>
decode_base64url(std::string_view text);
std::string encode_base64url(std::span<const std::uint8_t> bytes);

std::optional<std::vector<std::uint8_t>> decode_hex(std::string_view text);
std::string encode_hex(std::span<const std::uint8_t> bytes);
// True when text has exactly `length` lowercase hexadecimal digits.
bool is_lower_hex(std::string_view text, std::size_t length);

std::string ascii_lower(std::string_view text);

struct Sha256 {
    std::array<std::uint8_t, 32> bytes{};
    friend bool operator==(const Sha256&, const Sha256&) = default;
};
std::optional<Sha256> parse_sha256(std::string_view lower_hex);
std::string to_hex(const Sha256& digest);

// MAJOR.MINOR.PATCH, each 0 to 999999, without leading zeros or suffix.
struct Version {
    std::uint32_t major = 0;
    std::uint32_t minor = 0;
    std::uint32_t patch = 0;
    friend auto operator<=>(const Version&, const Version&) = default;
};
std::optional<Version> parse_version(std::string_view text);
std::string to_string(const Version& version);

// One component of a relative path written by an update: [A-Za-z0-9._-],
// 1 to 64 characters, no leading dot (markers and "." or ".."), no trailing
// dot, no Windows device name (CON, NUL, COM1...), whatever the extension.
bool is_safe_component(std::string_view name);
// Up to four safe components separated by '/', 128 characters at most.
bool is_safe_relative_path(std::string_view path);
// The path of a file of a release (manifest files): as
// is_safe_relative_path, with '+' also admitted in its last name, for the
// glyph packs of the player mode (S-<hash>-LT+RT.rgba). Folders and the flat
// asset names of a release keep is_safe_component.
bool is_safe_release_path(std::string_view path);

#if defined(TDUR_LAUNCHER_FIXTURE)
// Test variants only: deliberate weaknesses selected by the environment
// variable TDUR_LAUNCHER_MUTANT, to prove that the end-to-end check notices
// each of them. Release builds compile none of them.
bool mutant_active(std::string_view name);
#endif

} // namespace tdur::launcher
