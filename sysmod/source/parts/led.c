/* main.c, part: notification LED, MCU, battery.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ LED */

/*
 * The MCU's services take one session each, and a client that finds it taken gets an error: the
 * module used to keep mcu::HWC open all the time (and took it over when it was busy), and a HOME
 * Menu patch that shows the battery percent, which opens mcu::HWC for each reading, showed
 * "Error" while the recorder ran (issue #10). Now the LED goes through ptm:sysm SetInfoLEDPattern
 * (0x0801, 24 sessions shared by all ptm services), the way the system's news module sets it: ptm
 * hands the same 100 bytes to mcu::RTC, the MCU writes them to the same register (I2C 0x2D) as
 * mcu::HWC's command did. mcu::HWC is opened only for a moment: for the battery in the log, and for
 * the LED if ptm refused.
 */
static bool g_ledPtm;            /* ptm:sysm is open and took the LED */
static u32  g_mcuBusy;           /* mcu::HWC was taken by someone else when the module wanted it */

/* retry: wait up to 6 ms for a client that holds it now (never while recording: the main loop
   captures the screens) */
static Result McuOpen(Handle *h, bool retry)
{
    Result rc = srvGetServiceHandle(h, "mcu::HWC");   /* the blocking policy: a taken port fails at once */
    for (u32 i = 0; R_FAILED(rc) && retry && i < 3; i++)   /* the other one closes in a moment */
    {
        svcSleepThread(2 * 1000 * 1000);
        rc = srvGetServiceHandle(h, "mcu::HWC");
    }
    if (R_FAILED(rc))
        g_mcuBusy++;
    return rc;
}

/* One command on an open session: cmd holds the header and its normal words, gets the first 4 words back. */
static Result McuIpc(Handle h, u32 *cmd)
{
    u32 *ipc = getThreadCommandBuffer();
    memcpy(ipc, cmd, (1u + ((cmd[0] >> 6) & 0x3Fu)) * sizeof(u32));
    Result rc = svcSendSyncRequest(h);
    if (R_SUCCEEDED(rc))
        rc = (Result)ipc[1];
    memcpy(cmd, ipc, 4 * sizeof(u32));
    return rc;
}

static void InitLed(void)
{
    g_ledPtm = R_SUCCEEDED(ptmSysmInit());
}

/* When the module last wrote the LED (LedKeep). */
static u64 g_ledWrittenTick;

static bool g_powerOffNow;   /* ptm is powering the console off: a power-off is under way, ptm is not
                               asked for the speed back (CpuBoost) */
static bool g_shutdownSeen;  /* the system ends the recorder: it is powering off / rebooting */
static u32  g_ledPtmFails;   /* ptm:sysm refused this many LED writes running */

static void LedWrite(const InfoLedPattern *p)
{
    u32 cmd[26];
    if (g_powerOffNow)   /* ptm is busy powering off, and the power-off clears the LED itself */
        return;
    /* once the system ends the recorder, ptm may be the one taking the console down: the last LED
       writes go to the MCU directly, as before 1.5 (they are few: the saved signal, LED off) */
    if (g_ledPtm && !g_shutdownSeen)
    {
        u32 *ipc = getThreadCommandBuffer();
        ipc[0] = IPC_MakeHeader(0x801, 25, 0);   /* PTMSYSM:SetInfoLEDPattern */
        memcpy(&ipc[1], p, sizeof(*p));
        Result rc = svcSendSyncRequest(*ptmSysmGetSessionHandle());
        if (R_SUCCEEDED(rc))
            rc = (Result)ipc[1];
        if (R_SUCCEEDED(rc))
        {
            g_ledPtmFails = 0;
            return;
        }
        /* this write through the MCU; ptm again next time, unless it keeps refusing */
        if (++g_ledPtmFails >= 3)
        {
            Log("LED: ptm:sysm SetInfoLEDPattern failed 3 times (%08lX), mcu::HWC from now on", rc);
            g_ledPtm = false;
        }
    }
    Handle h;
    if (R_FAILED(McuOpen(&h, !g_recording)))
        return;
    cmd[0] = IPC_MakeHeader(0xA, 25, 0);   /* MCUHWC:SetInfoLedPattern */
    memcpy(&cmd[1], p, sizeof(*p));
    McuIpc(h, cmd);
    svcCloseHandle(h);
}

