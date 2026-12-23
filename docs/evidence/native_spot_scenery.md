# Building exteriors and sector pages

The scenery check uses a separate rendering path from the driving sample.
It can draw a building in place of its collision marker. The collision
shape remains in the contact field. The marker is hidden only after
triangles have been added for that placement. Ambiguous names, incomplete
pairs and loading errors can leave the marker visible. Interiors and door
animations are outside this path.

## Data and rendering choices

- The scene reader can add independent instances as roots after a partial
  hierarchy. This is an explicit choice for exterior scenes. The normal
  hierarchy rules still apply to other callers.
- In exterior mode the material reader accepts additional track references
  and checks the parameter link of an unkeyed material without making it
  available by key. Following those links does not play an animation.
- Texture candidates come from the common bank, the sector and the building,
  in that order. The last matching key wins. Buildings on one page can
  share an uploaded texture. Missing texture coordinates are not invented.
  Treating the low 24 bits of vertex colour as RGB is a rendering choice.
- Where two detail levels are available, the renderer uses complementary
  screen samples. Different silhouettes do not interpolate. Coverage is a
  property of this renderer, not a reconstruction of the original shaders.

## Scope of the checks

The default CTest entry `d3d12_scenery_warp` uses synthetic data and a
software adapter. The optional local bank mode is separate. The default
entry cannot establish coverage of the island or behaviour in the game.
The [traffic note](native_traffic.md) distinguishes the two projections.
