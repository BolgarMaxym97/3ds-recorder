/* main.c, part: S1 network spike (make REC_NETBENCH=1 only; a normal build has none of it).
   Not compiled alone: main.c includes every part in order.

   How fast can this module send over Wi-Fi beside a game, and what does it cost the game?
   tools/netbench.py on the PC connects to port NB_PORT and sends one line:
     base sec=N                       nothing is sent: the game's swaps alone
     tcp  sec=N kb=K prio=P           made-up bytes on this connection, K KB per send()
     udp  sec=N rate=R port=Q prio=P  made-up packets to the caller's port Q at R KB/s
     any test: idle=1                 also counts each core's idle time (not while recording; a
                                      test of its own, as the counting threads warm the caches)
     S1b: tcp block=1 (blocking send), snd=K (SO_SNDBUF); udp pkt=N (bytes a packet);
          any test: core=0 (the calling thread on the game's core)
     cfg  soc=K ndm=0|1               the sockets are made again with a buffer of K KB, with or without
                                      the network daemon's exclusive state; back to the defaults by
                                      itself after 45 s without a client
     rec / stop                       start / stop a recording
     last                             the last test's result (one line)
   The sockets exist only while one program (or HOME Menu alone) has been running for a while, and
   go when it changes, at the lid, at HOME in an extended-memory game and when the system ends. */
#ifndef REC_NETBENCH
#define NB_HOLD false
#else

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>

#define NB_PORT       8077
#define NB_SOC_VA     0x09000000u          /* free between the heap and BIG_VA */
#define NB_SOC_KB     384u                 /* the default (0x60000, as Luma's); the app and wifibench have 1024 */
static u32 g_nbSocKb = NB_SOC_KB, g_nbNdm = 1;
static volatile bool g_nbReopen;
#define NB_SOC_SIZE   (g_nbSocKb * KB)
#define NB_LEAVE_FREE (1700u * KB)         /* SYSTEM memory left besides the sockets' buffer */
#define NB_APP_WAIT   (10ull * SYSCLOCK_ARM11)
#define NB_HOME_WAIT  (60ull * SYSCLOCK_ARM11)
#define NB_PKT        1400u                /* UDP payload: one Ethernet frame */
#define NB_MAX_SEND   (16u * KB)

static volatile bool g_nbStop;             /* the threads must end */
static volatile bool g_nbActive;           /* the server thread runs (the main loop watches the lid) */
static Thread g_nbThread, g_nbMon;
static volatile bool g_nbMonStop, g_nbCount;
static volatile u32 g_nbSwaps[2];
static u8 g_nbBuf[NB_MAX_SEND];
static char g_nbLast[768] = "none\n";

/* "Stream mode": while the PC tests, and 20 s after its last request, the replay buffer is off so the
   card, the memory and the processor are the stream's. Only this flag: the setting stays, and the
   buffer starts again by itself afterwards. */
static volatile bool g_nbBusy;
static volatile u32 g_nbBusyMs;            /* osGetTime() of the last request, low 32 bits; 0: none */
static bool NbHold(void)
{
    return g_nbActive && (g_nbBusy || (g_nbBusyMs && (u32)osGetTime() - g_nbBusyMs < 20000u));
}
#define NB_HOLD NbHold()

/* ---- the game's swaps: the address the LCD shows, every 4 ms (a 60 fps game changes it every 16.7) */
static u32 NbShown(u32 sc)
{
    return (REG32(PDC_VA(sc) + 0x78) & 1u) ? REG32(PDC_VA(sc) + 0x6C) : REG32(PDC_VA(sc) + 0x68);
}

static void NbMonMain(void *arg)
{
    (void)arg;
    u32 was[2] = { 0, 0 };
    bool first = true;
    while (!g_nbMonStop)
    {
        if (g_nbCount && !g_lidShut && !g_shutdownSeen)   /* asleep: the LCD registers must not be read */
        {
            for (u32 sc = 0; sc < 2; sc++)
            {
                const u32 pa = NbShown(sc);
                if (!first && pa != was[sc])
                    g_nbSwaps[sc]++;
                was[sc] = pa;
            }
            first = false;
        }
        else
            first = true;
        svcSleepThread(4 * 1000 * 1000);
    }
}

