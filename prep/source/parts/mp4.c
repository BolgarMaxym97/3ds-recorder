/* prep.c, part: the MP4 index (moov) and the end.
   Not compiled alone: prep.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ MP4 index (moov) */

typedef struct {
    uint8_t *p;
    size_t n, cap;
    int bad;
} Buf;

static void b_need(Buf *b, size_t k)
{
    if (b->bad || b->n + k <= b->cap)
        return;
    size_t cap = b->cap ? b->cap * 2 : 65536;
    while (cap < b->n + k)
        cap *= 2;
    uint8_t *p = realloc(b->p, cap);
    if (!p) {
        b->bad = 1;
        return;
    }
    b->p = p;
    b->cap = cap;
}

static void b_u8(Buf *b, uint32_t v)
{
    b_need(b, 1);
    if (!b->bad)
        b->p[b->n++] = (uint8_t)v;
}
static void b_u16(Buf *b, uint32_t v) { b_u8(b, v >> 8); b_u8(b, v); }
static void b_u32(Buf *b, uint32_t v) { b_u16(b, v >> 16); b_u16(b, v); }
static void b_bytes(Buf *b, const void *d, size_t k)
{
    b_need(b, k);
    if (!b->bad) {
        memcpy(b->p + b->n, d, k);
        b->n += k;
    }
}
static void b_zero(Buf *b, size_t k) { while (k--) b_u8(b, 0); }
static size_t box(Buf *b, const char *type)
{
    const size_t at = b->n;
    b_u32(b, 0);
    b_bytes(b, type, 4);
    return at;
}
static size_t fullbox(Buf *b, const char *type, uint32_t verFlags)
{
    const size_t at = box(b, type);
    b_u32(b, verFlags);
    return at;
}
static void box_end(Buf *b, size_t at)
{
    if (b->bad)
        return;
    const uint32_t size = (uint32_t)(b->n - at);
    b->p[at] = (uint8_t)(size >> 24), b->p[at + 1] = (uint8_t)(size >> 16);
    b->p[at + 2] = (uint8_t)(size >> 8), b->p[at + 3] = (uint8_t)size;
}
static void b_matrix(Buf *b)
{
    static const uint32_t m[9] = {0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000};
    for (int i = 0; i < 9; i++)
        b_u32(b, m[i]);
}

static void w_tkhd(Buf *b, uint32_t id, uint32_t durMs, int audio, uint32_t w, uint32_t h)
{
    const size_t at = fullbox(b, "tkhd", 3);
    b_u32(b, 0), b_u32(b, 0), b_u32(b, id), b_u32(b, 0), b_u32(b, durMs);
    b_zero(b, 8);
    b_u16(b, 0), b_u16(b, audio ? 1 : 0), b_u16(b, audio ? 0x100 : 0), b_u16(b, 0);
    b_matrix(b);
    b_u32(b, w << 16), b_u32(b, h << 16);
    box_end(b, at);
}

static void w_mdhd_hdlr(Buf *b, uint32_t timescale, uint32_t dur, int audio)
{
    size_t at = fullbox(b, "mdhd", 0);
    b_u32(b, 0), b_u32(b, 0), b_u32(b, timescale), b_u32(b, dur), b_u16(b, 0x55C4), b_u16(b, 0);
    box_end(b, at);
    at = fullbox(b, "hdlr", 0);
    b_u32(b, 0);
    b_bytes(b, audio ? "soun" : "vide", 4);
    b_zero(b, 12);
    const char *name = audio ? "SoundHandler" : "VideoHandler";
    b_bytes(b, name, strlen(name) + 1);
    box_end(b, at);
}

static void w_dinf(Buf *b)
{
    const size_t at = box(b, "dinf"), dref = fullbox(b, "dref", 0);
    b_u32(b, 1);
    const size_t url = fullbox(b, "url ", 1);
    box_end(b, url);
    box_end(b, dref);
    box_end(b, at);
}

