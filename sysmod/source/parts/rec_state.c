/* main.c, part: recording state (slots, ring, codec, key marks, drops).
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ recording state */

typedef struct {
    u8 *buf;
    u32 cap;
    volatile u32 state;   /* 0 free, 1 DMA running (its handle open), 2 DMA done (handle closed), to encode */
    Handle dma;
    u8 screen, isStatic, wide;   /* wide: the top screen's 800 px mode, 800 columns DMA'd */
    u32 fmt, stride, size, timeUs;
    u64 startTick;
#if REC_OLD30 == 2
    u64 readyTick;
#endif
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
static bool   g_c420Always;              /* plugin C420 profile, optional bottom reference */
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
#include "compact.h"
static Compact g_compact;
static bool g_bottomDelta;
static u32 g_otherEndUs; /* single ring producer, read only after drain */
static void NoteEnd(u32 us)
{
    if (us > g_otherEndUs) g_otherEndUs = us;
}
static u32 g_joinGapMs, g_firstVideoUs;
static bool   g_old30;
#if REC_OLD30 == 2
#include "pace30.h"
static bool g_bgrPair;
#include "map_pace.h"
#include "guard214.h"
#include "rc215.h"
#include "rc216.h"
#include "rc217.h"
#include "rc218.h"
static CardBurst g_burst;
static u32 g_topRecovered, g_replayYield, g_mapRelief;
static Guard216 g_guard216;
static CaptureBudget g_captureBudget;
static PlayBudget g_budget;
static SoundWatch g_sound;
static bool g_mapPlay, g_idleProbe, g_idleFast;
static u32 g_solidFrames, g_extraRoom, g_slowPollAt, g_slowPollKB;
static u32 g_inputUntil;
#include "map_delta.h"
static MapDelta g_delta;
static MapPace g_map;
static bool g_smashPair;
static u32 g_lastGapN;
static struct { u32 at, gap, kb, cost; } g_lastGaps[10];
static SparseTrial g_sparse;
static u32 g_pollRequested, g_wakeLate, g_wakePeak, g_bottomCost;
static u64 g_sleepStart;
static u32 g_noSlotByScreen[2], g_ringByScreen[2], g_maxBusy[2], g_quietCuts;
static u32 g_dmaPeak[2], g_readyPeak[2], g_readySlow[2], g_stale[2], g_refHeld;
static volatile u32 g_pairs, g_sdBusyMs, g_dspHoles;
static u32 g_dspPrevious;
static volatile bool g_pairOn;
static bool g_manualRace, g_timingMetrics, g_fastPair, g_compareAudio, g_audioRecover;
static u32 g_pressureTicks, g_lend, g_lendTicks, g_maxPollUs, g_late50, g_gapNear5[2];
static u64 g_cardProgressUs, g_cardRead;
static u32 g_cardCap, g_cardSkips, g_cardWorst, g_cardRelief, g_audioPeak;
static u32 g_earlyGap[2], g_pollAtMax, g_audioCatchups;
#endif
static u32    g_secondRepeats;   /* published by VideoStored, sampled by PollScreens */
static u32    g_gap50[2], g_gap100[2], g_gapMax[2];   /* frame timestamps, microseconds */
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
static _Atomic bool g_writerActive;   /* a file is open and the writer drains the ring */
static _Atomic bool g_writerBusy;     /* writer inside an iteration (set before it checks g_writerActive) */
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
#if REC_OLD30 == 2
    if ((unsigned)screen < 2) {
        g_noSlotByScreen[screen] += kind == DROP_NO_SLOT;
        g_ringByScreen[screen] += kind == DROP_RING;
    }
#endif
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
#if REC_OLD30 == 2
static LightEvent g_writerEvent;
static u32 g_lightFrames, g_quickRestore;
#endif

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
static volatile bool g_prepPaused;   /* PrepMain waits for the card to be quiet (a program started): not writing */

/* application owning FCRAM framebuffers: pid only, never a handle */
static u32 g_appPid, g_appBase, g_ownPid;
static u64 g_lastAppTid;   /* the last application SeeApplication saw (for the limit left after it) */
static Handle g_appResLimit;   /* the applications' resource limit (pm's), for AppMemFix; never a process */
