/* main.c, part: converter ring and stages, C420H measurement, encoding, packer stage.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ converter */

static u32 RingFill(void)
{
    /* A reader on a third core can see a newer drain than its producer
       snapshot. Read the consumer first and saturate transient overfill. */
    const u64 read = __atomic_load_n(&g_r, __ATOMIC_ACQUIRE);
    const u64 fill = __atomic_load_n(&g_w, __ATOMIC_ACQUIRE) - read;
    return fill > g_ringSize ? g_ringSize : (u32)fill;
}

static void RingCommit(u32 advance);

/*
 * Two stages since 0.10.1 (with the Huffman stage on): the converter (Old 3DS: on the game's core,
 * in the time the game leaves idle) packs a frame to XR32 into a staging buffer; the packer, on the
 * system core, Huffman-codes it into the ring and is the ring's only producer (audio included).
 * With both on the game's core, Huffman was left out of 2 frames in 3 in Mario Kart 7 (~35 ms a
 * frame there, O3DS 2026-11-09); the system core has time to spare too (Flashback's notes: about a
 * third of it in Mario Kart 7). Without the Huffman stage the converter writes the ring itself.
 */
typedef struct {
    u8 *buf;               /* XR32 stream */
    R3dRecHeader h;        /* as it goes into the ring (magic R3DY, len = XR32 bytes) */
    u32 reserve;           /* ring bytes held for it (record + a possible pad) */
    volatile u32 ready;    /* filled: the packer may take it (two converters claim stages ahead, g_dual) */
} Stage;
#define STAGES_MAX 3u
static Stage g_stage[STAGES_MAX];
static u32 g_stageN;                     /* 0: no packer in this recording */
static volatile u32 g_stHead, g_stTail;  /* converter produces, packer consumes */
static volatile u32 g_reserved;          /* ring bytes held for staged frames */
static volatile bool g_convWaiting;      /* a frame waits for a staging buffer: Huffman gives way */
static LightEvent g_packEvent;
static u64 g_packTicks;                  /* time in the packer per frame (Huffman + copy) */

static bool g_huffOn;                    /* the packer Huffman-codes (else it only copies: g_dual) */
static bool PackerOn(void) { return g_stageN != 0; }
static bool StagesIdle(void) { return g_stHead == g_stTail; }

/* Ring bytes free for a new record: what the writer has not reached, less what staged frames hold. */
static u32 RingFree(void)
{
    const u32 room = g_ringSize - RingFill();
    const u32 pending = __atomic_load_n(&g_reserved, __ATOMIC_ACQUIRE);
    return pending < room ? room - pending : 0;
}

/* Writes the pad record that fills the ring's tail. */
static void PutPad(u32 pos, u32 padBytes)
{
    R3dRecHeader *pad = (R3dRecHeader *)(g_ring + pos);
    pad->magic = R3D_MAGIC_PAD;
    pad->len = padBytes - sizeof(R3dRecHeader);
    pad->timeUs = 0;
    pad->screen = 0xFF;
    pad->srcFormat = 0;
    pad->cols = 0;
}

