/* Pause menu, toasts and frame-rate counter (see ui.h).
 *
 * The menu: a slanted steel strip down the left with the big PAUSE, the sections and a picture drawn into the
 * strip in its own colours, and the chosen section's settings in a slanted panel on the right. Save states have a
 * page of their own (8 cards with pictures). The same design as ReFury's menu (its 0.1.9 and 0.1.10: D:\Recomp
 * Shared\TRACKER.md, 3b), in two steps: up / down choose a section on the left while its page shows dimmed, A goes
 * in (the page lights up), B comes back. RESUME and QUIT have no page. Peek (hold Y / P) fades the menu away to
 * the paused game; the Screen filter row shows a preview card; Menu mouse lets the mouse work it all. */
#include "ui.h"
#include "settings.h"
#include "game.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---------------------------------------------------------------- palette */
#define COL_GOLD        MENU_ACCENT
#define COL_TEXT        0xF2F3F7FFu
#define COL_TEXT_DIM    0x9AA0AEFFu
#define COL_TEXT_OFF    0x5C6170FFu
#define COL_PANEL_TOP   0x1B1D27F2u
#define COL_PANEL_BOT   0x0E0F15F4u
#define COL_LINE        0xFFFFFF16u
#define COL_RED         0xE5675FFFu
#define GOLD_A(a)       ((MENU_ACCENT & 0xFFFFFF00u) | (a))   /* the accent with this alpha (0x00-0xFF) */

static uint32_t fade(uint32_t c, float a) {
    uint32_t al = (uint32_t)((float)(c & 0xFF) * (a < 0 ? 0 : a > 1 ? 1 : a) + 0.5f);
    return (c & 0xFFFFFF00u) | al;
}
static uint32_t mix(uint32_t a, uint32_t b, float t) {
    uint32_t r = 0;
    for (int s = 0; s < 32; s += 8) {
        float x = (float)((a >> s) & 0xFF), y = (float)((b >> s) & 0xFF);
        r |= (uint32_t)(x + (y - x) * t + 0.5f) << s;
    }
    return r;
}
static float ease_out(float t) { t = t < 0 ? 0 : t > 1 ? 1 : t; return 1 - (1 - t) * (1 - t) * (1 - t); }
static float approach(float cur, float target, float dt, float speed) {
    float k = 1 - expf(-speed * dt);
    return cur + (target - cur) * k;
}
static float maxf(float a, float b) { return a > b ? a : b; }
static float minf(float a, float b) { return a < b ? a : b; }

/* ---------------------------------------------------------------- menu model */
enum { IT_CHOICE, IT_TOGGLE, IT_SLIDER, IT_ACTION, IT_INFO, IT_BINDING, IT_TEXT };

typedef struct {
    int type;
    const char *label;
    const char *help;
    int (*get)(void);
    void (*set)(int);
    const char *const *choices;
    int nchoices;
    int lo, hi, step;            /* slider */
    void (*action)(void);
    int binding;                 /* MAP_* (pad.h) for the game's buttons; UI_BIND_SS + SS_* for the save state buttons */
    int (*enabled)(void);
    const char *(*info)(void);
    int (*dyn_count)(void);          /* choices that depend on the PC (monitors, graphics cards) */
    const char *(*dyn_name)(int);
    const char *(*text_get)(void);   /* IT_TEXT: a line the player types */
    void (*text_set)(const char *);
    int (*visible)(void);            /* rows that are only there some of the time (the Controls page's two views) */
    int preview;                     /* the preview card shows the paused game with this row's value (Screen filter) */
} Item;

static const UiHost *H;

/* settings accessors */
#define ACCESS(name, field) \
    static int get_##name(void) { return g_settings.field; } \
    static void set_##name(int v) { g_settings.field = v; if (H) H->settings_changed(); }
ACCESS(display_mode, display_mode)
ACCESS(window_size, window_size)
ACCESS(monitor, monitor)
ACCESS(aspect, aspect)
ACCESS(wide_hud, wide_hud)
ACCESS(wide_sides, wide_sides)
static int widescreen_on(void) { return g_settings.aspect == ASPECT_WIDE; }
/* window sizes: 640x480 steps, or 16:9 at the same heights in widescreen */
static int count_winsizes(void) { return 5; }
static const char *name_winsize(int i) {
    static const int h[5] = {480, 720, 960, 1200, 1440};
    static char b[24];
    if (i < 0 || i > 4) return "";
    int w = g_settings.aspect == ASPECT_WIDE ? (h[i] * 16 / 9 + 1) & ~1 : h[i] * 4 / 3;
    snprintf(b, sizeof b, "%d\xC3\x97%d", w, h[i]);
    return b;
}
ACCESS(quality, quality)
ACCESS(filter, filter)
ACCESS(gpu, gpu)
ACCESS(fps, show_fps)
ACCESS(volume, volume)
ACCESS(mute, mute)
ACCESS(unlock, unlock_all)
ACCESS(uncensored, uncensored)
ACCESS(bg_sound, bg_sound)
ACCESS(bg_pause, bg_pause)
ACCESS(menu_mouse, menu_mouse)
ACCESS(menu_game_buttons, menu_game_buttons)
static int g_focus;             /* two-step menu: 0 choosing a section on the left, 1 inside its page */
static int get_menu_style(void) { return g_settings.menu_style; }
static void set_menu_style(int v) { g_settings.menu_style = v; g_focus = 1; if (H) H->settings_changed(); }
/* Sound output: Automatic (Windows' default) or one of the PC's devices, kept by its name */
static int count_audio_devs(void) { return 1 + H->audio_device_count(); }
static const char *name_audio_dev(int i) { return i == 0 ? "Automatic" : H->audio_device_name(i - 1); }
static int get_audio_dev(void) {
    if (!g_settings.audio_device[0]) return 0;
    for (int i = 0, n = H->audio_device_count(); i < n; i++) if (!strcmp(H->audio_device_name(i), g_settings.audio_device)) return i + 1;
    return 0;                       /* (not plugged in: Automatic is what plays) */
}
static void set_audio_dev(int v) {
    snprintf(g_settings.audio_device, sizeof g_settings.audio_device, "%s", v <= 0 ? "" : H->audio_device_name(v - 1));
    H->settings_changed();
}
static int get_pictures(void) { return g_settings.menu_pictures; }
static void set_pictures(int v) { g_settings.menu_pictures = v; if (H) H->settings_changed(); uip_art_next(); }
static int get_graphics(void) { return g_settings.enhanced ? 0 : 1; }
static void set_graphics(int v) { g_settings.enhanced = v == 0; H->settings_changed(); }
static int get_textures(void) { return g_settings.perspective ? 0 : 1; }
static void set_textures(int v) { g_settings.perspective = v == 0; H->settings_changed(); }
static int enhanced_on(void) { return g_settings.enhanced; }
static int windowed(void) { return g_settings.display_mode == DISPLAY_WINDOW; }
static int get_deadzone(void) { return H->get_deadzone(); }
static void set_deadzone(int v) { H->set_deadzone(v); }

/* The Controls page shows one group at a time: the game's buttons, or the save state buttons. */
static int g_ctl_view;
static int get_view(void) { return g_ctl_view; }
static void set_view(int v) { g_ctl_view = v; }
static int view_game(void) { return g_ctl_view == 0; }
static int view_ss(void) { return g_ctl_view == 1; }
static int view_kb1(void) { return g_ctl_view == 2; }
static int view_kb2(void) { return g_ctl_view == 3; }
/* the save state buttons' hold button (pad.h SRC_*: Back, Start, left stick click, right stick click) */
static const int k_hold_src[] = {6, 5, 7, 8};
static int get_ss_hold(void) { int h = H->get_ss_hold(); for (int i = 0; i < 4; i++) if (k_hold_src[i] == h) return i; return 0; }
static void set_ss_hold(int v) { H->set_ss_hold(k_hold_src[v & 3]); }

/* arcade settings live in the board's EEPROM (src/game/arcade_settings.c) */
#define ARCADE(name, which) \
    static int get_##name(void) { return arcade_setting_get(which); } \
    static void set_##name(int v) { arcade_setting_set(which, v); }
ARCADE(free_play, AS_FREE_PLAY)
ARCADE(difficulty, AS_DIFFICULTY)
ARCADE(damage, AS_DAMAGE)
ARCADE(timer, AS_TIMER)
ARCADE(fights_1p, AS_FIGHTS_1P)
ARCADE(fights_vs, AS_FIGHTS_VS)
ARCADE(change_cont, AS_CHANGE_CONTINUE)
ARCADE(change_vs, AS_CHANGE_VS)
ARCADE(attract_music, AS_ATTRACT_MUSIC)
ARCADE(event_mode, AS_EVENT_MODE)

static const char *const k_mode[] = {"Window", "Borderless full screen", "Exclusive full screen"};
static const char *const k_aspect[] = {"Arcade 4:3", "Stretch to fill", "4:3, whole-number scale", "Widescreen"};
static const char *const k_wide_hud[] = {"Screen edges", "Arcade position"};
static const char *const k_wide_sides[] = {"Black", "Blurred picture"};
static const char *const k_graphics[] = {"Enhanced", "Original arcade"};
static const char *const k_quality[] = {"Auto (keeps 60 fps)", "Performance  2\xC3\x97", "Balanced  3\xC3\x97",
                                        "High  4\xC3\x97", "Ultra  6\xC3\x97", "Extreme  8\xC3\x97"};
static const char *const k_tex[] = {"Perspective-correct", "Original (PS1 warping)"};
static const char *const k_filter[] = {"Sharp", "Smooth", "Scanlines", "CRT", "CRT (curved)"};
static const char *const k_pictures[] = {"Game art", "Fan art", "Original", "Mixed"};
static const char *const k_levels8[] = {"1  Lowest", "2", "3", "4", "5", "6", "7", "8  Highest"};
static const char *const k_timer[] = {"Slowest", "Normal", "Fast", "Fastest"};
static const char *const k_fights[] = {"1", "2", "3", "4", "5"};
static const char *const k_delay[] = {"0 frames", "1 frame", "2 frames (default)", "3 frames", "4 frames",
                                      "5 frames", "6 frames", "7 frames", "8 frames"};
static const char *const k_view[] = {"Controller", "Save states", "Keyboard, player 1", "Keyboard, player 2"};
static const char *const k_hold[] = {"Back", "Start", "Left stick click", "Right stick click"};
static const char *const k_menu_style[] = {"Two steps", "Quick", "Tabs"};

/* Online play (pc/netplay.c). While an online game runs, everything that changes how the game itself behaves
 * (the Game page, the operator menu) is the host's and fixed for the session, so those rows are switched off. */
ACCESS(online_delay, online_delay)
static int online(void) { return H && H->online_active && H->online_active(); }
static int offline(void) { return !online(); }
static int can_join(void) { return offline() && g_settings.online_address[0]; }
static const char *get_address(void) { return g_settings.online_address; }
static void set_address(const char *t) {
    snprintf(g_settings.online_address, sizeof g_settings.online_address, "%s", t);
    if (H) H->settings_changed();
}
static const char *info_online(void) { return H->online_status(); }
static const char *info_local(void) { return H->local_address(); }
static void act_host(void) { H->online_host(); }
static void act_join(void) { H->online_join(); }
static void act_leave(void) { H->online_leave(); }

static void act_operator(void) { H->operator_menu(); }
static void act_reset_binds(void) { H->reset_bindings(); ui_toast("Buttons restored to the defaults"); }
static void act_reset_keys(void) { H->reset_keys(view_kb2()); ui_toast("Keys restored to the defaults"); }
static const char *info_controllers(void) { return ""; }    /* drawn as two status badges */

/* lists that depend on the PC (monitors, graphics cards) */
static int count_monitors(void) { return 1 + H->monitor_count(); }
static const char *name_monitor(int i) { return i == 0 ? "Automatic" : H->monitor_name(i - 1); }
static int count_gpus(void) { return 1 + H->gpu_count(); }
static const char *name_gpu(int i) { return i == 0 ? "Automatic (fastest)" : H->gpu_name(i - 1); }

#define NCH(arr) (int)(sizeof arr / sizeof arr[0])
#define CHOICE(lbl, hlp, g, s, arr, en) {.type = IT_CHOICE, .label = lbl, .help = hlp, .get = g, .set = s, .choices = arr, .nchoices = NCH(arr), .enabled = en}
#define CHOICEV(lbl, hlp, g, s, arr, vis) {.type = IT_CHOICE, .label = lbl, .help = hlp, .get = g, .set = s, .choices = arr, .nchoices = NCH(arr), .visible = vis}
#define DCHOICE(lbl, hlp, g, s, cnt, nm, en) {.type = IT_CHOICE, .label = lbl, .help = hlp, .get = g, .set = s, .enabled = en, .dyn_count = cnt, .dyn_name = nm}
#define TOGGLE(lbl, hlp, g, s) {.type = IT_TOGGLE, .label = lbl, .help = hlp, .get = g, .set = s, .hi = 1, .step = 1}
#define TOGGLE_EN(lbl, hlp, g, s, en) {.type = IT_TOGGLE, .label = lbl, .help = hlp, .get = g, .set = s, .hi = 1, .step = 1, .enabled = en}
#define SLIDER(lbl, hlp, g, s, l, h, st) {.type = IT_SLIDER, .label = lbl, .help = hlp, .get = g, .set = s, .lo = l, .hi = h, .step = st}
#define SLIDERV(lbl, hlp, g, s, l, h, st, vis) {.type = IT_SLIDER, .label = lbl, .help = hlp, .get = g, .set = s, .lo = l, .hi = h, .step = st, .visible = vis}
#define ACTION(lbl, hlp, fn) {.type = IT_ACTION, .label = lbl, .help = hlp, .action = fn}
#define ACTION_EN(lbl, hlp, fn, en) {.type = IT_ACTION, .label = lbl, .help = hlp, .action = fn, .enabled = en}
#define ACTIONV(lbl, hlp, fn, vis) {.type = IT_ACTION, .label = lbl, .help = hlp, .action = fn, .visible = vis}
#define BINDV(lbl, hlp, n, vis) {.type = IT_BINDING, .label = lbl, .help = hlp, .binding = n, .visible = vis}
#define CHOICEP(lbl, hlp, g, s, arr) {.type = IT_CHOICE, .label = lbl, .help = hlp, .get = g, .set = s, .choices = arr, .nchoices = NCH(arr), .preview = 1}
#define INFO(lbl, hlp, fn) {.type = IT_INFO, .label = lbl, .help = hlp, .info = fn}
#define TEXT(lbl, hlp, g, s, en) {.type = IT_TEXT, .label = lbl, .help = hlp, .enabled = en, .text_get = g, .text_set = s}

