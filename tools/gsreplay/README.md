# gsreplay: offline GS frame replay

Replays a GS command capture through the same frontend and CPU rasterizer as
the game. A frame that takes minutes of play to reach replays in seconds, so
rendering bugs can be isolated by switching features off one at a time.

1. Record from the game. Each capture starts at the first display flip after
   `<seconds>` and covers `<flips>` flips (default 1):

   ```
   PS2X_GS_RECORD=<seconds>[,<flips>[,<file>]][;<seconds>,...]
   ```

2. Build the tool after building the game, then replay:

   ```
   tools\gsreplay\build.bat
   build\gsreplay\gsreplay.exe capture.bin out_dir [options]
   ```

The options are listed at the top of `gsreplay.cpp`: per-feature switches
(`--no-tex`, `--no-ztest`, `--no-blend`, `--no-fog`, ...), primitive ranges,
`--stats`, `--describe N`, `--serial`, `--cull-behind` and `--cull-crossing`.
The tool also prints how many perspective triangles have negative Q on every
vertex. Level geometry drawn that way is usually behind the camera, but treat
the count as a hint only: GoW2 draws Kratos's skinned mesh with negative Q,
and removing it with `--cull-behind` removes him. Output images are PPM files.

Captures contain game graphics: never commit them.