/* Bookkeeping once a video record is in the ring at stream offset `at`. */
static void VideoStored(int sc, u64 at, const R3dRecHeader *h)
{
    g_bound[g_boundN % BOUNDS] = at;
    __atomic_store_n(&g_boundN, g_boundN + 1, __ATOMIC_RELEASE);
    /* the record's time in 64 bits: it is not later than now, and less than a wrap earlier */
    const u64 now = TicksToUs64(Ticks() - g_recStartTick);
    const u64 us = now - (u32)((u32)now - h->timeUs);
#if REC_OLD30 == 2
    if (g_old30 || g_timingMetrics || g_captureBudget.monitor || g_captureBudget.replayPair)
#else
    if (g_old30)
#endif
    {
        if (g_hasFrame[sc] && us > g_storedUs[sc])
        {
            const u32 gap = (u32)(us - g_storedUs[sc]);
#if REC_OLD30 == 2
            if (!sc && gap >= 100000 && (g_bgrPair || g_smashPair) && g_lastGapN < 10) {
                const u32 i = g_lastGapN++;
                g_lastGaps[i].at = (u32)(us / 1000);
                g_lastGaps[i].gap = gap;
                g_lastGaps[i].kb = RingFill() / KB;
                g_lastGaps[i].cost = __atomic_load_n(&g_bottomCost, __ATOMIC_RELAXED);
            }
            if (!g_earlyGap[sc]) g_earlyGap[sc] = gap;
            if (gap >= 65000 && g_storedUs[sc] >= 4900000)
                g_gapNear5[sc] += (g_storedUs[sc] + 100000) % 5000000 <= 200000;
#endif
            g_gap50[sc] += gap >= 50000;
            g_gap100[sc] += gap >= 100000;
            if (gap > g_gapMax[sc])
                g_gapMax[sc] = gap;
        }
        if ((g_old30 || g_bottomDelta
#if REC_OLD30 == 2
             || g_idleProbe
#endif
            ) && sc == SecondScreen())
        {
            /* Both full screens need exactly two zero runs in XR32. A
               literal takes at least six bytes. Never guess by address. */
            const bool same = h->magic == R3D_MAGIC_YFRAME && h->len == 4 && !(h->screen & R3D_SCREEN_KEY);
#if REC_OLD30 == 2
            if ((g_bgrPair || g_smashPair) && g_bottomDelta && sc == 1)
                __atomic_store_n(&g_bottomCost, h->len, __ATOMIC_RELEASE);
            if (g_bottomDelta && sc == 1) {
                const bool small = h->magic == R3D_MAGIC_YFRAME && h->len && h->len <= 8192 &&
                                   !(h->screen & R3D_SCREEN_KEY);
                const u32 count = __atomic_load_n(&g_lightFrames, __ATOMIC_RELAXED);
                __atomic_store_n(&g_lightFrames, small ? (count < 3 ? count + 1 : 3) : 0, __ATOMIC_RELAXED);
            }
#endif
            const u32 n = __atomic_load_n(&g_secondRepeats, __ATOMIC_RELAXED);
            __atomic_store_n(&g_secondRepeats, old30_repeat_count(n, same), __ATOMIC_RELAXED);
        }
    }
    if (!g_hasFrame[0] && !g_hasFrame[1]) g_firstVideoUs = h->timeUs;
    g_storedUs[sc] = us;
    g_hasFrame[sc] = true;
    g_lastFmt[sc] = h->srcFormat;
    g_lastC420[sc] = h->magic == R3D_MAGIC_CFRAME;
    if (h->screen & R3D_SCREEN_KEY)
    {
        g_keyUs[sc] = us;
        if (g_replay && (!g_keyMarked[sc] || us - g_keyMarkUs[sc] >= KEYMARK_GAP_US))
        {
            const KeyMark k = { at, us, h->timeUs, (u8)sc };
            g_keys[g_keyN % KEYMARKS] = k;
            g_keyN++;
            g_keyMarkUs[sc] = us;
            g_keyMarked[sc] = true;
        }
    }
    if (sc == 0)
        g_shared.framesTop++;
    else
        g_shared.framesBot++;
}

/* One frame, coded into `dst` (room for an XR32 frame of its size): Q565 when most of the picture
   changed (3D with a moving camera: XR32 against the last frame saved almost nothing there), else
   XR32 against the last frame. A Q565 frame is a keyframe; the next keyframe comes KEYFRAME_EVERY
   frames after it. Converter thread. */
/* The top screen's 800 px mode: one recorded column from two of the framebuffer's, channels averaged
   (rounding down). fmt carries WIDE_FMT; the second column is g_wideStride bytes on. */
#define WIDE_FMT 0x80000000u
static u32 g_wideStride;

/* One column to RGB565 for XR32 (codec_xr32_encode_conv): BGR8 in ARM assembly where it may run. */
static int ColumnToRgb565(u16 *dst, const u8 *src, u32 fmt, u32 rows)
{
    if ((fmt & 7u) == FB_BGR8 && g_colArm && fb_column_bgr8_arm_fits(dst, src, rows))
    {
        fb_column_bgr8_arm(dst, src, rows);
        return 1;
    }
    return fb_column_to_rgb565(dst, src, fmt & 7u, rows);
}

static int WideColumn(u16 *dst, const u8 *src, u32 fmt, u32 rows)
{
    u16 b[256] __attribute__((aligned(4)));
    if (rows > 256 || !ColumnToRgb565(dst, src, fmt & 7u, rows) || !ColumnToRgb565(b, src + g_wideStride, fmt & 7u, rows))
        return 0;
    for (u32 r = 0; r < rows; r++)
    {
        const u32 x = dst[r], y = b[r];
        /* per channel (r 5, g 6, b 5 bits): (x & y) + ((x ^ y) >> 1) without carries between them */
        dst[r] = (u16)((x & y) + (((x ^ y) & 0xF7DEu) >> 1));
    }
    return 1;
}

/* ------------------------------------------------------------------ C420H measurement (c420h_bench) */

static bool g_hbOn;                   /* this recording measures */
static u8 *g_hbBuf[2];                 /* the C420H bytes, thrown away */
static volatile u32 g_hbBusy[2];
static u32 g_hbSeen[2], g_hbFrames[2], g_hbKept[2], g_hbMaxUs[2];
static u64 g_hbUs[2], g_hbIn[2], g_hbOut[2];

