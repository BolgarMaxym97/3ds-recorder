#pragma once
/* app.log lines waiting in RAM for the log thread (recorder.c): the UI never waits for the SD card to
   log a line. A slow card behind the module's 1 GB file kept the UI loop still 4-21 s at the first
   launch (D1 2026-12-11: 40 of 58 stalls over 4 s were while the module made its file). No locking
   here: the caller holds its lock. Host-tested (tests/host/test_logq.c). */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    char *buf;
    uint32_t cap, len;
    uint32_t lost;   /* lines that did not fit since the last take */
} LogQ;

static inline void logq_init(LogQ *q, char *buf, uint32_t cap)
{
    q->buf = buf;
    q->cap = cap;
    q->len = 0;
    q->lost = 0;
}

/* A whole line or nothing (counted as lost). */
static inline bool logq_push(LogQ *q, const char *line, uint32_t n)
{
    if (n > q->cap - q->len) {
        q->lost++;
        return false;
    }
    memcpy(q->buf + q->len, line, n);
    q->len += n;
    return true;
}

/* Everything queued into out (cap at least q->cap); *lost: lines dropped before it. Empties the queue. */
static inline uint32_t logq_take(LogQ *q, char *out, uint32_t *lost)
{
    const uint32_t n = q->len;
    memcpy(out, q->buf, n);
    *lost = q->lost;
    q->len = 0;
    q->lost = 0;
    return n;
}

/* More than half full: the log thread should write now, not at its next tick. */
static inline bool logq_urgent(const LogQ *q) { return q->len > q->cap / 2; }
