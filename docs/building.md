# Building from source

[← README](../README.md)

The recorder is a Luma3DS sysmodule (`sysmod/`) plus the control app (`app/`), which carries the sysmodule and the
launcher plugin (`plugin/`) inside. A Docker image with devkitARM, libctru and 3gxtool builds all three:

```sh
docker build -t 3dsrec-dev tools/
tools/dkp.sh plugin make          # plugin/rec3ds-launch.3gx
tools/dkp.sh sysmod make          # sysmod/rec3ds.cxi
tools/dkp.sh app make cia         # app/3ds-recorder.cia and .3dsx
```

The standard build has the paced capture, the space kept ready on the SD card and the rest of the 2.2 pipeline
(`REC_RC=1`, the default in `sysmod/Makefile`). `tools/dkp.sh sysmod make REC_RC=0` builds the older pipeline, only to
compare the two.

| Folder | What |
|---|---|
| `sysmod/` | the recorder: reads the screens and the sound, compresses them (XR32, lossless; C420 for pictures in motion) and writes `.r3d` |
| `app/` | the app: install, settings, gallery, player, the Wi-Fi server for the phone |
| `plugin/` | the launcher plugin for extended-memory games on an Old 3DS (starts the recorder again inside the game) |
| `prep/` | turns an `.r3d` into MP4 (H.264 + AAC) on the console; makes Replay clips into `.r3d` recordings; joins the parts of a recording the recorder paused |
| `web/` | the page the phone opens; also the `.r3d` converter for computers (GitHub Pages, `tools/build-web.py --local`) |
| `codec/` | the screen codecs and the `.r3d` format |
| `tools/` | build helpers, `r3dconv` / `r3d2mp4.sh` (`.r3d` → MP4 on a computer), `r3d2video.py` (high-quality video for YouTube / editing / archiving, [docs/pc-converter.md](pc-converter.md)), Azahar helpers (`tools/azahar/`) |
| `tests/` | host tests, on-device tests and benchmarks |

Inside the bigger parts:

- `sysmod/source/main.c` includes `sysmod/source/parts/*.c` in order (LED, config, files, encoding, audio, capture,
  screenshots, launch on startup, start / stop…): one translation unit, so the per-frame code stays inlined as it
  was. `prep/source/prep.c` and `prep/source/parts/` work the same way. A part is not compiled on its own.
- `app/source/app.c` is the app's frame (SD info thread, worker, routing input and drawing to the screen shown);
  each screen is its own `scr_*.c` (input and both screens' drawing), `widgets.c` the pieces they share,
  `app_int.h` what they share. `fmt.c` (sizes, dates) and the `*_core.c` files are plain C, tested in `tests/host`.
- `codec/include/rec_paths.h` (the files on the SD card) and `config_defaults.h` (config.ini as first written) are
  what the recorder and the app share.
- `web/`: `app.js` (the page's flow), `i18n.js` (texts), `download.js`, `encode.js` (WebCodecs / MediaRecorder),
  `r3d.js` (the `.r3d` reader), `inputs.js`, `smooth.js`.

**Screenshots** for the README (`docs/screenshots/`) of screens that do not need the recorder running (settings,
help, language) come from Azahar: `tools/azahar/azshot.sh capture.png`, then `tools/azahar/az3ds.sh capture.png
out.png` makes the 400 × 480 picture.

## Languages

The app's texts are `app/source/i18n.h` (the keys and English) and one table per language in
`app/source/lang/<code>.c`; the phone page's are `TEXT` in `web/i18n.js`. A new language: its table, an entry in
`LANGS` (`app/source/i18n.c`), a flag in `ui_flag_sized` (`app/source/ui.c`) and a `TEXT` entry, then:

```sh
python3 tools/i18n.py check     # every key, the same placeholders and line breaks as English, every character in its font
tools/make-fonts.sh             # the fonts, cut to the characters the texts use (Japanese, Chinese: Noto Sans JP / SC / TC)
tools/azahar/tour.sh build/tour es   # every screen in that language, as PNGs (the TOUR=1 build, in Azahar)
```

`tools/i18n.py widths <code>` lists the texts that grew most against English, `tools/i18n.py table <code>` puts the
two side by side for a review.