static const Item k_picture[] = {
    CHOICE("Display mode", "Borderless keeps alt-tab instant. Exclusive takes over the monitor. Alt+Enter / F11 also switch.", get_display_mode, set_display_mode, k_mode, NULL),
    DCHOICE("Window size", "Size of the window when not in full screen.", get_window_size, set_window_size, count_winsizes, name_winsize, windowed),
    DCHOICE("Monitor", "Which display to use for full screen (and to place the window on).", get_monitor, set_monitor, count_monitors, name_monitor, NULL),
    CHOICE("Picture shape", "The arcade monitor was 4:3. Whole-number scaling keeps every scanline the same height. Widescreen shows more of the stage at the sides in fights (needs Enhanced graphics).", get_aspect, set_aspect, k_aspect, NULL),
    CHOICEV("Health bars", "Where the health bars, timer and names go in widescreen fights. Screen edges: out at the sides of the wide picture. Arcade position: where the arcade had them, nearer the middle.", get_wide_hud, set_wide_hud, k_wide_hud, widescreen_on),
    CHOICEV("Sides on 4:3 screens", "The title, select, versus and other screens the arcade only drew for 4:3 stay 4:3 in the middle. Black: plain black sides. Blurred picture: a dark, blurred copy of the screen fills the sides.", get_wide_sides, set_wide_sides, k_wide_sides, widescreen_on),
    CHOICE("Graphics", "Enhanced redraws the 3D on your graphics card at high resolution. F9 switches while playing.", get_graphics, set_graphics, k_graphics, NULL),
    CHOICE("Quality", "Auto picks the sharpest setting your PC can hold at 60 fps and steps down if it ever can't.", get_quality, set_quality, k_quality, enhanced_on),
    CHOICE("3D textures", "Perspective-correct removes the warping textures had on the original hardware.", get_textures, set_textures, k_tex, enhanced_on),
    CHOICEP("Screen filter", "Sharp, smooth, simple scanlines, or the look of an arcade monitor: CRT (flat) or CRT (curved, like the tube's glass). The card on the left shows it on the paused game.", get_filter, set_filter, k_filter),
    DCHOICE("Graphics card", "For PCs with more than one. Takes effect after Restart game (Quit).", get_gpu, set_gpu, count_gpus, name_gpu, NULL),
    TOGGLE("Frame rate counter", "Shows frames per second in the corner of the screen.", get_fps, set_fps),
    CHOICE("Menu pictures", "The picture in this menu's strip. Game art: the fighters. Fan art: fan drawings of Blair Dame. Original: the menu's first picture. Mixed: all of them, a different one each time.", get_pictures, set_pictures, k_pictures, NULL),
};
static const Item k_audio[] = {
    SLIDER("Volume", "Music, voices and effects (the arcade board mixes them together).", get_volume, set_volume, 0, 100, 5),
    TOGGLE("Mute", "Silence all sound.", get_mute, set_mute),
    TOGGLE("Sound in the background", "Off: the game goes quiet while another window is in front, and the sound comes back when you return.", get_bg_sound, set_bg_sound),
    DCHOICE("Sound output", "Where the sound plays: speakers, headphones, a TV. Automatic follows the Windows default. Changes straight away.", get_audio_dev, set_audio_dev, count_audio_devs, name_audio_dev, NULL),
};
#define BIND_HELP "Select, then press the controller button you want for this."
#define KEY_HELP "Select, then press the key you want for this (Esc cancels). A key already on another control swaps with this one's."
#define KEY_DEF1 "Arrow keys, Z X C on top, A S D on the bottom, 1 Start, 5 Insert coin (the same places on any keyboard layout)."
#define KEY_DEF2 "I J K L, Q W E on top, R T Y on the bottom, 2 Start, 6 Insert coin (the same places on any keyboard layout)."
static const Item k_controls[] = {
    INFO("Controllers", "Xbox, PlayStation, 8BitDo, Saturn and Mega Drive pads, sticks: the first one is player 1, the second player 2.", info_controllers),
    CHOICE("Show", "The controller's game buttons, the save state buttons, or each player's keys on the keyboard.", get_view, set_view, k_view, NULL),
    BINDV("Button 1  \xC2\xB7  top left", BIND_HELP, 0, view_game),
    BINDV("Button 2  \xC2\xB7  top middle", BIND_HELP, 1, view_game),
    BINDV("Button 3  \xC2\xB7  top right", BIND_HELP, 2, view_game),
    BINDV("Button 4  \xC2\xB7  bottom left", BIND_HELP, 3, view_game),
    BINDV("Button 5  \xC2\xB7  bottom middle", BIND_HELP, 4, view_game),
    BINDV("Button 6  \xC2\xB7  bottom right", BIND_HELP, 5, view_game),
    BINDV("Start", BIND_HELP, 6, view_game),
    BINDV("Insert coin", BIND_HELP, 7, view_game),
    SLIDERV("Stick dead zone", "How far the left stick must move before it counts.", get_deadzone, set_deadzone, 10, 90, 5, view_game),
    ACTIONV("Restore default buttons", "X Y RB on top, A B RT on the bottom (X Y Z, A B C on a Saturn pad), Back or LB for coins.", act_reset_binds, view_game),
    /* the save state buttons (both players and the keyboard share them) */
    CHOICEV("Hold button", "The button you hold for the save state buttons below. Start suits controllers without Back. Pressed on its own it still does its usual job when you let go.", get_ss_hold, set_ss_hold, k_hold, view_ss),
    BINDV("Quick save", "Saves into the selected slot. To change it press a key, a button, or hold one button and press another.", UI_BIND_SS + 0, view_ss),
    BINDV("Quick load", "Loads the selected slot.", UI_BIND_SS + 1, view_ss),
    BINDV("Previous slot", "Selects the slot before.", UI_BIND_SS + 2, view_ss),
    BINDV("Next slot", "Selects the slot after.", UI_BIND_SS + 3, view_ss),
    BINDV("Undo load", "Goes back to just before the last load. Press again to redo it.", UI_BIND_SS + 4, view_ss),
    BINDV("Saves page", "Opens the page with all 8 slots.", UI_BIND_SS + 5, view_ss),
    /* each player's keys on the keyboard */
    BINDV("Up", KEY_HELP, UI_BIND_KEY + 0, view_kb1),
    BINDV("Down", KEY_HELP, UI_BIND_KEY + 1, view_kb1),
    BINDV("Left", KEY_HELP, UI_BIND_KEY + 2, view_kb1),
    BINDV("Right", KEY_HELP, UI_BIND_KEY + 3, view_kb1),
    BINDV("Button 1  \xC2\xB7  top left", KEY_HELP, UI_BIND_KEY + 4, view_kb1),
    BINDV("Button 2  \xC2\xB7  top middle", KEY_HELP, UI_BIND_KEY + 5, view_kb1),
    BINDV("Button 3  \xC2\xB7  top right", KEY_HELP, UI_BIND_KEY + 6, view_kb1),
    BINDV("Button 4  \xC2\xB7  bottom left", KEY_HELP, UI_BIND_KEY + 7, view_kb1),
    BINDV("Button 5  \xC2\xB7  bottom middle", KEY_HELP, UI_BIND_KEY + 8, view_kb1),
    BINDV("Button 6  \xC2\xB7  bottom right", KEY_HELP, UI_BIND_KEY + 9, view_kb1),
    BINDV("Start", KEY_HELP, UI_BIND_KEY + 10, view_kb1),
    BINDV("Insert coin", KEY_HELP, UI_BIND_KEY + 11, view_kb1),
    ACTIONV("Restore default keys", KEY_DEF1, act_reset_keys, view_kb1),
    BINDV("Up", KEY_HELP, UI_BIND_KEY + 16, view_kb2),
    BINDV("Down", KEY_HELP, UI_BIND_KEY + 17, view_kb2),
    BINDV("Left", KEY_HELP, UI_BIND_KEY + 18, view_kb2),
    BINDV("Right", KEY_HELP, UI_BIND_KEY + 19, view_kb2),
    BINDV("Button 1  \xC2\xB7  top left", KEY_HELP, UI_BIND_KEY + 20, view_kb2),
    BINDV("Button 2  \xC2\xB7  top middle", KEY_HELP, UI_BIND_KEY + 21, view_kb2),
    BINDV("Button 3  \xC2\xB7  top right", KEY_HELP, UI_BIND_KEY + 22, view_kb2),
    BINDV("Button 4  \xC2\xB7  bottom left", KEY_HELP, UI_BIND_KEY + 23, view_kb2),
    BINDV("Button 5  \xC2\xB7  bottom middle", KEY_HELP, UI_BIND_KEY + 24, view_kb2),
    BINDV("Button 6  \xC2\xB7  bottom right", KEY_HELP, UI_BIND_KEY + 25, view_kb2),
    BINDV("Start", KEY_HELP, UI_BIND_KEY + 26, view_kb2),
    BINDV("Insert coin", KEY_HELP, UI_BIND_KEY + 27, view_kb2),
    ACTIONV("Restore default keys", KEY_DEF2, act_reset_keys, view_kb2),
    ACTIONV("Restore defaults", "All buttons back to the defaults, the save state buttons too (Back + RB save, Back + LB load, Back + D-pad left / right the slot, Back + LT undo, Back + Y the page; F5 F8 F6 F7 F4 F1).", act_reset_binds, view_ss),
};
/* SYSTEM (the old GAME page, the owner's name for it): the arcade's settings, its operator menu, and this menu */
static const Item k_system[] = {
    TOGGLE_EN("Unlock all characters", "Preston Ajax, Clemence Keliber and Joe Fendi, which the arcade released after 15 to 43 days.", get_unlock, set_unlock, offline),
    TOGGLE_EN("Uncensored", "The original Japanese version: red hit sparks, real blades, the fire colours and KO banners. Off is the World version.", get_uncensored, set_uncensored, offline),
    TOGGLE_EN("Free play", "No coins needed: press Start to play.", get_free_play, set_free_play, offline),
    CHOICE("Difficulty", "How strong the computer opponents are. The arcade default is 3.", get_difficulty, set_difficulty, k_levels8, offline),
    CHOICE("Damage", "How much health each hit takes. The arcade default is 4.", get_damage, set_damage, k_levels8, offline),
    CHOICE("Round timer", "How fast the round clock counts down. The arcade default is Normal.", get_timer, set_timer, k_timer, offline),
    CHOICE("Fight count  \xC2\xB7  1 player", "The operator menu's FIGHT COUNT for games against the computer (default 2).", get_fights_1p, set_fights_1p, k_fights, offline),
    CHOICE("Fight count  \xC2\xB7  versus", "The operator menu's FIGHT COUNT for two-player games (default 2).", get_fights_vs, set_fights_vs, k_fights, offline),
    TOGGLE_EN("Change character on continue", "Lets you pick a different fighter after continuing.", get_change_cont, set_change_cont, offline),
    TOGGLE_EN("Change character in versus", "Lets both players pick again between versus matches.", get_change_vs, set_change_vs, offline),
    TOGGLE_EN("Music in attract mode", "Plays music while the demo runs between games.", get_attract_music, set_attract_music, offline),
    TOGGLE_EN("Event mode", "The arcade's tournament setting from the operator menu.", get_event_mode, set_event_mode, offline),
    ACTION_EN("Arcade operator menu", "The cabinet's own test menu: display, switch and sound tests, statistics.", act_operator, offline),
    TOGGLE_EN("Pause in the background", "The game stands still while another window is in front, and carries on when you come back. Not during online play.", get_bg_pause, set_bg_pause, offline),
    CHOICE("Menu style", "Two steps: choose a section on the left, A to go in, B to come back. Quick: LB / RB change the section and the settings are chosen straight away. Tabs: as Quick, with the sections as tabs across the top, the preview bigger and the art behind the settings.", get_menu_style, set_menu_style, k_menu_style, NULL),
    TOGGLE("Game buttons in the menu", "For arcade cabinets: the game's buttons and keys work this menu too. Button 1 chooses, Button 2 goes back, Buttons 3 and 4 change the tab, Start returns to the game.", get_menu_game_buttons, set_menu_game_buttons),
    TOGGLE("Menu mouse", "Shows the mouse pointer while this menu is open: point and click to choose, right click goes back, the wheel scrolls.", get_menu_mouse, set_menu_mouse),
};
/* Hosting and joining restart the game: both players' machines start from power on together. */
static const Item k_online[] = {
    INFO("Status", "Experimental: not yet tried by players over the internet. Two players, each on their own PC.", info_online),
    INFO("This PC", "Your address on your home network, and the port. Over the internet the host gives their public address instead.", info_local),
    ACTION_EN("Host a game", "Experimental. You are player 1: the game restarts and waits; the other player joins with your address.", act_host, offline),
    TEXT("Address to join", "The host's address, such as 192.168.1.20 (add :port if it isn't 7600). Enter to type it, Ctrl+V to paste.", get_address, set_address, offline),
    ACTION_EN("Join a game", "You are player 2 and play with the host's game settings. The game restarts and connects to that address.", act_join, can_join),
    CHOICE("Input delay", "Frames before the game sees a button press, for both players (the host's choice). Raise it if the picture often jumps.", get_online_delay, set_online_delay, k_delay, offline),
    ACTION_EN("Leave the online game", "Ends the online game for both players and restarts for ordinary play.", act_leave, online),
};

/* The sections, listed down the left (in the order of ui.h's UI_PAGE_*), each with a symbol and a line under its title.
 * RESUME and QUIT have no page: A on RESUME goes back to the game, A on QUIT opens the small Quit box. */
