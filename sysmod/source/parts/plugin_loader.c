/* main.c, part: extended-memory games (Old 3DS), launcher plugin, reboot.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ extended-memory games (Old 3DS) */

/* A game that wants 80 / 96 MB on an Old 3DS (Smash, Pokemon Sun / Moon, Monster Hunter...) makes
   NS reboot the console into that memory mode first: pm ends every process (0x100), the recorder
   too (O3DS 2026-11-08). Right before that reboot the recorder leaves Rosalina's plugin loader a
   one-time order, /luma/plugins/user_param.bin: load our launcher plugin (plugin/, 2 MB, no
   screen flash) into that game. Rosalina reads the order when it starts after the reboot; the
   plugin starts the recorder again from the game's first instruction, and the recorder deletes
   the order. Nothing happens unless the recorder runs when the game starts, and nothing changes for
   other games. The plugin loader must be on; if it is off the recorder turns it on for that one
   game (Rosalina saves its settings itself) and turns it off again afterwards.
   New 3DS: pm only changes the game's memory limit there, no reboot, nothing to do. */
#define LAUNCH_3GX_FS   REC_PATH_LAUNCH_3GX
#define USER_PARAM_FS   "/luma/plugins/user_param.bin"
#define PLG_BY_US_FS    REC_PATH_PLG_BY_US           /* the recorder turned the plugin loader on */
#define USER_PARAM_MAGIC 0x53524550u                    /* "PERS", Rosalina plgloader.c */
#define ORDER_RESUME     0x52455331u                    /* config[0]: a recording was running ("RES1") */
#define ORDER_OWNER      0x52454359u                    /* config[1]: written by the recorder ("YCER"), config[2]: the title */
#define ORDER_TMP_FS     REC_PATH_ORDER_TMP             /* written whole, then renamed to user_param.bin */

/* Rosalina's PluginLoadParameters (sysmodules/rosalina/include/plugin/plgldr.h) */
typedef struct {
    u8 noFlash;
    u8 memoryStrategy;   /* 0 swap (to SD while HOME is open), 1 mode3, 2 none */
    u8 persistent;
    u8 pad;
    u32 lowTitleId;      /* 0: any title */
    char path[256];
    u32 config[32];
} PluginLoadParams;
_Static_assert(sizeof(PluginLoadParams) == 392, "PluginLoadParameters layout");

static bool g_powerOffSeen;        /* 0x108 came: a power-off, not a game's reboot */
static bool g_plgQuiet;            /* PluginLoader: no log line for a port that is not there yet (EarlyLoader) */
static bool g_bootStart;           /* pm started the recorder with the console (launch on startup), not the app */
static bool g_orderKept;           /* such a start left the launcher order for Rosalina (AfterPluginUp) */

/* Games that need all of their memory mode: the plugin's 2 MB taken from the game's region left
   Monster Hunter 4G / X / XX (80 MB) without memory they ask for at start, and they crashed ~5 s
   after the plugin (data abort on a null heap, issue #7, O3DS 2026-11-17). No launcher order for
   them: they run as without the recorder. Built in: the titles seen crashing; NO_PLG_FS: those the
   recorder finds itself (a game that went down within PLG_TRY_OK_US of our plugin) or the user adds. */
#define NO_PLG_FS       REC_PATH_NO_PLG
#define PLG_TRY_FS      REC_PATH_PLG_TRY       /* our plugin is in this game, not yet 30 s */
#define PLG_TRY_OK_US   30000000ull
#define NO_PLG_MAX      32u
static const u32 NO_PLG_BUILTIN[] = {
    0x0011D700u,   /* Monster Hunter 4G (JPN) */
    0x00155400u,   /* Monster Hunter X (JPN) */
    0x00197100u,   /* Monster Hunter XX (JPN) */
    /* CTGP-7: its own title only starts Mario Kart 7 with the CTGP-7 plugin. With our order it
       never got that far on Old 3DS (field logs 1.5.0-1.7.0: 50 reboots into it on 27 consoles,
       none came back unless the recorder starts with the console; Reddit 2026-11-26). Our plugin
       never ran in it, so PLG_TRY_FS could not learn it. */
    0x03070C00u,
};
static u32 g_noPlg[NO_PLG_MAX];
static u32 g_noPlgCount;
static u32 g_plgTid;               /* this start's game gets our launcher plugin: its low title id; 0 none */
static u64 g_plgTryAt;             /* our plugin got into the game then (PLG_TRY_FS written); 0 not watched */

