// Contract tests of the launcher's update core: strict JSON,
// encodings, versions, path and address rules, signed envelope, manifest
// rules, installation state, trial decisions, offers, plans and the file
// helpers. CNG is exercised with a throw-away key made by the test.

#include "tdur/game/installation.hpp"
#include "tdur/launcher/basics.hpp"
#include "tdur/launcher/envelope.hpp"
#include "tdur/launcher/game_folder.hpp"
#include "tdur/launcher/install_root.hpp"
#include "tdur/launcher/install_state.hpp"
#include "tdur/launcher/json.hpp"
#include "tdur/launcher/manifest.hpp"
#include "tdur/launcher/platform.hpp"
#include "tdur/launcher/player.hpp"
#include "tdur/launcher/trusted_keys.hpp"
#include "tdur/launcher/uninstall.hpp"
#include "tdur/launcher/url_policy.hpp"

#include <windows.h>

#include <bcrypt.h>
#include <sddl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace tdur::launcher;
namespace fs = std::filesystem;

int failures = 0;
int checks = 0;

void expect(bool ok, const char* label) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s\n", label);
    }
}

std::span<const std::uint8_t> bytes_of(std::string_view text) {
    return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

// ---------------------------------------------------------------- JSON

void test_json() {
    const auto good = json::parse(
        "{\"a\": [1, 2.5, -3e2, true, false, null], \"b\": {\"c\": \"d\"}}");
    expect(good.value.has_value(), "json: nested document");
    expect(json::find(*good.value, "b") != nullptr, "json: find member");
    expect(!json::parse("{\"a\": 1, \"a\": 2}").value, "json: duplicate name");
    expect(!json::parse("[1, 2,]").value, "json: trailing comma");
    expect(!json::parse("{\"a\": 01}").value, "json: leading zero");
    expect(!json::parse("\"a\tb\"").value, "json: raw control character");
    expect(!json::parse("\"\xC0\x80\"").value, "json: overlong UTF-8");
    expect(!json::parse("\"\xED\xA0\x80\"").value, "json: UTF-8 surrogate");
    expect(!json::parse("\"\xF5\x80\x80\x80\"").value,
           "json: UTF-8 beyond U+10FFFF");
    const auto pair = json::parse("\"\\ud83d\\ude00\"");
    expect(pair.value && pair.value->text == "\xF0\x9F\x98\x80",
           "json: escaped surrogate pair");
    expect(!json::parse("\"\\ud83d\"").value, "json: lone high surrogate");
    expect(!json::parse("\"\\ude00\"").value, "json: lone low surrogate");
    expect(!json::parse("\"\\u0000\"").value, "json: escaped NUL");
    expect(!json::parse("\xEF\xBB\xBF{}").value, "json: byte order mark");
    expect(!json::parse("{} x").value, "json: trailing data");
    // Depth counts values: the root is level 1, so [[1]] has three levels.
    expect(!json::parse("[[[1]]]", {1024, 3}).value, "json: depth limit");
    expect(json::parse("[[1]]", {1024, 3}).value.has_value(),
           "json: depth within limit");
    expect(!json::parse("[1]", {2, 16}).value, "json: size limit");
    const auto numbers =
        json::parse("[0, 7, 18446744073709551615, 18446744073709551616, "
                    "1.0, -1, 1e3]");
    expect(numbers.value.has_value(), "json: numbers parse");
    const auto& items = numbers.value->items;
    expect(json::as_unsigned(items[0]) == std::optional<std::uint64_t>(0),
           "json: unsigned zero");
    expect(json::as_unsigned(items[1]) == std::optional<std::uint64_t>(7),
           "json: unsigned seven");
    expect(json::as_unsigned(items[2]).has_value(), "json: unsigned maximum");
    expect(!json::as_unsigned(items[3]), "json: unsigned overflow");
    expect(!json::as_unsigned(items[4]), "json: fraction is not unsigned");
    expect(!json::as_unsigned(items[5]), "json: negative is not unsigned");
    expect(!json::as_unsigned(items[6]), "json: exponent is not unsigned");
    expect(json::quote("a\"b\\c\n\x01") == "\"a\\\"b\\\\c\\n\\u0001\"",
           "json: quote escapes");
}

// ------------------------------------------------------- encodings, version

void test_encodings() {
    for (std::size_t length = 0; length < 40; ++length) {
        std::vector<std::uint8_t> data(length);
        for (std::size_t i = 0; i < length; ++i)
            data[i] = static_cast<std::uint8_t>(i * 37 + 11);
        const auto text = encode_base64url(data);
        const auto back = decode_base64url(text);
        expect(back && *back == data, "base64url: round trip");
    }
    expect(!decode_base64url("QQ=="), "base64url: padding refused");
    expect(!decode_base64url("QR"), "base64url: non-canonical refused");
    expect(decode_base64url("QQ").has_value(), "base64url: canonical accepted");
    expect(!decode_base64url("Q"), "base64url: impossible length");
    expect(!decode_base64url("QQ+/"), "base64url: standard alphabet refused");
    expect(encode_hex(std::vector<std::uint8_t>{0x00, 0xAB, 0xFF}) == "00abff",
           "hex: encode");
    expect(!decode_hex("abc"), "hex: odd length");
    expect(is_lower_hex("00ab", 4) && !is_lower_hex("00AB", 4),
           "hex: lowercase only");
    const auto version = parse_version("1.20.300");
    expect(version && version->major == 1 && version->minor == 20 &&
               version->patch == 300,
           "version: parse");
    expect(!parse_version("01.2.3"), "version: leading zero");
    expect(!parse_version("1.2"), "version: two parts");
    expect(!parse_version("1.2.3.4"), "version: four parts");
    expect(!parse_version("1.2.3-beta"), "version: suffix");
    expect(!parse_version("1.2.1000000"), "version: too large");
    expect(*parse_version("0.10.0") > *parse_version("0.9.9"),
           "version: ordering");
    expect(to_string(*parse_version("0.1.0")) == "0.1.0", "version: text");
}

// ---------------------------------------------------------- paths, addresses

void test_paths() {
    expect(is_safe_relative_path("tdur_launcher.exe"), "path: plain file");
    expect(is_safe_relative_path("glyphs/xbox/a-1.png"), "path: subfolders");
    expect(!is_safe_relative_path("../evil.exe"), "path: parent");
    expect(!is_safe_relative_path("a/../b"), "path: inner parent");
    expect(!is_safe_relative_path("./a"), "path: current folder");
    expect(!is_safe_relative_path(".oahu-version"), "path: leading dot");
    expect(!is_safe_relative_path("a."), "path: trailing dot");
    expect(!is_safe_relative_path("a\\b"), "path: backslash");
    expect(!is_safe_relative_path("a:b"), "path: stream separator");
    expect(!is_safe_relative_path("C:/a"), "path: drive");
    expect(!is_safe_relative_path("/a"), "path: absolute");
    expect(!is_safe_relative_path("a//b"), "path: empty component");
    expect(!is_safe_relative_path("con"), "path: device name");
    expect(!is_safe_relative_path("NUL.txt"), "path: device name with dot");
    expect(!is_safe_relative_path("docs/com1.dat"), "path: COM1");
    expect(!is_safe_relative_path("lpt9"), "path: LPT9");
    expect(is_safe_relative_path("console.txt"), "path: not a device name");
    expect(!is_safe_relative_path("a/b/c/d/e"), "path: five components");
    expect(!is_safe_relative_path(std::string(129, 'a')), "path: too long");
    expect(!is_safe_relative_path("caf\xC3\xA9"), "path: non-ASCII");
    // The glyph packs of the player mode: '+' in a release file's
    // name, never in a folder, an asset or another path.
    expect(is_safe_release_path("icones/xbox/S-54ad4bbd-LT+RT.rgba"),
           "release path: '+' in the file name");
    expect(is_safe_release_path("tdur_launcher.exe"),
           "release path: plain file");
    expect(!is_safe_release_path("icones+/xbox/a.rgba"),
           "release path: '+' in a folder");
    expect(!is_safe_release_path("../LT+RT.rgba"), "release path: parent");
    expect(!is_safe_release_path("a/b/c/d/LT+RT"),
           "release path: five components");
    expect(!is_safe_release_path("icones/xbox/.LT+RT"),
           "release path: leading dot");
    expect(!is_safe_release_path("icones/xbox/LT RT.rgba"),
           "release path: space");
    expect(!is_safe_relative_path("icones/xbox/S-54ad4bbd-LT+RT.rgba"),
           "path: '+' outside a release");
    expect(!is_safe_component("LT+RT.rgba"), "component: '+'");
}

void test_urls() {
    const auto https = parse_url("https://github.com/A/b/releases/x.json",
                                 UrlMode::https_only);
    expect(https && https->host == "github.com" && https->port == 443 &&
               https->target == "/A/b/releases/x.json",
           "url: https");
    expect(!parse_url("http://github.com/x", UrlMode::https_only),
           "url: http refused");
    expect(!parse_url("http://127.0.0.1:8080/x", UrlMode::https_only),
           "url: loopback http refused in release mode");
    // The release core never accepts http, whatever the mode: only the test
    // variants compile the local test server's address.
    expect(
        !parse_url("http://127.0.0.1:8080/x", UrlMode::https_or_loopback_http),
        "url: no http at all in the release core");
    const auto with_port =
        parse_url("https://example.org:8443/x", UrlMode::https_only);
    expect(with_port && with_port->port == 8443, "url: explicit port");
    expect(
        !parse_url("http://localhost:8080/x", UrlMode::https_or_loopback_http),
        "url: other http host refused in test mode");
    expect(!parse_url("https://fixture@example.invalid/x", UrlMode::https_only),
           "url: user information");
    expect(!parse_url("https://1.2.3.4/x", UrlMode::https_only),
           "url: IP address");
    expect(!parse_url("https://github.com", UrlMode::https_only),
           "url: no path");
    expect(!parse_url("https://github.com/a b", UrlMode::https_only),
           "url: space");
    expect(!parse_url("https://github.com/a#b", UrlMode::https_only),
           "url: fragment");
    expect(!parse_url("https://github.com:0/a", UrlMode::https_only),
           "url: port zero");
    expect(!parse_url("https://github.com:65536/a", UrlMode::https_only),
           "url: port too large");
    expect(parse_url("https://objects.githubusercontent.com/a/b?X-Amz=1&y=2",
                     UrlMode::https_only)
               .has_value(),
           "url: signed storage address");
    const auto relative =
        resolve_redirect(*https, "/other/path", UrlMode::https_only);
    expect(relative && relative->host == "github.com" &&
               relative->target == "/other/path",
           "url: relative redirect");
    expect(
        !resolve_redirect(*https, "http://github.com/x", UrlMode::https_only),
        "url: redirect to http refused");
    expect(!resolve_redirect(*https, "//evil.org/x", UrlMode::https_only),
           "url: protocol-relative redirect refused");
    expect(to_string(*with_port) == "https://example.org:8443/x",
           "url: text form");
}

// --------------------------------------------------------- signed envelope

struct FakeVerifier final : SignatureVerifier {
    bool answer = true;
    mutable int calls = 0;
    bool verify(std::span<const std::uint8_t>, std::span<const std::uint8_t>,
                std::span<const std::uint8_t>) const override {
        ++calls;
        return answer;
    }
};

std::string field_envelope(std::string_view format, std::string_view key_id,
                           std::string_view algorithm, std::string_view payload,
                           std::string_view signature) {
    return "{\"format\": " + json::quote(format) +
           ", \"key_id\": " + json::quote(key_id) +
           ", \"algorithm\": " + json::quote(algorithm) +
           ", \"payload\": " + json::quote(payload) +
           ", \"signature\": " + json::quote(signature) + "}";
}

void test_envelope() {
    const std::vector<std::uint8_t> payload = {'{', '}'};
    const std::vector<std::uint8_t> signature(64, 7);
    const std::string key_id = "0123456789abcdef";
    const std::string text = write_envelope(key_id, payload, signature);
    const auto parsed = parse_envelope(text);
    expect(parsed.status == EnvelopeStatus::ok &&
               parsed.envelope.payload == payload &&
               parsed.envelope.signature == signature &&
               parsed.envelope.key_id == key_id,
           "envelope: round trip");
    const std::string p = encode_base64url(payload);
    const std::string s = encode_base64url(signature);
    expect(parse_envelope(field_envelope("oahu-signed/2", key_id,
                                         kEnvelopeAlgorithm, p, s))
                   .status == EnvelopeStatus::unknown_format,
           "envelope: unknown format");
    expect(
        parse_envelope(field_envelope(kEnvelopeFormat, key_id, "ED25519", p, s))
                .status == EnvelopeStatus::unknown_algorithm,
        "envelope: unknown algorithm");
    expect(parse_envelope(field_envelope(kEnvelopeFormat, "0123456789ABCDEF",
                                         kEnvelopeAlgorithm, p, s))
                   .status == EnvelopeStatus::bad_key_id,
           "envelope: uppercase key identifier");
    expect(parse_envelope(field_envelope(kEnvelopeFormat, key_id,
                                         kEnvelopeAlgorithm, p + "=", s))
                   .status == EnvelopeStatus::bad_encoding,
           "envelope: padded payload");
    expect(parse_envelope(
               field_envelope(kEnvelopeFormat, key_id, kEnvelopeAlgorithm, p,
                              encode_base64url(std::vector<std::uint8_t>(63))))
                   .status == EnvelopeStatus::bad_signature_size,
           "envelope: short signature");
    expect(parse_envelope(field_envelope(kEnvelopeFormat, key_id,
                                         kEnvelopeAlgorithm, "", s))
                   .status == EnvelopeStatus::bad_payload_size,
           "envelope: empty payload");
    std::string extra = text;
    extra.insert(1, "\"x\": 1, ");
    expect(parse_envelope(extra).status == EnvelopeStatus::bad_shape,
           "envelope: extra member");
    expect(parse_envelope("[]").status == EnvelopeStatus::not_json,
           "envelope: not an object");
    expect(parse_envelope(std::string(kMaxEnvelopeBytes + 1, ' ')).status ==
               EnvelopeStatus::too_large,
           "envelope: too large");

    const std::vector<std::uint8_t> blob(kPublicBlobBytes, 1);
    const TrustedKey keys[] = {{key_id, "public", blob}};
    FakeVerifier verifier;
    expect(verify_envelope(parsed.envelope, keys, "public", verifier) ==
               EnvelopeStatus::ok,
           "envelope: trusted key verifies");
    expect(verify_envelope(parsed.envelope, keys, "other", verifier) ==
               EnvelopeStatus::unknown_key,
           "envelope: key of another channel");
    expect(verify_envelope(parsed.envelope, {}, "public", verifier) ==
               EnvelopeStatus::unknown_key,
           "envelope: empty key table");
    verifier.answer = false;
    expect(verify_envelope(parsed.envelope, keys, "public", verifier) ==
               EnvelopeStatus::signature_mismatch,
           "envelope: signature mismatch");
}

void test_cng_signature() {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_KEY_HANDLE key = nullptr;
    bool ready =
        BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_ECDSA_P256_ALGORITHM,
                                    nullptr, 0) >= 0 &&
        BCryptGenerateKeyPair(algorithm, &key, 256, 0) >= 0 &&
        BCryptFinalizeKeyPair(key, 0) >= 0;
    std::vector<std::uint8_t> blob(kPublicBlobBytes);
    ULONG size = 0;
    ready = ready &&
            BCryptExportKey(key, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob.data(),
                            static_cast<ULONG>(blob.size()), &size, 0) >= 0 &&
            size == kPublicBlobBytes;
    expect(ready, "cng: throw-away key");
    if (!ready)
        return;
    const std::string message = "manifest bytes";
    auto digest = sha256_of(message);
    std::vector<std::uint8_t> signature(kSignatureBytes);
    ready =
        BCryptSignHash(key, nullptr, digest.bytes.data(), 32, signature.data(),
                       static_cast<ULONG>(signature.size()), &size, 0) >= 0 &&
        size == kSignatureBytes;
    expect(ready, "cng: signature made");
    const CngVerifier verifier;
    expect(verifier.verify(blob, bytes_of(message), signature),
           "cng: signature verifies");
    expect(!verifier.verify(blob, bytes_of("manifest bytez"), signature),
           "cng: other message refused");
    auto flipped = signature;
    flipped[10] ^= 0x01;
    expect(!verifier.verify(blob, bytes_of(message), flipped),
           "cng: altered signature refused");
    auto wrong_magic = blob;
    wrong_magic[0] ^= 0x01;
    expect(!verifier.verify(wrong_magic, bytes_of(message), signature),
           "cng: blob of another kind refused");
    expect(is_key_id(key_id_of(blob)), "cng: key identifier form");
    BCryptDestroyKey(key);
    BCryptCloseAlgorithmProvider(algorithm, 0);
}

