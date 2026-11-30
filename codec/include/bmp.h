#ifndef BMP_H
#define BMP_H

/*
 * Screenshots as 24-bit BMP files: written by the recorder module from the screens' framebuffers,
 * read back by the app (its own and Rosalina's, /luma/screenshots). No libctru here
 * (tests/host/test_bmp.c).
 *
 * A framebuffer is stored rotated (convert.h): column c is screen x = c, its pixel r is screen
 * y = 239 - r. A bottom-up BMP's row k (k = 0 the bottom one) is so pixel r = k of every column:
 * no rotation buffer, one row at a time.
 *
 * The picture a screenshot holds: both screens 400 x 480 (the top one, the bottom one under it
 * centred, black at its sides), or one screen, 400 x 240 or 320 x 240.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BMP_HEADER 54u
#define BMP_ROWS 240u   /* every screen is 240 pixels high */

/* One screen's framebuffer: `cols` columns (400 or 320) of BMP_ROWS pixels, `stride` bytes apart,
   pixel format FB_* (convert.h, flag bits above bit 2 ignored); `wide`: the top screen in 800 px
   mode, 2 x cols columns, each pair averaged. px NULL: this screen is not in the picture. */
typedef struct {
    const uint8_t *px;
    uint32_t fmt, cols, stride;
    int wide;
} BmpScreen;

/* The picture's size for these screens (0 x 0 when neither has pixels). */
void bmp_shot_size(const BmpScreen *top, const BmpScreen *bottom, uint32_t *w, uint32_t *h);
/* The 54-byte header of a w x h 24-bit bottom-up BMP; returns the file's size. */
uint32_t bmp_header(uint8_t *out, uint32_t w, uint32_t h);
/* BMP row k (0: the bottom one) of the picture, w x 3 bytes of B, G, R (w a multiple of 4: no
   padding). Returns 0 for an unknown pixel format. */
int bmp_shot_row(uint8_t *out, const BmpScreen *top, const BmpScreen *bottom, uint32_t k);

/* A BMP file's header, as read. */
typedef struct {
    uint32_t w, h;
    uint32_t bpp;        /* 24 or 32 */
    uint32_t offset;     /* where the pixels start */
    uint32_t rowBytes;   /* one row with its padding to 4 bytes */
    int topDown;         /* rows stored top first (a negative height) */
} BmpInfo;

/* Reads the header (at least BMP_HEADER bytes): 1 when it is an uncompressed 24 / 32-bit BMP. */
int bmp_parse(const uint8_t *data, size_t n, BmpInfo *bi);

/* Where each screen is in a picture: x0, y0 (from the top), and every `step`th column (2: an
   800 px wide top screen). */
typedef struct {
    int on;
    uint32_t x0, y0, cols, step;
} BmpRegion;

/* The screens a picture of this size holds: 400 x 480 both, 400 or 800 x 240 the top one,
   320 x 240 the bottom one. Returns a mask (bit 0 top, bit 1 bottom), 0 for any other size. */
int bmp_layout(const BmpInfo *bi, BmpRegion region[2]);

/* Picture row y (0: the top one) of the file, `row` its bytes as stored: into the column-major
   RGB565 frames (convert.h layout, 240 words a column, word 0 the bottom row) of the screens it
   crosses. frame[s] NULL: that screen is not wanted. */
void bmp_row_to_frames(const BmpInfo *bi, const BmpRegion region[2], uint32_t y, const uint8_t *row,
                       uint16_t *frame[2]);

#ifdef __cplusplus
}
#endif

#endif /* BMP_H */
