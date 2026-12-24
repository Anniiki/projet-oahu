// Keys of the persistent pipeline cache. New platform code; see
// docs/evidence/d3d12_core.md.

#include "tdur/render/d3d12core/pso_key.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <system_error>

namespace tdur::render::d3d12core {

namespace {

constexpr std::uint64_t kFnvPrime = 0x100000001b3ULL;
constexpr std::uint64_t kFnvOffset = 0xcbf29ce484222325ULL;
// Second pass: the offset basis hashed once more with a fixed byte, so both
// halves of the name are independent FNV-1a streams.
constexpr std::uint64_t kFnvOffsetHigh = 0x84222325cbf29ce4ULL;
constexpr std::array<char, 8> kCacheMagic{'T', 'D', 'U', 'R',
                                          'P', 'S', 'O', '1'};
constexpr std::array<char, 8> kKeyListMagic{'T', 'D', 'U', 'R',
                                            'K', 'E', 'Y', '1'};
constexpr std::size_t kKeyListHeaderSize = 8 + 4 + 4 + 8;
constexpr std::uint32_t kPsoKeyMagic = 0x4b4f5350U; // "PSOK"
constexpr std::size_t kCacheHeaderSize = 8 + 4 + 4 * 4 + 8 + 4 * 3 + 8 + 8;

class Writer {
  public:
    void u8(std::uint8_t v) { bytes.push_back(std::byte{v}); }
    void u16(std::uint16_t v) {
        for (int i = 0; i < 2; ++i) {
            u8(static_cast<std::uint8_t>(v >> (8 * i)));
        }
    }
    void u32(std::uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            u8(static_cast<std::uint8_t>(v >> (8 * i)));
        }
    }
    void u64(std::uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            u8(static_cast<std::uint8_t>(v >> (8 * i)));
        }
    }
    std::vector<std::byte> bytes;
};

// Bytes of a key into the memory of the caller: one of these per change of
// pipeline state, several thousand per frame.
class KeyWriter {
  public:
    explicit KeyWriter(std::span<std::byte> out) : out_(out) {}
    void u8(std::uint8_t v) {
        if (at_ < out_.size()) {
            out_[at_] = std::byte{v};
        }
        ++at_;
    }
    void u16(std::uint16_t v) {
        u8(static_cast<std::uint8_t>(v));
        u8(static_cast<std::uint8_t>(v >> 8));
    }
    void u32(std::uint32_t v) {
        u16(static_cast<std::uint16_t>(v));
        u16(static_cast<std::uint16_t>(v >> 16));
    }
    void program(const ProgramRef& p) {
        if (at_ <= out_.size() && out_.size() - at_ >= p.sha256.size()) {
            std::memcpy(out_.data() + at_, p.sha256.data(), p.sha256.size());
        }
        at_ += p.sha256.size();
        u8(static_cast<std::uint8_t>(std::uint8_t(p.variant) |
                                     (p.shadow_mask ? 0x80 : 0)));
        if (p.shadow_mask) {
            u16(p.shadow_mask);
        }
    }
    [[nodiscard]] std::size_t size() const { return at_; }

  private:
    std::span<std::byte> out_;
    std::size_t at_ = 0;
};

std::uint32_t read32(std::span<const std::byte> s, std::size_t at) {
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        v |= std::to_integer<std::uint32_t>(s[at + i]) << (8 * i);
    }
    return v;
}

std::uint64_t read64(std::span<const std::byte> s, std::size_t at) {
    return std::uint64_t{read32(s, at)} |
           (std::uint64_t{read32(s, at + 4)} << 32);
}

void write_identity(Writer& w, const PsoCacheIdentity& id) {
    w.u32(id.vendor_id);
    w.u32(id.device_id);
    w.u32(id.subsystem_id);
    w.u32(id.revision);
    w.u64(id.driver_version);
    w.u32(id.pointer_bits);
    w.u32(id.translator_version);
    w.u32(id.root_signature_version);
}

