/* main.c, part: launch on startup, games without the launcher plugin, boot.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ launch on startup */

/* autostart=on (the app's Settings): the recorder starts with the console, and again after a game's
   reboot into its memory mode. pm starts NS with its dependencies each time (Luma3DS pm/launch.c:
   autolaunchSysmodules); the recorder goes first into the dependency list of NS's first dependency
   (ptm on the consoles seen) through Luma's exheader override /luma/titles/<that title>/exheader.bin,
   which needs "Enable game patching" and "Load external FIRMs and modules". NS's own exheader is
   left alone (3DS UA keeps one there). The rules are in autostart.h; here the console's side:
     - the host and its exheader are read from loader on this console (nothing built in), the way pm
       does (a New 3DS title first there), and the place is taken only when a missing recorder file
       cannot stop the console's start (auto_safe);
     - the override is written whole under another name, read back and renamed (loader stops on a
       file of a wrong size), then asked back from loader: it must show the recorder;
     - a start with the console that did not get to HOME Menu or a program takes the override away
       at the next start (BootGuard), so at most one start goes wrong. */
#define AUTO_NS_DEFAULT 0x0004013000008002ULL
#define AUTO_PTM_TID    0x0004013000002202ULL
#define AUTO_REC_FS     REC_PATH_AUTOSTART            /* where the override is (its path), for the app's removal too */
#define BOOT_TRY_FS     REC_PATH_BOOT_TRY             /* a start with the console is under way */
#define AUTO_BLOCK_FS   REC_PATH_AUTO_BLOCK          /* such a start failed: no override until the setting is switched again */
#define BOOT_START_US   15000000ull   /* started this soon after the kernel: with the console (4.3-4.5 s, O3DS 2026-11-15) */
#define BOOT_OK_US      20000000ull
#define AUTO_LUMA_MIN   0x0D0000u     /* 13.0: the pm and loader code this relies on was read in 12.0-13.5, tried on 13.5 */

static char g_autoPath[72];
static bool g_bootTry;        /* BOOT_TRY_FS is there, to be removed */
static u64  g_startTick, g_bootWaitMs;

/* A title's exheader as loader gives it to pm (overrides applied), registered as pm does
   (pm/source/info.c registerProgram: on a New 3DS its own build of a system title first). */
static Result LoaderExheaderOf(Handle h, u64 tid, u8 *out)
{
    u32 *cmd = getThreadCommandBuffer();
    FS_ProgramInfo info;
    memset(&info, 0, sizeof(info));
    info.programId = tid;
    info.mediaType = MEDIATYPE_NAND;
    cmd[0] = IPC_MakeHeader(2, 8, 0);   /* RegisterProgram */
    memcpy(&cmd[1], &info, sizeof(info));
    memcpy(&cmd[5], &info, sizeof(info));
    Result rc = svcSendSyncRequest(h);
    if (R_SUCCEEDED(rc))
        rc = (Result)cmd[1];
    if (R_FAILED(rc))
        return rc;
    u64 prog = 0;
    memcpy(&prog, &cmd[2], 8);
    u32 *sb = getThreadStaticBuffers();
    const u32 sb0 = sb[0], sb1 = sb[1];
    sb[0] = IPC_Desc_StaticBuffer(AUTO_EXH_SIZE, 0);
    sb[1] = (u32)out;
    cmd[0] = IPC_MakeHeader(4, 2, 0);   /* GetProgramInfo */
    memcpy(&cmd[1], &prog, 8);
    rc = svcSendSyncRequest(h);
    if (R_SUCCEEDED(rc))
        rc = (Result)cmd[1];
    sb[0] = sb0;
    sb[1] = sb1;
    cmd[0] = IPC_MakeHeader(3, 2, 0);   /* UnregisterProgram */
    memcpy(&cmd[1], &prog, 8);
    svcSendSyncRequest(h);
    return rc;
}

