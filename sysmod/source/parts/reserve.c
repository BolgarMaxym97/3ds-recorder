/* Optional one-shot files created by tools/prepare_reserves.py. Never
   record under another name: recovery and rename always use NEXT_FS. */
static u64 ReserveCheck(const char *name, u32 title, u32 slot)
{
    Handle h = 0;
    if (R_FAILED(FSUSER_OpenFile(&h, g_sd, fsMakePath(PATH_ASCII, name), FS_OPEN_READ, 0)))
        return 0;
    ReserveTag a, b;
    u64 bytes = 0;
    u32 n = 0;
    const bool ok = R_SUCCEEDED(FSFILE_GetSize(h, &bytes)) && bytes >= 16ull * MB && bytes <= 512ull * MB &&
        R_SUCCEEDED(FSFILE_Read(h, &n, 0, &a, sizeof(a))) && n == sizeof(a) &&
        R_SUCCEEDED(FSFILE_Read(h, &n, bytes - sizeof(b), &b, sizeof(b))) && n == sizeof(b) &&
        reserve_valid(&a, &b, title, slot, bytes);
    return R_SUCCEEDED(FSFILE_Close(h)) && ok ? bytes : 0;
}

/* The recorder's own spares, regular and extended-memory (BankMain makes them). They hold no
   recording, so a nearly full card gets the space back. True: something was deleted. */
static bool ReserveRelease(void)
{
    if (g_prepThread)
        return false;
    u32 n = 0;
    for (u32 i = 0; i < 4; ++i) {
        char name[96];
        snprintf(name, sizeof(name), REC_PATH_RECORDINGS "/.reserve218-%08lX-%lu.tmp",
                 (u32)(i < 2 ? 0xfffffffeu : UINT32_MAX), i % 2u);
        n += R_SUCCEEDED(FSUSER_DeleteFile(g_sd, fsMakePath(PATH_ASCII, name)));
    }
    if (n) Log("pool218: %lu spares deleted, the card is nearly full", n);
    return n != 0;
}

/* Called only after the prep worker has joined, before opening INFO_FS.
   A failed handoff returns to the normal fresh-file or inherited path.
   Never remove an invalid spare, an unowned NEXT_FS or an active take. */
static Handle ReserveFrom(Handle prepared, u64 *bytes, const char **how, u32 title, u32 passes)
{
    if (!title || g_recoveryPending || g_shutdownSeen || g_prepThread || g_recording)
        return prepared;
    const u64 current = prepared ? (*bytes ? *bytes : g_prepReached) : 0;
    /* Try both dedicated slots before the optional host-prepared pool
       shared by extended-memory games. Never borrow another title's slot. */
    for (u32 pass = 0; pass < passes; ++pass) {
        const u32 slot = pass % 2;
        const u32 owner = pass < 2 ? title : UINT32_MAX;
        char name[96];
        snprintf(name, sizeof(name), REC_PATH_RECORDINGS "/.reserve218-%08lX-%lu.tmp", owner, slot);
        const u64 size = ReserveCheck(name, owner, slot);
        if (size <= current || size > MAX_FILE) continue;
        const FS_Path dst = fsMakePath(PATH_ASCII, NEXT_FS);
        if (prepared) {
            /* The prepared scratch file is unused. Failure to close or
               remove it must not replace it with another handle. */
            const Result closed = FSFILE_Close(prepared);
            prepared = 0;
            *bytes = 0;
            if (R_FAILED(closed)) break;
            if (R_FAILED(FSUSER_DeleteFile(g_sd, dst))) return TakeLeftFile(bytes);
        }
        if (R_FAILED(FSUSER_RenameFile(g_sd, fsMakePath(PATH_ASCII, name), g_sd, dst))) {
            Log("pool218 rename failed, using normal allocation");
            break;
        }
        Handle h = TakeLeftFile(bytes);
        if (h) {
            *how = " pool218";
            Log("pool218 title=%08lX slot=%lu MB=%lu owner=%08lX", title, slot, (u32)(*bytes / MB), owner);
            return h;
        }
        /* No bytes written. Return the unused spare if possible. */
        FSUSER_RenameFile(g_sd, dst, g_sd, fsMakePath(PATH_ASCII, name));
        break;
    }
    return prepared;
}

static Handle TakeOwned(u64 *bytes, const char **how, u32 title)
{
    return ReserveFrom(0, bytes, how, title, 2u);
}

static Handle TakeReserve(Handle prepared, u64 *bytes, const char **how, u32 title)
{
    return ReserveFrom(prepared, bytes, how, title, title == 0xfffffffeu ? 2u : 4u);
}