/* entries of one track: e[i] = {offset, size, info} */
static void w_tables(Buf *b, const uint32_t (*e)[3], uint32_t n, int audio)
{
    size_t at = fullbox(b, "stts", 0);
    if (audio) {
        b_u32(b, 1), b_u32(b, n), b_u32(b, AAC_FRAME);
    } else {
        const size_t cnt = b->n;
        b_u32(b, 0);
        uint32_t runs = 0;
        for (uint32_t i = 0; i < n;) {
            uint32_t k = i + 1;
            while (k < n && (e[k][2] & TBL_DUR) == (e[i][2] & TBL_DUR))
                k++;
            b_u32(b, k - i), b_u32(b, e[i][2] & TBL_DUR);
            runs++;
            i = k;
        }
        if (!b->bad)
            b->p[cnt] = (uint8_t)(runs >> 24), b->p[cnt + 1] = (uint8_t)(runs >> 16),
            b->p[cnt + 2] = (uint8_t)(runs >> 8), b->p[cnt + 3] = (uint8_t)runs;
    }
    box_end(b, at);
    if (!audio) {
        at = fullbox(b, "stss", 0);
        uint32_t keys = 0;
        for (uint32_t i = 0; i < n; i++)
            keys += (e[i][2] & TBL_KEY) != 0;
        b_u32(b, keys);
        for (uint32_t i = 0; i < n; i++)
            if (e[i][2] & TBL_KEY)
                b_u32(b, i + 1);
        box_end(b, at);
    }
    at = fullbox(b, "stsc", 0);
    b_u32(b, 1), b_u32(b, 1), b_u32(b, 1), b_u32(b, 1);
    box_end(b, at);
    at = fullbox(b, "stsz", 0);
    b_u32(b, 0), b_u32(b, n);
    for (uint32_t i = 0; i < n; i++)
        b_u32(b, e[i][1]);
    box_end(b, at);
    at = fullbox(b, "stco", 0);
    b_u32(b, n);
    for (uint32_t i = 0; i < n; i++)
        b_u32(b, e[i][0]);
    box_end(b, at);
}

