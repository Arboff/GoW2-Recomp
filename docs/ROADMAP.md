# Roadmap

## Where things stand

| Area | State |
|------|-------|
| BYOI installer (ISO9660, dual layer, SHA-256 check, boot-file extraction) | done |
| Recompile of SCES-54206 | done |
| IOP: all 8 modules load from the disc (989snd, SMPD, dbcman, ...) | done |
| Disc streaming from the ISO (both DVD9 layers) | working |
| Menus, New Game intro, first level | **reaches gameplay and combat**: HUD, tutorial, enemies (2026-11-28) |
| Rendering | camera, skinned models (Kratos), level geometry, shadows and HUD look right; GS mipmapping not implemented |
| SDL3 controllers (DualSense / DualShock 4 / 3, Xbox), rumble, lightbar | working |
| Rebindable keyboard | working |
| Presentation: 4:3 / stretch / integer, FSR 1 EASU + RCAS, fullscreen | working |
| Performance monitor (F3) | working |
| Frame rate | about 2 FPS in combat on a 24-thread CPU; VU1 interpretation is ~77% of the game thread, the software GS the next limit (see Profiling) |
| Audio | generated, but at emulation speed |

## Bring-up log (2026-11-27)

Fixes that got the game from "hangs at boot" to drawing its first screen.
Runtime fixes are in `patches/ps2recomp/` (meant to go upstream); config fixes
are in `config/gow2_sces54206.toml.in`.

1. **Data mistaken for code.** The analyzer scanned `.data` (mapped executable
   in this ELF) and found 10 "functions" made of float tables and VU
   microcode. They are now in `skip`: 1,313 recompile errors became 0.
2. **Bogus "self-modifying code" patches.** The analyzer turned 90 ordinary
   `sw` stores into globals into no-ops. The 989snd sound/streaming library
   never recorded its outstanding IOP requests, and loading waited forever. All
   removed.
3. **No boot arguments.** Retail crt0 gets `argv` from the kernel during
   `SetupThread`; the runtime passed none. GoW2 picks `cdrom0:` or `host0:`
   paths from `argv[0]`, so every IOP module path came out empty. The runtime
   now writes `argv[0] = "cdrom0:\SCES_542.06;1"`.
4. **DVD9 layer info.** Added `sceCdReadDvdDualInfo` (the game asks for the
   layer break, 2080896 on this disc).
5. **IOP file I/O.** ps2xIOP's `ioman` only had AddDrv/DelDrv. Added
   open/close/read/lseek/getstat. `cdrom0:` paths now resolve against the
   disc image's own ISO9660 tree (both layers) instead of the extracted-files
   folder, whose sector numbers didn't match the image.
6. **GS interrupts.** The scheduler never raised INTC cause 0, so the game
   waited forever for GS FINISH after its first upload. Added a
   level-triggered GS interrupt, and fixed the GS `IMR` reset value (0x7F00).
7. **libpad2 pressure bytes.** `scePad2Read` now reports DualShock 2 button
   pressures, which libpad2 games read for face buttons.
8. **Runtime stacks and pools inside the game's heap.** The menu ignored ✕
   even though input arrived. GoW2's own allocator manages all user RAM up
   to its main stack (`0x1FF8000`), but the runtime carved its
   interrupt/callback stacks downward from that same address and kept RPC,
   TLS and boot-mode pools at `0x1F00000+`. Every GS/VSync handler wrote
   stack frames over the top of the heap, which held the language menu's
   ActionScript string pool, so `/:EnableButtons` became garbage and the ✕
   handler's guard always failed. All runtime-owned guest memory now lives
   in the EE kernel area (`0x14000-0x74000`), where the real kernel keeps
   its own stacks.
