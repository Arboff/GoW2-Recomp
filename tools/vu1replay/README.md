# vu1replay: offline VU1 microprogram replay

Re-runs one captured VU1 program with the game's VU1 interpreter and prints
every triangle that XGKICK sends to the GS, with each vertex's Q and ADC bit.

1. Capture from the game. After `<seconds>`, the first VU1 run whose output
   matches the mode is saved (`vu1_zw*` files in the working directory):

   ```
   PS2X_VU1_ZEROW_DUMP=<seconds>
   PS2X_VU1_ZEROW_MODE=behind    (at least 4 drawn triangles entirely behind the camera)
   ```

2. Build the tool after building the game, then replay:

   ```
   tools\vu1replay\build.bat
   build\vu1replay\vu1replay.exe capture_dir [--flags 0xNNNN]
   ```

`--flags` overrides the batch's draw-flags word, to test other microprogram
paths (for example, the near-plane clipper). Set `PS2X_VU1_EXEC_TRACE=0,2`
to log every instruction pair to `vu1_exec.txt`.

Captures contain game data: never commit them.

## Checking the VU1 recompiler

The game can run every VU1 program twice, recompiled and interpreted, and compare registers, VU memory and
XGKICK output:

```
PS2X_VU1_VERIFY=1         report mismatches ([vu1verify] lines in the log)
PS2X_VU1_VERIFY_DUMP=1    also save the first 24 failing runs as vu1mm_NN.bin
```

Then replay a saved case. It prints the first recompiled block after which the two disagree, and writes the
VU1 code image to `<case>.code.bin` for `tools/debug/vudis.py`:

```
build\vu1replay\vu1replay.exe --diff vu1mm_00.bin
```

`PS2X_VU1_JIT=0` turns the recompiler off. Saved cases contain game data: never commit them.
