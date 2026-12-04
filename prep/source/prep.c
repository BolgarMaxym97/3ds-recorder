/*
 * .r3d -> MP4 (H.264 + AAC-LC) with resume points, as a two-thread pipeline. See prep.h.
 *
 * Who owns what: the producer reads the recording and owns the screens, the YUV picture, the
 * audio chain and the AAC encoder; the consumer owns the H.264 encoder and the three output
 * files. They meet in a single-producer / single-consumer ring of items (a picture in one of
 * PIC_SLOTS buffers, an AAC frame, the end). A resume point needs both halves' state: the
 * producer takes it when the consumer has handled everything queued (then nothing moves).
 */
#include "prep.h"

#include <math.h>
#include <stdio.h>
#include <sys/types.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "audio_eq.h"
#include "audio_place.h"
#include "voice_mix.h"
#include "clip.h"
#include "codec.h"
#include "huff.h"
#include "inputs.h"
#include "r3d_format.h"

#include "cmnMemory.h"
#include "voAAC.h"

#ifdef PREP_PLAIN_C   /* host builds: the same plain C path the console runs (no NEON / SSE) */
#undef __ARM_NEON
#undef __aarch64__
#undef __SSE2__
#endif
/* prep_profile (PrepOptions.profile): the encoder's time per stage of a macroblock (minih264e.h
   H264E_PROF), in opt.ticks. One job encodes at a time; with slices on two cores the sums are rough. */
static int g_prof;
static uint64_t (*g_profTicks)(void);
static uint64_t g_profT[PREP_PROF_STAGES];
#define H264E_PROF(stage, statement)                          \
    do {                                                      \
        if (g_prof) {                                         \
            const uint64_t t0_ = g_profTicks();               \
            statement;                                        \
            g_profT[stage] += g_profTicks() - t0_;            \
        } else {                                              \
            statement;                                        \
        }                                                     \
    } while (0)
#define MINIH264_IMPLEMENTATION
#include "minih264e.h"

/* The video's bit rate and quantizer range. 1500 kbit/s with QP 20-34 gave 32.1 dB against the
   recording's own pictures in a Mario Kart 7 race and looked soft on a phone; 3500 with QP 18-32
   gives 34.6 dB for 1.6x the bytes and ~11% more encoder time (host, 2026-11-11). */
#ifndef PREP_VIDEO_KBPS
#define PREP_VIDEO_KBPS 3500
#define PREP_QP_MIN 18
#define PREP_QP_MAX 32
#endif
/*
 * The video's clock: milliseconds, and a frame's time is when the recorder captured it. Before,
 * frames sat on a grid of the recording's rate (30 a second), but the console captures every
 * second refresh of 59.83 Hz (29.92 a second) and the two screens at different moments, so on the
 * grid each screen repeated a frame every few seconds: the bottom screen looked short of frames
 * in the MP4 though the recording had them all (O3DS 0.12.1, 2026-11-11). A picture goes out
 * once COALESCE_MS have passed since the first screen changed, so both screens' frames of one
 * refresh pair share a picture (one video frame for the two, as before).
 */
#define GRID_HZ 1000u
#define COALESCE_MS(fps) (600u / (uint32_t)(fps))   /* 20 ms at 30 frames a second */
/*
 * The main screen sets the video's pace: a picture's time is its main screen's change, and a change
 * of the second screen alone waits up to a frame (SECOND_WAIT_MS) for the main screen's next one and
 * goes with it. Before, a picture went out 20 ms after whichever screen changed first, so a bottom
 * frame a refresh or two after the top one made a picture of its own and cut the top's 33 ms into
 * 25 + 8: the top screen jerked though every frame was there. Its time is then the main screen's.
 */
#define SECOND_WAIT_MS(fps) (1000u / (uint32_t)(fps))
#define DIRTY_INPUT 4u
/* A picture that stays at least this long (a menu, a pause) is encoded once more, as a key frame at
   the best quality: still pictures look sharp. A picture the same as the one before is not encoded
   again: the last frame lasts longer. (From Yu08083/3ds-recorder y02, 2026-11-22.) */
