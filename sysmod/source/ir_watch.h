#pragma once
#include <stdbool.h>
#include <stdint.h>

/* ir:rst publishes an eight-entry ring. A tick changes at least once
   per wrap. A mapping can outlive the application driving the stream. */
typedef struct {
    uint64_t moved, checked, since;
    uint32_t tick, pid, attempts, full, notices;
    bool sampled, live, owned, pressed, waitRelease;
} IrWatch;

/* Each turn, before ir_sample: the application that runs (0: none). */
static inline void ir_app(IrWatch *w, uint64_t now, uint32_t pid)
{
    if (pid == w->pid && w->since) return;
    w->pid = pid;
    w->since = now;
    w->attempts = w->full = 0;
    w->owned = false;
}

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
        if (w->pid) w->owned = true;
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

/* Between applications the stream is started freely, up to three times: a game then finds it running.
   In a game it is the last resort, one request per process:
   - only if the entries never moved in that game. Moving and then still means that the game itself
     stopped them (its own C-stick use ended, or it took the infrared port): left alone;
   - not in its first 15 s, while it sets up its own input;
   - not in a title where such a request was followed by a crash or a power-off (blocked). */
#define IR_GAME_WAIT_MS 15000u
static inline bool ir_may_start(const IrWatch *w, uint64_t now, uint64_t title, bool quiet, bool blocked)
{
    if (quiet || w->live || w->full >= 3) return false;
    if (!w->pid) return w->attempts < 3 && now - w->since >= 2000;
    return !w->attempts && !w->owned && !blocked && now - w->since >= IR_GAME_WAIT_MS &&
           title >> 32 == 0x00040000u && title != 0x000400000B3DA300ull;
}

/* A button held across a stream interruption must not toggle twice. */
static inline uint32_t ir_filter(IrWatch *w, uint32_t keys)
{
    w->pressed = keys != 0;
    if (!keys) w->waitRelease = false;
    return w->waitRelease ? 0 : keys;
}