static Result LoaderExheader(u64 tid, u8 *out)
{
    /* loader's two sessions belong to pm and Rosalina: a copy of one */
    const Handle h = StealSession("Loader");
    if (!h)
        return (Result)0xE0000010;
    Result rc = -1;
    if (g_isNew3ds)
        rc = LoaderExheaderOf(h, (tid & ~AUTO_N3DS_MASK) | AUTO_N3DS_BIT, out);
    if (R_FAILED(rc))
        rc = LoaderExheaderOf(h, tid & ~AUTO_N3DS_MASK, out);
    svcCloseHandle(h);
    return rc;
}

static u32 ReadSmall(const char *path, void *buf, u32 size, bool exact)
{
    Handle f = 0;
    u32 got = 0;
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, path), FS_OPEN_READ, 0)))
        return 0;
    u64 fileSize = 0;
    FSFILE_GetSize(f, &fileSize);
    if ((exact && fileSize != size) || R_FAILED(FSFILE_Read(f, &got, 0, buf, size)))
        got = 0;
    FSFILE_Close(f);
    return got;
}

static bool WriteSmall(const char *path, const void *buf, u32 size)
{
    Handle f = 0;
    u32 done = 0;
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, path));
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, path), FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
        return false;
    const Result rc = size ? FSFILE_Write(f, &done, 0, buf, size, FS_WRITE_FLUSH) : 0;
    FSFILE_Close(f);
    return R_SUCCEEDED(rc) && done == size;
}

/* The application's title id (0: none). */
static u64 ApplicationTid(void)
{
    const u32 pid = ApplicationPid();
    Handle h = 0;
    s64 tid = 0;
    if (!pid || R_FAILED(svcOpenProcess(&h, pid)))
        return 0;
    if (R_FAILED(svcGetProcessInfo(&tid, h, 0x10001)))
        tid = 0;
    svcCloseHandle(h);
    return (u64)tid;
}

static void CoresLoad(void)
{
    g_coresLoaded = true;
    const u32 n = ReadSmall(CORES_FS, g_cores, sizeof(g_cores), false);
    g_coresN = n / sizeof(CoreMemo);
}

/* 1: the game's core, 0: the system core, -1: not measured */
static int CoresFind(u64 tid)
{
    for (u32 i = 0; i < g_coresN; i++)
        if (g_cores[i].tidLow == (u32)tid)
            return g_cores[i].gameCore;
    return -1;
}

static void CoresNote(u64 tid, bool gameCore)
{
    if (!tid || CoresFind(tid) == (int)gameCore)
        return;
    u32 i = 0;
    while (i < g_coresN && g_cores[i].tidLow != (u32)tid)
        i++;
    if (i == g_coresN)
    {
        if (g_coresN == CORES_MAX)   /* full: the oldest goes */
            memmove(g_cores, g_cores + 1, sizeof(CoreMemo) * --g_coresN), i = g_coresN;
        g_coresN++;
    }
    g_cores[i] = (CoreMemo){ (u32)tid, (u8)gameCore, { 0 } };
    g_coresDirty = true;
}

static void CoresFlush(void)
{
    if (g_coresDirty && g_sd && WriteSmall(CORES_FS, g_cores, g_coresN * sizeof(CoreMemo)))
        g_coresDirty = false;
}

/* ------------------------------------------------------------------ games without the launcher plugin */

/* NO_PLG_FS: a title id a line (16 or 8 hex digits), ';' or '#' starts a comment line. */
static void LoadNoPlugin(void)
{
    static char buf[1024];
    const u32 n = ReadSmall(NO_PLG_FS, buf, sizeof(buf) - 1u, false);
    buf[n] = 0;
    g_noPlgCount = 0;
    for (char *p = buf; *p && g_noPlgCount < NO_PLG_MAX;)
    {
        char *end = strchr(p, '\n');
        if (end)
            *end = 0;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p && *p != ';' && *p != '#')
        {
            char *e = NULL;
            const u32 v = (u32)strtoull(p, &e, 16);
            if (e != p && v)
                g_noPlg[g_noPlgCount++] = v;
        }
        if (!end)
            break;
        p = end + 1;
    }
}

