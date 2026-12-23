# Terrain tiles in world banks (HMAP)

## Scope and sources

This independent C++ reader for the native client reads the `.3DD`/`.3DG` pair that stores terrain in a sector, area or level bank (`Level/Hawai/Area-x/Area-x-y/Sector-x-y-sx-sy.bnk`, `Area-x-y.bnk`, `Hawai.bnk`). It uses no OpenTDU code or game pseudocode. The layout comes from inspecting payloads on a local copy opened read-only, with strict bounds applied afterwards. The repository contains no commercial data. CTest uses a hand-written synthetic tile (`tests/fixtures/terrain_heightmap_fixture.hpp`).

[`Scene3DD`](scene_3dd.md) rejects these scenes ("Unsupported v2 scene root layout"). They have no `HIEA` and their `OBJA` holds an `HMAP` record instead of `OBJ.`. [`Geometry3DG`](geometry_3dg.md) also rejects them because the buffer lacks the `GUN TIME` prefix and the PRIM type differs.

## Layout read by the parser

Integers and floats are little-endian. Each chunk holds an identifier, an opaque word, the inclusive size and a layout word (16 for a container, the size for a leaf).

```text
.3DD version 2
  MBNA : MBNK (material keys, 16 bytes per entry)
  OBJA : HASH (one entry) -> HMAP
  INSA : HASH (one entry) -> INS. (0xB0 bytes)
  REAL : relocated fields
.3DG version 0x00030003
  GEOA : HASH (one entry) -> empty GEOM (size 16), then PRIM (0xA0)
  VBA. : one DXVB of float32 heights
  IBA. : empty
  MORA, REAL
```

| Field | Interpretation |
| --- | --- |
| `HMAP+10..+1C` | Four words kept as raw data |
| `HMAP+20..+2C` | Sphere centre X, Y, Z and radius |
| `HMAP+30..+38` | Patches along X, patches along Z, cells per patch (16, 16, 16 observed) |
| `HMAP+3C` | Sample spacing (3.0 for a sector, 24.0 for an area, 384.0 for a level) |
| `HMAP+40...` | One raw record of five float32 values per patch, in Z row then X column order |
| `INS.+10..+4F` | Stored matrix (identity in the tiles read) |
| `INS.+54` | MBNK reference. `INS.+5E` is 1. `INS.+60` points to the HASH entry in `OBJA` |
| `PRIM+14` | 7 (height type, strips use 4) |
| `PRIM+28` | Raw binding word. Bits 16..31 hold the MBNK slot, as in the established PRIM path |
| `PRIM+88` | Reference to the start of the DXVB payload |

Each side has `patches * cells + 1` samples. The size of `HMAP` must be `align16(16 + 0x30 + 20 * patches)` and the DXVB size must be `align16(16 + 4 * samples)`. The `OBJA` and `GEOA` keys match. Every nonzero reference the reader interprets must appear in `REAL`. Heights are in row order. Columns run along +X, rows along +Z and the value is Y. Each rejection gives a code and offset for truncation, version, keys, `REAL`, sizes, nonpositive spacing, nonfinite values, PRIM type, entry count or budget limits.

## Measurements on the local copy

Manual read-only test `terrain_heightmap_test <banks>` (02/12/2026)

| Bank | Samples | Spacing | Min/max heights | Sphere Y / midpoint | Stored / recomputed radius |
| --- | --- | --- | --- | --- | --- |
| `Sector-3-4-0-3` | 257 x 257 | 3 | 299.2 / 355 | 327.25 / 327.1 | 543.767 / 543.774 |
| `Sector-3-4-5-5` | 257 x 257 | 3 | 222.706 / 270 | 246.353 / 246.353 | 543.573 / 543.573 |
| `Area-3-4` | 257 x 257 | 24 | 175.7 / 810.1 | 492.9 / 492.9 | 4 356.03 / 4 356.03 |
| `Hawai` | 257 x 257 | 384 | -100 / 1 218.1 | 559.05 / 559.05 | 69 514.5 / 69 514.5 |

The recomputed radius is `sqrt((spacing*256/2)^2 * 2 + ((max-min)/2)^2)`. The agreement supports the axis interpretation (X and Z on the grid, Y for height) and the span of `256 * spacing`. The first tile has an unexplained centre discrepancy of 0.15. Across four patches in three sectors, the fifth float in each record is close to the mean patch height and the first four increase. This is only an observation. The reader assigns no meaning to these values.

## Inspection mesh (new policy)

`build_terrain_grid` generates two triangles per cell, with a diagonal from `(c, r)` to `(c+1, r+1)` and UVs spanning the tile once (`u = c / cells`, `v = r / cells`). This is a project choice. The game's tessellation, per-patch LODs and texture coordinates have not been reconstructed. An integer step that divides the grid reduces mesh density.

## Tests

CTest `pc_terrain_heightmap` (target `terrain_heightmap_test`) runs 44 checks on the synthetic tile, including every truncation of both files, the listed rejections, row and column orientation, meshing at steps 1 and 2 and rejection of a step that does not divide the grid. [world_zone.md](world_zone.md) describes tile placement in the world.
