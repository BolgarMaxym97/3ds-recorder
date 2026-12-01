/* prep.c, part: [C] output: the MP4 file through the output buffers.
   Not compiled alone: prep.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ [C] output */

static int tbl_add(PrepJob *j, uint32_t offset, uint32_t size, uint32_t info)
{
    const uint32_t e[3] = {offset, size, info};
    if (put(j, j->tbl, e, sizeof(e)))
        return PREP_ERROR;
    j->s.tblCount++;
    return 0;
}

/* The MP4's writes start on a sector of the card: a resume point wrote out the buffer being filled
   at whatever length it had, and every write after it began off a 4-byte boundary. On an Old 3DS
   such writes took ~3.5 s for 256 KB against ~55 ms before the first resume point (2026-11-30, three
   conversions: the writer busy 95% of the time from there on). So the last (end % OUT_ALIGN) bytes
   in the file are read back into the buffer being filled and written again with what follows. */
#define OUT_ALIGN 512u

static int out_realign(PrepJob *j, uint64_t end)
{
    const int c = j->ocur;
    const uint32_t r = (uint32_t)(end % OUT_ALIGN);
    j->olen[c] = 0;
    if (fflush(j->part) || fseeko(j->part, (off_t)(end - r), SEEK_SET))
        return -1;
    if (r && (fread(j->obuf[c], 1, r, j->part) != r || fseeko(j->part, (off_t)(end - r), SEEK_SET)))
        return -1;
    j->olen[c] = r;
    return 0;
}

/* [W] Writes the full output buffers to the file, in order. */
static int flush_full(PrepJob *j)
{
    while (LOAD(j->ofull[j->onext])) {
        const uint64_t t0 = now_us(j);
        const int i = j->onext;
        if (put_direct(j, j->part, j->obuf[i], j->olen[i]))
            return PREP_ERROR;
        j->olen[i] = 0;
        STORE(j->ofull[i], 0);
        j->onext = (j->onext + 1) % OUT_BUFS;
        const double ms = ms_since(j, t0);
        j->st.diskMs += ms;
        j->st.diskWrites++;
        if (ms > j->st.diskMaxMs)
            j->st.diskMaxMs = ms;
    }
    return 0;
}

/* [W] with nothing being appended: everything so far into the file. */
static int flush_all(PrepJob *j)
{
    if (flush_full(j))
        return PREP_ERROR;
    const int i = j->ocur;   /* == onext now */
    if (j->olen[i] && put_direct(j, j->part, j->obuf[i], j->olen[i]))
        return PREP_ERROR;
    j->olen[i] = 0;
    /* everything appended is in the file (the consumer waits): s.partSize ends it */
    return out_realign(j, j->s.partSize) ? fail(j, "write failed (SD card full?)") : 0;
}

/* [C] appends to the MP4 (through the output buffers). */
static int sample_write(PrepJob *j, const void *data, size_t n, uint32_t *offset)
{
    *offset = j->s.partSize;
    j->s.partSize += (uint32_t)n;
    const uint8_t *p = data;
    while (n) {
        while (LOAD(j->ofull[j->ocur])) { /* all full: the card is behind */
            if (stopped(j) || LOAD(j->writerExited))
                return fail(j, "stopped");
            j->opt.sleepUs(1000);
        }
        const int c = j->ocur;
        const size_t k = n < OUT_BUF - j->olen[c] ? n : OUT_BUF - j->olen[c];
        memcpy(j->obuf[c] + j->olen[c], p, k);
        j->olen[c] += (uint32_t)k;
        p += k;
        n -= k;
        if (j->olen[c] == OUT_BUF) {
            STORE(j->ofull[c], 1);
            j->ocur = (j->ocur + 1) % OUT_BUFS;
        }
    }
    return 0;
}