static void AddNoPlugin(u32 tidLow)
{
    if (NoPlugin(tidLow))
        return;
    static char buf[1024 + 64];
    u32 n = ReadSmall(NO_PLG_FS, buf, 1024u, false);
    if (n >= 1024u)   /* a long list of the user's: not rewritten (it could lose its end); this start only */
    {
        if (g_noPlgCount < NO_PLG_MAX)
            g_noPlg[g_noPlgCount++] = tidLow;
        Log("launcher plugin: %s is full, game %08lX left out of it", NO_PLG_FS, tidLow);
        return;
    }
    if (!n)
        n = (u32)snprintf(buf, sizeof(buf), "; Games 3DS Recorder does not load its launcher plugin into (Old 3DS, games that need\n"
                                           "; extra memory). One title id a line. Delete a line to try that game with it again.\n");
    if (buf[n - 1] != '\n')
        buf[n++] = '\n';
    n += (u32)snprintf(buf + n, sizeof(buf) - n, "%016llX\n", 0x0004000000000000ULL | tidLow);
    WriteSmall(NO_PLG_FS, buf, n);
    if (g_noPlgCount < NO_PLG_MAX)
        g_noPlg[g_noPlgCount++] = tidLow;
}

/* At start: the list, and whether the last game with our plugin went down within 30 s of it with
   no power-off and no closing (a crash or a hang: the console was turned off by force). */
static void PluginTryCheck(void)
{
    if (!g_sd)
        return;
    LoadNoPlugin();
    char buf[24];
    const u32 n = ReadSmall(PLG_TRY_FS, buf, sizeof(buf) - 1u, false);
    if (!n)
        return;
    buf[n] = 0;
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, PLG_TRY_FS));
    const u32 tid = (u32)strtoull(buf, NULL, 16);
    if (!tid)
        return;
    AddNoPlugin(tid);
    Log("launcher plugin: game %08lX went down within %lu s of it: no launcher plugin for it from now on (%s)",
        tid, (u32)(PLG_TRY_OK_US / 1000000u), NO_PLG_FS);
}

/* Our plugin is in the game: watched until the game has run 30 s with it. */
static void PluginTryStart(void)
{
    static bool tried;   /* once a start: status 1 comes again after each HOME */
    if (!g_plgTid || tried)
        return;
    tried = true;
    char buf[24];
    const int n = snprintf(buf, sizeof(buf), "%08lX\n", g_plgTid);
    if (WriteSmall(PLG_TRY_FS, buf, (u32)n))
        g_plgTryAt = Ticks();
}

static void PluginTryEnd(const char *why)
{
    if (!g_plgTryAt)
        return;
    g_plgTryAt = 0;
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, PLG_TRY_FS));
    Log("launcher plugin: game %08lX %s", g_plgTid, why);
}

/* Rosalina read our order at its own start: new load parameters for no title take it back
   (plg:ldr 4, SetPluginLoadParameters; file_loader.c uses them only for a matching title, so the
   game gets its own plugins, if any, as without the recorder). True: taken back. */
static bool PluginOrderCancel(void)
{
    Handle h = 0;
    Result rc = -1;
    for (u32 i = 0; i < 10 && R_FAILED(rc = svcConnectToPort(&h, "plg:ldr")); i++)
        svcSleepThread(20 * 1000 * 1000);
    if (R_FAILED(rc))
        return false;
    static char path[256];
    static u32 config[32];
    u32 *cmd = getThreadCommandBuffer();
    cmd[0] = IPC_MakeHeader(4, 2, 4);
    cmd[1] = 0u | (0u << 8) | (0u << 16);   /* noFlash 0, strategy swap (Rosalina's default, not mode3), not persistent */
    cmd[2] = 0xFFFFFFFFu;                    /* no title has it */
    cmd[3] = IPC_Desc_Buffer(sizeof(path), IPC_BUFFER_R);
    cmd[4] = (u32)path;
    cmd[5] = IPC_Desc_Buffer(sizeof(config), IPC_BUFFER_R);
    cmd[6] = (u32)config;
    rc = svcSendSyncRequest(h);
    if (R_SUCCEEDED(rc))
        rc = (Result)cmd[1];
    svcCloseHandle(h);
    return R_SUCCEEDED(rc);
}