#define STILL_TICKS (GRID_HZ * 2 / 5)
#define STILL_BYTES 8   /* its bytes, against an ordinary frame's */
#define TOP_N (400 * 240)
#define BOT_N (320 * 240)
#define AAC_FRAME 1024              /* samples per channel in one AAC frame */
#define AAC_WARM 2                  /* frames fed again into a new encoder on resume */
#define AAC_OUT_MAX 6144            /* bytes of one stereo AAC frame at most (6144 bits per channel) */
#define OUT_RATE 32000              /* AAC sample rate (index 5) */
#define AAC_DELAY 1600              /* vo-aacenc: 1024 + 576 block-switch look-ahead (measured on host) */
#define SLOT_MAGIC 0x50455250u      /* "PREP" */
#define SLOT_VERSION 6u              /* 4: the video's clock in ms (GRID_HZ), State.dirtySince; 5: buttons, held pictures; 6: the voice */
#define IN_SAVED 48u                 /* button samples read ahead of the picture kept in a resume point */
#define FTYP_SIZE 32u
#define MDAT_START (FTYP_SIZE + 8u) /* first sample byte */
#define TBL_AUDIO 0x80000000u
#define TBL_KEY 0x40000000u
#define TBL_DUR 0x3FFFFFFFu
#define RING 64                     /* queued items (a picture is one; ~1.3 AAC frames per picture) */
#define PIC_SLOTS 3                 /* pictures in flight */
#define SRC_BUF (256u << 10)        /* stdio buffers: the SD card wants few, large requests */
#define OUT_BUF (256u << 10)        /* the MP4's bytes go out in pieces this large */
#define OUT_BUFS 4                  /* of them: the card stops for seconds at times (O3DS, up to 4.9 s for
                                       one piece, 2026-11-28/29) and two made the encoder wait 21 of 193 s */
#define TBL_BUF (32u << 10)

/* Everything a resume point holds besides the two screens' pixels. Plain data only.
   [P] producer's, [C] consumer's; read together only when the queue is empty. */
typedef struct {
    uint32_t magic, version, seq, crc;
    uint64_t srcSize, srcOffset;        /* [P] srcOffset: the record to read next */
    uint64_t emitted;                   /* [P] clock ticks (GRID_HZ) done */
    uint64_t dirtySince;                /* [P] the tick the picture first changed at since the last frame */
    uint64_t pendTick;                  /* [C] tick of the last video frame (its length is not known yet) */
    uint32_t partSize, tblCount;        /* [C] */
    uint32_t pendOffset, pendSize, pendKey, havePending; /* [C] */
    uint32_t videoFrames, audioFrames, dirty, lastUs;    /* [P] (videoFrames: pictures queued) */
    AudioPlacer ap;                     /* [P] audio chain from here on */
    AudioEq eq;
    uint32_t haveLast;
    int16_t lastPcm[320];               /* previous placed audio frame (joins, conceal) */
    double rsPos;                       /* resampler: next output, in input samples after rsHist[1] */
    float rsHist[4][2];
    uint32_t aacFill, aacHistFill;
    int16_t aacBuf[AAC_FRAME * 2];
    int16_t aacHist[AAC_WARM * AAC_FRAME * 2];
    uint32_t spsLen, ppsLen;            /* [C] */
    uint8_t sps[64], pps[64];
    uint8_t seen[2], needKey[2], pad[4]; /* [P] */
    /* [P] the buttons (PrepOptions.inputs): drawn on the last picture, the state now, the samples ahead */
    uint32_t inputs, inQueued;
    InputState inDrawn, inNow, inQ[IN_SAVED];
    int32_t micPct, gamePct, voiceClean; /* [P] what this MP4 is made with */
    VoiceMix mix;                       /* [P] the voice waiting for the game's sound */
} State;

