minih264e.h: lieff/minih264 (master, 2026-11-05), CC0 1.0 (LICENSE).
Local change: `__3DS__` added to the little-endian platform list (marked in the file).
Local changes for the ARM11 (marked "3ds-screen-recorder" in the file), the plain C path:
- `copy_wh` copies words instead of bytes;
- `sad_block` sums 4 pixels at a time, with the ARMv6 `USADA8` instruction where it exists
  (`__ARM_FEATURE_SIMD32`); `MINIH264_USADA8_C` forces its C twin (bit-exact checks on a PC).
- `H264E_PROF(stage, statement)` hooks around the stages of a macroblock (`mb_encode`, `mb_write`):
  empty by default; `prep/source/prep.c` times them for its `prep_profile` log.
- Chroma intra prediction no longer forms `NULL + n` for a missing neighbour (undefined behaviour:
  with other inlining the optimizer took a missing neighbour as present and the bytes changed);
  `IS_NULL` there compares the address as a number. Same bytes as before at -O0..-O3 (host, 2026-11-29).
