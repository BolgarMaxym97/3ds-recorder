#pragma once
#include <stdbool.h>
#include <stdint.h>

/* ir:rst publishes an eight-entry ring. A tick changes at least once
   per wrap. A mapping can outlive the application driving the stream. */
typedef struct {
    uint64_t moved, checked;
    uint32_t tick, pid, attempts, full, notices;
    bool sampled, live, pressed, waitRelease;
} IrWatch;

static inline bool ir_sample(IrWatch *w, uint64_t now, uint32_t tick)
{
    if (!w->sampled || now < w->moved) {
        w->sampled = true;
        w->live = false;
        w->moved = w->checked = now;
        w->tick = tick;
    } else if (tick != w->tick) {
        w->tick = tick;
        w->moved = w->checked = now;
        w->live = true;
    }
    if (now - w->moved >= 350) {
        if (w->pressed) w->waitRelease = true;
        w->live = false;
    }
    return w->live;
}

static inline bool ir_check_due(IrWatch *w, uint64_t now)
{
    if (now - w->checked < 2000) return false;
    w->checked = now;
    return true;
}

/* No initialization during a launch. Two stale checks for the same
   application, then one request per process. Never keep a session. */
static inline bool ir_may_start(IrWatch *w, uint32_t pid, uint64_t title, bool quiet)
{
    if (pid != w->pid) {
        w->pid = pid;
        w->attempts = w->full = 0;
        return false;
    }
    if (quiet || w->live || w->full >= 3) return false;
    if (!pid) return w->attempts < 3;
    return !w->attempts && title >> 32 == 0x00040000u &&
           title != 0x000400000B3DA300ull;
}

/* A button held across a stream interruption must not toggle twice. */
static inline uint32_t ir_filter(IrWatch *w, uint32_t keys)
{
    w->pressed = keys != 0;
    if (!keys) w->waitRelease = false;
    return w->waitRelease ? 0 : keys;
}
