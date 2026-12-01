/* prep.c, part: pictures -> YUV 4:2:0.
   Not compiled alone: prep.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ picture -> YUV 4:2:0 */

/* BT.601 limited range, as tests/encbench; RGB565 -> 8 bit as r3dconv (x * 255 / 31).
   A pixel's 8-bit R, G, B are kept in one word, 10 bits apart (R << 20 | G << 10 | B): its Y comes
   from it, and the sum of a 2 x 2 block's words is the block's R, G and B sums at once (4 x 255 fits
   in 10 bits) for U and V. The same bytes as tables per colour and channel, a third of the loads. */
static uint32_t g_er[32], g_eg[64], g_eb[32];      /* RGB565 fields -> their share of the word */
static uint32_t g_cr[96], g_cg[128], g_cb[96];     /* the same from C420's table indices (codec.h) */

#define RGB_R(p) ((int32_t)((p) >> 20))
#define RGB_G(p) ((int32_t)(((p) >> 10) & 1023u))
#define RGB_B(p) ((int32_t)((p) & 1023u))
#define Y_OF(p) ((uint8_t)((66 * RGB_R(p) + 129 * RGB_G(p) + 25 * RGB_B(p) + 128 + 4096) >> 8))
#define U_OF(s) ((uint8_t)((((-38 * RGB_R(s) - 74 * RGB_G(s) + 112 * RGB_B(s)) >> 2) + 128 + 32768) >> 8))
#define V_OF(s) ((uint8_t)((((112 * RGB_R(s) - 94 * RGB_G(s) - 18 * RGB_B(s)) >> 2) + 128 + 32768) >> 8))
#define RGB565(p) (g_er[(p) >> 11] + g_eg[((p) >> 5) & 63u] + g_eb[(p) & 31u])

static void yuv_tables(void)
{
    for (uint32_t i = 0; i < 64; i++) {
        g_eg[i] = (i * 255 / 63) << 10;
        if (i < 32)
            g_er[i] = (i * 255 / 31) << 20, g_eb[i] = i * 255 / 31;
    }
    codec_c420_init();
    for (uint32_t i = 0; i < 128; i++) {
        g_cg[i] = g_eg[(codec_c420_g[i] >> 5) & 63u];
        if (i < 96)
            g_cr[i] = g_er[codec_c420_r[i] >> 11], g_cb[i] = g_eb[codec_c420_b[i] & 31u];
    }
}

/* the screens in the video: both (400 x 480), the top or the bottom one (400 x 240) */
#define SCREEN_SHOWN(j, sc) ((sc) == 0 ? !(j)->bottomOnly : ((j)->both || (j)->bottomOnly))

/* One screen (column-major, word 0 = bottom row, 240 rows) into the picture at (ox, oy). */
static void yuv_screen(const PrepJob *j, int sc)
{
    const int W = 400, cols = sc ? 320 : 400, ox = sc ? 40 : 0, oy = sc && !j->bottomOnly ? 240 : 0;
    uint8_t *Y = j->yuv, *U = Y + W * j->H, *V = U + W * j->H / 4;
    const uint16_t *px = j->px[sc];
    for (int y = 0; y < 240; y += 2) {
        uint8_t *y0 = Y + (oy + y) * W + ox, *y1 = y0 + W;
        uint8_t *u = U + ((oy + y) / 2) * (W / 2) + ox / 2, *v = V + ((oy + y) / 2) * (W / 2) + ox / 2;
        const uint16_t *c = px + (239 - y);   /* column x: c[0] = row y, c[-1] = row y + 1 */
        for (int x = 0; x < cols; x += 2, c += 480) {
            const uint32_t a = RGB565(c[0]), b = RGB565(c[-1]), d = RGB565(c[240]), e = RGB565(c[239]);
            y0[x] = Y_OF(a), y0[x + 1] = Y_OF(d), y1[x] = Y_OF(b), y1[x + 1] = Y_OF(e);
            const uint32_t s = a + b + d + e;
            u[x / 2] = U_OF(s);
            v[x / 2] = V_OF(s);
        }
    }
}

