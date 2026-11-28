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
| VU1 recompiler (Windows x64) | working; matches the interpreter on random programs and in game (see VU1 recompiler) |
| GPU renderer (paraLLEl-GS, optional) | working through the intro and first-level combat (see GPU renderer) |
| Frame rate | 18-21 FPS in combat with the GPU renderer (about 4 with software); the game thread is the limit |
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

25. **`sceIpuInit` ran another game's code.** ps2recomp's stub called
    `setD4_CHCR` at a hard-coded address, `0x126428`, taken from some other
    game. In GoW2 that is the middle of a drawing routine, so when the movie
    player set up the IPU after New Game, that routine ran with leftover
    registers and corrupted the display list being built: the frame's FINISH
    block got a garbage length and the DMA chain ran off into data. The
    software front end survived it (it parses each packet on its own);
    paraLLEl-GS kept reading the junk and swallowed every later FINISH, so
    the game froze after difficulty select. The stub now writes D4_CHCR
    itself, as libipu does.

    How it was found: VIF command history → the DMA tag walk (tag #1035 had
    length 37,559) → `GOW2_WATCH` on the packet builder's write pointer, with
    its guest registers per write (`GOW2_WATCH_HISTORY`) → the pointer was
    moved by code running on the runtime's callback stack → the callback log
    showed an HLE call to `0x126428`.

    Same class, still open: the `sceMpegCreate`/`Reset`/`ClearRefBuff` stubs
    write libmpeg globals at another game's addresses. In GoW2 those are all
    inside game code, where nothing reads them as data, so it does no harm
    for now. Distrust any fixed guest address in a ps2recomp stub.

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
`PS2X_IRQ_LOG`, `PS2X_GUEST_MALLOC_LOG`, `GOW2_WATCH` (memory write
watchpoint; with a match word, `GOW2_WATCH_HISTORY=<n>` prints the last n
writes with guest pc and registers), `GOW2_GPU_LOG` (GPU renderer GIF-path
checks), `GOW2_FRAMELOG` (frame times), `GOW2_PROFILE` (sampling
profiler), `PS2X_GS_THREADS=1` (serial GS rasterization), `PS2X_GS_ASYNC=0`
(draw on the EE thread), `PS2X_MTVU=0` (VIF1, VU1 and the GIF on the EE
thread), `PS2X_MTVU_LOG=1` (every few seconds: graphics-thread load and where
the EE thread waited for it), and for frame generation `GOW2_FRAMEGEN`
(`off`/`2x`/`3x`/`max`), `GOW2_FPS_CAP`, `GOW2_FRAMEGEN_LOG` (per picture:
time on screen, game time advanced, delay), `GOW2_PRESENTLOG` and
`GOW2_FRAMEGEN_DUMP=<folder>` (saves sample frames; each save stalls
~0.3 s).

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

### Combat with the VU1 recompiler (2026-11-28, same machine, dev build)

225-255 ms per frame (F3 monitor, average of the last 120 frames). The older
"about 2 FPS" came from the monitor's coarse counter (fixed since), so don't
compare the two numbers directly. `GOW2_PROFILE=400,40`:

- **GS thread: 100% busy.** `DrawSprite` (mostly full-screen effect passes)
  ~51%, `DrawTriangle` ~26%, texture uploads ~16%; page tracking (`spanMask`,
  `anyPage`) is ~15%. These overlap.
- **Game thread: blocked 78% of the time** in `GSCpuBackend::Enqueue`
  waiting for room in the GS queue. Its own work is about 50 ms per frame:
  roughly 19 ms game code, IOP and other, 11 ms VU1, 10 ms VIF1 unpacking and
  10 ms GIF decoding. VU1 may be undercounted: the recompiled code has no
  unwind data, so the profiler can't walk through it.

So the order is: a GPU GS renderer, then VU1 + VIF1 on their own thread. With
both, each thread would have roughly 20 ms of work per frame in this scene.
That is an estimate from one profiled scene in the dev build, not a
measurement.

## GPU renderer (paraLLEl-GS)

