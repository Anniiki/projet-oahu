#include "tdur/launcher/platform.hpp"

#include <windows.h>

#include <aclapi.h>
#include <sddl.h>

#include <algorithm>
#include <atomic>
#include <format>
#include <utility>

namespace tdur::launcher {
namespace fs = std::filesystem;
namespace {

class Handle {
  public:
    explicit Handle(HANDLE handle) : handle_(handle) {}
    ~Handle() {
        if (valid())
            CloseHandle(handle_);
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    bool valid() const {
        return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
    }
    HANDLE get() const { return handle_; }

  private:
    HANDLE handle_;
};

std::string describe_error(std::string_view what, const fs::path& path,
                           DWORD code) {
    return std::format("{} {} (error {})", what, narrow(path.wstring()), code);
}

bool write_all(HANDLE handle, std::span<const std::uint8_t> bytes) {
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto chunk = static_cast<DWORD>(
            std::min<std::size_t>(bytes.size() - offset, 1u << 20));
        DWORD written = 0;
        if (!WriteFile(handle, bytes.data() + offset, chunk, &written,
                       nullptr) ||
            written == 0)
            return false;
        offset += written;
    }
    return true;
}

std::span<const std::uint8_t> as_bytes(std::string_view text) {
    return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

// Opens a regular file for reading; reparse points and folders refused.
HANDLE open_regular_file(const fs::path& file, std::string& error) {
    // Sharing deletion lets a concurrent atomic replace of the file succeed;
    // writers are still excluded while the file is read.
    HANDLE handle = CreateFileW(
        file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        error = describe_error("cannot open", file, GetLastError());
        return INVALID_HANDLE_VALUE;
    }
    FILE_ATTRIBUTE_TAG_INFO tag{};
    if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &tag,
                                      sizeof(tag)) ||
        (tag.FileAttributes &
         (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) {
        CloseHandle(handle);
        error = "not a regular file: " + narrow(file.wstring());
        return INVALID_HANDLE_VALUE;
    }
    return handle;
}

bool remove_tree_at(const fs::path& path, int depth, std::string& error) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND)
            return true;
        error = describe_error("cannot inspect", path, code);
        return false;
    }
    if (depth > 32) {
        error = "tree too deep: " + narrow(path.wstring());
        return false;
    }
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        // Remove the link itself; its target is never visited.
        const BOOL removed = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0
                                 ? RemoveDirectoryW(path.c_str())
                                 : DeleteFileW(path.c_str());
        if (!removed)
            error = describe_error("cannot remove link", path, GetLastError());
        return removed != FALSE;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        std::vector<std::wstring> names;
        WIN32_FIND_DATAW data{};
        const HANDLE find =
            FindFirstFileExW((path / L"*").c_str(), FindExInfoBasic, &data,
                             FindExSearchNameMatch, nullptr, 0);
        if (find == INVALID_HANDLE_VALUE) {
            const DWORD code = GetLastError();
            if (code != ERROR_FILE_NOT_FOUND) {
                error = describe_error("cannot list", path, code);
                return false;
            }
        } else {
            do {
                const std::wstring name = data.cFileName;
                if (name != L"." && name != L"..")
                    names.push_back(name);
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
        for (const auto& name : names) {
            if (!remove_tree_at(path / name, depth + 1, error))
                return false;
        }
        if (!RemoveDirectoryW(path.c_str())) {
            error =
                describe_error("cannot remove folder", path, GetLastError());
            return false;
        }
        return true;
    }
    if ((attributes & FILE_ATTRIBUTE_READONLY) != 0)
        SetFileAttributesW(path.c_str(),
                           attributes & ~DWORD{FILE_ATTRIBUTE_READONLY});
    if (!DeleteFileW(path.c_str())) {
        error = describe_error("cannot remove file", path, GetLastError());
        return false;
    }
    return true;
}

bool list_tree_at(const fs::path& root, const std::string& prefix, int depth,
                  std::vector<TreeEntry>& out, std::string& error) {
    if (depth > 8) {
        error = "tree too deep: " + narrow(root.wstring());
        return false;
    }
    const fs::path folder = prefix.empty() ? root : root / widen(prefix);
    WIN32_FIND_DATAW data{};
    const HANDLE find =
        FindFirstFileExW((folder / L"*").c_str(), FindExInfoBasic, &data,
                         FindExSearchNameMatch, nullptr, 0);
    if (find == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND)
            return true;
        error = describe_error("cannot list", folder, code);
        return false;
    }
    std::vector<TreeEntry> found;
    do {
        const std::wstring name = data.cFileName;
        if (name == L"." || name == L"..")
            continue;
        TreeEntry entry;
        entry.path =
            prefix.empty() ? narrow(name) : prefix + "/" + narrow(name);
        entry.directory =
            (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        entry.reparse_point =
            (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
        found.push_back(std::move(entry));
    } while (FindNextFileW(find, &data));
    FindClose(find);
    for (auto& entry : found) {
        const bool descend = entry.directory && !entry.reparse_point;
        const std::string path = entry.path;
        out.push_back(std::move(entry));
        if (descend && !list_tree_at(root, path, depth + 1, out, error))
            return false;
    }
    return true;
}

std::atomic<unsigned> temporary_counter{0};

} // namespace

std::wstring widen(std::string_view utf8) {
    if (utf8.empty())
        return {};
    const int length =
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                            static_cast<int>(utf8.size()), nullptr, 0);
    if (length <= 0)
        return {};
    std::wstring out(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                        static_cast<int>(utf8.size()), out.data(), length);
    return out;
}

