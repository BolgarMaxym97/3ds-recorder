#!/usr/bin/env bash
# prep/ (.r3d -> MP4, as on the console) on this computer: one slice, two slices (the New 3DS app's
# mp4_threads default) and two slices stopped and resumed (each run gets past a resume point: they
# come every PREP_CKPT frames). Each MP4 must decode whole, with as many video frames as the others and
# its sound. Needs ffmpeg/ffprobe and node (the synthetic recording).
# Usage: tests/prep/run.sh [recording.r3d]   (default: a 30 s synthetic one, both screens with sound)
set -euo pipefail
REPO="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$REPO/build/prep-test"
mkdir -p "$OUT"
make -s -C "$REPO/tests/prep"
IN="${1:-$OUT/synthetic.r3d}"
[ -n "${1:-}" ] || node "$REPO/tests/web/make-r3d.mjs" "$IN" --secs 30 --fps 30 >/dev/null

frames() { ffprobe -v error -select_streams v:0 -count_frames -show_entries stream=nb_read_frames -of csv=p=0 "$1"; }
check() {   # name, host_prep options
    local name="$1"; shift
    rm -f "$OUT/$name".*
    "$REPO/build/host_prep" "$IN" "$OUT/$name" "$@" 2>"$OUT/$name.log" || { cat "$OUT/$name.log"; exit 1; }
    # Preserve VFR ticks. Rounding to the nominal frame rate in the null
    # muxer can collapse distinct timestamps on real two-screen takes.
    ffmpeg -v error -i "$OUT/$name.mp4" -fps_mode passthrough -enc_time_base demux -f null - 2>"$OUT/$name.decode" || true
    [ ! -s "$OUT/$name.decode" ] || { echo "$name: decode errors"; cat "$OUT/$name.decode"; exit 1; }
    local f a
    f=$(frames "$OUT/$name.mp4")
    a=$(ffprobe -v error -select_streams a -show_entries stream=codec_name -of csv=p=0 "$OUT/$name.mp4")
    echo "$name: $f video frames, audio ${a:-none}"
    echo "$f"
}

one=$(check one --threads 1 | tee /dev/stderr | tail -1)
two=$(check two --threads 2 | tee /dev/stderr | tail -1)
resumed=$(check resumed --threads 2 --interrupt 600 | tee /dev/stderr | tail -1)
[ "$one" = "$two" ] && [ "$two" = "$resumed" ] || { echo "frame counts differ: $one / $two / $resumed"; exit 1; }

# A picture that stays (2 s to 4 s) is encoded once more as a sharp key frame, repeats are not encoded;
# the buttons drawn when asked (SELECT held at 1.25 s: its pill in the left strip, x 20, y 410, is white)
STILL="$OUT/held-src.r3d"   # (check removes $OUT/<name>.*)
node "$REPO/tests/web/make-r3d.mjs" "$STILL" --secs 30 --fps 30 --still --inputs --unknown >/dev/null
IN="$STILL"
plain=$(check still --threads 1 | tail -1)
keys=$(check keys --threads 1 --inputs 1 | tail -1)
[ "$plain" -lt 870 ] || { echo "still: $plain frames, the held picture was encoded again and again"; exit 1; }
ktime=$(ffprobe -v error -select_streams v:0 -show_entries frame=pts_time,pict_type -of csv=p=0 "$OUT/still.mp4" |
    awk -F, '$1 > 1.95 && $1 < 2.1 && $2 == "I" { print $1 }' | head -1)