static bool NoPlugin(u32 tidLow)
{
    for (u32 i = 0; i < sizeof(NO_PLG_BUILTIN) / sizeof(NO_PLG_BUILTIN[0]); i++)
        if (NO_PLG_BUILTIN[i] == tidLow)
            return true;
    for (u32 i = 0; i < g_noPlgCount; i++)
        if (g_noPlg[i] == tidLow)
            return true;
    return false;
}

static const char *MemModeName(u32 mode)
{
    switch (mode)
    {
    case 0: return "64 MB";
    case 2: return "96 MB";
    case 3: return "80 MB";
    case 4: return "72 MB";
    case 5: return "32 MB";
    case 6: return "New 3DS 124 MB";
    case 7: return "New 3DS 178 MB";
    default: return "?";
    }
}

static Handle StealSession(const char *name)
{
    Handle h = 0;
    return R_SUCCEEDED(svcControlService(0 /* steal client session */, &h, name)) ? h : 0;
}

/* Rosalina's plg:ldr: one session, which loader holds only while it loads a plugin; a stolen copy
   as the fallback (that failed on O3DS 2026-11-08: no named session). -1 unknown, 0 off, 1 on */
static int PluginLoader(int set)
{
    /* A kernel port of Rosalina's, not a service (rosalina/source/main.c: isGlobalPort): through srv the
       request never came back, and the recorder hung in it (O3DS 2026-11-14 / 15: no line after the
       order was written; a start with the console in a game's memory mode stopped right here). One
       session at a time: loader holds it only while it loads a program. */
    Handle h = 0;
    Result rc = -1;
    for (u32 i = 0; i < 10 && R_FAILED(rc = svcConnectToPort(&h, "plg:ldr")); i++)
        svcSleepThread(20 * 1000 * 1000);
    if (R_FAILED(rc))
    {
        if (!g_plgQuiet)
            Log("plg:ldr: no session (rc %08lX)", (u32)rc);
        return -1;
    }
    u32 *cmd = getThreadCommandBuffer();
    int state = -1;
    if (set < 0)
    {
        cmd[0] = IPC_MakeHeader(2, 0, 0);   /* IsEnabled */
        if (R_SUCCEEDED(svcSendSyncRequest(h)) && R_SUCCEEDED((Result)cmd[1]))
            state = cmd[2] ? 1 : 0;
    }
    else
    {
        cmd[0] = IPC_MakeHeader(3, 1, 0);   /* SetState: Rosalina also saves its settings */
        cmd[1] = (u32)set;
        if (R_SUCCEEDED(svcSendSyncRequest(h)) && R_SUCCEEDED((Result)cmd[1]))
            state = set;
    }
    svcCloseHandle(h);
    return state;
}

/* The applet APT has in front (GetAppletManInfo): 0x101 HOME Menu, 0x300 the application; 0 not
   known. Back from HOME in a game with no launcher plugin of ours: Rosalina's plugin status word
   does not change there (it stays 0), so it cannot say that. */
/* The applet in front (0x101 HOME Menu, 0x300 the application), 0 when APT cannot say. APT:U often has
   no session left in HOME Menu (D0401834, O3DS 2026-12-04): APT:A (its own limit; Luma's sm does not
   check the service list), then a copy of an existing session. */
