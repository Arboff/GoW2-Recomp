# insncheck: instruction translation checker

Checks ps2recomp's EE instruction translations against an independent
reference model, without running the game.

1. `gen_cases.cpp` runs ps2recomp's real decoder and code generator over
   random encodings of every register-only and load/store EE instruction:
   ALU, HI/LO, SA, MMI, FPU, VU0 macro, and aligned and unaligned loads and
   stores (271 forms). It writes one C++ function per encoding (`cases.inc`).
2. `run_cases.cpp` compiles those functions with the runtime headers (same
   optimisation flags as the game), runs each on random register states and a
   random 1 KB RAM window, and records before/after snapshots.
3. `check.py` recomputes every result with a reference model written from the
   EE Core Instruction Set Manual and the VU manual, and lists the
   instructions that disagree with an example.

```
tools\insncheck\build_and_run.bat [encodings_per_op] [trials_per_case]
```

It needs the ps2recomp tools build (`external/ps2recomp/out/tools`),
VS 2022 and Python 3 with numpy. Output goes to `build/insncheck/`.

Floats are compared with a tolerance scaled by the operands: the PS2 rounds
toward zero and the host rounds to nearest, so the last bit may differ. The
checker looks for wrong lanes, operands and operations, not 1-ulp
differences. ps2recomp's own float tests (`ps2_float_semantics_tests.cpp`,
hardware vectors) cover exact rounding and overflow.

First run (2026-11-28) found, all now fixed in `patches/ps2recomp`:
- LQ/SQ/LQC2/SQC2 did not force 16-byte alignment (the EE ignores the low
  four address bits; GoW2 has ~44,000 of these instructions).
- MOVZ/MOVN copied all 128 bits instead of the low doubleword.
- PABSW/PABSH read rs instead of rt and did not saturate.
- PREVH reversed all eight halfwords instead of each doubleword's four.
- PSLLH/PSRLH/PSRAH did not mask the shift amount to 4 bits.
- PSLLVW/PSRLVW/PSRAVW had swapped operands and the wrong lanes.
- PMULTW/PMADDW/PMSUBW used an unsigned multiply; with PMULTUW/PMADDUW,
  PDIVW/PDIVUW, PMADDH/PMSUBH/PHMADH/PHMSBH and PMTHI/PMTLO the 128-bit HI/LO
  handling was wrong. These are now shared runtime helpers (`ps2_mmi::`).
- CVT.W.S rounded to nearest instead of truncating.
- VU0 DIV/SQRT/RSQRT: RSQRT ignored fs, negative inputs and division by zero
  were wrong.
- VIADD/VISUB/VIAND/VIOR/VIADDI/VMTIR wrote to vi0.
