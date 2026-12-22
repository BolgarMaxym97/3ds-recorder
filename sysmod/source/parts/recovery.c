/* main.c, part: cut-off recordings.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ cut-off recordings */

typedef struct {
    u32 magic, version;
    u64 startMs;         /* the file header's startTimeMs */
    u64 safe;            /* a record starts here and everything before it is on the card */
} RecInfo;

/* INFO_FS during a recording: the newest record start that the writer has put on the card.
   From the writer thread, right after a block (the main loop polls the screens: an SD write
   there could cost frames). It never moves back: with the SD behind, all of the recent record
   starts can be past what is written. */
static u64 g_infoSafe;

static void WriteInfo(void)
{
    if (!g_infoFile)
        return;
    const u64 written = g_written;
    u64 safe = g_infoSafe > sizeof(R3dFileHeader) ? g_infoSafe : sizeof(R3dFileHeader);
    const u32 n = __atomic_load_n(&g_boundN, __ATOMIC_ACQUIRE);
    for (u32 i = n > BOUNDS ? n - BOUNDS : 0; i < n; i++) {
        const u64 b = g_bound[i % BOUNDS];
        if (b + sizeof(R3dRecHeader) <= written && b > safe)
            safe = b;
    }
    g_infoSafe = safe;
    const RecInfo info = {INFO_MAGIC, 1, g_recStartMs, safe};
    u32 done = 0;
    const Result rc = FSFILE_Write(g_infoFile, &done, 0, &info, sizeof(info), FS_WRITE_FLUSH);
    if (R_FAILED(checked_write(rc, done, sizeof(info)))) g_infoFailures++;
}

static void OpenInfo(void)
{
    const FS_Path p = fsMakePath(PATH_ASCII, INFO_FS);
    g_infoFile = g_preInfo;   /* opened before the replay buffer stopped (PreTakeFiles) */
    g_preInfo = 0;
    if (!g_infoFile)
    {
        FSUSER_DeleteFile(g_sd, p);
        if (R_FAILED(FSUSER_OpenFile(&g_infoFile, g_sd, p, FS_OPEN_WRITE | FS_OPEN_CREATE, 0)))
            g_infoFile = 0;
    }
    g_boundN = 0;
    g_infoSafe = 0;
#if REC_OLD30 == 2
    if (g_io.pendingMarker && g_infoFile) return;
    g_io.pendingMarker = false;
#endif
    WriteInfo();
}

static void CloseInfo(void)
{
    if (g_infoFile)
        FSFILE_Close(g_infoFile);
    g_infoFile = 0;
    FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, INFO_FS));
}

/* A record that can follow `prevUs` in a real recording (the card past the end holds whatever
   it held before: maybe an older recording's records, whose times do not fit). */
static bool RecordFits(const R3dRecHeader *h, u32 prevUs, bool haveTime, u64 at, u64 size)
{
    const u32 m = h->magic;
    if (m == R3D_MAGIC_PAD || m == R3D_MAGIC_DSPMEM)
        return h->len < 64u * MB && at + sizeof(*h) + h->len <= size;
    if (m != R3D_MAGIC_FRAME && m != R3D_MAGIC_XFRAME && m != R3D_MAGIC_YFRAME && m != R3D_MAGIC_HFRAME &&
        m != R3D_MAGIC_DFRAME && m != R3D_MAGIC_QFRAME && m != R3D_MAGIC_CFRAME &&
        m != R3D_MAGIC_AUDIO && m != R3D_MAGIC_END && m != R3D_MAGIC_INPUT && m != R3D_MAGIC_VOICE &&
        m != R3D_MAGIC_GAMES)
        return false;
    if (h->len > 2u * MB || at + sizeof(*h) + h->len > size)
        return false;
    if (m == R3D_MAGIC_INPUT && (h->len & 15u || h->cols == 0 || h->cols > R3D_INPUT_MAX || h->screen != R3D_STREAM_INPUT))
        return false;
    if (m == R3D_MAGIC_VOICE && (h->len & 15u || h->cols == 0 || h->cols > R3D_VOICE_MAX || h->screen != R3D_STREAM_VOICE))
        return false;
    if (m == R3D_MAGIC_GAMES && (h->cols == 0 || h->cols > R3D_GAMES_MAX || h->len != h->cols * sizeof(R3dGame) || h->screen != R3D_STREAM_GAMES))
        return false;
    if (m != R3D_MAGIC_AUDIO && m != R3D_MAGIC_END && m != R3D_MAGIC_INPUT && m != R3D_MAGIC_VOICE && m != R3D_MAGIC_GAMES && (h->screen & 0x3F) > 1)
        return false;
    return !haveTime || (h->timeUs + 2000000u >= prevUs && h->timeUs <= prevUs + 60000000u);
}

