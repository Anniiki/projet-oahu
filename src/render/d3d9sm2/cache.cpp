// Local cache of translated Direct3D 9 programs.
//
// Reads, read-only, the .rdata and .data sections of the player's own game
// executable, finds the Direct3D 9 programs stored there (version token
// followed by a CTAB comment), translates each distinct one to HLSL and
// compiles it locally with the Windows compiler or DXC. The cache is
// keyed by the SHA-256 of the original bytecode and stays on this machine:
// nothing it writes belongs in the repository or in a package. The tool never
// reads a section that overlaps the protected range 0x401000 to 0x6DCFFF (by
// address or by file bytes), refuses a cache inside the game folder or a Git
// work tree and never writes to the game folder. Each program is compiled
// twice: default variant, then the one with clip planes (vertex) or alpha
// test (pixel) on.
//
// Usage: tdur_sm2_cache --game <exe> --cache <directory> [--dxc <directory>]
//                       [--jobs <n>] [--shadows] [--no-compile]
//                       [--indexed] [--fxc] [--retail]
// Exit codes: 0 every distinct program translated, compiled in both variants
// and written, 1 at least one refusal, compilation or write failure, 2 usage
// or environment error.

#include "tdur/render/d3d9sm2/dxc_compiler.hpp"
#include "tdur/render/d3d9sm2/sm2_hlsl.hpp"
#include "tdur/render/d3d9sm2/sm2_program.hpp"

#include "tdur/render/d3d9sm2/cache.hpp"
#include <windows.h>

#include <exception>
#include <shlobj.h>

#include <bcrypt.h>

#include "tdur/render/d3d9sm2/program_index.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace sm2 = tdur::render::d3d9sm2;
namespace fs = std::filesystem;

constexpr std::uint32_t kProtectedBegin = 0x00401000U;
constexpr std::uint32_t kProtectedEnd = 0x006dd000U; // exclusive

struct Section {
    std::string name;
    std::uint32_t va = 0; // absolute
    std::uint32_t virtual_size = 0;
    std::uint32_t raw_offset = 0;
    std::uint32_t raw_size = 0;
};

struct Found {
    std::string sha;
    std::uint32_t va = 0;
    std::vector<std::uint32_t> tokens;
};

struct Unique {
    std::vector<std::uint32_t> tokens;
    std::uint32_t first_va = 0;
    std::size_t occurrences = 0;
    std::string version_profile;
    std::string report_profile; // CTAB target when present
    std::optional<sm2::Translation> translation;
    std::optional<sm2::Refusal> refusal;
    std::optional<std::string> parse_error;
    bool compiled = false;
    bool signed_dxil = false;
    std::string compile_error;
    // Variant with the per-draw fixed-function feature on: D3D9_CLIP_PLANES
    // for a vertex program, D3D9_ALPHA_TEST for a pixel program.
    bool variant_compiled = false;
    std::string variant_error;
    std::string write_error; // first cache file that could not be written
};

std::uint32_t u32(const std::vector<char>& b, std::size_t at) {
    std::uint32_t v = 0;
    std::memcpy(&v, b.data() + at, 4);
    return v;
}

std::uint16_t u16(const std::vector<char>& b, std::size_t at) {
    std::uint16_t v = 0;
    std::memcpy(&v, b.data() + at, 2);
    return v;
}

std::optional<std::string> sha256_hex(const void* data, std::size_t size) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
                                    nullptr, 0) != 0) {
        return std::nullopt;
    }
    unsigned char digest[32]{};
    const auto status = BCryptHash(
        algorithm, nullptr, 0, static_cast<PUCHAR>(const_cast<void*>(data)),
        static_cast<ULONG>(size), digest, sizeof(digest));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status != 0) {
        return std::nullopt;
    }
    std::string hex;
    for (const auto b : digest) {
        hex += std::format("{:02x}", b);
    }
    return hex;
}

std::string first_line(const std::string& text) {
    // First "error:" line, without the source name DXC puts in front.
    auto at = text.find("error:");
    if (at == std::string::npos) {
        at = 0;
    }
    auto end = text.find('\n', at);
    auto line = text.substr(at, end == std::string::npos ? std::string::npos
                                                         : end - at);
    if (line.size() > 160) {
        line.resize(160);
    }
    return line;
}

