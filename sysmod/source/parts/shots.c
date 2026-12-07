/* main.c, part: file names, screenshots.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ start / stop */

static void FormatName(char *out, u32 size, u64 msSince1900)
{
    u32 y, m, d, sod;
    CivilTime(msSince1900, &y, &m, &d, &sod);
    snprintf(out, size, "%04lu%02lu%02lu_%02lu%02lu%02lu.r3d", y, m, d, sod / 3600, sod / 60 % 60, sod % 60);
}

/* ------------------------------------------------------------------ screenshots (2.1) */

/* The screenshot hotkey: the screens as one BMP in /3ds/recorder/screenshots (codec/include/bmp.h).
   Nothing may slow a game down for it:
   - idle, nothing allocated until the hotkey; then one DMA a screen, as a recording takes its
     frames (StartFrameDma), into SYSTEM memory given back once the file is written;
   - recording (or the replay buffer): the converter keeps the next frame it has encoded of each screen
     (its slot held, state 3) instead of freeing it; the main thread copies it into memory of its own
     (BigAlloc, given back when written: ShotRelease) and frees the slot at once, so the recording
     does not lose a slot for the whole write (it keeps holding it only when there is no room for a
     copy); a still screen gives no frame: one DMA then, into such memory too;
   - no DMA while a screen is being set up (its mode just changed, both screens at one address, a
     program starting): what made the kernel panic in a recording's capture (MODE_SETTLE_US);
   - the file is written by a thread of the lowest priority on the system core, in 8 KB pieces at
     8 KB offsets (Process9 takes unaligned writes slowly: the MP4 lesson, 2.0). */

#define SHOT_DIR_FS REC_PATH_SHOTS
#define SHOT_WAIT_US 500000u   /* the frames a recording owes it: a still screen may give none */
#define SHOT_IO 8192u

static struct {
    BmpScreen scr[2];
    Slot *slot[2];             /* a recording's slots held for it */
    u8 *own[2];                /* idle: its own buffers (BigAlloc), given back when written */
    u64 ms1900;                /* when the hotkey was pressed */
} g_shot;
static Thread g_shotThread;
static volatile bool g_shotWritten, g_shotAbort;
static bool g_shotOk;
/* recording: the screens (bit 0 top) whose next encoded frame the converter keeps (g_shotWant, a
   bit cleared when one claims it) and has kept (g_shotGot, set once slot and scr are filled in):
   the main thread uses a screen only when both say so */
static volatile u32 g_shotWant, g_shotGot;
static u32 g_shotAsked, g_shotClaimed;
static bool g_shotClosing;
static u64 g_shotAskTick;         /* recording: when they were asked for (0: not waiting) */
static char g_shotName[32];
static u32 g_shotHeld;   /* screens whose recording slot stayed held while the file was written (no room for a copy) */
static u32 g_shotMs;
static u8 g_shotIo[SHOT_IO], g_shotRow[400u * 3u];

/* the converter, after encoding a frame: keeps its slot when a screenshot wants this screen */
static bool ShotKeep(Slot *s)
{
    const u32 sc = s->screen & 1u, bit = 1u << sc;
    if (!(__atomic_load_n(&g_shotWant, __ATOMIC_ACQUIRE) & bit) ||
        !(__atomic_fetch_and(&g_shotWant, ~bit, __ATOMIC_ACQ_REL) & bit))
        return false;
    /* packed in place for Q565 (EncodeSlot): RGB565 columns now; else as it was read */
    const u32 fmt = s->packed ? FB_RGB565 : s->fmt, stride = s->packed ? 240u * 2u : s->stride;
    __atomic_store_n(&s->state, 3, __ATOMIC_RELEASE);
    g_shot.slot[sc] = s;
    g_shot.scr[sc] = (BmpScreen){ s->buf, fmt, sc ? 320u : 400u, stride, s->wide };
    __atomic_fetch_or(&g_shotGot, bit, __ATOMIC_RELEASE);
    return true;
}

static bool ShotPut(Handle f, u64 *off, u32 *fill, const u8 *p, u32 n)
{
    while (n)
    {
        const u32 k = n < SHOT_IO - *fill ? n : SHOT_IO - *fill;
        memcpy(g_shotIo + *fill, p, k);
        *fill += k, p += k, n -= k;
        if (*fill == SHOT_IO)
        {
            u32 done = 0;
            if (R_FAILED(FSFILE_Write(f, &done, *off, g_shotIo, SHOT_IO, 0)) || done != SHOT_IO)
                return false;
            *off += SHOT_IO;
            *fill = 0;
        }
    }
    return true;
}