// The keys compiled into the launcher: each one is a P-256 public blob that
// CNG imports, for the compiled channel, named by its own digest.
void test_compiled_keys() {
    const auto keys = compiled_keys();
    const auto channel = compiled_channel();
    expect(!keys.empty(), "keys: a key is compiled for the channel");
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    const bool opened =
        BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_ECDSA_P256_ALGORITHM,
                                    nullptr, 0) >= 0;
    bool consistent = opened;
    for (const auto& key : keys) {
        consistent = consistent && key.channel == channel.name &&
                     key.public_blob.size() == kPublicBlobBytes &&
                     key_id_of(key.public_blob) == key.key_id;
        BCRYPT_KEY_HANDLE handle = nullptr;
        std::vector<std::uint8_t> blob(key.public_blob.begin(),
                                       key.public_blob.end());
        const bool imported =
            opened && BCryptImportKeyPair(
                          algorithm, nullptr, BCRYPT_ECCPUBLIC_BLOB, &handle,
                          blob.data(), static_cast<ULONG>(blob.size()), 0) >= 0;
        if (imported)
            BCryptDestroyKey(handle);
        consistent = consistent && imported;
    }
    if (opened)
        BCryptCloseAlgorithmProvider(algorithm, 0);
    expect(consistent, "keys: blobs import and match their identifiers");
    expect(channel.url_mode == UrlMode::https_only &&
               channel.envelope_url.starts_with(channel.download_prefix.substr(
                   0, channel.download_prefix.size() - 9)),
           "keys: the compiled channel is https and in one repository");
    // GitHub answers releases/latest with the newest normal release only: a
    // launcher following it would never see a player pre-release.
    expect(channel.envelope_url.find("/releases/latest/") == std::string::npos,
           "keys: the compiled channel also sees pre-releases");
}

