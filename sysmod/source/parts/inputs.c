/* main.c, part: the buttons (R3DI): HID and ir:rst.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ the buttons (R3DI) */

/*
 * The buttons, the Circle Pad and the touch screen go into the recording, for an overlay the
 * converters draw (codec/source/inputs.c). They come from the HID module's shared memory (hid:USER,
 * a session only while recording): its rings hold the last 8 pad readings (~4 ms apart) and touch
 * readings, so the main loop (2-20 ms) catches a quick tap. A sample is queued when the state
 * changes (the stick by 3 steps or more) and once a second anyway (a Replay clip shows the state
 * within a second of its start); the converter writes what is queued as R3DI records each round.
 */
#define HID_SHM_VA     0x10000000u
#define INPUT_Q        256u
#define INPUT_BEAT_US  1000000u
typedef struct {
    u32 us;
    R3dInputSample s;   /* dtMs filled when written */
} InputItem;
static Handle    g_hidSrv, g_hidMem;
static vu32     *g_hidShm;
static InputItem g_inQ[INPUT_Q];
static volatile u32 g_inHead, g_inTail;   /* main thread produces, converter / packer consumes */
static u32       g_inPadId, g_inBeatUs, g_inSamples, g_inRecords, g_inLost;
static R3dInputSample g_inLast;
static bool      g_inHave;
static Result    g_inRc;

static void HidClose(void)
{
    if (g_hidShm)
        svcUnmapMemoryBlock(g_hidMem, HID_SHM_VA);
    g_hidShm = NULL;
    if (g_hidMem)
        svcCloseHandle(g_hidMem);
    if (g_hidSrv)
        svcCloseHandle(g_hidSrv);
    g_hidMem = g_hidSrv = 0;
}

/* GetIPCHandles: the shared memory (mapped read-only) and five events (not used: closed). The session
   stays open while the shared memory is mapped, as any program's (libctru hidInit): it used to be
   closed right after the map, and a power-off with a recording running took the console down
   (hid, i2c, ptm: an imprecise abort or a kernel panic, O3DS 2026-11-23, 2 of 2) while it never
   did with the buttons off (0 of 4). hid:SPVR first, as libctru: its own sessions, so a game
   started later still gets one of hid:USER's few. */
static const char *g_hidName = "";
static Result HidOpen(void)
{
    g_hidName = "hid:SPVR";
    Result rc = srvGetServiceHandle(&g_hidSrv, g_hidName);
    if (R_FAILED(rc))
    {
        g_hidName = "hid:USER";
        rc = srvGetServiceHandle(&g_hidSrv, g_hidName);
    }
    if (R_FAILED(rc))
    {
        g_hidSrv = 0;
        return rc;
    }
    u32 *cmd = getThreadCommandBuffer();
    cmd[0] = IPC_MakeHeader(0xA, 0, 0);
    rc = svcSendSyncRequest(g_hidSrv);
    if (R_SUCCEEDED(rc))
        rc = (Result)cmd[1];
    if (R_SUCCEEDED(rc))
    {
        g_hidMem = cmd[3];
        for (u32 i = 4; i <= 8; i++)
            if (cmd[i])
                svcCloseHandle(cmd[i]);
        rc = svcMapMemoryBlock(g_hidMem, HID_SHM_VA, MEMPERM_READ, MEMPERM_DONTCARE);
        if (R_SUCCEEDED(rc))
            g_hidShm = (vu32 *)HID_SHM_VA;
    }
    if (R_FAILED(rc))
        HidClose();
    return rc;
}

#include "ir_watch.h"
static IrWatch g_irWatch;
static IrAsked g_irAsked;
static u32 g_irPid;
static u64 g_irTid;