/* a slot: State, the two screens' byte counts, then both screens as XR32 keyframes (the
   recorder's own codec: 345 KB of pixels are ~100-200 KB, and the SD card writes slowly) */
#define SLOT_BYTES ((sizeof(State) + 8 + codec_xr32_max_size(TOP_N) + codec_xr32_max_size(BOT_N) + 4095) & ~(size_t)4095)

enum { IT_PIC, IT_STILL, IT_AAC, IT_END };   /* IT_STILL: a picture that stays, at the best quality */
typedef struct {
    uint8_t type;
    uint8_t slot;       /* IT_PIC: picture buffer */
    uint32_t len;       /* IT_AAC: bytes in data */
    uint64_t tick;      /* IT_PIC: grid tick; IT_END: the end tick */
    uint8_t *data;      /* IT_AAC: malloc()ed, freed by the consumer */
} Item;

struct PrepJob {
    PrepOptions opt;
    char base[256], err[128];
    FILE *src, *part, *tbl, *prep;
    char *srcBuf, *tblBuf;
    R3dFileHeader fh;
    R3dClip clip;                       /* the recording as it is on the card: src_get */
    uint64_t clipPos, clipBufAt;        /* [P] a replay clip: where src_get is, what srcBuf holds */
    uint32_t clipBufLen;
    int srcFd;
    int both, bottomOnly, H, fps, audio, voice, skipCk, finished;
    /* [P] held pictures: the last one queued (pic[lastPic], waiting in it), when it began, the last
       resume point's tick; lastYuv: that picture without the buttons (to tell a repeat) */
    int lastPic, pendingPic;
    uint64_t pictureTick, checkpointTick;
    uint8_t *lastYuv;
    /* [P] the buttons */
    InputTrack *in;
    InputLayout inLayout;
    InputCache inCache;
    void *inCacheMem;
    double inRate, rsStep;
    uint32_t endUs, haveEnd;
    State s;
    /* producer */
    uint16_t *px[2];
    /* A screen whose last frame was C420: its words, made into YUV straight (yuv_c420); px gets the
       picture only when something needs it (a delta frame of that screen, a resume point) */
    uint8_t *c420[2];
    int pxStale[2];
    uint8_t *payload, *yuv;             /* yuv: the picture as it is now (updated a screen at a time) */
    VO_AUDIO_CODECAPI aapi;
    VO_HANDLE ah;
    VO_MEM_OPERATOR mop;
    uint32_t aacDiscard;
    uint8_t aacOut[AAC_OUT_MAX];
    /* the queue */
    Item ring[RING];
    volatile uint32_t head, tail;       /* producer writes head, consumer tail */
    volatile uint32_t produced, consumed; /* items queued / handled (handled = done with) */
    uint8_t *pic[PIC_SLOTS];
    volatile uint8_t picBusy[PIC_SLOTS];
    volatile int abort, producerDone;
    /* consumer */
    uint8_t *nal;
    size_t nalCap;
    H264E_persist_t *enc;
    H264E_scratch_t *scratch;
    H264E_run_param_t run;
    uint64_t waitSince;
    /* The MP4's bytes: the consumer fills one buffer while the writer puts the full ones on the
       SD card, in order (writing waits on the card, not on a core: the encoder goes on meanwhile). */
    uint8_t *obuf[OUT_BUFS];
    uint32_t olen[OUT_BUFS];
    volatile uint8_t ofull[OUT_BUFS];
    int ocur;                           /* [C] being filled */
    int onext;                          /* [W] the next to write */
    volatile int producerExited;
    volatile int flushReq;              /* producer / consumer: write out everything (partial too) */
    volatile int consumerDone, writerExited;
    uint32_t finalSize;                 /* the MP4's length once the index is written */
    PrepStats st;
};

#define LOAD(x) __atomic_load_n(&(x), __ATOMIC_ACQUIRE)
#define STORE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELEASE)