static void ShotMain(void *arg)
{
    (void)arg;
    const u64 t0 = Ticks();
    u32 w = 0, h = 0;
    bmp_shot_size(&g_shot.scr[0], &g_shot.scr[1], &w, &h);
    bool ok = w && h && g_sd && !g_shotAbort && !g_powerOffQuiet && !g_shutdownSeen;   /* (going down: no new file) */
    char path[96] = "";
    Result rc = -1;
    if (ok)   /* (the folder taken away since the start: made again) */
        FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, SHOT_DIR_FS), 0);
    /* a free name: two in one second take the next one (as recordings do); its whole size at once */
    const u64 size = BMP_HEADER + (u64)w * 3u * h;
    for (u32 i = 0; ok && i < 10 && R_FAILED(rc); i++)
    {
        FormatName(g_shotName, sizeof(g_shotName), g_shot.ms1900 + 1000ull * i);
        memcpy(g_shotName + 16, "bmp", 3);   /* yyyymmdd_hhmmss.bmp */
        snprintf(path, sizeof(path), SHOT_DIR_FS "/%s", g_shotName);
        rc = FSUSER_CreateFile(g_sd, fsMakePath(PATH_ASCII, path), 0, size);
    }
    Handle f = 0;
    ok = ok && R_SUCCEEDED(rc) && R_SUCCEEDED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, path), FS_OPEN_WRITE, 0));
    u64 off = 0;
    u32 fill = 0;
    if (ok)
    {
        u8 hdr[BMP_HEADER];
        bmp_header(hdr, w, h);
        ok = ShotPut(f, &off, &fill, hdr, sizeof(hdr));
    }
    /* row by row; HOME, a recording's stop for HOME, a power-off or the exit stop it (g_shotAbort) */
    for (u32 k = 0; ok && k < h; k++)
        ok = !g_shotAbort && !g_powerOffQuiet && bmp_shot_row(g_shotRow, &g_shot.scr[0], &g_shot.scr[1], k) &&
             ShotPut(f, &off, &fill, g_shotRow, w * 3u);
    if (ok && fill)
    {
        u32 done = 0;
        ok = R_SUCCEEDED(FSFILE_Write(f, &done, off, g_shotIo, fill, 0)) && done == fill;
    }
    if (f)
        FSFILE_Close(f);
    if (!ok && path[0] && R_SUCCEEDED(rc) && !g_powerOffQuiet)   /* (powering off: the card is left alone) */
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, path));
    g_shotOk = ok;
    g_shotMs = TicksToUs(Ticks() - t0) / 1000u;
    __atomic_store_n(&g_shotWritten, true, __ATOMIC_RELEASE);
}

/* gives back what the screenshot held: the recording's slots, its own memory (idle only) */
static void ShotRelease(void)
{
    __atomic_store_n(&g_shotWant, 0, __ATOMIC_RELEASE);
    g_shotAskTick = 0;
    g_shotClosing = false;
    g_shotHeld = 0;
    for (int sc = 0; sc < 2; sc++)
    {
        if (g_shot.slot[sc])
            __atomic_store_n(&g_shot.slot[sc]->state, 0, __ATOMIC_RELEASE);
        g_shot.slot[sc] = NULL;
    }
    /* the copies' memory back, the latest first (either screen may have been made first); what is
       not on top stays until the recording ends (BigFreeAll) */
    for (int pass = 0; pass < 2; pass++)
        for (int sc = 1; sc >= 0; sc--)
            if (g_shotRecBuf[sc] && BigFreeTop(g_shotRecBuf[sc], g_shotRecCap[sc], g_shotRecPlg[sc]))
                g_shotRecBuf[sc] = NULL;
    g_shotRecBuf[0] = g_shotRecBuf[1] = NULL;
    g_shotRecCap[0] = g_shotRecCap[1] = 0;
    if ((g_shot.own[0] || g_shot.own[1]) && !g_recording)
        BigFreeAll();
    g_shot.own[0] = g_shot.own[1] = NULL;
    memset(g_shot.scr, 0, sizeof(g_shot.scr));
}

static bool ShotBusy(void) { return g_shotThread || g_shotAskTick; }

static void ShotFail(const char *why)
{
    Log("screenshot: not taken (%s)", why);
    ShotRelease();
    LedSignal(LED_EV_ERROR);
}