/* New 3DS ZL and ZR live in ir:rst shared memory, not in PAD.
   Only configured hotkeys require this mapping.
   No ir:rst session is kept: the port takes 2 sessions (3dbrew IR Services, 8.0.0+), and one held here
   made HOME Menu wait for ir:rst forever (2.0.1: HOME froze the console with ZL / ZR in a hotkey, the
   app or a game holding the other one). A session is opened only for one request (GetHandles, then the
   shared memory stays mapped; Initialize; Shutdown) and closed at once; a full port fails at once
   (srvSetBlockingPolicy) and the request waits for a later turn. */
#define IRRST_SHM_VA   0x10010000u
#define IRRST_OPEN_TRIES 24u   /* ir:rst not there yet (an early start): tried again every 5 s, this often */
#define IRRST_LOG_MAX  10u     /* "still while a game runs" lines per start (one per game) */
#define IRRST_PORT_FULL 0xD0401834u   /* srv: the port has no free session (the blocking policy) */
static Handle g_irMem;
static vu32  *g_irShm;
static u32    g_irOpenTries;
static u64    g_irOpenAt;    /* osGetTime() of the last try */
static bool   g_irInitByUs;  /* our Initialize answered OK (it is not undone while a game runs) */
static u32    g_irSeen;      /* ZL / ZR seen held, for the log */
static u32    g_irFull;      /* requests put off: the port was full, for the log */

/* One ir:rst request on a session of its own, closed again at once: cmd[0..n] in, cmd[1] the result.
   A full port is not waited for (IRRST_PORT_FULL back). out: a handle the answer carries (GetHandles). */
static Result IrrstRequest(u32 header, u32 a1, u32 a2, Handle *out, Handle *out2)
{
    Handle h = 0;
    Result rc = srvGetServiceHandle(&h, "ir:rst");
    if (R_FAILED(rc))
    {
        if ((u32)rc == IRRST_PORT_FULL)
            g_irFull++;
        return rc;
    }
    u32 *cmd = getThreadCommandBuffer();
    cmd[0] = header;
    cmd[1] = a1;
    cmd[2] = a2;
    rc = svcSendSyncRequest(h);
    if (R_SUCCEEDED(rc))
        rc = (Result)cmd[1];
    if (out)
        *out = R_SUCCEEDED(rc) ? cmd[3] : 0;
    if (out2)
        *out2 = R_SUCCEEDED(rc) ? cmd[4] : 0;
    svcCloseHandle(h);
    return rc;
}

static u32 ApplicationPid(void);
static u64 ApplicationTid(void);

static u32 g_irHeldPid;   /* the game our Initialize was made in and still holds, 0: none */
static void IrTryEnd(void);
static void IrrstClose(void)
{
    if (!g_shutdownSeen)
        IrTryEnd();
    if (g_irShm)
    {
        /* IRRST:Shutdown, as libctru irrstExit: our Initialize undone, but only with no game running
           (it may use the C-stick through the same ir:rst: a Shutdown would stop it there) */
        const u32 pid = g_irInitByUs ? ApplicationPid() : 0;
        const bool app = pid && pid != g_irHeldPid;   /* (started by us in this very game: taken back) */
        Result rc = 0;
        if (g_irInitByUs && !app)
            rc = IrrstRequest(IPC_MakeHeader(0x3, 0, 0), 0, 0, NULL, NULL);
        Log("ZL/ZR: ir:rst closed (%s, %08lX; port full %lu times)", !g_irInitByUs ? "not initialized by us" : app ? "a game runs: left initialized" : "shut down",
            rc, g_irFull);
        svcUnmapMemoryBlock(g_irMem, IRRST_SHM_VA);
    }
    g_irShm = NULL;
    g_irWatch = (IrWatch){0};
    g_irSeen = 0;
    g_irInitByUs = false;
    g_irHeldPid = 0;
    if (g_irMem)
        svcCloseHandle(g_irMem);
    g_irMem = 0;
}

static Result IrrstInitialize(void);

