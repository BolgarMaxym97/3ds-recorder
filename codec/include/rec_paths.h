/*
 * The recorder's files on the SD card: the contract between the module (sysmod), which writes most of
 * them, and the app, which reads, shows, removes them (uninstall) or writes config.ini.
 * Paths are for FSUSER (no device); REC_SDMC() makes the stdio form ("sdmc:/3ds/...").
 */
#ifndef REC_PATHS_H
#define REC_PATHS_H

#define REC_SDMC(path) "sdmc:" path

#define REC_PATH_DIR        "/3ds/recorder"
#define REC_PATH_RECORDINGS REC_PATH_DIR "/recordings"
#define REC_PATH_SHOTS      REC_PATH_DIR "/screenshots"   /* the module's screenshots (2.1) */

#define REC_PATH_CONFIG     REC_PATH_DIR "/config.ini"         /* settings: the app writes, the module reads */
#define REC_PATH_LOG        REC_PATH_DIR "/recorder.log"       /* the module's log */
#define REC_PATH_LOG_OLD    REC_PATH_DIR "/recorder.old.log"   /* ... moved here past its size limit */
#define REC_PATH_LAUNCH_3GX REC_PATH_DIR "/rec3ds-launch.3gx"  /* launcher plugin (extended-memory games, Old 3DS) */
#define REC_PATH_NO_PLG     REC_PATH_DIR "/no_launcher.txt"    /* games that start without the launcher plugin */

/* the module's markers */
#define REC_PATH_SYSTEM_STOP REC_PATH_DIR "/.system_stop"         /* the recording a power-off / reboot stopped */
#define REC_PATH_REBOOT      REC_PATH_DIR "/.reboot"              /* osGetTime() of a reboot that was no power-off */
#define REC_PATH_PLG_BY_US   REC_PATH_DIR "/.plugin_loader_on"    /* the recorder turned the plugin loader on */
#define REC_PATH_ORDER_TMP   REC_PATH_DIR "/.launcher_order.tmp"  /* written whole, then renamed to user_param.bin */
#define REC_PATH_PLG_TRY     REC_PATH_DIR "/.launcher_try"        /* our plugin is in this game, not yet 30 s */
#define REC_PATH_IR_TRY      REC_PATH_DIR "/.ir_try"              /* New 3DS: games ir:rst was started in, not yet 60 s */
#define REC_PATH_AUTOSTART   REC_PATH_DIR "/.autostart"           /* launch on startup: where the override is */
#define REC_PATH_BOOT_TRY    REC_PATH_DIR "/.boot_try"            /* a start with the console is under way */
#define REC_PATH_AUTO_BLOCK  REC_PATH_DIR "/.autostart_failed"    /* such a start failed */

/* a running recording and the replay buffer */
#define REC_PATH_TITLES      REC_PATH_DIR "/.titles"              /* names of the programs in recordings (app) */
#define REC_PATH_NEXT        REC_PATH_RECORDINGS "/.next.tmp"
#define REC_PATH_INFO        REC_PATH_RECORDINGS "/.next.info"
#define REC_PATH_REPLAY0     REC_PATH_RECORDINGS "/.replay0.tmp"
#define REC_PATH_REPLAY1     REC_PATH_RECORDINGS "/.replay1.tmp"

#endif