/* The file at `path` is an exheader override that lists the recorder. */
static bool AutoOurs(const char *path)
{
    static u8 exh[AUTO_EXH_SIZE];
    return ReadSmall(path, exh, AUTO_EXH_SIZE, true) == AUTO_EXH_SIZE && auto_has(exh, REC_TITLE_ID);
}

/* The recorder's override is on the card (g_autoPath says where): the place AutoInstall wrote
   down, else ptm's (both builds), in case that note was lost. */
static bool AutoFind(void)
{
    char rec[sizeof(g_autoPath)];
    const u32 n = ReadSmall(AUTO_REC_FS, rec, sizeof(rec) - 1u, false);
    rec[n] = 0;
    if (n > 12 && strncmp(rec, "/luma/titles/", 13) == 0 && AutoOurs(rec))
    {
        snprintf(g_autoPath, sizeof(g_autoPath), "%s", rec);
        return true;
    }
    for (u32 i = 0; i < 2; i++)
    {
        snprintf(g_autoPath, sizeof(g_autoPath), "/luma/titles/%016llX/exheader.bin", AUTO_PTM_TID | (i ? AUTO_N3DS_BIT : 0));
        if (AutoOurs(g_autoPath))
            return true;
    }
    return false;
}

static void AutoRemove(const char *why)
{
    while (AutoFind())   /* every one of ours, should there be two */
    {
        const Result rc = FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, g_autoPath));
        char dir[72];
        snprintf(dir, sizeof(dir), "%s", g_autoPath);
        *strrchr(dir, '/') = 0;
        FSUSER_DeleteDirectory(g_sd, fsMakePath(PATH_ASCII, dir));   /* only when nothing else is in it */
        Log("launch on startup: %s removed (%s), rc %08lX", g_autoPath, why, (u32)rc);
        if (R_FAILED(rc))
            break;
    }
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, AUTO_REC_FS));
}

static void DepsText(const u64 *deps, u32 n, char *text, u32 cap)
{
    u32 len = 0;
    text[0] = 0;
    for (u32 i = 0; i < n && len + 10 < cap; i++)
        len += (u32)snprintf(text + len, cap - len, " %08lX", (u32)deps[i]);
}

