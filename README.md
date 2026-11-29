# God of War II — PC Static Recompilation (work in progress)

A native PC port of *God of War II* (PlayStation 2) built with
[ps2recomp](https://github.com/ran-j/ps2recomp). The game's MIPS R5900 code
is statically translated to C++ and compiled for x86-64, then run on the
ps2recomp runtime with a PC-focused host layer (SDL3 controllers, keyboard,
FSR 1 upscaling).

> ## ⚠️ Work in progress: early release with [known issues](#known-issues)
>
> The recompiled game boots from your own ISO, starts a New Game and plays the
> first level with correct graphics. With the GPU renderer, combat mostly runs
> at 30 frames a second on a fast PC (60 in lighter scenes). Audio cuts out
> and cutscenes don't play yet.
> Detailed log: [docs/ROADMAP.md](docs/ROADMAP.md).

## Download and play

1. Get `GoW2Recomp-v<version>.zip` from
   [Releases](https://github.com/Arboff/GoW2-Recomp/releases) and extract it
   to a short folder, such as `C:\GoW2Recomp` (long paths can break the build).
2. Install the free [Visual Studio 2022 Build
   Tools](https://aka.ms/vs/17/release/vs_BuildTools.exe) with **Desktop
   development with C++** (keep *C++ CMake tools for Windows* ticked), and
   [Git](https://git-scm.com/download/win).
3. Run **`GoW2Launcher.exe`** and choose your God of War II disc image (PAL,
   SCES-54206); the launcher checks it straight away. Press **Install**. The first time downloads about 1.2 GB of
   libraries and builds the game on your PC (15-40 minutes, about 4 GB of disk
   space).
4. Press **Play**. Settings (resolution, frame rate, frame generation,
   upscaling, controls) are on the launcher's Settings page. Installing also
   puts a **God of War II** shortcut on your desktop that starts the game
   directly with those settings (switch it off on the Home page).

No ready-made game program is offered: it would contain the game's own code, so
your PC builds it from your disc. The launcher isn't code-signed, so Windows may
warn the first time; its source is [`launcher/`](launcher/GoW2Launcher.cs).

You also need a 64-bit Windows 10/11 PC and, for the GPU renderer, a graphics
card with Vulkan support. Only the test machine below has been tried.

## Known issues

- **Audio cuts out** (and isn't reliable yet).
- **Cutscenes don't play.**
- **144 frames a second is too blurry:** with frame generation most pictures are
  generated at that rate. 60 with frame generation, or frame generation off,
  looks better.

Also: combat runs at about 30 frames a second rather than 60, and only the first
level has been tested.

## What works so far

- **BYOI installer** (`gow2-setup`): reads the dual-layer DVD9 ISO, verifies
  the boot executable by SHA-256, and extracts only the ~3 MB of boot files.
  Game archives are streamed from your ISO at runtime.
- **Static recompilation** of the PAL release (SCES-54206) into a native
  x86-64 executable.
- **Gameplay**: menus, starting a New Game and the first level:
  Kratos, enemies, combat, the HUD and tutorial render correctly.
- **Input**: DualSense / DualShock 4 / DualShock 3 / Xbox controllers
  through SDL3 (rumble, lightbar), plus a rebindable keyboard.
- **Presentation**: 4:3 / stretch / integer scaling, FSR 1 (EASU + RCAS),
  borderless fullscreen.
- **Launcher**: checks your disc and the build tools, installs from your
  disc, edits the settings, adds a desktop shortcut and starts the game.
- **GPU renderer** (default): the PS2's graphics chip emulated in Vulkan
  compute with [paraLLEl-GS](https://github.com/Arntzen-Software/parallel-gs).
  It plays the intro and the first level's combat correctly; the software
  renderer is the fallback (about 4 FPS in combat).
- **VU1 recompiler**: the PS2's vector-unit microprograms are translated to
  native x86-64 as the game uploads them (Windows x64). It matches the
  interpreter bit for bit on 120,000 random test programs.
- **Graphics thread**: VIF1, VU1 and the graphics paths run on their own
  thread, so the game prepares the next frame while this one is drawn
  (`PS2X_MTVU=0` turns it off).
- **Frame generation** (F4, or `frame_gen` in the settings): our own GPU
  shaders estimate motion between the game's frames and make in-between
  pictures, so a game running at 30 frames a second moves at 60, or up to the
  monitor's refresh rate (`fps_cap = 144`, currently too blurry). It adds
  roughly 40 ms of input delay, and fast motion can smear. It doesn't make
  controls respond faster than the game's own frame rate.
- **Performance monitor** (F3): game FPS, frame times, CPU per thread, RAM and
  GPU memory.
- **Debug tooling**: sampling profiler, memory watchpoints, offline GPU and
  VU1 replayers, an EE instruction-translation checker, and tracing for the
  VU1, GS, DMA and interrupts (see `docs/ROADMAP.md` and `tools/`).

Runtime fixes found along the way (ps2recomp bugs exposed by this game) are in
`patches/ps2recomp/`, intended to go upstream: 35 EE instruction
translations, VU1 JR/JALR register timing and EFU opcodes, VU upper results
written to vf0 leaking into the lower instruction, `OPMSUB`/`OPMULA` hazard
lanes, VU denormals and fast-math rounding, `sceIpuInit` calling a
hard-coded address from another game, a paused recursive call mistaken for a
return (froze the game in its nested menus and HUD movies), VIF V4-5 unpack,
long DMA chains cut off after 4,096 tags, GS interrupt delivery, interrupt
stacks overlapping the game heap, IOP file I/O, DVD dual-layer reads, boot
arguments, libpad2 pressure data, libmpeg and libipu behaviour, rasterizer
depth precision and fill rule, XGKICK packets over 64 KB, and scratchpad DMA
destination-chain mode.

The biggest single fix was in the game config: five double-precision math
functions had been replaced with float stubs, so `sin(x)` returned `x` and the
camera and all animation came out skewed.

## What remains

- **Performance** (top priority): with the GPU renderer, combat now mostly
  holds 30 fps (33 ms per frame, some frames 50 ms) and lighter scenes reach
  60 (about 4 FPS in combat with the software renderer). The target is a solid
  60. Graphics work (VU1, unpacking and the GPU renderer's processor side) now
  runs on its own thread, about 25 ms per combat frame there. Next: split that
  thread and cut its costs.
- **PAL timing**: the emulated screen refresh runs at 60 Hz instead of 50 Hz.
- **Rendering**: GS mipmapping isn't implemented yet.
- **Audio and cutscenes**: see the known issues above.
- **Later, PC enhancements**: higher internal resolution (4K), ultrawide for
  the gameplay camera only (menus and cutscenes stay 4:3), higher frame rates.
- **USA release** (SCUS-97481): boots to the main menu; gameplay still needs testing.

## Test machine

Development and all performance figures in this README are from this PC, with
the development build:

| Part | Spec |
|------|------|
| CPU | AMD Ryzen 9 5900X (12 cores, 24 threads) |
| GPU | NVIDIA GeForce RTX 5070 Ti, 16 GB (driver 621.40) |
| RAM | 16 GB (2 × 8 GB, 2400 MT/s) |
| OS | Windows 11 Pro (build 26300) |

## Bring your own ISO

This repository contains **no game code, data, or assets**, and never will.
To play, you need your own copy of the game, dumped to an ISO. Everything
game-derived (the extracted boot files and the generated C++) is created on
your machine by the installer and stays in `install/`, which git ignores.

Supported dumps (checked by SHA-256 of the boot executable):

| Serial     | Region                         | Status     |
|------------|--------------------------------|------------|
| SCES-54206 | Europe (En, Fr, De, Es, It, Ru) | bring-up  |
| SCUS-97481 | USA (disc version 1.01)        | boots to the main menu; gameplay untested |

## Building from source

Requirements: as above (Visual Studio 2022 or Build Tools with the C++ and
CMake components, and Git).

```powershell
git clone --recurse-submodules https://github.com/Arboff/GoW2-Recomp.git
cd GoW2-Recomp
./scripts/build.ps1 -Iso "D:\path\to\God of War II.iso"
```

The script (the launcher runs the same one):

1. Checks the tools.
2. Applies our changes to ps2recomp (`patches/ps2recomp`) and downloads
   paraLLEl-GS (`-NoGpu` leaves the GPU renderer out).
3. Builds `gow2-setup` and `ps2_recomp`.
4. Runs `gow2-setup`, which verifies your disc and extracts only the boot
   files (about 3 MB: the ELF, IOP modules and TOC). The 8 GB of PAK
   archives are streamed from your ISO at runtime and never copied.
5. Recompiles the executable into about 6,500 C++ files (only again when the
   recompiler changed, or with `-ForceRecompile`).
6. Builds `install/GoW2Recomp.exe` with the settings the project is tested with.

If you move the ISO, choose it again in the launcher (or edit `iso` in
`gow2recomp.ini`). `./scripts/make-release.ps1` makes the release package.

## Controls

Controllers use SDL3, which drives DualSense and DualShock 4 natively (USB or
Bluetooth) with rumble and lightbar. DualShock 3, Xbox and Switch Pro
controllers also work. No DS4Windows or Steam Input needed.

Default keyboard layout (rebind in `gow2recomp.ini` under `[keyboard]`):

| PS2         | Key           | PS2          | Key        |
|-------------|---------------|--------------|------------|
| Left stick  | W A S D       | Right stick (evade) | I J K L |
| Cross       | Space         | Square       | F          |
| Circle      | Q             | Triangle     | R          |
| L1          | Left Shift    | R1           | E          |
| L2          | Tab           | R2           | C          |
| L3 / R3     | Left Ctrl / V | D-pad        | Arrow keys |
| Start       | Enter         | Select       | Backspace  |

F11 or Alt+Enter toggles fullscreen. **F4** switches frame generation (off,
2x, 3x, max). **F3** toggles the performance monitor:
the game's real frame rate and frame times, the emulated vblank rate, CPU load
(overall and per thread), RAM, and GPU memory. `GOW2_OVERLAY=1` starts with it
shown.

## Settings (`install/gow2recomp.ini`)

The launcher edits these; you can also edit the file while the game is closed.

| Key | Meaning |
|-----|---------|
| `renderer` | `gpu` (default) or `software` |
| `window_width`, `window_height`, `fullscreen`, `vsync` | Window setup |
| `fps_cap` | Pictures per second on screen (0 = uncapped, or the monitor's rate with frame generation) |
| `frame_gen` | `off`, `2x`, `3x` (most pictures per game frame) or `max` (fill `fps_cap`) |
| `aspect` | `original` (4:3), `stretch`, `integer` |
| `filter` | `fsr1` (default), `bilinear`, `nearest` |
| `fsr_sharpness` | RCAS strength, 0 = sharpest … 2 = softest |
| `internal_resolution_scale`, `widescreen` | Reserved for upcoming features |

## Layout

```
launcher/    GoW2Launcher: disc check, setup, settings, shortcut, play (C#, Windows' compiler)
common/      ISO9660 reader, dump fingerprints, settings (shared)
installer/   gow2-setup: BYOI verification + extraction
port/        the game executable: input, presentation, entry point
config/      ps2recomp config template per supported release
patches/     ps2recomp changes: host hooks + runtime fixes (meant to go upstream)
docs/        ROADMAP.md (status, bring-up log, debug switches), RESEARCH.md
scripts/     build.ps1 (build from your disc), build-launcher.ps1, make-release.ps1 (release package)
tools/debug/ RAM-dump and UI-script analysis helpers (Python)
tools/pgs_probe/  GPU renderer: how to fetch paraLLEl-GS, and a GPU check
external/    ps2recomp (git submodule)
```

## License

GPL-3.0 (see [LICENSE](LICENSE)), like [ps2recomp](https://github.com/ran-j/ps2recomp),
which the project builds on. Other components: [THIRD_PARTY.md](THIRD_PARTY.md).

## Legal

Not affiliated with or endorsed by Sony Interactive Entertainment or Santa
Monica Studio. *God of War* is a trademark of Sony Interactive Entertainment
LLC. You must own the game to use this project. Do not open issues or PRs
containing game files, ISO links, or generated code.