9. **VU1 JR/JALR used the stale VI value.** ps2recomp applied the
   conditional-branch quirk (a branch right after a VI write sees the old
   value) to JR/JALR too. PCSX2 doesn't, and GoW2 calls subroutines with
   `IADDIU vi14, vi0, n ; JALR vi15, vi14`. Every 3D microprogram jumped back
   to its own entry, spun until the 65,536-cycle budget, scribbled over VU
   memory (including the resident dispatch records at ITOP+0x45), and the
   GS received untransformed input data. That caused the "broken
   perspective", the wedges and the missing letters.
10. **VU1 EFU opcode map shifted.** ps2recomp decoded 0x77 as ERSQRT, 0x79
    as ESIN, 0x7C as EATAN, 0x7D as EEXP, and treated 0x7E as reserved.
    PCSX2's tables have ERSQRT 0x79, ESIN 0x7C, EATAN 0x7D, EEXP 0x7E, with
    0x77 unassigned. The menu's microprogram halted on EEXP.
11. **VIF V4-5 unpack** now expands RGBA5551 to 8 bits per channel
    (`<<3`, alpha `<<7`) instead of storing raw 5-bit values.
12. **FMV deadlock after New Game.** ps2recomp replaces libmpeg with an
    FFmpeg-backed HLE stub that only took data through
    `sceMpegDemuxPss[Ring]`. GoW2 feeds libmpeg through its Nodata callback
    (`0x192950`), which DMAs the video elementary stream to the IPU on
    channel 4. The stub stored that callback but never called it, so
    `sceMpegGetPicture` waited forever. Now `GetPicture` drains everything
    queued for the IPU into the decoder, calls the Nodata callback as a
    nested guest call when it has no frames, and retries. The intro stream
    now decodes (MPEG-2 sequence header, 8 frames buffered).
13. **Scripted input** (`GOW2_AUTOPRESS`) holds each press for 6 game pad
    reads instead of 0.25 s, so it works at low frame rates.
14. **Hatching on cloth, walls and fire ("broken shaders").** It was not
    post-processing. GoW2 draws a second texture layer over identical
    geometry with ZTST=GEQUAL and no depth write. The CPU rasterizer
    interpolated depth from single-precision barycentrics, which differed by
    about one unit between its batched and per-pixel paths, so the second
    layer failed the depth test on about half the pixels (checkerboard).
    Depth now comes from a double-precision plane fitted through the
    vertices in canonical order, identical on every path. Found with
    `PS2X_GS_VRAMDUMP` + `tools/debug/gsvram.py`, which decode intermediate
    render targets.
15. **Crooked flag, skewed camera (MMI permutes).** The language flag drew as
    a trapezoid and the menu camera looked tilted. GoW2's matrix helper
    (`0x154238`) builds rows with `prot3w`/`pexew`, and ps2recomp's macros had
    the wrong lane orders, so z became y (row1 = (0, s, s, 0)). Fixed against
    the EE manual: PEXEW, PROT3W, PEXCW, PEXEH, PEXCH, PINTH, PINTEH, PADDUH/
    PSUBUH saturation, PMULTH (all eight products into the 128-bit HI/LO),
    PMFHI/PMFLO returning both halves. Needs the recompiler rebuilt and the
    code regenerated. Covered by the new `PS2MMIPermute` test.
16. **Diagonal seams on full-screen effects (fill rule).** The triangle edge
    test was inclusive on every edge (`w >= -1e-4`), so pixel centres on the
    shared diagonal of a quad were drawn twice and blended effects showed a
    dark line. Coverage now uses exact edge functions in double (vertex
    positions are 1/16 multiples) with the GS top-left rule.
17. **XGKICK packets over 64 KB.** GoW2 streams big IMAGE uploads through one
    XGKICK while the microprogram refills VU memory. The runtime kept the
    packet in a fixed 64 KB array (zeroed on every kick) and aborted the
    program on overflow (reported as `[VU1 reserved lower] 0xfffffffb`, a
    sentinel, not an opcode). The buffer now grows on demand.