std::string narrow(std::wstring_view wide) {
    if (wide.empty())
        return {};
    const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                           static_cast<int>(wide.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (length <= 0)
        return {};
    std::string out(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        out.data(), length, nullptr, nullptr);
    return out;
}

bool hash_file(const fs::path& file, FileDigest& out, std::string& error) {
    const Handle handle(open_regular_file(file, error));
    if (!handle.valid())
        return false;
    Sha256Hasher hasher;
    std::vector<std::uint8_t> buffer(1u << 20);
    std::uint64_t total = 0;
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(handle.get(), buffer.data(),
                      static_cast<DWORD>(buffer.size()), &read, nullptr)) {
            error = describe_error("cannot read", file, GetLastError());
            return false;
        }
        if (read == 0)
            break;
        hasher.update(std::span<const std::uint8_t>(buffer.data(), read));
        total += read;
    }
    out.size = total;
    out.sha256 = hasher.finish();
    return true;
}

bool read_small_file(const fs::path& file, std::size_t max_bytes,
                     std::string& out, std::string& error) {
    const Handle handle(open_regular_file(file, error));
    if (!handle.valid())
        return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(handle.get(), &size) || size.QuadPart < 0 ||
        static_cast<std::uint64_t>(size.QuadPart) > max_bytes) {
        error = "file too large or unreadable: " + narrow(file.wstring());
        return false;
    }
    out.assign(static_cast<std::size_t>(size.QuadPart), '\0');
    std::size_t offset = 0;
    while (offset < out.size()) {
        DWORD read = 0;
        if (!ReadFile(handle.get(), out.data() + offset,
                      static_cast<DWORD>(out.size() - offset), &read,
                      nullptr) ||
            read == 0) {
            error = describe_error("cannot read", file, GetLastError());
            return false;
        }
        offset += read;
    }
    return true;
}

bool write_new_file(const fs::path& file, std::string_view bytes,
                    std::string& error) {
    const HANDLE raw = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr,
                                   CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        error = describe_error("cannot create", file, GetLastError());
        return false;
    }
    bool ok = false;
    {
        const Handle handle(raw);
        ok = write_all(handle.get(), as_bytes(bytes)) &&
             FlushFileBuffers(handle.get()) != FALSE;
        if (!ok)
            error = describe_error("cannot write", file, GetLastError());
    }
    if (!ok)
        DeleteFileW(file.c_str());
    return ok;
}