/* Puts the override in place. REC_AUTO_*: what the app tells. */
static u32 AutoInstall(void)
{
    static u8 exh[AUTO_EXH_SIZE], back[AUTO_EXH_SIZE];
    static u64 nsDeps[AUTO_MAX_DEPS], hostDeps[AUTO_MAX_DEPS];
    char text[48 * 9 + 8];
    s64 luma = 0, lumaVer = 0;
    svcGetSystemInfo(&luma, 0x10000, 3);
    svcGetSystemInfo(&lumaVer, 0x10000, 0);
    /* Luma's options: loader reads a system title's exheader.bin only with both */
    const bool options = ((luma >> 2) & 1) && ((luma >> 1) & 1);
    if (SdFileExists(AUTO_BLOCK_FS))
    {
        Log("launch on startup: left out, the last start with the console did not finish (" AUTO_BLOCK_FS ")");
        return REC_AUTO_FAILED_START;
    }
    if (AutoFind())
    {
        Log("launch on startup: %s is there (Luma game patching %s, external modules %s)", g_autoPath, (luma >> 2) & 1 ? "on" : "OFF",
            (luma >> 1) & 1 ? "on" : "OFF");
        return options ? REC_AUTO_ON : REC_AUTO_NO_PATCHING;
    }
    if (!options)
    {
        /* nothing is written that Luma would not show back (the check below) */
        Log("launch on startup: not set up, Luma game patching %s, external modules %s", (luma >> 2) & 1 ? "on" : "OFF",
            (luma >> 1) & 1 ? "on" : "OFF");
        return REC_AUTO_NO_PATCHING;
    }
    if (((u32)lumaVer >> 8) < AUTO_LUMA_MIN)
    {
        Log("launch on startup: not set up, Luma %lu.%lu is older than 13.0", ((u32)lumaVer >> 24) & 0xFF, ((u32)lumaVer >> 16) & 0xFF);
        return REC_AUTO_UNSUPPORTED;
    }
    const u64 ns = OS_KernelConfig->ns_tid ? OS_KernelConfig->ns_tid : AUTO_NS_DEFAULT;
    Result rc = LoaderExheader(ns, exh);
    const u32 nNs = R_SUCCEEDED(rc) ? auto_deps(exh, g_isNew3ds, nsDeps) : 0;
    DepsText(nsDeps, nNs, text, sizeof(text));
    Log("launch on startup: NS %016llX (rc %08lX) depends on:%s", ns, (u32)rc, text);
    if (!nNs)
        return REC_AUTO_UNSUPPORTED;
    const u64 host = nsDeps[0];
    rc = LoaderExheader(host, exh);
    if (R_FAILED(rc))
    {
        Log("launch on startup: no exheader of %016llX (rc %08lX)", host, (u32)rc);
        return REC_AUTO_UNSUPPORTED;
    }
    const u64 tid = auto_title(exh);
    const u32 nHost = auto_deps(exh, g_isNew3ds, hostDeps);
    DepsText(hostDeps, nHost, text, sizeof(text));
    Log("launch on startup: host %016llX (asked as %016llX) depends on:%s", tid, host, text);
    snprintf(g_autoPath, sizeof(g_autoPath), "/luma/titles/%016llX/exheader.bin", tid);
    const bool there = SdFileExists(g_autoPath);
    if ((tid & ~AUTO_N3DS_MASK) != host || auto_has(exh, REC_TITLE_ID) || there ||
        !auto_safe(nsDeps, nNs, hostDeps, nHost, REC_TITLE_ID) || !auto_insert_first(exh, REC_TITLE_ID))
    {
        Log("launch on startup: not set up (the recorder %s the host's dependencies; a file at %s: %s; safe for a missing recorder: %s)",
            auto_has(exh, REC_TITLE_ID) ? "is among" : "is not among", g_autoPath, there ? "yes, not ours" : "no",
            auto_safe(nsDeps, nNs, hostDeps, nHost, REC_TITLE_ID) ? "yes" : "NO");
        return REC_AUTO_UNSUPPORTED;
    }
    char dir[72], tmp[96];
    snprintf(dir, sizeof(dir), "%s", g_autoPath);
    *strrchr(dir, '/') = 0;
    snprintf(tmp, sizeof(tmp), "%s/exheader.tmp", dir);
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, "/luma/titles"), 0);
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, dir), 0);
    /* only a file that reads back whole gets the name Luma looks for */
    const bool whole = WriteSmall(tmp, exh, AUTO_EXH_SIZE) && ReadSmall(tmp, back, AUTO_EXH_SIZE, true) == AUTO_EXH_SIZE &&
                       memcmp(exh, back, AUTO_EXH_SIZE) == 0;
    Result rn = -1;
    if (whole)
        rn = FSUSER_RenameFile(g_sd, fsMakePath(PATH_ASCII, tmp), g_sd, fsMakePath(PATH_ASCII, g_autoPath));
    if (R_FAILED(rn))
    {
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, tmp));
        FSUSER_DeleteDirectory(g_sd, fsMakePath(PATH_ASCII, dir));
        Log("launch on startup: %s NOT written (whole %d, rename rc %08lX)", g_autoPath, whole, (u32)rn);
        return REC_AUTO_ERROR;
    }
    /* what pm will get: loader must show the recorder first now, else the file means nothing here
       (another path on this console, an option) and goes again */
    rc = LoaderExheader(host, back);
    if (R_FAILED(rc) || auto_dep(back, 0) != REC_TITLE_ID || auto_title(back) != tid)
    {
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, g_autoPath));
        FSUSER_DeleteDirectory(g_sd, fsMakePath(PATH_ASCII, dir));
        Log("launch on startup: loader does not show the override (rc %08lX, first dependency %016llX): removed", (u32)rc,
            R_SUCCEEDED(rc) ? auto_dep(back, 0) : 0ull);
        return REC_AUTO_UNSUPPORTED;
    }
    WriteSmall(AUTO_REC_FS, g_autoPath, (u32)strlen(g_autoPath));
    Log("launch on startup: %s installed, loader shows it (%lu dependencies of the host follow the recorder)", g_autoPath, nHost);
    return REC_AUTO_ON;
}