/* One C420 frame (as it went into the file) made into C420H too, timed on this converter's core. */
static void C420hBench(int sc, const u8 *c420, u32 cols, u32 len)
{
    if (!g_hbOn || !g_hbBuf[sc] || ++g_hbSeen[sc] % g_cfg.c420hBench)
        return;
    if (__atomic_exchange_n(&g_hbBusy[sc], 1u, __ATOMIC_ACQUIRE))
        return;
    const u64 t0 = Ticks();
    const u32 n = (u32)codec_c420h_encode(c420, cols, 240, g_hbBuf[sc], len);   /* not smaller: 0 */
    const u32 us = TicksToUs(Ticks() - t0);
    g_hbFrames[sc]++;
    g_hbUs[sc] += us;
    if (us > g_hbMaxUs[sc])
        g_hbMaxUs[sc] = us;
    g_hbIn[sc] += len;
    g_hbOut[sc] += n ? n : len;
    if (!n)
        g_hbKept[sc]++;
    __atomic_store_n(&g_hbBusy[sc], 0u, __ATOMIC_RELEASE);
}

/* Idle loops: a thread at the lowest priority on cores 0 and 1 counts loops of 2000 iterations
   while a recording runs, giving way after each (svcSleepThread(0)) to threads of its priority (the
   converter on the game's core is one). Loops a second, against the same with the console quiet
   (at start-up), say how much of each core was free. */
static volatile bool g_ilRun;
static volatile u32 g_ilCount[2];
static Thread g_ilThread[2];
static u64 g_ilStart;
static u32 g_ilQuiet[2];               /* loops a second at start-up, HOME Menu idle */

static void IdleLoopMain(void *arg)
{
    const u32 core = (u32)arg;
    while (g_ilRun)
    {
        for (volatile u32 i = 0; i < 2000u; i++)
            ;
        g_ilCount[core]++;
        svcSleepThread(0);
    }
}

static void IdleLoopsStart(void)
{
    g_ilRun = true;
    g_ilStart = Ticks();
    for (u32 c = 0; c < 2; c++)
    {
        g_ilCount[c] = 0;
        g_ilThread[c] = threadCreate(IdleLoopMain, (void *)c, 2 * KB, 0x3F, (s32)c, false);
    }
}

/* Stops them; loops a second on each core (0: no thread there) */
static void IdleLoopsStop(u32 perSec[2])
{
    g_ilRun = false;
    const u64 us = TicksToUs64(Ticks() - g_ilStart);
    for (u32 c = 0; c < 2; c++)
    {
        perSec[c] = 0;
        if (!g_ilThread[c])
            continue;
        threadJoin(g_ilThread[c], 2000ull * 1000 * 1000);
        threadFree(g_ilThread[c]);
        g_ilThread[c] = NULL;
        perSec[c] = us ? (u32)((u64)g_ilCount[c] * 1000000ull / us) : 0;
    }
}

static void IdleLoopsQuiet(void)
{
    IdleLoopsStart();
    svcSleepThread(500ll * 1000 * 1000);
    IdleLoopsStop(g_ilQuiet);
    Log("c420h bench: idle loops a second with the console quiet: core 0 %lu, core 1 %lu", g_ilQuiet[0], g_ilQuiet[1]);
}

static void C420hBenchStart(void)
{
    if (g_ilRun) /* a recording that ended another way left them counting */
    {
        u32 left[2];
        IdleLoopsStop(left);
    }
    g_hbOn = g_cfg.c420hBench != 0;
    for (int sc = 0; sc < 2; sc++)
    {
        g_hbSeen[sc] = g_hbFrames[sc] = g_hbKept[sc] = g_hbMaxUs[sc] = 0;
        g_hbUs[sc] = g_hbIn[sc] = g_hbOut[sc] = 0;
        g_hbBusy[sc] = 0;
        g_hbBuf[sc] = g_cfg.c420hBench && g_c420On && !g_inPlg ? BigAlloc((sc == 0 ? 400u : 320u) * 240u) : NULL;
    }
    if (g_cfg.c420hBench)
    {
        if (!g_hbBuf[0] || !g_hbBuf[1])
            Log("c420h bench: no memory for it in this recording (plugin or light memory profile, or C420 off)");
        IdleLoopsStart();
    }
}