#include "parts/helpers.c"
#include "parts/source.c"
#include "parts/queue.c"
#include "parts/yuv.c"
#include "parts/output.c"
#include "parts/audio.c"
#include "parts/resume.c"
#include "parts/video_in.c"
#include "parts/video_out.c"
#include "parts/mp4.c"

/* ------------------------------------------------------------------ open / close */

static void state_init(PrepJob *j)
{
    State *s = &j->s;
    memset(s, 0, sizeof(*s));
    audio_placer_init(&s->ap, j->fh.audioRate ? j->fh.audioRate : R3D_AUDIO_RATE_MHZ);
    audio_eq_init(&s->eq, s->ap.rateMilliHz / 1000.0, AUDIO_EQ_FREQ_HZ, AUDIO_EQ_GAIN_DB, AUDIO_EQ_Q);
    s->micPct = j->opt.micPct, s->gamePct = j->opt.gamePct, s->voiceClean = j->opt.voiceClean;
    voice_init(&s->mix, s->ap.rateMilliHz, 0, s->micPct, s->gamePct, s->voiceClean);
    s->needKey[0] = s->needKey[1] = 1;
    s->dirty = 3;   /* tick 0 is a frame (black until the first pictures) */
    s->partSize = MDAT_START;
}

static FILE *open_file(PrepJob *j, const char *ext, const char *mode)
{
    char path[300];
    prep_path(path, sizeof(path), j->base, ext);
    return fopen(path, mode);
}

/* big stdio buffers: a few large SD requests instead of many small ones */
static void buffers(PrepJob *j)
{
    if (j->part) /* the output buffers are big already */
        setvbuf(j->part, NULL, _IONBF, 0);
    if (j->tbl && j->tblBuf)
        setvbuf(j->tbl, j->tblBuf, _IOFBF, TBL_BUF);
}

static int start_fresh(PrepJob *j, uint64_t srcSize)
{
    state_init(j);
    j->s.srcSize = srcSize;
    j->s.srcOffset = sizeof(R3dFileHeader);
    memset(j->px[0], 0, TOP_N * 2);
    memset(j->px[1], 0, BOT_N * 2);
    j->pxStale[0] = j->pxStale[1] = 0;
    j->part = open_file(j, "mp4.part", "w+b");
    j->tbl = open_file(j, "ptbl", "w+b");
    j->prep = open_file(j, "prep", "w+b");
    if (!j->part || !j->tbl || !j->prep)
        return fail(j, "cannot create files next to the recording");
    /* Reserve the MP4's space at once (~1/20 of the recording; 1/10 to be safe): written into
       a file that grows, a nearly full, fragmented card finds clusters for every piece, and
       that was 40% of the time on an Old 3DS (2026-11-06). A larger result just grows. */
    uint64_t reserve = (srcSize / 10 + (1u << 20)) & ~(uint64_t)((1u << 20) - 1);
    if (reserve < (4u << 20))
        reserve = 4u << 20;
    if (reserve > (512u << 20))
        reserve = 512u << 20;
    if (ftruncate(fileno(j->part), (off_t)reserve))
        return fail(j, "no space on the SD card");
    buffers(j);
    static const uint8_t head[MDAT_START] = {
        0, 0, 0, FTYP_SIZE, 'f', 't', 'y', 'p', 'i', 's', 'o', 'm', 0, 0, 2, 0,
        'i', 's', 'o', 'm', 'i', 's', 'o', '2', 'a', 'v', 'c', '1', 'm', 'p', '4', '1',
        0, 0, 0, 0, 'm', 'd', 'a', 't'};
    /* into the first buffer: its writes start at 0, then on whole buffers */
    memcpy(j->obuf[j->ocur], head, sizeof(head));
    j->olen[j->ocur] = sizeof(head);
    return 0;
}

