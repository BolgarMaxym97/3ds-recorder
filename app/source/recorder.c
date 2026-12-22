#include "recorder.h"
#include "recfile.h"

#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "../../sysmod/source/shared.h"
#include "../../sysmod/source/autostart.h"
#include "shared_addr.h"
#include "stats.h"
#include "beat_core.h"
#include "logq_core.h"

Result svcControlService(u32 op, ...);
Result svcMapProcessMemoryEx(Handle dstProcess, u32 destAddress, Handle srcProcess, u32 srcAddress, u32 size, u32 flags);
Result svcUnmapProcessMemoryEx(Handle process, u32 destAddress, u32 size);

#define MAP_VA 0x0E000000u

static FS_Archive g_sd;

static LightLock g_logLock;   /* the UI, server and conversion threads all log */
static LightLock g_logFileLock;   /* one writer of app.log at a time (app_log_flush) */
static LightLock g_mapLock;   /* MAP_VA is one page: one thread maps the module's shared page at a time */
static char g_about[256];

void recorder_init(FS_Archive sd)
{
    g_sd = sd;
    LightLock_Init(&g_logLock);
    LightLock_Init(&g_logFileLock);
    LightLock_Init(&g_mapLock);
}
FS_Archive recorder_archive(void) { return g_sd; }

static volatile bool g_logOff;   /* uninstall: app.log is gone and must not come back */

/* app.log goes through a queue in RAM (logq_core.h) and a log thread writes it: a line costs the UI
   a copy, never a wait for the SD card. g_logFileLock: one writer of the file at a time (the thread,
   app_log_flush, the uninstall). Before the thread runs and after it stops, lines go straight to
   the file as before. */
#define LOG_QUEUE (16 * 1024)
#define LOG_TICK_NS (250ull * 1000 * 1000)
static char g_logQBuf[LOG_QUEUE], g_logOut[LOG_QUEUE];
static LogQ g_logQ;
static Thread g_logThread;
static LightEvent g_logWake;
static volatile bool g_logQuit;

static void LogWrite(const char *text, size_t n)
{
    FILE *f = fopen(REC_APP_LOG, "a");
    if (!f)
        return;
    fwrite(text, 1, n, f);
    fclose(f);
}

static size_t LogStamp(char *out, size_t cap)
{
    const time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm); /* the console clock is local time */
    const int n = snprintf(out, cap, "[%04d-%02d-%02d %02d:%02d:%02d.%03u] ", tm.tm_year + 1900, tm.tm_mon + 1,
                           tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, (unsigned)(osGetTime() % 1000));
    return n < 0 ? 0 : (size_t)n < cap ? (size_t)n : cap - 1;
}

void app_log(const char *fmt, ...)
{
    char line[640];
    size_t n = LogStamp(line, sizeof(line));
    va_list ap;
    va_start(ap, fmt);
    const int m = vsnprintf(line + n, sizeof(line) - n - 1, fmt, ap);
    va_end(ap);
    if (m > 0)
        n += (size_t)m < sizeof(line) - n - 1 ? (size_t)m : sizeof(line) - n - 2;
    line[n++] = '\n';
    LightLock_Lock(&g_logLock);
    if (g_logOff) { /* under the lock: a line being written finishes before app.log goes */
        LightLock_Unlock(&g_logLock);
        return;
    }
    if (!g_logThread) {
        LogWrite(line, n);
        LightLock_Unlock(&g_logLock);
        return;
    }
    logq_push(&g_logQ, line, (uint32_t)n);
    const bool urgent = logq_urgent(&g_logQ);
    LightLock_Unlock(&g_logLock);
    if (urgent)
        LightEvent_Signal(&g_logWake);
}

void app_log_flush(void)
{
    LightLock_Lock(&g_logFileLock);
    uint32_t lost = 0;
    LightLock_Lock(&g_logLock);
    const uint32_t n = logq_take(&g_logQ, g_logOut, &lost);
    const bool off = g_logOff;
    LightLock_Unlock(&g_logLock);
    if (!off && (n || lost)) {
        if (n)
            LogWrite(g_logOut, n);
        if (lost) {   /* the queue was full: the card did not take the lines as fast as they came */
            char note[96];
            const size_t k = LogStamp(note, sizeof(note));
            snprintf(note + k, sizeof(note) - k, "app.log: %lu lines lost (the queue was full)\n", (unsigned long)lost);
            LogWrite(note, strlen(note));
        }
    }
    LightLock_Unlock(&g_logFileLock);
}

static void LogMain(void *arg)
{
    (void)arg;
    while (!g_logQuit) {
        LightEvent_WaitTimeout(&g_logWake, LOG_TICK_NS);
        app_log_flush();
    }
}

static void LogThreadStart(void)
{
    logq_init(&g_logQ, g_logQBuf, sizeof(g_logQBuf));
    LightEvent_Init(&g_logWake, RESET_ONESHOT);
    g_logQuit = false;
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    /* just below the UI: it waits on the card most of the time; at the lowest priority a busy
       conversion on the same core would starve it and the queue would fill */
    Thread t = threadCreate(LogMain, NULL, 8 * 1024, prio + 1 > 0x3F ? 0x3F : prio + 1, -2, false);
    LightLock_Lock(&g_logLock);
    g_logThread = t;
    LightLock_Unlock(&g_logLock);
}

