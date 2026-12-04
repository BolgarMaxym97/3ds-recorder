#ifndef R3D_VOICE_MIX_H
#define R3D_VOICE_MIX_H
/*
 * The player's voice (R3DV records) mixed into the game's sound: r3dconv, the console's MP4s (prep/),
 * the app's player; web/r3d.js has the same arithmetic. The file keeps both sounds as they were
 * recorded, the volumes are applied here.
 *
 * Positions are samples at the recording's rate (audio_place.h's timeline). Every 256 samples of
 * the voice are placed at their time; their length there is stretched by up to VOICE_STRETCH samples, so that they meet the
 * next ones: the recorder's microseconds run 0.04% fast against its samples, and appending them back to back
 * would be 20 ms off after 50 s. A jump over VOICE_JUMP (a pause, a lost record) starts anew.
 *
 * The voice goes in after the treble cut (audio_eq.h): that one stands for the console's speaker.
 * In the file it comes before the game's sound of the same time (r3d_format.h), but the game may be
 * silent for minutes, with no records: readers then put silence up to VOICE_LAG_US before the voice
 * (voice_due), or the ring below would overflow.
 */
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "voice_clean.h"

#define VOICE_RING    16384u     /* 0.5 s */
#define VOICE_MAX_IN  1024u      /* R3D_VOICE_MAX */
#define VOICE_JUMP    655        /* 20 ms */
#define VOICE_STRETCH 2
#define VOICE_LAG_US  200000u
#define VOICE_CUT_HZ  90.0       /* a high-pass: hands on the console, the buttons */
#define VOICE_BASE_Q12 16345     /* "100%" is +12 dB: the chip gives speech at about -34 dBFS, the game at
                                    VOICE_GAME_PCT is about -29 (+4 dB was too quiet in Mario Kart 7, user 2026-12-04) */
#define VOICE_MIC_PCT  100
#define VOICE_GAME_PCT 20        /* -14 dB; only in recordings that have a voice */
#define VOICE_MIC_MAX  300

typedef struct {
    int32_t micQ, gameQ;         /* volumes, 1.0 = 4096 */
    uint32_t rateMilliHz;
    uint64_t at;                 /* the next sample to be mixed */
    int64_t next;                /* where the next hop of the voice goes */
    uint32_t started;
    int32_t last;                /* the previous record's last sample */
    double b0, b1, b2, a1, a2, z1, z2;
    uint32_t cleanOn;
    VoiceClean clean;
    int16_t ring[VOICE_RING];    /* [at, at + VOICE_RING), zero where there is no voice */
} VoiceMix;

static inline void voice_volumes(VoiceMix *v, int micPct, int gamePct)
{
    v->micQ = VOICE_BASE_Q12 * (micPct < 0 ? 0 : micPct > VOICE_MIC_MAX ? VOICE_MIC_MAX : micPct) / 100;
    v->gameQ = 4096 * (gamePct < 0 ? 0 : gamePct > 100 ? 100 : gamePct) / 100;
}

/* at: the sample the sound goes on from (0, or after a seek). */
static inline void voice_init(VoiceMix *v, uint32_t rateMilliHz, uint64_t at, int micPct, int gamePct, int clean)
{
    memset(v, 0, sizeof(*v));
    v->cleanOn = clean != 0;
    voice_clean_init(&v->clean);
    v->rateMilliHz = rateMilliHz;
    v->at = at;
    voice_volumes(v, micPct, gamePct);
    /* RBJ cookbook high-pass, Q 0.7071, at the microphone's rate (half the recording's) */
    const double w0 = 2.0 * 3.14159265358979323846 * VOICE_CUT_HZ / (rateMilliHz / 2000.0);
    const double c = cos(w0), alpha = sin(w0) / (2.0 * 0.70710678), a0 = 1.0 + alpha;
    v->b0 = v->b2 = (1.0 + c) / 2.0 / a0;
    v->b1 = -(1.0 + c) / a0;
    v->a1 = -2.0 * c / a0;
    v->a2 = (1.0 - alpha) / a0;
}

static inline uint64_t voice_sample_at(const VoiceMix *v, uint32_t timeUs)
{
    return (uint64_t)timeUs * v->rateMilliHz / 1000000000ull;
}

