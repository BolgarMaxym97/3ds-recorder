/*
 * rec3ds — 3DS Recorder sysmodule (phase 1 MVP, plan 3.5 / roadmap 1).
 *
 * Lives from launch (by the app) until power-off and records the whole
 * console: games, HOME Menu, applets, switching between them.
 *   Idle:      polls the hotkey every 50 ms, holds ~0.3 MB.
 *   Recording: allocates ~6 MB of SYSTEM memory, polls the LCD registers every
 *              2 ms, DMAs new frames of both screens (30 fps cap), encodes XR32
 *              straight into a ring buffer, a writer thread streams 256 KB
 *              blocks into a file that was allocated ahead of time.
 *   Stop:      the file is trimmed and renamed to recordings/YYYYMMDD_HHMMSS.r3d;
 *              buffers are freed; the next file is prepared in the background.
 * Hotkey (default R+Down+Select; L+R opens the Camera in HOME Menu) toggles recording. Notification LED: red pulse
 * while recording, short green blink when a file is saved, 3 red blinks on an
 * error. The app talks to the module through the shared page (shared.h).
 *
 * Lessons from the spike (plan 3.5): makerom adds 32 to the rsf priority; never
 * keep an application's process handle (it blocks its teardown); FCRAM app
 * framebuffers are DMA'd from the app at its linear mapping; no DMA from
 * another process' IO mapping; the default stdio device is not sdmc:.
 */
#include <3ds.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "codec.h"
#include "huff.h"
#include "convert.h"
#include "r3d_format.h"
#include "r3d_games.h"
#include "shared.h"
#include "home_idle.h"
#include "autostart.h"
#include "front.h"
#include "write_check.h"
#include "old30.h"
#include "plgring.h"
#include "appletguard.h"
#include "ledcfg.h"
#include "screen_keys.h"
#include "bmp.h"
#include "rec_paths.h"
#include "config_defaults.h"

/* Luma custom SVCs (csvc.s) */
Result svcControlMemoryUnsafe(u32 *out, u32 addr0, u32 size, MemOp op, MemPerm perm);
Result svcControlService(u32 op, ...);
Result svcMapProcessMemoryEx(Handle dstProcess, u32 vaDst, Handle srcProcess, u32 vaSrc, u32 size, u32 flags);   /* Luma 0xA0 */
Result svcUnmapProcessMemoryEx(Handle process, u32 va, u32 size);                                              /* Luma 0xA1 */
Result svcControlProcess(Handle process, u32 op, u32 varg2, u32 varg3);                                        /* Luma 0xB3 */

/* ------------------------------------------------------------------ config */

#define KB 1024u
#define MB (1024u * 1024u)
#define DIR_FS         REC_PATH_DIR
#define REC_DIR_FS     REC_PATH_RECORDINGS
#define NEXT_FS        REC_PATH_NEXT
#define INFO_FS        REC_PATH_INFO             /* a running recording: start time + a safe length */
#define INFO_MAGIC     0x49443352u                /* "R3DI" */
#define INFO_EVERY_US  5000000u
#define STOPPED_FS     REC_PATH_SYSTEM_STOP       /* the recording the system's power-off / reboot stopped (the app tells) */
#define REBOOT_FS      REC_PATH_REBOOT            /* osGetTime() of a reboot that was no power-off (a game's memory mode): the app keeps Replay on */
#define DIR_SD         REC_SDMC(REC_PATH_DIR)
#define CONFIG_SD      REC_SDMC(REC_PATH_CONFIG)
#define LOG_SD         REC_SDMC(REC_PATH_LOG)
#define LOG_FS         REC_PATH_LOG
#define LOG_OLD_FS     REC_PATH_LOG_OLD    /* the log moves here past LOG_MAX at start-up */
#define LOG_MAX        (256u * 1024u)

#define POLL_REC_US    2000u
#define POLL_IDLE_US   50000u
#define STATIC_GAP_US  100000u        /* screen not swapping: still 10 fps */
#define DMA_TIMEOUT_US 100000u
#define KEYFRAME_EVERY 60u   /* ~2 s: keyframes were 4-18% of the bytes at 1 s (O3DS recordings, 2026-11-09) */
/* Converter / writer priority (core 1). Low by default: at 0x30 the converter, busy in HOME,
   starved the system modules that launch apps, and HOME waited for the recording to stop
   before it could start the Homebrew Launcher or this recorder's app (O3DS, 2026-11-03/05; at
   0x3F both opened in ~5 s). Boosted to 0x30 only while the same application has been running
   for PRIO_BOOST_AFTER_US: in games the low priority lost frames (v8: 192, v10 at 0x30: 4). */
#define CONVERTER_PRIO       0x3F
#define CONVERTER_PRIO_BOOST 0x30
#define PRIO_BOOST_AFTER_US  8000000u
/* While boosted, the converter sleeps this long after each frame: HOME Menu runs on core 1 below
   it and handles the HOME button; never getting the core, it left a game unable to return to
   HOME until the recording stopped (Wario Land, O3DS 2026-11-07). */
#define BOOST_YIELD_US       2000u
/* No new application frame (FCRAM) on the top screen for this long: the application is not in
   front (HOME, an applet) or stopped drawing; the boost ends at once. */
#define BOOST_APP_IDLE_US    300000u
#define THROTTLE_PCT   70u
#define BLOCK          (512u * KB)   /* 256 KB wrote 7% slower (MK7, O3DS 2026-11-09: 4968 vs 5338 KB/s) */
static u32 g_block = BLOCK;           /* this recording's write block (BLOCK_LITE in the light profile) */
#define FIRST_ALLOC    (128ull * MB)  /* file made at record start when none is prepared */
#define PREP_ALLOC     (1024ull * MB) /* prepared in idle time: growing a file on a nearly full card
                                         stalled writes ~1-1.5 s per 32 MB (test 2026-11-03) */
#define CHUNK_ALLOC    (32ull * MB)   /* growth step after the prepared size (~1-1.5 s stall: the 8 MB ring covers it) */
#ifndef REC_MAX_FILE_MB
#define REC_MAX_FILE_MB 3900u         /* FAT32 limit is 4 GB - 1; a test build sets less */
#endif
#define MAX_FILE       ((u64)g_cfg.maxFileMb * MB)   /* then the recording goes on in a new file */
#define MIN_SD_FREE_MB 64u
/* Replay buffer (config replay=on): the stream goes round in a file of a fixed size instead of a
   growing one, so the card always holds the last replay_sec seconds and more; a hotkey makes a clip of
   the last REPLAY_CLIP_US (r3d_format.h: R3dRingInfo). Two such files: a saved clip takes one away
   (renamed, nothing copied), the buffer goes on in the other while a new one is made.
   Its size: replay_sec of both screens at up to 8.5 MB/s (a card takes ~5.4 on an Old 3DS), in whole
   REPLAY_STEPs: 30 s 256 MB, 15 s 128 MB, 1 min 512 MB, 2 min 1 GB, 5 min 2.5 GB (under FAT32's 4 GB).
   REPLAY_BYTES / REPLAY_CLIP_US are the running buffer's (its length when it started); a file is made
   for the length the settings have now (REPLAY_FILE_BYTES). */
#define REPLAY_STEP     (16ull * MB)   /* a new file grows in steps this big (32 MB stalled the writer 1-1.5 s) */
static u32 g_replaySecNow = 30;        /* the running buffer's clip length (replay_sec when it started) */
static inline u64 ReplayBytesFor(u32 sec)
{
    const u64 b = ((u64)sec * 17u * MB / 2u + REPLAY_STEP - 1u) / REPLAY_STEP * REPLAY_STEP;
    return b < 128ull * MB ? 128ull * MB : b;
}
#define REPLAY_BYTES    ReplayBytesFor(g_replaySecNow)
#define REPLAY_DATA_OFF BLOCK          /* the ring's data starts a write block into the file */
#define REPLAY_CLIP_US  ((u64)g_replaySecNow * 1000000ull)
#define PROGRAM_LOG_US  3000000ull     /* a started program is looked at this long after pm said so */
#define REPLAY_RETRY_US 3000000ull     /* between tries to start the buffer */
#define REPLAY_BEAT_US  4000000ull     /* the app's beat older than this: the app is off the screen */
#define MAX_REC_US      3600000000ull  /* a recording goes on in a new file after an hour: timeUs (32 bits) wraps at 71.6 min */
#define KEEP_FREE      (4u * MB)      /* never leave less SYSTEM memory than this */
#define KEEP_FREE_LITE (1u * MB)      /* the same in an extended-memory game (Old 3DS): no applets open there */
/* The normal profile (a recording or the replay buffer goes on in HOME): HOME Menu takes ~6 MB when
   it opens (O3DS 2026-11-08). With KEEP_FREE it crashed: MH3G with a CTRPF plugin (5 MB) and the
   replay buffer left 5.9 MB (menu data abort, issue #7, O3DS 2026-11-17); 11 MB was fine. */
#define KEEP_FREE_HOME (8u * MB)
/* SYSTEM free under this at start: the light profile (normally ~23 MB). Above KEEP_FREE_HOME + a
   normal start's ~5.2 MB (arena, reference frames, audio queue, the smallest ring): at 12 MB a
   start between 12 and ~13.5 MB free was refused once KEEP_FREE_HOME became 8 MB. */
#define LITE_BELOW     (14u * MB)
/* Light profile ring: HOME Menu takes ~6 MB of the ~7.4 MB an extended-memory game leaves, as soon as
   0.15 s after the button (O3DS 2026-11-08). The capture buffers go back at once on HOME; the ring
   only after the writer's current block, so it must be small enough for HOME without it. */