bool write_file(const fs::path& path, const void* data, std::size_t size) {
    auto tmp = path;
    tmp += L".writing";
    std::error_code ec;
    fs::remove(tmp, ec);
    if (ec)
        return false;
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    out.write(static_cast<const char*>(data),
              static_cast<std::streamsize>(size));
    out.close();
    return out &&
           MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

std::string json_escape(const std::string& text) {
    std::string out;
    for (const auto c : text) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (static_cast<unsigned char>(c) < 0x20) {
            out += std::format("\\u{:04x}", static_cast<unsigned char>(c));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

fs::path known(REFKNOWNFOLDERID id) {
    wchar_t* name = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &name)))
        return {};
    fs::path result(name);
    CoTaskMemFree(name);
    return result;
}
bool permitted(const fs::path& game, const fs::path& cache) {
    if (cache.empty() || game.empty())
        return false;
    auto documents = known(FOLDERID_Documents);
    if (documents.empty())
        return false;
    auto docs = fs::weakly_canonical(documents);
    auto parent = fs::canonical(game).parent_path();
    auto dest = fs::weakly_canonical(cache);
    for (auto p = dest;; p = p.parent_path()) {
        if (!_wcsicmp(p.c_str(), parent.c_str()) ||
            !_wcsicmp(p.c_str(), docs.c_str()) || fs::exists(p / ".git"))
            return false;
        if (p == p.parent_path())
            break;
    }
    return dest != dest.root_path();
}
struct Lease {
    HANDLE h;
    ~Lease() {
        if (h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
    }
};
bool plain(const fs::path& path) {
    auto attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES &&
           !(attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY));
}
// Only a shortcut for an unchanged local installation. ChangeTime catches
// a same-size rewrite even if LastWriteTime was restored. The cache reader
// still checks the index, bounds and container of each requested variant.
bool identify(std::string& key, const fs::path& path) {
    Lease file{CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
                           nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT,
                           nullptr)};
    BY_HANDLE_FILE_INFORMATION id{};
    FILE_BASIC_INFO basic{};
    if (file.h == INVALID_HANDLE_VALUE ||
        !GetFileInformationByHandle(file.h, &id) ||
        !GetFileInformationByHandleEx(file.h, FileBasicInfo, &basic,
                                      sizeof(basic)) ||
        (id.dwFileAttributes &
         (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        !basic.ChangeTime.QuadPart || !(id.nFileIndexLow || id.nFileIndexHigh))
        return false;
    key += std::format(" {}:{}:{}:{}:{}:{}:{}", id.dwVolumeSerialNumber,
                       id.nFileIndexHigh, id.nFileIndexLow, id.nFileSizeHigh,
                       id.nFileSizeLow, basic.LastWriteTime.QuadPart,
                       basic.ChangeTime.QuadPart);
    return true;
}

std::string identity(const sm2::CacheJob& job, const fs::path& dir,
                     const fs::path& compiler) {
    auto key =
        std::format("packed1 {} {}", sm2::kTranslatorVersion, job.retail);
    if (!identify(key, job.game) ||
        (job.fxc ? !identify(key, compiler / "d3dcompiler_47.dll")
                 : (!identify(key, compiler / "dxcompiler.dll") ||
                    !identify(key, compiler / "dxil.dll"))) ||
        !identify(key, dir / "programs.bin"))
        return {};
    return key;
}

bool unchanged(const sm2::CacheJob& job, const fs::path& dir,
               const fs::path& compiler, sm2::CacheResult& state) {
    const auto compiler_id = dir / "compiler.txt";
    if (!plain(compiler_id) || fs::file_size(compiler_id) != 5)
        return false;
    char tag[5]{};
    if (!std::ifstream(compiler_id, std::ios::binary).read(tag, 5) ||
        std::string_view(tag, 5) != (job.fxc ? "fxc51" : "dxc60"))
        return false;
    const auto stamp = dir / "verified.txt";
    const auto ready = dir / "drive-v1.ready";
    if (!plain(stamp) || fs::file_size(stamp) > 1024 || !plain(ready) ||
        fs::file_size(ready) != 6 || fs::exists(dir / "programs.partial") ||
        fs::exists(dir / "programs.journal"))
        return false;
    std::ifstream marker(ready, std::ios::binary);
    char id[6]{};
    if (!marker.read(id, 6) || std::memcmp(id, "A5c-v1", 6) != 0)
        return false;
    const auto key = identity(job, dir, compiler);
    std::ifstream input(stamp, std::ios::binary);
    std::string recorded;
    size_t count{}, entries{};
    if (key.empty() || !std::getline(input, recorded) || key != recorded ||
        !(input >> count >> entries) || input.peek() != EOF || !count ||
        (job.retail && count != 4470) ||
        entries > sm2::ProgramIndex::max_entries || count > entries / 4)
        return false;
    state.fast = true;
    state.done = state.total = count;
    state.reused = entries;
    return true;
}

// During a build the journal records offsets in a private append-only
// payload. The read-only index becomes visible only after a complete run.
struct PackedStore {
    using Index = sm2::ProgramIndex;
    using Range = Index::Range;
    fs::path file, journal, payload;
    std::map<std::string, Range> available, selected;
    std::ifstream original;
    std::fstream work;
    std::ofstream log;
    std::mutex guard;
    uint64_t base{};
    bool changed = false;

    bool open(const fs::path& dir) {
        file = dir / "programs.bin";
        payload = dir / "programs.partial";
        journal = dir / "programs.journal";
        Index index;
        if (plain(file) && index.open(file, sm2::kTranslatorVersion)) {
            available = index.entries();
            original.open(file, std::ios::binary);
            if (!original)
                return false;
            base = fs::file_size(file);
        }
        if ((fs::exists(payload) && !plain(payload)) ||
            (fs::exists(journal) && !plain(journal)))
            return false;
        if (!fs::exists(payload)) {
            std::ofstream create(payload, std::ios::binary);
            if (!create)
                return false;
        }
        work.open(payload, std::ios::binary | std::ios::in | std::ios::out);
        if (!work)
            return false;
        auto length = fs::file_size(payload);
        if (fs::exists(journal)) {
            if (fs::file_size(journal) > 64 * 1024 * 1024)
                return false;
            std::ifstream input(journal);
            std::string line;
            while (std::getline(input, line)) {
                std::istringstream row(line);
                std::string key, hash;
                Range r{};
                if (row >> key >> hash >> r.offset >> r.size &&
                    hash.size() == 64 && key.size() < Index::name_bytes &&
                    r.size && r.size <= Index::max_size && r.offset <= length &&
                    r.size <= length - r.offset) {
                    std::copy(hash.begin(), hash.end(), r.hash.begin());
                    r.offset += base;
                    available[key] = r;
                    changed = true;
                }
            }
        }
        log.open(journal, std::ios::app);
        log << '\n';
        return bool(log);
    }
    bool read(Range r, std::vector<std::byte>& data) {
        std::istream& source = r.offset < base
                                   ? static_cast<std::istream&>(original)
                                   : static_cast<std::istream&>(work);
        source.clear();
        source.seekg(static_cast<std::streamoff>(
            r.offset < base ? r.offset : r.offset - base));
        data.resize(r.size);
        return bool(source.read(reinterpret_cast<char*>(data.data()), r.size));
    }
    bool valid(const std::string& key) {
        auto it = available.find(key);
        if (it == available.end())
            return false;
        const auto& r = it->second;
        std::vector<std::byte> data;
        std::lock_guard lock(guard);
        if (!read(r, data) ||
            sha256_hex(data.data(), data.size()) !=
                std::string(r.hash.data(), r.hash.size()) ||
            (key.ends_with(".dxil") && !sm2::dxil_container_signed(data)))
            return false;
        selected[key] = r;
        return true;
    }
    bool save(const std::string& key, const void* bytes, size_t size,
              const std::string& hash) {
        if (!size || size > Index::max_size || key.size() >= Index::name_bytes)
            return false;
        std::lock_guard lock(guard);
        changed = true;
        work.clear();
        work.seekp(0, std::ios::end);
        auto pos = work.tellp();
        if (pos < 0 || !work.write(static_cast<const char*>(bytes),
                                   static_cast<std::streamsize>(size))
                            .flush())
            return false;
        auto& r = selected[key];
        r.offset = base + static_cast<uint64_t>(pos);
        r.size = static_cast<uint32_t>(size);
        std::copy(hash.begin(), hash.end(), r.hash.begin());
        log << key << ' ' << hash << ' ' << pos << ' ' << size << '\n';
        return bool(log.flush());
    }
    bool finish(const std::stop_token& stop) {
        if (selected.empty() || selected.size() > Index::max_entries)
            return false;
        if (changed || selected.size() != available.size()) {
            auto temp = file;
            temp += L".writing";
            fs::remove(temp);
            std::ofstream dest(temp, std::ios::binary);
            uint32_t count = static_cast<uint32_t>(selected.size());
            const std::array<uint32_t, 3> header{
                Index::magic, sm2::kTranslatorVersion, count};
            dest.write(reinterpret_cast<const char*>(header.data()),
                       sizeof(header));
            uint64_t pos = Index::header_size + count * Index::record_size;
            for (const auto& [key, r] : selected) {
                std::array<char, Index::name_bytes> name{};
                std::copy(key.begin(), key.end(), name.begin());
                dest.write(name.data(), name.size());
                dest.write(reinterpret_cast<const char*>(&pos), 8);
                dest.write(reinterpret_cast<const char*>(&r.size), 4);
                dest.write(r.hash.data(), 64);
                pos += r.size;
            }
            std::vector<std::byte> data;
            for (const auto& item : selected) {
                if (stop.stop_requested() || !read(item.second, data) ||
                    !dest.write(reinterpret_cast<const char*>(data.data()),
                                item.second.size))
                    return false;
            }
            dest.close();
            original.close();
            if (!dest || !MoveFileExW(temp.c_str(), file.c_str(),
                                      MOVEFILE_REPLACE_EXISTING |
                                          MOVEFILE_WRITE_THROUGH))
                return false;
        }
        work.close();
        log.close();
        fs::remove(journal);
        fs::remove(payload);
        return true;
    }
};
struct Store {
    std::unique_ptr<PackedStore> pack;
    fs::path dir;
    std::map<std::string, std::string> hashes;
    std::ofstream log;
    std::mutex mutex;
    std::atomic<size_t> reused{}, generated{};

    bool open(const fs::path& path) {
        if (fs::exists(path)) {
            if (!plain(path) || fs::file_size(path) > 64 * 1024 * 1024)
                return false;
            std::ifstream in(path);
            std::string line;
            while (std::getline(in, line)) {
                if (line.size() > 65 && line[64] == ' ')
                    hashes[line.substr(65)] = line.substr(0, 64);
            }
        }
        log.open(path, std::ios::app);
        log << '\n';
        return bool(log);
    }
    bool valid(const std::string& file) {
        if (pack) {
            if (!pack->valid(file))
                return false;
            ++reused;
            return true;
        }
        auto path = dir / file;
        const auto it = hashes.find(file);
        std::error_code ec;
        if (it == hashes.end() || !plain(path))
            return false;
        auto size = fs::file_size(path, ec);
        if (ec || size == 0 || size > 16 * 1024 * 1024)
            return false;
        std::vector<std::byte> bytes(static_cast<size_t>(size));
        std::ifstream in(path, std::ios::binary);
        if (!in.read(reinterpret_cast<char*>(bytes.data()),
                     static_cast<std::streamsize>(size)) ||
            in.peek() != EOF ||
            sha256_hex(bytes.data(), bytes.size()) != it->second ||
            (file.ends_with(".dxil") && !sm2::dxil_container_signed(bytes)))
            return false;
        ++reused;
        return true;
    }
    bool save(const std::string& file, const void* bytes, size_t size) {
        auto sha = sha256_hex(bytes, size);
        if (pack) {
            if (!sha || !pack->save(file, bytes, size, *sha))
                return false;
            ++generated;
            return true;
        }
        if (!sha || !write_file(dir / file, bytes, size))
            return false;
        std::lock_guard lock(mutex);
        ++generated;
        log << *sha << ' ' << file << '\n';
        return bool(log.flush());
    }
};
} // namespace

