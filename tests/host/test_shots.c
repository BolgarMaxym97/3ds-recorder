/* app/source/shots_core.c: screenshot names (ours, Rosalina's new and older ones) and the
   Gallery's day groups. */
#include "shots_core.h"

#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                        \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)

int main(void)
{
    ShotName s;
    char buf[64];

    CHECK(shot_parse("20261130_174501.bmp", true, &s) == SHOT_OURS && strcmp(s.stem, "20261130_174501.bmp") == 0 &&
          strcmp(s.stamp, "20261130_174501") == 0);
    CHECK(shot_parse("20261130_174501.BMP", true, &s) == SHOT_OURS);
    CHECK(shot_parse("20261130_174501.r3d", true, &s) == SHOT_NONE);
    CHECK(shot_parse("2026113_174501.bmp", true, &s) == SHOT_NONE);
    CHECK(shot_parse("2026-11-30_17-45-01.123_top.bmp", true, &s) == SHOT_NONE); /* not in our folder */

    CHECK(shot_parse("2026-11-30_17-45-01.123_top.bmp", false, &s) == SHOT_LUMA && s.part == SHOT_PART_TOP &&
          strcmp(s.stem, "2026-11-30_17-45-01.123") == 0 && strcmp(s.stamp, "20261130_174501") == 0);
    CHECK(shot_parse("2026-11-30_17-45-01.123_bot.bmp", false, &s) == SHOT_LUMA && s.part == SHOT_PART_BOTTOM);
    CHECK(shot_parse("2026-11-30_17-45-01.123_top_right.bmp", false, &s) == SHOT_LUMA && s.part == SHOT_PART_RIGHT &&
          strcmp(s.stem, "2026-11-30_17-45-01.123") == 0);
    CHECK(shot_parse("top_0001.bmp", false, &s) == SHOT_LUMA_OLD && s.part == SHOT_PART_TOP && strcmp(s.stem, "0001") == 0 &&
          !s.stamp[0]);
    CHECK(shot_parse("bot_0012.bmp", false, &s) == SHOT_LUMA_OLD && s.part == SHOT_PART_BOTTOM);
    CHECK(shot_parse("top_right_0012.bmp", false, &s) == SHOT_LUMA_OLD && s.part == SHOT_PART_RIGHT &&
          strcmp(s.stem, "0012") == 0);
    CHECK(shot_parse("holiday.bmp", false, &s) == SHOT_NONE);
    CHECK(shot_parse("top_.bmp", false, &s) == SHOT_NONE);
    CHECK(shot_parse("2026-11-30_17-45-01.123_top.png", false, &s) == SHOT_NONE);

    shot_luma_file(SHOT_LUMA, "2026-11-30_17-45-01.123", SHOT_PART_BOTTOM, buf, sizeof(buf));
    CHECK(strcmp(buf, "2026-11-30_17-45-01.123_bot.bmp") == 0);
    shot_luma_file(SHOT_LUMA_OLD, "0001", SHOT_PART_RIGHT, buf, sizeof(buf));
    CHECK(strcmp(buf, "top_right_0001.bmp") == 0);

    shot_stamp_from_unix(0, buf, sizeof(buf));
    CHECK(strcmp(buf, "19700101_000000") == 0);
    shot_stamp_from_unix(1796060701ull, buf, sizeof(buf)); /* 2026-11-30 17:45:01 UTC */
    CHECK(strcmp(buf, "20261130_174501") == 0);

    CHECK(shot_day("20261130_174501") == 20261130 && shot_day("") == 0);
    CHECK(shot_day_number(19700101) == 0 && shot_day_number(20261130) - shot_day_number(20261129) == 1);
    CHECK(shot_day_number(20260301) - shot_day_number(20260228) == 1);
    CHECK(shot_day_number(20240301) - shot_day_number(20240228) == 2); /* a leap year */

    /* rows: newest first, a heading where the day changes */
    const int days[5] = {20261130, 20261130, 20261129, 20261101, 20261101};
    GalRow rows[10];
    int n = gal_rows_build(days, 5, true, rows);
    CHECK(n == 8);
    CHECK(rows[0].heading && rows[0].day == 20261130 && rows[0].count == 2 && rows[0].item == 0);
    CHECK(!rows[1].heading && rows[1].item == 0 && !rows[2].heading && rows[2].item == 1);
    CHECK(rows[3].heading && rows[3].count == 1 && rows[5].heading && rows[5].count == 2 && rows[7].item == 4);
    n = gal_rows_build(days, 5, false, rows);
    CHECK(n == 5 && !rows[0].heading && rows[4].item == 4);
    CHECK(gal_rows_build(days, 0, true, rows) == 0);

    if (fails) {
        printf("test_shots: %d failed\n", fails);
        return 1;
    }
    printf("test_shots: ok\n");
    return 0;
}
