# CoreUnpin

A small `dinput8.dll` mod for Elden Ring, for Windows and for Linux through Proton/Wine.

- **Affinity fix.** The game creates job worker threads named `EzWorkPool_HIGHEST_*`. On CPUs with 4 cores and 8 threads, three workers of one pool are pinned to logical CPU 0, where they can wait behind the main thread while other CPUs are idle. The mod lets those three run on any CPU.
- **FPS counter.** Drawn with Dear ImGui inside the game's own D3D12 frame: FPS and frame time over the last second, plus the worst frame of the last 10 seconds.
- **Sharpening (optional, off by default).** RCAS, the sharpening pass of AMD FSR 1, applied to the finished frame. It does not raise FPS, it costs some GPU time, and it also sharpens the HUD. This is not FSR upscaling or frame generation.
- **FPS limit (optional, 60 by default).** Raises the game's built-in 60 FPS limit to 75, 90, 120, 144, 165 or 240. It only helps where the PC can already hold 60. Use borderless window: in exclusive fullscreen the game forces the monitor to 60 Hz. The effect of more than 60 FPS on physics and animation has not been checked.

It does not change graphics settings, thread priorities or game files. It changes the affinity of three threads and hooks DXGI methods. Raising the FPS limit replaces one number in the game's code in memory; at 60 the original number is in place.

> **Offline only.** Never use it with Easy Anti-Cheat running or while online.

## Supported

| | |
|---|---|
| Game | 2.7.2.0 only. On any other version the whole mod stays inactive. |
| Affinity fix | CPUs with 8 logical processors and the known worker layout. Otherwise the counter shows `FIX N/A` and no thread is touched. |
| FPS counter and menu | Any CPU |
| FPS limit | Game 2.7.2.0. Shows `N/A` if the code is not as expected or another mod changed it. |
| Sharpening | 8-bit and 10-bit back buffers. Shows `N/A` with floating-point HDR. |

## Status

| | |
|---|---|
| Windows, stand-in program (`fake_game`) | Tested |
| Windows, real game | Affinity fix, counter, menu, sharpening and FPS limit work (2026-12-23). No long session yet, and physics above 60 FPS were not examined. |
| Linux, Proton/Wine | Not tested yet. Only checked against the Wine and DXVK source code. |
| Performance gain | Not proven. No controlled A/B comparison has been completed. |

## Install

1. Download the zip from [Releases](https://github.com/gwennocas/CoreUnpin/releases) and copy `dinput8.dll` next to `eldenring.exe`.
2. **Linux only:** tell Wine to load it. In Steam, set the launch options to:

   ```
   WINEDLLOVERRIDES="dinput8=n,b" %command%
   ```

   Outside Steam, set the same variable before the command that starts the game.
3. Start `eldenring.exe` offline, without Easy Anti-Cheat.

To uninstall, close the game and delete `dinput8.dll`, `core_unpin.ini` and `core_unpin.log`.

## Keys

| Key | Action |
|---|---|
| Ctrl+F11 | Open or close the menu |
| Ctrl+F9 | Turn the affinity fix on or off |
| Ctrl+F10 | Show or hide the counter |
| Ctrl+F6 | Next FPS limit: 60, 75, 90, 120, 144, 165, 240, then back to 60 |
| Ctrl+F7 / Ctrl+F8 | Less / more sharpening, in steps of 10% |

The menu shows the current state and these keys. It does not use the mouse, because that would also turn the game camera. The counter, FPS limit and sharpening settings are saved in `core_unpin.ini`; the affinity fix always starts on.

## Status text

Shown next to the counter:

| Text | Meaning |
|---|---|
| `FIX ...` | Waiting for the game to create its workers (up to 2 minutes) |
| `FIX ON` / `FIX OFF` | Applied / original masks restored |
| `FIX N/A` | Unknown CPU or worker layout, nothing was changed |
| `FIX ERROR` | Something else changed the masks, or Windows refused the change. See the log. |

The log is `core_unpin.log`, next to the DLL.

## Build and test

Requires CMake 3.20+, Git and an internet connection: the first configure downloads [Dear ImGui](https://github.com/ocornut/imgui) v1.93.1.

Windows (Visual Studio 2022):

```
cmake -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release -j3
```

Linux (mingw-w64, with Wine for the tests; this path has not been tried yet):

```
cmake -B build -DCMAKE_TOOLCHAIN_FILE=mingw-w64.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build
WINEDLLOVERRIDES="dinput8=n,b" ctest --test-dir build -j3
```

The mod is written to `build/dist/dinput8.dll`. The tests use a stand-in program with the same thread names and masks as the game, never the game itself.

## Contributing

Technical details, the evidence behind the fix and the open work are in [AGENTS.md](AGENTS.md).

## License

Copyright 2026 gwennocas. Licensed under the [Apache License 2.0](LICENSE). This covers the CoreUnpin code only, not Elden Ring or the third-party code below.

## Third-party code

Dear ImGui and RCAS from AMD FidelityFX Super Resolution 1, both under the MIT License, and the Iosevka font under the SIL Open Font License 1.1. Ship [THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt) with any distributed binary.