void app_log_stop(void)
{
    if (!g_logThread)
        return;
    g_logQuit = true;
    LightEvent_Signal(&g_logWake);
    threadJoin(g_logThread, U64_MAX);
    threadFree(g_logThread);
    app_log_flush();
    LightLock_Lock(&g_logLock);
    g_logThread = NULL;   /* from here on, straight to the file */
    LightLock_Unlock(&g_logLock);
    app_log_flush();      /* a line queued between the two */
}

/* Uninstall: app.log goes, and nothing may write it again (or the folder stays). */
static void LogOff(bool off)
{
    LightLock_Lock(&g_logFileLock);   /* a write by the log thread finishes first */
    LightLock_Lock(&g_logLock);
    g_logOff = off;
    if (off)
        g_logQ.len = g_logQ.lost = 0;
    LightLock_Unlock(&g_logLock);
    LightLock_Unlock(&g_logFileLock);
}

const char *app_about(void) { return g_about; }

static AppConsole g_console;
const AppConsole *app_console(void) { return &g_console; }

void app_log_start(void)
{
    struct stat st;
    if (stat(REC_APP_LOG, &st) == 0 && st.st_size > REC_LOG_MAX) { /* the previous part is kept once */
        remove(REC_APP_LOG_OLD);
        rename(REC_APP_LOG, REC_APP_LOG_OLD);
    }
    u8 model = 0xFF, region = 0xFF, lang = 0xFF;
    if (R_SUCCEEDED(cfguInit())) {
        CFGU_GetSystemModel(&model);
        CFGU_SecureInfoGetRegion(&region);
        CFGU_GetSystemLanguage(&lang);
        cfguExit();
    }
    static const char *const langs[] = {"ja", "en", "fr", "de", "it", "es", "zh", "ko", "nl", "pt", "ru", "tw"};
    static const char *const models[] = {"Old 3DS", "Old 3DS XL", "New 3DS", "Old 2DS", "New 3DS XL", "New 2DS XL"};
    static const char *const regions[] = {"JPN", "USA", "EUR", "AUS", "CHN", "KOR", "TWN"};
    const u32 luma = recorder_luma_version(), kv = osGetKernelVersion(), fv = osGetFirmVersion();
    extern u32 __ctru_heap_size;
    snprintf(g_about, sizeof(g_about),
             "app %s%s%s (%s) | %s (model %u) | %s, system language %s | Luma %lu.%lu.%lu | kernel %lu.%lu-%lu, firm %lu.%lu-%lu | "
             "heap %lu KB, linear free %lu KB",
             APP_VERSION, APP_CHANNEL[0] ? " " : "", APP_CHANNEL, envIsHomebrew() ? "3dsx" : "cia", model < 6 ? models[model] : "unknown model",
             (unsigned)model, region < 7 ? regions[region] : "unknown region", lang < 12 ? langs[lang] : "unknown",
             (unsigned long)(luma >> 16),
             (unsigned long)(luma >> 8 & 0xFF), (unsigned long)(luma & 0xFF), (unsigned long)GET_VERSION_MAJOR(kv),
             (unsigned long)GET_VERSION_MINOR(kv), (unsigned long)GET_VERSION_REVISION(kv),
             (unsigned long)GET_VERSION_MAJOR(fv), (unsigned long)GET_VERSION_MINOR(fv),
             (unsigned long)GET_VERSION_REVISION(fv), (unsigned long)(__ctru_heap_size / 1024),
             (unsigned long)(linearSpaceFree() / 1024));
    snprintf(g_console.model, sizeof(g_console.model), "%s", model < 6 ? models[model] : "unknown");
    snprintf(g_console.region, sizeof(g_console.region), "%s", region < 7 ? regions[region] : "unknown");
    snprintf(g_console.sysLang, sizeof(g_console.sysLang), "%s", lang < 12 ? langs[lang] : "");
    g_console.sysLangId = lang < 12 ? lang : -1;
    snprintf(g_console.luma, sizeof(g_console.luma), "%lu.%lu.%lu", (unsigned long)(luma >> 16),
             (unsigned long)(luma >> 8 & 0xFF), (unsigned long)(luma & 0xFF));
    snprintf(g_console.kernel, sizeof(g_console.kernel), "%lu.%lu-%lu", (unsigned long)GET_VERSION_MAJOR(kv),
             (unsigned long)GET_VERSION_MINOR(kv), (unsigned long)GET_VERSION_REVISION(kv));
    s64 mhz = 0, l2 = 0; /* New 3DS only (Luma): did the speed-up take? */
    if (R_SUCCEEDED(svcGetSystemInfo(&mhz, 0x10001, 0)) && R_SUCCEEDED(svcGetSystemInfo(&l2, 0x10001, 2))) {
        const size_t n = strlen(g_about);
        snprintf(g_about + n, sizeof(g_about) - n, " | %lld MHz, L2 %s", (long long)mhz, l2 ? "on" : "off");
    }
    LogThreadStart();
    app_log("=== app start: %s", g_about);
}

