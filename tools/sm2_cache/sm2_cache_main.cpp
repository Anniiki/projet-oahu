// Local cache of translated Direct3D 9 programs.
//
// Reads, read-only, the .rdata and .data sections of the player's own game
// executable, finds the Direct3D 9 programs stored there (version token
// followed by a CTAB comment), translates each distinct one to HLSL and
// compiles it to DXIL with the DXC found on the workstation. The cache is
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
// Exit codes: 0 every distinct program translated, compiled in both variants
// and written, 1 at least one refusal, compilation or write failure, 2 usage
// or environment error.

#include "tdur/render/d3d9sm2/dxc_compiler.hpp"
#include "tdur/render/d3d9sm2/sm2_hlsl.hpp"
#include "tdur/render/d3d9sm2/sm2_program.hpp"

#include <windows.h>

#include <bcrypt.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <span>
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
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(static_cast<const char*>(data),
              static_cast<std::streamsize>(size));
    return static_cast<bool>(out);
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

int usage() {
    std::cerr << "usage: tdur_sm2_cache --game <exe> --cache <directory> "
           "[--dxc <directory>] [--jobs <n>] [--shadows] [--no-compile]\n";
    return 2;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    fs::path game;
    fs::path cache;
    std::optional<fs::path> dxc_dir;
    unsigned int jobs = 4;
    bool shadows = false;
    bool compile = true;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--game" && i + 1 < argc) {
            game = argv[++i];
        } else if (a == L"--cache" && i + 1 < argc) {
            cache = argv[++i];
        } else if (a == L"--dxc" && i + 1 < argc) {
            dxc_dir = fs::path(argv[++i]);
        } else if (a == L"--jobs" && i + 1 < argc) {
            try {
                jobs = static_cast<unsigned int>(
                    std::clamp(std::stoul(argv[++i]), 1UL, 16UL));
            } catch (const std::exception&) {
                return usage();
            }
        } else if (a == L"--shadows") {
            shadows = true;
        } else if (a == L"--no-compile") {
            compile = false;
        } else {
            return usage();
        }
    }
    if (game.empty() || cache.empty()) {
        return usage();
    }
    // The cache never goes into the game folder nor into a Git work tree.
    {
        std::error_code e1;
        std::error_code e2;
        const auto game_dir = fs::weakly_canonical(game, e1).parent_path();
        const auto cache_dir = fs::weakly_canonical(cache, e2);
        if (e1 || e2) {
            std::cerr << "cannot resolve --game or --cache\n";
            return 2;
        }
        for (auto p = cache_dir; !p.empty(); p = p.parent_path()) {
            std::error_code e3;
            if (p == game_dir || fs::exists(p / ".git", e3)) {
                std::cerr << "--cache inside the game folder or a Git work "
                             "tree: refused\n";
                return 2;
            }
            if (p == p.parent_path()) {
                break;
            }
        }
    }

    // PE headers and section table only.
    std::ifstream in(game, std::ios::binary);
    if (!in) {
        std::cerr << "cannot open the game executable\n";
        return 2;
    }
    std::vector<char> head(0x1000);
    in.read(head.data(), static_cast<std::streamsize>(head.size()));
    if (in.gcount() != static_cast<std::streamsize>(head.size()) ||
        head[0] != 'M' || head[1] != 'Z') {
        std::cerr << "not a PE file\n";
        return 2;
    }
    // Every offset in std::size_t, every read checked against the page.
    const std::size_t pe = u32(head, 0x3c);
    if (pe > head.size() - 24 || u32(head, pe) != 0x00004550U) {
        std::cerr << "not a PE file\n";
        return 2;
    }
    const std::size_t sections = u16(head, pe + 6);
    const std::size_t optional_size = u16(head, pe + 20);
    if (optional_size < 96 || optional_size > head.size() - 24 - pe ||
        u16(head, pe + 24) != 0x10b) {
        std::cerr << "not a 32-bit PE file\n";
        return 2;
    }
    const auto timestamp = u32(head, pe + 8);
    const auto image_base = u32(head, pe + 24 + 28);
    const auto image_size = u32(head, pe + 24 + 56);
    const auto pe_checksum = u32(head, pe + 24 + 64);
    std::error_code size_error;
    const auto file_size = fs::file_size(game, size_error);
    const std::size_t table = pe + 24 + optional_size;
    if (table + 40U * sections > head.size()) {
        std::cerr << "section table out of the header page\n";
        return 2;
    }
    if (size_error) {
        std::cerr << "cannot read the size of the game executable\n";
        return 2;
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
            std::cerr << std::format(
                "section {} overlaps the protected range: refused\n", sec.name);
            return 2;
        }
        if (raw_end > file_size) {
            std::cerr << std::format("section {} beyond the file: refused\n",
                                     sec.name);
            return 2;
        }
        scan.push_back(sec);
    }
    if (scan.empty()) {
        std::cerr << "no .rdata or .data section\n";
        return 2;
    }
    for (const auto& sec : scan) {
        const std::uint64_t raw_begin = sec.raw_offset;
        const std::uint64_t raw_end = raw_begin + sec.raw_size;
        for (const auto& [b, e] : protected_raw) {
            if (raw_begin < e && raw_end > b) {
                std::cerr << std::format("section {} shares file bytes with "
                                         "the protected range: refused\n",
                                         sec.name);
                return 2;
            }
        }
    }

    // Find the programs.
    std::vector<Found> found;
    for (const auto& sec : scan) {
        std::vector<std::uint32_t> words(sec.raw_size / 4);
        in.clear();
        in.seekg(sec.raw_offset);
        in.read(reinterpret_cast<char*>(words.data()),
                static_cast<std::streamsize>(words.size() * 4));
        if (static_cast<std::size_t>(in.gcount()) != words.size() * 4) {
            std::cerr << std::format("short read of {}\n", sec.name);
            return 2;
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
                std::cerr << "SHA-256 unavailable\n";
                return 2;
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
    const auto out_dir =
        cache / std::format("sm2-t{}", sm2::kTranslatorVersion);
    std::error_code error;
    fs::create_directories(out_dir, error);
    const auto marker = out_dir / "drive-v1.ready";
    if (!error && fs::exists(marker, error)) {
        std::cerr << "Use a new empty cache directory for a drive cache.\n";
        return 2;
    }
    if (error) {
        std::cerr << "cannot create the cache directory\n";
        return 2;
    }
    for (auto& [sha, u] : unique) {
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
        if (!write_file(out_dir / (sha + ".hlsl"), t->hlsl.data(),
                        t->hlsl.size())) {
            std::cerr << "cannot write the cache\n";
            return 2;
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
        if (!write_file(out_dir / (sha + ".meta"), meta.data(), meta.size())) {
            u.write_error = sha + ".meta";
        }
        u.translation = std::move(*t);
    }

    // Compile.
    std::optional<sm2::DxcCompiler> dxc;
    if (compile) {
        if (!dxc_dir) {
            dxc_dir = sm2::find_windows_kit_dxc();
        }
        if (!dxc_dir) {
            std::cerr << "DXC not found; use --dxc or --no-compile\n";
            return 2;
        }
        auto loaded = sm2::DxcCompiler::load(*dxc_dir);
        if (!loaded) {
            std::cerr << loaded.error() << '\n';
            return 2;
        }
        dxc = std::move(*loaded);
        if (shadows) {
            auto sprite = dxc->compile(sm2::kPointSprite, "gs_6_0");
            if (!sprite || !sm2::dxil_container_signed(*sprite) ||
                !write_file(out_dir / "sprite1.gs.dxil", sprite->data(),
                            sprite->size())) {
                std::cerr << "point sprite cache failure\n";
                return 1;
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
            for (;;) {
                const auto i = next.fetch_add(1);
                if (i >= work.size()) {
                    return;
                }
                auto& u = *work[i];
                auto blob =
                    dxc->compile(u.translation->hlsl, u.translation->target);
                if (!blob) {
                    u.compile_error = blob.error();
                    continue;
                }
                u.compiled = true;
                u.signed_dxil = sm2::dxil_container_signed(*blob);
                const bool vertex = u.translation->target == "vs_6_0";
                const std::pair<std::string, std::string> variant[] = {
                    {vertex ? "D3D9_CLIP_PLANES" : "D3D9_ALPHA_TEST", "1"}};
                auto other = dxc->compile(u.translation->hlsl,
                                          u.translation->target, variant);
                if (other) {
                    u.variant_compiled = true;
                } else {
                    u.variant_error = other.error();
                }
                // Compile the single-depth-sampler variants outside the
                // rendering loop. The other samplers remain ordinary.
                if (shadows && !vertex) {
                    for (unsigned slot = 0; slot < 16; ++slot) {
                        const auto mask = 1U << slot;
                        if (!(u.translation->sampler_mask & mask) ||
                            u.translation->sampler_types[slot] != 2)
                            continue;
                        for (bool alpha : {false, true}) {
                            const std::pair<std::string, std::string> flags[] =
                                {{"D3D9_SHADOW_SAMPLERS", std::to_string(mask)},
                                 {"D3D9_ALPHA_TEST", alpha ? "1" : "0"}};
                            const auto file = keys[i] + ".shadow" +
                                              std::to_string(mask) +
                                              (alpha ? ".alpha.dxil" : ".dxil");
                            auto result =
                                dxc->compile(u.translation->hlsl,
                                             u.translation->target, flags);
                            if (!result ||
                                !sm2::dxil_container_signed(*result)) {
                                u.variant_error = file;
                                u.variant_compiled = false;
                                continue;
                            }
                            std::lock_guard save(io);
                            if (!write_file(out_dir / file, result->data(),
                                            result->size()))
                                u.write_error = file;
                        }
                    }
                }
                std::lock_guard lock(io);
                const auto name = keys[i] + ".dxil";
                if (!write_file(out_dir / name, blob->data(), blob->size())) {
                    u.write_error = name;
                }
                const auto variant_name =
                    keys[i] + (vertex ? ".clip.dxil" : ".alpha.dxil");
                if (other && !write_file(out_dir / variant_name, other->data(),
                                         other->size())) {
                    u.write_error = variant_name;
                }
            }
        };
        std::vector<std::thread> threads;
        for (unsigned int j = 0; j < jobs; ++j) {
            threads.emplace_back(worker);
        }
        for (auto& th : threads) {
            th.join();
        }
    }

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
    text +=
        std::format("DXC: {}\n", dxc ? dxc->directory().string()
                                     : std::string("not used (--no-compile)"));
    auto add_row = [&](const std::string& name, const Row& r) {
        text += std::format(
            "\n[{}] programs {}, distinct {}, translated {}, compiled {}, "
            "signed DXIL {}, compiled variants {}, relative addressing {}, "
            "reads outside CTAB {}, failed writes {}\n",
            name, r.occurrences, r.distinct, r.translated, r.compiled,
            r.signed_dxil, r.variants, r.relative, r.outside_table,
            r.write_failures);
        for (const auto& [why, n] : r.refusals) {
            text += std::format("  refusal {}: {}\n", n, why);
        }
        for (const auto& [why, n] : r.compile_errors) {
            text += std::format("  DXC failure {}: {}\n", n, why);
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
    std::cout << text;
    bool reports_written =
        write_file(cache / "report.txt", text.data(), text.size());

    std::string json = "{\n";
    json +=
        std::format("  \"translator_version\": {},\n", sm2::kTranslatorVersion);
    json += std::format("  \"file_size\": {},\n", file_size);
    json += std::format("  \"pe_timestamp\": \"0x{:08x}\",\n", timestamp);
    json += std::format("  \"pe_image_size\": \"0x{:08x}\",\n", image_size);
    json += std::format("  \"pe_checksum\": \"0x{:08x}\",\n", pe_checksum);
    json += std::format("  \"dxc\": \"{}\",\n",
                        dxc ? json_escape(dxc->directory().string())
                            : std::string());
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
    if (!reports_written) {
        std::cerr << "cannot write report.txt or report.json\n";
    }

    const bool complete = total.distinct > 0 &&
                          total.translated == total.distinct &&
                          (!compile || (total.compiled == total.distinct &&
                                        total.variants == total.distinct)) &&
                          total.write_failures == 0 && reports_written;
    if (complete && compile && shadows && !write_file(marker, "A5c-v1", 6))
        return 1;
    return complete ? 0 : 1;
}