`port/src/gs_gpu.cpp` is a `GSRasterBackend` that consumes the raw GIF stream
(`UsesRawGif`): the runtime passes it every packet per GIF path, register
writes made by HLE stubs, and routes SIGNAL/FINISH/LABEL back from it. In
that mode the runtime turns off the shortcuts that write GS memory directly,
and VIF1 passes split PATH2 IMAGE data through unwrapped. Presentation
copies paraLLEl-GS's scanout back to the CPU and shows it in the existing
window. Setup: `tools/pgs_probe/README.md`; build with
`-DGOW2_PARALLEL_GS=ON`; select with `renderer = gpu` or `GOW2_RENDERER=gpu`.

It differs from the software front end in one important way: it keeps each
GIF path's position across packets, so a malformed packet desynchronizes
everything after it (the software front end parses each packet on its own).
`GOW2_GPU_LOG=1` reports packets that leave a path in the middle of a tag.

Not yet done: its own thread (its CPU work, about 12% of the game thread,
runs on the game thread), higher internal resolution (SSAA), mipmaps are
handled by paraLLEl-GS, `ClearFramebuffer` and single-pixel VRAM writes from
HLE stubs are unimplemented or slow (GoW2 uses neither in the tested parts).

## VU1 recompiler

`ps2xRuntime/src/lib/vu/ps2_vu1_jit.cpp` translates VU1 microprograms to
x86-64 at run time (GoW2 swaps overlay code, so ahead-of-time translation
doesn't fit), cached by a hash of the 16 KB code image. It keeps the
interpreter's pipeline timing (stalls, MAC/clip flag latency, Q and P,
XGKICK progress) and all four MAC flag nibbles. Images that read the status
flags, or put a branch or E bit in a delay slot, stay interpreted (GoW2 has
none), as does any run with a reduced cycle budget or a VU1 debug switch.

- `PS2X_VU1_JIT=0` turns it off.
- `PS2X_VU1_VERIFY=1` runs each program through both and reports differences;
  `PS2X_VU1_VERIFY_DUMP=1` saves failing runs for `vu1replay --diff`
  (see `tools/vu1replay`).
- `ps2x_tests` compares 4,000 random programs; `PS2X_VU1_FUZZ=<n>[,<seed>]`
  runs more and shrinks any failure.

What the comparisons found, all fixed:

- The overflow flag matters: GoW2's back-face test compares the whole MAC
  register with `FMEQ`, and its cross product overflows on far off-screen
  vertices.
- A multiply-add must take sign, saturation and underflow from the exact
  result, as the interpreter does.
- Interpreter bugs: an upper result "written" to vf0 reached the lower
  instruction; `OPMSUB`/`OPMULA` only waited for the lanes they write; it ran
  without flush-to-zero; release builds (`/fp:fast`) could fuse VU
  multiply-adds into one rounding.

Open: register unwind data for the recompiled code (for the profiler, and so
an exception inside a helper can unwind).

### Combat with the GPU renderer (2026-11-28, same machine, dev build)

47-56 ms per frame (18-21 FPS). The game thread is 88-100% busy; the process
uses about 1.2 of 24 threads. Game thread, `GOW2_PROFILE=150,40`:

- `sceDmaSend` -> VIF1 is ~63%: VU1 programs ~39% of the thread, including
  XGKICK into paraLLEl-GS (~15%), and `processVIF1Data` itself (UNPACK,
  handled one lane at a time) ~18%.
- The rest: game code, EE timers (`advanceEeTimers` ~4%), the IOP.

Next: a faster UNPACK, then VU1 + VIF1 on their own thread, then the GPU
renderer's CPU work on another.

## Target: solid 60 in gameplay (set 2026-11-28)

Judge it on every frame, not averages: `GOW2_FRAMELOG=<file>` records each
game frame's time, and `tools/debug/framestats.py` reports percentiles, the
worst frames and how many miss 16.7 ms.

- Baseline, GPU renderer, two minutes of first-level combat: median 46.4 ms,
  99th percentile 54.0, worst 59.4; every frame misses 16.7 ms. No large
  spikes during gameplay yet; the problem is the steady cost.
