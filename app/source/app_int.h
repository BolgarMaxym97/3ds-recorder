/*
 * Inside the app's screens (app.c and scr_*.c): what more than one of them uses. Not for other modules (app.h).
 * A file that uses APP_VERSION, APP_CHANNEL, STATS_URL or UPDATE_KEY goes into app/Makefile's rebuild list
 * (make does not follow CFLAGS: the panel showed an old version once).
 */
#ifndef APP_INT_H
#define APP_INT_H

#include "app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "../../sysmod/source/shared.h"
#include "gallery.h"
#include "i18n.h"
#include "lid.h"
#include "player.h"
#include "sdtest.h"
#include "prepare.h"
#include "hotkey_core.h"
#include "qrcodegen.h"
#include "server.h"
#include "shots_core.h"
#include "stats.h"
#include "ui.h"
#include "support.h"
#include "update.h"

#include "fmt.h"

typedef struct {
    float x, y, w, h;
} Rect;

/* blocking actions, run by the worker thread (run_pending) */
enum { ACT_NONE, ACT_START, ACT_STOP, ACT_UNINSTALL, ACT_CONFIG };

#define LED_SAVE_FRAMES 45   /* LED Studio saves this long after the last change (led_flush) */

/* Common */
static const Rect BACK_BTN = {12, 10, 22, 22};

/* Settings: the groups (SCR_SETTINGS), each one's rows (SCR_SETGROUP), the language list (SCR_LANG) */
enum { ROW_FPS, ROW_SCREENS, ROW_BOTTOM_FPS, ROW_QUALITY, ROW_SOUND, ROW_HOTKEY, ROW_LED, ROW_AUTOSTART, ROW_CONVERT,
       ROW_LID, ROW_STATS, ROW_UNINSTALL, ROW_MAIN_SCREEN, ROW_REPLAY_LEN, ROW_INPUTS, ROW_MP4_INPUTS, ROW_SDTEST, ROW_UPDATES,
       ROW_REPLAY, ROW_REPLAY_HOTKEY, ROW_SHOTS, ROW_SHOT_HOTKEY, ROW_SHOT_SCREENS, ROW_GAL_DAYS, ROW_REC_FROM_REPLAY,
       ROW_MIC, ROW_MIC_ON, ROW_MIC_VOL, ROW_GAME_VOL, ROW_MIC_FILTER, ROW_ADVANCED, ROW_PREP_SD, ROW_SKIP_SHORT, ROW_COUNT };
/* Redesign 2.0: a page per mode (the gear on its Home card opens the same page), LED, App, Language */
/* GRP_MIC: Recording → Microphone, a page under a row (not on the groups' list) */
enum { GRP_RECORDING, GRP_REPLAY, GRP_SHOTS, GRP_LEDS, GRP_APP, GRP_LANG, GRP_COUNT, GRP_MIC = GRP_COUNT, GRP_ADVANCED, GRP_PAGES };
#ifdef UI_TOUR
void gal_tour_marks(int n);
#endif
#define GROUP_MAX 11

static const int GROUP_N[GRP_PAGES] = {11, 4, 3, 0, 9, 0, 4, 1};   /* (LED: its own screen, LED Studio; Language: a list) */

static const Rect SET_BACK = {10, 6, 21, 21};

/* the hotkey screen's rows (App.hkStep) */
enum { HK_STEP_REC, HK_STEP_REPLAY, HK_STEP_SHOT, HK_STEP_TOP, HK_STEP_BOTTOM, HK_STEPS };

/* Help topics: 10 fill the list (y 34-238). With more (the support topic) the rows get a little
   tighter so 10 and a half show: the cut row says there is more below. The list scrolls by pixels. */
#define HELP_TOPICS 13

/* Home focus: 0 the Recorder card (its switch, or Stop while recording), 5 the Replay card (its
   switch), 6 / 7 their gears, 1-3 Gallery / Help / Settings, 8 the update bar, 9 / 10 the
   Screenshots card and its gear. */
enum { FOCUS_REPLAY = 5, FOCUS_REC_GEAR, FOCUS_REPLAY_GEAR, FOCUS_FOOT, FOCUS_SHOT, FOCUS_SHOT_GEAR };

#define GUIDE_PAGES 4

/* The Gallery's filter (◀ ▶, or a tap on its chips): all, the recordings, the Replay clips, the
   screenshots (ours and Rosalina's, 2.1). The rows show the items it lets through; a->galSel stays an
   index into the whole list. Items not read yet count as recordings. */
enum { GF_ALL, GF_REC, GF_CLIPS, GF_SHOTS, GF_COUNT };

/* The selected screenshot at full size: the top screen on the top one, the bottom on the bottom,
   nothing drawn over them once the keys have faded (2 s). It shows the Gallery's preview (the same
   textures, gallery.c decodes both screens); ◀ ▶ or a tap on a side: the next screenshot of the list. */
#define SHOT_HINT_FRAMES 120

/* The converter for a computer (web/, GitHub Pages): a .r3d from the SD card into an MP4 in the
   browser. Shown as a code to scan where a recording leaves the console without Wi-Fi. */
#define CONVERTER_URL "https://bolgarmaxym97.github.io/3ds-recorder/"

static const Str LED_EV_NAME[LED_EV_COUNT] = {S_LED_EV_READY, S_LED_EV_REC, S_LED_EV_REPLAY, S_LED_EV_SAVED, S_LED_EV_ERROR, S_LED_EV_SHOT};

/* Each event's light: on / off, colour, pattern, brightness, speed (the breath only), as led_*
   keys the module reads (REC_CMD_RELOAD). Without them it lights as 1.7 did from led=. */
