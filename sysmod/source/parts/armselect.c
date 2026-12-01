/* main.c, part: ARM assembly encoder selection, codec bench.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* C420 from BGR8 in ARM assembly (codec/source/c420_arm.s) against the C encoder, once, on a small
   synthetic picture with every case its arithmetic has: black, white (the fields saturate), pure
   channels, noise, gradients. Any difference: the C encoder for good. ~0.1 ms. */
static bool C420ArmSame(void)
{
    enum { COLS = 9, ROWS = 64, STRIDE = ROWS * 3 + 12 };   /* an odd count: the last column is left out, as in C */
    enum { SRC = COLS * STRIDE, OUTW = COLS * ROWS / 4 + 4 };
    /* from the module's own heap for the moment of the check, not .bss: SYSTEM memory is tight on an Old 3DS */
    u8 *const mem = malloc(SRC + 2 * OUTW * sizeof(u32));
    if (!mem)
        return false;   /* not checked: C */
    u8 *const src = mem;
    u32 *const a = (u32 *)(mem + SRC), *const b = a + OUTW;
    u32 seed = 7;
    for (u32 i = 0; i < SRC; i++)
    {
        seed = seed * 1103515245u + 12345u;
        const u32 c = i / STRIDE, r = i % STRIDE / 3, n = seed >> 16;
        src[i] = c == 0 ? 0 : c == 1 ? 255 : c == 2 ? (r & 1 ? 255 : 0) : c == 3 ? (u8)(i % 3 == r % 3 ? 255 : 0)
               : c == 4 ? (u8)(r * 4 + (n & 3)) : c == 5 ? (u8)(n % 3 ? 255 : n) : (u8)n;
    }
    memset(b, 0x55, OUTW * sizeof(u32));
    const size_t la = codec_c420_encode_888(src, COLS, ROWS, STRIDE, 3, (u8 *)a);
    const size_t lb = codec_c420_encode_bgr8_arm(src, COLS, ROWS, STRIDE, (u8 *)b);
    const bool same = la == lb && memcmp(a, b, la) == 0 && b[lb / 4] == 0x55555555u;
    free(mem);
    return same;
}

/* A BGR8 column to RGB565 in ARM assembly (codec/source/convert_arm.s) against the C one, once: every
   byte value in each channel's place, black, white, noise. Any difference: C for good. */
static bool ColArmSame(void)
{
    enum { ROWS = 256, SRC = ROWS * 3 * 3 };
    u8 *const mem = malloc(SRC + 2 * (ROWS + 8) * sizeof(u16));   /* the heap for the moment, as C420ArmSame */
    if (!mem)
        return false;
    u8 *const src = mem;
    u16 *const a = (u16 *)(mem + SRC), *const b = a + ROWS + 8;
    bool same = true;
    u32 seed = 3;
    for (u32 k = 0; k < 3; k++)
    {
        for (u32 i = 0; i < SRC; i++)
        {
            seed = seed * 1103515245u + 12345u;
            src[i] = k == 0 ? (u8)(i / 3 + i % 3 * 85) : k == 1 ? (seed >> 16 & 1 ? 255 : 0) : (u8)(seed >> 16);
        }
        for (u32 c = 0; c < 3; c++)
        {
            memset(b, 0x55, (ROWS + 8) * sizeof(u16));
            fb_column_to_rgb565(a, src + c * ROWS * 3, FB_BGR8, ROWS);
            fb_column_bgr8_arm(b, src + c * ROWS * 3, ROWS);
            same = same && memcmp(a, b, ROWS * 2) == 0 && b[ROWS] == 0x5555u;
        }
    }
    free(mem);
    return same;
}

/* g_c420Arm and g_colArm from the config, the console and the checks (after each
   LoadConfig, and when CodecBench finds a difference). */