// Bounded reader of `decode_pso_key`: past the end, it reads zeros and says so.
class Reader {
  public:
    explicit Reader(std::span<const std::byte> bytes) : bytes_(bytes) {}
    std::uint8_t u8() {
        if (at_ >= bytes_.size()) {
            overrun_ = true;
            return 0;
        }
        return std::to_integer<std::uint8_t>(bytes_[at_++]);
    }
    std::uint16_t u16() {
        const std::uint16_t low = u8();
        return static_cast<std::uint16_t>(low | (std::uint16_t{u8()} << 8));
    }
    std::uint32_t u32() {
        const std::uint32_t low = u16();
        return low | (std::uint32_t{u16()} << 16);
    }
    ProgramRef program() {
        ProgramRef p;
        for (auto& b : p.sha256) {
            b = u8();
        }
        const auto v = u8();
        p.variant = static_cast<ProgramVariant>(v & 0x7f);
        if ((v & 0x80) != 0) {
            p.shadow_mask = u16();
        }
        return p;
    }
    [[nodiscard]] bool done() const {
        return !overrun_ && at_ == bytes_.size();
    }

  private:
    std::span<const std::byte> bytes_;
    std::size_t at_ = 0;
    bool overrun_ = false;
};

int hex_digit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1; // the SM2 cache writes lowercase names only
}

} // namespace

std::string sha256_hex(const Sha256& digest) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string text;
    text.reserve(64);
    for (auto b : digest) {
        text.push_back(kDigits[b >> 4]);
        text.push_back(kDigits[b & 0x0f]);
    }
    return text;
}

std::optional<Sha256> sha256_from_hex(std::string_view hex) {
    if (hex.size() != 64) {
        return std::nullopt;
    }
    Sha256 digest{};
    for (std::size_t i = 0; i < 32; ++i) {
        const int hi = hex_digit(hex[2 * i]);
        const int lo = hex_digit(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return std::nullopt;
        }
        digest[i] = static_cast<std::uint8_t>(hi * 16 + lo);
    }
    return digest;
}

std::filesystem::path dxil_cache_path(const std::filesystem::path& root,
                                      std::uint32_t translator_version,
                                      const ProgramRef& program) {
    if (program.variant == ProgramVariant::sprite)
        return root / ("sm2-t" + std::to_string(translator_version)) /
               "sprite1.gs.dxil";
    const char* suffix = program.variant == ProgramVariant::clip ? ".clip.dxil"
                         : program.variant == ProgramVariant::alpha
                             ? ".alpha.dxil"
                             : ".dxil";
    return root / ("sm2-t" + std::to_string(translator_version)) /
           (sha256_hex(program.sha256) +
            (program.shadow_mask
                 ? ".shadow" + std::to_string(program.shadow_mask)
                 : "") +
            suffix);
}

static bool valid_container(std::span<const std::byte> blob, bool legacy) {
    constexpr std::size_t kHeader = 32;
    if (blob.size() < kHeader || std::memcmp(blob.data(), "DXBC", 4) != 0) {
        return false;
    }
    bool digest = false;
    for (std::size_t i = 4; i < 20; ++i) {
        digest = digest || blob[i] != std::byte{0};
    }
    const auto size = read32(blob, 24);
    const auto parts = read32(blob, 28);
    if (!digest || size != blob.size() || parts == 0 ||
        parts > (blob.size() - kHeader) / 4) {
        return false;
    }
    bool dxil = false, sm51 = false;
    for (std::uint32_t p = 0; p < parts; ++p) {
        const std::size_t at = read32(blob, kHeader + 4 * std::size_t{p});
        if (at < kHeader || at > blob.size() || blob.size() - at < 8) {
            return false;
        }
        const auto part_size = read32(blob, at + 4);
        if (part_size > blob.size() - at - 8) {
            return false;
        }
        dxil = dxil || std::memcmp(blob.data() + at, "DXIL", 4) == 0;
        if (legacy && std::memcmp(blob.data() + at, "SHEX", 4) == 0) {
            if (sm51 || at < kHeader + 4 * size_t(parts) || part_size < 12 ||
                part_size % 4 != 0 || read32(blob, at + 12) != part_size / 4)
                return false;
            const auto version = read32(blob, at + 8);
            if ((version & 0xffff) != 0x51 || (version >> 16) > 2)
                return false;
            sm51 = true;
        }
    }
    return legacy ? sm51 && !dxil : dxil;
}