bool write_file_atomically(const fs::path& file, std::string_view bytes,
                           std::string& error) {
    fs::path temporary = file;
    temporary += std::format(L".tmp-{}-{}", GetCurrentProcessId(),
                             temporary_counter.fetch_add(1));
    if (!write_new_file(temporary, bytes, error))
        return false;
    // A reader that does not share deletion, or a scanner, may hold the
    // target for a moment: a few short retries.
    for (int attempt = 0;; ++attempt) {
        if (MoveFileExW(temporary.c_str(), file.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return true;
        const DWORD code = GetLastError();
        if ((code != ERROR_SHARING_VIOLATION && code != ERROR_ACCESS_DENIED) ||
            attempt == 9) {
            error = describe_error("cannot replace", file, code);
            DeleteFileW(temporary.c_str());
            return false;
        }
        Sleep(50);
    }
}

fs::path long_form(const fs::path& path) {
    const fs::path normal = path.lexically_normal();
    const DWORD size = GetLongPathNameW(normal.c_str(), nullptr, 0);
    if (size != 0) {
        std::wstring text(size, L'\0');
        const DWORD length =
            GetLongPathNameW(normal.c_str(), text.data(), size);
        if (length != 0 && length < size) {
            text.resize(length);
            return fs::path(text);
        }
    }
    const fs::path parent = normal.parent_path();
    if (parent.empty() || parent == normal)
        return normal;
    return long_form(parent) / normal.filename();
}

bool path_exists(const fs::path& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool is_plain_directory(const fs::path& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
           (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

bool is_plain_file(const fs::path& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes &
            (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0;
}

bool ensure_plain_directory(const fs::path& path, std::string& error) {
    if (is_plain_directory(path))
        return true;
    if (path_exists(path)) {
        error = "not a plain folder: " + narrow(path.wstring());
        return false;
    }
    if (!CreateDirectoryW(path.c_str(), nullptr)) {
        const DWORD code = GetLastError();
        if (code == ERROR_ALREADY_EXISTS && is_plain_directory(path))
            return true;
        error = describe_error("cannot create folder", path, code);
        return false;
    }
    return true;
}

bool remove_tree(const fs::path& path, std::string& error) {
    return remove_tree_at(path, 0, error);
}

bool rename_new(const fs::path& from, const fs::path& to, std::string& error) {
    if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH)) {
        error = describe_error("cannot rename", from, GetLastError());
        return false;
    }
    return true;
}

bool retire_folder(const fs::path& path, std::string& error) {
    if (!path_exists(path))
        return true;
    fs::path aside = path;
    aside += std::wstring(kRetiredMark);
    aside += std::format(L"{}-{}", GetCurrentProcessId(),
                         temporary_counter.fetch_add(1));
    if (!rename_new(path, aside, error))
        return false;
    return remove_tree(aside, error);
}

namespace {

std::wstring current_user_sid() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return {};
    const Handle guard(token);
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    if (size == 0)
        return {};
    std::vector<std::uint8_t> buffer(size);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), size, &size))
        return {};
    const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
    LPWSTR text = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &text))
        return {};
    std::wstring result = text;
    LocalFree(text);
    return result;
}

// The user's SID as bytes; empty when the token cannot be read.
std::vector<std::uint8_t> current_user_sid_bytes() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return {};
    const Handle guard(token);
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    if (size == 0)
        return {};
    std::vector<std::uint8_t> buffer(size);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), size, &size))
        return {};
    const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
    const DWORD length = GetLengthSid(user->User.Sid);
    std::vector<std::uint8_t> sid(length);
    if (length == 0 || !CopySid(length, sid.data(), user->User.Sid))
        return {};
    return sid;
}

