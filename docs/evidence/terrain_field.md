# Native client ground height and normal on rendered terrain

## Status

Module `tdur_terrain_field` in `include/tdur/world/terrain_field.hpp` and `src/world/terrain_field.cpp` finds the ground beneath a point for the native client's vehicle and camera. **The surface exactly matches the rendered terrain.** It is not a game collision surface. Terrain tiles ([terrain_heightmap.md](terrain_heightmap.md)) are placed as in `ZoneAssembly::add_terrain` ([world_zone.md](world_zone.md)), applying the instance matrix then the sector origin. Triangles from `build_terrain_grid` use the same step and diagonal from `(c, r)` to `(c+1, r+1)`. This tessellation is an inspection policy. The game's collision meshes, road surface and placed objects have not been reconstructed.

## Contract

- `add_tile(tile, origin, step)` accepts a tile whose stored instance matrix is a pure translation (identity in every tile read from the PC copy). Other matrices are rejected without approximation. The instance translation is added to the origin.
- `add_grid(...)` accepts a raw grid (heights in row order, columns along +X, rows along +Z) with finite positive spacing, 2 to 65 537 samples, a step dividing the grid and finite heights.
- `sample(x, z)` returns the height and upward unit normal of the rendered triangle and the tile supplying it. The first tile in insertion order whose closed bounds contain the point wins. Outside all tiles or for a nonfinite point, the result is empty. The caller rejects the query without inventing ground.

## Tests

CTest `terrain_field_ground` (target `terrain_field_test`) uses the repository's synthetic tile with heights replaced by a nonplanar saddle so the diagonal matters.

- At steps 1 and 2 over 61 x 41 points across the extent, field height agrees within 1e-4 with barycentric interpolation of triangles from `build_terrain_grid`, including the fixture's instance translation.
- On an inclined plane height and normal are exact, including the far corner. Points outside the extent and nonfinite points are rejected.
- On a shared edge the first tile responds. Zero spacing, incorrect height count, invalid step and nonfinite heights are rejected without adding a tile.

The client in [native_driving_client.md](native_driving_client.md) builds this field from tiles in the loaded zone.
