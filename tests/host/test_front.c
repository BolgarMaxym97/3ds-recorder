/* A program that has just started is left alone (sysmod/source/front.h): when the replay buffer
   may start and the processor's speed may be changed or put back. */
#include "front.h"

#include <stdio.h>

static int g_fail;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            g_fail = 1;                                                  \
        }                                                                \
    } while (0)

#define Q 15u   /* the quiet time, in the tests' unit */

int main(void)
{
    /* a program that was there when the module first looked: age unknown, nothing held back */
    {
        FrontApp f = { 0 };
        CHECK(!front_quiet(&f, 0, Q));
        CHECK(!front_note(&f, 44, 100));
        CHECK(!front_quiet(&f, 100, Q));
        CHECK(!front_note(&f, 44, 102));
        CHECK(!front_quiet(&f, 102, Q));
    }
    /* HOME alone first, then a game starts: quiet for Q, then not */
    {
        FrontApp f = { 0 };
        CHECK(!front_note(&f, 0, 100));
        CHECK(!front_quiet(&f, 100, Q));
        CHECK(front_note(&f, 45, 110));
        CHECK(front_quiet(&f, 110, Q));
        CHECK(front_quiet(&f, 124, Q));
        CHECK(!front_quiet(&f, 125, Q));
        CHECK(!front_quiet(&f, 100000, Q));
    }
    /* the first program was old; it closes and the next one starts: that one is new */
    {
        FrontApp f = { 0 };
        front_note(&f, 44, 100);
        CHECK(!front_note(&f, 0, 200));
        CHECK(!front_quiet(&f, 200, Q));
        CHECK(front_note(&f, 46, 210));
        CHECK(front_quiet(&f, 211, Q));
        CHECK(!front_quiet(&f, 226, Q));
    }
    /* the process list fails for a moment (pid 0), the same program is back: not a new start */
    {
        FrontApp f = { 0 };
        front_note(&f, 0, 0);
        front_note(&f, 45, 10);
        CHECK(!front_note(&f, 0, 500));
        CHECK(!front_note(&f, 45, 502));
        CHECK(!front_quiet(&f, 502, Q));
    }
    /* one program straight after another, never "none" in between */
    {
        FrontApp f = { 0 };
        front_note(&f, 44, 0);
        CHECK(front_note(&f, 45, 300));
        CHECK(front_quiet(&f, 305, Q));
    }
    /* pm's 0x10C alone (the module does not look at pids when idle with Replay off) */
    {
        FrontApp f = { 0 };
        CHECK(!front_quiet(&f, 1000, Q));
        front_started(&f, 1000);
        CHECK(front_quiet(&f, 1000, Q));
        CHECK(front_quiet(&f, 1014, Q));
        CHECK(!front_quiet(&f, 1015, Q));
        /* and with the pid seen a little later: the later of the two counts */
        front_note(&f, 0, 1001);
        front_note(&f, 47, 1003);
        CHECK(front_quiet(&f, 1016, Q));
        CHECK(!front_quiet(&f, 1018, Q));
    }
    /* the processor's speed goes back only for the same program, and only from the recorder's state */
    CHECK(cpu_restore_ok(44, 44, 3));
    CHECK(cpu_restore_ok(0, 0, 3));     /* boosted in HOME alone, still HOME alone */
    CHECK(!cpu_restore_ok(44, 45, 3));  /* another program now */
    CHECK(!cpu_restore_ok(44, 0, 3));   /* the program closed */
    CHECK(!cpu_restore_ok(0, 44, 3));   /* a program started since */
    CHECK(!cpu_restore_ok(44, 44, 0));  /* NS changed the speed itself */
    CHECK(!cpu_restore_ok(44, 44, 1));
    CHECK(!cpu_restore_ok(44, 44, 2));

    /* FCRAM frames held while a program starts (launch_hold); VRAM ones never */
    CHECK(front_hold_fcram(true, true, false));
    CHECK(!front_hold_fcram(true, true, true));    /* HOME Menu's VRAM frames go on */
    CHECK(!front_hold_fcram(true, false, false));  /* loaded: frames again */
    CHECK(!front_hold_fcram(false, true, false));  /* off (the default) */
    /* a game started from HOME during a recording: held for exactly the quiet time */
    {
        FrontApp f = { 0 };
        front_note(&f, 0, 100);
        front_note(&f, 47, 107);
        CHECK(front_hold_fcram(true, front_quiet(&f, 108, Q), false));
        CHECK(front_hold_fcram(true, front_quiet(&f, 121, Q), false));
        CHECK(!front_hold_fcram(true, front_quiet(&f, 122, Q), false));
    }

    /* both screens at one FCRAM address: unsettled; VRAM or different addresses: fine */
    CHECK(screens_unsettled(0x203A0C80u, false, 0x203A0C80u, false));
    CHECK(!screens_unsettled(0x20339730u, false, 0x203A0C80u, false));
    CHECK(!screens_unsettled(0x18273000u, true, 0x18273000u, true));
    CHECK(!screens_unsettled(0x20339730u, false, 0x1802CA50u, true));

    /* 804 MHz + L2 only with a program in front that has loaded: never in HOME Menu */
    CHECK(!cpu_boost_now(0, false));
    CHECK(!cpu_boost_now(47, true));
    CHECK(cpu_boost_now(47, false));

    /* the APPLICATION region's end: the region on a New 3DS, the limit on an Old 3DS */
    CHECK(app_region_end(6, 0x04000000u) == 0x27C00000u);   /* CTGP-7: 64 MB limit, frames at 26D26E00 */
    CHECK(app_region_end(6, 0x07C00000u) == 0x27C00000u);
    CHECK(app_region_end(7, 0x05000000u) == 0x2B200000u);
    CHECK(app_region_end(0, 0x04000000u) == 0x24000000u);   /* Old 3DS 64 MB */
    CHECK(app_region_end(3, 0x05000000u) == 0x25000000u);   /* Old 3DS 80 MB */
    /* pm's limit left under the New 3DS mode's size */
    CHECK(app_limit_stuck(6, 0x04000000u));
    CHECK(app_limit_stuck(6, 0x05000000u));
    CHECK(!app_limit_stuck(6, 0x07C00000u));
    CHECK(!app_limit_stuck(0, 0x04000000u));
    CHECK(!app_limit_stuck(2, 0x06000000u));
    /* what AppMemFix puts back: the mode's own size */
    CHECK(app_region_end(6, 0) - 0x20000000u == 0x07C00000u);
    CHECK(app_region_end(7, 0) - 0x20000000u == 0x0B200000u);
    CHECK(!app_limit_stuck(6, app_region_end(6, 0) - 0x20000000u));

    /* a picture is taken: new swap, still VRAM refresh, late; a pending swap once it has stayed */
    CHECK(capture_trigger(true, false, false, false, 0, 100000u));
    CHECK(capture_trigger(false, true, false, false, 0, 100000u));
    CHECK(capture_trigger(false, false, true, true, 0, 100000u));
    CHECK(!capture_trigger(false, false, false, false, 500000u, 100000u));   /* nothing pending */
    CHECK(!capture_trigger(false, false, false, true, 99999u, 100000u));     /* pending, not yet still */
    CHECK(capture_trigger(false, false, false, true, 100000u, 100000u));     /* the game stopped drawing */

    /* a CTRPluginFramework menu: RGB565, 480-byte rows, the top screen in 2D, whole screens */
    CHECK(ctrpf_display_layout(0, 0x42, 480, 400 * 480));
    CHECK(ctrpf_display_layout(1, 0x02, 480, 320 * 480));
    CHECK(!ctrpf_display_layout(0, 0x02, 480, 400 * 480));   /* top not in the 2D mode */
    CHECK(!ctrpf_display_layout(0, 0x41, 720, 400 * 720));   /* BGR8: a game's own */
    CHECK(!ctrpf_display_layout(0, 0x42, 480, 400 * 480 - 1));
    CHECK(!ctrpf_display_layout(2, 0x02, 480, 320 * 480));
    CHECK(ctrpf_display_buffer(0, 0) == 0x06000000u && ctrpf_display_buffer(0, 1) == 0x0602EE00u);
    CHECK(ctrpf_display_buffer(1, 0) == 0x0605DC00u && ctrpf_display_buffer(1, 1) == 0x06083400u);

    /* which CTRPF buffer the screen shows, from its addresses alone (no GET_PA_FROM_VA) */
    {
        CtrpfPick p = { { 0, 0 } };
        CHECK(ctrpf_pick(&p, 0, 0x256FD000u) == 0);   /* first: buffer 0 */
        CHECK(ctrpf_pick(&p, 0, 0x2572BE00u) == 1);   /* one top buffer above */
        CHECK(ctrpf_pick(&p, 0, 0x256FD000u) == 0);
        CHECK(ctrpf_pick(&p, 1, 0x2575AC00u) == 0);   /* the bottom screen apart */
        CHECK(ctrpf_pick(&p, 1, 0x25780400u) == 1);   /* 320 * 480 above */
        CHECK(ctrpf_pick(&p, 0, 0x2572BE00u) == 1);
        CtrpfPick q = { { 0, 0 } };
        CHECK(ctrpf_pick(&q, 0, 0x2572BE00u) == 0);   /* first seen was buffer 1: a wrong guess... */
        CHECK(ctrpf_pick(&q, 0, 0x256FD000u) == 0);   /* ...set right by the lower one */
        CHECK(ctrpf_pick(&q, 0, 0x2572BE00u) == 1);
        CHECK(ctrpf_pick(&q, 0, 0x25000000u) == 0);   /* somewhere else: from there again */
        CHECK(ctrpf_pick(&q, 0, 0x2502EE00u) == 1);
    }

    /* a refused buffer is left alone a moment, the others not */
    {
        PaBackoff b = { { 0 }, { 0 } };
        CHECK(!pa_backoff_active(&b, 0x20205490u, 0));
        pa_backoff_set(&b, 0x20205490u, 500);
        CHECK(pa_backoff_active(&b, 0x20205490u, 499));
        CHECK(!pa_backoff_active(&b, 0x20205490u, 500));
        CHECK(!pa_backoff_active(&b, 0x2024B9A0u, 100));   /* the game's other buffer goes on */
        pa_backoff_set(&b, 0x20205490u, 900);              /* refused again: the same entry, later */
        CHECK(pa_backoff_active(&b, 0x20205490u, 800));
        for (uint32_t i = 1; i <= 4; i++)
            pa_backoff_set(&b, 0x21000000u + i, 1000 + i);  /* more buffers than entries: the first to end goes */
        CHECK(pa_backoff_active(&b, 0x21000004u, 1000));
        CHECK(!pa_backoff_active(&b, 0x20205490u, 800));
    }

    /* swaps on the refresh grid: polls up to 2 ms late give times exactly a refresh apart */
    {
        VbGrid g = { 0 };
        const uint64_t v0 = 1000000u + 5000u;   /* a refresh */
        uint64_t prev = 0;
        int even = 1;
        for (uint32_t k = 0; k < 200; k++) {
            const uint64_t v = v0 + (uint64_t)k * 2u * VB_US;                 /* every second refresh (a 30 fps game) */
            const uint64_t seen = v + 100u + (k * 7919u) % 1900u;             /* polled 0.1-2 ms after */
            const uint64_t t = vb_swap_time(&g, seen, true);
            CHECK(t <= seen && seen - t < 2000u);
            if (k >= 1) {   /* on the grid from the first swap (the first one's offset, 100 us) */
                CHECK(t >= v && t - v <= 100u + VB_SLACK);
                even &= t - prev == 2u * VB_US;
            }
            prev = t;
        }
        CHECK(even);
        /* a swap seen late (after a sleep): the refresh before it, not ahead of it */
        const uint64_t late = v0 + 400u * VB_US + 9000u;
        const uint64_t t = vb_swap_time(&g, late, false);
        CHECK(t <= late && late - t < VB_US && (t - v0) % VB_US <= 100u + VB_SLACK);
        /* a refresh a little longer than VB_US (the real clock): the grid follows, steps stay even */
        {
            VbGrid d = { 0 };
            uint64_t p = 0;
            int ok = 1;
            for (uint32_t k = 0; k < 4000; k++) {   /* 2 minutes at 30 fps */
                const uint64_t v = 2000000u + (uint64_t)k * 2u * 16714u;
                const uint64_t tt = vb_swap_time(&d, v + 100u + (k * 7919u) % 1900u, true);
                ok &= tt + 600u >= v && tt <= v + 600u;   /* within 0.6 ms of the refresh */
                if (k)
                    ok &= tt - p + 200u >= 2u * 16714u && tt - p <= 2u * 16714u + 200u;
                p = tt;
            }
            CHECK(ok);
        }
        /* not learned yet and not precise: the time as seen */
        VbGrid z = { 0 };
        CHECK(vb_swap_time(&z, 12345u, false) == 12345u && !z.set);
        /* seen before the grid's refresh: the grid moves earlier, the time never goes past `us` */
        VbGrid e = { 0 };
        vb_swap_time(&e, 50000u + 1500u, true);
        const uint64_t t2 = vb_swap_time(&e, 50000u + VB_US + 200u, true);
        CHECK(t2 == 50000u + VB_US + 200u);
    }

    /* the second screen gives way to a busy main one, down to a frame a gap (10 fps) */
    {
        CHECK(second_gap_us(false) == 100000u && second_gap_us(true) == 100000u);
        CHECK(second_yields(true, true, 2, 50000, second_gap_us(false)));     /* busy, a frame 50 ms ago: waits */
        CHECK(!second_yields(true, true, 2, 100000, second_gap_us(false)));   /* its gap is over: taken (10 fps kept) */
        CHECK(!second_yields(true, true, 1, 0, second_gap_us(false)));        /* main screen not behind */
        CHECK(!second_yields(false, true, 5, 0, second_gap_us(false)));       /* the main screen never waits */
        CHECK(!second_yields(true, false, 5, 0, second_gap_us(false)));       /* one screen recorded */
    }

    if (!g_fail)
        printf("test_front: ok\n");
    return g_fail;
}