static void ShotWrite(void)
{
    g_shotAskTick = 0;
    g_shotClosing = false;
    if (!g_shot.scr[0].px && !g_shot.scr[1].px)
    {
        ShotFail("no screen could be read");
        return;
    }
    g_shotWritten = g_shotAbort = false;
    g_shotThread = threadCreate(ShotMain, NULL, 8 * KB, 0x3F, 1, false);
    if (!g_shotThread)
        ShotFail("no thread");
    else
        LedSignal(LED_EV_SHOT);   /* the picture is taken now; the file follows (an error: red later) */
}

/* One screen's current frame by a DMA of its own, as a recording takes one (StartFrameDma), into
   `buf` (cap bytes); false: not now (not readable, no room, the DMA failed or took too long). */
static u32 ShotScreenPa(int sc)
{
    const u32 base = PDC_VA(sc);
    return (REG32(base + 0x78) & 1u) ? REG32(base + 0x6C) : REG32(base + 0x68);
}

/* The screens may be read now: not while a program starts (launch_hold), not with both at one FCRAM
   address, and not within MODE_SETTLE_US of a mode change (a recording's tracking knows when; idle:
   the mode read twice, SHOT_SETTLE_MS apart, must be the same). PollScreens' rules: a DMA while
   Mario Kart 7 moved its top screen panicked the kernel (O3DS 2026-11-09). */
#define SHOT_SETTLE_MS 100u
static bool ShotScreensSettled(int sc)
{
    if (LaunchHold() && FrontQuiet())
        return false;
    const u32 pa0 = ShotScreenPa(0), pa1 = ShotScreenPa(1);
    if (screens_unsettled(pa0, IsVram(pa0), pa1, IsVram(pa1)))
        return false;
    const u32 base = PDC_VA(sc);
    if (g_recording)
    {
        const Track *t = &g_track[sc];
        const u64 nowUs = TicksToUs64(Ticks() - g_recStartTick);
        return t->lastFmt == REG32(base + 0x70) && t->lastStride == REG32(base + 0x90) &&
               t->vram == IsVram(ShotScreenPa(sc)) && nowUs - t->modeUs >= MODE_SETTLE_US;
    }
    const u32 fmt = REG32(base + 0x70), stride = REG32(base + 0x90);
    const bool vram = IsVram(ShotScreenPa(sc));
    svcSleepThread(SHOT_SETTLE_MS * 1000000ull);
    return fmt == REG32(base + 0x70) && stride == REG32(base + 0x90) && vram == IsVram(ShotScreenPa(sc));
}

static bool ShotDma(int sc, u8 *buf, u32 cap)
{
    if (!ShotScreensSettled(sc))
    {
        Log("screenshot: the %s screen is being set up, not read", sc ? "bottom" : "top");
        return false;
    }
    const u32 base = PDC_VA(sc);
    const u32 fmt = REG32(base + 0x70), stride = REG32(base + 0x90);
    const u32 cur = ShotScreenPa(sc);
    if ((fmt & 7u) > FB_RGBA4 || stride < 240u * Bpp(fmt) || stride > 240u * 8u || (stride & 7u))
        return false;   /* as Capture checks them */
    const bool wide = sc == 0 && (fmt & 0x60u) == 0;
    const u32 size = (sc == 0 ? (wide ? 800u : 400u) : 320u) * stride;
    Handle dma = 0;
    if (!buf || size > cap || R_FAILED(StartFrameDma(&dma, buf, sc, cur, fmt, stride, size)))
        return false;
    const u64 t0 = Ticks();
    bool done = false;
    for (;;)
    {
        DmaState st = DMASTATE_STARTING;
        const Result rc = svcGetDmaState(&st, dma);
        if ((done = R_SUCCEEDED(rc) && st == DMASTATE_DONE) || R_FAILED(rc) || TicksToUs(Ticks() - t0) > DMA_TIMEOUT_US)
            break;
        svcSleepThread(500 * 1000);
    }
    if (!done)
        svcStopDma(dma);
    svcCloseHandle(dma);
    if (!done)
        return false;
    svcInvalidateProcessDataCache(CUR_PROCESS_HANDLE, (u32)buf, size);   /* the DMA wrote around the cache */
    g_shot.scr[sc] = (BmpScreen){ buf, fmt, sc ? 320u : 400u, stride, wide };
    return true;
}

/* the most a screen's frame takes (the top screen in 800 px mode at 4 bytes a pixel) */
static u32 ShotFrameCap(int sc) { return PAGE_UP((sc ? 320u : 800u) * 240u * 4u); }

typedef enum { SHOT_POLL, SHOT_FINISH, SHOT_ABORT } ShotWait;