/* Do not initialize on open. First watch for an existing stream. */
static void IrrstOpen(void)
{
    if (g_irShm || g_irOpenTries >= IRRST_OPEN_TRIES)
        return;
    const u64 now = osGetTime();
    if (g_irOpenTries && now - g_irOpenAt < 5000)
        return;
    g_irOpenAt = now;
    if (g_irOpenTries++ == 0)
    {
        s64 n3ds = 0;
        svcGetSystemInfo(&n3ds, 0x10000, 0x201);
        if (!n3ds)
        {
            g_irOpenTries = IRRST_OPEN_TRIES;   /* Old 3DS: never */
            return;
        }
    }
    bool registered = false;
    Result rc = srvIsServiceRegistered(&registered, "ir:rst");
    if (R_SUCCEEDED(rc) && !registered)
        rc = -1;   /* not yet */
    Handle ev = 0;
    if (R_SUCCEEDED(rc))
        rc = IrrstRequest(IPC_MakeHeader(0x1, 0, 0), 0, 0, &g_irMem, &ev);   /* IRRST:GetHandles */
    if ((u32)rc == IRRST_PORT_FULL && g_irOpenTries > 1)
        g_irOpenTries--;   /* taken by others now (a game and HOME Menu): not a failure, tried again in 5 s */
    if (ev)
        svcCloseHandle(ev);   /* the update event: not used */
    if (R_SUCCEEDED(rc))
    {
        rc = svcMapMemoryBlock(g_irMem, IRRST_SHM_VA, MEMPERM_READ, MEMPERM_DONTCARE);
        if (R_SUCCEEDED(rc))
            g_irShm = (vu32 *)IRRST_SHM_VA;
    }
    const bool full = (u32)rc == IRRST_PORT_FULL;
    static bool fullLogged;
    if (g_irShm || (full ? !fullLogged : g_irOpenTries == 1 || g_irOpenTries >= IRRST_OPEN_TRIES))
        Log("ZL/ZR: ir:rst %s (%08lX, try %lu)%s", g_irShm ? "shared memory mapped, no session kept" : "not open", rc, g_irOpenTries,
            !g_irShm && g_irOpenTries >= IRRST_OPEN_TRIES ? ": given up, no ZL / ZR until a restart" : "");
    fullLogged |= full;
    if (!g_irShm)
        IrrstClose();
}

static bool IrrstWanted(void) { return ((g_cfg.hotkey | g_cfg.topKey | g_cfg.bottomKey | g_cfg.saveKey | (g_cfg.shots ? g_cfg.shotKey : 0)) & (KEY_ZL | KEY_ZR)) != 0; }

/* Each main-loop turn: open while a hotkey has ZL / ZR; closed again when none has any more (the
   settings changed), and may open again later. */
static void IrrstTick(void)
{
    if (IrrstWanted())
        IrrstOpen();
    else if (g_irShm || g_irOpenTries)
    {
        IrrstClose();
        g_irOpenTries = 0;
    }
}

/* IRRST:Initialize (10 ms, no raw C-stick), as libctru irrstInit: the entries are updated then */
static Result IrrstInitialize(void)
{
    return IrrstRequest(IPC_MakeHeader(0x2, 2, 0), 10, 0, NULL, NULL);
}

/* A request inside a game is written down first (REC_PATH_IR_TRY: the titles, 8 bytes each) and
   crossed out after 60 good seconds, or when the game ends. A title still there at the next start
   crashed or was powered off right after it: never tried in that title again. */
#define IR_TRY_MS   60000u
#define IR_UNDO_MS   2000u   /* entries still this long after our Initialize: taken back */
static u64  g_irBad[16];
static u32  g_irBadN;
static u64  g_irTryTid, g_irTryAt;   /* the request under way, 0: none */
static bool g_irTryUndo;

static bool IrTryWrite(u64 tid)
{
    const FS_Path p = fsMakePath(PATH_ASCII, REC_PATH_IR_TRY);
    u64 all[17];
    u32 n = g_irBadN, done = 0;
    memcpy(all, g_irBad, n * sizeof(u64));
    if (tid)
        all[n++] = tid;
    FSUSER_DeleteFile(g_sd, p);
    if (!n)
        return true;
    Handle f = 0;
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
        return false;
    const Result rc = FSFILE_Write(f, &done, 0, all, n * sizeof(u64), FS_WRITE_FLUSH);
    return R_SUCCEEDED(FSFILE_Close(f)) && R_SUCCEEDED(rc) && done == n * sizeof(u64);
}

