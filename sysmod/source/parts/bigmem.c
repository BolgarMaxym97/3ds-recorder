/* main.c, part: big buffers (SYSTEM memory bump allocator, plugin memory state).
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ big buffers */

/* Bump allocator over SYSTEM memory, freed as a whole when a recording ends. */
static u32 g_bigTop = BIG_VA;
static u32 g_keepFree = KEEP_FREE;
static bool g_lite;   /* this recording runs with the light memory profile */

/* The launcher plugin's memory (extended-memory games, Old 3DS): Rosalina takes it from the game's
   own region (sysmod WriteGameOrder: mode3 strategy), the recorder maps it here and keeps every
   recording buffer in it. SYSTEM memory then stays as the game left it: HOME Menu takes ~6 MB of
   the ~7.4 MB there, and with recording buffers in SYSTEM it crashed now and then even when they
   had all been given back before it asked (ErrDisp 0xD8C3FBF3, O3DS 2026-11-08). */
#define PLG_HDR_VA     0x0D000000u
#define PLG_MEM_VA     0x0E000000u
#define PLG_MAGIC      0x24584733u    /* Rosalina PluginHeader.magic, "3GX$" */
static u32 g_plgSize;                 /* bytes mapped at PLG_MEM_VA, 0: none */
static u32 g_plgHeapVa;               /* the plugin heap's address in the game */
static u32 g_plgTop;                  /* bump offset in it */
static bool g_inPlg;                  /* this recording's buffers live there */
static bool g_plgNoGood;              /* the replay buffer found no plugin memory in this game */

static void *BigAlloc(u32 size)
{
    size = (size + 0xFFFu) & ~0xFFFu;
    if (g_inPlg)
    {
        if (g_plgTop + size > g_plgSize)
            return NULL;
        void *p = (void *)(PLG_MEM_VA + g_plgTop);
        g_plgTop += size;
        return p;
    }
    if (osGetMemRegionFree(MEMREGION_SYSTEM) < size + g_keepFree)
        return NULL;
    u32 out = 0;
    if (R_FAILED(svcControlMemoryUnsafe(&out, g_bigTop, size, (MemOp)(MEMOP_ALLOC | MEMOP_REGION_SYSTEM),
                                        (MemPerm)(MEMPERM_READ | MEMPERM_WRITE))))
        return NULL;
    g_bigTop += size;
    return (void *)out;
}

/* A big buffer in 4 MB pieces at consecutive addresses: a New 3DS's kernel turned down single
   requests of ~14 MB and more even with that much free (Luma3DS-Flashback's notes). Leaves at
   least `margin` of SYSTEM memory free. Not for the plugin's memory. */
static void *BigAllocChunked(u32 size, u32 margin)
{
    const u32 piece = 4u * MB;
    if (g_inPlg || osGetMemRegionFree(MEMREGION_SYSTEM) < size + margin)
        return NULL;
    const u32 start = g_bigTop;
    for (u32 done = 0; done < size; done += piece)
    {
        const u32 n = size - done < piece ? size - done : piece;
        u32 out = 0;
        if (R_FAILED(svcControlMemoryUnsafe(&out, g_bigTop, (n + 0xFFFu) & ~0xFFFu,
                                            (MemOp)(MEMOP_ALLOC | MEMOP_REGION_SYSTEM),
                                            (MemPerm)(MEMPERM_READ | MEMPERM_WRITE))))
        {
            if (g_bigTop > start)
                svcControlMemoryUnsafe(&out, start, g_bigTop - start, MEMOP_FREE, (MemPerm)0);
            g_bigTop = start;
            return NULL;
        }
        g_bigTop += (n + 0xFFFu) & ~0xFFFu;
    }
    return (void *)start;
}

static u32 g_bigLow = BIG_VA;   /* below it already given back (ReleaseEncoderMemory) */

static u8 *g_shotRecBuf[2];   /* screenshots during a recording: a screen's frame, copied or DMA'd (ShotRelease frees) */
static u32 g_shotRecCap[2];
static bool g_shotRecPlg[2];  /* ... in the launcher plugin's memory */

/* Gives back the latest BigAlloc (p, size, where it was made): true. Anything else stays (false)
   until BigFreeAll. */
static bool BigFreeTop(void *p, u32 size, bool inPlg)
{
    size = (size + 0xFFFu) & ~0xFFFu;
    if (inPlg)
    {
        if (g_plgTop < size || (u32)p != PLG_MEM_VA + g_plgTop - size)
            return false;
        g_plgTop -= size;
        return true;
    }
    u32 out = 0;
    if (g_bigTop < BIG_VA + size || g_bigTop - size != (u32)p || (u32)p < g_bigLow ||
        R_FAILED(svcControlMemoryUnsafe(&out, (u32)p, size, MEMOP_FREE, (MemPerm)0)))
        return false;
    g_bigTop -= size;
    return true;
}

static void BigFreeAll(void)
{
    g_shotRecBuf[0] = g_shotRecBuf[1] = NULL;   /* (that memory is given back here) */
    g_shotRecCap[0] = g_shotRecCap[1] = 0;
    g_plgTop = 0;   /* the plugin's memory stays mapped until the game closes */
    u32 out = 0;
    if (g_bigTop > g_bigLow)
        svcControlMemoryUnsafe(&out, g_bigLow, g_bigTop - g_bigLow, MEMOP_FREE, (MemPerm)0);
    g_bigTop = g_bigLow = BIG_VA;
}
