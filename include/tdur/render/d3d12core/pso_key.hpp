#pragma once

// Keys of the persistent pipeline cache of the shared D3D12 core.
// New platform code written for the project, no game routine. Pure C++
// without Windows headers, built and tested in Win32 and x64.
//
// A pipeline is named by the programs it links, as indexed by the local DXIL
// cache (SHA-256 of the D3D9 tokens, variant, translator version),
// and by the fixed-function state that D3D12 bakes into a pipeline. The
// cache file and the DXIL cache derive from the player's copy of the game and
// from the local driver: they live outside Git and are never redistributed.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tdur::render::d3d12core {

using Sha256 = std::array<std::uint8_t, 32>;

// Variants compiled by the SM2 cache tool: `<sha>.dxil`, `<sha>.clip.dxil`
// (vertex program with user clip planes), `<sha>.alpha.dxil` (pixel program
// with the alpha test).
enum class ProgramVariant : std::uint8_t {
    base = 0,
    clip = 1,
    alpha = 2,
    sprite = 3
};

struct ProgramRef {
    Sha256 sha256{};
    ProgramVariant variant = ProgramVariant::base;
    std::uint16_t shadow_mask = 0;
};

[[nodiscard]] std::string sha256_hex(const Sha256& digest);
[[nodiscard]] std::optional<Sha256> sha256_from_hex(std::string_view hex);

// Path of a program in the SM2 cache: `<root>/sm2-t<version>/<sha><suffix>`.
[[nodiscard]] std::filesystem::path
dxil_cache_path(const std::filesystem::path& root,
                std::uint32_t translator_version, const ProgramRef& program);

// Structural check of a DXIL container: "DXBC" magic, size field equal to
// the blob size, part offsets in bounds, a "DXIL" part, non-zero digest (set
// by the validator, required by D3D12 outside of experimental mode).
[[nodiscard]] bool dxil_container_valid(std::span<const std::byte> blob);
// SM5.1 token stream, System32 compiler, pixel/vertex/geometry only.
[[nodiscard]] bool sm51_container_valid(std::span<const std::byte> blob);

// One vertex element of the input layout. Semantic names follow the usage
// names emitted by the SM2 translator (POSITION, TEXCOORD...).
struct VertexElement {
    std::uint8_t usage = 0; // D3DDECLUSAGE
    std::uint8_t usage_index = 0;
    std::uint8_t stream = 0;
    std::uint8_t format = 0; // DXGI_FORMAT, below 256 for vertex formats
    std::uint16_t offset = 0;
    std::uint8_t per_instance = 0;
    std::uint8_t reserved = 0;
};

// Fixed-function state baked into a D3D12 pipeline, with D3D12 values. The
// D3D9 device fills it from the D3D9 render states.
struct PipelineState {
    std::vector<VertexElement> elements;
    std::uint8_t topology_type = 3; // D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE
    std::uint8_t cull_mode = 1;     // D3D12_CULL_MODE_NONE
    std::uint8_t fill_mode = 3;     // D3D12_FILL_MODE_SOLID
    std::uint8_t front_ccw = 0;
    std::int32_t depth_bias = 0;
    float slope_scaled_depth_bias = 0.0F;
    std::uint8_t depth_enable = 0;
    std::uint8_t depth_write = 0;
    std::uint8_t depth_func = 4; // D3D12_COMPARISON_FUNC_LESS_EQUAL
    std::uint8_t stencil_enable = 0;
    std::uint8_t stencil_read_mask = 0xff;
    std::uint8_t stencil_write_mask = 0xff;
    std::array<std::uint8_t, 4> stencil_front{1, 1, 1, 8}; // fail, depth
                                                           // fail, pass, func
    std::array<std::uint8_t, 4> stencil_back{1, 1, 1, 8};
    std::uint8_t blend_enable = 0;
    std::uint8_t src_blend = 2;  // D3D12_BLEND_ONE
    std::uint8_t dest_blend = 1; // D3D12_BLEND_ZERO
    std::uint8_t blend_op = 1;   // D3D12_BLEND_OP_ADD
    std::uint8_t src_blend_alpha = 2;
    std::uint8_t dest_blend_alpha = 1;
    std::uint8_t blend_op_alpha = 1;
    std::uint8_t write_mask = 0x0f;
    std::uint8_t alpha_to_coverage = 0;
    std::uint8_t render_target_count = 1;
    std::array<std::uint16_t, 4> render_target_formats{28, 0, 0, 0};
    std::uint16_t depth_format = 0;
    std::uint8_t sample_count = 1;
    std::uint8_t sample_quality = 0;
};

