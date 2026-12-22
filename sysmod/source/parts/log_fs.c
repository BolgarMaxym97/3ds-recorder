/* main.c, part: time, logging, SD card helpers.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ helpers */

static u64 Ticks(void) { return svcGetSystemTick(); }
static u32 TicksToUs(u64 t) { return (u32)(t / (SYSCLOCK_ARM11 / 1000000u)); }
/* Times since a recording's start: 32 bits of microseconds wrap after 71.6 minutes, and the replay
   buffer runs for hours. Records keep the low 32 bits (timeUs); everything compared is 64 bits. */
static u64 TicksToUs64(u64 t) { return t / (SYSCLOCK_ARM11 / 1000000u); }

/* The console clock (ms since 1900-01-01, local time) as a civil date and second of the day
   (Howard Hinnant's algorithm, epoch shifted). */
static void CivilTime(u64 msSince1900, u32 *y, u32 *m, u32 *d, u32 *sod)
{
    const u64 secs = msSince1900 / 1000u;
    s64 days = (s64)(secs / 86400u) - 25567;   /* -> days since 1970-01-01 */
    *sod = (u32)(secs % 86400u);
    days += 719468;
    const s64 era = (days >= 0 ? days : days - 146096) / 146097;
    const u32 doe = (u32)(days - era * 146097);
    const u32 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const u32 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const u32 mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (u32)(yoe + era * 400 + (*m <= 2));
}

static void Log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/*
 * The log. While frames are captured a line stays in memory: the main thread, which polls the
 * screens every 2 ms, used to open and write the log file itself, behind the writer's 512 KB
 * blocks on the same card (lines come right when a game loads or HOME opens: screen modes,
 * the program in front, priorities; frames went missing there uncounted). The writer's thread
 * puts the kept lines on the card every couple of seconds, between its blocks; the first line
 * after the capture stops writes them out too. Straight FS calls: any thread's stack will do.
 */
#define LOG_BUF (16u * KB)
static FS_Archive g_sd;
static volatile bool g_recording;      /* capture on */
static char g_logBuf[LOG_BUF], g_logOut[LOG_BUF], g_logLine[1536];
static volatile u32 g_logLen;
static LightLock g_logLock;
static bool g_logLockOk;
/* ptm powers the console off (0x108): nothing more goes onto the card. A kernel panic in ptm came at
   power-offs while the module wrote to the card (a line for each process ending, O3DS 2026-11-16; a
   recording being saved and its ~15 lines, field 2026-11-23 and O3DS 2026-11-23, reproduced), never
   at the hundreds of power-offs with an idle module's line or two. The lines from then on stay in
   memory and go with the process; a recording is left as it is on the card (PowerOffLeave) and
   RecoverCutOff makes it whole at the next start. */
static volatile bool g_powerOffQuiet;
/* A recording taking over from the replay buffer (RecFromReplay): its lines stay in memory as during
   a capture (each one written straight costs ~20 ms of the gap between the clip and the recording) */
static bool g_logHold;
static volatile bool g_homeLogHold; /* batch idle lines during HOME transitions */

static void LogWrite(const char *text, u32 len)
{
    Handle f = 0;
    u64 size = 0;
    u32 done = 0;
    if (!g_sd || R_FAILED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, LOG_FS), FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
        return;
    FSFILE_GetSize(f, &size);
    FSFILE_Write(f, &done, size, text, len, FS_WRITE_FLUSH);
    FSFILE_Close(f);
}

/* The lines kept in memory, onto the card. */
static void LogFlush(void)
{
    if (!g_logLockOk || !g_logLen || g_powerOffQuiet)
        return;
    /* copied out first: the main thread's next line must not wait for the card behind this lock */
    LightLock_Lock(&g_logLock);
    const u32 n = g_logLen;
    memcpy(g_logOut, g_logBuf, n);
    g_logLen = 0;
    LightLock_Unlock(&g_logLock);
    if (n)
        LogWrite(g_logOut, n);
}

