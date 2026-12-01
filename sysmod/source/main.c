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
#include "shared.h"
#include "autostart.h"
#include "front.h"
#include "plgring.h"
#include "appletguard.h"
#include "ledcfg.h"
#include "bmp.h"

/* Luma custom SVCs (csvc.s) */
Result svcControlMemoryUnsafe(u32 *out, u32 addr0, u32 size, MemOp op, MemPerm perm);
Result svcControlService(u32 op, ...);
Result svcMapProcessMemoryEx(Handle dstProcess, u32 vaDst, Handle srcProcess, u32 vaSrc, u32 size, u32 flags);   /* Luma 0xA0 */
Result svcUnmapProcessMemoryEx(Handle process, u32 va, u32 size);                                              /* Luma 0xA1 */
Result svcControlProcess(Handle process, u32 op, u32 varg2, u32 varg3);                                        /* Luma 0xB3 */

/* ------------------------------------------------------------------ config */

#define KB 1024u
#define MB (1024u * 1024u)
#define DIR_FS         "/3ds/recorder"
#define REC_DIR_FS     "/3ds/recorder/recordings"
#define NEXT_FS        REC_DIR_FS "/.next.tmp"
#define INFO_FS        REC_DIR_FS "/.next.info"   /* a running recording: start time + a safe length */
#define INFO_MAGIC     0x49443352u                /* "R3DI" */
#define INFO_EVERY_US  5000000u
#define STOPPED_FS     DIR_FS "/.system_stop"     /* the recording the system's power-off / reboot stopped (the app tells) */
#define REBOOT_FS      DIR_FS "/.reboot"          /* osGetTime() of a reboot that was no power-off (a game's memory mode): the app keeps Replay on */
#define DIR_SD         "sdmc:/3ds/recorder"
#define CONFIG_SD      DIR_SD "/config.ini"
#define LOG_SD         DIR_SD "/recorder.log"
#define LOG_FS         DIR_FS "/recorder.log"
#define LOG_OLD_FS     DIR_FS "/recorder.old.log"   /* the log moves here past LOG_MAX at start-up */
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
#define AUDIO_QUEUE     512u          /* frames between the audio thread and the converter (~2.5 s; raw mode ~0.3 s) */
#define AUDIO_QUEUE_LITE 256u
#define AUDIO_POLL_US   1000u         /* a region holds a frame ~9.8 ms; two equal reads needed */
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
    s8 o3dsCore;        /* o3ds_core=0 or 1 (a test, not in the app): the Old 3DS converter always on that core; -1 auto */
    s32 axiQos;         /* axi_qos=<hex> (a test, not in the app): GSPGPU SetAxiConfigQoSMode at a recording's start; -1 none */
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
    bool abTest;     /* ab_test=on: each recording takes the next AB_* variant (not in the app) */
    bool replay;     /* replay=on: the replay buffer runs whenever nothing else is recorded */
    u32 saveKey;     /* replay_hotkey: KEY_* mask that saves the buffer's last 30 s as a clip */
    bool autostart;  /* autostart=on: the recorder starts with the console (launch on startup, AutoApply) */
    bool inputs;     /* inputs=on (the default): the buttons pressed go into the recording (R3DI, InputPoll) */
    u32 replaySec;   /* replay_sec: a clip's length, 15 / 30 / 60 / 120 / 300 (ReplayBytes) */
    bool mainBottom; /* main_screen=bottom: with both screens, the bottom one keeps its frames first (PollScreens) */
    bool shots;      /* screenshots=on (the default, 2.1): shotKey takes a screenshot (Shot*) */
    u32 shotKey;     /* screenshot_hotkey: KEY_* mask */
    bool shotTop, shotBottom;   /* screenshot_screens: both (the default), top or bottom */
    bool recFromReplay;   /* rec_from_replay=on (2.1, off by default): the record hotkey while the replay buffer
                             runs keeps its last replay_sec as the recording's start (RecFromReplay) */
} Config;

static Config g_cfg = { .o3dsCore = -1, .axiQos = -1, .o3dsDual = false, .launchHold = -1, .appMemFix = true, .ctrpf = true, .hotkey = KEY_R | KEY_SELECT, .fps = 30, .top = true, .bottom = true, .led = 2, .audio = true,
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


static const char *ScreensName(void)
{
    return g_cfg.top && g_cfg.bottom ? "both" : g_cfg.top ? "top" : "bottom";
}

/* ------------------------------------------------------------------ shared page */

volatile RecShared g_shared __attribute__((aligned(0x1000), used)) = {
    REC_SHARED_MAGIC, REC_SHARED_VERSION, REC_STATE_STARTING, REC_CMD_NONE,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, { 0 }, 0, { 0 }, 0, 0, 0, 0, { 0 }, REC_AUTO_OFF, 0, { 0 },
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

/* ------------------------------------------------------------------ helpers */

static u64 Ticks(void) { return svcGetSystemTick(); }
static u32 TicksToUs(u64 t) { return (u32)(t / (SYSCLOCK_ARM11 / 1000000u)); }
/* Times since a recording's start: 32 bits of microseconds wrap after 71.6 minutes, and the replay
   buffer runs for hours. Records keep the low 32 bits (timeUs); everything compared is 64 bits. */
static u64 TicksToUs64(u64 t) { return t / (SYSCLOCK_ARM11 / 1000000u); }

/* The console clock (ms since 1900-01-01, local time) as a civil date and second of the day
   (Howard Hinnant's algorithm, epoch shifted). */
static void CivilTime(u64 msSince1900, u32 *y, u32 *m, u32 *d, u32 *sod)
{
    const u64 secs = msSince1900 / 1000u;
    s64 days = (s64)(secs / 86400u) - 25567;   /* -> days since 1970-01-01 */
    *sod = (u32)(secs % 86400u);
    days += 719468;
    const s64 era = (days >= 0 ? days : days - 146096) / 146097;
    const u32 doe = (u32)(days - era * 146097);
    const u32 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const u32 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const u32 mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (u32)(yoe + era * 400 + (*m <= 2));
}

static void Log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/*
 * The log. While frames are captured a line stays in memory: the main thread, which polls the
 * screens every 2 ms, used to open and write the log file itself, behind the writer's 512 KB
 * blocks on the same card (lines come right when a game loads or HOME opens: screen modes,
 * the program in front, priorities; frames went missing there uncounted). The writer's thread
 * puts the kept lines on the card every couple of seconds, between its blocks; the first line
 * after the capture stops writes them out too. Straight FS calls: any thread's stack will do.
 */
#define LOG_BUF (16u * KB)
static FS_Archive g_sd;
static volatile bool g_recording;      /* capture on */
static char g_logBuf[LOG_BUF], g_logOut[LOG_BUF], g_logLine[1536];
static volatile u32 g_logLen;
static LightLock g_logLock;
static bool g_logLockOk;
/* ptm powers the console off (0x108): nothing more goes onto the card. A kernel panic in ptm came at
   power-offs while the module wrote to the card (a line for each process ending, O3DS 2026-11-16; a
   recording being saved and its ~15 lines, field 2026-11-23 and O3DS 2026-11-23, reproduced), never
   at the hundreds of power-offs with an idle module's line or two. The lines from then on stay in
   memory and go with the process; a recording is left as it is on the card (PowerOffLeave) and
   RecoverCutOff makes it whole at the next start. */
static volatile bool g_powerOffQuiet;
/* A recording taking over from the replay buffer (RecFromReplay): its lines stay in memory as during
   a capture (each one written straight costs ~20 ms of the gap between the clip and the recording) */
static bool g_logHold;

static void LogWrite(const char *text, u32 len)
{
    Handle f = 0;
    u64 size = 0;
    u32 done = 0;
    if (!g_sd || R_FAILED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, LOG_FS), FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
        return;
    FSFILE_GetSize(f, &size);
    FSFILE_Write(f, &done, size, text, len, FS_WRITE_FLUSH);
    FSFILE_Close(f);
}

/* The lines kept in memory, onto the card. */
static void LogFlush(void)
{
    if (!g_logLockOk || !g_logLen || g_powerOffQuiet)
        return;
    /* copied out first: the main thread's next line must not wait for the card behind this lock */
    LightLock_Lock(&g_logLock);
    const u32 n = g_logLen;
    memcpy(g_logOut, g_logBuf, n);
    g_logLen = 0;
    LightLock_Unlock(&g_logLock);
    if (n)
        LogWrite(g_logOut, n);
}

static void Log(const char *fmt, ...)
{
    static u32 lines;
    if (++lines > 4000)   /* a runaway loop must not fill the SD */
        return;
    if (g_logLockOk)
        LightLock_Lock(&g_logLock);
    const u64 ms = osGetTime();
    u32 y, m, d, sod;
    CivilTime(ms, &y, &m, &d, &sod);
    int n;
    if (y < 2000 || y > 2200)   /* a start with the console: a line before the system's clock is there */
        n = snprintf(g_logLine, sizeof(g_logLine), "[%lu ms after the kernel] ", (u32)(svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000u)));
    else
        n = snprintf(g_logLine, sizeof(g_logLine), "[%04lu-%02lu-%02lu %02lu:%02lu:%02lu.%03lu] ", y, m, d, sod / 3600,
                     sod / 60 % 60, sod % 60, (u32)(ms % 1000u));
    const int room = (int)sizeof(g_logLine) - n - 1;   /* the line's end keeps a byte */
    va_list ap;
    va_start(ap, fmt);
    int t = vsnprintf(g_logLine + n, (size_t)room, fmt, ap);
    va_end(ap);
    n += t < 0 ? 0 : t >= room ? room - 1 : t;
    g_logLine[n++] = '\n';
    if (g_powerOffQuiet)
    {
        if (g_logLen + (u32)n <= LOG_BUF)
        {
            memcpy(g_logBuf + g_logLen, g_logLine, (size_t)n);
            g_logLen += (u32)n;
        }
    }
    else if ((g_recording || g_logHold) && g_logLockOk && g_logLen + (u32)n <= LOG_BUF)
    {
        memcpy(g_logBuf + g_logLen, g_logLine, (size_t)n);
        g_logLen += (u32)n;
    }
    else
    {
        if (g_logLen)
            LogWrite(g_logBuf, g_logLen);
        g_logLen = 0;
        LogWrite(g_logLine, (u32)n);
    }
    if (g_logLockOk)
        LightLock_Unlock(&g_logLock);
}

/* The recorder's FS session at a low priority: the ring's constant writes must not get ahead of
   the game's own SD reads (streamed music, levels). Luma3DS-Flashback measured no cost to the
   writes at its lowest priority (8, which it uses); the values before and after are logged. */
#define FS_PRIORITY 8u
static u32 g_fsPrioOld = 0xFFFFFFFFu, g_fsPrioNew = 0xFFFFFFFFu;

static void InitFs(void)
{
    FSUSER_GetPriority(&g_fsPrioOld);
    if (R_SUCCEEDED(FSUSER_SetPriority(FS_PRIORITY)))
        FSUSER_GetPriority(&g_fsPrioNew);
    if (R_FAILED(FSUSER_OpenArchive(&g_sd, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""))))
        g_sd = 0;
    if (!g_sd)
        return;
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, "/3ds"), 0);
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, DIR_FS), 0);
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, REC_DIR_FS), 0);
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, DIR_FS "/screenshots"), 0);
    /* a log that only grows would fill the card over months: the previous part is kept once */
    Handle f = 0;
    u64 size = 0;
    if (R_SUCCEEDED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, LOG_FS), FS_OPEN_READ, 0))) {
        FSFILE_GetSize(f, &size);
        FSFILE_Close(f);
    }
    if (size > LOG_MAX) {
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, LOG_OLD_FS));
        FSUSER_RenameFile(g_sd, fsMakePath(PATH_ASCII, LOG_FS), g_sd, fsMakePath(PATH_ASCII, LOG_OLD_FS));
    }
}

static u32 SdFreeMb(void)
{
    FS_ArchiveResource r;
    if (R_FAILED(FSUSER_GetArchiveResource(&r, SYSTEM_MEDIATYPE_SD)))
        return 0xFFFFFFFFu;
    return (u32)((u64)r.freeClusters * r.clusterSize / MB);
}

/* ------------------------------------------------------------------ LED */

/*
 * The MCU's services take one session each, and a client that finds it taken gets an error: the
 * module used to keep mcu::HWC open all the time (and took it over when it was busy), and a HOME
 * Menu patch that shows the battery percent, which opens mcu::HWC for each reading, showed
 * "Error" while the recorder ran (issue #10). Now the LED goes through ptm:sysm SetInfoLEDPattern
 * (0x0801, 24 sessions shared by all ptm services), the way the system's news module sets it: ptm
 * hands the same 100 bytes to mcu::RTC, the MCU writes them to the same register (I2C 0x2D) as
 * mcu::HWC's command did. mcu::HWC is opened only for a moment: for the battery in the log, and for
 * the LED if ptm refused.
 */
static bool g_ledPtm;            /* ptm:sysm is open and took the LED */
static u32  g_mcuBusy;           /* mcu::HWC was taken by someone else when the module wanted it */

/* retry: wait up to 6 ms for a client that holds it now (never while recording: the main loop
   captures the screens) */
static Result McuOpen(Handle *h, bool retry)
{
    Result rc = srvGetServiceHandle(h, "mcu::HWC");   /* the blocking policy: a taken port fails at once */
    for (u32 i = 0; R_FAILED(rc) && retry && i < 3; i++)   /* the other one closes in a moment */
    {
        svcSleepThread(2 * 1000 * 1000);
        rc = srvGetServiceHandle(h, "mcu::HWC");
    }
    if (R_FAILED(rc))
        g_mcuBusy++;
    return rc;
}

/* One command on an open session: cmd holds the header and its normal words, gets the first 4 words back. */
static Result McuIpc(Handle h, u32 *cmd)
{
    u32 *ipc = getThreadCommandBuffer();
    memcpy(ipc, cmd, (1u + ((cmd[0] >> 6) & 0x3Fu)) * sizeof(u32));
    Result rc = svcSendSyncRequest(h);
    if (R_SUCCEEDED(rc))
        rc = (Result)ipc[1];
    memcpy(cmd, ipc, 4 * sizeof(u32));
    return rc;
}

static void InitLed(void)
{
    g_ledPtm = R_SUCCEEDED(ptmSysmInit());
}

/* When the module last wrote the LED (LedKeep). */
static u64 g_ledWrittenTick;

static bool g_powerOffNow;   /* (defined again below) ptm is powering the console off */
static bool g_shutdownSeen;  /* (defined again below) the system ends the recorder */
static u32  g_ledPtmFails;   /* ptm:sysm refused this many LED writes running */

static void LedWrite(const InfoLedPattern *p)
{
    u32 cmd[26];
    if (g_powerOffNow)   /* ptm is busy powering off, and the power-off clears the LED itself */
        return;
    /* once the system ends the recorder, ptm may be the one taking the console down: the last LED
       writes go to the MCU directly, as before 1.5 (they are few: the saved signal, LED off) */
    if (g_ledPtm && !g_shutdownSeen)
    {
        u32 *ipc = getThreadCommandBuffer();
        ipc[0] = IPC_MakeHeader(0x801, 25, 0);   /* PTMSYSM:SetInfoLEDPattern */
        memcpy(&ipc[1], p, sizeof(*p));
        Result rc = svcSendSyncRequest(*ptmSysmGetSessionHandle());
        if (R_SUCCEEDED(rc))
            rc = (Result)ipc[1];
        if (R_SUCCEEDED(rc))
        {
            g_ledPtmFails = 0;
            return;
        }
        /* this write through the MCU; ptm again next time, unless it keeps refusing */
        if (++g_ledPtmFails >= 3)
        {
            Log("LED: ptm:sysm SetInfoLEDPattern failed 3 times (%08lX), mcu::HWC from now on", rc);
            g_ledPtm = false;
        }
    }
    Handle h;
    if (R_FAILED(McuOpen(&h, !g_recording)))
        return;
    cmd[0] = IPC_MakeHeader(0xA, 25, 0);   /* MCUHWC:SetInfoLedPattern */
    memcpy(&cmd[1], p, sizeof(*p));
    McuIpc(h, cmd);
    svcCloseHandle(h);
}

static void LedPattern(const u8 *r, const u8 *g, const u8 *b, u8 delay, u8 smoothing, u8 loopDelay)
{
    InfoLedPattern p;
    memset(&p, 0, sizeof(p));
    p.delay = delay;
    p.smoothing = smoothing;
    p.loopDelay = loopDelay;
    memcpy(p.redPattern, r, 32);
    memcpy(p.greenPattern, g, 32);
    memcpy(p.bluePattern, b, 32);
    LedWrite(&p);
    g_ledWrittenTick = svcGetSystemTick();
}


/* The battery, for the log: recordings and the replay buffer say what they started and ended
   with, and a line every ten minutes says it whatever the recorder does, so a play session with
   the buffer on can be put next to one with it off. Percent and voltage from the MCU (the
   voltage register counts 20 mV steps and moves sooner than the percent); the charger from ptm:u
   (a session on the charger says nothing about the drain). */
static bool g_ptmu;
typedef struct { u8 pct; u32 mv; bool charger; } Battery;

static Battery BatteryNow(void)
{
    Battery b = { 0, 0, false };
    u32 cmd[4];
    Handle h;
    if (R_SUCCEEDED(McuOpen(&h, !g_recording)))   /* one session for both, for a moment */
    {
        cmd[0] = IPC_MakeHeader(0x5, 0, 0);   /* MCUHWC:GetBatteryLevel */
        if (R_SUCCEEDED(McuIpc(h, cmd)))
            b.pct = (u8)cmd[2];
        cmd[0] = IPC_MakeHeader(0x4, 0, 0);   /* MCUHWC:GetBatteryVoltage */
        if (R_SUCCEEDED(McuIpc(h, cmd)))
            b.mv = (u8)cmd[2] * 20u;
        svcCloseHandle(h);
    }
    if (g_ptmu)
        PTMU_GetAdapterState(&b.charger);
    return b;
}
static Battery g_batStart;   /* when this recording (or the buffer) started */

/*
 * MCU pattern behaviour measured on O3DS (app LED test, 2026-11-03):
 *   - one-shot patterns (loop delay 0xFF) play far too fast to see, whatever
 *     the delay, so they are not used;
 *   - smoothing 0x20 with 1/16 s steps flattens a breathing pattern into a
 *     steady light; delay 8 + smoothing 0x40 gives the wanted slow breath.
 * So: breathing = looping pattern; every short signal = a steady looping
 * colour that the module itself switches after the step time (LedTick).
 */

static void LedSolid(u8 rr, u8 gg, u8 bb)
{
    u8 r[32], g[32], b[32];
    memset(r, rr, 32);
    memset(g, gg, 32);
    memset(b, bb, 32);
    LedPattern(r, g, b, 0x10, 0, 0);
}

static void LedOff(void) { LedSolid(0, 0, 0); }

typedef struct { u8 r, g, b; u16 ms; } LedStep;

static LedStep g_ledSeq[8];
static u32     g_ledSeqLen, g_ledSeqPos;
static u64     g_ledStepEnd;   /* osGetTime() ms */

static void LedStepStart(void)
{
    const LedStep *st = &g_ledSeq[g_ledSeqPos];
    LedSolid(st->r, st->g, st->b);
    g_ledStepEnd = osGetTime() + st->ms;
}

/* Plays a short sequence of steady colours, then turns the LED off. */
static void LedSequence(const LedStep *steps, u32 n)
{
    if (n > 8)
        n = 8;
    memcpy(g_ledSeq, steps, n * sizeof(*steps));
    g_ledSeqLen = n;
    g_ledSeqPos = 0;
    LedStepStart();
}

static bool g_ledReplay;   /* the replay buffer runs: what the LED goes back to after a signal */
static u64 g_ledPreviewEnd;   /* osGetTime() ms: a preview from the app (LED Studio) ends then */
static void LedReplay(void);
static void LedRecording(void);

/* Called from the main loop (every 2-50 ms). */
static void LedTick(void)
{
    if (g_ledPreviewEnd && osGetTime() >= g_ledPreviewEnd) {
        g_ledPreviewEnd = 0;
        if (g_ledReplay)
            LedReplay();
        else
            LedOff();
    }
    if (!g_ledSeqLen || osGetTime() < g_ledStepEnd)
        return;
    if (++g_ledSeqPos < g_ledSeqLen)
    {
        LedStepStart();
        return;
    }
    g_ledSeqLen = 0;
    if (g_ledReplay)
        LedReplay();
    else if (g_recording && !g_ledPreviewEnd)   /* a screenshot's signal during a recording (2.1): its light again */
        LedRecording();
    else
        LedOff();
}

/* When the lasting light is written again (LedKeep): after its whole pattern (16 s at the normal
   breath, ledcfg.h), so a new write starts where the old one would have begun again. */
static u64 g_ledKeepTicks = 16ull * SYSCLOCK_ARM11;

/* A lasting light (the recording, the replay buffer) as LED Studio set it (1.7: the red breath,
   the faint blue). */
static void LedLasting(const LedEvent *e)
{
    u8 r[32], g[32], b[32], delay, smoothing;
    ledcfg_lasting_pattern(e, r, g, b, &delay, &smoothing);
    LedPattern(r, g, b, delay, smoothing, 0);
    /* a breath again after its whole cycle; a steady light every 16 s, as 1.7 */
    g_ledKeepTicks = (u64)(smoothing ? ledcfg_cycle_ms(delay) : 16000u) * SYSCLOCK_ARM11 / 1000;
}

/* Recording: by default slow red breathing like a camera's REC light (LED test variant 7). */
static void LedRecording(void)
{
    g_ledSeqLen = 0;   /* cancels a running signal */
    g_ledReplay = false;
    g_ledPreviewEnd = 0;
    LedLasting(&g_cfg.ledEv[LED_EV_REC]);
}

/* Replay buffer running: by default a faint steady blue (the recording's red breath means a file is
   being made). */
static void LedReplay(void)
{
    g_ledReplay = true;
    if (g_ledSeqLen)
        return;   /* a signal is playing (clip saved): LedTick sets it after that */
    LedLasting(&g_cfg.ledEv[LED_EV_REPLAY]);
}

/* The notification LED is the system's too: a StreetPass / SpotPass notification puts its own
   colour there and later turns it off, and the recording's red was gone while the recording went
   on (issue #3; a news notification made on purpose, O3DS 2026-11-16: the recording ran on for 89 s).
   The MCU's LED register does not read back, so the module cannot see that: while it records, it
   writes its own light again every 16 s. The breathing pattern takes exactly that long (32 steps
   of 8/16 s), so the new one starts where the old one would have begun again. */
static void LedKeep(bool replay)
{
    if (g_ledSeqLen || svcGetSystemTick() - g_ledWrittenTick < g_ledKeepTicks)
        return;   /* a signal is playing, or not time yet */
    if (replay)
        LedReplay();
    else
        LedRecording();
}

/* A short signal (ready, saved, error) as LED Studio set it; nothing when it is switched off (the
   lasting light, if any, stays). */
static void LedSignal(int ev)
{
    LedcfgStep st[6];
    const int n = ledcfg_signal(&g_cfg.ledEv[ev], st);
    if (!n)
        return;
    LedStep steps[6];
    for (int i = 0; i < n; i++)
        steps[i] = (LedStep){ st[i].r, st[i].g, st[i].b, st[i].ms };
    LedSequence(steps, (u32)n);
}
#define LED_SIGNAL(x) LedSignal(x)

/* LED Studio's Preview (the app, REC_CMD_LED_PREVIEW + event): the event on the real LED; a lasting
   light for 4 s, then back to what was lit. */
static void LedPreview(int ev)
{
    if (ledcfg_lasting(ev)) {
        g_ledSeqLen = 0;
        LedLasting(&g_cfg.ledEv[ev]);
        g_ledPreviewEnd = osGetTime() + 4000;
    } else
        LedSignal(ev);
}

/* ------------------------------------------------------------------ config file */

static u32 KeyByName(const char *n)
{
    static const struct { const char *name; u32 key; } keys[] = {
        { "A", KEY_A }, { "B", KEY_B }, { "X", KEY_X }, { "Y", KEY_Y }, { "L", KEY_L }, { "R", KEY_R },
        { "START", KEY_START }, { "SELECT", KEY_SELECT }, { "UP", KEY_DUP }, { "DOWN", KEY_DDOWN },
        { "LEFT", KEY_DLEFT }, { "RIGHT", KEY_DRIGHT }, { "ZL", KEY_ZL }, { "ZR", KEY_ZR },
    };
    for (u32 i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if (strcasecmp(n, keys[i].name) == 0)
            return keys[i].key;
    return 0;
}

/* Settings the last LoadConfig found in the file (0: an empty config.ini, as a crash of the system
   while the app wrote it left one: then launch on startup is not touched, AutoApply) */
static u32 g_cfgKeys;

static bool IsNew3ds(void);
static void LoadConfig(void)
{
    g_cfgKeys = 0;
    ledcfg_defaults(g_cfg.ledEv, (int)g_cfg.led);   /* (no file: 1.7's lights) */
    FILE *f = fopen(CONFIG_SD, "r");
    if (!f)
    {
        f = fopen(CONFIG_SD, "w");
        if (f)
        {
            fprintf(f, "; 3DS Recorder settings (read when the recorder starts)\n"
                       "; hotkey: buttons joined by +  (A B X Y L R START SELECT UP DOWN LEFT RIGHT)\n"
                       "hotkey=R+SELECT\n"
                       "; fps: 30, 20 or 15 (New 3DS: 60 and 45 too)\n"
                       "fps=30\n"
                       "; screens: both, top or bottom\n"
                       "screens=both\n"
                       "; quality: auto or lossless\n"
                       "quality=auto\n"
                       "; led: pulse, solid or off\n"
                       "led=pulse\n"
                       "; audio: on or off\n"
                       "audio=on\n");
            fclose(f);
            g_cfgKeys = 1;   /* the defaults: launch on startup off, as they say */
        }
        return;
    }
    char line[128];
    bool ledSet[LED_EV_COUNT] = {false};
    LedEvent ledRead[LED_EV_COUNT];
    g_cfg.o3dsCore = -1;   /* a test key: auto again once it is gone from the file */
    g_cfg.axiQos = -1;
    g_cfg.o3dsDual = false;
    while (fgets(line, sizeof(line), f))
    {
        char *p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == ';' || *p == '#' || !*p)
            continue;
        char *eq = strchr(p, '=');
        if (!eq)
            continue;
        g_cfgKeys++;
        /* spaces around the key and the value are allowed ("hotkey = R + SELECT"): the value was cut
           at the first one, and that hotkey became R alone */
        for (char *e = eq; e > p && (e[-1] == ' ' || e[-1] == '\t'); e--)
            e[-1] = 0;
        *eq = 0;
        char *v = eq + 1;
        while (*v == ' ' || *v == '\t')
            v++;
        v[strcspn(v, "\r\n;#")] = 0;
        for (size_t l = strlen(v); l && (v[l - 1] == ' ' || v[l - 1] == '\t'); l--)
            v[l - 1] = 0;
        if (strcasecmp(p, "hotkey") == 0 || strcasecmp(p, "replay_hotkey") == 0 || strcasecmp(p, "screenshot_hotkey") == 0)
        {
            const bool save = strcasecmp(p, "replay_hotkey") == 0, shot = strcasecmp(p, "screenshot_hotkey") == 0;
            u32 mask = 0;
            for (char *tok = strtok(v, "+ \t"); tok; tok = strtok(NULL, "+ \t"))
                mask |= KeyByName(tok);
            /* one button alone would start and stop at every press; ZL / ZR alone are fine (New 3DS:
               games hardly use them, issue #37) */
            if (__builtin_popcount(mask) < ((mask & (KEY_ZL | KEY_ZR)) ? 1 : 2))
                mask = 0;
            if (mask && shot)
                g_cfg.shotKey = mask;
            else if (mask && save)
                g_cfg.saveKey = mask;
            else if (mask)
                g_cfg.hotkey = mask;
        }
        else if (strcasecmp(p, "replay") == 0)
            g_cfg.replay = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "rec_from_replay") == 0)
            g_cfg.recFromReplay = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "screenshots") == 0)
            g_cfg.shots = strcasecmp(v, "off") != 0;
        else if (strcasecmp(p, "screenshot_screens") == 0)
        {
            g_cfg.shotTop = strcasecmp(v, "bottom") != 0;
            g_cfg.shotBottom = strcasecmp(v, "top") != 0;
        }
        else if (strcasecmp(p, "replay_sec") == 0)
        {
            const u32 r = (u32)atoi(v);
            g_cfg.replaySec = r == 15 || r == 30 || r == 60 || r == 120 || r == 300 ? r : 30;
        }
        else if (strcasecmp(p, "inputs") == 0)
            g_cfg.inputs = strcasecmp(v, "off") != 0;
        else if (strcasecmp(p, "main_screen") == 0)
            g_cfg.mainBottom = strcasecmp(v, "bottom") == 0;
        else if (strcasecmp(p, "autostart") == 0)
            g_cfg.autostart = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "fps") == 0)
        {
            const u32 fps = (u32)atoi(v);
            if (fps == 30 || fps == 20 || fps == 15 || fps == 45 || fps == 60)
                g_cfg.fps = fps;   /* 45 and 60: a New 3DS only (below) */
        }
        else if (strcasecmp(p, "bottom_fps") == 0)
        {
            const u32 b = (u32)atoi(v);
            g_cfg.bottomFps = b == 30 || b == 15 || b == 10 || b == 5 || b == 1 ? b : 0;
        }
        else if (strcasecmp(p, "screens") == 0)
        {
            g_cfg.top = strcasecmp(v, "bottom") != 0;
            g_cfg.bottom = strcasecmp(v, "top") != 0;
        }
        else if (strcasecmp(p, "led") == 0)
            g_cfg.led = strcasecmp(v, "off") == 0 ? 0 : strcasecmp(v, "solid") == 0 ? 1 : 2;
        else if (strcasecmp(p, "audio") == 0)
            g_cfg.audio = strcasecmp(v, "off") != 0;
        else if (strcasecmp(p, "huffman") == 0)
            g_cfg.huff = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "intra") == 0)
            g_cfg.intra = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "quality") == 0)
            g_cfg.lossless = strcasecmp(v, "lossless") == 0;
        else if (strcasecmp(p, "c420") == 0)
            g_cfg.c420 = strcasecmp(v, "on") == 0 ? 1 : strcasecmp(v, "off") == 0 ? 0 : -1;
        else if (strcasecmp(p, "codec_arm") == 0)
            g_cfg.codecArm = strcasecmp(v, "on") == 0 ? 1 : strcasecmp(v, "off") == 0 ? 0 : -1;
        else if (strcasecmp(p, "o3ds_core") == 0)
            g_cfg.o3dsCore = strcmp(v, "0") == 0 ? 0 : strcmp(v, "1") == 0 ? 1 : -1;
        else if (strcasecmp(p, "o3ds_dual") == 0)
            g_cfg.o3dsDual = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "axi_qos") == 0)
            g_cfg.axiQos = *v ? (s32)(strtoul(v, NULL, 16) & 0xFFFFu) : -1;
        else if (strcasecmp(p, "n3ds_test") == 0)
            g_cfg.n3dsTest = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "sd_limit_kb") == 0)
            g_cfg.sdLimitKb = (u32)atoi(v);
        else if (strcasecmp(p, "n3ds_boost") == 0)
            g_cfg.n3dsBoost = strcasecmp(v, "off") != 0;
        else if (strcasecmp(p, "appmem_fix") == 0)
            g_cfg.appMemFix = strcasecmp(v, "off") != 0;
        else if (strcasecmp(p, "ctrpf_capture") == 0)
            g_cfg.ctrpf = strcasecmp(v, "off") != 0;
        else if (strcasecmp(p, "launch_hold") == 0)
            g_cfg.launchHold = strcasecmp(v, "on") == 0 ? 1 : strcasecmp(v, "off") == 0 ? 0 : -1;
        else if (strcasecmp(p, "codec_bench") == 0)
            g_cfg.bench = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "c420h_bench") == 0)
            g_cfg.c420hBench = (u32)strtoul(v, NULL, 10);
        else if (strcasecmp(p, "ab_test") == 0)
            g_cfg.abTest = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "audio_debug") == 0)
            g_cfg.audioDebug = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "max_file_mb") == 0)   /* not in the app: a test of the 4 GB split */
        {
            const u32 mb = (u32)atoi(v);
            g_cfg.maxFileMb = mb >= 64 && mb <= REC_MAX_FILE_MB ? mb : REC_MAX_FILE_MB;
        }
        else if (ledcfg_event(p) >= 0)   /* LED Studio: led_rec=on,breathe,ff0000,5,normal */
        {
            const int ev = ledcfg_event(p);
            ledSet[ev] = ledcfg_parse(ev, v, &ledRead[ev]);
        }

    }
    fclose(f);
    /* an event without its own key (or a key that cannot be read) follows led=, as in 1.7 */
    ledcfg_defaults(g_cfg.ledEv, (int)g_cfg.led);
    for (int i = 0; i < LED_EV_COUNT; i++)
        if (ledSet[i])
            g_cfg.ledEv[i] = ledRead[i];
    ledcfg_shot_follows(g_cfg.ledEv, ledSet);
    /* An Old 3DS has neither the processor nor the card for more than 30 (a config.ini from a New 3DS) */
    if (g_cfg.fps > 30u && !IsNew3ds())
        g_cfg.fps = 30;
}

/* ------------------------------------------------------------------ big buffers */

/* Bump allocator over SYSTEM memory, freed as a whole when a recording ends. */
static u32 g_bigTop = BIG_VA;
static u32 g_keepFree = KEEP_FREE;
static bool g_lite;   /* this recording runs with the light memory profile */

/* The launcher plugin's memory (extended-memory games, Old 3DS): Rosalina takes it from the game's
   own region (sysmod WriteGameOrder: mode3 strategy), the recorder maps it here and keeps every
   recording buffer in it. SYSTEM memory then stays as the game left it: HOME Menu takes ~6 MB of
   the ~7.4 MB there, and with recording buffers in SYSTEM it crashed now and then even when they
   had all been given back before it asked (ErrDisp 0xD8C3FBF3, O3DS 2026-11-08). */
#define PLG_HDR_VA     0x0D000000u
#define PLG_MEM_VA     0x0E000000u
#define PLG_MAGIC      0x24584733u    /* Rosalina PluginHeader.magic, "3GX$" */
static u32 g_plgSize;                 /* bytes mapped at PLG_MEM_VA, 0: none */
static u32 g_plgHeapVa;               /* the plugin heap's address in the game */
static u32 g_plgTop;                  /* bump offset in it */
static bool g_inPlg;                  /* this recording's buffers live there */
static bool g_plgNoGood;              /* the replay buffer found no plugin memory in this game */

static void *BigAlloc(u32 size)
{
    size = (size + 0xFFFu) & ~0xFFFu;
    if (g_inPlg)
    {
        if (g_plgTop + size > g_plgSize)
            return NULL;
        void *p = (void *)(PLG_MEM_VA + g_plgTop);
        g_plgTop += size;
        return p;
    }
    if (osGetMemRegionFree(MEMREGION_SYSTEM) < size + g_keepFree)
        return NULL;
    u32 out = 0;
    if (R_FAILED(svcControlMemoryUnsafe(&out, g_bigTop, size, (MemOp)(MEMOP_ALLOC | MEMOP_REGION_SYSTEM),
                                        (MemPerm)(MEMPERM_READ | MEMPERM_WRITE))))
        return NULL;
    g_bigTop += size;
    return (void *)out;
}

/* A big buffer in 4 MB pieces at consecutive addresses: a New 3DS's kernel turned down single
   requests of ~14 MB and more even with that much free (Luma3DS-Flashback's notes). Leaves at
   least `margin` of SYSTEM memory free. Not for the plugin's memory. */
static void *BigAllocChunked(u32 size, u32 margin)
{
    const u32 piece = 4u * MB;
    if (g_inPlg || osGetMemRegionFree(MEMREGION_SYSTEM) < size + margin)
        return NULL;
    const u32 start = g_bigTop;
    for (u32 done = 0; done < size; done += piece)
    {
        const u32 n = size - done < piece ? size - done : piece;
        u32 out = 0;
        if (R_FAILED(svcControlMemoryUnsafe(&out, g_bigTop, (n + 0xFFFu) & ~0xFFFu,
                                            (MemOp)(MEMOP_ALLOC | MEMOP_REGION_SYSTEM),
                                            (MemPerm)(MEMPERM_READ | MEMPERM_WRITE))))
        {
            if (g_bigTop > start)
                svcControlMemoryUnsafe(&out, start, g_bigTop - start, MEMOP_FREE, (MemPerm)0);
            g_bigTop = start;
            return NULL;
        }
        g_bigTop += (n + 0xFFFu) & ~0xFFFu;
    }
    return (void *)start;
}

static u32 g_bigLow = BIG_VA;   /* below it already given back (ReleaseEncoderMemory) */

static u8 *g_shotRecBuf[2];   /* screenshots during a recording: a still screen's frame, DMA'd (kept to its end) */
static u32 g_shotRecCap[2];

static void BigFreeAll(void)
{
    g_shotRecBuf[0] = g_shotRecBuf[1] = NULL;   /* (that memory is given back here) */
    g_shotRecCap[0] = g_shotRecCap[1] = 0;
    g_plgTop = 0;   /* the plugin's memory stays mapped until the game closes */
    u32 out = 0;
    if (g_bigTop > g_bigLow)
        svcControlMemoryUnsafe(&out, g_bigLow, g_bigTop - g_bigLow, MEMOP_FREE, (MemPerm)0);
    g_bigTop = g_bigLow = BIG_VA;
}

/* ------------------------------------------------------------------ recording state */

typedef struct {
    u8 *buf;
    u32 cap;
    volatile u32 state;   /* 0 free, 1 DMA running (its handle open), 2 DMA done (handle closed), to encode */
    Handle dma;
    u8 screen, isStatic, wide;   /* wide: the top screen's 800 px mode, 800 columns DMA'd */
    u32 fmt, stride, size, timeUs;
    u64 startTick;
    u32 pa;               /* the framebuffer it was read from (a game's new frame is usually in the other one) */
    u8 packed;            /* EncodeSlot packed it to RGB565 in place (Q565): what a screenshot then reads (ShotKeep) */
    volatile u8 claimed;  /* two converters (g_dual): one of them encodes it */
} Slot;

/* Each frame's slot starts on a page (EnsureSlots: page-aligned DMA destinations), so the caps are
   counted in page-rounded frames: in plain bytes the last frame never fitted (the plugin's arenas
   held 2 top and 1 bottom frame where 3 and 2 were meant, 6 BGR8 ones were 5; found 2026-11-19). */
#define PAGE_UP(x) (((x) + 0xFFFu) & ~0xFFFu)
/* 6 frames per screen in BGR8 (3 bytes/pixel, what SM3DL and NSMB2 use): rides out converter
   stalls up to ~200 ms (v9: 0.13 s in HOME; with 768 / 480 KB only 2 BGR8 frames fitted) */
static const u32 ARENA_CAP[2] = { 6u * PAGE_UP(400u * 240u * 3u), 6u * PAGE_UP(320u * 240u * 3u) };
/* Light profile: an extended-memory game on an Old 3DS leaves ~5.3 MB of SYSTEM memory (the
   launcher plugin's 2 MB included, O3DS 2026-11-08). Two frames per screen even at 4 bytes a pixel,
   a 2 MB ring, half the audio queue: ~3.7 MB. */
static const u32 ARENA_CAP_LITE[2] = { 2u * PAGE_UP(400u * 240u * 4u), 2u * PAGE_UP(320u * 240u * 4u) };
static u32 g_arenaCap[2] = { 6u * PAGE_UP(400u * 240u * 3u), 6u * PAGE_UP(320u * 240u * 3u) };
/* In the launcher plugin's 2 MB (an extended-memory game, Old 3DS): two frames per screen at 2 bytes
   a pixel (one at 3 or 4), a 256-frame audio queue, the ring gets the last 768 KB (plgring.h). The plugin
   cannot be bigger: Pokemon Ultra Moon did not start with 5 MB taken from it (75 MB left; 78 MB
   worked; Smash ran on 75), O3DS 2026-11-08. */
static const u32 ARENA_CAP_PLG[2] = { 2u * PAGE_UP(400u * 240u * 2u), 2u * PAGE_UP(320u * 240u * 2u) };
/* With every frame C420 (no reference frames there): three top-screen frames (two in BGR8), and
   2.5 s of audio instead of 1.25: Smash's loading starved the converter for up to 3.9 s and 554 of
   5370 audio frames found the queue full (O3DS 0.12.1, 2026-11-11). */
static const u32 ARENA_CAP_PLG_C420[2] = { 3u * PAGE_UP(400u * 240u * 2u), 2u * PAGE_UP(320u * 240u * 2u) };
#define AUDIO_QUEUE_PLG_C420 512u
#define AUDIO_QUEUE_PLG 256u   /* 128 overflowed in Smash (queue full 617 of 13792, O3DS 2026-11-08) */
static u32 g_aqCap = AUDIO_QUEUE;

static Slot   g_slots[2 * MAX_SLOTS];
static u8    *g_arena[2];
static u32    g_slotCount[2], g_slotSize[2];
static u16   *g_prev[2];
static u32    g_codecFrames[2];
static volatile u32 g_codecWords[2];

static u8    *g_ring;
/* Room past the ring's end for one whole record (normal profile, New 3DS): a record that does not
   fit before the end runs on into it and that part is copied to the ring's start (RingCommit).
   Without it the rest of the ring was padding written to the SD: 1-2% of the bytes with the 8 MB
   ring, 9-14% with a 768 KB-2 MB one (O3DS recordings, 2026-11-09). 0: pad records. */
static u32    g_ringOver;
/* the plugin's ring (extended-memory games, Old 3DS): its first g_ringOver bytes are mapped a second
   time right after its end, so a record past the end is already at the start (no copy, no extra
   memory; the 768 KB ring there wasted ~9% of the bytes on pad records, Smash O3DS 2026-11-08) */
static bool   g_ringMirror;
/* Huffman stage (codec/include/huff.h): see the packer (Stage, PackStage) */
#define HUFF_MIN_BYTES 4096u
static bool   g_intraOn;                 /* Q565 frames in this recording (EncodeFrame) */
static u32    g_intraFrames[2], g_intraMiss, g_intraBusy;
static bool   g_q565ArmBad;              /* the start-up check found the ARM encoder wrong: C is used */
static u64    g_intraBytes;   /* smaller frames: the code tables cost more than they save */
static u32    g_huffFrames, g_huffKept, g_huffBusy;   /* coded / not smaller / skipped (converter behind) */
static u64    g_huffIn, g_huffOut;
/* A/B test (config ab_test=on): each new recording takes the next variant (logged), so one
   series of recordings in one place compares them */
enum { AB_DEFAULT, AB_LOSSLESS, AB_STEPS, AB_LOSSLESS_STEPS, AB_VARIANTS };
static const char *const AB_NAMES[AB_VARIANTS] = { "default", "lossless", "throttle steps", "lossless, throttle steps (as 0.11.4)" };
/*
 * C420 frames (codec.h) in this recording: a screen whose picture changes all over (3D with a moving
 * camera) is stored at a fixed half of its size, the rest stays XR32 (exact). In a Mario Kart 7
 * race XR32 kept 98% of the top screen's bytes, so 30 + 30 frames a second were 9 MB/s for a card
 * that takes 5.4 (O3DS 2026-11-09); with C420 they are ~5.2 MB/s. The choice needs no reference
 * frame: a sample of the picture (codec_sample_changed) against the last one.
 *   into C420: C420_ENTER_PCT of the sample changed in two frames running (one busy frame, a scene
 *              cut, stays XR32);
 *   back to XR32: C420_CALM_FRAMES frames running under C420_LEAVE_PCT. The first XR32 frame after
 *              C420 is a keyframe (C420 frames are not exact, XR32 needs the exact last picture).
 */
#define C420_ENTER_PCT   40u
#define C420_LEAVE_PCT   25u
#define C420_CALM_FRAMES 8u
static bool   g_c420On;
static bool   g_c420Always;              /* every frame C420, no reference frames (g_prev is NULL) */
static bool   g_c420Mode[2];             /* this screen's frames go out as C420 now */
static u32    g_c420Hot[2], g_c420Calm[2];
static bool   g_sampled[2];              /* g_samples holds the last frame's sample */
static u32    g_samples[2][CODEC_SAMPLES(400u, 240u)];
static u32    g_c420Frames[2], g_c420Switches;
/* BGR8 through ARM assembly, C420 (g_c420Arm) and XR32's columns (g_colArm): set by ArmSelect (config,
   console, the same bytes as the C code) and cleared by CodecBench if a whole frame differs */
static bool   g_c420Arm, g_colArm;
static bool   g_c420ArmBad, g_colArmBad;     /* a check found it differs from C: C for good */
static u32    g_c420ArmFrames, g_colArmFrames;   /* this recording's frames through them */
static bool   g_isNew3ds;
/* encode time by codec: [0] XR32 (and Q565), [1] C420; per screen */
static u64    g_codecUs[2][2];
/* A measurement (log only): frames that came out the same as the one before (an XR32 delta of a few
   bytes) and what encoding them cost, and how often the framebuffer address had not changed since
   the screen's last frame: what skipping a frame whose buffer did not flip would save. */
static u32    g_lastLen;
static u32    g_prevPa[2], g_samePa[2], g_samePaSame[2], g_sameFrames[2], g_seenFrames[2];
static u64    g_sameUs[2];
static u32    g_codecN[2][2];
static u32    g_lastCodec;               /* the codec of the frame EncodeFrame just made */
static u64    g_waitUs[2];               /* capture start to encode start, summed: the converter's lag */
static u32    g_waitN[2];                /* frames in g_waitUs */
static u32    g_waitMaxUs[2];
static bool   g_paced;                   /* the pacer (PaceUpdate) instead of the throttle steps */
static u32    g_abNext, g_abVariant;
/* throttled bottom screen: 2 captures in every 3 (both screens; 1: 1 in 2). In Mario Kart 7 (O3DS
   2026-11-09) keeping 1 in 3 left the bottom at 7-8 fps; 1 in 2 ~10 fps; 2 in 3 ~11 fps for ~1 fps
   of the top (~22 instead of ~23.5), the one that looked best. */
static u32 g_bottomKeep = 2u;
static u32    g_writeFlags = FS_WRITE_FLUSH;
static u32    g_torn[2];   /* frames whose screen swapped again while their DMA ran (may be torn) */
static u32 g_audioReserveBytes = AUDIO_RESERVE;   /* half in the plugin's small ring (~1 s of audio) */
static volatile bool g_audioReserve;   /* audio on: video leaves AUDIO_RESERVE of ring free */
static u32    g_ringSize;
static volatile u64 g_w, g_r;
static volatile bool g_writerActive;   /* a file is open and the writer drains the ring */
static volatile bool g_writerBusy;     /* writer inside an iteration (set before it checks g_writerActive) */
static Handle g_file;
static u64    g_written, g_allocated;
static volatile Result g_writeRc;
static u64    g_recStartTick, g_recStartMs;
/* Stream offsets of recent video records (the converter writes, the main loop reads): a record
   start at or below what is on the card goes into INFO_FS, so a cut-off recording can be read
   from there on (records span the writer's blocks). */
#define BOUNDS 128u
static volatile u64 g_bound[BOUNDS];
static volatile u32 g_boundN;
static Handle g_infoFile;
/* Replay buffer: this recording goes round in a replay file (REPLAY_BYTES) and is never a file of
   its own unless a clip is saved. */
static bool   g_replay;
/* Where a clip can start: key frames of the last minute or so (stream offset, time, screen), at most
   one per screen in KEYMARK_GAP_US. Written by the ring's producer, read by the main thread once
   the producer is idle. */
typedef struct { u64 at, us; u32 timeUs; u8 screen; } KeyMark;
#define KEYMARKS        256u
/* 128 marks a screen cover the clip with room to spare: 0.5 s apart up to 50 s, then a hundredth of it
   (5 min: 3 s; a clip starts at a key frame not later than its length ago, they come every 4 s anyway) */
#define KEYMARK_GAP_US  (g_replaySecNow <= 50u ? 500000ull : (u64)g_replaySecNow * 10000ull)
/* In the replay buffer a screen gets a key frame at least this often, by time: XR32's come every
   KEYFRAME_EVERY frames, minutes apart on a screen that changes now and then, and a screen that
   does not change at all gets no frame (a clip must start at a key frame of each screen). */
#define REPLAY_KEY_US   4000000ull
static KeyMark g_keys[KEYMARKS];
static u32    g_keyN;
static u64    g_keyMarkUs[2];            /* time of the screen's last mark */
static bool   g_keyMarked[2];
static u64    g_keyUs[2], g_storedUs[2]; /* time of the screen's last key frame / last frame in the ring */
static bool   g_hasFrame[2];             /* the screen has a frame in the ring (g_storedUs is set) */
static bool   g_lastC420[2];             /* its last frame was C420: g_prev does not hold it, g_c420Keep does */
static u8    *g_c420Keep[2];             /* the last C420 frame's bytes (replay: stored again when the screen is still) */
static u8    *g_againBuf;                /* a copy of a reference frame while it is stored again (replay) */
static u8     g_lastFmt[2];              /* srcFormat of the screen's last record */
static u32    g_replayAgain;             /* key frames stored again for a still screen */
static u32    g_dropped, g_throttled, g_ringMax;

/* Lost video frames by reason (diagnostics, 2026-11-03: v7 dropped 170 frames
   in HOME with the ring nearly empty). DROP_RING .. DROP_DMA_ERROR are the ones
   counted in g_dropped; the last two were not counted before. */
enum { DROP_RING, DROP_NO_SLOT, DROP_DMA_TIMEOUT, DROP_DMA_ERROR, DROP_DMA_START, DROP_SLOTS_BUSY, DROP_DMA_LIMIT,
       DROP_KINDS };
static const char *const DROP_NAMES[DROP_KINDS] = { "ring full", "no free slot", "DMA timeout", "DMA error",
                                                    "DMA start failed", "slots busy (resize)", "DMA limit" };
#define DROP_BURSTS   24u
#define DROP_JOIN_US  500000u   /* drops of one kind and screen this close are one burst */
typedef struct { u32 startUs, endUs, count; Result rc; u8 kind, screen; } DropBurst;
static u32       g_drops[DROP_KINDS];
static DropBurst g_dropBursts[DROP_BURSTS];
static u32       g_dropBurstCount, g_dropBurstsLost;
static Result    g_dmaStartRc;
static LightLock g_dropLock;
static u32       g_encodeMaxUs[2], g_encodeSlow[2];   /* converter time per frame; slow = over one 30 fps frame */
static u64       g_encodeSumUs[2];                    /* for the average (logged) */

static void Drop(int kind, int screen, Result rc)
{
    const u32 nowUs = TicksToUs(Ticks() - g_recStartTick);
    LightLock_Lock(&g_dropLock);
    g_drops[kind]++;
    if (kind <= DROP_DMA_ERROR || kind == DROP_DMA_LIMIT)
        g_dropped++;
    DropBurst *b = NULL;
    for (u32 i = g_dropBurstCount; i-- > 0 && !b;)
        if (g_dropBursts[i].kind == kind && g_dropBursts[i].screen == screen && nowUs - g_dropBursts[i].endUs < DROP_JOIN_US)
            b = &g_dropBursts[i];
    if (!b && g_dropBurstCount < DROP_BURSTS)
    {
        b = &g_dropBursts[g_dropBurstCount++];
        b->startUs = nowUs;
        b->count = 0;
        b->kind = (u8)kind;
        b->screen = (u8)screen;
    }
    if (b)
    {
        b->endUs = nowUs;
        b->count++;
        b->rc = rc;
    }
    else
        g_dropBurstsLost++;
    LightLock_Unlock(&g_dropLock);
}
static LightEvent g_convEvent;

/* prepared file */
static Thread g_prepThread;
static volatile Handle g_prepFile;
static u64    g_prepSize;              /* size the prepared file should get */
static volatile u64 g_prepReached;     /* size it has so far */
static volatile bool g_prepStop;       /* a recording starts: stop growing it */
static u32    g_growCount, g_growMaxMs;
static u64    g_writeTicks;            /* time inside block writes (the card's real speed, logged) */
static u32    g_writeMaxMs;
static u32    g_writeMaxGrow;          /* GROW_*: a file being made grew during the slowest block (0: none) */
static u32    g_writeGrowBlocks, g_writeGrowMs;   /* blocks written while one grew, and their time */
static volatile bool g_prepDone;

/* application owning FCRAM framebuffers: pid only, never a handle */
static u32 g_appPid, g_appBase, g_ownPid;
static u64 g_lastAppTid;   /* the last application SeeApplication saw (for the limit left after it) */
static Handle g_appResLimit;   /* the applications' resource limit (pm's), for AppMemFix; never a process */

/* ------------------------------------------------------------------ prepared file */

/* Files made in advance grow in steps (FSFILE_SetSize), and the card serves nothing else during a
   step. Measured, to see what a step costs the writer when the replay buffer or a recording runs
   meanwhile (a 1.4 s block and a ring filled to 7.6 of 8 MB right after a clip was saved, Mario
   Kart 7, O3DS 2026-11-15; the cause was not known). */
enum { GROW_NEXT = 1, GROW_REPLAY = 2 };
static const char *const GROW_NAMES[3] = { "no file being made", "the next recording's file", "a replay file" };
static volatile u32 g_growing;         /* GROW_*: a step runs now */
static volatile u32 g_growLast;        /* GROW_*: the last step's file */
static volatile u32 g_growSteps;       /* steps finished so far */
typedef struct {
    u32 steps, ms, maxMs;              /* all steps */
    u32 busySteps, busyMs, busyMaxMs;  /* those with the buffer or a recording running */
    u32 waits;                         /* times a step waited for the ring to empty */
} GrowStat;

static Result GrowStep(Handle h, u64 size, u32 kind, GrowStat *st)
{
    const bool busy = g_recording;
    const u64 t0 = Ticks();
    g_growing = kind;
    const Result rc = FSFILE_SetSize(h, size);
    g_growLast = kind;
    g_growSteps++;
    g_growing = 0;
    const u32 ms = TicksToUs(Ticks() - t0) / 1000u;
    st->steps++;
    st->ms += ms;
    if (ms > st->maxMs)
        st->maxMs = ms;
    if (busy || g_recording)
    {
        st->busySteps++;
        st->busyMs += ms;
        if (ms > st->busyMaxMs)
            st->busyMaxMs = ms;
    }
    return rc;
}

/* After a recording or the buffer stops: what the files being made cost its writer. */
static void LogWriteGrow(void)
{
    Log("card and files being made: %lu blocks (%lu ms) written while one grew; the slowest block (%lu ms): %s",
        g_writeGrowBlocks, g_writeGrowMs, g_writeMaxMs, GROW_NAMES[g_writeMaxGrow < 3u ? g_writeMaxGrow : 0u]);
}

static void LogGrow(const char *what, u64 size, u32 stepMb, const GrowStat *st, u64 startTick)
{
    Log("%s: %llu MB in %lu steps of %lu MB, %lu ms in them (slowest %lu ms), %lu ms from start to end; "
        "%lu steps with the buffer or a recording running (%lu ms, slowest %lu ms), waited for the ring %lu times",
        what, size / MB, st->steps, stepMb, st->ms, st->maxMs, TicksToUs(Ticks() - startTick) / 1000u,
        st->busySteps, st->busyMs, st->busyMaxMs, st->waits);
}

/* Card work that can wait (the next recording's file) waits until this tick: a program being
   loaded from the card (a heavy game, or one the launcher reboots into) is not slowed down by it.
   Growing the 1 GB file at such a start took 12-17 s of the card, steps of up to 4 s (O3DS,
   2026-11-28). Set at the module's start and when a program starts. */
#define CARD_QUIET_US (45ull * 1000 * 1000)
static volatile u64 g_quietUntil;
static bool g_prepWanted;              /* PrepareNext asked; begun once the card is quiet */

static void CardQuietFor(u64 us)
{
    const u64 until = Ticks() + us * (SYSCLOCK_ARM11 / 1000000u);
    if (until > g_quietUntil)
        g_quietUntil = until;
}

static void PrepMain(void *arg)
{
    (void)arg;
    const FS_Path p = fsMakePath(PATH_ASCII, NEXT_FS);
    FSUSER_DeleteFile(g_sd, p);
    Handle h = 0;
    g_prepReached = 0;
    if (R_SUCCEEDED(FSUSER_OpenFile(&h, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
    {
        GrowStat st = { 0 };
        const u64 t0 = Ticks();
        /* in 64 MB steps: a recording that starts meanwhile waits for one step only */
        while (g_prepReached < g_prepSize && !g_prepStop)
        {
            while (Ticks() < g_quietUntil && !g_prepStop)   /* a program began loading: later */
                svcSleepThread(250ll * 1000 * 1000);
            if (g_prepStop)
                break;
            const u64 next = g_prepReached + 64ull * MB < g_prepSize ? g_prepReached + 64ull * MB : g_prepSize;
            if (R_FAILED(GrowStep(h, next, GROW_NEXT, &st)))
                break;
            g_prepReached = next;
        }
        LogGrow("next recording's file made", g_prepReached, 64u, &st, t0);
        if (g_prepReached < FIRST_ALLOC / 2)
        {
            FSFILE_Close(h);
            FSUSER_DeleteFile(g_sd, p);
            h = 0;
        }
    }
    g_prepFile = h;
    g_prepDone = true;
}

static bool g_shutdownSeen;        /* the system is powering off / rebooting */
/* The lid is closed (the console sleeps): the card is left alone. Growing the next recording's file
   while the console went to sleep left it with a black screen on opening the lid (the green LED
   on, no wake), O3DS 2026-11-16; the same steps done before the sleep woke fine the day before. */
static bool g_lidShut;

/* ------------------------------------------------------------------ replay buffer's files */

#define REPLAY_FILE_BYTES (REPLAY_DATA_OFF + ReplayBytesFor(g_cfg.replaySec))
static const char *const REPLAY_FS[2] = { REC_DIR_FS "/.replay0.tmp", REC_DIR_FS "/.replay1.tmp" };
static volatile bool g_rpReady[2];     /* the file is there at its full size */
/* The replay buffer's file the recording took: the buffer's files are not made again while that
   game runs (made at once, 1 GB + 2 x 256 MB right after a light recording, Ultra Moon restarted,
   O3DS 2026-11-30); "an application has ended" clears it. */
static bool        g_rpHold;
static u32    g_rpCur;                 /* the one the buffer uses (next) */
static Thread g_rpThread;
static volatile bool g_rpStop, g_rpDone;
static volatile bool g_rpNoSpace;      /* the card has no room for them */
static u64    g_rpRetryTick;

static u32 RingFill(void);

static bool ReplayFileWhole(u32 i)
{
    Handle h = 0;
    u64 size = 0;
    if (R_FAILED(FSUSER_OpenFile(&h, g_sd, fsMakePath(PATH_ASCII, REPLAY_FS[i]), FS_OPEN_READ, 0)))
        return false;
    FSFILE_GetSize(h, &size);
    FSFILE_Close(h);
    return size == REPLAY_FILE_BYTES;
}

/* Megabytes the replay files still need on the card (0: both are there, or the buffer is off). */
static u32 ReplayMissingMb(void)
{
    u32 mb = 0;
    for (u32 i = 0; i < 2 && g_cfg.replay; i++)
        if (!g_rpReady[i])
            mb += (u32)(REPLAY_FILE_BYTES / MB) + 1u;
    return mb;
}

/* Makes the missing replay files, lowest priority. One may be made while the buffer records into
   the other (after a clip took a file away): in small steps, and only while the ring in memory is
   nearly empty, as each step keeps the card busy. */
static void ReplayPrepMain(void *arg)
{
    (void)arg;
    for (u32 i = 0; i < 2 && !g_rpStop; i++)
    {
        if (g_rpReady[i])
            continue;
        if (ReplayFileWhole(i))
        {
            g_rpReady[i] = true;
            continue;
        }
        const FS_Path p = fsMakePath(PATH_ASCII, REPLAY_FS[i]);
        FSUSER_DeleteFile(g_sd, p);
        if (SdFreeMb() < (u32)(REPLAY_FILE_BYTES / MB) + 2 * MIN_SD_FREE_MB)
        {
            g_rpNoSpace = true;
            break;
        }
        Handle h = 0;
        if (R_FAILED(FSUSER_OpenFile(&h, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
            break;
        u64 size = 0;
        GrowStat st = { 0 };
        const u64 t0 = Ticks();
        bool waiting = false;
        while (size < REPLAY_FILE_BYTES && !g_rpStop)
        {
            if (g_recording && ((g_ringSize && RingFill() > g_ringSize / 4u) ||
                                (g_lite && (!g_replay || g_rpReady[0] || g_rpReady[1]))))   /* (ReplayPrepare) */
            {
                if (!waiting)
                    st.waits++;
                waiting = true;
                svcSleepThread(50 * 1000 * 1000);
                continue;
            }
            waiting = false;
            const u64 next = size + REPLAY_STEP < REPLAY_FILE_BYTES ? size + REPLAY_STEP : REPLAY_FILE_BYTES;
            if (R_FAILED(GrowStep(h, next, GROW_REPLAY, &st)))
            {
                g_rpNoSpace = true;
                break;
            }
            size = next;
            svcSleepThread(20 * 1000 * 1000);
        }
        FSFILE_Close(h);
        LogGrow(i ? "replay file 1 made" : "replay file 0 made", size, (u32)(REPLAY_STEP / MB), &st, t0);
        if (size == REPLAY_FILE_BYTES)
            g_rpReady[i] = true;
        else
            FSUSER_DeleteFile(g_sd, p);
    }
    g_rpDone = true;
}

/* Main loop: starts the thread above when a file is missing; reaps it when it is done. */
static void ReplayPrepare(void)
{
    if (g_rpThread)
    {
        if (!g_rpDone)
            return;
        threadJoin(g_rpThread, U64_MAX);
        threadFree(g_rpThread);
        g_rpThread = NULL;
    }
    if (!g_cfg.replay || !g_sd || g_shutdownSeen || g_lidShut || (g_rpReady[0] && g_rpReady[1]) || g_rpHold)
        return;
    /* a recording runs and the buffer has a file for when it ends: the other one after it. Made
       next to a recording, a file's steps held the card for up to 2 s and cost it frames (Pokémon
       Ultra Moon, "waited for the ring 6 times", O3DS 2026-11-17). */
    if (g_recording && !g_replay && (g_rpReady[0] || g_rpReady[1]))
        return;
    /* the light profile's buffer (ring 768 KB) cannot wait out the card either: a file made under
       it after a clip dropped 112 frames in 11 s (O3DS, 2026-11-30). It has the other file; the
       missing one is made once the game's capture stops. A light recording (not the buffer) makes
       none: one from the buffer may have taken the buffer's last file (TakeReplayFile). */
    if (g_recording && g_lite && (!g_replay || g_rpReady[0] || g_rpReady[1]))
        return;
    if (g_rpNoSpace && Ticks() - g_rpRetryTick < 30ull * SYSCLOCK_ARM11)
        return;   /* a full card: looked at again now and then (recordings get deleted) */
    g_rpRetryTick = Ticks();
    g_rpNoSpace = false;
    g_rpDone = false;
    g_rpStop = false;
    g_rpThread = threadCreate(ReplayPrepMain, NULL, 8 * KB, 0x3F, 1, false);
}

/* The buffer was turned off (or the recorder is removed): its files go, the card gets 512 MB back. */
static void ReplayRemoveFiles(void)
{
    if (g_rpThread)
    {
        g_rpStop = true;
        threadJoin(g_rpThread, U64_MAX);
        threadFree(g_rpThread);
        g_rpThread = NULL;
    }
    for (u32 i = 0; i < 2; i++)
    {
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, REPLAY_FS[i]));
        g_rpReady[i] = false;
    }
    g_rpNoSpace = false;
}

/* Asks for the next recording's file; it is begun when the card is quiet (PrepareNextTick). */
static void PrepareNext(void)
{
    g_prepWanted = true;
}

static void PrepareNextNow(void)
{
    if (g_prepThread || g_prepFile || !g_sd || g_shutdownSeen || g_lidShut)
        return;
    const u32 freeMb = SdFreeMb();
    const u32 keep = 4 * MIN_SD_FREE_MB + ReplayMissingMb();   /* and room for the replay buffer's files */
    if (freeMb < (u32)(FIRST_ALLOC / MB) + keep)
        return;   /* nearly full card: do not reserve space in advance */
    u64 size = ((u64)(freeMb - keep) * MB) & ~(32ull * MB - 1);   /* leave 256 MB free */
    g_prepSize = size < PREP_ALLOC ? size : PREP_ALLOC;
    g_prepDone = false;
    g_prepStop = false;
    g_prepThread = threadCreate(PrepMain, NULL, 8 * KB, 0x3F, 1, false);
}

static Handle TakePrepared(void);

/* From the main loop: the file asked for, once no program has started for a while. */
static void PrepareNextTick(void)
{
    if (!g_prepWanted || Ticks() < g_quietUntil)
        return;
    /* the light profile's ring (768 KB) cannot wait out the card: 1 GB grown under the replay
       buffer dropped 201 frames of 868 (Ultra Moon, O3DS, 2026-11-29). Its recordings do not use
       the file anyway; it is made once the game's capture stops. */
    if ((g_recording && g_lite) || g_rpHold)   /* (g_rpHold: TakeReplayFile) */
        return;
    /* a recording's file is NEXT_FS itself (one started before this file was begun makes its own):
       made over it, the recording lost its name (rename rc C92044FA, O3DS 2026-12-01). It is made
       once the recording stops. */
    if (g_recording && !g_replay)
        return;
    g_prepWanted = false;
    PrepareNextNow();
}

/* The lid closes: a file being made stops growing at once (its step ends, ~50-100 ms); what it
   reached is kept for the next recording. The replay files' maker stops the same way. */
static void StopFileWork(void)
{
    if (g_prepThread)
    {
        const Handle h = TakePrepared();
        g_prepFile = h;   /* the size reached (TakePrepared deletes a file too small to use) */
        Log("lid closed: the next recording's file stops growing at %llu MB", g_prepReached / MB);
    }
    if (g_rpThread)
    {
        g_rpStop = true;
        threadJoin(g_rpThread, U64_MAX);
        threadFree(g_rpThread);
        g_rpThread = NULL;
        Log("lid closed: the replay file being made stops (made again later)");
    }
}

static Handle TakePrepared(void)
{
    if (g_prepThread)
    {
        g_prepStop = true;
        threadJoin(g_prepThread, U64_MAX);
        threadFree(g_prepThread);
        g_prepThread = NULL;
    }
    const Handle h = g_prepFile;
    g_prepFile = 0;
    return h;
}

/* A recording from the replay buffer (RecFromReplay) gets its file and its cut-off info file before
   the buffer stops: the game is still captured meanwhile, so that card work is no part of the gap
   between the clip and the recording (89 ms for the info file, 0.9-2.5 s for a file made at the
   start in the light profile, O3DS 2026-11-30). */
static Handle      g_preFile, g_preInfo;
static u64         g_preSize;
static const char *g_preHow;

/* The next recording's file left on the card from before (made, then the module restarted into a
   game in the light profile, which makes none): used as it is. Deleting 1 GB took 0.9 s. */
static Handle TakeLeftFile(u64 *size)
{
    Handle h = 0;
    u64 got = 0;
    if (R_FAILED(FSUSER_OpenFile(&h, g_sd, fsMakePath(PATH_ASCII, NEXT_FS), FS_OPEN_WRITE, 0)))
        return 0;
    FSFILE_GetSize(h, &got);
    if (got < FIRST_ALLOC)
    {
        FSFILE_Close(h);   /* too small: StartRecordingAs makes one */
        return 0;
    }
    *size = got;
    return h;
}

/* The replay buffer's other file (not the one it records into), already made, becomes the
   recording's: a rename takes nothing. */
static Handle TakeReplayFile(u64 *size)
{
    const u32 i = g_rpCur ^ 1u;
    if (!g_rpReady[i])
        return 0;
    const FS_Path p = fsMakePath(PATH_ASCII, NEXT_FS);
    FSUSER_DeleteFile(g_sd, p);
    if (R_FAILED(FSUSER_RenameFile(g_sd, fsMakePath(PATH_ASCII, REPLAY_FS[i]), g_sd, p)))
        return 0;
    g_rpReady[i] = false;
    g_rpHold = true;
    Handle h = 0;
    if (R_FAILED(FSUSER_OpenFile(&h, g_sd, p, FS_OPEN_WRITE, 0)))
        return 0;
    u64 got = 0;
    FSFILE_GetSize(h, &got);
    *size = got;
    return h;
}

/* RecFromReplay, while the buffer still runs: the prepared file, else one left from before, else the
   buffer's other file; and the info file. */
static void PreTakeFiles(void)
{
    g_preSize = 0;
    g_preHow = " prepared";
    if ((g_preFile = TakePrepared()) != 0)
        g_preSize = g_prepReached;
    else if ((g_preFile = TakeLeftFile(&g_preSize)) != 0)
        g_preHow = ", left from before";
    else if ((g_preFile = TakeReplayFile(&g_preSize)) != 0)
        g_preHow = ", the replay buffer's";
    const FS_Path pi = fsMakePath(PATH_ASCII, INFO_FS);
    FSUSER_DeleteFile(g_sd, pi);
    if (R_FAILED(FSUSER_OpenFile(&g_preInfo, g_sd, pi, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
        g_preInfo = 0;
}

/* What the start did not take (it failed): the file stays the next recording's, the info file goes. */
static void PreTakeDrop(void)
{
    if (g_preFile && !g_prepFile)
    {
        g_prepFile = g_preFile;
        g_prepReached = g_preSize;
    }
    else if (g_preFile)
        FSFILE_Close(g_preFile);
    g_preFile = 0;
    if (g_preInfo)
    {
        FSFILE_Close(g_preInfo);
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, INFO_FS));
    }
    g_preInfo = 0;
}

/* ------------------------------------------------------------------ writer */

static void WriteInfo(void);

/* Where the stream's byte `at` goes in the file. The replay buffer's file is a ring of REPLAY_BYTES
   (a multiple of every write block, and writes start at multiples of the block: none crosses its end). */
static u64 FileOffset(u64 at)
{
    return g_replay ? REPLAY_DATA_OFF + at % REPLAY_BYTES : at;
}

static void WriterMain(void *arg)
{
    (void)arg;
    u64 lastInfo = 0, lastLog = 0;
    for (;;)
    {
        g_writerBusy = true;
        if (!g_writerActive)
        {
            g_writerBusy = false;
            svcSleepThread(20 * 1000 * 1000);
            continue;
        }
        const u64 w = __atomic_load_n(&g_w, __ATOMIC_ACQUIRE);
        const u64 avail = w - g_r;
        if (avail < g_block)
        {
            g_writerBusy = false;
            svcSleepThread(4 * 1000 * 1000);
            continue;
        }
        if (R_SUCCEEDED(g_writeRc))
        {
            if (!g_replay && g_written + g_block > g_allocated)
            {
                const u64 t0 = osGetTime();
                g_allocated += CHUNK_ALLOC;
                FSFILE_SetSize(g_file, g_allocated);
                const u32 ms = (u32)(osGetTime() - t0);
                g_growCount++;
                if (ms > g_growMaxMs)
                    g_growMaxMs = ms;
            }
            u32 done = 0;
            const u32 grow0 = g_growing, growSteps0 = g_growSteps;
            const u64 w0 = Ticks();
            g_writeRc = FSFILE_Write(g_file, &done, FileOffset(g_written), g_ring + (g_r % g_ringSize), g_block, g_writeFlags);
            g_written += done;
            if (g_cfg.sdLimitKb)
            {
                /* test: a slow card (the block takes at least as long as at sdLimitKb KB/s) */
                const u32 wantUs = (u32)((u64)g_block * 1000000u / ((u64)g_cfg.sdLimitKb * KB));
                const u32 tookUs = TicksToUs(Ticks() - w0);
                if (tookUs < wantUs)
                    svcSleepThread((s64)(wantUs - tookUs) * 1000);
            }
            const u64 now = Ticks();
            g_writeTicks += now - w0;
            const u32 wms = TicksToUs(now - w0) / 1000u;
            /* a file being made grew while this block waited for the card */
            const u32 grow = grow0 ? grow0 : g_growing ? g_growing : g_growSteps != growSteps0 ? g_growLast : 0u;
            if (grow)
            {
                g_writeGrowBlocks++;
                g_writeGrowMs += wms;
            }
            if (wms > g_writeMaxMs)
            {
                g_writeMaxMs = wms;
                g_writeMaxGrow = grow;
            }
            if (g_logLen && now - lastLog > 2ull * SYSCLOCK_ARM11) {   /* lines kept while capturing (Log) */
                lastLog = now;
                LogFlush();
            }
            if (now - lastInfo > (u64)INFO_EVERY_US * (SYSCLOCK_ARM11 / 1000000u)) {
                lastInfo = now;
                WriteInfo();
            }
        }
        __atomic_store_n(&g_r, g_r + g_block, __ATOMIC_RELEASE);
        g_writerBusy = false;
    }
}

/* Final partial block, from the main thread once capture and converter are idle. */
static void WriterFlushTail(void)
{
    /* in pieces that end where the ring in memory does (and the replay file's ring): after a card
       that stood still for long the tail can be more than a block, and one write of it read past
       the ring's end */
    while (g_w != g_r && R_SUCCEEDED(g_writeRc))
    {
        const u32 pos = (u32)(g_r % g_ringSize);
        u64 n = g_w - g_r;
        if (n > g_ringSize - pos)
            n = g_ringSize - pos;
        if (g_replay && n > REPLAY_BYTES - g_written % REPLAY_BYTES)
            n = REPLAY_BYTES - g_written % REPLAY_BYTES;
        u32 done = 0;
        g_writeRc = FSFILE_Write(g_file, &done, FileOffset(g_written), g_ring + pos, (u32)n, FS_WRITE_FLUSH);
        g_written += done;
        if (done != n && R_SUCCEEDED(g_writeRc))
            g_writeRc = (Result)0xE0000006;   /* a short write: the card is full */
        g_r += n;
    }
    g_r = g_w;
}

/* ------------------------------------------------------------------ converter */

static u32 RingFill(void) { return (u32)(g_w - g_r); }

static void RingCommit(u32 advance);

/*
 * Two stages since 0.10.1 (with the Huffman stage on): the converter (Old 3DS: on the game's core,
 * in the time the game leaves idle) packs a frame to XR32 into a staging buffer; the packer, on the
 * system core, Huffman-codes it into the ring and is the ring's only producer (audio included).
 * With both on the game's core, Huffman was left out of 2 frames in 3 in Mario Kart 7 (~35 ms a
 * frame there, O3DS 2026-11-09); the system core has time to spare too (Flashback's notes: about a
 * third of it in Mario Kart 7). Without the Huffman stage the converter writes the ring itself.
 */
typedef struct {
    u8 *buf;               /* XR32 stream */
    R3dRecHeader h;        /* as it goes into the ring (magic R3DY, len = XR32 bytes) */
    u32 reserve;           /* ring bytes held for it (record + a possible pad) */
    volatile u32 ready;    /* filled: the packer may take it (two converters claim stages ahead, g_dual) */
} Stage;
#define STAGES_MAX 3u
static Stage g_stage[STAGES_MAX];
static u32 g_stageN;                     /* 0: no packer in this recording */
static volatile u32 g_stHead, g_stTail;  /* converter produces, packer consumes */
static volatile u32 g_reserved;          /* ring bytes held for staged frames */
static volatile bool g_convWaiting;      /* a frame waits for a staging buffer: Huffman gives way */
static LightEvent g_packEvent;
static u64 g_packTicks;                  /* time in the packer per frame (Huffman + copy) */

static bool g_huffOn;                    /* the packer Huffman-codes (else it only copies: g_dual) */
static bool PackerOn(void) { return g_stageN != 0; }
static bool StagesIdle(void) { return g_stHead == g_stTail; }

/* Ring bytes free for a new record: what the writer has not reached, less what staged frames hold. */
static u32 RingFree(void) { return g_ringSize - RingFill() - g_reserved; }

/* Writes the pad record that fills the ring's tail. */
static void PutPad(u32 pos, u32 padBytes)
{
    R3dRecHeader *pad = (R3dRecHeader *)(g_ring + pos);
    pad->magic = R3D_MAGIC_PAD;
    pad->len = padBytes - sizeof(R3dRecHeader);
    pad->timeUs = 0;
    pad->screen = 0xFF;
    pad->srcFormat = 0;
    pad->cols = 0;
}

/* Bookkeeping once a video record is in the ring at stream offset `at`. */
static void VideoStored(int sc, u64 at, const R3dRecHeader *h)
{
    g_bound[g_boundN % BOUNDS] = at;
    __atomic_store_n(&g_boundN, g_boundN + 1, __ATOMIC_RELEASE);
    /* the record's time in 64 bits: it is not later than now, and less than a wrap earlier */
    const u64 now = TicksToUs64(Ticks() - g_recStartTick);
    const u64 us = now - (u32)((u32)now - h->timeUs);
    g_storedUs[sc] = us;
    g_hasFrame[sc] = true;
    g_lastFmt[sc] = h->srcFormat;
    g_lastC420[sc] = h->magic == R3D_MAGIC_CFRAME;
    if (h->screen & R3D_SCREEN_KEY)
    {
        g_keyUs[sc] = us;
        if (g_replay && (!g_keyMarked[sc] || us - g_keyMarkUs[sc] >= KEYMARK_GAP_US))
        {
            const KeyMark k = { at, us, h->timeUs, (u8)sc };
            g_keys[g_keyN % KEYMARKS] = k;
            g_keyN++;
            g_keyMarkUs[sc] = us;
            g_keyMarked[sc] = true;
        }
    }
    if (sc == 0)
        g_shared.framesTop++;
    else
        g_shared.framesBot++;
}

/* One frame, coded into `dst` (room for an XR32 frame of its size): Q565 when most of the picture
   changed (3D with a moving camera: XR32 against the last frame saved almost nothing there), else
   XR32 against the last frame. A Q565 frame is a keyframe; the next keyframe comes KEYFRAME_EVERY
   frames after it. Converter thread. */
/* The top screen's 800 px mode: one recorded column from two of the framebuffer's, channels averaged
   (rounding down). fmt carries WIDE_FMT; the second column is g_wideStride bytes on. */
#define WIDE_FMT 0x80000000u
static u32 g_wideStride;

/* One column to RGB565 for XR32 (codec_xr32_encode_conv): BGR8 in ARM assembly where it may run. */
static int ColumnToRgb565(u16 *dst, const u8 *src, u32 fmt, u32 rows)
{
    if ((fmt & 7u) == FB_BGR8 && g_colArm && fb_column_bgr8_arm_fits(dst, src, rows))
    {
        fb_column_bgr8_arm(dst, src, rows);
        return 1;
    }
    return fb_column_to_rgb565(dst, src, fmt & 7u, rows);
}

static int WideColumn(u16 *dst, const u8 *src, u32 fmt, u32 rows)
{
    u16 b[256] __attribute__((aligned(4)));
    if (rows > 256 || !ColumnToRgb565(dst, src, fmt & 7u, rows) || !ColumnToRgb565(b, src + g_wideStride, fmt & 7u, rows))
        return 0;
    for (u32 r = 0; r < rows; r++)
    {
        const u32 x = dst[r], y = b[r];
        /* per channel (r 5, g 6, b 5 bits): (x & y) + ((x ^ y) >> 1) without carries between them */
        dst[r] = (u16)((x & y) + (((x ^ y) & 0xF7DEu) >> 1));
    }
    return 1;
}

/* ------------------------------------------------------------------ C420H measurement (c420h_bench) */

static bool g_hbOn;                   /* this recording measures */
static u8 *g_hbBuf[2];                 /* the C420H bytes, thrown away */
static volatile u32 g_hbBusy[2];
static u32 g_hbSeen[2], g_hbFrames[2], g_hbKept[2], g_hbMaxUs[2];
static u64 g_hbUs[2], g_hbIn[2], g_hbOut[2];

/* One C420 frame (as it went into the file) made into C420H too, timed on this converter's core. */
static void C420hBench(int sc, const u8 *c420, u32 cols, u32 len)
{
    if (!g_hbOn || !g_hbBuf[sc] || ++g_hbSeen[sc] % g_cfg.c420hBench)
        return;
    if (__atomic_exchange_n(&g_hbBusy[sc], 1u, __ATOMIC_ACQUIRE))
        return;
    const u64 t0 = Ticks();
    const u32 n = (u32)codec_c420h_encode(c420, cols, 240, g_hbBuf[sc], len);   /* not smaller: 0 */
    const u32 us = TicksToUs(Ticks() - t0);
    g_hbFrames[sc]++;
    g_hbUs[sc] += us;
    if (us > g_hbMaxUs[sc])
        g_hbMaxUs[sc] = us;
    g_hbIn[sc] += len;
    g_hbOut[sc] += n ? n : len;
    if (!n)
        g_hbKept[sc]++;
    __atomic_store_n(&g_hbBusy[sc], 0u, __ATOMIC_RELEASE);
}

/* Idle loops: a thread at the lowest priority on cores 0 and 1 counts loops of 2000 iterations
   while a recording runs, giving way after each (svcSleepThread(0)) to threads of its priority (the
   converter on the game's core is one). Loops a second, against the same with the console quiet
   (at start-up), say how much of each core was free. */
static volatile bool g_ilRun;
static volatile u32 g_ilCount[2];
static Thread g_ilThread[2];
static u64 g_ilStart;
static u32 g_ilQuiet[2];               /* loops a second at start-up, HOME Menu idle */

static void IdleLoopMain(void *arg)
{
    const u32 core = (u32)arg;
    while (g_ilRun)
    {
        for (volatile u32 i = 0; i < 2000u; i++)
            ;
        g_ilCount[core]++;
        svcSleepThread(0);
    }
}

static void IdleLoopsStart(void)
{
    g_ilRun = true;
    g_ilStart = Ticks();
    for (u32 c = 0; c < 2; c++)
    {
        g_ilCount[c] = 0;
        g_ilThread[c] = threadCreate(IdleLoopMain, (void *)c, 2 * KB, 0x3F, (s32)c, false);
    }
}

/* Stops them; loops a second on each core (0: no thread there) */
static void IdleLoopsStop(u32 perSec[2])
{
    g_ilRun = false;
    const u64 us = TicksToUs64(Ticks() - g_ilStart);
    for (u32 c = 0; c < 2; c++)
    {
        perSec[c] = 0;
        if (!g_ilThread[c])
            continue;
        threadJoin(g_ilThread[c], 2000ull * 1000 * 1000);
        threadFree(g_ilThread[c]);
        g_ilThread[c] = NULL;
        perSec[c] = us ? (u32)((u64)g_ilCount[c] * 1000000ull / us) : 0;
    }
}

static void IdleLoopsQuiet(void)
{
    IdleLoopsStart();
    svcSleepThread(500ll * 1000 * 1000);
    IdleLoopsStop(g_ilQuiet);
    Log("c420h bench: idle loops a second with the console quiet: core 0 %lu, core 1 %lu", g_ilQuiet[0], g_ilQuiet[1]);
}

static void C420hBenchStart(void)
{
    if (g_ilRun) /* a recording that ended another way left them counting */
    {
        u32 left[2];
        IdleLoopsStop(left);
    }
    g_hbOn = g_cfg.c420hBench != 0;
    for (int sc = 0; sc < 2; sc++)
    {
        g_hbSeen[sc] = g_hbFrames[sc] = g_hbKept[sc] = g_hbMaxUs[sc] = 0;
        g_hbUs[sc] = g_hbIn[sc] = g_hbOut[sc] = 0;
        g_hbBusy[sc] = 0;
        g_hbBuf[sc] = g_cfg.c420hBench && g_c420On && !g_inPlg ? BigAlloc((sc == 0 ? 400u : 320u) * 240u) : NULL;
    }
    if (g_cfg.c420hBench)
    {
        if (!g_hbBuf[0] || !g_hbBuf[1])
            Log("c420h bench: no memory for it in this recording (plugin or light memory profile, or C420 off)");
        IdleLoopsStart();
    }
}

static void C420hBenchEnd(u32 seconds)
{
    if (!g_hbOn)
        return;
    g_hbOn = false;
    u32 loops[2];
    IdleLoopsStop(loops);
    for (int sc = 0; sc < 2; sc++)
        g_hbBuf[sc] = NULL;   /* (BigFreeAll gives the memory back) */
    const u32 n = g_cfg.c420hBench ? g_cfg.c420hBench : 1u;
    /* the time C420H would take at every C420 frame of this recording, a second */
    const u64 allUs = (g_hbFrames[0] ? g_hbUs[0] * g_c420Frames[0] / g_hbFrames[0] : 0) +
                      (g_hbFrames[1] ? g_hbUs[1] * g_c420Frames[1] / g_hbFrames[1] : 0);
    Log("c420h bench (every %lu. C420 frame, thrown away): top %lu frames, %lu us each (max %lu), %llu%% of C420 (%lu kept "
        "as C420); bottom %lu frames, %lu us each (max %lu), %llu%%; at every C420 frame it would take %llu ms a second; "
        "idle loops a second: core 0 %lu, core 1 %lu (quiet: %lu, %lu) = %lu%% / %lu%% free",
        n, g_hbFrames[0], g_hbFrames[0] ? (u32)(g_hbUs[0] / g_hbFrames[0]) : 0, g_hbMaxUs[0],
        g_hbIn[0] ? g_hbOut[0] * 100u / g_hbIn[0] : 0, g_hbKept[0], g_hbFrames[1],
        g_hbFrames[1] ? (u32)(g_hbUs[1] / g_hbFrames[1]) : 0, g_hbMaxUs[1], g_hbIn[1] ? g_hbOut[1] * 100u / g_hbIn[1] : 0,
        seconds ? allUs / seconds / 1000u : 0, loops[0], loops[1], g_ilQuiet[0], g_ilQuiet[1],
        g_ilQuiet[0] ? loops[0] * 100u / g_ilQuiet[0] : 0, g_ilQuiet[1] ? loops[1] * 100u / g_ilQuiet[1] : 0);
}

static u32 EncodeFrame(int sc, const u8 *src, u32 fmt, u32 cols, u32 stride, u8 *dst, u32 cap, u32 *magic,
                       bool *key, bool busy)
{
    const u32 rows = 240, words = cols * rows;
    const bool sameSize = g_codecWords[sc] == words;
    /* busy: more frames wait, and Q565 costs more time than XR32: XR32 for this one */
    if (g_intraOn && busy && sameSize)
        g_intraBusy++;
    else if (g_intraOn && sameSize && g_codecFrames[sc] && !(fmt & WIDE_FMT) && (fmt & 7u) == FB_RGB565 &&
             codec_changed_pct(g_prev[sc], src, cols, rows, stride) > Q565_CHANGED_PCT)
    {
        const u32 len = g_q565ArmBad ? (u32)codec_q565_encode(src, cols, rows, stride, dst, cap)
                                     : (u32)codec_q565_encode_arm(src, cols, rows, stride, dst, cap);
        if (len)
        {
            /* the next XR32 frame's reference */
            if (stride == rows * 2)
                memcpy(g_prev[sc], src, words * 2);
            else
                for (u32 c = 0; c < cols; c++)
                    memcpy(g_prev[sc] + c * rows, src + c * stride, rows * 2);
            g_codecFrames[sc] = 1;
            g_intraFrames[sc]++;
            g_intraBytes += len;
            *magic = R3D_MAGIC_QFRAME;
            *key = true;
            return len;
        }
        g_intraMiss++;   /* bigger than XR32 could be: XR32 */
    }
    if (g_c420On)
    {
        const u32 f = fmt & 7u, bpp = f == FB_RGBA8 ? 4u : f == FB_BGR8 ? 3u : 2u;
        const u32 colStride = fmt & WIDE_FMT ? 2u * stride : stride;
        const bool known = sameSize && g_sampled[sc];
        const u32 pct = g_c420Always ? 100u : codec_sample_changed(g_samples[sc], src, cols, rows, colStride, bpp, !known);
        g_sampled[sc] = true;
        if (g_c420Always)
            g_c420Mode[sc] = true;
        else if (!known)
        {
            g_c420Mode[sc] = false;
            g_c420Hot[sc] = g_c420Calm[sc] = 0;
        }
        else if (!g_c420Mode[sc])
        {
            g_c420Hot[sc] = pct > C420_ENTER_PCT ? g_c420Hot[sc] + 1 : 0;
            if (g_c420Hot[sc] >= 2)
            {
                g_c420Mode[sc] = true;
                g_c420Calm[sc] = 0;
                g_c420Switches++;
            }
        }
        else
        {
            g_c420Calm[sc] = pct < C420_LEAVE_PCT ? g_c420Calm[sc] + 1 : 0;
            if (g_c420Calm[sc] >= C420_CALM_FRAMES)
            {
                g_c420Mode[sc] = false;
                g_c420Hot[sc] = 0;
                g_c420Switches++;
            }
        }
        if (g_c420Mode[sc])
        {
            const u32 len = fmt & WIDE_FMT ? (u32)codec_c420_encode_conv(src, cols, rows, 2u * stride, fmt, WideColumn, dst)
                            : f == FB_RGB565 ? (u32)codec_c420_encode(src, cols, rows, stride, dst)
                            : f == FB_BGR8 && g_c420Arm && codec_c420_arm_fits(src, rows, stride, dst)
                                ? (__atomic_fetch_add(&g_c420ArmFrames, 1u, __ATOMIC_RELAXED), (u32)codec_c420_encode_bgr8_arm(src, cols, rows, stride, dst))
                            : f == FB_BGR8 || f == FB_RGBA8 ? (u32)codec_c420_encode_888(src, cols, rows, stride, bpp, dst)
                            : (u32)codec_c420_encode_conv(src, cols, rows, stride, fmt, fb_column_to_rgb565, dst);
            if (len)
            {
                C420hBench(sc, dst, cols, len);
                if (g_c420Keep[sc] && len <= cols * rows)
                    memcpy(g_c420Keep[sc], dst, len);
                g_codecFrames[sc] = 0;   /* the next XR32 frame is a keyframe */
                g_codecWords[sc] = words;
                g_c420Frames[sc]++;
                g_lastCodec = 1;
                *magic = R3D_MAGIC_CFRAME;
                *key = true;
                return len;
            }
        }
    }
    if (!g_prev[sc])
    {
        /* no reference frame (g_c420Always) and C420 could not take this frame: an empty record,
           which readers skip as damaged */
        g_lastCodec = 2;
        *magic = R3D_MAGIC_CFRAME;
        *key = true;
        return 0;
    }
    g_lastCodec = 0;
    *key = !sameSize || g_codecFrames[sc] % KEYFRAME_EVERY == 0 ||
           (g_replay && TicksToUs64(Ticks() - g_recStartTick) - g_keyUs[sc] >= REPLAY_KEY_US);
    if (*key)
        g_codecFrames[sc] = 0;   /* the next one comes KEYFRAME_EVERY frames from here */
    /* another format (BGR8: HOME Menu and many games): converted a column at a time into the cache
       and encoded from there, not a pass over the whole frame through main memory first */
    u32 len;
    if (fmt & WIDE_FMT)
        len = (u32)codec_xr32_encode_conv(g_prev[sc], src, cols, rows, 2u * stride, fmt, WideColumn, *key, dst);
    else if ((fmt & 7u) == FB_RGB565)
        len = (u32)codec_xr32_encode_strided_v(g_prev[sc], src, cols, rows, stride, 1, *key, 1, dst);
    else
    {
        if ((fmt & 7u) == FB_BGR8 && g_colArm)
            __atomic_fetch_add(&g_colArmFrames, 1u, __ATOMIC_RELAXED);   /* two converters on an Old 3DS */
        len = (u32)codec_xr32_encode_conv(g_prev[sc], src, cols, rows, stride, fmt, ColumnToRgb565, *key, dst);
    }
    g_codecFrames[sc]++;
    g_codecWords[sc] = words;
    *magic = R3D_MAGIC_YFRAME;
    return len;
}

/* Encodes one DMA'd frame: into a staging buffer (packer on), else straight into the ring
   (single producer). */
static void EncodeSlot(Slot *s, bool busy)
{
    const int sc = s->screen;
    const u32 cols = sc == 0 ? 400 : 320, rows = 240, words = cols * rows;
    /* no reference frame (g_c420Always, the launcher plugin's memory): every frame is C420 or an
       empty record, so no room for XR32's worst case (~192 KB against 96 KB) is held back */
    const u32 maxLen = g_prev[sc] ? ((u32)codec_xr32_max_size(words) + 15u) & ~15u
                                  : ((u32)codec_c420_size(cols, rows) + 15u) & ~15u;
    const u32 need = sizeof(R3dRecHeader) + maxLen;
    const u32 audio = g_audioReserve ? g_audioReserveBytes : 0u;
    u32 pos = (u32)(g_w % g_ringSize);
    const u32 tail = g_ringSize - pos;
    /* with the packer the place in the ring is not known yet: room for the worst pad too */
    const u32 padBytes = !PackerOn() && tail < need && !g_ringOver ? tail : 0;
    const u32 room = PackerOn() ? (g_ringOver ? need : 2u * need) : padBytes + need;
    if (RingFree() < room + audio)
    {
        /* SD behind: video gives way, audio keeps AUDIO_RESERVE. No keyframe needed after
           a skipped frame: the encoder's reference (g_prev) is the last frame it stored. */
        Drop(DROP_RING, sc, 0);
        return;
    }
    const u8 *src = s->buf;
    u32 stride = s->stride;
    u32 fmt = s->fmt;   /* the frame's format as EncodeFrame reads it */
    if (s->wide)
    {
        /* 800 columns: XR32 from pairs of columns averaged into one (EncodeFrame), no Q565 */
        g_wideStride = stride;
        fmt |= WIDE_FMT;
    }
    else if ((fmt & 7u) != FB_RGB565 && g_intraOn)
    {
        /* BGR8 / RGBA8 / ...: pack to RGB565 in place for Q565 (output never overtakes input).
           Without Q565, XR32 converts a column at a time (EncodeFrame). */
        if (fb_to_rgb565((u16 *)s->buf, s->buf, fmt, cols, rows, s->stride, 1) != words * 2)
            return;
        stride = rows * 2;
        fmt = FB_RGB565;
        s->packed = 1;
    }
    R3dRecHeader hd = { R3D_MAGIC_YFRAME, 0, s->timeUs, (u8)sc, (u8)s->fmt, (u16)cols };
    u32 magic = 0;
    bool key = false;
    if (PackerOn())
    {
        Stage *st = &g_stage[g_stHead % g_stageN];
        hd.len = EncodeFrame(sc, src, fmt, cols, stride, st->buf, maxLen, &magic, &key, busy);
        g_lastLen = hd.len;
        hd.magic = magic;
        hd.screen = (u8)(sc | (key ? R3D_SCREEN_KEY : 0));
        st->h = hd;
        const u32 rec = sizeof(R3dRecHeader) + ((hd.len + 15u) & ~15u);
        st->reserve = g_ringOver ? rec : 2u * rec;
        __atomic_add_fetch(&g_reserved, st->reserve, __ATOMIC_SEQ_CST);
        __atomic_store_n(&st->ready, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_stHead, g_stHead + 1, __ATOMIC_RELEASE);
        LightEvent_Signal(&g_packEvent);
        return;
    }
    if (padBytes)
    {
        PutPad(pos, padBytes);
        pos = 0;
    }
    u8 *payload = g_ring + pos + sizeof(R3dRecHeader);
    hd.len = EncodeFrame(sc, src, fmt, cols, stride, payload, maxLen, &magic, &key, busy);
    g_lastLen = hd.len;
    hd.magic = magic;
    hd.screen = (u8)(sc | (key ? R3D_SCREEN_KEY : 0));
    const u32 stored = (hd.len + 15u) & ~15u;
    memset(payload + hd.len, 0, stored - hd.len);
    *(R3dRecHeader *)(g_ring + pos) = hd;
    const u64 at = g_w + padBytes;
    if (padBytes)
        __atomic_store_n(&g_w, g_w + padBytes, __ATOMIC_RELEASE);
    RingCommit(sizeof(R3dRecHeader) + stored);
    VideoStored(sc, at, &hd);
}

/* Replay buffer, converter thread with nothing to encode: a screen whose picture has not changed
   for REPLAY_KEY_US gets its last picture again as a key frame (a still FCRAM framebuffer is never
   captured again: PollScreens), so a clip finds every screen's picture near its start. From the
   reference frame (XR32), or the kept bytes when the last frame was C420. */
static void StoreAgain(int sc)
{
    const u32 cols = sc == 0 ? 400 : 320, rows = 240, words = cols * rows;
    if (g_codecWords[sc] != words || (g_lastC420[sc] ? !g_c420Keep[sc] : !g_prev[sc] || !g_againBuf))
        return;
    const u32 maxLen = ((u32)codec_xr32_max_size(words) + 15u) & ~15u;
    const u32 need = sizeof(R3dRecHeader) + maxLen;
    u32 pos = (u32)(g_w % g_ringSize);
    const u32 tail = g_ringSize - pos;
    const u32 padBytes = tail < need && !g_ringOver ? tail : 0;
    if (RingFree() < padBytes + need + (g_audioReserve ? g_audioReserveBytes : 0u))
        return;   /* the card is behind: later */
    if (padBytes)
    {
        PutPad(pos, padBytes);
        pos = 0;
    }
    u8 *payload = g_ring + pos + sizeof(R3dRecHeader);
    R3dRecHeader hd = { R3D_MAGIC_YFRAME, 0, TicksToUs(Ticks() - g_recStartTick), (u8)(sc | R3D_SCREEN_KEY), g_lastFmt[sc],
                        (u16)cols };
    if (g_lastC420[sc])
    {
        hd.magic = R3D_MAGIC_CFRAME;
        hd.len = (u32)codec_c420_size(cols, rows);
        memcpy(payload, g_c420Keep[sc], hd.len);
    }
    else
    {
        /* a key frame of the reference's picture; from a copy: the encoder clears the reference
           first and fills it again from what it encodes */
        memcpy(g_againBuf, g_prev[sc], words * 2u);
        hd.len = (u32)codec_xr32_encode_strided_v(g_prev[sc], g_againBuf, cols, rows, rows * 2u, 1, 1, 1, payload);
        g_codecFrames[sc] = 1;
    }
    const u32 stored = (hd.len + 15u) & ~15u;
    memset(payload + hd.len, 0, stored - hd.len);
    *(R3dRecHeader *)(g_ring + pos) = hd;
    const u64 at = g_w + padBytes;
    if (padBytes)
        __atomic_store_n(&g_w, g_w + padBytes, __ATOMIC_RELEASE);
    RingCommit(sizeof(R3dRecHeader) + stored);
    VideoStored(sc, at, &hd);
    g_replayAgain++;
}

/* Packer: the oldest staged frame into the ring, Huffman-coded when that is smaller and the
   converter is not waiting for a staging buffer. */
static void PackStage(void)
{
    Stage *st = &g_stage[g_stTail % g_stageN];
    const u64 t0 = Ticks();
    const u32 raw = st->h.len, rawStored = (raw + 15u) & ~15u;
    const int sc = st->h.screen & 1;
    u32 pos = (u32)(g_w % g_ringSize);
    const u32 tail = g_ringSize - pos;
    const u32 padBytes = tail < sizeof(R3dRecHeader) + rawStored && !g_ringOver ? tail : 0;
    if (padBytes)
    {
        PutPad(pos, padBytes);
        pos = 0;
    }
    u8 *payload = g_ring + pos + sizeof(R3dRecHeader);
    R3dRecHeader hd = st->h;
    size_t coded = 0;
    const bool xr32 = hd.magic == R3D_MAGIC_YFRAME;   /* Q565 frames go in as they are */
    if (g_huffOn && xr32 && raw >= HUFF_MIN_BYTES && !g_convWaiting)
    {
        coded = huff_encode(st->buf, raw, payload, raw - raw / 32u);   /* at least ~3% smaller */
        g_huffFrames++;
        g_huffIn += raw;
        g_huffOut += coded ? coded : raw;
        g_huffKept += coded == 0;
    }
    else if (g_huffOn && xr32 && raw >= HUFF_MIN_BYTES)
        g_huffBusy++;
    if (coded)
    {
        hd.magic = R3D_MAGIC_HFRAME;
        hd.len = (u32)coded;
    }
    else
        memcpy(payload, st->buf, raw);
    const u32 stored = (hd.len + 15u) & ~15u;
    memset(payload + hd.len, 0, stored - hd.len);
    *(R3dRecHeader *)(g_ring + pos) = hd;
    const u64 at = g_w + padBytes;
    if (padBytes)
        __atomic_store_n(&g_w, g_w + padBytes, __ATOMIC_RELEASE);
    RingCommit(sizeof(R3dRecHeader) + stored);
    __atomic_sub_fetch(&g_reserved, st->reserve, __ATOMIC_SEQ_CST);
    VideoStored(sc, at, &hd);
    g_packTicks += Ticks() - t0;
    __atomic_store_n(&st->ready, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_stTail, g_stTail + 1, __ATOMIC_RELEASE);
}

/* ------------------------------------------------------------------ audio */

typedef struct {
    u32 timeUs;
    u32 region;
    u16 counter[2];         /* both regions' frame counters when the frame was taken */
    u16 pollGapUs;          /* longest gap between audio polls since the previous frame */
    u16 flags;              /* R3D_AUDIO_* */
    u32 pcm[AUDIO_FRAME];   /* L/R s16 pairs */
} AudioItem;

static AudioItem   *volatile g_aq;         /* NULL: no audio in this recording */
static volatile bool g_convInAudio;        /* converter inside DrainAudio (stop handshake) */
static volatile u32 g_aqHead, g_aqTail;    /* main thread produces, converter consumes */
static u32          g_audioLast[2][AUDIO_FRAME];   /* last frame queued, per region */
static u32          g_audioCur[2][AUDIO_FRAME];
static u32          g_audioPrev[2][AUDIO_FRAME];   /* previous poll's read */
static bool         g_audioActive[2];              /* region being written (frame not complete yet) */
static u64          g_audioStartTick[2];
static u32          g_audioQueueFull;
static u32          g_audioFrames, g_audioDropped, g_dspSnaps, g_dspOffPolls;
static u32          g_audioUnstable, g_audioBoth, g_audioMaxGapUs, g_audioGapsOver4ms;
static u64          g_audioLastPollTick;
static u32          g_audioGapSinceFrame;
static volatile bool g_audioInPoll;        /* audio thread inside PollAudio (stop handshake) */
static u32          g_lastSnapUs;

static Result g_dspCacheRc;   /* first failure of the cache invalidation, for the log */

/* Diagnostics for recordings without sound (Pokemon Ultra Moon on a New 2DS XL: two frames, then
   nothing while the DSP ran, field logs 2026-11-19). The final mix is read at fixed places; these
   say whether the DSP still went on there (its frame counters) while no frame came. (1.6.0-1.7.0
   also scanned all DSP memory on the first stall; a read there while the DSP was being reset at a
   game's start aborted the module and rebooted the console, so the scan is gone.) */
static u16  g_dspCntFirst[2], g_dspCntPrev[2];
static bool g_dspCntSeen;
static u32  g_dspCntChanges;     /* polls whose counters differed from the previous poll's */
static u64  g_audioLastFrameTick;
static u32  g_audioStalls;       /* times the DSP ran on with no new frame for AUDIO_STALL_US */
static bool g_audioInStall;
static u8   g_dspOffOr, g_dspOffLast;   /* PDN_DSP_CNT's values while "off" (CSND games?) */
#define AUDIO_STALL_US 1000000u

static void DspInvalidate(u32 va, u32 size)
{
    const Result rc = svcInvalidateProcessDataCache(CUR_PROCESS_HANDLE, va & ~31u, ((va & 31u) + size + 31u) & ~31u);
    if (R_FAILED(rc) && !g_dspCacheRc)
        g_dspCacheRc = rc;
}

/* Fresh copy of region r's final mix and both frame counters. */
static void DspReadFinal(u32 r, u32 *dst)
{
    DspInvalidate(DSP_REGION(r) + DSP_FINAL_OFF, AUDIO_BYTES);
    const volatile u32 *src = (const volatile u32 *)(DSP_REGION(r) + DSP_FINAL_OFF);
    for (u32 i = 0; i < AUDIO_FRAME; i++)
        dst[i] = src[i];
}

static void DspReadCounters(u16 cnt[2])
{
    for (u32 r = 0; r < 2; r++)
    {
        DspInvalidate(DSP_REGION(r) + DSP_COUNTER_OFF, 2);
        cnt[r] = *(const volatile u16 *)(DSP_REGION(r) + DSP_COUNTER_OFF);
    }
}

/* Reserves a record with `stored` payload bytes (multiple of 16), wrapping with a
   pad record; NULL when the ring is full. Converter thread only (single producer). */
static R3dRecHeader *RingReserve(u32 stored, u32 *advance)
{
    const u32 need = sizeof(R3dRecHeader) + stored;
    u32 pos = (u32)(g_w % g_ringSize);
    const u32 tail = g_ringSize - pos;
    const u32 padBytes = tail < need && !g_ringOver ? tail : 0;
    if (RingFree() < padBytes + need)
        return NULL;
    if (padBytes)
    {
        R3dRecHeader *pad = (R3dRecHeader *)(g_ring + pos);
        pad->magic = R3D_MAGIC_PAD;
        pad->len = padBytes - sizeof(R3dRecHeader);
        pad->timeUs = 0;
        pad->screen = 0xFF;
        pad->srcFormat = 0;
        pad->cols = 0;
        pos = 0;
    }
    *advance = padBytes + need;
    return (R3dRecHeader *)(g_ring + pos);
}

static void RingCommit(u32 advance)
{
    /* a record that ran past the ring's end into the overhang: that part goes to the ring's start
       (free: the space check covered the whole record), before the writer may see it */
    const u32 pos = (u32)(g_w % g_ringSize);
    if (g_ringOver && !g_ringMirror && pos + advance > g_ringSize)
        memcpy(g_ring, g_ring + g_ringSize, pos + advance - g_ringSize);
    __atomic_store_n(&g_w, g_w + advance, __ATOMIC_RELEASE);
    const u32 fill = RingFill();
    if (fill > g_ringMax)
        g_ringMax = fill;
}

/*
 * Audio thread, every ~1 ms. The DSP writes each ~4.9 ms output frame into one
 * of the two regions, alternating (sometimes the same one twice). A changed
 * block is taken once it reads the same on two polls in a row (a read during a
 * write is torn). In busy scenes the DSP writes a frame in parts with pauses
 * longer than a poll, so an unfinished version can be taken too; the finished
 * one follows from the same region and the converter drops the unfinished one
 * (tools/r3dconv/audio_order.h). The frame's time is when its block first
 * changed. A block equal to the last one taken from that region (silence,
 * paused DSP) is not stored. Tests: plan 3.7.
 */
static void PollAudio(void)
{
    if (!g_aq)
        return;
    const u64 tick = Ticks();
    if (g_audioLastPollTick)
    {
        const u32 gap = TicksToUs(tick - g_audioLastPollTick);
        if (gap > g_audioMaxGapUs)
            g_audioMaxGapUs = gap;
        if (gap > 4000)
            g_audioGapsOver4ms++;
        if (gap > g_audioGapSinceFrame)
            g_audioGapSinceFrame = gap;
    }
    g_audioLastPollTick = tick;
    if (!DSP_RUNNING())
    {
        g_dspOffPolls++;
        g_dspOffLast = *(const volatile u8 *)PDN_DSP_CNT_VA;
        g_dspOffOr |= g_dspOffLast;
        return;
    }
    bool done[2];
    for (u32 r = 0; r < 2; r++)
    {
        DspReadFinal(r, g_audioCur[r]);
        done[r] = false;
        if (memcmp(g_audioCur[r], g_audioLast[r], AUDIO_BYTES) == 0)
        {
            g_audioActive[r] = false;   /* back to the frame already taken */
            continue;
        }
        if (!g_audioActive[r])
        {
            g_audioActive[r] = true;
            g_audioStartTick[r] = tick;   /* first change: the frame's time */
        }
        else if (memcmp(g_audioCur[r], g_audioPrev[r], AUDIO_BYTES) == 0)
        {
            done[r] = true;   /* same on two polls */
            continue;
        }
        else
            g_audioUnstable++;   /* still being written */
        memcpy(g_audioPrev[r], g_audioCur[r], AUDIO_BYTES);
    }
    u16 cnt[2];
    DspReadCounters(cnt);
    if (!g_dspCntSeen)
    {
        g_dspCntSeen = true;
        g_dspCntFirst[0] = cnt[0];
        g_dspCntFirst[1] = cnt[1];
        g_audioLastFrameTick = tick;
    }
    else if (cnt[0] != g_dspCntPrev[0] || cnt[1] != g_dspCntPrev[1])
        g_dspCntChanges++;
    g_dspCntPrev[0] = cnt[0];
    g_dspCntPrev[1] = cnt[1];
    if (done[0] || done[1])
    {
        g_audioLastFrameTick = tick;
        g_audioInStall = false;
    }
    else if (!g_audioInStall && TicksToUs64(tick - g_audioLastFrameTick) >= AUDIO_STALL_US)
    {
        g_audioInStall = true;
        g_audioStalls++;
    }
    const bool both = done[0] && done[1];
    if (both)
        g_audioBoth++;
    const u32 first = both && g_audioStartTick[1] < g_audioStartTick[0] ? 1 : 0;
    for (u32 k = 0; k < 2; k++)
    {
        const u32 r = k == 0 ? first : 1 - first;
        if (!done[r])
            continue;
        g_audioActive[r] = false;
        memcpy(g_audioLast[r], g_audioCur[r], AUDIO_BYTES);
        const u32 head = g_aqHead;
        if (head - __atomic_load_n(&g_aqTail, __ATOMIC_ACQUIRE) >= g_aqCap)
        {
            g_audioQueueFull++;
            continue;
        }
        AudioItem *it = &g_aq[head % g_aqCap];
        it->timeUs = TicksToUs(g_audioStartTick[r] - g_recStartTick);
        it->region = r;
        it->counter[0] = cnt[0];
        it->counter[1] = cnt[1];
        it->pollGapUs = (u16)(g_audioGapSinceFrame > 0xFFFF ? 0xFFFF : g_audioGapSinceFrame);
        it->flags = both ? R3D_AUDIO_BOTH_CHANGED : 0;
        g_audioGapSinceFrame = 0;
        memcpy(it->pcm, g_audioCur[r], AUDIO_BYTES);
        __atomic_store_n(&g_aqHead, head + 1, __ATOMIC_RELEASE);
    }
    if (g_aqHead - g_aqTail >= 16)
        LightEvent_Signal(PackerOn() ? &g_packEvent : &g_convEvent);
}

/* audio_debug=on: every poll where either region's block changed, both blocks as
   read (two R3DA records with R3D_AUDIO_RAW, same time), to study how the DSP
   writes them. */
static void PollAudioRaw(void)
{
    if (!g_aq || !DSP_RUNNING())
        return;
    const u64 tick = Ticks();
    bool changed = false;
    for (u32 r = 0; r < 2; r++)
    {
        DspReadFinal(r, g_audioCur[r]);
        changed |= memcmp(g_audioCur[r], g_audioPrev[r], AUDIO_BYTES) != 0;
    }
    if (!changed)
        return;
    u16 cnt[2];
    DspReadCounters(cnt);
    const u32 head = g_aqHead;
    if (head + 2 - __atomic_load_n(&g_aqTail, __ATOMIC_ACQUIRE) > g_aqCap)
    {
        g_audioQueueFull++;
        return;   /* g_audioPrev not updated: the change is seen again */
    }
    for (u32 r = 0; r < 2; r++)
    {
        memcpy(g_audioPrev[r], g_audioCur[r], AUDIO_BYTES);
        AudioItem *it = &g_aq[(head + r) % g_aqCap];
        it->timeUs = TicksToUs(tick - g_recStartTick);
        it->region = r;
        it->counter[0] = cnt[0];
        it->counter[1] = cnt[1];
        it->pollGapUs = 0;
        it->flags = R3D_AUDIO_RAW;
        memcpy(it->pcm, g_audioCur[r], AUDIO_BYTES);
    }
    __atomic_store_n(&g_aqHead, head + 2, __ATOMIC_RELEASE);
    if (g_aqHead - g_aqTail >= 32)
        LightEvent_Signal(PackerOn() ? &g_packEvent : &g_convEvent);
}

/* Audio thread: polls the DSP output every 1 ms while recording (the main loop's
   2 ms period stretches when it starts frame DMAs, and frames were missed). */
static void AudioMain(void *arg)
{
    (void)arg;
    for (;;)
    {
        g_audioInPoll = true;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        const bool active = g_recording && g_aq;
        if (active)
        {
            if (g_cfg.audioDebug)
                PollAudioRaw();
            else
                PollAudio();
        }
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        g_audioInPoll = false;
        svcSleepThread(!active ? 20ull * 1000 * 1000 : g_cfg.audioDebug ? 250ull * 1000 : AUDIO_POLL_US * 1000ull);
    }
}

/* Converter thread: queued audio frames and the periodic DSP snapshot into the ring. */
static void DrainAudioImpl(void);

static void DrainInputs(void);
static volatile bool g_inOn;   /* this recording keeps the buttons (InputStart) */

static void DrainAudio(void)
{
    g_convInAudio = true;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (g_aq)
        DrainAudioImpl();
    if (g_inOn)
        DrainInputs();
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    g_convInAudio = false;
}

static void DrainAudioImpl(void)
{
    while (g_aqTail != __atomic_load_n(&g_aqHead, __ATOMIC_ACQUIRE))
    {
        const AudioItem *it = &g_aq[g_aqTail % g_aqCap];
        u32 adv = 0;
        R3dRecHeader *h = RingReserve(AUDIO_BYTES + AUDIO_TRAILER, &adv);
        if (h)
        {
            memcpy(h + 1, it->pcm, AUDIO_BYTES);
            R3dAudioTrailer *tr = (R3dAudioTrailer *)((u8 *)(h + 1) + AUDIO_BYTES);
            memset(tr, 0, sizeof(*tr));
            tr->counter[0] = it->counter[0];
            tr->counter[1] = it->counter[1];
            tr->pollGapUs = it->pollGapUs;
            tr->flags = it->flags;
            h->magic = R3D_MAGIC_AUDIO;
            h->len = AUDIO_BYTES + AUDIO_TRAILER;
            h->timeUs = it->timeUs;
            h->screen = R3D_STREAM_AUDIO;
            h->srcFormat = (u8)it->region;
            h->cols = AUDIO_FRAME;
            RingCommit(adv);
            g_audioFrames++;
        }
        else
            g_audioDropped++;
        __atomic_store_n(&g_aqTail, g_aqTail + 1, __ATOMIC_RELEASE);
    }
    const u32 nowUs = TicksToUs(Ticks() - g_recStartTick);
    if (!g_cfg.audioDebug || !g_recording || (g_dspSnaps && nowUs - g_lastSnapUs < DSP_SNAP_US) || !DSP_RUNNING() ||
        RingFill() > g_ringSize / 2)
        return;   /* a 64 KB snapshot must not take the space audio needs */
    u32 adv = 0;
    R3dRecHeader *h = RingReserve(2 * DSP_REGION_SIZE, &adv);
    if (!h)
        return;
    u32 *dst = (u32 *)(h + 1);
    for (u32 r = 0; r < 2; r++)
    {
        DspInvalidate(DSP_REGION(r), DSP_REGION_SIZE);
        const volatile u32 *src = (const volatile u32 *)DSP_REGION(r);
        for (u32 i = 0; i < DSP_REGION_SIZE / 4; i++)
            *dst++ = src[i];
    }
    h->magic = R3D_MAGIC_DSPMEM;
    h->len = 2 * DSP_REGION_SIZE;
    h->timeUs = nowUs;
    h->screen = R3D_STREAM_DSPMEM;
    h->srcFormat = 0;
    h->cols = 0;
    RingCommit(adv);
    g_lastSnapUs = nowUs;
    g_dspSnaps++;
}

/* ------------------------------------------------------------------ the buttons (R3DI) */

/*
 * The buttons, the Circle Pad and the touch screen go into the recording, for an overlay the
 * converters draw (codec/source/inputs.c). They come from the HID module's shared memory (hid:USER,
 * a session only while recording): its rings hold the last 8 pad readings (~4 ms apart) and touch
 * readings, so the main loop (2-20 ms) catches a quick tap. A sample is queued when the state
 * changes (the stick by 3 steps or more) and once a second anyway (a Replay clip shows the state
 * within a second of its start); the converter writes what is queued as R3DI records each round.
 */
#define HID_SHM_VA     0x10000000u
#define INPUT_Q        256u
#define INPUT_BEAT_US  1000000u
typedef struct {
    u32 us;
    R3dInputSample s;   /* dtMs filled when written */
} InputItem;
static Handle    g_hidSrv, g_hidMem;
static vu32     *g_hidShm;
static InputItem g_inQ[INPUT_Q];
static volatile u32 g_inHead, g_inTail;   /* main thread produces, converter / packer consumes */
static u32       g_inPadId, g_inBeatUs, g_inSamples, g_inRecords, g_inLost;
static R3dInputSample g_inLast;
static bool      g_inHave;
static Result    g_inRc;

static void HidClose(void)
{
    if (g_hidShm)
        svcUnmapMemoryBlock(g_hidMem, HID_SHM_VA);
    g_hidShm = NULL;
    if (g_hidMem)
        svcCloseHandle(g_hidMem);
    if (g_hidSrv)
        svcCloseHandle(g_hidSrv);
    g_hidMem = g_hidSrv = 0;
}

/* GetIPCHandles: the shared memory (mapped read-only) and five events (not used: closed). The session
   stays open while the shared memory is mapped, as any program's (libctru hidInit): it used to be
   closed right after the map, and a power-off with a recording running took the console down
   (hid, i2c, ptm: an imprecise abort or a kernel panic, O3DS 2026-11-23, 2 of 2) while it never
   did with the buttons off (0 of 4). hid:SPVR first, as libctru: its own sessions, so a game
   started later still gets one of hid:USER's few. */
static const char *g_hidName = "";
static Result HidOpen(void)
{
    g_hidName = "hid:SPVR";
    Result rc = srvGetServiceHandle(&g_hidSrv, g_hidName);
    if (R_FAILED(rc))
    {
        g_hidName = "hid:USER";
        rc = srvGetServiceHandle(&g_hidSrv, g_hidName);
    }
    if (R_FAILED(rc))
    {
        g_hidSrv = 0;
        return rc;
    }
    u32 *cmd = getThreadCommandBuffer();
    cmd[0] = IPC_MakeHeader(0xA, 0, 0);
    rc = svcSendSyncRequest(g_hidSrv);
    if (R_SUCCEEDED(rc))
        rc = (Result)cmd[1];
    if (R_SUCCEEDED(rc))
    {
        g_hidMem = cmd[3];
        for (u32 i = 4; i <= 8; i++)
            if (cmd[i])
                svcCloseHandle(cmd[i]);
        rc = svcMapMemoryBlock(g_hidMem, HID_SHM_VA, MEMPERM_READ, MEMPERM_DONTCARE);
        if (R_SUCCEEDED(rc))
            g_hidShm = (vu32 *)HID_SHM_VA;
    }
    if (R_FAILED(rc))
        HidClose();
    return rc;
}

/* ZL / ZR (New 3DS) are not in the PAD register: ir:rst has them, in its own shared memory (libctru
   irrst.c: the latest of 8 entries, each { current, pressed, released, C-stick }, from word 8). Opened
   only when a hotkey holds ZL or ZR (IrrstWanted), so nothing changes for anyone else; New 3DS only.
   What happens goes to the log (Share Statistics: no New 3DS here to test on). */
#define IRRST_SHM_VA   0x10010000u
static Handle g_irSrv, g_irMem;
static vu32  *g_irShm;
static bool   g_irTried;
static u32    g_irSeen;   /* ZL / ZR seen held, for the log */

static void IrrstClose(void)
{
    if (g_irShm)
    {   /* IRRST:Shutdown, as libctru irrstExit: the Initialize undone */
        u32 *cmd = getThreadCommandBuffer();
        cmd[0] = IPC_MakeHeader(0x3, 0, 0);
        svcSendSyncRequest(g_irSrv);
        svcUnmapMemoryBlock(g_irMem, IRRST_SHM_VA);
    }
    g_irShm = NULL;
    if (g_irMem)
        svcCloseHandle(g_irMem);
    if (g_irSrv)
        svcCloseHandle(g_irSrv);
    g_irMem = g_irSrv = 0;
}

static Result IrrstInitialize(void);

static void IrrstOpen(void)
{
    if (g_irTried)
        return;
    g_irTried = true;
    s64 n3ds = 0;
    svcGetSystemInfo(&n3ds, 0x10000, 0x201);
    if (!n3ds)
        return;
    Result rc = srvGetServiceHandle(&g_irSrv, "ir:rst");
    u32 *cmd = getThreadCommandBuffer();
    if (R_SUCCEEDED(rc))
    {
        cmd[0] = IPC_MakeHeader(0x1, 0, 0);   /* IRRST:GetHandles */
        rc = svcSendSyncRequest(g_irSrv);
        if (R_SUCCEEDED(rc))
            rc = (Result)cmd[1];
    }
    if (R_SUCCEEDED(rc))
    {
        g_irMem = cmd[3];
        if (cmd[4])
            svcCloseHandle(cmd[4]);   /* the update event: not used */
        rc = svcMapMemoryBlock(g_irMem, IRRST_SHM_VA, MEMPERM_READ, MEMPERM_DONTCARE);
        if (R_SUCCEEDED(rc))
            g_irShm = (vu32 *)IRRST_SHM_VA;
    }
    const Result init = R_SUCCEEDED(rc) ? IrrstInitialize() : 0;
    Log("ZL/ZR: ir:rst %s (%08lX, init %08lX)", g_irShm ? "open" : "not open", rc, init);
    if (!g_irShm)
        IrrstClose();
}

static bool IrrstWanted(void) { return ((g_cfg.hotkey | g_cfg.saveKey | (g_cfg.shots ? g_cfg.shotKey : 0)) & (KEY_ZL | KEY_ZR)) != 0; }

/* IRRST:Initialize (10 ms, no raw C-stick), as libctru irrstInit: the entries are updated then */
static Result IrrstInitialize(void)
{
    u32 *cmd = getThreadCommandBuffer();
    cmd[0] = IPC_MakeHeader(0x2, 2, 0);
    cmd[1] = 10;
    cmd[2] = 0;
    Result rc = svcSendSyncRequest(g_irSrv);
    return R_SUCCEEDED(rc) ? (Result)cmd[1] : rc;
}

/* ir:rst is the system's: a game (or this app) that used the C-stick shuts it down when it ends, and
   the entries stop. Their tick (words 0-1) not moving for 2 s: Initialize again. */
static void IrrstKeepAlive(void)
{
    static u32 lastTick;
    static u64 lastMoved;
    static bool logged;
    const u64 now = osGetTime();
    if (g_irShm[0] != lastTick) {
        lastTick = g_irShm[0];
        lastMoved = now;
        return;
    }
    if (now - lastMoved < 2000)
        return;
    lastMoved = now;
    const Result rc = IrrstInitialize();
    if (!logged) {
        logged = true;
        Log("ZL/ZR: ir:rst stopped, initialized again (%08lX)", rc);
    }
}

/* ZL / ZR held now, 0 when ir:rst is not open */
static u32 IrrstKeys(void)
{
    if (!g_irShm)
        return 0;
    IrrstKeepAlive();
    u32 id = g_irShm[4];
    if (id > 7)
        id = 7;
    const u32 k = g_irShm[8 + id * 4] & (KEY_ZL | KEY_ZR);
    if (k & ~g_irSeen)
    {
        g_irSeen |= k;
        Log("ZL/ZR: %s seen held", (k & KEY_ZL) ? "ZL" : "ZR");
    }
    return k;
}

/* Recording start: the buttons on (inputs=on) when the HID shared memory is there. */
static void InputStart(bool on)
{
    g_inOn = false;
    g_inHead = g_inTail = 0;
    g_inPadId = 8;
    g_inBeatUs = 0;
    g_inSamples = g_inRecords = g_inLost = 0;
    g_inHave = false;
    g_inRc = 0;
    if (!on)
        return;
    if (!g_hidShm)
        g_inRc = HidOpen();
    g_inOn = g_hidShm != NULL;
}

static s8 StickAxis(s16 raw)
{
    if (raw > -8 && raw < 8)
        return 0;   /* the stick at rest wanders a little */
    s32 v = raw * 127 / 150;
    return (s8)(v > 127 ? 127 : v < -127 ? -127 : v);
}

static bool InputChanged(const R3dInputSample *a, const R3dInputSample *b)
{
    const int dx = a->cx - b->cx, dy = a->cy - b->cy;
    return a->keys != b->keys || a->tx != b->tx || a->ty != b->ty || dx > 2 || dx < -2 || dy > 2 || dy < -2 ||
           (a->cx == 0) != (b->cx == 0) || (a->cy == 0) != (b->cy == 0);
}

/* Main thread, every loop while recording: the pad readings since the last poll. */
static void InputPoll(void)
{
    const vu32 *m = g_hidShm;
    const u32 id = m[4];
    if (id > 7)
        return;
    const u32 nowUs = TicksToUs(Ticks() - g_recStartTick);
    const u32 n = g_inPadId > 7 ? 1u : (id - g_inPadId) & 7u;
    g_inPadId = id;
    /* the touch ring: x, y and whether it is touched (not a bit of the pad's buttons: no touch was
       ever recorded that way, O3DS 2026-11-22) */
    const u32 tid = m[42 + 4];
    const u32 touch = tid < 8 ? m[42 + 8 + tid * 2] : 0;
    const bool touched = tid < 8 && (m[42 + 8 + tid * 2 + 1] & 1u);
    const bool beat = nowUs - g_inBeatUs >= INPUT_BEAT_US;
    for (u32 k = 0; k < (n ? n : beat ? 1u : 0u); k++)
    {
        const u32 e = (id - (n ? n - 1 - k : 0)) & 7u;
        const u32 keys = m[10 + e * 4], cp = m[10 + e * 4 + 3];
        R3dInputSample smp = {0, (u16)(keys & 0xFFFu), StickAxis((s16)(cp & 0xFFFFu)), StickAxis((s16)(cp >> 16)),
                              R3D_TOUCH_NONE, R3D_TOUCH_NONE};
        if (touched)
        {
            const u32 x = touch & 0xFFFFu, y = touch >> 16;
            if (x < 320 && y < 240)
                smp.tx = (u8)(x / 2), smp.ty = (u8)y;
        }
        if (g_inHave && !InputChanged(&smp, &g_inLast) && !(beat && k + 1 == (n ? n : 1u)))
            continue;
        const u32 head = g_inHead;
        if (head - __atomic_load_n(&g_inTail, __ATOMIC_ACQUIRE) >= INPUT_Q)
        {
            g_inLost++;
            continue;
        }
        const u32 back = (n ? n - 1 - k : 0) * 4000u;   /* the readings come ~4 ms apart */
        u32 us = nowUs > back ? nowUs - back : 0;
        if (g_inHave && (s32)(us - g_inBeatUs) < 0 && g_inSamples)
            us = g_inBeatUs;   /* never before the sample queued last */
        g_inQ[head % INPUT_Q] = (InputItem){us, smp};
        __atomic_store_n(&g_inHead, head + 1, __ATOMIC_RELEASE);
        g_inLast = smp;
        g_inHave = true;
        g_inBeatUs = us;
        g_inSamples++;
    }
}

/* Converter / packer (inside DrainAudio): the queued samples into the ring, R3D_INPUT_MAX a record. */
static void DrainInputs(void)
{
    for (;;)
    {
        const u32 tail = g_inTail, head = __atomic_load_n(&g_inHead, __ATOMIC_ACQUIRE);
        u32 n = head - tail;
        if (!n)
            return;
        if (n > R3D_INPUT_MAX)
            n = R3D_INPUT_MAX;
        const u32 first = g_inQ[tail % INPUT_Q].us;
        u32 k = 1;   /* a record spans at most 65 s (dtMs) */
        while (k < n && g_inQ[(tail + k) % INPUT_Q].us - first < 65000000u)
            k++;
        n = k;
        const u32 stored = (n * sizeof(R3dInputSample) + 15u) & ~15u;
        u32 adv = 0;
        R3dRecHeader *h = RingReserve(stored, &adv);
        if (h)
        {
            R3dInputSample *o = (R3dInputSample *)(h + 1);
            for (u32 i = 0; i < n; i++)
            {
                const InputItem *it = &g_inQ[(tail + i) % INPUT_Q];
                o[i] = it->s;
                o[i].dtMs = (u16)((it->us - first) / 1000u);
            }
            memset((u8 *)o + n * sizeof(R3dInputSample), 0, stored - n * sizeof(R3dInputSample));
            h->magic = R3D_MAGIC_INPUT;
            h->len = stored;
            h->timeUs = first;
            h->screen = R3D_STREAM_INPUT;
            h->srcFormat = 0;
            h->cols = (u16)n;
            RingCommit(adv);
            g_inRecords++;
        }
        else
            g_inLost += n;
        __atomic_store_n(&g_inTail, tail + n, __ATOMIC_RELEASE);
    }
}

static volatile bool g_boosted;
/* The converter and the packer can each have more than one thread, on different cores (New 3DS
   test: cores 2 and 3); only the active one works, the others sleep. Switched between recordings. */
#define CONV_MAX 3u
#define PACK_MAX 2u
static Thread g_convThreads[CONV_MAX], g_packThreads[PACK_MAX];
static s32    g_convCores[CONV_MAX], g_packCores[PACK_MAX];
static u32    g_convCount, g_packCount;
static volatile u32 g_convActive, g_packActive;
static volatile u64 g_appSwapUs;   /* recording time of the last new FCRAM frame on the top screen */
static volatile bool g_appSwapSeen; /* g_appSwapUs is set (in this recording) */

/* Converter thread state for StopRecording: g_convHold makes it leave the slots alone; g_convInSlot
   is set while it handles one. */
static volatile bool g_convHold, g_convInSlot;

/* Main thread, every loop: every running DMA that finished gets its handle closed at once (each
   holds one of the ARM11's few DMA channels until then); one that failed or took too long is
   stopped and dropped. The main thread starts the DMAs and closes them; the converter only takes
   finished ones (state 2). When the converter closed them, between frames, finished DMAs held
   their channels through each encode and through a starved converter, and the DMA limit dropped
   frames in bursts mid-race (Mario Kart 7, O3DS 0.11.3, 2026-11-09). */
static void ReapDmas(void)
{
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
    {
        Slot *s = &g_slots[i];
        if (s->state != 1)
            continue;
        DmaState st = DMASTATE_STARTING;
        const Result rc = svcGetDmaState(&st, s->dma);
        if (R_SUCCEEDED(rc) && st == DMASTATE_DONE)
        {
            svcCloseHandle(s->dma);
            s->dma = 0;
            __atomic_store_n(&s->state, 2, __ATOMIC_RELEASE);
            LightEvent_Signal(&g_convEvent);
        }
        else if (R_FAILED(rc) || TicksToUs(Ticks() - s->startTick) > DMA_TIMEOUT_US)
        {
            svcStopDma(s->dma);
            svcCloseHandle(s->dma);
            s->dma = 0;
            Drop(R_FAILED(rc) ? DROP_DMA_ERROR : DROP_DMA_TIMEOUT, s->screen, rc);   /* not encoded: no keyframe needed */
            __atomic_store_n(&s->state, 0, __ATOMIC_RELEASE);
        }
    }
}

static bool ShotKeep(Slot *s);

/* One round of the converter: a wait, or one frame encoded. */
static void ConverterStep(void)
{
    if (g_convHold)
    {
        svcSleepThread(2 * 1000 * 1000);
        return;
    }
    if (!PackerOn())
        DrainAudio();
    g_convInSlot = true;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (g_convHold)
    {
        g_convInSlot = false;
        return;
    }
    Slot *next = NULL;
    bool running = false;
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
    {
        Slot *s = &g_slots[i];
        running |= s->state == 1;
        /* The oldest frame first, whichever screen it is of. With the top screen's always first, a
           converter that gets little of the processor (Yo-kai Watch, O3DS 2026-11-14) left bottom
           frames waiting 0.6-2 s: they went into the file that far behind top frames of the same
           time, so the console's player took them for late and never showed them, and in the MP4
           the bottom screen ran behind the top one. The top screen keeps its lead where frames
           are captured (PollScreens: the bottom one waits behind a busy top screen). */
        if (s->state == 2 && (!next || s->startTick < next->startTick ||
                              (s->startTick == next->startTick && s->screen != SecondScreen())))
            next = s;
    }
    if (!next)
    {
        if (g_replay && g_recording && !PackerOn())
        {
            const u64 now = TicksToUs64(Ticks() - g_recStartTick);
            for (int sc = 0; sc < 2; sc++)
                if (g_hasFrame[sc] && now - g_storedUs[sc] >= REPLAY_KEY_US)
                    StoreAgain(sc);
        }
        g_convInSlot = false;
        if (running)
            svcSleepThread(300 * 1000);
        else
            LightEvent_WaitTimeout(&g_convEvent, 100ull * 1000 * 1000);
        return;
    }
    if (PackerOn() && g_stHead - g_stTail >= g_stageN)
    {
        /* every staging buffer full: wait for the packer (it leaves Huffman out meanwhile) */
        g_convInSlot = false;
        g_convWaiting = true;
        LightEvent_Signal(&g_packEvent);
        svcSleepThread(1000 * 1000);
        return;
    }
    g_convWaiting = false;
    /* on this core, where the frame is read: the DMA wrote around the cache */
    svcInvalidateProcessDataCache(CUR_PROCESS_HANDLE, (u32)next->buf, next->size);
    u32 waiting = 0;   /* other frames DMA'd or on their way */
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
        waiting += g_slots[i].state != 0 && &g_slots[i] != next;
    const u64 t0 = Ticks();
    const u32 waited = TicksToUs(t0 - next->startTick);
    g_waitUs[next->screen] += waited;
    g_waitN[next->screen]++;
    if (waited > g_waitMaxUs[next->screen])
        g_waitMaxUs[next->screen] = waited;
    g_lastCodec = 2;   /* nothing encoded (frame dropped: ring full) */
    EncodeSlot(next, waiting >= 2);
    const u32 us = TicksToUs(Ticks() - t0);
    if (g_lastCodec < 2)
    {
        g_codecUs[g_lastCodec][next->screen] += us;
        g_codecN[g_lastCodec][next->screen]++;
        const u32 sc = next->screen & 1u;
        const bool samePa = next->pa == g_prevPa[sc], same = g_lastCodec == 0 && g_lastLen <= 16u;   /* (a key frame is never this small) */
        g_seenFrames[sc]++;
        g_samePa[sc] += samePa;
        g_samePaSame[sc] += samePa && same;
        if (same)
        {
            g_sameFrames[sc]++;
            g_sameUs[sc] += us;
        }
        g_prevPa[sc] = next->pa;
    }
    if (us > g_encodeMaxUs[next->screen])
        g_encodeMaxUs[next->screen] = us;
    g_encodeSlow[next->screen] += us > 1000000u / 30u;
    g_encodeSumUs[next->screen] += us;
    if (!ShotKeep(next))   /* a screenshot's frame, already encoded: held until it is written */
        __atomic_store_n(&next->state, 0, __ATOMIC_RELEASE);
    g_convInSlot = false;
    /* only on the system core, where HOME Menu needs it: on core 2 (New 3DS) it cost ~30% of the
       converter's speed (5 ms frames), and on the game's core the converter is lowest anyway */
    if (g_boosted && g_convCores[g_convActive] == 1)
        svcSleepThread(BOOST_YIELD_US * 1000ull);
}

/*
 * Old 3DS: two converters at once (g_dual), one on the system core and one on the game's core at
 * the lowest priority, where it takes only the time the game leaves idle. One converter at a time
 * (a probe picked the core) stored 54 frames in 3 s on the system core and 151 on the game's in
 * Mario Kart 7 (O3DS 2026-11-30): together they have time for both screens at 30, where one fell
 * short in busy scenes (28.5 / 24.8 a second recorded, the pacer cutting frames).
 * Each takes the oldest frame of a screen nobody encodes (a screen's frames stay in order: each is
 * a delta of the one before), with its room in the ring held at once; it encodes into a staging
 * buffer of its own, and the packer (system core) copies the stages into the ring in the order
 * they were taken, with the audio. The game's-core one ("the helper") steps aside for HELPER_REST_US
 * when the game leaves it too little: a frame it holds keeps the ones after it from the ring.
 */
#define HELPER_SLOW_US  60000u     /* a frame this slow on the game's core (and 3x the system core's) */
#define HELPER_REST_US  10000000ull
static bool g_dual;                /* this recording: two converters */
static LightLock g_claimLock;
static volatile bool g_scBusy[2];  /* a converter encodes this screen */
static volatile u32 g_dualIn;      /* converters inside a frame (StopRecording waits) */
static u32 g_dualFrames[2], g_helperRests, g_helperSlowN;
static u32 g_dualAvgUs[2];         /* each converter's time a frame (a running average) */
static volatile bool g_dualBusy[2]; /* each converter encoding a frame now */
static u64 g_helperRestUntil;      /* ticks */

static bool ConvIn(void) { return g_convInSlot || __atomic_load_n(&g_dualIn, __ATOMIC_ACQUIRE) != 0; }

/* A recording's end: the converters back to one at a time, none inside a round (the stages and
   the slots are given back next). */
static void DualOff(void)
{
    if (!g_dual)
        return;
    g_dual = false;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    for (u32 i = 0; i < 2000 && __atomic_load_n(&g_dualIn, __ATOMIC_ACQUIRE); i++)
        svcSleepThread(5 * 1000 * 1000);
    if (g_dualFrames[0] + g_dualFrames[1])
        Log("converters: %lu frames on the system core (%lu us on average), %lu on the game's (%lu us), the game's one "
            "stepped aside %lu times",
            g_dualFrames[0], g_dualAvgUs[0], g_dualFrames[1], g_dualAvgUs[1], g_helperRests);
}

/* One round of converter `id` (0 system core, 1 game's core) with g_dual: a wait, or one frame. */
static void ConverterStepDual(u32 id)
{
    if (g_convHold)
    {
        svcSleepThread(2 * 1000 * 1000);
        return;
    }
    const bool helper = id != 0;
    if (helper && Ticks() < g_helperRestUntil)
    {
        svcSleepThread(5 * 1000 * 1000);
        return;
    }
    __atomic_add_fetch(&g_dualIn, 1u, __ATOMIC_SEQ_CST);
    if (g_convHold || !g_dual)
    {
        __atomic_sub_fetch(&g_dualIn, 1u, __ATOMIC_SEQ_CST);
        return;
    }
    Slot *next = NULL;
    Stage *st = NULL;
    u32 room = 0, ready = 0;
    bool running = false, wait = false, dropped = false;
    LightLock_Lock(&g_claimLock);
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
    {
        Slot *s = &g_slots[i];
        running |= s->state == 1;
        if (s->state != 2 || s->claimed || g_scBusy[s->screen & 1u])
            continue;
        ready++;
        if (!next || s->startTick < next->startTick || (s->startTick == next->startTick && s->screen != SecondScreen()))
            next = s;
    }
    /* the faster converter leads (each one's average time a frame; the system core's at first): the
       other takes a frame only while the leader is busy or more frames wait. MK7 on an O3DS keeps
       the system core busy: 31.5 ms a frame there, 7.8 on the game's (2026-12-01). */
    const u32 me = helper ? 1u : 0u;
    const u32 lead = g_dualAvgUs[1] && g_dualFrames[1] >= 8u && g_dualAvgUs[1] < g_dualAvgUs[0] &&
                     Ticks() >= g_helperRestUntil ? 1u : 0u;
    if (next && me != lead && !g_dualBusy[lead] && ready < 2u)
        next = NULL;
    if (next && g_stHead - g_stTail >= g_stageN)
    {
        next = NULL;   /* every stage taken: the packer first */
        wait = true;
    }
    if (next)
    {
        const int sc = next->screen & 1;
        const u32 words = (sc == 0 ? 400u : 320u) * 240u;
        const u32 maxLen = g_prev[sc] ? ((u32)codec_xr32_max_size(words) + 15u) & ~15u
                                      : ((u32)codec_c420_size(sc == 0 ? 400u : 320u, 240u) + 15u) & ~15u;
        const u32 need = sizeof(R3dRecHeader) + maxLen;
        room = g_ringOver ? need : 2u * need;
        if (RingFree() < room + (g_audioReserve ? g_audioReserveBytes : 0u))
        {
            Drop(DROP_RING, sc, 0);   /* SD behind: as EncodeSlot (the reference stays the last stored) */
            if (!ShotKeep(next))
                __atomic_store_n(&next->state, 0, __ATOMIC_RELEASE);
            next = NULL;
            dropped = true;
        }
        else
        {
            __atomic_add_fetch(&g_reserved, room, __ATOMIC_SEQ_CST);
            st = &g_stage[g_stHead % g_stageN];
            st->ready = 0;
            st->reserve = room;
            __atomic_store_n(&g_stHead, g_stHead + 1, __ATOMIC_RELEASE);
            next->claimed = 1;
            g_scBusy[sc] = true;
            g_dualBusy[me] = true;
        }
    }
    LightLock_Unlock(&g_claimLock);
    if (!next)
    {
        __atomic_sub_fetch(&g_dualIn, 1u, __ATOMIC_SEQ_CST);
        if (dropped)
            return;
        if (wait)
        {
            LightEvent_Signal(&g_packEvent);
            svcSleepThread(1000 * 1000);
        }
        else if (running || helper)
            svcSleepThread(helper ? 2 * 1000 * 1000 : 300 * 1000);
        else
            LightEvent_WaitTimeout(&g_convEvent, 100ull * 1000 * 1000);
        return;
    }
    const int sc = next->screen & 1;
    const u32 cols = sc == 0 ? 400u : 320u;
    svcInvalidateProcessDataCache(CUR_PROCESS_HANDLE, (u32)next->buf, next->size);
    const u64 t0 = Ticks();
    const u32 waited = TicksToUs(t0 - next->startTick);
    g_waitUs[sc] += waited;
    g_waitN[sc]++;
    if (waited > g_waitMaxUs[sc])
        g_waitMaxUs[sc] = waited;
    u32 fmt = next->fmt;
    if (next->wide)
    {
        g_wideStride = next->stride;   /* the top screen only */
        fmt |= WIDE_FMT;
    }
    const u32 words = cols * 240u;
    const u32 maxLen = g_prev[sc] ? ((u32)codec_xr32_max_size(words) + 15u) & ~15u
                                  : ((u32)codec_c420_size(cols, 240u) + 15u) & ~15u;
    R3dRecHeader hd = { R3D_MAGIC_YFRAME, 0, next->timeUs, (u8)sc, (u8)next->fmt, (u16)cols };
    u32 magic = 0;
    bool key = false;
    hd.len = EncodeFrame(sc, next->buf, fmt, cols, next->stride, st->buf, maxLen, &magic, &key, ready >= 3u);
    hd.magic = magic;
    hd.screen = (u8)(sc | (key ? R3D_SCREEN_KEY : 0));
    st->h = hd;
    /* the room held to what the record takes */
    const u32 rec = sizeof(R3dRecHeader) + ((hd.len + 15u) & ~15u), used = g_ringOver ? rec : 2u * rec;
    if (used < st->reserve)
    {
        __atomic_sub_fetch(&g_reserved, st->reserve - used, __ATOMIC_SEQ_CST);
        st->reserve = used;
    }
    const u32 us = TicksToUs(Ticks() - t0);
    const int codec = magic == R3D_MAGIC_CFRAME && hd.len ? 1 : magic == R3D_MAGIC_YFRAME ? 0 : 2;
    if (codec < 2)
    {
        __atomic_add_fetch(&g_codecUs[codec][sc], us, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_codecN[codec][sc], 1u, __ATOMIC_RELAXED);
    }
    if (us > g_encodeMaxUs[sc])
        g_encodeMaxUs[sc] = us;
    g_encodeSlow[sc] += us > 1000000u / 30u;
    g_encodeSumUs[sc] += us;
    g_dualFrames[id ? 1 : 0]++;
    g_dualAvgUs[id ? 1 : 0] = g_dualAvgUs[id ? 1 : 0] ? (g_dualAvgUs[id ? 1 : 0] * 7u + us) / 8u : us;
    __atomic_store_n(&st->ready, 1u, __ATOMIC_RELEASE);
    LightEvent_Signal(&g_packEvent);
    LightLock_Lock(&g_claimLock);
    next->claimed = 0;
    g_scBusy[sc] = false;
    g_dualBusy[me] = false;
    if (!ShotKeep(next))
        __atomic_store_n(&next->state, 0, __ATOMIC_RELEASE);
    LightLock_Unlock(&g_claimLock);
    __atomic_sub_fetch(&g_dualIn, 1u, __ATOMIC_SEQ_CST);
    if (helper)
    {
        /* the game leaves the helper too little: its frames hold up the system core's in the ring */
        const u32 sysUs = g_dualAvgUs[0] ? g_dualAvgUs[0] : us;
        g_helperSlowN = us > HELPER_SLOW_US && us > 3u * sysUs ? g_helperSlowN + 1u : 0u;
        if (g_helperSlowN >= 2u)
        {
            g_helperSlowN = 0;
            g_helperRests++;
            g_helperRestUntil = Ticks() + HELPER_REST_US * (SYSCLOCK_ARM11 / 1000000u);
        }
    }
    else if (g_boosted)
        svcSleepThread(BOOST_YIELD_US * 1000ull);
    LightEvent_Signal(&g_convEvent);   /* the other converter: a screen is free again */
}

/* Only one converter thread works at a time (g_convOwner): the active one can change while a
   frame is being encoded (a New 3DS program that keeps core 2 busy: main loop). */
static volatile u32 g_convOwner;

static void ConverterMain(void *arg)
{
    const u32 id = (u32)arg;
    for (;;)
    {
        if (g_dual)
        {
            ConverterStepDual(id);
            continue;
        }
        if (g_convActive != id)
        {
            svcSleepThread(20 * 1000 * 1000);
            continue;
        }
        u32 nobody = 0;
        if (!__atomic_compare_exchange_n(&g_convOwner, &nobody, id + 1u, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
        {
            svcSleepThread(1000 * 1000);   /* the other thread finishes its round */
            continue;
        }
        if (g_convActive == id)
            ConverterStep();
        __atomic_store_n(&g_convOwner, 0u, __ATOMIC_SEQ_CST);
    }
}

/* Packer thread (system core, lowest priority): staged frames and queued audio into the ring. */
static void PackerMain(void *arg)
{
    const u32 id = (u32)arg;
    for (;;)
    {
        if (g_packActive != id)
        {
            svcSleepThread(20 * 1000 * 1000);
            continue;
        }
        if (!PackerOn())
        {
            LightEvent_WaitTimeout(&g_packEvent, 100ull * 1000 * 1000);
            continue;
        }
        DrainAudio();
        if (g_stTail != __atomic_load_n(&g_stHead, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&g_stage[g_stTail % g_stageN].ready, __ATOMIC_ACQUIRE))
        {
            PackStage();
            continue;
        }
        LightEvent_WaitTimeout(&g_packEvent, 10ull * 1000 * 1000);   /* audio comes every ~5 ms: 16 queued wake it */
    }
}

/* ------------------------------------------------------------------ capture */

static bool SlotsIdle(void)
{
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
        if (g_slots[i].state)
            return false;
    return true;
}

static bool EnsureSlots(int sc, u32 size)
{
    const u32 slotSize = (size + 0xFFFu) & ~0xFFFu;   /* page-aligned DMA destinations */
    u32 n = slotSize ? g_arenaCap[sc] / slotSize : 0;
    if (n > MAX_SLOTS)
        n = MAX_SLOTS;
    const bool fits = g_slotCount[sc] && size <= g_slotSize[sc];
    /* Frames got smaller (a recording started in HOME Menu, BGR8, then a game in RGB565): the
       slots are laid out again for more of them once none is in use; until then the larger ones
       do (5 instead of 6 of the top screen's stayed for the whole recording before). */
    if (fits && n <= g_slotCount[sc])
        return true;
    for (u32 i = 0; i < g_slotCount[sc]; i++)
        if (g_slots[sc * MAX_SLOTS + i].state)
            return fits;
    if (!n)
        return false;
    for (u32 i = 0; i < MAX_SLOTS; i++)
    {
        Slot *s = &g_slots[sc * MAX_SLOTS + i];
        s->buf = i < n ? g_arena[sc] + i * slotSize : NULL;
        s->cap = i < n ? slotSize : 0;
    }
    g_slotSize[sc] = slotSize;
    g_slotCount[sc] = n;
    return true;
}

static u32 BusySlots(int sc)
{
    u32 n = 0;
    for (u32 i = 0; i < g_slotCount[sc]; i++)
        n += g_slots[sc * MAX_SLOTS + i].state != 0;
    return n;
}

/* Programs that run in the APPLICATION memory region and draw into it: games (00040000), system
   applications such as System Settings, Camera, eShop, Mii Maker (00040010) and demos (00040002). */
static bool IsAppTitle(u64 tid)
{
    const u32 hi = (u32)(tid >> 32);
    return hi == 0x00040000u || hi == 0x00040010u || hi == 0x00040002u;
}

static bool FindApp(void)
{
    g_appPid = 0;
    g_appBase = 0;
    u32 pids[64];
    s32 n = 0;
    if (R_FAILED(svcGetProcessList(&n, pids, 64)))
        return false;
    for (s32 i = n - 1; i >= 0; i--)
    {
        if (pids[i] == g_ownPid)
            continue;
        Handle h = 0;
        if (R_FAILED(svcOpenProcess(&h, pids[i])))
            continue;
        s64 tid = 0;
        const bool isApp = R_SUCCEEDED(svcGetProcessInfo(&tid, h, 0x10001)) && IsAppTitle((u64)tid);
        svcCloseHandle(h);
        if (isApp)
        {
            g_appPid = pids[i];
            static u32 lastPid;
            if (g_recording && pids[i] != lastPid)   /* diagnostics: which process the FCRAM frames come from */
                Log("app for FCRAM frames: pid %lu title %016llX", pids[i], (u64)tid);
            lastPid = pids[i];
            return true;
        }
    }
    return false;
}

/* Frames skipped because their buffer is not the application's (an applet's, a plugin's menu):
   logged once per buffer address in a recording, the rest counted into the "video drops" line.
   Logged once per MB before, two buffers taking turns logged every frame: 445 lines in a batch of
   field logs (2026-11-20), the rest of the log pushed out. */
#define SKIP_LOGGED_MAX 8u
static u32 g_skipLogged[SKIP_LOGGED_MAX], g_skipLoggedN;
static u32 g_notAppSkips;   /* frames not taken: not the application's memory */
static u32 g_ctrpfFrames;   /* frames read from a CTRPluginFramework menu's buffers */
static PaBackoff g_paBackoff;   /* buffers the kernel refused a DMA from, left alone a moment */
static bool SkipFirstSeen(u32 pa)
{
    g_notAppSkips++;
    for (u32 i = 0; i < g_skipLoggedN; i++)
        if (g_skipLogged[i] == pa)
            return false;
    if (g_skipLoggedN >= SKIP_LOGGED_MAX)
        return false;
    g_skipLogged[g_skipLoggedN++] = pa;
    return true;
}

/* VRAM framebuffers (HOME, applets, some games): our own VRAM mapping. FCRAM
   framebuffers: the running application at its linear mapping. The process
   handle is opened per DMA and closed at once (never keep an app alive). */
/* Every page of [va, va + size) is mapped in `proc` and readable. A DMA from memory that is not
   (a framebuffer address that belongs to another process, a range running past the end of a
   buffer) is refused by the kernel at best (D04007F0, Wario Land) and took the kernel down with
   a panic at worst (O3DS 2026-11-07, rec3ds on core 1, a 288000-byte top-screen DMA). */
static bool RangeReadable(Handle proc, u32 va, u32 size)
{
    const u32 end = va + size;
    if (end < va)
        return false;
    for (u32 at = va, i = 0; at < end; i++)
    {
        MemInfo mi;
        PageInfo pi;
        if (i >= 8 || R_FAILED(svcQueryProcessMemory(&mi, &pi, proc, at)))
            return false;
        if (mi.state == MEMSTATE_FREE || mi.state == MEMSTATE_RESERVED || !(mi.perm & MEMPERM_READ) ||
            mi.base_addr + mi.size <= at)
            return false;
        at = mi.base_addr + mi.size;
    }
    return true;
}

/* Which CTRPF buffer a screen shows (front.h ctrpf_pick), for the game g_ctrpfPid. Luma's
   GET_PA_FROM_VA is not asked at all any more: it walks the game's page tables without a lock and
   took the kernel down while the plugin changed the game's memory, asked on every frame, then on
   every flip, then once per game (O3DS 2026-11-22 twice; 2026-11-23: R + SELECT stopped the
   recording and opened the plugin's menu, the Replay buffer started again on it, the first look
   asked Luma, and an imprecise abort hit i2c on core 1). */
static CtrpfPick g_ctrpfPick;
static u32 g_ctrpfPid;

/* A frame of a CTRPluginFramework menu (front.h ctrpf_display_layout): read from the plugin's own
   buffer in the game, at CTRPF_VA (which of the two: ctrpf_pick).
   Anything else: not read (DEAD0026). */
static Result CtrpfDma(Handle *dma, u8 *dst, int sc, u32 pa, u32 fmt, u32 stride, u32 size, DmaConfig *cfg)
{
    if (!g_cfg.ctrpf || !ctrpf_display_layout(sc, fmt, stride, size))
        return (Result)0xDEAD0026;
    if (!g_appPid && !FindApp())
        return (Result)0xDEAD0026;
    sc = sc ? 1 : 0;
    if (g_ctrpfPid != g_appPid)
        memset(&g_ctrpfPick, 0, sizeof(g_ctrpfPick)), g_ctrpfPid = g_appPid;
    Handle app = 0;
    if (R_FAILED(svcOpenProcess(&app, g_appPid)))
        return (Result)0xDEAD0026;
    Result rc = (Result)0xDEAD0026;
    const u32 va = ctrpf_display_buffer(sc, ctrpf_pick(&g_ctrpfPick, sc, pa));
    if (RangeReadable(app, va, size))   /* svcQueryProcessMemory: the kernel's own, locked look */
    {
        rc = svcStartInterProcessDma(dma, CUR_PROCESS_HANDLE, (u32)dst, app, va, size, cfg);
        if (R_SUCCEEDED(rc) && g_recording && g_ctrpfFrames++ == 0)
            Log("%s screen: a CTRPluginFramework menu, read from its buffer at %08lX (pa %08lX)", sc ? "bottom" : "top", va, pa);
    }
    svcCloseHandle(app);
    return rc;
}

static Result StartFrameDma(Handle *dma, u8 *dst, int sc, u32 pa, u32 fmt, u32 stride, u32 size)
{
    DmaConfig cfg;
    dmaConfigInitDefault(&cfg);
    cfg.flags = 0;
    if (pa >= VRAM_PA && pa + size <= VRAM_PA + VRAM_SIZE)
        return svcStartInterProcessDma(dma, CUR_PROCESS_HANDLE, (u32)dst, CUR_PROCESS_HANDLE, VRAM_VA + (pa - VRAM_PA),
                                       size, &cfg);
    if (pa < 0x20000000u || pa >= 0x30000000u)
        return (Result)0xDEAD0020;
    /* only the application's own FCRAM (APPLICATION region: kernel config page APPMEMALLOC); an
       applet's or HOME Menu's framebuffer there is not the application's to read */
    const u32 appEnd = app_region_end(*(const volatile u8 *)0x1FF80030, *(const volatile u32 *)0x1FF80040);
    if (pa + size > appEnd || pa + size < pa)
    {
        const Result menu = CtrpfDma(dma, dst, sc, pa, fmt, stride, size, &cfg);
        if (R_SUCCEEDED(menu))
            return menu;
        if (g_recording && SkipFirstSeen(pa))
            Log("FCRAM frame at pa %08lX size %lu outside the application's memory (ends %08lX): skipped", pa, size,
                appEnd);
        return (Result)0xDEAD0023;
    }
    /* after a refused DMA this buffer is left alone a moment (front.h pa_backoff_*) */
    if (pa_backoff_active(&g_paBackoff, pa, Ticks()))
        return (Result)0xDEAD0024;
    if (!g_appPid && !FindApp())
    {
        static bool logged;
        if (g_recording && !logged)
            Log("FCRAM frame at pa %08lX but no application process found", pa);
        logged = true;
        return (Result)0xDEAD0021;
    }
    Handle app = 0;
    if (R_FAILED(svcOpenProcess(&app, g_appPid)) && (!FindApp() || R_FAILED(svcOpenProcess(&app, g_appPid))))
        return (Result)0xDEAD0021;
    static const u32 bases[2] = { 0x14000000u, 0x30000000u };
    Result rc = (Result)0xDEAD0022;
    for (u32 i = 0; i < 2; i++)
    {
        const u32 base = g_appBase ? g_appBase : bases[i];
        const u32 va = base + (pa - 0x20000000u);
        rc = RangeReadable(app, va, size)
                 ? svcStartInterProcessDma(dma, CUR_PROCESS_HANDLE, (u32)dst, app, va, size, &cfg)
                 : (Result)0xDEAD0025;   /* not mapped there: not this base, or not the app's buffer */
        if (R_SUCCEEDED(rc))
        {
            g_appBase = base;
            break;
        }
        if (g_appBase)
            break;
    }
    svcCloseHandle(app);
    if (rc == (Result)0xDEAD0025)
    {
        /* a CTRPluginFramework menu inside the APPLICATION region (a New 3DS) */
        const Result menu = CtrpfDma(dma, dst, sc, pa, fmt, stride, size, &cfg);
        if (R_SUCCEEDED(menu))
            return menu;
        /* this buffer is not mapped where the application's frames are: skipped, nothing reset
           (Wario Land's bottom screen, O3DS 2026-11-07); logged once per buffer (SkipFirstSeen) */
        if (g_recording && SkipFirstSeen(pa))
            Log("FCRAM frame at pa %08lX size %lu not mapped in pid %lu at base %08lX: skipped", pa, size, g_appPid,
                g_appBase);
        return rc;
    }
    static u32 lastPid, lastBase;
    static Result lastRc;
    if (g_recording && (g_appPid != lastPid || g_appBase != lastBase || (R_FAILED(rc) && rc != lastRc)))
        Log("FCRAM frame DMA: pid %lu base %08lX pa %08lX size %lu rc %08lX", g_appPid, g_appBase, pa, size, (u32)rc);
    lastPid = g_appPid;
    lastBase = g_appBase;
    lastRc = rc;
    if (R_FAILED(rc))
    {
        g_appPid = g_appBase = 0;
        pa_backoff_set(&g_paBackoff, pa, Ticks() + SYSCLOCK_ARM11 / 2);   /* 0.5 s, this buffer */
    }
    return rc;
}

static u32 Bpp(u32 fmt)
{
    switch (fmt & 7u) { case 0: return 4; case 1: return 3; default: return 2; }
}

/* DMAs running at once, both screens (handles open: each holds a DMA channel; the ARM11 has 8).
   With the converter starved (the game's core busy while a game loads), both screens filled every
   slot with a DMA still open, and the kernel panicked in svcStartInterProcessDma starting the 6th
   of one screen (Mario Kart 7 launched from HOME while recording, O3DS 0.11.0-0.11.1, 2026-11-09;
   0.10 had let the bottom screen capture behind a busy top one). */
#define DMA_MAX_RUNNING 4u
static u32 g_dmaMaxRunning;

static u32 DmasRunning(void)
{
    u32 n = 0;
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
        n += g_slots[i].state == 1;
    return n;
}

/* What became of a frame Capture was asked for: queued; not now, the slots or DMA channels were
   busy (the swap stays pending and is tried again, see capture_trigger in front.h); not readable. */
typedef enum { CAP_QUEUED, CAP_BUSY, CAP_UNREADABLE } CapResult;

/* retry: the same swap again after CAP_BUSY; a busy slot then is not counted as one more drop */
static CapResult Capture(int sc, u32 pa, u32 fmt, u32 stride, u32 timeUs, bool isStatic, bool retry)
{
    if ((fmt & 7u) > FB_RGBA4)
        return CAP_UNREADABLE;   /* not a pixel format: a register read while the game set its screens up */
    /* the stride bounded first: a garbage register value times 400 could wrap to a small size */
    if (stride < 240 * Bpp(fmt) || stride > 240u * 4u * 2u)
        return CAP_UNREADABLE;
    /* nor an unaligned one: the encoders read whole words at column starts (a data abort) */
    if (stride & 7u)
        return CAP_UNREADABLE;
    /* the top screen's 800 px mode: neither "normal 2D" (bit 6) nor 3D (bit 5) in its format
       register (as Rosalina's screenshots read it); 800 columns, recorded as 400 (pairs averaged) */
    const bool wide = sc == 0 && (fmt & 0x60u) == 0;
    const u32 size = (sc == 0 ? (wide ? 800u : 400u) : 320u) * stride;
    if (size > g_arenaCap[sc])
        return CAP_UNREADABLE;
    if (!EnsureSlots(sc, size))
    {
        if (!retry)
            Drop(DROP_SLOTS_BUSY, sc, 0);
        return CAP_BUSY;
    }
    const u32 running = DmasRunning();
    if (running >= DMA_MAX_RUNNING)
    {
        if (!retry)
            Drop(DROP_DMA_LIMIT, sc, 0);   /* not encoded: no keyframe needed */
        return CAP_BUSY;
    }
    Slot *slot = NULL;
    for (u32 i = 0; i < g_slotCount[sc] && !slot; i++)
        if (!g_slots[sc * MAX_SLOTS + i].state)
            slot = &g_slots[sc * MAX_SLOTS + i];
    if (!slot)
    {
        if (!retry)
            Drop(DROP_NO_SLOT, sc, 0);   /* not encoded: no keyframe needed */
        return CAP_BUSY;
    }
    Handle h = 0;
    const Result rc = StartFrameDma(&h, slot->buf, sc, pa, fmt, stride, size);
    if (R_FAILED(rc))
    {
        g_dmaStartRc = rc;
        Drop(DROP_DMA_START, sc, rc);
        return CAP_UNREADABLE;
    }
    slot->dma = h;
    slot->screen = (u8)sc;
    slot->isStatic = isStatic;
    slot->fmt = fmt;
    slot->stride = stride;
    slot->wide = wide;
    slot->size = size;
    slot->timeUs = timeUs;
    slot->pa = pa;
    slot->packed = 0;
    slot->startTick = Ticks();
    __atomic_store_n(&slot->state, 1, __ATOMIC_RELEASE);
    if (running + 1 > g_dmaMaxRunning)
        g_dmaMaxRunning = running + 1;
    LightEvent_Signal(&g_convEvent);
    return CAP_QUEUED;
}

typedef struct {
    u32 lastAddr, lastSel, lastFmt, lastStride;
    u64 lastNewUs, lastCapUs;   /* last swap seen; last capture slot (taken or throttled) */
    u64 lastRealUs;             /* last frame actually captured */
    u64 modeUs;                 /* when its mode (format, stride, VRAM / FCRAM) last changed */
    bool vram;
    bool hasCap;
    u8 throttleN;               /* capture slots while throttled */
    bool pend;                  /* a swap since the last capture slot that was not captured */
    bool busy;                  /* that swap's capture found the slots busy: it is tried again */
    bool precise;               /* that swap was seen within a poll of happening (lastNewUs is its time) */
    u64 swapGapUs;              /* time between the last two swaps */
    u64 swapUs;                 /* the last swap's refresh (front.h vb_swap_time): its frame's time */
    VbGrid vb;                  /* this screen's refresh grid */
    u32 swaps, swapsUs;         /* swaps seen while recording, the time they span: the game's own rate (log) */
    u64 firstSwapUs;
    u64 lastFrameUs;            /* the last captured frame's time (frames of a screen keep their order) */
    u64 nextDueUs;              /* above 30 fps (New 3DS): the next capture's time on its own grid */
} Track;
static Track g_track[2];

static bool IsVram(u32 pa) { return pa >= VRAM_PA && pa < VRAM_PA + VRAM_SIZE; }
#define THROTTLE_HARD_PCT 85u        /* ring this full: the bottom screen pauses */
/* behind a busy main screen the second one still gets a frame every second_gap_us (front.h) */
#define TORN_US           4000u       /* a swap this soon after a capture started: its DMA may read a frame being drawn */
#define POLL_EARLY_US     3000u       /* wake this long before the next capture is due */
/* No DMA from a screen this long after its mode changed: the game is setting its screens up then.
   A kernel panic (rec3ds, core 1) hit right as Mario Kart 7 moved its top screen to a new VRAM
   buffer with a new stride after a launch from HOME while recording (O3DS 0.11.0, 2026-11-09). */
#define MODE_SETTLE_US    200000u
#define VBLANK_US         16713u      /* a screen refresh (59.83 Hz) */
#define LATE_AFTER_US     3000u       /* a late capture: this long after a refresh (a swap there has been seen by then) */
#define LATE_BEFORE_US    6000u       /* and this long before the next (the DMA's time and a poll) */
#define FAST_SWAP_US      30000u      /* swaps closer than this: the game draws faster than the recording */
#define SWAP_STALE_US     150000u     /* a frame captured longer than this after its swap gets the capture's time */
static u64 g_lastPollUs;

/*
 * The pacer: when the SD card is behind, each screen keeps an even share of its frames, set from
 * how full the ring is and which way it moves, instead of the steps at 70% and 85% (THROTTLE_PCT:
 * all of the bottom screen's frames, then 2 in 3, then none, and the top at half rate, back and
 * forth; the picture's pace jumped between ~30 and ~20 frames a second). g_paceCut 0 = every frame;
 * a cut takes two thirds from the bottom screen and one third from the top, down to 3/8 and 1/2 of
 * their frames. Frames are dropped by an error-diffusion counter, so what stays is evenly spaced.
 */
#define PACE_FULL     256u
#define PACE_EVERY_US 100000u
#define PACE_CUT_MAX  384u
static u32 g_paceCut, g_paceAcc[2], g_paceFill, g_paceCutMax;
static u32 g_paceWaiting, g_paceByBacklog;   /* frames waiting for the converter at the last step; steps they decided */
static u64 g_paceUs, g_paceCutSum;
static u32 g_paceTicks;

/*
 * New 3DS, fps 45 / 60 (Settings): the rate captured now. When the card or the converter cannot keep
 * up, the pacer would thin 60 a second unevenly (frames held 1, 1, 1, 2 refreshes: a jerky picture);
 * a lower rate on the refresh grid stays even. So after FPS_DOWN_US with a quarter of the frames cut,
 * or FPS_DOWN_DROPS lost, the rate steps down for the rest of the recording: 60 -> 45 -> 30.
 */
#define FPS_DOWN_US    2000000ull
#define FPS_DOWN_DROPS 8u
static u32 g_fpsCap;            /* the rate taken now (g_cfg.fps at the start) */
static u64 g_fpsBadSince;       /* since when it has been behind (0: it is not) */
static u32 g_fpsDrops;          /* g_dropped when that began */
static u32 g_fpsLowered;        /* steps down in this recording */

static void FpsStepDown(u64 nowUs)
{
    if (g_fpsCap <= 30u)
        return;
    const bool behind = g_paceCut >= PACE_FULL / 4u || g_dropped >= g_fpsDrops + FPS_DOWN_DROPS;
    if (!behind)
    {
        g_fpsBadSince = 0;
        g_fpsDrops = g_dropped;
        return;
    }
    if (!g_fpsBadSince)
    {
        g_fpsBadSince = nowUs ? nowUs : 1u;
        return;
    }
    if (nowUs - g_fpsBadSince < FPS_DOWN_US)
        return;
    const u32 from = g_fpsCap;
    g_fpsCap = from == 60u ? 45u : 30u;
    g_fpsLowered++;
    g_paceCut = 0;
    g_fpsBadSince = 0;
    g_fpsDrops = g_dropped;
    if (!g_replay)
        Log("fps lowered to %lu (from %lu) at %lu s: the card or the converter was behind (pacer cut %lu, %lu dropped)",
            g_fpsCap, from, (u32)(nowUs / 1000000u), g_paceCut, g_dropped);
}

static u32 PaceRate(int sc)
{
    const bool both = g_cfg.top && g_cfg.bottom;
    const bool second = sc == SecondScreen();
    const u32 cut = !both ? g_paceCut / 2u : second ? g_paceCut * 2u / 3u : g_paceCut / 3u;
    const u32 most = !both || !second ? PACE_FULL / 2u : PACE_FULL * 5u / 8u;
    return PACE_FULL - (cut < most ? cut : most);
}

static void PaceUpdate(u64 nowUs, u32 fill)
{
    /* a small ring fills sooner: the plugin's 768 KB one in ~150 ms, and 179 frames found it full
       with a step every 100 ms (Smash, O3DS 0.12.2, 2026-11-12) */
    const u32 every = g_ringSize >= 8u * MB ? PACE_EVERY_US : PACE_EVERY_US / 100u * (g_ringSize / (8u * MB / 100u) + 1u);
    if (nowUs - g_paceUs < (every < 10000u ? 10000u : every))
        return;
    g_paceUs = nowUs;
    u32 pct = fill / (g_ringSize / 100u);
    bool rising = fill > g_paceFill + g_ringSize / 64u;
    g_paceFill = fill;
    if (!g_lite)
    {
        /* The converter behind (a game that leaves it little of the processor) counts like a card
           that is behind: frames waiting to be encoded are thinned out evenly, the bottom screen's
           first, where they used to be lost in runs once every slot was taken ("no free slot": 169
           in 37 s of Yo-kai Watch with an empty ring, O3DS 2026-11-14). Eight waiting frames are as
           bad as a full ring. Not in the small-memory profiles (two slots a screen: measured there
           before it is changed). */
        u32 waiting = 0;
        for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
            waiting += g_slots[i].state == 2;
        const u32 backlog = waiting >= 8u ? 100u : waiting * 100u / 8u;
        if (backlog > pct)
        {
            pct = backlog;
            rising = waiting > g_paceWaiting;
            g_paceByBacklog++;
        }
        g_paceWaiting = waiting;
    }
    const s32 step = pct > 80u ? 48 : pct > 65u ? 24 : pct > 45u && rising ? 12 : pct < 30u ? -12 : pct < 50u && !rising ? -4 : 0;
    const s32 cut = (s32)g_paceCut + step;
    g_paceCut = cut < 0 ? 0u : cut > (s32)PACE_CUT_MAX ? PACE_CUT_MAX : (u32)cut;
    if (g_paceCut > g_paceCutMax)
        g_paceCutMax = g_paceCut;
    g_paceCutSum += g_paceCut;
    g_paceTicks++;
    FpsStepDown(nowUs);
}

/* Whether this capture of the screen is kept. */
static bool PaceTake(int sc)
{
    g_paceAcc[sc] += PaceRate(sc);
    if (g_paceAcc[sc] < PACE_FULL)
        return false;
    g_paceAcc[sc] -= PACE_FULL;
    return true;
}

static bool FrontQuiet(void);
static bool IsNew3ds(void);
/* launch_hold (front.h front_hold_fcram): a test key, off unless config.ini says on */
static bool LaunchHold(void)
{
    return g_cfg.launchHold == 1;
}
static u32 g_launchHeld;   /* captures not taken: a program was starting (launch_hold) */
static u32 g_unsettled;    /* captures not taken: both screens at one FCRAM address */
static u32 g_bottomGap;    /* second-screen captures left for a busy main screen (second_gap_us) */

/* Captures the screens that swapped (or a still VRAM one now and then). Returns how long the main
   loop may sleep: until shortly before the next capture is due, polling every POLL_REC_US from
   then on so a swap is caught within ~2 ms (the frame stays put until the game's next swap). */
static u32 PollScreens(void)
{
    const u64 nowUs = TicksToUs64(Ticks() - g_recStartTick);
    /* a program starting: nothing from its memory until it has loaded (front.h) */
    const bool hold = LaunchHold() && FrontQuiet();
    static bool wasHeld;
    if (hold != wasHeld)
    {
        if (hold)
            g_appPid = g_appBase = 0;   /* the process to read from is looked up again afterwards */
        if (!g_replay)
            Log(hold ? "a program starts: no frames from the application's memory until it has loaded (%lu s)"
                     : "the program has loaded: frames from its memory again (%lu s)",
                (u32)(nowUs / 1000000u));
        wasHeld = hold;
    }
    /* both screens at one FCRAM address: the game is setting them up (front.h) */
    u32 curPa[2];
    for (int sc = 0; sc < 2; sc++)
        curPa[sc] = (REG32(PDC_VA(sc) + 0x78) & 1u) ? REG32(PDC_VA(sc) + 0x6C) : REG32(PDC_VA(sc) + 0x68);
    const bool unsettled = screens_unsettled(curPa[0], IsVram(curPa[0]), curPa[1], IsVram(curPa[1]));
    {
        static bool wasUnsettled;
        if (unsettled && !wasUnsettled && !g_replay)
            Log("both screens at FCRAM pa %08lX: not read until they differ (%lu s)", curPa[0], (u32)(nowUs / 1000000u));
        wasUnsettled = unsettled;
    }
    /* the bottom screen at its own, lower rate when both are recorded (bottom_fps): a still menu
       there takes no DMA and no encoding the top screen could use (issue #18) */
    /* (main_screen=bottom: the top one is the second, at that rate) */
    const bool bothScreens = g_cfg.top && g_cfg.bottom;
    const int second = SecondScreen();
    const u32 fpsNow = g_fpsCap ? g_fpsCap : g_cfg.fps;
    const u32 bottomFps = bothScreens && g_cfg.bottomFps && g_cfg.bottomFps < fpsNow ? g_cfg.bottomFps : fpsNow;
    const u32 fill = RingFill();
    u64 wakeUs = nowUs + 20000u;
    if (g_paced)
        PaceUpdate(nowUs, fill);
    for (int sc = 0; sc < 2; sc++)
    {
        if (sc == 0 ? !g_cfg.top : !g_cfg.bottom)
            continue;
        const u32 base = PDC_VA(sc);
        const u32 a = REG32(base + 0x68), b = REG32(base + 0x6C);
        const u32 fmt = REG32(base + 0x70), sel = REG32(base + 0x78) & 1u, stride = REG32(base + 0x90);
        const u32 cur = sel ? b : a;
        Track *t = &g_track[sc];
        const u32 fps = sc == second ? bottomFps : fpsNow;
        const u32 gapUs = 1000000u / fps - (fps > 12u ? 8000u : 0u);   /* 30 fps -> 25 ms: tolerates 60 Hz jitter */
        const bool modeChanged = fmt != t->lastFmt || stride != t->lastStride || IsVram(cur) != t->vram;
        if (modeChanged)   /* a mode change (800 px, 3D, a program's own) */
        {
            t->lastFmt = fmt;
            t->lastStride = stride;
            t->vram = IsVram(cur);
            t->modeUs = nowUs;
            if (!g_replay)   /* the buffer runs for hours: the log's lines are for recordings */
                Log("%s screen: format %03lX stride %lu at %s pa %08lX, %lu s", sc ? "bottom" : "top", fmt, stride,
                    IsVram(cur) ? "VRAM" : "FCRAM", cur, (u32)(nowUs / 1000000u));
        }
        /* a new mode on the same buffer is a new picture too (taken once it has settled) */
        const bool isNew = modeChanged || cur != t->lastAddr || sel != t->lastSel;
        if (isNew)
        {
            if (t->hasCap && nowUs - t->lastRealUs < TORN_US)
                g_torn[sc]++;
            t->lastAddr = cur;
            t->lastSel = sel;
            t->swapGapUs = nowUs - t->lastNewUs;
            t->lastNewUs = nowUs;
            t->pend = true;
            t->busy = false;
            t->precise = nowUs - g_lastPollUs <= POLL_REC_US * 3u / 2u;
            t->swapUs = vb_swap_time(&t->vb, nowUs, t->precise);
            if (!modeChanged)
            {
                if (!t->swaps++)
                    t->firstSwapUs = t->swapUs;
                t->swapsUs = (u32)(t->swapUs - t->firstSwapUs);
            }
            if (sc == 0 && !IsVram(cur))
            {
                g_appSwapUs = nowUs;
                g_appSwapSeen = true;
            }
        }
        /* above 30 a second (New 3DS): a capture grid of its own, a swap taken from half a refresh
           before its point; 45 of a 60 fps game: 3 swaps of 4, evenly (the gap alone took them all) */
        const u64 dueUs = !t->hasCap ? nowUs : fps > 30u ? (t->nextDueUs > VBLANK_US / 2u ? t->nextDueUs - VBLANK_US / 2u : 0u)
                                                          : t->lastCapUs + gapUs;
        if (dueUs < wakeUs + POLL_EARLY_US)
            wakeUs = dueUs > POLL_EARLY_US ? dueUs - POLL_EARLY_US : 0;
        const bool due = !t->hasCap || nowUs >= dueUs;
        /* A screen that does not swap is re-captured every STATIC_GAP_US, but only from VRAM:
           re-reading an application's FCRAM framebuffer kept a closing app alive, and the next
           launch waited until the recording stopped (Homebrew Launcher -> 3DS Recorder, O3DS
           2026-11-03). A still FCRAM picture just stays the last frame in the video. */
        const bool isStatic = !isNew && IsVram(cur) && (!t->hasCap || nowUs - t->lastCapUs >= (gapUs > STATIC_GAP_US ? gapUs : STATIC_GAP_US)) &&
                              nowUs - t->lastNewUs >= STATIC_GAP_US;
        /* A game drawing faster than the recording but slower than 60 (Monster Hunter 4 on a New
           3DS, ~45 a second): every other swap came under gapUs after a capture and was let go, and
           the one after it was waited for, so the recording had 22-27 pictures a second with nothing
           dropped (New 3DS 0.12.5, 2026-11-12). Such a swap's picture is still on the screen: it is
           taken once a whole frame time has passed since the last capture. Games swap at a screen
           refresh, so it is taken only in the middle between two refreshes (counted from the swap):
           a DMA started just before the next swap would read a buffer the game draws into again. */
        const u32 phase = (u32)((nowUs - t->lastNewUs) % VBLANK_US);
        const bool late = !isNew && t->pend && t->precise && t->hasCap && nowUs - t->lastCapUs >= 1000000u / fps &&
                          phase >= LATE_AFTER_US && phase <= VBLANK_US - LATE_BEFORE_US;
        if (!(due && capture_trigger(isNew, isStatic, late, t->pend, nowUs - t->lastNewUs, STATIC_GAP_US)))
            continue;
        if (t->hasCap && nowUs - t->modeUs < MODE_SETTLE_US)
            continue;   /* the screen's mode just changed: let it settle */
        /* not taken, still due: the first capture after them is at once (no lastCapUs, no pend change) */
        if (front_hold_fcram(hold, true, IsVram(cur)))
        {
            g_launchHeld++;
            continue;
        }
        if (unsettled)
        {
            g_unsettled++;
            continue;
        }
        /* the frame's time: the refresh its swap showed at (a late or retried capture as well), not
           this poll's; a still screen's re-capture has no swap: now */
        /* (a swap left waiting longer, through a mode's settling, a launch or both screens at one
           address, is stamped now: its refresh would lie behind frames already stored) */
        u64 frameUs = (isNew || t->pend) && t->swapUs && nowUs - t->swapUs <= SWAP_STALE_US ? t->swapUs : nowUs;
        if (t->hasCap && frameUs <= t->lastFrameUs)
            frameUs = t->lastFrameUs + 1u;
        if (fps > 30u)
        {
            const u64 period = 1000000u / fps;
            t->nextDueUs = t->hasCap && t->nextDueUs + period + period >= nowUs ? t->nextDueUs + period : nowUs + period;
        }
        t->lastCapUs = nowUs;
        t->hasCap = true;
        const bool retry = t->busy && !isNew;
        t->pend = false;
        t->busy = false;
        /* a bottom screen already at its own low rate (bottom_fps) gives up no more frames when the
           card is behind, only when the ring is nearly full: it costs little, and 5 fps would become 2 */
        const bool lowBottom = sc == second && bottomFps < fpsNow;
        if (g_paced)
        {
            if (!lowBottom && !PaceTake(sc))
            {
                g_throttled++;
                continue;
            }
        }
        else if (fill > g_ringSize / 100u * THROTTLE_PCT)
        {
            /* SD behind (no random losses, no forced keyframes): with both screens the bottom drops
               to g_bottomKeep of its rate first and the top stays at full rate; the top halves only
               when the ring is nearly full, and the bottom pauses then. Before: the bottom paused at
               once (games played on it, New Love Plus+, stuttered: Reddit 2026-11-09), then both at
               half rate (the top lost ~5 fps in Mario Kart 7); the top went from ~19 to ~25 fps this
               way (O3DS 2026-11-09). A single recorded screen runs at half rate. */
            const bool hard = fill > g_ringSize / 100u * THROTTLE_HARD_PCT;
            const bool both = g_cfg.top && g_cfg.bottom;
            const bool skip = !both               ? ++t->throttleN % 2u != 0u
                              : sc == second && lowBottom ? hard
                              : sc == second      ? hard || (g_bottomKeep == 1u ? ++t->throttleN % 2u != 0u
                                                                        : ++t->throttleN % 3u == 0u)
                              : hard && ++t->throttleN % 2u != 0u;
            if (skip)
            {
                g_throttled++;
                continue;
            }
        }
        if (second_yields(sc == second, bothScreens, BusySlots(1 - second), nowUs - t->lastRealUs, second_gap_us(g_isNew3ds)))
        {
            g_bottomGap++;
            continue;   /* the main screen first, the second keeps 10 fps (New 3DS) or 5 (Old 3DS) */
        }
        /* busy: the swap stays pending, taken at the next chance (late, or once the screen has been
           still for STATIC_GAP_US): a game that stopped drawing kept an older picture in the video
           until its next swap (from the Yu edition, Yu08083/3ds-recorder, 2026-11-21) */
        const CapResult cap = Capture(sc, cur, fmt, stride, (u32)frameUs, isStatic, retry);
        if (cap == CAP_QUEUED)
        {
            t->lastRealUs = nowUs;
            t->lastFrameUs = frameUs;
        }
        else if (cap == CAP_BUSY && !isStatic)
            t->pend = t->busy = true;
    }
    g_lastPollUs = nowUs;
    /* a game faster than the recording: every poll, so its swaps' times are known (late captures) */
    for (int sc = 0; sc < 2; sc++)
        if ((sc == 0 ? g_cfg.top : g_cfg.bottom) && g_track[sc].hasCap && g_track[sc].swapGapUs < FAST_SWAP_US)
            return POLL_REC_US;
    const u64 after = TicksToUs64(Ticks() - g_recStartTick);
    return wakeUs > after + POLL_REC_US ? (u32)(wakeUs - after) : POLL_REC_US;
}

/* C420 from BGR8 in ARM assembly (codec/source/c420_arm.s) against the C encoder, once, on a small
   synthetic picture with every case its arithmetic has: black, white (the fields saturate), pure
   channels, noise, gradients. Any difference: the C encoder for good. ~0.1 ms. */
static bool C420ArmSame(void)
{
    enum { COLS = 9, ROWS = 64, STRIDE = ROWS * 3 + 12 };   /* an odd count: the last column is left out, as in C */
    enum { SRC = COLS * STRIDE, OUTW = COLS * ROWS / 4 + 4 };
    /* from the module's own heap for the moment of the check, not .bss: SYSTEM memory is tight on an Old 3DS */
    u8 *const mem = malloc(SRC + 2 * OUTW * sizeof(u32));
    if (!mem)
        return false;   /* not checked: C */
    u8 *const src = mem;
    u32 *const a = (u32 *)(mem + SRC), *const b = a + OUTW;
    u32 seed = 7;
    for (u32 i = 0; i < SRC; i++)
    {
        seed = seed * 1103515245u + 12345u;
        const u32 c = i / STRIDE, r = i % STRIDE / 3, n = seed >> 16;
        src[i] = c == 0 ? 0 : c == 1 ? 255 : c == 2 ? (r & 1 ? 255 : 0) : c == 3 ? (u8)(i % 3 == r % 3 ? 255 : 0)
               : c == 4 ? (u8)(r * 4 + (n & 3)) : c == 5 ? (u8)(n % 3 ? 255 : n) : (u8)n;
    }
    memset(b, 0x55, OUTW * sizeof(u32));
    const size_t la = codec_c420_encode_888(src, COLS, ROWS, STRIDE, 3, (u8 *)a);
    const size_t lb = codec_c420_encode_bgr8_arm(src, COLS, ROWS, STRIDE, (u8 *)b);
    const bool same = la == lb && memcmp(a, b, la) == 0 && b[lb / 4] == 0x55555555u;
    free(mem);
    return same;
}

/* A BGR8 column to RGB565 in ARM assembly (codec/source/convert_arm.s) against the C one, once: every
   byte value in each channel's place, black, white, noise. Any difference: C for good. */
static bool ColArmSame(void)
{
    enum { ROWS = 256, SRC = ROWS * 3 * 3 };
    u8 *const mem = malloc(SRC + 2 * (ROWS + 8) * sizeof(u16));   /* the heap for the moment, as C420ArmSame */
    if (!mem)
        return false;
    u8 *const src = mem;
    u16 *const a = (u16 *)(mem + SRC), *const b = a + ROWS + 8;
    bool same = true;
    u32 seed = 3;
    for (u32 k = 0; k < 3; k++)
    {
        for (u32 i = 0; i < SRC; i++)
        {
            seed = seed * 1103515245u + 12345u;
            src[i] = k == 0 ? (u8)(i / 3 + i % 3 * 85) : k == 1 ? (seed >> 16 & 1 ? 255 : 0) : (u8)(seed >> 16);
        }
        for (u32 c = 0; c < 3; c++)
        {
            memset(b, 0x55, (ROWS + 8) * sizeof(u16));
            fb_column_to_rgb565(a, src + c * ROWS * 3, FB_BGR8, ROWS);
            fb_column_bgr8_arm(b, src + c * ROWS * 3, ROWS);
            same = same && memcmp(a, b, ROWS * 2) == 0 && b[ROWS] == 0x5555u;
        }
    }
    free(mem);
    return same;
}

/* g_c420Arm and g_colArm from the config, the console and the checks (after each
   LoadConfig, and when CodecBench finds a difference). */
static void ArmSelect(void)
{
    const bool want = g_cfg.codecArm >= 0 ? g_cfg.codecArm != 0 : !g_isNew3ds;
    static bool checked;
    if (want && !checked)   /* not run at all where it is not wanted (a New 3DS by default) */
    {
        checked = true;
        g_c420ArmBad = g_c420ArmBad || !C420ArmSame();
        g_colArmBad = g_colArmBad || !ColArmSame();
    }
    const bool wasC = g_c420Arm, wasX = g_colArm;
    g_c420Arm = want && !g_c420ArmBad;
    g_colArm = want && !g_colArmBad;
    static bool logged;
    if (!logged || wasC != g_c420Arm || wasX != g_colArm)
    {
        const char *off = g_cfg.codecArm == 0 ? "C (codec_arm=off)" : "C (New 3DS: codec_arm=on to try ARM)";
        const char *bad = "C (THE ARM CODE DIFFERS FROM C)", *arm = "ARM assembly (checked: = C)";
        Log("encoders: C420 from BGR8 %s; XR32 BGR8 columns %s", g_c420Arm ? arm : g_c420ArmBad ? bad : off, g_colArm ? arm : g_colArmBad ? bad : off);
    }
    logged = true;
}

/* The bench's conversion: the ARM column whatever g_colArm says (C where it may not run). */
static int ColumnToRgb565ArmOnly(u16 *dst, const u8 *src, u32 fmt, u32 rows)
{
    if ((fmt & 7u) == FB_BGR8 && fb_column_bgr8_arm_fits(dst, src, rows))
    {
        fb_column_bgr8_arm(dst, src, rows);
        return 1;
    }
    return fb_column_to_rgb565(dst, src, fmt & 7u, rows);
}

/* Once at start-up (HOME, nothing recording): the encoders' own speed on this console, without a
   game taking the processor, on a synthetic 3D-like frame (smooth shading with noise) against
   itself panned by one column. Checks the ARM Q565 encoder against the C one. config codec_bench=on.
   O3DS 2026-11-09 (at boot, the system core busy too): XR32 35 ms, Q565 C 90 ms, ARM 76 ms. */
static const char *CpuState(void);
static const char *g_benchWhat = "start-up";

static void CodecBench(void)
{
    const u32 cols = 400, rows = 240, words = cols * rows;
    const u32 cap = (u32)codec_xr32_max_size(words) + 16u;
    u16 *src = BigAlloc(words * 2), *prev = BigAlloc(words * 2), *ref = BigAlloc(words * 2);
    u8 *outA = BigAlloc(cap), *outB = BigAlloc(cap);
    if (!src || !prev || !ref || !outA || !outB)
    {
        BigFreeAll();
        Log("codec bench: no memory");
        return;
    }
    u32 seed = 1;
    for (u32 c = 0; c <= cols; c++)
        for (u32 r = 0; r < rows; r++)
        {
            seed = seed * 1103515245u + 12345u;
            const u32 n = (seed >> 16) % 8u < 3u ? (seed >> 20) & 3u : 0u;
            const u16 v = (u16)((((c + r * 3u) >> 3) + n) % 32u << 11 | ((c * 2u + r) >> 2) % 64u << 5 | ((r >> 3) + n) % 32u);
            if (c < cols)
                src[c * rows + r] = v;
            if (c > 0)
                ref[(c - 1) * rows + r] = v;
        }
    u32 best[7] = { ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u };
    u32 lenX = 0, lenC = 0, lenA = 0, pct = 0;
    bool bgr8Same = true;
    for (u32 k = 0; k < 3; k++)
    {
        memcpy(prev, ref, words * 2);
        u64 t0 = Ticks();
        lenX = (u32)codec_xr32_encode_strided_v(prev, (const u8 *)src, cols, rows, rows * 2, 1, 0, 1, outA);
        u64 t1 = Ticks();
        if (TicksToUs(t1 - t0) < best[0]) best[0] = TicksToUs(t1 - t0);
        t0 = Ticks();
        codec_c420_encode((const u8 *)src, cols, rows, rows * 2, outA);
        t1 = Ticks();
        if (TicksToUs(t1 - t0) < best[4]) best[4] = TicksToUs(t1 - t0);
        t0 = Ticks();
        const size_t lenB = codec_c420_encode_888((const u8 *)src, 255, rows, rows * 3, 3, outA);   /* the same memory read as BGR8 (255 columns of it) */
        t1 = Ticks();
        if (TicksToUs(t1 - t0) * 400u / 255u < best[5]) best[5] = TicksToUs(t1 - t0) * 400u / 255u;
        t0 = Ticks();
        const size_t lenBa = codec_c420_encode_bgr8_arm((const u8 *)src, 255, rows, rows * 3, outB);   /* the same in ARM assembly */
        t1 = Ticks();
        if (TicksToUs(t1 - t0) * 400u / 255u < best[6]) best[6] = TicksToUs(t1 - t0) * 400u / 255u;
        /* the bytes written: 255 columns code as 254 (column pairs), not codec_c420_size(255, rows) */
        bgr8Same = bgr8Same && lenBa == lenB && memcmp(outA, outB, lenB) == 0;
        t0 = Ticks();
        lenC = (u32)codec_q565_encode((const u8 *)src, cols, rows, rows * 2, outA, cap);
        t1 = Ticks();
        if (TicksToUs(t1 - t0) < best[1]) best[1] = TicksToUs(t1 - t0);
        t0 = Ticks();
        lenA = (u32)codec_q565_encode_arm((const u8 *)src, cols, rows, rows * 2, outB, cap);
        t1 = Ticks();
        if (TicksToUs(t1 - t0) < best[2]) best[2] = TicksToUs(t1 - t0);
        t0 = Ticks();
        pct = codec_changed_pct(ref, (const u8 *)src, cols, rows, rows * 2);
        t1 = Ticks();
        if (TicksToUs(t1 - t0) < best[3]) best[3] = TicksToUs(t1 - t0);
    }
    const bool same = lenA == lenC && memcmp(outA, outB, lenA) == 0;
    {
        /* the Huffman stage over this frame's XR32 bytes (the packer's work) */
        memcpy(prev, ref, words * 2);
        const u32 lx = (u32)codec_xr32_encode_strided_v(prev, (const u8 *)src, cols, rows, rows * 2, 1, 0, 1, outA);
        const u64 t0 = Ticks();
        const u32 lh = (u32)huff_encode(outA, lx, (u8 *)ref, words * 2);
        Log("codec bench, %s, %s: Huffman over XR32 %lu us, %lu -> %lu KB", g_benchWhat, CpuState(), TicksToUs(Ticks() - t0),
            lx / KB, lh / KB);
    }
    Log("codec bench (no game, synthetic panned frame, %lu%% changed): XR32 %lu us %lu KB; Q565 C %lu us, ARM %lu us, "
        "%lu KB (%s); C420 %lu us, from BGR8 C %lu us, ARM %lu us (scaled to 400 columns, %s); change check %lu us", pct, best[0],
        lenX / KB, best[1], best[2], lenA / KB, same ? "ARM = C" : "ARM DIFFERS FROM C", best[4], best[5], best[6],
        bgr8Same ? "ARM = C" : "ARM DIFFERS FROM C", best[3]);
    if (!bgr8Same)
    {
        g_c420ArmBad = true;
        ArmSelect();
    }
    {
        /* XR32 from BGR8 (the same memory read as BGR8, 255 columns, a key frame: every pair coded), its
           columns converted in C and in ARM assembly */
        u32 tc = ~0u, ta = ~0u;
        size_t lc = 0, la = 0;
        bool colSame = true;
        for (u32 k = 0; k < 3; k++)
        {
            u64 t0 = Ticks();
            lc = codec_xr32_encode_conv(prev, (const u8 *)src, 255, rows, rows * 3, FB_BGR8, fb_column_to_rgb565, 1, outA);
            u64 t1 = Ticks();
            if (TicksToUs(t1 - t0) < tc) tc = TicksToUs(t1 - t0);
            t0 = Ticks();
            la = codec_xr32_encode_conv(ref, (const u8 *)src, 255, rows, rows * 3, FB_BGR8, ColumnToRgb565ArmOnly, 1, outB);
            t1 = Ticks();
            if (TicksToUs(t1 - t0) < ta) ta = TicksToUs(t1 - t0);
            colSame = colSame && la == lc && memcmp(outA, outB, lc) == 0 && memcmp(prev, ref, 255u * rows * 2u) == 0;
        }
        Log("codec bench: XR32 from BGR8 (key frame, scaled to 400 columns) C %lu us, ARM columns %lu us (%s)",
            tc * 400u / 255u, ta * 400u / 255u, colSame ? "ARM = C" : "ARM DIFFERS FROM C");
        if (!colSame)
        {
            g_colArmBad = true;
            ArmSelect();
        }
    }
    if (!same)
        g_q565ArmBad = true;
    BigFreeAll();
}

/* ------------------------------------------------------------------ New 3DS test */

typedef struct {
    const char *name;
    u8 intra, c420, huff, convExtra, packExtra;
} TestVar;
/* the most telling first: a tester may make fewer recordings than there are variants */
static const TestVar TEST_VARS[] = {
    { "Q565, converter on the system core (the default so far)", 1, 0, 0, 0, 0 },
    { "Q565, converter on an extra core", 1, 0, 0, 1, 0 },
    { "Q565 + Huffman, converter and packer on extra cores", 1, 0, 1, 1, 1 },
    { "C420, converter on the system core", 0, 1, 0, 0, 0 },
    { "C420, converter on an extra core", 0, 1, 0, 1, 0 },
    { "XR32 only, converter on the system core", 0, 0, 0, 0, 0 },
    { "Q565 + Huffman, converter and packer on the system core", 1, 0, 1, 0, 0 },
};
#define TEST_VAR_COUNT (sizeof(TEST_VARS) / sizeof(TEST_VARS[0]))
static u32 g_testNext;
static const TestVar *g_testVar;   /* this recording's, NULL: not a test */
/* A step of the test that may take the console down (threads on cores 2 and 3, the benches) leaves
   a marker file while it runs; a marker found at start-up means that step did so last time, and it
   is left out from then on: the console starts normally again after one bad start. Deleting the
   markers (or the whole /3ds/recorder folder's dot files) lets the steps run again. */
#define TEST_THREADS_FS DIR_FS "/.n3ds_test_threads"
#define TEST_BENCH_FS   DIR_FS "/.n3ds_test_bench"
static bool g_testExtraCores;   /* threads may be made on cores 2 and 3 */
static bool g_core2Behind;      /* New 3DS: frames were lost with the converter on core 2: the system core for that program */
static u32 g_core2BehindPid;

static bool TestMarkerFound(const char *path)
{
    Handle f = 0;
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, path), FS_OPEN_READ, 0)))
        return false;
    FSFILE_Close(f);
    return true;
}

static void TestMarker(const char *path, bool on)
{
    const FS_Path p = fsMakePath(PATH_ASCII, path);
    FSUSER_DeleteFile(g_sd, p);
    Handle f = 0;
    if (!on || R_FAILED(FSUSER_OpenFile(&f, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
        return;
    u32 done = 0;
    FSFILE_Write(f, &done, 0, "x", 1, FS_WRITE_FLUSH);
    FSFILE_Close(f);
}

/* How much of each core is free: a thread at the lowest priority on every core counts loops for
   PROBE_MS; the counts (raw, with the processor's state) are compared between a quiet console and
   a running game. "-": no thread on that core. */
#define PROBE_MS 100u
static volatile bool g_probeStop;
static volatile u32 g_probeCount[4];

static void ProbeMain(void *arg)
{
    const u32 core = (u32)arg;
    u32 n = 0;
    while (!g_probeStop)
    {
        for (volatile u32 i = 0; i < 2000u; i++)
            ;
        n++;
    }
    g_probeCount[core] = n;
}

static void IdleProbe(const char *when)
{
    Thread t[4] = { NULL, NULL, NULL, NULL };
    const u32 cores = g_isNew3ds && g_testExtraCores ? 4u : 2u;
    g_probeStop = false;
    for (u32 c = 0; c < cores; c++)
    {
        g_probeCount[c] = 0;
        t[c] = threadCreate(ProbeMain, (void *)c, 2 * KB, 0x3F, (s32)c, false);
    }
    svcSleepThread((s64)PROBE_MS * 1000 * 1000);
    g_probeStop = true;
    char line[96];
    u32 n = 0;
    for (u32 c = 0; c < cores; c++)
    {
        if (t[c])
        {
            threadJoin(t[c], 2000ull * 1000 * 1000);
            threadFree(t[c]);
            n += (u32)snprintf(line + n, sizeof(line) - n, " core %lu: %lu,", c, g_probeCount[c]);
        }
        else
            n += (u32)snprintf(line + n, sizeof(line) - n, " core %lu: -,", c);
    }
    Log("idle probe (%s, %u ms, loops at the lowest priority):%s %s", when, PROBE_MS, line, CpuState());
}

static void BenchThread(void *arg)
{
    (void)arg;
    CodecBench();
}

/* The codec bench on one core (a thread there), or a line saying no thread could be made. */
static void BenchOnCore(s32 core, const char *what)
{
    g_benchWhat = what;
    Thread t = threadCreate(BenchThread, NULL, 16 * KB, 0x30, core, false);
    if (!t)
    {
        Log("codec bench, %s: no thread on core %ld", what, core);
        return;
    }
    threadJoin(t, 20000ull * 1000 * 1000);
    threadFree(t);
}

static bool g_ptmSysm;

/* Start-up, New 3DS test: every core as the console boots (HOME Menu's processor state), then at
   804 MHz with the L2 cache, as recordings run (CpuBoost). */
static void TestBenches(void)
{
    IdleProbe("start-up");
    BenchOnCore(1, "core 1");
    if (g_testExtraCores)
    {
        BenchOnCore(2, "core 2");
        BenchOnCore(3, "core 3");
    }
    s64 mhz = 0, l2 = 0;
    if (!g_ptmSysm || R_FAILED(svcGetSystemInfo(&mhz, 0x10001, 0)) || R_FAILED(svcGetSystemInfo(&l2, 0x10001, 2)))
    {
        Log("test benches: the processor's speed cannot be changed (ptm:sysm %s)", g_ptmSysm ? "ok" : "missing");
        return;
    }
    const u8 before = (u8)((mhz > 300 ? 1 : 0) | (l2 ? 2 : 0));
    const Result rc = PTMSYSM_ConfigureNew3DSCPU(3);
    Log("test benches: 804 MHz + L2 asked for (rc %08lX): %s", (u32)rc, CpuState());
    IdleProbe("start-up, fast");
    BenchOnCore(1, "core 1, fast");
    if (g_testExtraCores)
    {
        BenchOnCore(2, "core 2, fast");
        BenchOnCore(3, "core 3, fast");
    }
    PTMSYSM_ConfigureNew3DSCPU(before);
    Log("test benches: the processor is back: %s", CpuState());
    g_benchWhat = "start-up";
}

/* ------------------------------------------------------------------ start / stop */

static void FormatName(char *out, u32 size, u64 msSince1900)
{
    u32 y, m, d, sod;
    CivilTime(msSince1900, &y, &m, &d, &sod);
    snprintf(out, size, "%04lu%02lu%02lu_%02lu%02lu%02lu.r3d", y, m, d, sod / 3600, sod / 60 % 60, sod % 60);
}

/* ------------------------------------------------------------------ screenshots (2.1) */

/* The screenshot hotkey: the screens as one BMP in /3ds/recorder/screenshots (codec/include/bmp.h).
   Nothing may slow a game down for it:
   - idle, nothing allocated until the hotkey; then one DMA a screen, as a recording takes its
     frames (StartFrameDma), into SYSTEM memory given back once the file is written;
   - recording (or the replay buffer): no DMA and no memory of its own; the converter keeps the next
     frame it has encoded of each screen (its slot held, state 3) instead of freeing it;
   - the file is written by a thread of the lowest priority on the system core, in 8 KB pieces at
     8 KB offsets (Process9 takes unaligned writes slowly: the MP4 lesson, 2.0). */

#define SHOT_DIR_FS DIR_FS "/screenshots"
#define SHOT_WAIT_US 500000u   /* the frames a recording owes it: a still screen may give none */
#define SHOT_IO 8192u

static struct {
    BmpScreen scr[2];
    Slot *slot[2];             /* a recording's slots held for it */
    u8 *own[2];                /* idle: its own buffers (BigAlloc), given back when written */
    u64 ms1900;                /* when the hotkey was pressed */
} g_shot;
static Thread g_shotThread;
static volatile bool g_shotWritten, g_shotAbort;
static bool g_shotOk;
/* recording: the screens (bit 0 top) whose next encoded frame the converter keeps (g_shotWant, a
   bit cleared when one claims it) and has kept (g_shotGot, set once slot and scr are filled in):
   the main thread uses a screen only when both say so */
static volatile u32 g_shotWant, g_shotGot;
static u32 g_shotAsked, g_shotClaimed;
static bool g_shotClosing;
static u64 g_shotAskTick;         /* recording: when they were asked for (0: not waiting) */
static char g_shotName[32];
static u32 g_shotMs;
static u8 g_shotIo[SHOT_IO], g_shotRow[400u * 3u];

/* the converter, after encoding a frame: keeps its slot when a screenshot wants this screen */
static bool ShotKeep(Slot *s)
{
    const u32 sc = s->screen & 1u, bit = 1u << sc;
    if (!(__atomic_load_n(&g_shotWant, __ATOMIC_ACQUIRE) & bit) ||
        !(__atomic_fetch_and(&g_shotWant, ~bit, __ATOMIC_ACQ_REL) & bit))
        return false;
    /* packed in place for Q565 (EncodeSlot): RGB565 columns now; else as it was read */
    const u32 fmt = s->packed ? FB_RGB565 : s->fmt, stride = s->packed ? 240u * 2u : s->stride;
    __atomic_store_n(&s->state, 3, __ATOMIC_RELEASE);
    g_shot.slot[sc] = s;
    g_shot.scr[sc] = (BmpScreen){ s->buf, fmt, sc ? 320u : 400u, stride, s->wide };
    __atomic_fetch_or(&g_shotGot, bit, __ATOMIC_RELEASE);
    return true;
}

static bool ShotPut(Handle f, u64 *off, u32 *fill, const u8 *p, u32 n)
{
    while (n)
    {
        const u32 k = n < SHOT_IO - *fill ? n : SHOT_IO - *fill;
        memcpy(g_shotIo + *fill, p, k);
        *fill += k, p += k, n -= k;
        if (*fill == SHOT_IO)
        {
            u32 done = 0;
            if (R_FAILED(FSFILE_Write(f, &done, *off, g_shotIo, SHOT_IO, 0)) || done != SHOT_IO)
                return false;
            *off += SHOT_IO;
            *fill = 0;
        }
    }
    return true;
}

static void ShotMain(void *arg)
{
    (void)arg;
    const u64 t0 = Ticks();
    u32 w = 0, h = 0;
    bmp_shot_size(&g_shot.scr[0], &g_shot.scr[1], &w, &h);
    bool ok = w && h && g_sd;
    char path[96] = "";
    Result rc = -1;
    if (ok)   /* (the folder taken away since the start: made again) */
        FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, SHOT_DIR_FS), 0);
    /* a free name: two in one second take the next one (as recordings do); its whole size at once */
    const u64 size = BMP_HEADER + (u64)w * 3u * h;
    for (u32 i = 0; ok && i < 10 && R_FAILED(rc); i++)
    {
        FormatName(g_shotName, sizeof(g_shotName), g_shot.ms1900 + 1000ull * i);
        memcpy(g_shotName + 16, "bmp", 3);   /* yyyymmdd_hhmmss.bmp */
        snprintf(path, sizeof(path), SHOT_DIR_FS "/%s", g_shotName);
        rc = FSUSER_CreateFile(g_sd, fsMakePath(PATH_ASCII, path), 0, size);
    }
    Handle f = 0;
    ok = ok && R_SUCCEEDED(rc) && R_SUCCEEDED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, path), FS_OPEN_WRITE, 0));
    u64 off = 0;
    u32 fill = 0;
    if (ok)
    {
        u8 hdr[BMP_HEADER];
        bmp_header(hdr, w, h);
        ok = ShotPut(f, &off, &fill, hdr, sizeof(hdr));
    }
    /* row by row; HOME, a recording's stop for HOME, a power-off or the exit stop it (g_shotAbort) */
    for (u32 k = 0; ok && k < h; k++)
        ok = !g_shotAbort && !g_powerOffQuiet && bmp_shot_row(g_shotRow, &g_shot.scr[0], &g_shot.scr[1], k) &&
             ShotPut(f, &off, &fill, g_shotRow, w * 3u);
    if (ok && fill)
    {
        u32 done = 0;
        ok = R_SUCCEEDED(FSFILE_Write(f, &done, off, g_shotIo, fill, 0)) && done == fill;
    }
    if (f)
        FSFILE_Close(f);
    if (!ok && path[0] && R_SUCCEEDED(rc) && !g_powerOffQuiet)   /* (powering off: the card is left alone) */
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, path));
    g_shotOk = ok;
    g_shotMs = TicksToUs(Ticks() - t0) / 1000u;
    __atomic_store_n(&g_shotWritten, true, __ATOMIC_RELEASE);
}

/* gives back what the screenshot held: the recording's slots, its own memory (idle only) */
static void ShotRelease(void)
{
    __atomic_store_n(&g_shotWant, 0, __ATOMIC_RELEASE);
    g_shotAskTick = 0;
    g_shotClosing = false;
    for (int sc = 0; sc < 2; sc++)
    {
        if (g_shot.slot[sc])
            __atomic_store_n(&g_shot.slot[sc]->state, 0, __ATOMIC_RELEASE);
        g_shot.slot[sc] = NULL;
    }
    if ((g_shot.own[0] || g_shot.own[1]) && !g_recording)
        BigFreeAll();
    g_shot.own[0] = g_shot.own[1] = NULL;
    memset(g_shot.scr, 0, sizeof(g_shot.scr));
}

static bool ShotBusy(void) { return g_shotThread || g_shotAskTick; }

static void ShotFail(const char *why)
{
    Log("screenshot: not taken (%s)", why);
    ShotRelease();
    LedSignal(LED_EV_ERROR);
}

static void ShotWrite(void)
{
    g_shotAskTick = 0;
    g_shotClosing = false;
    if (!g_shot.scr[0].px && !g_shot.scr[1].px)
    {
        ShotFail("no screen could be read");
        return;
    }
    g_shotWritten = g_shotAbort = false;
    g_shotThread = threadCreate(ShotMain, NULL, 8 * KB, 0x3F, 1, false);
    if (!g_shotThread)
        ShotFail("no thread");
    else
        LedSignal(LED_EV_SHOT);   /* the picture is taken now; the file follows (an error: red later) */
}

/* One screen's current frame by a DMA of its own, as a recording takes one (StartFrameDma), into
   `buf` (cap bytes); false: not now (not readable, no room, the DMA failed or took too long). */
static bool ShotDma(int sc, u8 *buf, u32 cap)
{
    const u32 base = PDC_VA(sc);
    const u32 fmt = REG32(base + 0x70), stride = REG32(base + 0x90);
    const u32 cur = (REG32(base + 0x78) & 1u) ? REG32(base + 0x6C) : REG32(base + 0x68);
    if ((fmt & 7u) > FB_RGBA4 || stride < 240u * Bpp(fmt) || stride > 240u * 8u || (stride & 7u))
        return false;   /* as Capture checks them */
    const bool wide = sc == 0 && (fmt & 0x60u) == 0;
    const u32 size = (sc == 0 ? (wide ? 800u : 400u) : 320u) * stride;
    Handle dma = 0;
    if (!buf || size > cap || R_FAILED(StartFrameDma(&dma, buf, sc, cur, fmt, stride, size)))
        return false;
    const u64 t0 = Ticks();
    bool done = false;
    for (;;)
    {
        DmaState st = DMASTATE_STARTING;
        const Result rc = svcGetDmaState(&st, dma);
        if ((done = R_SUCCEEDED(rc) && st == DMASTATE_DONE) || R_FAILED(rc) || TicksToUs(Ticks() - t0) > DMA_TIMEOUT_US)
            break;
        svcSleepThread(500 * 1000);
    }
    if (!done)
        svcStopDma(dma);
    svcCloseHandle(dma);
    if (!done)
        return false;
    svcInvalidateProcessDataCache(CUR_PROCESS_HANDLE, (u32)buf, size);   /* the DMA wrote around the cache */
    g_shot.scr[sc] = (BmpScreen){ buf, fmt, sc ? 320u : 400u, stride, wide };
    return true;
}

/* the most a screen's frame takes (the top screen in 800 px mode at 4 bytes a pixel) */
static u32 ShotFrameCap(int sc) { return PAGE_UP((sc ? 320u : 800u) * 240u * 4u); }

typedef enum { SHOT_POLL, SHOT_FINISH, SHOT_ABORT } ShotWait;

/* The main loop, each round (SHOT_POLL); before a recording starts or stops and takes its memory back
   the screenshot is finished (SHOT_FINISH) or, for HOME and the exit, stopped (SHOT_ABORT: its
   memory back at once, the file not kept). */
static void ShotTick(ShotWait wait)
{
    if (g_shotAskTick && (wait != SHOT_POLL || !__atomic_load_n(&g_shotWant, __ATOMIC_ACQUIRE) ||
                          TicksToUs(Ticks() - g_shotAskTick) > SHOT_WAIT_US))
    {
        if (!g_shotClosing)   /* what has not been claimed by now is left out */
        {
            const u32 left = __atomic_exchange_n(&g_shotWant, 0, __ATOMIC_ACQ_REL);
            g_shotClaimed = g_shotAsked & ~left;
            g_shotClosing = true;
        }
        /* a screen claimed is filled in a moment later (the converter, lowest priority, between two
           stores): waited for; a poll comes back next round */
        const u64 t0 = Ticks();
        while ((__atomic_load_n(&g_shotGot, __ATOMIC_ACQUIRE) & g_shotClaimed) != g_shotClaimed)
        {
            if (wait == SHOT_POLL)
                return;
            if (TicksToUs(Ticks() - t0) > 2000000u)
                break;   /* a starved converter: the recording's stop clears the slots anyway */
            svcSleepThread(1000 * 1000);
        }
        if (wait != SHOT_POLL)
        {
            ShotRelease();
            return;
        }
        /* a still screen gave no frame: one DMA of its own (not in the plugin's small memory) */
        for (int sc = 0; sc < 2; sc++)
        {
            if (!(g_shotAsked & (1u << sc)) || g_shot.scr[sc].px || g_inPlg || DmasRunning() >= DMA_MAX_RUNNING)
                continue;
            if (!g_shotRecBuf[sc] && (g_shotRecBuf[sc] = BigAlloc(ShotFrameCap(sc))) != NULL)
                g_shotRecCap[sc] = ShotFrameCap(sc);
            ShotDma(sc, g_shotRecBuf[sc], g_shotRecCap[sc]);
        }
        ShotWrite();
    }
    if (!g_shotThread)
        return;
    if (wait == SHOT_ABORT)
        g_shotAbort = true;
    else if (wait == SHOT_POLL && !__atomic_load_n(&g_shotWritten, __ATOMIC_ACQUIRE))
        return;
    threadJoin(g_shotThread, U64_MAX);
    threadFree(g_shotThread);
    g_shotThread = NULL;
    const bool top = g_shot.scr[0].px, bottom = g_shot.scr[1].px;
    ShotRelease();
    if (!g_shotOk)
    {
        Log(g_shotAbort ? "screenshot: stopped (HOME, a stop or the exit), not kept" : "screenshot: the card refused it");
        if (!g_shotAbort)
            LedSignal(LED_EV_ERROR);
        return;
    }
    Log("screenshot %s: %s, written in %lu ms", g_shotName, top && bottom ? "both screens" : top ? "top screen" : "bottom screen",
        g_shotMs);
    snprintf((char *)g_shared.lastShot, sizeof(g_shared.lastShot), "%s", g_shotName);
    g_shared.shots++;
}

/* idle: the screens' current frames, a DMA each, into SYSTEM memory of its own (never the launcher
   plugin's, which goes when the game closes; at least KEEP_FREE left, as a recording leaves) */
static void ShotGrabIdle(bool wantTop, bool wantBottom)
{
    const bool inPlg = g_inPlg;
    const u32 keep = g_keepFree;
    g_inPlg = false;
    if (g_keepFree < KEEP_FREE)
        g_keepFree = KEEP_FREE;
    for (int sc = 0; sc < 2; sc++)
    {
        if (!(sc ? wantBottom : wantTop))
            continue;
        const u32 cap = ShotFrameCap(sc);
        u8 *buf = BigAlloc(cap);
        if (!buf)
            continue;
        g_shot.own[sc] = buf;
        ShotDma(sc, buf, cap);
    }
    g_inPlg = inPlg;
    g_keepFree = keep;
    ShotWrite();
}

/* The hotkey. A recording's screenshot takes the frames it has just encoded (a still screen: one DMA
   then); a screen not recorded right now is left out; none of the wanted ones recorded: the
   recorded ones. Not once the system goes down. */
static void ShotTake(void)
{
    if (g_shutdownSeen)
        return;
    if (ShotBusy())
    {
        Log("screenshot: the last one is still being written, this press is left out");
        return;
    }
    memset(&g_shot, 0, sizeof(g_shot));
    g_shot.ms1900 = osGetTime();
    if (!g_recording)
    {
        ShotGrabIdle(g_cfg.shotTop, g_cfg.shotBottom);
        return;
    }
    u32 want = (g_cfg.shotTop && g_cfg.top ? 1u : 0u) | (g_cfg.shotBottom && g_cfg.bottom ? 2u : 0u);
    if (!want)
        want = (g_cfg.top ? 1u : 0u) | (g_cfg.bottom ? 2u : 0u);
    g_shotAsked = want;
    g_shotClaimed = 0;
    g_shotClosing = false;
    __atomic_store_n(&g_shotGot, 0, __ATOMIC_RELEASE);
    g_shotAskTick = Ticks();
    __atomic_store_n(&g_shotWant, want, __ATOMIC_RELEASE);
}

/* the screenshot hotkey works: on, and it shares no press with the others (recording and replay
   win: a 1.x hotkey that holds Y + SELECT keeps working as it did, the app moves this one aside) */
static bool ShotKeyOk(void)
{
    const u32 k = g_cfg.shotKey, others[2] = { g_cfg.hotkey, g_cfg.saveKey };
    if (!g_cfg.shots || !k)
        return false;
    for (int i = 0; i < 2; i++)
        if (others[i] && ((k & others[i]) == k || (k & others[i]) == others[i]))
            return false;
    return true;
}

/* Memory regions and the application memory mode (kernel config page, APPMEMTYPE at 0x1FF80030):
   an app that needs another mode (the Homebrew Launcher, New 3DS titles) waits for SYSTEM memory. */
static void LogMemory(const char *when)
{
    /* signed: with the launcher plugin's 2 MB taken from it, the game's region can show "below 0" */
    Log("memory (%s): app mode %u, APPLICATION free %ld KB, SYSTEM free %lu KB, BASE free %lu KB%s", when,
        *(const volatile u8 *)0x1FF80030, (s32)osGetMemRegionFree(MEMREGION_APPLICATION) / (s32)KB,
        osGetMemRegionFree(MEMREGION_SYSTEM) / KB, osGetMemRegionFree(MEMREGION_BASE) / KB,
        "");
}

/* ------------------------------------------------------------------ priority boost */

static Thread g_writerThread, g_convThread, g_packThread;
static bool g_convOnGameCore;   /* Old 3DS: this recording's converter runs on core 0 at the lowest priority */
/* Old 3DS: which core encodes faster depends on the game. Side by side (O3DS 2026-11-17): MH4G 6
   frames a second on the game's core (115-190 ms a top frame in play: the game leaves it hardly
   idle), 28 on the system core; Kirby 12 against 23; Smash in the launcher plugin a little better
   on the game's core (13 / 9 against 19 / 16 ms a frame), as 0.9.14 found; but the probe
   (2026-11-18) gave Smash 142 frames in 3 s on the system core against 102, Ultra Moon 99 against
   5, so a recording begins on the system core. So each recording (and
   the replay buffer) measures: PROBE_US on one core, PROBE_US on the other, and keeps the one that
   stored more frames; again every PROBE_AGAIN_US, as a game's scenes change. The system core wins
   a near tie: a light scene (a menu) measures both cores alike, and the next recording in that
   program starts on the probe's verdict, so a tie given to the game's core put a whole MH4G
   recording there when the fight began (O3DS 2026-11-19: 116 / 111 in the buffer, then 39 frames
   in 3 s on the game's core, 12 fps). The game's core only when it stores clearly more. */
#define PROBE_WAIT_US  2000000ull    /* after the start: the first frames (key frames) are not typical */
#define PROBE_BOOST_US 9000000ull    /* or until the system core is boosted (PRIO_BOOST_AFTER_US): as it will run */
#define PROBE_SETTLE_US 500000ull    /* after a switch: the backlog and the pacer of the first core go first */
#define PROBE_US       3000000ull
#define PROBE_AGAIN_US 90000000ull
#define PROBE_IDLE_US  10000000ull   /* too few frames in both (a pause, HOME): again this soon */
static u32 g_probeStep;     /* 0 off; 1 the first window is due; 2 in the first; 3 settling; 4 in the second */
static u64 g_probeStart;    /* the recording's start (PROBE_BOOST_US) */
static u64 g_probeAt;       /* the next step's tick */
static u32 g_probeFrames;   /* stored frames when the window began */
static u32 g_probeA;        /* frames in the first window */
static u32 g_probeFrom;     /* the converter (index) of the first window */
static u32 g_probePace;     /* the pacer's cut when the first window began */
static u32 g_probeBest = 0xFFFFFFFFu;   /* the last result (index), for g_probePid; none yet */
static u32 g_probePid;      /* the application it was measured in */
static bool g_probeSaid;    /* this recording's first verdict was logged (also when it keeps the core) */
static u32 g_convLogged = 0xFFFFFFFFu;  /* the converter last logged: a line only when it changes */

static u32 ApplicationPid(void);
static u64 ApplicationTid(void);
static void CoresLoad(void);
static int CoresFind(u64 tid);
static void CoresNote(u64 tid, bool gameCore);
static void CoresFlush(void);
/*
 * Old 3DS: the probe's verdict per game, kept on the SD (CORES_FS), so the next start of that game
 * (a recording or the replay buffer, after a reboot too) begins on its faster core at once. Before,
 * only the running module knew it, by process id: Mario Kart 7's replay buffer ran its first ~15 s
 * on the system core (54 frames in 3 s against 151 on the game's) and a clip of them stuttered at
 * ~15 fps (O3DS 2026-11-30). Written when a recording stops, never while frames are taken.
 */
#define CORES_FS   DIR_FS "/.cores"
#define CORES_MAX  32u
typedef struct { u32 tidLow; u8 gameCore; u8 pad[3]; } CoreMemo;
static CoreMemo g_cores[CORES_MAX];
static u32 g_coresN;
static bool g_coresDirty, g_coresLoaded;


/*
 * A test (axi_qos in config.ini, nothing by default): the FCRAM bus's quality of service through GSP
 * (SetAxiConfigQoSMode, 0x00100040: bits 2-0 the tidemark, 15-8 the masters let past it; 3dbrew
 * guesses ARM11, ARM9, GPU, DSP, CDMA, CSND, AHB). The converter encodes a frame in 5.5 ms on a quiet
 * console and in 10-18 ms beside a game, which shares FCRAM with the GPU; this measures whether the
 * bus's order changes that (the "encode avg" lines) and what it costs the game (the "pace" line's
 * swaps a second). The setting is the whole console's and stays until a reboot: there is no reading
 * it back, so nothing is put back.
 */
static void AxiQos(void)
{
    if (g_cfg.axiQos < 0)
        return;
    Handle h = 0;
    Result rc = srvGetServiceHandle(&h, "gsp::Gpu");
    if (R_SUCCEEDED(rc))
    {
        u32 *cmd = getThreadCommandBuffer();
        cmd[0] = IPC_MakeHeader(0x10, 1, 0);
        cmd[1] = (u32)g_cfg.axiQos;
        rc = svcSendSyncRequest(h);
        if (R_SUCCEEDED(rc))
            rc = (Result)cmd[1];
        svcCloseHandle(h);
    }
    Log("axi_qos %04lX (a test, the whole console's until a reboot): rc %08lX", (u32)g_cfg.axiQos, (u32)rc);
}

static void ConvUse(u32 idx, const char *why)
{
    if (idx >= g_convCount)
        return;
    if (idx != g_convActive)
    {
        g_convActive = idx;
        g_convThread = g_convThreads[idx];
        g_convOnGameCore = g_convCores[idx] == 0;
        /* the game's core: always the lowest priority; the system core: as SetBoost has it */
        const bool sys = g_convCores[idx] == 1;
        svcSetThreadPriority(threadGetHandle(g_convThread), sys && g_boosted ? CONVERTER_PRIO_BOOST : CONVERTER_PRIO);
        if (g_packThread)   /* the packer (system core) as SetBoost has it with this converter */
            svcSetThreadPriority(threadGetHandle(g_packThread), sys && g_boosted ? CONVERTER_PRIO_BOOST : CONVERTER_PRIO);
    }
    if (why && idx != g_convLogged)
    {
        g_convLogged = idx;
        Log("converter on core %ld%s: %s", g_convCores[idx], g_convCores[idx] == 0 ? " (the game's, lowest priority)" : "", why);
    }
}

/* Old 3DS, a recording or the buffer starts: the converter to begin with (index). */
static u32 ConvProbeBegin(void)
{
    g_probeStep = 0;
    if (g_isNew3ds || g_convCount < 2)
        return 0;
    if (g_cfg.o3dsCore >= 0)
        return g_cfg.o3dsCore == 0 ? 1u : 0u;   /* forced (o3ds_core=): no probe */
    const u32 pid = ApplicationPid();
    /* the system core to begin with: it won in every game measured (Smash and Ultra Moon in the
       launcher plugin too); the game's core only after a probe chose it in this program, or in an
       earlier start of this game (CORES_FS): then the first probe waits a full PROBE_AGAIN_US */
    if (!g_coresLoaded && g_sd)
        CoresLoad();
    const u32 gameIdx = g_convCores[0] == 0 ? 0u : 1u;
    const int known = CoresFind(ApplicationTid());
    u32 idx = 0u;
    if (pid && pid == g_probePid && g_probeBest < 2)
        idx = g_probeBest;
    else if (known >= 0)
        idx = known ? gameIdx : gameIdx ^ 1u;
    g_probeSaid = false;
    g_probeStep = 1;
    g_probeStart = Ticks();
    g_probeAt = g_probeStart + (known >= 0 ? PROBE_AGAIN_US : PROBE_WAIT_US) * (SYSCLOCK_ARM11 / 1000000u);
    if (known >= 0 && !(pid && pid == g_probePid))
        Log("converter: this game was measured before (%s): on core %ld", CORES_FS, g_convCores[idx]);
    return idx;
}

/* From the main loop while recording: the probe's next step when it is due. */
static void ConvProbeStep(void)
{
    if (!g_probeStep || g_isNew3ds || Ticks() < g_probeAt)
        return;
    const u64 now = Ticks();
    const u64 window = PROBE_US * (SYSCLOCK_ARM11 / 1000000u);
    const u32 frames = g_shared.framesTop + g_shared.framesBot;
    if (g_probeStep == 1)
    {
        if (!g_boosted && now - g_probeStart < PROBE_BOOST_US * (SYSCLOCK_ARM11 / 1000000u))
            return;   /* the system core is measured as it runs: boosted */
        g_probeFrom = g_convActive;
        g_probePace = g_paceCut;
        g_probeFrames = frames;
        g_probeStep = 2;
        g_probeAt = now + window;
        return;
    }
    if (g_probeStep == 2)
    {
        g_probeA = frames - g_probeFrames;
        g_probeFrames = frames;
        ConvUse(g_probeFrom ^ 1u, NULL);
        g_paceCut = g_probePace;   /* the pacer as at the first window's start */
        g_probeStep = 3;
        g_probeAt = now + PROBE_SETTLE_US * (SYSCLOCK_ARM11 / 1000000u);
        return;
    }
    if (g_probeStep == 3)
    {
        g_probeFrames = frames;
        g_probeStep = 4;
        g_probeAt = now + window;
        return;
    }
    const u32 b = frames - g_probeFrames;
    g_probeStep = 1;
    if (g_probeA + b < 20u)   /* hardly anything drawn: no verdict, back to where it was */
    {
        ConvUse(g_probeFrom, NULL);
        g_probeAt = now + PROBE_IDLE_US * (SYSCLOCK_ARM11 / 1000000u);
        return;
    }
    const u32 game = g_convCores[g_probeFrom] == 0 ? g_probeA : b;   /* frames with each */
    const u32 sys = g_convCores[g_probeFrom] == 0 ? b : g_probeA;
    const u32 gameIdx = g_convCores[0] == 0 ? 0u : 1u;
    const u32 best = game > sys + sys / 8u + 3u ? gameIdx : gameIdx ^ 1u;
    g_probeBest = best;
    g_probePid = ApplicationPid();
    CoresNote(ApplicationTid(), best == gameIdx);
    char why[96];
    snprintf(why, sizeof(why), "%lu frames in %u s on the system core, %lu on the game's", sys,
             (unsigned)(PROBE_US / 1000000u), game);
    if (!g_probeSaid)   /* the first verdict always, later ones only when the core changes */
    {
        g_probeSaid = true;
        g_convLogged = 0xFFFFFFFFu;
    }
    ConvUse(best, why);
    /* a clear winner (twice the frames): measured again 4x less often, the losing core's 3 s
       would show in a clip */
    const bool clear = sys > 2u * game || game > 2u * sys;
    g_probeAt = now + (clear ? 4u : 1u) * PROBE_AGAIN_US * (SYSCLOCK_ARM11 / 1000000u);
}

static void SetBoost(bool on, const char *why)
{
    if (on == g_boosted || !g_writerThread || !g_convThread)
        return;
    g_boosted = on;
    /* on the game's core a boost would take time from the game itself: the converter stays lowest */
    /* only on the system core: on the game's core (Old 3DS) it would take the game's time, on core
       2 (New 3DS) nothing competes with the converter but a New 3DS game's own threads there */
    if (g_convCores[g_convActive] == 1)
    {
        svcSetThreadPriority(threadGetHandle(g_convThread), on ? CONVERTER_PRIO_BOOST : CONVERTER_PRIO);
        if (g_packThread)   /* New 3DS: both on the system core */
            svcSetThreadPriority(threadGetHandle(g_packThread), on ? CONVERTER_PRIO_BOOST : CONVERTER_PRIO);
    }
    svcSetThreadPriority(threadGetHandle(g_writerThread), on ? CONVERTER_PRIO_BOOST - 1 : CONVERTER_PRIO - 1);
    if (!g_replay)   /* the buffer runs for hours: the log's lines are for recordings */
        Log("priority %s (converter %02X): %s", on ? "boosted" : "normal", on ? CONVERTER_PRIO_BOOST : CONVERTER_PRIO, why);
}

/* The running application's pid, 0 when none (HOME only, or an app closing / starting). Does
   not touch g_appPid, which belongs to the frame DMA. */
static u32 ApplicationPid(void)
{
    u32 pids[64];
    s32 n = 0;
    if (R_FAILED(svcGetProcessList(&n, pids, 64)))
        return 0;
    for (s32 i = n - 1; i >= 0; i--)
    {
        if (pids[i] == g_ownPid)
            continue;
        Handle h = 0;
        if (R_FAILED(svcOpenProcess(&h, pids[i])))
            continue;
        s64 tid = 0;
        const bool isApp = R_SUCCEEDED(svcGetProcessInfo(&tid, h, 0x10001)) && IsAppTitle((u64)tid);
        svcCloseHandle(h);
        if (isApp)
            return pids[i];
    }
    return 0;
}

/* Four times a second: every process that comes or goes (applets, applications, HOME Menu) with
   the SYSTEM memory left, that memory running low, and whether an applet is in the recorder's way
   (appletguard.h: g_appletUp). While one runs, its memory is logged as it moves. */
/* A recording the recorder pauses by itself (an applet, the lid, HOME in an extended-memory game)
   and then goes on with in a new file: that file is a continuation of the session's first one. On
   saving it, "<its stem>.join" goes next to it naming that first file, and the app joins them
   (prep/include/join.h). Only PauseStop / ResumeStart make that link: a recording the user starts or
   stops, one that goes on after the file limit, the replay buffer: never. */
#define JOIN_NAME_LEN 19u                 /* yyyymmdd_hhmmss.r3d */
static char g_curRoot[JOIN_NAME_LEN + 1];   /* this recording continues that one ("": none) */
static char g_lastRoot[JOIN_NAME_LEN + 1];  /* the last recording saved: its session's first file */
static char g_pauseRoot[JOIN_NAME_LEN + 1]; /* paused by the recorder: the session to go on with */
static bool g_savedOk;                      /* the last StopRecording saved a recording file */
static bool g_resuming;                     /* the start under way is ResumeStart's */
/* RecFromReplay: the replay clip this recording goes on from (its .r3d name once the app made it one);
   the link then says "tight" and the app joins them a frame apart, not JOIN_GAP_US (join.h) */
static char g_clipRoot[JOIN_NAME_LEN + 1];
static bool g_curTight;

static AppletGuard g_guard;

/* New 3DS. Next to an applet it records nothing (the light profile has never run on one, and no
   New 3DS is at hand to try it): the recording is saved when the applet comes and goes on, joined,
   when it ends. Old 3DS: a light recording next to the applet, as tested (2026-11-16). */
static bool IsNew3ds(void)
{
    static int known = -1;
    if (known < 0)
    {
        s64 v = 0;
        svcGetSystemInfo(&v, 0x10000, 0x201);
        known = v != 0;
    }
    return known == 1;
}
static bool g_appletUp;   /* an applet other than HOME Menu runs, or HOME Menu has ended */

static bool ProcessWatch(void)
{
    static u64 last;
    static u32 known[64];
    static u64 knownTid[64];
    static s32 knownN = -1;
    static bool homeSeen;
    /* Powering off / rebooting: nothing more. The system ends one process after another then, and
       this went on listing them and writing a line to the card for each; one power-off ended in a
       kernel panic in ptm (whose start brings the recorder up), O3DS 2026-11-16, cause not known.
       Before this watch the module was quiet then, through many power-offs. */
    static bool teardown;   /* the system is going down (a system module ended) */
    static u64 teardownAt;
    /* no power-off nor reboot 10 s after it: modules a New 3DS starts on demand ended, the
       watch (and the applet guard with it) goes on */
    if (teardown && !g_shutdownSeen && Ticks() - teardownAt > 10ull * SYSCLOCK_ARM11)
    {
        teardown = false;
        knownN = -1;
    }
    if (teardown || g_shutdownSeen || g_lidShut || Ticks() - last < SYSCLOCK_ARM11 / 4)
        return false;
    last = Ticks();
    /* no SYSTEM memory reading here (appletguard.h: the kernel panicked under it) */
    const char *const doing = !g_recording ? "not recording" : g_replay ? "the replay buffer runs" : "a recording runs";
    u32 pids[64];
    u64 tids[64] = { 0 };
    s32 n = 0;
    if (R_FAILED(svcGetProcessList(&n, pids, 64)))
        return false;
    for (s32 i = 0; i < n; i++)
    {
        s32 k = 0;
        while (k < knownN && known[k] != pids[i])
            k++;
        if (knownN >= 0 && k < knownN)
        {
            tids[i] = knownTid[k];
            continue;
        }
        s64 tid = 0;
        Handle h = 0;
        if (R_SUCCEEDED(svcOpenProcess(&h, pids[i])))
        {
            svcGetProcessInfo(&tid, h, 0x10001);
            svcCloseHandle(h);
        }
        tids[i] = (u64)tid;
    }
    /* A system module ends only when the system goes down (a power-off, the reboot after an
       extended-memory game, which comes with no notification to the recorder first). From then on
       nothing at all: no line to the card for each process ended, as this did until 2026-11-16 (a
       kernel panic in ptm at a power-off, an Arm9 svcBreak at the reboot after Smash, both with
       such lines being written; O3DS). Lines per process are not written at any time now. */
    /* "ro" (..3702) starts and ends with each application and applet: 26 times in a day's logs (Old
       3DS), where no other system module ever ended but while the system went down, and then ~20
       of them within 2 s. A New 3DS starts some on demand (mvd for video): one alone ending is not
       taken for it; two within 3 s are. */
    static u64 endedAt;
    static u32 endedN;
    for (s32 k = 0; k < knownN; k++)
    {
        s32 i = 0;
        while (i < n && pids[i] != known[k])
            i++;
        if (i == n && (u32)(knownTid[k] >> 32) == 0x00040130u && knownTid[k] != 0x0004013000003702ull)
        {
            if (!endedN || Ticks() - endedAt > 3ull * SYSCLOCK_ARM11)
            {
                endedN = 0;
                endedAt = Ticks();
            }
            if (++endedN >= 2)
            {
                teardown = true;
                teardownAt = Ticks();
                return false;
            }
        }
    }
    memcpy(known, pids, sizeof(known));
    memcpy(knownTid, tids, sizeof(knownTid));
    knownN = n;
    bool home = false, applet = false;
    u64 appletTid = 0;   /* which one: a New 3DS hung with an applet open after HOME, 2026-11-22, unnamed */
    for (s32 i = 0; i < n; i++)
    {
        home = home || ag_is_home(tids[i]);
        if (ag_is_applet(tids[i]) && !ag_is_home(tids[i]))
        {
            applet = true;
            if (!appletTid)
                appletTid = tids[i];
        }
    }
    homeSeen = homeSeen || home;
    const bool up = applet || (homeSeen && !home);
    if (up != g_appletUp && up && applet)
        Log("applet running (title %016llX); %s", appletTid, doing);
    else if (up != g_appletUp)
        Log("applet %s; %s", up ? "coming (HOME Menu ended)" : "gone, HOME Menu back", doing);
    g_appletUp = up;
    return true;
}

/* The applet guard's actions (appletguard.h), from the main loop. */
static bool StartRecording(void);
static void StopRecording(const char *why, bool releaseFirst);

/* The recorder pauses a recording by itself: saved now; the one ResumeStart makes later is joined
   to this session's first file (g_curRoot). The replay buffer is only stopped. */
static void PauseStop(const char *why, bool releaseFirst)
{
    const bool rec = g_recording && !g_replay;
    StopRecording(why, releaseFirst);
    if (rec && g_savedOk)
        memcpy(g_pauseRoot, g_lastRoot, sizeof(g_pauseRoot));
    else if (rec)
        g_pauseRoot[0] = 0;   /* not saved: whatever comes next stands alone */
}

/* The recorder goes on after its own pause (PauseStop). */
static bool ResumeStart(void)
{
    g_resuming = true;
    const bool ok = StartRecording();
    g_resuming = false;
    return ok;
}

/* After each ProcessWatch look (4 a second), not on every pass of the main loop. */
static void AppletGuardStep(bool lidClosed)
{
    static u64 freeAt;
    static u32 freeKb = AG_FREE_UNKNOWN;
    if (g_shutdownSeen)
        return;
    const bool rec = g_recording && !g_inPlg;
    /* SYSTEM free only for a light recording next to a running applet, once a second */
    if (!ag_wants_free(&g_guard))
        freeKb = AG_FREE_UNKNOWN;
    else if (Ticks() - freeAt >= SYSCLOCK_ARM11)
    {
        freeAt = Ticks();
        freeKb = osGetMemRegionFree(MEMREGION_SYSTEM) / KB;
    }
    const AgAction a = ag_step(&g_guard, g_appletUp, rec, g_replay, freeKb, Ticks(), SYSCLOCK_ARM11 / 1000000u);
    if (a != AG_DO_NOTHING)
        freeKb = AG_FREE_UNKNOWN;   /* read again after the change */
    switch (a)
    {
    case AG_DO_NOTHING:
        break;
    case AG_DO_RELEASE:
        Log("an applet comes: the %s gives its memory back", g_replay ? "replay buffer" : "recording");
        if (g_replay)
            StopRecording("an applet comes: its memory given back", false);
        else
            PauseStop("an applet comes: its memory given back", true);
        break;
    case AG_DO_STOP:
        Log("the applet wants more memory (SYSTEM free under %u KB): nothing recorded until it ends", AG_LOW_KB);
        PauseStop("the applet wants more memory", true);
        break;
    case AG_DO_RESTART_NORMAL:
        PauseStop("the applet has ended: the normal profile again", false);
        /* fall through */
    case AG_DO_START_LITE:
    case AG_DO_START_NORMAL:
        if (a == AG_DO_START_LITE && IsNew3ds())
        {
            Log("New 3DS: nothing recorded next to the applet; the recording goes on after it");
            ag_start_failed(&g_guard, true);
            break;
        }
        if (g_recording || lidClosed || !ResumeStart())
        {
            Log("the recording does not go on %s (%s)", a == AG_DO_START_LITE ? "next to the applet" : "after the applet",
                g_recording ? "one runs" : lidClosed ? "the lid is closed" : "no start");
            ag_start_failed(&g_guard, g_appletUp);
        }
        else
            Log("the recording goes on %s", a == AG_DO_START_LITE ? "next to the applet, light profile" : "after the applet");
        break;
    }
}

/* Twice a second while recording: boost once the same application has run PRIO_BOOST_AFTER_US,
   drop back as soon as it is gone or another one starts (launches happen at low priority). */
static const char *CpuState(void);
static void CpuBoost(bool on);
static bool g_powerOffNow;   /* a power-off is under way: ptm is not asked for the speed back */

static u32 g_frontPid;   /* the application that runs now, 0: none (HOME alone); UpdateBoost while recording, the main loop when idle */

/* A program that has just started is left alone (front.h): no replay buffer and no change of the
   processor's speed while it loads. */
static FrontApp g_front;

static bool FrontQuiet(void)
{
    return front_quiet(&g_front, Ticks(), LAUNCH_QUIET_US * (SYSCLOCK_ARM11 / 1000000u));
}

static void UpdateBoost(void)
{
    static u64 lastCheck, since;
    static u32 pid;
    const u64 now = Ticks();
    const u64 recUs = TicksToUs64(now - g_recStartTick);
    const bool appDrawing = g_appSwapSeen && recUs - g_appSwapUs < BOOST_APP_IDLE_US;
    if (g_boosted && !appDrawing)
    {
        SetBoost(false, "the application stopped drawing (HOME, an applet, a pause)");
        return;
    }
    if (TicksToUs(now - lastCheck) < 500000u)
        return;
    lastCheck = now;
    const u32 p = ApplicationPid();
    g_frontPid = p;
    front_note(&g_front, p, now);
    if (p != pid)
    {
        /* which program is in front during the recording (drops and speed depend on it) */
        s64 tid = 0;
        Handle h = 0;
        if (p && R_SUCCEEDED(svcOpenProcess(&h, p)))
        {
            svcGetProcessInfo(&tid, h, 0x10001);
            svcCloseHandle(h);
        }
        if (g_replay)
            ;
        else if (p)
            Log("program in front: pid %lu title %016llX at %lu s (%s)", p, (u64)tid,
                (u32)(TicksToUs64(now - g_recStartTick) / 1000000u), CpuState());
        else
            Log("program in front: none (HOME) at %lu s", (u32)(TicksToUs64(now - g_recStartTick) / 1000000u));
        pid = p;
        since = now;
        SetBoost(false, "another application or none");
        return;
    }
    /* launch_hold: not while the program still loads (its frames are not even read then) */
    if (p && appDrawing && now - since >= (u64)PRIO_BOOST_AFTER_US * (SYSCLOCK_ARM11 / 1000000u) && /* 64-bit: apps run for hours */
        !(LaunchHold() && FrontQuiet()))
        SetBoost(true, "an application has been running 8 s and draws");
}

/* ------------------------------------------------------------------ extended-memory games (Old 3DS) */

/* A game that wants 80 / 96 MB on an Old 3DS (Smash, Pokemon Sun / Moon, Monster Hunter...) makes
   NS reboot the console into that memory mode first: pm ends every process (0x100), the recorder
   too (O3DS 2026-11-08). Right before that reboot the recorder leaves Rosalina's plugin loader a
   one-time order, /luma/plugins/user_param.bin: load our launcher plugin (plugin/, 2 MB, no
   screen flash) into that game. Rosalina reads the order when it starts after the reboot; the
   plugin starts the recorder again from the game's first instruction, and the recorder deletes
   the order. Nothing happens unless the recorder runs when the game starts, and nothing changes for
   other games. The plugin loader must be on; if it is off the recorder turns it on for that one
   game (Rosalina saves its settings itself) and turns it off again afterwards.
   New 3DS: pm only changes the game's memory limit there, no reboot, nothing to do. */
#define LAUNCH_3GX_FS   DIR_FS "/rec3ds-launch.3gx"
#define USER_PARAM_FS   "/luma/plugins/user_param.bin"
#define PLG_BY_US_FS    DIR_FS "/.plugin_loader_on"   /* the recorder turned the plugin loader on */
#define USER_PARAM_MAGIC 0x53524550u                    /* "PERS", Rosalina plgloader.c */
#define ORDER_RESUME     0x52455331u                    /* config[0]: a recording was running ("RES1") */
#define ORDER_OWNER      0x52454359u                    /* config[1]: written by the recorder ("YCER"), config[2]: the title */
#define ORDER_TMP_FS     DIR_FS "/.launcher_order.tmp"  /* written whole, then renamed to user_param.bin */

/* Rosalina's PluginLoadParameters (sysmodules/rosalina/include/plugin/plgldr.h) */
typedef struct {
    u8 noFlash;
    u8 memoryStrategy;   /* 0 swap (to SD while HOME is open), 1 mode3, 2 none */
    u8 persistent;
    u8 pad;
    u32 lowTitleId;      /* 0: any title */
    char path[256];
    u32 config[32];
} PluginLoadParams;
_Static_assert(sizeof(PluginLoadParams) == 392, "PluginLoadParameters layout");

static bool g_powerOffSeen;        /* 0x108 came: a power-off, not a game's reboot */
static bool g_plgQuiet;            /* PluginLoader: no log line for a port that is not there yet (EarlyLoader) */
static bool g_bootStart;           /* pm started the recorder with the console (launch on startup), not the app */
static bool g_orderKept;           /* such a start left the launcher order for Rosalina (AfterPluginUp) */

/* Games that need all of their memory mode: the plugin's 2 MB taken from the game's region left
   Monster Hunter 4G / X / XX (80 MB) without memory they ask for at start, and they crashed ~5 s
   after the plugin (data abort on a null heap, issue #7, O3DS 2026-11-17). No launcher order for
   them: they run as without the recorder. Built in: the titles seen crashing; NO_PLG_FS: those the
   recorder finds itself (a game that went down within PLG_TRY_OK_US of our plugin) or the user adds. */
#define NO_PLG_FS       DIR_FS "/no_launcher.txt"
#define PLG_TRY_FS      DIR_FS "/.launcher_try"    /* our plugin is in this game, not yet 30 s */
#define PLG_TRY_OK_US   30000000ull
#define NO_PLG_MAX      32u
static const u32 NO_PLG_BUILTIN[] = {
    0x0011D700u,   /* Monster Hunter 4G (JPN) */
    0x00155400u,   /* Monster Hunter X (JPN) */
    0x00197100u,   /* Monster Hunter XX (JPN) */
    /* CTGP-7: its own title only starts Mario Kart 7 with the CTGP-7 plugin. With our order it
       never got that far on Old 3DS (field logs 1.5.0-1.7.0: 50 reboots into it on 27 consoles,
       none came back unless the recorder starts with the console; Reddit 2026-11-26). Our plugin
       never ran in it, so PLG_TRY_FS could not learn it. */
    0x03070C00u,
};
static u32 g_noPlg[NO_PLG_MAX];
static u32 g_noPlgCount;
static u32 g_plgTid;               /* this start's game gets our launcher plugin: its low title id; 0 none */
static u64 g_plgTryAt;             /* our plugin got into the game then (PLG_TRY_FS written); 0 not watched */

static bool NoPlugin(u32 tidLow)
{
    for (u32 i = 0; i < sizeof(NO_PLG_BUILTIN) / sizeof(NO_PLG_BUILTIN[0]); i++)
        if (NO_PLG_BUILTIN[i] == tidLow)
            return true;
    for (u32 i = 0; i < g_noPlgCount; i++)
        if (g_noPlg[i] == tidLow)
            return true;
    return false;
}

static const char *MemModeName(u32 mode)
{
    switch (mode)
    {
    case 0: return "64 MB";
    case 2: return "96 MB";
    case 3: return "80 MB";
    case 4: return "72 MB";
    case 5: return "32 MB";
    case 6: return "New 3DS 124 MB";
    case 7: return "New 3DS 178 MB";
    default: return "?";
    }
}

static Handle StealSession(const char *name)
{
    Handle h = 0;
    return R_SUCCEEDED(svcControlService(0 /* steal client session */, &h, name)) ? h : 0;
}

/* Rosalina's plg:ldr: one session, which loader holds only while it loads a plugin; a stolen copy
   as the fallback (that failed on O3DS 2026-11-08: no named session). -1 unknown, 0 off, 1 on */
static int PluginLoader(int set)
{
    /* A kernel port of Rosalina's, not a service (rosalina/source/main.c: isGlobalPort): through srv the
       request never came back, and the recorder hung in it (O3DS 2026-11-14 / 15: no line after the
       order was written; a start with the console in a game's memory mode stopped right here). One
       session at a time: loader holds it only while it loads a program. */
    Handle h = 0;
    Result rc = -1;
    for (u32 i = 0; i < 10 && R_FAILED(rc = svcConnectToPort(&h, "plg:ldr")); i++)
        svcSleepThread(20 * 1000 * 1000);
    if (R_FAILED(rc))
    {
        if (!g_plgQuiet)
            Log("plg:ldr: no session (rc %08lX)", (u32)rc);
        return -1;
    }
    u32 *cmd = getThreadCommandBuffer();
    int state = -1;
    if (set < 0)
    {
        cmd[0] = IPC_MakeHeader(2, 0, 0);   /* IsEnabled */
        if (R_SUCCEEDED(svcSendSyncRequest(h)) && R_SUCCEEDED((Result)cmd[1]))
            state = cmd[2] ? 1 : 0;
    }
    else
    {
        cmd[0] = IPC_MakeHeader(3, 1, 0);   /* SetState: Rosalina also saves its settings */
        cmd[1] = (u32)set;
        if (R_SUCCEEDED(svcSendSyncRequest(h)) && R_SUCCEEDED((Result)cmd[1]))
            state = set;
    }
    svcCloseHandle(h);
    return state;
}

/* The applet APT has in front (GetAppletManInfo): 0x101 HOME Menu, 0x300 the application; 0 not
   known. Back from HOME in a game with no launcher plugin of ours: Rosalina's plugin status word
   does not change there (it stays 0), so it cannot say that. */
static u32 AptActiveApplet(void)
{
    static bool failLogged;
    Handle h = 0;
    const Result rc = srvGetServiceHandle(&h, "APT:U");
    if (R_FAILED(rc))
    {
        if (!failLogged)
            Log("APT: no session (rc %08lX): no way to see the game back after HOME", (u32)rc);
        failLogged = true;
        return 0;
    }
    u32 *cmd = getThreadCommandBuffer();
    cmd[0] = IPC_MakeHeader(5, 1, 0);   /* GetAppletManInfo */
    cmd[1] = 0xFFFFFFFFu;               /* APTPOS_NONE */
    u32 active = 0;
    if (R_SUCCEEDED(svcSendSyncRequest(h)) && R_SUCCEEDED((Result)cmd[1]))
        active = cmd[5];
    svcCloseHandle(h);
    return active;
}

static bool SdFileExists(const char *path)
{
    Handle f = 0;
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, path), FS_OPEN_READ, 0)))
        return false;
    FSFILE_Close(f);
    return true;
}

/* user_param.bin: 1 ours (*tidLow, *resume set), 0 none, -1 someone else's */
static int ReadUserParam(u32 *tidLow, bool *resume)
{
    Handle f = 0;
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, USER_PARAM_FS), FS_OPEN_READ, 0)))
        return 0;
    struct { u32 magic; PluginLoadParams p; } buf;
    u32 got = 0;
    const bool ok = R_SUCCEEDED(FSFILE_Read(f, &got, 0, &buf, sizeof(buf))) && got == sizeof(buf) &&
                    buf.magic == USER_PARAM_MAGIC && strcmp(buf.p.path, LAUNCH_3GX_FS) == 0;
    FSFILE_Close(f);
    if (ok && tidLow)
        *tidLow = buf.p.lowTitleId;
    if (ok && resume)
        *resume = buf.p.config[0] == ORDER_RESUME;
    return ok ? 1 : -1;
}

/* The game has a 3GX plugin of the user's own: /luma/plugins/default.3gx, or a .3gx in
   /luma/plugins/<title id>/ (where Rosalina looks). Our launcher order would load our plugin
   instead of it (cheats, CTRPF menus, mods gone for that game): no order then, the recording
   runs in the light profile. Unsure (an SD error, a long folder): taken as yes.
   From the Yu edition (Yu08083/3ds-recorder, 2026-11-21). */
static bool GameHasPlugin(u64 tid)
{
    Handle h = 0;
    Result rc = FSUSER_OpenFile(&h, g_sd, fsMakePath(PATH_ASCII, "/luma/plugins/default.3gx"), FS_OPEN_READ, 0);
    if (R_SUCCEEDED(rc))
    {
        FSFILE_Close(h);
        return true;
    }
    if (R_SUMMARY(rc) != RS_NOTFOUND)
        return true;
    char path[48];
    snprintf(path, sizeof(path), "/luma/plugins/%016llX", tid);
    rc = FSUSER_OpenDirectory(&h, g_sd, fsMakePath(PATH_ASCII, path));
    if (R_FAILED(rc))
        return R_SUMMARY(rc) != RS_NOTFOUND;
    bool found = false;
    u32 scanned = 0, n = 0;
    FS_DirectoryEntry e;
    while (scanned < 32 && R_SUCCEEDED(rc = FSDIR_Read(h, &n, 1, &e)) && n)
    {
        scanned++;
        if ((e.attributes & FS_ATTRIBUTE_DIRECTORY) || e.name[0] == '.')
            continue;
        u32 len = 0;
        while (len < sizeof(e.name) / sizeof(e.name[0]) && e.name[len])
            len++;
        if (len > 4 && e.name[len - 4] == '.' && e.name[len - 3] == '3' && (e.name[len - 2] | 0x20) == 'g' &&
            (e.name[len - 1] | 0x20) == 'x')
        {
            found = true;
            break;
        }
    }
    FSDIR_Close(h);
    return found || R_FAILED(rc) || scanned == 32;
}

/* Started by the app right after it ended the older recorder (an update): that one may still be
   going away, its megabytes of SYSTEM memory being given back. Asking the kernel how much memory
   is free (svcGetSystemInfo) just then panicked it once (O3DS XL, the 1.5.0 update, 2026-11-21:
   pc FFF1C1D8 lr FFF14754, in the "memory mode" line). So nothing asks before no other process of
   this title is left, plus a moment for its memory (at most 3 s). Returns the ms waited. */
static u32 g_olderWaitMs;
static u32 OlderModuleGone(void)
{
    s64 own = 0;
    if (R_FAILED(svcGetProcessInfo(&own, CUR_PROCESS_HANDLE, 0x10001)) || !own)
        return 0;
    const u64 t0 = Ticks();
    bool seen = false;
    for (u32 round = 0; round < 60; round++)   /* 50 ms each */
    {
        u32 pids[64];
        s32 n = 0;
        bool older = false;
        if (R_SUCCEEDED(svcGetProcessList(&n, pids, 64)))
            for (s32 i = 0; i < n && !older; i++)
            {
                Handle h = 0;
                s64 tid = 0;
                if (pids[i] == g_ownPid || R_FAILED(svcOpenProcess(&h, pids[i])))
                    continue;
                older = R_SUCCEEDED(svcGetProcessInfo(&tid, h, 0x10001)) && tid == own;
                svcCloseHandle(h);
            }
        if (!older)
            break;
        seen = true;
        svcSleepThread(50 * 1000 * 1000);
    }
    if (seen)   /* gone from the list: a moment more for the kernel to take its memory back */
        svcSleepThread(300 * 1000 * 1000);
    return seen ? (u32)(TicksToUs64(Ticks() - t0) / 1000u) : 0;
}

/* The replay buffer ran with the normal memory profile and a recording takes over from it: its memory
   is back, but HOME Menu (or the game) may still hold some for a moment. The recording then started
   with the light profile (a 1 MB ring) and lost 321 frames of 1810 (Mario Kart 7, 0.3 s after the
   buffer and 4 s after HOME, O3DS 2026-11-23), while the next one a minute later had the normal one
   and lost none. Up to 1 s for SYSTEM memory to come back over LITE_BELOW; asked at most 3 times,
   0.5 s apart (asking for free memory while it changes is what panicked the kernel: FFF1C1D8). */
static void WaitMemoryBack(void)
{
    const u32 first = osGetMemRegionFree(MEMREGION_SYSTEM);
    if (first >= LITE_BELOW)
        return;
    u32 now = first, waited = 0;
    while (now < LITE_BELOW && waited < 1000)
    {
        svcSleepThread(500 * 1000 * 1000);
        waited += 500;
        now = osGetMemRegionFree(MEMREGION_SYSTEM);
    }
    Log("recording after the replay buffer: SYSTEM free %lu KB, waited %lu ms: %lu KB (%s profile)", first / KB, waited,
        now / KB, now >= LITE_BELOW ? "normal" : "still light");
}

/* At start: in which memory mode, whether the launcher plugin started us; removes our order.
   True: a recording ran when the game rebooted the console, so it goes on. */
static bool AfterReboot(void)
{
    const u32 mode = OS_KernelConfig->app_memtype;
    u32 tidLow = 0;
    bool resume = false;
    const int order = ReadUserParam(&tidLow, &resume);
    /* started with the console: the game and its plugin come later, AfterPluginUp cleans up
       (EarlyLoader has already taken back an order for a game in the no-plugin list) */
    const bool keep = g_bootStart && mode != 0 && mode < 6 && order > 0;
    g_orderKept = keep;
    g_plgTid = order > 0 && mode != 0 && mode < 6 ? tidLow : 0;
    if (order > 0 && !keep)
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, USER_PARAM_FS));
    const bool weTurnedOn = !keep && SdFileExists(PLG_BY_US_FS);
    if (weTurnedOn && PluginLoader(0) == 0)   /* the record goes only once the loader is off */
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, PLG_BY_US_FS));
    Log("memory mode %lu (%s): APPLICATION %lu KB, SYSTEM free %lu KB of %lu KB, BASE free %lu KB; launcher order %s%s",
        mode, MemModeName(mode), OS_KernelConfig->memregion_sz[0] / KB, osGetMemRegionFree(MEMREGION_SYSTEM) / KB,
        OS_KernelConfig->memregion_sz[1] / KB, osGetMemRegionFree(MEMREGION_BASE) / KB,
        keep ? "found, kept until the plugin is in the game" : order > 0 ? "found (started by the plugin?), removed" : order < 0 ? "of another program, left" : "none",
        weTurnedOn ? "; plugin loader turned off again" : "");
    if (order > 0)
        Log("launcher order was for title %08lX%s", tidLow, resume ? ": the recording goes on in 2 s" : "");
    /* only right after that game's reboot (an old order must not start a recording in another one) */
    resume = resume && order > 0 && mode != 0;
    if (resume)   /* the recording that game's start stopped goes on: nothing to explain in the app */
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, STOPPED_FS));
    return resume;
}

/* At 0x100 (not a power-off), before anything else: if a game that reboots the console into its
   memory mode is about to start, leave Rosalina the order to load the launcher plugin into it.
   Quick and without log lines: pm kills the recorder ~1.5 s after 0x100, and once a recording had
   been saved first the order was never written (O3DS 2026-11-08). No exheader read either: an Old
   3DS reboots before an application only when its memory mode differs from the current one, so an
   application title in the reboot parameters is such a game. LogGameOrder() tells afterwards. */
static struct {
    const char *skip;   /* why no order, NULL: written */
    Result rc;
    u64 tid;
    u32 done;
} g_order;

static void WriteGameOrder(bool wasRecording)
{
    memset(&g_order, 0, sizeof(g_order));
    s64 n3ds = 0;
    svcGetSystemInfo(&n3ds, 0x10000, 0x201);
    if (n3ds)
    {
        g_order.skip = "New 3DS: no reboot for such games";
        return;
    }
    Handle pm = StealSession("pm:app");
    if (!pm)
    {
        g_order.skip = "no pm:app session";
        return;
    }
    static u8 params[0x1000];
    *pmAppGetSessionHandle() = pm;
    g_order.rc = PMAPP_GetFIRMLaunchParams(params, sizeof(params));
    *pmAppGetSessionHandle() = 0;
    svcCloseHandle(pm);
    /* the title NS starts after the reboot: +0x508 on O3DS 2026-11-08; the first application id */
    for (u32 o = 0x500; R_SUCCEEDED(g_order.rc) && o < 0x540 && !g_order.tid; o += 8)
    {
        u64 v;
        memcpy(&v, params + o, 8);
        if ((u32)(v >> 32) == 0x00040000u && (u32)v != 0)
            g_order.tid = v;
    }
    if (!g_order.tid)
    {
        g_order.skip = "not into a game";
        return;
    }
    if (NoPlugin((u32)g_order.tid))
    {
        g_order.skip = "the game needs all of its memory: no-plugin list";
        return;
    }
    if (!SdFileExists(LAUNCH_3GX_FS))
    {
        g_order.skip = "no launcher plugin " LAUNCH_3GX_FS;
        return;
    }
    if (ReadUserParam(NULL, NULL) < 0)
    {
        g_order.skip = USER_PARAM_FS " belongs to another program";
        return;
    }
    if (GameHasPlugin(g_order.tid))
    {
        g_order.skip = "the game has its own plugin (kept; the recording runs in the light profile)";
        return;
    }
    struct { u32 magic; PluginLoadParams p; } buf;
    memset(&buf, 0, sizeof(buf));
    buf.magic = USER_PARAM_MAGIC;
    buf.p.noFlash = 1;
    /* PLG_STRATEGY_MODE3: the plugin's 2 MB come from the game's own region, not from SYSTEM.
       With the default (swap: SYSTEM, written to SD while HOME is open) Rosalina could not take them
       back when the game was closed from HOME and asked for a reboot (0xD86007F3, O3DS 2026-11-08). */
    buf.p.memoryStrategy = 1;
    buf.p.persistent = 0;
    buf.p.lowTitleId = (u32)g_order.tid;
    buf.p.config[0] = wasRecording ? ORDER_RESUME : 0;
    buf.p.config[1] = ORDER_OWNER;   /* MapPluginMemory maps only a plugin started by this order */
    buf.p.config[2] = (u32)g_order.tid;
    snprintf(buf.p.path, sizeof(buf.p.path), "%s", LAUNCH_3GX_FS);
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, "/luma/plugins"), 0);
    /* written whole to a file of ours first, then renamed: a power-off while writing leaves no
       half order for Rosalina (from the Yu edition) */
    const FS_Path tmp = fsMakePath(PATH_ASCII, ORDER_TMP_FS);
    FSUSER_DeleteFile(g_sd, tmp);
    Handle f = 0;
    g_order.rc = FSUSER_OpenFile(&f, g_sd, tmp, FS_OPEN_WRITE | FS_OPEN_CREATE, 0);
    if (R_SUCCEEDED(g_order.rc))
    {
        g_order.rc = FSFILE_Write(f, &g_order.done, 0, &buf, sizeof(buf), FS_WRITE_FLUSH);
        const Result closed = FSFILE_Close(f);
        if (R_SUCCEEDED(g_order.rc))
            g_order.rc = closed;
    }
    if (R_SUCCEEDED(g_order.rc) && g_order.done == sizeof(buf))
    {
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, USER_PARAM_FS));
        g_order.rc = FSUSER_RenameFile(g_sd, tmp, g_sd, fsMakePath(PATH_ASCII, USER_PARAM_FS));
    }
    if (R_FAILED(g_order.rc) || g_order.done != sizeof(buf))
    {
        FSUSER_DeleteFile(g_sd, tmp);
        g_order.skip = "writing failed";
    }
}

/* After the recording is saved: the log line, and the plugin loader on if it is off. */
static void LogGameOrder(bool wasRecording)
{
    if (g_order.skip)
    {
        Log("reboot: no launcher order (%s; title %016llX, rc %08lX)", g_order.skip, g_order.tid, g_order.rc);
        return;
    }
    Log("reboot into game %016llX: launcher order written%s", g_order.tid,
        wasRecording ? ", the recording goes on there" : "");
    Log("reboot: asking the plugin loader for its state");
    const int loader = PluginLoader(-1);
    if (loader == 0)
    {
        Handle f = 0;   /* the record first: pm can end the module right after the loader is on */
        if (R_SUCCEEDED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, PLG_BY_US_FS), FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
            FSFILE_Close(f);
        const int now = PluginLoader(1);
        if (now != 1)
            FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, PLG_BY_US_FS));
        Log("reboot: plugin loader was off, turned on: %s", now == 1 ? "ok" : "failed");
    }
    else
        Log("reboot: plugin loader %s", loader == 1 ? "on" : "state unknown");
}

/* ------------------------------------------------------------------ launch on startup */

/* autostart=on (the app's Settings): the recorder starts with the console, and again after a game's
   reboot into its memory mode. pm starts NS with its dependencies each time (Luma3DS pm/launch.c:
   autolaunchSysmodules); the recorder goes first into the dependency list of NS's first dependency
   (ptm on the consoles seen) through Luma's exheader override /luma/titles/<that title>/exheader.bin,
   which needs "Enable game patching" and "Load external FIRMs and modules". NS's own exheader is
   left alone (3DS UA keeps one there). The rules are in autostart.h; here the console's side:
     - the host and its exheader are read from loader on this console (nothing built in), the way pm
       does (a New 3DS title first there), and the place is taken only when a missing recorder file
       cannot stop the console's start (auto_safe);
     - the override is written whole under another name, read back and renamed (loader stops on a
       file of a wrong size), then asked back from loader: it must show the recorder;
     - a start with the console that did not get to HOME Menu or a program takes the override away
       at the next start (BootGuard), so at most one start goes wrong. */
#define AUTO_NS_DEFAULT 0x0004013000008002ULL
#define AUTO_PTM_TID    0x0004013000002202ULL
#define AUTO_REC_FS     DIR_FS "/.autostart"           /* where the override is (its path), for the app's removal too */
#define BOOT_TRY_FS     DIR_FS "/.boot_try"            /* a start with the console is under way */
#define AUTO_BLOCK_FS   DIR_FS "/.autostart_failed"    /* such a start failed: no override until the setting is switched again */
#define BOOT_START_US   15000000ull   /* started this soon after the kernel: with the console (4.3-4.5 s, O3DS 2026-11-15) */
#define BOOT_OK_US      20000000ull
#define AUTO_LUMA_MIN   0x0D0000u     /* 13.0: the pm and loader code this relies on was read in 12.0-13.5, tried on 13.5 */

static char g_autoPath[72];
static bool g_bootTry;        /* BOOT_TRY_FS is there, to be removed */
static u64  g_startTick, g_bootWaitMs;

/* A title's exheader as loader gives it to pm (overrides applied), registered as pm does
   (pm/source/info.c registerProgram: on a New 3DS its own build of a system title first). */
static Result LoaderExheaderOf(Handle h, u64 tid, u8 *out)
{
    u32 *cmd = getThreadCommandBuffer();
    FS_ProgramInfo info;
    memset(&info, 0, sizeof(info));
    info.programId = tid;
    info.mediaType = MEDIATYPE_NAND;
    cmd[0] = IPC_MakeHeader(2, 8, 0);   /* RegisterProgram */
    memcpy(&cmd[1], &info, sizeof(info));
    memcpy(&cmd[5], &info, sizeof(info));
    Result rc = svcSendSyncRequest(h);
    if (R_SUCCEEDED(rc))
        rc = (Result)cmd[1];
    if (R_FAILED(rc))
        return rc;
    u64 prog = 0;
    memcpy(&prog, &cmd[2], 8);
    u32 *sb = getThreadStaticBuffers();
    const u32 sb0 = sb[0], sb1 = sb[1];
    sb[0] = IPC_Desc_StaticBuffer(AUTO_EXH_SIZE, 0);
    sb[1] = (u32)out;
    cmd[0] = IPC_MakeHeader(4, 2, 0);   /* GetProgramInfo */
    memcpy(&cmd[1], &prog, 8);
    rc = svcSendSyncRequest(h);
    if (R_SUCCEEDED(rc))
        rc = (Result)cmd[1];
    sb[0] = sb0;
    sb[1] = sb1;
    cmd[0] = IPC_MakeHeader(3, 2, 0);   /* UnregisterProgram */
    memcpy(&cmd[1], &prog, 8);
    svcSendSyncRequest(h);
    return rc;
}

static Result LoaderExheader(u64 tid, u8 *out)
{
    /* loader's two sessions belong to pm and Rosalina: a copy of one */
    const Handle h = StealSession("Loader");
    if (!h)
        return (Result)0xE0000010;
    Result rc = -1;
    if (g_isNew3ds)
        rc = LoaderExheaderOf(h, (tid & ~AUTO_N3DS_MASK) | AUTO_N3DS_BIT, out);
    if (R_FAILED(rc))
        rc = LoaderExheaderOf(h, tid & ~AUTO_N3DS_MASK, out);
    svcCloseHandle(h);
    return rc;
}

static u32 ReadSmall(const char *path, void *buf, u32 size, bool exact)
{
    Handle f = 0;
    u32 got = 0;
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, path), FS_OPEN_READ, 0)))
        return 0;
    u64 fileSize = 0;
    FSFILE_GetSize(f, &fileSize);
    if ((exact && fileSize != size) || R_FAILED(FSFILE_Read(f, &got, 0, buf, size)))
        got = 0;
    FSFILE_Close(f);
    return got;
}

static bool WriteSmall(const char *path, const void *buf, u32 size)
{
    Handle f = 0;
    u32 done = 0;
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, path));
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, path), FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
        return false;
    const Result rc = size ? FSFILE_Write(f, &done, 0, buf, size, FS_WRITE_FLUSH) : 0;
    FSFILE_Close(f);
    return R_SUCCEEDED(rc) && done == size;
}

/* The application's title id (0: none). */
static u64 ApplicationTid(void)
{
    const u32 pid = ApplicationPid();
    Handle h = 0;
    s64 tid = 0;
    if (!pid || R_FAILED(svcOpenProcess(&h, pid)))
        return 0;
    if (R_FAILED(svcGetProcessInfo(&tid, h, 0x10001)))
        tid = 0;
    svcCloseHandle(h);
    return (u64)tid;
}

static void CoresLoad(void)
{
    g_coresLoaded = true;
    const u32 n = ReadSmall(CORES_FS, g_cores, sizeof(g_cores), false);
    g_coresN = n / sizeof(CoreMemo);
}

/* 1: the game's core, 0: the system core, -1: not measured */
static int CoresFind(u64 tid)
{
    for (u32 i = 0; i < g_coresN; i++)
        if (g_cores[i].tidLow == (u32)tid)
            return g_cores[i].gameCore;
    return -1;
}

static void CoresNote(u64 tid, bool gameCore)
{
    if (!tid || CoresFind(tid) == (int)gameCore)
        return;
    u32 i = 0;
    while (i < g_coresN && g_cores[i].tidLow != (u32)tid)
        i++;
    if (i == g_coresN)
    {
        if (g_coresN == CORES_MAX)   /* full: the oldest goes */
            memmove(g_cores, g_cores + 1, sizeof(CoreMemo) * --g_coresN), i = g_coresN;
        g_coresN++;
    }
    g_cores[i] = (CoreMemo){ (u32)tid, (u8)gameCore, { 0 } };
    g_coresDirty = true;
}

static void CoresFlush(void)
{
    if (g_coresDirty && g_sd && WriteSmall(CORES_FS, g_cores, g_coresN * sizeof(CoreMemo)))
        g_coresDirty = false;
}

/* ------------------------------------------------------------------ games without the launcher plugin */

/* NO_PLG_FS: a title id a line (16 or 8 hex digits), ';' or '#' starts a comment line. */
static void LoadNoPlugin(void)
{
    static char buf[1024];
    const u32 n = ReadSmall(NO_PLG_FS, buf, sizeof(buf) - 1u, false);
    buf[n] = 0;
    g_noPlgCount = 0;
    for (char *p = buf; *p && g_noPlgCount < NO_PLG_MAX;)
    {
        char *end = strchr(p, '\n');
        if (end)
            *end = 0;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p && *p != ';' && *p != '#')
        {
            char *e = NULL;
            const u32 v = (u32)strtoull(p, &e, 16);
            if (e != p && v)
                g_noPlg[g_noPlgCount++] = v;
        }
        if (!end)
            break;
        p = end + 1;
    }
}

static void AddNoPlugin(u32 tidLow)
{
    if (NoPlugin(tidLow))
        return;
    static char buf[1024 + 64];
    u32 n = ReadSmall(NO_PLG_FS, buf, 1024u, false);
    if (n >= 1024u)   /* a long list of the user's: not rewritten (it could lose its end); this start only */
    {
        if (g_noPlgCount < NO_PLG_MAX)
            g_noPlg[g_noPlgCount++] = tidLow;
        Log("launcher plugin: %s is full, game %08lX left out of it", NO_PLG_FS, tidLow);
        return;
    }
    if (!n)
        n = (u32)snprintf(buf, sizeof(buf), "; Games 3DS Recorder does not load its launcher plugin into (Old 3DS, games that need\n"
                                           "; extra memory). One title id a line. Delete a line to try that game with it again.\n");
    if (buf[n - 1] != '\n')
        buf[n++] = '\n';
    n += (u32)snprintf(buf + n, sizeof(buf) - n, "%016llX\n", 0x0004000000000000ULL | tidLow);
    WriteSmall(NO_PLG_FS, buf, n);
    if (g_noPlgCount < NO_PLG_MAX)
        g_noPlg[g_noPlgCount++] = tidLow;
}

/* At start: the list, and whether the last game with our plugin went down within 30 s of it with
   no power-off and no closing (a crash or a hang: the console was turned off by force). */
static void PluginTryCheck(void)
{
    if (!g_sd)
        return;
    LoadNoPlugin();
    char buf[24];
    const u32 n = ReadSmall(PLG_TRY_FS, buf, sizeof(buf) - 1u, false);
    if (!n)
        return;
    buf[n] = 0;
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, PLG_TRY_FS));
    const u32 tid = (u32)strtoull(buf, NULL, 16);
    if (!tid)
        return;
    AddNoPlugin(tid);
    Log("launcher plugin: game %08lX went down within %lu s of it: no launcher plugin for it from now on (%s)",
        tid, (u32)(PLG_TRY_OK_US / 1000000u), NO_PLG_FS);
}

/* Our plugin is in the game: watched until the game has run 30 s with it. */
static void PluginTryStart(void)
{
    static bool tried;   /* once a start: status 1 comes again after each HOME */
    if (!g_plgTid || tried)
        return;
    tried = true;
    char buf[24];
    const int n = snprintf(buf, sizeof(buf), "%08lX\n", g_plgTid);
    if (WriteSmall(PLG_TRY_FS, buf, (u32)n))
        g_plgTryAt = Ticks();
}

static void PluginTryEnd(const char *why)
{
    if (!g_plgTryAt)
        return;
    g_plgTryAt = 0;
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, PLG_TRY_FS));
    Log("launcher plugin: game %08lX %s", g_plgTid, why);
}

/* Rosalina read our order at its own start: new load parameters for no title take it back
   (plg:ldr 4, SetPluginLoadParameters; file_loader.c uses them only for a matching title, so the
   game gets its own plugins, if any, as without the recorder). True: taken back. */
static bool PluginOrderCancel(void)
{
    Handle h = 0;
    Result rc = -1;
    for (u32 i = 0; i < 10 && R_FAILED(rc = svcConnectToPort(&h, "plg:ldr")); i++)
        svcSleepThread(20 * 1000 * 1000);
    if (R_FAILED(rc))
        return false;
    static char path[256];
    static u32 config[32];
    u32 *cmd = getThreadCommandBuffer();
    cmd[0] = IPC_MakeHeader(4, 2, 4);
    cmd[1] = 0u | (0u << 8) | (0u << 16);   /* noFlash 0, strategy swap (Rosalina's default, not mode3), not persistent */
    cmd[2] = 0xFFFFFFFFu;                    /* no title has it */
    cmd[3] = IPC_Desc_Buffer(sizeof(path), IPC_BUFFER_R);
    cmd[4] = (u32)path;
    cmd[5] = IPC_Desc_Buffer(sizeof(config), IPC_BUFFER_R);
    cmd[6] = (u32)config;
    rc = svcSendSyncRequest(h);
    if (R_SUCCEEDED(rc))
        rc = (Result)cmd[1];
    svcCloseHandle(h);
    return R_SUCCEEDED(rc);
}

/* The file at `path` is an exheader override that lists the recorder. */
static bool AutoOurs(const char *path)
{
    static u8 exh[AUTO_EXH_SIZE];
    return ReadSmall(path, exh, AUTO_EXH_SIZE, true) == AUTO_EXH_SIZE && auto_has(exh, REC_TITLE_ID);
}

/* The recorder's override is on the card (g_autoPath says where): the place AutoInstall wrote
   down, else ptm's (both builds), in case that note was lost. */
static bool AutoFind(void)
{
    char rec[sizeof(g_autoPath)];
    const u32 n = ReadSmall(AUTO_REC_FS, rec, sizeof(rec) - 1u, false);
    rec[n] = 0;
    if (n > 12 && strncmp(rec, "/luma/titles/", 13) == 0 && AutoOurs(rec))
    {
        snprintf(g_autoPath, sizeof(g_autoPath), "%s", rec);
        return true;
    }
    for (u32 i = 0; i < 2; i++)
    {
        snprintf(g_autoPath, sizeof(g_autoPath), "/luma/titles/%016llX/exheader.bin", AUTO_PTM_TID | (i ? AUTO_N3DS_BIT : 0));
        if (AutoOurs(g_autoPath))
            return true;
    }
    return false;
}

static void AutoRemove(const char *why)
{
    while (AutoFind())   /* every one of ours, should there be two */
    {
        const Result rc = FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, g_autoPath));
        char dir[72];
        snprintf(dir, sizeof(dir), "%s", g_autoPath);
        *strrchr(dir, '/') = 0;
        FSUSER_DeleteDirectory(g_sd, fsMakePath(PATH_ASCII, dir));   /* only when nothing else is in it */
        Log("launch on startup: %s removed (%s), rc %08lX", g_autoPath, why, (u32)rc);
        if (R_FAILED(rc))
            break;
    }
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, AUTO_REC_FS));
}

static void DepsText(const u64 *deps, u32 n, char *text, u32 cap)
{
    u32 len = 0;
    text[0] = 0;
    for (u32 i = 0; i < n && len + 10 < cap; i++)
        len += (u32)snprintf(text + len, cap - len, " %08lX", (u32)deps[i]);
}

/* Puts the override in place. REC_AUTO_*: what the app tells. */
static u32 AutoInstall(void)
{
    static u8 exh[AUTO_EXH_SIZE], back[AUTO_EXH_SIZE];
    static u64 nsDeps[AUTO_MAX_DEPS], hostDeps[AUTO_MAX_DEPS];
    char text[48 * 9 + 8];
    s64 luma = 0, lumaVer = 0;
    svcGetSystemInfo(&luma, 0x10000, 3);
    svcGetSystemInfo(&lumaVer, 0x10000, 0);
    /* Luma's options: loader reads a system title's exheader.bin only with both */
    const bool options = ((luma >> 2) & 1) && ((luma >> 1) & 1);
    if (SdFileExists(AUTO_BLOCK_FS))
    {
        Log("launch on startup: left out, the last start with the console did not finish (" AUTO_BLOCK_FS ")");
        return REC_AUTO_FAILED_START;
    }
    if (AutoFind())
    {
        Log("launch on startup: %s is there (Luma game patching %s, external modules %s)", g_autoPath, (luma >> 2) & 1 ? "on" : "OFF",
            (luma >> 1) & 1 ? "on" : "OFF");
        return options ? REC_AUTO_ON : REC_AUTO_NO_PATCHING;
    }
    if (!options)
    {
        /* nothing is written that Luma would not show back (the check below) */
        Log("launch on startup: not set up, Luma game patching %s, external modules %s", (luma >> 2) & 1 ? "on" : "OFF",
            (luma >> 1) & 1 ? "on" : "OFF");
        return REC_AUTO_NO_PATCHING;
    }
    if (((u32)lumaVer >> 8) < AUTO_LUMA_MIN)
    {
        Log("launch on startup: not set up, Luma %lu.%lu is older than 13.0", ((u32)lumaVer >> 24) & 0xFF, ((u32)lumaVer >> 16) & 0xFF);
        return REC_AUTO_UNSUPPORTED;
    }
    const u64 ns = OS_KernelConfig->ns_tid ? OS_KernelConfig->ns_tid : AUTO_NS_DEFAULT;
    Result rc = LoaderExheader(ns, exh);
    const u32 nNs = R_SUCCEEDED(rc) ? auto_deps(exh, g_isNew3ds, nsDeps) : 0;
    DepsText(nsDeps, nNs, text, sizeof(text));
    Log("launch on startup: NS %016llX (rc %08lX) depends on:%s", ns, (u32)rc, text);
    if (!nNs)
        return REC_AUTO_UNSUPPORTED;
    const u64 host = nsDeps[0];
    rc = LoaderExheader(host, exh);
    if (R_FAILED(rc))
    {
        Log("launch on startup: no exheader of %016llX (rc %08lX)", host, (u32)rc);
        return REC_AUTO_UNSUPPORTED;
    }
    const u64 tid = auto_title(exh);
    const u32 nHost = auto_deps(exh, g_isNew3ds, hostDeps);
    DepsText(hostDeps, nHost, text, sizeof(text));
    Log("launch on startup: host %016llX (asked as %016llX) depends on:%s", tid, host, text);
    snprintf(g_autoPath, sizeof(g_autoPath), "/luma/titles/%016llX/exheader.bin", tid);
    const bool there = SdFileExists(g_autoPath);
    if ((tid & ~AUTO_N3DS_MASK) != host || auto_has(exh, REC_TITLE_ID) || there ||
        !auto_safe(nsDeps, nNs, hostDeps, nHost, REC_TITLE_ID) || !auto_insert_first(exh, REC_TITLE_ID))
    {
        Log("launch on startup: not set up (the recorder %s the host's dependencies; a file at %s: %s; safe for a missing recorder: %s)",
            auto_has(exh, REC_TITLE_ID) ? "is among" : "is not among", g_autoPath, there ? "yes, not ours" : "no",
            auto_safe(nsDeps, nNs, hostDeps, nHost, REC_TITLE_ID) ? "yes" : "NO");
        return REC_AUTO_UNSUPPORTED;
    }
    char dir[72], tmp[96];
    snprintf(dir, sizeof(dir), "%s", g_autoPath);
    *strrchr(dir, '/') = 0;
    snprintf(tmp, sizeof(tmp), "%s/exheader.tmp", dir);
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, "/luma/titles"), 0);
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, dir), 0);
    /* only a file that reads back whole gets the name Luma looks for */
    const bool whole = WriteSmall(tmp, exh, AUTO_EXH_SIZE) && ReadSmall(tmp, back, AUTO_EXH_SIZE, true) == AUTO_EXH_SIZE &&
                       memcmp(exh, back, AUTO_EXH_SIZE) == 0;
    Result rn = -1;
    if (whole)
        rn = FSUSER_RenameFile(g_sd, fsMakePath(PATH_ASCII, tmp), g_sd, fsMakePath(PATH_ASCII, g_autoPath));
    if (R_FAILED(rn))
    {
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, tmp));
        FSUSER_DeleteDirectory(g_sd, fsMakePath(PATH_ASCII, dir));
        Log("launch on startup: %s NOT written (whole %d, rename rc %08lX)", g_autoPath, whole, (u32)rn);
        return REC_AUTO_ERROR;
    }
    /* what pm will get: loader must show the recorder first now, else the file means nothing here
       (another path on this console, an option) and goes again */
    rc = LoaderExheader(host, back);
    if (R_FAILED(rc) || auto_dep(back, 0) != REC_TITLE_ID || auto_title(back) != tid)
    {
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, g_autoPath));
        FSUSER_DeleteDirectory(g_sd, fsMakePath(PATH_ASCII, dir));
        Log("launch on startup: loader does not show the override (rc %08lX, first dependency %016llX): removed", (u32)rc,
            R_SUCCEEDED(rc) ? auto_dep(back, 0) : 0ull);
        return REC_AUTO_UNSUPPORTED;
    }
    WriteSmall(AUTO_REC_FS, g_autoPath, (u32)strlen(g_autoPath));
    Log("launch on startup: %s installed, loader shows it (%lu dependencies of the host follow the recorder)", g_autoPath, nHost);
    return REC_AUTO_ON;
}

/* After the settings are read: the override follows autostart=on / off. */
static void AutoApply(void)
{
    if (!g_sd)
        return;
    if (!g_cfgKeys)
    {
        Log("launch on startup: left as it is, config.ini has no settings in it");
        return;
    }
    if (g_cfg.autostart)
        g_shared.autoState = AutoInstall();
    else
    {
        AutoRemove("launch on startup is off");
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, AUTO_BLOCK_FS));
        g_shared.autoState = REC_AUTO_OFF;
    }
}

/* First thing in main(): a start with the console comes before the SD card is there. */
static void BootWait(void)
{
    const u64 t0 = Ticks();
    g_startTick = t0;
    g_bootStart = TicksToUs64(t0) < BOOT_START_US;
    for (u32 i = 0; i < 120; i++)
    {
        FS_Archive sd = 0;
        if (R_SUCCEEDED(FSUSER_OpenArchive(&sd, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""))))
        {
            FSUSER_CloseArchive(sd);
            break;
        }
        svcSleepThread(250 * 1000 * 1000);
    }
    if (access("sdmc:/3ds", F_OK) != 0)
        archiveMountSdmc();
}

/* ptm and mcu come up after the recorder when pm starts it with the console (2.6 s, O3DS). */
static void BootWaitServices(void)
{
    for (u32 i = 0; i < 240; i++)
    {
        Handle a = 0, b = 0;
        const bool ok = R_SUCCEEDED(srvGetServiceHandle(&a, "ptm:u")) && R_SUCCEEDED(srvGetServiceHandle(&b, "mcu::HWC"));
        if (a)
            svcCloseHandle(a);
        if (b)
            svcCloseHandle(b);
        if (ok)
            break;
        svcSleepThread(250 * 1000 * 1000);
    }
    g_bootWaitMs = TicksToUs64(Ticks() - g_startTick) / 1000u;
}

/* A start with the console that did not get as far as HOME Menu or a program (the recorder or the
   console went down): the override goes, so the next start is a plain one. Before anything else
   the recorder does at start-up, right after the card is there. */
static void BootGuard(void)
{
    const FS_Path mark = fsMakePath(PATH_ASCII, BOOT_TRY_FS);
    if (!g_sd)
        return;
    if (!AutoFind())
    {
        FSUSER_DeleteFile(g_sd, mark);
        return;
    }
    if (SdFileExists(BOOT_TRY_FS))
    {
        AutoRemove("the last start with the console did not finish");
        WriteSmall(AUTO_BLOCK_FS, "", 0);
        FSUSER_DeleteFile(g_sd, mark);
        return;
    }
    if (g_bootStart)
    {
        WriteSmall(BOOT_TRY_FS, "", 0);
        g_bootTry = true;
    }
}

/* HOME Menu, an applet or a program runs: the console came up (system modules alone do not count:
   with the override wrong they could run behind a black screen). */
static bool SystemUp(void)
{
    u32 pids[64];
    s32 n = 0;
    if (R_FAILED(svcGetProcessList(&n, pids, 64)))
        return false;
    for (s32 i = 0; i < n; i++)
    {
        Handle h = 0;
        if (pids[i] == g_ownPid || R_FAILED(svcOpenProcess(&h, pids[i])))
            continue;
        s64 tid = 0;
        const bool ok = R_SUCCEEDED(svcGetProcessInfo(&tid, h, 0x10001));
        svcCloseHandle(h);
        const u32 high = (u32)((u64)tid >> 32);
        if (ok && (high == 0x00040000u || high == 0x00040010u || high == 0x00040030u))
            return true;
    }
    return false;
}

static void BootTryDone(const char *why)
{
    if (!g_bootTry)
        return;
    g_bootTry = false;
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, BOOT_TRY_FS));
    if (why)
        Log("start with the console: %s", why);
}

/* A start with the console in a game's memory mode (Old 3DS): the game is not there yet. With the
   plugin loader off the launcher plugin would not get into it (turning it on before the reboot
   does not last: Rosalina saves its settings from its menu thread, which has stopped by then; O3DS
   2026-11-15). On now, off again once the plugin is in (AfterPluginUp). Rosalina has read the order
   at its own start, whatever the loader's state. */
static void EarlyLoader(void)
{
    const u32 mode = OS_KernelConfig->app_memtype;
    u32 tidLow = 0;
    bool resume = false;
    if (!g_bootStart || !g_sd || mode == 0 || mode >= 6 || ReadUserParam(&tidLow, &resume) <= 0)
        return;
    const bool own = GameHasPlugin(0x0004000000000000ull | tidLow);
    if (NoPlugin(tidLow) || own)   /* the game needs all of its memory, or has its own plugin: the order is taken back */
    {
        u32 tries = 0;
        bool ok = false;
        for (; tries < 60 && !(ok = PluginOrderCancel()); tries++)   /* Rosalina's port: see below */
            svcSleepThread(100 * 1000 * 1000);
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, USER_PARAM_FS));
        Log("start with the console in memory mode %lu: game %08lX %s: launcher order taken back (%s, %lu tries)",
            mode, tidLow, own ? "has its own plugin" : "needs all of its memory", ok ? "ok" : "FAILED: the plugin may still go in", tries);
        return;
    }
    /* Rosalina makes its port once mcu is up (its main(): LumaConfig_LoadMcuConfig before the
       services): not there 5 s after the kernel (rc D88007FA), there at 5.5 s; the game starts
       ~10 s later (O3DS 2026-11-15). */
    int was = -1;
    u32 tries = 0;
    g_plgQuiet = true;
    for (; tries < 60 && (was = PluginLoader(-1)) < 0; tries++)
        svcSleepThread(100 * 1000 * 1000);
    g_plgQuiet = false;
    int now = was;
    if (was == 0)
    {
        WriteSmall(PLG_BY_US_FS, "", 0);   /* first: a kill right after turning it on keeps the record */
        if ((now = PluginLoader(1)) != 1)
            FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, PLG_BY_US_FS));
    }
    Log("start with the console in memory mode %lu: launcher order for %08lX, plugin loader was %s, now %s, %lu ms after the kernel (%lu tries)",
        mode, tidLow, was == 1 ? "on" : was == 0 ? "off" : "unknown", now == 1 ? "on" : now == 0 ? "off" : "unknown",
        (u32)(TicksToUs64(Ticks()) / 1000u), tries);
}

/* The launcher plugin is in the game (or will not come): the order and the loader's state go back. */
static void AfterPluginUp(const char *why)
{
    if (!g_orderKept)
        return;
    g_orderKept = false;
    const int order = ReadUserParam(NULL, NULL);
    if (order > 0)
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, USER_PARAM_FS));
    const bool weTurnedOn = SdFileExists(PLG_BY_US_FS);
    if (weTurnedOn && PluginLoader(0) == 0)   /* the record goes only once the loader is off */
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, PLG_BY_US_FS));
    Log("launcher order %s (%s)%s", order > 0 ? "removed" : "already gone", why, weTurnedOn ? "; plugin loader turned off again" : "");
}

/* ------------------------------------------------------------------ cut-off recordings */

typedef struct {
    u32 magic, version;
    u64 startMs;         /* the file header's startTimeMs */
    u64 safe;            /* a record starts here and everything before it is on the card */
} RecInfo;

/* INFO_FS during a recording: the newest record start that the writer has put on the card.
   From the writer thread, right after a block (the main loop polls the screens: an SD write
   there could cost frames). It never moves back: with the SD behind, all of the recent record
   starts can be past what is written. */
static u64 g_infoSafe;

static void WriteInfo(void)
{
    if (!g_infoFile)
        return;
    const u64 written = g_written;
    u64 safe = g_infoSafe > sizeof(R3dFileHeader) ? g_infoSafe : sizeof(R3dFileHeader);
    const u32 n = __atomic_load_n(&g_boundN, __ATOMIC_ACQUIRE);
    for (u32 i = n > BOUNDS ? n - BOUNDS : 0; i < n; i++) {
        const u64 b = g_bound[i % BOUNDS];
        if (b + sizeof(R3dRecHeader) <= written && b > safe)
            safe = b;
    }
    g_infoSafe = safe;
    const RecInfo info = {INFO_MAGIC, 1, g_recStartMs, safe};
    u32 done = 0;
    FSFILE_Write(g_infoFile, &done, 0, &info, sizeof(info), FS_WRITE_FLUSH);
}

static void OpenInfo(void)
{
    const FS_Path p = fsMakePath(PATH_ASCII, INFO_FS);
    g_infoFile = g_preInfo;   /* opened before the replay buffer stopped (PreTakeFiles) */
    g_preInfo = 0;
    if (!g_infoFile)
    {
        FSUSER_DeleteFile(g_sd, p);
        if (R_FAILED(FSUSER_OpenFile(&g_infoFile, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
            g_infoFile = 0;
    }
    g_boundN = 0;
    g_infoSafe = 0;
    WriteInfo();
}

static void CloseInfo(void)
{
    if (g_infoFile)
        FSFILE_Close(g_infoFile);
    g_infoFile = 0;
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, INFO_FS));
}

/* A record that can follow `prevUs` in a real recording (the card past the end holds whatever
   it held before: maybe an older recording's records, whose times do not fit). */
static bool RecordFits(const R3dRecHeader *h, u32 prevUs, bool haveTime, u64 at, u64 size)
{
    const u32 m = h->magic;
    if (m == R3D_MAGIC_PAD || m == R3D_MAGIC_DSPMEM)
        return h->len < 64u * MB && at + sizeof(*h) + h->len <= size;
    if (m != R3D_MAGIC_FRAME && m != R3D_MAGIC_XFRAME && m != R3D_MAGIC_YFRAME && m != R3D_MAGIC_HFRAME &&
        m != R3D_MAGIC_QFRAME && m != R3D_MAGIC_CFRAME &&
        m != R3D_MAGIC_AUDIO && m != R3D_MAGIC_END && m != R3D_MAGIC_INPUT)
        return false;
    if (h->len > 2u * MB || at + sizeof(*h) + h->len > size)
        return false;
    if (m == R3D_MAGIC_INPUT && (h->len & 15u || h->cols == 0 || h->cols > R3D_INPUT_MAX || h->screen != R3D_STREAM_INPUT))
        return false;
    if (m != R3D_MAGIC_AUDIO && m != R3D_MAGIC_END && m != R3D_MAGIC_INPUT && (h->screen & 0x3F) > 1)
        return false;
    return !haveTime || (h->timeUs + 2000000u >= prevUs && h->timeUs <= prevUs + 60000000u);
}

/* At start-up, before the next file is prepared (that deletes NEXT_FS): a recording cut off by
   power loss or a crash becomes a normal .r3d (without its R3DE end record; readers estimate). */
static void RecoverCutOff(void)
{
    const FS_Path pi = fsMakePath(PATH_ASCII, INFO_FS), pn = fsMakePath(PATH_ASCII, NEXT_FS);
    Handle fi = 0, fn = 0;
    RecInfo info;
    u32 got = 0;
    if (R_FAILED(FSUSER_OpenFile(&fi, g_sd, pi, FS_OPEN_READ, 0)))
        return;
    const bool okInfo = R_SUCCEEDED(FSFILE_Read(fi, &got, 0, &info, sizeof(info))) && got == sizeof(info) &&
                        info.magic == INFO_MAGIC;
    FSFILE_Close(fi);
    FSUSER_DeleteFile(g_sd, pi);
    if (!okInfo || R_FAILED(FSUSER_OpenFile(&fn, g_sd, pn, FS_OPEN_READ | FS_OPEN_WRITE, 0)))
        return;
    R3dFileHeader fh;
    u64 size = 0;
    FSFILE_GetSize(fn, &size);
    if (R_FAILED(FSFILE_Read(fn, &got, 0, &fh, sizeof(fh))) || got != sizeof(fh) || fh.magic != R3D_MAGIC_FILE ||
        fh.startTimeMs != info.startMs) {
        FSFILE_Close(fn);
        Log("cut-off recording: %s does not match %s, left alone", NEXT_FS, INFO_FS);
        return;
    }
    /* from the safe record on, as long as records look like this recording's */
    u64 at = info.safe >= sizeof(fh) && info.safe < size ? info.safe : sizeof(fh), end = at, last = at;
    u32 prevUs = 0, records = 0;
    bool haveTime = false, closed = false;   /* the first timed record (at the safe point) sets the time */
    for (;;) {
        R3dRecHeader h;
        if (R_FAILED(FSFILE_Read(fn, &got, at, &h, sizeof(h))) || got != sizeof(h))
            break;
        if (!RecordFits(&h, prevUs, haveTime, at, size))
            break;
        const bool delta = h.magic == R3D_MAGIC_XFRAME || h.magic == R3D_MAGIC_YFRAME || h.magic == R3D_MAGIC_HFRAME ||
                           h.magic == R3D_MAGIC_QFRAME || h.magic == R3D_MAGIC_CFRAME;
        last = at;
        at += sizeof(h) + (delta ? ((h.len + 15u) & ~15u) : h.len);
        end = at;
        records++;
        if (h.magic != R3D_MAGIC_PAD && h.magic != R3D_MAGIC_DSPMEM) {
            prevUs = h.timeUs;
            haveTime = true;
        }
        if (h.magic == R3D_MAGIC_END) {
            closed = true;
            break;
        }
    }
    /* the record at the cut may be only partly on the card (its tail is what the card held
       before): the last one is dropped, as nothing after it proves it complete */
    if (!closed && records) {
        end = last;
        records--;
    }
    if (end <= sizeof(fh)) {   /* cut off before its first frame reached the card: nothing to keep */
        FSFILE_Close(fn);
        FSUSER_DeleteFile(g_sd, pn);
        Log("cut-off recording: no frame on the card, deleted");
        return;
    }
    FSFILE_SetSize(fn, end);
    FSFILE_Close(fn);
    char name[32], path[96];
    FormatName(name, sizeof(name), info.startMs);
    snprintf(path, sizeof(path), REC_DIR_FS "/%s", name);
    const Result rn = FSUSER_RenameFile(g_sd, pn, g_sd, fsMakePath(PATH_ASCII, path));
    Log("cut-off recording recovered: %s, %llu KB (%lu records past the safe point, %lu s, %s), rename rc %08lX",
        name, end / KB, records, prevUs / 1000000u, closed ? "closed" : "no end record", (u32)rn);
    if (R_SUCCEEDED(rn)) {
        g_shared.recovered++;
        snprintf((char *)g_shared.recoveredFile, sizeof(g_shared.recoveredFile), "%s", name);
    }
}

/* One whole record, the largest there is. */
static u32 RecMax(void)
{
    return (sizeof(R3dRecHeader) + (u32)codec_xr32_max_size(400u * 240u) + 15u) & ~15u;
}

/* The room past a ring's end for one whole record, in pages (g_ringOver). */
static u32 RingOver(void)
{
    return (RecMax() + 0xFFFu) & ~0xFFFu;
}

_Static_assert(PLG_RING_BYTES % BLOCK_LITE == 0 && PLG_RING_BYTES >= 4u * BLOCK_LITE, "the plugin ring: whole write blocks");

static void MapRingMirror(void);

/* Maps the launcher plugin's heap (from its header at 0x07000000 in the game) once per game, and
   the ring's mirror after it. */
static bool MapPluginMemory(void)
{
    if (g_plgSize)
        return true;
    const u32 mode = OS_KernelConfig->app_memtype;
    if (mode == 0 || mode >= 6 || (*(const volatile u32 *)0x1FF800F0 & 0xFFFFu) == 0)
        return false;   /* not an extended-memory game on an Old 3DS, or no plugin in it */
    if (!g_plgTid)
        return false;   /* a plugin of someone else's (no order of ours this start): its heap is its own */
    const u32 pid = ApplicationPid();
    Handle game = 0;
    if (!pid || R_FAILED(svcOpenProcess(&game, pid)))
        return false;
    u32 magic = 0, heapVa = 0, heapSize = 0;
    Result rc = svcMapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_HDR_VA, game, 0x07000000u, 0x1000u, 0);
    if (R_SUCCEEDED(rc))
    {
        const volatile u32 *h = (const volatile u32 *)PLG_HDR_VA;
        magic = h[0];
        heapVa = h[2];
        heapSize = h[3];
        /* PluginHeader.config (+0x80) is our order's config: our plugin, not one of the user's */
        const bool ours = h[0x80 / 4 + 1] == ORDER_OWNER && h[0x80 / 4 + 2] == g_plgTid;
        svcUnmapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_HDR_VA, 0x1000u);
        if (!ours)
            Log("plugin in game %08lX was not started by our order: its memory is left alone", g_plgTid);
        if (!ours || magic != PLG_MAGIC || heapSize < MB || heapSize > 16u * MB || (heapVa & 0xFFFu))
            rc = -1;
        else
            /* MAPEXFLAGS_PRIVATE: mapped like our own heap (0xBB05), so FS writes and DMA accept it */
            rc = svcMapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_MEM_VA, game, heapVa, heapSize & ~0xFFFu, 1);
    }
    svcCloseHandle(game);
    if (R_SUCCEEDED(rc))
    {
        /* the SD must take writes straight from it (the writer does that), else SYSTEM as before */
        const FS_Path p = fsMakePath(PATH_ASCII, DIR_FS "/.plugin_memory_test");
        Handle f = 0;
        u32 done = 0;
        rc = FSUSER_OpenFile(&f, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0);
        if (R_SUCCEEDED(rc))
        {
            rc = FSFILE_Write(f, &done, 0, (const void *)PLG_MEM_VA, 0x1000u, FS_WRITE_FLUSH);
            FSFILE_Close(f);
        }
        FSUSER_DeleteFile(g_sd, p);
        if (R_SUCCEEDED(rc) && done == 0x1000u)
        {
            g_plgSize = heapSize & ~0xFFFu;
            g_plgHeapVa = heapVa;
        }
        else
        {
            svcUnmapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_MEM_VA, heapSize & ~0xFFFu);
            if (R_SUCCEEDED(rc))
                rc = -2;
        }
    }
    Log("launcher plugin memory: %s (rc %08lX, magic %08lX, heap %08lX, %lu KB)", R_SUCCEEDED(rc) ? "mapped" : "not used",
        rc, magic, heapVa, heapSize / KB);
    if (g_plgSize)
        MapRingMirror();   /* now, once: no recording runs in this memory yet */
    return R_SUCCEEDED(rc);
}

/* The plugin ring's mirror: the ring's first bytes mapped a second time right after the plugin's
   memory, where the ring ends (plgring.h). It is mapped once per game, with the plugin's memory
   (MapPluginMemory), for the one place the ring has there, and goes only with that memory
   (UnmapPluginMemory): mapping one again after an unmap failed every time (E0A01BF5). */
static u32 g_mirrorSize, g_mirrorOff;   /* a mirror is mapped: its size, and the ring's offset it shows */

/* The mirror shows the bytes at `ringOff` of the plugin's memory (the place is not in use now). */
static bool MirrorShows(u32 ringOff, u32 mark)
{
    volatile u32 *a = (volatile u32 *)(PLG_MEM_VA + ringOff), *b = (volatile u32 *)(PLG_MEM_VA + g_plgSize);
    const u32 keep = a[0];
    a[0] = mark;
    const bool same = b[0] == mark;
    a[0] = keep;
    return same;
}

static void MapRingMirror(void)
{
    const u32 over = RingOver();
    u32 ringOff = 0;
    g_mirrorSize = 0;
    if (!g_plgHeapVa || !plg_mirror_place(g_plgSize, over, &ringOff))
    {
        Log("plugin ring mirror: no place for it in %lu KB: pad records in this game", g_plgSize / KB);
        return;
    }
    const u32 pid = ApplicationPid();
    Handle game = 0;
    Result rc = pid ? svcOpenProcess(&game, pid) : (Result)-1;
    if (R_SUCCEEDED(rc))
    {
        rc = svcMapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_MEM_VA + g_plgSize, game, g_plgHeapVa + ringOff, over, 1);
        svcCloseHandle(game);
    }
    if (R_FAILED(rc))
    {
        Log("plugin ring mirror not mapped (rc %08lX): pad records in this game", (u32)rc);
        return;
    }
    if (!MirrorShows(ringOff, 0x4D525252u))
    {
        const Result un = svcUnmapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_MEM_VA + g_plgSize, over);
        Log("plugin ring mirror does not show the ring (unmap rc %08lX): pad records in this game", (u32)un);
        return;
    }
    g_mirrorSize = over;
    g_mirrorOff = ringOff;
    Log("plugin ring mirror: %lu KB of the ring at %lu KB, for every recording in this game", over / KB, ringOff / KB);
}

/* This recording's ring (in the plugin's memory) is the one the game's mirror is for. False: pad
   records, as without a mirror. */
static bool MirrorRing(u32 over)
{
    if (!g_ring)
        return false;
    const u32 ringOff = (u32)g_ring - PLG_MEM_VA;
    if (!g_mirrorSize)
        return false;   /* said once, when the plugin's memory was mapped */
    if (!plg_mirror_serves(g_mirrorSize, g_mirrorOff, ringOff, g_ringSize, g_plgSize, over))
    {
        Log("plugin ring: %lu KB at %lu KB, its mirror is for %lu KB at %lu KB: pad records", g_ringSize / KB,
            ringOff / KB, g_mirrorSize / KB, g_mirrorOff / KB);
        return false;
    }
    if (!MirrorShows(ringOff, 0x4D525253u))
    {
        Log("plugin ring mirror does not show the ring any more: pad records");
        return false;
    }
    return true;
}

static void UnmirrorRing(void)
{
    if (g_mirrorSize)
    {
        const Result rc = svcUnmapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_MEM_VA + g_plgSize, g_mirrorSize);
        if (R_FAILED(rc))
            Log("plugin ring mirror unmap rc %08lX", (u32)rc);
    }
    g_mirrorSize = 0;
    g_ringMirror = false;
}

static void UnmapPluginMemory(void)
{
    if (!g_plgSize)
        return;
    UnmirrorRing();
    svcUnmapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_MEM_VA, g_plgSize);
    g_plgSize = 0;
    g_inPlg = false;
    Log("launcher plugin memory unmapped (the game closes)");
}

static R3dFileHeader g_fileHdr;   /* this recording's file header (a clip's .r3d gets it too) */


/* replay: the replay buffer (the stream goes round in a replay file), else a recording of its own. */
/* A recording's start, stage by stage (ticks; RecFromReplay logs them): the card's free space,
   the set-up, the memory, the file, the cut-off info file. */
static u64 g_stT[5];

static bool StartRecordingAs(bool replay)
{
    if (g_shutdownSeen)   /* powering off / rebooting: nothing new */
        return false;
    ShotTick(SHOT_FINISH);   /* a screenshot being written gives its memory back first */
    const u64 startTick = Ticks();
    const u32 growSteps0 = g_growSteps, grow0 = g_growing;
    const u32 sdFree = SdFreeMb();
    g_stT[0] = Ticks();
    if (replay)
    {
        if (!g_rpReady[g_rpCur])
            g_rpCur ^= 1u;
        if (!g_sd || !g_rpReady[g_rpCur])
            return false;   /* its files are being made (ReplayPrepare), or the card has no room */
    }
    else
    {
        g_shared.lastError = 0;
        if (!g_sd || sdFree < MIN_SD_FREE_MB + 16)
        {
            g_shared.lastError = (s32)0xE0000001;   /* SD missing or full */
            Log("start refused: SD free %lu MB", sdFree);
            return false;
        }
    }
    const u32 memMode = OS_KernelConfig->app_memtype;
    /* A game that needs extra memory (Old 3DS): the buffer only in the launcher plugin's memory, while
       the plugin runs in the game (SYSTEM memory there belongs to HOME Menu). Ultra Moon 12 + 11,
       Smash 18 + 15 frames a second there, as a recording of its own gets (O3DS 2026-11-15). */
    const bool extMem = memMode != 0 && memMode < 6;
    const u32 plgNow = *(const volatile u32 *)0x1FF800F0 & 0xFFFFu;
    /* no launcher plugin of ours in it (the no-plugin list): the buffer light in SYSTEM memory */
    const bool sysExt = extMem && !g_plgTid;
    const u32 sysFree = osGetMemRegionFree(MEMREGION_SYSTEM);
    if (replay && (sysExt ? sysFree < REPLAY_EXT_MIN : extMem ? plgNow != 1 || g_plgNoGood : sysFree < LITE_BELOW))
    {
        g_shared.replayError = REC_REPLAY_NO_MEMORY;
        return false;
    }
    g_inPlg = MapPluginMemory();
    if (replay && extMem && !sysExt && !g_inPlg)
    {
        g_plgNoGood = true;   /* until the plugin's status changes: no try (and log line) every 3 s */
        g_shared.replayError = REC_REPLAY_NO_MEMORY;
        return false;
    }
    g_plgTop = 0;
    /* next to an applet: light, and 4 MB always left (appletguard.h) */
    const bool agLite = ag_lite(&g_guard) && !g_inPlg && !IsNew3ds();
    const bool lite = g_inPlg || sysExt || osGetMemRegionFree(MEMREGION_SYSTEM) < LITE_BELOW || agLite;
    g_lite = lite;
    const u32 ringMax = lite ? LITE_RING_MAX : 8u * MB;
    g_keepFree = lite && !agLite ? KEEP_FREE_LITE : lite ? KEEP_FREE : KEEP_FREE_HOME;
    g_aqCap = g_inPlg ? AUDIO_QUEUE_PLG : lite ? AUDIO_QUEUE_LITE : AUDIO_QUEUE;
    /* A/B test: this recording's variant (the writer is idle: it is not recording) */
    const u32 ab = g_cfg.abTest ? g_abNext++ % AB_VARIANTS : AB_DEFAULT;
    g_abVariant = ab;
    g_block = lite ? BLOCK_LITE : BLOCK;   /* 1 MB blocks: +2%, within the noise (MK7, O3DS 2026-11-09) */
    /* Q565 (g_intraOn, set above): off on an Old 3DS (intra=on for tests): in ARM assembly it still
       took ~2.2x XR32's time (start-up bench: 76 vs 35 ms without a game; ~1 frame in 3 got it in
       Mario Kart 7, the rest fell back to XR32, and the bottom screen was jerkier, O3DS 2026-11-09). */
    g_bottomKeep = 2u;
    g_paced = ab == AB_DEFAULT || ab == AB_LOSSLESS;
    g_paceCut = g_paceCutMax = g_paceFill = g_paceTicks = 0;
    g_paceWaiting = g_paceByBacklog = 0;
    g_paceAcc[0] = g_paceAcc[1] = PACE_FULL - 1u;   /* the first capture is kept */
    g_paceUs = g_paceCutSum = 0;
    g_intraFrames[0] = g_intraFrames[1] = g_intraMiss = g_intraBusy = 0;
    g_intraBytes = 0;
    g_writeFlags = FS_WRITE_FLUSH;   /* without it: +2%, within the noise (MK7, O3DS 2026-11-09) */
    s64 isN3ds = 0;
    svcGetSystemInfo(&isN3ds, 0x10000, 0x201);
    /* C420: on an Old 3DS, where the card cannot take a 3D game's frames whole; a New 3DS has the
       processor for the exact codecs (Q565), so it stays as it was until measured there. */
    g_c420On = !g_cfg.lossless && ab != AB_LOSSLESS && ab != AB_LOSSLESS_STEPS && (g_cfg.c420 >= 0 ? g_cfg.c420 != 0 : !isN3ds);
    g_intraOn = (g_cfg.intra || isN3ds) && !g_c420On;   /* New 3DS: the processor has the time (804 MHz, L2: CpuBoost) */
    /* In the launcher plugin's 2 MB every frame is C420: no reference frames (346 KB), which go to
       a third top-screen frame and a longer audio queue (ARENA_CAP_PLG_C420, AUDIO_QUEUE_PLG_C420). */
    /* New 3DS test: this recording's variant decides the codecs and the cores */
    g_testVar = NULL;
    if (g_cfg.n3dsTest && isN3ds)
    {
        for (u32 i = 0; i < TEST_VAR_COUNT && !g_testVar; i++)
        {
            const TestVar *v = &TEST_VARS[g_testNext++ % TEST_VAR_COUNT];
            if ((!v->convExtra || g_convCount > 1) && (!v->packExtra || g_packCount > 1 || g_convCount > 1))
                g_testVar = v;   /* a variant for extra cores is left out where there are none */
        }
    }
    /* New 3DS: the converter on core 2 when there is one, unless it fell behind there before.
       Old 3DS: on the system core (index 0), but on the game's core (index 1) in the launcher
       plugin's memory. Side by side, O3DS 2026-11-17: MH4G 6 -> 28 fps on the system core (115-190
       ms a top frame on the game's core in play, which leaves it hardly idle), Kirby 12 -> 23;
       Smash in the plugin a little better on the game's core (13 / 9 against 19 / 16 ms a frame,
       242 against 425 drops in ~45 s), as 0.9.14 found. */
    /* Old 3DS, a recording in the normal profile: both converters at once (g_dual; ConverterStepDual).
       Not the replay buffer (StoreAgain writes the ring itself), not the light profiles (no memory
       for the staging buffers), not with o3ds_core / o3ds_dual=off / a test variant. */
    const bool dual = !isN3ds && g_convCount > 1 && !replay && !lite && !g_inPlg && g_cfg.o3dsDual && g_cfg.o3dsCore < 0 &&
                      !g_testVar;
    g_dual = false;
    if (isN3ds)
        g_convActive = g_convCount > 1 && !(g_core2Behind && g_core2BehindPid == ApplicationPid()) ? 1u : 0u;
    else if (dual)
    {
        g_convActive = 0;   /* the system core's (boost, BOOST_YIELD_US); the game's one helps */
        g_probeStep = 0;
        for (u32 i = 0; i < g_convCount; i++)
            svcSetThreadPriority(threadGetHandle(g_convThreads[i]), CONVERTER_PRIO);
    }
    else
    {
        g_convActive = ConvProbeBegin();
        for (u32 i = 0; i < g_convCount; i++)   /* not boosted yet (SetBoost after 8 s) */
            svcSetThreadPriority(threadGetHandle(g_convThreads[i]), CONVERTER_PRIO);
    }
    g_convOnGameCore = g_convCores[g_convActive] == 0;
    if (!isN3ds && g_convCount > 1 && !dual)
        ConvUse(g_convActive, g_cfg.o3dsCore >= 0 ? "o3ds_core in config.ini" : "to begin with, the cores are measured next");
    AxiQos();
    g_packActive = 0;
    if (g_testVar)
    {
        g_intraOn = g_testVar->intra;
        g_c420On = g_testVar->c420;
        g_paced = true;
        g_convActive = g_testVar->convExtra ? 1u : 0u;
        g_packActive = g_testVar->packExtra && g_packCount > 1 ? 1u : 0u;
    }
    g_convThread = g_convThreads[g_convActive];
    g_packThread = g_packThreads[g_packActive];
    g_c420Always = g_inPlg && g_c420On;
    if (g_c420Always && !replay)   /* the buffer keeps each screen's last frame instead (g_c420Keep, 260 KB) */
        g_aqCap = AUDIO_QUEUE_PLG_C420;
    for (int sc = 0; sc < 2; sc++)
    {
        g_c420Mode[sc] = g_sampled[sc] = false;
        g_c420Hot[sc] = g_c420Calm[sc] = g_c420Frames[sc] = 0;
        g_waitUs[sc] = 0;
        g_waitN[sc] = 0;
        g_waitMaxUs[sc] = 0;
        g_codecUs[0][sc] = g_codecUs[1][sc] = 0;
        g_prevPa[sc] = g_samePa[sc] = g_samePaSame[sc] = g_sameFrames[sc] = g_seenFrames[sc] = 0;
        g_sameUs[sc] = 0;
        g_codecN[0][sc] = g_codecN[1][sc] = 0;
    }
    g_c420Switches = 0;
    g_c420ArmFrames = g_colArmFrames = 0;
    /* Half in the plugin's small ring: with the full 256 KB Smash lost as much sound (queue full 376
       vs 364: the converter's stalls, not the ring) and 2.4x more video frames (ring full 851 vs 361),
       O3DS 2026-11-08. */
    g_audioReserveBytes = g_inPlg ? AUDIO_RESERVE / 2u : AUDIO_RESERVE;
    g_stT[1] = Ticks();
    for (int sc = 0; sc < 2; sc++)
    {
        g_arenaCap[sc] = g_c420Always && !replay ? ARENA_CAP_PLG_C420[sc] : g_inPlg ? ARENA_CAP_PLG[sc] : lite ? ARENA_CAP_LITE[sc] : ARENA_CAP[sc];
        g_arena[sc] = BigAlloc(g_arenaCap[sc]);
        g_prev[sc] = g_c420Always ? NULL : BigAlloc((sc == 0 ? 400u : 320u) * 240u * 2u);
        g_c420Keep[sc] = replay && g_c420On ? BigAlloc((u32)codec_c420_size(sc == 0 ? 400u : 320u, 240u)) : NULL;
        g_slotCount[sc] = g_slotSize[sc] = 0;
        g_codecFrames[sc] = 0;
        g_codecWords[sc] = 0;
    }
    g_againBuf = replay && !g_c420Always ? BigAlloc(400u * 240u * 2u) : NULL;   /* C420 only: StoreAgain copies g_c420Keep */
    const bool prevOk = g_c420Always || (g_prev[0] && g_prev[1]);
    /* before the ring: given back with the encoder's memory (ReleaseEncoderMemory) */
    const u32 recMax = RecMax();
    /* staging buffers for the packer (Huffman on): three in the normal profile, one in the light
       ones (no memory to spare there: the ring gets less) */
    /* not in the replay buffer: the converter is the ring's producer there (StoreAgain) */
    g_huffOn = !replay && (g_testVar ? g_testVar->huff != 0 : g_cfg.huff);
    u32 stages = g_huffOn || dual ? (lite ? 1u : STAGES_MAX) : 0u;
    for (u32 i = 0; i < stages; i++)
        if (!(g_stage[i].buf = BigAlloc(recMax)))
            stages = i;
    for (u32 i = 0; i < stages; i++)
        g_stage[i].ready = 0;
    /* two converters need two staging buffers at least (one each), else one converter as before */
    const bool dualOn = dual && stages >= 2u;
    if (dual && !dualOn)
        g_convActive = ConvProbeBegin();
    g_scBusy[0] = g_scBusy[1] = false;
    g_dualIn = 0;
    g_dualFrames[0] = g_dualFrames[1] = g_helperRests = g_helperSlowN = 0;
    g_dualAvgUs[0] = g_dualAvgUs[1] = 0;
    g_dualBusy[0] = g_dualBusy[1] = false;
    g_helperRestUntil = 0;
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
        g_slots[i].claimed = 0;
    g_stHead = g_stTail = 0;
    g_reserved = 0;
    g_convWaiting = false;
    g_packTicks = 0;
    g_huffFrames = g_huffKept = g_huffBusy = 0;
    g_huffIn = g_huffOut = 0;
    g_torn[0] = g_torn[1] = 0;
    g_launchHeld = g_unsettled = g_bottomGap = 0;
    g_notAppSkips = g_skipLoggedN = g_ctrpfFrames = 0;
    memset(&g_paBackoff, 0, sizeof(g_paBackoff));
    /* the overhang only in the normal profile: the light ones have no memory to spare */
    const u32 over = lite && !g_inPlg ? 0u : RingOver();   /* the plugin's: mirrored, no memory */
    /* 8 MB rides out ~3 s of SD stall at 2.5 MB/s */
    static const u32 ringSizes[] = { 8u * MB, 6u * MB, 4u * MB, 3u * MB, 2u * MB, 1u * MB };
    g_ring = NULL;
    void *plgAq = NULL;
    if (g_inPlg && g_arena[0] && g_arena[1] && prevOk)
    {
        /* the audio queue first, then the ring in whole write blocks at the end of the plugin's
           memory, where its mirror is: the same place for a recording and for the replay buffer
           (plgring.h), so the mirror mapped with the plugin's memory serves both */
        plgAq = g_cfg.audio ? BigAlloc(g_aqCap * sizeof(AudioItem)) : NULL;
        const u32 left = g_plgSize - g_plgTop;
        const u32 size = plg_ring_size(left, g_block);
        if (size >= 4u * g_block && (!g_cfg.audio || plgAq))
        {
            g_plgTop = g_plgSize - size;
            g_ring = BigAlloc(size);
            g_ringSize = size;
            g_ringMirror = MirrorRing(over);
        }
    }
    /* New 3DS: ~60 MB of SYSTEM memory free with a game running (tester's logs, 2026-11-08); a
       bigger ring rides out a slow card's long spells (Flashback's notes: ~220 frames a minute lost
       on a SanDisk Ultra with ~3 MB, none with ~25 MB). 24 MB stays free for HOME and applets. */
    /* the sound's queue before the ring: the ring takes what is left, and the sound went without when
       little was (Mario Kart 7 with a CTRPF plugin, 5 MB less SYSTEM memory: the replay buffer's extra
       buffers left none, "audio off (no memory)", O3DS 2026-11-22) */
    void *aqFirst = !g_inPlg && g_cfg.audio && g_arena[0] && g_arena[1] && prevOk ? BigAlloc(g_aqCap * sizeof(AudioItem)) : NULL;
    static const u32 bigRings[] = { 24u * MB, 16u * MB };
    for (u32 i = 0; i < 2 && isN3ds && !lite && !g_ring && g_arena[0] && g_arena[1] && prevOk; i++)
        if ((g_ring = BigAllocChunked(bigRings[i] + over, 24u * MB)) != NULL)
            g_ringSize = bigRings[i];
    for (u32 i = 0; i < sizeof(ringSizes) / sizeof(ringSizes[0]) && !g_ring && g_arena[0] && g_arena[1] && prevOk; i++)
        if (ringSizes[i] <= ringMax && (g_ring = BigAlloc(ringSizes[i] + over)) != NULL)
            g_ringSize = ringSizes[i];
    if (!g_ring && aqFirst && (u32)aqFirst + ((g_aqCap * sizeof(AudioItem) + 0xFFFu) & ~0xFFFu) == g_bigTop)
    {
        /* no ring beside the queue: the ring first, as before 1.6.0 (the sound then goes without
           rather than the recording) */
        u32 out = 0;
        svcControlMemoryUnsafe(&out, (u32)aqFirst, g_bigTop - (u32)aqFirst, MEMOP_FREE, (MemPerm)0);
        g_bigTop = (u32)aqFirst;
        aqFirst = NULL;
        for (u32 i = 0; i < sizeof(ringSizes) / sizeof(ringSizes[0]) && !g_ring && g_arena[0] && g_arena[1] && prevOk; i++)
            if (ringSizes[i] <= ringMax && (g_ring = BigAlloc(ringSizes[i] + over)) != NULL)
                g_ringSize = ringSizes[i];
    }
    g_ringOver = !g_ring ? 0u : g_ringMirror ? over : !g_inPlg ? over : 0u;
    if (!g_ring)
    {
        BigFreeAll();
        if (replay)
            g_shared.replayError = REC_REPLAY_NO_MEMORY;
        else
            g_shared.lastError = (s32)0xE0000002;   /* not enough SYSTEM memory */
        if (!replay)   /* the buffer tries again every few seconds: no line each time */
            Log("start refused: SYSTEM free %lu KB%s", osGetMemRegionFree(MEMREGION_SYSTEM) / KB,
                sysExt && plgNow == 1 ? "; another plugin (not ours) is in the game and took that memory" : "");
        return false;
    }
    g_stT[2] = Ticks();
    memset(g_slots, 0, sizeof(g_slots));
    memset(g_track, 0, sizeof(g_track));
    g_fpsCap = g_cfg.fps;
    g_fpsBadSince = 0;
    g_fpsDrops = 0;
    g_fpsLowered = 0;
    g_lastPollUs = 0;
    g_aq = !g_cfg.audio ? NULL : g_inPlg ? plgAq : aqFirst ? aqFirst : BigAlloc(g_aqCap * sizeof(AudioItem));
    g_audioReserve = g_aq != NULL;
    g_aqHead = g_aqTail = 0;
    g_audioFrames = g_audioDropped = g_dspSnaps = g_dspOffPolls = 0;
    g_dspCntSeen = g_audioInStall = false;
    g_dspCntChanges = g_audioStalls = 0;
    g_dspOffOr = g_dspOffLast = 0;
    g_dspCacheRc = 0;
    g_lastSnapUs = 0;
    memset(g_audioLast, 0, sizeof(g_audioLast));
    memset(g_audioPrev, 0, sizeof(g_audioPrev));
    g_audioActive[0] = g_audioActive[1] = false;
    g_audioQueueFull = 0;
    g_audioUnstable = g_audioBoth = g_audioMaxGapUs = g_audioGapsOver4ms = g_audioGapSinceFrame = 0;
    g_audioLastPollTick = 0;

    const u64 takenSize = !replay && g_preFile ? g_preSize : 0;
    const char *fileHow = !replay && g_preFile ? g_preHow : " prepared";
    g_file = replay ? 0 : g_preFile ? g_preFile : TakePrepared();
    if (!replay)
        g_preFile = 0;
    const bool prepared = g_file != 0;
    if (replay)
    {
        if (R_FAILED(FSUSER_OpenFile(&g_file, g_sd, fsMakePath(PATH_ASCII, REPLAY_FS[g_rpCur]), FS_OPEN_WRITE, 0)))
        {
            g_file = 0;
            g_rpReady[g_rpCur] = false;   /* gone (the card was changed, the file deleted): made again */
            BigFreeAll();
            return false;
        }
    }
    else if (!g_file)
    {
        const FS_Path p = fsMakePath(PATH_ASCII, NEXT_FS);
        FSUSER_DeleteFile(g_sd, p);
        if (R_FAILED(FSUSER_OpenFile(&g_file, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
        {
            g_file = 0;
            BigFreeAll();
            g_shared.lastError = (s32)0xE0000003;
            Log("start refused: cannot create %s", NEXT_FS);
            return false;
        }
        FSFILE_SetSize(g_file, FIRST_ALLOC);
    }
    g_stT[3] = Ticks();
    g_allocated = replay ? REPLAY_FILE_BYTES : takenSize ? takenSize : prepared ? g_prepReached : FIRST_ALLOC;
    g_replay = replay;
    if (replay)
        g_replaySecNow = g_cfg.replaySec;   /* the files were made for this length (ReplayPrepMain) */
    g_keyN = g_replayAgain = 0;
    for (int sc = 0; sc < 2; sc++)
    {
        g_keyMarked[sc] = g_hasFrame[sc] = g_lastC420[sc] = false;
        g_keyUs[sc] = g_storedUs[sc] = 0;
    }
    g_growCount = g_growMaxMs = 0;
    g_writeTicks = 0;
    g_writeMaxMs = 0;
    g_writeMaxGrow = g_writeGrowBlocks = g_writeGrowMs = 0;
    g_written = 0;
    g_writeRc = 0;
    g_w = g_r = 0;
    g_dropped = g_throttled = g_ringMax = 0;
    memset(g_drops, 0, sizeof(g_drops));
    g_dropBurstCount = g_dropBurstsLost = 0;
    g_dmaMaxRunning = 0;
    g_convHold = false;
    memset(g_encodeMaxUs, 0, sizeof(g_encodeMaxUs));
    memset(g_encodeSlow, 0, sizeof(g_encodeSlow));
    memset(g_encodeSumUs, 0, sizeof(g_encodeSumUs));
    g_shared.framesTop = g_shared.framesBot = 0;
    g_appSwapUs = 0;
    g_appSwapSeen = false;

    InputStart(g_cfg.inputs && !g_cfg.audioDebug);
    R3dFileHeader *fh = (R3dFileHeader *)g_ring;
    memset(fh, 0, sizeof(*fh));
    fh->magic = R3D_MAGIC_FILE;
    fh->version = R3D_VERSION;
    fh->isNew3ds = isN3ds != 0;
    fh->mode = !g_cfg.bottom ? R3D_MODE_FULL_TOP : !g_cfg.top ? R3D_MODE_FULL_BOTTOM : R3D_MODE_FULL_BOTH;
    fh->fps = (u8)g_cfg.fps;
    fh->audioRate = g_aq ? R3D_AUDIO_RATE_MHZ : 0;
    fh->flags = g_inOn ? R3D_FILE_INPUT : 0;
    g_recStartMs = osGetTime();
    fh->startTimeMs = g_recStartMs;
    g_fileHdr = *fh;
    g_w = sizeof(*fh);
    if (!replay)   /* a buffer cut off by power loss is not a recording to recover */
        OpenInfo();
    g_stT[4] = Ticks();

    CpuBoost(true);
    g_recStartTick = Ticks();
    g_stageN = stages;   /* the packer takes over the ring (audio too) */
    g_dual = dualOn;
    if (dualOn && !replay)
        Log("converters: both at once, the system core's and the game's (it helps when the system core is busy); %lu staging buffers",
            stages);
    g_writerActive = true;
    g_recording = true;
    g_batStart = BatteryNow();   /* after the capture began: the MCU's answer is no part of the start */
    g_shared.ringKb = g_ringSize / KB;
    g_shared.sysFreeKb = osGetMemRegionFree(MEMREGION_SYSTEM) / KB;
    g_shared.state = replay ? REC_STATE_REPLAY : REC_STATE_RECORDING;
    if (replay)
    {
        g_shared.replayError = REC_REPLAY_OK;
        LedReplay();
    }
    else
        LedRecording();
    Log("%s started (%sfile %llu MB%s, PDN_DSP_CNT %02X, fps %lu, %s, main screen %s, second screen fps %lu (0: same), audio %s, "
        "buttons %s, ring %lu KB, %s memory profile%s, SYSTEM free %lu KB, SD free %lu MB, %s)",
        replay ? "replay buffer" : "recording", g_cfg.audioDebug ? "AUDIO DEBUG: no video, raw DSP polls; " : "", g_allocated / MB, prepared ? fileHow : "",
        *(const volatile u8 *)PDN_DSP_CNT_VA, g_cfg.fps, ScreensName(), g_cfg.mainBottom ? "bottom" : "top",
        g_cfg.top && g_cfg.bottom && g_cfg.bottomFps && g_cfg.bottomFps < g_cfg.fps ? g_cfg.bottomFps : 0u,
        g_aq ? "on" : g_cfg.audio ? "off (no memory)" : "off", g_inOn ? "on" : g_cfg.inputs ? "off (no HID)" : "off",
        g_ringSize / KB, lite ? "light" : "normal",
        g_inPlg ? " in the launcher plugin's memory" : "",
        g_shared.sysFreeKb, sdFree,
        CpuState());
    {
        /* its own file work waits for a step of a file being made (1.7 s instead of 0.2, O3DS 2026-11-15) */
        const u32 ms = TicksToUs(Ticks() - startTick) / 1000u;
        if (ms >= 400u)
            Log("the start took %lu ms; %s", ms,
                GROW_NAMES[grow0 ? grow0 : g_growing ? g_growing : g_growSteps != growSteps0 ? g_growLast : 0u]);
    }
    if (!replay)
    {
        /* a continuation only when the recorder itself goes on after its own pause */
        g_curTight = false;
        if (g_resuming && g_pauseRoot[0])
        {
            memcpy(g_curRoot, g_pauseRoot, sizeof(g_curRoot));
            Log("the recording goes on after a pause: it will be joined to %s", g_curRoot);
        }
        else if (g_clipRoot[0])
        {
            memcpy(g_curRoot, g_clipRoot, sizeof(g_curRoot));
            g_curTight = true;
            Log("the recording goes on from the replay clip %s: it will be joined to it", g_curRoot);
        }
        else
            g_curRoot[0] = 0;
        g_pauseRoot[0] = 0;
        g_clipRoot[0] = 0;
        LogMemory("recording started");
    }
    if (g_testVar)
    {
        Log("test variant %lu of %u: %s; converter on core %ld, packer on core %ld", (g_testNext - 1) % TEST_VAR_COUNT + 1,
            (unsigned)TEST_VAR_COUNT, g_testVar->name, g_convCores[g_convActive], g_packCores[g_packActive]);
        IdleProbe("recording starts");
    }
    if (!replay)
        C420hBenchStart();
    return true;
}

static bool StartRecording(void) { return StartRecordingAs(false); }

/* New 3DS: the clock and L2 the running program chose (the converter's speed depends on them). */
/* New 3DS: 804 MHz and the L2 cache while recording (Rosalina's New 3DS menu changes them the same
   way while a game runs); what was set before comes back when the recording stops. A game in
   legacy mode runs at 268 MHz without L2, and the converter shares the system core there.
   ptm:sysm (rec3ds.rsf). */
static s32  g_cpuBefore = -1;   /* PTMSYSM_ConfigureNew3DSCPU value to restore, -1: nothing changed */
static u32  g_cpuPid;           /* the application that ran when the speed was changed (0: none) */
static bool g_cpuWait;          /* a program was starting when the recording began: the speed is set once it has loaded */

/* The speed is the whole console's, and NS sets it for each title as it starts. The recorder keeps
   out of that: nothing is changed while a program starts (the main loop asks again once it has
   loaded), and the value from before goes back only while the same program still runs
   (cpu_restore_ok, front.h): put back later, it would be another program's wrong speed. */
static void CpuBoost(bool on)
{
    if (!g_ptmSysm)
        return;
    if (on && !g_cfg.n3dsBoost)
    {
        static bool said;
        if (!said)
            Log("processor speed left as the program set it (n3ds_boost=off): %s", CpuState());
        said = true;
        return;
    }
    if (on && g_cpuBefore < 0)
    {
        /* not in HOME Menu and not while a program starts (front.h cpu_boost_now): the main loop
           asks again once a program runs and has loaded */
        g_cpuWait = !cpu_boost_now(ApplicationPid(), FrontQuiet());   /* g_frontPid: not kept up while idle */
        if (g_cpuWait)
            return;
        s64 mhz = 0, l2 = 0;
        if (R_FAILED(svcGetSystemInfo(&mhz, 0x10001, 0)) || R_FAILED(svcGetSystemInfo(&l2, 0x10001, 2)))
            return;
        const s32 before = (mhz > 300 ? 1 : 0) | (l2 ? 2 : 0);
        if (before == 3)
            return;   /* the game runs that way already */
        const u32 pid = ApplicationPid();
        if (R_SUCCEEDED(PTMSYSM_ConfigureNew3DSCPU(3)))
        {
            g_cpuBefore = before;
            g_cpuPid = pid;
        }
    }
    else if (!on)
    {
        g_cpuWait = false;
        if (g_cpuBefore < 0)
            return;
        if (g_powerOffNow)   /* ptm is powering off: not asked now (the next start resets the speed) */
        {
            g_cpuBefore = -1;
            return;
        }
        s64 mhz = 0, l2 = 0;
        const bool known = R_SUCCEEDED(svcGetSystemInfo(&mhz, 0x10001, 0)) && R_SUCCEEDED(svcGetSystemInfo(&l2, 0x10001, 2));
        const int state = known ? (mhz > 300 ? 1 : 0) | (l2 ? 2 : 0) : -1;
        const u32 pid = ApplicationPid();
        if (cpu_restore_ok(g_cpuPid, pid, state))
            PTMSYSM_ConfigureNew3DSCPU((u8)g_cpuBefore);
        else
            Log("processor speed left as it is (%s): set for pid %lu, now pid %lu runs", CpuState(), g_cpuPid, pid);
        g_cpuBefore = -1;
    }
}

static const char *CpuState(void)
{
    static char buf[48];
    s64 mhz = 0, l2 = 0;
    if (R_SUCCEEDED(svcGetSystemInfo(&mhz, 0x10001, 0)) && R_SUCCEEDED(svcGetSystemInfo(&l2, 0x10001, 2)))
        snprintf(buf, sizeof(buf), "CPU %lld MHz, L2 %s", (long long)mhz, l2 ? "on" : "off");
    else
        snprintf(buf, sizeof(buf), "CPU 268 MHz (Old 3DS)");
    return buf;
}

/* One log line per drop kind that happened, then the bursts (time, screen, count). */
static void LogDrops(void)
{
    Log("video drops: ring full %lu, no free slot %lu, DMA timeout %lu, DMA error %lu, DMA start failed %lu (last rc %08lX), "
        "slots busy %lu, DMA limit %lu (most running at once %lu); not taken: program starting %lu, screens unsettled %lu, "
        "bottom behind the top %lu, not the application's memory %lu (CTRPF menu frames read %lu); encode avg %lu / %lu us, max %lu / %lu us, over 33 ms %lu / %lu (top / bottom); %s",
        g_drops[DROP_RING], g_drops[DROP_NO_SLOT], g_drops[DROP_DMA_TIMEOUT], g_drops[DROP_DMA_ERROR],
        g_drops[DROP_DMA_START], (u32)g_dmaStartRc, g_drops[DROP_SLOTS_BUSY], g_drops[DROP_DMA_LIMIT], g_dmaMaxRunning,
        g_launchHeld, g_unsettled, g_bottomGap, g_notAppSkips, g_ctrpfFrames,
        g_shared.framesTop ? (u32)(g_encodeSumUs[0] / g_shared.framesTop) : 0,
        g_shared.framesBot ? (u32)(g_encodeSumUs[1] / g_shared.framesBot) : 0, g_encodeMaxUs[0], g_encodeMaxUs[1],
        g_encodeSlow[0], g_encodeSlow[1], CpuState());
    for (u32 i = 0; i < g_dropBurstCount; i++)
    {
        const DropBurst *b = &g_dropBursts[i];
        Log("  drop burst %lu.%03lu-%lu.%03lu s, %s, %s x%lu, rc %08lX", b->startUs / 1000000u, b->startUs / 1000u % 1000u,
            b->endUs / 1000000u, b->endUs / 1000u % 1000u, b->screen ? "bottom" : "top", DROP_NAMES[b->kind], b->count,
            (u32)b->rc);
    }
    if (g_dropBurstsLost)
        Log("  drop bursts not listed: %lu drops", g_dropBurstsLost);
}

/* The R3DE record: the gallery reads length, frames and drops from the file's last 32 bytes. */
static void WriteEnd(void)
{
    struct {
        R3dRecHeader h;
        R3dEndInfo e;
    } end = {
        {R3D_MAGIC_END, sizeof(R3dEndInfo), (u32)TicksToUs(Ticks() - g_recStartTick), 0, 0, 0},
        {g_shared.framesTop, g_shared.framesBot, g_dropped, 0},
    };
    if (R_FAILED(g_writeRc))
        return;
    u32 done = 0;
    g_writeRc = FSFILE_Write(g_file, &done, g_written, &end, sizeof(end), FS_WRITE_FLUSH);
    g_written += done;
}

/* HOME in a game that needs extra memory (Old 3DS): HOME Menu wants SYSTEM memory a moment after
   the button, sooner than the ring reaches the SD (0.5-2.6 s). The capture buffers, the previous
   frames and the audio queue go back at once (~1.9 MB, light profile); the ring follows when it is
   written. Allocation order: arenas and previous frames, the audio queue (since 1.6.0; or after the ring when
   it did not fit first), then the ring. */
static void ReleaseEncoderMemory(void *aq)
{
    u32 out = 0;
    const u32 ringVa = (u32)g_ring;
    if (ringVa > g_bigLow)
        svcControlMemoryUnsafe(&out, g_bigLow, ringVa - g_bigLow, MEMOP_FREE, (MemPerm)0);
    if (aq && (u32)aq > ringVa && (u32)aq < g_bigTop)   /* (a queue made before the ring went with the first part) */
    {
        svcControlMemoryUnsafe(&out, (u32)aq, g_bigTop - (u32)aq, MEMOP_FREE, (MemPerm)0);
        g_bigTop = (u32)aq;
    }
    g_bigLow = ringVa;
    for (int sc = 0; sc < 2; sc++)
    {
        g_arena[sc] = NULL;
        g_prev[sc] = NULL;
        g_slotCount[sc] = g_slotSize[sc] = 0;
    }
    memset(g_slots, 0, sizeof(g_slots));
}

/* Where a clip of the buffer's last REPLAY_CLIP_US starts: for each screen its last key frame not
   later than that (else its first one the file still holds), and the earlier of the two in the
   stream, so each screen's picture is known from the clip's start (r3d_unwrap drops what comes
   before a screen's key frame). false: no key frame in the file yet. */
static bool ReplayClipStart(u64 end, u64 endUs, KeyMark *out)
{
    const u64 low = end > REPLAY_BYTES ? end - REPLAY_BYTES : sizeof(R3dFileHeader);
    const u64 target = endUs > REPLAY_CLIP_US ? endUs - REPLAY_CLIP_US : 0;
    const u32 n = g_keyN < KEYMARKS ? g_keyN : KEYMARKS;
    bool found = false;
    for (u32 sc = 0; sc < 2; sc++)
    {
        const KeyMark *best = NULL;
        for (u32 i = 0; i < n; i++)
        {
            const KeyMark *k = &g_keys[i];
            if (k->screen != sc || k->at < low || k->at >= end)
                continue;
            if (!best || (k->us <= target ? best->us > target || k->us > best->us : best->us > target && k->us < best->us))
                best = k;
        }
        if (best && (!found || best->at < out->at))
        {
            *out = *best;
            found = true;
        }
    }
    return found;
}

static bool g_saveClip;      /* this stop of the replay buffer saves a clip (else the buffer is just left) */
/* RecFromReplay: the clip is the recording's start (no "saved" light: the recording's comes next), and
   the times of the stop's steps for its log line */
static bool g_clipForRec;
static u32  g_hoTailMs, g_hoClipMs;
static bool g_replayFailed;  /* the card refused the buffer's writes: off until the settings are read again */

/* The replay buffer stops (its tail is on the card). A clip: the ring's header goes to the file's
   start and the file gets a recording's name with .rpl (the app makes the .r3d: r3d_unwrap); the
   buffer goes on in the other file. Otherwise the file stays as it is for the next round. */
static bool CloseReplay(bool save, u64 endUs, char *name, u32 nameSize)
{
    bool ok = false;
    KeyMark k;
    if (save && R_SUCCEEDED(g_writeRc) && g_w == g_r && ReplayClipStart(g_written, endUs, &k))
    {
        R3dRingInfo info;
        memset(&info, 0, sizeof(info));
        info.magic = R3D_MAGIC_RING;
        info.version = R3D_RING_VERSION;
        info.dataOff = REPLAY_DATA_OFF;
        info.startUs = k.timeUs;
        info.ringBytes = REPLAY_BYTES;
        info.start = k.at;
        info.end = g_written;
        info.endUs = (u32)endUs;
        info.file = g_fileHdr;
        info.file.startTimeMs = g_recStartMs + k.us / 1000u;
        u32 done = 0;
        ok = R_SUCCEEDED(FSFILE_Write(g_file, &done, 0, &info, sizeof(info), FS_WRITE_FLUSH)) && done == sizeof(info);
        if (ok)
        {
            FormatName(name, nameSize, info.file.startTimeMs);
            const size_t len = strlen(name);
            if (len > 3)
                memcpy(name + len - 3, "rpl", 3);   /* .r3d -> .rpl: the app's lists of recordings leave it out */
        }
    }
    FSFILE_Close(g_file);
    g_file = 0;
    if (ok)
    {
        char path[96];
        snprintf(path, sizeof(path), REC_DIR_FS "/%s", name);
        ok = R_SUCCEEDED(FSUSER_RenameFile(g_sd, fsMakePath(PATH_ASCII, REPLAY_FS[g_rpCur]), g_sd, fsMakePath(PATH_ASCII, path)));
        if (ok)
        {
            g_rpReady[g_rpCur] = false;   /* ReplayPrepare makes a new one */
            g_rpCur ^= 1u;
        }
    }
    return ok;
}

/* rec_from_replay=on: the record hotkey while the replay buffer runs. The buffer's last replay_sec
   is saved as a clip (as replay_hotkey does) and a recording starts at once, linked to it ("tight"):
   the app makes the clip a recording and joins this one to it a frame apart, one recording from
   replay_sec before the press. Kept short: no line goes onto the card until the recording runs
   (g_logHold), no "saved" light. No clip (no key frame yet, the card): the recording stands alone. */
static void RecFromReplay(void)
{
    const u64 t0 = Ticks();
    const bool replayNormal = !g_lite;
    const u32 clips = g_shared.clips;
    g_logHold = true;
    PreTakeFiles();
    const u64 tPre = Ticks();
    g_saveClip = true;
    g_clipForRec = true;
    StopRecording("a recording starts from the replay buffer", false);
    g_clipForRec = false;
    /* the last frame the clip holds (the later screen's; read with the capture stopped) */
    const u64 lastUs = g_storedUs[0] > g_storedUs[1] ? g_storedUs[0] : g_storedUs[1];
    const u64 lastTick = g_recStartTick + lastUs * (SYSCLOCK_ARM11 / 1000000u);
    const bool clip = g_shared.clips != clips;
    char root[JOIN_NAME_LEN + 1] = "";
    if (clip && strlen((const char *)g_shared.lastClip) == JOIN_NAME_LEN)
    {
        memcpy(root, (const char *)g_shared.lastClip, JOIN_NAME_LEN);
        memcpy(root + JOIN_NAME_LEN - 3, "r3d", 3);   /* .rpl -> the recording the app makes of it */
        memcpy(g_clipRoot, root, sizeof(g_clipRoot));
    }
    const u64 t1 = Ticks();
    if (replayNormal)
        WaitMemoryBack();
    const u64 t2 = Ticks();
    const bool ok = StartRecording();
    const u64 t3 = Ticks();
    g_clipRoot[0] = 0;   /* (a start that failed before taking it) */
    PreTakeDrop();
    g_logHold = false;
    if (!ok)
        LED_SIGNAL(LED_EV_ERROR);
#define HO_MS(a, b) ((u32)(TicksToUs64((b) - (a)) / 1000u))
    Log("recording from the replay buffer: %s%s; files before the stop %lu ms (the capture runs on), stop %lu ms (tail to the card %lu, clip %lu), memory %lu ms, start %lu ms "
        "(card free %lu, set-up %lu, memory %lu, file %lu, info file %lu, rest %lu), the clip's last frame to the recording's start %lu ms",
        clip ? "goes on from the clip " : "NO CLIP (stands alone)", root, HO_MS(t0, tPre), HO_MS(tPre, t1), g_hoTailMs, g_hoClipMs, HO_MS(t1, t2),
        HO_MS(t2, t3), ok ? HO_MS(t2, g_stT[0]) : 0u, ok ? HO_MS(g_stT[0], g_stT[1]) : 0u, ok ? HO_MS(g_stT[1], g_stT[2]) : 0u,
        ok ? HO_MS(g_stT[2], g_stT[3]) : 0u, ok ? HO_MS(g_stT[3], g_stT[4]) : 0u, ok ? HO_MS(g_stT[4], g_recStartTick) : 0u,
        ok && lastUs ? HO_MS(lastTick, g_recStartTick) : 0u);
#undef HO_MS
}

/* The converter leaves the frame it is in. It used to be given 10 s, and the buffers were freed
   under it after that (a data abort in the module): on the game's core, at the lowest priority, a
   busy game can keep it out that long. Raised for the rest of that frame, then lowered again. */
static void ConvWaitOut(void)
{
    for (u32 i = 0; i < 400 && ConvIn(); i++)
        svcSleepThread(5 * 1000 * 1000);
    if (!ConvIn())
        return;
    if (g_dual)
    {
        /* two converters: both raised for the rest of their frames */
        for (u32 i = 0; i < g_convCount; i++)
            svcSetThreadPriority(threadGetHandle(g_convThreads[i]), CONVERTER_PRIO_BOOST);
        for (u32 i = 0; i < 6000 && ConvIn(); i++)
            svcSleepThread(5 * 1000 * 1000);
        for (u32 i = 0; i < g_convCount; i++)
            svcSetThreadPriority(threadGetHandle(g_convThreads[i]), CONVERTER_PRIO);
        Log("stop: the converters took over 2 s to leave their frames%s", ConvIn() ? ", still in them after 30 s more" : "");
        return;
    }
    /* the thread inside the frame: after a probe's switch it is the one before g_convThread */
    const u32 owner = __atomic_load_n(&g_convOwner, __ATOMIC_SEQ_CST);
    const Handle t = threadGetHandle(owner >= 1 && owner <= g_convCount ? g_convThreads[owner - 1] : g_convThread);
    svcSetThreadPriority(t, CONVERTER_PRIO_BOOST);
    for (u32 i = 0; i < 6000 && g_convInSlot; i++)
        svcSleepThread(5 * 1000 * 1000);
    const bool sysCore = t == threadGetHandle(g_convThreads[0]) && g_convCores[0] == 1;
    svcSetThreadPriority(t, g_boosted && sysCore && t == threadGetHandle(g_convThread) ? CONVERTER_PRIO_BOOST : CONVERTER_PRIO);
    Log("stop: the converter took over 2 s to leave its frame%s", ConvIn() ? ", still in it after 30 s more" : "");
}

/* The console powers off (0x108) with a recording or the replay buffer running: capture and card
   writes stop, nothing more is written (g_powerOffQuiet). The recording's file (NEXT_FS) and its
   safe length (INFO_FS) stay on the card as they are; RecoverCutOff at the next start keeps every
   whole record up to there (under a second of the end is lost). A replay buffer is just dropped. */
static void PowerOffLeave(void)
{
    const bool replay = g_replay;
    g_recording = false;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    g_writerActive = false;
    for (u32 i = 0; i < 500 && g_writerBusy; i++)   /* the block being written (~50-300 ms) */
        svcSleepThread(2 * 1000 * 1000);
    for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
    {
        Slot *sl = &g_slots[i];
        if (sl->state == 1 && sl->dma)
        {
            svcStopDma(sl->dma);
            svcCloseHandle(sl->dma);
            sl->dma = 0;
        }
    }
    g_replay = false;
    g_shared.state = REC_STATE_IDLE;
    Log("power-off: %s left as it is on the card (the next start recovers it), no more card writes",
        replay ? "the replay buffer" : "the recording");
}

static void StopRecording(const char *why, bool releaseFirst)
{
    ShotTick(releaseFirst ? SHOT_ABORT : SHOT_FINISH);   /* the slots a screenshot holds are the recording's (HOME: at once) */
    g_savedOk = false;
    const bool replay = g_replay, saveClip = g_replay && g_saveClip;
    const u64 endUs = TicksToUs64(Ticks() - g_recStartTick);
    g_saveClip = false;
    g_shared.state = REC_STATE_SAVING;
    g_recording = false;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    /* pending DMAs finish or time out, the converter empties the slots, the packer the stages.
       Not for releaseFirst (HOME, an applet): their memory is wanted within ~0.15 s, the frames
       still queued (up to 4, 35-190 ms each to encode) are dropped instead */
    for (u32 i = 0; i < (releaseFirst ? 0u : 400u) && (!SlotsIdle() || !StagesIdle()); i++)
    {
        ReapDmas();   /* this thread closes finished DMAs */
        LightEvent_Signal(&g_packEvent);
        svcSleepThread(5 * 1000 * 1000);
    }
    /* releaseFirst: the packer's stages (Huffman on) still go into the ring, briefly; the memory
       is given back at once only with them empty */
    for (u32 i = 0; releaseFirst && i < 40u && !StagesIdle(); i++)
    {
        ReapDmas();   /* this thread closes finished DMAs */
        LightEvent_Signal(&g_packEvent);
        svcSleepThread(5 * 1000 * 1000);
    }
    if (!SlotsIdle())
    {
        /* the converter is starved (the game's core busy): it leaves the slots alone from here, and
           DMAs still running are stopped before their buffers are given back (they used to be freed
           with the DMA still writing into them, the handles left open) */
        g_convHold = true;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        ConvWaitOut();
        u32 stopped = 0;
        for (u32 i = 0; i < 2 * MAX_SLOTS; i++)
        {
            Slot *sl = &g_slots[i];
            if (sl->state == 1 && sl->dma)
            {
                svcStopDma(sl->dma);
                svcCloseHandle(sl->dma);
                sl->dma = 0;
                stopped++;
            }
            sl->state = 0;
        }
        Log("stop: converter starved, %lu DMAs stopped, slots cleared%s", stopped,
            ConvIn() ? " (converter still inside a frame)" : "");
    }
    /* the replay buffer's converter may be storing a still screen's picture again (StoreAgain) */
    if (replay)
        ConvWaitOut();
    while (g_audioInPoll)   /* the audio thread sees g_recording == false from its next poll */
        svcSleepThread(1 * 1000 * 1000);
    for (u32 i = 0; i < (releaseFirst ? 0u : 100u) &&
                    ((g_aq && g_aqTail != g_aqHead) || (g_inOn && g_inTail != g_inHead)); i++)   /* queued audio and buttons into the ring */
    {
        LightEvent_Signal(&g_convEvent);
        LightEvent_Signal(&g_packEvent);
        svcSleepThread(5 * 1000 * 1000);
    }
    void *const aq = g_aq;
    g_aq = NULL;   /* the converter stops touching the ring for audio ... */
    const bool hadInputs = g_inOn;
    g_inOn = false;   /* ... and for the buttons ... */
    g_audioReserve = false;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    while (g_convInAudio)   /* ... once it leaves DrainAudio */
        svcSleepThread(1 * 1000 * 1000);
    if (hadInputs || g_inRc)
        Log("buttons: %s, %lu samples in %lu records (%lu KB), %lu lost (%s)", hadInputs ? "kept" : "no HID", g_inSamples,
            g_inRecords, (g_inSamples * 8u + g_inRecords * 24u) / KB, g_inLost, g_hidName);
    if (g_inRc)
        Log("buttons: hid:USER refused (%08lX)", (unsigned long)g_inRc);
    HidClose();   /* a session only while recording */
    bool ringDropped = false;
    u64 dropFrom = 0;
    if (releaseFirst && SlotsIdle() && StagesIdle())
    {
        ReleaseEncoderMemory(aq);
        /* The ring too, without waiting for the SD: HOME Menu took the memory within 0.4 s while
           the ring was still being written, and crashed (O3DS 2026-11-08, 2nd HOME). The writer
           ends its current block (~50 ms); the file is cut at the last frame start written; the
           unwritten tail (under a second) is lost. */
        g_writerActive = false;
        while (g_writerBusy)
            svcSleepThread(2 * 1000 * 1000);
        const u64 r = g_r;
        u64 cut = 0;
        const u32 n = __atomic_load_n(&g_boundN, __ATOMIC_ACQUIRE);
        for (u32 i = n > BOUNDS ? n - BOUNDS : 0; i < n; i++)
            if (g_bound[i % BOUNDS] <= r && g_bound[i % BOUNDS] > cut)
                cut = g_bound[i % BOUNDS];
        if (r == g_w)
            cut = r;
        if (cut >= sizeof(R3dFileHeader) && cut <= g_written)
        {
            dropFrom = cut;
            g_written = cut;
            g_r = g_w;
            u32 out = 0;
            svcControlMemoryUnsafe(&out, g_bigLow, g_bigTop - g_bigLow, MEMOP_FREE, (MemPerm)0);
            g_bigLow = g_bigTop = BIG_VA;
            g_ring = NULL;
            g_ringOver = 0;
            ringDropped = true;
        }
        Log("recording memory given back at once (ring %s), SYSTEM free %lu KB",
            ringDropped ? "dropped" : "still being written", osGetMemRegionFree(MEMREGION_SYSTEM) / KB);
    }
    if (replay && !saveClip)
    {
        /* the buffer is just left: what is still in memory need not reach the card */
        g_writerActive = false;
        while (g_writerBusy)
            svcSleepThread(2 * 1000 * 1000);
        g_r = g_w;
    }
    /* writer: whole blocks first, then the tail from here */
    const u64 tailTick = Ticks();
    for (u32 i = 0; i < 2000 && !ringDropped && g_w - g_r >= g_block; i++)
        svcSleepThread(5 * 1000 * 1000);
    g_writerActive = false;
    while (g_writerBusy)   /* a block write may take ~0.3 s */
        svcSleepThread(5 * 1000 * 1000);
    if (!ringDropped)
        WriterFlushTail();
    g_hoTailMs = (u32)(TicksToUs64(Ticks() - tailTick) / 1000u);
    char name[32] = "";
    Result rn = 0;
    const u32 seconds = (u32)(endUs / 1000000u);
    const Battery batEnd = g_shutdownSeen ? g_batStart : BatteryNow();   /* no mcu call while the system goes down */
    if (replay)
    {
        const u64 clipTick = Ticks();
        const bool clip = CloseReplay(saveClip, endUs, name, sizeof(name));
        g_hoClipMs = (u32)(TicksToUs64(Ticks() - clipTick) / 1000u);
        Log("replay buffer stopped: %lu s, %llu KB, frames %lu + %lu (%lu stored again), dropped %lu (ring full %lu, "
            "no free slot %lu, DMA limit %lu, DMA timeout %lu), throttled %lu, ring max %lu KB, slowest block %lu ms, "
            "encode avg %lu / %lu us, pacer cut %lu on average (most %lu, %lu of %lu steps by the converter's backlog), "
            "battery %u%% -> %u%% (%lu -> %lu mV%s), write rc %08lX, %s%s, reason: %s",
            seconds, g_written / KB, g_shared.framesTop, g_shared.framesBot, g_replayAgain, g_dropped, g_drops[DROP_RING],
            g_drops[DROP_NO_SLOT], g_drops[DROP_DMA_LIMIT], g_drops[DROP_DMA_TIMEOUT], g_throttled,
            g_ringMax / KB, g_writeMaxMs,
            g_shared.framesTop ? (u32)(g_encodeSumUs[0] / g_shared.framesTop) : 0u,
            g_shared.framesBot ? (u32)(g_encodeSumUs[1] / g_shared.framesBot) : 0u,
            g_paceTicks ? (u32)(g_paceCutSum / g_paceTicks) : 0u, g_paceCutMax, g_paceByBacklog, g_paceTicks,
            g_batStart.pct, batEnd.pct, g_batStart.mv, batEnd.mv, g_batStart.charger || batEnd.charger ? ", ON THE CHARGER" : "",
            (u32)g_writeRc, clip ? "clip saved: " : saveClip ? "CLIP NOT SAVED" : "no clip",
            clip ? name : "", why);
        LogWriteGrow();
        if (clip)
        {
            snprintf((char *)g_shared.lastClip, sizeof(g_shared.lastClip), "%s", name);
            g_shared.clips++;
        }
        if (R_FAILED(g_writeRc))
        {
            g_replayFailed = true;
            g_shared.replayError = REC_REPLAY_WRITE_ERROR;
        }
        g_ledReplay = false;
        if (saveClip || R_FAILED(g_writeRc))
        {
            if (clip && !g_clipForRec)
                LED_SIGNAL(LED_EV_SAVED);
            else if (!clip)
                LED_SIGNAL(LED_EV_ERROR);
        }
        else if (!g_ledSeqLen)
            LedOff();
        CpuBoost(false);
        SetBoost(false, "replay buffer stopped");
        if (!g_logHold)   /* not between a clip and its recording (RecFromReplay): no SD work there */
            CoresFlush();
        g_replay = false;
        g_ring = NULL;
        g_stageN = 0;
        g_ringOver = 0;
        g_ringMirror = false;
        BigFreeAll();
        g_appPid = g_appBase = 0;
        g_convHold = false;
        g_shared.state = REC_STATE_IDLE;
        return;
    }
    WriteEnd();

    /* a recording going on from its replay clip never takes the clip's name (the clip is still an
       .rpl the app has not made a recording of: a buffer started under a second before the press) */
    u32 later = 0;
    FormatName(name, sizeof(name), g_recStartMs);
    while (g_curTight && later < 9 && strncmp(name, g_curRoot, 15) <= 0)
        FormatName(name, sizeof(name), g_recStartMs + 1000ull * ++later);
    char path[96];
    snprintf(path, sizeof(path), REC_DIR_FS "/%s", name);
    FSFILE_SetSize(g_file, g_written);
    FSFILE_Close(g_file);
    g_file = 0;
    rn = FSUSER_RenameFile(g_sd, fsMakePath(PATH_ASCII, NEXT_FS), g_sd, fsMakePath(PATH_ASCII, path));
    /* the name taken (two recordings in one second, the clock set back): a second later, up to 9
       (the same yyyymmdd_hhmmss.r3d form the app and the joins know), else the next file made over
       NEXT_FS would take this recording with it */
    for (u32 i = later + 1; R_FAILED(rn) && i < 10 + later; i++)
    {
        FormatName(name, sizeof(name), g_recStartMs + 1000ull * i);
        snprintf(path, sizeof(path), REC_DIR_FS "/%s", name);
        rn = FSUSER_RenameFile(g_sd, fsMakePath(PATH_ASCII, NEXT_FS), g_sd, fsMakePath(PATH_ASCII, path));
    }
    CloseInfo();   /* saved: nothing to recover */
    if (R_SUCCEEDED(rn) && strlen(name) == JOIN_NAME_LEN)
    {
        g_savedOk = true;
        if (g_curRoot[0] && strcmp(g_curRoot, name) != 0)
        {
            /* after the recording is in place: the app never sees the link before the file */
            char joinPath[96];
            snprintf(joinPath, sizeof(joinPath), REC_DIR_FS "/%.15s.join", name);
            char link[JOIN_NAME_LEN + 8];
            const int len = snprintf(link, sizeof(link), "%s%s", g_curRoot, g_curTight ? " tight" : "");
            const bool linked = WriteSmall(joinPath, link, (u32)len);
            Log("%s continues %s: %s", name, g_curRoot, linked ? "the app joins them" : "LINK NOT WRITTEN (kept apart)");
        }
        memcpy(g_lastRoot, g_curRoot[0] ? g_curRoot : name, sizeof(g_lastRoot));
        g_lastRoot[JOIN_NAME_LEN] = 0;
    }
    g_curRoot[0] = 0;
    g_curTight = false;
    C420hBenchEnd(seconds);
    if (g_testVar)
        IdleProbe("recording ends");
    Log("recording saved: %s, %lu s, %llu KB, frames %lu + %lu, dropped %lu, throttled %lu, ring max %lu KB, "
        "file grown %lu times (max %lu ms), audio frames %lu (ring full %lu, queue full %lu, still-writing polls %lu, both-changed %lu, poll gap max %lu us, gaps > 4 ms %lu), "
        "DSP snapshots %lu, DSP off polls %lu, DSP cache rc %08lX, write rc %08lX, rename rc %08lX, reason: %s",
        name, seconds, g_written / KB, g_shared.framesTop, g_shared.framesBot, g_dropped, g_throttled,
        g_ringMax / KB, g_growCount, g_growMaxMs, g_audioFrames, g_audioDropped, g_audioQueueFull, g_audioUnstable, g_audioBoth, g_audioMaxGapUs, g_audioGapsOver4ms,
        g_dspSnaps, g_dspOffPolls, (u32)g_dspCacheRc, (u32)g_writeRc, (u32)rn, why);
    if (g_cfg.audio)
        Log("audio: DSP counters %04X/%04X -> %04X/%04X, changed in %lu polls; no new frame for 1 s (silence or a stall) %lu times, the last "
            "frame %lu ms before the end; DSP state while off: last %02X, any %02X",
            g_dspCntFirst[0], g_dspCntFirst[1], g_dspCntPrev[0], g_dspCntPrev[1], g_dspCntChanges, g_audioStalls,
            g_audioLastFrameTick ? (u32)(TicksToUs64(Ticks() - g_audioLastFrameTick) / 1000u) : 0, g_dspOffLast, g_dspOffOr);
    {
        /* the card's speed while it wrote (throttling means it was slower than the video) */
        const u64 us = g_writeTicks / (SYSCLOCK_ARM11 / 1000000u);
        Log("SD writes: %llu KB at %lu KB/s while writing, slowest block %lu ms; video %lu KB/s on average",
            g_written / KB, us ? (u32)(g_written * 1000000ull / us / KB) : 0, g_writeMaxMs,
            seconds ? (u32)(g_written / KB / seconds) : 0);
        LogWriteGrow();
    }
    if (ringDropped)
        Log("  file cut at %llu KB: the part not yet on the SD was dropped for HOME", dropFrom / KB);
    {
        const u32 packed = g_huffFrames + g_huffBusy, packUs = TicksToUs(g_packTicks);
        Log("compression: Q565 %lu + %lu frames (%llu KB, %lu not smaller, %lu left to XR32: converter behind)",
            g_intraFrames[0], g_intraFrames[1], g_intraBytes / KB, g_intraMiss, g_intraBusy);
        Log("compression: %s, %lu staging buffers, Huffman %lu frames (%lu kept as XR32, %lu skipped: converter "
            "waiting) %llu -> %llu KB (%lu%%), packer %lu us a frame; ring %lu KB + overhang %lu KB, write block %lu KB%s; "
            "maybe-torn frames %lu / %lu",
            AB_NAMES[g_abVariant], g_stageN, g_huffFrames, g_huffKept, g_huffBusy, g_huffIn / KB, g_huffOut / KB,
            g_huffIn ? (u32)(g_huffOut * 100u / g_huffIn) : 0u, packed ? packUs / packed : 0u, g_ringSize / KB,
            g_ringOver / KB, g_block / KB, g_writeFlags ? "" : " (no flush)", g_torn[0], g_torn[1]);
#define AVG(sum, n) ((n) ? (u32)((sum) / (n)) : 0u)
        {
            /* the game's own pace next to the recording's: how far the recording is from the game */
            u32 gameX10[2], recX10[2];
            for (int sc = 0; sc < 2; sc++)
            {
                const Track *t = &g_track[sc];
                gameX10[sc] = t->swaps > 1u && t->swapsUs ? (u32)((u64)(t->swaps - 1u) * 10000000ull / t->swapsUs) : 0u;
                const u32 frames = sc ? g_shared.framesBot : g_shared.framesTop;
                recX10[sc] = endUs ? (u32)((u64)frames * 10000000ull / endUs) : 0u;
            }
            Log("pace: the game showed %lu.%lu / %lu.%lu frames a second (top / bottom swaps), recorded %lu.%lu / %lu.%lu; "
                "frame times on the refresh grid; fps %lu set, %lu at the end (%lu steps down)",
                gameX10[0] / 10u, gameX10[0] % 10u, gameX10[1] / 10u, gameX10[1] % 10u, recX10[0] / 10u, recX10[0] % 10u,
                recX10[1] / 10u, recX10[1] % 10u, g_cfg.fps, g_fpsCap, g_fpsLowered);
        }
        Log("repeated frames (a measurement): top %lu of %lu the same as the frame before (%llu ms encoding them), %lu "
            "read from the same framebuffer address as the last (%lu of those the same); bottom %lu of %lu (%llu ms), "
            "%lu same address (%lu the same)",
            g_sameFrames[0], g_seenFrames[0], g_sameUs[0] / 1000u, g_samePa[0], g_samePaSame[0], g_sameFrames[1],
            g_seenFrames[1], g_sameUs[1] / 1000u, g_samePa[1], g_samePaSame[1]);
        Log("codecs: C420 %s, %lu + %lu frames (top / bottom), %lu from BGR8 in ARM assembly, %lu switches; XR32 from BGR8 through ARM columns %lu; encode XR32 %lu / %lu us (%lu + %lu frames), "
            "C420 %lu / %lu us; capture to encode %lu / %lu ms on average, longest %lu / %lu ms",
            g_c420On ? "on" : "off", g_c420Frames[0], g_c420Frames[1], g_c420ArmFrames, g_c420Switches, g_colArmFrames,
            AVG(g_codecUs[0][0], g_codecN[0][0]), AVG(g_codecUs[0][1], g_codecN[0][1]), g_codecN[0][0], g_codecN[0][1],
            AVG(g_codecUs[1][0], g_codecN[1][0]), AVG(g_codecUs[1][1], g_codecN[1][1]),
            AVG(g_waitUs[0], g_waitN[0]) / 1000u, AVG(g_waitUs[1], g_waitN[1]) / 1000u,
            g_waitMaxUs[0] / 1000u, g_waitMaxUs[1] / 1000u);
        if (g_paced)
            Log("pacer: frames kept at the end %lu%% / %lu%% (top / bottom), cut %lu on average, most %lu of %u; "
                "%lu of %lu steps by the converter's backlog",
                PaceRate(0) * 100u / PACE_FULL, PaceRate(1) * 100u / PACE_FULL, AVG(g_paceCutSum, g_paceTicks), g_paceCutMax,
                PACE_CUT_MAX, g_paceByBacklog, g_paceTicks);
        else
            Log("pacer: off (throttle steps at %u%% and %u%%)", THROTTLE_PCT, THROTTLE_HARD_PCT);
#undef AVG
    }
    LogDrops();
    Log("battery %u%% -> %u%% (%lu -> %lu mV%s) in %lu s", g_batStart.pct, batEnd.pct, g_batStart.mv, batEnd.mv,
        g_batStart.charger || batEnd.charger ? ", ON THE CHARGER" : "", seconds);
    LogMemory("recording stopped");
    CoresFlush();
    CpuBoost(false);
    SetBoost(false, "recording stopped");
    snprintf((char *)g_shared.lastFile, sizeof(g_shared.lastFile), "%s", name);
    g_shared.files++;
    if (R_FAILED(g_writeRc) || R_FAILED(rn))
        g_shared.lastError = R_FAILED(g_writeRc) ? g_writeRc : rn;

    DualOff();
    g_ring = NULL;
    g_stageN = 0;   /* the stages are empty (waited for above) */
    g_ringOver = 0;
    g_ringMirror = false;   /* the mapping stays for the game's next recordings; UnmapPluginMemory removes it */
    BigFreeAll();
    g_appPid = g_appBase = 0;
    g_convHold = false;
    g_shared.state = REC_STATE_IDLE;
    if (R_FAILED(g_shared.lastError))
        LED_SIGNAL(LED_EV_ERROR);
    else
        LED_SIGNAL(LED_EV_SAVED);
    PrepareNext();
}

/* The app says why a recording stopped when it is opened next (recorder_take_system_stop). */
static void WriteSystemStop(bool gameClosed)
{
    Handle f = 0;
    const FS_Path p = fsMakePath(PATH_ASCII, STOPPED_FS);
    FSUSER_DeleteFile(g_sd, p);
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
        return;
    u32 done = 0;
    char what[64];
    /* "game": an extended-memory game closed and rebooted the Old 3DS back to HOME */
    snprintf(what, sizeof(what), "%s%s", (const char *)g_shared.lastFile, gameClosed ? "\ngame" : "");
    FSFILE_Write(f, &done, 0, what, strlen(what), FS_WRITE_FLUSH);
    FSFILE_Close(f);
}

/* ------------------------------------------------------------------ main loop */

/* The application running now (0 if none): its title becomes g_lastAppTid, and its resource limit
   (pm's one for every application, so any application's will do) is kept for AppMemFix. */
static u32 SeeApplication(s64 *tidOut)
{
    const u32 pid = ApplicationPid();
    s64 tid = 0;
    Handle h = 0;
    if (pid && R_SUCCEEDED(svcOpenProcess(&h, pid)))
    {
        svcGetProcessInfo(&tid, h, 0x10001);
        if (!g_appResLimit && R_FAILED(svcGetResourceLimit(&g_appResLimit, h)))
            g_appResLimit = 0;
        svcCloseHandle(h);
        g_lastAppTid = (u64)tid;
    }
    if (tidOut)
        *tidOut = tid;
    return pid;
}

/* A moment after pm said an application started (0x10C): which one, at what processor speed and
   with how much memory, whatever the recorder is doing. In a recording UpdateBoost says it too;
   the replay buffer and the idle recorder said nothing, and a report about a game that did not
   start had no line naming the game (New 3DS, 2026-11-14). */
static u32 LogStarted(void)
{
    s64 tid = 0;
    const u32 pid = SeeApplication(&tid);
    if (!pid)
    {
        Log("program started: gone again 3 s later (%s)", CpuState());
        return 0;
    }
    CardQuietFor(CARD_QUIET_US);   /* (it started 3 s ago and is still loading) */
    Log("program started: pid %lu title %016llX (%s; application memory %lu KB, free %ld KB; SYSTEM free %lu KB; %s)",
        pid, (u64)tid, CpuState(), OS_KernelConfig->memregion_sz[0] / KB,
        (s32)osGetMemRegionFree(MEMREGION_APPLICATION) / (s32)KB, osGetMemRegionFree(MEMREGION_SYSTEM) / KB,
        g_recording ? g_replay ? "the replay buffer runs" : "a recording runs" : "not recording");
    return pid;
}

/* New 3DS: the application memory limit pm left too low after an application ended (front.h
   app_limit_stuck) goes back to the mode's own size, the very call pm makes itself when an
   application ends (Luma pm reslimit.c resetAppMemLimit): after some titles (this app up to 1.5.0,
   3DShell, CTGP-7) it stayed at 64 MB, and Smash, Ultra Sun / Moon, MH4U and Minecraft N3DS
   started next with that and crashed or hung (field logs 2026-11-20, issues #24, #30). Only up,
   only with no application started since (a starting O3DS title sets its own limit first: raising
   it would only allow more). appmem_fix=off leaves it. */
static void AppMemFix(void)
{
    const u32 type = *(const volatile u8 *)0x1FF80030;
    const u32 before = *(const volatile u32 *)0x1FF80040;
    if (!g_cfg.appMemFix || !app_limit_stuck(type, before))
        return;
    if (!g_appResLimit)
        SeeApplication(NULL);
    if (!g_appResLimit)
    {
        Log("application memory limit %lu KB: not put back (no application seen yet to reach pm's limit)", before / KB);
        return;
    }
    const u32 full = app_region_end(type, 0) - 0x20000000u;
    ResourceLimitType cat = RESLIMIT_COMMIT;
    const s64 value = (s64)((u64)full | ((u64)full << 32));   /* the high word: APPMEMALLOC (pm does the same) */
    const Result rc = svcSetResourceLimitValues(g_appResLimit, &cat, &value, 1);
    Log("application memory limit %lu KB put back to %lu KB (rc %08lX, now %lu KB)", before / KB, full / KB, (u32)rc,
        *(const volatile u32 *)0x1FF80040 / KB);
}

/* CTGP-7's launcher title (the New 3DS above all): it lives a few seconds and starts Mario Kart 7 with its
   plugin. On three New 3DS consoles (USA, recorder started from the app) it never left: no Mario
   Kart, HOME did nothing, the console was forced off (D1 2026-11-17..26, Reddit 2026-11-27), and
   the log said nothing in between. These lines say where it stands. Only cheap looks: the config
   page, the process list and APT (as after HOME); never plg:ldr (one session, the launcher's now)
   and no free-memory queries (kernel panics next to a process changing its memory, see HOME). */
#define CTGP_LAUNCHER_TID  0x03070C00u
#define CTGP_WATCH_S       300u    /* watched this long at most */
#define CTGP_REPORT_S      30u     /* a line this often while it stays */
static struct {
    u64 at;          /* the launcher started (tick); 0 not watched */
    u32 pid;
    u32 lastReport;  /* seconds of the last "still there" line */
    u64 homeLookAt;  /* HOME pressed in it: APT is asked at this tick */
} g_ctgp;

static void CtgpLine(const char *what, u32 secs)
{
    const u32 pid = ApplicationPid();
    const u32 active = AptActiveApplet();
    Log("CTGP-7 launcher %s %lu s: APT applet in front %03lX, application pid %lu (%s), plugin status %lu, "
        "application memory limit %lu KB, memory type %lu",
        what, secs, active, pid, pid == g_ctgp.pid ? "the launcher" : pid ? "another one" : "none",
        *(const volatile u32 *)0x1FF800F0 & 0xFFFFu, *(const volatile u32 *)0x1FF80040 / KB,
        (u32)*(const volatile u8 *)0x1FF80030);
}

/* From LogStarted's moment: the launcher is the application now. */
static void CtgpWatchStart(u32 pid)
{
    memset(&g_ctgp, 0, sizeof(g_ctgp));
    if (!pid || (u32)g_lastAppTid != CTGP_LAUNCHER_TID)
        return;
    g_ctgp.at = Ticks();
    g_ctgp.pid = pid;
    Log("CTGP-7 launcher: recorder started %s (%lu s ago), applications' limit %s, AppMemFix %s, "
        "plugin status %lu, application memory limit %lu KB, memory type %lu, APT applet in front %03lX",
        g_bootStart ? "with the console" : "by the app", (u32)((Ticks() - g_startTick) / SYSCLOCK_ARM11),
        g_appResLimit ? "held" : "not held", g_cfg.appMemFix ? "on" : "off",
        *(const volatile u32 *)0x1FF800F0 & 0xFFFFu, *(const volatile u32 *)0x1FF80040 / KB,
        (u32)*(const volatile u8 *)0x1FF80030, AptActiveApplet());
}

/* Every round of the main loop: ends when its plugin is up, another program runs or time is out. */
static void CtgpWatchPoll(u32 nid)
{
    if (!g_ctgp.at || g_shutdownSeen)
        return;
    const u32 secs = (u32)((Ticks() - g_ctgp.at) / SYSCLOCK_ARM11);
    const u32 plg = *(const volatile u32 *)0x1FF800F0 & 0xFFFFu;
    if (plg == 1 || nid == 0x10C)   /* Mario Kart with the plugin, or the next program: it did its job */
    {
        if (secs >= CTGP_REPORT_S)   /* only a slow one is worth a line */
            Log("CTGP-7 launcher: done after %lu s (%s)", secs, plg == 1 ? "plugin in the game" : "a program started");
        g_ctgp.at = 0;
        return;
    }
    if (nid >= 0x110 && nid <= 0x113)   /* it ended; the next "program started" says what came */
    {
        if (secs >= CTGP_REPORT_S)
            Log("CTGP-7 launcher: ended after %lu s", secs);
        g_ctgp.at = 0;
        return;
    }
    if (nid == 0x204)   /* does HOME get to APT in it? asked a moment later, once HOME Menu had its time */
        g_ctgp.homeLookAt = Ticks() + 2ull * SYSCLOCK_ARM11;
    if (g_ctgp.homeLookAt && Ticks() >= g_ctgp.homeLookAt)
    {
        g_ctgp.homeLookAt = 0;
        CtgpLine("2 s after HOME, at", secs);
    }
    if (secs >= CTGP_REPORT_S && secs - g_ctgp.lastReport >= CTGP_REPORT_S)
    {
        g_ctgp.lastReport = secs;
        CtgpLine("still there after", secs);
    }
    if (secs >= CTGP_WATCH_S)
    {
        Log("CTGP-7 launcher: no longer watched after %lu s", secs);
        g_ctgp.at = 0;
    }
}

/* The app is on the screen: it adds to g_shared.appBeat every second or so while it runs in front.
   The replay buffer pauses then (the app's player, its MP4 conversion and its Wi-Fi transfer need
   the card and the processor, and nobody wants a clip of the app). An app that was closed, sent to
   the background or crashed stops adding. Called every round of the main loop. */
static bool AppOnScreen(void)
{
    static u32 last;
    static u64 at;
    static bool seen;
    const u32 beat = g_shared.appBeat;
    const u64 now = Ticks();
    if (beat != last)
    {
        last = beat;
        at = now;
        seen = true;
    }
    return seen && now - at < REPLAY_BEAT_US * (SYSCLOCK_ARM11 / 1000000u);
}

/* The game is in front again after HOME: a recording saved for it goes on in a new file in 1 s, a
   replay buffer starts again in 1.5 s. */
static void HomeBack(bool *homeResume, bool replay, bool *lidResume, u64 *resumeAt, u64 *replayAt)
{
    *homeResume = false;
    if (replay)
    {
        *replayAt = Ticks() + SYSCLOCK_ARM11 * 3 / 2;
        return;
    }
    *lidResume = true;
    *resumeAt = Ticks() + SYSCLOCK_ARM11;
}

int main(void)
{
    svcGetProcessId(&g_ownPid, CUR_PROCESS_HANDLE);
    LightEvent_Init(&g_convEvent, RESET_ONESHOT);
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
        g_rpReady[i] = ReplayFileWhole(i);
    if (!g_cfg.replay && g_sd)   /* off (the app turns it off after a power-on): the card gets its 512 MB back */
        ReplayRemoveFiles();
    g_shared.state = REC_STATE_IDLE;
    LED_SIGNAL(LED_EV_READY);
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
    u64 lastSdCheck = 0;
    u64 startedLogAt = 0;    /* an application started: its log line is due at this tick */
    u64 appMemFixAt = 0, appMemFixFrom = 0;   /* AppMemFix is due (an application ended with the limit low) */
    for (;;)
    {
        u32 cmd = __atomic_exchange_n(&g_shared.cmd, (u32)REC_CMD_NONE, __ATOMIC_SEQ_CST);   /* none lost between */
        u32 nid = 0;
        if (notif && svcWaitSynchronization(notif, 0) == 0 && R_FAILED(srvReceiveNotification(&nid)))
            nid = 0;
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
            if (!g_recording && (g_shot.own[0] || g_shot.own[1]))   /* HOME Menu wants memory: an idle screenshot's goes now */
                ShotTick(SHOT_ABORT);
            /* what runs at that moment: HOME in a replay buffer hung the console twice (N2DS XL and
               O3DS, 2026-11-22/23, ~5 MB SYSTEM free both times) and nothing in the log said more.
               No more memory queries than before here: svcGetSystemInfo's free memory while another
               process changes its memory panicked the kernel twice (pc FFF1C1D8 lr FFF14754: the
               applet guard's polling in 0.12, this module's restart by the 1.5.0 update, 2026-11-21),
               and HOME Menu takes its memory right now. */
            Log("HOME pressed: SYSTEM free %lu KB; %s%s%s, applet guard %d%s",
                osGetMemRegionFree(MEMREGION_SYSTEM) / KB,
                g_recording ? g_replay ? "the replay buffer runs" : "a recording runs" : "not recording",
                g_recording && g_lite ? " (light profile)" : "", g_recording && g_inPlg ? " (in the plugin's memory)" : "",
                (int)g_guard.st,
                g_recording && g_lite && !g_inPlg && !ag_lite(&g_guard) ? "; the recording is saved to give HOME Menu its memory" : "");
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
                if (homeResume && plg == 2)
                    homeSeen = true;
                if (homeResume && homeSeen && plg == 1)   /* back in the game: new file in 1 s */
                    HomeBack(&homeResume, homeReplay, &lidResume, &resumeAt, &replayAt);
                if (plg == 3 || plg == 0)   /* the game closes: Rosalina frees the plugin's memory after it */
                {
                    homeResume = false;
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
        if (lidResume && resumeAt && !lidClosed && Ticks() >= resumeAt)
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
            startedLogAt = Ticks() + 3ull * SYSCLOCK_ARM11;
        }
        else if (nid == 0x202 || nid == 0x203 || nid == 0x20C || (nid >= 0x110 && nid <= 0x113))
        {
            Log("system notification %03lX: %s; %s", nid,
                nid == 0x202 ? "POWER pressed" : nid == 0x203 ? "POWER held (forced power-off)" :
                nid == 0x20C ? "fatal hardware condition (mcu)" : "an application has ended",
                g_recording ? g_replay ? "the replay buffer runs" : "a recording runs" : "not recording");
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
                {   /* not a power-on that follows: the app leaves Replay as it was (an extended-memory
                       game closed and the console went back to HOME without the recorder) */
                    char t[24];
                    snprintf(t, sizeof(t), "%llu", (unsigned long long)osGetTime());
                    WriteSmall(REBOOT_FS, t, strlen(t));
                }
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
        if (IrrstWanted())
            IrrstOpen();
        const u32 pad = (~REG32(PAD_VA) & 0xFFFu) | IrrstKeys();
        if ((pad & g_cfg.hotkey) == g_cfg.hotkey)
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
                if ((toggle || cmd == REC_CMD_START) && g_cfg.recFromReplay)
                    RecFromReplay();
                else if (toggle || cmd == REC_CMD_START)
                {
                    const bool replayNormal = !g_lite;   /* the buffer had its memory: the recording should too */
                    StopRecording("a recording starts", false);
                    if (replayNormal)
                        WaitMemoryBack();
                    if (!StartRecording())
                        LED_SIGNAL(LED_EV_ERROR);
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
                svcSleepThread((u64)(g_recording ? sleepUs : POLL_REC_US) * 1000ull);
                continue;
            }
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
            else if (now - lastSdCheck > 5ull * SYSCLOCK_ARM11)
            {
                lastSdCheck = now;
                g_shared.sdFreeMb = SdFreeMb();
                if (g_written + 2 * CHUNK_ALLOC >= g_allocated && g_shared.sdFreeMb < MIN_SD_FREE_MB)
                    why = "SD card full";
            }
            if (why)
                StopRecording(why, false);
            if (goOn && !StartRecording()) /* ~1-2 s between the two files */
                LED_SIGNAL(LED_EV_ERROR);
            if (cmd == REC_CMD_EXIT)
                break;
            /* the pad, notifications and the lid are read here too: at most 20 ms late */
            svcSleepThread((u64)(g_recording ? sleepUs : POLL_REC_US) * 1000ull);
            continue;
        }

        if (cmd == REC_CMD_EXIT)
            break;
        if ((toggle || cmd == REC_CMD_START) && !g_shutdownSeen && !lidClosed)
        {
            if (!StartRecording())
                LED_SIGNAL(LED_EV_ERROR);
            continue;
        }
        /* The clip hotkey with no replay buffer running (Replay off, HOME Menu alone, a game's first
           ~15 s, an applet): red three times, as for any clip not saved. It did nothing at all, and
           a user took it for Replay not working (issue #3, 2026-11-16). */
        if (save && !g_shutdownSeen && !lidClosed)
        {
            Log("clip hotkey: no replay buffer runs (%s)", !g_cfg.replay ? "Replay is off" : "it has not started here");
            LED_SIGNAL(LED_EV_ERROR);
        }
        /* the replay buffer: on whenever the setting is and nothing else records. Not while a
           recording is about to go on (lid, HOME), nor while the next recording's file is still
           being made (its steps keep the card busy for seconds), nor while a program is still
           starting (front.h). */
        if (g_cfg.replay && !g_replayFailed && !g_shutdownSeen && !lidClosed && !lidResume && !homeResume && !appOnScreen &&
            g_frontPid && !ag_lite(&g_guard) &&
            !FrontQuiet() && Ticks() >= replayAt && (!g_prepThread || g_prepDone))
        {
            noAppSince = 0;
            if (StartRecordingAs(true))
                continue;
            if (g_rpNoSpace)
                g_shared.replayError = REC_REPLAY_NO_SPACE;
            replayAt = Ticks() + REPLAY_RETRY_US * (SYSCLOCK_ARM11 / 1000000u);
        }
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
    if (g_prepThread || g_prepFile)
    {
        const Handle h = TakePrepared();
        if (h)
            FSFILE_Close(h);
    }
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, NEXT_FS));
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, INFO_FS));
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
