# Sector boundaries

## Sector seams

This note describes the sector page loader. The driving sample does not use
it yet.

Four isolated `Area-1-1` banks omit the `MORA` block in the 3DG file.
The reader also accepts the exact sequence `GEOA`, `VBA.`, `IBA.`,
`REAL`. Reference and size checks still apply. The 2,857 measured grids
have 257 x 257 points at 3 m spacing. Seven matrices have a nonzero
linear deviation below 1e-15. Three have a nonzero translation, at most
0.161134 m rounded up. The sector page loader aligns ground and mesh to the grid
when linear deviations stay within 1e-15 and translations within 0.17 m
per axis. The reader retains the original values.

Before stitching, 3,050 edge comparisons exceeded 1 mm. Of those, 282
exceeded 50 cm with one endpoint above zero. The maximum difference
was 101.071831 m at (36096, 46470). At each shared point the
loader takes the highest source value, including where three sectors meet.
Neighbor lookup is independent of arrival order. The edge cache holds
up to 288 entries. The simplification stride is capped at 128 cells
to retain edge midpoints. This preserves the high side but can create
a steep slope over the last three meters on the low side. It does
not reconstruct bridge or building collisions.