static bool IrBlocked(u64 tid)
{
    static bool loaded;
    if (!loaded)
    {
        loaded = true;
        Handle f = 0;
        u32 got = 0;
        if (R_SUCCEEDED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, REC_PATH_IR_TRY), FS_OPEN_READ, 0)))
        {
            if (R_FAILED(FSFILE_Read(f, &got, 0, g_irBad, sizeof(g_irBad))))
                got = 0;
            FSFILE_Close(f);
        }
        g_irBadN = got / sizeof(u64);
    }
    if (g_irBadN >= sizeof(g_irBad) / sizeof(g_irBad[0]))
        return true;   /* the list is full: this console does not take it well at all */
    for (u32 i = 0; i < g_irBadN; i++)
        if (g_irBad[i] == tid)
            return true;
    return false;
}

static void IrTryEnd(void)
{
    if (g_irTryTid)
        IrTryWrite(0);
    g_irTryTid = 0;
}

/* Whether a program has ir:USER open: the Circle Pad Pro's service, through which such games read a
   New 3DS's C-stick. It and ir:rst shut each other out (3dbrew), and every exheader looked at lists
   it, used or not, so the open session is what tells. Luma's list of sessions by name, under its own
   lock; not PROCESSOP_GET_ALL_HANDLES, which walks a running game's handles without one. Any answer
   but "none" counts as open. */
#define IR_NO_SESSION 0x09401BFEu
static bool IrUserOpen(void)
{
    Handle h = 0;
    const Result rc = svcControlService(0 /* steal client session: a copy */, &h, "ir:USER");
    if (R_SUCCEEDED(rc) && h)
        svcCloseHandle(h);
    return (u32)rc != IR_NO_SESSION;
}

/* While our Initialize holds in a game: four times a second, and when the game opens ir:USER ours is taken
   back at once and the title noted, never to be tried again. */
static void IrYieldTick(u64 now)
{
    static u64 at;
    static u64 noteTid;
    if (noteTid && !g_shutdownSeen && (!g_recording || g_replay))   /* no card work during a recording */
    {
        if (g_irBadN < sizeof(g_irBad) / sizeof(g_irBad[0]))
            g_irBad[g_irBadN++] = noteTid;
        noteTid = 0;
        g_irTryTid = 0;
        IrTryWrite(0);
    }
    if (!g_irHeldPid)
        return;
    if (g_irHeldPid != g_irWatch.pid)
    {
        g_irHeldPid = 0;   /* the game has ended */
        return;
    }
    if (g_shutdownSeen || now - at < 250)
        return;
    at = now;
    if (!IrUserOpen())
        return;
    const Result rc = IrrstRequest(IPC_MakeHeader(0x3, 0, 0), 0, 0, NULL, NULL);
    if ((u32)rc == IRRST_PORT_FULL)
        return;   /* again in 250 ms */
    Log("ZL/ZR: %016llX opens ir:USER: our Initialize taken back (%08lX), never tried there again", (unsigned long long)g_irTid, (u32)rc);
    g_irInitByUs = false;
    g_irHeldPid = 0;
    g_irTryUndo = false;
    noteTid = g_irTid;
}

/* Each turn while a request in a game is under way. */
static void IrTryTick(u64 now)
{
    if (!g_irTryTid)
        return;
    if (g_irTryUndo && now - g_irTryAt >= IR_UNDO_MS)
    {
        g_irTryUndo = false;
        if (!g_irWatch.live && ApplicationPid() == g_irWatch.pid)
        {
            const Result rc = IrrstRequest(IPC_MakeHeader(0x3, 0, 0), 0, 0, NULL, NULL);
            g_irInitByUs = false;
            g_irHeldPid = 0;
            ir_asked(&g_irAsked, g_irTryTid, IR_ASK_MAX);
            Log("ZL/ZR: still no entries in %016llX: our Initialize taken back (%08lX), no ZL / ZR there", g_irTryTid, (u32)rc);
        }
    }
    if ((g_irTid != g_irTryTid || now - g_irTryAt >= IR_TRY_MS) && !g_shutdownSeen && (!g_recording || g_replay))
        IrTryEnd();
}

