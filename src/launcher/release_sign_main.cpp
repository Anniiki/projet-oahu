// tdur_release_sign.exe: the publisher's signing tool.
// Never shipped to players.
//
//   create-key --name NAME       P-256 key in the user's CNG key store, not
//                                exportable: its private part never exists
//                                in a file and is never printed
//   public-key --name NAME       key identifier and public blob (hex)
//   sign --name NAME --payload FILE --out FILE
//   ephemeral --out-dir DIR      throw-away key for tests only; its private
//                                blob goes to DIR\private.blob
//   sign --ephemeral-private FILE --payload FILE --out FILE
//   verify --public-blob HEX --envelope FILE
//
// Every signature is verified with the public key before the envelope is
// written, and an existing output file is never replaced.

#include "tdur/launcher/command_line.hpp"
#include "tdur/launcher/envelope.hpp"
#include "tdur/launcher/platform.hpp"

#include <windows.h>

#include <bcrypt.h>
#include <ncrypt.h>

#include <exception>
#include <format>

namespace {

using namespace tdur::launcher;
namespace fs = std::filesystem;

class StorageProvider {
  public:
    StorageProvider() {
        status_ =
            NCryptOpenStorageProvider(&handle_, MS_KEY_STORAGE_PROVIDER, 0);
    }
    ~StorageProvider() {
        if (handle_ != 0)
            NCryptFreeObject(handle_);
    }
    StorageProvider(const StorageProvider&) = delete;
    StorageProvider& operator=(const StorageProvider&) = delete;
    bool ok() const { return status_ == ERROR_SUCCESS; }
    NCRYPT_PROV_HANDLE get() const { return handle_; }

  private:
    NCRYPT_PROV_HANDLE handle_ = 0;
    SECURITY_STATUS status_ = 0;
};

class PersistedKey {
  public:
    PersistedKey() = default;
    ~PersistedKey() {
        if (handle != 0)
            NCryptFreeObject(handle);
    }
    PersistedKey(const PersistedKey&) = delete;
    PersistedKey& operator=(const PersistedKey&) = delete;
    NCRYPT_KEY_HANDLE handle = 0;
};

class EcdsaAlgorithm {
  public:
    EcdsaAlgorithm() {
        if (BCryptOpenAlgorithmProvider(&handle_, BCRYPT_ECDSA_P256_ALGORITHM,
                                        nullptr, 0) < 0)
            handle_ = nullptr;
    }
    ~EcdsaAlgorithm() {
        if (handle_ != nullptr)
            BCryptCloseAlgorithmProvider(handle_, 0);
    }
    EcdsaAlgorithm(const EcdsaAlgorithm&) = delete;
    EcdsaAlgorithm& operator=(const EcdsaAlgorithm&) = delete;
    BCRYPT_ALG_HANDLE get() const { return handle_; }