#define LITE_RING_MAX  (1u * MB)
/* The replay buffer in an extended-memory game with no launcher plugin of ours (the no-plugin list):
   light, in SYSTEM memory, stopped on HOME as a light recording is. MH4G left 7304 KB free, a light
   recording took 2880 KB of it (O3DS 2026-11-17). */
#define REPLAY_EXT_MIN (5u * MB)
#define HOME_POLL_US   500000ull      /* APT is asked this often whether HOME Menu has left the screen */
#define BLOCK_LITE     (128u * KB)    /* the writer's block there: the ring goes back sooner */
#define MAX_SLOTS      9u   /* RGB565 frames: 9 fit the arena made for 6 BGR8 ones */
#define BIG_VA         0x0C000000u
#define REG32(a)       (*(volatile u32 *)(a))
#define PDC_VA(screen) (0x1EF00400u + 0x100u * (screen))
#define PAD_VA         0x1EC46000u
#define VRAM_VA        0x1F000000u
#define VRAM_PA        0x18000000u
#define VRAM_SIZE      0x00600000u
/* DSP shared memory (plan 3.7): two 0x8000-byte regions the DSP and the game
   use as a double buffer; layout from azahar audio_core/hle/shared_memory.h */
#define DSP_VA          0x1FF00000u
#define DSP_REGION(i)   (DSP_VA + 0x50000u + 0x20000u * (i))
#define DSP_REGION_SIZE 0x8000u
#define DSP_FINAL_OFF   0xA80u        /* Final Mix Samples: what the speakers play */
#define DSP_COUNTER_OFF 0x7FFEu       /* frame counter, written by the game */
#define AUDIO_FRAME     160u          /* stereo samples per DSP frame (~4.9 ms) */
#define AUDIO_BYTES     (AUDIO_FRAME * 4u)
#define MIC_GAIN_DEFAULT 64u          /* 43 (the console's) is quiet, 100 clips (O3DS 2026-12-03) */
#define AUDIO_QUEUE     512u          /* frames between the audio thread and the converter (~2.5 s; raw mode ~0.3 s) */
#define AUDIO_QUEUE_LITE 256u
#define AUDIO_POLL_US   1000u         /* a region holds a frame ~9.8 ms; two equal reads needed */
/* Old 3DS: every 2 ms while no frame is half seen, 1 ms while one is (a changed block waits for its
   second equal read). A wake-up every 1 ms at 0x18 on the system core made the music stutter in Taiko
   no Tatsujin Dokodon with the converter there too (O3DS 2026-12-11: fine with audio=off, and at 2 ms).
   2 ms throughout lost frames a region gets twice in a row: 45 filled in over 21.8 s of a Taiko clip,
   4 at 1 ms, 6 this way (437 wake-ups a second instead of 1000). */
#define AUDIO_POLL_O3DS_US 2000u
#define AUDIO_TRAILER   16u           /* R3DA payload after the samples, see r3d_format.h */
#define AUDIO_RESERVE   (256u * KB)   /* ring space video frames leave for audio (~1.6 s) */
#define DSP_SNAP_US     30000000u     /* audio_debug only: full DSP region snapshot every 30 s (ring < 50%) */
#define PDN_DSP_CNT_VA  0x1EC41230u   /* bit 0: DSP out of reset, bit 1: DSP clock on */
/* DSP memory is only read while the DSP runs (not during app switches / sleep).
   It is mapped cached (MemoryMapping): without invalidating first, reads return
   stale 32-byte cache lines in random order (raw capture, 2026-11-03), which
   showed up as "partial" and out-of-order audio frames. Games do the same
   (DSP_InvalidateDataCache before reading the shared regions). */
#define DSP_RUNNING()   ((*(const volatile u8 *)PDN_DSP_CNT_VA & 3u) == 3u)

typedef struct {
    u32 hotkey;      /* KEY_* mask */
    u32 fps;         /* 30 / 20 / 15 */
    bool top;        /* record the top screen */
    bool bottom;     /* record the bottom screen (screens=top: off; screens=bottom: the only one) */
    u32 bottomFps;   /* bottom_fps: with both screens, the bottom one at most this often (15, 10, 5, 1); 0: fps (#18) */
    u32 led;         /* 0 off, 1 solid, 2 pulse: 1.7's key, what the events without their own led_* key follow */
    LedEvent ledEv[LED_EV_COUNT];   /* LED Studio (ledcfg.h): each event's light */
    bool audio;      /* record the DSP output */
    bool mic;        /* mic=on (off by default): the microphone goes into recordings (R3DV, mic.c) */
    u32 micGain;     /* mic_gain=0..119 (a test, not in the app): the chip's gain while recording */
    bool audioDebug; /* diagnostics: no video, raw DSP output polls every 250 us */
    u32 maxFileMb;   /* a recording goes on in a new file past this (tests set less: max_file_mb) */
    /* Huffman stage (huffman=on, not in the app). Off: on an Old 3DS neither core had the time for
       it in Mario Kart 7 (game's core: 1 frame in 3 coded; packer on the system core: 64-76 ms a
       frame, the converter waited and ~1060 frames were lost, O3DS 2026-11-09). Left for New 3DS
       tests; every reader decodes R3DH. */
    bool huff;
    /* Q565 frames (intra=on, not in the app). Off: in C the converter took ~54 ms a frame for them
       on an Old 3DS (XR32 ~11 ms) and lost ~550 frames in 30 s of Mario Kart 7, though they took a
       third of the bytes (O3DS 2026-11-09). On again once the encoder is fast enough. */
    bool intra;
    /* quality=lossless (the app's Quality setting): XR32 only, every frame exact, as before 0.12.
       auto: frames of a picture that changes all over are stored as C420 (codec.h). */
    bool lossless;
    s8 c420;         /* c420=on / off (not in the app): overrides the console's default, -1: default */
    /* codec_arm=on / off (not in the app): the BGR8 encoders in ARM assembly, C420 (codec/source/c420_arm.s)
       and the columns XR32 converts (codec/source/convert_arm.s).
       -1 default: Old 3DS only (not tested on a New 3DS yet); off: always the C code */
    s8 codecArm;
    /* n3ds_test=on (a test build has it on: make REC_TESTBUILD=1), New 3DS only: benches at start-up
       (per core, at both processor speeds), an idle probe of every core around each recording, and
       each recording takes the next of TEST_VARS (codec, cores). One session of a tester's gives
       what the New 3DS defaults need. */
    bool n3dsTest;
    u16 audioPollUs;    /* audio_poll_us=N (a test, not in the app): the audio thread's period, 500-5000; 0 default */
    s8 o3dsCore;        /* o3ds_core=0 or 1 (a test, not in the app): the Old 3DS converter always on that core; -1 auto */
    s32 axiQos;         /* axi_qos=<hex> (a test, not in the app): GSPGPU SetAxiConfigQoSMode at a recording's start; -1 none */
    bool old30;         /* old30=off restores the previous scheduler in the trial build */
    bool o3dsDual;      /* o3ds_dual=on (a test, not in the app): both converters at once on an Old 3DS. Off:
                           MK7 29.6 / 28.3 fps on one (the game's core, .cores), 29.4 / 21.9 on both (2026-12-01) */
    u32 sdLimitKb;   /* sd_limit_kb=N (not in the app, a test): the card takes at most N KB/s, as a slow one would */
    bool bench;      /* codec_bench=on: CodecBench at start-up (~0.6 s on an Old 3DS), not in the app */
    /* c420h_bench=N (a measurement, not in the app): every Nth C420 frame is also made into C420H
       (codec.h) and thrown away, timed; idle loops count each core's free time during a recording.
       The recording itself does not change. 0: off */
    u32 c420hBench;
    /* n3ds_boost=off (not in the app): a New 3DS records at the speed the running program chose, no
       804 MHz + L2 (CpuBoost); for a game that misbehaves while recording (a report's next step) */
    bool n3dsBoost;
    /* launch_hold=on (not in the app, a test key): no frames from the application's memory while
       a program starts during a recording (front.h front_hold_fcram); off by default */
    s8 launchHold;
    /* appmem_fix=off (not in the app): leave the application memory limit as pm left it (AppMemFix) */
    bool appMemFix;
    /* ctrpf_capture=off (not in the app): no frames from a CTRPluginFramework menu (CtrpfDma) */
    bool ctrpf;
    /* zlzr_in_games=off (not in the app): ir:rst is not started again in a game that stopped it, ZL /
       ZR then work only where it runs already (IrrstKeepAlive); for a game that takes it badly */
    bool zlzrInGames;
    bool abTest;     /* ab_test=on: each recording takes the next AB_* variant (not in the app) */
    bool replay;     /* replay=on: the replay buffer runs whenever nothing else is recorded */
    u32 saveKey;     /* replay_hotkey: KEY_* mask that saves the buffer's last 30 s as a clip */
    bool autostart;  /* autostart=on: the recorder starts with the console (launch on startup, AutoApply) */
    bool inputs;     /* inputs=on (the default): the buttons pressed go into the recording (R3DI, InputPoll) */
    u32 replaySec;   /* replay_sec: a clip's length, 15 / 30 / 60 / 120 / 300 (ReplayBytes) */
    u32 topKey, bottomKey;   /* hotkey_top, hotkey_bottom (2.3, 0: not set): a recording of that screen alone */
    bool mainBottom; /* main_screen=bottom: with both screens, the bottom one keeps its frames first (PollScreens) */
    bool shots;      /* screenshots=on (the default, 2.1): shotKey takes a screenshot (Shot*) */
    u32 shotKey;     /* screenshot_hotkey: KEY_* mask */
    bool shotTop, shotBottom;   /* screenshot_screens: both (the default), top or bottom */
    bool recFromReplay;   /* rec_from_replay=on (2.1, off by default): the record hotkey while the replay buffer
                             runs keeps its last replay_sec as the recording's start (RecFromReplay) */
    bool skipShort;       /* skip_short=on (off by default): a recording stopped with the hotkey within 3 s is not kept */
} Config;