bool is_well_known(PSID sid, WELL_KNOWN_SID_TYPE type) {
    BYTE well_known[SECURITY_MAX_SID_SIZE]{};
    DWORD size = sizeof(well_known);
    return CreateWellKnownSid(type, nullptr, well_known, &size) &&
           EqualSid(sid, well_known);
}

// The owner of a private root, and the only accounts that may write in it.
bool is_trusted_owner(PSID sid, PSID user) {
    return EqualSid(sid, user) || is_well_known(sid, WinLocalSystemSid) ||
           is_well_known(sid, WinBuiltinAdministratorsSid);
}

// The creator-owner placeholder of inherited rules stands for whoever
// creates a file inside, who must already be one of the trusted accounts.
bool is_trusted_writer(PSID sid, PSID user) {
    return is_trusted_owner(sid, user) ||
           is_well_known(sid, WinCreatorOwnerSid);
}

} // namespace

bool create_private_directory(const fs::path& path, std::string& error) {
    const std::wstring user = current_user_sid();
    if (user.empty()) {
        error = "cannot read the user's identity";
        return false;
    }
    // Protected DACL: full control for SYSTEM, Administrators and the user,
    // inherited by files and folders; nothing inherited from the parent.
    const std::wstring sddl =
        L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;" + user + L")";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
        error = describe_error("cannot build the folder's access rules", path,
                               GetLastError());
        return false;
    }
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = descriptor;
    const BOOL created = CreateDirectoryW(path.c_str(), &attributes);
    const DWORD code = GetLastError();
    LocalFree(descriptor);
    if (!created) {
        error = describe_error("cannot create folder", path, code);
        return false;
    }
    return true;
}

bool others_may_write(const fs::path& path, bool& others, std::string& error) {
    constexpr ACCESS_MASK kWriteRights =
        FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA |
        FILE_WRITE_ATTRIBUTES | FILE_DELETE_CHILD | DELETE | WRITE_DAC |
        WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL;
    others = false;
    std::vector<std::uint8_t> user = current_user_sid_bytes();
    if (user.empty()) {
        error = "cannot read the user's identity";
        return false;
    }
    PSID owner = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    const DWORD status = GetNamedSecurityInfoW(
        path.c_str(), SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr,
        &dacl, nullptr, &descriptor);
    if (status != ERROR_SUCCESS) {
        error = describe_error("cannot read the access rules of", path, status);
        return false;
    }
    // The owner may always rewrite the access rules.
    if (owner == nullptr || !is_trusted_owner(owner, user.data()))
        others = true;
    if (dacl == nullptr) {
        others = true; // no DACL: everyone has full control
    } else {
        // Inherit-only rules count too: they apply to the files inside.
        for (DWORD index = 0; index < dacl->AceCount && !others; ++index) {
            void* ace = nullptr;
            if (!GetAce(dacl, index, &ace))
                continue;
            const BYTE type = static_cast<const ACE_HEADER*>(ace)->AceType;
            if (type == ACCESS_ALLOWED_ACE_TYPE ||
                type == ACCESS_ALLOWED_CALLBACK_ACE_TYPE) {
                auto* allowed = static_cast<ACCESS_ALLOWED_ACE*>(ace);
                if ((allowed->Mask & kWriteRights) != 0 &&
                    !is_trusted_writer(
                        reinterpret_cast<PSID>(&allowed->SidStart),
                        user.data()))
                    others = true;
            } else if (type == ACCESS_ALLOWED_OBJECT_ACE_TYPE ||
                       type == ACCESS_ALLOWED_CALLBACK_OBJECT_ACE_TYPE) {
                others = true; // not used by file systems: refused unread
            }
        }
    }
    LocalFree(descriptor);
    return true;
}

