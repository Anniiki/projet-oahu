# XMBF documents (sound configuration)

## Sources

The game describes each car's sound in `CarVSTConfig.xmb`, a member of the `.xmb` group of `Sound/Vehicules/<car>_audio.bnk`. The `Common.bnk` bank contains `CommonVSTConfig.xmb` and `Sound/Ambiance/Common.xmb` (5.7 MB) holds ambient sounds. These 126 documents (124 cars, shared sounds and ambience) start with the `XMBF` magic. The format was undocumented elsewhere in the repository. It was established here by reading the files in a read-only copy and cross-checked against the readable game code.

PC MC 1.66 A executable, 16 797 696 bytes, SHA-256 `3e371d4918ff2b05ce9cb291162fcefee6378305227cefff2d367c4e132a9a30` (project reference hash, the full file was not read again for this work and protected area 0x401000-0x6DCFFF was neither read nor hashed). The field names read by the game lie in `.rdata` from `0x00F2D528` (`nReverbInternal`) to `0x00F2D6AC` (`CommonVSTConfig.xmb`). Readable routine `0x007D33B0` passes them to node lookup `0x0045E9B0` (protected area, unread) and checks the resulting value's type code, 4 for `Int32`, 1 for `Boolean`, 10 for `Single`, 12 for strings and arrays.

## Established layout

Little-endian integers.

| Offset | Field |
| --- | --- |
| `+00` | `XMBF` |
| `+04` | Bytes `01 01 00 00` (all documents) |
| `+08` | Start of name table, always `0x1C` |
| `+0C` | Start of schema (aligned to 4) |
| `+10` | Start of data |
| `+14` | Opaque word, 42 in every `CarVSTConfig.xmb` and 0 in the ambience document |
| `+18` | Root type (word index in the schema) |

**Name table**. Strings end in zero. A name is an offset from `+08`.

**Schema**. A sequence of type records `{u16 info, u16 half_size, u32 name}`, each followed by `(info & 0x7FFF) >> 4` members `{u32 name, u32 type}`. A type is identified by its record position in 32-bit words from the start of the schema. Bit 31 of a member type marks an array. The kind is `info & 0xF`, with 0 for structure, 1 for `Boolean`, 4 for `Int32`, 6 for `Byte`, 10 for `Single` and 12 for `String`. Element size is `2 * half_size + (info >> 15)` (bit 15 marks an odd size). For `String` the element is a character (1 byte).

**Data**. Instances are packed without alignment. An array member takes 8 bytes `{u32 count, u32 offset}` and a string takes 4 bytes `{u32 offset}`. Both offsets are relative to the start of the data. A structure is the sequence of its members. The root instance starts at the beginning of the data.

Checks on the 126 documents show that the size of each of the 506 structures equals the sum of its members under this rule. The primitives are `Int32` (4), `Single` (4), `Boolean` (1), `Byte` (1, ambience only) and `String`. All decoded values fit within the document. Root types are `CCarConfigExport` (124), `CCommonConfigExport` (1) and `ASTExport` (1).

The `CarVSTConfig.xmb` schema is identical across all 124 cars.

| Type | Members |
| --- | --- |
| `CCarConfigExport` | `SampleFiles` String[], `nCarID` Int32, `SamplesConfig` SampleCInfo[], `nReverbInternal` Int32 |
| `PhysicsLinks` | `Physic` Int32[], `Audio` Int32, `CurveSet` Single[] |
| `SampleCInfo` (82 bytes) | `Bank`, `SampleID`, `nWaveIndex` Int32, `Links` PhysicsLinks[], `fBaseVolume` Single, `PanelID` Int32, `bIsTrigger`, `nMustBeLooped` Boolean, `InstancePosition` C3DPosition[], `fClipNear`, `fClipFar`, `fRefractionFactor`, `fTrackingClipNear`, `fTrackingClipFar`, `fTrackingRefractionFactor` Single, `TrackingClippingFactors`, `PlaybackStateVolume` Single[], `sSampleName` String |
| `C3DPosition` | `fX`, `fY`, `fZ` Single |

## Reader contract (`tdur_xmb_document`)

`XmbDocument::parse()` copies the bytes and validates the header, the entire schema (names in the table, known kinds, sizes, type references at record starts, consistent structures) and every value reachable from the root (arrays and strings within the document, string termination, depth and element budget). `XmbNode` provides fields by name, elements by index and typed values. Reading as another type is rejected (`type_mismatch`). Versions other than `01 01 00 00`, unknown kinds and inconsistencies are rejected. These checks and limits describe the new reader. The game's tolerance is unknown.

## Evidence

Test `xmb_document_reader` (`tests/xmb_document_test.cpp`) uses synthetic documents built by `tests/fixtures/xmb_fixture.hpp` (invented names and values). Cases cover odd sizes, arrays of numbers, structures, strings and bytes, a nested structure, an empty array and access errors. Rejections cover invalid headers, section order and roots, arrays or strings outside the document, unterminated strings, unknown kinds, invalid primitive sizes, inconsistent structures, invalid member types, structures without members, primitives with members, endless nesting, budget limits and names outside the table. `--official-root <Euro/Bnk>` reads all banked XMBF documents and standalone `.xmb` files in read-only mode.

## Limits

The meaning of word `+14` is unknown. Only observed kinds are read. The game's DOM reader (`0x0045E9B0`, `0x0045F440`, `0x0045F500`) lies in the protected area and has not been reconstructed. This module reads the file independently of that code.
