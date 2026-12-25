/* app/source/hotkey_core.c: the rules a hotkey follows (the same as 1.7, plus ZL / ZR on New 3DS). */
#include "hotkey_core.h"
#include "../../sysmod/source/ir_watch.h"
#include "../../sysmod/source/screen_keys.h"

#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                        \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)

/* requests that do nothing in a title: not repeated for ever */
static void test_asked(void)
{
    const uint64_t sun = 0x0004000000164800ull, moon = 0x00040000001B5100ull;
    IrAsked a = {0};
    CHECK(!ir_no_use(&a, sun) && !ir_no_use(&a, 0));
    ir_asked(&a, sun, 1), ir_asked(&a, sun, 1);
    CHECK(!ir_no_use(&a, sun));
    ir_asked(&a, sun, 1);
    CHECK(ir_no_use(&a, sun) && !ir_no_use(&a, moon));
    ir_asked(&a, moon, IR_ASK_MAX);          /* the verdict: at once */
    CHECK(ir_no_use(&a, moon));
    ir_asked(&a, moon, 0);                   /* it helped after all */
    CHECK(!ir_no_use(&a, moon) && ir_no_use(&a, sun));
    ir_asked(&a, 0, 9);
    CHECK(!ir_no_use(&a, 0));
    for (uint64_t t = 1; t <= IR_ASK_TITLES; t++) ir_asked(&a, t, IR_ASK_MAX);   /* the oldest make room */
    CHECK(!ir_no_use(&a, sun) && ir_no_use(&a, 1) && ir_no_use(&a, IR_ASK_TITLES));
}

/* the module's three recording hotkeys (issue #60) */
static void test_screens(void)
{
    const uint32_t main_ = HK_R | HK_SELECT, top = HK_L | HK_UP, bottom = HK_L | HK_DOWN | HK_R;
    ScreenPick p;
    CHECK(!rec_key_held(0, main_, 0, 0, &p) && p == PICK_NONE);          /* not set: never held */
    CHECK(!rec_key_held(HK_R, main_, top, bottom, &p));
    CHECK(rec_key_held(main_ | HK_A, main_, top, bottom, &p) && p == PICK_NONE);
    CHECK(rec_key_held(top, main_, top, bottom, &p) && p == PICK_TOP);
    CHECK(rec_key_held(bottom, main_, top, bottom, &p) && p == PICK_BOTTOM);
    CHECK(rec_key_held(~0u, main_, top, bottom, &p) && p == PICK_NONE);  /* all at once: the first */
    CHECK(!rec_key_held(top, main_, 0, bottom, &p));
    CHECK(pick_needed(PICK_TOP, true, true) == PICK_TOP && pick_needed(PICK_TOP, false, true) == PICK_TOP);
    CHECK(pick_needed(PICK_TOP, true, false) == PICK_NONE && pick_needed(PICK_BOTTOM, false, true) == PICK_NONE);
    CHECK(pick_needed(PICK_BOTTOM, true, false) == PICK_BOTTOM && pick_needed(PICK_NONE, true, true) == PICK_NONE);
    /* the module's rule and the app's are one */
    const uint32_t k[5] = {main_, top, bottom, HK_SELECT | HK_R | HK_X, 0};
    for (int i = 0; i < 5; i++)
        for (int j = 0; j < 5; j++)
            CHECK(keys_clash(k[i], k[j]) == hk_overlap(k[i], k[j]));
}