static void ArmSelect(void)
{
    const bool want = g_cfg.codecArm >= 0 ? g_cfg.codecArm != 0 : !g_isNew3ds;
    static bool checked;
    if (want && !checked)   /* not run at all where it is not wanted (a New 3DS by default) */
    {
        checked = true;
        g_c420ArmBad = g_c420ArmBad || !C420ArmSame();
        g_colArmBad = g_colArmBad || !ColArmSame();
    }
    const bool wasC = g_c420Arm, wasX = g_colArm;
    g_c420Arm = want && !g_c420ArmBad;
    g_colArm = want && !g_colArmBad;
    static bool logged;
    if (!logged || wasC != g_c420Arm || wasX != g_colArm)
    {
        const char *off = g_cfg.codecArm == 0 ? "C (codec_arm=off)" : "C (New 3DS: codec_arm=on to try ARM)";
        const char *bad = "C (THE ARM CODE DIFFERS FROM C)", *arm = "ARM assembly (checked: = C)";
        Log("encoders: C420 from BGR8 %s; XR32 BGR8 columns %s", g_c420Arm ? arm : g_c420ArmBad ? bad : off, g_colArm ? arm : g_colArmBad ? bad : off);
    }
    logged = true;
}

/* The bench's conversion: the ARM column whatever g_colArm says (C where it may not run). */
static int ColumnToRgb565ArmOnly(u16 *dst, const u8 *src, u32 fmt, u32 rows)
{
    if ((fmt & 7u) == FB_BGR8 && fb_column_bgr8_arm_fits(dst, src, rows))
    {
        fb_column_bgr8_arm(dst, src, rows);
        return 1;
    }
    return fb_column_to_rgb565(dst, src, fmt & 7u, rows);
}

/* Once at start-up (HOME, nothing recording): the encoders' own speed on this console, without a
   game taking the processor, on a synthetic 3D-like frame (smooth shading with noise) against
   itself panned by one column. Checks the ARM Q565 encoder against the C one. config codec_bench=on.
   O3DS 2026-11-09 (at boot, the system core busy too): XR32 35 ms, Q565 C 90 ms, ARM 76 ms. */
static const char *CpuState(void);
static const char *g_benchWhat = "start-up";