namespace tdur::render::d3d9sm2 {
fs::path player_cache_root() {
    auto base = known(FOLDERID_LocalAppData);
    return base.empty() ? fs::path{} : base / L"ProjetOahu" / L"programs";
}
CacheResult prepare_cache(const CacheJob& job) try {
    auto& game = job.game;
    auto& cache = job.cache;
    auto dxc_dir = job.dxc_dir;
    if (job.fxc) {
        if (!job.indexed || !job.shadows || !job.compile || dxc_dir)
            return {CacheError::input,
                    "FXC requires indexed shadows and no DXC directory"};
        wchar_t sys[MAX_PATH]{};
        auto n = GetSystemDirectoryW(sys, MAX_PATH);
        if (!n || n >= MAX_PATH)
            return {CacheError::compiler, "no system directory"};
        dxc_dir = fs::path(sys);
    }
    bool compile = job.compile, shadows = job.shadows;
    auto jobs = std::clamp(job.jobs, 1u, 16u);
    CacheResult state;
    auto fail = [&](CacheError reason, std::string message) {
        state.error = reason;
        state.message = std::move(message);
        return state;
    };
    if (!fs::is_regular_file(game))
        return fail(CacheError::input, "missing game executable");
    if (!permitted(game, cache))
        return fail(CacheError::folder, "forbidden cache directory");
    // PE headers and section table only.
    std::ifstream in(game, std::ios::binary);
    if (!in) {
        return fail(CacheError::input, "cannot open the game executable\n");
    }
    std::vector<char> head(0x1000);
    in.read(head.data(), static_cast<std::streamsize>(head.size()));
    if (in.gcount() != static_cast<std::streamsize>(head.size()) ||
        head[0] != 'M' || head[1] != 'Z') {
        return fail(CacheError::input, "not a PE file\n");
    }
    // Every offset in std::size_t, every read checked against the page.
    const std::size_t pe = u32(head, 0x3c);
    if (pe > head.size() - 24 || u32(head, pe) != 0x00004550U) {
        return fail(CacheError::input, "not a PE file\n");
    }
    const std::size_t sections = u16(head, pe + 6);
    const std::size_t optional_size = u16(head, pe + 20);
    if (optional_size < 96 || optional_size > head.size() - 24 - pe ||
        u16(head, pe + 24) != 0x10b) {
        return fail(CacheError::input, "not a 32-bit PE file\n");
    }
    const auto timestamp = u32(head, pe + 8);
    const auto image_base = u32(head, pe + 24 + 28);
    const auto image_size = u32(head, pe + 24 + 56);
    const auto pe_checksum = u32(head, pe + 24 + 64);
    std::error_code size_error;
    const auto file_size = fs::file_size(game, size_error);
    const std::size_t table = pe + 24 + optional_size;
    if (table + 40U * sections > head.size()) {
        return fail(CacheError::input,
                    "section table out of the header page\n");
    }
    if (size_error) {
        return fail(CacheError::input,
                    "cannot read the size of the game executable\n");
    }
    std::vector<Section> scan;
    // File bytes of the sections mapped into the protected range.
    std::vector<std::pair<std::uint64_t, std::uint64_t>> protected_raw;
    for (std::size_t s = 0; s < sections; ++s) {
        const auto at = table + 40 * s;
        Section sec;
        sec.name.assign(head.data() + at, strnlen(head.data() + at, 8));
        sec.virtual_size = u32(head, at + 8);
        sec.va = image_base + u32(head, at + 12);
        sec.raw_size = u32(head, at + 16);
        sec.raw_offset = u32(head, at + 20);
        // 64-bit sums: a wrapped address must not slip past the check.
        const std::uint64_t begin =
            std::uint64_t{image_base} + u32(head, at + 12);
        const std::uint64_t end =
            begin + std::max(sec.virtual_size, sec.raw_size);
        const bool wrapped = begin > 0xffffffffULL || end > 0x100000000ULL;
        const bool protected_va =
            wrapped || (begin < kProtectedEnd && end > kProtectedBegin);
        const std::uint64_t raw_end =
            std::uint64_t{sec.raw_offset} + sec.raw_size;
        if (protected_va) {
            protected_raw.emplace_back(sec.raw_offset, raw_end);
        }
        if (sec.name != ".rdata" && sec.name != ".data") {
            continue;
        }
        if (protected_va) {
            return fail(
                CacheError::input,
                std::format(
                    "section {} overlaps the protected range: refused\n",
                    sec.name));
        }
        if (raw_end > file_size) {
            return fail(
                CacheError::input,
                std::format("section {} beyond the file: refused\n", sec.name));
        }
        scan.push_back(sec);
    }
    if (scan.empty()) {
        return fail(CacheError::input, "no .rdata or .data section\n");
    }
    for (const auto& sec : scan) {
        const std::uint64_t raw_begin = sec.raw_offset;
        const std::uint64_t raw_end = raw_begin + sec.raw_size;
        for (const auto& [b, e] : protected_raw) {
            if (raw_begin < e && raw_end > b) {
                return fail(CacheError::input,
                            std::format("section {} shares file bytes with "
                                        "the protected range: refused\n",
                                        sec.name));
            }
        }
    }

    const auto out_dir =
        cache / std::format("sm2-t{}", sm2::kTranslatorVersion);
    if (job.stop.stop_requested())
        return fail(CacheError::cancelled, "cancelled");
    if (job.indexed && compile && shadows && !job.refresh &&
        fs::is_directory(out_dir) &&
        !(GetFileAttributesW(out_dir.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) &&
        permitted(game, out_dir) && !job.space_limit) {
        if (!dxc_dir)
            dxc_dir = sm2::find_windows_kit_dxc();
        Lease fast{CreateFileW(
            (cache / L".prepare.lock").c_str(), GENERIC_WRITE, 0, nullptr,
            OPEN_ALWAYS,
            FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
        if (fast.h == INVALID_HANDLE_VALUE)
            return fail(CacheError::busy, "cache busy or locked");
        if (dxc_dir && unchanged(job, out_dir, *dxc_dir, state))
            return state;
    }

    // A changed source during the scan must never qualify for fast reuse.
    std::string source_key;
    const bool track_source = job.indexed && identify(source_key, game);

    // Find the programs.
    std::vector<Found> found;
    for (const auto& sec : scan) {
        if (sec.raw_size > 64 * 1024 * 1024 || sec.raw_offset < 0x1000)
            return fail(CacheError::input, "invalid section size or offset");
        std::vector<std::uint32_t> words(sec.raw_size / 4);
        in.clear();
        in.seekg(sec.raw_offset);
        in.read(reinterpret_cast<char*>(words.data()),
                static_cast<std::streamsize>(words.size() * 4));
        if (static_cast<std::size_t>(in.gcount()) != words.size() * 4) {
            return fail(CacheError::input,
                        std::format("short read of {}\n", sec.name));
        }
        std::size_t w = 0;
        while (w + 3 < words.size()) {
            const auto version = sm2::decode_version(words[w]);
            if (!version || (words[w + 1] & 0xffffU) != 0xfffeU ||
                words[w + 2] != 0x42415443U) {
                ++w;
                continue;
            }
            const std::span<const std::uint32_t> rest(words.data() + w,
                                                      words.size() - w);
            auto program = sm2::parse_program(rest);
            if (!program) {
                ++w;
                continue;
            }
            Found f;
            f.va = sec.va + static_cast<std::uint32_t>(w * 4);
            f.tokens.assign(rest.begin(),
                            rest.begin() + static_cast<std::ptrdiff_t>(
                                               program->token_count));
            auto sha = sha256_hex(f.tokens.data(), f.tokens.size() * 4);
            if (!sha) {
                return fail(CacheError::input, "SHA-256 unavailable\n");
            }
            f.sha = *sha;
            found.push_back(std::move(f));
            w += program->token_count;
        }
    }

    std::map<std::string, Unique> unique;
    for (auto& f : found) {
        auto& u = unique[f.sha];
        if (u.occurrences++ == 0) {
            u.tokens = std::move(f.tokens);
            u.first_va = f.va;
        }
    }

    // Translate.

    if (unique.empty())
        return fail(CacheError::input, "no SM2 programs");
    if (job.retail && (timestamp != 0x468e36be || image_base != 0x400000 ||
                       image_size != 0x1bb0000 || file_size != 16797696 ||
                       unique.size() != 4470))
        return fail(CacheError::input, "expected PC MC 1.66 A");
    auto ancestor = fs::absolute(cache);
    while (!fs::exists(ancestor) && ancestor != ancestor.root_path())
        ancestor = ancestor.parent_path();
    auto available = fs::space(ancestor).available;
    if (job.space_limit)
        available = std::min(available, *job.space_limit);
    if (available < 1024 * 1024)
        return fail(CacheError::space, "insufficient free space");
    if (fs::exists(out_dir) &&
        (GetFileAttributesW(out_dir.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT))
        return fail(CacheError::folder, "redirected cache");
    fs::create_directories(out_dir);
    if (!permitted(game, out_dir) ||
        fs::weakly_canonical(out_dir).parent_path() != fs::canonical(cache))
        return fail(CacheError::folder, "redirected cache");
    Lease lease{CreateFileW(
        (cache / L".prepare.lock").c_str(), GENERIC_WRITE, 0, nullptr,
        OPEN_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr)};
    if (lease.h == INVALID_HANDLE_VALUE)
        return fail(CacheError::busy, "cache busy or locked");
    // Never mix compilers within an archive, including after cancellation.
    // T3 and later reserve an empty directory for a new compiler identity.
    if (job.indexed) {
        const auto record = out_dir / "compiler.txt";
        const std::string name = job.fxc ? "fxc51" : "dxc60";
        if (fs::exists(record)) {
            char bytes[5]{};
            std::ifstream input(record, std::ios::binary);
            if (!plain(record) || !input.read(bytes, 5) ||
                input.peek() != EOF || std::string_view(bytes, 5) != name)
                return fail(CacheError::folder,
                            "choose a separate cache for each compiler");
        } else if (fs::exists(out_dir / "programs.bin") ||
                   fs::exists(out_dir / "programs.partial") ||
                   fs::exists(out_dir / "programs.journal") ||
                   !write_file(record, name.data(), name.size()))
            return fail(CacheError::folder, "missing cache compiler identity");
    }
    Store store;
    store.dir = out_dir;
    if (!job.indexed && fs::exists(out_dir / "programs.bin"))
        return fail(CacheError::folder,
                    "choose a separate directory for loose programs");
    if (job.indexed) {
        if (!compile || !shadows)
            return fail(CacheError::input,
                        "indexed preparation needs --shadows and compilation");
        store.pack = std::make_unique<PackedStore>();
        if (!store.pack->open(out_dir))
            return fail(CacheError::write, "cannot open indexed cache");
    } else if (!store.open(cache /
                           (out_dir.filename().string() + ".inventory")))
        return fail(CacheError::write, "cannot open cache inventory");
    // Reserve room for the measured retail working set on a cold build.
    if (job.retail &&
        available < (job.indexed ? 512ULL : 256ULL) * 1024 * 1024 &&
        !fs::exists(out_dir / "drive-v1.ready"))
        return fail(CacheError::space,
                    "insufficient free space for first preparation");
    const auto marker = out_dir / "drive-v1.ready";
    // Never unpublish the previous archive. A rebuild uses a separate
    // journal and replaces the index atomically only once complete.
    state.total = unique.size();
    if (job.progress)
        job.progress(0, state.total);
    auto cancelled = [&] { return fail(CacheError::cancelled, "cancelled"); };
    for (auto& [sha, u] : unique) {
        if (job.stop.stop_requested())
            return cancelled();
        auto program = sm2::parse_program(u.tokens);
        if (!program) {
            u.parse_error = program.error().detail;
            u.version_profile = "unknown";
            u.report_profile = "unknown";
            continue;
        }
        u.version_profile = program->version.profile();
        u.report_profile = program->constants.target.empty()
                               ? u.version_profile
                               : program->constants.target;
        auto t = sm2::translate_to_hlsl(*program);
        if (!t) {
            u.refusal = t.error();
            continue;
        }
        const auto header = std::format(
            "// Local translation of program {}, never redistributed.\n", sha);
        t->hlsl.insert(0, header);
        if (!store.valid(sha + ".hlsl") &&
            !store.save(sha + ".hlsl", t->hlsl.data(), t->hlsl.size())) {
            return fail(CacheError::write, "cannot write the cache\n");
        }
        std::string meta;
        meta += std::format("profile={}\ntarget={}\nconstants_used={}\n"
                            "relative_constants={}\nsampler_mask=0x{:x}\n"
                            "writes_fog={}\nwrites_depth={}\n",
                            u.report_profile, t->target, t->constants_used,
                            t->relative_constants ? 1 : 0, t->sampler_mask,
                            t->writes_fog ? 1 : 0, t->writes_depth ? 1 : 0);
        meta += "sampler_types=";
        for (const auto type : t->sampler_types) {
            meta += std::format("{}", type);
        }
        meta += "\n";
        if (!store.valid(sha + ".meta") &&
            !store.save(sha + ".meta", meta.data(), meta.size())) {
            u.write_error = sha + ".meta";
        }
        u.translation = std::move(*t);
    }

    // Compile.
    std::optional<sm2::DxcCompiler> dxc;
    std::optional<sm2::FxcCompiler> fxc;
    if (compile) {
        if (job.fxc) {
            auto loaded = sm2::FxcCompiler::load();
            if (!loaded)
                return fail(CacheError::compiler, loaded.error());
            fxc = std::move(*loaded);
        } else {
            if (!dxc_dir) {
                dxc_dir = sm2::find_windows_kit_dxc();
            }
            if (!dxc_dir) {
                return fail(CacheError::compiler,
                            "DXC not found; use --dxc or --no-compile\n");
            }
            auto loaded = sm2::DxcCompiler::load(*dxc_dir);
            if (!loaded) {
                return fail(CacheError::compiler, loaded.error());
            }
            dxc = std::move(*loaded);
        }
        auto build_shader =
            [&](std::string_view hlsl, std::string_view target,
                std::span<const std::pair<std::string, std::string>> defines =
                    {}) {
                return fxc ? fxc->compile(hlsl, target, defines)
                           : dxc->compile(hlsl, target, defines);
            };
        if (shadows && !store.valid("sprite1.gs.dxil")) {
            auto sprite = build_shader(sm2::kPointSprite, "gs_6_0");
            if (!sprite || !sm2::dxil_container_signed(*sprite) ||
                !store.save("sprite1.gs.dxil", sprite->data(),
                            sprite->size())) {
                return fail(CacheError::compiler, "point sprite cache failure");
            }
        }
        std::vector<Unique*> work;
        for (auto& [sha, u] : unique) {
            if (u.translation) {
                work.push_back(&u);
            }
        }
        std::atomic<std::size_t> next = 0;
        std::vector<std::string> keys;
        for (auto& [sha, u] : unique) {
            if (u.translation) {
                keys.push_back(sha);
            }
        }
        std::mutex io;
        auto worker = [&] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            for (;;) {
                const auto i = next.fetch_add(1);
                if (i >= work.size()) {
                    return;
                }
                auto& u = *work[i];

                if (job.stop.stop_requested())
                    return;
                using Flag = std::pair<std::string, std::string>;
                const bool vertex = u.translation->target == "vs_6_0";
                auto build = [&](const std::string& suffix,
                                 std::initializer_list<Flag> flags) {
                    if (job.stop.stop_requested())
                        return false;
                    auto name = keys[i] + suffix;
                    if (store.valid(name))
                        return true;
                    auto result = build_shader(u.translation->hlsl,
                                               u.translation->target, flags);
                    if (!result || !sm2::dxil_container_signed(*result)) {
                        u.compile_error = name + (result ? " invalid container"
                                                         : result.error());
                        u.variant_error = u.compile_error;
                        return false;
                    }
                    if (!store.save(name, result->data(), result->size())) {
                        u.write_error = name;
                        return false;
                    }
                    return true;
                };
                u.compiled = u.signed_dxil = build(".dxil", {});
                u.variant_compiled = build(
                    vertex ? ".clip.dxil" : ".alpha.dxil",
                    {{vertex ? "D3D9_CLIP_PLANES" : "D3D9_ALPHA_TEST", "1"}});
                if (shadows && !vertex) {
                    for (unsigned slot = 0; slot < 16; ++slot) {
                        auto mask = 1u << slot;
                        if (!(u.translation->sampler_mask & mask) ||
                            u.translation->sampler_types[slot] != 2)
                            continue;
                        for (bool alpha : {false, true}) {
                            if (!build(
                                    ".shadow" + std::to_string(mask) +
                                        (alpha ? ".alpha.dxil" : ".dxil"),
                                    {{"D3D9_SHADOW_SLOT_" +
                                          std::to_string(slot),
                                      "1"},
                                     {"D3D9_ALPHA_TEST", alpha ? "1" : "0"}}))
                                u.variant_compiled = false;
                        }
                    }
                }
                std::lock_guard lock(io);
                if (job.stop.stop_requested())
                    return;
                ++state.done;
                if (job.progress)
                    job.progress(state.done, state.total);
            }
        };
        std::exception_ptr failure;
        std::vector<std::jthread> threads;
        for (unsigned j = 0; j < jobs; ++j)
            threads.emplace_back([&] {
                try {
                    worker();
                } catch (...) {
                    std::lock_guard guard(io);
                    failure = std::current_exception();
                }
            });
        threads.clear();
        if (failure)
            std::rethrow_exception(failure);
    }
    state.generated = store.generated.load();
    state.reused = store.reused.load();
    if (job.stop.stop_requested())
        return cancelled();
    // Report, by profile, with every refusal named.
    struct Row {
        std::size_t occurrences = 0;
        std::size_t distinct = 0;
        std::size_t translated = 0;
        std::size_t compiled = 0;
        std::size_t signed_dxil = 0;
        std::size_t relative = 0;
        std::size_t outside_table = 0;
        std::size_t variants = 0;
        std::size_t write_failures = 0;
        std::map<std::string, std::size_t> refusals;
        std::map<std::string, std::size_t> compile_errors;
    };
    std::map<std::string, Row> rows;
    Row total;
    for (const auto& [sha, u] : unique) {
        for (auto* row : {&rows[u.report_profile], &total}) {
            row->occurrences += u.occurrences;
            ++row->distinct;
            if (u.parse_error) {
                ++row->refusals["parse: " + *u.parse_error];
            }
            if (u.refusal) {
                ++row->refusals[std::format(
                    "{}: {}", sm2::refusal_kind_name(u.refusal->kind),
                    u.refusal->detail)];
            }
            if (u.translation) {
                ++row->translated;
                row->relative += u.translation->relative_constants ? 1U : 0U;
                row->outside_table +=
                    u.translation->constants_outside_table.empty() ? 0U : 1U;
            }
            if (u.compiled) {
                ++row->compiled;
                row->signed_dxil += u.signed_dxil ? 1U : 0U;
                if (u.variant_compiled) {
                    ++row->variants;
                } else {
                    ++row->compile_errors["variant: " +
                                          first_line(u.variant_error)];
                }
            } else if (u.translation && compile) {
                ++row->compile_errors[first_line(u.compile_error)];
            }
            if (!u.write_error.empty()) {
                ++row->write_failures;
            }
        }
    }

    std::string text;
    text += std::format("SM2 to HLSL translator, version {}\n",
                        sm2::kTranslatorVersion);
    // Identity from the headers only: a SHA-256 of the whole file would read
    // the protected range, which this tool never does.
    text += std::format(
        "Executable: {} bytes, PE timestamp 0x{:08x}, base 0x{:08x}, "
        "image size 0x{:08x}, PE checksum 0x{:08x} (SHA-256 of the file "
        "not computed: it would read the protected range)\n",
        file_size, timestamp, image_base, image_size, pe_checksum);
    for (const auto& sec : scan) {
        text += std::format("Section read: {} 0x{:08x}, {} bytes\n", sec.name,
                            sec.va, sec.raw_size);
    }
    if (fxc)
        text += "FXC 5.1 (System32)\n";
    else {
        text += std::format("DXC: {}\n",
                            dxc ? std::string(reinterpret_cast<const char*>(
                                      dxc->directory().u8string().c_str()))
                                : std::string("not used (--no-compile)"));
    }
    auto add_row = [&](const std::string& name, const Row& r) {
        text += std::format(
            "\n[{}] programs {}, distinct {}, translated {}, compiled {}, "
            "signed containers {}, compiled variants {}, relative "
            "addressing {}, "
            "reads outside CTAB {}, failed writes {}\n",
            name, r.occurrences, r.distinct, r.translated, r.compiled,
            r.signed_dxil, r.variants, r.relative, r.outside_table,
            r.write_failures);
        for (const auto& [why, n] : r.refusals) {
            text += std::format("  refusal {}: {}\n", n, why);
        }
        for (const auto& [why, n] : r.compile_errors) {
            text += std::format("  compilation failure {}: {}\n", n, why);
        }
    };
    for (const auto& [sha, u] : unique) {
        if (!u.write_error.empty()) {
            text += std::format("Failed write: {}\n", u.write_error);
        }
    }
    for (const auto& [name, r] : rows) {
        add_row(name, r);
    }
    add_row("total", total);

    bool reports_written =
        write_file(cache / "report.txt", text.data(), text.size());

    std::string json = "{\n";
    json +=
        std::format("  \"translator_version\": {},\n", sm2::kTranslatorVersion);
    json += std::format("  \"file_size\": {},\n", file_size);
    json += std::format("  \"pe_timestamp\": \"0x{:08x}\",\n", timestamp);
    json += std::format("  \"pe_image_size\": \"0x{:08x}\",\n", image_size);
    json += std::format("  \"pe_checksum\": \"0x{:08x}\",\n", pe_checksum);
    json +=
        std::format("  \"dxc\": \"{}\",\n",
                    dxc ? json_escape(std::string(reinterpret_cast<const char*>(
                              dxc->directory().u8string().c_str())))
                        : std::string());
    json += std::format("  \"fxc\": {},\n", job.fxc);
    json += "  \"profiles\": {\n";
    bool first = true;
    for (const auto& [name, r] : rows) {
        json +=
            std::format("{}    \"{}\": {{\"programs\": {}, \"distinct\": {}, "
                        "\"translated\": {}, \"compiled\": {}, \"signed\": {}, "
                        "\"variants\": {}, \"refusals\": {}, "
                        "\"compile_failures\": {}, \"write_failures\": {}}}",
                        first ? "" : ",\n", json_escape(name), r.occurrences,
                        r.distinct, r.translated, r.compiled, r.signed_dxil,
                        r.variants, r.distinct - r.translated,
                        r.translated - r.compiled, r.write_failures);
        first = false;
    }
    json += "\n  },\n  \"programs\": [\n";
    first = true;
    for (const auto& [sha, u] : unique) {
        std::string status = !u.write_error.empty() ? "write_failed"
                             : u.compiled           ? "compiled"
                             : u.translation        ? "compile_failed"
                             : u.refusal            ? "refused"
                                                    : "parse_failed";
        std::string why;
        if (u.refusal) {
            why = std::format("{}: {}", sm2::refusal_kind_name(u.refusal->kind),
                              u.refusal->detail);
        } else if (u.parse_error) {
            why = *u.parse_error;
        } else if (!u.compile_error.empty()) {
            why = first_line(u.compile_error);
        } else if (!u.write_error.empty()) {
            why = "write " + u.write_error;
        } else if (u.compiled && !u.variant_compiled) {
            why = "variant: " + first_line(u.variant_error);
        }
        json += std::format(
            "{}    {{\"sha256\": \"{}\", \"va\": \"0x{:08x}\", "
            "\"occurrences\": {}, \"profile\": \"{}\", \"status\": \"{}\", "
            "\"variant\": {}, \"reason\": \"{}\"}}",
            first ? "" : ",\n", sha, u.first_va, u.occurrences,
            json_escape(u.report_profile), status,
            u.variant_compiled ? "true" : "false", json_escape(why));
        first = false;
    }
    json += "\n  ]\n}\n";
    reports_written =
        write_file(cache / "report.json", json.data(), json.size()) &&
        reports_written;
    if (!reports_written)
        return fail(CacheError::write, "cannot write cache reports");

    const bool complete = total.distinct > 0 &&
                          total.translated == total.distinct &&
                          (!compile || (total.compiled == total.distinct &&
                                        total.variants == total.distinct)) &&
                          total.write_failures == 0 && reports_written;

    if (!complete)
        return fail(CacheError::incomplete, "incomplete cache, see report.txt");
    if (job.stop.stop_requested())
        return cancelled();
    if (store.pack && !store.pack->finish(job.stop)) {
        if (job.stop.stop_requested())
            return cancelled();
        return fail(CacheError::write, "cannot publish indexed cache");
    }
    if (job.stop.stop_requested())
        return cancelled();
    if (compile && shadows && !write_file(marker, "A5c-v1", 6))
        return fail(CacheError::write, "drive-v1.ready");
    std::string final_source;
    if (store.pack && dxc_dir && track_source && identify(final_source, game) &&
        source_key == final_source) {
        const auto key = identity(job, out_dir, *dxc_dir);
        if (!key.empty()) {
            const auto stamp = std::format("{}\n{} {}", key, state.total,
                                           state.reused + state.generated);
            // An unavailable shortcut only costs a full check next time.
            write_file(out_dir / "verified.txt", stamp.data(), stamp.size());
        }
    }
    return state;
} catch (const std::exception& e) {
    return {CacheError::write, e.what()};
}
} // namespace tdur::render::d3d9sm2
