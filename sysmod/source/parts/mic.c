/* main.c, part: the microphone (R3DV).
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ the microphone (R3DV) */

/*
 * The player's voice in a recording (mic=on; never in the replay buffer), straight from the chip's
 * FIFO. Not through mic:u: that has one session for the whole console, and a program that asked for
 * it while the recorder held it crashed (3DS Sound, System Settings' microphone test; a program's
 * exheader does not say whether it will: nearly all list mic:u; O3DS 2026-12-03).
 *
 * The programs go first. mic:u sets MIC_CNT its own way (E00E, E006: with interrupts), the recorder
 * sets MIC_MINE; another value there means that a program samples: hands off, silence goes into the
 * recording, and half a second after the program is done the FIFO is the recorder's again. HOME Menu
 * samples all the time it is in front (8 kHz; O3DS 2026-12-04). While a program samples, the voice is
 * read from the buffer mic:u fills for it (below). An application that sampled while in
 * front keeps the microphone until it is closed: 3DS Sound crashed in the kernel when the recorder took
 * the chip back between two of its recordings (O3DS 2026-12-04), the same crash as with mic:u held.
 *
 * The FIFO holds 32 samples, 2 ms: a thread of its own empties it, above the audio thread (at 0x18
 * 5% was lost in Mario Kart 7, at 0x10 nothing). The thread exists only during such a recording.
 * Registers: GBATEK, the DSi's MIC_CNT ("about the same" on a 3DS).
 */
#define MIC_CNT     (*(volatile u16 *)0x1EC62000u)   /* 1-0 format, 3-2 rate, 8 empty, 11 overrun, 12 clear, 14-13 irq, 15 enable */
#define MIC_FIFO    (*(volatile u32 *)0x1EC62004u)   /* two samples */
#define MIC_SNDEXT  (*(volatile u32 *)0x1EC45000u)   /* the I2S clock: for the log */
#define MIC_CNT_SET 0xE00Fu                          /* the bits that are set up, not status */
#define MIC_CNT_ON  0x8000u
#define MIC_MINE    (MIC_CNT_ON | (1u << 2) | 1u)    /* 16.36 kHz, format 1, no interrupts */
#define MIC_DIV     2u                               /* 32728 Hz / 2 */

#define MIC_VA      0x0B000000u
#define MIC_BYTES   0x10000u            /* 2 s: the thread's writes go round in it */
#define MIC_CHUNK   256u                /* samples in a record, 15.6 ms */
#define MIC_MARGIN  2048u               /* bytes next to the write position left alone after an overrun */
#define MIC_MIN_FREE (2u * MB)          /* SYSTEM memory left free beside it */
#define MIC_MUTE    (16364u / 4u)       /* samples of silence after the chip is switched on: it swings to full scale ... */
#define MIC_FADE    (16364u / 10u)      /* ... then the voice comes up */
#define MIC_LAG     656u                /* bytes (20 ms) behind the clock: samples did not come, silence instead */
#define MIC_AHEAD_US 80000u             /* the voice is this far before the game's sound in the file: readers may
                                           place a frame up to 8 frames (39 ms) after its time (audio_place.h), and
                                           their filter hands the voice out 16 ms late (voice_clean.h) */
#define MIC_CDC_SETGAIN  0x00010040u
#define MIC_CDC_GETGAIN  0x00020000u
#define MIC_CDC_SETPOWER 0x00030040u

static volatile bool g_micOn;           /* the converter may read the memory */
static bool   g_micOpen;                /* the memory and the thread are there */
static Result g_micRc;
static const char *g_micStep = "";      /* what failed */
static Thread g_micThread;
static volatile bool g_micRun, g_micMine;   /* the thread goes on / the FIFO is the recorder's */
static volatile u16 g_micTaken;         /* MIC_CNT as a program set it, for the log; 0: said already */
static volatile u32 g_micPos;           /* bytes since the start (wraps after 36 h) */
static u32    g_micRead;
static u64    g_micStartTick;
static u32    g_micFresh;               /* samples since the chip was switched on */
static u32    g_micWrittenUs;           /* the recording has the voice up to here */
static u64    g_micFreeAt;
static u64    g_micShyTid;              /* an application that sampled in front: not taken from while it runs */
static u32    g_micGainWas;
static bool   g_micGainSet;
static u32    g_micRecords, g_micLost, g_micOverruns, g_micFifoOver, g_micSilence, g_micPeak, g_micGapMax, g_micArms, g_micYields;