18. **IPU tables from another game.** ps2recomp's `sceIpuInit` stub fed SETIQ/
    SETVQ from fixed addresses (`0x1721e0`), which in GoW2 is MIPS code, so
    every IDEC/BDEC macroblock would dequantise with garbage. It now loads
    libipu's own tables (default intra matrix, flat non-intra, VQ CLUT; in
    GoW2 at `0x2D8ED0`/`0x2D8F20` after `PsIIlibipu  3000`).
19. **Invisible skinned models (fromSPR destination chain).** GoW2 computes
    bone matrices in the scratchpad and scatters them into palettes with a
    fromSPR DMA in destination-chain mode (tags in the SPR stream: `cnt` ADDR
    QWC, then `end`). The runtime only handled normal mode for fromSPR and
    silently dropped these, so every palette stayed zero, the VU1 skinning
    program got w = 0 and the models collapsed to a point. Implemented; the
    palettes now arrive (bind-pose frames are clean rigid 0.1-scale
    matrices), which exposed the next problem (see Rendering).
20. **Systematic instruction check (`tools/insncheck`).** Rather than tracing
    functions one at a time, every EE instruction form the game can use (271:
    ALU, HI/LO, SA, MMI, FPU, VU0 macro, loads/stores) is run through
    ps2recomp's real code generator on random encodings and random register
    and memory states, and compared with an independent reference model
    written from the EE manuals. The first run flagged 35 forms. The most
    important: **LQ/SQ/LQC2/SQC2 did not force 16-byte alignment** (the EE
    ignores the low four address bits; ~44,000 such instructions in GoW2).
    Also MOVZ/MOVN (copied 128 bits), PABSW/PABSH, PREVH, the halfword shifts,
    PSxxVW, the whole 128-bit HI/LO MMI family, CVT.W.S, VU0
    DIV/SQRT/RSQRT, and VI writes to vi0. All are fixed; the checker now
    reports 0 disagreements over 52,000 trials. See
    `tools/insncheck/README.md`.
21. **Main thread died at the end of the New Game loading screen.** After
    ~270 s (about 730 VSyncs of game time) the game called a function pointer
    to `0x10C998`. The analyzer had folded that function into the one before
    it (`sub_0010B750` hides 17 such functions), so there was no recompiled
    entry; the runtime logged `[guest-branch:missing-target]` and the main
    thread went dormant: black screen. A scan for stack-frame prologues
    directly after `jr $ra` found 47 folded function starts; the 38 not
    already listed are now `entry_points` (`ptr_target_*`) in the config.
    `GOW2_TRACE=1` (thread states every 2 s) plus that log line is the way to
    spot the next one.
22. **Broken camera, skinned models and level geometry (the root cause).**
    The config sent the game's `sin`, `sqrt`, `pow`, `floor` and `fabs` to
    runtime stubs. Those stubs are the **float** versions (`$f12` → `$f0`),
    but at these addresses are newlib's **double** functions: the argument
    arrives in `$a0` and the result returns in `$v0`. So `sin(x)` returned
    `x`. At boot the game builds a quarter-wave sine table with
    `(float)sin((double)(i * pi/2 / 4096))`, which became a straight ramp. It
    DMAs that table into the scratchpad for its Euler-angle code, so the
    camera, animation and skinning matrices came out skewed, with scales of
    1.4–3.1 on some axes. The frustum culler assumes a rigid camera, so it
    then marked batches behind the camera as "fully on screen", and the VU1
    drew them unclipped as giant triangles and stripes. The five functions
    are now recompiled from the game (their soft-double helpers always were).

    How it was found: GS replay → VU1 replay (the clipper worked) → logging
    the EE's per-batch cull decisions → the camera matrix was not
    orthonormal → `GOW2_WATCH` back through the camera node, the bone array
    and the Euler-angle routine in `sub_0010B750` → the table at `0x3D8C40`
    held raw angles. **Check every stub's ABI against the game's own code**,
    not only its name.