/* ---- one test */
typedef struct {
    u64 bytes, usSum;
    u32 calls, usMax, again, errors, packets;
    u32 gapMaxMs, gaps50, gaps200, gaps500;   /* time between two sends that went through */
    int err;
} NbStat;

static u32 NbArg(const char *line, const char *key, u32 def)
{
    const char *p = strstr(line, key);
    return p ? (u32)strtoul(p + strlen(key), NULL, 10) : def;
}

/* One send(): true when bytes went. EAGAIN is the buffer being full, anything else ends the test. */
static bool NbSend(NbStat *s, int fd, const void *data, u32 len, const struct sockaddr_in *to, u64 *lastOk, int *sent)
{
    const u64 t0 = Ticks();
    const int n = to ? sendto(fd, data, len, 0, (const struct sockaddr *)to, sizeof(*to)) : send(fd, data, len, 0);
    const int e = errno;
    const u64 t1 = Ticks();
    const u32 us = TicksToUs(t1 - t0);
    s->calls++;
    s->usSum += us;
    if (us > s->usMax)
        s->usMax = us;
    *sent = n;
    if (n <= 0)
    {
        if (n < 0 && (e == EAGAIN || e == EWOULDBLOCK))
            s->again++;
        else
        {
            s->errors++;
            s->err = n < 0 ? e : 0;
        }
        return false;
    }
    const u32 gap = TicksToUs(t1 - *lastOk) / 1000u;
    if (gap > s->gapMaxMs)
        s->gapMaxMs = gap;
    s->gaps50 += gap >= 50u;
    s->gaps200 += gap >= 200u;
    s->gaps500 += gap >= 500u;
    *lastOk = t1;
    s->bytes += (u32)n;
    return true;
}