bool ensure_private_root(const fs::path& root, std::string& error) {
    // Two starts at once: the one that loses the creation checks the folder
    // the other one made.
    if (!path_exists(root) && !create_private_directory(root, error) &&
        !path_exists(root))
        return false;
    if (!is_plain_directory(root)) {
        error = "not a plain folder: " + narrow(root.wstring());
        return false;
    }
    bool others = false;
    if (!others_may_write(root, others, error))
        return false;
    if (others) {
        error = "other accounts may write in " + narrow(root.wstring());
        return false;
    }
    return true;
}

bool list_tree(const fs::path& root, std::vector<TreeEntry>& out,
               std::string& error) {
    out.clear();
    return list_tree_at(root, "", 0, out, error);
}

bool copy_verified(const fs::path& from, const fs::path& to,
                   const FileDigest& expected, std::string& error) {
    const Handle source(open_regular_file(from, error));
    if (!source.valid())
        return false;
    FileWriter writer(to);
    if (!writer.ok()) {
        error = writer.error();
        return false;
    }
    Sha256Hasher hasher;
    std::vector<std::uint8_t> buffer(1u << 20);
    std::uint64_t total = 0;
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(source.get(), buffer.data(),
                      static_cast<DWORD>(buffer.size()), &read, nullptr)) {
            error = describe_error("cannot read", from, GetLastError());
            return false;
        }
        if (read == 0)
            break;
        const std::span<const std::uint8_t> chunk(buffer.data(), read);
        total += read;
        if (total > expected.size || !writer.write(chunk)) {
            error = total > expected.size ? "local copy larger than expected"
                                          : writer.error();
            return false;
        }
        hasher.update(chunk);
    }
    if (!writer.finish()) {
        error = writer.error();
        return false;
    }
    if (total != expected.size || hasher.finish() != expected.sha256) {
        error =
            "local copy differs from the manifest: " + narrow(from.wstring());
        return false;
    }
    return true;
}

FileWriter::FileWriter(const fs::path& file) {
    const HANDLE handle =
        CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        error_ = describe_error("cannot create", file, GetLastError());
        return;
    }
    handle_ = handle;
}

FileWriter::~FileWriter() {
    if (handle_ != nullptr)
        CloseHandle(static_cast<HANDLE>(handle_));
}

bool FileWriter::write(std::span<const std::uint8_t> bytes) {
    if (handle_ == nullptr)
        return false;
    if (!write_all(static_cast<HANDLE>(handle_), bytes)) {
        error_ = std::format("write failed (error {})", GetLastError());
        return false;
    }
    return true;
}

bool FileWriter::truncate() {
    if (handle_ == nullptr)
        return false;
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(static_cast<HANDLE>(handle_), zero, nullptr,
                          FILE_BEGIN) ||
        !SetEndOfFile(static_cast<HANDLE>(handle_))) {
        error_ = std::format("truncate failed (error {})", GetLastError());
        return false;
    }
    return true;
}

bool FileWriter::finish() {
    if (handle_ == nullptr)
        return false;
    const bool flushed = FlushFileBuffers(static_cast<HANDLE>(handle_)) != 0;
    if (!flushed)
        error_ = std::format("flush failed (error {})", GetLastError());
    CloseHandle(static_cast<HANDLE>(handle_));
    handle_ = nullptr;
    return flushed;
}

