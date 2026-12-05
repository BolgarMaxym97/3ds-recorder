#!/usr/bin/env bash
# Mutation fuzzing of the recording readers, with AddressSanitizer + UBSan: the console's MP4 (prep, from a
# .r3d and a .rpl), r3d_unwrap (a clip's copy) and the PC converter (r3dconv). The seeds: a codec-encoded
# .r3d (tests/pcconv/make_r3d), a synthetic one with voice, buttons and unknown records, a clip made of it.
# A new crash, sanitizer report or hang is saved in build/fuzz/crash and printed. Part of the release
# checklist (minutes): any NEW line is a bug.
# Usage: tests/fuzz/run.sh [runs, default 800] [seed, default 1]
# Needs clang or gcc with -fsanitize, node, python3.
set -euo pipefail
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
W="$REPO/build/fuzz"
mkdir -p "$W"
AAC="$REPO/third_party/vo-aacenc"
SAN="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer"
INC="-I$REPO/prep/include -I$REPO/codec/include -I$REPO/tools/r3dconv -I$REPO/third_party/minih264 -I$AAC/aacenc/inc -I$AAC/aacenc/basic_op -I$AAC/common/include"
cc $SAN -DPREP_PLAIN_C -w $INC "$REPO/tests/prep/host_prep.c" "$REPO/prep/source/prep.c" "$REPO/prep/source/clip.c" \
    "$REPO"/codec/source/*.c "$AAC"/aacenc/src/*.c "$AAC"/aacenc/basic_op/*.c "$AAC/common/cmnMemory.c" -lm -lpthread -o "$W/prep_asan"
cc $SAN -w $INC "$REPO/tests/prep/host_unwrap.c" "$REPO/prep/source/unwrap.c" "$REPO/prep/source/clip.c" -o "$W/unwrap_asan"
cc $SAN -std=c11 -w -I"$REPO/codec/include" "$REPO/tools/r3dconv/r3dconv.c" "$REPO/codec/source/codec.c" \
    "$REPO/codec/source/huff.c" "$REPO/codec/source/inputs.c" -lm -o "$W/r3dconv_asan"
cc -std=gnu11 -O2 -w -I"$REPO/codec/include" "$REPO/tests/pcconv/make_r3d.c" "$REPO/codec/source/codec.c" -lm -o "$W/make_r3d"
"$W/make_r3d" "$W/pc.r3d" >/dev/null
node "$REPO/tests/web/make-r3d.mjs" "$W/voice.r3d" --secs 3 --fps 30 --voice --inputs --unknown >/dev/null
python3 "$REPO/tests/prep/make-rpl.py" "$W/voice.r3d" "$W/pc.rpl" >/dev/null
python3 "$REPO/tests/fuzz/fuzz.py" "$W" "${1:-800}" "${2:-1}"