bool dxil_container_valid(std::span<const std::byte> blob) {
    return valid_container(blob, false);
}
bool sm51_container_valid(std::span<const std::byte> blob) {
    return valid_container(blob, true);
}

std::vector<std::byte> encode_pso_key(const PsoKey& key) {
    // Fixed fields below 192 bytes, then seven per element.
    std::vector<std::byte> bytes(192 + 7 * key.state.elements.size());
    bytes.resize(encode_pso_key(key, bytes));
    return bytes;
}

std::size_t encode_pso_key(const PsoKey& key, std::span<std::byte> out) {
    KeyWriter w(out);
    w.u32(kPsoKeyMagic); // layout of this encoding
    w.u32(key.translator_version);
    w.program(key.vertex);
    w.program(key.pixel);
    const auto& s = key.state;
    w.u32(static_cast<std::uint32_t>(s.elements.size()));
    for (const auto& e : s.elements) {
        w.u8(e.usage);
        w.u8(e.usage_index);
        w.u8(e.stream);
        w.u8(e.format);
        w.u16(e.offset);
        w.u8(e.per_instance);
    }
    w.u8(s.topology_type);
    w.u8(s.cull_mode);
    w.u8(s.fill_mode);
    w.u8(s.front_ccw);
    w.u32(static_cast<std::uint32_t>(s.depth_bias));
    w.u32(std::bit_cast<std::uint32_t>(s.slope_scaled_depth_bias));
    w.u8(s.depth_enable);
    w.u8(s.depth_write);
    w.u8(s.depth_func);
    w.u8(s.stencil_enable);
    w.u8(s.stencil_read_mask);
    w.u8(s.stencil_write_mask);
    for (auto v : s.stencil_front) {
        w.u8(v);
    }
    for (auto v : s.stencil_back) {
        w.u8(v);
    }
    w.u8(s.blend_enable);
    w.u8(s.src_blend);
    w.u8(s.dest_blend);
    w.u8(s.blend_op);
    w.u8(s.src_blend_alpha);
    w.u8(s.dest_blend_alpha);
    w.u8(s.blend_op_alpha);
    w.u8(s.write_mask);
    w.u8(s.alpha_to_coverage);
    w.u8(s.render_target_count);
    for (auto f : s.render_target_formats) {
        w.u16(f);
    }
    w.u16(s.depth_format);
    w.u8(s.sample_count);
    w.u8(s.sample_quality);
    return w.size() <= out.size() ? w.size() : 0;
}