static void C420hBenchEnd(u32 seconds)
{
    if (!g_hbOn)
        return;
    g_hbOn = false;
    u32 loops[2];
    IdleLoopsStop(loops);
    for (int sc = 0; sc < 2; sc++)
        g_hbBuf[sc] = NULL;   /* (BigFreeAll gives the memory back) */
    const u32 n = g_cfg.c420hBench ? g_cfg.c420hBench : 1u;
    /* the time C420H would take at every C420 frame of this recording, a second */
    const u64 allUs = (g_hbFrames[0] ? g_hbUs[0] * g_c420Frames[0] / g_hbFrames[0] : 0) +
                      (g_hbFrames[1] ? g_hbUs[1] * g_c420Frames[1] / g_hbFrames[1] : 0);
    Log("c420h bench (every %lu. C420 frame, thrown away): top %lu frames, %lu us each (max %lu), %llu%% of C420 (%lu kept "
        "as C420); bottom %lu frames, %lu us each (max %lu), %llu%%; at every C420 frame it would take %llu ms a second; "
        "idle loops a second: core 0 %lu, core 1 %lu (quiet: %lu, %lu) = %lu%% / %lu%% free",
        n, g_hbFrames[0], g_hbFrames[0] ? (u32)(g_hbUs[0] / g_hbFrames[0]) : 0, g_hbMaxUs[0],
        g_hbIn[0] ? g_hbOut[0] * 100u / g_hbIn[0] : 0, g_hbKept[0], g_hbFrames[1],
        g_hbFrames[1] ? (u32)(g_hbUs[1] / g_hbFrames[1]) : 0, g_hbMaxUs[1], g_hbIn[1] ? g_hbOut[1] * 100u / g_hbIn[1] : 0,
        seconds ? allUs / seconds / 1000u : 0, loops[0], loops[1], g_ilQuiet[0], g_ilQuiet[1],
        g_ilQuiet[0] ? loops[0] * 100u / g_ilQuiet[0] : 0, g_ilQuiet[1] ? loops[1] * 100u / g_ilQuiet[1] : 0);
}