/* The main loop, each round (SHOT_POLL); before a recording starts or stops and takes its memory back
   the screenshot is finished (SHOT_FINISH) or, for HOME and the exit, stopped (SHOT_ABORT: its
   memory back at once, the file not kept). */
static void ShotTick(ShotWait wait)
{
    if (g_shotAskTick && (wait != SHOT_POLL || !__atomic_load_n(&g_shotWant, __ATOMIC_ACQUIRE) ||
                          TicksToUs(Ticks() - g_shotAskTick) > SHOT_WAIT_US))
    {
        if (!g_shotClosing)   /* what has not been claimed by now is left out */
        {
            const u32 left = __atomic_exchange_n(&g_shotWant, 0, __ATOMIC_ACQ_REL);
            g_shotClaimed = g_shotAsked & ~left;
            g_shotClosing = true;
        }
        /* a screen claimed is filled in a moment later (the converter, lowest priority, between two
           stores): waited for; a poll comes back next round */
        const u64 t0 = Ticks();
        while ((__atomic_load_n(&g_shotGot, __ATOMIC_ACQUIRE) & g_shotClaimed) != g_shotClaimed)
        {
            if (wait == SHOT_POLL)
                return;
            if (wait == SHOT_ABORT || TicksToUs(Ticks() - t0) > 2000000u)
                break;   /* HOME: not waited for; a starved converter: the recording's stop clears the slots anyway */
            svcSleepThread(1000 * 1000);
        }
        /* a recording's stop (SHOT_FINISH): the frames claimed by now still make the picture, the
           press half a second before the stop is not lost; HOME, the exit, going down (no DMA, no
           file) or a frame the converter did not finish: left out, said in the log */
        const bool whole = (__atomic_load_n(&g_shotGot, __ATOMIC_ACQUIRE) & g_shotClaimed) == g_shotClaimed;
        if (wait == SHOT_ABORT || g_shutdownSeen || !whole)
        {
            Log("screenshot: left out (%s)", g_shutdownSeen ? "the console goes down" : wait == SHOT_ABORT ? "HOME or the exit"
                                             : "a frame was not finished at the recording's stop");
            ShotRelease();
            return;
        }
        /* the kept frames into memory of its own: the recording has its slots back at once */
        for (int sc = 0; sc < 2; sc++)
        {
            BmpScreen *s = &g_shot.scr[sc];
            if (!g_shot.slot[sc] || !s->px)
                continue;
            const u32 size = (sc ? 320u : s->wide ? 800u : 400u) * s->stride;
            u8 *copy = BigAlloc(size);
            if (!copy)
            {
                g_shotHeld |= 1u << sc;   /* (said in the log line) */
                continue;   /* no room: the slot stays held until the file is written, as before */
            }
            memcpy(copy, s->px, size);
            s->px = copy;
            g_shotRecBuf[sc] = copy;
            g_shotRecCap[sc] = size;
            g_shotRecPlg[sc] = g_inPlg;
            __atomic_store_n(&g_shot.slot[sc]->state, 0, __ATOMIC_RELEASE);
            g_shot.slot[sc] = NULL;
        }
        /* a still screen gave no frame: one DMA of its own (not in the plugin's small memory) */
        for (int sc = 0; sc < 2; sc++)
        {
            if (!(g_shotAsked & (1u << sc)) || g_shot.scr[sc].px || g_inPlg || DmasRunning() >= DMA_MAX_RUNNING)
                continue;
            u8 *buf = BigAlloc(ShotFrameCap(sc));
            if (!buf)
                continue;
            g_shotRecBuf[sc] = buf;
            g_shotRecCap[sc] = ShotFrameCap(sc);
            g_shotRecPlg[sc] = false;
            ShotDma(sc, buf, ShotFrameCap(sc));
        }
        ShotWrite();
    }
    if (!g_shotThread)
        return;
    if (wait == SHOT_ABORT)
    {   /* the writer (lowest priority, behind the converter on its core) sees it at once: HOME Menu
           wants the memory within ~0.15 s */
        g_shotAbort = true;
        svcSetThreadPriority(threadGetHandle(g_shotThread), 0x18);
    }
    else if (wait == SHOT_POLL && !__atomic_load_n(&g_shotWritten, __ATOMIC_ACQUIRE))
        return;
    threadJoin(g_shotThread, U64_MAX);
    threadFree(g_shotThread);
    g_shotThread = NULL;
    const bool top = g_shot.scr[0].px, bottom = g_shot.scr[1].px;
    /* how each screen was read (New 3DS: a recording's top frame is Q565-packed, RGB565 with stride 480) */
    char how[96];
    snprintf(how, sizeof(how), "top fmt %lu stride %lu%s%s, bottom fmt %lu stride %lu%s",
             g_shot.scr[0].fmt & 7u, g_shot.scr[0].stride, g_shot.scr[0].wide ? " wide" : "", g_shotHeld & 1u ? " held" : "",
             g_shot.scr[1].fmt & 7u, g_shot.scr[1].stride, g_shotHeld & 2u ? " held" : "");
    ShotRelease();
    if (!g_shotOk)
    {
        Log(g_shotAbort ? "screenshot: stopped (HOME, a stop or the exit), not kept" : "screenshot: the card refused it");
        if (!g_shotAbort)
            LedSignal(LED_EV_ERROR);
        return;
    }
    Log("screenshot %s: %s, written in %lu ms (%s)", g_shotName, top && bottom ? "both screens" : top ? "top screen" : "bottom screen",
        g_shotMs, how);
    snprintf((char *)g_shared.lastShot, sizeof(g_shared.lastShot), "%s", g_shotName);
    g_shared.shots++;
}