static void NbTest(int c, const char *line, const struct sockaddr_in *peer)
{
    const bool tcp = !strncmp(line, "tcp", 3), udp = !strncmp(line, "udp", 3);
    u32 sec = NbArg(line, "sec=", 10), kb = NbArg(line, "kb=", 4), rate = NbArg(line, "rate=", 400);
    u32 prio = NbArg(line, "prio=", 0x3E), pkt = NbArg(line, "pkt=", NB_PKT);
    const u32 block = NbArg(line, "block=", 0), snd = NbArg(line, "snd=", 0), core = NbArg(line, "core=", 1);
    pkt = pkt < 16u ? 16u : pkt > NB_PKT ? NB_PKT : pkt;
    if (tcp && snd)
    {
        const int v = (int)((snd > 512u ? 512u : snd) * KB);
        if (setsockopt(c, SOL_SOCKET, SO_SNDBUF, &v, sizeof(v)) < 0)
            Log("netbench: SO_SNDBUF %d refused (errno %d)", v, errno);
    }
    if (tcp && block)
        fcntl(c, F_SETFL, fcntl(c, F_GETFL, 0) & ~O_NONBLOCK);
    sec = sec < 1u ? 1u : sec > 300u ? 300u : sec;
    kb = kb < 1u ? 1u : kb > NB_MAX_SEND / KB ? NB_MAX_SEND / KB : kb;
    rate = rate < 1u ? 1u : rate > 4000u ? 4000u : rate;
    prio = prio < 0x20u ? 0x20u : prio > 0x3Fu ? 0x3Fu : prio;
    struct sockaddr_in to = *peer;
    to.sin_port = htons((u16)NbArg(line, "port=", NB_PORT));
    int u = -1;
    if (udp)
    {
        u = socket(AF_INET, SOCK_DGRAM, 0);
        if (u < 0)
        {
            snprintf(g_nbLast, sizeof(g_nbLast), "error udp socket errno=%d\n", errno);
            return;
        }
        fcntl(u, F_SETFL, fcntl(u, F_GETFL, 0) | O_NONBLOCK);
    }
    NbStat s;
    memset(&s, 0, sizeof(s));
    const int recWas = g_recording ? g_replay ? 2 : 1 : 0;
    const u32 recTop = g_shared.framesTop, recBot = g_shared.framesBot, recDrop = g_dropped;
    Thread idle[2] = { NULL, NULL };
    const bool idleOn = NbArg(line, "idle=", 0) && !g_recording;
    g_probeStop = false;
    g_probeCount[0] = g_probeCount[1] = 0;
    for (u32 core = 0; idleOn && core < 2u; core++)
        idle[core] = threadCreate(ProbeMain, (void *)core, 2 * KB, 0x3F, (s32)core, false);
    svcSetThreadPriority(CUR_THREAD_HANDLE, (s32)prio);
    g_nbSwaps[0] = g_nbSwaps[1] = 0;
    g_nbCount = true;
    const u64 start = Ticks(), end = start + (u64)sec * SYSCLOCK_ARM11;
    u64 lastOk = start;
    u32 seq = 0;
    while (!g_nbStop && Ticks() < end && !s.errors)
    {
        int n = 0;
        if (tcp)
        {
            if (!NbSend(&s, c, g_nbBuf, kb * KB, NULL, &lastOk, &n) && !s.errors)
            {
                struct pollfd pf = { .fd = c, .events = POLLOUT, .revents = 0 };
                poll(&pf, 1, 20);
            }
        }
        else if (udp)
        {
            const u64 due = (u64)TicksToUs64(Ticks() - start) * rate * KB / 1000000u;
            for (u32 i = 0; i < 8u && (u64)seq * pkt < due && !s.errors; i++)
            {
                memcpy(g_nbBuf, &seq, 4);
                if (!NbSend(&s, u, g_nbBuf, pkt, &to, &lastOk, &n))
                    break;
                seq++;
            }
            svcSleepThread(1000 * 1000);
        }
        else
            svcSleepThread(50 * 1000 * 1000);
    }
    const u32 ms = (u32)(TicksToUs64(Ticks() - start) / 1000u);
    g_nbCount = false;
    const u32 sw0 = g_nbSwaps[0], sw1 = g_nbSwaps[1];
    s.packets = seq;
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3E);
    g_probeStop = true;
    for (u32 core = 0; core < 2u; core++)
        if (idle[core] && R_SUCCEEDED(threadJoin(idle[core], 2000ull * 1000 * 1000)))
            threadFree(idle[core]);
    if (u >= 0)
        close(u);
    const u32 d = ms ? ms : 1u;
    snprintf(g_nbLast, sizeof(g_nbLast),
             "kind=%s ms=%lu kbps=%lu bytes=%llu calls=%lu avg_us=%lu max_us=%lu send_pct=%lu again=%lu errors=%lu errno=%d "
             "packets=%lu gap_max_ms=%lu gaps50=%lu gaps200=%lu gaps500=%lu swaps_top_x10=%lu swaps_bot_x10=%lu "
             "rec=%d rec_top=%lu rec_bot=%lu rec_dropped=%lu stopped=%d prio=%lu kb=%lu rate=%lu "
             "idle=%d idle0=%lu idle1=%lu block=%lu snd=%lu core=%lu pkt=%lu soc=%lu ndm=%lu\n",
             tcp ? "tcp" : udp ? "udp" : "base", ms, (u32)(s.bytes * 1000u / d / KB), s.bytes, s.calls,
             s.calls ? (u32)(s.usSum / s.calls) : 0u, s.usMax, (u32)(s.usSum / 10u / d), s.again, s.errors, s.err, s.packets,
             s.gapMaxMs, s.gaps50, s.gaps200, s.gaps500, (u32)((u64)sw0 * 10000u / d), (u32)((u64)sw1 * 10000u / d),
             recWas, g_shared.framesTop - recTop, g_shared.framesBot - recBot, g_dropped - recDrop, (int)g_nbStop, prio, kb, rate,
             (int)idleOn, (u32)((u64)g_probeCount[0] * 1000u / d), (u32)((u64)g_probeCount[1] * 1000u / d),
             block, snd, core, pkt, g_nbSocKb, g_nbNdm);
    Log("netbench: %s", g_nbLast);
}

