/*
 * Screenshot file names and the Gallery's day groups. No libctru here (tests/host/test_shots.c).
 *
 * Names:
 *   the recorder's    /3ds/recorder/screenshots/20261130_174501.bmp      (both screens, or one)
 *   Rosalina's (Luma) /luma/screenshots/2026-11-30_17-45-01.123_top.bmp  (_bot, _top_right: 3D's right eye)
 *   older Luma        /luma/screenshots/top_0001.bmp                     (bot_, top_right_; no date: the file's time)
 * A Rosalina screenshot is its files with the same stem: one Gallery item.
 */
#ifndef SHOTS_CORE_H
#define SHOTS_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { SHOT_NONE, SHOT_OURS, SHOT_LUMA, SHOT_LUMA_OLD } ShotKind;
typedef enum { SHOT_PART_ALL, SHOT_PART_TOP, SHOT_PART_BOTTOM, SHOT_PART_RIGHT } ShotPart;

typedef struct {
    ShotKind kind;
    ShotPart part;
    char stem[32];    /* the item's name: 20261130_174501.bmp, 2026-11-30_17-45-01.123, 0001 */
    char stamp[16];   /* yyyymmdd_hhmmss; empty for the older Luma names */
} ShotName;

/* SHOT_NONE when the name is none of these (ours only in our folder, `ours`; Luma's in Luma's). */
ShotKind shot_parse(const char *file, bool ours, ShotName *out);
/* A Rosalina item's file for one part ("2026-..._bot.bmp", "bot_0001.bmp") */
void shot_luma_file(ShotKind kind, const char *stem, ShotPart part, char *buf, size_t cap);
/* yyyymmdd_hhmmss of a time in seconds since 1970 (the file's time for the older Luma names) */
void shot_stamp_from_unix(uint64_t secs, char *buf, size_t cap);

/* ------------------------------------------------------------------ day groups */

/* the day of a stamp (yyyymmdd as a number), 0 when it has none */
int shot_day(const char *stamp);
/* days from 1970-01-01 of a yyyymmdd day */
long shot_day_number(int day);

/* A Gallery list row: a day's heading or an item (`item`: an index into the shown items). */
typedef struct {
    bool heading;
    int day;     /* yyyymmdd */
    int item;    /* an item row: which; a heading: its first item */
    int count;   /* a heading: the items under it */
} GalRow;

/* The rows for `n` shown items, newest first, `days[i]` each one's day: with headings (`groups`),
   or the items only. Returns the rows written (at most 2 n). */
int gal_rows_build(const int *days, int n, bool groups, GalRow *rows);

#endif