static u32 AptActiveApplet(void)
{
    static const char *const ports[2] = {"APT:A", "APT:U"};
    static bool failLogged;
    Handle h = 0;
    Result rc = -1;
    for (u32 i = 0; i < 2 && !h; i++)
        if (R_FAILED(rc = srvGetServiceHandle(&h, ports[i])))
            h = 0;
    for (u32 i = 0; i < 2 && !h; i++)
        h = StealSession(ports[i]);
    if (!h)
    {
        if (!failLogged)
            Log("APT: no session (rc %08lX): the applet in front is not known", (u32)rc);
        failLogged = true;
        return 0;
    }
    u32 *cmd = getThreadCommandBuffer();
    cmd[0] = IPC_MakeHeader(5, 1, 0);   /* GetAppletManInfo */
    cmd[1] = 0xFFFFFFFFu;               /* APTPOS_NONE */
    u32 active = 0;
    if (R_SUCCEEDED(svcSendSyncRequest(h)) && R_SUCCEEDED((Result)cmd[1]))
        active = cmd[5];
    svcCloseHandle(h);
    return active;
}

static bool SdFileExists(const char *path)
{
    Handle f = 0;
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, path), FS_OPEN_READ, 0)))
        return false;
    FSFILE_Close(f);
    return true;
}

static ScreenPick g_orderPick;   /* the last order read: its recording's screens (hotkey_top / _bottom) */

/* user_param.bin: 1 ours (*tidLow, *resume set), 0 none, -1 someone else's */
static int ReadUserParam(u32 *tidLow, bool *resume)
{
    Handle f = 0;
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, USER_PARAM_FS), FS_OPEN_READ, 0)))
        return 0;
    struct { u32 magic; PluginLoadParams p; } buf;
    u32 got = 0;
    const bool ok = R_SUCCEEDED(FSFILE_Read(f, &got, 0, &buf, sizeof(buf))) && got == sizeof(buf) &&
                    buf.magic == USER_PARAM_MAGIC && strcmp(buf.p.path, LAUNCH_3GX_FS) == 0;
    FSFILE_Close(f);
    if (ok && tidLow)
        *tidLow = buf.p.lowTitleId;
    if (ok && resume)
        *resume = buf.p.config[0] == ORDER_RESUME;
    g_orderPick = ok && buf.p.config[3] <= PICK_BOTTOM ? (ScreenPick)buf.p.config[3] : PICK_NONE;
    return ok ? 1 : -1;
}

/* The game has a 3GX plugin of the user's own: /luma/plugins/default.3gx, or a .3gx in
   /luma/plugins/<title id>/ (where Rosalina looks). Our launcher order would load our plugin
   instead of it (cheats, CTRPF menus, mods gone for that game): no order then, the recording
   runs in the light profile. Unsure (an SD error, a long folder): taken as yes.
   From the Yu edition (Yu08083/3ds-recorder, 2026-11-21). */
static bool GameHasPlugin(u64 tid)
{
    Handle h = 0;
    Result rc = FSUSER_OpenFile(&h, g_sd, fsMakePath(PATH_ASCII, "/luma/plugins/default.3gx"), FS_OPEN_READ, 0);
    if (R_SUCCEEDED(rc))
    {
        FSFILE_Close(h);
        return true;
    }
    if (R_SUMMARY(rc) != RS_NOTFOUND)
        return true;
    char path[48];
    snprintf(path, sizeof(path), "/luma/plugins/%016llX", tid);
    rc = FSUSER_OpenDirectory(&h, g_sd, fsMakePath(PATH_ASCII, path));
    if (R_FAILED(rc))
        return R_SUMMARY(rc) != RS_NOTFOUND;
    bool found = false;
    u32 scanned = 0, n = 0;
    FS_DirectoryEntry e;
    while (scanned < 32 && R_SUCCEEDED(rc = FSDIR_Read(h, &n, 1, &e)) && n)
    {
        scanned++;
        if ((e.attributes & FS_ATTRIBUTE_DIRECTORY) || e.name[0] == '.')
            continue;
        u32 len = 0;
        while (len < sizeof(e.name) / sizeof(e.name[0]) && e.name[len])
            len++;
        if (len > 4 && e.name[len - 4] == '.' && e.name[len - 3] == '3' && (e.name[len - 2] | 0x20) == 'g' &&
            (e.name[len - 1] | 0x20) == 'x')
        {
            found = true;
            break;
        }
    }
    FSDIR_Close(h);
    return found || R_FAILED(rc) || scanned == 32;
}