static u32 EncodeFrame(int sc, const u8 *src, u32 fmt, u32 cols, u32 stride, u8 *dst, u32 cap, u32 *magic,
                       bool *key, bool busy)
{
    const u32 rows = 240, words = cols * rows;
    const bool sameSize = g_codecWords[sc] == words;
    /* busy: more frames wait, and Q565 costs more time than XR32: XR32 for this one */
    if (g_intraOn && busy && sameSize)
        g_intraBusy++;
    else if (g_intraOn && sameSize && g_codecFrames[sc] && !(fmt & WIDE_FMT) && (fmt & 7u) == FB_RGB565 &&
             codec_prefer_q565(g_prev[sc], src, cols, rows, stride))
    {
        const u32 len = g_q565ArmBad ? (u32)codec_q565_encode(src, cols, rows, stride, dst, cap)
                                     : (u32)codec_q565_encode_arm(src, cols, rows, stride, dst, cap);
        if (len)
        {
            /* the next XR32 frame's reference */
            if (stride == rows * 2)
                memcpy(g_prev[sc], src, words * 2);
            else
                for (u32 c = 0; c < cols; c++)
                    memcpy(g_prev[sc] + c * rows, src + c * stride, rows * 2);
            g_codecFrames[sc] = 1;
            g_intraFrames[sc]++;
            g_intraBytes += len;
            *magic = R3D_MAGIC_QFRAME;
            *key = true;
            return len;
        }
        g_intraMiss++;   /* bigger than XR32 could be: XR32 */
    }
    if (g_c420On)
    {
        const u32 f = fmt & 7u, bpp = f == FB_RGBA8 ? 4u : f == FB_BGR8 ? 3u : 2u;
        const u32 colStride = fmt & WIDE_FMT ? 2u * stride : stride;
        const bool known = sameSize && g_sampled[sc];
        const bool hybrid = g_bottomDelta && sc == 1;
        const bool sample565 = hybrid && f == FB_BGR8 && !(fmt & WIDE_FMT) && cols == 320 && rows == 240 && stride >= 720;
        const u32 pct = sample565 ? compact_sample565(g_samples[sc], src, stride, !known) :
                        g_c420Always && !hybrid ? 100u : codec_sample_changed(g_samples[sc], src, cols, rows, colStride, bpp, !known);
        g_sampled[sc] = true;
        if (hybrid) {
            const bool tracking = g_codecFrames[sc] != 0;
#if REC_OLD30 == 2
            if (g_bgrPair && sample565) {
                ++g_sparse.activity[pct <= 2 ? 0 : pct <= 16 ? 1 : pct < 25 ? 2 : 3];
                g_sparse.candidate = tracking && pct <= 2 && stride == 720;
            } else {
                g_sparse.candidate = false;
            }
#endif
            const bool tight = cap < codec_xr32_max_size(words) ||
                               (!tracking && compact_key_blocked(&g_compact, RingFill(), g_ringSize));
            const bool bgr = f == FB_BGR8 && !(fmt & WIDE_FMT) && known;
            if (!known || (fmt & WIDE_FMT) || (f != FB_BGR8 && f != FB_RGB565))
                g_compact.quiet = g_compact.calm = 0;
#if REC_OLD30 == 2
            const u32 prevWaitKey = g_compact.waitKey, prevWaitBusy = g_compact.waitBusy;
#endif
            const bool delta = bgr ? compact_bgr(&g_compact, tracking, pct, tight, busy)
                : f == FB_RGB565 && !(fmt & WIDE_FMT) && known &&
                  compact_delta(&g_compact, tracking, pct, tight, busy);
#if REC_OLD30 == 2
            if (g_bgrPair && sample565 && TicksToUs64(Ticks() - g_recStartTick) < 20000000ull) {
                const unsigned why = delta ? 0 : !known ? 1 : pct >= 25 || (!tracking && pct > 16) ? 2 :
                                     g_compact.waitKey != prevWaitKey || (tracking && tight) ? 3 :
                                     g_compact.waitBusy != prevWaitBusy ? 4 : 5;
                ++g_sparse.reasons[why];
            }
#endif
            if (delta != tracking) g_compact.switches++;
            g_c420Mode[sc] = !delta;
        }
        else if (g_c420Always)
            g_c420Mode[sc] = true;
        else if (!known)
        {
            g_c420Mode[sc] = false;
            g_c420Hot[sc] = g_c420Calm[sc] = 0;
        }
        else if (!g_c420Mode[sc])
        {
            g_c420Hot[sc] = pct > C420_ENTER_PCT ? g_c420Hot[sc] + 1 : 0;
            if (g_c420Hot[sc] >= 2)
            {
                g_c420Mode[sc] = true;
                g_c420Calm[sc] = 0;
                g_c420Switches++;
            }
        }
        else
        {
            g_c420Calm[sc] = pct < C420_LEAVE_PCT ? g_c420Calm[sc] + 1 : 0;
            if (g_c420Calm[sc] >= C420_CALM_FRAMES)
            {
                g_c420Mode[sc] = false;
                g_c420Hot[sc] = 0;
                g_c420Switches++;
            }
        }
        if (g_c420Mode[sc])
        {
            u8 *output = dst;
#if REC_OLD30 == 2
            const bool patch = REC_MAP_PATCH && g_bgrPair && sample565 && stride == 720 && !g_replay &&
                               g_prev[sc] && cap >= MAP_BYTES && !PackerOn();
            if (patch && !g_delta.bypass)
                output = map_target(&g_delta, g_prev[sc]);
            else if (sc == 1) {
                g_delta.chain = 0;
                if (g_delta.bypass) --g_delta.bypass;
            }
            u32 flat = 0;
            if (g_mapPlay && f == FB_BGR8 && !(fmt & WIDE_FMT) && stride == 720 &&
                tiled_bgr(src, words * 3u)) {
                u32 block;
                codec_c420_encode_888(src, 2, 2, stride, 3, (u8 *)&block);
                for (u32 k = 0; k < words; k += 4) memcpy(output + k, &block, 4);
                flat = words;
                ++g_solidFrames;
            }
            const u32 len = flat ? flat :
#else
            const u32 len =
#endif
                            fmt & WIDE_FMT ? (u32)codec_c420_encode_conv(src, cols, rows, 2u * stride, fmt, WideColumn, output)
                            : f == FB_RGB565 ? (u32)codec_c420_encode(src, cols, rows, stride, output)
                            : f == FB_BGR8 && g_c420Arm && codec_c420_arm_fits(src, rows, stride, output)
                                ? (__atomic_fetch_add(&g_c420ArmFrames, 1u, __ATOMIC_RELAXED), (u32)codec_c420_encode_bgr8_arm(src, cols, rows, stride, output))
                            : f == FB_BGR8 || f == FB_RGBA8 ? (u32)codec_c420_encode_888(src, cols, rows, stride, bpp, output)
                            : (u32)codec_c420_encode_conv(src, cols, rows, stride, fmt, fb_column_to_rgb565, output);
            if (len)
            {
                C420hBench(sc, output, cols, len);
                if (g_c420Keep[sc] && len <= cols * rows) {
#if REC_OLD30 == 2
                    /* Only this path has an independent, fixed-size key
                       for every frame. No delta can depend on a skipped key. */
                    if (sc == 1 && g_captureBudget.replayPair &&
                        replay_repeat(g_c420Keep[sc], output, len,
                            (u32)(TicksToUs64(Ticks() - g_recStartTick) - g_storedUs[sc]),
                            g_hasFrame[sc] && g_lastC420[sc] && g_lastFmt[sc] == (u8)fmt &&
                            !PackerOn())) {
                        ++g_guard216.saved;
                        return 0; /* EncodeSlot leaves the cursor unchanged */
                    }
#endif
                    memcpy(g_c420Keep[sc], output, len);
                }
                g_codecFrames[sc] = 0;   /* the next XR32 frame is a keyframe */
                g_codecWords[sc] = words;
                g_c420Frames[sc]++;
                g_lastCodec = 1;
#if REC_OLD30 == 2
                if (output != dst) {
                    const u64 start = Ticks();
                    const u32 rejects = g_delta.rejected;
                    const u32 used = map_store(&g_delta, g_prev[sc], dst, magic, key);
                    map_cost(&g_delta, TicksToUs(Ticks() - start), rejects != g_delta.rejected);
                    return used;
                }
#endif
                *magic = R3D_MAGIC_CFRAME;
                *key = true;
                return len;
            }
        }
    }
#if REC_OLD30 == 2
    if (sc == 1) g_delta.chain = 0; /* XR32 reclaims the entire reference. */
#endif
    if (!g_prev[sc] || (g_bottomDelta && sc == 1 && cap < codec_xr32_max_size(words)))
    {
        /* no reference frame (g_c420Always) and C420 could not take this frame: an empty record,
           which readers skip as damaged */
        g_lastCodec = 2;
        *magic = R3D_MAGIC_CFRAME;
        *key = true;
        return 0;
    }
    g_lastCodec = 0;
    *key = !sameSize || g_codecFrames[sc] % KEYFRAME_EVERY == 0 ||
           (g_replay && TicksToUs64(Ticks() - g_recStartTick) - g_keyUs[sc] >= REPLAY_KEY_US);
    if (*key)
        g_codecFrames[sc] = 0;   /* the next one comes KEYFRAME_EVERY frames from here */
    /* another format (BGR8: HOME Menu and many games): converted a column at a time into the cache
       and encoded from there, not a pass over the whole frame through main memory first */
    u32 len;
    if (fmt & WIDE_FMT)
        len = (u32)codec_xr32_encode_conv(g_prev[sc], src, cols, rows, 2u * stride, fmt, WideColumn, *key, dst);
    else if ((fmt & 7u) == FB_RGB565)
        len = (u32)codec_xr32_encode_strided_v(g_prev[sc], src, cols, rows, stride, 1, *key, 1, dst);
    else
    {
        if ((fmt & 7u) == FB_BGR8 && g_colArm)
            __atomic_fetch_add(&g_colArmFrames, 1u, __ATOMIC_RELAXED);   /* two converters on an Old 3DS */
#if REC_OLD30 == 2
        if (g_bgrPair && g_bottomDelta && sc == 1 && !*key && g_sparse.candidate &&
            cols == 320 && rows == 240 && !(fmt & WIDE_FMT) &&
            (fmt & 7u) == FB_BGR8 && stride == 720 && !g_sparse.disabled) {
            const unsigned mode = sparse_mode(&g_sparse);
            uint32_t equal = 0;
            const u64 begin = Ticks();
            len = mode ? (u32)codec_xr32_sparse_bottom(g_prev[sc],src,stride,fmt,ColumnToRgb565,dst,&equal)
                       : (u32)codec_xr32_encode_conv(g_prev[sc],src,cols,rows,stride,fmt,ColumnToRgb565,0,dst);
            sparse_measure(&g_sparse,mode,len,equal,TicksToUs(Ticks()-begin));
        } else
#endif
            len = (u32)codec_xr32_encode_conv(g_prev[sc], src, cols, rows, stride, fmt, ColumnToRgb565, *key, dst);
    }
    if (g_bottomDelta && sc == 1) compact_result(&g_compact, len, *key);
    g_codecFrames[sc]++;
    g_codecWords[sc] = words;
    *magic = R3D_MAGIC_YFRAME;
    return len;
}

