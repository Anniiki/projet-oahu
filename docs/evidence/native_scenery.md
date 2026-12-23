# Scene geometry and material records

## Verified relationships

- CommonWorld, Library.3DD, 3DG and 2DM contain 698 nodes, 1,467 entries
  and 690 drawable instances when taking the first choice per node.
  Across 2,592 PRIM records, the first UV starts after the position
  array and any normals and colors present. Support for `SF_GLIS` is
  limited to a BONE child of size 0x50 at the end of the 0x120 block.
  Other unrecognized layouts still fail.
- All eight observed MTP targets from LAY+0x3c point to data at +0x10.
  The same distinction applies to UVA from MTP+0x24. Synthetic tests
  check addresses and length, including rejection cases.

## Scope of the rendering checks

The scenery images used the software renderer. An earlier sampler cache
check also opened a hardware device for its second request. See the
[separate description of the cache checks](native_sun.md) for what each
path now requests. Counts from a local game copy apply to that data set.