// ------------------------------------------------------------- manifest

ChannelPolicy test_channel() {
    ChannelPolicy channel;
    channel.name = "public";
    channel.envelope_url =
        "https://example.org/r/download/player-updates/oahu-public.json";
    channel.download_prefix = "https://example.org/r/download/";
    channel.notes_prefix = "https://example.org/r/tag/";
    channel.source_commit_field = "public_source_commit";
    channel.url_mode = UrlMode::https_only;
    return channel;
}

std::string hash_text(char c) { return std::string(64, c); }

std::string file_entry(std::string_view path, std::string_view asset, int size,
                       char hash, std::string_view role,
                       std::string_view machine) {
    return "{\"path\": \"" + std::string(path) + "\", \"asset\": \"" +
           std::string(asset) + "\", \"size\": " + std::to_string(size) +
           ", \"sha256\": \"" + hash_text(hash) + "\", \"role\": \"" +
           std::string(role) + "\", \"machine\": \"" + std::string(machine) +
           "\"}";
}

std::string base_manifest() {
    return std::string("{\n\"schema\": 1,\n\"product\": \"projet-oahu\",\n") +
           "\"channel\": \"public\",\n\"sequence\": 200,\n" +
           "\"issued_at\": \"2026-11-15T20:00:00Z\",\n" +
           "\"version\": \"0.2.0\",\n\"tag\": \"v0.2.0\",\n" +
           "\"public_source_commit\": "
           "\"0123456789abcdef0123456789abcdef01234567\",\n" +
           "\"notes\": {\"en\": \"New things.\", \"fr\": "
           "\"Nouveaut\xC3\xA9s.\"},\n" +
           "\"notes_url\": \"https://example.org/r/tag/v0.2.0\",\n" +
           "\"base_url\": \"https://example.org/r/download/v0.2.0/\",\n" +
           "\"files\": [\n" +
           file_entry("tdur_launcher.exe", "tdur_launcher.exe", 10, 'a',
                      "launcher", "x64") +
           ",\n" +
           file_entry("ProjetOahu.exe", "ProjetOahu.exe", 11, 'b', "bootstrap",
                      "x64") +
           ",\n" +
           file_entry("tdur_player.exe", "tdur_player.exe", 12, 'c',
                      "player-engine", "x86") +
           ",\n" +
           file_entry("dinput8.dll", "dinput8.dll", 13, 'd', "mod", "x86") +
           ",\n" +
           file_entry("tdur_observe_launch.exe", "tdur_observe_launch.exe", 14,
                      'e', "launch-helper", "x86") +
           ",\n" +
           file_entry("tdur_dump_helper.exe", "tdur_dump_helper.exe", 15, 'f',
                      "dump-helper", "x86") +
           ",\n" +
           file_entry("tdur_prepare_video_config.exe",
                      "tdur_prepare_video_config.exe", 16, '1',
                      "video-preparer", "x86") +
           ",\n" +
           file_entry("manifest.json", "player-manifest.json", 18, '3',
                      "player-manifest", "any") +
           ",\n" +
           file_entry("docs/README.txt", "README.txt", 17, '2', "document",
                      "any") +
           "\n],\n" +
           "\"targets\": {\"retail-166a\": {\"status\": \"available\", "
           "\"game\": {\"editions\": [{\"label\": \"PC 1.66 A\", \"files\": "
           "[{\"path\": \"TestDriveUnlimited.exe\", \"size\": 16797696, "
           "\"sha256\": \"" +
           hash_text('3') +
           "\"}]}]}}, \"native-x64\": {\"status\": \"unavailable\", "
           "\"reason\": \"not-playable-yet\"}, \"x360-port\": {\"status\": "
           "\"planned\"}},\n" +
           "\"third_party\": [{\"name\": \"Microsoft Detours\", \"license\": "
           "\"MIT\"}],\n" +
           "\"requires\": {\"game_copy_refresh\": false},\n" +
           "\"revoked\": [\"0.1.5\"]\n}\n";
}

std::string replaced(std::string text, std::string_view from,
                     std::string_view to) {
    const auto at = text.find(from);
    const bool unique =
        at != std::string::npos && text.find(from, at + 1) == std::string::npos;
    expect(unique, "manifest: replacement text is unique");
    if (unique)
        text.replace(at, from.size(), to);
    return text;
}

ManifestRead read_text(const std::string& text) {
    return read_manifest(bytes_of(text), test_channel());
}

void expect_refused(const std::string& text, std::string_view code,
                    const char* label) {
    const auto read = read_text(text);
    const bool ok = !read.manifest && read.error.starts_with(code);
    if (!ok)
        std::printf("  got: %s\n", read.error.c_str());
    expect(ok, label);
}

void test_manifest() {
    const std::string base = base_manifest();
    const auto read = read_text(base);
    expect(read.manifest.has_value(), "manifest: valid document");
    const auto client =
        file_entry("tdur_drive_world.exe", "tdur_drive_world.exe", 100, '4',
                   "native-client", "x64");
    auto with_client = base;
    with_client.insert(base.find("\"files\": [") + 10, client + ",");
    expect(read_text(with_client).manifest.has_value(),
           "optional native client");
    expect(!read_text(replaced(with_client, client, client + "," + client))
                .manifest,
           "duplicate native client refused");
    if (read.manifest) {
        const auto& m = *read.manifest;
        expect(m.files.size() == 9 && m.sequence == 200 &&
                   m.version == Version{0, 2, 0} &&
                   m.notes_fr == "Nouveaut\xC3\xA9s." &&
                   m.targets.size() == 3 && m.revoked.size() == 1 &&
                   m.third_party.size() == 1,
               "manifest: fields read");
    } else {
        std::printf("  got: %s\n", read.error.c_str());
    }
    expect_refused(replaced(base, "\"schema\": 1", "\"schema\": 2"),
                   "manifest-schema", "manifest: schema");
    expect_refused(replaced(base, "\"projet-oahu\"", "\"other\""),
                   "manifest-product", "manifest: product");
    expect_refused(
        replaced(base, "\"channel\": \"public\"", "\"channel\": \"other\""),
        "manifest-channel", "manifest: channel");
    expect_refused(replaced(base, "\"sequence\": 200", "\"sequence\": 0"),
                   "manifest-sequence", "manifest: sequence zero");
    expect_refused(
        replaced(base, "2026-11-15T20:00:00Z", "2026-13-15T20:00:00Z"),
        "manifest-issued-at", "manifest: issue date");
    expect_refused(
        replaced(base, "\"version\": \"0.2.0\"", "\"version\": \"0.2\""),
        "manifest-version", "manifest: version");
    expect_refused(replaced(base, "\"tag\": \"v0.2.0\"", "\"tag\": \"v0.2.1\""),
                   "manifest-tag", "manifest: tag");
    expect_refused(
        replaced(base, "\"public_source_commit\"", "\"other_commit\""),
        "manifest-shape", "manifest: unknown commit field");
    expect_refused(replaced(base, "r/download/v0.2.0/", "r/download/v0.2.1/"),
                   "manifest-base-url", "manifest: base address");
    expect_refused(replaced(base, "r/tag/v0.2.0", "r/tag/v0.1.0"),
                   "manifest-notes-url", "manifest: notes address");
    expect_refused(replaced(base, "\"path\": \"docs/README.txt\"",
                            "\"path\": \"../README.txt\""),
                   "manifest-file-path", "manifest: path traversal");
    expect_refused(replaced(base, "\"path\": \"docs/README.txt\"",
                            "\"path\": \"CON.txt\""),
                   "manifest-file-path", "manifest: device name");
    expect_refused(replaced(base, "\"path\": \"docs/README.txt\"",
                            "\"path\": \"oahu-release.json\""),
                   "manifest-file-path", "manifest: reserved name");
    expect_refused(replaced(base, "\"path\": \"docs/README.txt\"",
                            "\"path\": \"DINPUT8.DLL\""),
                   "manifest-file-duplicate", "manifest: duplicate path");
    expect_refused(replaced(base, "\"asset\": \"README.txt\"",
                            "\"asset\": \"dinput8.dll\""),
                   "manifest-file-duplicate", "manifest: duplicate asset");
    expect_refused(replaced(base, "\"size\": 17", "\"size\": 0"),
                   "manifest-file-size", "manifest: empty file");
    expect_refused(replaced(base, hash_text('2'), std::string(64, 'A')),
                   "manifest-file-hash", "manifest: uppercase digest");
    expect_refused(
        replaced(base, "\"role\": \"document\"", "\"role\": \"plugin\""),
        "manifest-file-role", "manifest: unknown role");
    expect_refused(replaced(base, "\"path\": \"tdur_launcher.exe\"",
                            "\"path\": \"bin/tdur_launcher.exe\""),
                   "manifest-file-role", "manifest: launcher elsewhere");
    expect_refused(replaced(base,
                            "\"role\": \"launcher\", \"machine\": \"x64\"",
                            "\"role\": \"launcher\", \"machine\": \"x86\""),
                   "manifest-file-role", "manifest: launcher machine");
    expect_refused(replaced(base, "\"role\": \"mod\"", "\"role\": \"data\""),
                   "manifest-file-role", "manifest: mod role mismatch");
    expect_refused(replaced(base, "\"product\"", "\"products\""),
                   "manifest-shape", "manifest: unknown member");
    expect_refused(replaced(base, "\"status\": \"unavailable\"",
                            "\"status\": \"available\""),
                   "manifest-targets", "manifest: available without game");
    expect_refused(replaced(base, "\"x360-port\"", "\"ps3-port\""),
                   "manifest-targets", "manifest: unknown target");
    expect_refused(replaced(base, "\"0.1.5\"", "\"0.1\""), "manifest-revoked",
                   "manifest: revoked version");
    expect_refused("{\"schema\": 1", "manifest-json", "manifest: not JSON");
    // The retail target needs every engine file; data is not enough.
    const std::string without_mod = replaced(
        base,
        file_entry("dinput8.dll", "dinput8.dll", 13, 'd', "mod", "x86") + ",\n",
        "");
    expect_refused(without_mod, "manifest-roles", "manifest: missing mod");
    // The player mode needs its own manifest and its files where it reads
    // them.
    expect_refused(replaced(base,
                            file_entry("manifest.json", "player-manifest.json",
                                       18, '3', "player-manifest", "any") +
                                ",\n",
                            ""),
                   "manifest-roles", "manifest: missing player manifest");
    expect_refused(replaced(base,
                            file_entry("tdur_player.exe", "tdur_player.exe", 12,
                                       'c', "player-engine", "x86"),
                            file_entry("bin/tdur_player.exe", "tdur_player.exe",
                                       12, 'c', "player-engine", "x86")),
                   "manifest-file-role", "manifest: player engine elsewhere");
    // Without the retail target, the engine files are not required.
    const auto planned = read_text(
        replaced(without_mod, "\"retail-166a\": {\"status\": \"available\"",
                 "\"retail-166a\": {\"status\": \"planned\""));
    expect(planned.manifest.has_value(),
           "manifest: engine files only for the retail target");
    // The glyph packs of the player mode: data files whose names
    // hold '+', delivered under flat asset names.
    const std::string readme =
        file_entry("docs/README.txt", "README.txt", 17, '2', "document", "any");
    const std::string glyphs =
        replaced(base, readme,
                 readme + ",\n" +
                     file_entry("icones/xbox/S-54ad4bbd-LT+RT.rgba",
                                "icones-xbox-S-54ad4bbd-LT_RT.rgba", 19, '4',
                                "data", "any"));
    const auto with_glyphs = read_text(glyphs);
    expect(with_glyphs.manifest && with_glyphs.manifest->files.size() == 10 &&
               with_glyphs.manifest->files.back().path ==
                   "icones/xbox/S-54ad4bbd-LT+RT.rgba",
           "manifest: glyph pack file named with '+'");
    expect_refused(replaced(glyphs, "\"icones-xbox-S-54ad4bbd-LT_RT.rgba\"",
                            "\"icones-xbox-S-54ad4bbd-LT+RT.rgba\""),
                   "manifest-file-asset", "manifest: '+' in an asset");
    expect_refused(replaced(glyphs, "\"icones/xbox/S-54ad4bbd-LT+RT.rgba\"",
                            "\"icones+/S-54ad4bbd-LT+RT.rgba\""),
                   "manifest-file-path", "manifest: '+' in a folder");
    // Up to kMaxFiles entries: the nine of the base and the data files.
    const auto with_data = [&](std::size_t count) {
        std::string extra;
        for (std::size_t i = 0; i < count; ++i) {
            const auto name = "f" + std::to_string(i) + ".bin";
            extra += ",\n" +
                     file_entry("data/" + name, name, 20, '5', "data", "any");
        }
        return replaced(base, readme, readme + extra);
    };
    expect(read_text(with_data(kMaxFiles - 9)).manifest.has_value(),
           "manifest: as many files as allowed");
    expect_refused(with_data(kMaxFiles - 8), "manifest-files",
                   "manifest: one file too many");
}