typedef struct { const char *name; const Item *items; int n; const char *icon; const char *blurb; } Section;
static const Section k_sections[] = {
    {"RESUME", NULL, 0, "\xE2\x96\xB6", "Back to the fight."},
    {"SAVE STATES", NULL, 0, "\xE2\x97\xA7", "Eight slots, each with a picture of its moment."},   /* a grid (draw_saves, saves_key) */
    {"PICTURE", k_picture, NCH(k_picture), "\xE2\x96\xA3", "Display, graphics and the screen filter."},
    {"SOUND", k_audio, NCH(k_audio), "\xE2\x99\xAA", "Music, voices and effects."},
    {"CONTROLS", k_controls, NCH(k_controls), "\xE2\x9C\x9A", "Buttons and keys, for the game and for save states."},
    {"SYSTEM", k_system, NCH(k_system), "\xE2\x98\x85", "The arcade's settings, its operator menu, and how this menu works."},
    {"ONLINE", k_online, NCH(k_online), "\xE2\x87\x84", "Two players, each on their own PC."},
    {"QUIT", NULL, 0, "\xE2\x8F\xBB", "Back to the game, restart, or quit."},
};
#define NSECT 8
#define SECT_RESUME 0
#define SECT_SAVES 1
#define SECT_QUIT 7
static int has_page(int sect) { return sect != SECT_RESUME && sect != SECT_QUIT; }
/* The Quit box (QUIT, A): three choices, the first chosen when it opens so a stray press changes nothing. */
static int g_quitbox, g_quit_cur;
static const char *const k_quit_choice[] = {"Back to the game", "Restart game", "Quit to desktop"};
#define NSLOTS 8
#define MAXROWS 32

static int choice_count(const Item *it) { return it->dyn_count ? it->dyn_count() : it->nchoices; }
static const char *choice_name(const Item *it, int v) {
    int n = choice_count(it);
    if (v < 0 || v >= n) v = 0;
    return it->dyn_name ? it->dyn_name(v) : it->choices[v];
}

/* ---------------------------------------------------------------- state */
static int g_open;              /* target state */
static float g_t;               /* 0 closed .. 1 open (animated) */
static int g_sect = UI_PAGE_PICTURE, g_row[NSECT], g_top[NSECT];
static float g_sel_y;                     /* animated highlight position */
static float g_knob[NSECT][MAXROWS];      /* toggle knob / slider animation */
static int g_device = UI_DEV_KEYBOARD;
static float g_flash;                     /* value-change pulse */
static float g_time;                      /* seconds, for gentle pulsing */
static float g_cat_y;                     /* animated: the chosen section's bar on the left */
static float g_fx;                        /* animated g_focus: 0 the list is lit, 1 the page is lit (two-step menu) */
static float g_pvis = 1;                  /* animated: 1 the page panel is on show, 0 slid away (RESUME, QUIT) */
static float g_enter_flash;               /* the chosen section's bar flashes as A goes into it */
static float g_qbox_t;                    /* the Quit box appearing */
static int g_inside_next;                 /* ui_menu_set_page: open straight inside that page */

/* two-step menu (Menu style: Two steps): is the page being worked (1), or the list on the left (0)? */
static int two_step(void) { return g_settings.menu_style == 0; }
/* Tabs (Menu style: Tabs): works as Quick, drawn with the sections as tabs in a band across the top */
static int tabs_style(void) { return g_settings.menu_style == 2; }
#define TAB_BAND 190.0f                   /* the band's height */
static float g_tab_x, g_tab_w;            /* animated: the chosen tab's bar */
static int inside(void) { return !two_step() || g_focus; }

/* ---- the mouse (Menu mouse, ui_mouse): where the menu drew its clickable parts on the last frame
 * HIT_TAB: a section on the left (Tabs: a tab along the top); HIT_HINT: a hint in the bar along the bottom (index: the menu key it stands for);
 * HIT_SLOT: a card on the SAVE STATES page; HIT_ROW / LEFT / RIGHT / SLIDER: a row on a page, its arrows, its slider;
 * HIT_QUIT: a choice in the Quit box. */
enum { HIT_TAB = 1, HIT_HINT, HIT_SLOT, HIT_QUIT, HIT_ROW, HIT_LEFT, HIT_RIGHT, HIT_SLIDER };
typedef struct { float x, y, w, h; int kind, index; } Hit;
static Hit g_hits[96];
static int g_nhits;
static float g_mx = -1, g_my = -1;        /* the pointer over the menu (-1: not in use, or the controller took over) */
static void add_hit(float x, float y, float w, float h, int kind, int index) {
    if (g_settings.menu_mouse && g_nhits < (int)(sizeof g_hits / sizeof g_hits[0])) {
        Hit t = {x, y, w, h, kind, index};
        g_hits[g_nhits++] = t;
    }
}
static const Hit *hit_at(float x, float y) {
    for (int i = g_nhits - 1; i >= 0; i--) {       /* the last drawn wins (an arrow over its row, the Quit box over all) */
        const Hit *h = &g_hits[i];
        if (x >= h->x && x < h->x + h->w && y >= h->y && y < h->y + h->h) return h;
    }
    return NULL;
}
static int hovered(int kind, int index) {
    if (g_mx < 0 || !g_settings.menu_mouse) return 0;
    const Hit *h = hit_at(g_mx, g_my);
    return h && h->kind == kind && h->index == index;
}

typedef struct { char text[96]; float age; } Toast;
static Toast g_toasts[4];

/* save states: the chosen card on the SAVES page, a press waiting for its second press (X replaces a filled
 * slot, Y deletes), and the notice with a slot's picture (ui_slot_popup) */
static int g_slot_cur, g_slot_armed;
static float g_slot_sel_x, g_slot_sel_y;
static struct { int cell; char title[32], line[96]; float age; } g_popup = {0, "", "", 99};

static const Item *g_cap_item;            /* the button being changed (the editing box) */
/* a line being typed (IT_TEXT) */
static const Item *g_edit;
static char g_edit_buf[64];
/* message box and notice (ui_dialog, ui_notice) */
static int g_dlg;
static char g_dlg_title[64], g_dlg_body[640], g_dlg_key[16], g_dlg_label[64], g_notice[96];

int ui_text_editing(void) { return g_open && g_edit != NULL; }
void ui_text_input(int ch) {
    if (!g_edit) return;
    size_t n = strlen(g_edit_buf);
    if (ch == 8) { if (n) g_edit_buf[n - 1] = 0; }
    else if (ch == 13) { g_edit->text_set(g_edit_buf); g_edit = NULL; g_flash = 1; }
    else if (ch == 27) g_edit = NULL;
    else if (ch > 32 && ch < 127 && n + 2 < sizeof g_edit_buf) { g_edit_buf[n] = (char)ch; g_edit_buf[n + 1] = 0; }
}
void ui_dialog(const char *title, const char *body, const char *key, const char *label) {
    g_dlg = title != NULL;
    if (!title) return;
    snprintf(g_dlg_title, sizeof g_dlg_title, "%s", title);
    snprintf(g_dlg_body, sizeof g_dlg_body, "%s", body ? body : "");
    snprintf(g_dlg_key, sizeof g_dlg_key, "%s", key ? key : "");
    snprintf(g_dlg_label, sizeof g_dlg_label, "%s", label ? label : "");
}
void ui_notice(const char *text) { snprintf(g_notice, sizeof g_notice, "%s", text ? text : ""); }

void ui_init(const UiHost *host) { H = host; }

static int item_visible(const Item *it) { return !it->visible || it->visible(); }
static int item_enabled(const Item *it) {
    return item_visible(it) && it->type != IT_INFO && (!it->enabled || it->enabled());
}

static void select_valid(int dir) {
    const Section *s = &k_sections[g_sect];
    if (!s->n) return;
    int r = g_row[g_sect];
    for (int k = 0; k < s->n; k++) {
        if (r < 0) r = s->n - 1;
        if (r >= s->n) r = 0;
        if (item_enabled(&s->items[r])) break;
        r += dir ? dir : 1;
    }
    g_row[g_sect] = r < 0 ? 0 : r >= s->n ? s->n - 1 : r;
}

void ui_menu_toggle(int device) {
    g_device = device;
    g_open = !g_open;
    g_quitbox = 0;
    g_slot_armed = 0;
    g_edit = NULL;
    g_mx = g_my = -1;
    if (g_open) {
        /* the two-step menu opens on the list (the last section used), unless a page was asked for (the saves
         * button opens SAVE STATES ready to use) */
        g_focus = g_inside_next && has_page(g_sect);
        g_fx = (float)g_focus;
        g_pvis = has_page(g_sect) ? 1.0f : 0.0f;
        select_valid(1);
        uip_art_next();
        if (g_sect == SECT_SAVES && H) g_slot_cur = H->slot_selected() - 1;
    }
    g_inside_next = 0;
}
void ui_menu_set_page(int page) {
    if (page >= 0 && page < NSECT) { g_sect = page; select_valid(1); g_inside_next = 1; }
    if (page == SECT_SAVES && H) g_slot_cur = H->slot_selected() - 1;
}
void ui_menu_set_focus(int in) { g_focus = in && has_page(g_sect); g_fx = (float)g_focus; }
void ui_menu_test_row(const char *label) {
    const Section *s = &k_sections[g_sect];
    for (int r = 0; r < s->n; r++)
        if (!strcmp(s->items[r].label, label)) g_row[g_sect] = r;
}
void ui_menu_test_quitbox(void) { g_sect = SECT_QUIT; g_focus = 0; g_quitbox = 1; g_quit_cur = 0; g_qbox_t = 0; }

/* Peek: while Y (P on the keyboard, the middle mouse button with Menu mouse) is held, the menu fades away and the
 * paused game shows full size with the settings as they are now; letting go brings the menu back as it was.
 * Not on SAVE STATES (Y deletes there), nor while the Quit box, a text box, a message or a new button is waited on. */
static int g_peek_hold, g_peek_forced;
static float g_peek_t, g_peek_age;          /* fade (0 menu, 1 peeking), seconds held */
static int peek_allowed(void) {
    return g_open && g_t > 0.5f && g_sect != SECT_SAVES && !g_quitbox && !g_edit && !g_dlg && !(H && H->capturing() >= 0);
}
void ui_menu_peek(int held) { g_peek_hold = (held || g_peek_forced) && peek_allowed(); }
void ui_menu_test_peek(void) { g_peek_forced = 1; }
int ui_menu_mouse_on(void) { return g_open && g_settings.menu_mouse; }
int ui_menu_pointer_shown(void) { return ui_menu_mouse_on() && g_mx >= 0; }

int ui_menu_visible(void) { return g_open || g_t > 0.001f; }
int ui_menu_wants_pause(void) { return g_open || g_t > 0.001f; }
float ui_backdrop(void) { return ease_out(g_t) * (1 - g_peek_t); }

void ui_slot_popup(int cell, const char *title, const char *line) {
    g_popup.cell = cell;
    snprintf(g_popup.title, sizeof g_popup.title, "%s", title ? title : "");
    snprintf(g_popup.line, sizeof g_popup.line, "%s", line ? line : "");
    g_popup.age = 0;
}

/* a different section (the list's up / down, LB / RB from anywhere): a section without a page can't be inside */
static void go_section(int sect) {
    g_sect = (sect + NSECT) % NSECT;
    g_slot_armed = 0;
    if (!has_page(g_sect)) g_focus = 0;
    if (g_sect == SECT_SAVES && H) g_slot_cur = H->slot_selected() - 1;
    select_valid(1);
}
/* A on a section: RESUME goes back to the game, QUIT opens its box, the others are gone into */
static void enter_section(void) {
    if (g_sect == SECT_RESUME) { g_open = 0; return; }
    if (g_sect == SECT_QUIT) { g_quitbox = 1; g_quit_cur = 0; g_qbox_t = 0; return; }
    g_focus = 1;
    g_enter_flash = 1;
    select_valid(1);
}
static int quit_choice_ok(int i) { return i != 1 || offline(); }    /* (no restarting in an online game) */
static void quitbox_key(int key) {
    switch (key) {
    case UI_UP: do g_quit_cur = (g_quit_cur + 2) % 3; while (!quit_choice_ok(g_quit_cur)); break;
    case UI_DOWN: do g_quit_cur = (g_quit_cur + 1) % 3; while (!quit_choice_ok(g_quit_cur)); break;
    case UI_OK:
        g_quitbox = 0;
        if (g_quit_cur == 0) g_open = 0;
        else if (g_quit_cur == 1) { g_open = 0; H->restart(); }
        else H->quit();
        break;
    case UI_BACK: g_quitbox = 0; break;
    case UI_CLOSE: g_quitbox = 0; g_open = 0; break;
    }
}

/* The SAVES page: A / Enter loads the chosen slot and goes back to the game, X / F5 saves the moment the menu was
 * opened into it, replacing what was there at once (the owner's choice: never ask), Y / Delete deletes (after a
 * second press). The slot
 * used last here becomes the quick slot. */
static void saves_key(int key) {
    const int n = g_slot_cur + 1, armed = g_slot_armed;
    const int st = H->slot_state(n), allowed = H->slots_allowed();
    if (key != UI_Y) g_slot_armed = 0;
    switch (key) {
    case UI_LEFT: g_slot_cur = (g_slot_cur / 4) * 4 + (g_slot_cur % 4 + 3) % 4; break;
    case UI_RIGHT: g_slot_cur = (g_slot_cur / 4) * 4 + (g_slot_cur % 4 + 1) % 4; break;
    case UI_UP: case UI_DOWN: g_slot_cur = (g_slot_cur + 4) % NSLOTS; break;
    case UI_PREV_TAB: go_section(g_sect - 1); break;
    case UI_NEXT_TAB: go_section(g_sect + 1); break;
    case UI_OK:
        if (!allowed) break;
        H->slot_select(n);
        H->slot_load(n);               /* (says why when the slot can't be loaded) */
        if (st == 1) g_open = 0;
        break;
    case UI_X:
        if (!allowed) break;
        g_slot_armed = 0;
        H->slot_select(n);
        H->slot_save(n);
        g_flash = 1;
        break;
    case UI_Y:
        if (st == 0) break;
        if (armed != 'Y') { g_slot_armed = 'Y'; break; }
        g_slot_armed = 0;
        H->slot_delete(n);
        break;
    case UI_BACK: if (two_step()) g_focus = 0; else g_open = 0; break;
    case UI_CLOSE: g_open = 0; break;
    }
}

void ui_toast(const char *msg) {
    for (int i = 3; i > 0; i--) g_toasts[i] = g_toasts[i - 1];
    snprintf(g_toasts[0].text, sizeof g_toasts[0].text, "%s", msg);
    g_toasts[0].age = 0;
}

