/* codec/include/config_defaults.h + rec_paths.h: the config.ini both the module and the app write
   when it is missing, and the files they share on the SD card. */
#include <stdio.h>
#include <string.h>

#include "config_defaults.h"
#include "hotkey_core.h"
#include "rec_paths.h"

static int fails;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                        \
            fails++;                                                                                                   \
        }                                                                                                              \
    } while (0)

/* the value of key= in the defaults text, "" if missing */
static const char *value(const char *key, char *buf, size_t cap)
{
    char want[32];
    snprintf(want, sizeof(want), "\n%s=", key);
    const char *p = strstr(REC_CONFIG_DEFAULTS, want);
    buf[0] = 0;
    if (!p)
        return buf;
    p += strlen(want);
    size_t n = strcspn(p, "\n");
    if (n >= cap)
        n = cap - 1;
    memcpy(buf, p, n);
    buf[n] = 0;
    return buf;
}

int main(void)
{
    char v[64];
    const char *d = REC_CONFIG_DEFAULTS;

    /* the module writes it with fprintf: no % in it, ever */
    CHECK(strchr(d, '%') == NULL);

    /* every line is a comment or key=value, the text ends with a newline */
    CHECK(d[strlen(d) - 1] == '\n');
    for (const char *line = d; *line;) {
        const size_t n = strcspn(line, "\n");
        CHECK(line[0] == ';' || memchr(line, '=', n) != NULL);
        line += n + 1;
    }

    /* the settings 1.x wrote, the app's own defaults agree (hotkey_core) */
    CHECK(strcmp(value("hotkey", v, sizeof(v)), "R+SELECT") == 0);
    CHECK(strcmp(v, HK_DEFAULT) == 0 && hk_mask(v) != 0);
    CHECK(strcmp(value("fps", v, sizeof(v)), "30") == 0);
    CHECK(strcmp(value("screens", v, sizeof(v)), "both") == 0);
    CHECK(strcmp(value("quality", v, sizeof(v)), "auto") == 0);
    CHECK(strcmp(value("led", v, sizeof(v)), "pulse") == 0);
    CHECK(strcmp(value("audio", v, sizeof(v)), "on") == 0);

    /* the shared files: where 1.x had them */
    CHECK(strcmp(REC_SDMC(REC_PATH_CONFIG), "sdmc:/3ds/recorder/config.ini") == 0);
    CHECK(strcmp(REC_PATH_LOG, "/3ds/recorder/recorder.log") == 0);
    CHECK(strcmp(REC_PATH_RECORDINGS, "/3ds/recorder/recordings") == 0);
    CHECK(strcmp(REC_PATH_SHOTS, "/3ds/recorder/screenshots") == 0);
    CHECK(strcmp(REC_PATH_NEXT, "/3ds/recorder/recordings/.next.tmp") == 0);
    CHECK(strcmp(REC_PATH_REPLAY1, "/3ds/recorder/recordings/.replay1.tmp") == 0);
    CHECK(strcmp(REC_PATH_AUTOSTART, "/3ds/recorder/.autostart") == 0);

    printf("test_config_defaults: %s\n", fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
}