// -------------------------------------------------------- state and offers

InstallState sample_state() {
    InstallState state;
    state.channel = "public";
    state.current = {0, 2, 0};
    state.current_sequence = 200;
    state.previous = Version{0, 1, 0};
    state.previous_sequence = 100;
    state.state = SlotState::trial;
    state.trial_starts = 1;
    state.highest_sequence = 300;
    state.highest_version = {0, 3, 0};
    state.refused.push_back({{0, 3, 0}, 300, "exited-with-error"});
    return state;
}

void test_state() {
    const auto state = sample_state();
    const auto text = write_state(state);
    const auto read = read_state(text);
    expect(read.state.has_value(), "state: round trip parses");
    if (read.state) {
        const auto& back = *read.state;
        expect(back.channel == "public" && back.current == state.current &&
                   back.current_sequence == 200 && back.previous &&
                   *back.previous == Version{0, 1, 0} &&
                   back.previous_sequence == 100 &&
                   back.state == SlotState::trial && back.trial_starts == 1 &&
                   back.highest_sequence == 300 &&
                   back.highest_version == Version{0, 3, 0} &&
                   back.refused.size() == 1 &&
                   back.refused[0].reason == "exited-with-error",
               "state: round trip fields");
    }
    expect(!read_state(replaced(text, "\"highest_version\": \"0.3.0\",\n", ""))
                .state,
           "state: highest version required");
    InstallState fresh;
    fresh.channel = "public";
    fresh.current = {0, 1, 0};
    fresh.current_sequence = 100;
    fresh.highest_sequence = 100;
    fresh.highest_version = {0, 1, 0};
    const auto fresh_read = read_state(write_state(fresh));
    expect(fresh_read.state && !fresh_read.state->previous,
           "state: no previous version");
    expect(
        !read_state(replaced(text, "\"previous_sequence\": 100,\n", "")).state,
        "state: previous without sequence");
    expect(!read_state(replaced(text, "\"highest_sequence\": 300",
                                "\"highest_sequence\": 150"))
                .state,
           "state: highest below current");
    expect(!read_state(replaced(text, "\"trial\"", "\"testing\"")).state,
           "state: unknown slot state");
    expect(
        !read_state(replaced(text, "\"schema\": 1", "\"schema\": 1, \"x\": 1"))
             .state,
        "state: unknown member");
    expect(!read_state(replaced(text, "\"previous\": \"0.1.0\"",
                                "\"previous\": \"0.2.0\""))
                .state,
           "state: previous equals current");

    const auto applied = state_after_apply(fresh, {0, 2, 0}, 200, false);
    expect(applied.current == Version{0, 2, 0} && applied.previous &&
               *applied.previous == Version{0, 1, 0} &&
               applied.previous_sequence == 100 &&
               applied.state == SlotState::trial &&
               applied.highest_sequence == 200 &&
               applied.highest_version == Version{0, 2, 0},
           "state: after apply");
    // A withdrawal: the withdrawn version is refused, never a rollback target.
    const auto withdrawn = state_after_apply(applied, {0, 1, 5}, 300, true);
    expect(withdrawn.current == Version{0, 1, 5} && !withdrawn.previous &&
               is_refused(withdrawn, {0, 2, 0}, 200) &&
               withdrawn.refused.back().reason == "revoked",
           "state: after a withdrawal");
    InstallState trial = applied;
    trial.trial_starts = 1;
    expect(!trial_interrupted(trial), "trial: one unfinished start is allowed");
    trial.trial_starts = 2;
    expect(trial_interrupted(trial), "trial: two unfinished starts roll back");
    trial.trial_inconclusive = 1;
    expect(!trial_interrupted(trial),
           "trial: concluded starts are not interruptions");
    trial.state = SlotState::confirmed;
    trial.trial_starts = 9;
    trial.trial_inconclusive = 0;
    expect(!trial_interrupted(trial), "trial: only during a trial");
    const auto confirmed = state_after_confirm(applied);
    expect(confirmed.state == SlotState::confirmed && confirmed.previous,
           "state: after confirm");
    const auto rolled = state_after_rollback(applied, "timed-out");
    expect(rolled.current == Version{0, 1, 0} &&
               rolled.current_sequence == 100 && !rolled.previous &&
               rolled.state == SlotState::confirmed &&
               is_refused(rolled, {0, 2, 0}, 200) &&
               !is_refused(rolled, {0, 2, 0}, 201),
           "state: after rollback");
    InstallState bounded = applied;
    bounded.refused.clear();
    for (std::uint32_t i = 0; i < kMaxRefusedReleases; ++i)
        bounded.refused.push_back({{9, i, 0}, i + 1, "timed-out"});
    expect(state_after_rollback(bounded, "timed-out").refused.size() ==
               kMaxRefusedReleases,
           "state: refused list bounded");

    expect(decide_trial(TrialObservation::health_written, 0) ==
               TrialDecision::confirm,
           "trial: health confirms");
    expect(decide_trial(TrialObservation::exited_with_error, 0) ==
               TrialDecision::rollback,
           "trial: error rolls back");
    expect(decide_trial(TrialObservation::timed_out, 0) ==
               TrialDecision::rollback,
           "trial: silence rolls back");
    expect(decide_trial(TrialObservation::failed_to_start, 0) ==
               TrialDecision::rollback,
           "trial: missing program rolls back");
    expect(decide_trial(TrialObservation::exited_without_health, 0) ==
               TrialDecision::keep_trial,
           "trial: clean exit keeps trial");
    expect(decide_trial(TrialObservation::exited_without_health,
                        kMaxInconclusiveTrials - 1) == TrialDecision::rollback,
           "trial: third clean exit rolls back");
}