std::optional<PsoKey> decode_pso_key(std::span<const std::byte> bytes) {
    constexpr std::uint32_t kMaxElements = 32; // of a D3D12 input layout
    constexpr std::uint8_t kUsages = 14;       // names of the translator
    Reader r(bytes);
    if (r.u32() != kPsoKeyMagic) {
        return std::nullopt;
    }
    PsoKey key;
    key.translator_version = r.u32();
    key.vertex = r.program();
    key.pixel = r.program();
    auto& s = key.state;
    const auto count = r.u32();
    if (key.vertex.variant > ProgramVariant::sprite ||
        key.pixel.variant > ProgramVariant::sprite || count > kMaxElements) {
        return std::nullopt;
    }
    s.elements.resize(count);
    for (auto& e : s.elements) {
        e.usage = r.u8();
        e.usage_index = r.u8();
        e.stream = r.u8();
        e.format = r.u8();
        e.offset = r.u16();
        e.per_instance = r.u8();
        if (e.usage >= kUsages) {
            return std::nullopt;
        }
    }
    s.topology_type = r.u8();
    s.cull_mode = r.u8();
    s.fill_mode = r.u8();
    s.front_ccw = r.u8();
    s.depth_bias = static_cast<std::int32_t>(r.u32());
    s.slope_scaled_depth_bias = std::bit_cast<float>(r.u32());
    s.depth_enable = r.u8();
    s.depth_write = r.u8();
    s.depth_func = r.u8();
    s.stencil_enable = r.u8();
    s.stencil_read_mask = r.u8();
    s.stencil_write_mask = r.u8();
    for (auto& v : s.stencil_front) {
        v = r.u8();
    }
    for (auto& v : s.stencil_back) {
        v = r.u8();
    }
    s.blend_enable = r.u8();
    s.src_blend = r.u8();
    s.dest_blend = r.u8();
    s.blend_op = r.u8();
    s.src_blend_alpha = r.u8();
    s.dest_blend_alpha = r.u8();
    s.blend_op_alpha = r.u8();
    s.write_mask = r.u8();
    s.alpha_to_coverage = r.u8();
    s.render_target_count = r.u8();
    for (auto& f : s.render_target_formats) {
        f = r.u16();
    }
    s.depth_format = r.u16();
    s.sample_count = r.u8();
    s.sample_quality = r.u8();
    if (!r.done() || s.render_target_count > s.render_target_formats.size()) {
        return std::nullopt;
    }
    // One encoding per key: a shadow mask of zero written long is refused.
    const auto again = encode_pso_key(key);
    if (again.size() != bytes.size() ||
        std::memcmp(again.data(), bytes.data(), again.size()) != 0) {
        return std::nullopt;
    }
    return key;
}

std::vector<std::byte>
encode_key_list(std::span<const std::vector<std::byte>> keys) {
    keys = keys.first(std::min(keys.size(), kMaxListedKeys));
    Writer body;
    for (const auto& key : keys) {
        body.u32(static_cast<std::uint32_t>(key.size()));
        body.bytes.insert(body.bytes.end(), key.begin(), key.end());
    }
    Writer w;
    for (char c : kKeyListMagic) {
        w.u8(static_cast<std::uint8_t>(c));
    }
    w.u32(kPsoKeyListVersion);
    w.u32(static_cast<std::uint32_t>(keys.size()));
    w.u64(fnv1a64(body.bytes, kFnvOffset));
    w.bytes.insert(w.bytes.end(), body.bytes.begin(), body.bytes.end());
    return std::move(w.bytes);
}

std::expected<std::vector<std::vector<std::byte>>, CacheFileRefusal>
decode_key_list(std::span<const std::byte> file) {
    if (file.size() < kKeyListHeaderSize) {
        return std::unexpected(CacheFileRefusal::truncated);
    }
    if (std::memcmp(file.data(), kKeyListMagic.data(), kKeyListMagic.size()) !=
        0) {
        return std::unexpected(CacheFileRefusal::magic);
    }
    if (read32(file, 8) != kPsoKeyListVersion) {
        return std::unexpected(CacheFileRefusal::format_version);
    }
    const auto count = read32(file, 12);
    auto body = file.subspan(kKeyListHeaderSize);
    if (fnv1a64(body, kFnvOffset) != read64(file, 16)) {
        return std::unexpected(CacheFileRefusal::checksum);
    }
    if (count > kMaxListedKeys) {
        return std::unexpected(CacheFileRefusal::truncated);
    }
    std::vector<std::vector<std::byte>> keys;
    keys.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        if (body.size() < 4 || read32(body, 0) > body.size() - 4) {
            return std::unexpected(CacheFileRefusal::truncated);
        }
        const auto key = body.subspan(4, read32(body, 0));
        keys.emplace_back(key.begin(), key.end());
        body = body.subspan(4 + key.size());
    }
    if (!body.empty()) {
        return std::unexpected(CacheFileRefusal::truncated);
    }
    return keys;
}

