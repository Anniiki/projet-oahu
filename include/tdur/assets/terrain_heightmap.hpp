#pragma once

#include "tdur/assets/scene_3dd.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace tdur::assets {

struct TerrainHeightmapLimits {
    std::size_t max_file_bytes = 64U * 1024U * 1024U;
    std::uint32_t max_samples_per_side = 4097;
};

enum class TerrainHeightmapErrorCode {
    truncated,
    unsupported_version,
    unsupported_layout,
    invalid_chunk,
    invalid_reference,
    invalid_grid,
    non_finite_value,
    key_mismatch,
    resource_limit,
};

struct TerrainHeightmapError {
    TerrainHeightmapErrorCode code{};
    std::size_t offset{};
    std::string detail;
};

// One HMAP patch record: five float32 kept in source order. Their meaning
// (LOD error terms, patch height) is not established by this reader.
using TerrainPatchRecord = std::array<float, 5>;

// Terrain tile of a world sector or area bank: the paired .3DD whose OBJA
// holds one HMAP record instead of OBJ., and the .3DG whose single PRIM of
// type 7 references a DXVB of float32 heights with no index buffer.
// Observed PC layout only (Level/Hawai sector and area banks). Samples are
// row-major: column = +X, row = +Z of the tile's source space, value = Y.
// No tessellation, LOD, texture mapping or world placement is chosen here.
class TerrainHeightmap {
  public:
    [[nodiscard]] static std::expected<TerrainHeightmap, TerrainHeightmapError>
    parse(std::span<const std::byte> scene_3dd,
          std::span<const std::byte> geometry_3dg,
          TerrainHeightmapLimits limits = {});

    // Shared eight-byte key of the OBJA and GEOA HASH entries.
    [[nodiscard]] const Scene3DDKey& key() const noexcept { return key_; }
    // HMAP payload words +00..+0C, uninterpreted.
    [[nodiscard]] const std::array<std::uint32_t, 4>&
    header_words() const noexcept {
        return header_words_;
    }
    // HMAP +10..+1C as stored: centre X, Y, Z and radius.
    [[nodiscard]] const std::array<float, 4>& bounding_sphere() const noexcept {
        return sphere_;
    }
    [[nodiscard]] std::uint32_t patches_x() const noexcept {
        return patches_x_;
    }
    [[nodiscard]] std::uint32_t patches_z() const noexcept {
        return patches_z_;
    }
    [[nodiscard]] std::uint32_t patch_cells() const noexcept {
        return patch_cells_;
    }
    // HMAP +2C: distance between adjacent samples, in source units.
    [[nodiscard]] float spacing() const noexcept { return spacing_; }
    [[nodiscard]] std::uint32_t samples_x() const noexcept {
        return patches_x_ * patch_cells_ + 1;
    }
    [[nodiscard]] std::uint32_t samples_z() const noexcept {
        return patches_z_ * patch_cells_ + 1;
    }
    // Patch-major records, row (Z) then column (X), as stored.
    [[nodiscard]] std::span<const TerrainPatchRecord>
    patch_records() const noexcept {
        return patches_;
    }
    [[nodiscard]] std::span<const float> heights() const noexcept {
        return heights_;
    }
    [[nodiscard]] float height(std::uint32_t column,
                               std::uint32_t row) const noexcept {
        return heights_[std::size_t(row) * samples_x() + column];
    }
    // INS +10..+4F, the stored instance matrix; no composition is applied.
    [[nodiscard]] const Scene3DDMatrix& instance_transform() const noexcept {
        return transform_;
    }
    // Keys of the MBNK referenced by INS +54, in source order.
    [[nodiscard]] std::span<const Scene3DDMaterialKey>
    material_keys() const noexcept {
        return material_keys_;
    }
    // PRIM +28 kept raw. Bits 16..31 select the MBNK slot, like the
    // established PRIM path of Material2DM::bind_primitive.
    [[nodiscard]] std::uint32_t primitive_binding_word() const noexcept {
        return binding_word_;
    }

  private:
    Scene3DDKey key_{};
    std::array<std::uint32_t, 4> header_words_{};
    std::array<float, 4> sphere_{};
    std::uint32_t patches_x_{};
    std::uint32_t patches_z_{};
    std::uint32_t patch_cells_{};
    float spacing_{};
    std::vector<TerrainPatchRecord> patches_;
    std::vector<float> heights_;
    Scene3DDMatrix transform_{};
    std::vector<Scene3DDMaterialKey> material_keys_;
    std::uint32_t binding_word_{};
};

// Regular-grid triangulation of a heightmap. New inspection policy of this
// project: two triangles per cell, diagonal from (c, r) to (c+1, r+1), UV
// spanning the tile once (u = c / cells, v = r / cells). The original
// tessellation, patch LOD and texture coordinates are not reconstructed.
struct TerrainGridMesh {
    std::vector<std::array<float, 3>> positions;
    std::vector<std::array<float, 2>> texcoords;
    std::vector<std::uint32_t> indices;
};

// step > 0 keeps every step-th sample; (samples - 1) must divide by step.
[[nodiscard]] std::expected<TerrainGridMesh, TerrainHeightmapError>
build_terrain_grid(const TerrainHeightmap& heightmap, std::uint32_t step = 1);

} // namespace tdur::assets