/* In ticks, not through us: TicksToUs divides by 268, the clock is 268.11 MHz, and every time in a
   recording is made that way (0.04%, 0.75 s in half an hour). 32728 Hz is the clock / 8192. */
static u64 MicSampleTicks(u32 i) { return (u64)i * 8192u * MIC_DIV; }

/* A command to the codec's driver through a copy of mic's session. `val`: the argument, then the answer. */
static Result MicCdc(u32 header, u32 *val)
{
    const Handle cdc = StealSession("cdc:MIC");
    if (!cdc)
        return (Result)0xE0000010;
    u32 *cmd = getThreadCommandBuffer();
    cmd[0] = header;
    cmd[1] = *val;
    Result rc = svcSendSyncRequest(cdc);
    if (R_SUCCEEDED(rc))
        rc = (Result)cmd[1];
    *val = cmd[2];
    svcCloseHandle(cdc);
    return rc;
}

/* The power (a program that closed mic:u leaves it off) and the recorder's gain. Main thread. */
static void MicPower(void)
{
    u32 v = 1, was = 0;
    const Result rp = MicCdc(MIC_CDC_SETPOWER, &v);
    const Result rg = MicCdc(MIC_CDC_GETGAIN, &was);
    Result rs = 0;
    if (R_SUCCEEDED(rg) && was <= 119u && !g_micGainSet)
    {
        u32 g = g_cfg.micGain;
        rs = MicCdc(MIC_CDC_SETGAIN, &g);
        g_micGainSet = R_SUCCEEDED(rs);
        g_micGainWas = was;
    }
    if (R_FAILED(rp) || R_FAILED(rg) || R_FAILED(rs))
        Log("microphone: cdc:MIC SetPower %08lX, GetGain %08lX, SetGain %08lX", (u32)rp, (u32)rg, (u32)rs);
}

/* The console's gain again, unless a program has set its own since. Main thread; not while the
   system goes down (the codec's driver may be gone). */
static void MicGainBack(void)
{
    if (!g_micGainSet || g_shutdownSeen)
        return;
    g_micGainSet = false;
    u32 now = 0;
    if (R_FAILED(MicCdc(MIC_CDC_GETGAIN, &now)) || now != g_cfg.micGain)
        return;
    MicCdc(MIC_CDC_SETGAIN, &g_micGainWas);
}

/* Cleared and started (the clear bit works only with the enable bit off). */
static void MicArm(void)
{
    MIC_CNT = 0;
    MIC_CNT = 0x1000u;
    MIC_CNT = MIC_MINE;
}

static void MicPut(u32 twoSamples)
{
    *(u32 *)(MIC_VA + g_micPos % MIC_BYTES) = twoSamples;
    __atomic_store_n(&g_micPos, g_micPos + 4u, __ATOMIC_RELEASE);
}

/* Silence up to `behind` bytes before the clock. */
static void MicPad(u32 behind)
{
    const u32 want = (u32)((Ticks() - g_micStartTick) / (8192u * MIC_DIV)) * 2u & ~3u;
    if ((s32)(want - g_micPos) <= (s32)behind)
        return;
    while ((s32)(want - g_micPos) > 0)
    {
        MicPut(0);
        g_micSilence++;
    }
}

/* Two samples, silent or quieter right after the chip was switched on. */
static u32 MicFade(u32 w)
{
    if (g_micFresh >= MIC_MUTE + MIC_FADE)
        return w;
    const s32 k = g_micFresh < MIC_MUTE ? 0 : (s32)(g_micFresh - MIC_MUTE);
    g_micFresh += 2u;
    const s32 a = (s16)w * k / (s32)MIC_FADE, b = (s16)(w >> 16) * k / (s32)MIC_FADE;
    return ((u32)a & 0xFFFFu) | (u32)b << 16;
}


/* ---- The voice while a program samples (HOME Menu, 3DS Sound; O3DS 2026-12-04). mic:u puts the samples
   into a buffer the program shares with the mic module (its last 4 bytes: where the next sample goes);
   the module's mapping of it is mapped here as well and only read: the chip and mic:u are not touched.
   The format is measured: bytes a second against the rate (8 or 16 bits), the mean (signed or not). */