static void LedPattern(const u8 *r, const u8 *g, const u8 *b, u8 delay, u8 smoothing, u8 loopDelay)
{
    InfoLedPattern p;
    memset(&p, 0, sizeof(p));
    p.delay = delay;
    p.smoothing = smoothing;
    p.loopDelay = loopDelay;
    memcpy(p.redPattern, r, 32);
    memcpy(p.greenPattern, g, 32);
    memcpy(p.bluePattern, b, 32);
    LedWrite(&p);
    g_ledWrittenTick = svcGetSystemTick();
}


/* The battery, for the log: recordings and the replay buffer say what they started and ended
   with, and a line every ten minutes says it whatever the recorder does, so a play session with
   the buffer on can be put next to one with it off. Percent and voltage from the MCU (the
   voltage register counts 20 mV steps and moves sooner than the percent); the charger from ptm:u
   (a session on the charger says nothing about the drain). */
static bool g_ptmu;
typedef struct { u8 pct; u32 mv; bool charger; } Battery;

static Battery BatteryNow(void)
{
    Battery b = { 0, 0, false };
    u32 cmd[4];
    Handle h;
    if (R_SUCCEEDED(McuOpen(&h, !g_recording)))   /* one session for both, for a moment */
    {
        cmd[0] = IPC_MakeHeader(0x5, 0, 0);   /* MCUHWC:GetBatteryLevel */
        if (R_SUCCEEDED(McuIpc(h, cmd)))
            b.pct = (u8)cmd[2];
        cmd[0] = IPC_MakeHeader(0x4, 0, 0);   /* MCUHWC:GetBatteryVoltage */
        if (R_SUCCEEDED(McuIpc(h, cmd)))
            b.mv = (u8)cmd[2] * 20u;
        svcCloseHandle(h);
    }
    if (g_ptmu)
        PTMU_GetAdapterState(&b.charger);
    return b;
}
static Battery g_batStart;   /* when this recording (or the buffer) started */

/*
 * MCU pattern behaviour measured on O3DS (app LED test, 2026-11-03):
 *   - one-shot patterns (loop delay 0xFF) play far too fast to see, whatever
 *     the delay, so they are not used;
 *   - smoothing 0x20 with 1/16 s steps flattens a breathing pattern into a
 *     steady light; delay 8 + smoothing 0x40 gives the wanted slow breath.
 * So: breathing = looping pattern; every short signal = a steady looping
 * colour that the module itself switches after the step time (LedTick).
 */

static void LedSolid(u8 rr, u8 gg, u8 bb)
{
    u8 r[32], g[32], b[32];
    memset(r, rr, 32);
    memset(g, gg, 32);
    memset(b, bb, 32);
    LedPattern(r, g, b, 0x10, 0, 0);
}

static void LedOff(void) { LedSolid(0, 0, 0); }

typedef struct { u8 r, g, b; u16 ms; } LedStep;

static LedStep g_ledSeq[8];
static u32     g_ledSeqLen, g_ledSeqPos;
static u64     g_ledStepEnd;   /* osGetTime() ms */

static void LedStepStart(void)
{
    const LedStep *st = &g_ledSeq[g_ledSeqPos];
    LedSolid(st->r, st->g, st->b);
    g_ledStepEnd = osGetTime() + st->ms;
}

/* Plays a short sequence of steady colours, then turns the LED off. */
static void LedSequence(const LedStep *steps, u32 n)
{
    if (n > 8)
        n = 8;
    memcpy(g_ledSeq, steps, n * sizeof(*steps));
    g_ledSeqLen = n;
    g_ledSeqPos = 0;
    LedStepStart();
}

static bool g_ledReplay;   /* the replay buffer runs: what the LED goes back to after a signal */
static u64 g_ledPreviewEnd;   /* osGetTime() ms: a preview from the app (LED Studio) ends then */
static void LedReplay(void);
static void LedRecording(void);

/* Called from the main loop (every 2-50 ms). */
static void LedTick(void)
{
    if (g_ledPreviewEnd && osGetTime() >= g_ledPreviewEnd) {
        g_ledPreviewEnd = 0;
        if (g_ledReplay)
            LedReplay();
        else
            LedOff();
    }
    if (!g_ledSeqLen || osGetTime() < g_ledStepEnd)
        return;
    if (++g_ledSeqPos < g_ledSeqLen)
    {
        LedStepStart();
        return;
    }
    g_ledSeqLen = 0;
    if (g_ledReplay)
        LedReplay();
    else if (g_recording && !g_ledPreviewEnd)   /* a screenshot's signal during a recording (2.1): its light again */
        LedRecording();
    else
        LedOff();
}

