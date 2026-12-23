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

## Detail selection and shadows

The exterior reader starts at entry zero. For placed objects, the detailed
model uses entry one when there are at least three entries and zero
otherwise. The last entry is useful only if it has fewer vertices.
The loader can simplify a model above 340 vertices or when the detailed
model would take a page over 375,000 vertices or 1,350,000 indices.
The banana tree (`V_BAN`) keeps its detailed trunk when it fits within
500,000 vertices and 1,800,000 indices for the page. A second version
can still be added if there is room. Without common textures the loader
skips exterior scenes and paired models.

For the scenery texture `v_arbu2.2db`, fully transparent pixels borrow
the average colour of adjacent opaque pixels before filtering. The
alpha channel and the source file stay unchanged. This reduces dark
edges without adding missing leaves. A synthetic three-pixel strip
checks that the colour reaches the first neighbour only.

Each pair shares the placement origin. The shader uses the projected
depth of that origin for both masks. The synthetic check compares equal
silhouettes pixel by pixel, including panels at 145 and 105 metres with
a common anchor at 125 metres. Different outlines and alpha cutouts can
still leave gaps. See [ground shadows](native_sun.md) for the limits of
the sector map.

The optional local --spots check expects all 70 banks in the reference
set and at least 1,397 draws, including 1,380 textured draws. Counts
for other editions may differ. The image checks use WARP. The older
sampler cache check also opened a hardware device.
