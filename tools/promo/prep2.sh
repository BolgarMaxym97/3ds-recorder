#!/usr/bin/env bash
# Clips for the 2.0 promo (composition Promo2, 60 fps).
# Input in build/promo2 (copied from the console's SD card, /3ds/recorder/):
#   r3d/20261206_*.r3d       the recordings
#   smooth60/20261206_*.mp4  the same recordings through the converter page with Smooth 60 on (web/, local
#                            build; 3x, 1200x1440): even 60 fps, the frames the console skipped filled in
#   mp4/20261206_*.mp4       the console's own MP4s (only for the "as recorded" side of the Smooth 60 shot)
#   shots/*.bmp              screenshots (Y + SELECT), 400x480
#   banner.webm              the 3D HOME Menu banner, recorded from build/banner3d/index.html (800x480 canvas)
#   tools/resr               realesrgan-ncnn-vulkan v0.2.5.0 (macOS build from the Real-ESRGAN releases)
# Gameplay is upscaled 4x with Real-ESRGAN (realesrgan-x4plus), cached in build/promo2/upscale (a clip is
# upscaled again only when its cut changes); UI clips get a lanczos upscale (sharp text).
# Output: public/clips/v2-*.mp4 (1600x1920, 60 fps), public/banner.wav, public/shutter.wav.
# Usage: tools/promo/prep2.sh [build/promo2 dir]
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
SRC="${1:-$REPO/build/promo2}"
OUT="$HERE/public/clips"
CACHE="$SRC/upscale"
RESR="$SRC/tools/resr"
mkdir -p "$OUT" "$CACHE"

ENC=(-an -c:v libx264 -preset slow -crf 16 -g 30 -pix_fmt yuv420p -r 60)
LANCZOS="scale=1600:1920:flags=lanczos,unsharp=5:5:0.6"
ff() { ffmpeg -nostdin -hide_banner -loglevel error -y "$@"; }
smooth() { echo "$SRC/smooth60/20261206_$1.mp4"; }
# the Smooth 60 file back to the console's 400x480 (it is a 3x nearest-neighbour picture)
BACK="scale=400:480:flags=area,fps=60"
BEAT=0.461538 # one beat of the 130 BPM music, in seconds

# Real-ESRGAN 4x of a 400x480 60 fps cut: esrgan <name> <ffmpeg input args...> -- <filter>
esrgan() {
    local name="$1"; shift
    local args=() filter
    while [ "$1" != "--" ]; do args+=("$1"); shift; done
    filter="$2"
    local key="${args[*]} | $filter"
    if [ ! -f "$CACHE/$name.mp4" ] || [ "$(cat "$CACHE/$name.cut" 2>/dev/null)" != "$key" ]; then
        rm -rf "${CACHE:?}/$name" && mkdir -p "$CACHE/$name/in" "$CACHE/$name/out"
        ff "${args[@]}" -vf "$filter" "$CACHE/$name/in/%05d.png"
        "$RESR/realesrgan-ncnn-vulkan" -i "$CACHE/$name/in" -o "$CACHE/$name/out" -n realesrgan-x4plus -s 4 \
            -m "$RESR/models" -f png >/dev/null 2>&1
        ff -framerate 60 -i "$CACHE/$name/out/%05d.png" "${ENC[@]}" "$CACHE/$name.mp4"
        rm -rf "${CACHE:?}/$name"
        echo "$key" > "$CACHE/$name.cut"
        echo "upscaled $name"
    fi
    cp "$CACHE/$name.mp4" "$OUT/$name.mp4"
}

# Gameplay (Real-ESRGAN)   name  recording  start(s)  length(s)
GAME="
v2-hmk7     144454  12.0  1.2
v2-hsmash   144652  30.0  1.2
v2-hpoke    145213  25.0  1.2
v2-rfr      144652  12.0  4.2
v2-mk7      144454  20.0  1.8
v2-smash    144827  5.0   1.8
v2-poke     145213  22.0  1.8
v2-mk7b     144454  4.0   1.8
"
echo "$GAME" | while read -r name rec start len; do
    [ -z "$name" ] && continue
    esrgan "$name" -ss "$start" -t "$len" -i "$(smooth "$rec")" -- "$BACK"
done

# UI (lanczos)   name  recording  start(s)  length(s)
UI="
v2-design   144037  3.0   4.2
v2-led      144037  22.0  3.2
v2-gallery  144037  45.0  3.2
v2-home     144251  1.0   1.8
"
echo "$UI" | while read -r name rec start len; do
    [ -z "$name" ] && continue
    ff -ss "$start" -t "$len" -i "$(smooth "$rec")" -vf "$BACK,$LANCZOS" "${ENC[@]}" "$OUT/$name.mp4"
    echo "clip $name"
