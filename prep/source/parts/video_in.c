/* prep.c, part: [P] video: reading the recording.
   Not compiled alone: prep.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ [P] video */

static int same_input(const InputState *a, const InputState *b)
{
    return a->keys == b->keys && a->cx == b->cx && a->cy == b->cy && a->tx == b->tx && a->ty == b->ty;
}

/* The picture waiting in pic[lastPic] goes to the encoder, as a held one if it stayed until `until`. */
static int submit_picture(PrepJob *j, uint64_t until)
{
    if (!j->pendingPic)
        return 0;
    const int held = until >= j->pictureTick + STILL_TICKS;
    const Item it = {held ? IT_STILL : IT_PIC, (uint8_t)j->lastPic, 0, j->pictureTick, NULL};
    if (push(j, &it))
        return PREP_ERROR;
    j->pendingPic = 0;
    j->s.videoFrames++;
    return 0;
}

/* The picture as it is now becomes the video frame of grid tick `tick`: it waits in its buffer until
   the next one differs (then it goes as it is) or it has stayed STILL_TICKS (then at the best quality). */
static int produce_picture(PrepJob *j, uint64_t tick, uint64_t recStart)
{
    State *s = &j->s;
    const uint64_t t0 = now_us(j);
    for (int sc = 0; sc < 2; sc++)
        if (s->dirty & (1u << sc) && SCREEN_SHOWN(j, sc)) {
            if (j->pxStale[sc])
                yuv_c420(j, sc);
            else
                yuv_screen(j, sc);
        }
    const size_t bytes = 400 * (size_t)j->H * 3 / 2;
    const InputState *in = j->in ? input_track_at(j->in, (uint32_t)(tick * (1000000ull / GRID_HZ))) : NULL;
    const int repeated = j->lastPic >= 0 && memcmp(j->lastYuv, j->yuv, bytes) == 0 && (!in || same_input(in, &s->inDrawn));
    j->st.yuvMs += ms_since(j, t0);
    if (!repeated && submit_picture(j, tick))
        return PREP_ERROR;
    if (repeated)
        s->dirty = 0;
    /* a resume point: every PREP_CKPT pictures, and as often while a picture stays (not with one waiting) */
    const int savePoint = repeated ? tick >= j->checkpointTick + (uint64_t)PREP_CKPT * GRID_HZ / j->fps
                                   : s->videoFrames && s->videoFrames % PREP_CKPT == 0;
    if (savePoint && !j->skipCk && !j->pendingPic) {
        if (wait_drained(j) || checkpoint(j, recStart))
            return PREP_ERROR;
        j->checkpointTick = tick;
    }
    j->skipCk = 0;
    if (repeated)
        return 0;
    s->dirty = 0;
    const int slot = free_slot(j);
    if (slot < 0)
        return PREP_ERROR;
    memcpy(j->pic[slot], j->yuv, bytes);
    memcpy(j->lastYuv, j->yuv, bytes);
    if (in) {
        uint8_t *Y = j->pic[slot], *U = Y + 400 * j->H, *V = U + 400 * j->H / 4;
        input_draw_yuv420(Y, U, V, 400, j->H, &j->inLayout, in, &j->inCache);
        s->inDrawn = *in;
    }
    STORE(j->picBusy[slot], 1);
    j->lastPic = slot;
    j->pictureTick = tick;
    j->pendingPic = 1;
    return 0;
}

/* Grid ticks before `timeUs` show the picture as it is: a frame where it changed (the buttons too). */
static int video_until(PrepJob *j, uint32_t timeUs, uint64_t recStart)
{
    State *s = &j->s;
    while (s->emitted * (1000000ull / GRID_HZ) < timeUs) {
        if (j->in && !(s->dirty & 4u) &&
            !same_input(input_track_at(j->in, (uint32_t)(s->emitted * (1000000ull / GRID_HZ))), &s->inDrawn)) {
            if (!s->dirty)
                s->dirtySince = s->emitted;   /* the buttons go with the next frame of the game */
            s->dirty |= DIRTY_INPUT;   /* the buttons changed */
        }
        if (s->dirty && s->emitted >= s->dirtySince + wait_ms(j, s->dirty) && produce_picture(j, s->dirtySince, recStart))
            return PREP_ERROR;
        if (!s->dirty && j->pendingPic && s->emitted >= j->pictureTick + STILL_TICKS && submit_picture(j, s->emitted))
            return PREP_ERROR;
        s->emitted++;
    }
    return 0;
}

