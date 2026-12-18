/* main.c, part: the writer thread.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ writer */

static void WriteInfo(void);

/* Where the stream's byte `at` goes in the file. The replay buffer's file is a ring of REPLAY_BYTES
   (a multiple of every write block, and writes start at multiples of the block: none crosses its end). */
static u64 FileOffset(u64 at)
{
    return g_replay ? REPLAY_DATA_OFF + at % REPLAY_BYTES : at;
}

static void WriterMain(void *arg)
{
    (void)arg;
    u64 lastInfo = 0, lastLog = 0;
    for (;;)
    {
        g_writerBusy = true;
        if (!g_writerActive)
        {
            g_writerBusy = false;
            svcSleepThread(20 * 1000 * 1000);
            continue;
        }
        const u64 w = __atomic_load_n(&g_w, __ATOMIC_ACQUIRE);
        const u64 avail = w - g_r;
        if (avail < g_block)
        {
            g_writerBusy = false;
            svcSleepThread(4 * 1000 * 1000);
            continue;
        }
        u32 batch = g_block;
#if REC_OLD30 == 2
        if (g_old30 && g_pairOn && !g_replay && !g_cfg.sdLimitKb && g_allocated >= g_written &&
            pace_pair(batch, avail, g_ringSize - (u32)(g_r % g_ringSize), g_allocated - g_written))
        {
            batch *= 2;
            g_pairs++;
        }
#endif
        if (R_SUCCEEDED(g_writeRc))
        {
            if (!g_replay && g_written + batch > g_allocated)
            {
                const u64 t0 = osGetTime();
                const u64 next = g_allocated + CHUNK_ALLOC;
                g_writeRc = FSFILE_SetSize(g_file, next);
                if (R_FAILED(g_writeRc))
                    continue;   /* no write into space that was never reserved */
                g_allocated = next;
                const u32 ms = (u32)(osGetTime() - t0);
                g_growCount++;
                if (ms > g_growMaxMs)
                    g_growMaxMs = ms;
            }
            u32 done = 0;
            const u32 grow0 = g_growing, growSteps0 = g_growSteps;
            const u64 w0 = Ticks();
            g_writeRc = FSFILE_Write(g_file, &done, FileOffset(g_written), g_ring + (g_r % g_ringSize), batch, g_writeFlags);
            g_writeRc = checked_write(g_writeRc, done, batch);
            g_written += done;
            if (g_cfg.sdLimitKb)
            {
                /* test: a slow card (the block takes at least as long as at sdLimitKb KB/s) */
                const u32 wantUs = (u32)((u64)batch * 1000000u / ((u64)g_cfg.sdLimitKb * KB));
                const u32 tookUs = TicksToUs(Ticks() - w0);
                if (tookUs < wantUs)
                    svcSleepThread((s64)(wantUs - tookUs) * 1000);
            }
            const u64 now = Ticks();
            g_writeTicks += now - w0;
            const u32 wms = TicksToUs(now - w0) / 1000u;
#if REC_OLD30 == 2
            if (g_old30) g_sdBusyMs += wms;
#endif
            /* a file being made grew while this block waited for the card */
            const u32 grow = grow0 ? grow0 : g_growing ? g_growing : g_growSteps != growSteps0 ? g_growLast : 0u;
            if (grow)
            {
                g_writeGrowBlocks++;
                g_writeGrowMs += wms;
            }
            if (wms > g_writeMaxMs)
            {
                g_writeMaxMs = wms;
                g_writeMaxGrow = grow;
            }
            if (g_logLen && now - lastLog > 2ull * SYSCLOCK_ARM11) {   /* lines kept while capturing (Log) */
                lastLog = now;
                LogFlush();
            }
            if (now - lastInfo > (u64)INFO_EVERY_US * (SYSCLOCK_ARM11 / 1000000u)) {
                lastInfo = now;
                WriteInfo();
            }
        }
        __atomic_store_n(&g_r, g_r + batch, __ATOMIC_RELEASE);
        g_writerBusy = false;
    }
}

/* Final partial block, from the main thread once capture and converter are idle. */
static void WriterFlushTail(void)
{
    /* in pieces that end where the ring in memory does (and the replay file's ring): after a card
       that stood still for long the tail can be more than a block, and one write of it read past
       the ring's end */
    while (g_w != g_r && R_SUCCEEDED(g_writeRc))
    {
        const u32 pos = (u32)(g_r % g_ringSize);
        u64 n = g_w - g_r;
        if (n > g_ringSize - pos)
            n = g_ringSize - pos;
        if (g_replay && n > REPLAY_BYTES - g_written % REPLAY_BYTES)
            n = REPLAY_BYTES - g_written % REPLAY_BYTES;
        u32 done = 0;
        g_writeRc = FSFILE_Write(g_file, &done, FileOffset(g_written), g_ring + pos, (u32)n, FS_WRITE_FLUSH);
        g_written += done;
        g_writeRc = checked_write(g_writeRc, done, (u32)n);
        g_r += n;
    }
    g_r = g_w;
}