23. **Gameplay froze in the first level (4,096-tag DMA cap).** ps2recomp's
    source-chain walker stopped after 4,096 DMAtags. A busy GoW2 frame is
    longer, so the end of the frame was silently dropped: some of its
    geometry, plus the GS FINISH at the end. The main thread then spun
    forever in the frame wait (`0x186C8C`, waiting for `0x2D7A94` to leave 1).
    The DMAC has no tag limit. The cap is now only a safety net (2^20 tags or
    256 MB) that logs when hit, with a unit test. Found by logging every
    write to the frame flag and each DMA send: on the failing send, CHCR.TAG
    showed the walk had stopped on a REF tag, not the END tag.
24. **GS interrupts only at vblank.** SIGNAL and FINISH raised the INTC
    line, but it was only polled at vblank, so every FINISH wait lasted until
    the next vblank and two events could merge into one. The interrupt is now
    delivered about 200 µs after the event, with the vblank poll as a backup.

How the menu works (useful for later UI work): pad state →
`0x157868` accumulates pressed/released edges → `0x157570` matches the
movie's button bindings → `0x1534F8` queues the action → `0x153590` →
`0x1527A0`, a compact ActionScript interpreter (SWF action codes, 16-bit
string-pool indices). The language screen's state machine is `0x25BBA8`
(state word `0x2D88E8`). It waits for the script variable `Done` at
`[0x2D7F74]+0x394`. `tools/debug/as.py` disassembles these scripts from a
RAM dump.

Debug switches (environment variables) built in for the next steps:
`GOW2_TRACE` (thread/IOP/GS watchdog, live PC histogram), `GOW2_STACK`,
`GOW2_REGS`, `GOW2_PEEK`, `GOW2_RAMDUMP` (32 MB guest RAM every 2 s),
`GOW2_TRACE_FN` (+`GOW2_TRACE_PEEK`; also logs whenever a result changes)
to wrap guest functions, `GOW2_SCREENSHOT` (frame dumps), `GOW2_AUTOPRESS`,
`GOW2_INPUT_LOG`, plus runtime-side `PS2X_RPC_LOG` (`=all` adds every call
with its send words), `PS2X_IOMAN_LOG`, `PS2X_CDVD_LOG` (`=all`),
`PS2X_IRQ_LOG`, `PS2X_GUEST_MALLOC_LOG`, `GOW2_PROFILE` (sampling
profiler), `PS2X_GS_THREADS=1` (serial GS rasterization), `PS2X_GS_ASYNC=0`
(draw on the EE thread).

Rendering/VU debugging (all write next to the executable):
- `PS2X_GS_TRACE=<s>,<n>` logs every GS primitive (full state and
  vertices), upload, CLUT load and TEXFLUSH to `gs_trace.txt`.
  `tools/debug/gstrace.py` folds it into draw passes.
- `PS2X_VU1_TRACE=<s>,<n>` logs VIF1 commands (UNPACK destinations, BASE,
  OFFSET, ITOP) and dumps VU1 data memory at each MSCAL (`vu1_trace.txt`,
  `vu1_data_NN.bin`, `vu1_code.bin`).
- `PS2X_VU1_EXEC_TRACE=<s>,<runs>` logs every executed VU1 instruction pair
  with VI1-15 (`vu1_exec.txt`).
- `PS2X_VU1_RUNAWAY=1` saves the first VU1 run that exhausts its cycle
  budget (or stops on a reserved instruction). `PS2X_VU1_BUDGET_LOG=1`
  reports budget hits. `PS2X_VU1_FAULT_DUMP=1` writes VU1 code/data at the
  first reserved-instruction stop.
- `PS2X_VU1_ZEROW_DUMP=<s>` captures the first XGKICK after `<s>` seconds
  whose GIF output sets Q = FLT_MAX (vertices with w = 0), or with
  `PS2X_VU1_ZEROW_MODE=wild` the first one whose drawn vertices land far
  off-screen. It writes the issuing run's start memory and registers, the
  packet, the last 8,192 VIF1 commands with their TOPS/ITOP and payload
  source addresses (`vu1_zw_vif.txt`), and all of RAM (`vu1_zw_*`).