/* [P] the end of the recording: the last pictures, the sound's tail, then IT_END. */
static int produce_end(PrepJob *j)
{
    State *s = &j->s;
    if (!j->haveEnd)
        j->endUs = s->lastUs;
    const uint64_t endTick = ((uint64_t)j->endUs * GRID_HZ + 999999) / 1000000;
    if (video_until(j, j->endUs, s->srcOffset) || (s->dirty && produce_picture(j, s->dirtySince, s->srcOffset)) ||
        submit_picture(j, endTick))
        return PREP_ERROR;
    if (j->audio) {
        if (audio_push(j, NULL, (uint32_t)audio_pad_to(&s->ap, j->endUs)))
            return PREP_ERROR;
        /* the last partial frame, then one of silence for the encoder's delay */
        const uint32_t pad = (AAC_FRAME - s->aacFill) % AAC_FRAME + AAC_FRAME;
        for (uint32_t i = 0; i < pad; i++)
            if (aac_emit(j, 0.f, 0.f))
                return PREP_ERROR;
    }
    const Item it = {IT_END, 0, 0, endTick, NULL};
    if (push(j, &it))
        return PREP_ERROR;
    j->producerDone = 1;
    return PREP_DONE;
}

static int produce(PrepJob *j);

int prep_produce(PrepJob *j)
{
    const uint64_t t0 = now_us(j);
    const int r = produce(j);
    j->st.producerMs += ms_since(j, t0);
    STORE(j->producerExited, 1);
    return r;
}

/* Asks the writer to put everything appended so far into the file, and waits for it. */
static int request_flush(PrepJob *j)
{
    STORE(j->flushReq, 1);
    while (LOAD(j->flushReq)) {
        if (j->abort || LOAD(j->writerExited))
            return fail(j, "stopped");
        j->opt.sleepUs(1000);
    }
    return j->err[0] ? PREP_ERROR : 0;
}

int prep_write(PrepJob *j)
{
    int r = 0;
    while (!r) {
        r = flush_full(j);
        if (!r && LOAD(j->flushReq)) {
            r = flush_all(j);
            STORE(j->flushReq, 0);
        }
        if (j->abort || j->err[0] || LOAD(j->consumerDone))
            break;
        j->opt.sleepUs(2000);
    }
    STORE(j->writerExited, 1);
    return r ? PREP_ERROR : 0;
}

