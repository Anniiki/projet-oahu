# Native client WASAPI output (new code)

## Role

`tdur_wasapi_output` provides audio output for the native x64 client. The game plays sound through DirectSound from its protected area. None of that implementation is reused. A `WasapiOutput` opens the default render endpoint (console role) in event-driven shared mode. When possible, the render thread registers with MMCSS (“Pro Audio”). Each period it calls an `AudioRenderCallback` to fill the buffer.

- The stream uses the audio engine's format if it is 32-bit float. Otherwise the engine converts a stereo float stream (`AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM`).
- Low latency (default) uses `IAudioClient3` with the shortest shared period the endpoint offers. The fallback uses `IAudioClient` with the default period (`--audio-standard-period` in the client).
- The first buffer is filled before `Start`. The `start()` call returns only once the stream starts or an error occurs (`No audio render endpoint` if there is no device).
- Measurements cover period, buffer size, reported stream latency (`GetStreamLatency`), wake intervals, callback time, empty buffer on wake (starvation) and queue after each write (samples written minus `IAudioClock` position).

## Latency measurement

The client publishes rpm and torque under a sequence lock at each physics step (90 Hz). The callback reads them at the start of each block and measures the following.

- **Age** of the value when read (publication → block carrying it).
- **Buffer queue** of samples still in the endpoint buffer when the block is requested.
- **Command → device clock** = age + (samples written before the block - `IAudioClock` position just before the call). This is the wait for the first sample in the block, including the audio engine pipeline. Hardware beyond the reported clock position (converter, speakers) is unmeasured. `GetStreamLatency` reports 0 on this machine.

Measurements on 02/12/2026 on the test machine (RX 6950 XT, default endpoint at 48 kHz stereo float), `tdur_drive_world --autodrive --seconds 20 --audio-gain 0.3` in a window with sound playing. **All measurements below come from the final build** (with hardening). The first results column covers one run. The queue measured by the clock varies between stream starts (see series below).

| Measurement | Minimum period (default) | `--audio-standard-period --vsync` |
| --- | --- | --- |
| Interface, MMCSS | `IAudioClient3`, yes | `IAudioClient`, yes |
| Period / buffer | 128 / 280 samples (2.67 / 5.83 ms) | 480 / 1 056 (10 / 22 ms) |
| Wakes, interval p50 / p99 / max | 9 998, 2.07 / 2.14 / 9.96 ms | 2 003, 9.86 / 10.66 / 11.36 ms |
| Empty buffer on wake | 0 | 0 |
| Callback time p50 / p99 / max | 4.5 / 8.3 / 548 µs | 9.9 / 22 / 492 µs |
| Queue after write (clock) p50 | 12.6 ms | 22.0 ms |
| Command age p50 / p99 / max | 1.34 / 4.04 / 4.17 ms | 4.77 / 10.28 / 12.50 ms |
| Command → buffer (age + queue) p50 / p99 | 4.51 / 7.21 ms | 16.7 / 22.2 ms |
| **Command → clock** p50 / p99 / max | **11.2 / 13.4 / 14.1 ms** | **16.7 / 22.2 / 22.8 ms** |
| Values consumed / physics steps | 1 795 / 1 799 | 1 577 / 1 799 |
| Clipped samples, render errors, nonfinite samples | 0, 0, 0 | 0, 0, 0 |

The minimum-period series on the final build used four stream starts (20 s, 20 s with `--virtual-pad`, 15 s, 15 s). Command → clock p50 was **11.2, 14.2, 14.2 and 7.1 ms**, p99 was 13.4, 16.3, 16.3 and 9.2 ms, with a maximum of 17.3 ms. Queue after write p50 was 12.6, 15.5, 15.5 and 8.4 ms. Command age ranged from 1.34 to 1.38 ms at p50 and 4.01 to 4.05 ms at p99. No empty buffers, render errors, clipping or nonfinite samples. Age, period and buffer stay stable across runs. Only the queue reported by the device clock varies (cause unmeasured). The standard period shows the same variation. An earlier run on a previous build (before fixes) gave 40.3 ms at p50 (clock queue of 42.8 ms), compared with 16.7 ms here.

All runs kept up with the physics steps (1 799 of 1 799 expected in 20 s, 1 349 of 1 349 in 15 s). A few values are never read. When two steps publish before the next block, the second value replaces the first. Just one pump iteration per run catches up 5 or 6 steps at once. The others carry at most one. Test `wasapi_output_device` (silence, 90 Hz producer) on the same machine and final build gives a period of 128, buffer of 280, queue after write of 8.3 ms at p50, age of 1.57 ms at p50 and command → clock of 6.8 ms at p50, with no empty buffers.

## Evidence

Test `wasapi_output_device` (`tests/wasapi_output_test.cpp`) plays **silence** for about 1.5 s on the default endpoint while another thread publishes a value at 90 Hz. It checks the format, that the period fits the buffer, callback coverage for every sample written, duration written, that the device position never leads the write position and that the render thread receives values. It prints the measurements. Exit code 77 (CTest skips the test) if no endpoint is present.

## Limits

No hot switching between devices. Removing a device stops the thread on error and the client continues without sound. No exclusive mode. Measurements apply to the machine and device used that day.