- `PS2X_GIF_MAXQ_LOG=1` reports which GIF path carried Q = FLT_MAX packets.
- `PS2X_SPR_DMA_LOG=1` logs scratchpad DMA starts, destination-chain tags,
  and dumps the first destination blocks (`spr_block_NN_<addr>.bin`).
  `PS2X_PALETTE_LOG=<s>` logs the order of VIF1 reads and fromSPR writes in
  the skinning-palette area.
- `PS2X_MPEG_DUMP=1` saves the first served FMV pictures as PPM.
- `PS2X_WATCH=<addr>,<bytes>[,<s>]` records slow-path guest stores
  (scratchpad, I/O, VU memory) into a range, with the last guest PC and $ra,
  and prints the last 256 when a fromSPR destination chain starts.
- `GOW2_WATCH=<addr>,<bytes>[,<s>[,<match>]]` (port, Windows) logs every
  write to a guest RAM range, including fast-path stores from recompiled
  code, with the guest functions on the call stack. It write-protects the
  page, so it catches what `PS2X_WATCH` cannot.
- `tools/gsreplay` records a GPU command stream (`PS2X_GS_RECORD`) and
  replays it offline with rendering switches. `tools/vu1replay` re-runs a
  captured VU1 batch offline.
- `tools/debug/vudis.py` disassembles VU micro code (upper and lower).


## Profiling (2026-11-27)

`GOW2_PROFILE=<start>,<seconds>` samples every thread in-process and writes
`profile.txt` next to the executable (self and inclusive time per function;
keep `GoW2Recomp.pdb` beside the exe). At the main menu:

- The EE game thread spends ~95% inside `sceDmaSend` → VIF1 →
  `VU1Interpreter::run`. The GS raster threads are mostly idle.
- The VU1 interpreter is cycle-accurate. Its pipeline bookkeeping
  (`commitReadyPipelines`) scanned ~50 queue slots every emulated cycle and
  was 37% of the game thread. It now skips the scan until something is due
  (`m_nextCommitCycle`), which doubled menu speed (1.4 → 3 VSyncs/s). All
  ps2recomp VU1 tests still pass.
- Second round: pipeline entries are tracked with per-pipeline bitmasks, so a
  commit touches only live slots; `normalizeOperand` is inlined; the dev
  build uses `/O2 /Ob2` like Release. The menu went from 3 to 5 VSyncs/s.
- GS `FINISH` used to wait for the GS thread to drain, which serialized the
  EE and the GS every frame. With the GS thread enabled it now only orders
  drawing: commands stay in queue order and every readback syncs on its own.
  `PS2X_GS_FINISH_SYNC=1` restores the old wait.
- Where it stands (main menu, 24-thread CPU): ~5.3 VSyncs/s, up from 1.4.
  The game thread is ~83% busy, almost all VU1 interpretation. The GS thread
  is ~50% busy and its 7 raster workers ~85% idle, so the GS isn't the
  limit. Full speed (~50) needs about 10x more VU1 throughput, which means
  recompiling VU1 microprograms to native code (cached by hash), the way the
  EE code already is. Interpreter tuning alone won't get there.

### Gameplay (2026-11-28, first combat, RTX 5070 Ti, 24 threads)

About 2 FPS. The game thread (EE + VIF1 + VU1, ~90% of one core):
- ~77% VU1 interpretation (`commitReadyPipelines`, flag and write queues,
  per-instruction exact-result flag computation);
