#pragma once
#include <stdbool.h>
#include <stdint.h>

/* ir:rst publishes an eight-entry ring. A tick changes at least once
   per wrap. A mapping can outlive the application driving the stream. */
typedef struct {
    uint64_t moved, checked, since;
    uint32_t tick, pid, attempts, full, notices;
    bool sampled, live, owned, stopped, pressed, waitRelease;
} IrWatch;

#define IR_GAME_WAIT_MS 15000u

/* Each turn, before ir_sample: the application that runs (0: none). */
static inline void ir_app(IrWatch *w, uint64_t now, uint32_t pid)
{
    if (pid == w->pid && w->since) return;
    w->pid = pid;
    w->since = now;
    w->attempts = w->full = 0;
    w->owned = false;
    w->stopped = !w->live;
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
        /* Not what HOME Menu or the app left running: a game's start stops that within seconds, and
           it counted as the game's own, so no request was ever made (Animal Crossing, New 3DS XL
           2026-12-22). The game's own: started again after a stop, or still running past its start. */
        if (w->pid && (w->stopped || now - w->since >= IR_GAME_WAIT_MS)) w->owned = true;
    }
    if (now - w->moved >= 350) {
        if (w->pressed) w->waitRelease = true;
        w->live = false;
        w->stopped = true;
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
   - only if the game never ran the entries itself (owned). Its own and then still means that the game
     stopped them (its C-stick use ended, or it took the infrared port): left alone;
   - not in its first 15 s, while it sets up its own input;
   - not in a title where such a request was followed by a crash or a power-off (blocked). */
static inline bool ir_may_start(const IrWatch *w, uint64_t now, uint64_t title, bool quiet, bool blocked)
{
    if (quiet || w->live || w->full >= 3) return false;
    if (!w->pid) return w->attempts < 3 && now - w->since >= 2000;
    return !w->attempts && !w->owned && !blocked && now - w->since >= IR_GAME_WAIT_MS &&
           title >> 32 == 0x00040000u && title != 0x000400000B3DA300ull;
}

/* Titles a request was no use in, until the recorder starts again. Pokemon Sun (New 3DS, field log
   2026-12-23): Initialize answers OK, the entries stay still, and every soft reset is a new process,
   so it was asked 25 times in one evening. One verdict ends it; without one (the game ends first)
   three requests do. */
#define IR_ASK_MAX 3u
#define IR_ASK_TITLES 8u
typedef struct {
    struct { uint64_t title; uint32_t asked; } t[IR_ASK_TITLES];
    uint32_t next;
} IrAsked;

static inline bool ir_no_use(const IrAsked *a, uint64_t title)
{
    for (uint32_t i = 0; i < IR_ASK_TITLES; i++)
        if (title && a->t[i].title == title)
            return a->t[i].asked >= IR_ASK_MAX;
    return false;
}

/* `n`: 1 a request, IR_ASK_MAX the verdict that it did nothing, 0 it helped (counted anew). */
static inline void ir_asked(IrAsked *a, uint64_t title, uint32_t n)
{
    uint32_t i = 0;
    if (!title)
        return;
    while (i < IR_ASK_TITLES && a->t[i].title != title)
        i++;
    if (i == IR_ASK_TITLES) {
        i = a->next++ % IR_ASK_TITLES;
        a->t[i].title = title;
        a->t[i].asked = 0;
    }
    a->t[i].asked = n ? a->t[i].asked + n : 0;
}

/* A button held across a stream interruption must not toggle twice. */
static inline uint32_t ir_filter(IrWatch *w, uint32_t keys)
{
    w->pressed = keys != 0;
    if (!keys) w->waitRelease = false;
    return w->waitRelease ? 0 : keys;
}