static void change(const Item *it, int dir) {
    if (!it->get || !it->set) return;
    int v = it->get();
    if (it->type == IT_CHOICE) { int n = choice_count(it); v = (v + dir + n) % n; }
    else if (it->type == IT_TOGGLE) v = !v;
    else if (it->type == IT_SLIDER) {
        v += dir * it->step;
        if (v < it->lo) v = it->lo;
        if (v > it->hi) v = it->hi;
        if (v == it->get()) return;
    }
    it->set(v);
    g_flash = 1;
}

void ui_key(int key, int device) {
    g_device = device;
    if (device == UI_DEV_PAD) g_mx = g_my = -1;     /* the controller took over: the pointer hides until it moves */
    if (!g_open) return;
    if (H->capturing() >= 0) return;               /* waiting for a button press to remap */
    if (g_edit) { if (key == UI_BACK || key == UI_CLOSE) g_edit = NULL; return; }   /* typing: characters come through ui_text_input */
    if (g_quitbox) { quitbox_key(key); return; }
    if (!inside()) {
        /* two-step menu, choosing a section: up / down (or LB / RB) move, A or right goes in, B goes back to the game */
        switch (key) {
        case UI_UP: case UI_PREV_TAB: go_section(g_sect - 1); break;
        case UI_DOWN: case UI_NEXT_TAB: go_section(g_sect + 1); break;
        case UI_OK: case UI_RIGHT: enter_section(); break;
        case UI_BACK: case UI_CLOSE: g_open = 0; break;
        }
        return;
    }
    if (g_sect == SECT_SAVES) { saves_key(key); return; }
    if (!has_page(g_sect)) {
        /* the quick menu on RESUME or QUIT: A does it, LB / RB move on */
        switch (key) {
        case UI_OK: enter_section(); break;
        case UI_PREV_TAB: go_section(g_sect - 1); break;
        case UI_NEXT_TAB: go_section(g_sect + 1); break;
        case UI_BACK: case UI_CLOSE: g_open = 0; break;
        }
        return;
    }
    const Section *s = &k_sections[g_sect];
    const Item *it = &s->items[g_row[g_sect]];
    switch (key) {
    case UI_UP: g_row[g_sect]--; select_valid(-1); break;
    case UI_DOWN: g_row[g_sect]++; select_valid(1); break;
    case UI_LEFT: if (it->type == IT_CHOICE || it->type == IT_SLIDER) change(it, -1); break;
    case UI_RIGHT: if (it->type != IT_ACTION && it->type != IT_BINDING && it->type != IT_TEXT) change(it, 1); break;
    case UI_PREV_TAB: go_section(g_sect - 1); break;
    case UI_NEXT_TAB: go_section(g_sect + 1); break;
    case UI_OK:
        if (it->type == IT_ACTION) it->action();
        else if (it->type == IT_BINDING) { g_cap_item = it; H->start_capture(it->binding); }
        else if (it->type == IT_TEXT) { g_edit = it; snprintf(g_edit_buf, sizeof g_edit_buf, "%s", it->text_get()); }
        else if (it->type == IT_TOGGLE || it->type == IT_CHOICE) change(it, 1);
        break;
    case UI_BACK: if (two_step()) g_focus = 0; else g_open = 0; break;
    case UI_CLOSE: g_open = 0; break;
    }
    /* an action may have switched off the row it was on */
    if (g_open && has_page(g_sect) && k_sections[g_sect].n && !item_enabled(&k_sections[g_sect].items[g_row[g_sect]])) select_valid(1);
}

/* The mouse (Menu mouse on): pointing at a row on the page being worked chooses it; a click on a section goes into
 * it (RESUME and QUIT act), on a row goes into its page and chooses it (a second click does it), on arrows,
 * sliders, cards and hints does what they show. Right click goes back, the wheel moves up and down. */
void ui_mouse(int event, float x, float y) {
    if (!g_open || !g_settings.menu_mouse || g_dlg || g_t < 0.5f) return;
    if (H->capturing() >= 0) return;               /* the box for changing a button listens to keys and buttons */
    if (g_edit) {                                  /* typing an address: right click cancels, the rest waits */
        if (event == UI_MOUSE_RIGHT) g_edit = NULL;
        return;
    }
    g_device = UI_DEV_KEYBOARD;                    /* the hints show keys, not controller buttons */
    g_mx = x; g_my = y;
    switch (event) {
    case UI_MOUSE_RIGHT: ui_key(UI_BACK, UI_DEV_KEYBOARD); return;
    case UI_MOUSE_WHEEL_UP: ui_key(UI_UP, UI_DEV_KEYBOARD); return;
    case UI_MOUSE_WHEEL_DOWN: ui_key(UI_DOWN, UI_DEV_KEYBOARD); return;
    }
    const Hit *h = hit_at(x, y);
    if (!h) return;
    if (g_quitbox) {
        if (h->kind != HIT_QUIT || !quit_choice_ok(h->index)) return;
        g_quit_cur = h->index;
        if (event == UI_MOUSE_LEFT) quitbox_key(UI_OK);
        return;
    }
    const Section *s = &k_sections[g_sect];
    const int row_hit = h->kind >= HIT_ROW && has_page(g_sect) && h->index >= 0 && h->index < s->n;
    /* pointing at a row (or its arrows or slider) on the page being worked chooses it, as the arrow keys would */
    if (row_hit && inside() && item_enabled(&s->items[h->index])) g_row[g_sect] = h->index;
    if (event != UI_MOUSE_LEFT) return;
    if (row_hit && !inside()) {                     /* a click on the dimmed page goes into it */
        if (item_enabled(&s->items[h->index])) g_row[g_sect] = h->index;
        enter_section();
        return;
    }
    switch (h->kind) {
    case HIT_TAB:
        if (g_sect != h->index) go_section(h->index);
        if (two_step() || !has_page(g_sect)) enter_section();
        break;
    case HIT_SLOT:
        if (!inside()) { enter_section(); g_slot_cur = h->index; break; }
        if (g_slot_cur != h->index) { g_slot_cur = h->index; g_slot_armed = 0; }
        else ui_key(UI_OK, UI_DEV_KEYBOARD);       /* a second click on the chosen card loads it */
        break;
    case HIT_HINT: ui_key(h->index, UI_DEV_KEYBOARD); break;
    case HIT_ROW: if (item_enabled(&s->items[h->index])) ui_key(UI_OK, UI_DEV_KEYBOARD); break;
    case HIT_LEFT: ui_key(UI_LEFT, UI_DEV_KEYBOARD); break;
    case HIT_RIGHT: ui_key(UI_RIGHT, UI_DEV_KEYBOARD); break;
    case HIT_SLIDER: {                              /* the value where the slider was clicked */
        const Item *it = &s->items[h->index];
        float k = (x - (h->x + 12)) / (h->w - 24);
        k = k < 0 ? 0 : k > 1 ? 1 : k;
        int v = it->lo + (int)lroundf(k * (float)(it->hi - it->lo) / (float)it->step) * it->step;
        if (v > it->hi) v = it->hi;
        if (v != it->get()) { it->set(v); g_flash = 1; }
        break;
    }
    }
}

void ui_update(float dt) {
    if (dt > 0.1f) dt = 0.1f;
    g_t += (g_open ? 1 : -1) * dt / (g_open ? 0.22f : 0.16f);
    if (g_t < 0) g_t = 0;
    if (g_t > 1) g_t = 1;
    g_flash = approach(g_flash, 0, dt, 6);
    g_enter_flash = approach(g_enter_flash, 0, dt, 5);
    g_fx = approach(g_fx, !two_step() ? 1.0f : inside() ? 1.0f : 0.0f, dt, 14);    /* about 0.2 s */
    g_pvis = approach(g_pvis, has_page(g_sect) ? 1.0f : 0.0f, dt, 12);
    g_qbox_t = g_quitbox ? approach(g_qbox_t, 1, dt, 12) : 0;
    if (!peek_allowed()) g_peek_hold = 0;
    g_peek_t = approach(g_peek_t, g_peek_hold ? 1.0f : 0.0f, dt, 16);
    g_peek_age = g_peek_hold ? g_peek_age + dt : 0;
    g_time += dt;
    if (!g_open) g_edit = NULL;
    for (int i = 0; i < 4; i++) g_toasts[i].age += dt;
    g_popup.age += dt;
    for (int s = 0; s < NSECT; s++)
        for (int r = 0; r < k_sections[s].n && r < MAXROWS; r++) {
            const Item *it = &k_sections[s].items[r];
            float target = 0;
            if (it->type == IT_TOGGLE) target = (float)it->get();
            else if (it->type == IT_SLIDER) target = (float)(it->get() - it->lo) / (float)(it->hi - it->lo);
            g_knob[s][r] = approach(g_knob[s][r], target, dt, 18);
        }
}

/* ---------------------------------------------------------------- drawing helpers */
static void text_c(float cx, float y, int font, uint32_t col, const char *s) { uip_text(cx - uip_text_w(font, s) / 2, y, font, col, s); }
static void text_r(float rx, float y, int font, uint32_t col, const char *s) { uip_text(rx - uip_text_w(font, s), y, font, col, s); }
static float vcenter(float y, float h, int font) { return y + (h - uip_line_h(font)) / 2; }

/* a controller button drawn like the real thing: coloured face buttons, dark shoulder buttons */
static float button_glyph(float x, float cy, const char *name, float a, int right_align) {
    uint32_t face = 0;
    if (!strcmp(name, "A")) face = 0x5DBB63FFu;
    else if (!strcmp(name, "B")) face = 0xE05C5CFFu;
    else if (!strcmp(name, "X")) face = 0x4A90E2FFu;
    else if (!strcmp(name, "Y")) face = 0xE8C447FFu;
    float h = 32, w;
    if (face) {
        w = h;
        if (right_align) x -= w;
        uip_rect(x, cy - h / 2, w, h, h / 2, fade(face, a), fade(mix(face, 0x000000FFu, 0.25f), a), 0, 0, 0);
        text_c(x + w / 2, vcenter(cy - h / 2, h, UI_FONT_SMALL), UI_FONT_SMALL, fade(0x101114FFu, a), name);
    } else {
        w = uip_text_w(UI_FONT_SMALL, name) + 22;
        if (right_align) x -= w;
        uip_rect(x, cy - h / 2, w, h, 8, fade(0x3A3E4CFFu, a), fade(0x2A2D38FFu, a), 1, fade(0xFFFFFF22u, a), 0);
        text_c(x + w / 2, vcenter(cy - h / 2, h, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT, a), name);
    }
    return w;
}

static float key_glyph_w(const char *name) {
    float h = 30, w = uip_text_w(UI_FONT_SMALL, name) + 20;
    return w < h ? h : w;
}
static float key_glyph(float x, float cy, const char *name, float a) {
    float h = 30, w = key_glyph_w(name);
    uip_rect(x, cy - h / 2, w, h, 6, fade(0xE9EAEEFFu, a), fade(0xC9CBD3FFu, a), 0, 0, 0);
    text_c(x + w / 2, vcenter(cy - h / 2, h, UI_FONT_SMALL), UI_FONT_SMALL, fade(0x15161BFFu, a), name);
    return w;
}

/* a hint in the bar along the bottom; with Menu mouse on, clicking it presses `uikey` (-1: not clickable) */
static float hint(float x, float cy, const char *glyph_pad, const char *glyph_key, const char *label, float a, int uikey) {
    if (uikey >= 0 && g_device != UI_DEV_PAD) {
        const float tw = key_glyph_w(glyph_key) + 10 + uip_text_w(UI_FONT_SMALL, label);
        add_hit(x - 10, cy - 24, tw + 20, 48, HIT_HINT, uikey);
        if (hovered(HIT_HINT, uikey)) uip_rect(x - 10, cy - 24, tw + 20, 48, 12, fade(0xFFFFFF18u, a), fade(0xFFFFFF0Cu, a), 1, fade(0xFFFFFF26u, a), 0);
    }
    float w = g_device == UI_DEV_PAD ? button_glyph(x, cy, glyph_pad, a, 0) : key_glyph(x, cy, glyph_key, a);
    uip_text(x + w + 10, vcenter(cy - 16, 32, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT_DIM, a), label);
    return w + 10 + uip_text_w(UI_FONT_SMALL, label) + 34;
}

/* A save state button's controller buttons ("Back + RB") as button glyphs ending at rx; returns where they start. */
static float ss_buttons(float rx, float cy, const char *text, float a) {
    char parts[2][32];
    int n = 0;
    const char *p = text;
    while (*p && n < 2) {
        const char *e = strstr(p, " + ");
        size_t k = e ? (size_t)(e - p) : strlen(p);
        if (k >= sizeof parts[0]) k = sizeof parts[0] - 1;
        memcpy(parts[n], p, k);
        parts[n][k] = 0;
        n++;
        if (!e) break;
        p = e + 3;
    }
    float x = rx;
    for (int i = n - 1; i >= 0; i--) {
        x -= button_glyph(x, cy, parts[i], a, 1);
        if (i) { x -= 26; text_c(x + 13, vcenter(cy - 16, 32, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT_DIM, a), "+"); }
    }
    return x;
}

/* A slot's picture inside a box, 4:3 as the arcade shows it, or 16:9 if it was a widescreen moment (black bars
 * where it doesn't fill the box). Its pixels aren't square (the game draws 640x240, 512x240, 320x240...), so
 * their count doesn't give the shape. */
static void slot_picture(int cell, float x, float y, float w, float h, float radius, float a) {
    uip_rect(x, y, w, h, radius, fade(0x000000FFu, a), fade(0x000000FFu, a), 0, 0, 0);
    if (!uip_thumb_aspect_x1000(cell)) return;
    const int asp = uip_thumb_shape_x1000(cell);
    float pw = w, ph = w * 1000.0f / (float)asp;
    if (ph > h) { ph = h; pw = h * (float)asp / 1000.0f; }
    uip_thumb(cell, x + (w - pw) / 2, y + (h - ph) / 2, pw, ph, pw >= w - 0.5f && ph >= h - 0.5f ? radius : 2, a);
}

