# Static scene of a VMF movie

## Role

`tdur_vmf_static_scene` (`include/tdur/ui/vmf_static_scene.hpp`, `src/ui/vmf_static_scene.cpp`) converts selected frames of a PC movie into 2D triangles ready to draw. It connects decoded movie data (placements from [vmf_display_data.md](vmf_display_data.md), shapes, fonts and text from [vmf_shapes.md](vmf_shapes.md)) to D3D12 HUD rendering ([hud_overlay.md](hud_overlay.md)).

This is explicitly **client policy**. It implements neither the original frame player ([vmf_frame_player.md](vmf_frame_player.md)) nor its renderer. No scripts run. The host supplies frames, rotations, text and substitutions (for the HUD, see [hud_gauges.md](hud_gauges.md)).

## What comes from the game and what the client chooses

Behavior from the game

- Placement and removal follow each frame's event order as decoded by `VmfDisplayData`. Flag 1 modifies the object at a depth (a supplied character replaces the old one, omitted matrix, color and name are preserved). Without the flag a new object is placed. Removal clears the depth.
- Parent and child matrices and colors are composed by reconstructed routine `442E80` ([vmf_transform.md](vmf_transform.md)). Rotation (property 10) uses the already ported calculations of `442D40` ([vmf_properties.md](vmf_properties.md)).
- Drawing follows increasing depth, recursively within sprites.
- Instance names in a path such as `/HUD/compteur_ext/aiguille` refer to names set by flag `20`.

Client choices (declared policies)

- A frame is rebuilt by replaying the events from frames 0 through N without script jumps. Child sprites stay at frame 0 unless the host requests a frame by label or index.
- Paths are compared without regard to case (`/hud` and `/HUD` coexist in the binary). An unnamed depth uses `#n`.
- Color uses multipliers `/256` and offsets `/255`. A solid color is computed on the CPU and clamped to `[0, 1]`. A texture receives a multiplier and offset.
- Image fill UVs use the inverse fill matrix divided by the image size (type20). `0x41`/`0x43` are clamped and `0x42`/`0x43` have no smoothing, as in SWF. Image fill `0xFFFF` is skipped and counted.
- Text uses a font with glyphs in ASCII order starting at 32, scale `height / 1024`, pen at `x_min + 40`, baseline at `y_min + 40 + ascent x scale` and left alignment. Field `raw_flags` is not interpreted. The value comes from the host or defaults to the stored text.
- Polylines (group `9`) use one quad per segment, centered at the stored width, without joins or caps.
- The font atlas is an opaque DXT1 image (white glyphs on black). The renderer takes coverage from the red channel and uses the text color (`luminance_alpha`). Without this, every glyph was a black box in the checked image. The game's texture stage setting has not been read.
- Masks (flag `40`) are not applied. The mask layer is counted and left undrawn.
- When a subtree is requested, traversal skips branches outside it that neither contain it nor lead to it.
- For objects drawn by the host, a textured quad covers the instance's screen bounds in place of its contents.

## Rejections

A missing label, frame index outside the sprite, change to an empty depth, placement without a character, missing character or sprite, undecoded shape, text or font, singular fill matrix or nesting beyond 64 levels causes evaluation to fail with a message and no partial scene. Linear replay of every sprite in both HUD movies found no change to an empty depth or new placement at an occupied depth (separate check on 02/12/2026, 298 sprites in `GAUGES.vmf`, 274 in `hud.vmf`).

## Tests

`vmf_static_scene_frames` uses a synthetic movie to check paths and `#n`, frame by label, removal, modification by flag 1, composed positions, image UVs, root alpha, solid color through a color transform, text glyph and UVs, rotation by 90 degrees preserving norms, substitution, host quad and its UVs, hidden paths, subtree, counted mask and rejections.