- A fast VIF1 UNPACK path (no mask, no ROW add, CL >= WL) cut the still
  combat-tutorial scene from 45.9-46.4 ms to 38.9-40.4 ms (one other fast run
  read 50.7 and is treated as an outlier). `PS2X_VIF_SLOW_UNPACK=1` turns it
  off. Compare runs on a still scene: the game advances per frame, so a faster
  build reaches different scenes by the same wall-clock time.
- Remaining main-thread costs in combat: VU1 and XGKICK into paraLLEl-GS
  (~46% inclusive, paraLLEl-GS itself ~12%), the DMA chain copy (~7%), and
  scheduler checkpoints and EE timers (~9%). Next: VU1 + VIF1 on their own
  thread, then paraLLEl-GS on another; then those two costs and a release
  (LTO) build.

### Graphics thread (MTVU)

VIF1 unpacking, VU1 and the GIF paths (with the GPU renderer's CPU work) run
on their own thread (`ps2_graphics_thread.cpp`; `PS2X_MTVU=0` turns it off).

- A DMA kick copies the chain or the source range, queues it and reports the
  channel done at once, so the guest may reuse its buffers. VIF0 stays on the
  EE thread. The queue is limited to 8 kicks or 64 MB.
- The EE waits for the thread only where both touch the same state: VU1 memory
  access, VIF1 register writes, `GIF_CTRL` reset, direct VIF1/GIF input, the
  GS library calls that draw or read back (`sceGsSyncPath`,
  `sceGsExecStoreImage`, register pairs, clears) and memory reset.
  `sceGsSyncPath(1)` reports VIF1 busy while work is queued.
- With the VU0 FBRST D/T break bits set, kicks run on the EE thread, so a VU1
  break can still be reported in VPU_STAT. The VIF1 trace and history dumps
  also keep graphics on the EE thread.
- SIGNAL/FINISH from the thread reach the guest through the scheduler's event
  queue. GoW2 sends two chains per frame: a small one it waits for at once
  (`0x14E350`, about 0.3 ms) and the frame itself (`0x14DDC8`, about 25 ms of
  VIF1/VU1/GIF work in combat), whose FINISH it only waits for at the start of
  the next frame (`0x186C00`). So game logic for the next frame runs while
  this one is drawn.
- Interrupts posted by the thread arrive at arbitrary points, which exposed a
  ps2recomp bug. `dispatchGuestBranch` took a callee that left `ctx->pc` at
  the call target for one that returned without setting it. But a recursive
  call paused just before entering the same function again leaves exactly
  that address. The caller then ran on with the inner stack frame. In GoW2's
  nested UI movies (`0x154408` <-> `0x1549C8`) the epilogue loaded a zero
  return address and the main thread exited, so the picture froze. The
  runtime now counts scheduler pauses and treats a call in which one happened
  as paused (regression test in `ps2_runtime_expansion_tests.cpp`).

**With the graphics thread** (2026-11-28, GPU renderer, dev build; one run
each, same fight but not the same moment, so approximate):

- Combat after the tutorial, 28 s: without it median 38.2 ms (26 fps, no frame
  under 33.3 ms); with it median 33.5 ms, mostly a steady 30 fps, about 5% of
  frames at 50 ms.
- A 100 s combat stretch with it averaged 30.6 ms; lighter moments run at
  60 fps. No crashes or stuck GS interrupts in the 215 s run after the pause
  fix. The EE never had to wait for the thread (`PS2X_MTVU_LOG`).
- Frame times snap to 16.7 or 33.3 ms. The game's pacing (`0x186B30`) only
  adds its own wait for the next vblank when bit 2 of `[0x2D7A70]` is clear,
  and it read 5 (set). The likely cause is the runtime, **not yet verified**:
  while the game spins waiting for FINISH, emulated time runs ahead, the
  scheduler sleeps until the next vblank, and the delayed GS interrupt poll
  can't run until then. Changing it would raise the raw frame rate in combat
  but make frames uneven; a steady 30 suits frame generation.

**Game speed at 60.** GoW2 computes its time step at `0x189ED8` as the larger
of the vblank count and the timer-measured time, both in 50 Hz frames
(timer ticks / 115.2, clamped to 1..4 frames), divided by 50. Each step is
therefore at least 20 ms, so at a true 60 fps it would run 20% fast. A 60 Hz
patch must change 115.2 to 96.0 (`0x189FD8`) and 50.0 to 60.0 (`0x18A030`),
then check cutscenes and audio sync. (At today's frame rates the game
probably runs in slow motion: the vblank counter ticks once per game frame.
Not verified.)

## Frame generation (2026-11-28)

`port/src/frame_gen.cpp`, our own GLSL passes on the presentation side. DLSS
and FSR frame generation need per-pixel motion vectors and depth, which a PS2
game doesn't produce, so motion is estimated from the finished frames:
bilateral block matching on a luma pyramid (1/16 to 1/2 size), a 3x3 median
after each level, and a blend that shows the nearer real frame where the two
warped samples disagree. Edges that stay in place in both frames (the HUD,
which is see-through over the moving scene) are never moved; without that the
orb counter and health bar smeared.

- **New-frame signal:** the display address never changes
  (`DISPFB1 = 0x80000009088`). The small chain at `0x14E350` copies each
  finished frame into it, and `0x14DDC8` (next frame's send) runs right after,
  so the port hooks `0x14DDC8`.
- **Pacing:** the first design guessed each game frame's duration from the one
  before, so every late frame (about 1 in 6 in combat takes 50 ms) left a gap.
  Now the screen follows the game a short, adaptive time behind and makes each
  picture for that moment, with a small nudge so real frames land exactly on a
  picture.
- **Measured** (first-level combat, 36 s, dev build, 144 Hz monitor): at
  `fps_cap = 60` with 3x, 60.0 pictures/s, gaps 16.2-17.3 ms, no repeated
  motion, about 45 ms behind the game. At 144 with `max`, 144.0 pictures/s with
  vsync (no refresh missed) and motion advancing one refresh per picture (95th
  percentile error 0.2 ms).
- On a 144 Hz monitor, 60 pictures/s can't be spread evenly (each stays 2 or 3
  refreshes). Use `fps_cap = 144`, a 120 Hz monitor mode, or G-Sync/VRR.
- Input delay: controls still respond at the game's own frame rate, plus the
  playback delay.
- One test run had ~45 ms stalls of the display thread about once a second;
  later runs had none. Cause unknown.
- **Playtest:** at 144 it is too blurry (about four of five pictures are
  generated). Ideas: raise the real frame rate first; sharper warping where
  the motion estimate is confident; fewer generated pictures per game frame
  at high output rates.
- Other known issues from playtesting: audio cuts out; cutscenes don't play.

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

The ps2recomp test suite passes completely (529/529). The two GS tests that
used to differ by a pixel between parallel and serial rasterization pass since
the fill-rule fix: shared-edge pixels were drawn twice, in band order.

## Milestone 1: boot to gameplay (reached 2026-11-28)

Remaining from this milestone:

1. Performance: a GPU GS renderer, then VU1 on its own thread (see
   Profiling). The VU1 recompiler is done.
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

- Performance. GoW2 is VU1-heavy (now recompiled); the software GS is the
  main limit.
- Audio (SPU2 via `989NOMID.IRX` / `LIBSD.IRX`), FMV (IPU/MPEG via FFmpeg).
- Memory cards (`%APPDATA%\GoW2Recomp\memcards`).

## Milestone 3: PC enhancements

### Higher internal resolution (4K)
Both renderers draw at the PS2's native resolution into a 640x512 host
frame. paraLLEl-GS (see GPU renderer above) also supports 2x-16x
supersampling with a higher-resolution scanout; wiring that up, with a larger
host frame, is the route to a sharper picture. Whether it reaches true 4K is
unverified. `internal_resolution_scale` in the INI is reserved for this.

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