Manifest manifest_of(Version version, std::uint64_t sequence) {
    Manifest manifest;
    manifest.version = version;
    manifest.sequence = sequence;
    return manifest;
}

void test_offers_and_plan() {
    InstallState state;
    state.channel = "public";
    state.current = {0, 2, 0};
    state.current_sequence = 200;
    state.highest_sequence = 300;
    state.highest_version = {0, 3, 0};
    state.refused.push_back({{0, 3, 0}, 300, "exited-with-error"});
    expect(classify_offer(manifest_of({0, 4, 0}, 250), state) ==
               Offer::older_ignored,
           "offer: replayed sequence ignored");
    expect(classify_offer(manifest_of({0, 2, 0}, 400), state) ==
               Offer::up_to_date,
           "offer: same version signed again");
    expect(classify_offer(manifest_of({0, 3, 0}, 300), state) ==
               Offer::refused_previously,
           "offer: refused release not offered again");
    expect(classify_offer(manifest_of({0, 3, 0}, 400), state) == Offer::update,
           "offer: newer sequence of a refused version");
    expect(classify_offer(manifest_of({0, 5, 0}, 300), state) ==
               Offer::older_ignored,
           "offer: another version at the newest sequence is a replay");
    state.highest_version = {0, 5, 0};
    expect(classify_offer(manifest_of({0, 5, 0}, 300), state) == Offer::update,
           "offer: the release seen at the newest sequence");
    state.highest_version = {0, 3, 0};
    expect(classify_offer(manifest_of({0, 1, 0}, 400), state) ==
               Offer::older_ignored,
           "offer: older version ignored");
    auto revoking = manifest_of({0, 1, 0}, 400);
    revoking.revoked.push_back({0, 2, 0});
    expect(classify_offer(revoking, state) == Offer::revoked_downgrade,
           "offer: withdrawal of the current version");
    revoking.sequence = 250;
    expect(classify_offer(revoking, state) == Offer::older_ignored,
           "offer: replayed withdrawal ignored");

    Manifest next;
    next.files.push_back({"a.exe", "a.exe", 3, {}, "launcher", "x64"});
    next.files.push_back({"b.dll", "b.dll", 4, {}, "mod", "x86"});
    next.files[0].sha256.bytes[0] = 1;
    next.files[1].sha256.bytes[0] = 2;
    std::vector<InstalledFile> installed;
    installed.push_back({"old-a.exe", 3, next.files[0].sha256});
    installed.push_back({"b.dll", 5, next.files[1].sha256});
    const auto plan = make_plan(next, installed);
    expect(plan.entries.size() == 2 && !plan.entries[0].download &&
               plan.entries[0].local_path == "old-a.exe" &&
               plan.entries[1].download && plan.download_bytes == 4 &&
               plan.local_copies == 1,
           "plan: local copy only for equal size and digest");
}

// ------------------------------------------------------------------ files

void test_files() {
    std::wstring temp(MAX_PATH + 1, L'\0');
    const DWORD length =
        GetTempPathW(static_cast<DWORD>(temp.size()), temp.data());
    temp.resize(length);
    const fs::path root =
        fs::path(temp) /
        (L"tdur-launcher-test-" + std::to_wstring(GetCurrentProcessId()));
    std::string error;
    remove_tree(root, error);
    expect(ensure_plain_directory(root, error), "files: root folder");
    const fs::path file = root / L"a.txt";
    expect(write_new_file(file, "hello", error), "files: new file");
    expect(!write_new_file(file, "again", error), "files: no overwrite");
    expect(write_file_atomically(file, "replaced", error),
           "files: atomic replace");
    std::string text;
    expect(read_small_file(file, 64, text, error) && text == "replaced",
           "files: read back");
    expect(!read_small_file(file, 3, text, error), "files: read bound");
    FileDigest digest;
    expect(hash_file(file, digest, error) && digest.size == 8 &&
               digest.sha256 == sha256_of(std::string_view("replaced")),
           "files: digest");
    const fs::path copy = root / L"copy.txt";
    expect(copy_verified(file, copy, digest, error), "files: verified copy");
    FileDigest other = digest;
    other.sha256.bytes[0] ^= 1;
    expect(!copy_verified(file, root / L"bad.txt", other, error),
           "files: copy with another digest refused");
    // The refused copy stays for the caller, which removes its staging folder.
    expect(path_exists(root / L"bad.txt"), "files: refused copy left in place");
    expect(ensure_plain_directory(root / L"sub", error) &&
               write_new_file(root / L"sub" / L"b.txt", "b", error),
           "files: nested file");
    std::vector<TreeEntry> entries;
    expect(list_tree(root, entries, error) && entries.size() == 5,
           "files: tree listed");
    expect(!rename_new(copy, file, error), "files: rename onto a file refused");
    expect(rename_new(copy, root / L"moved.txt", error), "files: rename");
    {
        FileWriter writer(root / L"w.bin");
        expect(writer.ok() && writer.write(bytes_of("abc")) &&
                   writer.truncate() && writer.write(bytes_of("de")) &&
                   writer.finish(),
               "files: writer truncates for a retry");
    }
    expect(read_small_file(root / L"w.bin", 64, text, error) && text == "de",
           "files: writer content");
    const fs::path retired = root / L"retired";
    expect(ensure_plain_directory(retired, error) &&
               write_new_file(retired / L"x.txt", "x", error) &&
               retire_folder(retired, error) && !path_exists(retired),
           "files: folder retired");
    // A private root: protected, written only by the user, SYSTEM and the
    // administrators.
    const fs::path private_root = root / L"private";
    bool others = true;
    expect(create_private_directory(private_root, error) &&
               others_may_write(private_root, others, error) && !others &&
               ensure_private_root(private_root, error),
           "files: private root");
    // Folders made with given access rules; the Users group keeps the right
    // to list them, so that the test can remove them.
    const auto folder_with = [&](const wchar_t* name, const wchar_t* sddl) {
        const fs::path folder = root / name;
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        bool built = ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl, SDDL_REVISION_1, &descriptor, nullptr);
        if (built) {
            SECURITY_ATTRIBUTES attributes{};
            attributes.nLength = sizeof(attributes);
            attributes.lpSecurityDescriptor = descriptor;
            built = CreateDirectoryW(folder.c_str(), &attributes) != FALSE;
            LocalFree(descriptor);
        }
        return built ? folder : fs::path();
    };
    const fs::path shared =
        folder_with(L"shared", L"D:P(A;OICI;FA;;;SY)(A;OICI;0x1301bf;;;BU)");
    expect(!shared.empty() && others_may_write(shared, others, error) &&
               others && !ensure_private_root(shared, error),
           "files: root writable by the Users group refused");
    const fs::path guests = folder_with(
        L"guests",
        L"D:P(A;OICI;FA;;;SY)(A;OICI;0x1200a9;;;BU)(A;OICI;0x1301bf;;;BG)");
    expect(!guests.empty() && others_may_write(guests, others, error) &&
               others && !ensure_private_root(guests, error),
           "files: root writable by another account refused");
    const fs::path inside = folder_with(
        L"inside",
        L"D:P(A;OICI;FA;;;SY)(A;OICI;0x1200a9;;;BU)(A;OICIIO;0x1301bf;;;BG)");
    expect(!inside.empty() && others_may_write(inside, others, error) && others,
           "files: rule for the files inside counted");
    const fs::path readable =
        folder_with(L"readable", L"D:P(A;OICI;FA;;;SY)(A;OICI;0x1200a9;;;BU)");
    expect(!readable.empty() && others_may_write(readable, others, error) &&
               !others,
           "files: read access of other accounts accepted");
    expect(remove_tree(root, error) && !path_exists(root),
           "files: tree removed");
    expect(remove_tree(root, error), "files: removing a missing tree");
    expect(root_mutex_name(fs::path(temp))
               .starts_with(L"Local\\ProjetOahu-racine-"),
           "files: lock name");
}

} // namespace