/* Encodes one DMA'd frame: into a staging buffer (packer on), else straight into the ring
   (single producer). */
static void EncodeSlot(Slot *s, bool busy)
{
    const int sc = s->screen;
    const u32 cols = sc == 0 ? 400 : 320, rows = 240, words = cols * rows;
    /* no reference frame (g_c420Always, the launcher plugin's memory): every frame is C420 or an
       empty record, so no room for XR32's worst case (~192 KB against 96 KB) is held back */
    /* When a full XR32 key cannot fit, emit an independent C420 frame
       instead. Never let the unbounded XR32 writer see the smaller cap. */
    const bool shortCap = g_bottomDelta && sc == 1 &&
                          RingFree() < (u32)codec_xr32_max_size(words) + 32u +
                                       (g_audioReserve ? g_audioReserveBytes : 0u);
#if REC_OLD30 == 2
    /* Preserve an active delta chain instead of adding a full C420 frame
       to a congested ring. No sample or reference has been mutated yet. */
    if (shortCap && g_codecFrames[sc] && sc == SecondScreen()) {
        ++g_refHeld;
        Drop(DROP_RING, sc, 0);
        return;
    }
#endif
    const u32 maxLen = g_prev[sc] && !shortCap ? ((u32)codec_xr32_max_size(words) + 15u) & ~15u
                                  : ((u32)codec_c420_size(cols, rows) + 15u) & ~15u;
    const u32 need = sizeof(R3dRecHeader) + maxLen;
    const u32 audio = g_audioReserve ? g_audioReserveBytes : 0u;
    u32 pos = (u32)(g_w % g_ringSize);
    const u32 tail = g_ringSize - pos;
    /* with the packer the place in the ring is not known yet: room for the worst pad too */
    const u32 padBytes = !PackerOn() && tail < need && !g_ringOver ? tail : 0;
    const u32 room = PackerOn() ? (g_ringOver ? need : 2u * need) : padBytes + need;
    const u32 freeBytes = RingFree();
    u32 reserve = audio;
#if REC_OLD30 == 2
    /* Keep enough space for every queued audio item, even if the
       152-item queue fills completely. Only a primary C420 may borrow
       the surplus, never a staged frame, a microphone or a delta. */
    _Static_assert(COMPACT_BGR_QUEUE * (sizeof(R3dRecHeader) + AUDIO_BYTES + AUDIO_TRAILER)
                   <= 104u * KB, "reserve must fit the entire PCM queue");
    if (g_mapPlay && !sc && !g_cfg.mic && !PackerOn() && g_ringMirror &&
        g_aqCap == COMPACT_BGR_QUEUE && audio == 128u * KB &&
        freeBytes < room + audio && freeBytes >= room + 104u * KB) {
        reserve = 104u * KB;
        ++g_extraRoom;
    }
#endif
    if (freeBytes < room + reserve)
    {
        /* SD behind: video gives way, audio keeps AUDIO_RESERVE. No keyframe needed after
           a skipped frame: the encoder's reference (g_prev) is the last frame it stored. */
        Drop(DROP_RING, sc, 0);
        return;
    }
    const u8 *src = s->buf;
    u32 stride = s->stride;
    u32 fmt = s->fmt;   /* the frame's format as EncodeFrame reads it */
    if (s->wide)
    {
        /* 800 columns: XR32 from pairs of columns averaged into one (EncodeFrame), no Q565 */
        g_wideStride = stride;
        fmt |= WIDE_FMT;
    }
    else if ((fmt & 7u) != FB_RGB565 && g_intraOn)
    {
        /* BGR8 / RGBA8 / ...: pack to RGB565 in place for Q565 (output never overtakes input).
           Without Q565, XR32 converts a column at a time (EncodeFrame). */
        if (fb_to_rgb565((u16 *)s->buf, s->buf, fmt, cols, rows, s->stride, 1) != words * 2)
            return;
        stride = rows * 2;
        fmt = FB_RGB565;
        s->packed = 1;
    }
    R3dRecHeader hd = { R3D_MAGIC_YFRAME, 0, s->timeUs, (u8)sc, (u8)s->fmt, (u16)cols };
    u32 magic = 0;
    bool key = false;
    if (PackerOn())
    {
        Stage *st = &g_stage[g_stHead % g_stageN];
        hd.len = EncodeFrame(sc, src, fmt, cols, stride, st->buf, maxLen, &magic, &key, busy);
        g_lastLen = hd.len;
        hd.magic = magic;
        hd.screen = (u8)(sc | (key ? R3D_SCREEN_KEY : 0));
        st->h = hd;
        const u32 rec = sizeof(R3dRecHeader) + ((hd.len + 15u) & ~15u);
        st->reserve = g_ringOver ? rec : 2u * rec;
        __atomic_add_fetch(&g_reserved, st->reserve, __ATOMIC_SEQ_CST);
        __atomic_store_n(&st->ready, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_stHead, g_stHead + 1, __ATOMIC_RELEASE);
        LightEvent_Signal(&g_packEvent);
        return;
    }
    if (padBytes)
    {
        PutPad(pos, padBytes);
        pos = 0;
    }
    u8 *payload = g_ring + pos + sizeof(R3dRecHeader);
    hd.len = EncodeFrame(sc, src, fmt, cols, stride, payload, maxLen, &magic, &key, busy);
#if REC_OLD30 == 2
    if (!hd.len && g_captureBudget.replayPair && sc == 1) return;
#endif
    g_lastLen = hd.len;
    hd.magic = magic;
    hd.screen = (u8)(sc | (key ? R3D_SCREEN_KEY : 0));
#if REC_OLD30 == 2
    if (sc == 1 && magic == R3D_MAGIC_CFRAME && g_bgrPair && g_delta.chain)
        hd.screen |= R3D_SCREEN_RETAIN;
#endif
    const u32 stored = (hd.len + 15u) & ~15u;
    memset(payload + hd.len, 0, stored - hd.len);
    *(R3dRecHeader *)(g_ring + pos) = hd;
    const u64 at = g_w + padBytes;
    if (padBytes)
        __atomic_store_n(&g_w, g_w + padBytes, __ATOMIC_RELEASE);
    RingCommit(sizeof(R3dRecHeader) + stored);
    VideoStored(sc, at, &hd);
}

