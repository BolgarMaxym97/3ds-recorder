/* app/source/fmt.c: sizes, dates and times as the screens write them. */
#include <stdio.h>
#include <string.h>

#include "fmt.h"
#include "i18n.h"

static int fails;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                        \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)
#define IS(call, want)                                                                                                 \
    do {                                                                                                               \
        call;                                                                                                          \
        if (strcmp(b, want) != 0) {                                                                                    \
            printf("FAIL %s:%d: %s -> \"%s\", want \"%s\"\n", __FILE__, __LINE__, #call, b, want);                    \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)

int main(void)
{
    char b[64];

    i18n_set_lang(LANG_EN);
    IS(format_gb(b, sizeof(b), 900), "900 MB");
    IS(format_gb(b, sizeof(b), 1536), "1.5 GB");
    IS(format_gb(b, sizeof(b), 30 * 1024 + 1023), "30.9 GB");   /* tenths cut, not rounded */
    IS(format_mb1(b, sizeof(b), 8808038), "8.4 MB");
    IS(format_mb1(b, sizeof(b), 0), "0.0 MB");
    IS(format_size(b, sizeof(b), 1), "1 KB");
    IS(format_size(b, sizeof(b), 400 * 1024), "400 KB");
    IS(format_size(b, sizeof(b), 3u << 19), "1.5 MB");
    IS(format_clock(b, sizeof(b), 125000), "02:05");
    IS(format_clock(b, sizeof(b), 3725000), "1:02:05");
    IS(format_name(b, sizeof(b), "20261103_172645"), "Nov 3, 2026 · 17:26");
    IS(format_short(b, sizeof(b), "20261103_172645"), "Nov 3 · 17:26");
    IS(format_name(b, sizeof(b), "00000000_000001"), "No date");
    IS(format_name(b, sizeof(b), "top_0001"), "top_0001");   /* not a time: as it is */
    IS(format_short(b, sizeof(b), "20261303_172645"), "20261303_172645");   /* month 13 */

    i18n_set_lang(LANG_UK);
    IS(format_gb(b, sizeof(b), 1536), "1,5 ГБ");
    IS(format_size(b, sizeof(b), 400 * 1024), "400 КБ");
    IS(format_name(b, sizeof(b), "20261103_172645"), "03.11.2026 · 17:26");
    IS(format_short(b, sizeof(b), "20261103_172645"), "03.11 · 17:26");

    i18n_set_lang(LANG_JA);
    IS(format_name(b, sizeof(b), "20261103_172645"), "2026/11/03 · 17:26");

    /* a short buffer is cut, never overrun */
    char small[4] = "xyz";
    format_clock(small, sizeof(small), 125000);
    CHECK(strlen(small) == 3);

    printf("test_fmt: %s\n", fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
}