/* ------------------------------------------------------------------ module process */

static Handle OpenModule(void)
{
    u32 pids[64];
    s32 n = 0;
    if (R_FAILED(svcGetProcessList(&n, pids, 64)))
        return 0;
    for (s32 i = 0; i < n; i++) {
        Handle h = 0;
        if (R_FAILED(svcOpenProcess(&h, pids[i])))
            continue;
        char name[9] = {0};
        s64 raw = 0;
        if (R_SUCCEEDED(svcGetProcessInfo(&raw, h, 0x10000)))
            memcpy(name, &raw, 8);
        s64 title = 0;   /* the name and our title id: no other process called so (from the Yu edition) */
        if (strcmp(name, REC_PROCESS_NAME) == 0 && R_SUCCEEDED(svcGetProcessInfo(&title, h, 0x10001)) &&
            (u64)title == REC_TITLE_ID)
            return h;
        svcCloseHandle(h);
    }
    return 0;
}

static bool ModuleRunning(void)
{
    Handle h = OpenModule();
    if (h)
        svcCloseHandle(h);
    return h != 0;
}

/* The module's shared page in the module: REC_SHARED_VA for the module this app carries. A module
   from another build has it elsewhere (the address moves with the code: 0x12B000 in 1.2.0), and the
   app could then neither read its state nor restart it with its own (an update stayed on the old
   module, O3DS 2026-11-16): its writable pages are searched for the page once. */
static u32 g_sharedVa = REC_SHARED_VA;

static bool MapPage(Handle module, u32 va)
{
    if (R_FAILED(svcMapProcessMemoryEx(CUR_PROCESS_HANDLE, MAP_VA, module, va, 0x1000, 0)))
        return false;
    const volatile RecShared *s = (const volatile RecShared *)MAP_VA;
    if (s->magic == REC_SHARED_MAGIC && s->version >= 1u && s->version <= 64u)
        return true;
    svcUnmapProcessMemoryEx(CUR_PROCESS_HANDLE, MAP_VA, 0x1000);
    return false;
}

static bool FindShared(Handle module)
{
    u32 va = 0x00100000u;
    for (int regions = 0; regions < 64 && va < 0x04000000u; regions++) {
        MemInfo mi;
        PageInfo pi;
        if (R_FAILED(svcQueryProcessMemory(&mi, &pi, module, va)) || mi.size == 0)
            return false;
        if ((mi.perm & MEMPERM_READWRITE) == MEMPERM_READWRITE && mi.state != MEMSTATE_FREE)
            for (u32 p = mi.base_addr; p < mi.base_addr + mi.size; p += 0x1000)
                if (MapPage(module, p)) {
                    app_log("module: shared page at %08lX (this app's module has it at %08lX)", (unsigned long)p,
                            (unsigned long)REC_SHARED_VA);
                    g_sharedVa = p;
                    return true;
                }
        va = mi.base_addr + mi.size;
    }
    return false;
}

/* Maps the module's shared page at MAP_VA; caller unmaps (UnmapShared), which also lets the next
   thread map it. Two threads at once (prepare's status every 2 s, the UI, the worker's stop): the
   loser got NULL and a command such as REC_CMD_EXIT was lost. */
static volatile u32 g_mapHolder;   /* thread id inside MapShared..UnmapShared, 0: none (the beat's log) */

static volatile RecShared *MapShared(Handle module)
{
    LightLock_Lock(&g_mapLock);
    u32 tid = 0;
    svcGetThreadId(&tid, CUR_THREAD_HANDLE);
    g_mapHolder = tid;
    MemInfo mi;
    PageInfo pi;
    if (R_FAILED(svcQueryMemory(&mi, &pi, MAP_VA)) || mi.state != MEMSTATE_FREE ||
        (!MapPage(module, g_sharedVa) && !FindShared(module))) {
        g_mapHolder = 0;
        LightLock_Unlock(&g_mapLock);
        return NULL;
    }
    return (volatile RecShared *)MAP_VA;
}

static void UnmapShared(void)
{
    svcUnmapProcessMemoryEx(CUR_PROCESS_HANDLE, MAP_VA, 0x1000);
    g_mapHolder = 0;
    LightLock_Unlock(&g_mapLock);
}

bool recorder_take_system_stop(char *name, size_t cap, bool *game)
{
    const FS_Path p = fsMakePath(PATH_ASCII, REC_PATH_SYSTEM_STOP);
    Handle f = 0;
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, p, FS_OPEN_READ, 0)))
        return false;
    char buf[64] = {0};
    u32 got = 0;
    FSFILE_Read(f, &got, 0, buf, sizeof(buf) - 1);
    FSFILE_Close(f);
    FSUSER_DeleteFile(g_sd, p);
    buf[got < sizeof(buf) ? got : sizeof(buf) - 1] = 0;
    char *nl = strchr(buf, '\n'); /* the module adds "game": an extended-memory game rebooted the console */
    *game = nl && strcmp(nl + 1, "game") == 0;
    if (nl)
        *nl = 0;
    snprintf(name, cap, "%s", buf);
    return got > 0;
}