  private:
    BCRYPT_ALG_HANDLE handle_ = nullptr;
};

class EphemeralKey {
  public:
    EphemeralKey() = default;
    ~EphemeralKey() {
        if (handle != nullptr)
            BCryptDestroyKey(handle);
    }
    EphemeralKey(const EphemeralKey&) = delete;
    EphemeralKey& operator=(const EphemeralKey&) = delete;
    BCRYPT_KEY_HANDLE handle = nullptr;
};

int fail(const std::string& message) {
    write_standard_error("tdur_release_sign: " + message + "\n");
    return 1;
}

std::string key_report(const std::vector<std::uint8_t>& blob) {
    JsonObject result;
    result.text("key_id", key_id_of(blob));
    result.text("public_blob", encode_hex(blob));
    return result.str();
}

std::optional<std::vector<std::uint8_t>>
export_persisted_public(NCRYPT_KEY_HANDLE key) {
    DWORD size = 0;
    if (NCryptExportKey(key, 0, BCRYPT_ECCPUBLIC_BLOB, nullptr, nullptr, 0,
                        &size, 0) != ERROR_SUCCESS ||
        size != kPublicBlobBytes)
        return std::nullopt;
    std::vector<std::uint8_t> blob(size);
    if (NCryptExportKey(key, 0, BCRYPT_ECCPUBLIC_BLOB, nullptr, blob.data(),
                        size, &size, 0) != ERROR_SUCCESS ||
        size != kPublicBlobBytes)
        return std::nullopt;
    return blob;
}

std::optional<std::vector<std::uint8_t>> export_ephemeral(BCRYPT_KEY_HANDLE key,
                                                          LPCWSTR type) {
    ULONG size = 0;
    if (BCryptExportKey(key, nullptr, type, nullptr, 0, &size, 0) < 0 ||
        size == 0 || size > 1024)
        return std::nullopt;
    std::vector<std::uint8_t> blob(size);
    if (BCryptExportKey(key, nullptr, type, blob.data(), size, &size, 0) < 0)
        return std::nullopt;
    blob.resize(size);
    return blob;
}

bool open_persisted(const StorageProvider& provider, const std::wstring& name,
                    PersistedKey& key, std::string& error) {
    const SECURITY_STATUS status =
        NCryptOpenKey(provider.get(), &key.handle, name.c_str(), 0, 0);
    if (status != ERROR_SUCCESS) {
        error = std::format("key not found (status 0x{:08x})",
                            static_cast<unsigned long>(status));
        return false;
    }
    return true;
}

int create_key(const std::wstring& name) {
    StorageProvider provider;
    if (!provider.ok())
        return fail("the CNG key store is unavailable");
    PersistedKey key;
    const SECURITY_STATUS created = NCryptCreatePersistedKey(
        provider.get(), &key.handle, NCRYPT_ECDSA_P256_ALGORITHM, name.c_str(),
        0, 0);
    if (created == NTE_EXISTS)
        return fail("a key of that name already exists; nothing replaced");
    if (created != ERROR_SUCCESS)
        return fail(std::format("key not created (status 0x{:08x})",
                                static_cast<unsigned long>(created)));
    DWORD policy = 0; // not exportable
    if (NCryptSetProperty(key.handle, NCRYPT_EXPORT_POLICY_PROPERTY,
                          reinterpret_cast<PBYTE>(&policy), sizeof(policy),
                          NCRYPT_PERSIST_FLAG) != ERROR_SUCCESS ||
        NCryptFinalizeKey(key.handle, 0) != ERROR_SUCCESS)
        return fail("key not finalized");
    const auto blob = export_persisted_public(key.handle);
    if (!blob)
        return fail("public key not exported");
    write_standard_output(key_report(*blob));
    return 0;
}

int public_key(const std::wstring& name) {
    StorageProvider provider;
    PersistedKey key;
    std::string error;
    if (!provider.ok() || !open_persisted(provider, name, key, error))
        return fail(error.empty() ? "the CNG key store is unavailable" : error);
    const auto blob = export_persisted_public(key.handle);
    if (!blob)
        return fail("public key not exported");
    write_standard_output(key_report(*blob));
    return 0;
}

struct Signature {
    std::vector<std::uint8_t> bytes;
    std::vector<std::uint8_t> public_blob;
};

std::optional<Signature> sign_persisted(const std::wstring& name,
                                        const Sha256& digest,
                                        std::string& error) {
    StorageProvider provider;
    PersistedKey key;
    if (!provider.ok() || !open_persisted(provider, name, key, error))
        return std::nullopt;
    Signature signature;
    signature.bytes.resize(kSignatureBytes);
    Sha256 hash = digest;
    DWORD size = 0;
    if (NCryptSignHash(key.handle, nullptr, hash.bytes.data(),
                       static_cast<DWORD>(hash.bytes.size()),
                       signature.bytes.data(),
                       static_cast<DWORD>(signature.bytes.size()), &size,
                       0) != ERROR_SUCCESS ||
        size != kSignatureBytes) {
        error = "signature failed";
        return std::nullopt;
    }
    const auto blob = export_persisted_public(key.handle);
    if (!blob) {
        error = "public key not exported";
        return std::nullopt;
    }
    signature.public_blob = *blob;
    return signature;
}

std::optional<Signature> sign_ephemeral(const fs::path& private_file,
                                        const Sha256& digest,
                                        std::string& error) {
    std::string blob;
    if (!read_small_file(private_file, 1024, blob, error))
        return std::nullopt;
    const EcdsaAlgorithm algorithm;
    EphemeralKey key;
    if (algorithm.get() == nullptr ||
        BCryptImportKeyPair(algorithm.get(), nullptr, BCRYPT_ECCPRIVATE_BLOB,
                            &key.handle, reinterpret_cast<PUCHAR>(blob.data()),
                            static_cast<ULONG>(blob.size()), 0) < 0) {
        error = "private blob not imported";
        return std::nullopt;
    }
    Signature signature;
    signature.bytes.resize(kSignatureBytes);
    Sha256 hash = digest;
    ULONG size = 0;
    if (BCryptSignHash(
            key.handle, nullptr, hash.bytes.data(),
            static_cast<ULONG>(hash.bytes.size()), signature.bytes.data(),
            static_cast<ULONG>(signature.bytes.size()), &size, 0) < 0 ||
        size != kSignatureBytes) {
        error = "signature failed";
        return std::nullopt;
    }
    const auto public_blob =
        export_ephemeral(key.handle, BCRYPT_ECCPUBLIC_BLOB);
    if (!public_blob || public_blob->size() != kPublicBlobBytes) {
        error = "public key not exported";
        return std::nullopt;
    }
    signature.public_blob = *public_blob;
    return signature;
}

int ephemeral(const fs::path& folder) {
    const EcdsaAlgorithm algorithm;
    EphemeralKey key;
    if (algorithm.get() == nullptr ||
        BCryptGenerateKeyPair(algorithm.get(), &key.handle, 256, 0) < 0 ||
        BCryptFinalizeKeyPair(key.handle, 0) < 0)
        return fail("ephemeral key not generated");
    const auto private_blob =
        export_ephemeral(key.handle, BCRYPT_ECCPRIVATE_BLOB);
    const auto public_blob =
        export_ephemeral(key.handle, BCRYPT_ECCPUBLIC_BLOB);
    if (!private_blob || !public_blob ||
        public_blob->size() != kPublicBlobBytes)
        return fail("ephemeral key not exported");
    std::string error;
    const std::string_view bytes(
        reinterpret_cast<const char*>(private_blob->data()),
        private_blob->size());
    if (!write_new_file(folder / L"private.blob", bytes, error))
        return fail(error);
    write_standard_output(key_report(*public_blob));
    return 0;
}

int sign(const Arguments& arguments) {
    std::string payload;
    std::string error;
    if (!read_small_file(fs::path(*arguments.value(L"--payload")),
                         kMaxPayloadBytes, payload, error))
        return fail(error);
    if (payload.empty())
        return fail("empty payload");
    const Sha256 digest = sha256_of(payload);
    std::optional<Signature> signature;
    if (const auto* name = arguments.value(L"--name"))
        signature = sign_persisted(*name, digest, error);
    else
        signature = sign_ephemeral(
            fs::path(*arguments.value(L"--ephemeral-private")), digest, error);
    if (!signature)
        return fail(error);
    const std::span<const std::uint8_t> payload_bytes(
        reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());
    const CngVerifier verifier;
    if (!verifier.verify(signature->public_blob, payload_bytes,
                         signature->bytes))
        return fail("the new signature does not verify; nothing written");
    const std::string envelope = write_envelope(
        key_id_of(signature->public_blob), payload_bytes, signature->bytes);
    if (!write_new_file(fs::path(*arguments.value(L"--out")), envelope, error))
        return fail(error);
    write_standard_output(key_report(signature->public_blob));
    return 0;
}

int verify(const Arguments& arguments) {
    const auto blob = decode_hex(narrow(*arguments.value(L"--public-blob")));
    if (!blob || blob->size() != kPublicBlobBytes)
        return fail("invalid public blob");
    std::string text;
    std::string error;
    if (!read_small_file(fs::path(*arguments.value(L"--envelope")),
                         kMaxEnvelopeBytes, text, error))
        return fail(error);
    const auto parsed = parse_envelope(text);
    JsonObject result;
    if (parsed.status != EnvelopeStatus::ok) {
        result.text("status", describe(parsed.status));
        write_standard_output(result.str());
        return 1;
    }
    const std::string key_id = key_id_of(*blob);
    const TrustedKey key{key_id, "any", *blob};
    const CngVerifier verifier;
    const auto status = verify_envelope(
        parsed.envelope, std::span<const TrustedKey>(&key, 1), "any", verifier);
    result.text("status", describe(status));
    write_standard_output(result.str());
    return status == EnvelopeStatus::ok ? 0 : 1;
}

int run(const std::vector<std::wstring>& args) {
    if (args.empty())
        return fail("command required: create-key, public-key, sign, "
                    "ephemeral or verify");
    const std::wstring command = args.front();
    const std::vector<std::wstring> rest(args.begin() + 1, args.end());
    std::string error;
    if (command == L"create-key" || command == L"public-key") {
        const auto arguments = parse_arguments(rest, {}, {L"--name"}, error);
        if (!arguments || !arguments->value(L"--name"))
            return fail(error.empty() ? "--name required" : error);
        return command == L"create-key"
                   ? create_key(*arguments->value(L"--name"))
                   : public_key(*arguments->value(L"--name"));
    }
    if (command == L"ephemeral") {
        const auto arguments = parse_arguments(rest, {}, {L"--out-dir"}, error);
        if (!arguments || !arguments->value(L"--out-dir"))
            return fail(error.empty() ? "--out-dir required" : error);
        return ephemeral(fs::path(*arguments->value(L"--out-dir")));
    }
    if (command == L"sign") {
        const auto arguments = parse_arguments(
            rest, {},
            {L"--name", L"--ephemeral-private", L"--payload", L"--out"}, error);
        if (!arguments)
            return fail(error);
        const bool persisted = arguments->value(L"--name") != nullptr;
        const bool throwaway =
            arguments->value(L"--ephemeral-private") != nullptr;
        if (persisted == throwaway || !arguments->value(L"--payload") ||
            !arguments->value(L"--out"))
            return fail("sign needs --payload, --out and exactly one of "
                        "--name or --ephemeral-private");
        return sign(*arguments);
    }
    if (command == L"verify") {
        const auto arguments =
            parse_arguments(rest, {}, {L"--public-blob", L"--envelope"}, error);
        if (!arguments || !arguments->value(L"--public-blob") ||
            !arguments->value(L"--envelope"))
            return fail(error.empty() ? "verify needs --public-blob and "
                                        "--envelope"
                                      : error);
        return verify(*arguments);
    }
    return fail("unknown command " + narrow(command));
}

} // namespace

int wmain(int, wchar_t**) {
    try {
        return run(arguments_of_process());
    } catch (const std::exception& error) {
        return fail(error.what());
    }
}
