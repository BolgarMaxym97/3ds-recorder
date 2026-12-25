/*
 * The app's texts. STRINGS lists every key with its English text (the default and the fallback);
 * each other language is a table in lang/<code>.c, where a key left out shows its English text
 * (tools/i18n-check.mjs fails on one). Chosen in the language list (first run, Settings →
 * Language) and kept in config.ini as lang=<code> (LANGS).
 */
#ifndef I18N_H
#define I18N_H

#include <stdbool.h>

#define STRINGS(X) \
    X(S_STATE_READY, "Ready to record") \
    X(S_STATE_RECORDING, "Recording · %s") \
    X(S_STATE_SAVING, "Saving…") \
    X(S_STATE_OFF, "Recorder is off") \
    X(S_STATE_STARTING, "Starting…") \
    X(S_STATE_STOPPING, "Stopping…") \
    X(S_STATE_ERROR, "Recorder error") \
    X(S_PILL_ON, "Recorder on") \
    X(S_PILL_OFF, "Off") \
    X(S_PROFILE, "Profile") \
    X(S_PROFILE_STD, "Standard") \
    X(S_FPS, "Frame rate") \
    X(S_TARGET, "target") \
    X(S_SCREENS, "Screens") \
    X(S_BOTH, "Both") \
    X(S_TOP, "Top") \
    X(S_BOTTOM, "Bottom") \
    X(S_SOUND_ON, "sound on") \
    X(S_SOUND_OFF, "sound off") \
    X(S_SD_FREE, "SD free") \
    X(S_MINUTES, "≈ %u min") \
    X(S_FRAMES, "Frames") \
    X(S_SKIPPED, "skipped %u") \
    X(S_FILE, "File") \
    X(S_LAST, "Last recording") \
    X(S_NO_RECORDINGS, "No recordings yet") \
    X(S_N_REC_ONE, "%u recording") \
    X(S_N_REC_FEW, "%u recordings") \
    X(S_N_REC_MANY, "%u recordings") \
    X(S_NO_RECORDINGS_HINT, "In a game or HOME press %s") \
    X(S_WHOLE_CONSOLE, "The whole console is recorded") \
    X(S_WHOLE_CONSOLE_BODY, "Games, HOME, applets and switching between them go into one file. Stop with the hotkey or the button below. The LED breathes red while recording.") \
    X(S_TILE_RECORDER, "Recorder") \
    X(S_TILE_STOP, "Stop recording") \
    X(S_TILE_STOP_SUB, "Saved; the LED blinks green twice") \
    X(S_TILE_GALLERY, "Gallery") \
    X(S_TILE_PHONE, "Download") \
    X(S_TILE_SETTINGS, "Settings") \
    X(S_TILE_HELP, "Help") \
    X(S_LANG_CONTINUE, "Continue") \
    X(S_LANG_CHOOSE, "Choose your language") \
    X(S_GUIDE_OF, "How to use · %d of %d") \
    X(S_GUIDE_NEXT, "Next") \
    X(S_GUIDE_DONE, "Got it") \
    X(S_GUIDE_SKIP, "Skip") \
    X(S_GUIDE_OPEN, "How to use") \
    X(S_G1_TITLE, "Record anything") \
    X(S_G1_BODY, "In a game, in HOME, anywhere: press %s. The whole console is recorded, both screens and sound. The LED breathes red while it records.") \
    X(S_G2_TITLE, "Stop") \
    X(S_G2_BODY, "Press %s again. The recording is saved to the SD card and the LED blinks green twice.") \
    X(S_G3_TITLE, "Watch and download") \
    X(S_G3_BODY, "Open the Gallery: A plays a recording, Y downloads it to a phone over Wi-Fi through a QR code. Or take it straight from the SD card in a computer: /3ds/recorder/recordings (a converted recording has its MP4 next to it). While this app is open, the console converts recordings into small MP4 videos in the background (or only the one you download: Settings → App → Convert To MP4).") \
    X(S_G4_TITLE, "After turning the console on") \
    X(S_G4_BODY, "Open this app once: the recorder starts by itself and keeps running after you leave the app. When it is ready, the LED glows blue for a moment. When the console is turned off or restarts (leaving System Settings or starting a DS or GBA game restarts it), the recorder stops and a recording is saved: open this app again then. Or switch on Settings → Recorder → Launch On Startup: the recorder then starts with the console.") \
    X(S_TILE_HELP_SUB, "LED, hotkeys") \
    X(S_TILE_SETTINGS_SUB, "App, language") \
    X(S_START_STOP, "Start / stop:") \
    X(S_MSG_STARTED, "Recorder started: the LED glows blue.") \
    X(S_MSG_STOPPED, "Recorder stopped.") \
    X(S_MSG_STOP_FAILED, "The recorder did not stop.") \
    X(S_MSG_START_FAILED, "Could not start the recorder (%s, %08lX).") \
    X(S_DELETING, "Deleting…") \
    X(S_MSG_SYSTEM_STOP, "Recording of %s stopped because the console restarted or turned off (System Settings restart it on exit). It is saved.") \
    X(S_MSG_GAME_STOP, "Recording of %s is saved. On Old 3DS a game that needs extra memory restarts the console when it closes, and the recording stops there.") \
    X(S_MSG_CUT_KEPT, "A cut-off recording could not be repaired. Its file stays on the SD card, in the recordings folder (.cut).") \
    X(S_MSG_RECOVERED, "Recording of %s was cut off (power or a crash): what reached the card is saved.") \
    X(S_MSG_SOON, "This comes in a later update.") \
    X(S_FR_EYEBROW, "Checks before recording") \
    X(S_FR_ALMOST, "Almost ready") \
    X(S_FR_LUMA, "Luma3DS") \
    X(S_FR_LUMA_OK, "v%lu.%lu · supported") \
    X(S_FR_LUMA_UNKNOWN, "not detected") \
    X(S_FR_LUMA_OLD, "v%lu.%lu · 13.2 or newer needed") \
    X(S_FR_OPTION, "Luma: external modules") \
    X(S_FR_ON, "on") \
    X(S_FR_OFF, "off") \
    X(S_FR_MODULE, "Recorder module") \
    X(S_FR_MODULE_OK, "installed") \
    X(S_FR_MODULE_UPDATE, "will be updated") \
    X(S_FR_MODULE_MISSING, "will be installed") \
    X(S_FR_RUNNING, "Recorder running") \
    X(S_FR_RUNNING_NO, "not started yet") \
    X(S_FR_SD, "Recordings on SD") \
    X(S_FR_SD_FREE, "%s free") \
    X(S_FR_START_TITLE, "Start the recorder") \
    X(S_FR_START_BODY, "The recorder is not running. Press Start. Then you can leave this app: the recorder keeps running until the console is turned off or restarts.") \
    X(S_FR_LED, "The LED glows blue for 1.5 s: ready") \
    X(S_FR_LUMA_TITLE, "Turn on a Luma option") \
    X(S_FR_LUMA_OLD_TITLE, "Update Luma3DS") \
    X(S_FR_LUMA_OLD_BODY, "This Luma3DS is too old: with it Replay, the recorder's status and Stop do not work right. Install Luma3DS 13.2 or newer, then open this app again.") \
    X(S_FR_LUMA_BODY, "Hold SELECT while turning the console on. In the Luma menu enable \"Enable loading external FIRMs and modules\", save with START, then open this app again.") \
    X(S_LATER, "Later") \
    X(S_START, "Start") \
    X(S_HELP_TITLE, "Help") \
    X(S_HELP_OF, "Help · %d of %d") \
    X(S_H1, "How to record") \
    X(S_H1_BODY, "1. Open this app: the recorder starts by itself, the LED glows blue for a moment.\n2. Go to HOME and start a game. You can close the app: the recorder keeps running.\n3. Press %s: recording starts, the LED breathes red.\n4. The whole console is recorded: game, HOME, other apps, with sound, into one file.\n5. Press %s again: the recording is saved, the LED blinks green twice.") \
    X(S_H2, "What the LED means") \
    X(S_H2_BODY, "Blue for 1.5 s: the recorder started and is ready.\nRed, breathing: recording.\nFaint blue, steady: Replay keeps the last seconds.\nGreen twice: a recording or a clip is saved.\nRed three times: an error, or Replay does not run there (see 8); open this app.\nOrange three times: under 10 minutes of recording fit on the SD card.\nViolet glow: a screenshot is saved.\nNo light and the hotkey does nothing: the recorder is off, or the console was just turned on (see 3).") \
    X(S_H3, "After turning the console on") \
    X(S_H3_BODY, "With Settings → Recorder → Launch On Startup the recorder starts with the console by itself (see 9). Without it, the recorder starts when you open this app: after each power-on open the app once, that is all. Leaving the app does not stop it; to stop it until the app is opened again, switch Recorder off on the panel. Leaving System Settings or starting a DS or GBA game restarts the console like turning it off: a recording is saved and stops there, and the recorder starts again when you open this app (or by itself with Launch On Startup). Closing the lid saves a recording; it goes on when the lid opens and becomes one recording again (see 10).") \
    X(S_H4, "Getting a recording off") \
    X(S_H4_BODY, "Watch recordings in the Gallery (A) and download them to a phone over Wi-Fi (Y). While this app is open, the console converts each recording into a small MP4 in the background; it lies next to the recording in /3ds/recorder/recordings, so the SD card in a computer has it too. To convert on a computer instead (faster for long ones: bolgarmaxym97.github.io/3ds-recorder), set Settings → App → Convert To MP4 → On Download: then only the recording you download is converted.\nYou can close the lid while this app converts, joins recordings or saves clips: the screens go dark, the work goes on, and the console goes to sleep when all is done (Settings → App → Work With Lid Closed).\nThe buttons you press are kept with each recording (Settings → Recorder → Record Buttons): Y in the player shows them, Settings → App → Buttons In Video puts them into the MP4s, and the converter page and r3d2video can draw them too.") \
    X(S_H5, "Hotkeys and limits") \
    X(S_H5_BODY, "Recording: %s · Replay clip: %s (see 8) · Screenshot: %s (see 12).\nChange them on the Recorder, Replay and Screenshots pages (Settings, or the gear on their card); START keeps the current one. Not allowed: L + R together (opens the Camera in HOME), L + ↓ + SELECT (the Rosalina menu) or a part of it, START, and one hotkey holding all the buttons of the other. A long recording goes on in a new file every 4 GB or every hour (a 1–2 s gap); Settings shows how many minutes one file holds.") \
    X(S_H6, "If something is wrong") \
    X(S_H6_BODY, "Red three times: the recording did not start or stopped, usually because the SD card is full. Skipped frames: the SD card could not keep up, the video is still fine. A 3D game looks jerky in the video: set Settings → Recorder → Quality → Auto. The top screen runs short of frames while the bottom one shows a still menu: lower Settings → Recorder → Bottom Screen FPS. A game played on the bottom screen looks choppy: set Settings → Recorder → Main Screen → Bottom. Settings → App → Test SD Card shows whether the card keeps up.\nA game does not start or freezes while the recorder runs: switch Recorder off on the panel and play without it. Please tell us in Issues at github.com/BolgarMaxym97/3ds-recorder: name the game and the console, and attach the logs /3ds/recorder/recorder.log and app.log (or Download → Log for the developer). With Settings → App → Share Statistics on, the logs reach us by themselves when this app opens with Wi-Fi.") \
    X(S_H7, "Games that need extra memory") \
    X(S_H7_BODY, "On Old 3DS some games need more memory: Smash Bros, Pokemon Sun / Moon and Ultra Sun / Ultra Moon, Super Mario Maker, Monster Hunter. The console restarts when they start and when they close. If the recorder runs, it comes back by itself inside the game through a tiny plugin of Luma: a recording goes on in a new file, Replay works too. Luma's Plugin Loader must be on (Rosalina menu, L + ↓ + SELECT); with Launch On Startup the recorder turns it on just for that game. The game has 2 MB less memory and the video is less smooth; Settings → Recorder → Screens → Top makes it smoother. Monster Hunter 4 Ultimate, Generations and XX need all of their memory: no plugin there, so the recorder is in them only with Launch On Startup (see 9). When such a game closes, the recording is saved; open this app or use Launch On Startup to record again. New 3DS does not restart for these games.") \
    X(S_H8, "Replay: save what just happened") \
    X(S_H8_BODY, "Switch Replay on (the panel); Settings → Replay → Replay Length sets how much it keeps, 15 s to 5 min (30 s at first). While a game or another program runs (not in the HOME Menu alone), the recorder keeps the last ones all the time, and the LED glows faint blue (from about 15 seconds after a game starts). Press %s (Settings → Replay → Save a clip changes it) in a game or HOME: the LED blinks green twice and those seconds (a few more at times) become a clip; red three times: Replay is not running there. Open this app: the clip turns up in the Gallery like any recording.\nThe recording hotkey works as usual: the replay pauses while a recording runs and while this app is open. With Settings → Replay → Record From Replay on, it begins with the replay's last seconds instead.\nThe replay writes to the SD card all the time (several GB an hour in a 3D game): the card wears. While it is on it keeps two files on the card, from 2 × 128 MB (15 s) to 2 × 2.5 GB (5 min); a little more must be free to switch it on. After the console has been turned off, Replay is off again; with Launch On Startup it stays as you left it. On Old 3DS, games that need extra memory get fewer frames a second in it.") \
    X(S_H10, "Applets and pauses") \
    X(S_H10_BODY, "An applet (Internet Browser, Game Notes, Friend List...) needs the memory the recorder holds. When one opens during a recording, the recording is saved first. On Old 3DS it goes on next to a small applet at a lower frame rate; nothing is recorded next to the Internet Browser (it needs nearly all the memory), and on New 3DS nothing next to any applet. When the applet closes, the recording goes on. Replay waits until then.\nThe parts of a recording the recorder paused by itself (an applet, the lid) become one recording again while this app is open: keep it open (the lid may be closed) until \"Joining recordings\" is gone. A pause shows as half a second of the last picture. Recordings you stop yourself stay apart.") \
    X(S_H_SUPPORT, "Support the project") \
    X(S_H_SUPPORT_BODY, "3DS Recorder is free and open source. If it is useful to you, you can support its development: scan a code with your phone.") \
    X(S_H9, "Launch on startup") \
    X(S_H9_BODY, "Settings → Recorder → Launch On Startup (off at first). The recorder then starts by itself each time the console is turned on or restarts: no need to open this app, and Replay stays as you left it. On Old 3DS it also comes back after a game that needs extra memory closes.\nIt needs two options in Luma's menu (hold SELECT while turning the console on): \"Enable loading external FIRMs and modules\" and \"Enable game patching\".\nIt adds one small file for Luma to the SD card; the console's own memory is not changed. If the console ever fails to start with it, turn the console on again: the recorder switches Launch On Startup off by itself. If that does not help, hold SELECT at power-on and turn \"Enable game patching\" off.\nBefore deleting the recorder's files by hand, switch this off or use Settings → App → Uninstall recorder.") \
    X(S_AUTOSTART, "Launch On Startup") \
    X(S_LID_WORK, "Work With Lid Closed") \
    X(S_LID_WORK_NOTE, "Work With Lid Closed: close the lid while this app converts, joins recordings or saves clips, and the work goes on with the screens dark; the console goes to sleep when all is done, or when the battery is nearly empty. Off: the console sleeps at once and the work waits.") \
    X(S_STATS, "Share Statistics") \
    X(S_STATS_NOTE, "Share Statistics: when this app opens with Wi-Fi, it quietly sends the new lines of its logs, new Luma crash reports, the settings, the console model and versions, so we see how the recorder works on consoles and in games we cannot test. No IP address, name or Friend Code. ID: %s") \
    X(S_AUTOSTART_NOTE, "Launch On Startup: the recorder starts with the console, also after it restarts, and Replay stays as you left it. Needs \"Enable game patching\" in Luma's menu too. More in Help, 9.") \
    X(S_MSG_AUTO_ON, "Launch On Startup is on: the recorder now starts with the console.") \
    X(S_MSG_AUTO_OFF, "Launch On Startup is off.") \
    X(S_MSG_AUTO_PATCHING, "Launch On Startup needs a Luma option: hold SELECT while turning the console on, enable \"Enable game patching\" and save with START.") \
    X(S_MSG_AUTO_SD_ERROR, "Launch On Startup could not be set up: the SD card refused the file (see /3ds/recorder/recorder.log). Nothing was changed.") \
    X(S_MSG_AUTO_UNSUPPORTED, "Launch On Startup could not be set up on this console (see /3ds/recorder/recorder.log). Nothing was changed.") \
    X(S_MSG_AUTO_FAILED, "The console did not start properly with Launch On Startup, so the recorder switched it off. Details are in /3ds/recorder/recorder.log.") \
    X(S_MSG_AUTO_LATER, "Launch On Startup is saved: it is set up once the recorder runs and no recording is under way.") \
    X(S_REPLAY, "Replay %s") \
    X(S_TILE_RECORDER_ON_SHORT, "Hotkey works") \
    X(S_TILE_RECORDER_OFF_SHORT, "Hotkey does nothing") \
    X(S_TILE_REPLAY_ON, "Clip: %s") \
    X(S_TILE_REPLAY_OFF, "Turn on for clips: %s") \
    X(S_MSG_REPLAY_ON, "Replay is on. It starts about 15 s after a game starts; then press %s in the game or HOME to save the last %s.") \
    X(S_MSG_REPLAY_OFF, "Replay is off.") \
    X(S_MSG_REPLAY_WRITE, "Replay stopped: the SD card refused its writes. Check the card, then turn Replay off and on again.") \
    X(S_MSG_REPLAY_SPACE, "Replay %s needs %u MB free on the SD card.") \
    X(S_CLIP_PCT, "Compacting clip %d%%") \
    X(S_GAL_CLIP, "Replay") \
    X(S_CLIP_WAIT, "Compacting clip…") \
    X(S_CLIP_MORE, "%s · %d more") \
    X(S_JOIN_PCT, "Joining recordings %d%%") \
    X(S_JOIN_WAIT, "Joining recordings…") \
    X(S_SETTINGS, "Settings") \
    X(S_LANGUAGE, "Language") \
    X(S_UNINSTALL_ROW, "Uninstall recorder…") \
    X(S_QUALITY, "Quality") \
    X(S_Q_AUTO, "Auto") \
    X(S_Q_LOSSLESS, "Lossless") \
    X(S_SOUND, "Sound") \
    X(S_LED, "LED") \
    X(S_LED_PULSE, "Pulse") \
    X(S_LED_SOLID, "Solid") \
    X(S_LED_OFF, "Off") \
    X(S_HOTKEY, "Hotkeys") \
    X(S_GRP_RECORDING, "Recording") \
    X(S_GRP_RECORDER, "Recorder") \
    X(S_GRP_APP, "App") \
    X(S_BOTTOM_FPS, "Bottom Screen FPS") \
    X(S_BOTTOM_SAME, "As top") \
    X(S_BOTTOM_FPS_NOTE, "Bottom Screen FPS: with both screens, the bottom one can be captured less often. A still menu there then leaves more of the console to the top screen (smoother on Old 3DS); a game played on the bottom screen looks choppy at 5 or 1 fps. As top: the top screen's frame rate. With Main Screen → Bottom it sets the top screen's rate instead.") \
    X(S_TOP_FPS, "Top Screen FPS") \
    X(S_FPS_N3DS_NOTE, "Frame rate: on a New 3DS 45 and 60 fps too. At 60 fps a game that runs at 60 is recorded with every frame, as smooth as you see it; the SD card gets about twice the data. When the card cannot keep up, the recording steps down to 45, then 30 fps by itself and stays smooth. Bottom Screen FPS can keep the bottom screen at 30.") \
    X(S_TOP_SAME, "As bottom") \
    X(S_MAIN_SCREEN, "Main Screen") \
    X(S_MAIN_SCREEN_NOTE, "Main Screen: with both screens, the one the game is played on keeps its frames first; the other one gives way when the console or the SD card falls behind (down to 10 frames a second). Bottom: for games played on the touch screen.") \
    X(S_MSG_MAIN_BOTH, "Main Screen works when both screens are recorded.") \
    X(S_REPLAY_LEN, "Replay Length") \
    X(S_REPLAY_LEN_NOTE, "Replay Length: how much a Replay clip keeps. A longer one keeps more of the SD card while Replay is on; free space needed to switch it on: 15 s 450 MB, 30 s 700 MB, 1 min 1.2 GB, 2 min 2.2 GB, 5 min 5.2 GB. A new length applies when Replay starts again.") \
    X(S_UNIT_SEC, "%d s") \
    X(S_UNIT_MIN, "%d min") \
    X(S_INPUTS, "Record Buttons") \
    X(S_INPUTS_NOTE, "Record Buttons: the buttons, the Circle Pad and the touch screen go into each recording (a few KB a minute). They show only where you ask: Y in the player, Settings → App → Buttons In Video, the converter page, r3d2video.") \
    X(S_MP4_INPUTS, "Buttons In Video") \
    X(S_MP4_INPUTS_NOTE, "Buttons In Video: the MP4s this app makes show the buttons pressed, beside the bottom screen (in a corner with one screen). For recordings made with Record Buttons on; MP4s already made stay as they are.") \
    X(S_ADVANCED, "Advanced") \
    X(S_PREP_SD, "Prepare SD card") \
    X(S_PREP_EXTRA, "Reserve more") \
    X(S_PREP_SD_NOTE, "The recorder prepares space automatically while open. For manual preparation, start the recorder and turn Replay off. Stay on this page until it finishes.") \
    X(S_SDTEST, "Test SD Card") \
    X(S_SDTEST_NOTE, "Test SD Card: writes 96 MB the way the recorder does, shows how fast the card is and what that is enough for, then deletes them.") \
    X(S_UPDATES, "Updates") \
    X(S_UPD_AUTO, "Check Automatically") \
    X(S_UPD_NOTE, "Check Automatically: when this app opens with Wi-Fi, it asks whether a newer version is out. The question carries nothing about you or the console. Every update is signed by the developer: the app installs nothing else.") \
    X(S_UPD_CHECK_NOW, "Check Now") \
    X(S_UPD_CHECKING, "Checking…") \
    X(S_UPD_LATEST, "You have the latest version") \
    X(S_UPD_NOT_CHECKED, "Not checked yet") \
    X(S_UPD_NO_WIFI, "No Wi-Fi: connect and check again") \
    X(S_UPD_CHECK_FAILED, "The update server did not answer") \
    X(S_UPD_NEW, "Version %s is out") \
    X(S_UPD_HAVE, "You have %s · %s to download") \
    X(S_UPD_WHATS_NEW, "What's New") \
    X(S_UPD_UPDATE, "Update") \
    X(S_UPD_TILE, "Update %s") \
    X(S_UPD_DOWNLOADING, "Downloading… %u%%") \
    X(S_UPD_INSTALLING, "Installing…") \
    X(S_UPD_KEEP_ON, "Keep the console on until it is done.") \
    X(S_UPD_DONE, "Updated to %s") \
    X(S_UPD_DONE_CIA, "Restart the app to use the new version. The recorder restarts with it.") \
    X(S_UPD_DONE_3DSX, "Close the app and open it again from the Homebrew Launcher.") \
    X(S_UPD_RESTART, "Restart") \
    X(S_UPD_CLOSE, "Close") \
    X(S_UPD_ERR_NET, "The connection was lost. Check Wi-Fi and try again.") \
    X(S_UPD_ERR_SERVER, "The update server did not give the file. Try again later.") \
    X(S_UPD_ERR_SPACE, "Not enough free space on the SD card: %s needed.") \
    X(S_UPD_ERR_CHECK, "The downloaded file is damaged. Nothing was installed: try again.") \
    X(S_UPD_ERR_INSTALL, "The system did not install the update (%08lX). Nothing was changed.") \
    X(S_UPD_MANUAL, "Or install it by hand: scan the code for the page with every version.") \
    X(S_UPD_BLOCK_REC, "Stop the recording first.") \
    X(S_UPD_BLOCK_BATTERY, "Charge the console first: the battery is nearly empty.") \
    X(S_SDT_INTRO, "The test writes 96 MB to the SD card the way the recorder does (20–40 s) and deletes them afterwards. Recordings are not touched.") \
    X(S_SDT_RUNNING, "Writing… %d%%") \
    X(S_SDT_SPEED, "%s MB/s") \
    X(S_SDT_SLOWEST, "Slowest write: %u ms") \
    X(S_SDT_GOOD, "Fast enough for both screens at 30 fps in 3D games.") \
    X(S_SDT_OK, "Enough for 3D games at 30 fps when the bottom screen records less often (Bottom Screen FPS); menus and 2D games at the full rate.") \
    X(S_SDT_SLOW, "Slow: 3D games will skip frames. Choose 20 fps or the top screen only, or use a faster card.") \
    X(S_SDT_FAIL, "Could not write to the SD card (%08lX). Is it full?") \
    X(S_SDT_BUSY, "Stop the recording first.") \
    X(S_SDT_AGAIN, "Test again") \
    X(S_MSG_BOTTOM_BOTH, "Bottom Screen FPS works when both screens are recorded.") \
    X(S_CONVERT, "Convert To MP4") \
    X(S_CONVERT_AUTO, "Automatically") \
    X(S_CONVERT_MANUAL, "On Download") \
    X(S_CONVERT_NOTE, "Convert To MP4: Automatically, every recording becomes an MP4 in the background while this app is open. On Download, only the recording you download to a phone is converted; the rest stay .r3d for a computer (bolgarmaxym97.github.io/3ds-recorder converts them in the browser).") \
    X(S_FILE_TITLE, "What goes into the file") \
    X(S_FRAME_IN_FILE, "Frame in the file") \
    X(S_TOP_BOX, "top 400×240") \
    X(S_BOTTOM_BOX, "bottom 320×240") \
    X(S_CODEC, "Codec") \
    X(S_CODEC_VAL, "XR32 · lossless") \
    X(S_CODEC_AUTO, "XR32 + C420") \
    X(S_STREAM, "To the SD card") \
    X(S_PER_MIN, "Per minute") \
    X(S_FITS, "Fits on the SD card") \
    X(S_SETTINGS_NOTE, "Frame rate, screens, sound and LED apply from the next recording, the hotkeys right away. One file holds up to 4 GB, about %u min.") \
    X(S_HK_SCREEN, "1 of 2 · Start and stop a recording") \
    X(S_HK_SCREEN2, "2 of 2 · Save a Replay clip") \
    X(S_HK_ERR_OTHER, "It shares all its buttons with another hotkey: both would fire.") \
    X(S_HK_KEEP, "Keep") \
    X(S_HK_SAVED2, "Replay hotkey saved: %s. It works right away.") \
    X(S_HK_HOLD_TITLE, "Hold the new combination") \
    X(S_HK_HOLD_HINT, "Hold for 1 s to set it · 2–3 buttons") \
    X(S_HK_TOO_MANY, "At most 3 buttons") \
    X(S_HK_NOW, "Now") \
    X(S_HK_REVIEW_TITLE, "New combination") \
    X(S_HK_ERR_LR, "L + R together is not allowed: in HOME it opens the Camera.") \
    X(S_HK_ERR_ROSALINA, "This is part of L + ↓ + SELECT, the Rosalina menu.") \
    X(S_HK_ERR_FACE, "Only A / B / X / Y is too easy to press in a game. Add SELECT, L or R.") \
    X(S_HK_OK, "This combination can be used.") \
    X(S_HK_RULES, "Not allowed: L + R together (Camera in HOME), L + ↓ + SELECT (Rosalina), START.") \
    X(S_HK_KEYS_CAPTURE, "START: keep the current one") \
    X(S_HK_KEYS_RETRY, "B: again · START: keep the current one") \
    X(S_HK_KEYS_REVIEW, "A: save · B: again · START: keep") \
    X(S_RESET, "Reset") \
    X(S_SAVE, "Save") \
    X(S_HK_SAVED, "Hotkey saved: %s. It works right away.") \
    X(S_UN_EYEBROW, "Settings · Uninstall recorder") \
    X(S_UN_TITLE, "Full removal") \
    X(S_UN_MODULE, "Recorder module") \
    X(S_UN_MODULE_SUB, "stops and leaves Luma") \
    X(S_UN_SETTINGS, "Settings and log") \
    X(S_UN_APP, "This app") \
    X(S_UN_APP_CIA, "icon in HOME") \
    X(S_UN_RECORDINGS, "Recordings") \
    X(S_UN_RECORDINGS_KEEP, "kept unless ticked") \
    X(S_UN_ASK, "Uninstall the recorder?") \
    X(S_UN_ASK_BODY, "The console goes back to how it was without the recorder.") \
    X(S_UN_ALSO, "Also delete %s (%s)") \
    X(S_CANCEL, "Cancel") \
    X(S_BACK, "Back") \
    X(S_PH_EYEBROW, "Phone and console on one Wi-Fi") \
    X(S_PH_TITLE, "Point the phone's camera at the code") \
    X(S_PH_BODY, "The console converts the recording into a small MP4 video, the phone downloads and saves it: nothing to install.") \
    X(S_PH_CONNECTED, "Phone connected") \
    X(S_PH_WAITING, "Waiting for the phone") \
    X(S_PH_IDLE, "Scan the code: the phone starts the download by itself.") \
    X(S_PH_SLOW, "Keep the lid open until the phone has the video.") \
    X(S_PH_SD, "Without Wi-Fi: turn the console off, take out the SD card and put it in a computer. Recordings are in /3ds/recorder/recordings.") \
    X(S_PH_STOP, "Stop") \
    X(S_PH_NO_WIFI, "Wi-Fi is off") \
    X(S_PH_NO_WIFI_BODY, "Turn Wi-Fi on (the switch on the console, or HOME → settings) and connect to the network the phone is on. Then press A.") \
    X(S_PH_FAILED, "Could not start sending") \
    X(S_PH_FAILED_BODY, "The network did not start. Check Wi-Fi and press A to try again.") \
    X(S_PH_RETRY, "Try again") \
    X(S_PH_LEFT, "≈ %u min left") \
    X(S_PH_SENDING, "Sending") \
    X(S_PH_HINT, "Download") \
    X(S_PH_READY, "Ready") \
    X(S_PH_PREPARING, "Converting") \
    X(S_PH_PREP_BODY, "The console converts the recording into a small video; the phone waits and then downloads it by itself.") \
    X(S_PH_PREP_FAILED, "Could not convert the recording: the phone gets the original.") \
    X(S_GAL_PREP_READY, "Ready for download") \
    X(S_GAL_PREP_PCT, "Converting %d%%") \
    X(S_GAL_PREP_FAILED, "Could not convert") \
    X(S_GAL_QUEUED, "In queue") \
    X(S_GAL_QUEUE_NOTE, "In queue: it will be saved in the background. You can watch it now.") \
    X(S_PLAY_FAILED, "Could not open the recording.") \
    X(S_MSG_NO_DSP, "No sound in this player: the console's DSP firmware has not been dumped. Run DSP1 once (it saves /3ds/dspfirm.cdc). The recordings have their sound.") \
    X(S_MSG_START_OLD_LUMA, "Could not start the recorder (%s, %08lX). Update Luma3DS to the latest release, then try again.") \
    X(S_MSG_START_NAND_LUMA, "Could not start the recorder (%s, %08lX). Luma3DS was started from the console's memory, so it looks for the recorder there. Copy boot.firm from the latest Luma3DS release to the root of the SD card, restart the console and try again.") \
    X(S_PL_SEEK, "±10 s") \
    X(S_PL_INPUTS, "Buttons") \
    X(S_PL_PAUSE, "Pause") \
    X(S_PL_BACK, "Gallery") \
    X(S_PL_NO_DSP, "No sound: the DSP firmware is missing (run DSP1 once).") \
    X(S_PL_TOP_ONLY, "Only the top screen was recorded") \
    X(S_PL_BOTTOM_ONLY, "Only the bottom screen was recorded") \
    X(S_GAL_NTH, "Recording %d of %d") \
    X(S_DURATION, "Length") \
    X(S_SIZE, "Size") \
    X(S_DROPPED, "Frames skipped") \
    X(S_WITH_SOUND, "with sound") \
    X(S_NO_SOUND, "no sound") \
    X(S_BOTH_SCREENS, "both screens") \
    X(S_TOP_SCREEN, "top screen") \
    X(S_WITH_BUTTONS, "buttons") \
    X(S_BOTTOM_SCREEN, "bottom screen") \
    X(S_NOT_CLOSED, "Cut off (power or a crash): what reached the card is saved.") \
    X(S_GAL_CUT, "Cut off") \
    X(S_UNREADABLE, "This file can't be read.") \
    X(S_PLAY, "Play") \
    X(S_DELETE, "Delete") \
    X(S_OPEN, "Open") \
    X(S_GAL_LOADING, "Reading the SD card…") \
    X(S_DEL_TITLE, "Delete this recording?") \
    X(S_DEL_BODY, "%s · %s. The file is removed from the SD card.") \
    X(S_DEL_BTN, "Delete") \
    X(S_DELETED, "Recording deleted.") \
    X(S_DEL_FAILED, "Could not delete the recording.") \
    X(S_UNINSTALL, "Uninstall") \
    X(S_UN_WORKING, "Uninstalling…") \
    X(S_UN_DONE, "Uninstalled") \
    X(S_UN_DONE_BODY, "3DS Recorder is removed. Luma settings were not changed: if you turned on external modules only for it, you can turn the option off.") \
    X(S_UN_PARTIAL, "Some files could not be removed") \
    X(S_UN_PARTIAL_BODY, "Delete what is left by hand: /luma/sysmodules/0004013000F1D302.cxi and this app (Data Management for the HOME icon).") \
    X(S_MB, "MB") \
    X(S_GB, "GB") \
    X(S_MBS, "MB/s") \
    X(S_EXIT, "Exit") \
    X(S_HOME_OFF_HINT, "The hotkey does nothing. Switch Recorder on below.") \
    X(S_HOME_REC, "Recording") \
    X(S_HOME_STOP, "Stop: %s") \
    X(S_HOME_REPLAY, "Replay keeps the last %s in games") \
    X(S_HOME_REPLAY_HINT, "Save a clip: %s · Record: %s") \
    X(S_HOME_RECENT, "Recent captures") \
    X(S_HOME_THIS_FILE, "This file") \
    X(S_HOME_UP_TO, "up to 4 GB") \
    X(S_HOME_EMPTY_OFF, "Switch Recorder on, then in a game press %s") \
    X(S_REPLAY_PAUSED, "Paused while a recording runs") \
    X(S_REPLAY_STARTS, "Starts with Recorder") \
    X(S_HK_CLIP_ROW, "Save a clip") \
    X(S_HK_REC_ROW, "Start / stop") \
    X(S_GAL_ALL, "All") \
    X(S_HK_ZLZR_PRESET, "Preset") \
    X(S_HK_ZLZR_SAVED, "Hotkeys: ZL starts and stops a recording, ZR saves a Replay clip. A game that uses ZL or ZR fires them too.") \
    X(S_HK_HOLD_HINT_Z, "Hold for 1 s to set it · 2–3 buttons, or ZL / ZR alone") \
    X(S_LED_EV_READY, "Ready") \
    X(S_LED_EV_REC, "Recording") \
    X(S_LED_EV_REPLAY, "Replay") \
    X(S_LED_EV_SAVED, "Saved") \
    X(S_LED_EV_ERROR, "Error") \
    X(S_LED_WHEN_READY, "Once, when the recorder has started and is ready (after power-on or opening this app).") \
    X(S_LED_WHEN_REC, "All the time a recording runs: in games, HOME and applets.") \
    X(S_LED_WHEN_REPLAY, "While Replay keeps the last seconds of a game.") \
    X(S_LED_WHEN_SAVED, "Once, when a recording stops or a Replay clip is saved.") \
    X(S_LED_WHEN_ERROR, "A recording did not start or stopped (often a full SD card): open this app.") \
    X(S_LED_GLOW, "Glow") \
    X(S_LED_BLINK2, "Blink 2") \
    X(S_LED_BLINK3, "Blink 3") \
    X(S_LED_SLOW, "Slow") \
    X(S_LED_NORMAL, "Normal") \
    X(S_LED_FAST, "Fast") \
    X(S_LED_DEFAULT, "Default") \
    X(S_LED_SUBTLE, "Subtle") \
    X(S_LED_CUSTOM, "Custom") \
    X(S_LED_SUMMARY, "%s · %d of %d lit") \
    X(S_LED_LIGHT_FOR, "Light for %s") \
    X(S_LED_COLOR, "Color") \
    X(S_LED_PATTERN, "Pattern") \
    X(S_LED_BRIGHT, "Brightness") \
    X(S_LED_SPEED, "Speed") \
    X(S_LED_PREVIEW, "Preview on console") \
    X(S_LED_RESET, "Reset this") \
    X(S_LED_NO_LIGHT, "No light") \
    X(S_LED_PREVIEW_ON, "On the console's LED now.") \
    X(S_LED_PREVIEW_OFF, "The preview needs the recorder on: switch Recorder on, then try again.") \
    X(S_LED_ERROR_OFF, "Error light off: a failed recording shows nothing") \
    X(S_H11, "On a computer") \
    X(S_H11_BODY, "Turn the console off, take out the SD card and put it in a computer. Recordings are in /3ds/recorder/recordings. Open the page of the code in a browser and drop a .r3d on it: it becomes an MP4 there, nothing is uploaded. Long recordings convert much faster than on the console; you can also choose the size (sharp 2x or 3x), YouTube, editing or Discord, and the buttons pressed.") \
    X(S_SDT_FIX_BOTTOM, "Set Bottom Screen FPS to 10") \
    X(S_SDT_FIX_FPS, "Set the frame rate to 20 fps") \
    X(S_FR_STEP1, "Hold %s while turning the console on") \
    X(S_FR_STEP2, "In the Luma menu enable \"Enable loading external FIRMs and modules\"") \
    X(S_FR_STEP3, "Save with %s, then open this app again") \
    X(S_PH_SD_WEB, "An MP4 can also be made from the .r3d in a browser: bolgarmaxym97.github.io/3ds-recorder") \
    X(S_PH_COMPUTER, "Or on a computer") \
    X(S_PH_COMPUTER_BODY, "SD card into a computer, the page turns .r3d into MP4") \
    X(S_GAL_TOTAL, "%s in all") \
    X(S_GAL_FASTER, "Long recordings convert much faster on a computer: SD card → bolgarmaxym97.github.io/3ds-recorder") \
    X(S_HK_REC_TITLE, "Start / stop recording") \
    X(S_HK_CLIP_TITLE, "Save a Replay clip") \
    X(S_HK_LISTENING, "Listening… hold the new combination") \
    X(S_HK_CANT, "This one can't be used") \
    X(S_HK_WAS, "New · was %s") \
    X(S_HK_NOT_ALLOWED, "Not allowed") \
    X(S_HK_RULE_LR, "together: opens the Camera in HOME") \
    X(S_HK_RULE_ROSA, "or a part of it: the Rosalina menu") \
    X(S_HK_RULE_MORE, "· only A/B/X/Y · all the other hotkey's buttons") \
    X(S_REPLAY_PICTURE, "Clips are recorded like recordings: %s (the Recorder page).") \
    X(S_HOME_REPLAY_OFF, "Replay is off") \
    X(S_HOME_REPLAY_OFF_HINT, "Switch it on below, then %s saves the last seconds") \
    X(S_HK_CHANGE, "Change") \
    X(S_HK_KEYS_BROWSE, "A: change · B: back") \
    X(S_LED_NOTIF, "Notification LED") \
    X(S_LED_GRAPH, "Brightness over 2 s") \
    X(S_G1_SHORT, "In a game, in HOME, anywhere. The whole console is recorded: both screens and sound.") \
    X(S_G2_SHORT, "The same hotkey stops it. The recording is saved to the SD card.") \
    X(S_G3_SHORT, "In the Gallery: A plays a recording, Y sends it to a phone through a QR code.") \
    X(S_G4_SHORT, "Open this app once after turning the console on: the recorder starts and keeps running.") \
    X(S_SHOTS, "Screenshots") \
    X(S_HK_SHOT_TITLE, "Take a screenshot") \
    X(S_HK_SHOT_ROW, "Take a screenshot") \
    X(S_HK_TOP_TITLE, "Record the top screen only") \
    X(S_HK_BOTTOM_TITLE, "Record the bottom screen only") \
    X(S_HK_NOT_SET, "Not set") \
    X(S_HK_CLEAR, "Clear") \
    X(S_HK_CLEARED, "Hotkey cleared.") \
    X(S_HK_CLASH_OFF, "The hotkey %s for one screen is off now: it shares its buttons with another hotkey.") \
    X(S_HK_SCREENS_NOTE, "Two more hotkeys (Hotkeys page, not set at first) record only the top or only the bottom screen, whatever Screens says. Any of the three stops a recording.") \
    X(S_HK_SAVED3, "Screenshot hotkey saved: %s. It works right away.") \
    X(S_TILE_SHOTS_OFF, "Turn on for screenshots: %s") \
    X(S_MSG_SHOTS_ON, "Screenshots are on: press %s in a game or HOME. The LED glows violet; the picture is in the Gallery.") \
    X(S_MSG_SHOTS_OFF, "Screenshots are off.") \
    X(S_MSG_SHOT_SAVED, "Screenshot saved: it is in the Gallery.") \
    X(S_MSG_CLIP_OFF, "No clip saved: Replay is off. Switch it on (the panel), then the clip hotkey saves the last seconds of a game.") \
    X(S_MSG_CLIP_NOT_HERE, "No clip saved: Replay keeps the last seconds only while a game or another program runs, from about 15 s after it starts; not in the HOME Menu alone or in this app.") \
    X(S_MSG_SHOT_MOVED, "New: screenshots. Their hotkey is %s, since %s is part of one of yours. The Screenshots card changes it.") \
    X(S_GAL_DAYS, "Gallery By Day") \
    X(S_SHOTS_NOTE, "Saved as BMP in /3ds/recorder/screenshots; Rosalina’s (/luma/screenshots) show in the Gallery too. Recording or not, a game does not slow down.") \
    X(S_GAL_TODAY, "Today") \
    X(S_GAL_YESTERDAY, "Yesterday") \
    X(S_NO_SHOTS, "No screenshots yet") \
    X(S_NO_SHOTS_HINT, "In a game or HOME press %s") \
    X(S_GAL_SHOT, "Screenshot") \
    X(S_GAL_ROSALINA, "Rosalina") \
    X(S_GAL_NTH_SHOT, "Screenshot %d of %d") \
    X(S_SHOT_SOURCE, "Taken by") \
    X(S_SHOT_VIEW, "View") \
    X(S_PH_SHOT_BODY, "The page on the phone shows the screenshot: Save Image keeps it in the phone’s photos as a PNG.") \
    X(S_PH_SHOT_HINT, "The phone and the console on the same Wi-Fi; scan the code on the top screen.") \
    X(S_DEL_SHOT_TITLE, "Delete this screenshot?") \
    X(S_DEL_SHOT_BODY, "%s · %s. The file is removed from the SD card.") \
    X(S_DEL_LUMA_BODY, "%s · %s. Rosalina’s files of it are removed from /luma/screenshots.") \
    X(S_LED_EV_SHOT, "Screenshot") \
    X(S_LED_WHEN_SHOT, "Once, when a screenshot is saved.") \
    X(S_H12, "Screenshots") \
    X(S_H12_BODY, "Press %s in a game or HOME (with Screenshots on, on its card): the LED glows violet and the screens are saved as one picture, both or one of them (Settings → Screenshots → Screens). While recording or with Replay, the frame comes from the recording: nothing slows down.\nIn the Gallery, the camera filter shows them, Rosalina’s too (L + ↓ + SELECT → Screenshot). A opens one at full size: ← → the next, Y to a phone (the page saves it as PNG), X deletes.\nFiles: /3ds/recorder/screenshots (BMP).") \
    X(S_H13, "Your voice") \
    X(S_H13_BODY, "Settings → Recorder → Microphone → Record Voice (off at first): your voice goes into normal recordings, not into Replay clips. The player and the MP4s mix it in with the game quieter; both volumes and the Noise Filter are set there too. The recording keeps both sounds as they were, so the converter page can mix them again.\nIn HOME Menu your voice sounds a bit muffled: HOME Menu listens to the microphone itself, at a lower quality, and the recorder takes its sound. A program that uses the microphone (3DS Sound, a voice chat, the microphone test) has it until you close it: your voice is there only while that program listens, and fully again in the next game. Headphones keep the game's sound out of the microphone. The voice stays on the SD card.") \
    X(S_GAL_NTH_ALL, "%d of %d") \
    X(S_GAL_NO_DATE, "No date") \
    X(S_KB, "KB") \
    X(S_REC_FROM_REPLAY, "Record From Replay") \
    X(S_REC_FROM_REPLAY_NOTE, "Record From Replay: a recording you start while Replay runs begins with Replay's last seconds (Replay Length) and goes on as one recording; the app joins the two parts while it is open. Off: the recording begins when you press the hotkey.") \
    X(S_MIC, "Microphone") \
    X(S_MIC_ON, "Record Voice") \
    X(S_MIC_VOL, "Voice Volume") \
    X(S_GAME_VOL, "Game Volume") \
    X(S_MIC_FILTER, "Noise Filter") \
    X(S_MIC_NOTE, "Microphone: your voice goes into normal recordings (not Replay clips), so you can talk over the game. In HOME Menu it sounds a bit muffled. A program that uses the microphone (3DS Sound, a voice chat) has it until you close it; your voice is there only while it listens. The voice stays in the recording on the SD card; Share Statistics never sends it.") \
    X(S_MIC_VOL_NOTE, "Voice and game volume: how the player and new MP4s mix them. The recording keeps both as they were, so you can change these later; the converter page has its own. The game is quieter only in recordings with a voice.") \
    X(S_MIC_FILTER_NOTE, "Noise Filter: takes the steady hiss out of the voice in the player and new MP4s. Button clicks stay.") \
    X(S_SKIP_SHORT, "Skip Short Recordings") \
    X(S_SKIP_SHORT_NOTE, "Skip Short Recordings: a recording you stop with the hotkey within 3 seconds of its start is not kept, and the LED goes out without the green light. Recordings that go on from Replay are always kept.") \
    X(S_GAL_SELECT, "Select") \
    X(S_GAL_SELECTED, "Selected: %d · %s") \
    X(S_DEL_N_TITLE, "Delete the selected files?") \
    X(S_DEL_N_BODY, "Selected: %d · %s. The files are removed from the SD card.") \
    X(S_DELETED_N, "Deleted: %d of %d.") \
    X(S_REPLAY_NOTE, "Replay: while a game runs, the recorder keeps its last seconds, and the clip hotkey saves them as a clip (it turns up in the Gallery). Off: the clip hotkey saves nothing (the LED blinks red three times). The LED glows faint blue while it keeps them.")

