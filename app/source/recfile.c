#include "recfile.h"

#include <stdio.h>
#include <string.h>

#include "recorder.h"

/* The clips opened last: finding where one starts may take a second of small reads (clip.h), and the
   gallery, the player and the MP4 each open it. */
#define KNOWN 64   /* an R3dClip is ~200 B: ~13 KB; more saved clips than this, not copied yet (convert=manual), scanned again */
static R3dClip g_known[KNOWN];
static u32 g_knownN;
static LightLock g_knownLock = 1;   /* as LightLock_Init leaves it */

static bool known_clip(R3dClip *c, ClipReadAt read, void *ctx)
{
    R3dRingInfo in;
    if (read(ctx, 0, &in, sizeof(in)) != sizeof(in) || in.magic != R3D_MAGIC_RING)
        return false;
    bool found = false;
    LightLock_Lock(&g_knownLock);
    for (u32 i = 0; i < KNOWN && !found; i++)
        if (memcmp(&g_known[i].in, &in, sizeof(in)) == 0) {
            *c = g_known[i];
            found = true;
        }
    LightLock_Unlock(&g_knownLock);
    c->read = read;
    c->ctx = ctx;
    return found;
}

static void keep_clip(const R3dClip *c)
{
    LightLock_Lock(&g_knownLock);
    g_known[g_knownN++ % KNOWN] = *c;
    LightLock_Unlock(&g_knownLock);
}

static uint32_t read_handle(void *ctx, uint64_t off, void *buf, uint32_t n)
{
    u32 got = 0;
    return R_SUCCEEDED(FSFILE_Read(*(const Handle *)ctx, &got, off, buf, n)) ? got : 0;
}

bool recfile_open(RecFile *r, const char *name)
{
    static const char *const ext[2] = {"r3d", "rpl"};
    for (int i = 0; i < 2; i++) {
        char path[96];
        snprintf(path, sizeof(path), REC_FILES_FS "/%.15s.%s", name, ext[i]);
        r->f = 0;
        if (R_FAILED(FSUSER_OpenFile(&r->f, recorder_archive(), fsMakePath(PATH_ASCII, path), FS_OPEN_READ, 0)))
            continue;
        u64 size = 0;
        FSFILE_GetSize(r->f, &size);
        if (i == 1 && known_clip(&r->clip, read_handle, &r->f))
            return true;
        if (clip_open(&r->clip, read_handle, &r->f, size) == CLIP_OK) {
            if (r->clip.ring)
                keep_clip(&r->clip);
            return true;
        }
        recfile_close(r);
        break;
    }
    return false;
}

void recfile_close(RecFile *r)
{
    if (r->f)
        FSFILE_Close(r->f);
    r->f = 0;
}

u32 recfile_read(const RecFile *r, u64 off, void *buf, u32 len)
{
    return clip_read(&r->clip, off, buf, len);
}

bool recfile_entry(const FS_DirectoryEntry *e, char *name, bool *clip)
{
    if (e->attributes & FS_ATTRIBUTE_DIRECTORY)
        return false;
    *clip = strcmp(e->shortExt, "RPL") == 0;
    if (!*clip && strcmp(e->shortExt, "R3D") != 0)
        return false;
    u32 k = 0;
    for (; k < 19 && e->name[k]; k++)
        name[k] = (char)e->name[k];   /* ASCII: yyyymmdd_hhmmss.r3d */
    name[k] = 0;
    if (k != 19 || e->name[19] || name[15] != '.')
        return false;   /* not ours */
    if (*clip)
        memcpy(name + 16, "r3d", 3);
    return true;
}