typedef struct { int c; const char *line; const struct sockaddr_in *peer; } NbJob;
static void NbJobMain(void *arg)
{
    const NbJob *j = arg;
    NbTest(j->c, j->line, j->peer);
}

static void NbRun(int c, const char *line, const struct sockaddr_in *peer)
{
    NbJob j = { c, line, peer };
    Thread t = NbArg(line, "core=", 1) ? NULL : threadCreate(NbJobMain, &j, 8 * KB, 0x3E, 0, false);
    if (!t)
    {
        NbTest(c, line, peer);
        return;
    }
    threadJoin(t, U64_MAX);
    threadFree(t);
}

/* ---- the server */
static void NbSay(int c, const char *text)
{
    send(c, text, strlen(text), 0);
}

static void NbClient(int c, const struct sockaddr_in *peer)
{
    char line[96];
    u32 n = 0;
    fcntl(c, F_SETFL, fcntl(c, F_GETFL, 0) | O_NONBLOCK);
    const u64 until = Ticks() + 3ull * SYSCLOCK_ARM11;
    while (!g_nbStop && n < sizeof(line) - 1u && Ticks() < until)
    {
        struct pollfd pf = { .fd = c, .events = POLLIN, .revents = 0 };
        if (poll(&pf, 1, 100) <= 0)
            continue;
        const int r = recv(c, line + n, sizeof(line) - 1u - n, 0);
        if (r <= 0)
            break;
        n += (u32)r;
        if (memchr(line, '\n', n))
            break;
    }
    line[n] = 0;
    if (!strncmp(line, "last", 4))
        NbSay(c, g_nbLast);
    else if (!strncmp(line, "rec", 3) || !strncmp(line, "stop", 4))
    {
        g_shared.cmd = line[0] == 'r' ? REC_CMD_START : REC_CMD_STOP;
        NbSay(c, "ok\n");
    }
    else if (!strncmp(line, "base", 4) || !strncmp(line, "tcp", 3) || !strncmp(line, "udp", 3))
        NbRun(c, line, peer);
    else if (!strncmp(line, "cfg", 3))
    {
        const u32 kb = NbArg(line, "soc=", NB_SOC_KB) & ~3u;
        g_nbSocKb = kb < 128u ? 128u : kb > 2048u ? 2048u : kb;
        g_nbNdm = NbArg(line, "ndm=", 1);
        g_nbReopen = true;
        NbSay(c, "ok\n");
    }
    else
        NbSay(c, "error unknown command\n");
    shutdown(c, SHUT_RDWR);
    close(c);
}