/* Started by the app right after it ended the older recorder (an update): that one may still be
   going away, its megabytes of SYSTEM memory being given back. Asking the kernel how much memory
   is free (svcGetSystemInfo) just then panicked it once (O3DS XL, the 1.5.0 update, 2026-11-21:
   pc FFF1C1D8 lr FFF14754, in the "memory mode" line). So nothing asks before no other process of
   this title is left, plus a moment for its memory (at most 3 s). Returns the ms waited. */
static u32 g_olderWaitMs;
static u32 OlderModuleGone(void)
{
    s64 own = 0;
    if (R_FAILED(svcGetProcessInfo(&own, CUR_PROCESS_HANDLE, 0x10001)) || !own)
        return 0;
    const u64 t0 = Ticks();
    bool seen = false;
    for (u32 round = 0; round < 60; round++)   /* 50 ms each */
    {
        u32 pids[64];
        s32 n = 0;
        bool older = false;
        if (R_SUCCEEDED(svcGetProcessList(&n, pids, 64)))
            for (s32 i = 0; i < n && !older; i++)
            {
                Handle h = 0;
                s64 tid = 0;
                if (pids[i] == g_ownPid || R_FAILED(svcOpenProcess(&h, pids[i])))
                    continue;
                older = R_SUCCEEDED(svcGetProcessInfo(&tid, h, 0x10001)) && tid == own;
                svcCloseHandle(h);
            }
        if (!older)
            break;
        seen = true;
        svcSleepThread(50 * 1000 * 1000);
    }
    if (seen)   /* gone from the list: a moment more for the kernel to take its memory back */
        svcSleepThread(300 * 1000 * 1000);
    return seen ? (u32)(TicksToUs64(Ticks() - t0) / 1000u) : 0;
}

/* The replay buffer ran with the normal memory profile and a recording takes over from it: its memory
   is back, but HOME Menu (or the game) may still hold some for a moment. The recording then started
   with the light profile (a 1 MB ring) and lost 321 frames of 1810 (Mario Kart 7, 0.3 s after the
   buffer and 4 s after HOME, O3DS 2026-11-23), while the next one a minute later had the normal one
   and lost none. Up to 1 s for SYSTEM memory to come back over LITE_BELOW; asked at most 3 times,
   0.5 s apart (asking for free memory while it changes is what panicked the kernel: FFF1C1D8). */
static void WaitMemoryBack(void)
{
    const u32 first = osGetMemRegionFree(MEMREGION_SYSTEM);
    if (first >= LITE_BELOW)
        return;
    u32 now = first, waited = 0;
    while (now < LITE_BELOW && waited < 1000)
    {
        svcSleepThread(500 * 1000 * 1000);
        waited += 500;
        now = osGetMemRegionFree(MEMREGION_SYSTEM);
    }
    Log("recording after the replay buffer: SYSTEM free %lu KB, waited %lu ms: %lu KB (%s profile)", first / KB, waited,
        now / KB, now >= LITE_BELOW ? "normal" : "still light");
}

/* At start: in which memory mode, whether the launcher plugin started us; removes our order.
   True: a recording ran when the game rebooted the console, so it goes on. */
