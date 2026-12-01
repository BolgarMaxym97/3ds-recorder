/* prep.c, part: [C] video: H.264.
   Not compiled alone: prep.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ [C] video */

static int video_open(PrepJob *j)
{
    H264E_create_param_t cp;
    memset(&cp, 0, sizeof(cp));
    cp.width = 400;
    cp.height = j->H;
    cp.gop = PREP_GOP;
    cp.const_input_flag = 1;   /* the picture buffer goes back to the producer as it was */
    /* one slice: the other core makes the pictures; more where the caller runs them (opt.runJobs) */
    cp.max_threads = j->opt.runJobs && j->opt.threads > 1 ? (j->opt.threads < 4 ? j->opt.threads : 4) : 1;
    if (cp.max_threads > 1) {
        cp.run_func_in_thread = j->opt.runJobs;
        cp.token = j->opt.runToken;
    }
    int sp = 0, ss = 0;
    if (H264E_sizeof(&cp, &sp, &ss))
        return fail(j, "H.264 encoder: bad size");
    j->enc = malloc((size_t)sp);
    j->scratch = malloc((size_t)ss);
    if (!j->enc || !j->scratch)
        return fail(j, "out of memory (H.264 encoder)");
    if (H264E_init(j->enc, &cp))
        return fail(j, "H.264 encoder init failed");
    memset(&j->run, 0, sizeof(j->run));
    j->run.encode_speed = 10;  /* 9 without the deblocking filter: 17% faster, SSIM -0.003 (Mac, 2026-11-06) */
    j->run.qp_min = PREP_QP_MIN;
    j->run.qp_max = PREP_QP_MAX;
    j->run.desired_frame_bytes = (j->opt.videoKbps ? j->opt.videoKbps : PREP_VIDEO_KBPS) * 1000 / 8 / j->fps;
    return 0;
}

/* The NALs of one encoded frame (Annex B) -> an MP4 sample (4-byte lengths); keeps SPS / PPS. */
static int video_sample(PrepJob *j, const uint8_t *in, size_t n, size_t *outLen, int *key)
{
    State *s = &j->s;
    if (j->nalCap < n + 64) {
        free(j->nal);
        j->nalCap = n + 65536;
        j->nal = malloc(j->nalCap);
        if (!j->nal)
            return fail(j, "out of memory (sample)");
    }
    size_t o = 0, i = 0;
    *key = 0;
    while (i + 3 <= n) {
        if (!(in[i] == 0 && in[i + 1] == 0 && in[i + 2] == 1)) {   /* find a start code */
            i++;
            continue;
        }
        const size_t start = i + 3;
        size_t end = start;
        while (end + 3 <= n && !(in[end] == 0 && in[end + 1] == 0 && (in[end + 2] == 1 || (in[end + 2] == 0 && end + 3 < n && in[end + 3] == 1))))
            end++;
        if (end + 3 > n)
            end = n;
        const size_t len = end - start;
        i = end;
        if (!len)
            continue;
        const int type = in[start] & 0x1F;
        if (type == 7 || type == 8) {
            /* the first ones go into the MP4's header (avcC); a repeat is left out, and a different one
               stays in the sample (in-band) so the frames after it decode as encoded */
            uint8_t *dst = type == 7 ? s->sps : s->pps;
            uint32_t *dl = type == 7 ? &s->spsLen : &s->ppsLen;
            if (!*dl && len <= sizeof(s->sps)) {
                memcpy(dst, in + start, len);
                *dl = (uint32_t)len;
                continue;
            }
            if (*dl == len && !memcmp(dst, in + start, len))
                continue;
            j->st.paramChanges++;
        }
        if (type == 5)
            *key = 1;
        j->nal[o] = (uint8_t)(len >> 24), j->nal[o + 1] = (uint8_t)(len >> 16);
        j->nal[o + 2] = (uint8_t)(len >> 8), j->nal[o + 3] = (uint8_t)len;
        memcpy(j->nal + o + 4, in + start, len);
        o += 4 + len;
    }
    *outLen = o;
    return 0;
}

static int flush_pending(PrepJob *j, uint64_t tick)
{
    State *s = &j->s;
    if (!s->havePending)
        return 0;
    uint64_t dur = tick > s->pendTick ? tick - s->pendTick : 1;
    if (dur > TBL_DUR)
        dur = TBL_DUR;
    s->havePending = 0;
    return tbl_add(j, s->pendOffset, s->pendSize, (s->pendKey ? TBL_KEY : 0) | (uint32_t)dur);
}

static int consume_picture(PrepJob *j, const Item *it)
{
    State *s = &j->s;
    uint8_t *yuv = j->pic[it->slot];
    H264E_io_yuv_t io = {{yuv, yuv + 400 * j->H, yuv + 400 * j->H + 400 * j->H / 4}, {400, 200, 200}};
    unsigned char *coded = NULL;
    int size = 0;
    const uint64_t t0 = now_us(j);
    H264E_run_param_t run = j->run;
    if (it->type == IT_STILL) {   /* a picture that stays: once, sharp */
        /* a key frame with more bytes, the QP range as always: minih264 derives the PPS's
           pic_init_qp from that range at a key frame, and the MP4 has one PPS for all frames (with
           qp_max = qp_min, Yu's way, the frames before such a key frame decoded washed out) */
        run.frame_type = H264E_FRAME_TYPE_KEY;
        run.desired_frame_bytes = j->run.desired_frame_bytes * STILL_BYTES;
    }
    const int bad = H264E_encode(j->enc, j->scratch, &run, &io, &coded, &size);
    STORE(j->picBusy[it->slot], 0);
    j->st.videoMs += ms_since(j, t0);
    if (bad || size <= 0)
        return fail(j, "H.264 encoding failed");
    size_t len;
    int key;
    const uint64_t t1 = now_us(j);
    if (video_sample(j, coded, (size_t)size, &len, &key) || flush_pending(j, it->tick))
        return PREP_ERROR;
    uint32_t off;
    if (sample_write(j, j->nal, len, &off))
        return PREP_ERROR;
    j->st.writeMs += ms_since(j, t1);
    s->pendOffset = off;
    s->pendSize = (uint32_t)len;
    s->pendKey = (uint32_t)key;
    s->pendTick = it->tick;
    s->havePending = 1;
    j->st.frames++;
    return 0;
}

static int consume_audio(PrepJob *j, Item *it)
{
    const uint64_t t0 = now_us(j);
    uint32_t off;
    const int r = sample_write(j, it->data, it->len, &off) || tbl_add(j, off, it->len, TBL_AUDIO);
    free(it->data);
    it->data = NULL;
    j->st.writeMs += ms_since(j, t0);
    return r ? PREP_ERROR : 0;
}