static int write_moov(PrepJob *j)
{
    State *s = &j->s;
    if (fflush(j->tbl) || fseek(j->tbl, 0, SEEK_SET))
        return fail(j, "cannot read the sample table");
    uint32_t (*all)[3] = malloc((size_t)s->tblCount * 12 + 12);
    if (!all || fread(all, 12, s->tblCount, j->tbl) != s->tblCount) {
        free(all);
        return fail(j, "cannot read the sample table");
    }
    /* split into the two tracks, in file order */
    uint32_t nv = 0, na = 0;
    for (uint32_t i = 0; i < s->tblCount; i++)
        if (all[i][2] & TBL_AUDIO)
            na++;
        else
            nv++;
    uint32_t (*v)[3] = malloc((size_t)nv * 12 + 12), (*a)[3] = malloc((size_t)na * 12 + 12);
    if (!v || !a) {
        free(all), free(v), free(a);
        return fail(j, "out of memory (index)");
    }
    uint32_t iv = 0, ia = 0, vTicks = 0;
    for (uint32_t i = 0; i < s->tblCount; i++) {
        if (all[i][2] & TBL_AUDIO) {
            memcpy(a[ia++], all[i], 12);
        } else {
            memcpy(v[iv++], all[i], 12);
            vTicks += all[i][2] & TBL_DUR;
        }
    }
    free(all);
    const uint32_t durMs = (uint32_t)((uint64_t)vTicks * 1000 / GRID_HZ);
    const uint32_t aDur = (uint32_t)((uint64_t)j->endUs * OUT_RATE / 1000000);
    Buf b = {0};
    const size_t moov = box(&b, "moov");
    size_t at = fullbox(&b, "mvhd", 0);
    b_u32(&b, 0), b_u32(&b, 0), b_u32(&b, 1000), b_u32(&b, durMs), b_u32(&b, 0x10000), b_u16(&b, 0x100);
    b_zero(&b, 10);
    b_matrix(&b);
    b_zero(&b, 24);
    b_u32(&b, na ? 3 : 2);
    box_end(&b, at);

    /* video */
    const size_t trak = box(&b, "trak");
    w_tkhd(&b, 1, durMs, 0, 400, (uint32_t)j->H);
    size_t mdia = box(&b, "mdia");
    w_mdhd_hdlr(&b, GRID_HZ, vTicks, 0);
    size_t minf = box(&b, "minf");
    at = fullbox(&b, "vmhd", 1);
    b_zero(&b, 8);
    box_end(&b, at);
    w_dinf(&b);
    size_t stbl = box(&b, "stbl");
    size_t stsd = fullbox(&b, "stsd", 0);
    b_u32(&b, 1);
    const size_t avc1 = box(&b, "avc1");
    b_zero(&b, 6), b_u16(&b, 1), b_zero(&b, 16), b_u16(&b, 400), b_u16(&b, (uint32_t)j->H);
    b_u32(&b, 0x480000), b_u32(&b, 0x480000), b_u32(&b, 0), b_u16(&b, 1);
    b_zero(&b, 32), b_u16(&b, 0x18), b_u16(&b, 0xFFFF);
    const size_t avcC = box(&b, "avcC");
    b_u8(&b, 1), b_u8(&b, s->sps[1]), b_u8(&b, s->sps[2]), b_u8(&b, s->sps[3]), b_u8(&b, 0xFF), b_u8(&b, 0xE1);
    b_u16(&b, s->spsLen), b_bytes(&b, s->sps, s->spsLen), b_u8(&b, 1), b_u16(&b, s->ppsLen), b_bytes(&b, s->pps, s->ppsLen);
    box_end(&b, avcC);
    box_end(&b, avc1);
    box_end(&b, stsd);
    w_tables(&b, (const uint32_t (*)[3])v, nv, 0);
    box_end(&b, stbl);
    box_end(&b, minf);
    box_end(&b, mdia);
    box_end(&b, trak);

    if (na) {
        const size_t trakA = box(&b, "trak");
        w_tkhd(&b, 2, (uint32_t)((uint64_t)aDur * 1000 / OUT_RATE), 1, 0, 0);
        const size_t edts = box(&b, "edts");
        at = fullbox(&b, "elst", 0);   /* skip the encoder's priming */
        b_u32(&b, 1), b_u32(&b, (uint32_t)((uint64_t)aDur * 1000 / OUT_RATE)), b_u32(&b, AAC_DELAY), b_u32(&b, 0x10000);
        box_end(&b, at);
        box_end(&b, edts);
        mdia = box(&b, "mdia");
        w_mdhd_hdlr(&b, OUT_RATE, na * AAC_FRAME, 1);
        minf = box(&b, "minf");
        at = fullbox(&b, "smhd", 0);
        b_u32(&b, 0);
        box_end(&b, at);
        w_dinf(&b);
        stbl = box(&b, "stbl");
        stsd = fullbox(&b, "stsd", 0);
        b_u32(&b, 1);
        const size_t mp4a = box(&b, "mp4a");
        b_zero(&b, 6), b_u16(&b, 1), b_zero(&b, 8), b_u16(&b, 2), b_u16(&b, 16), b_u32(&b, 0), b_u32(&b, OUT_RATE << 16);
        const size_t esds = fullbox(&b, "esds", 0);
        /* the real bit rates: the AAC frames carry no fill (aac_open), their sizes vary (silence is tiny) */
        uint64_t audioBytes = 0;
        uint32_t window = 0, peak = 0;
        const uint32_t perSecond = (OUT_RATE + AAC_FRAME - 1) / AAC_FRAME;
        for (uint32_t i = 0; i < na; i++) {
            audioBytes += a[i][1];
            window += a[i][1];
            if (i >= perSecond)
                window -= a[i - perSecond][1];
            if (window > peak)
                peak = window;
        }
        const uint32_t avgBps = na ? (uint32_t)(audioBytes * 8 * OUT_RATE / ((uint64_t)na * AAC_FRAME)) : 0;
        const uint32_t maxBps = peak * 8 > avgBps ? peak * 8 : avgBps;
        b_u8(&b, 3), b_u8(&b, 25), b_u16(&b, 2), b_u8(&b, 0);              /* ES_Descriptor */
        b_u8(&b, 4), b_u8(&b, 17), b_u8(&b, 0x40), b_u8(&b, 0x15);         /* DecoderConfig: AAC, audio */
        b_u8(&b, 0), b_u16(&b, AAC_OUT_MAX), b_u32(&b, maxBps), b_u32(&b, avgBps);
        b_u8(&b, 5), b_u8(&b, 2), b_u8(&b, 0x12), b_u8(&b, 0x90);          /* AAC-LC, 32 kHz, stereo */
        b_u8(&b, 6), b_u8(&b, 1), b_u8(&b, 2);                             /* SLConfig */
        box_end(&b, esds);
        box_end(&b, mp4a);
        box_end(&b, stsd);
        w_tables(&b, (const uint32_t (*)[3])a, na, 1);
        box_end(&b, stbl);
        box_end(&b, minf);
        box_end(&b, mdia);
        box_end(&b, trakA);
    }
    box_end(&b, moov);
    free(v);
    free(a);
    if (b.bad) {
        free(b.p);
        return fail(j, "out of memory (index)");
    }
    const uint32_t mdat = s->partSize - FTYP_SIZE;
    const uint8_t sz[4] = {(uint8_t)(mdat >> 24), (uint8_t)(mdat >> 16), (uint8_t)(mdat >> 8), (uint8_t)mdat};
    int r = 0;
    j->finalSize = s->partSize + (uint32_t)b.n;
    if (fseek(j->part, (long)s->partSize, SEEK_SET) || put_direct(j, j->part, b.p, b.n) ||
        fseek(j->part, FTYP_SIZE, SEEK_SET) || put(j, j->part, sz, 4) || fflush(j->part))
        r = fail(j, "write failed (SD card full?)");
    free(b.p);
    return r;
}