done

# Intro: the screens light up 2 s into the shot (see shots-2x.ts), then the new panel.
ff -t 2.4 -i "$(smooth 144037)" -vf "$BACK,tpad=start_duration=1.9:stop_mode=clone:stop_duration=1,$LANCZOS" "${ENC[@]}" "$OUT/v2-intro.mp4"
echo "clip v2-intro"

# Microphone: the game (Real-ESRGAN) on the top screen, the Microphone settings on the bottom one.
esrgan v2-mictop -t 4.2 -i "$(smooth 145110)" -- "$BACK,crop=400:240:0:0"
ff -i "$OUT/v2-mictop.mp4" -ss 40.4 -t 1.5 -i "$(smooth 144037)" -filter_complex \
    "[1:v]$BACK,crop=400:240:0:240,tpad=stop_mode=clone:stop_duration=3,scale=1600:960:flags=lanczos,unsharp=5:5:0.6[b];[0:v][b]vstack=shortest=1" \
    "${ENC[@]}" "$OUT/v2-mic.mp4"
rm -f "$OUT/v2-mictop.mp4"
echo "clip v2-mic"

# Screenshots: one Luigi's Mansion 2 picture a beat (the hotkey flash lands on each change), Real-ESRGAN once each.
SHOTS="20261205_164854 20261205_164907 20261205_164912 20261205_181254 20261205_181449 20261205_181602 20261205_184225 20261205_184236"
mkdir -p "$CACHE/shots"
LIST="$(mktemp)"
for s in $SHOTS; do
    if [ ! -f "$CACHE/shots/$s.png" ]; then # (Real-ESRGAN reads PNG, not BMP)
        ff -i "$SRC/shots/$s.bmp" "$CACHE/shots/$s.in.png"
        "$RESR/realesrgan-ncnn-vulkan" -i "$CACHE/shots/$s.in.png" -o "$CACHE/shots/$s.png" \
            -n realesrgan-x4plus -s 4 -m "$RESR/models" >/dev/null 2>&1
        rm -f "$CACHE/shots/$s.in.png"
    fi
    printf "file '%s'\nduration %s\n" "$CACHE/shots/$s.png" "$BEAT" >> "$LIST"
done
printf "file '%s'\n" "$CACHE/shots/${SHOTS##* }.png" >> "$LIST"
ff -f concat -safe 0 -i "$LIST" -vf "fps=60,format=yuv420p" "${ENC[@]}" "$OUT/v2-shots.mp4"
rm -f "$LIST"
echo "clip v2-shots"

# Download to the phone: the 2.0 Download screen (a screenshot), held.
ff -loop 1 -t 2 -i "$SRC/shots/20261206_144228.bmp" -vf "fps=60,$LANCZOS,format=yuv420p" "${ENC[@]}" "$OUT/v2-dl.mp4"
echo "clip v2-dl"

# 3D banner on the top screen, the HOME Menu's icons (dimmed) on the bottom one.
ff -ss 0.5 -t 3.2 -i "$SRC/banner.webm" -ss 0.3 -t 3.2 -i "$(smooth 144251)" -filter_complex \
    "[0:v]scale=1600:960:flags=lanczos,fps=60,setsar=1[t];[1:v]$BACK,crop=400:240:0:240,eq=brightness=-0.12:saturation=0.8,scale=1600:960:flags=lanczos,setsar=1[b];[t][b]vstack" \
    "${ENC[@]}" "$OUT/v2-banner.mp4"
echo "clip v2-banner"

# Smooth 60 at real speed: the console's own MP4 as recorded (frames skipped) vs the Smooth 60 version.
ff -ss 8 -t 6 -i "$SRC/mp4/20261206_144454.mp4" -vf "fps=60,$LANCZOS" "${ENC[@]}" "$OUT/v2-mk7raw.mp4"
ff -ss 8 -t 6 -i "$(smooth 144454)" -vf "$BACK,scale=1200:1440:flags=lanczos" "${ENC[@]}" "$OUT/v2-smooth.mp4"
echo "clip v2-mk7raw, v2-smooth"

# Sounds: the banner's own sound, and a short shutter click (the start of the banner sound candidate).
cp "$REPO/build/banner3d/banner.wav" "$HERE/public/banner.wav"
ff -i "$REPO/build/banner3d/shutter.wav" -t 0.28 -af "afade=t=out:st=0.18:d=0.1" "$HERE/public/shutter.wav"
echo "sounds done"