#define MIC_SHARE_VA   0x0B100000u
#define MIC_SHARE_MAX  0x80000u
#define MIC_OUT_HZ     16364u
static volatile bool g_micShare;         /* the thread may read the buffer */
static volatile bool g_micInShare;       /* it does right now (MicShareClose waits for it) */
static u16 g_micShareCnt;                /* MIC_CNT of the program whose buffer is mapped */
static u32 g_micShareSize, g_micShareHz; /* the mapping, the program's rate */
static u32 g_micShareLast, g_micShareSeen, g_micShareWidth, g_micShareUnsigned;
static u64 g_micShareFrom;
static u32 g_micSharePhase, g_micShareHave;   /* resampling: Q16 position, a sample waiting for its pair */
static s32 g_micSharePrev, g_micShareCur;
static u32 g_micShareGainWas;            /* HOME Menu's gain while ours is set for it (0: not set) */
static u32 g_micShareQ16 = 0x10000u;   /* the program's gain brought to the recorder's (HOME: 39, 12.5 dB less) */
static u32 g_micShareBytes, g_micShareMid[2], g_micShareN[2], g_micShareOdd, g_micSharePeak;
static const char *g_micShareFmt = "";
static u32 g_micShareTries;               /* maps tried in this recording (a log that cannot fill) */
static void MicShareClose(const char *why);

/* HOME Menu's gain while it samples (0.5 dB steps) */
static u32 MicHomeGain(void)
{
    return g_cfg.micGain + 12u > 119u ? 119u : g_cfg.micGain + 12u;
}

static void MicShareOut(s32 x)
{
    x = x > 32767 ? 32767 : x < -32768 ? -32768 : x;
    const u32 m = (u32)(x < 0 ? -x : x);
    if (m > g_micSharePeak)
        g_micSharePeak = m;
    if (!g_micShareHave)
    {
        g_micShareCur = x;
        g_micShareHave = 1;
        return;
    }
    g_micShareHave = 0;
    MicPut(((u32)g_micShareCur & 0xFFFFu) | (u32)x << 16);
}

/* One sample of the program's rate: out at MIC_OUT_HZ, linear between the samples. */
static void MicShareIn(s32 x)
{
    x = (s32)(((s64)x * (s32)g_micShareQ16) >> 16);
    const u32 step = (u32)(((u64)g_micShareHz << 16) / MIC_OUT_HZ);
    while (g_micSharePhase < 0x10000u)
    {
        MicShareOut(g_micSharePrev + (s32)(((s64)(x - g_micSharePrev) * (s32)g_micSharePhase) >> 16));
        g_micSharePhase += step;
    }
    g_micSharePhase -= 0x10000u;
    g_micSharePrev = x;
}

static s32 MicShareSample(const u8 *p)
{
    if (g_micShareWidth == 1)
        return g_micShareUnsigned ? ((s32)*p - 128) * 256 : (s32)(s8)*p * 256;
    const u16 v = (u16)(p[0] | p[1] << 8);
    return g_micShareUnsigned ? (s32)v - 32768 : (s32)(s16)v;
}