static int produce(PrepJob *j)
{
    State *s = &j->s;
    while (!stopped(j)) {
        const uint64_t recStart = s->srcOffset;
        uint64_t t0 = now_us(j);
        R3dRecHeader rh;
        if (src_get(j, &rh, sizeof(rh)))
            return produce_end(j);
        clip_rec(&j->clip, recStart, &rh);
        if (rh.magic == R3D_MAGIC_PAD || rh.magic == R3D_MAGIC_DSPMEM) {
            if (src_skip(j, rh.len))
                return produce_end(j);
            s->srcOffset += sizeof(rh) + rh.len;
            j->st.readMs += ms_since(j, t0);
            continue;
        }
        if (rh.magic == R3D_MAGIC_END) {
            j->endUs = rh.timeUs;
            j->haveEnd = 1;
            return produce_end(j);
        }
        if (r3d_time_damaged(rh.timeUs, s->lastUs, j->clip.endUs)) {
            j->st.damagedTimes++;
            if (!clip_is_video(rh.magic) && (r3d_skippable(rh.magic, rh.len) || (rh.magic == R3D_MAGIC_AUDIO && rh.len <= 4096))) {
                if (src_skip(j, rh.len))   /* sound, voice, buttons at a time that cannot be: left out */
                    return produce_end(j);
                s->srcOffset += sizeof(rh) + rh.len;
                continue;
            }
            rh.timeUs = s->lastUs;   /* a frame stays: the next ones change its picture */
        }
        if (rh.magic == R3D_MAGIC_AUDIO) {
            const uint32_t bytes = (uint32_t)rh.cols * 4u;
            if (rh.len < bytes || rh.len > 4096 || src_get(j, j->payload, rh.len))
                return produce_end(j);
            s->srcOffset += sizeof(rh) + rh.len;
            j->st.readMs += ms_since(j, t0);
            if (rh.len >= bytes + sizeof(R3dAudioTrailer)) {
                const R3dAudioTrailer *tr = (const R3dAudioTrailer *)(j->payload + bytes);
                if (tr->flags & R3D_AUDIO_RAW)
                    continue;
            }
            s->lastUs = rh.timeUs > s->lastUs ? rh.timeUs : s->lastUs;
            if (rh.cols != 160 || !j->audio)
                continue;
            int16_t frame[320];
            memcpy(frame, j->payload, sizeof(frame));
            if (audio_frame(j, rh.timeUs, frame))
                return PREP_ERROR;
            continue;
        }
        if (rh.magic == R3D_MAGIC_VOICE && j->voice) {
            int16_t pcm[VOICE_MAX_IN];
            if (rh.len > sizeof(pcm) || (rh.len & 15) || rh.cols * 2u > rh.len || src_get(j, pcm, rh.len))
                return produce_end(j);
            s->srcOffset += sizeof(rh) + rh.len;
            j->st.readMs += ms_since(j, t0);
            if (voice_record(j, &rh, pcm))
                return PREP_ERROR;
            continue;
        }
        const int delta = rh.magic == R3D_MAGIC_XFRAME || rh.magic == R3D_MAGIC_YFRAME || rh.magic == R3D_MAGIC_HFRAME ||
                          rh.magic == R3D_MAGIC_DFRAME || rh.magic == R3D_MAGIC_QFRAME || rh.magic == R3D_MAGIC_CFRAME;
        /* the buttons (drawn when asked), or a newer record type: stepped over */
        if (rh.magic == R3D_MAGIC_INPUT || (rh.magic != R3D_MAGIC_FRAME && !delta && r3d_skippable(rh.magic, rh.len))) {
            if (rh.len > R3D_SKIP_MAX || (rh.len & 15))
                return produce_end(j);
            if (rh.magic == R3D_MAGIC_INPUT && j->in) {
                if (rh.len > codec_xr32_max_size(TOP_N) || src_get(j, j->payload, rh.len))
                    return produce_end(j);
                input_track_add(j->in, &rh, j->payload, rh.len);
            } else if (src_skip(j, rh.len)) {
                return produce_end(j);
            }
            s->srcOffset += sizeof(rh) + rh.len;
            j->st.readMs += ms_since(j, t0);
            continue;
        }
        const uint32_t sc = rh.screen & 0x3F;
        if ((rh.magic != R3D_MAGIC_FRAME && !delta) || sc > 1 || rh.len > codec_xr32_max_size(TOP_N) + 16)
            return produce_end(j);   /* end of valid data */
        const uint32_t stored = delta ? ((rh.len + 15) & ~15u) : rh.len;
        if (j->clip.ring && s->needKey[sc] && !(rh.screen & R3D_SCREEN_KEY) && rh.magic != R3D_MAGIC_FRAME) {
            if (src_skip(j, stored))   /* a clip's screen before its first key frame (clip.h) */
                return produce_end(j);
            s->srcOffset += sizeof(rh) + stored;
            continue;
        }
        if (src_get(j, j->payload, stored))
            return produce_end(j);
        j->st.readMs += ms_since(j, t0);
        /* frames of the grid before this record show the pictures so far */
        if (video_until(j, rh.timeUs, recStart))
            return PREP_ERROR;
        s->srcOffset += sizeof(rh) + stored;
        s->lastUs = rh.timeUs > s->lastUs ? rh.timeUs : s->lastUs;
        const uint32_t cols = sc ? 320 : 400, n = sc ? BOT_N : TOP_N;
        if (rh.cols != cols || !SCREEN_SHOWN(j, sc))
            continue;
        const int key = (rh.screen & R3D_SCREEN_KEY) != 0;
        const int sc_main = ((1u << sc) & main_bits(j)) != 0;
        /* a screen that changes again before its picture went out: that picture goes first (a frame
           of the second screen waiting for the main one is not overwritten) */
        if (s->dirty & (1u << sc) && produce_picture(j, s->dirtySince, recStart))
            return PREP_ERROR;
        t0 = now_us(j);
        int bad = 0;
        if (rh.magic != R3D_MAGIC_CFRAME && !(!key && s->needKey[sc])) {
            px_fresh(j, sc);   /* a delta needs the picture it changes (a key frame of a few runs too) */
        }
        if (rh.magic == R3D_MAGIC_FRAME) {
            memcpy(j->px[sc], j->payload, n * 2);
            j->pxStale[sc] = 0;   /* a whole picture: the C420 one before is not shown any more */
        }
        else if (!key && s->needKey[sc])
            continue;
        else if (rh.magic == R3D_MAGIC_CFRAME) {
            bad = rh.len != (uint32_t)cols * 240;
            if (!bad) {
                memcpy(j->c420[sc], j->payload, rh.len);
                j->pxStale[sc] = 1;
            }
        }
        else if (rh.magic == R3D_MAGIC_DFRAME)
            bad = key || codec_d420_apply(j->payload, rh.len, j->px[sc], cols);
        else if (rh.magic == R3D_MAGIC_YFRAME)
            bad = codec_xr32_decode(j->payload, rh.len, j->px[sc], n, key);
        else if (rh.magic == R3D_MAGIC_QFRAME)
            bad = codec_q565_decode(j->payload, rh.len, j->px[sc], n);
        else if (rh.magic == R3D_MAGIC_HFRAME) {
            static HuffTables tables;   /* one conversion at a time */
            bad = huff_xr32_decode(j->payload, rh.len, j->px[sc], n, key, &tables);
        }
        else
            bad = codec_xrle_decode(j->payload, rh.len, j->px[sc], n, key);
        j->st.decodeMs += ms_since(j, t0);
        if (bad) {
            s->needKey[sc] = 1;
            continue;
        }
        s->needKey[sc] = 0;
        s->seen[sc] = 1;
        if (sc_main ? !(s->dirty & main_bits(j)) : !s->dirty)
            s->dirtySince = s->emitted;   /* a main screen's change: the picture's time */
        s->dirty |= 1u << sc;
    }
    return PREP_ERROR;
}

void prep_abort(PrepJob *j)
{
    j->abort = 1;
}
