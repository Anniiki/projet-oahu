#include "tdur/launcher/trusted_keys.hpp"

#include <cstdint>

namespace tdur::launcher {
namespace {

// Public channel key (BCRYPT_ECCPUBLIC_BLOB, P-256). Its private part lives,
// not exportable, in the key store of the publishing account and never in a
// file. The identifier is the first 8 bytes of SHA-256 of this blob.
constexpr std::uint8_t kPublicChannel2026a[] = {
    0x45, 0x43, 0x53, 0x31, 0x20, 0x00, 0x00, 0x00, 0x0a, 0x2a, 0xd7, 0xb5,
    0xa8, 0xae, 0xd7, 0x80, 0x11, 0x19, 0x96, 0x02, 0xae, 0x48, 0xb4, 0xa5,
    0x77, 0x9d, 0xc6, 0x50, 0xb2, 0xde, 0xd4, 0xda, 0x2e, 0x9b, 0xf7, 0xca,
    0x27, 0x9c, 0xdd, 0xb3, 0x6d, 0xe1, 0x15, 0x90, 0x93, 0x1f, 0x1f, 0x8c,
    0x50, 0x72, 0xe5, 0xba, 0xce, 0x8a, 0x03, 0x26, 0x0a, 0x9b, 0x5e, 0xe6,
    0x06, 0xb0, 0x9e, 0xec, 0x18, 0xbd, 0x2d, 0x67, 0x00, 0xef, 0xf2, 0x71,
};

const TrustedKey kKeys[] = {
    {"9071460597fc372d", "public", kPublicChannel2026a},
};

} // namespace

ChannelPolicy compiled_channel() {
    ChannelPolicy channel;
    channel.name = "public";
    // Not releases/latest: that address never serves a pre-release, and the
    // player releases are pre-releases. The release tagged player-updates
    // only carries the envelope of the newest version.
    channel.envelope_url = "https://github.com/Anniiki/projet-oahu/releases/"
                           "download/player-updates/oahu-public.json";
    channel.download_prefix =
        "https://github.com/Anniiki/projet-oahu/releases/download/";
    channel.notes_prefix =
        "https://github.com/Anniiki/projet-oahu/releases/tag/";
    channel.source_commit_field = "public_source_commit";
    channel.url_mode = UrlMode::https_only;
    return channel;
}

std::span<const TrustedKey> compiled_keys() { return kKeys; }

} // namespace tdur::launcher