/* After the settings are read: the override follows autostart=on / off. */
static void AutoApply(void)
{
    if (!g_sd)
        return;
    if (!g_cfgKeys)
    {
        Log("launch on startup: left as it is, config.ini has no settings in it");
        return;
    }
    if (g_cfg.autostart)
        g_shared.autoState = AutoInstall();
    else
    {
        AutoRemove("launch on startup is off");
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, AUTO_BLOCK_FS));
        g_shared.autoState = REC_AUTO_OFF;
    }
}

/* First thing in main(): a start with the console comes before the SD card is there. */
static void BootWait(void)
{
    const u64 t0 = Ticks();
    g_startTick = t0;
    g_bootStart = TicksToUs64(t0) < BOOT_START_US;
    for (u32 i = 0; i < 120; i++)
    {
        FS_Archive sd = 0;
        if (R_SUCCEEDED(FSUSER_OpenArchive(&sd, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""))))
        {
            FSUSER_CloseArchive(sd);
            break;
        }
        svcSleepThread(250 * 1000 * 1000);
    }
    if (access("sdmc:/3ds", F_OK) != 0)
        archiveMountSdmc();
}

/* ptm and mcu come up after the recorder when pm starts it with the console (2.6 s, O3DS). */
static void BootWaitServices(void)
{
    for (u32 i = 0; i < 240; i++)
    {
        Handle a = 0, b = 0;
        const bool ok = R_SUCCEEDED(srvGetServiceHandle(&a, "ptm:u")) && R_SUCCEEDED(srvGetServiceHandle(&b, "mcu::HWC"));
        if (a)
            svcCloseHandle(a);
        if (b)
            svcCloseHandle(b);
        if (ok)
            break;
        svcSleepThread(250 * 1000 * 1000);
    }
    g_bootWaitMs = TicksToUs64(Ticks() - g_startTick) / 1000u;
}

/* A start with the console that did not get as far as HOME Menu or a program (the recorder or the
   console went down): the override goes, so the next start is a plain one. Before anything else
   the recorder does at start-up, right after the card is there. */
static void BootGuard(void)
{
    const FS_Path mark = fsMakePath(PATH_ASCII, BOOT_TRY_FS);
    if (!g_sd)
        return;
    if (!AutoFind())
    {
        FSUSER_DeleteFile(g_sd, mark);
        return;
    }
    if (SdFileExists(BOOT_TRY_FS))
    {
        AutoRemove("the last start with the console did not finish");
        WriteSmall(AUTO_BLOCK_FS, "", 0);
        FSUSER_DeleteFile(g_sd, mark);
        return;
    }
    if (g_bootStart)
    {
        WriteSmall(BOOT_TRY_FS, "", 0);
        g_bootTry = true;
    }
}

/* HOME Menu, an applet or a program runs: the console came up (system modules alone do not count:
   with the override wrong they could run behind a black screen). */