// The root of a first installation, under the rules of the player mode.
void test_install_root() {
    constexpr std::uint64_t gib = 1024ull * 1024 * 1024;
    const fs::path game = L"C:\\Demo\\Test Drive Unlimited";
    const fs::path documents = L"X:\\Cases\\One\\Documents";
    const auto check = [&](const wchar_t* path, bool fixed = true,
                           bool reparse = false,
                           std::uint64_t free = 100ull << 30) {
        return check_install_root({path, fixed, reparse, free}, game, documents,
                                  20 * gib);
    };
    expect(check(L"D:\\ProjetOahu") == RootRefusal::none,
           "root: a plain root accepted");
    expect(check(L"d:\\projetoahu") == RootRefusal::none,
           "root: the name is compared without case");
    expect(check(L"X:\\Cases\\Two Part\\AppData\\Local\\ProjetOahu") ==
               RootRefusal::not_printable_ascii,
           "root: no space");
    expect(check(L"X:\\Cases\\Cas\u00e9\\AppData\\Local\\ProjetOahu") ==
               RootRefusal::not_printable_ascii,
           "root: no accent");
    expect(check(L"C:\\Data%\\ProjetOahu") == RootRefusal::not_printable_ascii,
           "root: no percent sign");
    expect(
        check((L"D:\\" + std::wstring(110, L'a') + L"\\ProjetOahu").c_str()) ==
            RootRefusal::too_long,
        "root: 120 characters at most");
    expect(check(L"ProjetOahu") == RootRefusal::not_absolute,
           "root: absolute only");
    expect(check(L"D:\\Oahu") == RootRefusal::wrong_name,
           "root: named ProjetOahu");
    expect(check(L"D:\\ProjetOahu\\") == RootRefusal::drive_root,
           "root: no empty part");
    expect(check(L"E:\\ProjetOahu", false) == RootRefusal::not_fixed_volume,
           "root: on a fixed volume");
    expect(check(L"D:\\ProjetOahu", true, true) == RootRefusal::reparse_point,
           "root: no reparse point");
    expect(check(L"C:\\Demo\\Test Drive Unlimited\\ProjetOahu") ==
               RootRefusal::not_printable_ascii,
           "root: inside the game folder (with a space here)");
    expect(check_install_root(
               {L"C:\\Demo\\TDU\\ProjetOahu", true, false, 100 * gib},
               L"C:\\Demo\\TDU", documents,
               20 * gib) == RootRefusal::inside_game,
           "root: never inside the game folder");
    expect(check_install_root({L"C:\\ProjetOahu", true, false, 100 * gib},
                              L"C:\\ProjetOahu\\TDU", documents,
                              20 * gib) == RootRefusal::contains_game,
           "root: never around the game folder");
    expect(check(L"X:\\Cases\\One\\Documents\\ProjetOahu") ==
               RootRefusal::inside_documents,
           "root: never inside Documents");
    expect(check_install_root({L"C:\\ProjetOahu", true, false, 100 * gib}, game,
                              L"C:\\ProjetOahu\\Documents",
                              20 * gib) == RootRefusal::contains_documents,
           "root: never around Documents");
    expect(check(L"D:\\ProjetOahu", true, false, 5 * gib) ==
               RootRefusal::not_enough_space,
           "root: room for the game copy");
    const RootCandidate candidates[] = {
        {L"X:\\Cases\\Two Part\\AppData\\Local\\ProjetOahu", true, false,
         100 * gib},
        {L"C:\\ProjetOahu", true, false, 100 * gib},
        {L"C:\\ProgramData\\ProjetOahu", true, false, 100 * gib}};
    const auto choice =
        choose_install_root(candidates, game, documents, 20 * gib);
    expect(choice.root && *choice.root == fs::path(L"C:\\ProjetOahu") &&
               choice.refused.size() == 1 &&
               choice.refused[0].second == RootRefusal::not_printable_ascii,
           "root: the first candidate that passes, refusals kept");
    // Installations already in a candidate root.
    std::wstring temp(MAX_PATH + 1, L'\0');
    temp.resize(GetTempPathW(static_cast<DWORD>(temp.size()), temp.data()));
    const fs::path base =
        fs::path(temp) /
        (L"tdur-launcher-roots-" + std::to_wstring(GetCurrentProcessId()));
    std::string error;
    remove_tree(base, error);
    const fs::path launcher_root = base / L"a" / L"ProjetOahu";
    const fs::path preview_root = base / L"b" / L"ProjetOahu";
    expect(ensure_plain_directory(base, error) &&
               ensure_plain_directory(base / L"a", error) &&
               ensure_plain_directory(launcher_root, error) &&
               ensure_plain_directory(launcher_root / L"etat", error) &&
               write_new_file(launcher_root / L"etat" / L"courant.json", "{}",
                              error) &&
               ensure_plain_directory(base / L"b", error) &&
               ensure_plain_directory(preview_root, error) &&
               write_new_file(preview_root / L"installation.json", "{}", error),
           "root: installations written");
    const RootCandidate both[] = {{preview_root}, {launcher_root}};
    const auto found = existing_installation(both);
    expect(found && found->root == launcher_root && !found->preview,
           "root: the launcher's installation is used, wherever it is");
    const RootCandidate preview_only[] = {{preview_root}};
    const auto preview = existing_installation(preview_only);
    expect(preview && preview->root == preview_root && preview->preview,
           "root: the preview's own installation is reported");
    const RootCandidate none[] = {{base / L"c" / L"ProjetOahu"}};
    expect(!existing_installation(none), "root: no installation there");
    expect(remove_tree(base, error), "root: folders removed");
}

// Reports of the player mode: strict reading, the last session, the ten
// most recent session reports kept, a session without report.
void test_player_reports() {
    std::string error;
    const auto ready = read_player_report(
        R"({"command": "check", "result": "ok", "code": "compatible",)"
        R"( "message": "Version prise en charge.", "details":)"
        R"( {"capabilities": ["play", "finish-band"]}})",
        error);
    expect(ready && ready->capabilities.size() == 2 &&
               ready->capabilities[0] == "play" &&
               ready->message == "Version prise en charge.",
           "player: report read");
    expect(!read_player_report(
               R"({"command": "check", "result": "OK", "code": "x"})", error),
           "player: result is a plain word");
    expect(!read_player_report(R"({"command": "check", "result": "ok",)"
                               R"( "code": "x", "details":)"
                               R"( {"capabilities": "play"}})",
                               error),
           "player: capabilities are a list");
    std::wstring temp(MAX_PATH + 1, L'\0');
    temp.resize(GetTempPathW(static_cast<DWORD>(temp.size()), temp.data()));
    const fs::path root =
        fs::path(temp) /
        (L"tdur-launcher-reports-" + std::to_wstring(GetCurrentProcessId()));
    remove_tree(root, error);
    const fs::path folder = report_folder(root);
    expect(ensure_plain_directory(root, error) &&
               ensure_plain_directory(root / L"etat", error) &&
               ensure_plain_directory(folder, error),
           "player: report folder");
    const auto base = fs::file_time_type::clock::now() - std::chrono::hours(1);
    const auto write_report_file = [&](int index, std::string_view result) {
        const fs::path file =
            folder / (L"play-" + std::to_wstring(100 + index) + L".json");
        const std::string text =
            std::string(R"({"command": "play", "result": ")") +
            std::string(result) +
            R"(", "code": "played", "details": {"session": "s)" +
            std::to_string(index) + R"("}})";
        std::error_code code;
        return write_new_file(file, text, error) &&
               (fs::last_write_time(file, base + std::chrono::seconds(index),
                                    code),
                !code);
    };
    bool written = true;
    for (int index = 0; index < 12; ++index)
        written = written && write_report_file(index, "ok");
    written = written && write_report_file(20, "busy");
    expect(written, "player: reports written");
    const auto opts = root / L"etat/options-retail-166a.json";
    const auto last_options = root / L"etat/options-lancement-retail-166a.json";
    expect(write_new_file(opts, R"({"options":{"gameplay.native":"on"}})",
                          error) &&
               hold_launched_options(root, Target::retail_166a, opts, {},
                                     folder / L"play-111.json", error) &&
               settle_launched_options(root, Target::retail_166a, true,
                                       error) == LaunchSettled::dropped &&
               !fs::exists(last_options),
           "native trial must not simulate a first retail launch");
    const auto last = last_session(root);
    expect(last && last->session == "s11",
           "player: last session is the one written last, busy aside");
    prune_session_reports(root, kKeptSessionReports);
    std::size_t left = 0;
    std::error_code code;
    for (fs::directory_iterator it(folder, code), end; !code && it != end;
         it.increment(code))
        ++left;
    expect(left == kKeptSessionReports &&
               !path_exists(folder / L"play-102.json") &&
               path_exists(folder / L"play-103.json"),
           "player: the ten most recent session reports kept");
    const auto stopped = finish_session(folder / L"missing.json");
    expect(stopped.result == "refused" && stopped.code == "no-launcher-report",
           "player: a session without report stopped without a record");
    const auto removed = read_player_report(
        R"({"command": "uninstall", "result": "ok", "code": "uninstalled",)"
        R"( "details": {"progress_kept": true}})",
        error);
    expect(removed && removed->progress_kept == std::optional<bool>(true),
           "player: an uninstall report says whether the progress stays");
    expect(remove_tree(root, error), "player: folder removed");
}

