/* prep.c, part: [P] audio: AAC, resampling.
   Not compiled alone: prep.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ [P] audio */

static int aac_open(PrepJob *j)
{
    voGetAACEncAPI(&j->aapi);
    j->mop.Alloc = cmnMemAlloc;
    j->mop.Copy = cmnMemCopy;
    j->mop.Free = cmnMemFree;
    j->mop.Set = cmnMemSet;
    j->mop.Check = cmnMemCheck;
    VO_CODEC_INIT_USERDATA ud;
    memset(&ud, 0, sizeof(ud));
    ud.memflag = VO_IMF_USERMEMOPERATOR;
    ud.memData = &j->mop;
    if (j->aapi.Init(&j->ah, VO_AUDIO_CodingAAC, &ud) != VO_ERR_NONE) {
        j->ah = NULL;
        return fail(j, "AAC encoder init failed");
    }
    AACENC_PARAM p;
    memset(&p, 0, sizeof(p));
    p.sampleRate = OUT_RATE;
    p.bitRate = (j->opt.audioKbps ? j->opt.audioKbps : 96) * 1000;
    p.nChannels = 2;
    p.adtsUsed = 0;
    /* MP4 samples: no empty fill elements (vo-aacenc pads every frame to the bit rate otherwise;
       silence was ~1/8 of its padded size without them; the decoded sound is the same) */
    if (j->aapi.SetParam(j->ah, VO_PID_AAC_MP4_ENCPARAM, &p) != VO_ERR_NONE)
        return fail(j, "AAC encoder settings refused");
    return 0;
}

/* One AAC frame of input (1024 stereo samples) through the encoder into the queue. */
static int aac_encode(PrepJob *j, int16_t *pcm)
{
    const uint64_t t0 = now_us(j);
    VO_CODECBUFFER in = {(VO_PBYTE)pcm, AAC_FRAME * 4, 0};
    if (j->aapi.SetInputData(j->ah, &in) != VO_ERR_NONE)
        return fail(j, "AAC input refused");
    for (;;) {
        VO_CODECBUFFER out = {j->aacOut, sizeof(j->aacOut), 0};
        VO_AUDIO_OUTPUTINFO info;
        memset(&info, 0, sizeof(info));
        const VO_U32 rc = j->aapi.GetOutputData(j->ah, &out, &info);
        if (rc == VO_ERR_INPUT_BUFFER_SMALL)
            break;
        if (rc != VO_ERR_NONE)
            return fail(j, "AAC encoding failed");
        if (!out.Length)
            continue;
        if (j->aacDiscard) {   /* warm-up after a resume: already in the file */
            j->aacDiscard--;
            continue;
        }
        Item it = {IT_AAC, 0, out.Length, 0, malloc(out.Length)};
        if (!it.data)
            return fail(j, "out of memory (sound)");
        memcpy(it.data, j->aacOut, out.Length);
        if (push(j, &it)) {
            free(it.data);
            return PREP_ERROR;
        }
        j->s.audioFrames++;
        j->st.audioFrames++;
    }
    j->st.audioMs += ms_since(j, t0);
    return 0;
}

static int aac_emit(PrepJob *j, float l, float r)
{
    State *s = &j->s;
    l = l > 32767.f ? 32767.f : l < -32768.f ? -32768.f : l;
    r = r > 32767.f ? 32767.f : r < -32768.f ? -32768.f : r;
    s->aacBuf[2 * s->aacFill] = (int16_t)(l < 0 ? l - 0.5f : l + 0.5f);
    s->aacBuf[2 * s->aacFill + 1] = (int16_t)(r < 0 ? r - 0.5f : r + 0.5f);
    if (++s->aacFill < AAC_FRAME)
        return 0;
    s->aacFill = 0;
    /* keep the last AAC_WARM frames for a resume */
    memmove(s->aacHist, s->aacHist + AAC_FRAME * 2, sizeof(s->aacHist) - AAC_FRAME * 4);
    memcpy(s->aacHist + (AAC_WARM - 1) * AAC_FRAME * 2, s->aacBuf, AAC_FRAME * 4);
    if (s->aacHistFill < AAC_WARM)
        s->aacHistFill++;
    int16_t frame[AAC_FRAME * 2];
    memcpy(frame, s->aacBuf, sizeof(frame));
    return aac_encode(j, frame);
}

/* Catmull-Rom resampler, recording rate (~32728 Hz) -> 32000 Hz. */
static int resample_in(PrepJob *j, float l, float r)
{
    State *s = &j->s;
    memmove(s->rsHist[0], s->rsHist[1], sizeof(s->rsHist[0]) * 3);
    s->rsHist[3][0] = l;
    s->rsHist[3][1] = r;
    while (s->rsPos < 1.0) {
        const float t = (float)s->rsPos;
        float o[2];
        for (int ch = 0; ch < 2; ch++) {
            const float p0 = s->rsHist[0][ch], p1 = s->rsHist[1][ch], p2 = s->rsHist[2][ch], p3 = s->rsHist[3][ch];
            o[ch] = p1 + 0.5f * t * (p2 - p0 + t * (2.f * p0 - 5.f * p1 + 4.f * p2 - p3 + t * (3.f * (p1 - p2) + p3 - p0)));
        }
        if (aac_emit(j, o[0], o[1]))
            return PREP_ERROR;
        s->rsPos += j->rsStep;
    }
    s->rsPos -= 1.0;
    return 0;
}

