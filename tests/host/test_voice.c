/* voice_mix.h: the player's voice placed at its time and mixed into the game's sound. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "../../tools/r3dconv/voice_mix.h"

#define RATE 32768000u   /* milli-Hz: 32768 samples a second, the microphone at half of it */
#define DIV  2u

static int fails;
#define CHECK(c, ...)                                                                                       \
    do {                                                                                                    \
        if (!(c)) {                                                                                         \
            printf("test_voice: FAIL %s:%d: ", __FILE__, __LINE__);                                         \
            printf(__VA_ARGS__);                                                                            \
            printf("\n");                                                                                   \
            fails++;                                                                                        \
        }                                                                                                   \
    } while (0)

static VoiceMix g_v;

/* a 1 kHz tone at the microphone's rate, hop by hop, without a break */
static void tone(int16_t *pcm, uint32_t n, uint64_t *phase)
{
    for (uint32_t i = 0; i < n; i++, (*phase)++)
        pcm[i] = (int16_t)lrint(8000.0 * sin(2.0 * 3.14159265358979323846 * 1000.0 * (double)*phase / 16384.0));
}

/* `n` samples of the mix with the game silent; the voice's absolute level in out[] */
static void run_silent(VoiceMix *v, int32_t *out, uint32_t n)
{
    int16_t s[2 * 256];
    for (uint32_t i = 0; i < n; i += 256) {
        const uint32_t k = n - i < 256 ? n - i : 256;
        for (uint32_t j = 0; j < 2 * k; j++)
            s[j] = 0;
        voice_run(v, s, k);
        for (uint32_t j = 0; j < k; j++)
            out[i + j] = abs(s[2 * j]);
    }
}

static void test_volumes(void)
{
    VoiceMix *v = &g_v;
    voice_init(v, RATE, 0, VOICE_MIC_PCT, VOICE_GAME_PCT, 0);
    CHECK(v->micQ == VOICE_BASE_Q12 && v->gameQ == 819, "defaults %d %d", v->micQ, v->gameQ);
    voice_volumes(v, 1000, 150);
    CHECK(v->micQ == VOICE_BASE_Q12 * 3 && v->gameQ == 4096, "clamped high %d %d", v->micQ, v->gameQ);
    voice_volumes(v, -5, -5);
    CHECK(v->micQ == 0 && v->gameQ == 0, "clamped low %d %d", v->micQ, v->gameQ);

    /* the game alone, scaled by the game's volume */
    voice_init(v, RATE, 0, 100, 50, 0);
    int16_t s[4] = {10000, -10000, 4096, 0};
    voice_run(v, s, 2);
    CHECK(s[0] == 5000 && s[1] == -5000 && s[2] == 2048 && s[3] == 0, "game only %d %d %d %d", s[0], s[1], s[2], s[3]);
}

static void test_soft(void)
{
    CHECK(voice_soft(24576) == 24576 && voice_soft(-1000) == -1000, "below the knee is unchanged");
    int32_t prev = 24576;
    for (int32_t x = 24577; x < 200000; x += 37) {
        const int32_t y = voice_soft(x);
        CHECK(y >= prev && y <= 32767, "x %d → %d (prev %d)", x, y, prev);
        CHECK(voice_soft(-x) == -y, "odd at %d", x);
        prev = y;
    }
}

/* The voice starts where its time says, the hops meet without holes though the recorder's clock
   runs 0.04% fast, and a pause leaves silence before the voice comes back on time. */