std::uint64_t fnv1a64(std::span<const std::byte> bytes, std::uint64_t offset) {
    std::uint64_t hash = offset;
    for (auto b : bytes) {
        hash ^= std::to_integer<std::uint64_t>(b);
        hash *= kFnvPrime;
    }
    return hash;
}

PsoName pso_name(const PsoKey& key) {
    const auto bytes = encode_pso_key(key);
    return {fnv1a64(bytes, kFnvOffset), fnv1a64(bytes, kFnvOffsetHigh)};
}

std::wstring pso_name_text(const PsoName& name) {
    static constexpr wchar_t kDigits[] = L"0123456789abcdef";
    std::wstring text;
    for (auto part : {name.high, name.low}) {
        for (int shift = 60; shift >= 0; shift -= 4) {
            text.push_back(kDigits[(part >> shift) & 0x0f]);
        }
    }
    return text;
}

const char* cache_file_refusal_name(CacheFileRefusal refusal) {
    switch (refusal) {
    case CacheFileRefusal::truncated:
        return "truncated";
    case CacheFileRefusal::magic:
        return "magic";
    case CacheFileRefusal::format_version:
        return "format version";
    case CacheFileRefusal::identity:
        return "identity";
    case CacheFileRefusal::checksum:
        return "checksum";
    }
    return "unknown";
}

std::vector<std::byte> encode_cache_file(const PsoCacheIdentity& identity,
                                         std::span<const std::byte> payload) {
    Writer w;
    for (char c : kCacheMagic) {
        w.u8(static_cast<std::uint8_t>(c));
    }
    w.u32(kPsoCacheFormatVersion);
    write_identity(w, identity);
    w.u64(payload.size());
    w.u64(fnv1a64(payload, kFnvOffset));
    w.bytes.insert(w.bytes.end(), payload.begin(), payload.end());
    return std::move(w.bytes);
}

std::expected<std::span<const std::byte>, CacheFileRefusal>
decode_cache_file(const PsoCacheIdentity& expected,
                  std::span<const std::byte> file) {
    if (file.size() < kCacheHeaderSize) {
        return std::unexpected(CacheFileRefusal::truncated);
    }
    if (std::memcmp(file.data(), kCacheMagic.data(), kCacheMagic.size()) != 0) {
        return std::unexpected(CacheFileRefusal::magic);
    }
    if (read32(file, 8) != kPsoCacheFormatVersion) {
        return std::unexpected(CacheFileRefusal::format_version);
    }
    Writer id;
    write_identity(id, expected);
    if (std::memcmp(file.data() + 12, id.bytes.data(), id.bytes.size()) != 0) {
        return std::unexpected(CacheFileRefusal::identity);
    }
    const std::size_t at = 12 + id.bytes.size();
    const auto size = read64(file, at);
    const auto checksum = read64(file, at + 8);
    if (size != file.size() - kCacheHeaderSize) {
        return std::unexpected(CacheFileRefusal::truncated);
    }
    const auto payload = file.subspan(kCacheHeaderSize);
    if (fnv1a64(payload, kFnvOffset) != checksum) {
        return std::unexpected(CacheFileRefusal::checksum);
    }
    return payload;
}

bool cache_location_allowed(const std::filesystem::path& folder) {
    std::error_code error;
    auto current = std::filesystem::absolute(folder, error);
    if (error) {
        return false;
    }
    current = current.lexically_normal();
    while (true) {
        if (std::filesystem::exists(current / ".git", error)) {
            return false;
        }
        if (error) {
            return false;
        }
        const auto parent = current.parent_path();
        if (parent == current || parent.empty()) {
            return true;
        }
        current = parent;
    }
}

} // namespace tdur::render::d3d12core