/* The file system's own "not found" is C8804478: its description is 0x78, not libctru's RD_NOT_FOUND. */
static bool FsNotFound(Result rc)
{
    return R_FAILED(rc) && R_SUMMARY(rc) == RS_NOTFOUND;
}

/* At start-up, before the next file is prepared (that deletes NEXT_FS): a recording cut off by
   power loss or a crash becomes a normal .r3d (without its R3DE end record; readers estimate). */
static void RecoverOnce(void)
{
    const FS_Path pi = fsMakePath(PATH_ASCII, INFO_FS), pn = fsMakePath(PATH_ASCII, NEXT_FS);
    Handle fi = 0, fn = 0;
    RecInfo info;
    u32 got = 0;
    if (R_FAILED(FSUSER_OpenFile(&fi, g_sd, pi, FS_OPEN_READ, 0)))
        return;
    const Result infoRc = FSFILE_Read(fi, &got, 0, &info, sizeof(info));
    FSFILE_Close(fi);
    if (R_FAILED(infoRc)) {
        g_recoveryPending = true;
        return;
    }
    if (got != sizeof(info) || info.magic != INFO_MAGIC) return;
    const Result openRc = FSUSER_OpenFile(&fn, g_sd, pn, FS_OPEN_READ | FS_OPEN_WRITE, 0);
    if (R_FAILED(openRc)) {
        /* A crash between a successful rename and info cleanup leaves only the marker. */
        if (FsNotFound(openRc)) FSUSER_DeleteFile(g_sd, pi);
        else g_recoveryPending = true;
        return;
    }
    R3dFileHeader fh;
    u64 size = 0;
    if (R_FAILED(FSFILE_GetSize(fn, &size))) {
        FSFILE_Close(fn);
        g_recoveryPending = true;
        return;
    }
    if (R_FAILED(FSFILE_Read(fn, &got, 0, &fh, sizeof(fh)))) {
        FSFILE_Close(fn);
        g_recoveryPending = true;
        return;
    }
    if (got != sizeof(fh) || fh.magic != R3D_MAGIC_FILE ||
        fh.startTimeMs != info.startMs) {
        FSFILE_Close(fn);
        Log("cut-off recording: %s does not match %s, left alone", NEXT_FS, INFO_FS);
        return;
    }
    /* from the safe record on, as long as records look like this recording's */
    u64 at = info.safe >= sizeof(fh) && info.safe <= size ? info.safe : sizeof(fh), end = at, last = at;
    u32 prevUs = 0, records = 0;
    bool haveTime = false, closed = false;   /* the first timed record (at the safe point) sets the time */
    while (at + sizeof(R3dRecHeader) <= size) {
        R3dRecHeader h;
        if (R_FAILED(FSFILE_Read(fn, &got, at, &h, sizeof(h)))) {
            FSFILE_Close(fn);
            g_recoveryPending = true;
            Log("recovery read failed, original kept");
            return;
        }
        if (got != sizeof(h)) {
            FSFILE_Close(fn);
            g_recoveryPending = true;
            return;
        }
        if (!RecordFits(&h, prevUs, haveTime, at, size))
            break;
        const bool delta = h.magic == R3D_MAGIC_XFRAME || h.magic == R3D_MAGIC_YFRAME || h.magic == R3D_MAGIC_HFRAME ||
                           h.magic == R3D_MAGIC_DFRAME || h.magic == R3D_MAGIC_QFRAME || h.magic == R3D_MAGIC_CFRAME;
        at += sizeof(h) + (delta ? ((h.len + 15u) & ~15u) : h.len);
        if (at > size) break; /* a delta payload without its alignment padding */
        last = end;
        end = at;
        records++;
        if (h.magic != R3D_MAGIC_PAD && h.magic != R3D_MAGIC_DSPMEM) {
            prevUs = h.timeUs;
            haveTime = true;
        }
        if (h.magic == R3D_MAGIC_END) {
            closed = true;
            break;
        }
    }
    /* the record at the cut may be only partly on the card (its tail is what the card held
       before): the last one is dropped, as nothing after it proves it complete */
    if (!closed && records) {
        end = last;
        records--;
    }
    if (end <= sizeof(fh)) {   /* cut off before its first frame reached the card: nothing to keep */
        FSFILE_Close(fn);
        FSUSER_DeleteFile(g_sd, pi);
        FSUSER_DeleteFile(g_sd, pn);
        Log("cut-off recording: no frame on the card, deleted");
        return;
    }
    /* Persist the proven boundary before trimming. If rename then fails,
       the next boot must not discard another record from the same tail. */
    if (!closed && end > info.safe) {
        u32 done = 0;
        if (R_FAILED(FSUSER_OpenFile(&fi, g_sd, pi, FS_OPEN_WRITE, 0))) {
            FSFILE_Close(fn);
            g_recoveryPending = true;
            return;
        }
        const Result rc = FSFILE_Write(fi, &done, __builtin_offsetof(RecInfo, safe), &end, sizeof(end), FS_WRITE_FLUSH);
        FSFILE_Close(fi);
        if (R_FAILED(checked_write(rc, done, sizeof(end)))) {
            FSFILE_Close(fn);
            g_recoveryPending = true;
            return;
        }
    }
    if (size != end && R_FAILED(FSFILE_SetSize(fn, end))) {
        FSFILE_Close(fn);
        g_recoveryPending = true;
        return;
    }
    FSFILE_Close(fn);
    char name[32], path[96];
    Result rn;
    for (u32 i = 0; i < 10; i++) {
        FormatName(name, sizeof(name), info.startMs + 1000ull * i);
        snprintf(path, sizeof(path), REC_DIR_FS "/%s", name);
        rn = FSUSER_RenameFile(g_sd, pn, g_sd, fsMakePath(PATH_ASCII, path));
        if (R_SUCCEEDED(rn)) break;
    }
    if (R_FAILED(rn)) {
        g_recoveryPending = true;
        Log("recovery rename failed %08lX, kept %s", (u32)rn, NEXT_FS);
        return;
    }
    FSUSER_DeleteFile(g_sd, pi);
    Log("cut-off recording recovered: %s, %llu KB (%lu records past the safe point, %lu s, %s), rename rc %08lX",
        name, end / KB, records, prevUs / 1000000u, closed ? "closed" : "no end record", (u32)rn);
    if (R_SUCCEEDED(rn)) {
        g_shared.recovered++;
        snprintf((char *)g_shared.recoveredFile, sizeof(g_shared.recoveredFile), "%s", name);
    }
}