static bool AfterReboot(void)
{
    const u32 mode = OS_KernelConfig->app_memtype;
    u32 tidLow = 0;
    bool resume = false;
    const int order = ReadUserParam(&tidLow, &resume);
    const ScreenPick pick = g_orderPick;
    /* started with the console: the game and its plugin come later, AfterPluginUp cleans up
       (EarlyLoader has already taken back an order for a game in the no-plugin list) */
    const bool keep = g_bootStart && mode != 0 && mode < 6 && order > 0;
    g_orderKept = keep;
    g_plgTid = order > 0 && mode != 0 && mode < 6 ? tidLow : 0;
    if (order > 0 && !keep)
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, USER_PARAM_FS));
    const bool weTurnedOn = !keep && SdFileExists(PLG_BY_US_FS);
    if (weTurnedOn && PluginLoader(0) == 0)   /* the record goes only once the loader is off */
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, PLG_BY_US_FS));
    /* Two kernel panics (Old 3DS, pc FFF1C1D8 in svcGetSystemInfo under osGetMemRegionFree, 2.0.2 and
       1.5.0, D1 2026-12-08/09) came right here, around a reboot. This line first, so the next dump says
       whether the query is what panics (the line before it is then the last one in recorder.log). */
    Log("memory mode %lu: asking the kernel for the free memory", mode);
    const u32 sysFree = osGetMemRegionFree(MEMREGION_SYSTEM), baseFree = osGetMemRegionFree(MEMREGION_BASE);
    Log("memory mode %lu (%s): APPLICATION %lu KB, SYSTEM free %lu KB of %lu KB, BASE free %lu KB; launcher order %s%s",
        mode, MemModeName(mode), OS_KernelConfig->memregion_sz[0] / KB, sysFree / KB,
        OS_KernelConfig->memregion_sz[1] / KB, baseFree / KB,
        keep ? "found, kept until the plugin is in the game" : order > 0 ? "found (started by the plugin?), removed" : order < 0 ? "of another program, left" : "none",
        weTurnedOn ? "; plugin loader turned off again" : "");
    if (order > 0)
        Log("launcher order was for title %08lX%s", tidLow, resume ? ": the recording goes on in 2 s" : "");
    /* only right after that game's reboot (an old order must not start a recording in another one) */
    resume = resume && order > 0 && mode != 0;
    if (resume)   /* the recording that game's start stopped goes on: nothing to explain in the app */
    {
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, STOPPED_FS));
        ScreensPick(pick);
    }
    return resume;
}

/* At 0x100 (not a power-off), before anything else: if a game that reboots the console into its
   memory mode is about to start, leave Rosalina the order to load the launcher plugin into it.
   Quick and without log lines: pm kills the recorder ~1.5 s after 0x100, and once a recording had
   been saved first the order was never written (O3DS 2026-11-08). No exheader read either: an Old
   3DS reboots before an application only when its memory mode differs from the current one, so an
   application title in the reboot parameters is such a game. LogGameOrder() tells afterwards. */
static struct {
    const char *skip;   /* why no order, NULL: written */
    Result rc;
    u64 tid;
    u32 done;
} g_order;