static void Log(const char *fmt, ...)
{
    static u32 lines;
    if (++lines > 4000)   /* a runaway loop must not fill the SD */
        return;
    if (g_logLockOk)
        LightLock_Lock(&g_logLock);
    const u64 ms = osGetTime();
    u32 y, m, d, sod;
    CivilTime(ms, &y, &m, &d, &sod);
    int n;
    if (y < 2000 || y > 2200)   /* a start with the console: a line before the system's clock is there */
        n = snprintf(g_logLine, sizeof(g_logLine), "[%lu ms after the kernel] ", (u32)(svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000u)));
    else
        n = snprintf(g_logLine, sizeof(g_logLine), "[%04lu-%02lu-%02lu %02lu:%02lu:%02lu.%03lu] ", y, m, d, sod / 3600,
                     sod / 60 % 60, sod % 60, (u32)(ms % 1000u));
    const int room = (int)sizeof(g_logLine) - n - 1;   /* the line's end keeps a byte */
    va_list ap;
    va_start(ap, fmt);
    int t = vsnprintf(g_logLine + n, (size_t)room, fmt, ap);
    va_end(ap);
    n += t < 0 ? 0 : t >= room ? room - 1 : t;
    g_logLine[n++] = '\n';
    if (g_powerOffQuiet)
    {
        if (g_logLen + (u32)n <= LOG_BUF)
        {
            memcpy(g_logBuf + g_logLen, g_logLine, (size_t)n);
            g_logLen += (u32)n;
        }
    }
    else if ((g_recording || g_logHold || g_homeLogHold) && g_logLockOk && g_logLen + (u32)n <= LOG_BUF)
    {
        memcpy(g_logBuf + g_logLen, g_logLine, (size_t)n);
        g_logLen += (u32)n;
    }
    else
    {
        if (g_logLen)
            LogWrite(g_logBuf, g_logLen);
        g_logLen = 0;
        LogWrite(g_logLine, (u32)n);
    }
    if (g_logLockOk)
        LightLock_Unlock(&g_logLock);
}

/* The recorder's FS session at a low priority: the ring's constant writes must not get ahead of
   the game's own SD reads (streamed music, levels). Luma3DS-Flashback measured no cost to the
   writes at its lowest priority (8, which it uses); the values before and after are logged. */
#define FS_PRIORITY 8u
static u32 g_fsPrioOld = 0xFFFFFFFFu, g_fsPrioNew = 0xFFFFFFFFu;

static void InitFs(void)
{
    FSUSER_GetPriority(&g_fsPrioOld);
    if (R_SUCCEEDED(FSUSER_SetPriority(FS_PRIORITY)))
        FSUSER_GetPriority(&g_fsPrioNew);
    if (R_FAILED(FSUSER_OpenArchive(&g_sd, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""))))
        g_sd = 0;
    if (!g_sd)
        return;
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, "/3ds"), 0);
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, DIR_FS), 0);
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, REC_DIR_FS), 0);
    FSUSER_CreateDirectory(g_sd, fsMakePath(PATH_ASCII, REC_PATH_SHOTS), 0);
    /* a log that only grows would fill the card over months: the previous part is kept once */
    Handle f = 0;
    u64 size = 0;
    if (R_SUCCEEDED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, LOG_FS), FS_OPEN_READ, 0))) {
        FSFILE_GetSize(f, &size);
        FSFILE_Close(f);
    }
    if (size > LOG_MAX) {
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, LOG_OLD_FS));
        FSUSER_RenameFile(g_sd, fsMakePath(PATH_ASCII, LOG_FS), g_sd, fsMakePath(PATH_ASCII, LOG_OLD_FS));
    }
}

static u32 SdFreeMb(void)
{
    FS_ArchiveResource r;
    if (R_FAILED(FSUSER_GetArchiveResource(&r, SYSTEM_MEDIATYPE_SD)))
        return 0xFFFFFFFFu;
    return (u32)((u64)r.freeClusters * r.clusterSize / MB);
}
