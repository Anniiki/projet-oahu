#include "tdur/launcher/envelope.hpp"

#include "tdur/launcher/basics.hpp"
#include "tdur/launcher/json.hpp"

#include <optional>

namespace tdur::launcher {

std::string_view describe(EnvelopeStatus status) {
    switch (status) {
    case EnvelopeStatus::ok:
        return "envelope-ok";
    case EnvelopeStatus::too_large:
        return "envelope-too-large";
    case EnvelopeStatus::not_json:
        return "envelope-not-json";
    case EnvelopeStatus::bad_shape:
        return "envelope-bad-shape";
    case EnvelopeStatus::unknown_format:
        return "envelope-unknown-format";
    case EnvelopeStatus::unknown_algorithm:
        return "envelope-unknown-algorithm";
    case EnvelopeStatus::bad_key_id:
        return "envelope-bad-key-id";
    case EnvelopeStatus::bad_encoding:
        return "envelope-bad-encoding";
    case EnvelopeStatus::bad_signature_size:
        return "envelope-bad-signature-size";
    case EnvelopeStatus::bad_payload_size:
        return "envelope-bad-payload-size";
    case EnvelopeStatus::unknown_key:
        return "envelope-unknown-key";
    case EnvelopeStatus::signature_mismatch:
        return "envelope-signature-mismatch";
    }
    return "envelope-unknown-status";
}

bool is_key_id(std::string_view text) { return is_lower_hex(text, 16); }

EnvelopeParse parse_envelope(std::string_view text) {
    EnvelopeParse result;
    if (text.size() > kMaxEnvelopeBytes) {
        result.status = EnvelopeStatus::too_large;
        return result;
    }
    const auto parsed = json::parse(text, {kMaxEnvelopeBytes, 4});
    if (!parsed.value || parsed.value->kind != json::Value::Kind::object) {
        result.status = EnvelopeStatus::not_json;
        return result;
    }
    const auto& root = *parsed.value;
    const auto field = [&](std::string_view key) -> std::optional<std::string> {
        const auto* value = json::find(root, key);
        if (value == nullptr)
            return std::nullopt;
        const auto text_value = json::as_string(*value);
        if (!text_value)
            return std::nullopt;
        return std::string(*text_value);
    };
    const auto format = field("format");
    const auto key_id = field("key_id");
    const auto algorithm = field("algorithm");
    const auto payload = field("payload");
    const auto signature = field("signature");
    if (root.members.size() != 5 || !format || !key_id || !algorithm ||
        !payload || !signature) {
        result.status = EnvelopeStatus::bad_shape;
        return result;
    }
    if (*format != kEnvelopeFormat) {
        result.status = EnvelopeStatus::unknown_format;
        return result;
    }
    if (*algorithm != kEnvelopeAlgorithm) {
        result.status = EnvelopeStatus::unknown_algorithm;
        return result;
    }
    if (!is_key_id(*key_id)) {
        result.status = EnvelopeStatus::bad_key_id;
        return result;
    }
    auto payload_bytes = decode_base64url(*payload);
    auto signature_bytes = decode_base64url(*signature);
    if (!payload_bytes || !signature_bytes) {
        result.status = EnvelopeStatus::bad_encoding;
        return result;
    }
    if (signature_bytes->size() != kSignatureBytes) {
        result.status = EnvelopeStatus::bad_signature_size;
        return result;
    }
    if (payload_bytes->empty() || payload_bytes->size() > kMaxPayloadBytes) {
        result.status = EnvelopeStatus::bad_payload_size;
        return result;
    }
    result.envelope.key_id = *key_id;
    result.envelope.payload = std::move(*payload_bytes);
    result.envelope.signature = std::move(*signature_bytes);
    return result;
}

EnvelopeStatus verify_envelope(const Envelope& envelope,
                               std::span<const TrustedKey> keys,
                               std::string_view channel,
                               const SignatureVerifier& verifier) {
    const TrustedKey* key = nullptr;
    for (const auto& candidate : keys) {
        if (candidate.key_id == envelope.key_id &&
            candidate.channel == channel) {
            key = &candidate;
            break;
        }
    }
    if (key == nullptr || key->public_blob.size() != kPublicBlobBytes)
        return EnvelopeStatus::unknown_key;
#if defined(TDUR_LAUNCHER_FIXTURE)
    if (mutant_active("skip-signature"))
        return EnvelopeStatus::ok;
#endif
    if (!verifier.verify(key->public_blob, envelope.payload,
                         envelope.signature))
        return EnvelopeStatus::signature_mismatch;
    return EnvelopeStatus::ok;
}

std::string write_envelope(std::string_view key_id,
                           std::span<const std::uint8_t> payload,
                           std::span<const std::uint8_t> signature) {
    std::string text = "{\n  \"format\": ";
    text += json::quote(kEnvelopeFormat);
    text += ",\n  \"key_id\": ";
    text += json::quote(key_id);
    text += ",\n  \"algorithm\": ";
    text += json::quote(kEnvelopeAlgorithm);
    text += ",\n  \"payload\": ";
    text += json::quote(encode_base64url(payload));
    text += ",\n  \"signature\": ";
    text += json::quote(encode_base64url(signature));
    text += "\n}\n";
    return text;
}

} // namespace tdur::launcher
