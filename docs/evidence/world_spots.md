# Level spot table (`.spt`)

## Scope

This independent C++ reader handles the `Hawai.spt` member of `Level/Hawai/HawaiSpt.bnk`. The native client uses it to centre an area on a game location (house, dealership, event) without hard-coded coordinates. The layout comes from read-only inspection of the local copy. The repository contains no commercial bytes. The CTest test builds its own table.

## Layout

| Offset | Contents |
| --- | --- |
| `+00` | `.SPT` |
| `+04` | Version, 1 |
| `+08` | Raw word (7 in `Hawai.spt`) |
| `+10` | `SPTA` chunk with inclusive size at `+14`. The chunk ends at the end of the file |
| `+20...` | 64-byte records |

Each record holds the raw name at `+00..+0F` (some house and dealership records start with four non-text bytes before the name), world position X, Y, Z at `+10..+1B` and raw bytes at `+1C..+3F`. The reader rejects nonfinite positions, partial tables, unknown versions and exceeded budgets.

`Hawai.spt` contains 480 records including ten `EPH_L1A` and nine `EPH_L1B` (level 1 houses according to banks `Spots/eph_l1a.bnk` and `Interior/GPH_L1A.bnk` bearing those names). The `Sector-*.spt` members of the same bank use a different record format (name followed by several transforms). Size rules reject 380 of 381. One 992-byte member passes the size check and must never be read with this reader.

## Meaning of the positions

Positions fall on the world grid described in [world_zone.md](world_zone.md). For example, the first `EPH_L1A` (50 077.6, 46.5, 50 427.5) lies in `Sector-8-8-0-1` and the client measures terrain height at that point (`terrain_height_at_focus`). The client does not read the house actually assigned to a player profile. Spot selection remains a parameter (`--spot-suffix`, `--spot-index`).

## Tests

CTest `pc_world_spots` (target `world_spots_test`) runs 15 checks including all truncations and each rejection. The manual command for the local copy is `world_spots_test <HawaiSpt.bnk>`.