static bool SystemUp(void)
{
    u32 pids[64];
    s32 n = 0;
    if (R_FAILED(svcGetProcessList(&n, pids, 64)))
        return false;
    for (s32 i = 0; i < n; i++)
    {
        Handle h = 0;
        if (pids[i] == g_ownPid || R_FAILED(svcOpenProcess(&h, pids[i])))
            continue;
        s64 tid = 0;
        const bool ok = R_SUCCEEDED(svcGetProcessInfo(&tid, h, 0x10001));
        svcCloseHandle(h);
        const u32 high = (u32)((u64)tid >> 32);
        if (ok && (high == 0x00040000u || high == 0x00040010u || high == 0x00040030u))
            return true;
    }
    return false;
}

static void BootTryDone(const char *why)
{
    if (!g_bootTry)
        return;
    g_bootTry = false;
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, BOOT_TRY_FS));
    if (why)
        Log("start with the console: %s", why);
}

/* A start with the console in a game's memory mode (Old 3DS): the game is not there yet. With the
   plugin loader off the launcher plugin would not get into it (turning it on before the reboot
   does not last: Rosalina saves its settings from its menu thread, which has stopped by then; O3DS
   2026-11-15). On now, off again once the plugin is in (AfterPluginUp). Rosalina has read the order
   at its own start, whatever the loader's state. */
static void EarlyLoader(void)
{
    const u32 mode = OS_KernelConfig->app_memtype;
    u32 tidLow = 0;
    bool resume = false;
    if (!g_bootStart || !g_sd || mode == 0 || mode >= 6 || ReadUserParam(&tidLow, &resume) <= 0)
        return;
    const bool own = GameHasPlugin(0x0004000000000000ull | tidLow);
    if (NoPlugin(tidLow) || own)   /* the game needs all of its memory, or has its own plugin: the order is taken back */
    {
        u32 tries = 0;
        bool ok = false;
        for (; tries < 60 && !(ok = PluginOrderCancel()); tries++)   /* Rosalina's port: see below */
            svcSleepThread(100 * 1000 * 1000);
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, USER_PARAM_FS));
        Log("start with the console in memory mode %lu: game %08lX %s: launcher order taken back (%s, %lu tries)",
            mode, tidLow, own ? "has its own plugin" : "needs all of its memory", ok ? "ok" : "FAILED: the plugin may still go in", tries);
        return;
    }
    /* Rosalina makes its port once mcu is up (its main(): LumaConfig_LoadMcuConfig before the
       services): not there 5 s after the kernel (rc D88007FA), there at 5.5 s; the game starts
       ~10 s later (O3DS 2026-11-15). */
    int was = -1;
    u32 tries = 0;
    g_plgQuiet = true;
    for (; tries < 60 && (was = PluginLoader(-1)) < 0; tries++)
        svcSleepThread(100 * 1000 * 1000);
    g_plgQuiet = false;
    int now = was;
    if (was == 0)
    {
        WriteSmall(PLG_BY_US_FS, "", 0);   /* first: a kill right after turning it on keeps the record */
        if ((now = PluginLoader(1)) != 1)
            FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, PLG_BY_US_FS));
    }
    Log("start with the console in memory mode %lu: launcher order for %08lX, plugin loader was %s, now %s, %lu ms after the kernel (%lu tries)",
        mode, tidLow, was == 1 ? "on" : was == 0 ? "off" : "unknown", now == 1 ? "on" : now == 0 ? "off" : "unknown",
        (u32)(TicksToUs64(Ticks()) / 1000u), tries);
}

/* The launcher plugin is in the game (or will not come): the order and the loader's state go back. */
static void AfterPluginUp(const char *why)
{
    if (!g_orderKept)
        return;
    g_orderKept = false;
    const int order = ReadUserParam(NULL, NULL);
    if (order > 0)
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, USER_PARAM_FS));
    const bool weTurnedOn = SdFileExists(PLG_BY_US_FS);
    if (weTurnedOn && PluginLoader(0) == 0)   /* the record goes only once the loader is off */
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, PLG_BY_US_FS));
    Log("launcher order %s (%s)%s", order > 0 ? "removed" : "already gone", why, weTurnedOn ? "; plugin loader turned off again" : "");
}