/* The app or a previous game can stop ir:rst on exit (ir_may_start: when it is started again). */
static void IrrstKeepAlive(u64 now, bool quiet)
{
    static u32 logged, loggedPid;
    /* Reuse ProcessWatch's snapshots. Verify the target once just
       before an IPC, never rescan every process on every idle poll. */
    const u32 pid = g_irWatch.pid;
    const u64 tid = g_irTid;
    const bool wrong = pid && g_cfg.zlzrInGames && IrBlocked(tid);
    const bool noUse = pid && ir_no_use(&g_irAsked, tid);
    const bool blocked = wrong || noUse;
    if (pid && pid != loggedPid && logged < IRRST_LOG_MAX) {
        ++logged;
        loggedPid = pid;
        Log("ZL/ZR: ir:rst entries still while %016llX runs (%s)", (unsigned long long)tid,
            !g_cfg.zlzrInGames ? "no ZL / ZR there" : wrong ? "a request there went wrong before: left alone" :
            noUse ? "a request there did not help: not asked again" :
            g_irWatch.owned ? "stopped in the game: left alone" : "one request after 15 s");
    }
    if (pid && !g_cfg.zlzrInGames)   /* a game's own input is never touched (config: zlzr_in_games) */
        return;
    /* no card work for it during a recording */
    if (pid && g_recording && !g_replay)
        return;
    if (!ir_may_start(&g_irWatch, now, tid, quiet, blocked) ||
        ApplicationPid() != pid || g_irShm[0] != g_irWatch.tick)
        return;
    if (pid && IrUserOpen()) {
        ++g_irWatch.attempts;
        Log("ZL/ZR: ir:USER is open in %016llX: left alone, no ZL / ZR there", (unsigned long long)tid);
        return;
    }
    if (pid && !IrTryWrite(tid)) {
        ++g_irWatch.attempts;   /* not written down: not tried */
        IrTryWrite(0);
        return;
    }
    const Result rc = IrrstInitialize();
    if ((u32)rc == IRRST_PORT_FULL) ++g_irWatch.full;
    else ++g_irWatch.attempts;
    if (R_SUCCEEDED(rc)) g_irInitByUs = true;
    if (pid) {
        if ((u32)rc != IRRST_PORT_FULL)   /* (put off, not asked) */
            ir_asked(&g_irAsked, tid, 1);
        g_irTryTid = tid;
        g_irTryAt = now;
        g_irTryUndo = R_SUCCEEDED(rc);
        g_irHeldPid = R_SUCCEEDED(rc) ? pid : 0;
        if (R_FAILED(rc))
            IrTryEnd();
    }
    Log("ZL/ZR: recovery title=%016llX rc=%08lX try=%lu full=%lu",
        (unsigned long long)tid, (u32)rc, (u32)g_irWatch.attempts, (u32)g_irWatch.full);
}

