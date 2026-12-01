/* Text for sizes, dates and times. */
#include "fmt.h"

#include <stdio.h>
#include <string.h>

#include "i18n.h"

void format_gb(char *buf, size_t cap, uint32_t mb)
{
    if (mb >= 1024)
        snprintf(buf, cap, "%lu%c%lu %s", (unsigned long)(mb / 1024), i18n_decimal(), (unsigned long)(mb % 1024 * 10 / 1024), T(S_GB));
    else
        snprintf(buf, cap, "%lu %s", (unsigned long)mb, T(S_MB));
}

/* yyyymmdd_hhmmss -> "Nov 3, 2026 · 17:26" / "03.11.2026 · 17:26" (i18n_date) */
void format_name(char *buf, size_t cap, const char *name)
{
    int y = 0, mo = 0, d = 0, h = 0, mi = 0;
    char date[24];
    if (strncmp(name, "00000000_", 9) == 0) /* an older Luma screenshot the card gave no time for */
        snprintf(buf, cap, "%s", T(S_GAL_NO_DATE));
    else if (sscanf(name, "%4d%2d%2d_%2d%2d", &y, &mo, &d, &h, &mi) != 5 || mo < 1 || mo > 12)
        snprintf(buf, cap, "%s", name);
    else
        snprintf(buf, cap, "%s · %02d:%02d", i18n_date(y, mo, d, true, date, sizeof(date)), h, mi);
}

/* "8.4 MB" */
void format_mb1(char *buf, size_t cap, uint32_t bytes)
{
    const uint32_t tenths = (uint32_t)(((uint64_t)bytes * 10 + 512 * 1024) / (1024 * 1024));
    snprintf(buf, cap, "%lu%c%lu %s", (unsigned long)(tenths / 10), i18n_decimal(), (unsigned long)(tenths % 10), T(S_MB));
}

/* yyyymmdd_hhmmss -> "03.11 · 17:26" / "Nov 3 · 17:26" (the gallery list) */
void format_short(char *buf, size_t cap, const char *name)
{
    int y = 0, mo = 0, d = 0, h = 0, mi = 0;
    char date[24];
    if (strncmp(name, "00000000_", 9) == 0)
        snprintf(buf, cap, "%s", T(S_GAL_NO_DATE));
    else if (sscanf(name, "%4d%2d%2d_%2d%2d", &y, &mo, &d, &h, &mi) != 5 || mo < 1 || mo > 12)
        snprintf(buf, cap, "%s", name);
    else
        snprintf(buf, cap, "%s · %02d:%02d", i18n_date(y, mo, d, false, date, sizeof(date)), h, mi);
}

void format_clock(char *buf, size_t cap, uint32_t ms)
{
    const uint32_t t = ms / 1000;
    if (t >= 3600)
        snprintf(buf, cap, "%lu:%02lu:%02lu", (unsigned long)(t / 3600), (unsigned long)(t / 60 % 60), (unsigned long)(t % 60));
    else
        snprintf(buf, cap, "%02lu:%02lu", (unsigned long)(t / 60), (unsigned long)(t % 60));
}

/* a size in KB under 1 MB (a screenshot: 0.3-0.5 MB) */
void format_size(char *buf, size_t cap, uint64_t bytes)
{
    if (bytes < (1u << 20))
        snprintf(buf, cap, "%lu %s", (unsigned long)((bytes + 1023) >> 10), T(S_KB));
    else
        snprintf(buf, cap, "%lu%c%lu %s", (unsigned long)(bytes >> 20), i18n_decimal(), (unsigned long)((bytes >> 20) ? (bytes % (1u << 20)) * 10 >> 20 : 0), T(S_MB));
}