struct PsoKey {
    std::uint32_t translator_version = 0;
    ProgramRef vertex;
    ProgramRef pixel;
    PipelineState state;
};

// Canonical little-endian bytes of a key, field by field (no padding).
[[nodiscard]] std::vector<std::byte> encode_pso_key(const PsoKey& key);
// The same bytes written into `out`, without allocation; their count, or 0
// when `out` is too short.
[[nodiscard]] std::size_t encode_pso_key(const PsoKey& key,
                                         std::span<std::byte> out);

// 128-bit name of a key: two FNV-1a 64 passes with distinct offsets over the
// canonical bytes. Not cryptographic; a collision is caught by D3D12, which
// refuses to load a library entry whose description differs.
struct PsoName {
    std::uint64_t low = 0;
    std::uint64_t high = 0;
    friend bool operator==(const PsoName&, const PsoName&) = default;
};
[[nodiscard]] PsoName pso_name(const PsoKey& key);
[[nodiscard]] std::wstring pso_name_text(const PsoName& name); // 32 hex
[[nodiscard]] std::uint64_t fnv1a64(std::span<const std::byte> bytes,
                                    std::uint64_t offset);

// Identity a cache file must match to be reused: adapter, driver, pointer
// size of the process, translator and root signature versions.
struct PsoCacheIdentity {
    std::uint32_t vendor_id = 0;
    std::uint32_t device_id = 0;
    std::uint32_t subsystem_id = 0;
    std::uint32_t revision = 0;
    std::uint64_t driver_version = 0;
    std::uint32_t pointer_bits = 0;
    std::uint32_t translator_version = 0;
    std::uint32_t root_signature_version = 0;
    friend bool operator==(const PsoCacheIdentity&,
                           const PsoCacheIdentity&) = default;
};

enum class CacheFileRefusal {
    truncated,      // shorter than the header or the declared payload
    magic,          // not a cache file of this project
    format_version, // older or newer layout
    identity,       // other adapter, driver, architecture or versions
    checksum,       // payload altered
};
[[nodiscard]] const char* cache_file_refusal_name(CacheFileRefusal refusal);

inline constexpr std::uint32_t kPsoCacheFormatVersion = 1;

// Header (magic "TDURPSO1", format version, identity, payload size,
// FNV-1a 64 of the payload) followed by the payload, which is the
// serialized ID3D12PipelineLibrary.
[[nodiscard]] std::vector<std::byte>
encode_cache_file(const PsoCacheIdentity& identity,
                  std::span<const std::byte> payload);
[[nodiscard]] std::expected<std::span<const std::byte>, CacheFileRefusal>
decode_cache_file(const PsoCacheIdentity& expected,
                  std::span<const std::byte> file);

// The key of canonical bytes, or nothing when they are not exactly those that
// `encode_pso_key` writes, or when a count or an index leaves its bounds.
[[nodiscard]] std::optional<PsoKey>
decode_pso_key(std::span<const std::byte> bytes);

// List of the pipelines met in earlier sessions, to build them
// ahead of the draws. It holds keys only: no program, no driver data, so it
// outlives a driver update, which refuses the library above. Header (magic
// "TDURKEY1", format version, count, FNV-1a 64 of the rest), then each key
// after its size. At most kMaxListedKeys keys.
inline constexpr std::uint32_t kPsoKeyListVersion = 1;
inline constexpr std::size_t kMaxListedKeys = 2048;
[[nodiscard]] std::vector<std::byte>
encode_key_list(std::span<const std::vector<std::byte>> keys);
[[nodiscard]] std::expected<std::vector<std::vector<std::byte>>,
                            CacheFileRefusal>
decode_key_list(std::span<const std::byte> file);

// A cache directory must not sit inside a Git work tree (nothing derived
// from the game or the driver may be committed by mistake). Walks the
// parents of the absolute path looking for ".git".
[[nodiscard]] bool cache_location_allowed(const std::filesystem::path& folder);

} // namespace tdur::render::d3d12core
