/* main.c, part: launcher plugin memory and the ring mirror.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

_Static_assert(PLG_RING_BYTES % BLOCK_LITE == 0 && PLG_RING_BYTES >= 4u * BLOCK_LITE, "the plugin ring: whole write blocks");

static void MapRingMirror(void);

/* Maps the launcher plugin's heap (from its header at 0x07000000 in the game) once per game, and
   the ring's mirror after it. */
static bool MapPluginMemory(void)
{
    if (g_plgSize)
        return true;
    const u32 mode = OS_KernelConfig->app_memtype;
    if (mode == 0 || mode >= 6 || (*(const volatile u32 *)0x1FF800F0 & 0xFFFFu) == 0)
        return false;   /* not an extended-memory game on an Old 3DS, or no plugin in it */
    if (!g_plgTid)
        return false;   /* a plugin of someone else's (no order of ours this start): its heap is its own */
    const u32 pid = ApplicationPid();
    Handle game = 0;
    if (!pid || R_FAILED(svcOpenProcess(&game, pid)))
        return false;
    u32 magic = 0, heapVa = 0, heapSize = 0;
    Result rc = svcMapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_HDR_VA, game, 0x07000000u, 0x1000u, 0);
    if (R_SUCCEEDED(rc))
    {
        const volatile u32 *h = (const volatile u32 *)PLG_HDR_VA;
        magic = h[0];
        heapVa = h[2];
        heapSize = h[3];
        /* PluginHeader.config (+0x80) is our order's config: our plugin, not one of the user's */
        const bool ours = h[0x80 / 4 + 1] == ORDER_OWNER && h[0x80 / 4 + 2] == g_plgTid;
        svcUnmapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_HDR_VA, 0x1000u);
        if (!ours)
            Log("plugin in game %08lX was not started by our order: its memory is left alone", g_plgTid);
        if (!ours || magic != PLG_MAGIC || heapSize < MB || heapSize > 16u * MB || (heapVa & 0xFFFu))
            rc = -1;
        else
            /* MAPEXFLAGS_PRIVATE: mapped like our own heap (0xBB05), so FS writes and DMA accept it */
            rc = svcMapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_MEM_VA, game, heapVa, heapSize & ~0xFFFu, 1);
    }
    svcCloseHandle(game);
    if (R_SUCCEEDED(rc))
    {
        /* the SD must take writes straight from it (the writer does that), else SYSTEM as before */
        const FS_Path p = fsMakePath(PATH_ASCII, DIR_FS "/.plugin_memory_test");
        Handle f = 0;
        u32 done = 0;
        rc = FSUSER_OpenFile(&f, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0);
        if (R_SUCCEEDED(rc))
        {
            rc = FSFILE_Write(f, &done, 0, (const void *)PLG_MEM_VA, 0x1000u, FS_WRITE_FLUSH);
            FSFILE_Close(f);
        }
        FSUSER_DeleteFile(g_sd, p);
        if (R_SUCCEEDED(rc) && done == 0x1000u)
        {
            g_plgSize = heapSize & ~0xFFFu;
            g_plgHeapVa = heapVa;
        }
        else
        {
            svcUnmapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_MEM_VA, heapSize & ~0xFFFu);
            if (R_SUCCEEDED(rc))
                rc = -2;
        }
    }
    Log("launcher plugin memory: %s (rc %08lX, magic %08lX, heap %08lX, %lu KB)", R_SUCCEEDED(rc) ? "mapped" : "not used",
        rc, magic, heapVa, heapSize / KB);
    if (g_plgSize)
        MapRingMirror();   /* now, once: no recording runs in this memory yet */
    return R_SUCCEEDED(rc);
}

/* The plugin ring's mirror: the ring's first bytes mapped a second time right after the plugin's
   memory, where the ring ends (plgring.h). It is mapped once per game, with the plugin's memory
   (MapPluginMemory), for the one place the ring has there, and goes only with that memory
   (UnmapPluginMemory): mapping one again after an unmap failed every time (E0A01BF5). */
static u32 g_mirrorSize, g_mirrorOff;   /* a mirror is mapped: its size, and the ring's offset it shows */

/* The mirror shows the bytes at `ringOff` of the plugin's memory (the place is not in use now). */
static bool MirrorShows(u32 ringOff, u32 mark)
{
    volatile u32 *a = (volatile u32 *)(PLG_MEM_VA + ringOff), *b = (volatile u32 *)(PLG_MEM_VA + g_plgSize);
    const u32 keep = a[0];
    a[0] = mark;
    const bool same = b[0] == mark;
    a[0] = keep;
    return same;
}

static void MapRingMirror(void)
{
    const u32 over = RingOver();
    u32 ringOff = 0;
    g_mirrorSize = 0;
    if (!g_plgHeapVa || !plg_mirror_place(g_plgSize, over, &ringOff))
    {
        Log("plugin ring mirror: no place for it in %lu KB: pad records in this game", g_plgSize / KB);
        return;
    }
    const u32 pid = ApplicationPid();
    Handle game = 0;
    Result rc = pid ? svcOpenProcess(&game, pid) : (Result)-1;
    if (R_SUCCEEDED(rc))
    {
        rc = svcMapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_MEM_VA + g_plgSize, game, g_plgHeapVa + ringOff, over, 1);
        svcCloseHandle(game);
    }
    if (R_FAILED(rc))
    {
        Log("plugin ring mirror not mapped (rc %08lX): pad records in this game", (u32)rc);
        return;
    }
    if (!MirrorShows(ringOff, 0x4D525252u))
    {
        const Result un = svcUnmapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_MEM_VA + g_plgSize, over);
        Log("plugin ring mirror does not show the ring (unmap rc %08lX): pad records in this game", (u32)un);
        return;
    }
    g_mirrorSize = over;
    g_mirrorOff = ringOff;
    Log("plugin ring mirror: %lu KB of the ring at %lu KB, for every recording in this game", over / KB, ringOff / KB);
}

/* This recording's ring (in the plugin's memory) is the one the game's mirror is for. False: pad
   records, as without a mirror. */
static bool MirrorRing(u32 over)
{
    if (!g_ring)
        return false;
    const u32 ringOff = (u32)g_ring - PLG_MEM_VA;
    if (!g_mirrorSize)
        return false;   /* said once, when the plugin's memory was mapped */
    if (!plg_mirror_serves(g_mirrorSize, g_mirrorOff, ringOff, g_ringSize, g_plgSize, over))
    {
        Log("plugin ring: %lu KB at %lu KB, its mirror is for %lu KB at %lu KB: pad records", g_ringSize / KB,
            ringOff / KB, g_mirrorSize / KB, g_mirrorOff / KB);
        return false;
    }
    if (!MirrorShows(ringOff, 0x4D525253u))
    {
        Log("plugin ring mirror does not show the ring any more: pad records");
        return false;
    }
    return true;
}

static void UnmirrorRing(void)
{
    if (g_mirrorSize)
    {
        const Result rc = svcUnmapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_MEM_VA + g_plgSize, g_mirrorSize);
        if (R_FAILED(rc))
            Log("plugin ring mirror unmap rc %08lX", (u32)rc);
    }
    g_mirrorSize = 0;
    g_ringMirror = false;
}

static void UnmapPluginMemory(void)
{
    if (!g_plgSize)
        return;
    UnmirrorRing();
    svcUnmapProcessMemoryEx(CUR_PROCESS_HANDLE, PLG_MEM_VA, g_plgSize);
    g_plgSize = 0;
    g_inPlg = false;
    Log("launcher plugin memory unmapped (the game closes)");
}
