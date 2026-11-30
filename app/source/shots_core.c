#include "shots_core.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static bool digits(const char *s, int n)
{
    for (int i = 0; i < n; i++)
        if (!isdigit((unsigned char)s[i]))
            return false;
    return true;
}

static bool ends_bmp(const char *s, size_t n)
{
    return n > 4 && s[n - 4] == '.' && tolower((unsigned char)s[n - 3]) == 'b' &&
           tolower((unsigned char)s[n - 2]) == 'm' && tolower((unsigned char)s[n - 1]) == 'p';
}

static const struct {
    const char *suffix; /* new names: after the stem */
    const char *prefix; /* older names: before the number */
    ShotPart part;
} PARTS[] = {
    {"_top_right", "top_right_", SHOT_PART_RIGHT}, /* before "_top": the longer one first */
    {"_top", "top_", SHOT_PART_TOP},
    {"_bot", "bot_", SHOT_PART_BOTTOM},
};

ShotKind shot_parse(const char *file, bool ours, ShotName *o)
{
    memset(o, 0, sizeof(*o));
    const size_t n = strlen(file);
    if (!ends_bmp(file, n))
        return SHOT_NONE;
    const size_t base = n - 4; /* without ".bmp" */
    if (ours) {
        /* yyyymmdd_hhmmss.bmp */
        if (base != 15 || !digits(file, 8) || file[8] != '_' || !digits(file + 9, 6))
            return SHOT_NONE;
        o->kind = SHOT_OURS;
        o->part = SHOT_PART_ALL;
        memcpy(o->stem, file, n + 1);
        memcpy(o->stamp, file, 15);
        return o->kind;
    }
    for (size_t p = 0; p < sizeof(PARTS) / sizeof(*PARTS); p++) {
        /* yyyy-mm-dd_hh-mm-ss.mmm_top */
        const size_t sl = strlen(PARTS[p].suffix);
        if (base == 23 + sl && memcmp(file + 23, PARTS[p].suffix, sl) == 0 && digits(file, 4) && file[4] == '-' &&
            digits(file + 5, 2) && file[7] == '-' && digits(file + 8, 2) && file[10] == '_' && digits(file + 11, 2) &&
            file[13] == '-' && digits(file + 14, 2) && file[16] == '-' && digits(file + 17, 2) && file[19] == '.' &&
            digits(file + 20, 3)) {
            o->kind = SHOT_LUMA;
            o->part = PARTS[p].part;
            memcpy(o->stem, file, 23);
            o->stem[23] = 0;
            snprintf(o->stamp, sizeof(o->stamp), "%.4s%.2s%.2s_%.2s%.2s%.2s", file, file + 5, file + 8, file + 11,
                     file + 14, file + 17);
            return o->kind;
        }
        /* top_0001 */
        const size_t pl = strlen(PARTS[p].prefix);
        if (base > pl && base - pl <= 8 && strncmp(file, PARTS[p].prefix, pl) == 0 && digits(file + pl, (int)(base - pl))) {
            o->kind = SHOT_LUMA_OLD;
            o->part = PARTS[p].part;
            memcpy(o->stem, file + pl, base - pl);
            o->stem[base - pl] = 0;
            return o->kind;
        }
    }
    return SHOT_NONE;
}

void shot_luma_file(ShotKind kind, const char *stem, ShotPart part, char *buf, size_t cap)
{
    const int p = part == SHOT_PART_RIGHT ? 0 : part == SHOT_PART_TOP ? 1 : 2;
    if (kind == SHOT_LUMA_OLD)
        snprintf(buf, cap, "%s%s.bmp", PARTS[p].prefix, stem);
    else
        snprintf(buf, cap, "%s%s.bmp", stem, PARTS[p].suffix);
}

/* the civil date of a day number from 1970-01-01 (H. Hinnant's days_from_civil, inverted) */
static void civil(long z, int *y, int *m, int *d)
{
    z += 719468;
    const long era = (z >= 0 ? z : z - 146096) / 146097;
    const long doe = z - era * 146097;
    const long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const long mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yoe + era * 400 + (*m <= 2));
}

long shot_day_number(int day)
{
    long y = day / 10000;
    const long m = day / 100 % 100, d = day % 100;
    y -= m <= 2;
    const long era = (y >= 0 ? y : y - 399) / 400;
    const long yoe = y - era * 400;
    const long doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

void shot_stamp_from_unix(uint64_t secs, char *buf, size_t cap)
{
    int y, m, d;
    civil((long)(secs / 86400u), &y, &m, &d);
    const unsigned s = (unsigned)(secs % 86400u);
    snprintf(buf, cap, "%04d%02d%02d_%02u%02u%02u", y, m, d, s / 3600u, s / 60u % 60u, s % 60u);
}

int shot_day(const char *stamp)
{
    if (!digits(stamp, 8))
        return 0;
    int v = 0;
    for (int i = 0; i < 8; i++)
        v = v * 10 + (stamp[i] - '0');
    return v;
}

int gal_rows_build(const int *days, int n, bool groups, GalRow *rows)
{
    int k = 0, head = -1;
    for (int i = 0; i < n; i++) {
        if (groups && (head < 0 || rows[head].day != days[i])) {
            head = k;
            rows[k++] = (GalRow){true, days[i], i, 0};
        }
        if (head >= 0)
            rows[head].count++;
        rows[k++] = (GalRow){false, days[i], i, 0};
    }
    return k;
}
