#pragma once

// Release manifest of the launcher.
// Read only from the verified payload of a signed envelope. Every rule must
// hold, otherwise nothing is installed.

#include "tdur/launcher/basics.hpp"
#include "tdur/launcher/url_policy.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher {

inline constexpr std::string_view kProduct = "projet-oahu";
// Files that a version folder holds besides the manifest's own files.
inline constexpr std::string_view kEnvelopeFileName = "oahu-release.json";
inline constexpr std::string_view kMarkerFileName = ".oahu-version";
// Fixed places of the two programs the bootstrap relies on.
inline constexpr std::string_view kLauncherFileName = "tdur_launcher.exe";
inline constexpr std::string_view kBootstrapFileName = "ProjetOahu.exe";

// The programs, the player's manifest, the documents and the glyph packs of
// the player mode (icones/xbox and icones/playstation, 64 files).
inline constexpr std::size_t kMaxFiles = 128;
inline constexpr std::uint64_t kMaxFileBytes = 256ull * 1024 * 1024;
inline constexpr std::uint64_t kMaxTotalBytes = 512ull * 1024 * 1024;

struct ManifestFile {
    std::string path; // relative, '/' separated, see is_safe_release_path
    std::string asset;
    std::uint64_t size = 0;
    Sha256 sha256;
    std::string role;
    std::string machine;
};

struct GameFile {
    std::string path;
    std::uint64_t size = 0;
    Sha256 sha256;
};

struct GameEdition {
    std::string label;
    std::vector<GameFile> files;
};

struct TargetEntry {
    std::string id;
    std::string status; // available, unavailable, planned
    std::string reason;
    std::vector<GameEdition> editions;
};

struct ThirdPartyEntry {
    std::string name;
    std::string version;
    std::string license;
};

struct Manifest {
    std::uint64_t schema = 0;
    std::string channel;
    std::uint64_t sequence = 0;
    std::string issued_at;
    Version version;
    std::string tag;
    std::string source_commit;
    std::string notes_en;
    std::string notes_fr;
    std::string notes_url;
    std::string base_url;
    std::vector<ManifestFile> files;
    std::vector<TargetEntry> targets;
    std::vector<ThirdPartyEntry> third_party;
    bool game_copy_refresh = false;
    std::vector<Version> revoked;
};

// What a launcher build follows: one channel, compiled in.
struct ChannelPolicy {
    std::string name;
    // Where the newest envelope of the channel is fetched.
    std::string envelope_url;
    // base_url of a release must be download_prefix + tag + "/".
    std::string download_prefix;
    // notes_url, when given, must be notes_prefix + tag.
    std::string notes_prefix;
    // Name of the manifest member that holds the source commit.
    std::string source_commit_field;
    UrlMode url_mode = UrlMode::https_only;
};

struct ManifestRead {
    std::optional<Manifest> manifest;
    // "<stable code>: <detail>" when refused.
    std::string error;
};

ManifestRead read_manifest(std::span<const std::uint8_t> payload,
                           const ChannelPolicy& channel);

} // namespace tdur::launcher