/* VOICE_HOP samples that start at `due`. */
static inline void voice_hop(VoiceMix *v, int64_t due, const int16_t *pcm, uint32_t div)
{
    if (v->cleanOn)
        due -= VOICE_HOP * div;   /* what comes out of the filter is the hop before */
    int64_t d = due - v->next;
    if (!v->started || d > VOICE_JUMP || d < -VOICE_JUMP) {
        v->started = 1;
        v->next = due;
        v->last = 0;
        memset(v->clean.prev, 0, sizeof(v->clean.prev));
        memset(v->clean.ola, 0, sizeof(v->clean.ola));
        d = 0;
    }
    const int32_t out = (int32_t)(VOICE_HOP * div) + (int32_t)(d > VOICE_STRETCH ? VOICE_STRETCH : d < -VOICE_STRETCH ? -VOICE_STRETCH : d);
    int32_t in[VOICE_HOP + 1];   /* in[0]: the previous hop's last sample */
    in[0] = v->last;
    for (uint32_t i = 0; i < VOICE_HOP; i++) {
        const double x = pcm[i];
        double y = v->b0 * x + v->z1;
        v->z1 = v->b1 * x - v->a1 * y + v->z2;
        v->z2 = v->b2 * x - v->a2 * y;
        y = y > 32767.0 ? 32767.0 : y < -32768.0 ? -32768.0 : y;
        in[i + 1] = (int32_t)lrint(y);
    }
    if (v->cleanOn)
        voice_clean_hop(&v->clean, in + 1);
    v->last = in[VOICE_HOP];
    for (int32_t k = 0; k < out; k++) {   /* linear between the samples */
        const int64_t q = v->next + k;
        if (q < (int64_t)v->at || q - (int64_t)v->at >= (int64_t)VOICE_RING)
            continue;
        const int32_t p = (k + 1) * (int32_t)VOICE_HOP, i = p / out, f = p % out;
        const int32_t a = in[i], b = i < (int32_t)VOICE_HOP ? in[i + 1] : a;
        v->ring[q % VOICE_RING] = (int16_t)(a + (b - a) * f / out);
    }
    v->next += out;
}

/* One R3DV record: `n` mono samples (whole hops), each `div` (srcFormat + 1) samples of the recording's
   rate long. */
static inline void voice_add(VoiceMix *v, uint32_t timeUs, const int16_t *pcm, uint32_t n, uint32_t div)
{
    if (n > VOICE_MAX_IN || n % VOICE_HOP || div == 0 || div > 4)
        return;
    for (uint32_t i = 0; i < n; i += VOICE_HOP)
        voice_hop(v, (int64_t)voice_sample_at(v, timeUs) + (int64_t)(i * div), pcm + i, div);
}

/* The voice of the next sample (and its place in the ring freed). */
static inline int32_t voice_take(VoiceMix *v)
{
    int16_t *p = &v->ring[v->at++ % VOICE_RING];
    const int32_t x = *p;
    *p = 0;
    return x;
}

/* Peaks over 3/4 of full scale bend instead of being cut. */
static inline int32_t voice_soft(int32_t x)
{
    const int32_t m = x < 0 ? -x : x;
    if (m <= 24576)
        return x;
    const int32_t d = m - 24576, y = 24576 + (int32_t)((int64_t)d * 8191 / (d + 8191));
    return x < 0 ? -y : y;
}

/* `n` stereo samples of the game's sound (after the treble cut) in place. */
static inline void voice_run(VoiceMix *v, int16_t *s, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        const int32_t m = (voice_take(v) * v->micQ) >> 12;
        s[2 * i] = (int16_t)voice_soft(((s[2 * i] * v->gameQ) >> 12) + m);
        s[2 * i + 1] = (int16_t)voice_soft(((s[2 * i + 1] * v->gameQ) >> 12) + m);
    }
}

/* Samples of silence the game's sound (`placed` samples so far) needs before a voice record at
   timeUs goes in; 0 when it is close enough. Whole DSP frames only: audio_tail fits in them. */
static inline uint32_t voice_due(const VoiceMix *v, uint64_t placed, uint32_t timeUs)
{
    if (timeUs < VOICE_LAG_US)
        return 0;
    const uint64_t to = voice_sample_at(v, timeUs - VOICE_LAG_US);
    return to >= placed + 160u ? (uint32_t)(to - placed) : 0;
}

#endif
