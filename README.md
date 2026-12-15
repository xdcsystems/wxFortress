# wxFortress

[![Build wxFortress](https://github.com/xdcsystems/wxFortress/actions/workflows/build.yml/badge.svg)](https://github.com/xdcsystems/wxFortress/actions/workflows/build.yml)
![C++17](https://img.shields.io/badge/C%2B%2B-17-blue.svg)
![OpenGL](https://img.shields.io/badge/OpenGL-2.0%2B-green.svg)
![Platforms](https://img.shields.io/badge/platform-Windows%20%7C%20Linux-lightgrey.svg)

A lightweight, cross-platform Arkanoid-style desktop game built with **C++17**, **OpenGL 2.0+**, **wxWidgets**, **OpenAL Soft**, and **FFmpeg**. Specifically engineered and tested to run smoothly on low-power and legacy hardware (verified on Core 2 Duo + ATI Mobility Radeon HD 3470 at steady 60 Hz VBlank pacing with `~0.67 ms` median CPU/GPU frame work, `< 0.5 ms` level transitions, `~20--22 ms` end-to-end impact-to-audio latency, and hardware DXVA2 video decoding).

---

## Screenshots

| RED 3x3 Chain Blast & Risky Protocol (`LimiterOff`) | Multiball Plasma Slipstreams & Level 4 Cascade |
| :---: | :---: |
| ![RESONANCE x8 chain blast, LimiterOff hazard capsule, and plasma wake](docs/screenshots/01_plasma_peak_chain.png) | ![Three simultaneous plasma orbs with straight wakes and falling protocol capsule](docs/screenshots/02_multiball_protocols.png) |

| High-Speed Plasma Jet & Safe Protocol (`Mag-Lock`) | Level 5 Citadel & Resting Debye Plasma Sheath |
| :---: | :---: |
| ![Level 3 hollow frame with 505 px/s plasma wake and emerald Mag-Lock capsule](docs/screenshots/03_high_speed_maglock.png) | ![Level 5 Citadel with twin ceiling channels and resting plasma sheath](docs/screenshots/04_citadel_plasma_sheath.png) |

---

## Key Features & Architecture

- **Analytical Swept-Circle Physics (`src/Shapes/BallPhysics.hpp`)**: Continuous collision detection (CCD) for walls, bricks, and paddle edges -- eliminates tunneling at high ball speeds, resolves exact corner/seam bounces, and runs deterministically on the UI loop without async data races.
- **Physical Plasma Orb & High-Contrast Protocol Visuals (`src/Shapes/PlasmaPhysics.hpp`, `src/Shapes/ParticleGenerator.*`, `resources/images/ProtocolCapsule.png`)**: Oriented-quad OpenGL 2.1 plasma rendering (zero extra FBOs or shaders, zero per-tick allocations) with a shimmering Debye sheath at rest that strips thinner into a straight velocity-coupled slipstream at speed, paired with a 4-cell protocol capsule atlas visually distinguishing safe (`Split`, `Mag-Lock`) from risky (`Overheat Pierce`, `Limiter x2`) pickups.
- **Low-Latency Audio & Async Music Decode (`src/Sounds/SfxQueue.hpp`, `src/Sounds/MusicDecodeSlots.hpp`, `resources/config/alsoft.ini`)**: Allocation-free SFX ring buffer drained before `DwmFlush()` (`~0.02 ms` dispatch), `2 x 10 ms` OpenAL Soft WASAPI shared-mode periods (`~20--22 ms` measured impact-to-ear latency), background OGG decoding (`< 0.5 ms` level load), and high-priority breach voice retention across fast restarts.
- **Hardware-Accelerated Video Playback (`src/Video/`, `src/Renderer/VideoRenderer.*`)**: Plays the intro sequence (`wxFortress.vid`) using FFmpeg with **DXVA2** on Windows and **VAAPI/VDPAU** on Linux, rendering YUV420P/NV12 frames via OpenGL fragment shaders. Includes automatic DPB Level 4.1 validation for legacy ATI/AMD UVD/UVD+ GPUs with clean software fallback.
- **Self-Contained Vendored Dependencies**: All third-party libraries are pinned as Git submodules or vendored archives in `external/` for reproducible, offline-safe builds that do not break on upstream API deprecations.
- **Living BioCore AI Curator (`external/BioCore/`, `src/Shapes/BioCuratorBridge.*`)**: Enabled by default (`-DWXFORTRESS_ENABLE_BIOCORE=ON`). A 24-neuron / 72-segment / 216--384-synapse biophysical network with scale-invariant 200 ms spike readout and wall-time Flow DDA, persisted across sessions in `.bion` v15 (`curator_brain.bion`), drives adaptive flow-state ball speed, Curator protocol bias, and watchdog protection (`--no-biocore`, `--biocore-brain <path>`).
- **Curator Voice Telemetry (`src/Sounds/CuratorVoice.hpp`, `resources/sounds/curator_*.ogg`)**: 10 Russian voice cues with priority / cooldown scheduling and automatic music ducking.
- **Tactical Robot Autopilot (`src/Shapes/RobotTactics.hpp`)**: Deterministic, allocation-free trajectory prediction and tactical targeting (toggled via `A` or `--robot`).
- **Bio-AI Level Architect (`src/Shapes/LevelArchitect.hpp`)**: Procedural fortress generation from Stage 2 onward, driven by a compact `LevelGenome` read out of the Curator brain, with guaranteed playability repair (see **Bio-AI Level Architect** under [Controls](#controls)).
- **Automated GoogleTest Verification**: `ut_BallPhysics` (193 headless game-logic tests: physics, frame pacing, audio/SFX queue, async music decode slots, AI protocols, plasma physics, robot tactics, input policy, classic levels, level architect, version), `ut_Fortress` (12 wxWidgets/OpenGL/GLEW & resource-pack integration tests), `ut_BioCore` (80 active headless BioCore tests: 78 functional/biophysical tests run by `run_tests` plus 2 `Perf.*` timing benchmarks in the separate `run_perf` target; 2 further opt-in 60-minute soak tests) and `ut_BioCoreCurator` (16 headless Curator bridge tests, including a 50,000-step scale-invariance fuzzer), plus the CMake version checks (`tests/test_version_cmake.cmake`), are wired into the CMake build and the functional suites run automatically (`run_tests` target).

### Vendored Dependencies

| Component | Location | Role |
| --- | --- | --- |
| **wxWidgets 3.2.2** | `external/wxWidgets` | Cross-platform windowing, events, `wxGLCanvas` |
| **GLEW** | `external/glew-cmake` | OpenGL extension loading (`wglSwapIntervalEXT`, shaders) |
| **GLM 0.9.9.9** | `external/glm` | Vector & matrix math |
| **OpenAL Soft** | `external/openal-soft` | 3D/stereo audio playback & mixing |
| **FFmpeg 4.x** | `external/ffmpeg` | H.264/AAC demuxing & hardware/software decoding |
| **GoogleTest / GoogleMock** | `external/googletest` | Automated unit & integration test suites |
| **BioCore** (in-tree) | `external/BioCore` | Multi-compartment biophysical AI core (static library `wxfortress_biocore`, no wx/GL/FFmpeg dependencies) |

---

## Controls

| Input | Action |
| --- | --- |
| `Mouse` / `Left` / `Right` | Move paddle (manipulator control handle) |
| `LAUNCH` button / `Space` | Launch ball / Pause (stasis) & Resume / Release Mag-Lock |
| Left mouse button (inside the chamber) | Launch ball / Resume from pause / Release Mag-Lock (never pauses during play) |
| `A` (or `--robot`) | Toggle the AI training manipulator (robot autopilot) |
| `R` | Skip intro video |
| `M` | Mute / unmute background music |
| `F1` | Show help overlay |
| `Esc` | Close help overlay / Exit game |

**Chamber handle lock.** During active play the mouse cursor (the manipulator handle) is hidden.
On Windows it is hidden reliably (via `WM_SETCURSOR` / `::SetCursor(nullptr)`) and confined to a
1 px, DPI-scaled horizontal rail along the paddle's vertical center, inset by half the paddle width
on each side, so there are no dead zones at the walls and fast movement never slips onto the
control panel. Entering the lock snaps the cursor to the current paddle center. The handle is
released automatically on pause (`Space` / `LAUNCH`), help (`F1`), between rounds, on the stage
report, in robot mode, and when the window loses focus or is minimized (`Alt+Tab`): the cursor is
unclipped and shown again at its current rail position, without overriding another window's cursor
on `Alt+Tab`. Losing focus during active play also pauses the game, so no life is lost. If play
starts while the cursor is outside the chamber (e.g. after clicking `LAUNCH`), the lock engages once
the cursor moves back into the chamber. On Linux the cursor is hidden only (no pointer grab).

**Bio-AI Level Architect.** From Stage 2 on, each fortress is generated procedurally from a
compact level genome read out of the living BioCore Curator brain (`curator_brain.bion`), so the
fortresses co-evolve with the player across sessions. Every generated map is repaired until it is
guaranteed playable (24..85 bricks, a per-level EHP budget, RED / YELLOW / PURPLE quotas and an
open path to the ceiling); losing a life preserves surviving bricks on the same fortress until Game Over. Stage 1 keeps the classic
handcrafted levels. Command-line switches: `--bio-levels` (generated fortresses on every stage),
`--classic-levels` (handcrafted levels only); the last one given wins. Without BioCore
(`--no-biocore`, `-DWXFORTRESS_ENABLE_BIOCORE=OFF`) or while the Curator watchdog is in Cooldown /
Disabled, the classic levels are always used.

### Command-Line Options

| Option | Effect |
| --- | --- |
| `--version`, `-v` | Print the build version (`wxFortress <version>`) and exit |
| `--robot` | Start with the tactical robot autopilot enabled |
| `--no-biocore` | Disable the BioCore AI Curator (classic levels and non-BioCore behavior) |
| `--biocore-brain <path>` | Custom path of the persistent `.bion` Curator brain file |
| `--bio-levels` | Bio-AI generated fortresses on every stage (including Stage 1) |
| `--classic-levels` | Handcrafted classic fortresses on every stage |

The last of `--bio-levels` / `--classic-levels` given wins.

---

## Prerequisites & Build

Clone the repository with all submodules:

```bash
git clone --recursive https://github.com/xdcsystems/wxFortress.git
cd wxFortress
```

> If `external/googletest` was not initialized during clone, CMake automatically runs `git submodule update --init -- external/googletest` during configuration.

### Windows (WinLibs i686 / MinGW32 + Ninja -- Recommended & CI-Verified)

1. Install [WinLibs i686 (GCC 16.2.0 UCRT + CMake + Ninja)](https://github.com/brechtsanders/winlibs_mingw/releases) and add `mingw32\bin` to `PATH`.
2. Configure and build (builds `wxFortress.exe`, copies runtime DLLs/resources to `.bin/`, and runs the default GoogleTest checks of `ut_BallPhysics`, `ut_Fortress`, `ut_BioCore` and `ut_BioCoreCurator` plus the CMake version checks automatically):

```powershell
cmake -S . -B ..\wxFortress-build -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  "-DCMAKE_POLICY_VERSION_MINIMUM=3.5"
cmake --build ..\wxFortress-build -j
```

3. Run the game:

```powershell
cd ..\wxFortress-build\.bin
.\wxFortress.exe
```

> BioCore is enabled by default (`-DWXFORTRESS_ENABLE_BIOCORE=ON`); pass `-DWXFORTRESS_ENABLE_BIOCORE=OFF` to build without it. When rebuilding over a stale `CMakeCache.txt` (e.g. from an older release), use `.\build-all.bat clean` (or delete the build directory) to start from a fresh configuration.

> Pre-built Windows x86 bundles (`wxFortress-win32`) are also published as build artifacts on every run of [GitHub Actions](https://github.com/xdcsystems/wxFortress/actions/workflows/build.yml).

### Windows (One-Command Script: `build-all.bat`)

`build-all.bat` auto-detects **Ninja + MinGW/GCC** (or falls back to **Visual Studio Win32**) without hardcoded paths, configures an out-of-source build in `..\wxFortress-build`, builds the project, and runs all GoogleTest suites:

```powershell
.\build-all.bat            # Release build + tests (incremental)
.\build-all.bat run        # Build + tests + launch wxFortress.exe
.\build-all.bat clean      # Clean rebuild from scratch
.\build-all.bat Debug vs   # Force Visual Studio Win32 Debug build
```

### Linux (Ubuntu / Debian -- Vendored Submodules)

1. Install OS-level build tools and headers required to build vendored `wxWidgets`, `openal-soft`, and `FFmpeg 4.3`:

```bash
sudo apt-get update
sudo apt-get install -y --no-install-recommends \
  build-essential cmake ninja-build pkg-config nasm yasm \
  libgtk-3-dev libgl-dev libglu1-mesa-dev libx11-dev libxext-dev libxi-dev libxrandr-dev libxxf86vm-dev \
  libasound2-dev libpulse-dev libva-dev libvdpau-dev libdrm-dev \
  libgnutls28-dev libaom-dev libass-dev libfreetype-dev libmp3lame-dev \
  libopus-dev libfontconfig-dev libvorbis-dev libvpx-dev libx264-dev libx265-dev libfribidi-dev
```

2. Extract and build vendored FFmpeg 4.3 into `external/ffmpeg/linux/.build` (one-time step):

```bash
mkdir -p /tmp/ffmpeg_src external/ffmpeg/linux/.build
tar -xzf external/ffmpeg/linux/ffmpeg_4.3.tar.gz -C /tmp/ffmpeg_src
REPO_ROOT="$PWD"
FFMPEG_SRC=$(find /tmp/ffmpeg_src -maxdepth 2 -name configure -printf '%h\n' | head -n 1)
(cd "$FFMPEG_SRC" && ./configure --prefix="$REPO_ROOT/external/ffmpeg/linux/.build" \
  --disable-doc --disable-programs --disable-shared --enable-static \
  --enable-pic --enable-gpl --enable-vaapi --enable-libdrm \
  --enable-libx264 --enable-libopus --enable-libvorbis && make -j"$(nproc)" && make install)
```

3. Configure, build, and run tests:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5
cmake --build build -j
```

### Versioning

The version shown in the window title, by `wxFortress --version` (or `-v`), in the Windows file properties and in the
Debian package is regenerated on **every build** (no reconfigure needed after `git pull`, a new commit or a new tag):

| Source | Example |
|---|---|
| Release tag `v1.5.0` | `1.5.0` |
| Prerelease tag `v1.5.0-rc.1` | `1.5.0-rc.1` (Debian `1.5.0~rc.1`) |
| 8 commits after `v1.4.0` | `1.4.0+8 (95eecd6)` (Debian `1.4.0+git8.95eecd6`) |
| Modified tracked files | `... (95eecd6-dirty)` / `1.5.0 (dirty)` |
| Shallow clone without tags | `1.5.0-dev (95eecd6)` (base from the `VERSION` file) |
| Source tarball (no `.git`) | `1.5.0` (from the `VERSION` file) |

- `-DWXFORTRESS_VERSION_OVERRIDE=1.5.0` (or `v1.5.0-rc.1`) bypasses Git entirely.
- `-DWXFORTRESS_VERSION_DIRTY_CHECK=OFF` drops the dirty marker.
- `VERSION` always holds the latest released `MAJOR.MINOR.PATCH`: bump it in the release commit that gets tagged `vX.Y.Z`.

---

## Automated Testing

Every default build (`cmake --build <build-dir> -j`) executes the `run_tests` target automatically:

- **`ut_BallPhysics`** (193 GoogleTest cases, headless): swept-circle physics (diagonal & face reflections, paddle edge & side-graze handling, simultaneous corner hits, brick seam hits, anti-tunneling at 1200 px/s, NaN safety, bounded paddle acceleration, a 100,000-tick endurance simulation), hardware audio, allocation-free SFX queue (including a 50,000-step saturation fuzzer), async music decode slot state machine, frame pacing, intro skip, resonance, brick mechanics, skill shot, AI protocols, plasma physics, stage director, Curator voice scheduling, robot tactics, input policy (chamber handle lock and cursor rail), the classic Stage 1 curve, the Bio-AI level architect, and the compiled-in `Version::*` values.
- **`ut_Fortress`** (12 GoogleTest/GoogleMock cases): `wxApp` lifecycle, resource archive loading (`wxFortress.dat`) and packed PNG asset validation, `wxFrame`/`wxGLCanvas` creation, GLEW/OpenGL initialization, `SpriteRenderer`, `Brick`, and `Ball` creation. (In headless CI environments without a GL 2.0+ GPU, `run_tests` automatically filters to the non-shader integration subset.)
- **`ut_BioCore`** (80 active GoogleTest cases, headless: 78 functional/biophysical cases in `run_tests` plus 2 timing benchmarks in `run_perf` -- `Perf.Benchmark_64N_224S_752Syn` and `Perf.Curator_24N_72S_216Syn_200msTick`; and 2 opt-in `DISABLED_LongStability_60Min_*` soak tests): BioCore numerical core (GHK / Bernoulli / Rush-Larsen oracles, the portable SSE2 exp/expm1 used on 32-bit x86 checked to <= 2 ULP), Hines tree solvers, Scharfetter-Gummel molar ion transport (conservation and Boltzmann steady state), Crank-Nicolson convergence, the 120 Hz Bresenham pacer, synaptic release with delay, scale-invariant 200 ms readout windows, one regression test per audited defect (D01-D14), the Stage 0 scenarios G0-G5, 10 s stability of a 4-compartment neuron and a 16-neuron E/I circuit, closed-system conservation with spikes and synapses, the `.bion` v14 / v15 codec (exact round trip and every error code), all 11 cleaned cell blueprints, bit-exact determinism and an active-network benchmark (64 neurons / 224 segments / 752 synapses). The benchmark depends on the machine's speed, so it is not part of the default build: run it with `cmake --build <build-dir> --target run_perf` (regression ceiling 250 ms on 64-bit and 1000 ms on 32-bit x86 Release builds, overridable with `BIOCORE_PERF_CEILING_MS`, 0 = report only; CI runs it on both platforms). BioCore can also be built standalone without wxWidgets: `cmake -S external/BioCore -B <dir>`.
- **`ut_BioCoreCurator`** (16 GoogleTest cases, headless, `tests/ut_BioCoreCurator.cpp`): `BioCuratorBridge` lifecycle, worker tick pacing, watchdog hysteresis / cooldown, wall-time Flow DDA rebound under `Scaled (25 ms)`, a 50,000-step scale-invariance fuzzer, `.bion` persistence and `LevelGenome` readout.
- **Version checks** (`cmake -P tests/test_version_cmake.cmake`, also part of `run_tests`): every versioning scenario above (tags, prereleases, dirty trees, shallow clones, tarballs, overrides, invalid input, `.rc` 16-bit clamping) plus end-to-end runs of `cmake/GenerateVersion.cmake`; `ut_BallPhysics` checks the compiled-in `Version::*` values.

You can also invoke tests via CTest:

```bash
ctest --test-dir <build-dir> --output-on-failure
```

---

## Audio & Music Credits

- **Victory Screen Music (`resources/sounds/music_victory.ogg`)**: Seamless 73 s loop adapted from [*I Can't Stop*](https://archive.org/details/punch-deck-icant-stop) by **Punch Deck**, licensed under [CC-BY 4.0](https://creativecommons.org/licenses/by/4.0/).
- **F1 Laboratory Ambience (`resources/sounds/music_lab_help.ogg`)**: 36 s seamless laboratory soundscape built from CC0 recordings ([C-V Assembly Line Manufacturing](https://freesound.org/people/C-V/packs/29686/), [SSE Library Ambience](https://archive.org/details/SSE_Library_AMBIENCE), [SSE Library Sci-Fi](https://archive.org/details/SSE_Library_SCIFI), [Red Library Communications](https://archive.org/details/Red_Library_Communications)).
- **Curator Voice Telemetry (`resources/sounds/curator_*.ogg`)**: 10 short Russian voice clips (robot on / off, escalation, plasma peak, vector cut, protocol risk, breach and three stage verdicts), played with priority / cooldown scheduling and automatic music ducking.

---

## BioCore Attribution

The biophysical core in `external/BioCore/` adapts the architecture, channel / receptor
equations and calibrated neuron blueprints of **Vitaly A. Feshin's MindCopy** project
([mindcopy.ru](http://mindcopy.ru),
[BioNeuronCore](https://github.com/vitaf/BioNeuronCore),
[BioNeuronStudio](https://github.com/vitaf/BioNeuronStudio)), used with the author's consent.
The selected code was re-implemented, translated and bug-fixed for wxFortress.
The upstream repositories are proprietary Source-Available (ALL RIGHTS RESERVED): free for
non-commercial, research and educational use; commercial use requires a separate agreement
with the author.

**License scope of the adapted library:** the adapted library itself (`external/BioCore/`,
the `wxfortress_biocore` static library) and every build that links `wxfortress_biocore`
(including `wxFortress`, `ut_Fortress`, `ut_BioCore` and `ut_BioCoreCurator` when they link it)
inherit the MindCopy terms: they may be used for non-commercial, research and educational
purposes only. Any commercial use of
`external/BioCore/` or of such builds requires a separate agreement with Vitaly A. Feshin.
The permissive license of the rest of wxFortress does not extend to `external/BioCore/`.
See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