bool recorder_take_reboot(u64 maxMs)
{
    const FS_Path p = fsMakePath(PATH_ASCII, REC_PATH_REBOOT);
    Handle f = 0;
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, p, FS_OPEN_READ, 0)))
        return false;
    char buf[24] = {0};
    u32 got = 0;
    FSFILE_Read(f, &got, 0, buf, sizeof(buf) - 1);
    FSFILE_Close(f);
    FSUSER_DeleteFile(g_sd, p);
    const u64 at = strtoull(buf, NULL, 10), now = osGetTime();
    return got && at && now >= at && now - at < maxMs;
}

int recorder_take_recovered(char *name, size_t cap)
{
    int n = 0;
    Handle m = OpenModule();
    if (!m)
        return 0;
    volatile RecShared *s = MapShared(m);
    if (s && s->version >= 2 && s->recovered) { /* an older module has no such field */
        n = (int)s->recovered;
        snprintf(name, cap, "%.31s", (const char *)s->recoveredFile);
        s->recovered = 0;
    }
    if (s)
        UnmapShared();
    svcCloseHandle(m);
    return n;
}

static void Status(RecStatus *out, bool beat, bool panel);

void recorder_status(RecStatus *out) { Status(out, false, false); }
void recorder_poll(RecStatus *out, bool panel) { Status(out, true, panel); }

static void Status(RecStatus *out, bool beat, bool panel)
{
    memset(out, 0, sizeof(*out));
    Handle m = OpenModule();
    if (!m)
        return;
    out->running = true;
    volatile RecShared *s = MapShared(m);
    if (s) {
        out->readable = true;
        out->state = s->state;
        if (s->version >= 7) {
            out->prepSupported = true;
            out->prepState = s->prepState;
            out->prepMb = s->prepMb;
            if (beat)
                s->panelMs = panel ? (u32)(svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000u)) : 0;
        }
        out->recSeconds = s->recSeconds;
        out->recKb = s->recKb;
        out->framesTop = s->framesTop;
        out->framesBot = s->framesBot;
        out->dropped = s->dropped;
        out->files = s->files;
        out->lastError = s->lastError;
        snprintf(out->lastFile, sizeof(out->lastFile), "%s", (const char *)s->lastFile);
        if (s->version >= 3) { /* an older module has no replay buffer */
            out->replayOn = s->replayOn != 0;
            out->replayError = s->replayError;
            out->clips = s->clips;
            if (beat)
                s->appBeat = s->appBeat + 1;
        }
        if (s->version >= 4)
            out->autoState = s->autoState;
        if (s->version >= 5) {
            out->shots = s->shots;
            snprintf(out->lastShot, sizeof(out->lastShot), "%.31s", (const char *)s->lastShot);
        }
        if (s->version >= 6 && beat) { /* told once: the UI loop's look takes it */
            const u32 miss = s->clipMiss;
            if (miss != s->clipMissSeen) {
                out->clipMissWhy = s->clipMissWhy;
                s->clipMissSeen = miss;
            }
        }
        UnmapShared();
    }
    svcCloseHandle(m);
}

/* ------------------------------------------------------------------ the app's beat */

/* The beat (shared.h appBeat) from a thread of its own, every second: the UI loop's own beat
   (recorder_poll) stopped whenever that loop stood still over 4 s, and the module then took the
   app for gone and started the replay buffer over it (2.0.2 logs: 7 of 34 consoles with Replay on;
   a stuck Wi-Fi start, a settings write, the converter on an Old 2DS). It stops at once when APT
   sends the app away (HOME, sleep, exit), and when the UI loop has stood still a minute
   (beat_core.h). */
static Thread g_beatThread;
static LightEvent g_beatWake;
static volatile bool g_beatQuit;
/* APT's events, each undone only by its own counterpart: a wake-up while HOME is in front must not
   bring the beat back (restore does that) */
static volatile bool g_beatAway, g_beatAsleep, g_beatExit;
static volatile u32 g_beatRoundMs;   /* the UI loop's last round (BeatNowMs) */
static aptHookCookie g_beatHook;

static u32 BeatNowMs(void) { return (u32)(svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000)); }

/* Once the beat stopped together with a stalled UI (WDX8RB8K, 2026-12-10: the Download screen, 19.7 s,
   Replay over the app, no file being made): these lines say where the beat thread waited next time.
   At most one a minute. */
#define BEAT_SLOW_MS 1000u
static u32 g_beatUiTid, g_beatSaidAt;
static bool g_beatSaid;

static bool BeatMaySay(u32 now)
{
    if (g_beatSaid && now - g_beatSaidAt < 60000u)
        return false;
    g_beatSaid = true;
    g_beatSaidAt = now;
    return true;
}

