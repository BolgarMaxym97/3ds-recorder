/* Each manual request fills one slot, first extended then regular. Same worker
   ownership and cancellation as PrepMain, never touch NEXT_FS here. */
static bool g_bankJob, g_bankAuto, g_bankNew;
static u32 g_bankMb;

static bool BankActive(void)
{
    return !g_prepStop && PanelFresh() && !g_recording && !g_powerOffQuiet && !g_shutdownSeen && !g_lidShut;
}

static void BankMain(void *arg)
{
    (void)arg;
    /* Auto fills only slot zero of each applicable pool. No NEXT_FS,
       no active recording handle and no extended-memory slot on New. */
    const u32 count = g_bankAuto ? (g_bankNew ? 1 : 2) : (g_bankNew ? 2 : 4);
    for (u32 index = 0; index < count && BankActive(); ++index) {
        const u32 pass = g_bankAuto ? (index ? 0 : 2) : index + (g_bankNew ? 2 : 0);
        const u32 slot = pass % 2u;
        const u32 owner = pass < 2 ? UINT32_MAX : 0xfffffffeu;
        const u32 mb = pass < 2 ? (slot ? 160 : 240) : 256;
        char name[96];
        snprintf(name, sizeof(name), REC_PATH_RECORDINGS "/.reserve218-%08lX-%lu.tmp", owner, slot);
        const u64 existing = ReserveCheck(name, owner, slot);
        if (existing) {
            g_bankMb += (u32)(existing / MB);
            continue;
        }
        if (!BankActive()) break;
        const FS_Path path = fsMakePath(PATH_ASCII, name);
        /* Left by a power-off while it was made (no valid tags): this module's own scratch space,
           it never holds a recording. Kept, it would block this slot for good. */
        FSUSER_DeleteFile(g_sd, path);
        const u32 freeMb = SdFreeMb();
        if (freeMb == UINT32_MAX || freeMb < mb + 1024 || !BankActive() ||
            R_FAILED(FSUSER_CreateFile(g_sd, path, 0, 0))) {
            if (!g_bankAuto) g_bankMb = 0;
            break;
        }
        /* Exclusive create succeeded. An interruption can leave an invalid
           spare but it can never be mistaken for a completed reservation.
           The next preparation deletes it. */
        Handle h = 0;
        bool ok = BankActive() && R_SUCCEEDED(FSUSER_OpenFile(&h, g_sd, path, FS_OPEN_WRITE, 0));
        GrowStat st = {0};
        for (u32 n = 16; ok && n <= mb; n += 16) {
            ok = BankActive() && R_SUCCEEDED(GrowStep(h, (u64)n * MB, GROW_NEXT, &st));
            if (ok) g_shared.prepMb = g_bankMb + n;
            if (ok && n < mb) svcSleepThread(50000000ll);
        }
        ReserveTag tag = {.title=owner, .slot=slot, .mb=mb, .inverse=~mb};
        memcpy(tag.magic, "R3DPOOL1", sizeof(tag.magic));
        for (u32 i = 0; ok && i < 2; ++i) {
            u32 n = 0;
            ok = BankActive() && R_SUCCEEDED(FSFILE_Write(h, &n, i ? 0 : (u64)mb * MB - sizeof(tag),
                                                         &tag, sizeof(tag), FS_WRITE_FLUSH)) && n == sizeof(tag);
        }
        if (h && R_FAILED(FSFILE_Close(h))) ok = false;
        if (!ok) {
            if (!g_powerOffQuiet && !g_shutdownSeen) FSUSER_DeleteFile(g_sd, path);
            if (!g_bankAuto) g_bankMb = 0;
            break;
        }
        g_bankMb += mb;
        if (!g_bankAuto) break;
    }
    g_prepDone = true;
}

static void PanelBank(bool automatic, bool newModel)
{
    g_bankAuto = automatic;
    g_bankNew = newModel;
    g_prepStop = g_prepDone = false;
    g_bankMb = g_shared.prepMb = 0;
    g_prepThread = threadCreate(BankMain, NULL, 8 * KB, 0x3F, 1, false);
    g_bankJob = g_prepThread != NULL;
    g_shared.prepState = g_bankJob ? PREP_WORKING : PREP_FAILED;
}

/* Only claim a regular spare at the user's request. Keep the open
   handle through application launch. Never replace an existing file. */
static void PanelClaim(void)
{
    if (g_prepFile || g_inPlg || !PanelFresh()) return;
    u64 bytes = 0;
    const char *how = "";
    g_prepFile = TakeReserve(0, &bytes, &how, 0xfffffffeu);
    if (g_prepFile) g_prepReached = bytes;
}