/* The mic thread, while a program samples. */
static void MicSharePoll(void)
{
    const u32 area = g_micShareSize - 4u;
    const u8 *buf = (const u8 *)MIC_SHARE_VA;
    const u32 off = *(volatile const u32 *)(MIC_SHARE_VA + area);
    if (off >= area)
    {
        g_micShareOdd++;
        MicPad(0);
        return;
    }
    if (!g_micShareSeen)
    {
        g_micShareSeen = 1;
        g_micShareLast = off;
        g_micShareFrom = Ticks();
        MicPad(0);
        return;
    }
    u32 n = (off + area - g_micShareLast) % area;
    if (!g_micShareWidth)   /* measuring: bytes against the time, the mean */
    {
        for (u32 i = 0; i < n; i++)
        {
            const u8 b = buf[(g_micShareLast + i) % area];
            const u32 hi = (g_micShareLast + i) & 1u;   /* 16 bits: the high bytes sit at odd offsets */
            const u32 mid = b >= 0x40u && b < 0xC0u;
            g_micShareMid[0] += mid;
            g_micShareN[0]++;
            g_micShareMid[1] += mid & hi;
            g_micShareN[1] += hi;
        }
        g_micShareBytes += n;
        g_micShareLast = off;
        MicPad(0);
        const u64 us = TicksToUs64(Ticks() - g_micShareFrom);
        if (us < 200000u || g_micShareBytes < 1024u)
            return;
        const u32 perSec = (u32)((u64)g_micShareBytes * 1000000u / us);
        g_micShareWidth = perSec > g_micShareHz * 3u / 2u ? 2u : 1u;
        /* quiet sound: unsigned bytes (8 bits, or the high ones of 16) sit near 0x80, signed near 0x00 / 0xFF */
        const u32 k = g_micShareWidth - 1u;
        g_micShareUnsigned = g_micShareMid[k] * 2u > g_micShareN[k];
        g_micShareFmt = g_micShareWidth == 1 ? (g_micShareUnsigned ? "8-bit unsigned" : "8-bit signed")
                                             : (g_micShareUnsigned ? "16-bit unsigned" : "16-bit signed");
        g_micSharePrev = 0;
        g_micSharePhase = 0;
        g_micShareHave = 0;
        return;
    }
    n -= n % g_micShareWidth;
    for (u32 i = 0; i < n; i += g_micShareWidth)
    {
        u8 s[2];
        s[0] = buf[(g_micShareLast + i) % area];
        s[1] = buf[(g_micShareLast + i + 1) % area];
        MicShareIn(MicShareSample(s));
    }
    g_micShareBytes += n;
    g_micShareLast = (g_micShareLast + n) % area;
    MicPad(MIC_LAG);
}

static void MicPoll(void)
{
    if (!g_micMine)
    {
        __atomic_store_n(&g_micInShare, true, __ATOMIC_SEQ_CST);
        /* only while the program still samples as it did when its buffer was mapped: once it stops, it
           may free the buffer before the main thread (MicStep) notices and unmaps it */
        if (__atomic_load_n(&g_micShare, __ATOMIC_SEQ_CST) && (MIC_CNT & MIC_CNT_SET) == g_micShareCnt)
            MicSharePoll();
        else
            MicPad(0);
        __atomic_store_n(&g_micInShare, false, __ATOMIC_SEQ_CST);
        return;
    }
    u16 c = MIC_CNT;
    if ((c & MIC_CNT_SET) != MIC_MINE)
    {
        g_micTaken = c | 1u;
        g_micYields++;
        g_micMine = false;   /* not touched until MicStep sees it free */
        return;
    }
    const bool over = (c & 0x0800u) != 0;
    for (u32 i = 0; i < 64u && !(c & 0x0100u); i++, c = MIC_CNT)
        MicPut(MicFade(MIC_FIFO));
    if (!over)
        MicPad(MIC_LAG);   /* the sound clock was off for a while */
    else if ((MIC_CNT & MIC_CNT_SET) == MIC_MINE)   /* it stopped by itself: again, the lost time is silence */
    {
        g_micFifoOver++;
        MicArm();
        MicPad(0);
    }
}

static void MicMain(void *arg)
{
    (void)arg;
    u64 last = Ticks();
    while (g_micRun)
    {
        const u64 now = Ticks();
        const u32 gap = TicksToUs(now - last);
        last = now;
        if (gap > g_micGapMax)
            g_micGapMax = gap;
        MicPoll();
        svcSleepThread(500 * 1000);
    }
}

static void MicFree(void)
{
    u32 out = 0;
    svcControlMemoryUnsafe(&out, MIC_VA, MIC_BYTES, MEMOP_FREE, (MemPerm)0);
}

