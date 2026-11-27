# Research notes (SCES-54206 unless noted)

## Identity
- Boot ELF `SCES_542.06`, CRC32 `a772900a`, SHA-256 in `common/include/gow2/known_dumps.h`.
- PCSX2 game CRC: SCES-54206 `44A8A22A`, SCUS-97481 `2F123FD8`.
- Disc: DVD9. Layer 0 holds `PART1.PAK` (LBA 1670). Layer 1's PVD sits at sector 2080912 (layer break 2080896) and holds `PART2.PAK` (layer-relative LBA 267). `sceCdRead` LSNs are absolute, so the linear ISO maps 1:1.
- ELF layout: `.text` 0x100000–0x2D70A4, `.data` 0x2D7100–0x2E8900 (flagged executable, but holds tables and VU microcode, not EE code), `.rodata` 0x2E8900–0x2FB7A8, `.bss` 0x2FB800–0x37EE8C.

## Emulation quirks (PCSX2 GameIndex.yaml, same for PAL and NTSC-U)
- `mvuFlag: 0`. PCSX2's microVU flag hack breaks enemy attack effects ("squares"), so VU MAC/status flags must be computed exactly.
- `halfPixelOffset: 5`, `nativeScaling: 1`. Bloom samples the framebuffer back. Relevant for a future upscaled GPU renderer.
- `alignSprite: 1` for the water's vertical lines; `autoFlush: 1` for sun occlusion (reads the render target mid-frame).
- No EE/VU clamp or round overrides needed.

## Widescreen (pcsx2_patches, `SCES-54206_44A8A22A.pnach`, by CRASHARKI & ShaolinAssassin)
Addresses for our build:

| Address | Kind | Value | Meaning |
|---------|------|-------|---------|
| `0x002D8068` | byte, `.data` | `01` | enable the game's built-in 16:9 flag (vertical-crop mode) |
| `0x0032ED00`, `0x0032ED38`, `0x00363210` | word, `.bss` | `3FE38E39` | aspect constants = 16/9 as float |
| `0x002348A0` | word, `.text` | `46000406` | `mov.s $f16,$f0`, Hor+ zoom (nemesis2000) |

For the recomp: the `.text` change becomes a `[patches.instructions]` entry, applied when the recompiler generates code. The `.data` and `.bss` writes are runtime memory writes that must be repeated after the game initialises them. They belong in the game override module, gated by `widescreen = true`. Ultrawide means writing the screen's real aspect instead of 16/9, and probably adjusting culling and HUD, which no public patch covers.

- Skip cutscenes (PAL): byte `0x002D7B24` = `01`.
- NTSC-U only: hidden 640x448 / 480p mode (L1+L2+L3+Square+Circle at boot). Unknown whether the PAL ELF contains it.

## Frame rate
No GoW2 60 FPS patch is known. PAL runs 50 Hz interlaced (576i), with no 60 Hz or progressive option.
Higher FPS means finding the game's frame-delta logic ourselves (see ROADMAP).