static void NbServe(void)
{
    u32 mem = 0, out = 0;
    bool soc = false, ac = false, ndm = false, entered = false, locked = false;
    int srv = -1;
    const u32 freeKb = osGetMemRegionFree(MEMREGION_SYSTEM) / KB;   /* once: no polling of it (FFF1C1D8) */
    Result rc = -1, rcEnter = -1, rcLock = -1;
    const u32 socSize = NB_SOC_SIZE;
    if (freeKb < (NB_LEAVE_FREE + socSize) / KB)
    {
        Log("netbench: not started, SYSTEM free %lu KB", freeKb);
        goto end;
    }
    rc = svcControlMemoryUnsafe(&mem, NB_SOC_VA, socSize, (MemOp)(MEMOP_ALLOC | MEMOP_REGION_SYSTEM),
                                (MemPerm)(MEMPERM_READ | MEMPERM_WRITE));
    if (R_FAILED(rc))
    {
        mem = 0;
        Log("netbench: no memory for the sockets (rc %08lX)", (u32)rc);
        goto end;
    }
    u32 wifi = 0;
    ac = R_SUCCEEDED(acInit());
    if (ac)
        ACU_GetWifiStatus(&wifi);
    rc = socInit((u32 *)mem, socSize);
    if (R_FAILED(rc))
    {
        Log("netbench: socInit failed (rc %08lX, Wi-Fi status %lu)", (u32)rc, wifi);
        goto end;
    }
    soc = true;
    ndm = g_nbNdm && R_SUCCEEDED(ndmuInit());
    if (ndm)
    {
        rcEnter = NDMU_EnterExclusiveState(NDM_EXCLUSIVE_STATE_INFRASTRUCTURE);
        entered = R_SUCCEEDED(rcEnter);
        if (entered)
            locked = R_SUCCEEDED(rcLock = NDMU_LockState());
    }
    u32 ip = 0;
    for (u32 i = 0; i < 60u && !g_nbStop; i++)   /* Wi-Fi may come up a while after the state change */
    {
        ip = (u32)gethostid();
        if (ip && ip != 0x0100007Fu && ip != 0xFFFFFFFFu)
            break;
        svcSleepThread(500 * 1000 * 1000);
    }
    if (ac)
        ACU_GetWifiStatus(&wifi);
    srv = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(NB_PORT);
    a.sin_addr.s_addr = INADDR_ANY;
    const bool up = srv >= 0 && bind(srv, (struct sockaddr *)&a, sizeof(a)) == 0 && listen(srv, 1) == 0;
    Log("netbench: %s at %lu.%lu.%lu.%lu:%d (errno %d, Wi-Fi status %lu, ndm enter %08lX lock %08lX, SYSTEM free was %lu KB, "
        "title %016llX)", up ? "listens" : "NO server", ip & 255u, ip >> 8 & 255u, ip >> 16 & 255u, ip >> 24, NB_PORT,
        up ? 0 : errno, wifi, (u32)rcEnter, (u32)rcLock, freeKb, ApplicationTid());
    if (up)
        fcntl(srv, F_SETFL, fcntl(srv, F_GETFL, 0) | O_NONBLOCK);
    u64 seen = Ticks();
    while (up && !g_nbStop && !g_nbReopen)
    {
        if ((g_nbSocKb != NB_SOC_KB || !g_nbNdm) && Ticks() - seen > 45ull * SYSCLOCK_ARM11)
        {
            Log("netbench: no client with soc %lu KB, ndm %lu: the defaults again", g_nbSocKb, g_nbNdm);
            break;
        }
        struct pollfd pf = { .fd = srv, .events = POLLIN, .revents = 0 };
        if (poll(&pf, 1, 200) <= 0)
        {
            svcSleepThread(20 * 1000 * 1000);   /* also when poll itself fails at once */
            continue;
        }
        struct sockaddr_in peer;
        socklen_t len = sizeof(peer);
        const int c = accept(srv, (struct sockaddr *)&peer, &len);
        if (c >= 0)
        {
            g_nbBusy = true;
            NbClient(c, &peer);
            seen = Ticks();
            g_nbBusyMs = (u32)osGetTime() | 1u;
            g_nbBusy = false;
        }
        else
            svcSleepThread(20 * 1000 * 1000);
    }
end:
    if (srv >= 0)
        close(srv);
    if (locked)
        NDMU_UnlockState();
    if (entered)
        NDMU_LeaveExclusiveState();
    if (ndm)
        ndmuExit();
    if (soc)
        socExit();
    if (ac)
        acExit();
    if (mem && R_FAILED(rc = svcControlMemoryUnsafe(&out, mem, socSize, MEMOP_FREE, (MemPerm)0)))
        Log("netbench: the sockets' memory was not given back (rc %08lX)", (u32)rc);
    Log("netbench: closed (soc %lu KB, ndm %lu)", g_nbSocKb, g_nbNdm);
}

