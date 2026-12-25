/*
 * The recording hotkeys (issue #60): `hotkey` records the screens the Screens setting names,
 * `hotkey_top` / `hotkey_bottom` (not set by default) one screen alone, for that recording only.
 * Any of the three stops a recording. Pure, tests/host/test_hotkey.c.
 */
#ifndef SCREEN_KEYS_H
#define SCREEN_KEYS_H

#include <stdbool.h>
#include <stdint.h>

typedef enum { PICK_NONE, PICK_TOP, PICK_BOTTOM } ScreenPick;   /* PICK_NONE: the Screens setting */

/* one holds every button of the other: both would fire */
static inline bool keys_clash(uint32_t a, uint32_t b) { return a && b && ((a & b) == a || (a & b) == b); }

/* the recording hotkey held in `pad` (0: not set): true and its screens. Hotkeys that clash are not
   let in (LoadConfig); with two held at once, the first here counts. */
static inline bool rec_key_held(uint32_t pad, uint32_t main, uint32_t top, uint32_t bottom, ScreenPick *pick)
{
    *pick = PICK_NONE;
    if (main && (pad & main) == main)
        return true;
    if (top && (pad & top) == top)
        *pick = PICK_TOP;
    else if (bottom && (pad & bottom) == bottom)
        *pick = PICK_BOTTOM;
    return *pick != PICK_NONE;
}

/* the screens the setting names already: nothing to pick (Record From Replay then works as usual) */
static inline ScreenPick pick_needed(ScreenPick pick, bool top, bool bottom)
{
    return (pick == PICK_TOP && top && !bottom) || (pick == PICK_BOTTOM && bottom && !top) ? PICK_NONE : pick;
}

#endif