static Config g_cfg = { .o3dsCore = -1, .axiQos = -1, .o3dsDual = false, .launchHold = -1, .appMemFix = true, .ctrpf = true, .zlzrInGames = true, .hotkey = KEY_R | KEY_SELECT, .fps = 30, .top = true, .bottom = true, .led = 2, .audio = true,
                        .mic = false, .micGain = MIC_GAIN_DEFAULT,
                        .audioDebug = false, .maxFileMb = REC_MAX_FILE_MB, .huff = false, .intra = false, .lossless = false, .c420 = -1, .codecArm = -1, .bench = false, .n3dsBoost = true, .abTest = false,
                        .replay = false, .saveKey = KEY_X | KEY_SELECT, .inputs = true, .replaySec = 30, .mainBottom = false,
                        .shots = true, .shotKey = KEY_Y | KEY_SELECT, .shotTop = true, .shotBottom = true,
#ifdef REC_TESTBUILD
                        .n3dsTest = true,
#endif
                      };

/* main_screen: the screen that keeps its frames first (the top one unless the game is played on the
   bottom one); the other is the second */
static inline int SecondScreen(void) { return g_cfg.mainBottom ? 0 : 1; }

/* g_cfg.top / .bottom are what is recorded now: the Screens setting (g_setTop / g_setBottom), or one
   screen for the recording started with hotkey_top / hotkey_bottom. That choice lives until its
   recording has ended for good: a pause of the recorder's own (lid, HOME, an applet, the 4 GB file,
   an extended-memory game's reboot) keeps it. Never changed while something records. */
static bool g_setTop = true, g_setBottom = true;
static ScreenPick g_pick;

static void ScreensPick(ScreenPick pick)
{
    g_pick = pick_needed(pick, g_setTop, g_setBottom);
    g_cfg.top = g_pick ? g_pick == PICK_TOP : g_setTop;
    g_cfg.bottom = g_pick ? g_pick == PICK_BOTTOM : g_setBottom;
}

static bool RecKeyHeld(u32 pad, ScreenPick *pick)
{
    return rec_key_held(pad, g_cfg.hotkey, g_cfg.topKey, g_cfg.bottomKey, pick);
}


static const char *ScreensName(void)
{
    return g_cfg.top && g_cfg.bottom ? "both" : g_cfg.top ? "top" : "bottom";
}

/* ------------------------------------------------------------------ shared page */

volatile RecShared g_shared __attribute__((aligned(0x1000), used)) = {
    REC_SHARED_MAGIC, REC_SHARED_VERSION, REC_STATE_STARTING, REC_CMD_NONE,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, { 0 }, 0, { 0 }, 0, 0, 0, 0, { 0 }, REC_AUTO_OFF, 0, { 0 }, 0, 0, 0, 0, 0, 0,
};

/* ------------------------------------------------------------------ init */

#define HEAP_SIZE (256u * KB)
extern char *fake_heap_start, *fake_heap_end;
extern u32 __ctru_heap, __ctru_heap_size, __ctru_linear_heap, __ctru_linear_heap_size;
void __sync_init(void);
void __sync_fini(void);
void __system_initSyscalls(void);
void __libc_init_array(void);
void __libc_fini_array(void);

void __system_allocateHeaps(void)
{
    u32 out = 0;
    __ctru_heap = 0x08000000;
    __ctru_heap_size = HEAP_SIZE;
    __ctru_linear_heap = 0;
    __ctru_linear_heap_size = 0;
    svcControlMemoryUnsafe(&out, __ctru_heap, HEAP_SIZE, (MemOp)(MEMOP_ALLOC | MEMOP_REGION_SYSTEM),
                           (MemPerm)(MEMPERM_READ | MEMPERM_WRITE));
    fake_heap_start = (char *)__ctru_heap;
    fake_heap_end = fake_heap_start + HEAP_SIZE;
}

void __appInit(void)
{
    Result rc;
    for (rc = 0xD88007FA; rc == (Result)0xD88007FA; svcSleepThread(500 * 1000LL))
        rc = srvInit();
    srvSetBlockingPolicy(true);   /* a full service port fails instead of blocking forever */
    fsInit();
    archiveMountSdmc();
}

static void IrrstClose(void);

void __appExit(void)
{
    IrrstClose();   /* (ZL / ZR, if a hotkey had them) */
    ptmSysmExit();
    archiveUnmountAll();
    fsExit();
    srvExit();
}

void initSystem(void (*retAddr)(void))
{
    (void)retAddr;
    g_shared.initStage = 1;
    __sync_init();
    __system_initSyscalls();
    __system_allocateHeaps();
    g_shared.initStage = 2;
    __appInit();
    __libc_init_array();
    g_shared.initStage = 3;
}

void __ctru_exit(int rc)
{
    (void)rc;
    __libc_fini_array();
    __appExit();
    __sync_fini();
    svcExitProcess();
}

#include "parts/log_fs.c"
#include "parts/led.c"
#include "parts/config.c"
#include "parts/bigmem.c"
#include "parts/rec_state.c"
#include "reserve.h"
#include "parts/files.c"
#include "parts/writer.c"
#include "parts/encode.c"
#include "parts/audio.c"
#include "parts/inputs.c"
#include "parts/converter.c"
#include "parts/capture.c"
#include "parts/armselect.c"
#include "parts/testbuild.c"
#include "parts/shots.c"
#include "parts/boost_watch.c"
#include "parts/plugin_loader.c"
#include "parts/autostart.c"
#include "parts/mic.c"
#include "parts/recovery.c"
#include "parts/plugmem.c"
#if REC_OLD30 == 2
#include "parts/reserve.c"
#endif
#include "parts/record_start.c"
#include "parts/record_stop.c"
#include "parts/loop_helpers.c"
#if REC_OLD30 == 2
#include "pace30_idle.h"
#include "parts/bank.c"
#include "parts/home_idle.c"
static bool g_litePost;
#endif

