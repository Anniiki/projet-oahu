# Shapes, fonts, text and images in PC VMF movies

## Role

`tdur_vmf_shapes` (`include/tdur/assets/vmf_shapes.hpp`, `src/assets/vmf_shapes.cpp`) decodes visual definitions from a PC movie already validated by `VmfMovie` ([vmf_movie_reader.md](vmf_movie_reader.md)). It handles shapes (type2), fonts (type10), editable text (type37) and image sizes (type20). The [format inventory](vmf_format_inventory.md) left “geometry 2/46” and text unresolved. This module covers types 2, 10, 20 and 37 in PC movies (type46 does not appear in HUD movies and remains undecoded). Console-profile movies are not read here.

## Observed grammar (PC, little-endian)

Offsets are relative to the start of record `T` (`type` u32 at `T+0`, size u32 at `T+4`). Internal offsets stored within a record start at `T+4`.

**Shape (type2)**. `T+8` u32 ID, `T+12` bounds in twips as four float32 values in `x_min, x_max, y_min, y_max` order, `T+28` triangle list offset. From `T+32` there is one offset per fill up to the first fill, then contiguous fills.

- `0` solid color. A u32 type and four bytes `R, G, B, A`.
- `0x40` to `0x43` image. A u32 type, u32 image ID (type20) and six float32 values `a, d, b, c, tx, ty` that map texel `(u, v)` into shape space (`x = a u + c v + tx`, `y = b u + d v + ty`, as in [vmf_transform.md](vmf_transform.md)). ID `0xFFFF` occurs on an unused first fill (gauge needle).

Types `0x10` and `0x12` (gradients in SWF) store a single color on PC like `0` (19 cases in the corpus). They are read as solid.

Groups follow up to a zero u32 that ends the record exactly.

- `8` triangles. A u32 `(fill << 16) | count` followed by `3 x count` u32 vertices (`x` in the low 16 bits, `y` in the high 16 bits, signed integers in twips).
- `9` polyline. A u32 `(width << 16) | count`, color `R, G, B, A` and then `count` points.
- `3` new fill list with the same layout as the header list (triangle offset, fill offsets, fills). Subsequent groups refer to this list (the decoder renumbers their fills in `fills`).

Shapes are therefore **already triangulated**. No curves or outlines need reconstruction.

**Font (type10)**. `T+8` u16 ID, `T+10` u16 glyph count, `T+12` u32 atlas image ID, `T+16` u16 ascent, `T+18` u16 descent, `T+20` raw u32, `T+24` name in 192 bytes (up to the first zero, with nonzero remnants kept outside the name), `T+216` one offset per code (zero means no glyph for this code), then a zeroed region, then `count` slots of 60 bytes ending the record. Each nonzero offset points to a slot containing u32 advance, u32 `8`, four float32 values (texel matrix `a, d, tx, ty`), two opposite corners `(x, y, u, v)` of a textured quad in em units and a zero u32.

**Text (type37)**. Fixed 120-byte prefix followed by text. `T+8` ID, `T+12` bounds, `T+28` u16 font, `T+30` u16 height in twips, `T+32` color `R, G, B, A`, `T+36` u32, `T+40` u16, `T+42` u16 (40 in all records observed), `T+44` repeated height, `T+46` raw u16 (unknown meaning, possibly alignment), `T+48` u16, `T+50` variable name up to the first zero (remnants follow), `T+120` initial text up to a zero or the record end (`0`, `Mph`, `00000000` and others), padded to 4. Observed records range from 124 to 152 bytes.

**Image (type20)**. Records of 40 or 44 bytes with width at `T+12` and height at `T+16`. `VmfMovie` retains the rest. Sizes match the corresponding `fla_%04u.2db` files in the cases examined (needle 128 x 32, atlas 512 x 256 or 512 x 512).

## Declared interpretations

- The glyph table is indexed by code starting at 32 (no code stored). The gauge `Digital` font has 95 entries. In the 155-entry font, entry 96 (code 128, `€` in Windows-1252) is the only nonzero entry after the first 95. The digits and letters in the checked image are correct.
- The em is 1 024 units. With ascent 1 025, descent 224, height 480 and a margin of 40 twips on each side, this exactly reproduces the `-40..625` frame height of `/:Speed_*` text.
- `0x41`/`0x43` are clamped and `0x42`/`0x43` have no smoothing, as in SWF.

## Rejections

Non-PC profile, record outside the movie, nonfinite bounds or values, fill list outside the record or with gaps, unobserved fill type, group tag or glyph layout, group without a fill, triangles or points outside the record or beyond limits (shapes, fills, triangles, glyphs), glyph slots that do not end the record, glyph outside its slots, misplaced record end, text shorter than 120 bytes or not a multiple of 4, image size other than 40 or 44.

## Validation

`vmf_shapes_definitions` uses a synthetic movie (images, solid and image shapes with fill `0xFFFF`, font with 26 glyphs, missing glyphs, polyline, second fill list, text), checks fields on readback and includes one rejection per unobserved variant.

Read-only corpus (`tdur_inspect_hud --corpus`, all 20 PC movies in `FrontEnd/HiRes`, 02/12/2026). **20 movies decoded, no rejections**. Totals were 2 930 shapes, 4 231 triangle groups, 11 127 triangles, 423 polylines and 391 additional fill lists (separate check). Fill counts were `0` 1 227, `0x10` 8, `0x12` 11, `0x40` 109 and `0x41` 3 249 (including 1 178 images with ID `0xFFFF`). There were 49 fonts, 5 512 glyphs, 4 846 text records and 1 928 images. Early decoder versions rejected all 20 movies (sparse glyph table, text longer than 124 bytes, tags 3 and 9). Each rejection prompted another reading of the bytes before extending the grammar.