typedef enum {
#define X(id, en) id,
    STRINGS(X)
#undef X
    S_COUNT
} Str;

/* The languages, in the order the language list shows them. A new one: an entry here and in
   LANGS (i18n.c), its table in lang/<code>.c, a flag in ui_flag_sized, a TEXT table in web/app.js,
   then tools/i18n-check.mjs. */
typedef enum {
    LANG_EN, LANG_UK, LANG_DE, LANG_ES, LANG_FR, LANG_IT, LANG_PT, LANG_JA, LANG_ZH_HANS, LANG_ZH_HANT, LANG_KO, LANG_COUNT
} Lang;

/* the font a language's text needs (ui.c loads it) */
typedef enum { SCRIPT_LATIN, SCRIPT_JA, SCRIPT_ZH_HANS, SCRIPT_ZH_HANT, SCRIPT_KO } Script;

typedef struct {
    const char *code;          /* config.ini lang=, the phone page's lang */
    const char *name;          /* in its own language */
    const char *const *text;   /* S_COUNT texts (NULL: English); NULL for English itself */
    Script script;
} LangInfo;

extern const LangInfo LANGS[LANG_COUNT];

void i18n_set_lang(Lang lang);
Lang i18n_lang(void);
/* lang= value -> Lang; LANG_EN for anything unknown */
Lang i18n_lang_from_code(const char *code);
/* the console's language (CFG_LANGUAGE_*: 0 JP, 1 EN, 2 FR, 3 DE, 4 IT, 5 ES, 6 ZH, 7 KO, 8 NL,
   9 PT, 10 RU, 11 TW) -> the language to offer first; LANG_EN when there is none */
Lang i18n_lang_from_system(int cfgLanguage);
const char *T(Str id);
/* the same text in a given language (the language list shows each in its own) */
const char *T_in(Lang lang, Str id);
/* "12 recordings" / "12 записів", with the plural rules of the language */
const char *i18n_recordings(unsigned n, char *buf, unsigned cap);
/* a recording's date: "Nov 3, 2026" / "03.11.2026" / "2026/11/03"; no year: "Nov 3" / "03.11" */
/* the decimal separator: '.' (en, ja, zh) or ',' */
char i18n_decimal(void);
const char *i18n_date(int y, int mo, int d, bool year, char *buf, unsigned cap);

#endif
