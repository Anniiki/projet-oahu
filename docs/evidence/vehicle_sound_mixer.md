# Engine sound player (new policy)

## What comes from the game and what this project defines

`tdur_vehicle_sound_mixer` plays a car's configuration ([vehicle_sound.md](vehicle_sound.md)). The **volume and pitch** of each instance match the original routine `0x007D2E20` (`mix_sample_instance_7d2e20`) exactly, including the decision to play or stop. Everything below is **new policy** for this project because the game's voice code (`0x00613640`, `0x00613660`, DirectSound buffers, 3D positioning) lies in the protected area and has not been read.

- Volume is a linear amplitude gain. Pitch is a playback speed ratio (wave sample rate times pitch).
- A looping instance starts at `(instance * length) / count`, the position `0x007D2CD0` requests on first play.
- Resampling uses linear interpolation. Gain and speed vary linearly over each rendered block to avoid jumps between blocks. A stopped voice fades out over one block and restarts from the beginning.
- No 3D positioning. A mono source feeds the first two output channels equally. All other channels stay silent. There is no distance cutoff without a listener position and no reverb (`nReverbInternal` is ignored).
- The sum is multiplied by `master_gain` and clipped to [-1, 1]. Clipping is counted.
- Safety limit of 64 source samples per output sample. Nonfinite input parameters are rejected.
- **Modern rejection of nonfinite values**. XMBF document floats are read as stored. `0x007D2E20` can return a NaN volume or pitch (NaN curve point, `+inf` followed by `+inf`, NaN or infinite `fBaseVolume`). NaN fails its comparisons, so the instance gets a play request as in the game, whose voice code in the protected area has not been read. Here, if a sounding voice (looping instance played by `0x007D2E20` or active trigger) has nonfinite volume, pitch or gain (`volume * master_gain`), the block is rejected before any voice changes. The rendered buffer is silent and voices resume on the next valid block. A stopped voice or idle trigger does not cause rejection.
- As a final safeguard, if overflow between finite values (gain ramp, `inf - inf` sum) leaves a NaN, it is written as silence and counted (`non_finite_samples`). Infinite values are clipped. No nonfinite samples leave the player.
- A sound plays only if its wave is in the car bank (`Bank` other than 1, shared bank unloaded) and the host supplies every parameter its links read. No parameter is invented for either loops or triggers (status `parameter_not_supplied`). The client supplies rpm (index 0) and torque (index 3). For the TT this selects exactly the eight engine sounds.
- A trigger (`bIsTrigger`) plays only on host request, once, without looping. Volume and pitch come from `0x007D2E20` including links (all using supplied parameters). If its pitch drops below 0.001, the threshold `0x007D2E20` applies to other sounds, it fades out over one block like a stopped voice (zero or negative speed would freeze or reverse the wave). `StartEngine`, the only trigger played for the TT, has no links.

## Evidence

Test `vehicle_sound_mixer_policy` (`tests/vehicle_sound_mixer_test.cpp`) uses synthetic sine waves. It measures pitch by zero crossings (441 Hz at 1 000 rpm, 882 Hz at 2 000 with pitch curve `rpm / 1 000`) and covers steady gain of 0.5, fade-in from silence, mono on two channels, stop decided by `0x007D2E20` followed by silence and restart, states (shared bank, missing parameter, trigger, missing wave or instance), single trigger playback, instance offsets (two instances half a loop apart cancel), silence beyond the second channel, counted clipping, rejection (partial buffer, nonfinite parameter, sample rate, parameter outside the block) and determinism. Nonfinite cases include NaN `y` on the pitch curve (`0x007D2E20` returns NaN pitch and play), `+inf` then `+inf` on the volume curve, `fBaseVolume` set to NaN then infinity, and gain overflow (`3e38 * 4`). Each block is rejected and silent. No voice starts. A stopped instance with NaN pitch is accepted. After rejection no voice has advanced, including the first, and playback resumes on the next valid block. Trigger tests cover a link to a missing parameter (no playback), pitch following its link (882 Hz at 2 000 rpm), fade-out below 0.001 and a NaN curve ignored while idle but rejected on playback. With gain ramp overflow (from `3e38` to `-3e38` on a wave with exact zeros), all output samples are finite and within [-1, 1], NaNs are counted and infinities clipped.

With a read-only copy of the data, `tdur_inspect_vehicle_sound --bank TT_Cpe_QS_audio.bnk --sweep-wav <new.wav>` renders an 11 s scripted sweep (idle at 900 rpm, rise to 6 600 at full load of 320 N m, descent under engine braking at -38.4 N m) and prints active voices every 0.5 s. Measurements on 02/12/2026 follow.

- Of the TT's 38 sounds, 8 loop (`Engine*`), 1 is a trigger (`StartEngine`) and 29 use the unloaded shared bank.
- At idle (900 rpm, zero torque), `EngineLoad_0` (gain 0.4397) and `EngineUnLoad_0` (0.2661) play the same `audi_idle` wave. At full load, `EngineLoad_0` gives way to `EngineLoad_1` between 1 375 and 2 325 rpm, followed by `EngineLoad_2` (2 800 to 3 275) and `EngineLoad_3` (4 700). Under engine braking only `EngineUnLoad_3`, `_2` and `_1` play on the way down. At most 3 simultaneous voices, 10 starts, 8 stops, peak 0.743, no clipping.
- **Independent check**. A Python curve evaluator (separate XMB decoder, single-precision NumPy floats) finds the same active voices at all 22 points. For all 33 voices, gains and speeds agree within 2.7e-7 and 4.6e-7 respectively (seven printed digits).

## Limits

The sound differs from the game's output. Interpolation, linear gain and the absence of 3D positioning, reverb, Doppler effect and filtering are choices made for this project. Only car engine sounds play. Transmission, turbo, tires and aerodynamics remain silent. No one compared the results by ear with the game during this work.