static u32 IrrstKeys(bool quiet)
{
    if (!g_irShm) return 0;
    const u64 now = Ticks() / (SYSCLOCK_ARM11 / 1000u);
    ir_app(&g_irWatch, now, g_irPid);
    IrYieldTick(now);
    IrTryTick(now);
    const bool wasLive = g_irWatch.live;
    if (!ir_sample(&g_irWatch, now, g_irShm[0])) {
        if (!quiet && ir_check_due(&g_irWatch, now)) IrrstKeepAlive(now, quiet);
        return 0;
    }
    if (!wasLive && g_irWatch.notices < IRRST_LOG_MAX) {
        ++g_irWatch.notices;
        if (!g_irWatch.attempts && !g_irSeen)
            Log("ZL/ZR: ir:rst entries moving");
        else if (g_irWatch.attempts)
            Log("ZL/ZR: ir:rst entries moving after recovery");
        if (g_irWatch.pid && g_irWatch.attempts && !quiet)   /* (quiet: HOME Menu or the app moves them) */
            ir_asked(&g_irAsked, g_irTid, 0);
    }
    if (!wasLive) {
        if (!g_irWatch.pid) g_irWatch.attempts = 0;
        g_irWatch.full = 0;
    }
    u32 id = g_irShm[4];
    if (id > 7)
        return 0;
    if (id == 0)
    {   /* the ticks of the latest and the one before: equal or negative, nothing written yet */
        const s64 t0 = (s64)((u64)g_irShm[0] | (u64)g_irShm[1] << 32);
        const s64 t1 = (s64)((u64)g_irShm[2] | (u64)g_irShm[3] << 32);
        if (t0 == t1 || t0 < 0 || t1 < 0)
            return 0;
    }
    const u32 k = ir_filter(&g_irWatch, g_irShm[6 + id * 4] & (KEY_ZL | KEY_ZR));
    if (k & ~g_irSeen)
    {
        g_irSeen |= k;
        Log("ZL/ZR: %s seen held", k == (KEY_ZL | KEY_ZR) ? "ZL+ZR" : (k & KEY_ZL) ? "ZL" : "ZR");
    }
    return k;
}

/* Recording start: the buttons on (inputs=on) when the HID shared memory is there. */
static void InputStart(bool on)
{
    g_inOn = false;
    g_inHead = g_inTail = 0;
    g_inPadId = 8;
    g_inBeatUs = 0;
    g_inSamples = g_inRecords = g_inLost = 0;
    g_inHave = false;
    g_inRc = 0;
    if (!on)
        return;
    if (!g_hidShm)
        g_inRc = HidOpen();
    g_inOn = g_hidShm != NULL;
}

static s8 StickAxis(s16 raw)
{
    if (raw > -8 && raw < 8)
        return 0;   /* the stick at rest wanders a little */
    s32 v = raw * 127 / 150;
    return (s8)(v > 127 ? 127 : v < -127 ? -127 : v);
}

static bool InputChanged(const R3dInputSample *a, const R3dInputSample *b)
{
    const int dx = a->cx - b->cx, dy = a->cy - b->cy;
    return a->keys != b->keys || a->tx != b->tx || a->ty != b->ty || dx > 2 || dx < -2 || dy > 2 || dy < -2 ||
           (a->cx == 0) != (b->cx == 0) || (a->cy == 0) != (b->cy == 0);
}

#if REC_OLD30 == 2
/* Never acquire a HID session or keep a mapping alive for diagnostics.
   With no mapping HOME measures the D-pad only. */
static bool HomeStick(void)
{
    if (!g_cfg.inputs || !g_hidShm) return false;
    const u32 i = g_hidShm[4];
    if (i > 7) return false;
    const u32 cp = g_hidShm[13 + 4 * i];
    const s16 x = (s16)cp, y = (s16)(cp >> 16);
    return x > 40 || x < -40 || y > 40 || y < -40;
}
#endif

