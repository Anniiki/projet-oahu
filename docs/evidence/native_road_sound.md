# Synthetic road sound

The [vehicle mixer](vehicle_sound_mixer.md) can add tyre noise, wind,
impacts and a passing vehicle to the engine voices. These sounds are
generated from controls. They use no sample index from a shared bank.
An index in a car bank is local to that bank.

## Inputs and output

- The caller supplies speed, tyre scrub and wind levels. The mixer
  smooths changes and retains filter state between audio blocks.
- A change in the event number starts a decaying impact at the supplied
  level. Sending the same event again does not restart the impact.
- Traffic has a level, a pitch clamped to 35 to 420 Hz and a pan control.
  The mixer does not choose which vehicle to follow.
- The room control blends in a delay of about 43 ms, with 37 percent
  feedback. In stereo the delayed signal crosses to the other channel.
  This is a mixing choice. It does not model a specific road or tunnel.

The [driving sample](native_driving_client.md) leaves these controls at
their defaults. Its engine audio is unchanged. To find an example that
supplies them, see `road_mix` in
[the mixer checks](../../tests/vehicle_sound_mixer_test.cpp).

## What the checks cover

The synthetic inputs exercise silence, tyre and wind levels, left and
right energy, the first echo, repeated events and invalid input. A
one-second stereo example supplies the same 90 control updates grouped
at 30, 144 and 1,000 frames per second. It compares all 48,000 sample
pairs across the three runs. This checks the sample stream in memory.
It says nothing about listening quality or output through a sound card.