static void BeatApt(APT_HookType hook, void *param)
{
    (void)param;
    if (hook == APTHOOK_ONRESTORE || hook == APTHOOK_ONWAKEUP)
        g_beatRoundMs = BeatNowMs();   /* the UI loop runs again: the time away is no stall */
    if (hook == APTHOOK_ONSUSPEND)
        g_beatAway = true;
    else if (hook == APTHOOK_ONRESTORE)
        g_beatAway = false;
    else if (hook == APTHOOK_ONSLEEP)
        g_beatAsleep = true;
    else if (hook == APTHOOK_ONWAKEUP)
        g_beatAsleep = false;
    else if (hook == APTHOOK_ONEXIT)
        g_beatExit = true;
}

static void BeatOnce(void)
{
    const u32 t0 = BeatNowMs();
    Handle m = OpenModule();
    const u32 t1 = BeatNowMs();
    const u32 holder = g_mapHolder;   /* who has the page as the beat asks for it */
    volatile RecShared *s = m ? MapShared(m) : NULL;
    const u32 t2 = BeatNowMs();
    if ((t1 - t0 > BEAT_SLOW_MS || t2 - t1 > BEAT_SLOW_MS) && BeatMaySay(t2))
        app_log("beat: slow: process list %lu ms, the module's page %lu ms (held by %s)", (unsigned long)(t1 - t0),
                (unsigned long)(t2 - t1), !holder ? "nobody" : holder == g_beatUiTid ? "the UI thread" : "another thread");
    if (!m)
        return;
    if (s) {
        if (s->version >= 3) /* an older module has no replay buffer */
            s->appBeat = s->appBeat + 1;
        UnmapShared();
    }
    svcCloseHandle(m);
}

static void BeatMain(void *arg)
{
    (void)arg;
    u32 last = BeatNowMs();
    bool dueBefore = false;
    while (!g_beatQuit) {
        const u32 now = BeatNowMs();
        const bool due = beat_due(!g_beatAway && !g_beatAsleep && !g_beatExit, now, g_beatRoundMs);
        /* the thread itself got no time (a busier thread above it on this core) */
        if (due && dueBefore && now - last > 2500u && BeatMaySay(now))
            app_log("beat: thread woke %lu ms late (UI round %lu ms ago)", (unsigned long)(now - last - 1000u),
                    (unsigned long)(now - g_beatRoundMs));
        dueBefore = due;
        if (due)
            BeatOnce();
        last = BeatNowMs();   /* (a slow BeatOnce says so itself) */
        LightEvent_WaitTimeout(&g_beatWake, 1000 * 1000 * 1000LL);
    }
}

void recorder_beat_start(void)
{
    if (g_beatThread)
        return;
    g_beatRoundMs = BeatNowMs();
    svcGetThreadId(&g_beatUiTid, CUR_THREAD_HANDLE);   /* called from the UI thread */
    g_beatAway = g_beatAsleep = g_beatExit = false;
    g_beatQuit = false;
    LightEvent_Init(&g_beatWake, RESET_ONESHOT);
    aptHook(&g_beatHook, BeatApt, NULL);
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    /* above the UI: a busy UI loop on its core must not hold it up (it takes well under 1 ms) */
    g_beatThread = threadCreate(BeatMain, NULL, 8 * 1024, prio > 0x18 ? prio - 1 : prio, -2, false);
    if (!g_beatThread) {
        aptUnhook(&g_beatHook);
        app_log("beat: thread not created, the UI loop beats alone");
    }
}

void recorder_beat_round(void) { g_beatRoundMs = BeatNowMs(); }

void recorder_beat_stop(void)
{
    if (!g_beatThread)
        return;
    g_beatExit = true;
    g_beatQuit = true;
    LightEvent_Signal(&g_beatWake);
    threadJoin(g_beatThread, U64_MAX);
    threadFree(g_beatThread);
    g_beatThread = NULL;
    aptUnhook(&g_beatHook);
}

bool recorder_command(u32 cmd)
{
    Handle m = OpenModule();
    if (!m)
        return false;
    volatile RecShared *s = MapShared(m);
    if (s) {
        if (cmd == REC_CMD_PREPARE) {
            if (s->version != 7 || s->state != REC_STATE_IDLE || s->cmd || s->replayOn) {
                UnmapShared();
                svcCloseHandle(m);
                return false;
            }
            s->panelMs = BeatNowMs();
        }
        s->cmd = cmd;
        UnmapShared();
    }
    svcCloseHandle(m);
    return s != NULL;
}

static Result WithPmApp(Result (*fn)(void *), void *arg)
{
    Result rc = pmAppInit();
    const bool stolen = R_FAILED(rc);
    if (stolen)
        rc = svcControlService(0 /* steal client session */, pmAppGetSessionHandle(), "pm:app");
    if (R_FAILED(rc))
        return rc;
    rc = fn(arg);
    if (stolen)
        svcCloseHandle(*pmAppGetSessionHandle());
    else
        pmAppExit();
    return rc;
}

static Result LaunchFn(void *arg)
{
    (void)arg;
    const FS_ProgramInfo info = {.programId = REC_TITLE_ID, .mediaType = MEDIATYPE_NAND};
    return PMAPP_LaunchTitle(&info, 0);
}

