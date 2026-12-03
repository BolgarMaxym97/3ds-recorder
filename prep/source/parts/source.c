/* prep.c, part: reading the recording.
   Not compiled alone: prep.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ---- the recording: a .r3d through stdio, a replay clip (.rpl) through clip.h */

static uint32_t src_file(void *ctx, uint64_t off, void *buf, uint32_t n)
{
    return fseeko((FILE *)ctx, (off_t)off, SEEK_SET) ? 0u : (uint32_t)fread(buf, 1, n, (FILE *)ctx);
}

/* The next `n` bytes; 0 when they are there. */
static int src_get(PrepJob *j, void *buf, size_t n)
{
    if (!j->clip.ring)
        return fread(buf, 1, n, j->src) != n;
    uint8_t *o = buf;
    while (n) {
        if (j->clipPos < j->clipBufAt || j->clipPos >= j->clipBufAt + j->clipBufLen) {
            j->clipBufAt = j->clipPos;
            j->clipBufLen = clip_read(&j->clip, j->clipPos, j->srcBuf, SRC_BUF);
            if (!j->clipBufLen)
                return 1;
        }
        const size_t have = (size_t)(j->clipBufAt + j->clipBufLen - j->clipPos), take = n < have ? n : have;
        memcpy(o, j->srcBuf + (j->clipPos - j->clipBufAt), take);
        o += take;
        j->clipPos += take;
        n -= take;
    }
    return 0;
}

static int src_skip(PrepJob *j, uint32_t n)
{
    if (!j->clip.ring)
        return fseeko(j->src, (off_t)n, SEEK_CUR);
    j->clipPos += n;
    return 0;
}

static int src_seek(PrepJob *j, uint64_t off)
{
    if (!j->clip.ring)
        return fseeko(j->src, (off_t)off, SEEK_SET);
    j->clipPos = off;
    return 0;
}
