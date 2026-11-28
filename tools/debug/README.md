# Debug scripts

Small Python helpers for reading guest RAM dumps. They contain no game data;
they read dumps you produce locally with `GOW2_RAMDUMP=1` (written next to the
executable as `ramdump_<seconds>.bin`, 32 MB each, ignored by git).

| Script | Use |
|--------|-----|
| `ram.py` | `Ram(path)`: read words, floats, C strings and hex dumps from a RAM dump |
| `as.py <dump> <movie_hex> <ip_hex>...` | Disassemble the game's compact ActionScript (UI scripts). `movie` is the movie object whose `+0x2C` holds the string pool |
| `jtcheck.py <elf> <generated.cpp> <jr_pc> <table_va> <count>` | Check that every target of a `jr` jump table has a label in the recompiled function |
| `gstrace.py gs_trace.txt [n]` | Fold a `PS2X_GS_TRACE` log into draw passes (state, primitive count, position and texture-coordinate bounds) |
| `gsvram.py <dump> <out.png> <bp> <bw> <psm> <w> <h> [rgb|a|z]` | Decode a render target from a `PS2X_GS_VRAMDUMP` GS memory dump to PNG |
| `vudis.py vu1_code.bin [start_hex] [count]` | Disassemble VU micro code (upper and lower); also importable to decode `PS2X_VU1_EXEC_TRACE` logs |
| `find_folded_functions.py <generated_dir> [config.toml]` | Find functions the analyzer merged into the one before them (only reached through pointers); prints `entry_points` lines |
| `framestats.py frames.csv [--from S] [--to S]` | Frame-time percentiles, worst frames and misses of the 60 fps budget from a `GOW2_FRAMELOG` run |

Example, from `install/`:

```powershell
python ..\tools\debug\as.py ramdump_06.bin 1ff6f40 1ff7404
```