/* When the lasting light is written again (LedKeep): after its whole pattern (16 s at the normal
   breath, ledcfg.h), so a new write starts where the old one would have begun again. */
static u64 g_ledKeepTicks = 16ull * SYSCLOCK_ARM11;

/* A lasting light (the recording, the replay buffer) as LED Studio set it (1.7: the red breath,
   the faint blue). */
static void LedLasting(const LedEvent *e)
{
    u8 r[32], g[32], b[32], delay, smoothing;
    ledcfg_lasting_pattern(e, r, g, b, &delay, &smoothing);
    LedPattern(r, g, b, delay, smoothing, 0);
    /* a breath again after its whole cycle; a steady light every 16 s, as 1.7 */
    g_ledKeepTicks = (u64)(smoothing ? ledcfg_cycle_ms(delay) : 16000u) * SYSCLOCK_ARM11 / 1000;
}

/* Recording: by default slow red breathing like a camera's REC light (LED test variant 7). */
static void LedRecording(void)
{
    g_ledSeqLen = 0;   /* cancels a running signal */
    g_ledReplay = false;
    g_ledPreviewEnd = 0;
    LedLasting(&g_cfg.ledEv[LED_EV_REC]);
}

/* Replay buffer running: by default a faint steady blue (the recording's red breath means a file is
   being made). */
static void LedReplay(void)
{
    g_ledReplay = true;
    if (g_ledSeqLen)
        return;   /* a signal is playing (clip saved): LedTick sets it after that */
    LedLasting(&g_cfg.ledEv[LED_EV_REPLAY]);
}

/* The notification LED is the system's too: a StreetPass / SpotPass notification puts its own
   colour there and later turns it off, and the recording's red was gone while the recording went
   on (issue #3; a news notification made on purpose, O3DS 2026-11-16: the recording ran on for 89 s).
   The MCU's LED register does not read back, so the module cannot see that: while it records, it
   writes its own light again every 16 s. The breathing pattern takes exactly that long (32 steps
   of 8/16 s), so the new one starts where the old one would have begun again. */
static void LedKeep(bool replay)
{
    if (g_ledSeqLen || svcGetSystemTick() - g_ledWrittenTick < g_ledKeepTicks)
        return;   /* a signal is playing, or not time yet */
    if (replay)
        LedReplay();
    else
        LedRecording();
}

/* A short signal (ready, saved, error) as LED Studio set it; nothing when it is switched off (the
   lasting light, if any, stays). */
static void LedPlay(const LedEvent *e)
{
    LedcfgStep st[6];
    const int n = ledcfg_signal(e, st);
    if (!n)
        return;
    LedStep steps[6];
    for (int i = 0; i < n; i++)
        steps[i] = (LedStep){ st[i].r, st[i].g, st[i].b, st[i].ms };
    LedSequence(steps, (u32)n);
}
static void LedSignal(int ev) { LedPlay(&g_cfg.ledEv[ev]); }
#define LED_SIGNAL(x) LedSignal(x)

/* The card is getting full while a recording runs: orange three times, as bright and as fast as the
   error light (nothing when that is off), then the recording's light again (LedTick). */
static void LedLowSpace(void)
{
    LedEvent e = g_cfg.ledEv[LED_EV_ERROR];
    e.pattern = LED_PAT_BLINK3;
    e.r = LEDCFG_LOW_R;
    e.g = LEDCFG_LOW_G;
    e.b = LEDCFG_LOW_B;
    LedPlay(&e);
}

/* LED Studio's Preview (the app, REC_CMD_LED_PREVIEW + event): the event on the real LED; a lasting
   light for 4 s, then back to what was lit. */
static void LedPreview(int ev)
{
    if (ledcfg_lasting(ev)) {
        g_ledSeqLen = 0;
        LedLasting(&g_cfg.ledEv[ev]);
        g_ledPreviewEnd = osGetTime() + 4000;
    } else
        LedSignal(ev);
}