/* One screen's C420 words (codec.h) into the picture at (ox, oy), the same bytes as decoding them
   into px and yuv_screen: a C420 block is a YUV 4:2:0 block (2 x 2, rows paired the same way).
   CODEC_C420_BLOCK's arithmetic, with the words above in place of its RGB565 tables. */
static void yuv_c420(const PrepJob *j, int sc)
{
    const int W = 400, cols = sc ? 320 : 400, ox = sc ? 40 : 0, oy = sc && !j->bottomOnly ? 240 : 0;
    uint8_t *Y = j->yuv, *U = Y + W * j->H, *V = U + W * j->H / 4;
    const uint32_t *words = (const uint32_t *)j->c420[sc];   /* column pair x / 2: 120 words, row pair r / 2 */
    /* rows outside, as yuv_screen: the picture is written in order, a word read per block (a cache
       line holds 8 row pairs of a column pair, used by the next 7 rounds) */
    for (int r = 0; r < 240; r += 2) {
        const int y = 238 - r;   /* stored rows r, r + 1 = picture rows y + 1, y */
        uint8_t *y0 = Y + (oy + y) * W + ox, *y1 = y0 + W;
        uint8_t *u = U + ((oy + y) / 2) * (W / 2) + ox / 2, *v = V + ((oy + y) / 2) * (W / 2) + ox / 2;
        const uint32_t *wp = words + r / 2;
        for (int x = 0; x < cols; x += 2, wp += 120) {
            const uint32_t w = *wp;
            const int32_t co = (int32_t)((w >> 20) & 63u) - 32, cg = (int32_t)(w >> 26) - 32;
            const uint32_t A = (uint32_t)(2 * co - 2 * cg + 2 + 128), B = (uint32_t)(-2 * co - 2 * cg + 2 + 128),
                           C = (uint32_t)(2 * cg + 1 + 64);
            uint32_t s0 = 4u * (w & 31u) + 2u, s1 = 4u * ((w >> 5) & 31u), s2 = 4u * ((w >> 10) & 31u),
                     s3 = 4u * ((w >> 15) & 31u) + 1u;
            /* (x, r) (x, r + 1) (x + 1, r) (x + 1, r + 1) */
            const uint32_t p0 = g_cr[(s0 + A) >> 2] + g_cg[(s0 + C) >> 1] + g_cb[(s0 + B) >> 2];
            const uint32_t p1 = g_cr[(s1 + A) >> 2] + g_cg[(s1 + C) >> 1] + g_cb[(s1 + B) >> 2];
            const uint32_t p2 = g_cr[(s2 + A) >> 2] + g_cg[(s2 + C) >> 1] + g_cb[(s2 + B) >> 2];
            const uint32_t p3 = g_cr[(s3 + A) >> 2] + g_cg[(s3 + C) >> 1] + g_cb[(s3 + B) >> 2];
            y0[x] = Y_OF(p1), y0[x + 1] = Y_OF(p3), y1[x] = Y_OF(p0), y1[x + 1] = Y_OF(p2);
            const uint32_t s = p0 + p1 + p2 + p3;
            u[x / 2] = U_OF(s);
            v[x / 2] = V_OF(s);
        }
    }
}

/* [P] px of a screen whose last frame was C420, made when something needs it */
static void px_fresh(PrepJob *j, int sc)
{
    if (!j->pxStale[sc])
        return;
    const uint64_t t0 = now_us(j);
    const uint32_t cols = sc ? 320 : 400;
    codec_c420_decode(j->c420[sc], (size_t)cols * 240, j->px[sc], cols, 240);
    j->pxStale[sc] = 0;
    j->st.decodeMs += ms_since(j, t0);
}
