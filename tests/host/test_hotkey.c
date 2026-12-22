/* app/source/hotkey_core.c: the rules a hotkey follows (the same as 1.7, plus ZL / ZR on New 3DS). */
#include "hotkey_core.h"
#include "../../sysmod/source/ir_watch.h"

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

int main(void)
{
    char buf[64];
    IrWatch ir = {0};
    const uint64_t game = 0x0004000000198F00ull;
    CHECK(hk_mask("ZL+ZR") == (HK_ZL | HK_ZR));
    CHECK(!ir_sample(&ir, 10, 18) && ir_sample(&ir, 90, 19));
    CHECK(ir_filter(&ir, HK_ZR)==HK_ZR);
    CHECK(ir_sample(&ir, 439, 19) && !ir_sample(&ir, 440, 19));
    CHECK(!ir_check_due(&ir, 2089) && ir_check_due(&ir, 2090));
    CHECK(!ir_may_start(&ir, 42, game, false));
    CHECK(!ir_may_start(&ir, 42, game, true));
    CHECK(ir_may_start(&ir, 42, game, false));
    ir.full = 3;
    CHECK(!ir_may_start(&ir, 42, game, false));
    ir.full = 0;
    ++ir.attempts;
    CHECK(!ir_may_start(&ir, 42, game, false));
    CHECK(ir_sample(&ir, 4090, 20) && !ir_may_start(&ir, 42, game, false));
    CHECK(!ir_filter(&ir, HK_ZR) && !ir_filter(&ir, 0));
    CHECK(ir_filter(&ir, HK_ZR | HK_ZL)==(HK_ZR | HK_ZL));
    CHECK(!ir_sample(&ir, 4590, 20));
    CHECK(!ir_may_start(&ir, 43, game, false));
    CHECK(!ir_may_start(&ir, 43, 0x000400000B3DA300ull, false));
    CHECK(!ir_may_start(&ir, 43, 0x0004001000021000ull, false));
    CHECK(!ir_may_start(&ir, 0, 0, false) && ir_may_start(&ir, 0, 0, false));
    ir.attempts = 3;
    CHECK(!ir_may_start(&ir, 0, 0, false));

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
