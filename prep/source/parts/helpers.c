/* prep.c, part: small helpers.
   Not compiled alone: prep.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ small helpers */

void prep_path(char *out, size_t n, const char *base, const char *ext)
{
    snprintf(out, n, "%s.%s", base, ext);
}

/* the main screen (the bottom one alone, or by main_screen=bottom); the buttons wait like the second screen */
static uint32_t main_bits(const PrepJob *j) { return j->bottomOnly || (j->fh.flags & R3D_FILE_MAIN_BOTTOM) ? 2u : 1u; }
static uint32_t wait_ms(const PrepJob *j, uint32_t dirty)
{
    return dirty & main_bits(j) ? COALESCE_MS(j->fps) : SECOND_WAIT_MS(j->fps);
}

static uint64_t now_us(const PrepJob *j)
{
    return j->opt.nowUs ? j->opt.nowUs() : 0;
}

static double ms_since(const PrepJob *j, uint64_t t0)
{
    return (now_us(j) - t0) / 1000.0;
}

static int fail(PrepJob *j, const char *what)
{
    if (!j->err[0])
        snprintf(j->err, sizeof(j->err), "%s", what);
    return PREP_ERROR;
}

static uint32_t crc32_update(uint32_t crc, const void *data, size_t n)
{
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    const uint8_t *p = data;
    crc = ~crc;
    while (n--)
        crc = table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}


static int put(PrepJob *j, FILE *f, const void *data, size_t n)
{
    return fwrite(data, 1, n, f) == n ? 0 : fail(j, "write failed (SD card full?)");
}

/* A big block in one request to the card. stdio hands a block larger than the stream's buffer to
   the card in pieces of that buffer, and devkitARM's is BUFSIZ = 1 KB (the MP4 is unbuffered: then
   1 KB at a time as well): each 256 KB output buffer went as 256 writes, ~3.5 s of them on an Old
   3DS once the card slowed (2026-11-30: the writer busy 95% of the time, resume points ~3 s). */
static int put_direct(PrepJob *j, FILE *f, const void *data, size_t n)
{
    if (fflush(f))
        return fail(j, "write failed (SD card full?)");
    const int fd = fileno(f);
    const uint8_t *p = data;
    while (n) {
        const ssize_t w = write(fd, p, n);
        if (w <= 0)
            return fail(j, "write failed (SD card full?)");
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int stopped(const PrepJob *j)
{
    return j->abort || j->err[0];
}
