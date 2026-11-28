# God of War II — PC Static Recompilation (work in progress)

A native PC port of *God of War II* (PlayStation 2) built with
[ps2recomp](https://github.com/ran-j/ps2recomp). The game's MIPS R5900 code
is statically translated to C++ and compiled for x86-64, then run on the
ps2recomp runtime with a PC-focused host layer (SDL3 controllers, keyboard,
FSR 1 upscaling).

> ## ⚠️ Work in progress: not playable yet
>
> This is an early bring-up. The recompiled game boots from your own ISO and
> you can get through language select, the main menu and difficulty select,
> but it runs at a few frames per second and does not reach gameplay yet. There is no sound output.
> Expect crashes and rough edges. Detailed log: [docs/ROADMAP.md](docs/ROADMAP.md).

## What works so far

- **BYOI installer** (`gow2-setup`): reads the dual-layer DVD9 ISO, verifies
  the boot executable by SHA-256, and extracts only the ~3 MB of boot files.
  Game archives are streamed from your ISO at runtime.
- **Static recompilation** of the PAL release (SCES-54206): 6,516 functions,
  0 errors, built into a native x86-64 executable.
- **Boot**: all 8 IOP modules (sound driver, streaming loader, pad, memory
  card) load from the disc and run on ps2recomp's IOP emulator. Data
  streams from both DVD layers.
- **Menus**: language select → main menu → difficulty select, with the 3D
  title scene, logo and text rendering. Camera and geometry are now correct
  (the "crooked flag" / skewed perspective was a recompiler bug in the EE's
  MMI permute instructions), and the diagonal seams across full-screen
  effects are gone.
- **Input**: DualSense / DualShock 4 / DualShock 3 / Xbox controllers
  through SDL3 (rumble, lightbar), plus a rebindable keyboard.
- **Presentation**: 4:3 / stretch / integer scaling, FSR 1 (EASU + RCAS),
  borderless fullscreen.
- **FMV**: the intro movie stream reaches the decoder and frames decode
  (playback isn't working yet, see below).
- **Debug tooling**: in-process sampling profiler, GS draw tracing, VU1
  microprogram tracing and disassembly, RAM dumps, UI-script decoding
  (see `docs/ROADMAP.md` and `tools/debug/`).

Runtime fixes found along the way (ps2recomp bugs exposed by this game) are in
`patches/ps2recomp/`, intended to go upstream: VU1 JR/JALR register timing,
VU1 EFU opcode table, VIF V4-5 unpack, interrupt stacks overlapping the game
heap, GS interrupts, IOP file I/O, DVD dual-layer reads, boot arguments,
libpad2 pressure data, libmpeg Nodata callbacks, rasterizer depth precision
for multi-pass texturing, MMI permutes (PEXEW, PROT3W, PEXCW, PEXEH, PEXCH,
PINTH, PINTEH, PMULTH, 128-bit HI/LO), the GS top-left fill rule, XGKICK
packets larger than 64 KB, libipu's default IPU tables, and scratchpad DMA
destination-chain mode (how GoW2 delivers skinning matrices).

## What remains

- **Reach gameplay**: after difficulty select the intro movie decodes but
  the game doesn't continue to the first level yet.
- **Rendering**: skinned (animated) models are still wrong. Their bone
  matrices now reach the GPU path, but the animated pose the game computes
  comes out with bogus scale, so Kratos's face on the loading screen after
  New Game renders as huge broken polygons. GS mipmapping isn't implemented
  yet (menus don't use it; gameplay will).
- **Performance**: menus run at ~5 of 50 frames/s. VU1 (the PS2's vector
  unit) is interpreted cycle by cycle and is the bottleneck; full speed needs
  VU1 microprogram recompilation.
- **Audio**: sound is generated but plays at the emulator's speed (far too
  slow); an experimental real-time IOP clock exists (`realtime_audio` in the
  INI).
- **Later, PC enhancements**: GPU renderer for higher internal resolution
  (4K), ultrawide for the gameplay camera only (menus and cutscenes stay
  4:3), higher frame rates.
- **USA release** (SCUS-97481): needs its hash and config.

## Bring your own ISO

This repository contains **no game code, data, or assets**, and never will.
To play, you need your own copy of the game, dumped to an ISO. Everything
game-derived (the extracted boot files and the generated C++) is created on
your machine by the installer and stays in `install/`, which git ignores.

Supported dumps (checked by SHA-256 of the boot executable):

| Serial     | Region                         | Status     |
|------------|--------------------------------|------------|
| SCES-54206 | Europe (En, Fr, De, Es, It, Ru) | bring-up  |
| SCUS-97481 | USA                            | not yet (hash and config wanted) |

## Building

Requirements: Windows 10/11 x64, Visual Studio 2022 or Build Tools (C++
workload), CMake 3.21+, Ninja, Git.

```powershell
git clone --recurse-submodules https://github.com/Arboff/GoW2-Recomp.git
cd GoW2-Recomp
./scripts/build.ps1 -Iso "D:\path\to\God of War II.iso"
```

The script:

1. Applies our runtime patch to ps2recomp (`patches/ps2recomp`).
2. Builds `gow2-setup` and `ps2_recomp`.
3. Runs `gow2-setup`, which verifies your disc and extracts only the boot
   files (about 3 MB: the ELF, IOP modules and TOC). The 8 GB of PAK
   archives are streamed from your ISO at runtime and never copied.
4. Recompiles the executable into about 6,500 C++ files.
5. Builds `install/GoW2Recomp.exe`.

Later runs can skip steps: `./scripts/build.ps1 -SkipRecompile`.

> Note: during bring-up the pieces were built step by step. `build.ps1` wraps
> the same steps but hasn't been run end to end on a clean machine yet. A
> full recompile and build takes 10–20 minutes.

If you move the ISO, run `build/tools/gow2-setup.exe <new path> --out install`.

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

F11 or Alt+Enter toggles fullscreen.

## Settings (`install/gow2recomp.ini`)

| Key | Meaning |
|-----|---------|
| `window_width`, `window_height`, `fullscreen`, `vsync` | Window setup |
| `fps_cap` | Host presentation cap (0 = uncapped) |
| `aspect` | `original` (4:3), `stretch`, `integer` |
| `filter` | `fsr1` (default), `bilinear`, `nearest` |
| `fsr_sharpness` | RCAS strength, 0 = sharpest … 2 = softest |
| `internal_resolution_scale`, `widescreen` | Reserved for upcoming features |

## Layout

```
common/      ISO9660 reader, dump fingerprints, settings (shared)
installer/   gow2-setup: BYOI verification + extraction
port/        the game executable: input, presentation, entry point
config/      ps2recomp config template per supported release
patches/     ps2recomp changes: host hooks + runtime fixes (meant to go upstream)
docs/        ROADMAP.md (status, bring-up log, debug switches), RESEARCH.md
scripts/     build.ps1
tools/debug/ RAM-dump and UI-script analysis helpers (Python)
external/    ps2recomp (git submodule)
```

## Legal

Not affiliated with or endorsed by Sony Interactive Entertainment or Santa
Monica Studio. *God of War* is a trademark of Sony Interactive Entertainment
LLC. You must own the game to use this project. Do not open issues or PRs
containing game files, ISO links, or generated code.