static void test_place(void)
{
    VoiceMix *v = &g_v;
    voice_init(v, RATE, 0, 40, 0, 0);   /* micQ 6538: the tone stays under the soft knee */
    static int32_t out[3 * 32768];
    int16_t pcm[VOICE_HOP];
    uint64_t phase = 0;
    const uint32_t startUs = 100000;    /* sample 3276.8 */
    uint32_t hop = 0;
    for (uint32_t done = 0; done < 3 * 32768;) {
        /* the record's time: its first sample by the recorder's clock, 0.04% fast */
        while (1) {
            const double us = startUs + hop * (VOICE_HOP * 1e6 / 16384.0) * 1.0004;
            const uint32_t t = (uint32_t)us;
            if (hop >= 2 && t > startUs + 1400000 && t < startUs + 1500000) {   /* 100 ms not recorded */
                hop++;
                phase += VOICE_HOP;
                continue;
            }
            if (voice_sample_at(v, t) > done + 8192)   /* the voice is ahead of the mix, as in the file */
                break;
            tone(pcm, VOICE_HOP, &phase);
            voice_add(v, t, pcm, VOICE_HOP, DIV);
            hop++;
        }
        run_silent(v, out + done, 4096);
        done += 4096;
    }
    const uint64_t first = voice_sample_at(v, startUs);
    for (uint64_t i = 0; i < first; i++)
        CHECK(out[i] == 0, "voice before its time at %llu", (unsigned long long)i);
    /* a 1 kHz tone at 32768 Hz crosses zero every ~16 samples: a hole is a run of zeros longer than 4 */
    int run = 0, holes = 0;
    const uint64_t gapFrom = voice_sample_at(v, startUs + 1400000), gapTo = voice_sample_at(v, startUs + 1500000);
    for (uint64_t i = first + 64; i < 3 * 32768 - 64; i++) {
        if (i + 1 >= gapFrom && i <= gapTo + 1024) {
            run = 0;
            continue;
        }
        run = out[i] < 200 ? run + 1 : 0;
        holes += run == 5;
    }
    CHECK(holes == 0, "%d holes in the voice", holes);
    /* the pause: silent in its middle, the voice back within 20 ms of its end */
    uint32_t loud = 0;
    for (uint64_t i = gapFrom + 1024; i < gapTo - 1024; i++)
        loud += out[i] != 0;
    CHECK(loud == 0, "%u samples of voice inside the pause", loud);
    uint64_t back = gapTo;
    while (back < 3 * 32768 && out[back] < 2000)
        back++;
    CHECK(back < gapTo + 656, "the voice is back %lld samples after the pause", (long long)(back - gapTo));
    /* the level: 8000 × micQ / 4096 after the high-pass (which passes 1 kHz), ~12770 */
    int32_t peak = 0;
    for (uint64_t i = first + 8192; i < first + 16384; i++)
        peak = out[i] > peak ? out[i] : peak;
    CHECK(peak > 12000 && peak < 13300, "peak %d (expected ~12800)", peak);
}

/* The game's silence is filled up to VOICE_LAG_US before the voice, in whole DSP frames' worth. */
static void test_due(void)
{
    VoiceMix *v = &g_v;
    voice_init(v, RATE, 0, 100, 20, 0);
    CHECK(voice_due(v, 0, 150000) == 0, "early voice");
    CHECK(voice_due(v, 0, 1200000) == 32768, "1.2 s: %u", voice_due(v, 0, 1200000));
    CHECK(voice_due(v, 32700, 1200000) == 0, "close enough");
    CHECK(voice_due(v, 32000, 1200000) == 768, "the rest: %u", voice_due(v, 32000, 1200000));
}

/* Bad records are ignored, not crashed on. */
static void test_bad(void)
{
    VoiceMix *v = &g_v;
    voice_init(v, RATE, 0, 100, 20, 1);
    int16_t pcm[VOICE_MAX_IN + VOICE_HOP] = {0};
    voice_add(v, 1000, pcm, 100, DIV);
    voice_add(v, 1000, pcm, VOICE_MAX_IN + VOICE_HOP, DIV);
    voice_add(v, 1000, pcm, VOICE_HOP, 0);
    voice_add(v, 1000, pcm, VOICE_HOP, 5);
    CHECK(!v->started, "a bad record was used");
    voice_add(v, 0xFFFFFFF0u, pcm, VOICE_HOP, DIV);   /* far past the ring: nothing written */
    int32_t out[512];
    run_silent(v, out, 512);
    for (int i = 0; i < 512; i++)
        CHECK(out[i] == 0, "far record landed at %d", i);
}

int main(void)
{
    test_volumes();
    test_soft();
    test_place();
    test_due();
    test_bad();
    if (fails)
        return 1;
    printf("test_voice: ok\n");
    return 0;
}
