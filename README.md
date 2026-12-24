# Projet Oʻahu

[Français](README.fr.md)

An independent reconstruction of **Test Drive Unlimited PC MC 1.66 A** in
modern C++ for Windows x64, based on the original executable's behavior.
OpenTDU is a secondary reference. Its engine is neither imported nor linked.

## For players

Try the controller preview with your own unmodified PC copy of Test Drive Unlimited 1.66 A. The launcher prepares a separate copy for the mod. You can keep playing the original game with your regular saves. The reconstructed game is still in development.

On the [Releases page](https://github.com/Anniiki/projet-oahu/releases), download the launcher archive (ZIP). Skip the source code downloads. Extract all files outside the game folder. Open `ProjetOahu.exe` and choose **Prepare the game**. To go back, close the preview and start your original game as usual. Developers can use [Downloads](docs/downloads.md).

See the [Player Guide](docs/players/PLAYER-GUIDE.md) to remove the preview and keep your progress, the
[FAQ](docs/players/FAQ.md) and the [release notes](docs/players/RELEASE-NOTES.md).

The [scenery example](docs/evidence/native_sun.md) shows how the separate
native renderer handles sunlight, mist and ground shadows. The
[road sound example](docs/evidence/native_road_sound.md) uses the mixer
on its own. The separate driving sample still plays engine sounds only.

## About the reconstruction
This repository contains reconstructed code, tests and documented findings.
Players must provide their own local game installation. The download includes no game executable, original game archives, saves or product keys.

The project drew the Xbox and PlayStation button icons. Their tables use texture names, dimensions and hashes read from the game. The icons contain no pixels from the game.

## Goals

- Reconstruct the whole game for Windows x64, starting with offline playability.
- Render the reconstructed client directly with **native D3D12** (with Vulkan
  planned as an alternative backend), and build a direct D3D9-on-D3D12 device
  path for the mod to replace D3D9On12.
- Decouple physics and game timing from rendering framerate, improve automatic
  transmission behavior, and measure frame times during driving and streaming.
- Reproduce full Xbox 360 controller coverage on PC through SDL3, including
  Xbox/PlayStation identification, prompts, map navigation and hot plugging.
- Support windowed, borderless and exclusive fullscreen modes, background
  operation, variable refresh rate and display-aware frame limits.
- Ship a Windows launcher and mod preview for offline play with your own
  PC 1.66 A copy.

The [roadmap](docs/roadmap.md) summarizes the goals and upcoming work. The [documentation index](docs/README.md) points to each subsystem.

## Verified progress

Bank, texture, model, scene and material readers access local game data in
read-only mode. Native D3D12 viewers display original resources and explicitly
selected assemblies, with pixel, depth and resize tests. All 4,470 distinct shaders found in one game installation were translated and compiled. Separate graphics tests checked selected examples, including pixel alignment. We have not verified the full set in the running game.
World streaming, complete materials, gameplay and their transitions still need integration.

Fixed-step simulation, driving, configuration, input and UI modules are
reconstructed and tested separately. These component results do not
establish a complete, playable game.

The Win32 mod wraps the legacy PC executable through a D3D9On12 bridge for
comfort fixes (borderless display, focus and cursor handling, crash diagnostics
and the Shell-free profile deletion fix). We are testing a different rendering path for the mod. Its effect on frame pacing during driving still needs to be measured. The [native x64 renderer](docs/native_renderer_plan.md) belongs to the reconstructed client.

## Repository layout

| Path | Contents |
| --- | --- |
| `include/tdur/`, `src/` | Assets, game, physics, input and UI |
| `src/render/d3d12/`, `src/render/d3d9sm2/` | Native D3D12 backend/viewers and D3D9 SM2-to-HLSL shader translator |
| `tests/` | C++ scenarios and synthetic fixtures |
| `mod/` | Win32 mod bridge, comfort fixes, crash diagnostics and isolated launcher |
| `docs/evidence/` | Established behavior, provenance and limitations |
| `tools/` | Local DXIL shader cache tool (`sm2_cache`), minidump summary and release packaging. |

## Build and test for developers

Building requires CMake 3.25+, Visual Studio Build Tools 2022 with C++ and the
Windows SDK, and Python 3 for test scenarios. Run this example from the
repository root. The `x64-offline` preset uses `build/presets/x64-offline/`
and skips the SDL3 download and standalone graphics tests.

```powershell
cmake --list-presets
cmake --preset x64-offline
if ($LASTEXITCODE -ne 0) { throw 'Configuration failed' }

cmake --build --preset x64-offline --target fixed_step_test
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }

ctest --preset x64-offline -R '^fixed_step_simulation_calendar$'
if ($LASTEXITCODE -ne 0) { throw 'Test failed' }
```

C++23 is the minimum. Our MSVC targets use `/std:c++latest /W4 /WX`.
Set `TDUR_BUILD_SDL_GAMEPADS=OFF` to omit the SDL gamepad transport, or
`TDUR_BUILD_D3D12_DEVICE_TESTS=OFF` to disable standalone graphics tests.
See [dependencies](docs/dependencies.md) for versions and notices.
Scenarios requiring local game data need explicit paths and are not provided
by a plain repository clone. Legacy instrumentation needs a separate Win32 build.
[Building and testing](docs/building.md) describes the CMake presets, targeted
builds and the separate configuration of the Win32 mod.

## Downloads and roadmap

Use the [player instructions above](#for-players) for the launcher archive. The [roadmap](docs/roadmap.md) describes the work planned for the reconstructed game.

## Contributing and evidence

Read [CONTRIBUTING.md](CONTRIBUTING.md). For each reconstruction, record
the source executable, addresses, bounds and unresolved dependencies.
Matching bytes show that code is present. They do not prove that it ran or that a feature is complete.
Protection, activation and reference game data remain unchanged.

Technical evidence notes are published in English as their translations are
validated. When contributing a translation, preserve source identifiers,
addresses and validation commands.
The public history is an audited selection of the local project. Commercial
captures are excluded.

## License

Project code is released under the [MIT License](LICENSE), copyright
Anniiki and the contributors to Projet Oʻahu. Third-party code retains its
own notices, including [Microsoft Detours](mod/src/vendor/detours/LICENSE.md).
This repository does not include the game executable or its original archives.
