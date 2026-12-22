#include "titles.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "recorder.h"

#define MAX_NAMES 256
#define MAX_MISSES 64
#define NAME_CAP 96   /* UTF-8: a Japanese name is up to 3 bytes a letter */
#define SMDH_MAGIC 0x48444D53u

/* 3dbrew "SMDH", whole: FS refuses a read of an ExeFS file that is not the file's full size
   (E0C046F9; no game got its name on a console, O3DS 2026-12-22. Azahar allows it) */
typedef struct {
    u32 magic;
    u16 version, reserved;
    struct {
        u16 name[0x40];
        u16 longName[0x80];
        u16 publisher[0x40];
    } titles[16];   /* in the order of CFG_LANGUAGE_* */
    u8 settings[0x30], reserved2[8];
    u8 icons[0x480 + 0x1200];
} Smdh;
_Static_assert(sizeof(Smdh) == 0x36C0, "the whole icon file");

static Result g_lastRc;   /* the last refusal, for the log */

static struct {
    u64 tid;
    char name[NAME_CAP];
} g_names[MAX_NAMES];   /* entries are only added: a reader needs no lock */
static volatile int g_count;
static u64 g_miss[MAX_MISSES];   /* not found since the Gallery was opened */
static int g_misses;
static bool g_loaded;

const char *titles_name(u64 tid)
{
    const int n = __atomic_load_n(&g_count, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++)
        if (g_names[i].tid == tid)
            return g_names[i].name;
    return NULL;
}

void titles_retry(void) { g_misses = 0; }

static void add(u64 tid, const char *name)
{
    if (g_count >= MAX_NAMES || titles_name(tid))
        return;
    g_names[g_count].tid = tid;
    snprintf(g_names[g_count].name, NAME_CAP, "%s", name);
    __atomic_store_n(&g_count, g_count + 1, __ATOMIC_RELEASE);
}

/* One a line: 16 hex digits, a space, the name. A line cut short is left out. */
static void load(void)
{
    g_loaded = true;
    FILE *f = fopen(REC_SDMC(REC_PATH_TITLES), "rb");
    if (!f)
        return;
    char line[17 + NAME_CAP + 2];
    while (fgets(line, sizeof(line), f)) {
        char *end = strchr(line, '\n'), *hex = NULL;
        if (!end)
            continue;
        *end = 0;
        const u64 tid = strtoull(line, &hex, 16);
        if (tid && hex == line + 16 && *hex == ' ' && hex[1])
            add(tid, hex + 1);
    }
    fclose(f);
}

static bool read_smdh(u64 tid, FS_MediaType media, Smdh *out)
{
    const u32 file[5] = {0, 0, 2, 0x6E6F6369 /* "icon" */, 0};
    const u32 archive[4] = {(u32)tid, (u32)(tid >> 32), media, 0};
    const FS_Path ap = {PATH_BINARY, sizeof(archive), archive}, fp = {PATH_BINARY, sizeof(file), file};
    Handle h = 0;
    u32 got = 0;
    Result rc = FSUSER_OpenFileDirectly(&h, ARCHIVE_SAVEDATA_AND_CONTENT, ap, fp, FS_OPEN_READ, 0);
    if (R_SUCCEEDED(rc)) {
        rc = FSFILE_Read(h, &got, 0, out, sizeof(*out));
        FSFILE_Close(h);
    }
    if (R_FAILED(rc) && media == MEDIATYPE_SD)
        g_lastRc = rc;
    return R_SUCCEEDED(rc) && got == sizeof(*out) && out->magic == SMDH_MAGIC;
}

/* UTF-16 to UTF-8 on one line, without the marks the app's font lacks, cut at whole letters. */
static void to_name(char *out, const u16 *in)
{
    size_t n = 0;
    for (int i = 0; i < 0x40 && in[i]; i++) {
        const u16 c = in[i] <= 0x20 || in[i] == 0xA0 || in[i] == 0x3000 ? ' ' : in[i];
        if (c == 0x2122 || c == 0xAE || c == 0xA9 || (c >= 0xD800 && c < 0xE000) || (c == ' ' && (!n || out[n - 1] == ' ')))
            continue;   /* (TM), (R), (C); half of a pair; a second space */
        const int len = c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
        if (n + (size_t)len + 1 > NAME_CAP)
            break;
        if (len == 1)
            out[n++] = (char)c;
        else {
            if (len == 2)
                out[n++] = (char)(0xC0 | c >> 6);
            else {
                out[n++] = (char)(0xE0 | c >> 12);
                out[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
            }
            out[n++] = (char)(0x80 | (c & 0x3F));
        }
    }
    while (n && out[n - 1] == ' ')
        n--;
    out[n] = 0;
}

void titles_learn(u64 tid)
{
    if (!g_loaded)
        load();
    if (!tid || titles_name(tid) || g_count >= MAX_NAMES)
        return;
    for (int i = 0; i < g_misses; i++)
        if (g_miss[i] == tid)
            return;
    static Smdh smdh;
    static const FS_MediaType media[] = {MEDIATYPE_SD, MEDIATYPE_GAME_CARD, MEDIATYPE_NAND};
    char name[NAME_CAP] = "";
    g_lastRc = 0;
    for (int m = 0; m < 3 && !name[0]; m++) {
        if (!read_smdh(tid, media[m], &smdh))
            continue;
        /* the console's language, English, then the first one there is */
        const int sys = app_console()->sysLangId;
        if (sys >= 0 && sys < 16)
            to_name(name, smdh.titles[sys].name);
        if (!name[0])
            to_name(name, smdh.titles[1].name);
        for (int i = 0; i < 16 && !name[0]; i++)
            to_name(name, smdh.titles[i].name);
    }
    if (!name[0]) {
        if (g_misses < MAX_MISSES)
            g_miss[g_misses++] = tid;
        app_log("titles: no name for %016llX (SD rc %08lX)", (unsigned long long)tid, (unsigned long)g_lastRc);
        return;
    }
    add(tid, name);
    FILE *f = fopen(REC_SDMC(REC_PATH_TITLES), "ab");
    if (f) {
        fprintf(f, "%016llX %s\n", (unsigned long long)tid, name);
        fclose(f);
    }
}
