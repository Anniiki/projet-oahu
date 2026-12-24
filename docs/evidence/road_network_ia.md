# Traffic roads (`_ROAD_MAP.IA`, `_ROAD_DETAIL.IA`)

## Scope and sources

Independent C++ readers (library `tdur_road_network_ia`) handle the two members of `Level/Hawai/Hawai.bnk` that describe the roads used by traffic, `Hawai_ROAD_MAP.IA` (graph) and `Hawai_ROAD_DETAIL.IA` (geometry). “IA” is the French abbreviation for artificial intelligence. These members are separate from the rendered `-O` scenes and the sector `.rd` files (magic `SR20`, not read here). The layout was recorded from a player's copy opened read-only. The repository contains no commercial bytes. Tests build their own files by hand (`tests/road_network_ia_test.cpp`, `tests/fixtures/road_network_fixture.hpp`).

A byte search found no tag constants (`HEAD`, `NODE` and others) in the readable binary code beyond `0x6DD000`. Its strings contain no member names. The loader has not been located. The layout therefore rests on the data alone, with the measured checks below. Fields of unknown meaning stay raw under their offsets (`raw_0c`, `raw_14` and others).

## Conventions

Little-endian integers and floats. Tags are four-character 32-bit integers. `HEAD` is stored as `DAEH`. Both files begin with plain magic bytes, `RI15` and `DI15`. Indices start at 1 and are consecutive. Node 0 means no node.

## `_ROAD_MAP.IA` (RI15)

| Offset | Contents |
| --- | --- |
| `+00` | `RI15` |
| `+04` | `HEAD` |
| `+08`, `+0C`, `+10` | Node, road and profile counts |
| `+14..+20` | Four offsets relative to their own fields for roads, profiles, names and the last section |
| `+24` | Raw word (9) |
| `+28` | Speed count followed by speeds (float, m/s) |
| Next | Nodes up to the start of the roads |

Node (`NODE`, 28 bytes plus 4 per road). `+04` index, `+08` road count, `+09..+0B` raw, `+0C..+17` world position X, Y, Z, `+18` raw (always 0), then road indices.

Road (`ROAD`, 48 bytes). `+04` index, `+08` lanes from end to start node (“backward”), `+09` lanes from start to end (“forward”), `+0A..+0F` raw, `+10` length in whole meters (u16), `+12..+1B` raw, `+1C` start node, `+20` end node, `+24..+2F` raw (always zero).

Cross section (`PROF`). `+04` index, `+08` raw, `+0C` raw float (always 2.8), `+10` point count, `+14` type 2 strip count, `+18` type 3 strip count, `+1C` and `+20` two widths retained, then 12-byte points (lateral offset, height, type). A point's type applies to the strip up to the next point.

Names (`NAME`). NUL-terminated ASCII strings up to the last section (`ENTA`, a 1 024 x 1 024 unit grid and an offset table, kept raw). The link between a road and a name is unknown.

## `_ROAD_DETAIL.IA` (DI15)

`DI15`, `HEAD`, road count, then one `DETA` per road with `+04` index, `+08` section count and then section offsets relative to the record start. Sections follow without gaps. Each section holds `+00` control point count (u16, `1 + 3k`), `+02` raw, `+04` profile, `+08` backward lanes, `+09` forward lanes, `+0A..+13` raw, then `P0` and a raw float, followed by three points and a raw float per segment. The points form a chain of cubic Bezier curves from start to end node.

Roads are followed by the junction count, then one `JDET` per node with `+04` index, `+08..+0B` four point counts (u8, one per outline part), then the corresponding X, Z pairs.

## Measurements on the game copy (02/12/2026)

`Hawai_ROAD_MAP.IA` takes 323 856 bytes and `Hawai_ROAD_DETAIL.IA` takes 1 982 516 bytes. There are 1 533 nodes, 2 522 roads, 47 profiles, 505 names, 9 838 sections and 1 533 junctions. The six values correspond to 32, 40, 56, 80, 88 and 120 km/h within float rounding (8.889 m/s for 32 km/h), identifying them as speeds. No road field has been conclusively linked to this table.

The following checks support this reading.

- Both files have the same road count and the junction count equals the node count.
- For all 9 838 sections the referenced profile exists. Its type 2 and 3 strip counts equal the section's backward and forward lane counts.
- For 2 520 of 2 522 roads, the road's lane counts match those of its first and last sections.
- Length `+10` is the truncated Bezier chain length. Measured with 16 chords per segment, the difference lies between 0 and 2 m for all 2 522 roads.
- Each road is listed by its nonzero nodes and every road listed by a node meets it (5 013 links). Of these roads, 15 lack a start node, 16 lack an end node and 10 return to their own node.
- Sections of a road are continuous (7 314 of 7 316 section joins within a millimeter).
- Node byte `+0A` equals the number of parts of its `JDET` outline minus one (1 439 nodes with one part, 92 with two, 2 with three).
- The forward count is never 0. The backward count is 0 on 1 041 roads (one-way).

## Traffic direction and lane side

In two-way profiles, type 2 strips lie left of center (x < 0) and type 3 strips to the right (x > 0). Divided roads establish the sides in world coordinates. For each one-way road, the search looks for the nearest opposite one-way road between 5 and 40 m to the side. Of 577 pairs found, 575 place the opposite carriageway on the `(dz, -dx)` side of world direction `(dx, dz)` and 2 on the other side. Traffic on Oʻahu keeps right, so the opposite carriageway lies to the driver's left. In game coordinates the left of direction `(dx, dz)` is `(dz, -dx)` and its right is `(-dz, dx)`. Forward lanes (type 3, x > 0) thus lie to the right when moving from start to end, as expected. This matches the frame observed on the TT (“L” wheels on the +X side when the car faces +Z). The driving sample draws a left-handed view without flipping it, so its images mirror this frame and traffic appears to keep left. The separate scenery check reverses X after projection (see [native_traffic.md](native_traffic.md)).

## Rejections and limits

Explicit rejections with code and offset cover missing magic or expected tag, nonconsecutive index, out-of-table reference, section outside the file or out of order, section length inconsistent with the road count, profile strip counts inconsistent with headers, nonfinite float, nonprintable name, section point count other than `1 + 3k`, bytes after the last junction and exceeded budgets. `check_road_network` counts differences between the files without fixing them.

The road speed limit, road population zone, link from road to name, traffic lights, stop signs, right of way, raw fields above and meaning of the `ENTA` grid remain unknown.

## Tests

CTest `pc_road_network_ia` (target `road_network_ia_test`) covers synthetic files, all truncations, rejections, cross-checks and Bezier functions. Manual run on the game copy with `road_network_ia_test <Level/Hawai/Hawai.bnk> Hawai`.
