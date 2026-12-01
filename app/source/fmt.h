/*
 * Text for sizes, dates and times on the screens, in the language set (i18n.h). Plain C, no
 * libctru: tests/host/test_fmt.c runs it on a PC.
 */
#ifndef FMT_H
#define FMT_H

#include <stddef.h>
#include <stdint.h>

/* 1536 -> "1.5 GB", 900 -> "900 MB" (megabytes in) */
void format_gb(char *buf, size_t cap, uint32_t mb);
/* yyyymmdd_hhmmss -> "Nov 3, 2026 · 17:26" / "03.11.2026 · 17:26" (i18n_date) */
void format_name(char *buf, size_t cap, const char *name);
/* bytes -> "8.4 MB" */
void format_mb1(char *buf, size_t cap, uint32_t bytes);
/* yyyymmdd_hhmmss -> "03.11 · 17:26" / "Nov 3 · 17:26" (the gallery list) */
void format_short(char *buf, size_t cap, const char *name);
/* ms -> "02:05", over an hour "1:02:05" */
void format_clock(char *buf, size_t cap, uint32_t ms);
/* bytes -> "420 KB" under 1 MB, else "1.5 MB" */
void format_size(char *buf, size_t cap, uint64_t bytes);

#endif
