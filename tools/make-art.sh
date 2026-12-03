#!/usr/bin/env bash
# Builds the control app's fonts and HOME Menu art (run on the Mac; output is committed):
#   app/romfs/font/*.bcfnt   tools/make-fonts.sh (Inter, Noto Sans JP/SC/TC: the texts' characters)
#   app/assets/icon.png (48x48), app/assets/banner.wav, banner.bnr (the 3D banner: tools/banner3d)
#   app/assets/logo.bcma.lz   the CIA's launch splash (tools/logo.py), signed with the HOME Menu's
#                             key from HOME_MENU_CODE (3DS UA's dump); skipped without the dump
# Needs: Google Chrome (renders the SVGs in app/assets/art), Python with fontTools
# (FONT_PY, default: 3ds-ua-hub's venv) and docker image 3dsrec-dev (mkbcfnt).
# tools/make-art.sh banner: the banner and its sound only (Chrome and python3 are enough).
set -euo pipefail
REPO="$(cd "$(dirname "$0")/.." && pwd)"
APP="$REPO/app"
FONT_PY="${FONT_PY:-$REPO/../3ds-ua-projects/3ds-ua-hub/.venv/bin/python}"
HOME_MENU_CODE="${HOME_MENU_CODE:-$REPO/../3ds-ua-projects/3ds-ua/work/0004003000009802/code.bin}"
CHROME="${CHROME:-/Applications/Google Chrome.app/Contents/MacOS/Google Chrome}"
TMP="$REPO/build/art"
mkdir -p "$TMP" "$REPO/build/fonts" "$APP/romfs/font"

render() { # html, width, height, out: a PNG with a transparent background
    "$CHROME" --headless=new --disable-gpu --hide-scrollbars --default-background-color=00000000 \
        --window-size="$2,$3" --virtual-time-budget=3000 --screenshot="$4" "file://$1" 2>/dev/null
}

banner() { # the model's texture atlas (Inter from build/fonts), the sound, both packed with the model
    [ -f "$REPO/build/fonts/Inter-800.ttf" ] || { echo "no build/fonts/Inter-800.ttf: run tools/make-fonts.sh"; exit 1; }
    python3 "$REPO/tools/banner3d/models.py" "$TMP/atlas.html"
    render "$TMP/atlas.html" 256 256 "$TMP/atlas.png"
    python3 "$REPO/tools/banner3d/sounds.py" "$APP/assets/banner.wav"
    python3 "$REPO/tools/banner3d/build.py" "$TMP/atlas.png" "$APP/assets/banner.wav" "$APP/assets/banner.bnr"
    python3 "$REPO/tests/host/test_banner.py"
}
if [ "${1:-}" = banner ]; then
    banner
    exit
fi

# fonts: only the characters the texts use (tools/make-fonts.sh)
"$REPO/tools/make-fonts.sh"

render "$APP/assets/art/icon.html" 48 48 "$APP/assets/icon.png"
banner
# launch splash: makerom's stock logo from a throwaway CIA, reworked and signed (as 3ds-ua-hub)
if [ -f "$HOME_MENU_CODE" ]; then
    mkdir -p "$REPO/build/logo"
    "$REPO/tools/dkp.sh" app make cia-stock
    "$FONT_PY" "$REPO/tools/logo.py" render "$REPO/build/logo/stock.cia" "$REPO/build/fonts/Inter-800.ttf" "$REPO/build/logo"
    "$REPO/tools/dkp.sh" . sh -c 'for n in waves logo; do tex3ds -f etc1 -q high -z none -r -o build/logo/$n.etc1 build/logo/$n.png || exit 1; done'
    "$FONT_PY" "$REPO/tools/logo.py" pack "$REPO/build/logo" "$HOME_MENU_CODE"
    cp "$REPO/build/logo/logo.bcma.lz" "$APP/assets/logo.bcma.lz"
else
    echo "no $HOME_MENU_CODE: the CIA keeps makerom's homebrew splash"
fi

ls -la "$APP/assets/icon.png" "$APP/assets/banner.wav" "$APP/assets/banner.bnr" "$APP/assets/logo.bcma.lz" "$APP/romfs/font"