static int try_resume(PrepJob *j, uint64_t srcSize)
{
    FILE *f = open_file(j, "prep", "r+b");
    if (!f)
        return 0;
    j->pxStale[0] = j->pxStale[1] = 0;
    if (load_slot(f, &j->s, j->px[0], j->px[1]) < 0 || j->s.srcSize != srcSize) {
        fclose(f);
        return 0;
    }
    j->prep = f;
    j->part = open_file(j, "mp4.part", "r+b");
    j->tbl = open_file(j, "ptbl", "r+b");
    /* the part keeps its reserved length: what follows partSize is written over */
    if (!j->part || !j->tbl || ftruncate(fileno(j->tbl), (off_t)j->s.tblCount * 12) ||
        fseek(j->part, (long)j->s.partSize, SEEK_SET) ||
        fseek(j->tbl, (long)j->s.tblCount * 12, SEEK_SET)) {
        if (j->part)
            fclose(j->part);
        if (j->tbl)
            fclose(j->tbl);
        fclose(f);
        j->part = j->tbl = j->prep = NULL;
        return 0;
    }
    buffers(j);
    if (out_realign(j, j->s.partSize)) {
        fclose(j->part);
        fclose(j->tbl);
        fclose(f);
        j->part = j->tbl = j->prep = NULL;
        return 0;
    }
    return 1;
}

