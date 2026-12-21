/* No DMA, writer or audio started. Measure each extended-memory manual take
   and Resident Evil take, plus the initial MK7 comparison. Never delay app commands or replay. */
static struct {
    u64 start, last, change[2], title;
    u32 pid, addr[2], sel[2], swaps[2], stalls[2], polls, late;
    bool after;
} g_idleTest;

static void IdleBegin(bool after, u32 pid, u64 title)
{
    memset(&g_idleTest, 0, sizeof(g_idleTest));
    g_idleTest.after = after;
    g_idleTest.pid = pid;
    g_idleTest.title = title;
    g_idleTest.start = Ticks();
}

static bool IdleFinished(void)
{
    const u64 now = Ticks();
    if (g_idleTest.last && TicksToUs64(now - g_idleTest.last) >= 12000)
        ++g_idleTest.late;
    for (int sc = 0; sc < 2; ++sc)
    {
        const u32 base = PDC_VA(sc);
        const u32 sel = REG32(base + 0x78) & 1u;
        const u32 addr = REG32(base + (sel ? 0x6C : 0x68));
        if (g_idleTest.last && (sel != g_idleTest.sel[sc] || addr != g_idleTest.addr[sc]))
        {
            if (g_idleTest.change[sc] && TicksToUs64(now - g_idleTest.change[sc]) >= 25000)
                ++g_idleTest.stalls[sc];
            ++g_idleTest.swaps[sc];
            g_idleTest.change[sc] = now;
        }
        g_idleTest.sel[sc] = sel;
        g_idleTest.addr[sc] = addr;
    }
    g_idleTest.last = now;
    ++g_idleTest.polls;
    const u32 ms = TicksToUs64(now - g_idleTest.start)/1000;
    if (ms < 6000) return false;
    const u32 measuredHz = g_idleTest.late <= 5 ? (g_idleTest.swaps[g_cfg.mainBottom ? 1 : 0]*1000 + ms/2)/ms : 0;
    if (!g_idleTest.after) g_refHz = measuredHz;
    Log("pace30 %s ms=%lu swaps=%lu/%lu stall25=%lu/%lu late12=%lu polls=%lu ref=%lu",
        g_idleTest.after ? "after" : "before", ms, g_idleTest.swaps[0], g_idleTest.swaps[1],
        g_idleTest.stalls[0], g_idleTest.stalls[1], g_idleTest.late, g_idleTest.polls, measuredHz);
    return true;
}

/* Validate against the original tick before consuming the pending start.
   A cleared timestamp would turn the elapsed time into console uptime. */
static bool IdleTakeStart(u32 pid, u64 title)
{
    const u64 start = g_idleTest.start;
    const u64 elapsed = TicksToUs64(Ticks() - start);
    const bool ok = start && !g_idleTest.after && pid && pid == g_idleTest.pid &&
                    elapsed >= 6000000ull && elapsed < 8000000ull && title && title == g_idleTest.title;
    g_idleTest.start = 0;
    return ok;
}