/* Main thread, every loop while recording: the pad readings since the last poll. */
static void InputPoll(void)
{
    const vu32 *m = g_hidShm;
    const u32 id = m[4];
    if (id > 7)
        return;
    const u32 nowUs = TicksToUs(Ticks() - g_recStartTick);
    const u32 n = g_inPadId > 7 ? 1u : (id - g_inPadId) & 7u;
    g_inPadId = id;
    /* the touch ring: x, y and whether it is touched (not a bit of the pad's buttons: no touch was
       ever recorded that way, O3DS 2026-11-22) */
    const u32 tid = m[42 + 4];
    const u32 touch = tid < 8 ? m[42 + 8 + tid * 2] : 0;
    const bool touched = tid < 8 && (m[42 + 8 + tid * 2 + 1] & 1u);
    const bool beat = nowUs - g_inBeatUs >= INPUT_BEAT_US;
    for (u32 k = 0; k < (n ? n : beat ? 1u : 0u); k++)
    {
        const u32 e = (id - (n ? n - 1 - k : 0)) & 7u;
        const u32 keys = m[10 + e * 4], cp = m[10 + e * 4 + 3];
        R3dInputSample smp = {0, (u16)(keys & 0xFFFu), StickAxis((s16)(cp & 0xFFFFu)), StickAxis((s16)(cp >> 16)),
                              R3D_TOUCH_NONE, R3D_TOUCH_NONE};
        if (touched)
        {
            const u32 x = touch & 0xFFFFu, y = touch >> 16;
            if (x < 320 && y < 240)
                smp.tx = (u8)(x / 2), smp.ty = (u8)y;
        }
        if (g_inHave && !InputChanged(&smp, &g_inLast) && !(beat && k + 1 == (n ? n : 1u)))
            continue;
        const u32 head = g_inHead;
        if (head - __atomic_load_n(&g_inTail, __ATOMIC_ACQUIRE) >= INPUT_Q)
        {
            g_inLost++;
            continue;
        }
        const u32 back = (n ? n - 1 - k : 0) * 4000u;   /* the readings come ~4 ms apart */
        u32 us = nowUs > back ? nowUs - back : 0;
        if (g_inHave && (s32)(us - g_inBeatUs) < 0 && g_inSamples)
            us = g_inBeatUs;   /* never before the sample queued last */
        g_inQ[head % INPUT_Q] = (InputItem){us, smp};
        __atomic_store_n(&g_inHead, head + 1, __ATOMIC_RELEASE);
#if REC_OLD30 == 2
        if ((g_mapPlay || g_idleProbe || g_captureBudget.metro) && (touched || (g_inHave && smp.keys != g_inLast.keys)))
            g_inputUntil = nowUs + 240000u;
#endif
        g_inLast = smp;
        g_inHave = true;
        g_inBeatUs = us;
        g_inSamples++;
    }
}

/* Converter / packer (inside DrainAudio): the queued samples into the ring, R3D_INPUT_MAX a record. */
static void DrainInputs(void)
{
    for (;;)
    {
        const u32 tail = g_inTail, head = __atomic_load_n(&g_inHead, __ATOMIC_ACQUIRE);
        u32 n = head - tail;
        if (!n)
            return;
        if (n > R3D_INPUT_MAX)
            n = R3D_INPUT_MAX;
        const u32 first = g_inQ[tail % INPUT_Q].us;
        u32 k = 1;   /* a record spans at most 65 s (dtMs) */
        while (k < n && g_inQ[(tail + k) % INPUT_Q].us - first < 65000000u)
            k++;
        n = k;
        const u32 stored = (n * sizeof(R3dInputSample) + 15u) & ~15u;
        u32 adv = 0;
        R3dRecHeader *h = RingReserve(stored, &adv);
        if (h)
        {
            R3dInputSample *o = (R3dInputSample *)(h + 1);
            for (u32 i = 0; i < n; i++)
            {
                const InputItem *it = &g_inQ[(tail + i) % INPUT_Q];
                o[i] = it->s;
                o[i].dtMs = (u16)((it->us - first) / 1000u);
            }
            memset((u8 *)o + n * sizeof(R3dInputSample), 0, stored - n * sizeof(R3dInputSample));
            h->magic = R3D_MAGIC_INPUT;
            h->len = stored;
            h->timeUs = first;
            NoteEnd(g_inQ[(tail + n - 1u) % INPUT_Q].us);
            h->screen = R3D_STREAM_INPUT;
            h->srcFormat = 0;
            h->cols = (u16)n;
            RingCommit(adv);
            g_inRecords++;
        }
        else
            g_inLost += n;
        __atomic_store_n(&g_inTail, tail + n, __ATOMIC_RELEASE);
    }
}
