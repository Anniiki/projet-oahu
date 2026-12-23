#include "tdur/launcher/platform.hpp"

#include <windows.h>

#include <bcrypt.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace tdur::launcher {
namespace {

bool succeeded(NTSTATUS status) { return status >= 0; }

PUCHAR bytes_for_cng(const std::uint8_t* data) {
    // CNG takes non-const pointers for input buffers it does not modify.
    return const_cast<PUCHAR>(reinterpret_cast<const UCHAR*>(data));
}

} // namespace

Sha256Hasher::Sha256Hasher() {
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (!succeeded(BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0,
                                    nullptr, 0, 0)))
        throw std::runtime_error("SHA-256 is unavailable");
    hash_ = hash;
}

Sha256Hasher::~Sha256Hasher() {
    if (hash_ != nullptr)
        BCryptDestroyHash(static_cast<BCRYPT_HASH_HANDLE>(hash_));
}

void Sha256Hasher::update(std::span<const std::uint8_t> bytes) {
    constexpr std::size_t chunk = 1u << 20;
    for (std::size_t offset = 0; offset < bytes.size(); offset += chunk) {
        const auto length = std::min(chunk, bytes.size() - offset);
        if (!succeeded(BCryptHashData(static_cast<BCRYPT_HASH_HANDLE>(hash_),
                                      bytes_for_cng(bytes.data() + offset),
                                      static_cast<ULONG>(length), 0)))
            throw std::runtime_error("SHA-256 failed");
    }
}

Sha256 Sha256Hasher::finish() {
    Sha256 digest;
    if (!succeeded(BCryptFinishHash(
            static_cast<BCRYPT_HASH_HANDLE>(hash_), digest.bytes.data(),
            static_cast<ULONG>(digest.bytes.size()), 0)))
        throw std::runtime_error("SHA-256 failed");
    return digest;
}

Sha256 sha256_of(std::span<const std::uint8_t> bytes) {
    Sha256Hasher hasher;
    hasher.update(bytes);
    return hasher.finish();
}

Sha256 sha256_of(std::string_view bytes) {
    return sha256_of(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
}

std::string key_id_of(std::span<const std::uint8_t> public_blob) {
    const auto digest = sha256_of(public_blob);
    return encode_hex(std::span<const std::uint8_t>(digest.bytes).first(8));
}

bool CngVerifier::verify(std::span<const std::uint8_t> public_blob,
                         std::span<const std::uint8_t> message,
                         std::span<const std::uint8_t> signature) const {
    if (public_blob.size() != kPublicBlobBytes ||
        signature.size() != kSignatureBytes)
        return false;
    BCRYPT_ECCKEY_BLOB header{};
    std::memcpy(&header, public_blob.data(), sizeof(header));
    if (header.dwMagic != BCRYPT_ECDSA_PUBLIC_P256_MAGIC || header.cbKey != 32)
        return false;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (!succeeded(BCryptOpenAlgorithmProvider(
            &algorithm, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0)))
        return false;
    BCRYPT_KEY_HANDLE key = nullptr;
    const bool imported = succeeded(
        BCryptImportKeyPair(algorithm, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key,
                            bytes_for_cng(public_blob.data()),
                            static_cast<ULONG>(public_blob.size()), 0));
    bool valid = false;
    if (imported) {
        const auto digest = sha256_of(message);
        valid = succeeded(BCryptVerifySignature(
            key, nullptr, bytes_for_cng(digest.bytes.data()),
            static_cast<ULONG>(digest.bytes.size()),
            bytes_for_cng(signature.data()),
            static_cast<ULONG>(signature.size()), 0));
        BCryptDestroyKey(key);
    }
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return valid;
}

} // namespace tdur::launcher
