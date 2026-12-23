# AGENTS.md

Everything an agent needs to continue CoreUnpin without the original conversation. Read [README.md](README.md) first for what the user sees.

## Continue here

**State on 2026-12-23, v0.2.0.** Everything below is finished, tested with `fake_game`, and confirmed by the maintainer in the real game on Windows: affinity fix, FPS counter, keyboard menu, FSR 1 sharpening and FPS limit. The Iosevka font was only seen in `fake_game` captures. Nothing is half done.

**What is not known:** whether the affinity fix really reduces stutter, and whether anything works on Linux.

Before changing anything:

1. Read this file, then `git log --oneline` and the [releases](https://github.com/gwennocas/CoreUnpin/releases), in case this section is out of date.
2. Build and run the three tests ([commands](README.md#build-and-test)). They must pass before you start.
3. Ask the maintainer which step below to take, unless they already said. Do not start several at once.

Next steps, in order of value:

| # | Step | Needs | Done when |
|---|---|---|---|
| 1 | Prove or refute the affinity fix with the [A/B test](#the-ab-test-that-is-still-missing) | The maintainer playing the route, PresentMon | The result, good or bad, is in the README and in this file |
| 2 | Test on Linux: cross-compile, run `fake_game` under Wine, then the real game in Proton ([details](#linux-status)) | A Linux machine, or CI for the Wine part | The README status table says what was run and what happened |
| 3 | Check physics and animation above 60 FPS: falls, dodges, enemies, elevators | The maintainer playing at 90 and 165 | Findings are in the README |
| 4 | Measure the GPU cost of sharpening at 1440p | Real game, same spot, off and 100% | The cost in ms is in the README |
| 5 | Add one item from [Ideas not implemented](#ideas-not-implemented) | Step 1 finished, so that the effects are not mixed | It has its own switch, test and A/B result |

When you finish: update this section and the README status table, run the tests, commit, and publish only if the maintainer asks. The maintainer speaks Brazilian Portuguese: reply in it, but keep the repository in English. Prefer the smallest change that works.

## Goal and priorities

Reduce severe stutter in Elden Ring first, then improve P99 frame time, then average FPS. Do not lower visual quality and do not alter the simulation. Target platforms: Windows, and Linux through Proton/Wine. Everything in the repository is written in English.

## Hard rules

- Offline only. Never add online support, anti-cheat bypasses or detection evasion.
- Never modify the game's executable, assets or saves on disk, and never commit or distribute game files.
- Never report a performance gain that was not measured, or a test that was not run. Keep the README status table honest.
- The affinity fix must fail closed: if the build, CPU or worker layout is not exactly the known one, touch nothing.
- Never select workers by name alone. Never reuse thread IDs between runs.
- Do not remove or shorten the game's locks, waits or simulation updates.
- Do not close the user's game by force. Ask them to exit from the menu.
- Do not copy code from GPL projects such as OptiScaler: it would conflict with releasing this under Apache 2.0. Record the license of anything added in `THIRD_PARTY_LICENSES.txt`.
- No personal data, absolute local paths or logs from someone's machine in commits.

## Files

| File | Purpose |
|---|---|
| `core_unpin.cpp` | The whole mod: DLL proxy, affinity fix, overlay, DXGI hooks, control thread |
| `iosevka.h` | Iosevka Fixed Medium, printable ASCII only. To use another character in the overlay, rebuild it from the official TTF with `fontTools.subset`. |
| `rcas.h` | HLSL of the RCAS sharpening pass, reduced from AMD FSR 1 |
| `fake_game.cpp` | Stand-in for the game and the automated tests |
| `CMakeLists.txt` | Builds `dist/dinput8.dll` (release), `test/dinput8.dll` (built with `TESTING`) and `fake_game` |
| `mingw-w64.cmake` | Toolchain file for cross-compiling on Linux. Never tried yet. |
| `LICENSE` | Apache License 2.0, for the CoreUnpin code. Must ship with every binary. |
| `THIRD_PARTY_LICENSES.txt` | Notices of Dear ImGui, RCAS and Iosevka. Must ship with every binary. |

## Facts about the game

Build 2.7.2.0. SHA-256 of `eldenring.exe`: `F9118FEA2CFD8FA3901E8060BFADB1552CB2471771DED8A5B662C4E298FFB328`. The mod identifies it in memory by PE `TimeDateStamp` `0x6aabf7e7` and `CheckSum` `0x52f834f`. The addresses below are RVAs (image base `0x140000000`) and are valid for this build only. The mod uses only the FPS limit address.

- The executable imports `DirectInput8Create` from `DINPUT8.dll` (and nothing else from it), `CreateDXGIFactory` and `CreateDXGIFactory1` from `dxgi.dll`, and D3D12 from `d3d12.dll`. This is why a `dinput8.dll` proxy with one export is enough.
- The game sometimes pins its whole process to CPU 0 for a moment at startup, to run `cpuid`. Wait until the process mask is back to `0xFF` before judging thread masks.

### The three HIGHEST pools

`E84CF0` creates three pools in sequence. Each has six threads, all named `EzWorkPool_HIGHEST_0` to `_5`, created in index order.

| Pool | Selector | Masks for threads 0-5 on a 4-core/8-thread CPU |
|---|---|---|
| `Fixed_Cluster0` | 7 | `01 03 05 09 01 01` |
| `Fixed_Cluster0_withoutCore0` **(target)** | 6 | `01 FF FF FF 01 01` |
| `Single_Cluster0_Core23` | 14 | `01 01 0D 01 01 01` |

The mod changes only threads 0, 4 and 5 of the target pool, from `0x01` to `0xFF`.

**Why they are pinned.** For selector 6 the game leaves the mask of threads 0, 4 and 5 empty. `E9B7A0` counts physical cores with `GetSystemCpuSetInformation` (highest efficiency class only). With 4 or fewer, `E83488` applies `or mask, 1` to every thread, so an empty mask becomes CPU 0. The same happens if the query fails or returns more than `0x400` bytes. The pin looks like a side effect, not a design choice.

**Consequences for other CPUs.** With more than 4 physical cores this `or` is not applied, so this exact problem should not exist there (inferred from the code, not tested). A 4-core/4-thread CPU should also take the same branch, but its masks were never observed, so the mod does not support it.

Threads 0, 4 and 5 have mask `0x01` in all three pools. Only the masks of threads 1-3 identify the pool, and only creation order links 0, 4 and 5 to it. That is why `FindWorkers` requires exactly 18 threads, strictly increasing creation times, index order 0-5 inside each block and three distinct layouts. Do not relax this without new evidence.

### The 60 FPS limit

At `E860AD` the game runs `mov dword ptr [rbx+1Ch], 3C888889h` (1/60 s), bytes `C7 43 1C 89 88 88 3C EB 6D 89 73 18`. The option swaps only the 4-byte number at `E860B0`. It checks the surrounding bytes first, and refuses if the number is not the one it last saw. EldenRingFpsUnlockAndMore and er-patcher change the same instruction; no code was copied from them.

In exclusive fullscreen the game also forces 60 Hz: at `19F0F17` it writes `3Ch` as the refresh rate on each resolution change. The mod does not touch this, so borderless window is required above 60.

## Evidence for the fix

From an ETW trace on a Ryzen 5 3350G (4 cores/8 threads), RX 6600, Windows 10, 1440p:

- In six slow frames, a worker of the target pool was preempted on CPU 0 and stayed ready but not running for 23.3 to 64.0 ms, while the main thread occupied CPU 0. Other logical CPUs were idle (3.1 to 5.25 on average).
- In all six, the main thread left CPU 0 because its quantum ended, not by waiting. It was polling a phase barrier through critical sections.
- In the four frames traced in detail, the worker finished, woke `FD4JobWorker:1`, and the main thread advanced 25 to 31 microseconds later.
- The main thread has priority 13 and the workers 12, so the workers lose CPU 0 to it.

| Claim | Confidence |
|---|---|
| The pinned mask prolongs those waits | High as a mechanism, but no controlled intervention yet |
| Freeing the threads reduces that kind of stutter | Medium-high, **not proven** |
| It raises average FPS | Low |

Not every stutter has this cause. A 118 ms spike in the same trace came from another program competing for the CPU.

### Measurements so far (not proof)

Church of Elleh to Gatefront, comparable part only (109 s each), one run per side, on different days:

| | Without fix | With fix |
|---|---:|---:|
| Frames over 50 ms | 7 | 0 |
| Frames over 33 ms | 78 | 27 |
| Worst frame | 83 ms | 49 ms |
| P99 | 36.8 ms | 31.2 ms |
| Average FPS | 47.7 | 45.1 |

Confounders: trace recording ran during the run without the fix, and the scene, time of day and weather were not controlled. The run with the fix used an external script that made the same change, not this DLL.

### The A/B test that is still missing

1. Same process, same route, no other patches, no trace recording except on both sides, no Discord.
2. Alternate with Ctrl+F9 in ABBA or BAAB order, at least four runs per side. Avoid fast travel, death, menus and loading, which cause their own spikes.
3. Compare frames over 50 ms per minute first, then worst frame, P99 and average FPS. Accept only if stutter falls in every pair, P99 does not get worse and FPS does not fall by more than 2%.
4. To prove causality, also record CSwitch and ReadyThread. Count time spent ready after preemption, not just from ReadyThread to CSwitch, which misses preempted threads.

## How the mod works

**Proxy.** `DllMain` only starts a thread. The system `dinput8.dll` is loaded on the first `DirectInput8Create` call, from `GetSystemDirectoryW`. Do not use a static export forwarder to `C:\Windows\System32`: it hardcodes the path and is fragile under Wine.

**Control thread** (named `CoreUnpin`; the tests find it by that name). Checks the build, hooks DXGI, registers the hotkeys, then polls every 250 ms. It looks for the pools for up to 120 s. Once applied, it checks the masks every second. If something else changed them, it undoes its own change and stops.

**DXGI hooks**, by method table index: factory `CreateSwapChain` 10 and `CreateSwapChainForHwnd` 15; swap chain `Present` 8 and `Present1` 22. `Present` can call `Present1` internally, so a thread-local depth counter avoids counting a frame twice.

**Queue.** D3D12 drawing must go to the queue the game presents with. The creation hook receives it and stores it on the swap chain with `SetPrivateDataInterface`.

**Frame order:** copy the back buffer, sharpen, then draw the ImGui text, then present. The text is drawn last so that it is not sharpened.

**Details that are easy to break:**

- Release the back buffer before `Present`. Holding a reference makes the game's `ResizeBuffers` fail.
- Do not wait for the GPU on the present thread, except when the queue, format or size changes. If all 8 slots are busy, the overlay skips that frame.
- Every glyph is baked on the first frame. A new glyph later would upload a texture and stall the game.
- RCAS needs 0-1 perceptual colour, so it is limited to 8-bit and 10-bit UNORM back buffers.
- Hotkeys use `RegisterHotKey`. If another program holds one, it does nothing and the log says which. The menu ignores the mouse because the game would also turn the camera.
- `GetThreadDescription` can return a positive success code (`0x10000000` was seen). Test with `SUCCEEDED`, never `== S_OK`.

**Files written at run time**, next to the DLL: `core_unpin.log` and `core_unpin.ini` (`Counter`, `Sharpness`, `FpsLimit`). The affinity fix always starts on, so a forgotten setting cannot spoil a comparison.

## Build, test, release

Commands are in [README.md](README.md#build-and-test). CMake downloads the pinned Dear ImGui commit. To use a local checkout, pass `-DFETCHCONTENT_SOURCE_DIR_IMGUI=<path>`.

The three tests can run in parallel and take about 13 s. They open an off-screen window and post hotkeys to the mod's thread, so they do not touch the real keyboard:

| Test | Checks |
|---|---|
| `normal` | Fix applied to exactly three threads, toggled off and on; counter, menu keys, saved settings, FPS limit, sharpening, back buffer format change |
| `unknown` | One wrong mask: no thread may change; the overlay still works; an FPS limit set by another mod is left alone |
| `plain` | No mod present: the stand-in itself is sound |

`fake_game` saves `*.bmp` frames in `build/run_*`. Look at them after any visual change. The tests expect a CPU with 8 logical processors to exercise the fix itself.

Before a release: all tests pass, `dist/dinput8.dll` stays inactive in another executable (the log says `Unsupported executable`), and the binary contains no local paths. Ship `dinput8.dll`, `README.md`, `LICENSE` and `THIRD_PARTY_LICENSES.txt`.

The tests do not replace the game. After installing, check the log for `Affinity fix ON` and `Overlay attached`, and ask the user to confirm the counter, animation, physics and sound.

## Linux status

Not tested. What was checked by reading source code (ValveSoftware/wine and DXVK, December 2026):

- Wine implements thread names, `GetThreadGroupAffinity` and `SetThreadAffinityMask`. The latter reaches the kernel through `sched_setaffinity`.
- Proton provides `d3dcompiler_47.dll`, which the overlay needs.
- DXVK's `dxgi.dll` creates swap chains through the same methods the mod hooks.
- `WINEDLLOVERRIDES="dinput8=n,b"` is required, or Wine loads its own `dinput8.dll`.

Open questions: whether the game creates the same thread layout under Proton, whether the hotkeys work in gamescope, and whether the fix helps at all with the Linux scheduler. First step: build with mingw-w64 and run the tests under Wine, then try the real game in Proton.

## Ideas not implemented

Add one at a time, each with its own switch and its own A/B test.

| Idea | Evidence | Risk |
|---|---|---|
| Free `EzWorkPool_LOW_Clus4` and `_Clus5` from CPU 0 (`0x01` to `0x0F`, like threads 0-3 of that pool) | Same `or mask, 1` cause. Waits of 29 and 32 ms behind the main thread in one trace. | They may compete with the other workers. No gain measured. |
| Preload executable pages that cause page faults in play | 5 of 8 slow frames in one trace coincided with page reads from a hard disk | Part of it may come from the tracing itself. No gain measured. |

Rejected:

- **FSR upscaling or frame generation inside this mod.** The game does not expose motion vectors or depth. Other mods already do this. Frame data suggested a CPU limit in the tested area, where upscaling adds little.
- **Freeing every pinned thread through the process affinity mask.** Too broad: it changes threads that no evidence points to.
- **A separate transparent window for the counter.** It worked on Windows but does not suit gamescope.