static void NbMain(void *arg)
{
    (void)arg;
    g_nbSocKb = NB_SOC_KB;
    g_nbNdm = 1;
    for (;;)
    {
        g_nbReopen = false;
        NbServe();
        if (g_nbStop)
            break;
        if (!g_nbReopen)   /* it ended by itself: once more with the defaults, unless it had them */
        {
            if (g_nbSocKb == NB_SOC_KB && g_nbNdm)
                break;
            g_nbSocKb = NB_SOC_KB;
            g_nbNdm = 1;
        }
        svcSleepThread(500 * 1000 * 1000);
    }
    g_nbActive = false;
}

/* ---- the main loop's side */
static u32 g_nbPid;        /* the program seen (0: HOME Menu alone) */
static u64 g_nbSince;      /* since when; 0: look again */
static u64 g_nbLook;
static bool g_nbTried;     /* this program had its server (closed early: not again until it changes) */

/* Asks the threads to end and takes them away once they have (waits at most waitMs). */
static bool NbReap(u32 waitMs)
{
    if (!g_nbThread)
        return true;
    if (R_FAILED(threadJoin(g_nbThread, (u64)waitMs * 1000000ull)) || g_nbActive)
        return false;
    threadFree(g_nbThread);
    g_nbThread = NULL;
    g_nbMonStop = true;
    if (g_nbMon && R_SUCCEEDED(threadJoin(g_nbMon, 1000ull * 1000 * 1000)))
        threadFree(g_nbMon);
    g_nbMon = NULL;
    return true;
}

static void NetBenchTick(u32 nid, bool lidClosed, bool appOnScreen)
{
    const bool extMem = OS_KernelConfig->app_memtype != 0 && OS_KernelConfig->app_memtype < 6;
    const bool changed = nid == 0x10C || (nid >= 0x110 && nid <= 0x113);
    if (changed)
        g_nbSince = 0;
    if (changed || lidClosed || g_shutdownSeen || appOnScreen || (nid == 0x204 && extMem))
        g_nbStop = true;
    if (g_nbThread && g_nbStop)
        NbReap(0);
    if (lidClosed || g_shutdownSeen || appOnScreen)
    {
        g_nbSince = 0;   /* waits anew afterwards */
        return;
    }
    const u64 now = Ticks();
    if (now - g_nbLook < 2ull * SYSCLOCK_ARM11)
        return;
    g_nbLook = now;
    const u32 pid = ApplicationPid();
    if (!g_nbSince || pid != g_nbPid)
    {
        if (g_nbSince)
            g_nbStop = true;
        g_nbPid = pid;
        g_nbSince = now;
        g_nbTried = false;
        return;
    }
    if (g_nbThread || g_nbTried || now - g_nbSince < (pid ? NB_APP_WAIT : NB_HOME_WAIT))
        return;
    g_nbTried = true;
    g_nbStop = g_nbMonStop = false;
    g_nbBusyMs = 0;
    g_nbActive = true;
    g_nbMon = threadCreate(NbMonMain, NULL, 2 * KB, 0x18, 1, false);
    g_nbThread = threadCreate(NbMain, NULL, 12 * KB, 0x3E, 1, false);
    if (!g_nbThread)
    {
        g_nbActive = false;
        g_nbMonStop = true;
        if (g_nbMon && R_SUCCEEDED(threadJoin(g_nbMon, 1000ull * 1000 * 1000)))
            threadFree(g_nbMon);
        g_nbMon = NULL;
        Log("netbench: no thread");
    }
}

/* The module ends: the sockets and the network state go first (bounded, pm gives ~1.5 s). */
static void NetBenchEnd(void)
{
    g_nbStop = true;
    if (!NbReap(700))
        Log("netbench: still closing at the exit");
}

#endif
