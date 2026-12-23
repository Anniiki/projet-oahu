#pragma once

// Signed envelope of a release manifest (new policy of the launcher).
// One downloaded file holds the manifest bytes and their signature, so the two
// can never be mismatched:
//   { "format": "oahu-signed/1", "key_id": "<16 hex>",
//     "algorithm": "ECDSA-P256-SHA256",
//     "payload": "<base64url of the exact manifest bytes>",
//     "signature": "<base64url of r||s, 64 bytes>" }
// The key identifier is the first 8 bytes of SHA-256 of the public key blob,
// in lowercase hexadecimal. The signature is checked before the manifest is
// read at all.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher {

inline constexpr std::string_view kEnvelopeFormat = "oahu-signed/1";
inline constexpr std::string_view kEnvelopeAlgorithm = "ECDSA-P256-SHA256";
inline constexpr std::size_t kMaxPayloadBytes = 256 * 1024;
inline constexpr std::size_t kMaxEnvelopeBytes = 400 * 1024;
// BCRYPT_ECCPUBLIC_BLOB of a P-256 key: 8-byte header, X and Y.
inline constexpr std::size_t kPublicBlobBytes = 72;
inline constexpr std::size_t kSignatureBytes = 64;

struct Envelope {
    std::string key_id;
    std::vector<std::uint8_t> payload;
    std::vector<std::uint8_t> signature;
};

struct TrustedKey {
    std::string_view key_id;
    std::string_view channel;
    std::span<const std::uint8_t> public_blob;
};

class SignatureVerifier {
  public:
    virtual ~SignatureVerifier() = default;
    // ECDSA P-256 over SHA-256 of message; signature is r||s.
    virtual bool verify(std::span<const std::uint8_t> public_blob,
                        std::span<const std::uint8_t> message,
                        std::span<const std::uint8_t> signature) const = 0;
};

enum class EnvelopeStatus {
    ok,
    too_large,
    not_json,
    bad_shape,
    unknown_format,
    unknown_algorithm,
    bad_key_id,
    bad_encoding,
    bad_signature_size,
    bad_payload_size,
    unknown_key,
    signature_mismatch,
};

// Stable code for logs and command results ("envelope-unknown-key"...).
std::string_view describe(EnvelopeStatus status);

bool is_key_id(std::string_view text);

struct EnvelopeParse {
    EnvelopeStatus status = EnvelopeStatus::ok;
    Envelope envelope;
};

EnvelopeParse parse_envelope(std::string_view text);

// The key must be listed for this channel; then the signature must verify.
EnvelopeStatus verify_envelope(const Envelope& envelope,
                               std::span<const TrustedKey> keys,
                               std::string_view channel,
                               const SignatureVerifier& verifier);

std::string write_envelope(std::string_view key_id,
                           std::span<const std::uint8_t> payload,
                           std::span<const std::uint8_t> signature);

} // namespace tdur::launcher