static Result TerminateFn(void *arg)
{
    (void)arg;
    return PMAPP_TerminateTitle(REC_TITLE_ID, 3ull * 1000 * 1000 * 1000);
}

bool recorder_stop(void)
{
    if (!ModuleRunning())
        return true;
    const u64 t0 = osGetTime();
    recorder_command(REC_CMD_EXIT);
    for (int i = 0; i < 150; i++) { /* up to 15 s: a recording is saved first */
        svcSleepThread(100 * 1000 * 1000);
        if (!ModuleRunning())
            return true;
    }
    const Result rc = WithPmApp(TerminateFn, NULL);
    /* pm ends it a moment later, not at once: "did not stop" came while the module was still going
       away and the next start then worked (New 3DS 2026-11-22) */
    for (int i = 0; i < 30; i++) { /* up to 3 s more */
        svcSleepThread(100 * 1000 * 1000);
        if (!ModuleRunning()) {
            app_log("stop: the module ended only when pm ended it (rc %08lX), %llu ms", (unsigned long)rc,
                    (unsigned long long)(osGetTime() - t0));
            return true;
        }
    }
    app_log("stop: the module still runs after %llu ms (pm's end rc %08lX)", (unsigned long long)(osGetTime() - t0),
            (unsigned long)rc);
    return false;
}

/* ------------------------------------------------------------------ files */

static bool FileExists(const char *path)
{
    Handle f = 0;
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, path), FS_OPEN_READ, 0)))
        return false;
    FSFILE_Close(f);
    return true;
}

/* romfs copy vs SD copy of a file the app installs */
static ModuleFile CompareFile(const char *romfsPath, const char *sdPath)
{
    FILE *a = fopen(romfsPath, "rb");
    char full[160];
    snprintf(full, sizeof(full), "sdmc:%s", sdPath);
    FILE *b = fopen(full, "rb");
    ModuleFile st = b ? MODULE_DIFFERENT : MODULE_MISSING;
    /* heap buffers: the info thread and the action worker can both compare */
    u8 *ba = a && b ? malloc(16384) : NULL, *bb = ba ? malloc(16384) : NULL;
    if (ba && bb) {
        st = MODULE_SAME;
        for (;;) {
            const size_t na = fread(ba, 1, 16384, a), nb = fread(bb, 1, 16384, b);
            if (na != nb || memcmp(ba, bb, na) != 0 || ferror(a) || ferror(b)) {   /* a read error: installed again */
                st = MODULE_DIFFERENT;
                break;
            }
            if (na == 0)
                break;
        }
    }
    free(ba);
    free(bb);
    if (a)
        fclose(a);
    if (b)
        fclose(b);
    return st;
}

/* Written next to the old file (".new"), read back and compared, and only then put in its place:
   a power-off or a full card while copying leaves the old file whole, never half of the new one
   (Luma's loader on a cut .cxi: not found or a panic). From the Yu edition (Yu08083/3ds-recorder). */
static bool CopyFile(const char *romfsPath, const char *sdPath)
{
    char tmp[160], full[168];
    snprintf(tmp, sizeof(tmp), "%s.new", sdPath);
    snprintf(full, sizeof(full), "sdmc:%s", tmp);
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, tmp));
    FILE *in = fopen(romfsPath, "rb");
    FILE *out = fopen(full, "wb");
    bool ok = in && out;
    static u8 buf[16384];
    while (ok) {
        const size_t n = fread(buf, 1, sizeof(buf), in);
        if (!n) {
            ok = !ferror(in);
            break;
        }
        ok = fwrite(buf, 1, n, out) == n;
    }
    if (in)
        fclose(in);
    if (out && fclose(out) != 0)
        ok = false;
    ok = ok && CompareFile(romfsPath, tmp) == MODULE_SAME;
    if (ok) {
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, sdPath));
        ok = R_SUCCEEDED(FSUSER_RenameFile(g_sd, fsMakePath(PATH_ASCII, tmp), g_sd, fsMakePath(PATH_ASCII, sdPath)));
    }
    if (!ok)
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, tmp));
    return ok;
}

ModuleFile recorder_module_file(void)
{
    return CompareFile("romfs:/rec3ds.cxi", REC_CXI_FS);
}

static bool InstallModule(void)
{
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, "/luma"), 0);
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, "/luma/sysmodules"), 0);
    return CopyFile("romfs:/rec3ds.cxi", REC_CXI_FS);
}

/* The launcher plugin the module hands to Rosalina when an extended-memory game reboots an Old
   3DS (sysmod: WriteGameOrder). It lies in the app's own folder, never in /luma/plugins. */
static void InstallLauncher(void)
{
    if (CompareFile("romfs:/rec3ds-launch.3gx", REC_LAUNCH_FS) == MODULE_SAME)
        return;
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, "/3ds"), 0);
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, REC_DIR_FS), 0);
    app_log("start: installing the launcher plugin: %s",
            CopyFile("romfs:/rec3ds-launch.3gx", REC_LAUNCH_FS) ? "ok" : "failed");
}

