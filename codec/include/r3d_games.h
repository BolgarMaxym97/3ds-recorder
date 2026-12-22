/*
 * The programs a recording went through (R3DG, r3d_format.h): one recording covers the whole console,
 * so it can start in HOME and hold several games. The recorder notes each change (r3d_games_note) and
 * writes the list just before the end record; joining merges two lists, the Gallery ranks one.
 */
#ifndef R3D_GAMES_H
#define R3D_GAMES_H

#include "r3d_format.h"

#include <string.h>

/* The list's record at its largest: what a reader takes from in front of the end record. */
#define R3D_GAMES_TAIL ((uint32_t)(sizeof(R3dRecHeader) + R3D_GAMES_MAX * sizeof(R3dGame)))

/* `tid` (0: none, HOME alone) runs from `us` on; noted only when it is another one than before. */
static inline void r3d_games_note(R3dGame *g, uint32_t *n, uint64_t tid, uint32_t us)
{
    if ((*n && g[*n - 1].titleId == tid) || *n >= R3D_GAMES_MAX)
        return;
    g[*n].titleId = tid;
    g[*n].timeUs = us;
    g[*n].reserved = 0;
    (*n)++;
}

/* The record into `out` (R3D_GAMES_TAIL bytes); its size, 0 when no program ran at all. */
static inline uint32_t r3d_games_put(uint8_t *out, const R3dGame *g, uint32_t n, uint32_t endUs)
{
    uint32_t ran = 0;
    for (uint32_t i = 0; i < n; i++)
        ran |= g[i].titleId != 0;
    if (!ran)
        return 0;
    const uint32_t len = n * (uint32_t)sizeof(R3dGame);
    const R3dRecHeader h = {R3D_MAGIC_GAMES, len, endUs, R3D_STREAM_GAMES, 0, (uint16_t)n};
    memcpy(out, &h, sizeof(h));
    memcpy(out + sizeof(h), g, len);
    return (uint32_t)sizeof(h) + len;
}

/* The list out of the `n` bytes that end where the end record starts; 0: none there. */
static inline uint32_t r3d_games_get(const uint8_t *tail, uint32_t n, R3dGame *g)
{
    for (uint32_t k = 1; k <= R3D_GAMES_MAX; k++) {
        const uint32_t len = k * (uint32_t)sizeof(R3dGame), size = (uint32_t)sizeof(R3dRecHeader) + len;
        R3dRecHeader h;
        if (size > n)
            break;
        memcpy(&h, tail + n - size, sizeof(h));
        if (h.magic != R3D_MAGIC_GAMES || h.len != len || h.cols != k || h.screen != R3D_STREAM_GAMES)
            continue;
        memcpy(g, tail + n - len, len);
        return k;
    }
    return 0;
}

/* Which programs, the one that ran longest first, each once: at most `cap`. `own` (the recorder's
   app) counts only when nothing else ran. */
static inline uint32_t r3d_games_rank(const R3dGame *g, uint32_t n, uint32_t endUs, uint64_t own, uint64_t *tids, uint32_t cap)
{
    uint64_t tid[R3D_GAMES_MAX];
    uint32_t us[R3D_GAMES_MAX], count = 0, out = 0, onlyOwn = 0;
    for (uint32_t i = 0; i < n && i < R3D_GAMES_MAX; i++) {
        const uint32_t to = i + 1 < n ? g[i + 1].timeUs : endUs, ran = to > g[i].timeUs ? to - g[i].timeUs : 0;
        uint32_t k = 0;
        if (!g[i].titleId)
            continue;
        if (own && g[i].titleId == own) {
            onlyOwn = 1;
            continue;
        }
        while (k < count && tid[k] != g[i].titleId)
            k++;
        if (k == count) {
            tid[count] = g[i].titleId;
            us[count++] = 0;
        }
        us[k] += ran;
    }
    if (!count && onlyOwn && cap) {
        tids[0] = own;
        return 1;
    }
    while (out < count && out < cap) {
        uint32_t best = out;
        for (uint32_t i = out + 1; i < count; i++)
            if (us[i] > us[best])
                best = i;
        const uint64_t t = tid[best];
        const uint32_t u = us[best];
        for (uint32_t i = best; i > out; i--) { /* the others keep their order */
            tid[i] = tid[i - 1];
            us[i] = us[i - 1];
        }
        tid[out] = t;
        us[out] = u;
        tids[out++] = t;
    }
    return out;
}

#endif