/* The help line at the bottom of the panel: wrapped to the panel's width (broken at spaces), up to three lines. */
static void help_line(float px, float fy, float W, const char *help, float a) {
    const float maxw = W - 124;
    char lines[3][400];
    int n = 0;
    const char *rest = help;
    while (*rest && n < 3) {
        size_t len = strlen(rest);
        if (len >= sizeof lines[0]) len = sizeof lines[0] - 1;
        memcpy(lines[n], rest, len);
        lines[n][len] = 0;
        if (n == 2 || uip_text_w(UI_FONT_SMALL, lines[n]) <= maxw) { n++; break; }
        size_t cut = 0;
        char tmp[400];
        for (size_t i = 0; i < len; i++) {
            if (rest[i] != ' ') continue;
            memcpy(tmp, rest, i);
            tmp[i] = 0;
            if (uip_text_w(UI_FONT_SMALL, tmp) > maxw) break;
            cut = i;
        }
        if (!cut) { n++; break; }
        lines[n][cut] = 0;
        n++;
        rest += cut + 1;
    }
    const float lh = uip_line_h(UI_FONT_SMALL), y0 = fy + (n == 1 ? 24 : n == 2 ? 10 : 2);
    for (int k = 0; k < n; k++) uip_text(px + 62, y0 + (float)k * lh, UI_FONT_SMALL, fade(COL_TEXT_DIM, a), lines[k]);
}

/* ---------------------------------------------------------------- the menu */
/* The SAVES page: 8 cards in two rows of four, each with the slot's picture, its number and when it was saved. */
static void draw_saves(float px, float py, float W, float Hh, float a) {
    const int allowed = H->slots_allowed(), quick = H->slot_selected();
    const float gx = 20, gy = 24, x0 = px + 58, y0 = py + (tabs_style() ? 96 : 150);
    const float cw = (W - 116 - 3 * gx) / 4, pic_h = cw * 3.0f / 4.0f + 20;
    /* narrow cards (4:3): the date and the time of a save don't fit on one line, so the cards are a line taller */
    const int narrow = uip_text_w(UI_FONT_SMALL, "00/00/0000  00:00") > cw - 32;
    const float ch = pic_h + (narrow ? 100 : 76);
    const float a_off = allowed ? a : a * 0.45f;
    for (int i = 0; i < NSLOTS; i++) {
        const int n = i + 1, st = H->slot_state(n), sel = i == g_slot_cur;
        const float x = x0 + (float)(i % 4) * (cw + gx), y = y0 + (float)(i / 4) * (ch + gy);
        uip_rect(x, y, cw, ch, 14, fade(0xFFFFFF10u, a_off), fade(0xFFFFFF06u, a_off), 1, fade(0xFFFFFF1Cu, a_off), 0);
        add_hit(x, y, cw, ch, HIT_SLOT, i);
        if (hovered(HIT_SLOT, i)) uip_rect(x, y, cw, ch, 14, fade(0xFFFFFF16u, a), fade(0xFFFFFF0Cu, a), 1, fade(0xFFFFFF30u, a), 0);
        if (st == 0) {
            uip_rect(x + 10, y + 10, cw - 20, pic_h - 20, 9, fade(0x00000040u, a_off), fade(0x00000040u, a_off), 1.5f, fade(0xFFFFFF22u, a_off), 0);
            text_c(x + cw / 2, vcenter(y + 10, pic_h - 20, UI_FONT_VALUE), UI_FONT_VALUE, fade(COL_TEXT_OFF, a_off), "Empty");
        } else {
            slot_picture(i, x + 10, y + 10, cw - 20, pic_h - 20, 9, st == 1 ? a_off : a_off * 0.5f);
        }
        char t[24];
        snprintf(t, sizeof t, "Slot %d", n);
        uip_text(x + 16, y + pic_h - 2, UI_FONT_BODY, fade(sel ? COL_TEXT : 0xC9CDD6FFu, a_off), t);
        if (n == quick) {                /* the quick slot: a small gold tag */
            const char *q = "QUICK";
            const float qw = uip_text_w(UI_FONT_SMALL, q) + 18;
            const float qx = x + cw - 16 - qw, qy = y + 16;   /* (on the picture's corner: beside "Slot N" it can collide in 4:3) */
            uip_rect(qx, qy, qw, 28, 14, fade(0x17120AE0u, a_off), fade(0x17120AE0u, a_off), 1, fade(GOLD_A(0x90), a_off), 0);
            text_c(qx + qw / 2, vcenter(qy, 28, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_GOLD, a_off), q);
        }
        /* when it was saved, under the slot's name (on narrow cards the time on a line of its own) */
        const char *sub = st == 0 ? "" : st == 1 ? H->slot_when(n) : "Another version: can't load";
        char line[64];
        snprintf(line, sizeof line, "%s", sub);
        if (uip_text_w(UI_FONT_SMALL, line) > cw - 32) {
            char *gap = strstr(line, "  ");
            if (st == 1 && gap) {
                *gap = 0;
                uip_text(x + 16, y + pic_h + 60, UI_FONT_SMALL, fade(COL_TEXT_DIM, a_off), gap + 2);
            } else if (st >= 2) {
                snprintf(line, sizeof line, "Other version");
                if (uip_text_w(UI_FONT_SMALL, line) > cw - 32) {      /* (narrower still: on two lines) */
                    line[5] = 0;
                    uip_text(x + 16, y + pic_h + 60, UI_FONT_SMALL, fade(COL_RED, a_off), line + 6);
                }
            }
        }
        uip_text(x + 16, y + pic_h + 36, UI_FONT_SMALL, fade(st >= 2 ? COL_RED : COL_TEXT_DIM, a_off), line);
        if (sel && g_slot_sel_x == 0) { g_slot_sel_x = x; g_slot_sel_y = y; }
    }
    {   /* the chosen card: a gold frame that glides from card to card */
        const float tx = x0 + (float)(g_slot_cur % 4) * (cw + gx), ty = y0 + (float)(g_slot_cur / 4) * (ch + gy);
        g_slot_sel_x = approach(g_slot_sel_x, tx, 1.0f / 60, 22);
        g_slot_sel_y = approach(g_slot_sel_y, ty, 1.0f / 60, 22);
        const float la = a * (two_step() ? g_fx : 1.0f);     /* (not while the page is only a preview) */
        uip_rect(g_slot_sel_x - 3, g_slot_sel_y - 3, cw + 6, ch + 6, 16, fade(GOLD_A(0x18), la), fade(GOLD_A(0x0C), la), 2.5f,
                 fade(mix(COL_GOLD, 0xFFFFFFFFu, g_flash * 0.6f), la), 0);
    }
    if (!allowed) {
        const char *m = "Not available while playing online";
        const float mw = uip_text_w(UI_FONT_VALUE, m) + 60;
        uip_rect(px + (W - mw) / 2, y0 + ch - 6, mw, 56, 28, fade(0x12131AF0u, a), fade(0x12131AF0u, a), 1, fade(0xFFFFFF22u, a), 0);
        text_c(px + W / 2, vcenter(y0 + ch - 6, 56, UI_FONT_VALUE), UI_FONT_VALUE, fade(COL_TEXT, a), m);
    }

    /* help line */
    const float fy = py + Hh - 112;
    uip_rect(px + 40, fy, W - 80, 1, 0, fade(COL_LINE, a), fade(COL_LINE, a), 0, 0, 0);
    char help[400];
    const int n = g_slot_cur + 1, pad = g_device == UI_DEV_PAD;
    if (g_slot_armed == 'Y') snprintf(help, sizeof help, "Press %s again to delete the save in slot %d.", pad ? "Y" : "Delete", n);
    else if (!allowed) snprintf(help, sizeof help, "Save states would make the two players' games different, so they are off in online play.");
    else {
        const char *k[5];
        for (int i = 0; i < 5; i++) { k[i] = H->save_key_text(i, pad); if (!*k[i]) k[i] = "(none)"; }
        char slot[96];   /* "Back + D-pad left / right" rather than the hold button twice */
        const char *p2 = strstr(k[2], " + "), *p3 = strstr(k[3], " + ");
        if (p2 && p3 && p2 - k[2] == p3 - k[3] && !strncmp(k[2], k[3], (size_t)(p2 - k[2]))) {
            const char *b2 = p2 + 3, *b3 = p3 + 3;
            if (!strncmp(b2, "D-pad ", 6) && !strncmp(b3, "D-pad ", 6)) b3 += 6;
            snprintf(slot, sizeof slot, "%s / %s", k[2], b3);
        } else snprintf(slot, sizeof slot, "%s / %s", k[2], k[3]);
        snprintf(help, sizeof help, "While playing: %s quick save, %s quick load, %s choose the slot, %s undo a load. Change them in Controls.",
                 k[0], k[1], slot, k[4]);
    }
    help_line(px, fy, W, help, a * (two_step() ? g_fx : 1.0f));
}

/* A slot's notice (quick save, quick load, choosing the slot): its picture and two lines, top left. */
static void draw_slot_popup(void) {
    const float t = g_popup.age;
    if (t > 2.6f) return;
    const float in = ease_out(t / 0.2f), out = t > 2.2f ? 1 - (t - 2.2f) / 0.4f : 1, a = in * out;
    const float x = 40 - (1 - in) * 30, y = 40, ph = 132, pw = 176;
    const float tw = maxf(uip_text_w(UI_FONT_VALUE, g_popup.title), uip_text_w(UI_FONT_SMALL, g_popup.line));
    const float w = 16 + pw + 20 + tw + 28, h = ph + 32;
    uip_rect(x, y, w, h, 18, fade(0x1B1D27EEu, a), fade(0x12131AEEu, a), 1, fade(0xFFFFFF1Cu, a), 0);
    if (uip_thumb_aspect_x1000(g_popup.cell)) slot_picture(g_popup.cell, x + 16, y + 16, pw, ph, 8, a);
    else {
        uip_rect(x + 16, y + 16, pw, ph, 8, fade(0x00000060u, a), fade(0x00000060u, a), 1.5f, fade(0xFFFFFF22u, a), 0);
        text_c(x + 16 + pw / 2, vcenter(y + 16, ph, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT_OFF, a), "Empty");
    }
    uip_rect(x + 16 + pw + 20, y + 38, 34, 3, 1.5f, fade(COL_GOLD, a), fade(COL_GOLD, a), 0, 0, 0);
    uip_text(x + 16 + pw + 20, y + 50, UI_FONT_VALUE, fade(COL_TEXT, a), g_popup.title);
    uip_text(x + 16 + pw + 20, y + 50 + uip_line_h(UI_FONT_VALUE) + 4, UI_FONT_SMALL, fade(COL_TEXT_DIM, a), g_popup.line);
}