enum { LF_PRESET, LF_EVENT, LF_ON, LF_COLOR, LF_PATTERN, LF_BRIGHT, LF_SPEED, LF_COUNT };

/* app.c */
extern LightLock g_infoLock;
extern volatile bool g_infoHold;
extern u16 *g_lastThumb;
extern char g_lastName[48];
extern bool g_lastOk;
extern u32 g_lastSeq, g_lastSeen;
extern C3D_Tex g_lastTex;
extern bool g_lastTexOk;
#ifdef UI_TOUR
extern bool g_tourFake;
extern bool g_tourFreeze;
extern RecStatus g_tourSt;
#endif
void app_config_load(App *a);
void refresh(App *a, bool files);
void say(App *a, const char *text);
void go(App *a, Screen s, int focus);
void tell_system_stop(App *a);

/* widgets.c */
bool hit(Rect r, const Input *in);
void focus_ring(Rect r, float radius);
void stat_card(float x, float y, float w, const char *label, const char *value, const char *sub);
void button(Rect r, const char *label, int style, bool focused);
void check_row(float y, bool ok, bool bad, const char *label, const char *value);
void navbar(const char *title);
const char *fit_text(const char *s, float w, float px, FontWeight weight);
void upload(C3D_Tex *tex, const u16 *px, size_t bytes);
void frame_box(float x, float y, float w, float h, C3D_Tex *tex, float srcW, bool ready, bool failed);
float btn_line(float x, float y, float w, float px, u32 color, const char *fmt, const char *key);
void qr_modules(const u8 *qr, float x, float y, float box, float inset);

/* scr_home.c */
void panel_activate(App *a, int tile);
void toggle_shots(App *a);
void toggle_replay(App *a);
void update_panel(App *a, const Input *in);
void update_firstrun(App *a, const Input *in);
void open_guide(App *a, Screen after);
void update_guide(App *a, const Input *in);
u32 mb_per_min(const App *a);
bool clips_text(char *buf, size_t cap);
void draw_panel_top(App *a);
void draw_firstrun_top(App *a);
void draw_guide_top(App *a);
void draw_guide_bottom(App *a);
void draw_panel_bottom(App *a);
void draw_firstrun_bottom(App *a);

/* scr_settings.c */
u32 replay_need_mb(int sec);
Rect set_row(int i);
void save_video_setting(App *a, const char *key, const char *value);
void apply_setting(App *a, const char *key, const char *value);
void apply_settings(App *a, const char *const *keys, const char *const *values, int n);
const char *replay_len_label(int sec, char *buf, size_t cap);
void open_group_at(App *a, int group, int row);
void update_settings(App *a, const Input *in);
void update_setgroup(App *a, const Input *in);
void draw_settings_top(App *a);
void settings_header(const char *title);
void draw_settings_bottom(App *a);
void draw_setgroup_bottom(App *a);

/* scr_lang.c */
void lang_scroll_to(int lang);
void apply_language(App *a);
void next_language(App *a);
void open_languages(App *a, Screen back, int backFocus);
void update_lang(App *a, const Input *in);
const char *language_label(void);
void draw_lang_top(App *a);
void draw_lang_bottom(App *a);

/* scr_help.c */
extern float g_helpScroll;
void open_help(App *a, Screen back);
void help_scroll_to(int topic);
void update_help(App *a, const Input *in);
void draw_url_qr(const char *url, float x, float y, float box);
void draw_help_top(App *a);
void draw_help_bottom(App *a);

/* scr_hotkey.c */
float hk_chips_width(u32 m);
float hk_chips(float x, float y, u32 m, u32 color);
float hk_line(float x, float y, float px, u32 color, const char *fmt, u32 m1, u32 m2, bool draw);
void open_hotkey(App *a, int step);
void hotkey_listen(App *a, int step);
void update_hotkey(App *a, const Input *in);
void draw_hotkey_top(App *a);
void draw_hotkey_bottom(App *a);

/* scr_sdtest.c */
extern SdTestResult g_sdt;
void open_sdtest(App *a);
void update_sdtest(App *a, const Input *in);
void draw_sdtest_top(App *a);
void draw_sdtest_bottom(App *a);

/* scr_update.c */
bool update_shown(void);
void update_update(App *a, const Input *in);
void update_uninstall(App *a, const Input *in);
void draw_uninstall_top(App *a);
void draw_update_top(App *a);
void draw_uninstalled_top(App *a);
void draw_uninstall_bottom(App *a);
void draw_update_bottom(App *a);
void draw_uninstalled_bottom(App *a);

/* scr_gallery.c */
void open_gallery(App *a, const char *select);
void update_gallery(App *a, const Input *in);
void open_shot(App *a);
void update_shot(App *a, const Input *in);
void draw_shot_screen(App *a, int screen);
void draw_gallery_top(App *a);
void draw_gallery_bottom(App *a);

/* scr_player.c */
extern bool g_plInputs;
void open_player(App *a, const GalItem *it);
void close_player(App *a);
void update_player(App *a, const Input *in);
void draw_player_top(App *a);
void draw_player_bottom(App *a);

/* scr_phone.c */
void open_phone(App *a, const char *name);
void open_phone_shot(App *a, const GalItem *it);
void close_phone(App *a);
void update_phone(App *a, const Input *in);
void draw_phone_top(App *a);
void draw_phone_bottom(App *a);

/* scr_led.c */
int led_preset_now(const App *a);
void led_flush(App *a);
void open_led(App *a);
void update_led(App *a, const Input *in);
u32 led_now(const LedEvent *e, u32 frame);
void draw_led_top(App *a);
void draw_led_bottom(App *a);

#endif
