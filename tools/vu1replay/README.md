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
