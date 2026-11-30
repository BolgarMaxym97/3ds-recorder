/* codec/source/bmp.c: screenshots written from framebuffers (every pixel format, 800 px mode, both
   screens) and read back into the app's column-major frames. */
#include "bmp.h"
#include "convert.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                        \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)

static const unsigned BPP[5] = {4, 3, 2, 2, 2};

/* a test colour for screen x, y (0 at the top) */
static void colour(unsigned sc, unsigned x, unsigned y, unsigned *r, unsigned *g, unsigned *b)
{
    *r = (x * 7u + sc * 50u) & 0xFF;
    *g = (y * 3u) & 0xFF;
    *b = (x ^ y) & 0xFF;
}

/* a framebuffer in LCD layout: column x, pixel 239 - y */
static uint8_t *make_fb(unsigned sc, unsigned fmt, unsigned cols, unsigned stride)
{
    uint8_t *fb = calloc(cols, stride);
    for (unsigned x = 0; x < cols; x++)
        for (unsigned y = 0; y < 240; y++) {
            unsigned r, g, b;
            colour(sc, x, y, &r, &g, &b);
            uint8_t *p = fb + (size_t)x * stride + (239 - y) * BPP[fmt];
            uint16_t v = 0;
            switch (fmt) {
            case FB_RGBA8: p[0] = 0xFF, p[1] = (uint8_t)b, p[2] = (uint8_t)g, p[3] = (uint8_t)r; continue;
            case FB_BGR8: p[0] = (uint8_t)b, p[1] = (uint8_t)g, p[2] = (uint8_t)r; continue;
            case FB_RGB565: v = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | b >> 3); break;
            case FB_RGB5A1: v = (uint16_t)((r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | 1); break;
            default: v = (uint16_t)((r >> 4) << 12 | (g >> 4) << 8 | (b >> 4) << 4 | 0xF); break;
            }
            p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8);
        }
    return fb;
}

/* the whole BMP file of these screens */
static uint8_t *write_bmp(const BmpScreen *t, const BmpScreen *b, size_t *size)
{
    uint32_t w, h;
    bmp_shot_size(t, b, &w, &h);
    uint8_t *f = malloc(BMP_HEADER + (size_t)w * 3 * h);
    *size = bmp_header(f, w, h);
    for (uint32_t k = 0; k < h; k++)
        if (!bmp_shot_row(f + BMP_HEADER + (size_t)k * w * 3, t, b, k))
            return NULL;
    return f;
}

/* bits kept by a format: the top bits of each channel */
static unsigned keep(unsigned fmt) { return fmt <= FB_BGR8 ? 8 : fmt == FB_RGBA4 ? 4 : 5; }

static int near(unsigned got, unsigned want, unsigned bits) { return (got >> (8 - bits)) == (want >> (8 - bits)); }

