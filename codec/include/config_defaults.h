/*
 * config.ini as written when it is missing: the module (sysmod LoadConfig) and the app (config.c)
 * write the same text. tests/host/test_config_defaults.c pins it.
 */
#ifndef CONFIG_DEFAULTS_H
#define CONFIG_DEFAULTS_H

#define REC_CONFIG_DEFAULTS                                                                  \
    "; 3DS Recorder settings (read when the recorder starts)\n"                              \
    "; hotkey: buttons joined by +  (A B X Y L R START SELECT UP DOWN LEFT RIGHT)\n"        \
    "hotkey=R+SELECT\n"                                                                      \
    "; fps: 30, 20 or 15 (New 3DS: 60 and 45 too)\n"                                         \
    "fps=30\n"                                                                               \
    "; screens: both, top or bottom\n"                                                       \
    "screens=both\n"                                                                         \
    "; quality: auto or lossless\n"                                                          \
    "quality=auto\n"                                                                         \
    "; led: pulse, solid or off\n"                                                           \
    "led=pulse\n"                                                                            \
    "; audio: on or off\n"                                                                   \
    "audio=on\n"

#endif
