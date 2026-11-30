#include "bmp.h"

#include <string.h>

#include "convert.h"

/* ------------------------------------------------------------------ writing */

void bmp_shot_size(const BmpScreen *top, const BmpScreen *bottom, uint32_t *w, uint32_t *h)
{
    const int t = top && top->px, b = bottom && bottom->px;
    *w = t ? 400u : b ? 320u : 0u;
    *h = t && b ? 2u * BMP_ROWS : t || b ? BMP_ROWS : 0u;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8), p[2] = (uint8_t)(v >> 16), p[3] = (uint8_t)(v >> 24);
}

uint32_t bmp_header(uint8_t *out, uint32_t w, uint32_t h)
{
    const uint32_t rowBytes = (w * 3u + 3u) & ~3u, size = BMP_HEADER + rowBytes * h;
    memset(out, 0, BMP_HEADER);
    out[0] = 'B', out[1] = 'M';
    put32(out + 2, size);
    put32(out + 10, BMP_HEADER);
    put32(out + 14, 40);   /* BITMAPINFOHEADER */
    put32(out + 18, w);
    put32(out + 22, h);
    out[26] = 1;           /* planes */
    out[28] = 24;          /* bits a pixel */
    put32(out + 34, rowBytes * h);
    put32(out + 38, 2835); /* 72 dpi */
    put32(out + 42, 2835);
    return size;
}

/* Pixel r of the column at `col` as B, G, R. */
static void pixel(uint8_t *o, const uint8_t *col, uint32_t fmt, uint32_t r)
{
    switch (fmt & 7u) {
    case FB_RGBA8: { /* bytes A, B, G, R */
        const uint8_t *p = col + r * 4u;
        o[0] = p[1], o[1] = p[2], o[2] = p[3];
        return;
    }
    case FB_BGR8: {
        const uint8_t *p = col + r * 3u;
        o[0] = p[0], o[1] = p[1], o[2] = p[2];
        return;
    }
    default: {
        const uint32_t v = (uint32_t)col[r * 2u] | (uint32_t)col[r * 2u + 1u] << 8;
        uint32_t R, G, B;
        if ((fmt & 7u) == FB_RGB565)
            R = v >> 11, G = (v >> 5) & 63u, B = v & 31u, G = (G << 2) | (G >> 4);
        else if ((fmt & 7u) == FB_RGB5A1)
            R = v >> 11, G = (v >> 6) & 31u, B = (v >> 1) & 31u, G = (G << 3) | (G >> 2);
        else { /* RGBA4 */
            R = v >> 12, G = (v >> 8) & 15u, B = (v >> 4) & 15u;
            o[0] = (uint8_t)(B * 17u), o[1] = (uint8_t)(G * 17u), o[2] = (uint8_t)(R * 17u);
            return;
        }
        o[0] = (uint8_t)((B << 3) | (B >> 2)), o[1] = (uint8_t)G, o[2] = (uint8_t)((R << 3) | (R >> 2));
        return;
    }
    }
}

static int known(uint32_t fmt) { return (fmt & 7u) <= FB_RGBA4; }

/* Row k of one screen (pixel r = k of each column) into out, cols x 3 bytes. */
static void screen_row(uint8_t *out, const BmpScreen *s, uint32_t k)
{
    for (uint32_t c = 0; c < s->cols; c++, out += 3) {
        if (!s->wide) {
            pixel(out, s->px + (size_t)c * s->stride, s->fmt, k);
            continue;
        }
        uint8_t a[3], b[3];
        pixel(a, s->px + (size_t)(2u * c) * s->stride, s->fmt, k);
        pixel(b, s->px + (size_t)(2u * c + 1u) * s->stride, s->fmt, k);
        for (int i = 0; i < 3; i++)
            out[i] = (uint8_t)((a[i] + b[i] + 1u) >> 1);
    }
}

int bmp_shot_row(uint8_t *out, const BmpScreen *top, const BmpScreen *bottom, uint32_t k)
{
    const int t = top && top->px, b = bottom && bottom->px;
    if ((t && !known(top->fmt)) || (b && !known(bottom->fmt)))
        return 0;
    if (t && b) {
        if (k >= BMP_ROWS) { /* the upper half: the top screen */
            screen_row(out, top, k - BMP_ROWS);
            return 1;
        }
        const uint32_t side = (400u - bottom->cols) / 2u;
        memset(out, 0, side * 3u);
        screen_row(out + side * 3u, bottom, k);
        memset(out + (side + bottom->cols) * 3u, 0, (400u - side - bottom->cols) * 3u);
        return 1;
    }
    if (t || b)
        screen_row(out, t ? top : bottom, k);
    return t || b;
}

/* ------------------------------------------------------------------ reading */

static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }

int bmp_parse(const uint8_t *d, size_t n, BmpInfo *bi)
{
    if (n < BMP_HEADER || d[0] != 'B' || d[1] != 'M')
        return 0;
    const uint32_t hdr = get32(d + 14), comp = get32(d + 30);
    const int32_t w = (int32_t)get32(d + 18), h = (int32_t)get32(d + 22);
    bi->bpp = get16(d + 28);
    bi->offset = get32(d + 10);
    if (hdr < 40 || w <= 0 || w > 4096 || h == 0 || h < -4096 || h > 4096 || get16(d + 26) != 1 ||
        (bi->bpp != 24 && bi->bpp != 32) || !(comp == 0 || (comp == 3 && bi->bpp == 32)) || bi->offset < 14u + hdr)
        return 0;
    bi->w = (uint32_t)w;
    bi->h = (uint32_t)(h < 0 ? -h : h);
    bi->topDown = h < 0;
    bi->rowBytes = (bi->w * (bi->bpp / 8u) + 3u) & ~3u;
    return 1;
}

int bmp_layout(const BmpInfo *bi, BmpRegion region[2])
{
    memset(region, 0, 2 * sizeof(BmpRegion));
    if (bi->w == 400 && bi->h == 2u * BMP_ROWS) {
        region[0] = (BmpRegion){1, 0, 0, 400, 1};
        region[1] = (BmpRegion){1, 40, BMP_ROWS, 320, 1};
        return 3;
    }
    if (bi->h != BMP_ROWS)
        return 0;
    if (bi->w == 400 || bi->w == 800) {
        region[0] = (BmpRegion){1, 0, 0, 400, bi->w / 400u};
        return 1;
    }
    if (bi->w == 320) {
        region[1] = (BmpRegion){1, 0, 0, 320, 1};
        return 2;
    }
    return 0;
}

void bmp_row_to_frames(const BmpInfo *bi, const BmpRegion region[2], uint32_t y, const uint8_t *row,
                       uint16_t *frame[2])
{
    const uint32_t px = bi->bpp / 8u;
    for (int s = 0; s < 2; s++) {
        const BmpRegion *g = &region[s];
        if (!g->on || !frame[s] || y < g->y0 || y >= g->y0 + BMP_ROWS)
            continue;
        const uint32_t r = BMP_ROWS - 1u - (y - g->y0); /* word r of a column: screen y = 239 - r */
        const uint8_t *p = row + (size_t)g->x0 * px;
        uint16_t *out = frame[s] + r;
        for (uint32_t c = 0; c < g->cols; c++, p += px * g->step, out += BMP_ROWS)
            *out = (uint16_t)(((uint32_t)(p[2] >> 3) << 11) | ((uint32_t)(p[1] >> 2) << 5) | (p[0] >> 3));
    }
}