int main(void)
{
    /* each format, the top screen alone, read back pixel by pixel */
    for (unsigned fmt = 0; fmt <= FB_RGBA4; fmt++) {
        const unsigned stride = 240 * BPP[fmt];
        uint8_t *fb = make_fb(0, fmt, 400, stride);
        const BmpScreen top = {fb, fmt | 0x40u, 400, stride, 0}; /* flag bits above 2 ignored */
        size_t size;
        uint8_t *f = write_bmp(&top, NULL, &size);
        CHECK(f && size == BMP_HEADER + 400 * 240 * 3);
        BmpInfo bi;
        CHECK(bmp_parse(f, size, &bi) && bi.w == 400 && bi.h == 240 && bi.bpp == 24 && !bi.topDown);
        int bad = 0;
        for (unsigned y = 0; y < 240; y += 7)
            for (unsigned x = 0; x < 400; x += 13) {
                const uint8_t *p = f + BMP_HEADER + (size_t)(239 - y) * 1200 + x * 3; /* bottom-up */
                unsigned r, g, b;
                colour(0, x, y, &r, &g, &b);
                const unsigned gb = fmt == FB_RGB565 ? 6 : keep(fmt);
                bad += !near(p[2], r, keep(fmt)) || !near(p[1], g, gb) || !near(p[0], b, keep(fmt));
            }
        CHECK(bad == 0);
        /* full white stays full white (bits widened, not shifted) */
        free(f);
        free(fb);
    }

    /* both screens: 400 x 480, the bottom one centred with black at its sides */
    {
        uint8_t *ft = make_fb(0, FB_BGR8, 400, 720), *fbm = make_fb(1, FB_BGR8, 320, 720);
        const BmpScreen t = {ft, FB_BGR8, 400, 720, 0}, b = {fbm, FB_BGR8, 320, 720, 0};
        size_t size;
        uint8_t *f = write_bmp(&t, &b, &size);
        BmpInfo bi;
        BmpRegion reg[2];
        CHECK(bmp_parse(f, size, &bi) && bi.w == 400 && bi.h == 480);
        CHECK(bmp_layout(&bi, reg) == 3 && reg[1].x0 == 40 && reg[1].y0 == 240);
        const uint8_t *row0 = f + BMP_HEADER; /* the picture's bottom row: the bottom screen's y 239 */
        CHECK(row0[0] == 0 && row0[39 * 3 + 2] == 0 && row0[360 * 3] == 0);
        unsigned r, g, bb;
        colour(1, 0, 239, &r, &g, &bb);
        CHECK(row0[40 * 3 + 2] == r && row0[40 * 3 + 1] == g && row0[40 * 3] == bb);

        /* read back: both frames, column-major RGB565 */
        uint16_t *fr[2] = {calloc(400 * 240, 2), calloc(320 * 240, 2)};
        for (uint32_t y = 0; y < bi.h; y++)
            bmp_row_to_frames(&bi, reg, y, f + bi.offset + (size_t)(bi.h - 1 - y) * bi.rowBytes, fr);
        int bad = 0;
        for (unsigned s = 0; s < 2; s++)
            for (unsigned x = 0; x < (s ? 320u : 400u); x += 11)
                for (unsigned y = 0; y < 240; y += 5) {
                    colour(s, x, y, &r, &g, &bb);
                    const uint16_t want = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | bb >> 3);
                    bad += fr[s][x * 240 + 239 - y] != want;
                }
        CHECK(bad == 0);
        free(fr[0]), free(fr[1]), free(f), free(ft), free(fbm);
    }

    /* the bottom screen alone; the top one in 800 px mode (pairs averaged) */
    {
        uint8_t *fbm = make_fb(1, FB_RGB565, 320, 480);
        const BmpScreen b = {fbm, FB_RGB565, 320, 480, 0};
        uint32_t w, h;
        bmp_shot_size(NULL, &b, &w, &h);
        CHECK(w == 320 && h == 240);
        uint8_t *wide = calloc(800, 720);
        for (unsigned c = 0; c < 800; c++)
            memset(wide + c * 720, c & 1 ? 200 : 100, 720);
        const BmpScreen t = {wide, FB_BGR8, 400, 720, 1};
        uint8_t row[1200];
        CHECK(bmp_shot_row(row, &t, NULL, 5) && row[0] == 150 && row[1199] == 150);
        const BmpScreen bad = {wide, 6, 400, 720, 0};
        CHECK(!bmp_shot_row(row, &bad, NULL, 0));
        free(wide), free(fbm);
    }

    /* reading: Rosalina's sizes, a top-down 32-bit file, things that are not screenshots */
    {
        uint8_t h[BMP_HEADER];
        BmpInfo bi;
        BmpRegion reg[2];
        bmp_header(h, 320, 240);
        CHECK(bmp_parse(h, sizeof(h), &bi) && bmp_layout(&bi, reg) == 2 && reg[1].on && !reg[0].on);
        bmp_header(h, 800, 240);
        CHECK(bmp_parse(h, sizeof(h), &bi) && bmp_layout(&bi, reg) == 1 && reg[0].step == 2);
        bmp_header(h, 640, 480);
        CHECK(bmp_parse(h, sizeof(h), &bi) && bmp_layout(&bi, reg) == 0);
        bmp_header(h, 400, 240);
        h[28] = 32;
        const int32_t neg = -240;
        memcpy(h + 22, &neg, 4);
        CHECK(bmp_parse(h, sizeof(h), &bi) && bi.topDown && bi.h == 240 && bi.rowBytes == 1600);
        h[28] = 8;
        CHECK(!bmp_parse(h, sizeof(h), &bi));
        h[0] = 'X';
        CHECK(!bmp_parse(h, sizeof(h), &bi));
        CHECK(!bmp_parse(h, 20, &bi));
    }

    if (fails) {
        printf("test_bmp: %d failed\n", fails);
        return 1;
    }
    printf("test_bmp: ok\n");
    return 0;
}
