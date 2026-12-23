#pragma once

// Windows services used by the launcher's update path: SHA-256 and ECDSA
// through CNG, files written without ever following a reparse point, the
// per-root mutex and HTTPS through WinHTTP. New policy of the launcher.

#include "tdur/launcher/basics.hpp"
#include "tdur/launcher/envelope.hpp"
#include "tdur/launcher/url_policy.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::launcher {

std::wstring widen(std::string_view utf8);
std::string narrow(std::wstring_view wide);

class Sha256Hasher {
  public:
    Sha256Hasher();
    ~Sha256Hasher();
    Sha256Hasher(const Sha256Hasher&) = delete;
    Sha256Hasher& operator=(const Sha256Hasher&) = delete;
    void update(std::span<const std::uint8_t> bytes);
    Sha256 finish();

  private:
    void* hash_ = nullptr;
};

Sha256 sha256_of(std::span<const std::uint8_t> bytes);
Sha256 sha256_of(std::string_view bytes);

// SHA-256 of the public key blob, first 8 bytes in hexadecimal.
std::string key_id_of(std::span<const std::uint8_t> public_blob);

class CngVerifier final : public SignatureVerifier {
  public:
    bool verify(std::span<const std::uint8_t> public_blob,
                std::span<const std::uint8_t> message,
                std::span<const std::uint8_t> signature) const override;
};

struct FileDigest {
    std::uint64_t size = 0;
    Sha256 sha256;
};

// Regular files only: a reparse point or a folder is refused.
bool hash_file(const std::filesystem::path& file, FileDigest& out,
               std::string& error);
bool read_small_file(const std::filesystem::path& file, std::size_t max_bytes,
                     std::string& out, std::string& error);
// New file, flushed to disk; fails if the file exists.
bool write_new_file(const std::filesystem::path& file, std::string_view bytes,
                    std::string& error);
// Temporary file beside the target, flushed, then renamed over it.
bool write_file_atomically(const std::filesystem::path& file,
                           std::string_view bytes, std::string& error);

bool path_exists(const std::filesystem::path& path);
// The long names of a path. A part that is gone keeps the name it was given,
// after the long names of the folders that still exist.
std::filesystem::path long_form(const std::filesystem::path& path);
bool is_plain_directory(const std::filesystem::path& path);
bool is_plain_file(const std::filesystem::path& path);
// Creates the folder if missing; an existing reparse point or file fails.
bool ensure_plain_directory(const std::filesystem::path& path,
                            std::string& error);
// Deletes a tree; a reparse point is removed itself, never followed.
bool remove_tree(const std::filesystem::path& path, std::string& error);
// Renames the folder aside (<name>.retire-...) first, then deletes it: an
// interrupted deletion never leaves a half folder under its own name.
bool retire_folder(const std::filesystem::path& path, std::string& error);
inline constexpr std::wstring_view kRetiredMark = L".retire-";
// Rename on the same volume; fails if the destination exists.
bool rename_new(const std::filesystem::path& from,
                const std::filesystem::path& to, std::string& error);

// Installation roots are private to the user: created with a protected DACL
// (the user, SYSTEM and Administrators), and refused when their owner is
// someone else, when they have no DACL, or when any other account may write
// in them or in what they hold (inherit-only rules included).
bool create_private_directory(const std::filesystem::path& path,
                              std::string& error);
bool others_may_write(const std::filesystem::path& path, bool& others,
                      std::string& error);
// The root exists (created private when missing) and is private.
bool ensure_private_root(const std::filesystem::path& root, std::string& error);

struct TreeEntry {
    std::string path; // relative, '/' separated, as found on disk
    bool directory = false;
    bool reparse_point = false;
};
bool list_tree(const std::filesystem::path& root, std::vector<TreeEntry>& out,
               std::string& error);

// Copies a file while hashing it; the copy must match size and digest.
bool copy_verified(const std::filesystem::path& from,
                   const std::filesystem::path& to, const FileDigest& expected,
                   std::string& error);

// Writes a new file chunk by chunk; truncate() restarts it for a retry.
class FileWriter {
  public:
    explicit FileWriter(const std::filesystem::path& file);
    ~FileWriter();
    FileWriter(const FileWriter&) = delete;
    FileWriter& operator=(const FileWriter&) = delete;
    bool ok() const { return handle_ != nullptr; }
    const std::string& error() const { return error_; }
    bool write(std::span<const std::uint8_t> bytes);
    bool truncate();
    bool finish();

  private:
    void* handle_ = nullptr;
    std::string error_;
};

// Serializes the bootstrap, updates and game sessions of one root:
// Local\ProjetOahu-racine-<16 hexadecimal digits of the final root path>.
class RootMutex {
  public:
    RootMutex() = default;
    ~RootMutex();
    RootMutex(RootMutex&& other) noexcept;
    RootMutex& operator=(RootMutex&& other) noexcept;
    RootMutex(const RootMutex&) = delete;
    RootMutex& operator=(const RootMutex&) = delete;
    static std::optional<RootMutex> acquire(const std::filesystem::path& root,
                                            unsigned wait_ms,
                                            std::string& error);

  private:
    void* handle_ = nullptr;
};
std::wstring root_mutex_name(const std::filesystem::path& root);

struct HttpResult {
    unsigned status = 0;
    std::string location;
    std::uint64_t retry_after_seconds = 0;
    bool aborted = false; // the sink refused more data
};

using ByteSink = std::function<bool(std::span<const std::uint8_t>)>;

class HttpTransport {
  public:
    virtual ~HttpTransport() = default;
    // One GET, redirects not followed. The body of a 200 answer goes to sink.
    virtual bool get(const Url& url, const ByteSink& sink, HttpResult& result,
                     std::string& error) = 0;
};

struct HttpTimeouts {
    int resolve_ms = 15000;
    int connect_ms = 15000;
    int send_ms = 30000;
    int receive_ms = 30000;
};

class WinHttpTransport final : public HttpTransport {
  public:
    WinHttpTransport(const std::wstring& user_agent, HttpTimeouts timeouts,
                     bool direct_connection);
    ~WinHttpTransport() override;
    WinHttpTransport(const WinHttpTransport&) = delete;
    WinHttpTransport& operator=(const WinHttpTransport&) = delete;
    bool ok() const { return session_ != nullptr; }
    bool get(const Url& url, const ByteSink& sink, HttpResult& result,
             std::string& error) override;

  private:
    void* session_ = nullptr;
};

// Appends dated lines to <directory>\<name>-YYYYMMDD.log; never throws.
class Logger {
  public:
    Logger() = default;
    Logger(std::filesystem::path directory, std::string name,
           bool mirror_to_stderr);
    void line(std::string_view text) const;

  private:
    std::filesystem::path directory_;
    std::string name_;
    bool mirror_ = false;
};

std::string utc_timestamp();

} // namespace tdur::launcher