/* Main thread, at a recording's start. The chip is switched on by MicStep. */
static void MicStart(bool on)
{
    g_micOn = false;
    g_micRc = 0;
    g_micStep = "";
    g_micPos = g_micRead = 0;
    g_micFresh = g_micWrittenUs = 0;
    g_micTaken = 0;
    g_micFreeAt = 0;
    g_micRecords = g_micLost = g_micOverruns = g_micFifoOver = g_micSilence = g_micPeak = g_micGapMax = g_micArms = g_micYields = 0;
    if (!on || g_micOpen)
        return;
    if (osGetMemRegionFree(MEMREGION_SYSTEM) < MIC_BYTES + MIC_MIN_FREE)
    {
        g_micStep = "memory low";
        g_micRc = (Result)0xE0000002;
        return;
    }
    u32 out = 0;
    g_micStep = "memory";
    g_micRc = svcControlMemoryUnsafe(&out, MIC_VA, MIC_BYTES, (MemOp)(MEMOP_ALLOC | MEMOP_REGION_SYSTEM),
                                     (MemPerm)(MEMPERM_READ | MEMPERM_WRITE));
    if (R_FAILED(g_micRc))
        return;
    g_micMine = false;
    g_micRun = true;
    g_micStartTick = Ticks();
    g_micThread = threadCreate(MicMain, NULL, 2 * KB, 0x10, 1, false);
    if (!g_micThread)   /* (CanUsePrivilegedPriority in rec3ds.rsf) */
        g_micThread = threadCreate(MicMain, NULL, 2 * KB, 0x18, 1, false);
    if (!g_micThread)
    {
        g_micRun = false;
        g_micStep = "thread";
        g_micRc = (Result)0xE0000004;
        MicFree();
        return;
    }
    g_micOpen = true;
    g_micStep = "";
}

/* Main thread, once the ring and g_recStartTick are this recording's. Not in MicStart: the converter
   may run between, and it wrote a record into a ring being reset, timed from the replay buffer's
   start (7.6 s late, O3DS 2026-12-03). */
static void MicGo(void)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    g_micOn = g_micOpen;
}

/* Main thread, with the converter out of DrainAudio and g_micOn off. */
static void MicClose(void)
{
    if (g_micRc)
        Log("microphone: not recorded, %s (%08lX)", g_micStep, (u32)g_micRc);
    if (!g_micOpen)
        return;
    g_micRun = false;
    threadJoin(g_micThread, U64_MAX);
    threadFree(g_micThread);
    g_micThread = NULL;
    MicShareClose("the recording stopped");
    g_micShareTries = 0;
    if (g_micMine && (MIC_CNT & MIC_CNT_SET) == MIC_MINE)
    {
        MIC_CNT = 0;
        MIC_CNT = 0x1000u;
        MIC_CNT = 0;
    }
    g_micMine = false;
    MicGainBack();
    MicFree();
    g_micOpen = false;
    Log("microphone: %lu records, %lu lost (ring full), %lu overruns (memory), %lu (chip), %lu ms of silence put in, peak %lu, "
        "polls up to %lu us apart, switched on %lu times, given to a program %lu times", g_micRecords, g_micLost, g_micOverruns,
        g_micFifoOver, (u32)((u64)g_micSilence * 1000u / 8182u), g_micPeak, g_micGapMax, g_micArms, g_micYields);
}

/* For the log, with mic=on, in a recording or not: who uses the microphone and for how long. HOME Menu
   samples by itself at times and the voice is silent then; why is not known (O3DS 2026-12-03). */
static void MicWatch(u16 cnt)
{
    static u16 was;
    static u64 since;
    static u32 lines;
    const bool used = (cnt & MIC_CNT_ON) && cnt != MIC_MINE;
    if (cnt == was || lines >= 200u)
        return;
    const bool wasUsed = (was & MIC_CNT_ON) && was != MIC_MINE;
    was = cnt;
    if (!g_micRun)   /* only around a recording with the voice: HOME Menu samples on every visit */
    {
        since = 0;
        return;
    }
    if (!used && !wasUsed)
        return;
    lines++;
    const u64 tid = ApplicationTid();
    u32 gain = 0;
    MicCdc(MIC_CDC_GETGAIN, &gain);
    if (used)
        since = Ticks();
    Log("microphone watch: %s%s, MIC_CNT %04X (%lu Hz), application %016llX, applet %016llX, APT in front %03lX, gain %lu, "
        "SNDEXCNT %08lX, %s", used ? "A PROGRAM SAMPLES" : "free again", used && !tid ? " (no application: HOME Menu?)" : "", cnt,
        (u32)(32728u / ((cnt >> 2 & 3u) + 1u)), tid, g_appletTid, AptActiveApplet(), gain, MIC_SNDEXT,
        g_recording ? g_replay ? "the replay buffer runs" : "a recording runs" : "not recording");
    if (!used && since)
        Log("microphone watch: it sampled for %lu ms", (u32)((Ticks() - since) / (SYSCLOCK_ARM11 / 1000u)));
}