int main(void)
{
    svcGetProcessId(&g_ownPid, CUR_PROCESS_HANDLE);
    LightEvent_Init(&g_convEvent, RESET_ONESHOT);
#if REC_OLD30 == 2
    LightEvent_Init(&g_writerEvent, RESET_ONESHOT);
#endif
    LightEvent_Init(&g_packEvent, RESET_ONESHOT);
    LightLock_Init(&g_claimLock);
    LightLock_Init(&g_dropLock);
    LightLock_Init(&g_logLock);
    g_logLockOk = true;
    {
        s64 n3ds = 0;
        svcGetSystemInfo(&n3ds, 0x10000, 0x201);
        g_isNew3ds = n3ds != 0;
    }
    /* Started by the app: pm said nothing (0x10C) about the app, so LogStarted never saw it. The
       limit pm leaves at 64 MB after the app (New 3DS) could then not be put back, and Smash /
       CTGP-7 started next with it and rebooted the console (field logs 2026-11-22/23: "not put
       back", title 0, 5 of 5 after a start by the app). The app's own process gives the limit;
       taken first thing, while the app surely still runs. Logged once the log is open. */
    s64 appTidAtStart = 0;
    const u32 appPidAtStart = SeeApplication(&appTidAtStart);
    BootWait();
    if (g_bootStart)   /* the console is starting (HOME Menu, or the game the launcher rebooted into) */
        CardQuietFor(30ull * 1000 * 1000);
    InitFs();
    /* running again (the plugin after a game's reboot, launch on startup): the reboot note is not
       needed; it stays only when nothing started the recorder and the app does it (2.1) */
    if (g_sd)
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, REBOOT_FS));
    BootGuard();
    BootWaitServices();
    PluginTryCheck();   /* before EarlyLoader: it reads the no-plugin list */
    EarlyLoader();
    if (g_bootStart)   /* the rest of the system is still starting */
        svcSleepThread(2000 * 1000 * 1000);
    else   /* before the first question about free memory (the "recorder started" line) */
        g_olderWaitMs = OlderModuleGone();
    LoadConfig();
    ArmSelect();
    InitLed();
    g_shared.initStage = 4;

    /* the writer sits just above the converter: it mostly waits on the SD, and a starved writer
       fills the ring */
    Thread writer = threadCreate(WriterMain, NULL, 8 * KB, CONVERTER_PRIO - 1, 1, false);
    /* Old 3DS: the system core has little time to spare while a game runs (Smash: ~22 + 11 ms of
       encoding per pair of frames there, "no free slot" drops). On the game's core, at the lowest
       priority, the converter takes only the time the game's own threads leave idle while they
       wait for the GPU or the next screen refresh. (The idea comes from Luma3DS-Flashback's notes;
       no code from it.) The DMA, the writer and the audio stay on the system core. New 3DS: the
       system core keeps up; a game can also leave its core with little idle time there. */
    s64 isNew3ds = 0;
    svcGetSystemInfo(&isNew3ds, 0x10000, 0x201);
    g_isNew3ds = isNew3ds != 0;
    Thread conv = threadCreate(ConverterMain, (void *)0, 8 * KB, CONVERTER_PRIO, 1, false);
    g_writerThread = writer;
    g_convThread = conv;
    g_convThreads[0] = conv;
    g_convCores[0] = 1;
    g_convCount = 1;
    /* Old 3DS: a second converter on the game's core; each recording takes one of the two
       (StartRecordingAs) */
    if (!isNew3ds && conv && (g_convThreads[1] = threadCreate(ConverterMain, (void *)1, 8 * KB, CONVERTER_PRIO, 0, false)) != NULL)
    {
        g_convCores[1] = 0;
        g_convCount = 2;
    }
    /* the packer on the system core at the converter's priority (the writer stays above it) */
    Thread pack = threadCreate(PackerMain, (void *)0, 8 * KB, CONVERTER_PRIO, 1, false);
    g_packThread = pack;
    g_packThreads[0] = pack;
    g_packCores[0] = 1;
    g_packCount = 1;
    char extra[96] = "";
    const bool threadsFailed = isNew3ds && TestMarkerFound(TEST_THREADS_FS);
    if (threadsFailed)
        snprintf(extra, sizeof(extra), " left out: the console went down making them last time (" TEST_THREADS_FS ")");
    if (isNew3ds && !threadsFailed)
    {
        TestMarker(TEST_THREADS_FS, true);
        /* New 3DS: a second converter on core 2, which games leave idle (rsf CanAccessCore2); recordings
           use it (StartRecording). There Q565 took 4.7-5.9 ms a top-screen frame against 7.7-8.7 ms on
           the system core, which a game's own system calls keep ~40% busy (New 3DS XL 0.12.5,
           2026-11-12: 21 recordings in three programs, nothing dropped on either core). The test
           (n3ds_test) also tries core 3, and a second packer on core 3 (else 2). */
        u32 n = 0;
        for (s32 core = 2; core <= (g_cfg.n3dsTest ? 3 : 2) && g_convCount < 2; core++)
        {
            Thread t = threadCreate(ConverterMain, (void *)1, 8 * KB, CONVERTER_PRIO, core, false);
            n += (u32)snprintf(extra + n, sizeof(extra) - n, " converter core %ld %s;", core, t ? "ok" : "refused");
            if (t)
            {
                g_convThreads[1] = t;
                g_convCores[1] = core;
                g_convCount = 2;
            }
        }
        for (s32 core = 3; g_cfg.n3dsTest && core >= 2 && g_packCount < 2; core--)
        {
            Thread t = threadCreate(PackerMain, (void *)1, 8 * KB, CONVERTER_PRIO, core, false);
            n += (u32)snprintf(extra + n, sizeof(extra) - n, " packer core %ld %s;", core, t ? "ok" : "refused");
            if (t)
            {
                g_packThreads[1] = t;
                g_packCores[1] = core;
                g_packCount = 2;
            }
        }
        svcSleepThread(100 * 1000 * 1000);   /* the new threads have run by now */
        TestMarker(TEST_THREADS_FS, false);
        g_testExtraCores = true;
        g_convActive = g_convCount > 1 ? 1u : 0u;   /* from the start: no switch with a frame on its way */
    }
    /* highest non-privileged priority: a poll late by more than ~6 ms loses a frame
       (v5: ~1 per second at 0x20); it only reads 1.3 KB per ms */
    Thread audio = threadCreate(AudioMain, NULL, 4 * KB, 0x18, 1, false);
    if (!writer || !conv || !audio || !pack)
    {
        g_shared.state = REC_STATE_ERROR;
        g_shared.lastError = (s32)0xE0000004;
        Log("start-up failed: threadCreate");
        LED_SIGNAL(LED_EV_ERROR);
        for (;;)
        {
            if (g_shared.cmd == REC_CMD_EXIT)
                break;
            LedTick();
            svcSleepThread(50 * 1000 * 1000);
        }
        g_shared.state = REC_STATE_EXITED;
        return 0;
    }
    s64 luma = 0, n3ds = 0;
    svcGetSystemInfo(&luma, 0x10000, 0);
    svcGetSystemInfo(&n3ds, 0x10000, 0x201);
    const u32 kv = osGetKernelVersion();
    Log("recorder started (build " __DATE__ " " __TIME__ ", %s, Luma %lu.%lu.%lu, kernel %lu.%lu-%lu, hotkey mask %03lX, "
        "fps %lu, screens %s, audio %s, file limit %lu MB, SYSTEM free %lu KB, SD free %lu MB, converter on core %d, "
        "FS priority %ld -> %ld%s%s)",
        n3ds ? "New 3DS" : "Old 3DS", (u32)(luma >> 24) & 0xFF, (u32)(luma >> 16) & 0xFF, (u32)(luma >> 8) & 0xFF,
        GET_VERSION_MAJOR(kv), GET_VERSION_MINOR(kv), GET_VERSION_REVISION(kv), g_cfg.hotkey, g_cfg.fps,
        ScreensName(), g_cfg.audio ? "on" : "off", g_cfg.maxFileMb, osGetMemRegionFree(MEMREGION_SYSTEM) / KB,
        SdFreeMb(), (int)g_convCores[g_convActive], (s32)g_fsPrioOld, (s32)g_fsPrioNew, g_cfg.huff ? "" : ", Huffman off",
        g_cfg.abTest ? ", A/B test" : "");
    if (n3ds)
        g_ptmSysm = R_SUCCEEDED(ptmSysmInit());
    if (n3ds && g_cfg.n3dsTest)
    {
        Log("New 3DS test build: extra threads:%s", extra[0] ? extra : " none");
        if (TestMarkerFound(TEST_BENCH_FS))
            Log("test benches left out: the console went down in them last time (" TEST_BENCH_FS ")");
        else
        {
            TestMarker(TEST_BENCH_FS, true);
            TestBenches();
            TestMarker(TEST_BENCH_FS, false);
        }
    }
    else if (g_cfg.bench)
        CodecBench();
    if (g_cfg.c420hBench)
        IdleLoopsQuiet();
    Log("start: %s, %lu ms after the kernel, waited %lu ms for the card and services; launch on startup %s", g_bootStart ? "WITH THE CONSOLE" : "by the app or the plugin",
        (u32)(TicksToUs64(g_startTick) / 1000u), (u32)g_bootWaitMs, g_cfg.autostart ? "on" : "off");
    if (g_olderWaitMs)
        Log("start: the older recorder was still going away: waited %lu ms for it", g_olderWaitMs);
    if (appPidAtStart)
        Log("application at the start: pid %lu title %016llX, the applications' memory limit %s", appPidAtStart,
            (u64)appTidAtStart, g_appResLimit ? "kept for later" : "NOT reachable");
    AutoApply();
    const bool resumeInGame = AfterReboot();
    RecoverCutOff();   /* before PrepareNext: it deletes NEXT_FS */
    for (u32 i = 0; i < 2 && g_cfg.replay && g_sd; i++)   /* before PrepareNext: it leaves room for missing ones */
        g_rpReady[i] = ReplayFileWhole(i, REPLAY_FILE_BYTES);
    if (!g_cfg.replay && g_sd)   /* off (the app turns it off after a power-on): the card gets its 512 MB back */
        ReplayRemoveFiles();
    g_shared.state = REC_STATE_IDLE;
    LED_SIGNAL(LED_EV_READY);
    if (g_plgTid && !g_recoveryPending && g_sd) {
        u64 bytes = 0;
        g_prepFile = TakeLeftFile(&bytes);
        if (g_prepFile) {
            g_prepReached = bytes;
            Log("inherited prepared recording file %llu MB", bytes / MB);
        }
    }
    if (!g_prepFile || REC_OLD30 == 2)   /* (one inherited goes on growing if it is not whole) */
        PrepareNext();

    /* Power-off and reboot (leaving System Settings reboots the console, O3DS 2026-11-07): ptm
       announces it (0x108), then pm asks every process to end (0x100) and kills it a moment later.
       A recording is saved properly first instead of being cut off. */
    Handle notif = 0;
    if (R_SUCCEEDED(srvEnableNotification(&notif)))
    {
        srvSubscribe(PTMNOTIFID_SHUTDOWN);
        srvSubscribe(0x100);
        srvSubscribe(0x213);   /* lid opened (NS) */
        srvSubscribe(0x214);   /* lid closed: the console goes to sleep */
        srvSubscribe(0x204);   /* HOME pressed (Rosalina publishes it too) */
        /* For the log only, and after the ones the recorder needs (a process may subscribe to a
           limited number): what happened to the console when a recording or a game ends badly.
           A report with "the game hung" could not be told from "the game crashed" without them. */
        srvSubscribe(0x10C);   /* pm: an application has started (and front.h's quiet time) */
        srvSubscribe(0x202);   /* POWER pressed */
        srvSubscribe(0x203);   /* POWER held: the user forces the console off */
        srvSubscribe(0x20C);   /* mcu: fatal hardware condition (its watchdog) */
        for (u32 id = 0x110; id <= 0x113; id++)   /* pm: an application has ended */
            srvSubscribe(id);
    }
    else
        notif = 0;
    bool systemEnd = false;
    /* The lid: in sleep the GPU and LCD are off, and reading their registers or DMA from VRAM
       froze the whole console (New 3DS, 2026-11-07). Closing the lid saves the recording; it goes
       on in a new file a moment after the lid opens. ptm:u is a second source for the lid state. */
    const bool ptmu = R_SUCCEEDED(ptmuInit());
    g_ptmu = ptmu;
    bool lidClosed = false, lidResume = false;
    u64 resumeAt = 0, lastLidPoll = 0;
    bool resumeOnPlg = false;
    u64 lastUpCheck = 0;
    if (resumeInGame && g_orderKept)   /* started with the console: the game is not there yet */
        resumeOnPlg = true;
    else if (resumeInGame)   /* the game draws its first frames by then; same path as after the lid */
    {
        lidResume = true;
        resumeAt = Ticks() + SYSCLOCK_ARM11 * 2;
    }

    bool comboHeld = true;   /* a combo still held from the launch must not start a recording */
    bool saveHeld = true;
    bool shotHeld = true;
    u64 replayAt = 0;        /* no try to start the replay buffer before this tick */
    u64 lastBattery = 0, lastAppCheck = 0, noAppSince = 0;
    bool homeResume = false, homeSeen = false;   /* a recording saved for HOME goes on after it */
    bool homeReplay = false;                     /* ... or it was the replay buffer: that starts again */
    u32 homePid = 0;                             /* the game HOME was pressed in */
    u64 lastHomePoll = 0;
    u32 homeActive = 0;                          /* APT's applet in front at the last look */
    u64 homePressAt = 0;
    u32 lastPlg = 0;
    bool reloadPending = false;
    int ledPreview = -1;   /* LED Studio's Preview waits for the reload of its settings */
    u64 lastHomeEvent = 0;
    u64 startedLogAt = 0;    /* an application started: its log line is due at this tick */
    u64 appMemFixAt = 0, appMemFixFrom = 0;   /* AppMemFix is due (an application ended with the limit low) */
    for (;;)
    {
        u32 cmd = __atomic_exchange_n(&g_shared.cmd, (u32)REC_CMD_NONE, __ATOMIC_SEQ_CST);   /* none lost between */
        u32 nid = 0;
        if (notif && svcWaitSynchronization(notif, 0) == 0 && R_FAILED(srvReceiveNotification(&nid)))
            nid = 0;
#if REC_OLD30 == 2
        HomeEvent(nid);
#endif
        const bool appOnScreen = AppOnScreen();
        if (g_bootTry && Ticks() - g_startTick > BOOT_OK_US * (SYSCLOCK_ARM11 / 1000000u) && Ticks() - lastUpCheck > SYSCLOCK_ARM11)
        {
            lastUpCheck = Ticks();
            if (SystemUp())
                BootTryDone("ok: 20 s and HOME Menu or a program runs");
            else if (Ticks() - g_startTick > 120ull * SYSCLOCK_ARM11)
            {
                AutoRemove("nothing but system modules ran 2 minutes after the start");
                WriteSmall(AUTO_BLOCK_FS, "", 0);
                BootTryDone("FAILED: the override is removed");
                g_shared.autoState = REC_AUTO_FAILED_START;
            }
        }
        if (g_orderKept && Ticks() - g_startTick > 120ull * SYSCLOCK_ARM11)
        {
            AfterPluginUp("no plugin after 2 minutes");
            resumeOnPlg = false;   /* a plugin much later is not the reboot's: no recording out of nowhere */
        }
        if (g_plgTryAt && Ticks() - g_plgTryAt > PLG_TRY_OK_US * (SYSCLOCK_ARM11 / 1000000u))
            PluginTryEnd("runs 30 s with the launcher plugin");
        if (!g_shutdownSeen && Ticks() - lastBattery > 600ull * SYSCLOCK_ARM11)   /* every ten minutes, whatever runs (not while the system goes down: mcu, ptm:u) */
        {
            lastBattery = Ticks();
            const Battery b = BatteryNow();
            Log("battery %u%%, %lu mV%s; %s, replay buffer %s; LED through %s, mcu::HWC found taken %lu times", b.pct,
                b.mv, b.charger ? ", ON THE CHARGER" : "",
                !g_recording ? "not recording" : g_replay ? "the replay buffer runs" : "a recording runs",
                g_cfg.replay ? "on" : "off", g_ledPtm ? "ptm:sysm" : "mcu::HWC", g_mcuBusy);
        }
        if (!g_recording && g_cfg.replay && Ticks() - lastAppCheck > 2ull * SYSCLOCK_ARM11)
        {
            lastAppCheck = Ticks();
            g_frontPid = ApplicationPid();
            front_note(&g_front, g_frontPid, lastAppCheck);
        }
#if REC_OLD30 == 2
        /* Only the recorder's live idle UI may borrow the launch quiet
           window. A HOME notification revokes panelMs immediately. */
        g_rpPanel = appOnScreen && PanelFresh() && !g_prepThread && !g_recording &&
            !g_recoveryPending && !g_powerOffQuiet && !g_shutdownSeen && !lidClosed &&
            !lidResume && !homeResume && !g_inPlg && !home_interrupt(nid);
        if (g_cfg.replay && !g_frontPid && !g_recording)
            CardQuietFor(2000000ull);
#endif
        /* StopFileWork joined the allocator on lid close. Keep it off
           the card until ResumeStart has acquired the recording file.
           Active recordings already prevent new Replay preparation. */
        if (!lidResume && !homeResume)
            ReplayPrepare();
        if (ProcessWatch())
            AppletGuardStep(lidClosed);
        if (g_recording)
            LedKeep(g_replay);
        g_shared.replayOn = g_cfg.replay;
        /* not once the system goes down (0x108 / 0x100): ptm is the one powering off, and a kernel
           panic in ptm came at a power-off with a recording running three times (pc FFF1C1D8, its
           kernel stack FF441EC0: O3DS 2026-11-16, field 2026-11-21 and 2026-11-23), while this asked
           ptm:u ten times a second; the lid means nothing any more then */
        if ((g_recording || lidClosed) && ptmu && !g_shutdownSeen && Ticks() - lastLidPoll > SYSCLOCK_ARM11 / 10)   /* every 100 ms */
        {
            lastLidPoll = Ticks();
            u8 open = 1;
            if (R_SUCCEEDED(PTMU_GetShellState(&open)) && !nid)
                nid = !open && !lidClosed ? 0x214 : open && lidClosed ? 0x213 : 0;
        }
        if (nid == 0x214 && !lidClosed)
        {
            lidClosed = true;
            g_lidShut = true;   /* before the recording is saved: no next file is begun after it */
            StopFileWork();
            ShotTick(SHOT_ABORT);   /* nor a screenshot's file: the card is left alone while asleep */
            Log("lid closed%s", g_recording ? ": recording saved, it goes on when the lid opens" : "");
            if (g_recording)
            {
                const bool buffer = g_replay;   /* starts again by itself once the lid is open */
                if (buffer)
                    StopRecording("lid closed (sleep)", false);
                else
                    PauseStop("lid closed (sleep)", false);
                lidResume = !buffer;
            }
        }
        else if (nid == 0x213 && lidClosed)
        {
            lidClosed = false;
            g_lidShut = false;
            PrepareNext();   /* the file it did not begin while the lid was closed */
            if (lidResume)   /* the screens wake up a moment after the lid */
                resumeAt = Ticks() + SYSCLOCK_ARM11 * 3 / 2;
            replayAt = Ticks() + SYSCLOCK_ARM11 * 3 / 2;
            Log("lid opened%s", lidResume ? ": recording goes on in 1.5 s" : "");
        }
        /* HOME in a game that needs extra memory (Old 3DS): HOME Menu wants SYSTEM memory back when it
           opens, and with a light-profile recording in it HOME Menu crashed (ErrDisp 0xD8C3FBF3,
           O3DS 2026-11-08). The recording is saved as soon as HOME is pressed and goes on in a new
           file when the game is back: Rosalina's plugin status word in the config page says that
           (2 while our launcher plugin is swapped out for HOME, 1 again in the game). */
        if (nid == 0x204)
        {
            lastHomeEvent = Ticks();
#if REC_OLD30 == 2
            /* Keep the clip hotkey and audio alive through the HOME
               transition without capturing every animated banner. */
            if (g_recording && g_replay)
                g_guard216.homeUntil = lastHomeEvent + 2ull * SYSCLOCK_ARM11;
#endif
            CardQuietFor(CARD_QUIET_US); /* before any logging or FS operation */
            if (!g_recording && (g_shot.own[0] || g_shot.own[1]))   /* HOME Menu wants memory: an idle screenshot's goes now */
                ShotTick(SHOT_ABORT);
            /* what runs at that moment: HOME in a replay buffer hung the console twice (N2DS XL and
               O3DS, 2026-11-22/23, ~5 MB SYSTEM free both times) and nothing in the log said more.
               No more memory queries than before here: svcGetSystemInfo's free memory while another
               process changes its memory panicked the kernel twice (pc FFF1C1D8 lr FFF14754: the
               applet guard's polling in 0.12, this module's restart by the 1.5.0 update, 2026-11-21),
               and HOME Menu takes its memory right now. */
            Log("HOME pressed: SYSTEM free %lu KB; %s%s%s, applet guard %d%s, growing=%lu prepMB=%lu",
                osGetMemRegionFree(MEMREGION_SYSTEM) / KB,
                g_recording ? g_replay ? "the replay buffer runs" : "a recording runs" : "not recording",
                g_recording && g_lite ? " (light profile)" : "", g_recording && g_inPlg ? " (in the plugin's memory)" : "",
                (int)g_guard.st,
                g_recording && g_lite && !g_inPlg && !ag_lite(&g_guard) ? "; the recording is saved to give HOME Menu its memory" : "",
                g_growing, (u32)(g_prepReached / MB));
            /* not a light recording next to an applet (appletguard.h): that one is the guard's.
               A light replay buffer (no-plugin list) ends as well and starts again in the game. */
            if (g_recording && g_lite && !g_inPlg && !ag_lite(&g_guard))
            {
                homeReplay = g_replay;
                if (homeReplay)   /* its memory first: HOME Menu takes ~6 MB within ~0.15 s */
                    StopRecording("HOME in a game that needs extra memory", true);
                else
                    PauseStop("HOME in a game that needs extra memory", true);
                homeResume = true;
                homeSeen = false;
                homePid = ApplicationPid();
                homeActive = 0;
                lastHomePoll = Ticks();
                homePressAt = Ticks();
            }
            /* nothing records yet, but the buffer would start in HOME Menu's SYSTEM memory: its
               restart 1.5 s after a recording or a clip, or a game's first seconds. It started 3 s
               after HOME and HOME Menu crashed (ErrDisp 0xD8C3FBF3, MH4G, O3DS 2026-11-18): it
               waits for the game as a buffer saved for HOME does */
            else if (!g_recording && !homeResume && g_cfg.replay && !g_plgTid &&
                     OS_KernelConfig->app_memtype != 0 && OS_KernelConfig->app_memtype < 6)
            {
                const u32 pid = ApplicationPid();
                if (pid)
                {
                    Log("the replay buffer waits for the game (HOME in a game that needs extra memory)");
                    homeReplay = true;
                    homeResume = true;
                    homeSeen = false;
                    homePid = pid;
                    homeActive = 0;
                    lastHomePoll = Ticks();
                    homePressAt = Ticks();
                }
            }
        }
        {
            const u32 plg = *(const volatile u32 *)0x1FF800F0 & 0xFFFFu;   /* PLG_CFG_*: 1 running, 2 in HOME */
            if (plg != lastPlg)
            {
                if (OS_KernelConfig->app_memtype != 0)
                    Log("launcher plugin status %lu (%s): SYSTEM free %lu KB", plg,
                        plg == 1 ? "game" : plg == 2 ? "HOME, plugin swapped out" : plg == 3 ? "game closing" : "none",
                        osGetMemRegionFree(MEMREGION_SYSTEM) / KB);
                /* no order of ours for this game (no-plugin list, New 3DS, its own plugin): the plugin
                   is someone else's, and in an extended-memory game it eats the SYSTEM memory a light
                   recording needs (MH4G with a cheat plugin: 7268 -> 2148 KB, issue #46) */
                if (plg == 1 && !g_plgTid && OS_KernelConfig->app_memtype != 0 && OS_KernelConfig->app_memtype < 6)
                    Log("launcher plugin: not ours (no launcher order for this game): another plugin from "
                        "/luma/plugins is in the game; Rosalina's Plugin Loader off frees its memory");
                const u32 plgWas = lastPlg;
                lastPlg = plg;
                g_plgNoGood = false;
                if (plg == 1)
                {
                    AfterPluginUp("the plugin is in the game");
                    PluginTryStart();
                }
                if (plg == 1 && resumeOnPlg)   /* started with the console: the game draws a moment after its plugin starts */
                {
                    resumeOnPlg = false;
                    lidResume = true;
                    resumeAt = Ticks() + SYSCLOCK_ARM11 * 2;
                }
                if (plg == 1 && plgWas == 2 && lidResume && resumeAt)   /* it waited in HOME (LauncherAway): the game draws first */
                    resumeAt = Ticks() + SYSCLOCK_ARM11;
                if (homeResume && plg == 2)
                    homeSeen = true;
                if (homeResume && homeSeen && plg == 1)   /* back in the game: new file in 1 s */
                    HomeBack(&homeResume, homeReplay, &lidResume, &resumeAt, &replayAt);
                if (plg == 3 || plg == 0)   /* the game closes: Rosalina frees the plugin's memory after it */
                {
                    homeResume = false;
                    if (plgWas == 2)   /* closed from HOME: the recording that waited for the game does not go on */
                    {
                        lidResume = false;
                        resumeAt = 0;
                    }
                    PluginTryEnd("closes normally");
                    if (g_recording && g_inPlg)
                    {
                        const bool buffer = g_replay;
                        StopRecording("the game closes", false);
                        if (!buffer)
                            WriteSystemStop(true);   /* the console restarts right after: the app explains */
                    }
                    UnmapPluginMemory();
                }
            }
        }
        /* Back from HOME where the plugin status cannot say it (no plugin of ours, or a 64 MB game):
           APT's applet in front, HOME Menu first, then the same game again. Another game, or none:
           nothing goes on (an extended-memory game's close restarts the console anyway). */
        if (homeResume && !lidClosed && !g_shutdownSeen && Ticks() - lastHomePoll > HOME_POLL_US * (SYSCLOCK_ARM11 / 1000000u))
        {
            lastHomePoll = Ticks();
            const u32 active = AptActiveApplet();
            if (active != homeActive)   /* each change while it waits: what APT says on this console */
                Log("APT: applet in front %03lX (waiting for the game after HOME)", active);
            homeActive = active;
            if (active == 0x101)
                homeSeen = true;
            /* HOME Menu never came (the game held it back, e.g. while saving): the game is still in
               front 3 s after the button, so the recording or the buffer goes on */
            else if (active == 0x300 && !homeSeen && Ticks() - homePressAt > 3ull * SYSCLOCK_ARM11 && ApplicationPid() == homePid)
            {
                Log("HOME pressed, but HOME Menu did not open (APT): the game goes on");
                HomeBack(&homeResume, homeReplay, &lidResume, &resumeAt, &replayAt);
            }
            else if (homeSeen && active == 0x300)
            {
                const u32 pid = ApplicationPid();
                Log("back from HOME (APT): %s", pid == homePid ? "the same game" : "another program, nothing goes on");
                if (pid == homePid)
                    HomeBack(&homeResume, homeReplay, &lidResume, &resumeAt, &replayAt);
                else
                    homeResume = false;
            }
        }
        /* the lid opened with HOME Menu in front of an extended-memory game: its memory is there again
           only in the game, so the recording waits for it */
        if (lidResume && resumeAt && !lidClosed && Ticks() >= resumeAt && !LauncherAway())
        {
            lidResume = false;
            resumeAt = 0;
            if (g_recording && g_replay)
                StopRecording("a recording goes on", false);
            if (!g_recording && !ResumeStart())   /* joined only after PauseStop (lid, HOME); a start with the console stands alone */
                LED_SIGNAL(LED_EV_ERROR);
        }
        if (nid == 0x10C)   /* its process is looked at a moment later: nothing of ours in its first instant */
        {
            front_started(&g_front, Ticks());
            startedLogAt = Ticks() + PROGRAM_LOG_US * (SYSCLOCK_ARM11 / 1000000u);
        }
        else if (nid == 0x202 || nid == 0x203 || nid == 0x20C || (nid >= 0x110 && nid <= 0x113))
        {
            Log("system notification %03lX: %s; %s", nid,
                nid == 0x202 ? "POWER pressed" : nid == 0x203 ? "POWER held (forced power-off)" :
                nid == 0x20C ? "fatal hardware condition (mcu)" : "an application has ended",
                g_recording ? g_replay ? "the replay buffer runs" : "a recording runs" : "not recording");
            if (nid >= 0x110 && nid <= 0x113 && lastHomeEvent)
            {
                Log("HOME to application end %llu ms, growing=%lu", TicksToUs64(Ticks()-lastHomeEvent)/1000u, g_growing);
                lastHomeEvent = 0;
            }
            if (nid >= 0x110 && nid <= 0x113)
                g_rpHold = false;   /* the buffer's files are made again (TakeReplayFile) */
            /* pm puts the application memory limit back when the application ends (front.h
               app_limit_stuck); when it did not, AppMemFix does a moment later */
            const u32 lim = *(const volatile u32 *)0x1FF80040;
            if (nid >= 0x110 && nid <= 0x113 && app_limit_stuck(*(const volatile u8 *)0x1FF80030, lim) && !appMemFixAt)
            {
                Log("application memory limit stays at %lu KB after the application ended (title %016llX)", lim / KB,
                    g_lastAppTid);
                appMemFixFrom = Ticks();
                appMemFixAt = appMemFixFrom + SYSCLOCK_ARM11 / 2;
            }
        }
        if (appMemFixAt && Ticks() >= appMemFixAt)
        {
            appMemFixAt = 0;
            if (g_shutdownSeen || (g_front.noted && g_front.notedAt >= appMemFixFrom))
                Log("application memory limit left as it is: %s", g_shutdownSeen ? "the console turns off" : "an application started since");
            else
                AppMemFix();
        }
        if (startedLogAt && Ticks() >= startedLogAt && !g_shutdownSeen)
        {
            startedLogAt = 0;
            CtgpWatchStart(LogStarted());
        }
        CtgpWatchPoll(nid);
        MicStep(nid);
        if (nid == PTMNOTIFID_SHUTDOWN || nid == 0x100)
        {
            g_powerOffNow = nid == PTMNOTIFID_SHUTDOWN || g_powerOffSeen;
            BootTryDone(NULL);   /* a power-off or a game's reboot soon after the start is not a failed start */
            PluginTryEnd(nid == 0x100 ? "ends (reboot)" : "ends (power-off)");   /* nor a game that went down */
            Log("system notification %03lX: %s", nid, nid == 0x100 ? "the recorder must end" : "power-off or reboot");
            g_shutdownSeen = true;   /* no new recording and no file prepared from now on */
            g_prepStop = g_rpStop = true;   /* a file being made stops growing: the card is left alone */
            if (nid == PTMNOTIFID_SHUTDOWN)   /* ptm powers off: from here on nothing onto the card */
            {
                g_powerOffQuiet = true;
                if (g_recording)
                    PowerOffLeave();
            }
            const bool wasRecording = g_recording && !g_replay;
            const bool gameReboot = nid == 0x100 && !g_powerOffSeen;   /* a game's memory mode, System Settings... */
            if (gameReboot)
            {
                WriteGameOrder(wasRecording);
                /* the plugin loader on before the recording's save, which can outlast pm's ~1.5 s */
                LogGameOrder(wasRecording);
            }
            if (g_recording && g_replay)
                StopRecording(nid == 0x100 ? "the system ends the recorder" : "power-off or reboot", false);
            else if (g_recording)
            {
                StopRecording(nid == 0x100 ? "the system ends the recorder" : "power-off or reboot", false);
                WriteSystemStop(nid == 0x100 && !g_powerOffSeen && OS_KernelConfig->app_memtype != 0 &&
                                OS_KernelConfig->app_memtype < 6);
            }
            if (gameReboot)
            {   /* not a power-on that follows: the app leaves Replay as it was (an extended-memory
                   game closed and the console went back to HOME without the recorder). After the
                   recording's save: pm gives the module ~1.5 s */
                char t[24];
                snprintf(t, sizeof(t), "%llu", (unsigned long long)osGetTime());
                WriteSmall(REBOOT_FS, t, strlen(t));
            }
            if (nid == PTMNOTIFID_SHUTDOWN)
                g_powerOffSeen = true;
            if (nid == 0x100)
            {
                systemEnd = true;
                cmd = REC_CMD_EXIT;
            }
        }
        if (cmd == REC_CMD_RELOAD)
            reloadPending = true;
        if (cmd >= REC_CMD_LED_PREVIEW && cmd < REC_CMD_LED_PREVIEW + LED_EV_COUNT)
        {   /* LED Studio's Preview: the settings it just saved, then the event on the LED */
            reloadPending = true;
            /* not while recording: it would play when the recording stops, over its own signal */
            ledPreview = g_recording ? -1 : (int)(cmd - REC_CMD_LED_PREVIEW);
        }
        if (reloadPending && !g_recording)   /* never mid-recording: fps / screens / audio stay as they started */
        {
            reloadPending = false;
            const u32 replaySecWas = g_cfg.replaySec;
            const bool autostartWas = g_cfg.autostart;
            LoadConfig();
            if (g_cfg.replaySec != replaySecWas)   /* another length: files of the new size (ReplayPrepare) */
            {
                ReplayStopWorker();
                g_rpReady[0] = g_rpReady[1] = false;
                Log("replay length %lu s -> %lu s: files of %llu MB", replaySecWas, g_cfg.replaySec,
                    ReplayBytesFor(g_cfg.replaySec) / MB);
            }
            ArmSelect();
            if (g_cfg.autostart != autostartWas)   /* not at every reload: LED Studio sends one a change */
                AutoApply();
            g_replayFailed = false;
            if (!g_cfg.replay)
            {
                ReplayRemoveFiles();
                g_shared.replayError = REC_REPLAY_OK;
            }
            Log("settings reloaded (hotkey mask %03lX, fps %lu, screens %s, audio %s, led %lu)", g_cfg.hotkey, g_cfg.fps,
                ScreensName(), g_cfg.audio ? "on" : "off", g_cfg.led);
        }
        if (ledPreview >= 0 && !g_recording && !reloadPending)
        {
            Log("LED preview: %s", LEDCFG_KEY[ledPreview]);
            LedPreview(ledPreview);
            ledPreview = -1;
        }

#if REC_OLD30 == 2
        const bool panelBlocked = home_interrupt(nid) || lidClosed || g_shutdownSeen ||
            cmd == REC_CMD_EXIT || cmd == REC_CMD_RELOAD || lidResume || homeResume || g_powerOffQuiet;
        PanelJob(cmd == REC_CMD_PREPARE, panelBlocked);
        PanelAuto(appOnScreen, panelBlocked || cmd || g_inPlg, cmd == REC_CMD_PREPARE, g_isNew3ds);
        if (g_homeStart && (lidClosed || g_shutdownSeen || cmd == REC_CMD_EXIT))
            HomeEnd();
        /* HOME can leave the PID and title unchanged. A pending timer
           must never start a recording over the menu. */
        if (g_idleTest.start && (home_interrupt(nid) || lidClosed || g_shutdownSeen ||
                                 appOnScreen || g_recording || cmd || g_cfg.replay))
            g_idleTest.start = 0;
#endif
        if (lidClosed && !g_recording)   /* asleep: no LED, no buttons, no screens until the lid opens */
        {
            ShotTick(SHOT_POLL);   /* (a screenshot written as the lid closed gives its memory back)*/
            if (cmd == REC_CMD_EXIT)
                break;
            svcSleepThread(POLL_IDLE_US * 1000ull);
            continue;
        }
        LedTick();
        PrepareNextTick();
        if (g_inOn)
            InputPoll();
        bool toggle = false;
        IrrstTick();
        const bool irQuiet = g_lidShut || g_shutdownSeen || g_appletUp || appOnScreen ||
            (lastHomeEvent && Ticks() - lastHomeEvent < 3ull * SYSCLOCK_ARM11);
        const u32 pad = (~REG32(PAD_VA) & 0xFFFu) | IrrstKeys(irQuiet);
        ScreenPick pick;   /* the screens the recording hotkey asks for (none pressed: the setting's) */
        const bool recKey = RecKeyHeld(pad, &pick);
#if REC_OLD30 == 2
        HomeTick(pad, g_recording || nid == 0x10c || cmd || recKey);
#endif
        if (recKey)
        {
            toggle = !comboHeld;
            comboHeld = true;
        }
        else
            comboHeld = false;
        /* The replay hotkey: the buffer's last 30 s become a clip. At once, as the recording hotkey
           (with a 0.2 s hold first, short presses did nothing: O3DS 2026-11-14). */
        bool save = false;
        if ((pad & g_cfg.saveKey) == g_cfg.saveKey)
        {
            save = !saveHeld;
            saveHeld = true;
        }
        else
            saveHeld = false;
        /* the screenshot hotkey (2.1): at once too, whatever is running */
        if ((pad & g_cfg.shotKey) == g_cfg.shotKey && g_cfg.shotKey)
        {
            if (!shotHeld && ShotKeyOk())
                ShotTake();
            shotHeld = true;
        }
        else
            shotHeld = false;
        ShotTick(SHOT_POLL);

        if (g_recording)
        {
            u32 sleepUs = POLL_REC_US;
            ReapDmas();
            if (!g_cfg.audioDebug)
                sleepUs = PollScreens();
            if (DmasRunning())
                sleepUs = POLL_REC_US;   /* close them soon after they finish */
            UpdateBoost();
            if (g_cpuWait && cpu_boost_now(g_frontPid, FrontQuiet()))   /* a program runs and has loaded */
                CpuBoost(true);
            ConvProbeStep();
            /* New 3DS: a program that keeps core 2 busy itself starves the converter there (lowest
               priority) and frames find no free slot: back to the system core, as before 0.12.6,
               for the rest of this recording and the next ones */
            /* (rate-based: 8 "no free slot" drops within 2 s, after the first 3 s; a loading spike
               or the first key frames moved it off core 2 for good before, in every game) */
            bool core2Behind = false;
            if (g_isNew3ds && g_convActive == 1 && !g_testVar)
            {
                static u64 winAt;
                static u32 winDrops;
                const u64 t = Ticks();
                if (t - g_recStartTick < 3ull * SYSCLOCK_ARM11)
                {
                    winAt = 0;
                }
                else if (!winAt || t - winAt > 2ull * SYSCLOCK_ARM11)
                {
                    winAt = t;
                    winDrops = g_drops[DROP_NO_SLOT];
                }
                else
                    core2Behind = g_drops[DROP_NO_SLOT] - winDrops >= 8u;
            }
            if (core2Behind)
            {
                g_core2Behind = true;
                g_core2BehindPid = ApplicationPid();
                svcSetThreadPriority(threadGetHandle(g_convThreads[1]), CONVERTER_PRIO);   /* not left boosted */
                g_convActive = 0;
                g_convThread = g_convThreads[0];
                svcSetThreadPriority(threadGetHandle(g_convThread), g_boosted ? CONVERTER_PRIO_BOOST : CONVERTER_PRIO);
                if (g_packThread)
                    svcSetThreadPriority(threadGetHandle(g_packThread), g_boosted ? CONVERTER_PRIO_BOOST : CONVERTER_PRIO);
                Log("converter on core %ld fell behind: the system core while this program runs", g_convCores[1]);
            }
            const u64 now = Ticks();
            g_shared.recSeconds = (u32)(TicksToUs64(now - g_recStartTick) / 1000000u);
            g_shared.recKb = (u32)(g_written / KB);
            g_shared.dropped = g_dropped;
            g_shared.throttled = g_throttled;
            if (g_replay)
            {
                /* (a recording of other screens than the buffer's stands alone: one file has one set) */
                const ScreenPick want = toggle ? pick_needed(pick, g_setTop, g_setBottom) : PICK_NONE;
                if ((toggle || cmd == REC_CMD_START) && g_cfg.recFromReplay && !want)
                    RecFromReplay();
                else if (toggle || cmd == REC_CMD_START)
                {
                    const bool replayNormal = !g_lite;   /* the buffer had its memory: the recording should too */
                    __atomic_store_n(&g_clipSwitch, true, __ATOMIC_RELEASE);
                    StopRecording("a recording starts", false);
                    if (replayNormal)
                        WaitMemoryBack();
                    ScreensPick(want);
                    if (!StartRecording())
                        LED_SIGNAL(LED_EV_ERROR);
                    else
                        g_ownStart = true;
                    __atomic_store_n(&g_clipSwitch, false, __ATOMIC_RELEASE);
                }
                else if (save || cmd == REC_CMD_SAVE_CLIP)
                {
                    g_saveClip = true;
                    StopRecording("clip", false);   /* the buffer starts again from the idle part below */
                }
                else if (cmd == REC_CMD_EXIT)
                {
                    StopRecording("recorder exit", false);
                    break;
                }
                else if (R_FAILED(g_writeRc))
                    StopRecording("SD write error", false);
                else if (reloadPending)
                    StopRecording("settings changed", false);
                else if (appOnScreen)
                    StopRecording("the app is on the screen", false);
                else if (!g_frontPid)
                {
                    /* HOME Menu alone: nothing to keep (its banners move all the time, and the card and
                       the battery would pay for it). A moment's grace: a program closing and the next
                       one starting, and a clip of a game's last seconds saved right after it closed. */
                    if (!noAppSince)
                        noAppSince = now;
                    else if (now - noAppSince > 15ull * SYSCLOCK_ARM11)
                        StopRecording("no program is running (HOME Menu alone)", false);
                }
                else
                    noAppSince = 0;
#if REC_OLD30 == 2
                if (g_recording && g_replay) g_pollRequested = sleepUs;
#endif
                svcSleepThread((u64)(g_recording ? sleepUs : POLL_REC_US) * 1000ull);
                continue;
            }
            SpaceTick();
            const char *why = NULL;
            bool goOn = false;   /* the file is full: save it and go on in a new one */
            if (toggle || cmd == REC_CMD_STOP)
                why = "user";
            else if (cmd == REC_CMD_EXIT)
                why = "recorder exit";
            else if (g_written + 8ull * MB >= MAX_FILE || TicksToUs64(now - g_recStartTick) >= MAX_REC_US) {
                why = "file size (FAT32) or length limit: going on in a new file";
                goOn = true;
            }
            else if (R_FAILED(g_writeRc))
                why = "SD write error";
            else if (g_sdStop)
                why = "SD reserve reached";
#if REC_OLD30 == 2
            const bool post = toggle && ((g_compare && g_trialComplete) || g_litePost) &&
                              !g_cfg.replay && !g_shutdownSeen;
            if (why) g_litePost = false;
#endif
            g_hotkeyStop = toggle;
            if (why)
                StopRecording(why, false);
            g_hotkeyStop = false;
#if REC_OLD30 == 2
            if (post && g_savedOk && !lidClosed && !home_interrupt(nid))
                IdleBegin(true, ApplicationPid(), ApplicationTid());
#endif
            if (goOn && g_savedOk && LauncherAway())   /* the file got full in HOME: a new one, not joined, in the game */
            {
                g_pauseRoot[0] = 0;
                lidResume = true;
                resumeAt = Ticks();
            }
            else if (goOn && g_savedOk && !StartRecording()) /* ~1-2 s between the two files */
                LED_SIGNAL(LED_EV_ERROR);
            if (cmd == REC_CMD_EXIT)
                break;
            /* the pad, notifications and the lid are read here too: at most 20 ms late */
#if REC_OLD30 == 2
            if (g_recording && g_timingMetrics) {
                g_pollRequested = sleepUs;
                g_sleepStart = Ticks();
            }
#endif
            svcSleepThread((u64)(g_recording ? sleepUs : POLL_REC_US) * 1000ull);
#if REC_OLD30 == 2
            if (g_sleepStart) {
                const u32 actual = TicksToUs(Ticks() - g_sleepStart);
                const u32 late = actual > g_pollRequested ? actual - g_pollRequested : 0;
                g_wakeLate += late >= 2000;
                if (late > g_wakePeak) g_wakePeak = late;
                g_sleepStart = 0;
            }
#endif
            continue;
        }

        if (cmd == REC_CMD_EXIT)
            break;
        /* nothing records and nothing waits to go on: the Screens setting again */
        if (g_pick && !lidResume && !homeResume && !resumeOnPlg && !(g_guard.st != AG_NONE && g_guard.resume))
            ScreensPick(PICK_NONE);
#if REC_OLD30 == 2
        bool measured = false;
        if (g_idleTest.start && toggle)
        {
            if (!g_idleTest.after) toggle = false; /* second press cancels the pending start */
            g_idleTest.start = 0;
        }
        else if (g_idleTest.start)
        {
            if (!IdleFinished())
            {
                svcSleepThread(POLL_REC_US * 1000ull);
                continue;
            }
            const bool before = !g_idleTest.after;
            const u32 pid = ApplicationPid();
            if (!before && (!pid || pid != g_idleTest.pid || ApplicationTid() != g_idleTest.title))
                Log("pace30 after invalid: process changed");
            measured = IdleTakeStart(pid, before ? ApplicationTid() : 0);
            if (before && !measured)
            {
                Log("pace30 start cancelled: process changed or timeout (pid %lu -> %lu)", g_idleTest.pid, pid);
                LED_SIGNAL(LED_EV_ERROR);
            }
            toggle = measured;
        }
        if (toggle && !measured)
            ScreensPick(pick);
        if (!REC_RC && toggle && !measured && !cmd && !g_shutdownSeen && !appOnScreen &&
            old30_enabled(g_cfg.old30, g_isNew3ds || IsNew3ds(), g_cfg.replay, !g_cfg.lossless, g_cfg.fps) &&
            !g_cfg.abTest && !g_cfg.audioDebug && !g_cfg.o3dsDual && g_cfg.o3dsCore < 0 && g_cfg.c420 != 0 &&
            g_cfg.top && g_cfg.bottom && !g_cfg.bottomFps && g_convCount == 2)
        {
            const u64 tid = ApplicationTid();
            const u32 pid = ApplicationPid();
            const bool extended = g_plgTid && (u32)tid == g_plgTid && pid &&
                (tid == 0x00040000001B5100ull || tid == 0x00040000000EE000ull);
            if ((!g_trialComplete && tid == 0x0004000000030700ull) || extended ||
                (pid && tid == 0x000400000005EE00ull && !g_cfg.mainBottom && g_cfg.c420 < 0)) {
                LED_SIGNAL(LED_EV_READY);
                IdleBegin(false, pid, tid);
                continue;
            }
        }
        if (!measured) g_refHz = 0;
        g_manualRace = measured && g_idleTest.title != 0x000400000005EE00ull;
#endif
        if ((toggle || cmd == REC_CMD_START) && !g_shutdownSeen && !lidClosed)
        {
            ScreensPick(toggle ? pick : PICK_NONE);
            if (!StartRecording())
                LED_SIGNAL(LED_EV_ERROR);
            else
                g_ownStart = true;
#if REC_OLD30 == 2
            g_litePost = measured && g_recording && (g_inPlg || g_idleProbe) && !g_replay;
            g_manualRace = false;
#endif
            continue;
        }
        /* The clip hotkey with no replay buffer running (Replay off, HOME Menu alone, a game's first
           ~15 s, an applet): red three times, as for any clip not saved. It did nothing at all, and
           a user took it for Replay not working (issue #3, 2026-11-16). */
        if (save && !g_shutdownSeen && !lidClosed)
        {
            Log("clip hotkey: no replay buffer runs (%s)", !g_cfg.replay ? "Replay is off" : "it has not started here");
            LED_SIGNAL(LED_EV_ERROR);
            g_shared.clipMissWhy = !g_cfg.replay ? REC_CLIP_MISS_OFF : REC_CLIP_MISS_NOT_HERE;
            g_shared.clipMiss = g_shared.clipMiss + 1;   /* after the reason: the app reads it once this changes */
        }
        /* the replay buffer: on whenever the setting is and nothing else records. Not while a
           recording is about to go on (lid, HOME), nor while the next recording's file is still
           being made (its steps keep the card busy for seconds), nor while a program is still
           starting (front.h). A file that waits for the card to be quiet (CARD_QUIET_US) is not
           waited for: each program started pushes it 45 s on, and Replay did not start until a
           recording took the file (2.0.0, O3DS 2026-12-07); it grows under the buffer when its ring
           is nearly empty (PrepMain). */
        if (g_cfg.replay && !g_replayFailed && !g_shutdownSeen && !lidClosed && !lidResume && !homeResume && !appOnScreen &&
            g_frontPid && !ag_lite(&g_guard) &&
            !FrontQuiet() && !ReplayFilesSoon() && Ticks() >= replayAt && (!g_prepThread || g_prepDone || g_prepPaused))
        {
            noAppSince = 0;
            ScreensPick(PICK_NONE);   /* the buffer always keeps the setting's screens */
            if (StartRecordingAs(true))
                continue;
            if (g_rpNoSpace)
                g_shared.replayError = REC_REPLAY_NO_SPACE;
            replayAt = Ticks() + REPLAY_RETRY_US * (SYSCLOCK_ARM11 / 1000000u);
        }
#if REC_OLD30 == 2
        /* Keep the 50 ms idle loop cadence. Between rounds only read
           the display and D-pad, without extra IPC, FS or process scans. */
        if (g_homeStart) {
            for (int i = 0; i < 5; ++i) {
                svcSleepThread(10000ull * 1000);
                if (i < 4 && g_homeStart)
                    HomeTick(~REG32(PAD_VA) & 0xfffu, false);
            }
        } else
#endif
            svcSleepThread(POLL_IDLE_US * 1000ull);
    }

    ShotTick(SHOT_ABORT);   /* no screenshot half written at the exit */
    if (g_powerOffQuiet)   /* a power-off: the card is left as it is (a recording for RecoverCutOff) */
    {
        g_shared.state = REC_STATE_EXITED;
        svcExitProcess();
    }
    BootTryDone(NULL);
    /* exit (uninstall / update from the app): nothing may stay behind */
    bool inherited = false;
    if (g_prepThread || g_prepFile)
    {
        const Handle h = TakePrepared();
        if (h) {
            const Result closed = FSFILE_Close(h);
            /* a reboot (an extended-memory game, System Settings): the next start uses it as it is.
               Deleting 1 GB took 0.9 s of the ~1.5 s pm gives */
            inherited = systemEnd && R_SUCCEEDED(closed) &&
                        reserve_partial(g_prepReached, REC_OLD30 == 2 && !g_cfg.replay);
        }
    }
    if (!g_recoveryPending) {
        if (!inherited)
            FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, NEXT_FS));
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, INFO_FS));
    }
    if (!systemEnd)   /* a power-off keeps them for the next start; an uninstall or update does not */
        ReplayRemoveFiles();
    LedOff();
    Log(systemEnd ? "recorder ended by the system (power-off or reboot)" : "recorder exited");
    g_shared.state = REC_STATE_EXITED;
    /* the writer and converter threads are idle; the process exit ends them */
    if (g_sd)
        FSUSER_CloseArchive(g_sd);
    svcExitProcess();
    return 0;
}