int main(void)
{
    test_asked();
    test_screens();
    char buf[64];
    IrWatch ir = {0};
    const uint64_t game = 0x0004000000198F00ull;
    CHECK(hk_mask("ZL+ZR") == (HK_ZL | HK_ZR));
    /* no application: started after 2 s of no entries, three times at most */
    ir_app(&ir, 10, 0);
    CHECK(!ir_sample(&ir, 10, 18));
    CHECK(!ir_may_start(&ir, 2009, 0, false, false) && ir_may_start(&ir, 2010, 0, false, false));
    CHECK(!ir_may_start(&ir, 2010, 0, true, false));
    ir.attempts = 3;
    CHECK(!ir_may_start(&ir, 9000, 0, false, false));
    /* a game that finds the entries still: one request, after 15 s */
    ir_app(&ir, 10000, 42);
    CHECK(!ir.attempts && !ir_sample(&ir, 10000, 18));
    CHECK(!ir_may_start(&ir, 24999, game, false, false) && ir_may_start(&ir, 25000, game, false, false));
    CHECK(!ir_may_start(&ir, 25000, game, true, false));
    CHECK(!ir_may_start(&ir, 25000, game, false, true));   /* went wrong in this title before */
    CHECK(!ir_may_start(&ir, 25000, 0x000400000B3DA300ull, false, false));
    CHECK(!ir_may_start(&ir, 25000, 0x0004001000021000ull, false, false));
    ir.full = 3;
    CHECK(!ir_may_start(&ir, 25000, game, false, false));
    ir.full = 0;
    ++ir.attempts;
    CHECK(!ir_may_start(&ir, 90000, game, false, false));
    /* started by the game (still before), then still: the game stopped them, never touched */
    CHECK(!ir_sample(&ir, 99000, 18));
    ir_app(&ir, 100000, 43);
    CHECK(ir_sample(&ir, 100090, 19) && ir_filter(&ir, HK_ZR) == HK_ZR);
    CHECK(ir_sample(&ir, 100439, 19) && !ir_sample(&ir, 100440, 19));
    CHECK(!ir_check_due(&ir, 102089) && ir_check_due(&ir, 102090));
    ir_app(&ir, 130000, 43);
    CHECK(!ir_may_start(&ir, 130000, game, false, false));
    /* held across the interruption: no second press */
    CHECK(ir_sample(&ir, 130010, 20));
    CHECK(!ir_filter(&ir, HK_ZR) && !ir_filter(&ir, 0));
    CHECK(ir_filter(&ir, HK_ZR | HK_ZL) == (HK_ZR | HK_ZL));
    /* the next game starts afresh */
    ir_app(&ir, 140000, 44);
    CHECK(!ir_sample(&ir, 140400, 20) && ir_may_start(&ir, 155000, game, false, false));
    /* left running by HOME Menu, stopped by the game's start: not the game's own, one request */
    ir_app(&ir, 200000, 0);
    CHECK(ir_sample(&ir, 200100, 21));
    ir_app(&ir, 200200, 45);
    CHECK(ir_sample(&ir, 200210, 22) && ir_sample(&ir, 202000, 23) && !ir.owned);
    CHECK(!ir_sample(&ir, 202400, 23));
    CHECK(!ir_may_start(&ir, 215199, game, false, false) && ir_may_start(&ir, 215200, game, false, false));
    /* ... but started again by the game after that: its own */
    CHECK(ir_sample(&ir, 216000, 24) && ir.owned && !ir_sample(&ir, 216400, 24));
    CHECK(!ir_may_start(&ir, 240000, game, false, false));
    /* running on past the game's start: taken for its own */
    ir_app(&ir, 300000, 0);
    CHECK(ir_sample(&ir, 300100, 25));
    ir_app(&ir, 300200, 46);
    CHECK(ir_sample(&ir, 300300, 26) && !ir.owned);
    CHECK(ir_sample(&ir, 315200, 27) && ir.owned && !ir_sample(&ir, 315600, 27));
    CHECK(!ir_may_start(&ir, 340000, game, false, false));

    /* config.ini form and back, as 1.7 wrote it */
    CHECK(hk_mask("R+SELECT") == (HK_R | HK_SELECT));
    CHECK(hk_mask("select+r") == (HK_R | HK_SELECT));
    CHECK(hk_mask("L+DOWN+SELECT") == (HK_L | HK_DOWN | HK_SELECT));
    CHECK(hk_mask("R+BOGUS") == HK_R);
    CHECK(hk_mask("") == 0 && hk_mask(NULL) == 0);
    CHECK(hk_mask("R + SELECT") == (HK_R | HK_SELECT));   /* hand-written, as the module reads it */
    hk_text(HK_SELECT | HK_R, buf, sizeof(buf));
    CHECK(strcmp(buf, "R+SELECT") == 0);
    hk_label(HK_SELECT | HK_X, buf, sizeof(buf));
    CHECK(strcmp(buf, "X + SELECT") == 0);
    hk_text(HK_ZL | HK_A, buf, sizeof(buf));
    CHECK(strcmp(buf, "ZL+A") == 0 && hk_mask(buf) == (HK_ZL | HK_A));

    /* the rules */
    CHECK(hk_check(hk_mask(HK_DEFAULT), 0) == HK_OK);
    CHECK(hk_check(hk_mask(HK_REPLAY_DEFAULT), hk_mask(HK_DEFAULT)) == HK_OK);
    CHECK(hk_check(HK_L | HK_R, 0) == HK_ERR_LR);
    CHECK(hk_check(HK_L | HK_R | HK_A, 0) == HK_ERR_LR);
    CHECK(hk_check(HK_L | HK_DOWN | HK_SELECT, 0) == HK_ERR_ROSALINA);
    CHECK(hk_check(HK_L | HK_SELECT, 0) == HK_ERR_ROSALINA);
    CHECK(hk_check(HK_DOWN | HK_SELECT, 0) == HK_ERR_ROSALINA);
    CHECK(hk_check(HK_A | HK_B, 0) == HK_ERR_FACE);
    CHECK(hk_check(HK_A | HK_B | HK_X, 0) == HK_ERR_FACE);
    CHECK(hk_check(HK_L | HK_Y, 0) == HK_OK);
    CHECK(hk_check(HK_R, 0) == HK_ERR_COUNT);                         /* one button: too easy */
    CHECK(hk_check(HK_L | HK_UP | HK_A | HK_SELECT, 0) == HK_ERR_COUNT); /* four */
    CHECK(hk_check(HK_X | HK_SELECT, HK_X | HK_SELECT | HK_R) == HK_ERR_OTHER);
    CHECK(hk_check(HK_R | HK_SELECT, HK_R | HK_SELECT) == HK_ERR_OTHER);
    CHECK(hk_check(HK_X | HK_SELECT, HK_R | HK_SELECT) == HK_OK);    /* sharing SELECT is fine */

    /* ZL / ZR: one button is enough with them */
    CHECK(hk_check(HK_ZL, 0) == HK_OK);
    CHECK(hk_check(HK_ZR, HK_ZL) == HK_OK);
    CHECK(hk_check(HK_ZL, HK_ZL | HK_A) == HK_ERR_OTHER);
    CHECK(hk_check(HK_ZL | HK_ZR | HK_A | HK_B, 0) == HK_ERR_COUNT);
    CHECK((hk_allowed(false) & HK_ZLZR) == 0 && (hk_allowed(true) & HK_ZLZR) == HK_ZLZR);
    CHECK((hk_allowed(true) & HK_START) == 0);

    /* the replay default steps aside from the recording hotkey */
    CHECK(hk_replay_default(hk_mask("R+SELECT"), 0) == hk_mask("X+SELECT"));
    CHECK(hk_replay_default(hk_mask("X+SELECT"), 0) == hk_mask("Y+SELECT"));
    CHECK(hk_replay_default(hk_mask("SELECT+X+Y"), 0) == hk_mask("L+X"));
    /* ... and from the screenshot one */
    CHECK(hk_replay_default(hk_mask("X+SELECT"), hk_mask("Y+SELECT")) == hk_mask("L+X"));
    CHECK(hk_shot_default(hk_mask(HK_DEFAULT), hk_mask(HK_REPLAY_DEFAULT)) == hk_mask("Y+SELECT"));
    CHECK(hk_shot_default(hk_mask("Y+SELECT"), hk_mask(HK_REPLAY_DEFAULT)) == hk_mask("UP+SELECT"));

    /* the three defaults go together; each checked against both others */
    const uint32_t three[3] = {hk_mask(HK_DEFAULT), hk_mask(HK_REPLAY_DEFAULT), hk_mask(HK_SHOT_DEFAULT)};
    CHECK(hk_check_all(three[2], three, 2) == HK_OK);
    CHECK(hk_check_all(three[0], three + 1, 2) == HK_OK);
    CHECK(hk_check_all(HK_Y | HK_SELECT | HK_R, three, 2) == HK_ERR_OTHER); /* holds the recording one */
    CHECK(hk_check_all(HK_L | HK_R, three, 2) == HK_ERR_LR);
    const uint32_t unset[2] = {0, 0};
    CHECK(hk_check_all(HK_Y | HK_SELECT, unset, 2) == HK_OK);

    if (fails) {
        printf("test_hotkey: %d failed\n", fails);
        return 1;
    }
    printf("test_hotkey: ok\n");
    return 0;
}
