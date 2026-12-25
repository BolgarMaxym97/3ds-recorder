/* An idle panel can request one bounded job per visit. Closing it cancels future steps,
   never blocks the HOME notification on the filesystem worker. */
static HomeSample g_home;
static u64 g_homeStart;
static u32 g_homeCause, g_homeSteps;

static void PanelJob(bool request, bool blocked)
{
    if (g_prepGame && g_prepPanel) {   /* PrepareNextTick's: it takes the worker back itself */
        if (request)
            g_prepCancel = true;
        if (request || blocked || !PanelFresh() || g_recording)
            g_prepStop = true;
        return;
    }
    if (g_shared.prepState == PREP_WORKING) {
        if (g_prepThread && !g_prepDone) {
            if (request || blocked || !PanelFresh() || g_cfg.replay || g_recording)
                g_prepStop = true;
            return;
        }
        if (g_prepThread) g_prepFile = TakePrepared();
        if (g_bankJob) {
            g_bankJob = false;
            g_shared.prepMb = g_bankMb;
            g_shared.prepState = g_bankMb ? PREP_READY : PREP_FAILED;
            return;
        }
        g_shared.prepMb = g_prepFile ? (u32)(g_prepReached / MB) : 0;
        g_shared.prepState = !g_prepFile ? PREP_FAILED :
                             g_prepReached < g_prepSize ? PREP_PARTIAL : PREP_READY;
        return;
    }
    if (!request) return;
    if (blocked || !PanelFresh() || g_recording || g_recoveryPending || !g_sd ||
        g_cfg.replay || g_prepThread || g_rpThread || g_preFile || g_lidShut || g_shutdownSeen) {
        g_shared.prepState = PREP_FAILED;
        return;
    }
    g_bankJob = false;
    if ((g_shared.prepState == PREP_READY || g_prepFile) && PanelFresh()) {
        PanelBank(false, g_isNew3ds);
        return;
    }
    const u64 host = ReserveCheck(REC_PATH_RECORDINGS "/.reserve218-FFFFFFFE-0.tmp", 0xfffffffeu, 0);
    if (host && !g_prepFile) {
        PanelClaim();
        Log("panel212 hostMB=%lu opened=%u", (u32)(host / MB), (unsigned)(g_prepFile != 0));
        if (!g_prepFile) {
            g_shared.prepState = PREP_FAILED;
            return;
        }
    }
    if (host || g_prepFile) {
        g_shared.prepMb = (u32)(g_prepReached / MB);
        g_shared.prepState = g_shared.prepMb >= 512 ? PREP_READY : PREP_PARTIAL;
        return;
    }
    if (!PanelFresh()) {
        g_shared.prepState = PREP_FAILED;
        return;
    }
    g_shared.prepMb = 0;
    PrepareNextNow();
    g_shared.prepState = g_prepThread ? PREP_WORKING : PREP_FAILED;
}

/* Do no filesystem work on the polling thread. A stale UI, navigation,
   HOME or a stop ends the lease. Do not retry a full card every round. */
static void PanelAuto(bool visible, bool blocked, bool manual, bool newModel)
{
    static bool tried;
    static u64 since;
    if (!visible) {
        tried = false;
        since = 0;
        return;
    }
    if (manual) tried = true;
    if (tried) return;
    if (blocked || !PanelFresh() || g_recording || g_cfg.replay || !g_sd ||
        g_recoveryPending || g_preFile || g_prepThread || g_prepFile || g_rpThread ||
        g_lidShut || g_shutdownSeen || g_powerOffQuiet || g_shared.prepState == PREP_WORKING) {
        since = 0;
        return;
    }
    if (!since) since = Ticks();
    if (Ticks() - since < 3ull * SYSCLOCK_ARM11) return;
    tried = true;
    PanelBank(true, newModel);
}

/* Diagnostics cover a short transition, including the menu's opening
   animation. No APT, extra process or memory queries, audio, DMA or files.
   A stationary menu can legitimately stop swapping buffers. */
static void HomeEnd(void)
{
    if (!g_homeStart) return;
    if (g_home.polls && !g_powerOffQuiet)
        Log("home210 event=%03lX ms=%lu polls=%lu swaps=%lu gap50=%lu maxMs=%lu late25=%lu held=%lu heldGapMs=%lu steps=%lu stick=%lu responses=%lu firstMaxMs=%lu",
            g_homeCause, (u32)(g_home.last-g_home.start), (u32)g_home.polls, (u32)g_home.swaps,
            (u32)g_home.gap50, (u32)g_home.maxGap, (u32)g_home.late, (u32)g_home.held,
            (u32)g_home.heldGap, g_growSteps-g_homeSteps, (u32)g_home.stick,
            (u32)g_home.responses, (u32)g_home.responseMax);
    g_homeStart = 0;
    g_homeLogHold = false;
}

static void HomeEvent(u32 nid)
{
    if (home_interrupt(nid)) {
        g_shared.panelMs = 0;
        if (g_prepThread) g_prepStop = true;
    }
    if (nid != 0x204 && !(nid >= 0x110 && nid <= 0x113)) return;
    CardQuietFor(CARD_QUIET_US);
    if (g_recording || g_shutdownSeen || g_lidShut || g_powerOffQuiet) return;
    HomeEnd();
    g_homeLogHold = true;
    g_homeStart = Ticks();
    g_home = (HomeSample){0};
    g_homeCause = nid;
    g_homeSteps = g_growSteps;
}

static void HomeTick(u32 pad, bool cancel)
{
    if (!g_homeStart) return;
    const u64 now = Ticks();
    if (cancel || now - g_homeStart >= 6ull * SYSCLOCK_ARM11) {
        HomeEnd();
        if (!g_recording && !g_lidShut && !g_shutdownSeen && !g_logHold && !g_writerBusy)
            LogFlush();
        return;
    }
    const u32 base = PDC_VA(1);
    const u32 sel = REG32(base + 0x78) & 1u;
    const bool stick = HomeStick();
    g_home.stick += stick;
    home_sample(&g_home, (u32)(now / (SYSCLOCK_ARM11 / 1000u)),
                REG32(base + (sel ? 0x6C : 0x68)), sel, stick || (pad & 0xf0u) != 0);
}
