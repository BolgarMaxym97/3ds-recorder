#ifndef R3D_VOICE_CLEAN_H
#define R3D_VOICE_CLEAN_H
/*
 * The steady noise (hiss, hum) taken out of the voice: 512-sample spectra (31 ms, half overlapping) at
 * the microphone's rate, each bin turned down by how little it stands over its own noise floor. The
 * floor is the least the bin's smoothed power fell to in the last ~1.5 s, so no silent stretch
 * has to be picked out. VOICE_CLEAN_MIN keeps some noise (-14 dB): less of it warbles.
 * Clicks and knocks are not steady: they stay. On O3DS recordings of 2026-12-03 the pauses got
 * 10-13 dB quieter, the loud parts 0.4-1.5 dB. The result comes VOICE_HOP samples late (voice_mix.h
 * places it earlier by as much).
 */
#include <math.h>
#include <stdint.h>
#include <string.h>

#define VOICE_FFT   512u
#define VOICE_HOP   256u
#define VOICE_BINS  257u
#define VOICE_PARTS 8u           /* the floor's window: parts of VOICE_PART_HOPS hops */
#define VOICE_PART_HOPS 12u
#define VOICE_CLEAN_MIN  0.2
#define VOICE_CLEAN_OVER 2.0     /* a minimum lies under the mean */

typedef struct {
    double win[VOICE_FFT], tc[VOICE_FFT / 2], ts[VOICE_FFT / 2];   /* window, twiddles */
    double re[VOICE_FFT], im[VOICE_FFT];
    double prev[VOICE_HOP], ola[VOICE_HOP];
    double pow[VOICE_BINS], low[VOICE_BINS], gp[VOICE_BINS], part[VOICE_PARTS][VOICE_BINS];
    uint32_t hops, at, warm;
} VoiceClean;

static inline void voice_clean_init(VoiceClean *c)
{
    memset(c, 0, sizeof(*c));
    for (uint32_t i = 0; i < VOICE_FFT; i++)
        c->win[i] = sin(3.14159265358979323846 * (i + 0.5) / VOICE_FFT);
    for (uint32_t i = 0; i < VOICE_FFT / 2; i++) {
        c->tc[i] = cos(2.0 * 3.14159265358979323846 * i / VOICE_FFT);
        c->ts[i] = -sin(2.0 * 3.14159265358979323846 * i / VOICE_FFT);
    }
    for (uint32_t k = 0; k < VOICE_BINS; k++) {
        c->low[k] = 1e30;
        c->gp[k] = 1.0;
        for (uint32_t p = 0; p < VOICE_PARTS; p++)
            c->part[p][k] = 1e30;
    }
}

/* In place; dir 1 forward, -1 backward (not scaled). */
static inline void voice_fft(VoiceClean *c, double dir)
{
    double *re = c->re, *im = c->im;
    for (uint32_t i = 1, j = 0; i < VOICE_FFT; i++) {
        uint32_t b = VOICE_FFT >> 1;
        for (; j & b; b >>= 1)
            j ^= b;
        j ^= b;
        if (i < j) {
            const double r = re[i], m = im[i];
            re[i] = re[j], im[i] = im[j];
            re[j] = r, im[j] = m;
        }
    }
    for (uint32_t len = 2; len <= VOICE_FFT; len <<= 1) {
        const uint32_t half = len >> 1, step = VOICE_FFT / len;
        for (uint32_t k = 0; k < half; k++) {
            const double wr = c->tc[k * step], wi = dir * c->ts[k * step];
            for (uint32_t i = k; i < VOICE_FFT; i += len) {
                const uint32_t j = i + half;
                const double r = re[j] * wr - im[j] * wi, m = re[j] * wi + im[j] * wr;
                re[j] = re[i] - r, im[j] = im[i] - m;
                re[i] += r, im[i] += m;
            }
        }
    }
}

/* The floor learns from this spectrum. */
static inline void voice_clean_learn(VoiceClean *c)
{
    for (uint32_t k = 0; k < VOICE_BINS; k++) {
        const double p = c->re[k] * c->re[k] + c->im[k] * c->im[k];
        c->pow[k] = c->warm ? 0.85 * c->pow[k] + 0.15 * p : p;
        if (c->pow[k] < c->low[k])
            c->low[k] = c->pow[k];
    }
    c->warm = 1;
    if (++c->hops < VOICE_PART_HOPS)
        return;
    c->hops = 0;
    memcpy(c->part[c->at], c->low, sizeof(c->low));
    c->at = (c->at + 1u) % VOICE_PARTS;
    memcpy(c->low, c->pow, sizeof(c->low));
}

static inline double voice_clean_gain(VoiceClean *c, uint32_t k)
{
    double floor = c->low[k];
    for (uint32_t p = 0; p < VOICE_PARTS; p++)
        if (c->part[p][k] < floor)
            floor = c->part[p][k];
    const double over = (c->re[k] * c->re[k] + c->im[k] * c->im[k]) / (floor * VOICE_CLEAN_OVER + 1e-3);
    const double xi = 0.96 * c->gp[k] + 0.04 * (over > 1.0 ? over - 1.0 : 0.0);   /* smooth: no "musical" noise */
    double g = xi / (1.0 + xi);
    g = g < VOICE_CLEAN_MIN ? VOICE_CLEAN_MIN : g;
    c->gp[k] = g * g * over;
    return g;
}

/* VOICE_HOP samples in place: in, the next ones; out, the cleaned ones before them. */
static inline void voice_clean_hop(VoiceClean *c, int32_t *s)
{
    uint32_t sound = 0;
    for (uint32_t i = 0; i < VOICE_HOP; i++) {
        c->re[i] = c->prev[i] * c->win[i];
        c->re[VOICE_HOP + i] = s[i] * c->win[VOICE_HOP + i];
        c->prev[i] = s[i];
        sound += s[i] > 1 || s[i] < -1;
    }
    memset(c->im, 0, sizeof(c->im));
    voice_fft(c, 1.0);
    if (sound > VOICE_HOP / 2)   /* not from the recorder's own silence: the floor would be zero */
        voice_clean_learn(c);
    for (uint32_t k = 0; k < VOICE_BINS; k++) {
        const double g = voice_clean_gain(c, k);
        c->re[k] *= g, c->im[k] *= g;
        if (k && k < VOICE_FFT / 2) {
            c->re[VOICE_FFT - k] = c->re[k];
            c->im[VOICE_FFT - k] = -c->im[k];
        }
    }
    voice_fft(c, -1.0);
    for (uint32_t i = 0; i < VOICE_HOP; i++) {
        double y = c->ola[i] + c->re[i] / VOICE_FFT * c->win[i];
        c->ola[i] = c->re[VOICE_HOP + i] / VOICE_FFT * c->win[VOICE_HOP + i];
        y = y > 32767.0 ? 32767.0 : y < -32768.0 ? -32768.0 : y;
        s[i] = (int32_t)lrint(y);
    }
}

#endif