/* idle: the screens' current frames, a DMA each, into SYSTEM memory of its own (never the launcher
   plugin's, which goes when the game closes; at least KEEP_FREE left, as a recording leaves) */
static void ShotGrabIdle(bool wantTop, bool wantBottom)
{
    const bool inPlg = g_inPlg;
    const u32 keep = g_keepFree;
    g_inPlg = false;
    if (g_keepFree < KEEP_FREE)
        g_keepFree = KEEP_FREE;
    for (int sc = 0; sc < 2; sc++)
    {
        if (!(sc ? wantBottom : wantTop))
            continue;
        const u32 cap = ShotFrameCap(sc);
        u8 *buf = BigAlloc(cap);
        if (!buf)
            continue;
        g_shot.own[sc] = buf;
        ShotDma(sc, buf, cap);
    }
    g_inPlg = inPlg;
    g_keepFree = keep;
    ShotWrite();
}

/* The hotkey. A recording's screenshot takes the frames it has just encoded (a still screen: one DMA
   then); a screen not recorded right now is left out; none of the wanted ones recorded: the
   recorded ones. Not once the system goes down. */
static void ShotTake(void)
{
    if (g_shutdownSeen)
        return;
    if (ShotBusy())
    {
        Log("screenshot: the last one is still being written, this press is left out");
        return;
    }
    memset(&g_shot, 0, sizeof(g_shot));
    g_shot.ms1900 = osGetTime();
    if (!g_recording)
    {
        ShotGrabIdle(g_cfg.shotTop, g_cfg.shotBottom);
        return;
    }
    u32 want = (g_cfg.shotTop && g_cfg.top ? 1u : 0u) | (g_cfg.shotBottom && g_cfg.bottom ? 2u : 0u);
    if (!want)
        want = (g_cfg.top ? 1u : 0u) | (g_cfg.bottom ? 2u : 0u);
    g_shotAsked = want;
    g_shotClaimed = 0;
    g_shotClosing = false;
    __atomic_store_n(&g_shotGot, 0, __ATOMIC_RELEASE);
    g_shotAskTick = Ticks();
    __atomic_store_n(&g_shotWant, want, __ATOMIC_RELEASE);
}

/* the screenshot hotkey works: on, and it shares no press with the others (recording and replay
   win: a 1.x hotkey that holds Y + SELECT keeps working as it did, the app moves this one aside) */
static bool ShotKeyOk(void)
{
    const u32 k = g_cfg.shotKey, others[2] = { g_cfg.hotkey, g_cfg.saveKey };
    if (!g_cfg.shots || !k)
        return false;
    for (int i = 0; i < 2; i++)
        if (others[i] && ((k & others[i]) == k || (k & others[i]) == others[i]))
            return false;
    return true;
}

/* Memory regions and the application memory mode (kernel config page, APPMEMTYPE at 0x1FF80030):
   an app that needs another mode (the Homebrew Launcher, New 3DS titles) waits for SYSTEM memory. */
static void LogMemory(const char *when)
{
    /* signed: with the launcher plugin's 2 MB taken from it, the game's region can show "below 0" */
    Log("memory (%s): app mode %u, APPLICATION free %ld KB, SYSTEM free %lu KB, BASE free %lu KB%s", when,
        *(const volatile u8 *)0x1FF80030, (s32)osGetMemRegionFree(MEMREGION_APPLICATION) / (s32)KB,
        osGetMemRegionFree(MEMREGION_SYSTEM) / KB, osGetMemRegionFree(MEMREGION_BASE) / KB,
        "");
}