static void CodecBench(void)
{
    const u32 cols = 400, rows = 240, words = cols * rows;
    const u32 cap = (u32)codec_xr32_max_size(words) + 16u;
    u16 *src = BigAlloc(words * 2), *prev = BigAlloc(words * 2), *ref = BigAlloc(words * 2);
    u8 *outA = BigAlloc(cap), *outB = BigAlloc(cap);
    if (!src || !prev || !ref || !outA || !outB)
    {
        BigFreeAll();
        Log("codec bench: no memory");
        return;
    }
    u32 seed = 1;
    for (u32 c = 0; c <= cols; c++)
        for (u32 r = 0; r < rows; r++)
        {
            seed = seed * 1103515245u + 12345u;
            const u32 n = (seed >> 16) % 8u < 3u ? (seed >> 20) & 3u : 0u;
            const u16 v = (u16)((((c + r * 3u) >> 3) + n) % 32u << 11 | ((c * 2u + r) >> 2) % 64u << 5 | ((r >> 3) + n) % 32u);
            if (c < cols)
                src[c * rows + r] = v;
            if (c > 0)
                ref[(c - 1) * rows + r] = v;
        }
    u32 best[7] = { ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u };
    u32 lenX = 0, lenC = 0, lenA = 0, pct = 0;
    bool bgr8Same = true;
    for (u32 k = 0; k < 3; k++)
    {
        memcpy(prev, ref, words * 2);
        u64 t0 = Ticks();
        lenX = (u32)codec_xr32_encode_strided_v(prev, (const u8 *)src, cols, rows, rows * 2, 1, 0, 1, outA);
        u64 t1 = Ticks();
        if (TicksToUs(t1 - t0) < best[0]) best[0] = TicksToUs(t1 - t0);
        t0 = Ticks();
        codec_c420_encode((const u8 *)src, cols, rows, rows * 2, outA);
        t1 = Ticks();
        if (TicksToUs(t1 - t0) < best[4]) best[4] = TicksToUs(t1 - t0);
        t0 = Ticks();
        const size_t lenB = codec_c420_encode_888((const u8 *)src, 255, rows, rows * 3, 3, outA);   /* the same memory read as BGR8 (255 columns of it) */
        t1 = Ticks();
        if (TicksToUs(t1 - t0) * 400u / 255u < best[5]) best[5] = TicksToUs(t1 - t0) * 400u / 255u;
        t0 = Ticks();
        const size_t lenBa = codec_c420_encode_bgr8_arm((const u8 *)src, 255, rows, rows * 3, outB);   /* the same in ARM assembly */
        t1 = Ticks();
        if (TicksToUs(t1 - t0) * 400u / 255u < best[6]) best[6] = TicksToUs(t1 - t0) * 400u / 255u;
        /* the bytes written: 255 columns code as 254 (column pairs), not codec_c420_size(255, rows) */
        bgr8Same = bgr8Same && lenBa == lenB && memcmp(outA, outB, lenB) == 0;
        t0 = Ticks();
        lenC = (u32)codec_q565_encode((const u8 *)src, cols, rows, rows * 2, outA, cap);
        t1 = Ticks();
        if (TicksToUs(t1 - t0) < best[1]) best[1] = TicksToUs(t1 - t0);
        t0 = Ticks();
        lenA = (u32)codec_q565_encode_arm((const u8 *)src, cols, rows, rows * 2, outB, cap);
        t1 = Ticks();
        if (TicksToUs(t1 - t0) < best[2]) best[2] = TicksToUs(t1 - t0);
        t0 = Ticks();
        pct = codec_changed_pct(ref, (const u8 *)src, cols, rows, rows * 2);
        t1 = Ticks();
        if (TicksToUs(t1 - t0) < best[3]) best[3] = TicksToUs(t1 - t0);
    }
    const bool same = lenA == lenC && memcmp(outA, outB, lenA) == 0;
    {
        /* the Huffman stage over this frame's XR32 bytes (the packer's work) */
        memcpy(prev, ref, words * 2);
        const u32 lx = (u32)codec_xr32_encode_strided_v(prev, (const u8 *)src, cols, rows, rows * 2, 1, 0, 1, outA);
        const u64 t0 = Ticks();
        const u32 lh = (u32)huff_encode(outA, lx, (u8 *)ref, words * 2);
        Log("codec bench, %s, %s: Huffman over XR32 %lu us, %lu -> %lu KB", g_benchWhat, CpuState(), TicksToUs(Ticks() - t0),
            lx / KB, lh / KB);
    }
    Log("codec bench (no game, synthetic panned frame, %lu%% changed): XR32 %lu us %lu KB; Q565 C %lu us, ARM %lu us, "
        "%lu KB (%s); C420 %lu us, from BGR8 C %lu us, ARM %lu us (scaled to 400 columns, %s); change check %lu us", pct, best[0],
        lenX / KB, best[1], best[2], lenA / KB, same ? "ARM = C" : "ARM DIFFERS FROM C", best[4], best[5], best[6],
        bgr8Same ? "ARM = C" : "ARM DIFFERS FROM C", best[3]);
    if (!bgr8Same)
    {
        g_c420ArmBad = true;
        ArmSelect();
    }
    {
        /* XR32 from BGR8 (the same memory read as BGR8, 255 columns, a key frame: every pair coded), its
           columns converted in C and in ARM assembly */
        u32 tc = ~0u, ta = ~0u;
        size_t lc = 0, la = 0;
        bool colSame = true;
        for (u32 k = 0; k < 3; k++)
        {
            u64 t0 = Ticks();
            lc = codec_xr32_encode_conv(prev, (const u8 *)src, 255, rows, rows * 3, FB_BGR8, fb_column_to_rgb565, 1, outA);
            u64 t1 = Ticks();
            if (TicksToUs(t1 - t0) < tc) tc = TicksToUs(t1 - t0);
            t0 = Ticks();
            la = codec_xr32_encode_conv(ref, (const u8 *)src, 255, rows, rows * 3, FB_BGR8, ColumnToRgb565ArmOnly, 1, outB);
            t1 = Ticks();
            if (TicksToUs(t1 - t0) < ta) ta = TicksToUs(t1 - t0);
            colSame = colSame && la == lc && memcmp(outA, outB, lc) == 0 && memcmp(prev, ref, 255u * rows * 2u) == 0;
        }
        Log("codec bench: XR32 from BGR8 (key frame, scaled to 400 columns) C %lu us, ARM columns %lu us (%s)",
            tc * 400u / 255u, ta * 400u / 255u, colSame ? "ARM = C" : "ARM DIFFERS FROM C");
        if (!colSame)
        {
            g_colArmBad = true;
            ArmSelect();
        }
    }
    if (!same)
        g_q565ArmBad = true;
    BigFreeAll();
}