/* Main thread: the buffer of the program that samples now, mapped for the mic thread. */
static Handle g_micShareProc;

static Handle MicModule(void)
{
    u32 pids[64];
    s32 n = 0;
    if (R_FAILED(svcGetProcessList(&n, pids, 64)))
        return 0;
    for (s32 i = 0; i < n; i++)
    {
        Handle h = 0;
        s64 tid = 0;
        if (R_FAILED(svcOpenProcess(&h, pids[i])))
            continue;
        /* the mic module (0004013000002002; a New 3DS variant would have 2 in the low word's top nibble,
           as autostart compares them) */
        if (R_SUCCEEDED(svcGetProcessInfo(&tid, h, 0x10001)) && ((u64)tid & ~0xF0000000ull) == 0x0004013000002002ull)
        {
            static bool logged;
            if (!logged)
                Log("microphone share: mic module %016llX (pid %lu)", (u64)tid, pids[i]);
            logged = true;
            return h;
        }
        svcCloseHandle(h);
    }
    return 0;
}

static void MicShareOpen(u16 cnt)
{
    if (g_micShare || g_micShareTries >= 40u)
        return;
    g_micShareTries++;
    const Handle proc = MicModule();
    if (!proc)
    {
        Log("microphone share: the mic module was not found");
        return;
    }
    /* its shared memory: the program's buffer (and whatever else it shares: all logged) */
    u32 best = 0, bestSize = 0, at = 0x00100000u;
    char list[200];
    int len = 0;
    for (u32 i = 0; i < 200u && at < 0x40000000u; i++)
    {
        MemInfo mi;
        PageInfo pi;
        if (R_FAILED(svcQueryProcessMemory(&mi, &pi, proc, at)) || mi.base_addr + mi.size <= at)
            break;
        if (mi.state == MEMSTATE_SHARED && (mi.perm & MEMPERM_READ))
        {
            if (len < (int)sizeof(list) - 24)
                len += snprintf(list + len, sizeof(list) - (size_t)len, " %08lX+%lX", (u32)mi.base_addr, (u32)mi.size);
            /* a program's buffer is in the shared-memory range; 1FF80000 (config / shared page) is every process's */
            if (mi.base_addr >= 0x10000000u && mi.base_addr < 0x14000000u && mi.size <= MIC_SHARE_MAX && mi.size > bestSize)
            {
                best = mi.base_addr;
                bestSize = mi.size;
            }
        }
        at = mi.base_addr + mi.size;
    }
    list[len] = 0;
    if (!best)
    {
        Log("microphone share: no shared memory in the mic module (%s)", len ? list : "none");
        svcCloseHandle(proc);
        return;
    }
    const Result rc = svcMapProcessMemoryEx(CUR_PROCESS_HANDLE, MIC_SHARE_VA, proc, best, bestSize, 0);
    if (R_FAILED(rc))
    {
        Log("microphone share: map %08lX+%lX failed %08lX (shared:%s)", best, bestSize, (u32)rc, list);
        svcCloseHandle(proc);
        return;
    }
    g_micShareProc = proc;
    g_micShareCnt = cnt;
    g_micShareSize = bestSize;
    g_micShareHz = 32728u / ((cnt >> 2 & 3u) + 1u);
    g_micShareSeen = g_micShareWidth = g_micShareBytes = g_micShareOdd = g_micSharePeak = 0;
    g_micShareMid[0] = g_micShareMid[1] = g_micShareN[0] = g_micShareN[1] = 0;
    g_micShareFmt = "";
    /* the codec's gain goes in 0.5 dB steps: ×10^(1/40) (Q16 69421) a step, up to ×8 */
    u32 gain = g_cfg.micGain;
    MicCdc(MIC_CDC_GETGAIN, &gain);
    /* HOME Menu samples at gain 39 and gets 8 bits: quiet speech is 1-2 steps of them. Ours while it does
       (HOME only listens; an application's own recording keeps its gain), its own back at the end. */
    /* 6 dB over the recorder's: 8 kHz has no sound above 4 kHz, the voice sounds quieter than it is */
    g_micShareGainWas = 0;
    if (gain < MicHomeGain() && AptActiveApplet() == 0x101u)
    {
        u32 g = MicHomeGain();
        if (R_SUCCEEDED(MicCdc(MIC_CDC_SETGAIN, &g)))
        {
            g_micShareGainWas = gain + 1u;
            gain = g_cfg.micGain;   /* its 6 dB more stay */
        }
    }
    u32 q = 0x10000u;
    for (u32 g = gain; g < g_cfg.micGain && q < 0x80000u; g++)
        q = (u32)(((u64)q * 69421u) >> 16);
    for (u32 g = g_cfg.micGain; g < gain && g < 119u; g++)
        q = (u32)(((u64)q << 16) / 69421u);
    g_micShareQ16 = q;
    Log("microphone share: reading %08lX+%lX at %lu Hz, MIC_CNT %04X, gain %lu (x%lu/256) (shared:%s), next sample at %lX",
        best, bestSize, g_micShareHz, cnt, g_micShareGainWas ? MicHomeGain() : gain, q >> 8, list, *(volatile const u32 *)(MIC_SHARE_VA + bestSize - 4u));
    __atomic_store_n(&g_micShare, true, __ATOMIC_SEQ_CST);
}

