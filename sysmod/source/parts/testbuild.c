/* main.c, part: New 3DS test build.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ New 3DS test */

typedef struct {
    const char *name;
    u8 intra, c420, huff, convExtra, packExtra;
} TestVar;
/* the most telling first: a tester may make fewer recordings than there are variants */
static const TestVar TEST_VARS[] = {
    { "Q565, converter on the system core (the default so far)", 1, 0, 0, 0, 0 },
    { "Q565, converter on an extra core", 1, 0, 0, 1, 0 },
    { "Q565 + Huffman, converter and packer on extra cores", 1, 0, 1, 1, 1 },
    { "C420, converter on the system core", 0, 1, 0, 0, 0 },
    { "C420, converter on an extra core", 0, 1, 0, 1, 0 },
    { "XR32 only, converter on the system core", 0, 0, 0, 0, 0 },
    { "Q565 + Huffman, converter and packer on the system core", 1, 0, 1, 0, 0 },
};
#define TEST_VAR_COUNT (sizeof(TEST_VARS) / sizeof(TEST_VARS[0]))
static u32 g_testNext;
static const TestVar *g_testVar;   /* this recording's, NULL: not a test */
/* A step of the test that may take the console down (threads on cores 2 and 3, the benches) leaves
   a marker file while it runs; a marker found at start-up means that step did so last time, and it
   is left out from then on: the console starts normally again after one bad start. Deleting the
   markers (or the whole /3ds/recorder folder's dot files) lets the steps run again. */
#define TEST_THREADS_FS DIR_FS "/.n3ds_test_threads"
#define TEST_BENCH_FS   DIR_FS "/.n3ds_test_bench"
static bool g_testExtraCores;   /* threads may be made on cores 2 and 3 */
static bool g_core2Behind;      /* New 3DS: frames were lost with the converter on core 2: the system core for that program */
static u32 g_core2BehindPid;

static bool TestMarkerFound(const char *path)
{
    Handle f = 0;
    if (R_FAILED(FSUSER_OpenFile(&f, g_sd, fsMakePath(PATH_ASCII, path), FS_OPEN_READ, 0)))
        return false;
    FSFILE_Close(f);
    return true;
}

static void TestMarker(const char *path, bool on)
{
    const FS_Path p = fsMakePath(PATH_ASCII, path);
    FSUSER_DeleteFile(g_sd, p);
    Handle f = 0;
    if (!on || R_FAILED(FSUSER_OpenFile(&f, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
        return;
    u32 done = 0;
    FSFILE_Write(f, &done, 0, "x", 1, FS_WRITE_FLUSH);
    FSFILE_Close(f);
}

/* How much of each core is free: a thread at the lowest priority on every core counts loops for
   PROBE_MS; the counts (raw, with the processor's state) are compared between a quiet console and
   a running game. "-": no thread on that core. */
#define PROBE_MS 100u
static volatile bool g_probeStop;
static volatile u32 g_probeCount[4];

static void ProbeMain(void *arg)
{
    const u32 core = (u32)arg;
    u32 n = 0;
    while (!g_probeStop)
    {
        for (volatile u32 i = 0; i < 2000u; i++)
            ;
        n++;
    }
    g_probeCount[core] = n;
}

static void IdleProbe(const char *when)
{
    Thread t[4] = { NULL, NULL, NULL, NULL };
    const u32 cores = g_isNew3ds && g_testExtraCores ? 4u : 2u;
    g_probeStop = false;
    for (u32 c = 0; c < cores; c++)
    {
        g_probeCount[c] = 0;
        t[c] = threadCreate(ProbeMain, (void *)c, 2 * KB, 0x3F, (s32)c, false);
    }
    svcSleepThread((s64)PROBE_MS * 1000 * 1000);
    g_probeStop = true;
    char line[96];
    u32 n = 0;
    for (u32 c = 0; c < cores; c++)
    {
        if (t[c])
        {
            threadJoin(t[c], 2000ull * 1000 * 1000);
            threadFree(t[c]);
            n += (u32)snprintf(line + n, sizeof(line) - n, " core %lu: %lu,", c, g_probeCount[c]);
        }
        else
            n += (u32)snprintf(line + n, sizeof(line) - n, " core %lu: -,", c);
    }
    Log("idle probe (%s, %u ms, loops at the lowest priority):%s %s", when, PROBE_MS, line, CpuState());
}

static void BenchThread(void *arg)
{
    (void)arg;
    CodecBench();
}

/* The codec bench on one core (a thread there), or a line saying no thread could be made. */
static void BenchOnCore(s32 core, const char *what)
{
    g_benchWhat = what;
    Thread t = threadCreate(BenchThread, NULL, 16 * KB, 0x30, core, false);
    if (!t)
    {
        Log("codec bench, %s: no thread on core %ld", what, core);
        return;
    }
    threadJoin(t, 20000ull * 1000 * 1000);
    threadFree(t);
}

static bool g_ptmSysm;

/* Start-up, New 3DS test: every core as the console boots (HOME Menu's processor state), then at
   804 MHz with the L2 cache, as recordings run (CpuBoost). */
static void TestBenches(void)
{
    IdleProbe("start-up");
    BenchOnCore(1, "core 1");
    if (g_testExtraCores)
    {
        BenchOnCore(2, "core 2");
        BenchOnCore(3, "core 3");
    }
    s64 mhz = 0, l2 = 0;
    if (!g_ptmSysm || R_FAILED(svcGetSystemInfo(&mhz, 0x10001, 0)) || R_FAILED(svcGetSystemInfo(&l2, 0x10001, 2)))
    {
        Log("test benches: the processor's speed cannot be changed (ptm:sysm %s)", g_ptmSysm ? "ok" : "missing");
        return;
    }
    const u8 before = (u8)((mhz > 300 ? 1 : 0) | (l2 ? 2 : 0));
    const Result rc = PTMSYSM_ConfigureNew3DSCPU(3);
    Log("test benches: 804 MHz + L2 asked for (rc %08lX): %s", (u32)rc, CpuState());
    IdleProbe("start-up, fast");
    BenchOnCore(1, "core 1, fast");
    if (g_testExtraCores)
    {
        BenchOnCore(2, "core 2, fast");
        BenchOnCore(3, "core 3, fast");
    }
    PTMSYSM_ConfigureNew3DSCPU(before);
    Log("test benches: the processor is back: %s", CpuState());
    g_benchWhat = "start-up";
}