std::wstring root_mutex_name(const fs::path& root) {
    std::wstring text = root.wstring();
    const HANDLE folder = CreateFileW(
        root.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (folder != INVALID_HANDLE_VALUE) {
        std::wstring final_path(1024, L'\0');
        const DWORD length = GetFinalPathNameByHandleW(
            folder, final_path.data(), static_cast<DWORD>(final_path.size()),
            FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (length > 0 && length < final_path.size())
            text.assign(final_path.data(), length);
        CloseHandle(folder);
    }
    if (!text.empty()) {
        std::wstring lowered(text.size(), L'\0');
        const int length = LCMapStringEx(
            LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(),
            static_cast<int>(text.size()), lowered.data(),
            static_cast<int>(lowered.size()), nullptr, nullptr, 0);
        if (length > 0) {
            lowered.resize(static_cast<std::size_t>(length));
            text = std::move(lowered);
        }
    }
    const auto digest = sha256_of(narrow(text));
    return L"Local\\ProjetOahu-racine-" +
           widen(encode_hex(
               std::span<const std::uint8_t>(digest.bytes).first(8)));
}

RootMutex::~RootMutex() {
    if (handle_ != nullptr) {
        ReleaseMutex(static_cast<HANDLE>(handle_));
        CloseHandle(static_cast<HANDLE>(handle_));
    }
}

RootMutex::RootMutex(RootMutex&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)) {}

RootMutex& RootMutex::operator=(RootMutex&& other) noexcept {
    if (this != &other) {
        if (handle_ != nullptr) {
            ReleaseMutex(static_cast<HANDLE>(handle_));
            CloseHandle(static_cast<HANDLE>(handle_));
        }
        handle_ = std::exchange(other.handle_, nullptr);
    }
    return *this;
}

std::optional<RootMutex>
RootMutex::acquire(const fs::path& root, unsigned wait_ms, std::string& error) {
    const HANDLE handle =
        CreateMutexW(nullptr, FALSE, root_mutex_name(root).c_str());
    if (handle == nullptr) {
        error = std::format("cannot create the installation lock (error {})",
                            GetLastError());
        return std::nullopt;
    }
    const DWORD wait = WaitForSingleObject(handle, wait_ms);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        CloseHandle(handle);
        error = "installation busy (lock held)";
        return std::nullopt;
    }
    RootMutex mutex;
    mutex.handle_ = handle;
    return mutex;
}

Logger::Logger(fs::path directory, std::string name, bool mirror_to_stderr)
    : directory_(std::move(directory)), name_(std::move(name)),
      mirror_(mirror_to_stderr) {}

std::string utc_timestamp() {
    SYSTEMTIME now{};
    GetSystemTime(&now);
    return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}Z", now.wYear,
                       now.wMonth, now.wDay, now.wHour, now.wMinute,
                       now.wSecond);
}

void Logger::line(std::string_view text) const {
    const std::string entry = utc_timestamp() + " " + std::string(text) + "\n";
    if (mirror_) {
        const HANDLE standard_error = GetStdHandle(STD_ERROR_HANDLE);
        DWORD written = 0;
        if (standard_error != nullptr && standard_error != INVALID_HANDLE_VALUE)
            WriteFile(standard_error, entry.data(),
                      static_cast<DWORD>(entry.size()), &written, nullptr);
    }
    if (directory_.empty())
        return;
    // The log folder is created on first use, inside an existing etat folder.
    std::string ignored;
    if (!is_plain_directory(directory_) &&
        !ensure_plain_directory(directory_, ignored))
        return;
    const std::string stamp = utc_timestamp();
    const std::string day =
        stamp.substr(0, 4) + stamp.substr(5, 2) + stamp.substr(8, 2);
    const fs::path file = directory_ / widen(name_ + "-" + day + ".log");
    const HANDLE handle = CreateFileW(
        file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile(handle, entry.data(), static_cast<DWORD>(entry.size()), &written,
              nullptr);
    CloseHandle(handle);
}

#if defined(TDUR_LAUNCHER_FIXTURE)
bool mutant_active(std::string_view name) {
    static const std::string active = [] {
        wchar_t buffer[128]{};
        const DWORD length =
            GetEnvironmentVariableW(L"TDUR_LAUNCHER_MUTANT", buffer, 128);
        return length > 0 && length < 128
                   ? narrow(std::wstring_view(buffer, length))
                   : std::string();
    }();
    return !active.empty() && active == name;
}
#endif

} // namespace tdur::launcher