[ -n "$ktime" ] || { echo "still: the held picture (2 s) is not a key frame"; exit 1; }
px() { ffmpeg -v error -ss "$2" -i "$1" -frames:v 1 -f rawvideo -pix_fmt rgb24 - | python3 -c "
import sys
d = sys.stdin.buffer.read(); i = (410 * 400 + 20) * 3
print(d[i], d[i + 1], d[i + 2])"; }
read -r r g b <<< "$(px "$OUT/keys.mp4" 1.3)"
[ "$r" -gt 170 ] && [ "$g" -gt 170 ] && [ "$b" -gt 170 ] || { echo "keys: SELECT not drawn ($r $g $b)"; exit 1; }
read -r r g b <<< "$(px "$OUT/still.mp4" 1.3)"
[ "$r" -lt 60 ] || { echo "still: buttons drawn without --inputs ($r $g $b)"; exit 1; }
! grep -q "SPS/PPS changed" "$OUT/still.log" "$OUT/keys.log" || { echo "the held key frame changed the SPS/PPS"; exit 1; }
read -r r g b <<< "$(px "$OUT/still.mp4" 0.5)"   # the black strip beside the bottom screen stays black
[ "$r" -lt 24 ] && [ "$g" -lt 24 ] || { echo "still: the picture before the held one decodes wrong ($r $g $b)"; exit 1; }
echo "still: $plain frames (key frame at $ktime s), buttons: SELECT drawn"
resumedKeys=$(check keysresumed --threads 2 --inputs 1 --interrupt 600 | tail -1)
[ "$resumedKeys" = "$keys" ] || { echo "buttons, resumed: $resumedKeys frames, $keys without stopping"; exit 1; }

# A replay clip read as it is (.rpl, prep/include/clip.h): the same MP4, byte for byte, as from the
# recording r3d_unwrap makes of it; stopped and resumed too
make -s -C "$REPO/tests/prep" ../../build/host_unwrap
python3 "$REPO/tests/prep/make-rpl.py" "$STILL" "$OUT/replay.rpl"
rm -f "$OUT/replay.r3d"
"$REPO/build/host_unwrap" "$OUT/replay.rpl" "$OUT/replay.r3d"
for inputs in 0 1; do
    IN="$OUT/replay.rpl"; check clipdirect$inputs --threads 1 --inputs $inputs >/dev/null
    IN="$OUT/replay.r3d"; check clipcopy$inputs --threads 1 --inputs $inputs >/dev/null
    cmp "$OUT/clipdirect$inputs.mp4" "$OUT/clipcopy$inputs.mp4" || { echo "a clip's MP4 differs from its recording's"; exit 1; }
done
IN="$OUT/replay.rpl"; a=$(check clipwhole --threads 2 | tail -1); b=$(check clipresumed --threads 2 --interrupt 600 | tail -1)
[ "$a" = "$b" ] || { echo "a clip, resumed: $b frames, $a without stopping"; exit 1; }
echo "replay clip: the MP4 from the .rpl is the same ($a frames)"

# A damaged time (one frame's and one sound record's high byte 0x7F, r3d_format.h r3d_time_damaged):
# the MP4, the clip's copy and the PC converter keep the recording's 8 s (it said 35 minutes before)
DMG="$OUT/damaged-src.r3d"
node "$REPO/tests/web/make-r3d.mjs" "$DMG" --secs 8 --fps 30 --damage >/dev/null
IN="$DMG"; check damaged --threads 1 >/dev/null
grep -q "damaged times: 2" "$OUT/damaged.log" || { echo "damaged: not counted"; cat "$OUT/damaged.log"; exit 1; }
len=$(ffprobe -v error -show_entries format=duration -of csv=p=0 "$OUT/damaged.mp4")
awk -v d="$len" 'BEGIN { exit !(d > 7.5 && d < 8.5) }' || { echo "damaged: the MP4 is $len s, not 8"; exit 1; }
python3 "$REPO/tests/prep/make-rpl.py" "$DMG" "$OUT/damaged.rpl" $(( $(wc -c < "$DMG") / 1024 + 64 )) 0   # the whole of it
rm -f "$OUT/damaged-copy.r3d"
"$REPO/build/host_unwrap" "$OUT/damaged.rpl" "$OUT/damaged-copy.r3d"
end=$(python3 -c "import struct,sys; d=open(sys.argv[1],'rb').read()[-32:]; print(struct.unpack('<I', d[8:12])[0])" "$OUT/damaged-copy.r3d")
[ "$end" -lt 8500000 ] || { echo "damaged: the clip's copy ends at $end us"; exit 1; }
cc -std=c11 -O2 -I"$REPO/codec/include" -o "$REPO/build/r3dconv" "$REPO/tools/r3dconv/r3dconv.c" \
    "$REPO/codec/source/codec.c" "$REPO/codec/source/huff.c" "$REPO/codec/source/inputs.c" -lm
pc=$("$REPO/build/r3dconv" "$DMG" 2>&1 >/dev/null | grep -o "output [0-9]* frames" | grep -o "[0-9]*")
[ "$pc" -lt 260 ] || { echo "damaged: the PC converter made $pc frames"; exit 1; }
echo "damaged times: MP4 $len s, clip copy ends at $end us, PC converter $pc frames"
echo "prep: ok"
