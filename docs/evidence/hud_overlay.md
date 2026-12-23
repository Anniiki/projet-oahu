# D3D12 2D HUD overlay

## Role

`HudOverlay` (`include/tdur/render/d3d12/hud_overlay.hpp`, `src/render/d3d12/hud_overlay.cpp`, target `tdur_d3d12_hud_overlay` in `tests/render`) uses D3D12 directly to draw 2D triangles in pixel coordinates after the 3D scene, either solid or textured with RGBA8 images decoded from interface banks. This is new platform code, separate from the game's routines.

`MeshViewer` gains an optional hook, `set_overlay(MeshOverlay*)`. After scene draws it calls `record` in the same command list with the same RGBA8 target and the D32 depth view still bound. Without an overlay nothing changes (the reference image was verified unchanged, see [native_hud_client.md](native_hud_client.md)).

## Pipeline

- Each 48-byte vertex contains a pixel position (origin at top left, `y` down), UV, color multiplier and offset.
- Color uses `saturate(texel x multiplier + offset)`, a white texel without a texture and `(1, 1, 1, red)` for a `luminance_alpha` draw (fonts). Straight alpha blending (`SRC_ALPHA`, `INV_SRC_ALPHA`), no depth test or face culling.
- Four static samplers (linear or point, clamp or repeat) are selected per draw. `SampleLevel` uses level 0 (images without mipmaps).
- Vertices are copied at recording time into a three-segment upload ring (one per `NativeDevice` frame in flight) without allocation in the render path. Textures are uploaded synchronously once.
- Limits are 131 072 vertices, 16 384 draws and 64 textures up to 4 096 per side. A draw outside its vertices, vertex count indivisible by three, missing texture or nonfinite vertex is rejected before recording anything.

## Tests

`d3d12_hud_overlay_hardware` and `d3d12_hud_overlay_warp` cover a blue scene, red rectangle at alpha 0.5 (expected blend `128, 0, 127`), point-sampled 2x2 texture (white, transparent showing the scene, green, red), color offset, font coverage taken from red (green leaves the scene intact, red gives the vertex color), rejections and an image identical to the scene alone after overlay removal. No validation errors.
