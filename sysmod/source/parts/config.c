/* main.c, part: config.ini.
   Not compiled alone: main.c includes every part in order (one translation unit keeps the
   hot path inlined as before). */

/* ------------------------------------------------------------------ config file */

static u32 KeyByName(const char *n)
{
    static const struct { const char *name; u32 key; } keys[] = {
        { "A", KEY_A }, { "B", KEY_B }, { "X", KEY_X }, { "Y", KEY_Y }, { "L", KEY_L }, { "R", KEY_R },
        { "START", KEY_START }, { "SELECT", KEY_SELECT }, { "UP", KEY_DUP }, { "DOWN", KEY_DDOWN },
        { "LEFT", KEY_DLEFT }, { "RIGHT", KEY_DRIGHT }, { "ZL", KEY_ZL }, { "ZR", KEY_ZR },
    };
    for (u32 i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if (strcasecmp(n, keys[i].name) == 0)
            return keys[i].key;
    return 0;
}

/* Settings the last LoadConfig found in the file (0: an empty config.ini, as a crash of the system
   while the app wrote it left one: then launch on startup is not touched, AutoApply) */
static u32 g_cfgKeys;

static bool IsNew3ds(void);
static void LoadConfig(void)
{
    const ScreenPick pick = g_pick;   /* (a recording that waits to go on keeps its screens) */
    ScreensPick(PICK_NONE);
    g_cfgKeys = 0;
    g_cfg.old30 = REC_OLD30 != 0;
    ledcfg_defaults(g_cfg.ledEv, (int)g_cfg.led);   /* (no file: 1.7's lights) */
    FILE *f = fopen(CONFIG_SD, "r");
    if (!f)
    {
        f = fopen(CONFIG_SD, "w");
        if (f)
        {
            fprintf(f, REC_CONFIG_DEFAULTS);   /* (the app writes the same, config_defaults.h) */
            fclose(f);
            g_cfgKeys = 1;   /* the defaults: launch on startup off, as they say */
        }
        ScreensPick(pick);
        return;
    }
    char line[128];
    bool ledSet[LED_EV_COUNT] = {false};
    LedEvent ledRead[LED_EV_COUNT];
    g_cfg.o3dsCore = -1;   /* a test key: auto again once it is gone from the file */
    g_cfg.audioPollUs = 0;
    g_cfg.axiQos = -1;
    g_cfg.o3dsDual = false;
    g_cfg.topKey = g_cfg.bottomKey = 0;   /* not in the file, or empty: not set */
    while (fgets(line, sizeof(line), f))
    {
        char *p = line;
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p == ';' || *p == '#' || !*p)
            continue;
        char *eq = strchr(p, '=');
        if (!eq)
            continue;
        g_cfgKeys++;
        /* spaces around the key and the value are allowed ("hotkey = R + SELECT"): the value was cut
           at the first one, and that hotkey became R alone */
        for (char *e = eq; e > p && (e[-1] == ' ' || e[-1] == '\t'); e--)
            e[-1] = 0;
        *eq = 0;
        char *v = eq + 1;
        while (*v == ' ' || *v == '\t')
            v++;
        v[strcspn(v, "\r\n;#")] = 0;
        for (size_t l = strlen(v); l && (v[l - 1] == ' ' || v[l - 1] == '\t'); l--)
            v[l - 1] = 0;
        if (strcasecmp(p, "hotkey") == 0 || strcasecmp(p, "replay_hotkey") == 0 || strcasecmp(p, "screenshot_hotkey") == 0 ||
            strcasecmp(p, "hotkey_top") == 0 || strcasecmp(p, "hotkey_bottom") == 0)
        {
            const bool save = strcasecmp(p, "replay_hotkey") == 0, shot = strcasecmp(p, "screenshot_hotkey") == 0;
            u32 mask = 0;
            for (char *tok = strtok(v, "+ \t"); tok; tok = strtok(NULL, "+ \t"))
                mask |= KeyByName(tok);
            /* one button alone would start and stop at every press; ZL / ZR alone are fine (New 3DS:
               games hardly use them, issue #37) */
            if (__builtin_popcount(mask) < ((mask & (KEY_ZL | KEY_ZR)) ? 1 : 2))
                mask = 0;
            /* an Old 3DS has no ZL / ZR (a config.ini from a New 3DS): that hotkey could never be
               pressed, the one before stays (the default) */
            if ((mask & (KEY_ZL | KEY_ZR)) && !IsNew3ds())
            {
                Log("%s with ZL / ZR: none on this console, left out", p);
                mask = 0;
            }
            if (strcasecmp(p, "hotkey_top") == 0)
                g_cfg.topKey = mask;
            else if (strcasecmp(p, "hotkey_bottom") == 0)
                g_cfg.bottomKey = mask;
            else if (mask && shot)
                g_cfg.shotKey = mask;
            else if (mask && save)
                g_cfg.saveKey = mask;
            else if (mask)
                g_cfg.hotkey = mask;
        }
        else if (strcasecmp(p, "replay") == 0)
            g_cfg.replay = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "rec_from_replay") == 0)
            g_cfg.recFromReplay = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "skip_short") == 0)
            g_cfg.skipShort = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "screenshots") == 0)
            g_cfg.shots = strcasecmp(v, "off") != 0;
        else if (strcasecmp(p, "screenshot_screens") == 0)
        {
            g_cfg.shotTop = strcasecmp(v, "bottom") != 0;
            g_cfg.shotBottom = strcasecmp(v, "top") != 0;
        }
        else if (strcasecmp(p, "replay_sec") == 0)
        {
            const u32 r = (u32)atoi(v);
            g_cfg.replaySec = r == 15 || r == 30 || r == 60 || r == 120 || r == 300 ? r : 30;
        }
        else if (strcasecmp(p, "inputs") == 0)
            g_cfg.inputs = strcasecmp(v, "off") != 0;
        else if (strcasecmp(p, "main_screen") == 0)
            g_cfg.mainBottom = strcasecmp(v, "bottom") == 0;
        else if (strcasecmp(p, "autostart") == 0)
            g_cfg.autostart = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "fps") == 0)
        {
            const u32 fps = (u32)atoi(v);
            if (fps == 30 || fps == 20 || fps == 15 || fps == 45 || fps == 60)
                g_cfg.fps = fps;   /* 45 and 60: a New 3DS only (below) */
        }
        else if (strcasecmp(p, "bottom_fps") == 0)
        {
            const u32 b = (u32)atoi(v);
            g_cfg.bottomFps = b == 30 || b == 15 || b == 10 || b == 5 || b == 1 ? b : 0;
        }
        else if (strcasecmp(p, "screens") == 0)
        {
            g_cfg.top = strcasecmp(v, "bottom") != 0;
            g_cfg.bottom = strcasecmp(v, "top") != 0;
        }
        else if (strcasecmp(p, "led") == 0)
            g_cfg.led = strcasecmp(v, "off") == 0 ? 0 : strcasecmp(v, "solid") == 0 ? 1 : 2;
        else if (strcasecmp(p, "audio") == 0)
            g_cfg.audio = strcasecmp(v, "off") != 0;
        else if (strcasecmp(p, "mic") == 0)
            g_cfg.mic = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "mic_gain") == 0)
            g_cfg.micGain = *v >= '0' && *v <= '9' && atoi(v) <= 119 ? (u32)atoi(v) : MIC_GAIN_DEFAULT;
        else if (strcasecmp(p, "huffman") == 0)
            g_cfg.huff = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "intra") == 0)
            g_cfg.intra = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "quality") == 0)
            g_cfg.lossless = strcasecmp(v, "lossless") == 0;
        else if (strcasecmp(p, "c420") == 0)
            g_cfg.c420 = strcasecmp(v, "on") == 0 ? 1 : strcasecmp(v, "off") == 0 ? 0 : -1;
        else if (strcasecmp(p, "codec_arm") == 0)
            g_cfg.codecArm = strcasecmp(v, "on") == 0 ? 1 : strcasecmp(v, "off") == 0 ? 0 : -1;
        else if (strcasecmp(p, "audio_poll_us") == 0)
        {
            const int us = atoi(v);
            g_cfg.audioPollUs = us >= 500 && us <= 5000 ? (u16)us : 0;
        }
        else if (strcasecmp(p, "o3ds_core") == 0)
            g_cfg.o3dsCore = strcmp(v, "0") == 0 ? 0 : strcmp(v, "1") == 0 ? 1 : -1;
        else if (strcasecmp(p, "old30") == 0)
            g_cfg.old30 = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "o3ds_dual") == 0)
            g_cfg.o3dsDual = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "axi_qos") == 0)
            g_cfg.axiQos = *v ? (s32)(strtoul(v, NULL, 16) & 0xFFFFu) : -1;
        else if (strcasecmp(p, "n3ds_test") == 0)
            g_cfg.n3dsTest = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "sd_limit_kb") == 0)
            g_cfg.sdLimitKb = (u32)atoi(v);
        else if (strcasecmp(p, "n3ds_boost") == 0)
            g_cfg.n3dsBoost = strcasecmp(v, "off") != 0;
        else if (strcasecmp(p, "appmem_fix") == 0)
            g_cfg.appMemFix = strcasecmp(v, "off") != 0;
        else if (strcasecmp(p, "ctrpf_capture") == 0)
            g_cfg.ctrpf = strcasecmp(v, "off") != 0;
        else if (strcasecmp(p, "zlzr_in_games") == 0)
            g_cfg.zlzrInGames = strcasecmp(v, "off") != 0;
        else if (strcasecmp(p, "launch_hold") == 0)
            g_cfg.launchHold = strcasecmp(v, "on") == 0 ? 1 : strcasecmp(v, "off") == 0 ? 0 : -1;
        else if (strcasecmp(p, "codec_bench") == 0)
            g_cfg.bench = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "c420h_bench") == 0)
            g_cfg.c420hBench = (u32)strtoul(v, NULL, 10);
        else if (strcasecmp(p, "ab_test") == 0)
            g_cfg.abTest = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "audio_debug") == 0)
            g_cfg.audioDebug = strcasecmp(v, "on") == 0;
        else if (strcasecmp(p, "max_file_mb") == 0)   /* not in the app: a test of the 4 GB split */
        {
            const u32 mb = (u32)atoi(v);
            g_cfg.maxFileMb = mb >= 64 && mb <= REC_MAX_FILE_MB ? mb : REC_MAX_FILE_MB;
        }
        else if (ledcfg_event(p) >= 0)   /* LED Studio: led_rec=on,breathe,ff0000,5,normal */
        {
            const int ev = ledcfg_event(p);
            ledSet[ev] = ledcfg_parse(ev, v, &ledRead[ev]);
        }

    }
    fclose(f);
    /* an event without its own key (or a key that cannot be read) follows led=, as in 1.7 */
    ledcfg_defaults(g_cfg.ledEv, (int)g_cfg.led);
    for (int i = 0; i < LED_EV_COUNT; i++)
        if (ledSet[i])
            g_cfg.ledEv[i] = ledRead[i];
    ledcfg_shot_follows(g_cfg.ledEv, ledSet);
    /* hotkey_top / hotkey_bottom give way to the recording and replay hotkeys (the app does not let
       such a pair in; a config.ini written by hand can hold one) */
    u32 *const one[2] = { &g_cfg.topKey, &g_cfg.bottomKey };
    for (int i = 0; i < 2; i++)
        if (keys_clash(*one[i], g_cfg.hotkey) || keys_clash(*one[i], g_cfg.saveKey) || (i && keys_clash(*one[i], *one[0])))
        {
            Log("%s shares its buttons with another hotkey: left out", i ? "hotkey_bottom" : "hotkey_top");
            *one[i] = 0;
        }
    g_setTop = g_cfg.top;
    g_setBottom = g_cfg.bottom;
    ScreensPick(pick);
    /* An Old 3DS has neither the processor nor the card for more than 30 (a config.ini from a New 3DS) */
    if (g_cfg.fps > 30u && !IsNew3ds())
        g_cfg.fps = 30;
}
