/* prep.c, part: resume points.
   Not compiled alone: prep.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ resume points */

static uint32_t slot_crc(const State *s, const uint32_t *lens, const uint8_t *data)
{
    uint32_t c = crc32_update(0, (const uint8_t *)s + 16, sizeof(*s) - 16);
    c = crc32_update(c, lens, 8);
    return crc32_update(c, data, (size_t)lens[0] + lens[1]);
}

/* [P] with the queue empty: both halves stand still. */
static int checkpoint(PrepJob *j, uint64_t recStart)
{
    const uint64_t t0 = now_us(j);
    State *s = &j->s;
    if (request_flush(j) || fflush(j->tbl))
        return fail(j, "write failed (SD card full?)");
    uint16_t *scratch = malloc(TOP_N * 2);
    uint8_t *data = malloc(codec_xr32_max_size(TOP_N) + codec_xr32_max_size(BOT_N));
    if (!scratch || !data) {
        free(scratch);
        free(data);
        return fail(j, "out of memory (resume point)");
    }
    if (j->in) {   /* the samples read but not reached yet (a resume reads on after them) */
        s->inNow = j->in->now;
        s->inQueued = 0;
        for (uint32_t t = j->in->tail; t != j->in->head && s->inQueued < IN_SAVED; t++)
            s->inQ[s->inQueued++] = j->in->q[t % INPUT_QUEUE];
    }
    px_fresh(j, 0);
    px_fresh(j, 1);
    uint32_t lens[2];
    lens[0] = (uint32_t)codec_xr32_encode_strided(scratch, (const uint8_t *)j->px[0], 400, 240, 480, 1, 1, data);
    lens[1] = (uint32_t)codec_xr32_encode_strided(scratch, (const uint8_t *)j->px[1], 320, 240, 480, 1, 1, data + lens[0]);
    s->srcOffset = recStart;
    s->seq++;
    s->magic = SLOT_MAGIC;
    s->version = SLOT_VERSION;
    s->crc = slot_crc(s, lens, data);
    int bad = fseek(j->prep, (long)((s->seq & 1) * SLOT_BYTES), SEEK_SET) || put(j, j->prep, s, sizeof(*s)) ||
              put(j, j->prep, lens, 8) || put_direct(j, j->prep, data, (size_t)lens[0] + lens[1]) || fflush(j->prep);
    free(scratch);
    free(data);
    if (bad)
        return fail(j, "write failed (SD card full?)");
    j->st.checkpointMs += ms_since(j, t0);
    j->st.checkpoints++;
    return 0;
}

/* The newest valid slot of base.prep into s / px (px may be NULL: state only). */
static int load_slot(FILE *f, State *s, uint16_t *top, uint16_t *bot)
{
    int best = -1;
    uint32_t bestSeq = 0;
    State *t = malloc(sizeof(State));   /* too large for a thread's stack */
    const size_t cap = codec_xr32_max_size(TOP_N) + codec_xr32_max_size(BOT_N);
    uint8_t *data = malloc(cap);
    if (!data || !t) {
        free(data);
        free(t);
        return -1;
    }
    for (int i = 0; i < 2; i++) {
        uint32_t lens[2];
        if (fseek(f, (long)(i * SLOT_BYTES), SEEK_SET) || fread(t, 1, sizeof(*t), f) != sizeof(*t) ||
            t->magic != SLOT_MAGIC || t->version != SLOT_VERSION || fread(lens, 1, 8, f) != 8 ||
            (size_t)lens[0] + lens[1] > cap || fread(data, 1, (size_t)lens[0] + lens[1], f) != (size_t)lens[0] + lens[1] ||
            slot_crc(t, lens, data) != t->crc)
            continue;
        if (best >= 0 && t->seq <= bestSeq)
            continue;
        if ((top && codec_xr32_decode(data, lens[0], top, TOP_N, 1)) ||
            (bot && codec_xr32_decode(data + lens[0], lens[1], bot, BOT_N, 1)))
            continue;
        best = i;
        bestSeq = t->seq;
        *s = *t;
    }
    free(data);
    free(t);
    return best;
}

int prep_saved_permille(const char *base)
{
    char path[300];
    prep_path(path, sizeof(path), base, "prep");
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    State *s = malloc(sizeof(State));
    int r = -1;
    if (s && load_slot(f, s, NULL, NULL) >= 0 && s->srcSize)
        r = (int)(s->srcOffset * 1000 / s->srcSize);
    free(s);
    fclose(f);
    return r;
}