static void MicShareClose(const char *why)
{
    if (!g_micShare && !g_micShareProc)
        return;
    __atomic_store_n(&g_micShare, false, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&g_micInShare, __ATOMIC_SEQ_CST))   /* a poll reading it now */
        svcSleepThread(200 * 1000);
    svcUnmapProcessMemoryEx(CUR_PROCESS_HANDLE, MIC_SHARE_VA, g_micShareSize);
    svcCloseHandle(g_micShareProc);
    g_micShareProc = 0;
    u32 now = 0;
    bool back = false;   /* HOME Menu sets its own when it stops (43): then nothing to give back */
    if (g_micShareGainWas && !g_shutdownSeen && R_SUCCEEDED(MicCdc(MIC_CDC_GETGAIN, &now)) && now == MicHomeGain())
    {
        u32 g = g_micShareGainWas - 1u;
        back = R_SUCCEEDED(MicCdc(MIC_CDC_SETGAIN, &g));
    }
    Log("microphone share: stopped (%s): %lu bytes, %s, peak %lu, bad offsets %lu%s", why, g_micShareBytes,
        g_micShareWidth ? g_micShareFmt : "format not measured", g_micSharePeak, g_micShareOdd,
        back ? ", HOME Menu's gain given back" : g_micShareGainWas ? ", HOME Menu set its own gain" : "");
    g_micShareGainWas = 0;
}

/* Every round of the main loop: the log, and the chip switched on when nobody samples. */
static void MicStep(u32 nid)
{
    if (!g_cfg.mic || g_shutdownSeen || g_lidShut)
        return;
    /* Not recording: the register only for the watch, four times a second, and not in the second after a
       program came or went (System Settings closing: a kernel panic in ptm, 2026-12-04; cause unproven). */
    static u64 quietTill, lastRead;
    const u64 now = Ticks();
    if (nid == 0x10C || (nid >= 0x110 && nid <= 0x113))
        quietTill = now + SYSCLOCK_ARM11;
    if (!g_micRun && (now < quietTill || now - lastRead < SYSCLOCK_ARM11 / 4))
        return;
    lastRead = now;
    const u16 cnt = MIC_CNT & MIC_CNT_SET;
    MicWatch(cnt);
    static u16 seen;
    if (cnt != seen)
    {
        seen = cnt;
        const u32 front = (cnt & MIC_CNT_ON) && cnt != MIC_MINE ? AptActiveApplet() : 0x101u;
        if (front == 0x300u || front == 0)   /* 0: APT cannot say; the application may be in front */
        {
            const u64 tid = ApplicationTid();
            if (tid && tid != g_micShyTid)
                Log("microphone: %016llX samples by itself%s, left to it until it is closed", tid,
                    front ? "" : " (or HOME Menu: APT did not answer)");
            if (tid)
                g_micShyTid = tid;
        }
    }
    if (!g_micRun || g_micMine)
        return;
    if (g_micTaken)
    {
        g_micTaken = 0;
        MicGainBack();
    }
    if (cnt & MIC_CNT_ON)
    {
        g_micFreeAt = 0;
        if (g_micShare && cnt != g_micShareCnt)
            MicShareClose("another rate");
        MicShareOpen(cnt);
        return;
    }
    MicShareClose("the program stopped sampling");
    if (!g_micFreeAt)
        g_micFreeAt = Ticks();
    if ((g_micArms || g_micShyTid) && Ticks() - g_micFreeAt < SYSCLOCK_ARM11 / 2)   /* half a second free after a program */
        return;
    if (g_micShyTid)
    {
        if (ApplicationTid() == g_micShyTid)
        {
            g_micFreeAt = Ticks();   /* asked again in half a second */
            return;
        }
        Log("microphone: %016llX is closed, the voice goes on", g_micShyTid);
        g_micShyTid = 0;
    }
    MicPower();
    if (MIC_CNT & MIC_CNT_ON)
        return;
    g_micFreeAt = 0;
    g_micFresh = 0;
    MicArm();
    g_micArms++;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    g_micMine = true;
}