- ~16% waiting for the GS command queue (the software GS can't keep up);
- only ~5% EE game code.

So a VU1 recompiler comes first, then the GS: a GPU renderer is the real
answer there (the CPU rasterizer keeps its worker threads mostly idle while
one GS thread does the setup).

## Audio (later priority)

Sound is produced: the IOP's SPU2 mix (`PS2X_AUDIO_CAPTURE=out.wav`) has real
content. It plays far too slowly because the IOP is clocked from emulated EE
cycles: at ~5 VSyncs/s the audio arrives at ~6% of real time.
`PS2X_IOP_REALTIME=1` (INI `realtime_audio`, off by default) gives the IOP at
least wall-clock time. It improved the menu from ~2,800 to ~10,500
samples/s, but overshoots when the EE runs faster than real time. Needs a
proper design (IOP on its own real-time clock with EE/IOP handshakes kept
consistent).

## Rendering (open items)

Fixes 9–11 and 14–16 made the menus render properly, and fix 22 fixed the
camera, skinned models (Kratos's face) and level geometry. Still open:
- The VIF leaves the w lane untouched for V3 unpacks and z/w for V2. PCSX2
  (hardware-tested) writes w = the next element for V3 and x,y,x,y for V2.
  Not yet changed; nothing seen depends on it so far.
- The rasterizer drops the fractional part of XYOFFSET (`ofx >> 4`).
  Unverified whether GoW2 uses one.
- The first intro FMV frame has a smeared band (FFmpeg reports
  "ac-tex damaged" on the first IPU drain); later frames decode cleanly.

The ps2recomp test suite passes completely (528/528). The two GS tests that
used to differ by a pixel between parallel and serial rasterization pass since
the fill-rule fix: shared-edge pixels were drawn twice, in band order.

## Milestone 1: boot to gameplay (reached 2026-11-28)

Remaining from this milestone:

1. Performance: VU1 microprogram recompiler, then the GS (see Profiling).
2. PAL video timing: the runtime sends vblank at 60 Hz even for PAL; this
   game expects 50 Hz.
3. GS mipmapping is not implemented (MIPTBP is stored but only level 0 is
   sampled).
4. Audio: sound is generated, but the IOP is clocked from emulated EE cycles.
5. Ghidra function export, to replace the heuristic boundaries.
6. Per-game fixes go into `port/src/gow2_overrides.cpp`, keyed on ELF CRC
   `a772900a`.
7. Ultrawide (later, deliberately last among visual work): only the gameplay
   camera gets wider; menus, HUD and cutscenes keep the original aspect.

## Milestone 2: playable

- VU1 microcode performance. GoW2 is VU1-heavy, and the runtime currently
  interprets VU1. That is the main performance risk.
- Audio (SPU2 via `989NOMID.IRX` / `LIBSD.IRX`), FMV (IPU/MPEG via FFmpeg).
- Memory cards (`%APPDATA%\GoW2Recomp\memcards`).

## Milestone 3: PC enhancements

### Higher internal resolution (4K)
The current GS backend is a CPU rasterizer that draws into a 640×512 PS2
framebuffer, so it can't render above native resolution. Real 4K needs a
**GPU GS renderer**: GS primitives become Vulkan/D3D12 (or OpenGL)
draws into render targets scaled by `internal_resolution_scale`, the way
PCSX2's hardware renderer works. That brings the usual upscaling problems
(half-pixel offsets, post-processing that samples the framebuffer, depth
effects), and each needs a GoW2-specific fix.
`internal_resolution_scale` in the INI is reserved for this.

### FSR
FSR 1 already runs on the final image. Once the GPU renderer exists, FSR
becomes the last step from internal resolution to window size. FSR 2/3
temporal upscaling would need motion vectors the PS2 renderer never produced,
so it is not planned.

### Ultrawide / widescreen
Needs game-side changes as well as presentation: widen the projection matrix
FOV (or patch the camera aspect constant), widen the frustum culling so the
edges don't pop, and fix HUD positions. These are code patches against
the recompiled functions, applied through the game override module and
toggled by `widescreen` in the INI. Presentation then uses `stretch`.

### Higher FPS
`fps_cap` only controls how often the host presents. The game simulates at
the PS2's field rate (50 Hz PAL), so presenting faster shows repeated frames.
Real high frame rates mean finding GoW2's frame-delta / vsync-count logic and
making the simulation step variable (or interpolating), then raising the
VSync tick rate the runtime gives the game. Expect physics, animation and
cutscene timing bugs, all game-specific.