static void WriteGameOrder(bool wasRecording)
{
    memset(&g_order, 0, sizeof(g_order));
    s64 n3ds = 0;
    svcGetSystemInfo(&n3ds, 0x10000, 0x201);
    if (n3ds)
    {
        g_order.skip = "New 3DS: no reboot for such games";
        return;
    }
    Handle pm = StealSession("pm:app");
    if (!pm)
    {
        g_order.skip = "no pm:app session";
        return;
    }
    static u8 params[0x1000];
    *pmAppGetSessionHandle() = pm;
    g_order.rc = PMAPP_GetFIRMLaunchParams(params, sizeof(params));
    *pmAppGetSessionHandle() = 0;
    svcCloseHandle(pm);
    /* the title NS starts after the reboot: +0x508 on O3DS 2026-11-08; the first application id */
    for (u32 o = 0x500; R_SUCCEEDED(g_order.rc) && o < 0x540 && !g_order.tid; o += 8)
    {
        u64 v;
        memcpy(&v, params + o, 8);
        if ((u32)(v >> 32) == 0x00040000u && (u32)v != 0)
            g_order.tid = v;
    }
    if (!g_order.tid)
    {
        g_order.skip = "not into a game";
        return;
    }
    if (NoPlugin((u32)g_order.tid))
    {
        g_order.skip = "the game needs all of its memory: no-plugin list";
        return;
    }
    if (!SdFileExists(LAUNCH_3GX_FS))
    {
        g_order.skip = "no launcher plugin " LAUNCH_3GX_FS;
        return;
    }
    if (ReadUserParam(NULL, NULL) < 0)
    {
        g_order.skip = USER_PARAM_FS " belongs to another program";
        return;
    }
    if (GameHasPlugin(g_order.tid))
    {
        g_order.skip = "the game has its own plugin (kept; the recording runs in the light profile)";
        return;
    }
    struct { u32 magic; PluginLoadParams p; } buf;
    memset(&buf, 0, sizeof(buf));
    buf.magic = USER_PARAM_MAGIC;
    buf.p.noFlash = 1;
    /* PLG_STRATEGY_MODE3: the plugin's 2 MB come from the game's own region, not from SYSTEM.
       With the default (swap: SYSTEM, written to SD while HOME is open) Rosalina could not take them
       back when the game was closed from HOME and asked for a reboot (0xD86007F3, O3DS 2026-11-08). */
    buf.p.memoryStrategy = 1;
    buf.p.persistent = 0;
    buf.p.lowTitleId = (u32)g_order.tid;
    buf.p.config[0] = wasRecording ? ORDER_RESUME : 0;
    buf.p.config[1] = ORDER_OWNER;   /* MapPluginMemory maps only a plugin started by this order */
    buf.p.config[2] = (u32)g_order.tid;
    buf.p.config[3] = wasRecording ? (u32)g_pick : PICK_NONE;   /* AfterReboot */
    snprintf(buf.p.path, sizeof(buf.p.path), "%s", LAUNCH_3GX_FS);
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, "/luma/plugins"), 0);
    /* written whole to a file of ours first, then renamed: a power-off while writing leaves no
       half order for Rosalina (from the Yu edition) */
    const FS_Path tmp = fsMakePath(PATH_ASCII, ORDER_TMP_FS);
    FSUSER_DeleteFile(g_sd, tmp);
    Handle f = 0;
    g_order.rc = FSUSER_OpenFile(&f, g_sd, tmp, FS_OPEN_WRITE | FS_OPEN_CREATE, 0);
    if (R_SUCCEEDED(g_order.rc))
    {
        g_order.rc = FSFILE_Write(f, &g_order.done, 0, &buf, sizeof(buf), FS_WRITE_FLUSH);
        const Result closed = FSFILE_Close(f);
        if (R_SUCCEEDED(g_order.rc))
            g_order.rc = closed;
    }
    if (R_SUCCEEDED(g_order.rc) && g_order.done == sizeof(buf))
    {
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, USER_PARAM_FS));
        g_order.rc = FSUSER_RenameFile(g_sd, tmp, g_sd, fsMakePath(PATH_ASCII, USER_PARAM_FS));
    }
    if (R_FAILED(g_order.rc) || g_order.done != sizeof(buf))
    {
        FSUSER_DeleteFile(g_sd, tmp);
        g_order.skip = "writing failed";
    }
}

/* After the recording is saved: the log line, and the plugin loader on if it is off. */
static void LogGameOrder(bool wasRecording)
{
    if (g_order.skip)
    {
        Log("reboot: no launcher order (%s; title %016llX, rc %08lX)", g_order.skip, g_order.tid, g_order.rc);
        return;
    }
    Log("reboot into game %016llX: launcher order written%s", g_order.tid,
        wasRecording ? ", the recording goes on there" : "");
    Log("reboot: asking the plugin loader for its state");
    const int loader = PluginLoader(-1);
    if (loader == 0)
    {
        Handle f = 0;   /* the record first: pm can end the module right after the loader is on */
        if (R_SUCCEEDED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, PLG_BY_US_FS), FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
            FSFILE_Close(f);
        const int now = PluginLoader(1);
        if (now != 1)
            FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, PLG_BY_US_FS));
        Log("reboot: plugin loader was off, turned on: %s", now == 1 ? "ok" : "failed");
    }
    else
        Log("reboot: plugin loader %s", loader == 1 ? "on" : "state unknown");
}