/* Text with extra room between the letters (the line under PAUSE). */
static void text_spaced(float x, float y, int font, uint32_t col, const char *s, float space) {
    char ch[5] = {0};
    for (const char *p = s; *p;) {
        int n = (*p & 0x80) ? ((*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3 : 4) : 1;
        memcpy(ch, p, (size_t)n);
        ch[n] = 0;
        uip_text(x, y, font, col, ch);
        x += uip_text_w(font, ch) + space;
        p += n;
    }
}

/* The bar along the bottom: what the buttons do here (and, with Menu mouse on, clickable). */
static void draw_hints(float vw, float vh, float a) {
    uip_rect(0, vh - 86, vw, 86, 0, fade(0x000000B8u, a), fade(0x000000D8u, a), 0, 0, 0);
    float hx = 70;
    const float hy = vh - 43;
    const int pad = g_device == UI_DEV_PAD;
    if (!inside()) {                                /* two-step menu, choosing a section */
        hx += hint(hx, hy, "A", "Enter", g_sect == SECT_RESUME ? "Resume game" : "Open", a, UI_OK);
        if (g_sect != SECT_RESUME) hx += hint(hx, hy, "B", "Esc", "Resume game", a, UI_BACK);
        {   /* up / down: arrow keys or the D-pad, drawn the same */
            const float w = key_glyph(hx, hy, "\xE2\x86\x91\xE2\x86\x93", a);
            uip_text(hx + w + 10, vcenter(hy - 16, 32, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT_DIM, a), "Section");
            hx += w + 10 + uip_text_w(UI_FONT_SMALL, "Section") + 34;
        }
        if (peek_allowed()) hint(hx, hy, "Y", "P", "Peek", a, -1);
        return;
    }
    const char *back = two_step() ? "Back" : "Resume game";
    if (g_sect == SECT_SAVES) {
        hx += hint(hx, hy, "A", "Enter", "Load", a, UI_OK);
        hx += hint(hx, hy, "X", "F5", "Save here", a, UI_X);
        hx += hint(hx, hy, "Y", "Del", "Delete", a, UI_Y);
        hx += hint(hx, hy, "B", "Esc", back, a, UI_BACK);
    } else if (!has_page(g_sect)) {                 /* the quick menu on RESUME or QUIT */
        hx += hint(hx, hy, "A", "Enter", g_sect == SECT_RESUME ? "Resume" : "Open", a, UI_OK);
        hx += hint(hx, hy, "B", "Esc", back, a, UI_BACK);
    } else {
        hx += hint(hx, hy, "A", "Enter", "Select", a, UI_OK);
        hx += hint(hx, hy, "B", "Esc", back, a, UI_BACK);
        if (!pad) hx += hint(hx, hy, "", "\xE2\x86\x90\xE2\x86\x92", "Change", a, -1);
    }
    /* the sections: LB / RB (Q / E on the keyboard); in the two-step menu a shortcut */
    float w = pad ? button_glyph(hx, hy, "LB", a, 0) : key_glyph(hx, hy, "Q", a);
    add_hit(hx - 6, hy - 24, w + 12, 48, HIT_HINT, UI_PREV_TAB);
    hx += w + 8;
    w = pad ? button_glyph(hx, hy, "RB", a, 0) : key_glyph(hx, hy, "E", a);
    add_hit(hx - 6, hy - 24, w + 12, 48, HIT_HINT, UI_NEXT_TAB);
    uip_text(hx + w + 10, vcenter(hy - 16, 32, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT_DIM, a), "Section");
    hx += w + 10 + uip_text_w(UI_FONT_SMALL, "Section") + 34;
    hx += hint(hx, hy, "MENU", "Tab", "Resume", a, UI_CLOSE);
    if (peek_allowed()) hint(hx, hy, "Y", "P", "Peek", a, -1);
}

/* Peek's tag, top middle: PEEK, the setting being looked at, how to get back. It goes after 1.5 s, so nothing of
 * the game stays covered (the health bars are up there). */
static void draw_peek_tag(float vw) {
    const float a = g_peek_t * maxf(0.0f, minf(1.0f, 1 - (g_peek_age - 1.5f) / 0.4f));
    if (a <= 0.01f) return;
    char what[160] = "";
    const char *val = "";
    const Section *s = &k_sections[g_sect];
    if (has_page(g_sect) && inside()) {
        const Item *it = &s->items[g_row[g_sect]];
        if (it->type == IT_CHOICE || it->type == IT_TOGGLE) {
            snprintf(what, sizeof what, "%s: ", it->label);
            val = it->type == IT_CHOICE ? choice_name(it, it->get()) : it->get() ? "On" : "Off";
        }
    }
    const int pad = g_device == UI_DEV_PAD;
    const char *key = pad ? "Y" : "P";
    const float h = 58, sk = 10, y = 34;
    const float tagw = uip_text_w(UI_FONT_HEAD, "PEEK") + 46;
    const float gw = pad ? 32 : key_glyph_w(key);
    const float w = tagw + 30 + uip_text_w(UI_FONT_VALUE, what) + uip_text_w(UI_FONT_VALUE, val) + (what[0] ? 44 : 0) +
                    uip_text_w(UI_FONT_VALUE, "Let go of") + 12 + gw + 12 + uip_text_w(UI_FONT_VALUE, "to go back to the menu") + 34;
    const float x = (vw - w) / 2;
    uip_skew(x, y, w, h, sk * 2, fade(0x0B0C11E6u, a), fade(0x0B0C11E6u, a), 0, 0, 0);
    uip_skew(x, y, tagw, h, sk * 2, fade(MENU_ACCENT, a), fade(MENU_ACCENT2, a), 0, 0, 0);
    text_c(x + tagw / 2, vcenter(y, h, UI_FONT_HEAD), UI_FONT_HEAD, fade(MENU_INK, a), "PEEK");
    float tx = x + tagw + 30;
    const float ty = vcenter(y, h, UI_FONT_VALUE);
    if (what[0]) {
        uip_text(tx, ty, UI_FONT_VALUE, fade(COL_TEXT_DIM, a), what); tx += uip_text_w(UI_FONT_VALUE, what);
        uip_text(tx, ty, UI_FONT_VALUE, fade(COL_GOLD, a), val); tx += uip_text_w(UI_FONT_VALUE, val) + 44;
    }
    uip_text(tx, ty, UI_FONT_VALUE, fade(COL_TEXT_DIM, a), "Let go of"); tx += uip_text_w(UI_FONT_VALUE, "Let go of") + 12;
    tx += (pad ? button_glyph(tx, y + h / 2, key, a, 0) : key_glyph(tx, y + h / 2, key, a)) + 12;
    uip_text(tx, ty, UI_FONT_VALUE, fade(COL_TEXT_DIM, a), "to go back to the menu");
}

/* Tabs (Menu style: Tabs): a band in the menu's colours across the top with PAUSE, the game's name and the sections
 * as tabs (the chosen one on a bright slanted bar that glides between them, LB / RB at the ends), and the left side
 * of the screen under the band a little darkened (the bigger preview card sits there). The picture is drawn faded
 * inside the settings panel (draw_menu). */
static void draw_tab_band(float vw, float vh, float a, float slide, float left_w) {
    const float band = TAB_BAND, by = -slide;
    uip_rect_hgrad(0, band, left_w + 160, vh - 86 - band, 0, fade(0x00000080u, a), fade(0x00000000u, a));
    uip_rect(0, by, vw, band, 0, fade(MENU_STRIP, a * 0.96f), fade(mix(MENU_STRIP, 0x000000FFu, 0.22f), a * 0.96f), 0, 0, 0);
    uip_rect(0, by + band, vw, 6, 0, fade(MENU_ACCENT, a), fade(MENU_ACCENT, a), 0, 0, 0);

    /* PAUSE, and the game's name (or that both players are paused) beside it */
    uip_text(70 + 5, by + 2 + 5, UI_FONT_HUGE, fade(0x00000070u, a), "PAUSE");
    uip_text(70, by + 2, UI_FONT_HUGE, fade(COL_TEXT, a), "PAUSE");
    text_spaced(70 + uip_text_w(UI_FONT_HUGE, "PAUSE") + 34, by + 66, UI_FONT_SMALL, fade(MENU_ACCENT, a),
                online() ? "PAUSED FOR BOTH PLAYERS" : "FIGHTING LAYER", 4);

    /* the tabs, spread across the band between LB and RB (Q and E); a narrower font if the big one doesn't fit */
    const int pad = g_device == UI_DEV_PAD;
    const float ty = by + 122, th = 54, cy = ty + th / 2;
    const float x_l = 70, x_r = vw - 70;
    const float gl = pad ? uip_text_w(UI_FONT_SMALL, "LB") + 22 : key_glyph_w("Q");
    const float gr = pad ? uip_text_w(UI_FONT_SMALL, "RB") + 22 : key_glyph_w("E");
    int font = UI_FONT_CAT;
    float sum = 0;
    for (int i = 0; i < NSECT; i++) sum += uip_text_w(font, k_sections[i].name);
    const float room = (x_r - gr - 40) - (x_l + gl + 40);
    if (room - sum < 30.0f * (NSECT - 1)) {
        font = UI_FONT_HEAD; sum = 0;
        for (int i = 0; i < NSECT; i++) sum += uip_text_w(font, k_sections[i].name);
    }
    const float gap = minf(90.0f, (room - sum) / (NSECT - 1));
    float x = x_l + gl + 40 + (room - sum - gap * (NSECT - 1)) / 2;
    {   /* LB / RB, clickable like the hints along the bottom */
        const float wl = pad ? button_glyph(x_l, cy, "LB", a, 0) : key_glyph(x_l, cy, "Q", a);
        add_hit(x_l - 6, cy - 24, wl + 12, 48, HIT_HINT, UI_PREV_TAB);
        if (pad) button_glyph(x_r - gr, cy, "RB", a, 0); else key_glyph(x_r - gr, cy, "E", a);
        add_hit(x_r - gr - 6, cy - 24, gr + 12, 48, HIT_HINT, UI_NEXT_TAB);
    }
    const float bk = th * 0.21f, padx = 24;
    float xs[NSECT], ws[NSECT];
    for (int i = 0; i < NSECT; i++) { ws[i] = uip_text_w(font, k_sections[i].name); xs[i] = x; x += ws[i] + gap; }
    const float tx_t = xs[g_sect] - padx, tw_t = ws[g_sect] + padx * 2;
    if (g_tab_w == 0) { g_tab_x = tx_t; g_tab_w = tw_t; }
    g_tab_x = approach(g_tab_x, tx_t, 1.0f / 60, 22);
    g_tab_w = approach(g_tab_w, tw_t, 1.0f / 60, 22);
    uip_skew(g_tab_x + 6, ty + 6, g_tab_w, th, bk, fade(0x00000070u, a), fade(0x00000070u, a), 0, 0, 0);
    uip_skew(g_tab_x, ty, g_tab_w, th, bk, fade(MENU_ACCENT, a), fade(MENU_ACCENT2, a), 0, 0, 0);
    for (int i = 0; i < NSECT; i++) {
        const int on = i == g_sect;
        add_hit(xs[i] - padx, ty, ws[i] + padx * 2, th, HIT_TAB, i);
        if (!on && hovered(HIT_TAB, i)) uip_skew(xs[i] - padx, ty, ws[i] + padx * 2, th, bk, fade(0xFFFFFF18u, a), fade(0xFFFFFF0Cu, a), 0, 0, 0);
        uip_text(xs[i], vcenter(ty, th, font), font, fade(on ? MENU_INK : 0xFFFFFFD0u, a), k_sections[i].name);
    }
}

/* The pause menu: a slanted strip in the menu's colours down the left with the big PAUSE and the sections, a
 * picture drawn into the strip, and the chosen section's settings in a slanted panel. */
static void draw_menu(float vw, float vh) {
    const float e = ease_out(g_t) * (1 - g_peek_t);
    g_nhits = 0;
    if (e <= 0.002f) return;                            /* (peeking: nothing on show to click) */
    float a = e;
    const Section *s = &k_sections[g_sect];
    const float slide = (1 - e) * 140;                  /* the strip comes in from the left, the panel from the right */

    const int tabs = tabs_style();
    const float W = maxf(600.0f, vw - 70 - maxf(640.0f, vw * 0.455f));   /* the panel's width */
    const float sk = vh / 6;                            /* the slant over the screen's height */
    if (tabs) draw_tab_band(vw, vh, a, slide, vw - 70 - W);
    else {
        /* the strip, the picture inside it (in the strip's own colours, cut off along its slanted edge), its bright edge */
        uip_skew(-400 - slide * 3, 0, 870, vh, sk, fade(MENU_STRIP, a * 0.94f), fade(mix(MENU_STRIP, 0x000000FFu, 0.25f), a * 0.94f), 0, 0, 0);
        if (uip_art_available()) {
            /* each picture's face at the same place: towards the strip's right edge, a third of the way down */
            uip_art_toned(330 - slide * 3, vh * 0.36f, vh, a * 0.50f, mix(MENU_STRIP, 0x000000FFu, 0.62f), mix(MENU_STRIP, 0xFFE6D2FFu, 0.58f),
                          -400 - slide * 3, 0, 870, vh, sk);
        }
        uip_skew(500 - slide * 3, 0, 9, vh, sk, fade(MENU_ACCENT, a), fade(MENU_ACCENT, a), 0, 0, 0);

        /* PAUSE, and the game's name (or that both players are paused) */
        uip_text(76 - slide, 46 + 6, UI_FONT_HUGE, fade(0x00000070u, a), "PAUSE");
        uip_text(70 - slide, 46, UI_FONT_HUGE, fade(COL_TEXT, a), "PAUSE");
        text_spaced(74 - slide, 172, UI_FONT_SMALL, fade(MENU_ACCENT, a), online() ? "PAUSED FOR BOTH PLAYERS" : "FIGHTING LAYER", 4);

        /* the sections; the chosen one on a bright slanted bar that glides between them. In the two-step menu, once A
         * has gone into a section, the bar turns dark with a gold edge and gold letters, and the other sections fade:
         * the lit part of the screen is where the buttons work. */
        const float dim_list = two_step() ? g_fx : 0.0f;   /* 1: the page is being worked, the list steps back */
        const float gold = 1 - dim_list;
        const float cy0 = 256, cstep = minf(84.0f, (vh - 86 - 20 - cy0) / NSECT), ch = cstep - 14;
        const float target = cy0 + (float)g_sect * cstep;
        if (g_cat_y == 0) g_cat_y = target;
        g_cat_y = approach(g_cat_y, target, 1.0f / 60, 22);
        const float bk = ch * 0.21f;                        /* (12 degrees) */
        const float fl = g_enter_flash * 0.55f;             /* the bar flashes as A goes in */
        if (gold > 0.01f) {
            uip_skew(64 + 8 - slide, g_cat_y + 8, 560, ch, bk, fade(0x00000070u, a * gold), fade(0x00000070u, a * gold), 0, 0, 0);
            uip_skew(64 - slide, g_cat_y, 560, ch, bk, fade(mix(MENU_ACCENT, 0xFFFFFFFFu, fl), a * gold), fade(mix(MENU_ACCENT2, 0xFFFFFFFFu, fl), a * gold), 0, 0, 0);
        }
        if (dim_list > 0.01f) {
            uip_skew(64 - slide, g_cat_y, 560, ch, bk, fade(0x000000B0u, a * dim_list), fade(0x00000080u, a * dim_list), 0, 0, 0);
            uip_skew(64 - slide, g_cat_y, 9, ch, bk, fade(mix(MENU_ACCENT, 0xFFFFFFFFu, fl), a * dim_list), fade(mix(MENU_ACCENT, 0xFFFFFFFFu, fl), a * dim_list), 0, 0, 0);
        }
        for (int i = 0; i < NSECT; i++) {
            const float y = cy0 + (float)i * cstep;
            const int on = i == g_sect;
            add_hit(64 - slide, y, 560, ch, HIT_TAB, i);
            if (!on && hovered(HIT_TAB, i)) uip_skew(64 - slide, y, 560, ch, bk, fade(0xFFFFFF18u, a), fade(0xFFFFFF0Cu, a), 0, 0, 0);
            const uint32_t c = on ? mix(MENU_INK, MENU_ACCENT, dim_list) : 0xFFFFFFB8u;
            const float ca = on ? a : a * (1 - 0.66f * dim_list);
            uip_text(100 - slide, vcenter(y, ch, UI_FONT_ICON), UI_FONT_ICON, fade(c, ca), k_sections[i].icon);
            uip_text(152 - slide, vcenter(y, ch, UI_FONT_CAT), UI_FONT_CAT, fade(c, ca), k_sections[i].name);
            if (on && two_step() && has_page(i))            /* "A goes in here" */
                text_r(64 - slide + 536, vcenter(y, ch, UI_FONT_CAT), UI_FONT_CAT, fade(MENU_INK, a * gold), "\xE2\x80\xBA");
        }
    }

    /* "RELAYER" on a small slanted tag, top right */
    {
        const char *p = online() ? "ONLINE" : "RELAYER";
        const float tw = uip_text_w(UI_FONT_HEAD, p) + 44;
        const float ty = tabs ? 30 - slide : 52;
        uip_skew(vw - 60 - tw + slide, ty, tw, 46, 10, fade(MENU_ACCENT, a), fade(MENU_ACCENT2, a), 0, 0, 0);
        text_c(vw - 60 - tw / 2 + slide, vcenter(ty, 46, UI_FONT_HEAD), UI_FONT_HEAD, fade(MENU_INK, a), p);
    }

    /* the panel: lit while its page is worked; a dimmed, greyed preview while a section is being chosen; slid away
     * for RESUME and QUIT (the paused fight shows instead) */
    const float lit = two_step() ? g_fx : 1.0f;
    const float pv = ease_out(g_pvis);
    const float px = vw - 70 - W + slide * 2 + (1 - pv) * 300;
    const float py = tabs ? TAB_BAND + 32 : 130, Hh = vh - 86 - (tabs ? 40 : 50) - py, pk = Hh * 0.07f;
    const float pa = a * pv * (0.40f + 0.60f * lit);
    if (pv > 0.01f) {
        if (two_step() && lit > 0.01f)                  /* a soft glow around it once it is lit */
            uip_skew(px - 6, py - 6, W + 12, Hh + 12, pk, fade(GOLD_A(0x48), a * pv * lit), fade(GOLD_A(0x48), a * pv * lit), 0, 0, 34);
        uip_skew(px + 14, py + 14, W, Hh, pk, fade(MENU_STRIP, pa), fade(MENU_STRIP, pa), 0, 0, 0);
        uip_skew(px, py, W, Hh, pk, fade(0x0D0E14ECu, a * pv), fade(0x0B0C11F2u, a * pv), 3, fade(mix(0xFFFFFF38u, MENU_ACCENT, lit), a * pv), 0);
        if (tabs && uip_art_available()) {
            /* Tabs: the picture faded into the panel's background, behind the settings, kept to the panel's shape
             * (its face towards the panel's right, a third of the way down) */
            uip_art_toned(px + W * 0.74f, py + Hh * 0.30f, vh, a * pv * 0.36f, mix(0x0D0E14FFu, MENU_STRIP, 0.25f),
                          mix(MENU_STRIP, 0xFFE6D2FFu, 0.62f), px + 3, py + 3, W - 6, Hh - 6, pk);
        }
        if (!tabs) uip_text(px + 58, py + 36, UI_FONT_CAT, fade(mix(0xB8BCC6FFu, MENU_ACCENT, lit), pa), s->name);
        uip_text(px + 60, tabs ? py + 32 : py + 90, UI_FONT_SMALL, fade(COL_TEXT_DIM, pa), s->blurb);   /* (Tabs: the tab names it) */
    }

    draw_hints(vw, vh, a);
    if (pv <= 0.01f || !has_page(g_sect)) return;
    a = pa;
    if (g_sect == SECT_SAVES) { draw_saves(px, py, W, Hh, a); return; }

    /* rows; a page longer than the panel scrolls to keep the chosen row in view */
    const float row_h = 54, gap = 6, y0 = py + (tabs ? 84 : 140), rows_bottom = py + Hh - 116;
    int visrows = (int)((rows_bottom - y0) / (row_h + gap));
    if (visrows < 3) visrows = 3;
    int nvis = 0, sel_vis = 0;      /* rows on show, and the chosen row's place among them */
    for (int r = 0; r < s->n; r++) {
        if (!item_visible(&s->items[r])) continue;
        if (r == g_row[g_sect]) sel_vis = nvis;
        nvis++;
    }
    int top = g_top[g_sect];
    if (sel_vis < top) top = sel_vis;
    if (sel_vis >= top + visrows) top = sel_vis - visrows + 1;
    if (top > nvis - visrows) top = nvis > visrows ? nvis - visrows : 0;
    g_top[g_sect] = top;
    float target_y = y0 + (float)(sel_vis - top) * (row_h + gap);
    if (nvis > visrows) {           /* a slim bar on the right: where this view is in the list */
        const float th = (float)visrows * (row_h + gap) - gap, bh = th * (float)visrows / (float)nvis;
        const float by = y0 + (th - bh) * (float)top / (float)(nvis - visrows);
        uip_rect(px + W - 26, y0, 4, th, 2, fade(0xFFFFFF10u, a), fade(0xFFFFFF10u, a), 0, 0, 0);
        uip_rect(px + W - 26, by, 4, bh, 2, fade(COL_GOLD, a * 0.8f), fade(COL_GOLD, a * 0.8f), 0, 0, 0);
    }
    if (g_sel_y == 0) g_sel_y = target_y;
    int capturing = H->capturing();
    for (int vi = 0; vi < nvis - top && vi < visrows; vi++)        /* a faint line under each row */
        uip_rect(px + 40, y0 + (float)vi * (row_h + gap) + row_h + gap / 2, W - 80, 1, 0, fade(0xFFFFFF12u, a), fade(0xFFFFFF12u, a), 0, 0, 0);
    {   /* the chosen row: the accent fading out to the right, and a bar on its left (not on the dimmed preview) */
        const float hy = g_sel_y;
        uip_rect_hgrad(px + 40, hy, W - 80, row_h, 0, fade(GOLD_A(0x50), a * lit), fade(GOLD_A(0x00), a * lit));
        uip_rect(px + 40, hy, 6, row_h, 0, fade(COL_GOLD, a * lit), fade(COL_GOLD, a * lit), 0, 0, 0);
    }
    for (int r = 0, vi = -1; r < s->n; r++) {
        const Item *it = &s->items[r];
        if (!item_visible(it)) continue;
        vi++;
        if (vi < top || vi >= top + visrows) continue;
        float y = y0 + (float)(vi - top) * (row_h + gap);
        float ra = (rows_bottom - y) / row_h;
        if (ra <= 0) continue;
        float a_save = a;
        a = a_save * (ra > 1 ? 1 : ra);
        add_hit(px + 40, y, W - 80, row_h, HIT_ROW, r);
        int sel = r == g_row[g_sect] && lit > 0.5f, en = it->type == IT_INFO || !it->enabled || it->enabled();
        uint32_t lc = !en ? COL_TEXT_OFF : sel ? COL_TEXT : 0xC9CDD6FFu;
        uip_text(px + 62, vcenter(y, row_h, UI_FONT_BODY), UI_FONT_BODY, fade(lc, a), it->label);
        float rx = px + W - 66, cy = y + row_h / 2;
        switch (it->type) {
        case IT_CHOICE: {
            const char *v = choice_name(it, it->get());
            uint32_t vc = !en ? COL_TEXT_OFF : sel ? mix(COL_TEXT, COL_GOLD, g_flash * 0.8f) : COL_TEXT_DIM;
            uint32_t ac = !en ? COL_TEXT_OFF : sel ? COL_GOLD : 0x6A7080FFu;
            float vw2 = uip_text_w(UI_FONT_VALUE, v);
            if (sel && en) {           /* arrows only on the focused row */
                add_hit(rx - 34, y, 40, row_h, HIT_RIGHT, r);
                add_hit(rx - 64 - vw2, y, 40, row_h, HIT_LEFT, r);
                text_r(rx, vcenter(y, row_h, UI_FONT_HEAD) - 2, UI_FONT_HEAD, fade(ac, a), "\xE2\x80\xBA");
                uip_text(rx - 30 - vw2, vcenter(y, row_h, UI_FONT_VALUE), UI_FONT_VALUE, fade(vc, a), v);
                text_r(rx - 48 - vw2, vcenter(y, row_h, UI_FONT_HEAD) - 2, UI_FONT_HEAD, fade(ac, a), "\xE2\x80\xB9");
            } else {
                text_r(rx, vcenter(y, row_h, UI_FONT_VALUE), UI_FONT_VALUE, fade(vc, a), v);
            }
            break;
        }
        case IT_TOGGLE: {
            float k = g_knob[g_sect][r], tw = 60, th = 32;
            uint32_t on = COL_GOLD, off = 0x3B3F4DFFu;
            uip_rect(rx - tw, cy - th / 2, tw, th, th / 2, fade(mix(off, on, k), a), fade(mix(off, mix(on, 0x000000FFu, 0.15f), k), a), 0, 0, 0);
            float kx = rx - tw + 4 + k * (tw - th);
            uip_rect(kx, cy - th / 2 + 4, th - 8, th - 8, (th - 8) / 2, fade(0xFFFFFFFFu, a), fade(0xE4E5EAFFu, a), 0, 0, 0);
            break;
        }
        case IT_SLIDER: {
            float k = g_knob[g_sect][r], tw = 250;
            char buf[16];
            snprintf(buf, sizeof buf, "%d%%", it->get());
            add_hit(rx - tw - 12, cy - 18, tw + 24, 36, HIT_SLIDER, r);
            text_r(rx - tw - 22, vcenter(y, row_h, UI_FONT_VALUE), UI_FONT_VALUE, fade(sel ? COL_TEXT : COL_TEXT_DIM, a), buf);
            uip_rect(rx - tw, cy - 3, tw, 6, 3, fade(0xFFFFFF1Eu, a), fade(0xFFFFFF1Eu, a), 0, 0, 0);
            uip_rect(rx - tw, cy - 3, tw * k, 6, 3, fade(COL_GOLD, a), fade(COL_GOLD, a), 0, 0, 0);
            float kx = rx - tw + tw * k;
            uip_rect(kx - 11, cy - 11, 22, 22, 11, fade(0xFFFFFFFFu, a), fade(0xE4E5EAFFu, a), 0, 0, 0);
            break;
        }
        case IT_BINDING:
            if (it->binding >= UI_BIND_KEY && capturing != it->binding) {   /* a keyboard control: its key */
                const char *k = H->binding_name(it->binding);
                if (*k) key_glyph(rx - key_glyph_w(k), cy, k, a);
                else text_r(rx, vcenter(y, row_h, UI_FONT_VALUE), UI_FONT_VALUE, fade(COL_TEXT_OFF, a), "no key");
            } else if (it->binding >= UI_BIND_SS && it->binding < UI_BIND_KEY) {           /* a save state button: its controller buttons, its key on their left */
                const int ss = it->binding - UI_BIND_SS;
                const char *pad = H->save_key_text(ss, 1), *key = H->save_key_text(ss, 0);
                float bx = *pad ? ss_buttons(rx, cy, pad, a) : rx - uip_text_w(UI_FONT_VALUE, "no button");
                if (!*pad) uip_text(bx, vcenter(y, row_h, UI_FONT_VALUE), UI_FONT_VALUE, fade(COL_TEXT_OFF, a), "no button");
                if (*key) key_glyph(bx - 22 - key_glyph_w(key), cy, key, a);
            } else if (capturing == it->binding) {
                float pulse = 0.5f + 0.5f * sinf(g_time * 5.0f);
                const char *msg = it->binding >= UI_BIND_KEY ? "Press a key\xE2\x80\xA6" : "Press a button\xE2\x80\xA6";
                float w2 = uip_text_w(UI_FONT_SMALL, msg) + 30;
                uip_rect(rx - w2, cy - 17, w2, 34, 17, fade(GOLD_A(0x30) + (uint32_t)(pulse * 0x28), a),
                         fade(GOLD_A(0x20), a), 1, fade(COL_GOLD, a * (0.6f + 0.4f * pulse)), 0);
                text_c(rx - w2 / 2, vcenter(cy - 17, 34, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT, a), msg);
            } else {
                button_glyph(rx, cy, H->binding_name(it->binding), a, 1);
            }
            break;
        case IT_ACTION:
            text_r(rx, vcenter(y, row_h, UI_FONT_VALUE), UI_FONT_VALUE, fade(sel && en ? COL_GOLD : en ? 0x6A7080FFu : COL_TEXT_OFF, a), "\xE2\x80\xBA");
            break;
        case IT_TEXT: {
            /* a box holding the text; gold with a blinking caret while it is being typed */
            int editing = g_edit == it;
            const char *v = editing ? g_edit_buf : it->text_get();
            const char *shown = *v ? v : editing ? "" : "Not set";
            float tw = uip_text_w(UI_FONT_VALUE, shown), bw = tw + 40 < 300 ? 300 : tw + 40, bh = 36;
            uip_rect(rx - bw, cy - bh / 2, bw, bh, 9, fade(editing ? GOLD_A(0x2A) : 0xFFFFFF10u, a), fade(editing ? GOLD_A(0x1A) : 0xFFFFFF0Au, a),
                     1, fade(editing ? COL_GOLD : 0xFFFFFF22u, a), 0);
            uint32_t tc = !en ? COL_TEXT_OFF : !*v ? COL_TEXT_OFF : sel ? mix(COL_TEXT, COL_GOLD, g_flash * 0.8f) : COL_TEXT_DIM;
            uip_text(rx - bw + 18, vcenter(cy - bh / 2, bh, UI_FONT_VALUE), UI_FONT_VALUE, fade(tc, a), shown);
            if (editing && fmodf(g_time, 1.0f) < 0.55f)
                uip_rect(rx - bw + 20 + tw, cy - 11, 2, 22, 1, fade(COL_GOLD, a), fade(COL_GOLD, a), 0, 0, 0);
            break;
        }
        case IT_INFO:
            if (it->info == info_controllers) {      /* a badge per player with a status light */
                float bx = rx;
                for (int p = 1; p >= 0; p--) {
                    int on = H->controller_name(p) != NULL;
                    char lbl[32];
                    snprintf(lbl, sizeof lbl, "P%d  %s", p + 1, on ? "Connected" : "Not connected");
                    float bw = uip_text_w(UI_FONT_SMALL, lbl) + 46, bh = 32;
                    bx -= bw;
                    uip_rect(bx, cy - bh / 2, bw, bh, bh / 2, fade(on ? 0x5DBB6324u : 0xFFFFFF0Cu, a),
                             fade(on ? 0x5DBB6318u : 0xFFFFFF08u, a), 1, fade(on ? 0x5DBB6366u : 0xFFFFFF18u, a), 0);
                    uint32_t dot = on ? 0x6FD675FFu : 0x6A7080FFu;
                    uip_rect(bx + 16, cy - 4, 8, 8, 4, fade(dot, a), fade(dot, a), 0, 0, 0);
                    uip_text(bx + 32, vcenter(cy - bh / 2, bh, UI_FONT_SMALL), UI_FONT_SMALL, fade(on ? COL_TEXT : COL_TEXT_DIM, a), lbl);
                    bx -= 10;
                }
            } else {
                text_r(rx, vcenter(y, row_h, UI_FONT_VALUE), UI_FONT_VALUE, fade(COL_TEXT_DIM, a), it->info());
            }
            break;
        }
        a = a_save;
    }

    /* The preview card (a row with .preview, i.e. Screen filter, chosen): the paused game close up through the
     * setting, on a slanted card in the gap between the strip and the panel, parallel to the strip, captioned with the
     * row's value. A narrow (4:3) screen has no gap to speak of: there the card sits over the strip's edge, just clear
     * of the panel (over the dimmed sections, which are not being worked meanwhile). */
    {
        const Item *ci = &s->items[g_row[g_sect]];
        const int want = ci->preview && lit > 0.5f && !g_edit && item_visible(ci);
        static float card_t;
        card_t = approach(card_t, want ? 1.0f : 0.0f, 1.0f / 60, 14);
        const float ca = e * pv * ease_out(card_t);
        const float ccy = py + Hh * (tabs ? 0.42f : 0.68f);                   /* the card's middle, up and down */
        const float strip_r = tabs ? 20 - slide * 3                           /* the strip's edge at that height (Tabs: */
                                   : 509 - slide * 3 + (sk / vh) * (vh / 2 - ccy);   /* the screen's) */
        const float panel_l = px + (pk / Hh) * (py + Hh / 2 - ccy);           /* the panel's */
        const float avail = panel_l - strip_r - 80;
        if (ca > 0.01f) {
            const int fits = avail >= 230;
            const float cw = fits ? minf(tabs ? 700.0f : 330.0f, avail) : 300.0f, chh = cw * 0.625f, ck = chh / (tabs ? 12 : 6);
            const float cx = (fits ? strip_r + 40 + (avail - cw) / 2 : panel_l - 40 - cw - ck / 2) - (1 - ease_out(card_t)) * 30;
            const float cyt = ccy - chh / 2;
            uip_skew(cx + 12, cyt + 12, cw, chh, ck, fade(0x00000096u, ca), fade(0x00000096u, ca), 0, 0, 6);
            uip_preview(cx, cyt, cw, chh, ck, ca);
            uip_skew(cx, cyt, cw, chh, ck, 0, 0, 3, fade(MENU_ACCENT, ca), 0);
            text_spaced(cx + ck / 2 + 6, cyt - 34, UI_FONT_SMALL, fade(MENU_ACCENT, ca), "PREVIEW", 3);
            const char *v = ci->type == IT_CHOICE ? choice_name(ci, ci->get()) : "";
            /* (on a dark slanted tag, so it reads over the strip too) */
            const float tw = uip_text_w(UI_FONT_VALUE, v), tx = cx - ck / 2 - 6, ty = cyt + chh + 10, th = 40;
            uip_skew(tx, ty, tw + 32, th, th / 6, fade(0x0B0C11E6u, ca), fade(0x0B0C11E6u, ca), 0, 0, 0);
            uip_text(tx + 16, vcenter(ty, th, UI_FONT_VALUE), UI_FONT_VALUE, fade(COL_TEXT, ca), v);
            {   /* how to see it full size: Peek */
                const int pad = g_device == UI_DEV_PAD;
                const float hy2 = ty + th + 30;
                float hx2 = tx + 6;
                uip_text(hx2, vcenter(hy2 - 16, 32, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT_DIM, ca), "Hold");
                hx2 += uip_text_w(UI_FONT_SMALL, "Hold") + 10;
                hx2 += (pad ? button_glyph(hx2, hy2, "Y", ca, 0) : key_glyph(hx2, hy2, "P", ca)) + 10;
                uip_text(hx2, vcenter(hy2 - 16, 32, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT_DIM, ca), "for full screen");
            }
        }
    }

    /* help line for the selected row */
    const float fy = py + Hh - 112;
    uip_rect(px + 40, fy, W - 80, 1, 0, fade(COL_LINE, a), fade(COL_LINE, a), 0, 0, 0);
    help_line(px, fy, W, g_edit ? "Type the address, then press Enter. Ctrl+V pastes. Esc leaves it as it was." : s->items[g_row[g_sect]].help, a * lit);

    g_sel_y = approach(g_sel_y, target_y, 1.0f / 60, 22);
}

/* The Quit box (QUIT, A): a small slanted panel in the menu's colours over the dimmed menu, with three choices. */
static void draw_quitbox(float vw, float vh) {
    const float e = ease_out(g_qbox_t), a = e;
    const float W = 760, Hh = 430, px = (vw - W) / 2, py = (vh - Hh) / 2 + (1 - e) * 30, pk = Hh * 0.07f;
    uip_rect(0, 0, vw, vh, 0, fade(0x00000088u, a), fade(0x00000088u, a), 0, 0, 0);
    uip_skew(px + 14, py + 14, W, Hh, pk, fade(MENU_STRIP, a), fade(MENU_STRIP, a), 0, 0, 0);
    uip_skew(px, py, W, Hh, pk, fade(0x0D0E14F4u, a), fade(0x0B0C11F8u, a), 3, fade(MENU_ACCENT, a), 0);
    uip_text(px + 58, py + 34, UI_FONT_CAT, fade(MENU_ACCENT, a), "QUIT");
    const float rh = 62, ry0 = py + 120;
    for (int i = 0; i < 3; i++) {
        const float y = ry0 + (float)i * (rh + 10), x = px + 50, w = W - 100;
        const int ok = quit_choice_ok(i), on = i == g_quit_cur;
        add_hit(x, y, w, rh, HIT_QUIT, i);
        if (on) {
            uip_skew(x + 6, y + 6, w, rh, rh * 0.21f, fade(0x00000070u, a), fade(0x00000070u, a), 0, 0, 0);
            uip_skew(x, y, w, rh, rh * 0.21f, fade(MENU_ACCENT, a), fade(MENU_ACCENT2, a), 0, 0, 0);
        } else if (ok && hovered(HIT_QUIT, i)) {
            uip_skew(x, y, w, rh, rh * 0.21f, fade(0xFFFFFF18u, a), fade(0xFFFFFF0Cu, a), 0, 0, 0);
        }
        const uint32_t c = on ? MENU_INK : ok ? COL_TEXT : COL_TEXT_OFF;
        uip_text(x + 36, vcenter(y, rh, UI_FONT_HEAD), UI_FONT_HEAD, fade(c, a), k_quit_choice[i]);
    }
    const float hy = py + Hh - 46;
    float hx = px + 58;
    hx += hint(hx, hy, "A", "Enter", "Select", a, -1);
    hint(hx, hy, "B", "Esc", "Back", a, -1);
}

/* A message box in the middle of the screen, over everything. */
static void draw_dialog(float vw, float vh) {
    const float W = 980, line_h = 40;
    int lines = 1;
    for (const char *c = g_dlg_body; *c; c++) lines += *c == '\n';
    const float Hh = 150 + (float)lines * line_h + 96;
    const float px = (vw - W) / 2, py = (vh - Hh) / 2;
    uip_rect(0, 0, vw, vh, 0, 0x00000070u, 0x00000070u, 0, 0, 0);
    uip_rect(px - 10, py + 6, W + 20, Hh + 20, 30, 0x00000090u, 0x00000090u, 0, 0, 34);
    uip_rect(px, py, W, Hh, 20, COL_PANEL_TOP, COL_PANEL_BOT, 1.5f, 0xFFFFFF1Cu, 0);
    uip_rect(px + 40, py, W - 80, 2, 1, GOLD_A(0x70), GOLD_A(0x70), 0, 0, 0);
    uip_text(px + 58, py + 44, UI_FONT_HEAD, COL_TEXT, g_dlg_title);
    /* three dots that pulse in turn while something is going on (a wait the player can cancel) */
    for (int i = 0; i < 3 && !strcmp(g_dlg_key, "Esc"); i++) {
        float k = 0.5f + 0.5f * sinf(g_time * 4.0f - (float)i * 0.9f);
        uip_rect(px + W - 110 + (float)i * 20, py + 58, 10, 10, 5, fade(COL_GOLD, 0.25f + 0.75f * k), fade(COL_GOLD, 0.25f + 0.75f * k), 0, 0, 0);
    }
    uip_rect(px + 60, py + 96, 70, 4, 2, COL_GOLD, COL_GOLD, 0, 0, 0);
    float y = py + 132;
    char line[200];
    for (const char *c = g_dlg_body;;) {
        const char *e = strchr(c, '\n');
        size_t n = e ? (size_t)(e - c) : strlen(c);
        if (n >= sizeof line) n = sizeof line - 1;
        memcpy(line, c, n);
        line[n] = 0;
        uip_text(px + 60, y, UI_FONT_BODY, 0xC9CDD6FFu, line);
        y += line_h;
        if (!e) break;
        c = e + 1;
    }
    if (g_dlg_key[0]) {
        float fy = py + Hh - 84;
        uip_rect(px + 40, fy, W - 80, 1, 0, COL_LINE, COL_LINE, 0, 0, 0);
        float kw = key_glyph(px + 62, fy + 44, g_dlg_key, 1);
        uip_text(px + 62 + kw + 12, vcenter(fy + 28, 32, UI_FONT_SMALL), UI_FONT_SMALL, COL_TEXT_DIM, g_dlg_label);
    }
}

/* The box for changing a save state button: what it has now, and how to change it. */
static void draw_capture(float vw, float vh, int action) {
    const int ss = action - UI_BIND_SS;
    const float W = 860, Hh = 420, px = (vw - W) / 2, py = (vh - Hh) / 2;
    uip_rect(0, 0, vw, vh, 0, 0x00000060u, 0x00000060u, 0, 0, 0);
    uip_rect(px - 10, py + 6, W + 20, Hh + 20, 30, 0x00000090u, 0x00000090u, 0, 0, 34);
    uip_rect(px, py, W, Hh, 20, 0x1B1D27FAu, 0x0E0F15FCu, 1.5f, GOLD_A(0x60), 0);
    uip_text(px + 52, py + 40, UI_FONT_HEAD, COL_TEXT, g_cap_item ? g_cap_item->label : "");
    uip_rect(px + 54, py + 90, 70, 4, 2, COL_GOLD, COL_GOLD, 0, 0, 0);
    float y = py + 128;
    const char *key = H->save_key_text(ss, 0), *pad = H->save_key_text(ss, 1);
    uip_text(px + 54, vcenter(y, 44, UI_FONT_BODY), UI_FONT_BODY, COL_TEXT_DIM, "Keyboard");
    if (*key) key_glyph(px + 250, y + 22, key, 1);
    else uip_text(px + 250, vcenter(y, 44, UI_FONT_BODY), UI_FONT_BODY, COL_TEXT_OFF, "nothing");
    y += 58;
    uip_text(px + 54, vcenter(y, 44, UI_FONT_BODY), UI_FONT_BODY, COL_TEXT_DIM, "Controller");
    if (*pad) {
        float x0 = ss_buttons(px + 2000, y + 22, pad, 0);     /* (measure: drawn invisibly, then for real) */
        ss_buttons(px + 250 + (px + 2000 - x0), y + 22, pad, 1);
    } else uip_text(px + 250, vcenter(y, 44, UI_FONT_BODY), UI_FONT_BODY, COL_TEXT_OFF, "nothing");
    y += 70;
    float pulse = 0.5f + 0.5f * sinf(g_time * 5.0f);
    uip_rect(px + 54, y + 10, 10, 10, 5, fade(COL_GOLD, 0.3f + 0.7f * pulse), fade(COL_GOLD, 0.3f + 0.7f * pulse), 0, 0, 0);
    uip_text(px + 78, y, UI_FONT_SMALL, COL_TEXT, "Press a key, or a controller button on its own.");
    uip_text(px + 78, y + 34, UI_FONT_SMALL, COL_TEXT, "For two buttons together: hold the first, then press the second.");
    float fy = py + Hh - 76;
    uip_rect(px + 40, fy, W - 80, 1, 0, COL_LINE, COL_LINE, 0, 0, 0);
    float kw = key_glyph(px + 54, fy + 40, "Esc", 1);
    uip_text(px + 54 + kw + 12, vcenter(fy + 24, 32, UI_FONT_SMALL), UI_FONT_SMALL, COL_TEXT_DIM, "Cancel");
}

static void draw_notice(float vw) {
    float w = uip_text_w(UI_FONT_SMALL, g_notice) + 78, h = 46, x = (vw - w) / 2, y = 34;
    float k = 0.5f + 0.5f * sinf(g_time * 4.0f);
    uip_rect(x, y, w, h, 23, 0x1B1D27EEu, 0x12131AEEu, 1, 0xFFFFFF1Cu, 0);
    uip_rect(x + 22, y + h / 2 - 5, 10, 10, 5, fade(COL_GOLD, 0.3f + 0.7f * k), fade(COL_GOLD, 0.3f + 0.7f * k), 0, 0, 0);
    uip_text(x + 46, vcenter(y, h, UI_FONT_SMALL), UI_FONT_SMALL, COL_TEXT, g_notice);
}

static void draw_toasts(float vw, float vh) {
    (void)vw;
    float y = vh - 92;
    for (int i = 0; i < 4; i++) {
        Toast *t = &g_toasts[i];
        if (!t->text[0] || t->age > 3.0f) continue;
        float in = ease_out(t->age / 0.25f), out = t->age > 2.5f ? 1 - (t->age - 2.5f) / 0.5f : 1;
        float a = in * out;
        float w = uip_text_w(UI_FONT_SMALL, t->text) + 64, h = 46, x = 40 - (1 - in) * 30;
        uip_rect(x, y, w, h, 23, fade(0x1B1D27EEu, a), fade(0x12131AEEu, a), 1, fade(0xFFFFFF1Cu, a), 0);
        uip_rect(x + 20, y + h / 2 - 5, 10, 10, 5, fade(COL_GOLD, a), fade(COL_GOLD, a), 0, 0, 0);
        uip_text(x + 42, vcenter(y, h, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT, a), t->text);
        y -= h + 10;
    }
}

void ui_draw(float vw, float vh, float fps) {
    if (g_settings.show_fps) {
        char b[48];
        int ping = H && H->online_active && H->online_active() ? H->online_ping() : -1;
        if (ping >= 0) snprintf(b, sizeof b, "%.0f FPS   %d ms", fps, ping);
        else snprintf(b, sizeof b, "%.0f FPS", fps);
        float w = uip_text_w(UI_FONT_SMALL, b) + 28;
        uip_rect(vw - 30 - w, 26, w, 36, 18, 0x101118B0u, 0x101118B0u, 1, 0xFFFFFF18u, 0);
        text_c(vw - 30 - w / 2, vcenter(26, 36, UI_FONT_SMALL), UI_FONT_SMALL, fps >= 59 ? 0x9BE39FFFu : COL_GOLD, b);
    }
    if (g_notice[0] && !g_dlg) draw_notice(vw);
    if (ui_menu_visible()) draw_menu(vw, vh);
    if (ui_menu_visible() && g_peek_t > 0.01f) draw_peek_tag(vw);
    if (ui_menu_visible() && g_quitbox) draw_quitbox(vw, vh);
    if (ui_menu_visible() && H && H->capturing() >= UI_BIND_SS && H->capturing() < UI_BIND_KEY) draw_capture(vw, vh, H->capturing());
    if (g_dlg) draw_dialog(vw, vh);
    draw_toasts(vw, vh);
    draw_slot_popup();
}