PrepJob *prep_open(const char *src, const char *base, const PrepOptions *opt, char *err, size_t errLen)
{
    PrepJob *j = calloc(1, sizeof(PrepJob));
    if (!j) {
        snprintf(err, errLen, "out of memory");
        return NULL;
    }
    j->opt = *opt;
    g_prof = opt->profile && opt->ticks && opt->ticksPerMs;
    g_profTicks = opt->ticks;
    memset(g_profT, 0, sizeof(g_profT));
    j->lastPic = -1;
    snprintf(j->base, sizeof(j->base), "%s", base);
    yuv_tables();
    j->srcBuf = malloc(SRC_BUF);
    for (int i = 0; i < OUT_BUFS; i++)
        j->obuf[i] = malloc(OUT_BUF);
    j->tblBuf = malloc(TBL_BUF);
    j->src = fopen(src, "rb");
    if (!j->src || !j->srcBuf) {
        fail(j, "not a recording");
        goto error;
    }
    setvbuf(j->src, j->srcBuf, _IOFBF, SRC_BUF);
    /* 64-bit offsets: a recording over 2 GB (7 minutes of a 3D game) has no size or place that fits
       a long on the console; ftell gave -1 there (progress stayed at 0%) and the seek to a resume
       point past 2 GB failed (the job started over) */
    fseeko(j->src, 0, SEEK_END);
    const uint64_t fileSize = (uint64_t)ftello(j->src);
    if (clip_open(&j->clip, src_file, j->src, fileSize) != CLIP_OK) {
        fail(j, "not a recording");
        goto error;
    }
    if (j->clip.ring) {   /* a replay clip: the buffer is src_get's own */
        fclose(j->src);
        j->src = fopen(src, "rb");
        if (!j->src) {
            fail(j, "not a recording");
            goto error;
        }
        j->srcFd = fileno(j->src);   /* only through it from here */
        j->clip.read = clip_read_fd;
        j->clip.ctx = &j->srcFd;
    }
    j->fh = j->clip.fh;
    const uint64_t srcSize = j->clip.size;
    j->both = j->fh.mode != R3D_MODE_FULL_TOP && j->fh.mode != R3D_MODE_FULL_BOTTOM;
    j->bottomOnly = j->fh.mode == R3D_MODE_FULL_BOTTOM;   /* 400 x 240, the bottom screen centred */
    j->H = j->both ? 480 : 240;
    j->fps = j->fh.version >= 3 && j->fh.fps ? j->fh.fps : 30;
    if (j->fps > 60)
        j->fps = 30;
    j->audio = j->fh.version >= 4 && j->fh.audioRate;
    j->voice = j->audio && (j->fh.flags & R3D_FILE_VOICE);
    j->inRate = (j->fh.audioRate ? j->fh.audioRate : R3D_AUDIO_RATE_MHZ) / 1000.0;
    j->rsStep = j->inRate / OUT_RATE;
    j->px[0] = malloc(TOP_N * 2);
    j->px[1] = malloc(BOT_N * 2);
    j->c420[0] = malloc(400 * 240);
    j->c420[1] = malloc(320 * 240);
    j->payload = malloc(codec_xr32_max_size(TOP_N) + 64);
    const size_t picBytes = 400 * (size_t)j->H * 3 / 2;
    j->yuv = malloc(picBytes);
    j->lastYuv = malloc(picBytes);
    for (int i = 0; i < PIC_SLOTS; i++)
        j->pic[i] = malloc(picBytes);
    /* the buttons: only from a recording that kept them, when asked */
    if (opt->inputs && (j->fh.flags & R3D_FILE_INPUT)) {
        j->in = malloc(sizeof(InputTrack));
        j->inCacheMem = malloc(INPUT_CACHE_BYTES);
        if (j->in && j->inCacheMem) {
            input_track_init(j->in);
            input_cache_init(&j->inCache, j->inCacheMem);
            const InputScreens sc = {400, j->H, j->bottomOnly ? -1 : 0, 0, j->both || j->bottomOnly ? 40 : -1, j->both ? 240 : 0};
            input_layout(&j->inLayout, &sc);
        } else {
            fail(j, "out of memory");
            goto error;
        }
    }
    int obufOk = 1;
    for (int i = 0; i < OUT_BUFS; i++)
        obufOk &= j->obuf[i] != NULL;
    if (!obufOk || !j->px[0] || !j->px[1] || !j->c420[0] || !j->c420[1] || !j->payload || !j->yuv || !j->lastYuv || !j->pic[PIC_SLOTS - 1] || !j->pic[0] || !j->pic[1]) {
        fail(j, "out of memory");
        goto error;
    }
    memset(j->yuv, 16, 400 * (size_t)j->H);
    memset(j->yuv + 400 * j->H, 128, 400 * (size_t)j->H / 2);
    int resumed = try_resume(j, srcSize);
    /* made with the buttons on, now off (or back), or a voice with other settings: over */
    if (resumed && (j->s.inputs != (j->in != NULL) ||
                    (j->voice && (j->s.micPct != opt->micPct || j->s.gamePct != opt->gamePct || j->s.voiceClean != opt->voiceClean)))) {
        fclose(j->prep), fclose(j->part), fclose(j->tbl);
        j->prep = j->part = j->tbl = NULL;
        resumed = 0;
    }
    if (!resumed && start_fresh(j, srcSize))
        goto error;
    if (video_open(j) || (j->audio && aac_open(j)))
        goto error;
    j->s.inputs = j->in != NULL;
    if (j->in && !resumed) {
        j->s.inDrawn.tx = j->s.inDrawn.ty = R3D_TOUCH_NONE;
        j->s.inNow = j->s.inDrawn;
    }
    if (resumed) {
        j->st.resumedFrom = j->s.videoFrames;
        j->skipCk = j->s.dirty != 0;   /* the resume point is this very state (a change still to queue) */
        j->checkpointTick = j->s.emitted;
        for (int sc = 0; sc < 2; sc++)
            if (j->s.seen[sc] && SCREEN_SHOWN(j, sc))
                yuv_screen(j, sc);
        if (!j->s.dirty && j->s.videoFrames)   /* the picture already in the video: a repeat is not encoded again */
            memcpy(j->lastYuv, j->yuv, picBytes), j->lastPic = 0;
        if (j->in) {
            j->in->now = j->s.inNow;
            for (uint32_t i = 0; i < j->s.inQueued && i < IN_SAVED; i++)
                j->in->q[j->in->head++ % INPUT_QUEUE] = j->s.inQ[i];
        }
        if (j->audio && j->s.aacHistFill) {   /* warm the new encoder up; its output is in the file */
            j->aacDiscard = j->s.aacHistFill;
            for (uint32_t i = AAC_WARM - j->s.aacHistFill; i < AAC_WARM; i++) {
                int16_t frame[AAC_FRAME * 2];
                memcpy(frame, j->s.aacHist + i * AAC_FRAME * 2, sizeof(frame));
                if (aac_encode(j, frame))
                    goto error;
            }
            j->aacDiscard = 0;
        }
    }
    if (src_seek(j, j->s.srcOffset)) {
        fail(j, "cannot read the recording");
        goto error;
    }
    return j;
error:
    snprintf(err, errLen, "%s", j->err[0] ? j->err : "cannot open");
    prep_close(j);
    return NULL;
}