/* A cut-off recording that cannot be read or finished must not stop every later one. A few tries,
   then its file is put aside untouched as <date>.r3d.cut (the app does not list it, a computer sees
   it) and the app says so. Only a card that refuses even the rename leaves g_recoveryPending set:
   the next manual start tries again. */
#define CUT_KEPT_RC ((s32)0xE0000018)
static void RecoverCutOff(void)
{
    for (u32 i = 0; i < 3; i++)
    {
        if (i)
            svcSleepThread(200ll * 1000 * 1000);
        g_recoveryPending = false;
        RecoverOnce();
        if (!g_recoveryPending)
            return;
    }
    const FS_Path pn = fsMakePath(PATH_ASCII, NEXT_FS);
    char name[32], path[96];
    Result rc = -1;
    for (u32 i = 0; i < 10; i++)
    {
        FormatName(name, sizeof(name), osGetTime() + 1000ull * i);
        snprintf(path, sizeof(path), REC_DIR_FS "/%s.cut", name);
        rc = FSUSER_RenameFile(g_sd, pn, g_sd, fsMakePath(PATH_ASCII, path));
        if (R_SUCCEEDED(rc) || FsNotFound(rc))
            break;
    }
    if (R_SUCCEEDED(rc) || FsNotFound(rc))
    {
        FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, INFO_FS));
        g_recoveryPending = false;
    }
    if (!FsNotFound(rc))
        g_shared.lastError = CUT_KEPT_RC;
    Log("cut-off recording cannot be recovered: put aside as %s.cut, rc %08lX", name, (u32)rc);
}

/* One whole record, the largest there is. */
static u32 RecMax(void)
{
    return (sizeof(R3dRecHeader) + (u32)codec_xr32_max_size(400u * 240u) + 15u) & ~15u;
}

/* The room past a ring's end for one whole record, in pages (g_ringOver). */
static u32 RingOver(void)
{
    return (RecMax() + 0xFFFu) & ~0xFFFu;
}