/* [C] IT_END: the last frame's length, the index, the rename. */
static int consume_end(PrepJob *j, uint64_t endTick)
{
    State *s = &j->s;
    if (endTick <= s->pendTick)
        endTick = s->pendTick + 1;
    if (flush_pending(j, endTick))
        return PREP_ERROR;
    if (request_flush(j))   /* every byte out; then the file is the consumer's */
        return PREP_ERROR;
    STORE(j->consumerDone, 1);
    while (!LOAD(j->writerExited))
        j->opt.sleepUs(1000);
    if (!s->spsLen || !s->ppsLen)
        return fail(j, "no video in the recording");
    if (write_moov(j))
        return PREP_ERROR;
    if (fflush(j->part) || ftruncate(fileno(j->part), j->finalSize)) /* the space reserved but not used */
        return fail(j, "cannot finish the file");
    fclose(j->part);
    fclose(j->tbl);
    fclose(j->prep);
    j->part = j->tbl = j->prep = NULL;
    char part[300], mp4[300], tbl[300], prep[300];
    prep_path(part, sizeof(part), j->base, "mp4.part");
    prep_path(mp4, sizeof(mp4), j->base, "mp4");
    prep_path(tbl, sizeof(tbl), j->base, "ptbl");
    prep_path(prep, sizeof(prep), j->base, "prep");
    remove(mp4);
    if (rename(part, mp4))
        return fail(j, "cannot rename the result");
    remove(tbl);
    remove(prep);
    j->finished = 1;
    return PREP_DONE;
}

int prep_consume(PrepJob *j)
{
    if (j->finished)
        return PREP_DONE;
    if (j->err[0])
        return PREP_ERROR;
    for (int n = 0; n < 4; n++) {
        const uint32_t t = j->tail;
        if (t == LOAD(j->head)) {   /* empty: the producer is behind */
            if (!j->waitSince)
                j->waitSince = now_us(j) + 1;
            return n ? PREP_MORE : PREP_WAIT;
        }
        if (j->waitSince) {
            j->st.consumeWaitMs += ms_since(j, j->waitSince - 1);
            j->waitSince = 0;
        }
        Item it = j->ring[t % RING];
        STORE(j->tail, t + 1);
        int r = 0;
        if (it.type == IT_PIC || it.type == IT_STILL)
            r = consume_picture(j, &it);
        else if (it.type == IT_AAC)
            r = consume_audio(j, &it);
        else
            r = consume_end(j, it.tick);
        __atomic_add_fetch(&j->consumed, 1, __ATOMIC_RELEASE);
        if (r)
            return r;   /* PREP_ERROR or PREP_DONE */
    }
    return PREP_MORE;
}