/* The game's frame of `us` may go into the ring: the voice is MIC_AHEAD_US further already, so the
   readers need no delay line. Not waited for longer than 150 ms, nor once the recording stops. */
static bool MicAhead(u32 us, u32 nowUs)
{
    return !g_micOn || !g_recording || g_micWrittenUs >= us + MIC_AHEAD_US || (s32)(nowUs - us) > 150000;
}

/* Converter / packer (inside DrainAudio): whole chunks of new samples into the ring, up to the game's
   next waiting frame: far ahead of the game's sound, readers would take it for a silent game. */
static void DrainMic(void)
{
    const u32 pos = __atomic_load_n(&g_micPos, __ATOMIC_ACQUIRE);
    if (pos - g_micRead > MIC_BYTES - MIC_MARGIN)
    {
        g_micOverruns++;
        g_micRead = pos - (MIC_BYTES - MIC_MARGIN);
    }
    for (; pos - g_micRead >= MIC_CHUNK * 2u; g_micRead += MIC_CHUNK * 2u)
    {
        const u64 at = g_micStartTick + MicSampleTicks(g_micRead / 2u);
        if (at < g_recStartTick)   /* the thread starts a little before the recording */
            continue;
        const AudioItem *const aq = g_aq;   /* read once: the stop sets it to NULL (DrainAudioImpl) */
        if (aq && g_aqTail != __atomic_load_n(&g_aqHead, __ATOMIC_ACQUIRE) &&
            TicksToUs(at - g_recStartTick) > aq[g_aqTail % g_aqCap].timeUs + MIC_AHEAD_US)
            break;
        g_micWrittenUs = TicksToUs(at + MicSampleTicks(MIC_CHUNK) - g_recStartTick);
        u32 adv = 0;
        R3dRecHeader *h = RingReserve(MIC_CHUNK * 2u, &adv);
        if (!h)
        {
            g_micLost++;
            continue;
        }
        const u32 from = g_micRead % MIC_BYTES;
        const u32 n = MIC_BYTES - from < MIC_CHUNK * 2u ? MIC_BYTES - from : MIC_CHUNK * 2u;
        s16 *pcm = (s16 *)(h + 1);
        memcpy(pcm, (const u8 *)MIC_VA + from, n);
        memcpy((u8 *)pcm + n, (const u8 *)MIC_VA, MIC_CHUNK * 2u - n);
        for (u32 i = 0; i < MIC_CHUNK; i += 4)
        {
            const u32 a = (u32)(pcm[i] < 0 ? -pcm[i] : pcm[i]);
            if (a > g_micPeak)
                g_micPeak = a;
        }
        h->magic = R3D_MAGIC_VOICE;
        h->len = MIC_CHUNK * 2u;
        h->timeUs = TicksToUs(at - g_recStartTick);
        h->screen = R3D_STREAM_VOICE;
        h->srcFormat = MIC_DIV - 1u;
        h->cols = MIC_CHUNK;
        NoteEnd(g_micWrittenUs);
        RingCommit(adv);
        g_micRecords++;
    }
}