bool recorder_luma_modules_on(void)
{
    s64 cfg = 0;
    if (R_FAILED(svcGetSystemInfo(&cfg, 0x10000, 3)))
        return false;
    return (cfg >> 1) & 1; /* singleOptions: LOADEXTFIRMSANDMODULES = 1 */
}

bool recorder_luma_patching_on(void)
{
    s64 cfg = 0;
    if (R_FAILED(svcGetSystemInfo(&cfg, 0x10000, 3)))
        return false;
    return (cfg >> 2) & 1; /* singleOptions: PATCHGAMES = 2 */
}

/* Luma started from the SD card (boot.firm there), not from CTRNAND: its loader then looks for
   /luma/sysmodules/<tid>.cxi on the SD card; started from CTRNAND it looks in CTRNAND and the
   module the app installs on the SD card is "not found" (C8804478, Luma loader openSysmoduleCxi:
   isSdMode, GetSystemInfo 0x10000/0x203; field logs 2026-11-21 on Luma 13.4 and 13.5).
   Unknown (an older Luma): taken as the SD card. */
bool recorder_luma_sd_mode(void)
{
    s64 sd = 1;
    if (recorder_luma_version() == 0 || R_FAILED(svcGetSystemInfo(&sd, 0x10000, 0x203)))
        return true;   /* no Luma (an emulator) or no answer: nothing to say */
    return sd != 0;
}

u32 recorder_luma_version(void)
{
    s64 v = 0;
    if (R_FAILED(svcGetSystemInfo(&v, 0x10000, 0)))
        return 0;
    return (u32)v >> 8; /* major << 24 | minor << 16 | build << 8 */
}

bool recorder_luma_too_old(void)
{
    const u32 v = recorder_luma_version();
    return v != 0 && v < REC_LUMA_MIN;
}

Result recorder_install_and_start(const char **step)
{
    *step = "";
    if (recorder_luma_too_old()) {   /* (the app does not ask then; a start from elsewhere) */
        *step = "luma_old";
        return -4;
    }
    /* Do not install, stop or replace a module on the wrong volume. */
    if (!recorder_luma_sd_mode()) {
        if (ModuleRunning() && recorder_module_file() == MODULE_SAME)
            return 0;
        *step = "CTRNAND";
        app_log("start refused: Luma STARTED FROM CTRNAND, module path on SD");
        return (Result)0xC8804478;
    }
    app_log("start: checking the module file");
    InstallLauncher();
    if (recorder_module_file() != MODULE_SAME) {
        app_log("start: installing the module");
        if (ModuleRunning() && !recorder_stop()) {
            *step = "stop";
            return -1;
        }
        if (!InstallModule()) {
            *step = "install";
            return -2;
        }
    }
    if (ModuleRunning())
        return 0;
    if (!recorder_luma_modules_on()) {
        *step = "luma";
        return -3;
    }
    *step = "start";
    app_log("start: launching, Luma source %s", recorder_luma_sd_mode() ? "SD or unknown" : "CTRNAND");
    const Result rc = WithPmApp(LaunchFn, NULL);
    app_log("start: launched, rc %08lX", (unsigned long)rc);
    return rc;
}

void recorder_files(RecFiles *out)
{
    memset(out, 0, sizeof(*out));
    Handle dir = 0;
    if (R_FAILED(FSUSER_OpenDirectory(&dir, g_sd, fsMakePath(PATH_ASCII, REC_FILES_FS))))
        return;
    static FS_DirectoryEntry e[16];
    u32 n = 0;
    while (R_SUCCEEDED(FSDIR_Read(dir, &n, 16, e)) && n > 0) {
        for (u32 i = 0; i < n; i++) {
            char name[20];
            bool clip;
            if (!recfile_entry(&e[i], name, &clip))   /* (a replay clip counts as the recording it is shown as) */
                continue;
            out->count++;
            out->bytes += e[i].fileSize;
            if (strcmp(name, out->newest) > 0) {
                snprintf(out->newest, sizeof(out->newest), "%s", name);
                out->newestBytes = e[i].fileSize;
            }
        }
    }
    FSDIR_Close(dir);
}

u32 recorder_sd_free_mb(void)
{
    FS_ArchiveResource r;
    if (R_FAILED(FSUSER_GetArchiveResource(&r, SYSTEM_MEDIATYPE_SD)))
        return 0;
    return (u32)((u64)r.freeClusters * r.clusterSize / (1024 * 1024));
}

/* The module's one-time order to Rosalina (sysmod: WriteGameOrder), if one was left behind */
static void RemoveLauncherOrder(void)
{
    static const char *const order = "/luma/plugins/user_param.bin";
    FILE *f = fopen("sdmc:/luma/plugins/user_param.bin", "rb");
    if (!f)
        return;
    char buf[400] = {0};
    const size_t n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    if (n > 8 + strlen(REC_LAUNCH_FS) && strcmp(buf + 12, REC_LAUNCH_FS) == 0) /* magic, 4 flag bytes, title id, path */
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, order));
}

