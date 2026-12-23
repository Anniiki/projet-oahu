# WAVE members in sound banks (Microsoft ADPCM)

## Where the sounds are stored

The game copy (PC MC 1.66 A) stores sounds under `Euro/Bnk/Sound`. These include KNAB banks ([bank_archive.md](bank_archive.md)) for cars (`Vehicules/<car>_audio.bnk`, 124 cars, plus `Common.bnk`) and voices (`Voices/<language>/`), one `Physics/Samples.bnk` and standalone files (`Musics/*.wav`, `Cinematics/*_adpcm.wav`, `Radio/`, `Ambiance/Common.xmb`). Within a bank, a sound is a member of the `.wav` extension group, a complete RIFF WAVE file without any extra wrapper.

A read-only survey of the 196 banks in `Sound` (1 564 members) found 1 439 `.wav` members and 125 `.xmb` documents ([xmb_document.md](xmb_document.md)). **All 1 439 WAVE files share the same format**. They use tag 2 (Microsoft ADPCM), mono, 44 100 Hz, 1 024-byte blocks, 4 bits per sample, 2 036 samples per block and the same seven coefficient pairs from the public format (256/0, 512/-256, 0/0, 192/64, 240/0, 460/-208, 392/-232). Chunks found include `fmt` and `data` (1 439), `fact` (984), `_PMX` (215, XMP metadata), `SyLp` (207), `LIST` (193), `smpl` (77), `cue` (63), `wsmp` (51), `DISP` (41), `bext` (15), `ID3x` (7), `scot` and `acid` (3).

The reader accepts and reports the following measured cases.

- 1 438 members end with a partial block (only one consists of whole blocks). No final block is shorter than its 7-byte header.
- `fact` exceeds the decodable count by one sample in 418 members (equal in 565, absent in 455, lower by 321 in just one).
- 217 members have an odd-sized final chunk without the last padding byte (the RIFF size ends immediately after the data).

## Reader contract (`tdur_wave_adpcm`)

`Wave::parse()` validates the entire structure before decoding. It checks `RIFF`/`WAVE`, RIFF size equal to the resource size, chunks within bounds, exactly one `fmt` before exactly one `data`, at most one `fact` and one `smpl`. It accepts 16-bit PCM and Microsoft ADPCM, mono or stereo, and rejects other formats (`unsupported_format`). ADPCM requires an extension, a table of 1 to 256 coefficient pairs, 4 bits, a block of at least 7 bytes per channel and a sample count per block equal to `2 + (block - 7 c) * 2 / c`.

The sample count comes from `fact` if it does not exceed the decodable count. An excess of **one** sample (the 418 members) is accepted and the decodable count is used. Any larger excess is rejected. Without `fact` the reader decodes everything available. These tolerances are reader choices based on the survey. No such game rule has been established. The reader exposes `smpl` (loops as stored) without applying it.

Decoding follows the public Microsoft ADPCM algorithm. Each channel header contains a predictor index, a delta and two history samples (output oldest first). Signed nibbles follow, high first, alternating between channels. Prediction uses `(s1 * c1 + s2 * c2) >> 8` (arithmetic shift, rounded down). Each sample is clipped to 16 bits. The public table adjusts the delta, which stays at or above 16. The reader uses 64-bit arithmetic and caps the delta at 2^31 - 1 as a safeguard against hostile streams. Game data never reaches that limit. **The game's decoder has not been read** (sound driver in the protected area or Windows codec). The division variant (shift or truncation) has not been checked against it. The difference is at most one quantization step.

`encode_pcm16_wave()` writes a 16-bit PCM WAVE from floats for measurements in this project (test files). This is separate from the game format.

## Evidence

Test `wave_adpcm_decoding` (`tests/wave_adpcm_test.cpp`) uses no game data. Four handmade blocks have expected samples calculated by hand in the source, covering arithmetic shift versus truncation, clipping, stereo and a negative delta. Complete WAVE files cover a partial block, a smaller or equal `fact`, excess by one and by two, missing `fact`, missing padding byte, `smpl` and stereo PCM. Rejection cases cover magic, RIFF size, truncation, duplicate or missing chunks, `fmt` after `data`, inconsistent ADPCM, predictor without a coefficient, short final block and limits. PCM writer output is read back.

With `--official-root <Euro/Bnk>`, the same test scans all banks in `Sound` in read-only mode and decodes each `.wav` member.

Two independent implementations, a separate Python decoder and `tdur_inspect_vehicle_sound`, produce the same FNV-1a 64 hashes for decoded samples of the eight sounds in `TT_Cpe_QS_audio.bnk` (see [vehicle_sound.md](vehicle_sound.md)).

## Limits

This study does not cover music or cinematic streaming, voice banks or `Physics/Samples.bnk`. The `smpl`, `SyLp` and `wsmp` loops are not interpreted. The files establish the format. The game code that reads them has not been reconstructed.
