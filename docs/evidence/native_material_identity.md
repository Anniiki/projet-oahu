# From materials to shaders

The offline matcher takes a material report supplied by the caller.
A matching observation does not select a shader for rendering.

## Identification

After the MBNK lookup described in [the 2DM layout](material_2dm_layout.md),
the client keeps the eight MAT key bytes in file order, the twelve bytes
at MAT+0x20 and, for type 2, the candidate family key at PAR+0x18.
Type 1 retains the layer count and a null family. The first texture is
the one the client resolved and may be absent. An unresolved MAT never
inherits a key from another material.

In the 2DM members examined on PC MC 1.66 A, all sixteen words from
MAT+0x40 through +0x7F were zero for 45 materials in `TT_Cpe_QS`,
14 in sector 8-8-0-1 and 902 in CommonWorld. The thirteen road materials
in that sector share one family. The local cache contains 1,163 vertex
shaders and 3,307 pixel shaders. These data alone cannot select a pair.

## Matching local observations

Matching requires the material report, a JSON list of observations and
a local shader cache. Each observation repeats `mat`, `par_family`,
`state_20`, `layers` and `first_texture` and adds `vs` and `ps`, the
SHA-256 hashes of the SM2 bytecode actually bound. Hex strings use
lowercase. Buffer indices are client-specific and do not serve as keys.
The check covers the target in the metadata file, length, header and
presence of the hash in the DXIL container. It does not validate the
signature. Exact duplicates count once. Missing observations or competing
variants leave `observed` null. A single match records an observation.
Matching loads no shaders and infers no constants, vertex declaration
or pass order.
