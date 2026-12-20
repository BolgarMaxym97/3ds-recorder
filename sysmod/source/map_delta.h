#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include "codec.h"
#include "r3d_format.h"

/* Only in the direct single-converter profile. While XR32 is inactive
   reuse its 150 KiB reference as two alternating C420 buffers. */
enum { MAP_BYTES = 320 * 240, MAP_KEY = 30 };
typedef struct {
    uint32_t chain, half, attempts, patches, keys, rejected, slow, peakUs;
    uint32_t streak, bypass, breaks;
    uint64_t saved, totalUs;
} MapDelta;

static inline uint8_t *map_target(MapDelta *m, void *ref)
{
    return (uint8_t *)ref + m->half * MAP_BYTES;
}

/* Called only after reserving space for a full key. A poor result can
   overwrite the entire scratch output with the independent original. */
static inline uint32_t map_store(MapDelta *m, void *ref, uint8_t *dst, uint32_t *magic, bool *key)
{
    uint8_t *cur = map_target(m, ref);
    m->half ^= 1;
    uint32_t n = 0;
    if (m->chain && m->chain < MAP_KEY) {
        ++m->attempts;
        n = (uint32_t)codec_d420_pack(map_target(m, ref), cur, dst);
        if (n > MAP_BYTES - 4096) n = 0;
        if (!n) ++m->rejected;
    }
    if (n) {
        *magic = R3D_MAGIC_DFRAME;
        *key = false;
        ++m->patches;
        ++m->chain;
        m->saved += MAP_BYTES - n;
        return n;
    }
    memcpy(dst, cur, MAP_BYTES);
    *magic = R3D_MAGIC_CFRAME;
    *key = true;
    m->chain = 1;
    ++m->keys;
    return MAP_BYTES;
}

/* A lone preemption must not disable compression for the rest of the
   recording. After three expensive or unprofitable attempts, cool off. */
static inline void map_cost(MapDelta *m, uint32_t us, bool failed)
{
    m->totalUs += us;
    if (us > m->peakUs) m->peakUs = us;
    m->slow += us > 4500;
    if (failed || us > 4500) {
        if (++m->streak == 3) {
            m->bypass = 60;
            m->streak = m->chain = 0;
            ++m->breaks;
        }
    } else m->streak = 0;
}