/* Replay buffer, converter thread with nothing to encode: a screen whose picture has not changed
   for REPLAY_KEY_US gets its last picture again as a key frame (a still FCRAM framebuffer is never
   captured again: PollScreens), so a clip finds every screen's picture near its start. From the
   reference frame (XR32), or the kept bytes when the last frame was C420. */
static void StoreAgain(int sc)
{
    const u32 cols = sc == 0 ? 400 : 320, rows = 240, words = cols * rows;
    if (g_codecWords[sc] != words || (g_lastC420[sc] ? !g_c420Keep[sc] : !g_prev[sc] || !g_againBuf))
        return;
    const u32 maxLen = ((u32)codec_xr32_max_size(words) + 15u) & ~15u;
    const u32 need = sizeof(R3dRecHeader) + maxLen;
    u32 pos = (u32)(g_w % g_ringSize);
    const u32 tail = g_ringSize - pos;
    const u32 padBytes = tail < need && !g_ringOver ? tail : 0;
    if (RingFree() < padBytes + need + (g_audioReserve ? g_audioReserveBytes : 0u))
        return;   /* the card is behind: later */
    if (padBytes)
    {
        PutPad(pos, padBytes);
        pos = 0;
    }
    u8 *payload = g_ring + pos + sizeof(R3dRecHeader);
    R3dRecHeader hd = { R3D_MAGIC_YFRAME, 0, TicksToUs(Ticks() - g_recStartTick), (u8)(sc | R3D_SCREEN_KEY), g_lastFmt[sc],
                        (u16)cols };
    if (g_lastC420[sc])
    {
        hd.magic = R3D_MAGIC_CFRAME;
        hd.len = (u32)codec_c420_size(cols, rows);
        memcpy(payload, g_c420Keep[sc], hd.len);
    }
    else
    {
        /* a key frame of the reference's picture; from a copy: the encoder clears the reference
           first and fills it again from what it encodes */
        memcpy(g_againBuf, g_prev[sc], words * 2u);
        hd.len = (u32)codec_xr32_encode_strided_v(g_prev[sc], g_againBuf, cols, rows, rows * 2u, 1, 1, 1, payload);
        g_codecFrames[sc] = 1;
    }
    const u32 stored = (hd.len + 15u) & ~15u;
    memset(payload + hd.len, 0, stored - hd.len);
    *(R3dRecHeader *)(g_ring + pos) = hd;
    const u64 at = g_w + padBytes;
    if (padBytes)
        __atomic_store_n(&g_w, g_w + padBytes, __ATOMIC_RELEASE);
    RingCommit(sizeof(R3dRecHeader) + stored);
    VideoStored(sc, at, &hd);
    g_replayAgain++;
}