/* `n` stereo samples at the recording rate (NULL: silence): EQ (as the player / r3dconv), then
   on. The filter is audio_eq's, run in floats (the ARM11's VFP does them several times faster
   than doubles; 24 bits are plenty for 16-bit sound) and without its per-sample rounding. */
static int audio_push(PrepJob *j, const int16_t *pcm, uint32_t n)
{
    AudioEq *e = &j->s.eq;
    const uint64_t t0 = now_us(j);
    const float b0 = (float)e->b0, b1 = (float)e->b1, b2 = (float)e->b2, a1 = (float)e->a1, a2 = (float)e->a2;
    float z1[2] = {(float)e->z1[0], (float)e->z1[1]}, z2[2] = {(float)e->z2[0], (float)e->z2[1]};
    int r = 0;
    VoiceMix *const mix = j->voice ? &j->s.mix : NULL;
    const float gameVol = mix ? (float)mix->gameQ / 4096.f : 1.f, micVol = mix ? (float)mix->micQ / 4096.f : 0.f;
    for (uint32_t i = 0; i < n && !r; i++) {
        float o[2];
        for (int ch = 0; ch < 2; ch++) {
            const float x = pcm ? pcm[2 * i + ch] : 0.f;   /* silence goes through the filter too (its tail) */
            const float y = b0 * x + z1[ch];
            z1[ch] = b1 * x - a1 * y + z2[ch];
            z2[ch] = b2 * x - a2 * y;
            o[ch] = y;
        }
        if (mix) {
            const float m = (float)voice_take(mix) * micVol;
            o[0] = (float)voice_soft((int32_t)(o[0] * gameVol + m));
            o[1] = (float)voice_soft((int32_t)(o[1] * gameVol + m));
        }
        r = resample_in(j, o[0], o[1]);
    }
    e->z1[0] = z1[0], e->z1[1] = z1[1], e->z2[0] = z2[0], e->z2[1] = z2[1];
    j->st.pcmMs += ms_since(j, t0);
    return r ? PREP_ERROR : 0;
}

/* One R3DV record: waits in State.mix for the game's sound, which gets silence when it has none. */
static int voice_record(PrepJob *j, const R3dRecHeader *h, const int16_t *pcm)
{
    State *s = &j->s;
    const uint32_t pad = voice_due(&s->mix, s->ap.out, h->timeUs);
    if (pad) {
        uint32_t t = 0;
        if (s->haveLast) {
            int16_t tail[320];
            t = audio_tail(s->lastPcm, 160, pad, tail);
            if (audio_push(j, tail, t))
                return PREP_ERROR;
        }
        if (audio_push(j, NULL, pad - t))
            return PREP_ERROR;
        s->ap.out += pad;
        s->haveLast = 0;
    }
    voice_add(&s->mix, h->timeUs, pcm, h->cols, h->srcFormat + 1u);
    return 0;
}

/* One R3DA frame (160 samples), placed on the timeline as r3dconv does. */
static int audio_frame(PrepJob *j, uint32_t timeUs, const int16_t *frame)
{
    State *s = &j->s;
    const int harsh = s->haveLast && audio_join_harsh(s->lastPcm, frame, 160);
    const int64_t silence = audio_place(&s->ap, timeUs, 160, harsh);
    if (silence < 0)
        return 0;
    if (silence > 0) { /* soft edges around silence (audio_place.h) */
        uint32_t t = 0;
        if (s->haveLast) {
            int16_t tail[320];
            t = audio_tail(s->lastPcm, 160, (uint64_t)silence, tail);
            if (audio_push(j, tail, t))
                return PREP_ERROR;
        }
        if ((uint64_t)silence > t && audio_push(j, NULL, (uint32_t)silence - t))
            return PREP_ERROR;
    }
    if (s->ap.conceal) {
        int16_t fill[AUDIO_CONCEAL_MAX * 320];
        audio_conceal(s->haveLast ? s->lastPcm : frame, frame, 160, s->ap.conceal, fill);
        if (audio_push(j, fill, s->ap.conceal * 160))
            return PREP_ERROR;
    }
    if (silence > 0) {
        int16_t faded[320];
        memcpy(faded, frame, sizeof(faded));
        audio_fade_in(faded, 160);
        if (audio_push(j, faded, 160))
            return PREP_ERROR;
    } else if (audio_push(j, frame, 160))
        return PREP_ERROR;
    memcpy(s->lastPcm, frame, sizeof(s->lastPcm));
    s->haveLast = 1;
    return 0;
}