/* Launch on startup: the exheader override the module put in place (sysmod AutoInstall). Only a
   file that lists the recorder goes: the place the module wrote down, and ptm's on either console.
   Left behind it would do nothing (Luma's pm skips a module whose file is gone), but nothing of
   the recorder's stays. */
static void RemoveAutostartFile(const char *path)
{
    static u8 exh[AUTO_EXH_SIZE + 1];
    char full[96];
    snprintf(full, sizeof(full), "sdmc:%s", path);
    FILE *f = fopen(full, "rb");
    if (!f)
        return;
    const size_t n = fread(exh, 1, sizeof(exh), f);
    fclose(f);
    if (n != AUTO_EXH_SIZE || !auto_has(exh, REC_TITLE_ID))
        return;
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, path));
    char dir[96];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = 0;
        FSUSER_DeleteDirectory(g_sd, fsMakePath(PATH_ASCII, dir)); /* only if empty */
    }
    app_log("uninstall: launch on startup removed (%s)", path);
}

static void RemoveAutostart(void)
{
    char path[80] = {0};
    FILE *f = fopen(REC_SDMC(REC_PATH_AUTOSTART), "rb");
    if (f) {
        const size_t n = fread(path, 1, sizeof(path) - 1, f);
        fclose(f);
        path[n] = 0;
        if (strncmp(path, "/luma/titles/", 13) == 0)
            RemoveAutostartFile(path);
    }
    RemoveAutostartFile("/luma/titles/0004013000002202/exheader.bin");
    RemoveAutostartFile("/luma/titles/0004013020002202/exheader.bin");
}

/* The space the module keeps ready for recordings (hidden, up to ~900 MB). They hold no recording.
   By prefix: a title's own ones (tools/prepare_reserves.py) as well. */
static void RemoveReserves(void)
{
    char names[8][64];
    size_t n;
    unsigned rounds = 0;
    do { /* collected first: nothing is deleted from a directory while it is being read */
        n = 0;
        DIR *d = opendir(REC_SDMC(REC_PATH_RECORDINGS));
        if (!d)
            return;
        for (struct dirent *e; n < 8 && (e = readdir(d));)
            if (strncmp(e->d_name, ".reserve218-", 12) == 0 && strlen(e->d_name) < sizeof(names[0]))
                strcpy(names[n++], e->d_name);
        closedir(d);
        for (size_t i = 0; i < n; i++) {
            char path[128];
            snprintf(path, sizeof(path), REC_PATH_RECORDINGS "/%.63s", names[i]);
            FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, path));
        }
    } while (n == 8 && ++rounds < 8);
}

bool recorder_uninstall(bool recordings, const char *selfPath)
{
    recorder_stop();
    RemoveAutostart();
    RemoveLauncherOrder();
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, REC_CXI_FS));
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, REC_PATH_CONFIG));
    LogOff(true);
    static const char *const files[] = {REC_PATH_LOG, REC_PATH_LOG_OLD, REC_PATH_SYSTEM_STOP,
                                        REC_APP_LOG_FS, REC_APP_LOG_OLD_FS, STATS_INI_FS,
                                        REC_LAUNCH_FS, REC_PATH_PLG_BY_US, REC_PATH_ORDER_TMP, REC_LAUNCH_FS ".new", REC_CXI_FS ".new",
                                        REC_PATH_AUTOSTART, REC_PATH_BOOT_TRY, REC_PATH_AUTO_BLOCK,
                                        REC_PATH_NO_PLG, REC_PATH_PLG_TRY, REC_PATH_IR_TRY, REC_PATH_TITLES,
                                        REC_PATH_NEXT, REC_PATH_INFO,
                                        /* the replay buffer's 2 x 256 MB: the module removes them only when it exits
                                           cleanly (not after a power-off, nor when it was not running) */
                                        REC_PATH_REPLAY0, REC_PATH_REPLAY1};
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++)
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, files[i]));
    RemoveReserves();
    if (recordings)
        FSUSER_DeleteDirectoryRecursively(g_sd, fsMakePath(PATH_ASCII, REC_FILES_FS));
    else
        FSUSER_DeleteDirectory(g_sd, fsMakePath(PATH_ASCII, REC_FILES_FS)); /* only if empty */
    FSUSER_DeleteDirectory(g_sd, fsMakePath(PATH_ASCII, REC_DIR_FS));       /* only if empty */
    bool appLeft = false;
    /* The app removes itself last. romfs keeps the .3dsx (or the CIA's content) open, and an
       open file cannot be deleted. */
    romfsExit();
    if (envIsHomebrew()) {
        const char *self = strncmp(selfPath, "sdmc:", 5) == 0 ? selfPath + 5 : selfPath;
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, self));
        appLeft = FileExists(self);
    } else {
        u64 tid = 0;
        if (R_SUCCEEDED(APT_GetProgramID(&tid)) && R_SUCCEEDED(amInit())) {
            appLeft = R_FAILED(AM_DeleteTitle(MEDIATYPE_SD, tid));
            amExit();
        } else
            appLeft = true;
    }
    const bool ok = !appLeft && !FileExists(REC_CXI_FS);
    if (!ok) /* the app stays: its log too */
        LogOff(false);
    return ok;
}