void prep_close(PrepJob *j)
{
    if (!j)
        return;
    if (j->ah)
        j->aapi.Uninit(j->ah);
    for (uint32_t t = j->tail; t != j->head; t++)   /* sound frames still queued */
        if (j->ring[t % RING].type == IT_AAC)
            free(j->ring[t % RING].data);
    if (j->src)
        fclose(j->src);
    if (j->part)
        fclose(j->part);
    if (j->tbl)
        fclose(j->tbl);
    if (j->prep)
        fclose(j->prep);
    free(j->enc);
    free(j->scratch);
    free(j->px[0]);
    free(j->px[1]);
    free(j->c420[0]);
    free(j->c420[1]);
    free(j->payload);
    free(j->yuv);
    free(j->lastYuv);
    free(j->in);
    free(j->inCacheMem);
    for (int i = 0; i < PIC_SLOTS; i++)
        free(j->pic[i]);
    free(j->nal);
    free(j->srcBuf);
    for (int i = 0; i < OUT_BUFS; i++)
        free(j->obuf[i]);
    free(j->tblBuf);
    free(j);
}

uint32_t prep_permille(const PrepJob *j)
{
    if (j->finished)
        return 1000;
    const uint32_t p = j->s.srcSize ? (uint32_t)(j->s.srcOffset * 1000 / j->s.srcSize) : 0;
    return p > 999 ? 999 : p;
}

const PrepStats *prep_stats(const PrepJob *j)
{
    PrepStats *st = (PrepStats *)&j->st;   /* the stage times live in g_profT while it encodes */
    for (int i = 0; i < PREP_PROF_STAGES; i++)
        st->h264Ms[i] = g_prof ? (double)g_profT[i] / j->opt.ticksPerMs : 0.0;
    return st;
}

/* prep_profile's line: the encoder's stages in ms and % of its time (empty when not timed) */
void prep_profile_line(const PrepJob *j, char *out, size_t cap)
{
    out[0] = 0;
    if (!g_prof || cap == 0)
        return;
    const PrepStats *st = prep_stats(j);
    const double *t = st->h264Ms, all = st->videoMs > 0 ? st->videoMs : 1;
    const double mb = t[0] + t[1] + t[2] + t[3] + t[4] + t[5];
    snprintf(out, cap,
             "H.264 %.0f ms: input %.0f (%.0f%%), inter %.0f (%.0f%%), intra %.0f (%.0f%%), chroma %.0f (%.0f%%), "
             "write %.0f (%.0f%%: transform+quant %.0f, CAVLC %.0f, rest %.0f), deblock %.0f (%.0f%%), "
             "outside macroblocks %.0f (%.0f%%)",
             st->videoMs, t[0], 100 * t[0] / all, t[1], 100 * t[1] / all, t[2], 100 * t[2] / all, t[3],
             100 * t[3] / all, t[4], 100 * t[4] / all, t[6], t[7], t[4] - t[6] - t[7], t[5], 100 * t[5] / all,
             st->videoMs - mb, 100 * (st->videoMs - mb) / all);
}

const char *prep_error(const PrepJob *j)
{
    return j->err;
}
