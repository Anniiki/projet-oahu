# World zone sector placement and assembly

## Scope

The x64 native client module `tdur_world_zone` selects sectors around a point, places them with reconstructed routine `705190` and combines terrain tiles ([terrain_heightmap.md](terrain_heightmap.md)), roads from `-O` scenes and 3DD instances such as the vehicle ([scene_mesh.md](scene_mesh.md)) into a single vertex and index buffer. The result is independent of the graphics API. The client in [native_zone_client.md](native_zone_client.md) draws it with D3D12.

## Placement by 705190

`locate_sector_705190` calls `load_sector_705190` ([startup_world_loaders.md](startup_world_loaders.md)) through host ports. The formatter is `format_world_path`, reset `705CB0` does nothing on a fresh host slot and port `706030` captures the call. The module retains the path (`Area-x\Area-x-y\Sector-x-y-sx-sy`), name and six words passed to the loader. At scale `(8, 8)`, `sector_x = (8*x + sx) * 768 + (sy odd ? 384 : 0)` and `sector_y = (8*y + sy) * 768`. An out-of-grid coordinate takes the native invalid branch and the module rejects it.

The host supplies the grid (11 x 9 areas of 8 x 8 sectors) based on the `Level/Hawai` directory tree and constants 11 and 8 in the property index of `705190`. The host property table contains zeros solely to let the routine finish. The bank file follows the `706030` format, `%sLevel\%s\%s.bnk`, with the bank root supplied by the host (`<copy>/Euro/Bnk`).

### What the terrain tells us about placement

The client treats the two sector words as the tile origin on world X and Z (a host choice), then compares the heights of samples at the same point on adjacent tile edges. The following measurements were taken read-only on the local copy on 02/12/2026.

| Zone | Tile pairs | Bitwise equal | Difference at most 1e-4 | Largest difference |
| --- | --- | --- | --- | --- |
| Radius 800 around the first `EPH_L1A` (9 sectors) | 16 | 9 | 15 | 0.634 |
| Radius 1 600, same centre (22 sectors) | 49 | 33 | 46 | 2.150 |

At radius 800, the only pair beyond rounding error is `Sector-7-8-7-1` / `Sector-8-8-0-0`. Of its 128 shared samples, 13 differ by up to 0.634. This is a boundary between areas where part of an odd-row sector extends into the next area. The difference is in the data and remains unexplained. An earlier survey of all 64 sectors of `Area-3-4` gave the same result. Edges were continuous with the odd-row offset of 128 samples (384 units). Without it, mean differences per row ranged from 5.7 to 29.6 units.

Terrain height at the first `EPH_L1A` spot is 46.514 against a stored height of 46.45 in `Hawai.spt`. Spots, tiles and their origin share a coordinate system.

## Assembly

`ZoneAssembly` adds the following elements.

- A terrain tile meshed by `build_terrain_grid` and placed first by its instance matrix and then by the sector origin.
- An explicit `SceneMeshSelection` with a caller-supplied placement matrix following each composed matrix.

Indices are rebased, bounds come from the placed vertices and each part counts its draws, textured draws, unresolved materials and unresolved stages. `seams()` performs the measurement described above.

## Declared policies for inspection only, separate from game rules

- Load all tiles intersecting a disc around the centre, sorted by distance. The game's visibility and streaming have not been reconstructed.
- For a primitive with type 2 PAR, use the first active stage binding a cached texture (`MaterialTextureBindings::plan`). Later stages, programs and their composition are unused.
- For a tile with type 1 PAR ([material_2dm_reader.md](material_2dm_reader.md)), take the first listed LAY, the key in its first slot and the last candidate registered under that key. Clamp sampling at the edges. On `Sector-8-8-0-1` the five listed LAYs point to members `-c`, `-s`, `HERB_01`, `-a` and `SOL_01` in order. Only the first is drawn.
- Texture candidates are single-slice 2DB members. Cubes are never registered and a stage referring to one remains unresolved.
- The viewer limits the number of distinct textures to 256.

## Tests

CTest `world_zone_assembly` (target `world_zone_test`) runs 42 checks on synthetic data. They cover even and odd sector rows, out-of-grid rejection, bank path, selection around a point, textured assembly with MBNK and type 2 PAR, a tile with type 1 PAR, unresolved counts, index rebasing, edge measurement (known difference of 4 units, then continuous edges), placed 3DD instances and matrices.