/* Packer: the oldest staged frame into the ring, Huffman-coded when that is smaller and the
   converter is not waiting for a staging buffer. */
static void PackStage(void)
{
    Stage *st = &g_stage[g_stTail % g_stageN];
    const u64 t0 = Ticks();
    const u32 raw = st->h.len, rawStored = (raw + 15u) & ~15u;
    const int sc = st->h.screen & 1;
    u32 pos = (u32)(g_w % g_ringSize);
    const u32 tail = g_ringSize - pos;
    const u32 padBytes = tail < sizeof(R3dRecHeader) + rawStored && !g_ringOver ? tail : 0;
    if (padBytes)
    {
        PutPad(pos, padBytes);
        pos = 0;
    }
    u8 *payload = g_ring + pos + sizeof(R3dRecHeader);
    R3dRecHeader hd = st->h;
    size_t coded = 0;
    const bool xr32 = hd.magic == R3D_MAGIC_YFRAME;   /* Q565 frames go in as they are */
    if (g_huffOn && xr32 && raw >= HUFF_MIN_BYTES && !g_convWaiting)
    {
        coded = huff_encode(st->buf, raw, payload, raw - raw / 32u);   /* at least ~3% smaller */
        g_huffFrames++;
        g_huffIn += raw;
        g_huffOut += coded ? coded : raw;
        g_huffKept += coded == 0;
    }
    else if (g_huffOn && xr32 && raw >= HUFF_MIN_BYTES)
        g_huffBusy++;
    if (coded)
    {
        hd.magic = R3D_MAGIC_HFRAME;
        hd.len = (u32)coded;
    }
    else
        memcpy(payload, st->buf, raw);
    const u32 stored = (hd.len + 15u) & ~15u;
    memset(payload + hd.len, 0, stored - hd.len);
    *(R3dRecHeader *)(g_ring + pos) = hd;
    const u64 at = g_w + padBytes;
    if (padBytes)
        __atomic_store_n(&g_w, g_w + padBytes, __ATOMIC_RELEASE);
    RingCommit(sizeof(R3dRecHeader) + stored);
    __atomic_sub_fetch(&g_reserved, st->reserve, __ATOMIC_SEQ_CST);
    VideoStored(sc, at, &hd);
    g_packTicks += Ticks() - t0;
    __atomic_store_n(&st->ready, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_stTail, g_stTail + 1, __ATOMIC_RELEASE);
}