// Shortcuts, the Windows entry and the removal of an installation, in the
// places of the test: a key under HKCU\Software\ProjetOahu-Essais and
// folders of the temporary folder; the user's own are never touched.
void test_uninstall() {
    std::string error;
    std::wstring temp(MAX_PATH + 1, L'\0');
    temp.resize(GetTempPathW(static_cast<DWORD>(temp.size()), temp.data()));
    const std::wstring id = std::to_wstring(GetCurrentProcessId()) + L"-" +
                            std::to_wstring(GetTickCount64());
    fs::path base = fs::path(temp) / (L"tdur-launcher-uninstall-" + id);
    const std::wstring test_key = std::wstring(kTestKeyPrefix) + L"core-" + id;
    const std::wstring key = test_key + L"\\Uninstall\\ProjetOahu-Lanceur";
    remove_tree(base, error);
    expect(ensure_plain_directory(base, error), "uninstall: test folder made");
    // Short names where the volume has them, as in the temporary folder of a
    // user with a long name: a shortcut then holds the long ones.
    std::wstring short_base(MAX_PATH + 1, L'\0');
    const DWORD short_length = GetShortPathNameW(
        base.c_str(), short_base.data(), static_cast<DWORD>(short_base.size()));
    if (short_length != 0 && short_length < short_base.size()) {
        short_base.resize(short_length);
        const fs::path named = base;
        base = short_base;
        expect(long_form(base / L"gone" / L"x.exe") ==
                   long_form(named) / L"gone" / L"x.exe",
               "uninstall: a short path has its long names");
    }
    expect(!test_registration_places(L"Software\\Microsoft\\Windows\\"
                                     L"CurrentVersion\\Uninstall\\x",
                                     base, error),
           "uninstall: a test never writes outside its own key");
    expect(!test_registration_places(key, fs::path(L"relative"), error),
           "uninstall: test folders are absolute");
    const auto places = test_registration_places(key, base / L"lnk", error);
    expect(places && is_plain_directory(base / L"lnk" / L"bureau") &&
               is_plain_directory(base / L"lnk" / L"programmes"),
           "uninstall: test places made");
    if (!places)
        return;

    const fs::path root = base / L"a" / L"ProjetOahu";
    const fs::path other = base / L"b" / L"ProjetOahu";
    const auto entry = uninstall_entry_for(root, "0.4.2", 5u << 20);
    expect(entry.display_name == L"Projet Oʻahu" &&
               entry.display_version == L"0.4.2" &&
               entry.install_location == root.wstring() &&
               entry.uninstall_string ==
                   L"\"" + (root / L"ProjetOahu.exe").wstring() +
                       L"\" --uninstall" &&
               entry.display_icon ==
                   (root / L"ProjetOahu.exe").wstring() + L",0" &&
               entry.estimated_size_kb == 5u * 1024,
           "uninstall: the entry starts the bootstrap with --uninstall");
    RegistrationPlaces nameless = *places;
    nameless.uninstall_key.clear();
    expect(!write_uninstall_entry(nameless, entry, error) &&
               !remove_uninstall_entry(nameless, root, error),
           "uninstall: no key but the launcher's own or a test's");
    expect(write_uninstall_entry(*places, entry, error),
           "uninstall: entry written");
    const auto read = read_uninstall_entry(*places);
    expect(read && read->install_location == root.wstring() &&
               read->display_version == L"0.4.2" &&
               read->uninstall_string == entry.uninstall_string &&
               read->estimated_size_kb == entry.estimated_size_kb,
           "uninstall: entry read back");
    expect(refresh_uninstall_entry(*places, root, "0.5.0", false, error) &&
               read_uninstall_entry(*places)->display_version == L"0.5.0" &&
               read_uninstall_entry(*places)->estimated_size_kb == 5u * 1024,
           "uninstall: the entry follows the version, its size kept");
    // The root's bootstrap is there: the entry is that installation's.
    expect(ensure_plain_directory(base / L"a", error) &&
               ensure_private_root(root, error) &&
               write_new_file(root / L"ProjetOahu.exe", "bootstrap", error),
           "uninstall: an installation's bootstrap written");
    expect(entry_of_another_installation(*places, other) &&
               refresh_uninstall_entry(*places, other, "9.9.9", false, error) &&
               read_uninstall_entry(*places)->install_location ==
                   root.wstring() &&
               !register_installation(*places, other, "9.9.9").entry,
           "uninstall: another installation's entry is left alone");
    expect(remove_uninstall_entry(*places, other, error) &&
               read_uninstall_entry(*places).has_value(),
           "uninstall: the entry of another root is not removed");
    // Without its bootstrap, an entry is stale and may be written over.
    DeleteFileW((root / L"ProjetOahu.exe").c_str());
    expect(!entry_of_another_installation(*places, other) &&
               refresh_uninstall_entry(*places, other, "9.9.9", false, error) &&
               read_uninstall_entry(*places)->install_location ==
                   other.wstring(),
           "uninstall: a stale entry is written over");
    expect(remove_uninstall_entry(*places, other, error) &&
               !read_uninstall_entry(*places),
           "uninstall: the entry of this root is removed");

    // Shortcuts: removed only when they start this root's bootstrap.
    const fs::path link = places->desktop / kShortcutFileName;
    const fs::path bootstrap = root / L"ProjetOahu.exe";
    expect(create_shortcut(link, other / L"ProjetOahu.exe", error) &&
               shortcut_target(link) == other / L"ProjetOahu.exe",
           "uninstall: a shortcut made and read back");
    expect(remove_shortcut_to(link, bootstrap, error) && path_exists(link),
           "uninstall: someone else's shortcut is left alone");
    expect(create_shortcut(link, bootstrap, error) &&
               remove_shortcut_to(link, bootstrap, error) && !path_exists(link),
           "uninstall: this root's shortcut is removed");

    // The removal refuses what is not a root of the launcher: a relative
    // path, a folder of another name, a root without the launcher's pointer.
    UninstallRequest request;
    request.places = *places;
    request.hidden_console = true;
    request.root = fs::path(L"ProjetOahu");
    expect(uninstall_installation(request).code == "not-absolute",
           "uninstall: a relative root is refused");
    request.root = base / L"a";
    expect(uninstall_installation(request).code == "not-a-root",
           "uninstall: a folder of another name is refused");
    request.root = root;
    expect(uninstall_installation(request).code == "not-a-root" &&
               is_plain_directory(root),
           "uninstall: a root without the launcher's pointer is refused");
    // A root with the player's record but no player mode left: nothing goes.
    expect(ensure_plain_directory(root / L"etat", error) &&
               write_new_file(root / L"etat" / L"courant.json", "{}", error) &&
               ensure_plain_directory(root / L"programme", error) &&
               write_new_file(root / L"ProjetOahu.exe", "bootstrap", error) &&
               write_new_file(root / L"installation.json", "{}", error),
           "uninstall: an installation written");
    const auto without_player = uninstall_installation(request);
    expect(!without_player.ok && without_player.stage == "player" &&
               without_player.code == "player-missing" &&
               path_exists(root / L"ProjetOahu.exe") &&
               is_plain_directory(root / L"programme"),
           "uninstall: nothing of the launcher goes before the player's");
    // The installation lock held elsewhere: nothing goes.
    {
        std::atomic<int> holding{0};
        std::atomic<bool> release{false};
        std::thread holder([&] {
            std::string ignored;
            const auto lock = RootMutex::acquire(root, 1000, ignored);
            holding = lock ? 1 : 2;
            while (!release)
                Sleep(10);
        });
        while (holding == 0)
            Sleep(10);
        request.lock_wait_ms = 100;
        const auto locked = uninstall_installation(request);
        request.lock_wait_ms = 30000;
        release = true;
        holder.join();
        expect(holding == 1 && locked.stage == "busy" &&
                   locked.code == "locked" &&
                   path_exists(root / L"installation.json"),
               "uninstall: refused while the installation lock is held");
    }
    // Never prepared, the progress kept: the launcher removes its own
    // entries, registrations included, and the profile stays.
    DeleteFileW((root / L"installation.json").c_str());
    expect(ensure_plain_directory(root / L"joueur", error) &&
               ensure_plain_directory(root / L"programme" / L"0.4.2", error),
           "uninstall: a profile and a version folder written");
    const auto registered = register_installation(*places, root, "0.4.2");
    expect(registered.entry && registered.desktop && registered.programs,
           "uninstall: shortcuts and entry registered");
    // The default root is where the programs of the direct renderer go too.
    request.shader_programs = root / L"programs";
    expect(ensure_plain_directory(request.shader_programs, error) &&
               ensure_plain_directory(request.shader_programs / L"sm2-t3",
                                      error) &&
               write_new_file(request.shader_programs / L"sm2-t3" /
                                  L"programs.bin",
                              "derived", error),
           "uninstall: prepared programs written");
    // A scanner holds one file of each folder and a shortcut for a moment:
    // the removal waits for them instead of leaving them behind.
    expect(write_new_file(root / L"programme" / L"0.4.2" / L"held.txt", "held",
                          error),
           "uninstall: a file to hold written");
    std::atomic<int> held{0};
    std::thread scanner([&] {
        const auto hold = [](const fs::path& path, DWORD share) {
            return CreateFileW(path.c_str(), GENERIC_READ, share, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        };
        const HANDLE programme =
            hold(root / L"programme" / L"0.4.2" / L"held.txt", FILE_SHARE_READ);
        const HANDLE state =
            hold(root / L"etat" / L"courant.json", FILE_SHARE_READ);
        const HANDLE shortcut =
            hold(places->desktop / kShortcutFileName, FILE_SHARE_READ);
        held = programme != INVALID_HANDLE_VALUE &&
                       state != INVALID_HANDLE_VALUE &&
                       shortcut != INVALID_HANDLE_VALUE
                   ? 1
                   : 2;
        Sleep(400);
        CloseHandle(programme);
        Sleep(400);
        CloseHandle(state);
        Sleep(400);
        CloseHandle(shortcut);
    });
    while (held == 0)
        Sleep(10);
    const auto kept = uninstall_installation(request);
    scanner.join();
    expect(held == 1, "uninstall: the three files held");
    if (!kept.ok)
        std::printf("kept: %s %s %s\n", kept.stage.c_str(), kept.code.c_str(),
                    kept.detail.c_str());
    expect(kept.ok && kept.progress_kept && !kept.root_removed &&
               kept.left.empty() && is_plain_directory(root / L"joueur") &&
               !path_exists(root / L"programme") &&
               !path_exists(root / L"etat") &&
               !path_exists(request.shader_programs) &&
               !path_exists(root / L"ProjetOahu.exe") &&
               !path_exists(places->desktop / kShortcutFileName) &&
               !path_exists(places->programs / kShortcutFileName) &&
               !read_uninstall_entry(*places),
           "uninstall: the launcher's entries removed, the profile kept");
    // The profile alone is the player's: its removal asks the player mode.
    request.purge_progress = true;
    expect(ensure_plain_directory(root / L"etat", error) &&
               write_new_file(root / L"etat" / L"courant.json", "{}", error) &&
               uninstall_installation(request).code == "player-missing" &&
               is_plain_directory(root / L"joueur"),
           "uninstall: the profile is removed by the player mode only");
    RegDeleteTreeW(HKEY_CURRENT_USER, test_key.c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, test_key.c_str());
    // The tests' own key goes when no other test holds a key under it.
    RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\ProjetOahu-Essais");
    expect(remove_tree(base, error), "uninstall: folders removed");
}

// ------------------------------------------------------------- game folder

// The game folder the launcher works with: the usual places, the
// order of the choice, the folder kept in etat\, the player's --game-dir.
void test_game_folder() {
    const std::optional<fs::path> registered(L"C:\\Demo\\Test Drive Unlimited");
    const wchar_t drives[] = {L'C', L'F'};
    const auto candidates = game_folder_candidates(registered, drives);
    const std::vector<fs::path> expected{
        L"C:\\Test Drive Unlimited",
        L"C:\\Program Files (x86)\\Atari\\Test Drive Unlimited",
        L"C:\\Program Files\\Atari\\Test Drive Unlimited",
        L"F:\\Demo\\Test Drive Unlimited",
        L"F:\\Test Drive Unlimited",
        L"F:\\Program Files (x86)\\Atari\\Test Drive Unlimited",
        L"F:\\Program Files\\Atari\\Test Drive Unlimited"};
    expect(candidates == expected,
           "game folder: usual places, the registered one aside");
    expect(game_folder_candidates(std::nullopt, drives).size() == 6,
           "game folder: usual places without a registered folder");

    expect(is_game_folder_path(L"C:\\Demo\\TDU"), "game folder: local path");
    expect(!is_game_folder_path(L"\\\\host\\share\\TDU") &&
               !is_game_folder_path(L"Demo\\TDU") &&
               !is_game_folder_path(L"C:\\Demo\\..\\TDU") &&
               !is_game_folder_path(L"C:\\" + std::wstring(240, L'a')),
           "game folder: remote, relative, climbing or long paths refused");
    expect(folders_overlap(L"C:\\Oahu\\jeu", L"C:\\Oahu") &&
               folders_overlap(L"C:\\Oahu", L"c:\\oahu\\jeu") &&
               !folders_overlap(L"C:\\Oahu2", L"C:\\Oahu") &&
               !folders_overlap(L"C:\\Oahu", {}),
           "game folder: inside or around, by whole names");

    // The order of the choice, with tests of the folders (the paths are on
    // C:, which every computer running the tests has).
    const fs::path root = L"C:\\Oahu";
    const fs::path chosen = L"C:\\Choisi\\TDU";
    const fs::path found = L"C:\\Trouve\\TDU";
    const fs::path official = L"C:\\Demo\\TDU";
    const auto test_of = [](std::vector<fs::path> folders) {
        return FolderTest([folders](const fs::path& folder) {
            return std::find(folders.begin(), folders.end(), folder) !=
                   folders.end();
        });
    };
    const auto all = test_of({chosen, found, official});
    auto search = known_game_folder(KeptGameFolder{chosen, true}, official,
                                    root, all, all);
    expect(search.source == GameFolderSource::chosen && search.folder == chosen,
           "game folder: the player's choice first");
    search = known_game_folder(KeptGameFolder{found, false}, official, root,
                               all, all);
    expect(search.source == GameFolderSource::registered &&
               search.folder == official,
           "game folder: the registry before a copy found");
    search = known_game_folder(KeptGameFolder{found, false}, official, root,
                               all, test_of({found}));
    expect(search.source == GameFolderSource::found && search.folder == found,
           "game folder: a registered copy of another edition passed over");
    search = known_game_folder(KeptGameFolder{chosen, true}, std::nullopt, root,
                               test_of({}), all);
    expect(search.source == GameFolderSource::none && !search.folder,
           "game folder: a choice no longer holding the game");
    search = known_game_folder(std::nullopt, L"C:\\Oahu\\jeu", root, all,
                               test_of({L"C:\\Oahu\\jeu"}));
    expect(!search.folder, "game folder: never the launcher's own root");
    const std::vector<fs::path> places{official, found, L"C:\\Oahu\\jeu"};
    search = search_game_folder(places, root, test_of({found}));
    expect(search.source == GameFolderSource::found && search.folder == found,
           "game folder: the only copy found");
    search = search_game_folder(places, root, all);
    expect(search.source == GameFolderSource::several && !search.folder &&
               search.found.size() == 2,
           "game folder: several copies, none chosen, the root aside");
    search = search_game_folder(places, root, test_of({}));
    expect(search.source == GameFolderSource::none && !search.folder,
           "game folder: none found");

    std::wstring temp(MAX_PATH + 1, L'\0');
    const DWORD length =
        GetTempPathW(static_cast<DWORD>(temp.size()), temp.data());
    temp.resize(length);
    const fs::path base =
        fs::path(temp) /
        (L"tdur-game-folder-test-" + std::to_wstring(GetCurrentProcessId()));
    std::string error;
    remove_tree(base, error);
    const fs::path game = base / L"game";
    const fs::path bank = game / L"Euro" / L"Bnk" / L"DataBase";
    expect(ensure_plain_directory(base, error) &&
               ensure_plain_directory(game, error) &&
               write_new_file(game / kGameProgramName, "exe", error),
           "game folder: fixture");
    expect(!holds_game(game), "game folder: no game without its bank");
    expect(ensure_plain_directory(game / L"Euro", error) &&
               ensure_plain_directory(game / L"Euro" / L"Bnk", error) &&
               ensure_plain_directory(bank, error) &&
               write_new_file(bank / L"DB.bnk", "bank", error),
           "game folder: bank fixture");
    expect(missing_companions(game).size() == 4 &&
               write_new_file(game / L"paul.dll", "dll", error) &&
               missing_companions(game) ==
                   std::vector<std::string>{"binkw32.dll", "dbghelp.dll",
                                            "msvcr71.dll"},
           "game folder: the original libraries missing are named");
    const auto other = other_program_text(12263424);
    expect(other.fr.contains("12 263 424 octets") &&
               other.fr.contains("16 797 696") &&
               other.en.contains("12,263,424 bytes") &&
               other.en.contains("16,797,696") &&
               other_program_text(999).en.contains(" 999 bytes"),
           "game folder: another program is told with both sizes");
    expect(holds_game(game) && !holds_audited_game(game),
           "game folder: the game, of another edition");
    std::error_code code;
    fs::resize_file(game / kGameProgramName,
                    tdur::game::audited_executable_size, code);
    expect(!code && holds_audited_game(game),
           "game folder: the audited edition's size");
    expect(!read_kept_game_folder(base), "game folder: nothing kept yet");
    expect(keep_game_folder(base, game, true, error) &&
               read_kept_game_folder(base) &&
               read_kept_game_folder(base)->folder == game.lexically_normal() &&
               read_kept_game_folder(base)->chosen,
           "game folder: a choice kept and read back");
    expect(keep_game_folder(base, game, false, error) &&
               !read_kept_game_folder(base)->chosen,
           "game folder: a copy found kept and read back");
    expect(!keep_game_folder(base, L"relative\\game", true, error),
           "game folder: a relative folder is never kept");
    expect(write_file_atomically(kept_game_folder_file(base),
                                 R"({"schema": 2, "folder": "C:\\x"})",
                                 error) &&
               !read_kept_game_folder(base),
           "game folder: another schema reads as none");
    expect(write_file_atomically(kept_game_folder_file(base),
                                 R"({"schema": 1, "folder": "\\\\host\\x"})",
                                 error) &&
               !read_kept_game_folder(base),
           "game folder: a remote folder reads as none");
    expect(write_file_atomically(
               kept_game_folder_file(base),
               R"({"schema": 1, "folder": "C:\\x", "chosen": "yes"})", error) &&
               !read_kept_game_folder(base),
           "game folder: a choice that is not a boolean reads as none");
    expect(forget_game_folder(base, error) && !read_kept_game_folder(base) &&
               forget_game_folder(base, error),
           "game folder: forgotten, twice");
    // The player mode copies the folder known without asking for it.
    const fs::path report = base / L"r.json";
    const auto with_folder = install_arguments(base, report, game);
    expect(with_folder.size() == 7 && with_folder[0] == L"install" &&
               with_folder[5] == L"--game-dir" &&
               with_folder[6] == game.wstring(),
           "player: --game-dir with the folder known");
    expect(install_arguments(base, report, std::nullopt).size() == 5,
           "player: no --game-dir without a folder");
    remove_tree(base, error);
}

int main() {
    test_json();
    test_encodings();
    test_paths();
    test_urls();
    test_envelope();
    test_cng_signature();
    test_compiled_keys();
    test_manifest();
    test_state();
    test_offers_and_plan();
    test_files();
    test_install_root();
    test_player_reports();
    test_uninstall();
    test_game_folder();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
