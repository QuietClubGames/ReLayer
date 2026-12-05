/*
 * Windows side of the overlay menu: turns keyboard and controller input into menu actions, implements the
 * services the menu needs (settings, remapping, restart...), and applies settings to the renderer and audio.
 */
#include "menu_host.h"
#include "../ui/ui.h"
#include "../ui/settings.h"
#include "pad.h"
#include "video.h"
#include "../core/log.h"
#include "../core/hw.h"
#include "d3d11_present.h"
#include "game.h"
#include "netplay.h"
#include "savestates.h"
#include "audio.h"
#include <time.h>
#include <windows.h>
#include <shellapi.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int g_hd_enabled, g_hd_scale_override, g_hd_affine, g_hd_scale_cap;
float hd_d3d_gpu_ms(void);
int hd_d3d_scale(void);
extern float g_blit_dim, g_blit_blur, g_blit_scan;
extern int g_blit_crt;
extern int g_blit_smooth;
int g_volume = 100;            /* 0-100, mute folded in */
int g_test_pulse;              /* frames left of a simulated operator test-button press */

static int g_capture = -1;
static float g_capture_t;
static int g_cap_block;        /* the Enter / Space that opened a key's box, while it's still down (its repeats) */

/* ---------------------------------------------------------------- settings */
static int g_applied_display = -1, g_applied_size = -1, g_applied_monitor = -1, g_applied_quality = -1, g_applied_wide = -1;
extern int32_t g_gte_wide_want;   /* gte.c: how much 3D scenes are squeezed (3072 = 16:9, 4096 = off) */
extern int g_hd_wide_hud, g_wide_sides;

static void apply(int save) {
    g_aspect_mode = g_settings.aspect;
    int wide_window = g_settings.aspect == ASPECT_WIDE;
    if (g_settings.display_mode != g_applied_display || g_settings.window_size != g_applied_size ||
        g_settings.monitor != g_applied_monitor || wide_window != g_applied_wide) {
        g_applied_wide = wide_window;
        video_apply_display(g_settings.display_mode, g_settings.window_size, g_settings.monitor);
        g_applied_display = g_settings.display_mode;
        g_applied_size = g_settings.window_size;
        g_applied_monitor = g_settings.monitor;
    }
    if (g_settings.quality != g_applied_quality) { g_hd_scale_cap = 8; g_applied_quality = g_settings.quality; }
    if (!netplay_active())          /* online, the host's choice (netplay.c), so both games run the same */
        g_gte_wide_want = g_settings.aspect == ASPECT_WIDE && g_settings.enhanced ? 3072 : 4096;
    else if (g_gte_wide_want != 4096) g_aspect_mode = ASPECT_WIDE;   /* online, the host chose widescreen */
    g_hd_wide_hud = g_settings.wide_hud;
    g_wide_sides = g_settings.wide_sides;
    if (!netplay_active()) {        /* online, these are the host's for the whole session */
        g_unlock_all = g_settings.unlock_all;
        g_uncensored = g_settings.uncensored;
    }
    g_hd_enabled = g_settings.enhanced;
    g_hd_scale_override = settings_quality_scale(g_settings.quality);
    g_hd_affine = !g_settings.perspective;
    g_blit_smooth = g_settings.filter == 1;
    g_blit_scan = g_settings.filter == 2 ? 1.0f : 0.0f;
    g_blit_crt = g_settings.filter == 3 ? 1 : g_settings.filter == 4 ? 2 : 0;
    g_volume = g_settings.mute ? 0 : g_settings.volume;     /* (menu_host_frame: quiet behind other windows) */
    audio_set_device(g_settings.audio_device);              /* (does nothing unless it changed) */
    if (save) settings_save(&g_settings, "settings.ini");
    /* the log notes every change of the picture settings, so a report of a display problem shows what was set */
    static int logged[6] = {-1, -1, -1, -1, -1, -1};
    int now[6] = {g_settings.display_mode, g_settings.enhanced, g_settings.quality, g_settings.filter,
                  g_settings.aspect, g_settings.perspective};
    if (memcmp(now, logged, sizeof now)) {
        rt_log("settings: display %d, enhanced %d, quality %d, filter %d, shape %d, perspective %d",
               now[0], now[1], now[2], now[3], now[4], now[5]);
        memcpy(logged, now, sizeof now);
    }
}

static void host_settings_changed(void) { apply(1); }

static const char *host_controller_name(int i) { return pad_player_name(i); }
/* a key's name on screen: the layout's own character for the punctuation keys */
static const char *key_label(int vk) {
    static const struct { int vk; const char *s; } names[] = {
        {VK_LSHIFT, "L Shift"}, {VK_RSHIFT, "R Shift"}, {VK_LCONTROL, "L Ctrl"}, {VK_RCONTROL, "R Ctrl"},
        {VK_LMENU, "L Alt"}, {VK_RMENU, "R Alt"}, {VK_CAPITAL, "Caps Lock"}, {VK_PRIOR, "Page Up"}, {VK_NEXT, "Page Down"},
    };
    static char b[4][8];
    static int k;
    if (vk <= 0) return "";
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) if (names[i].vk == vk) return names[i].s;
    if ((vk >= 0xBA && vk <= 0xC0) || (vk >= 0xDB && vk <= 0xE2)) {
        const UINT c = MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_CHAR) & 0x7FFF;
        if (c > 32 && c < 127) { k = (k + 1) & 3; snprintf(b[k], sizeof b[k], "%c", (char)c); return b[k]; }
    }
    return padmap_key_name(vk);
}
static const char *host_binding_name(int action) {
    if (action >= UI_BIND_KEY) {
        const int pl = (action - UI_BIND_KEY) / 16, k = (action - UI_BIND_KEY) % 16;
        return pl < 2 && k < KB_COUNT ? key_label(pad_map()->key[pl][k]) : "";
    }
    return padmap_display_name(pad_map()->src[action][0]);
}
static void host_start_capture(int action) {
    g_capture = action;
    g_capture_t = 0;
    /* the key that opened the box (Enter, Space, or a player's Button 1 with Game buttons in the menu) isn't taken
     * from its repeats while it's still down */
    const int open_keys[4] = {VK_RETURN, VK_SPACE, pad_map()->key[0][KB_B1], pad_map()->key[1][KB_B1]};
    g_cap_block = 0;
    for (int i = 0; i < 4 && !g_cap_block; i++) if (open_keys[i] && video_key(open_keys[i])) g_cap_block = open_keys[i];
}
static int host_capturing(void) { return g_capture; }
static void host_reset_bindings(void) {      /* the controller's buttons and the save state buttons (not the keyboard's) */
    PadMap *m = pad_map();
    float dz = m->stick_deadzone;
    int keys[2][KB_COUNT];
    memcpy(keys, m->key, sizeof keys);
    padmap_defaults(m);
    m->stick_deadzone = dz;
    memcpy(m->key, keys, sizeof keys);
    pad_save_map();
}
static void host_reset_keys(int player) {
    PadMap *m = pad_map();
    padmap_key_defaults(m, player);
    for (int k = 0; k < KB_COUNT; k++)          /* (a default key the other player has goes back to theirs too) */
        for (int j = 0; j < KB_COUNT; j++)
            if (m->key[!player][j] == m->key[player][k]) { padmap_key_defaults(m, !player); j = KB_COUNT; k = KB_COUNT; }
    pad_save_map();
}
static int host_get_deadzone(void) { return (int)lroundf(pad_map()->stick_deadzone * 100); }
static void host_set_deadzone(int p) { pad_map()->stick_deadzone = (float)p / 100.0f; pad_save_map(); }
static void host_operator_menu(void) { ui_key(UI_CLOSE, UI_DEV_KEYBOARD); g_test_pulse = 8; }
/* Start the program again: the same command line with the online-play options taken out and `netplay_args`
 * (plain ASCII, "" = ordinary play) put in. */
static void append_arg(wchar_t *cmd, size_t cap, const wchar_t *a) {
    size_t n = wcslen(cmd);
    if (n && n + 1 < cap) cmd[n++] = L' ';
    if (n + 1 < cap) cmd[n++] = L'"';
    for (const wchar_t *p = a;; p++) {           /* quoting as CommandLineToArgvW reads it back */
        size_t slashes = 0;
        while (*p == L'\\') { p++; slashes++; }
        size_t k = !*p ? slashes * 2 : *p == L'"' ? slashes * 2 + 1 : slashes;
        while (k-- && n + 1 < cap) cmd[n++] = L'\\';
        if (!*p) break;
        if (n + 1 < cap) cmd[n++] = *p;
    }
    if (n + 1 < cap) cmd[n++] = L'"';
    cmd[n] = 0;
}
void menu_host_relaunch(const char *netplay_args) {
    settings_save(&g_settings, "settings.ini");
    static wchar_t cmd[8192];
    cmd[0] = 0;
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 0; argv && i < argc; i++) {
        if (i > 0 && (!wcscmp(argv[i], L"--netplay-host") || !wcscmp(argv[i], L"--netplay-join") ||
                      !wcscmp(argv[i], L"--netplay-delay"))) { i++; continue; }
        append_arg(cmd, sizeof cmd / sizeof cmd[0], argv[i]);
    }
    if (argv) LocalFree(argv);
    if (netplay_args && *netplay_args) {
        size_t k = wcslen(cmd);
        cmd[k++] = L' ';
        for (const char *c = netplay_args; *c && k + 1 < sizeof cmd / sizeof cmd[0]; c++) cmd[k++] = (wchar_t)(unsigned char)*c;
        cmd[k] = 0;
    }
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    rt_log("restarting%s%s", netplay_args && *netplay_args ? " with " : "", netplay_args ? netplay_args : "");
    eeprom_flush();
    rt_log_close();                 /* so the new copy can keep this run's log as fgtlayer.old.log */
    if (CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        exit(0);
    }
    ui_toast("Couldn't restart");
}
/* A restart is always for ordinary play: the options that started (or tried to start) an online game are left
 * out, or a restart after a cancelled or failed one would wait for the other player again. */
static void host_restart(void) { menu_host_relaunch(""); }

/* ---------------------------------------------------------------- online play */
static int host_online_active(void) { return netplay_active(); }
static const char *host_online_status(void) { return netplay_status(); }
static int host_online_ping(void) { return netplay_ping(); }
static const char *host_local_address(void) {
    static char s[96];
    snprintf(s, sizeof s, "%s    port %d", netplay_local_address(), g_settings.online_port);
    return s;
}
static void host_online_host(void) {
    char a[96];
    snprintf(a, sizeof a, "--netplay-host %d --netplay-delay %d", g_settings.online_port, g_settings.online_delay);
    menu_host_relaunch(a);
}
static void host_online_join(void) {
    char a[160];
    if (strchr(g_settings.online_address, ':')) snprintf(a, sizeof a, "--netplay-join %s", g_settings.online_address);
    else snprintf(a, sizeof a, "--netplay-join %s:%d", g_settings.online_address, g_settings.online_port);
    menu_host_relaunch(a);
}
static void host_online_leave(void) { menu_host_relaunch(""); }

/* Ctrl+V while typing an address */
static void paste_text(void) {
    if (!OpenClipboard(NULL)) return;
    HANDLE h = GetClipboardData(CF_TEXT);
    const char *t = h ? (const char *)GlobalLock(h) : NULL;
    if (t) {
        for (int k = 0; *t && k < 80; t++, k++) {
            char c = *t;
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == ':' || c == '-') ui_text_input(c);
            else if (c >= 'A' && c <= 'Z') ui_text_input(c + 32);
        }
        GlobalUnlock(h);
    }
    CloseClipboard();
}
static void host_quit(void) { exit(0); }
static int host_monitor_count(void) { return video_monitor_count(); }
static const char *host_monitor_name(int i) { return video_monitor_name(i); }
static int host_gpu_count(void) { return d3d_gpu_count(); }
static const char *host_gpu_name(int i) { return d3d_gpu_name(i); }

/* ---------------------------------------------------------------- save states */
/* the slots' pictures go to the menu (thumbnail cells 0-7) when they change */
static uint32_t g_pic_version[SAVE_SLOTS];
static void slot_pictures(void) {
    for (int i = 0; i < SAVE_SLOTS; i++) {
        const SaveSlotInfo *si = savestates_slot(i);
        if (si->version == g_pic_version[i]) continue;
        g_pic_version[i] = si->version;
        uip_thumb_set(i, si->pic, si->pic_w, si->pic_h, si->pic_shape_x1000);
    }
}
static int host_slots_allowed(void) { return !netplay_active(); }
static int host_slot_state(int n) {
    const SaveSlotInfo *si = savestates_slot(n - 1);
    return !si || !si->exists ? 0 : si->usable ? 1 : 2;
}
static const char *host_slot_when(int n) {
    static char b[SAVE_SLOTS][48];
    const SaveSlotInfo *si = savestates_slot(n - 1);
    if (!si || !si->exists) return "";
    char *o = b[n - 1];
    time_t t = (time_t)si->time;
    struct tm lt;
    o[0] = 0;
    if (localtime_s(&lt, &t) == 0) {
        SYSTEMTIME st;
        memset(&st, 0, sizeof st);
        st.wYear = (WORD)(lt.tm_year + 1900); st.wMonth = (WORD)(lt.tm_mon + 1); st.wDay = (WORD)lt.tm_mday;
        st.wHour = (WORD)lt.tm_hour; st.wMinute = (WORD)lt.tm_min;
        char d[32] = "", tm[16] = "";
        GetDateFormatA(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &st, NULL, d, sizeof d);
        GetTimeFormatA(LOCALE_USER_DEFAULT, TIME_NOSECONDS, &st, NULL, tm, sizeof tm);
        snprintf(o, 48, "%s  %s", d, tm);
    }
    return o;
}
static int host_slot_selected(void) { return g_settings.save_slot >= 1 && g_settings.save_slot <= SAVE_SLOTS ? g_settings.save_slot : 1; }
static void host_slot_select(int n) { if (n >= 1 && n <= SAVE_SLOTS && n != g_settings.save_slot) { g_settings.save_slot = n; apply(1); } }
static void host_slot_save(int n) {
    if (netplay_active()) { ui_toast("Save states are off in online play"); return; }
    savestates_save(n - 1);
}
static void host_slot_load(int n) {
    if (netplay_active()) { ui_toast("Save states are off in online play"); return; }
    int st = host_slot_state(n);
    if (st != 1) {
        char b[64];
        snprintf(b, sizeof b, st == 0 ? "Slot %d is empty" : "Slot %d is from another version of ReLayer", n);
        ui_toast(b);
        return;
    }
    savestates_load(n - 1);
}
static void host_slot_delete(int n) {
    savestates_delete(n - 1);
    char b[48];
    snprintf(b, sizeof b, "Slot %d deleted", n);
    ui_toast(b);
}
static const char *host_ss_text(int ss, int pad) { return padmap_ss_text(pad_map(), ss, pad); }
static int host_ss_hold(void) { return padmap_ss_hold(pad_map()); }
static void host_set_ss_hold(int src) { padmap_set_ss_hold(pad_map(), src); pad_save_map(); }

/* the slot's notice: its picture and a line */
static void popup(int n, const char *line) {
    char title[32];
    snprintf(title, sizeof title, "Slot %d", n);
    ui_slot_popup(n - 1, title, line);
}
static void slots_step(int dir) {
    int n = host_slot_selected() + dir;
    if (n < 1) n = SAVE_SLOTS;
    if (n > SAVE_SLOTS) n = 1;
    g_settings.save_slot = n;
    apply(1);
    int st = host_slot_state(n);
    popup(n, st == 1 ? host_slot_when(n) : st == 0 ? "Empty" : "Another version");
}

static const UiHost k_host = {
    host_settings_changed, host_controller_name, host_binding_name, host_start_capture, host_capturing,
    host_reset_bindings, host_get_deadzone, host_set_deadzone, host_operator_menu, host_restart, host_quit,
    host_monitor_count, host_monitor_name, host_gpu_count, host_gpu_name,
    host_online_active, host_online_status, host_local_address, host_online_host, host_online_join, host_online_leave,
    host_online_ping,
    host_slots_allowed, host_slot_state, host_slot_when, host_slot_selected, host_slot_select, host_slot_save,
    host_slot_load, host_slot_delete, host_ss_text, host_ss_hold, host_set_ss_hold,
    audio_device_count, audio_device_name,
    host_reset_keys,
};

void menu_host_init(void) {
    ui_init(&k_host);
    apply(0);
}

/* ---------------------------------------------------------------- input */
static uint32_t g_prev_held;
static int g_prev_dir;
static float g_dir_timer;
static int g_combo_latched;
static int g_prev_connected[2];

/* Open or close the menu. Without Direct3D it can't be drawn, and an invisible menu would pause the game
 * for no visible reason (it looks like a freeze), so then it doesn't open. */
static void menu_toggle(int dev) {
    if (!ui_menu_visible() && !video_menu_drawable()) {
        static int told;
        if (!told) { told = 1; rt_log("menu: can't be shown without Direct3D, not opened"); }
        return;
    }
    ui_menu_toggle(dev);
}

/* A save state button (pad.h SS_*), from the keyboard or a controller. */
static void ss_do(int ss, int dev) {
    switch (ss) {
    case SS_SAVE: host_slot_save(host_slot_selected()); break;
    case SS_LOAD: host_slot_load(host_slot_selected()); break;
    case SS_PREV: slots_step(-1); break;
    case SS_NEXT: slots_step(1); break;
    case SS_UNDO:
        if (netplay_active()) ui_toast("Save states are off in online play");
        else if (!savestates_can_undo()) ui_toast("No load to undo");
        else savestates_undo();
        break;
    case SS_PAGE:
        if (!ui_menu_visible() || !ui_menu_wants_pause()) { ui_menu_set_page(UI_PAGE_SAVES); menu_toggle(dev); }
        else ui_key(UI_CLOSE, dev);
        break;
    }
}

/* Alt+Enter / F11: window <-> the full-screen mode last used (borderless unless exclusive was chosen) */
static int g_last_full = DISPLAY_BORDERLESS;
static void toggle_fullscreen(void) {
    if (g_settings.display_mode == DISPLAY_WINDOW) g_settings.display_mode = g_last_full;
    else { g_last_full = g_settings.display_mode; g_settings.display_mode = DISPLAY_WINDOW; }
    apply(1);
    ui_toast(g_settings.display_mode == DISPLAY_WINDOW ? "Window" :
             g_settings.display_mode == DISPLAY_EXCLUSIVE ? "Exclusive full screen" : "Borderless full screen");
}

/* Auto quality: step the resolution down (never up) only when frames are really being missed.
 * The GPU timer alone is not enough: a fast card clocks itself down for a game this light, so its
 * per-frame time can look high (8-16 ms on an RTX 5070 Ti) while every frame still makes the refresh.
 * So: missed refreshes (from DXGI frame statistics) in two 3-second windows in a row, with the high-res
 * pass taking a real share of the frame. */
static void auto_quality(void) {
    static int frames, last_total = -1, bad_windows;
    if (++frames < 180) return;
    frames = 0;
    int total = d3d_repeats_total();
    int missed = (total >= 0 && last_total >= 0) ? total - last_total : 0;
    last_total = total;
    if (!g_settings.enhanced || g_settings.quality != QUALITY_AUTO || total < 0) { bad_windows = 0; return; }
    int sc = hd_d3d_scale();
    bad_windows = (missed >= 6 && hd_d3d_gpu_ms() > 6.0f) ? bad_windows + 1 : 0;
    if (sc > 2 && bad_windows >= 2) {
        bad_windows = 0;
        g_hd_scale_cap = sc - 1;
        char b[96];
        snprintf(b, sizeof b, "Quality lowered to %d\xC3\x97 to keep 60 fps", sc - 1);
        ui_toast(b);
        rt_log("auto quality: %d missed refreshes, GPU %.1f ms at %dx, capping at %dx", missed, hd_d3d_gpu_ms(), sc, sc - 1);
    }
}

/* the keys that keep their own job in the menu, even when a player's game key (Game buttons in the menu) */
static int menu_key(int vk) {
    switch (vk) {
    case VK_UP: case VK_DOWN: case VK_LEFT: case VK_RIGHT: case VK_RETURN: case VK_SPACE: case VK_ESCAPE: case VK_BACK:
    case VK_TAB: case 'Q': case 'E': case VK_PRIOR: case VK_NEXT: case VK_F5: case VK_DELETE: case 'P': return 1;
    }
    return 0;
}

static void keyboard(void) {
    int vk;
    if (g_cap_block && !video_key(g_cap_block)) g_cap_block = 0;
    while ((vk = video_pop_key()) != 0) {
        if (g_capture >= UI_BIND_KEY) {               /* a keyboard control's box: the next key becomes it, Esc cancels */
            if (vk == g_cap_block) continue;
            if (vk == VK_ESCAPE) { g_capture = -1; ui_toast("Cancelled"); continue; }
            if (vk == VK_F11) { toggle_fullscreen(); continue; }
            int v = vk;                               /* Shift, Ctrl, Alt: the left or the right one */
            if (v == VK_SHIFT) v = GetAsyncKeyState(VK_RSHIFT) & 0x8000 ? VK_RSHIFT : VK_LSHIFT;
            if (v == VK_CONTROL) v = GetAsyncKeyState(VK_RCONTROL) & 0x8000 ? VK_RCONTROL : VK_LCONTROL;
            if (v == VK_MENU) v = GetAsyncKeyState(VK_RMENU) & 0x8000 ? VK_RMENU : VK_LMENU;
            const int pl = (g_capture - UI_BIND_KEY) / 16, k = (g_capture - UI_BIND_KEY) % 16;
            if (padmap_key_reserved(v)) { ui_toast("That key is kept for the menu and the PC"); continue; }
            if (!padmap_set_key(pad_map(), pl, k, v)) { ui_toast("That key is a save state key"); continue; }
            pad_save_map();
            g_capture = -1;
            continue;
        }
        if (vk == VK_F11) { toggle_fullscreen(); continue; }
        if (vk == VK_F9) {
            g_settings.enhanced = !g_settings.enhanced;
            apply(1);
            ui_toast(g_settings.enhanced ? "Enhanced graphics" : "Original arcade graphics");
            continue;
        }
        /* the save state keys (Controls > Save states; F5 quick save, F8 load, F6 / F7 the slot, F4 undo, F1 the
         * SAVES page by default). In the menu only the SAVES page key works (it closes the menu again). */
        if (g_capture < 0 && !ui_text_editing()) {
            int ss = -1;
            for (int i = 0; i < SS_COUNT; i++) if (pad_map()->ss_key[i] == vk) ss = i;
            if (ss == SS_PAGE || (ss >= 0 && !ui_menu_visible())) { ss_do(ss, UI_DEV_KEYBOARD); continue; }
        }
        if (g_capture >= UI_BIND_SS) {                /* a save state button's box: Esc cancels, another key becomes its key */
            if (vk == VK_ESCAPE) { g_capture = -1; continue; }
            int menu_key = vk == VK_RETURN || vk == VK_SPACE || vk == VK_TAB || vk == VK_BACK || vk == VK_UP ||
                           vk == VK_DOWN || vk == VK_LEFT || vk == VK_RIGHT || vk == VK_F9 || vk == VK_F11 || vk == VK_F2;
            if (menu_key) { ui_toast("That key is kept for the menu and the game"); continue; }
            if (padmap_is_game_key(pad_map(), vk)) { ui_toast("That key is a game key (Show: Keyboard)"); continue; }
            padmap_set_ss_key(pad_map(), g_capture - UI_BIND_SS, vk);
            pad_save_map();
            g_capture = -1;
            continue;
        }
        if (g_capture >= 0) {                         /* remapping: Esc cancels, other keys are ignored */
            if (vk == VK_ESCAPE) { g_capture = -1; ui_toast("Remapping cancelled"); }
            continue;
        }
        if (!ui_menu_visible() || !ui_menu_wants_pause()) {
            if (vk == VK_ESCAPE || vk == VK_TAB) menu_toggle(UI_DEV_KEYBOARD);
            continue;
        }
        if (ui_text_editing()) {                      /* typing an address (Online page) */
            int ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
            if (vk == VK_RETURN) ui_text_input(13);
            else if (vk == VK_ESCAPE) ui_text_input(27);
            else if (vk == VK_BACK) ui_text_input(8);
            else if (ctrl && vk == 'V') paste_text();
            else if (ctrl) {}
            else if (vk >= '0' && vk <= '9' && !shift) ui_text_input(vk);
            else if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) ui_text_input('0' + (vk - VK_NUMPAD0));
            else if (vk >= 'A' && vk <= 'Z') ui_text_input(vk + 32);
            else if (vk == VK_OEM_PERIOD || vk == VK_DECIMAL) ui_text_input('.');
            else if (vk == VK_OEM_MINUS || vk == VK_SUBTRACT) ui_text_input('-');
            else if (vk == VK_OEM_1 && shift) ui_text_input(':');
            continue;
        }
        switch (vk) {
        case VK_UP: ui_key(UI_UP, UI_DEV_KEYBOARD); break;
        case VK_DOWN: ui_key(UI_DOWN, UI_DEV_KEYBOARD); break;
        case VK_LEFT: ui_key(UI_LEFT, UI_DEV_KEYBOARD); break;
        case VK_RIGHT: ui_key(UI_RIGHT, UI_DEV_KEYBOARD); break;
        case VK_RETURN: case VK_SPACE: ui_key(UI_OK, UI_DEV_KEYBOARD); break;
        case VK_ESCAPE: case VK_BACK: ui_key(UI_BACK, UI_DEV_KEYBOARD); break;
        case VK_TAB: ui_key(UI_CLOSE, UI_DEV_KEYBOARD); break;
        case 'Q': case VK_PRIOR: ui_key(UI_PREV_TAB, UI_DEV_KEYBOARD); break;
        case 'E': case VK_NEXT: ui_key(UI_NEXT_TAB, UI_DEV_KEYBOARD); break;
        case VK_F5: ui_key(UI_X, UI_DEV_KEYBOARD); break;          /* the SAVES page: save here */
        case VK_DELETE: ui_key(UI_Y, UI_DEV_KEYBOARD); break;      /* the SAVES page: delete */
        }
    }
}

/* Game buttons in the menu (System; for arcade cabinets; the same design as ReFury and the other recomps): Button 1
 * chooses, Button 2 goes back, Buttons 3 and 4 the previous / next tab, the directions move, Start goes back to
 * the game. Buttons 5 and 6 do nothing in the menu. */
static const int k_game_ui[6] = {UI_OK, UI_BACK, UI_PREV_TAB, UI_NEXT_TAB, -1, -1};

/* the controller buttons of game button t (0-5) for the menu: only those the menu doesn't use already (not A B X Y
 * LB RB Start Back or the D-pad, which keep their own jobs), for arcade sticks whose buttons sit elsewhere (LT, RT,
 * the stick clicks); none unless Game buttons in the menu is on */
static uint32_t game_sources(int t) {
    if (!g_settings.menu_game_buttons || k_game_ui[t] < 0) return 0;
    const uint32_t menu_own = (1u << SRC_A) | (1u << SRC_B) | (1u << SRC_X) | (1u << SRC_Y) | (1u << SRC_LB) |
                              (1u << SRC_RB) | (1u << SRC_START) | (1u << SRC_BACK) | (1u << SRC_DUP) |
                              (1u << SRC_DDOWN) | (1u << SRC_DLEFT) | (1u << SRC_DRIGHT);
    const PadMap *m = pad_map();
    return padmap_input_sources(m, MAP_B1 + t) &
           ~(menu_own | padmap_input_sources(m, MAP_START) | padmap_input_sources(m, MAP_COIN));
}

/* The players' keyboard game keys in the menu (Game buttons in the menu), as game_sources for the controller. A
 * key with a job of its own in the menu (menu_key: the arrows, Enter, Esc, Q / E...) keeps that job instead. */
static void game_keys(float dt) {
    static uint8_t before[2][KB_COUNT];
    static int prev_dir;
    static float dir_t;
    const PadMap *m = pad_map();
    const int on = g_settings.menu_game_buttons && video_focused() && g_capture < 0 && !ui_text_editing();
    uint8_t now[2][KB_COUNT];      /* (followed even while off, so a key still down after a box closes isn't a press) */
    for (int pl = 0; pl < 2; pl++)
        for (int k = 0; k < KB_COUNT; k++) now[pl][k] = m->key[pl][k] && video_key(m->key[pl][k]);
    if (on && ui_menu_visible() && ui_menu_wants_pause()) {
        int dir = 0;
        for (int pl = 0; pl < 2; pl++) {
            for (int t = 0; t < 6; t++) {
                const int k = KB_B1 + t;
                if (k_game_ui[t] >= 0 && now[pl][k] && !before[pl][k] && !menu_key(m->key[pl][k])) ui_key(k_game_ui[t], UI_DEV_KEYBOARD);
            }
            /* (not while this player's coin key is down: that Start is Coin + Start opening the menu, TRACKER 6h) */
            if (now[pl][KB_START] && !before[pl][KB_START] && !now[pl][KB_COIN] && !menu_key(m->key[pl][KB_START]))
                ui_key(UI_CLOSE, UI_DEV_KEYBOARD);
            for (int d = 0; d < 4; d++) if (now[pl][KB_UP + d] && !menu_key(m->key[pl][KB_UP + d])) dir |= 1 << d;
        }
        int fire = 0;                                 /* (with key repeat, as the controller's directions) */
        if (dir != prev_dir) { fire = dir != 0; dir_t = 0.38f; }
        else if (dir) { dir_t -= dt; if (dir_t <= 0) { fire = 1; dir_t = 0.085f; } }
        if (fire) {
            if (dir & 1) ui_key(UI_UP, UI_DEV_KEYBOARD);
            else if (dir & 2) ui_key(UI_DOWN, UI_DEV_KEYBOARD);
            else if (dir & 4) ui_key(UI_LEFT, UI_DEV_KEYBOARD);
            else if (dir & 8) ui_key(UI_RIGHT, UI_DEV_KEYBOARD);
        }
        prev_dir = dir;
    } else {
        prev_dir = 0;
    }
    memcpy(before, now, sizeof before);
}

/* any player's game key held (the menu has just closed: menu_host_input_blocked) */
static int game_key_held(void) {
    const PadMap *m = pad_map();
    for (int pl = 0; pl < 2; pl++)
        for (int k = 0; k < KB_COUNT; k++) if (m->key[pl][k] && video_key(m->key[pl][k])) return 1;
    return 0;
}

static void controller(float dt) {
    uint32_t held = pad_held_all();
    uint32_t pressed = held & ~g_prev_held;
    const PadMap *m = pad_map();
    uint32_t coin_bit = 1u << m->src[MAP_COIN][0], start_bit = 1u << m->src[MAP_START][0];

    /* hot-plug notices */
    for (int i = 0; i < 2; i++) {
        int c = pad_player_connected(i);
        if (c != g_prev_connected[i]) {
            char b[64];
            snprintf(b, sizeof b, "Controller %d %s", i + 1, c ? "connected" : "disconnected");
            ui_toast(b);
            g_prev_connected[i] = c;
        }
    }

    /* a keyboard control's box listens to the keyboard; B on a controller cancels it */
    if (g_capture >= UI_BIND_KEY) {
        g_capture_t += dt;
        if ((pressed & (1u << SRC_B)) || g_capture_t > 10.0f) { g_capture = -1; ui_toast("Cancelled"); g_combo_latched = 1; }
        g_prev_held = held;
        return;
    }

    /* remapping a save state button: a button on its own (pressed and let go), or held while another is pressed */
    if (g_capture >= UI_BIND_SS) {
        static int first = -1;
        g_capture_t += dt;
        int hold = -1, btn = -1;
        if (first < 0) {
            if (pressed) { first = 0; while (!(pressed & (1u << first))) first++; g_capture_t = 0; }
            else if (g_capture_t > 8.0f) g_capture = -1;
        } else if (pressed & ~(1u << first)) {
            uint32_t p = pressed & ~(1u << first);
            int s2 = 0;
            while (!(p & (1u << s2))) s2++;
            hold = first; btn = s2;
        } else if (!(held & (1u << first))) {
            hold = SRC_NONE; btn = first;
        }
        if (btn > 0) {
            int warn = padmap_set_ss_pad(pad_map(), g_capture - UI_BIND_SS, hold, btn);
            pad_save_map();
            char b[128];
            if (warn & 1) { snprintf(b, sizeof b, "%s is also a game button: the game won't see it now", padmap_display_name(btn)); ui_toast(b); }
            if (warn & 2) { snprintf(b, sizeof b, "The game gets %s only when it's let go now", padmap_display_name(hold)); ui_toast(b); }
            g_capture = -1;
            g_combo_latched = 1;
        }
        if (g_capture < 0) first = -1;
        g_prev_held = held;
        return;
    }

    /* remapping: the next newly pressed button (not the one that started it) */
    if (g_capture >= 0) {
        g_capture_t += dt;
        uint32_t p = pressed & ~((1u << SRC_DUP) | (1u << SRC_DDOWN) | (1u << SRC_DLEFT) | (1u << SRC_DRIGHT));
        if (p) {
            int src = 0;
            while (!(p & (1u << src))) src++;
            PadMap *mm = pad_map();
            mm->src[g_capture][0] = (uint8_t)src;
            mm->src[g_capture][1] = 0;
            pad_save_map();
            char b[64];
            snprintf(b, sizeof b, "Assigned to %s", padmap_display_name(src));
            ui_toast(b);
            g_capture = -1;
            g_combo_latched = 1;                  /* don't treat this press as anything else */
        } else if (g_capture_t > 6.0f) {
            g_capture = -1;
            ui_toast("Remapping cancelled");
        }
        g_prev_held = held;
        return;
    }

    /* The save state buttons (Controls > Save states; Back + RB quick save, LB load, D-pad left / right the slot, LT
     * undo, Y the SAVES page by default). The game doesn't see them (pad_map.c padmap_ss_filter). A held-button
     * pair comes first: a button on its own doesn't also fire when it's pressed as the second of a pair. */
    if (!ui_menu_visible() && !g_combo_latched) {
        int page = 0;
        uint32_t paired = 0;
        for (int i = 0; i < SS_COUNT; i++) {
            int h = m->ss_hold[i], b = m->ss_btn[i];
            if (b && h && (held & (1u << h)) && (pressed & (1u << b))) {
                paired |= 1u << b;
                if (i == SS_PAGE) page = 1; else ss_do(i, UI_DEV_PAD);
            }
        }
        for (int i = 0; i < SS_COUNT; i++) {
            int h = m->ss_hold[i], b = m->ss_btn[i];
            if (b && !h && (pressed & (1u << b)) && !(paired & (1u << b))) {
                if (i == SS_PAGE) page = 1; else ss_do(i, UI_DEV_PAD);
            }
        }
        if (page) {
            ss_do(SS_PAGE, UI_DEV_PAD);
            g_combo_latched = 1;
            g_prev_held = held;             /* (the press that opened it isn't also a press in the menu) */
            return;
        }
    }

    /* coin + start together opens or closes the menu */
    if ((held & coin_bit) && (held & start_bit) && (pressed & (coin_bit | start_bit)) && !g_combo_latched) {
        menu_toggle(UI_DEV_PAD);
        g_combo_latched = 1;
    }
    if (!(held & (coin_bit | start_bit))) g_combo_latched = 0;

    if (ui_menu_visible() && ui_menu_wants_pause() && !g_combo_latched) {
        /* Game buttons in the menu: a game button on a controller button the menu doesn't use (game_sources) */
        for (int t = 0; t < 6; t++) if (pressed & game_sources(t)) ui_key(k_game_ui[t], UI_DEV_PAD);
        const uint32_t own = pressed;
        if (own & (1u << SRC_A)) ui_key(UI_OK, UI_DEV_PAD);
        if (own & (1u << SRC_B)) ui_key(UI_BACK, UI_DEV_PAD);
        if (own & (1u << SRC_LB)) ui_key(UI_PREV_TAB, UI_DEV_PAD);
        if (own & (1u << SRC_RB)) ui_key(UI_NEXT_TAB, UI_DEV_PAD);
        if (own & (1u << SRC_X)) ui_key(UI_X, UI_DEV_PAD);
        if (own & (1u << SRC_Y)) ui_key(UI_Y, UI_DEV_PAD);
        if ((pressed & start_bit) && !(held & coin_bit)) ui_key(UI_CLOSE, UI_DEV_PAD);
        /* directions from the D-pad or the stick, with key repeat */
        int dir = pad_stick_dir();
        if (held & (1u << SRC_DUP)) dir |= 1;
        if (held & (1u << SRC_DDOWN)) dir |= 2;
        if (held & (1u << SRC_DLEFT)) dir |= 4;
        if (held & (1u << SRC_DRIGHT)) dir |= 8;
        int fire = 0;
        if (dir != g_prev_dir) { fire = dir != 0; g_dir_timer = 0.38f; }
        else if (dir) { g_dir_timer -= dt; if (g_dir_timer <= 0) { fire = 1; g_dir_timer = 0.085f; } }
        if (fire) {
            if (dir & 1) ui_key(UI_UP, UI_DEV_PAD);
            else if (dir & 2) ui_key(UI_DOWN, UI_DEV_PAD);
            else if (dir & 4) ui_key(UI_LEFT, UI_DEV_PAD);
            else if (dir & 8) ui_key(UI_RIGHT, UI_DEV_PAD);
        }
        g_prev_dir = dir;
    } else {
        g_prev_dir = 0;
    }
    g_prev_held = held;
}

/* Tests: FGT_KEYTEST="frame:VK:frames,...,pFRAME:XINPUT:frames,...,sFRAME:name,...,qFRAME" holds pretend keys (hex
 * virtual-key codes) or controller 1's buttons (hex XInput bits) from a frame for some frames, saves the screen as
 * keytest_<name>.bmp, and quits. Frames count from the first menu_host
 * frame, paused or not. The real keyboard is ignored meanwhile (video_fake_key). */
void d3d_request_backbuffer_save(const char *path);
static void keytest(void) {
    static int checked, on, frame;
    static char spec[2048];
    if (!checked) {
        checked = 1;
        const char *e = getenv("FGT_KEYTEST");
        if (e) { on = 1; snprintf(spec, sizeof spec, "%s", e); rt_log("keytest: %s", spec); }
    }
    if (!on) return;
    frame++;
    char tmp[2048];
    snprintf(tmp, sizeof tmp, "%s", spec);
    uint8_t want[256] = {0};
    int pad_on = 0;
    uint16_t pad_bits = 0;
    for (char *tok = strtok(tmp, ","); tok; tok = strtok(NULL, ",")) {
        int f = 0, hold = 1;
        unsigned vk = 0;
        char name[64];
        if (tok[0] == 's' && sscanf(tok + 1, "%d:%63s", &f, name) == 2 && f == frame) {
            static char path[8][96];
            static int n;
            char *pth = path[n++ & 7];
            snprintf(pth, 96, "keytest_%s.bmp", name);
            d3d_request_backbuffer_save(pth);
        } else if (tok[0] == 'p' && sscanf(tok + 1, "%d:%x:%d", &f, &vk, &hold) >= 2) {   /* pFRAME:XINPUT:frames */
            pad_on = 1;
            if (frame >= f && frame < f + hold) pad_bits |= (uint16_t)vk;
        } else if (tok[0] == 'q' && atoi(tok + 1) == frame) {
            rt_log("keytest done");
            exit(0);
        } else if (sscanf(tok, "%d:%x:%d", &f, &vk, &hold) >= 2 && frame >= f && frame < f + hold) {
            want[vk & 255] = 1;
        }
    }
    for (int k = 1; k < 256; k++) video_fake_key(k, want[k]);
    if (pad_on) pad_test_buttons(pad_bits);
}

void menu_host_frame(float dt) {
    keytest();
    slot_pictures();
    auto_quality();
    keyboard();
    controller(dt);
    game_keys(dt);
    if (menu_host_take_menu_chord() && !ui_menu_wants_pause()) menu_toggle(UI_DEV_KEYBOARD);   /* Coin + Start */
    {   /* the mouse over the open menu (Menu mouse; video_win32.c queues it with the keys) */
        int ev;
        float x, y;
        while (video_pop_mouse(&ev, &x, &y)) ui_mouse(ev, x, y);
    }
    {   /* Peek: held, not pressed (Y on any controller, P, or the middle mouse button with Menu mouse on) */
        const int focused = video_focused();
        const int held = (pad_held_all() & (1u << SRC_Y)) ||
                         (focused && (GetAsyncKeyState('P') & 0x8000)) ||
                         (focused && ui_menu_mouse_on() && (GetAsyncKeyState(VK_MBUTTON) & 0x8000));
        ui_menu_peek(held ? 1 : 0);
    }
    video_pointer_refresh();
    /* Sound in the background off: quiet while another window is in front */
    g_volume = g_settings.mute || (!g_settings.bg_sound && !video_focused()) ? 0 : g_settings.volume;
    ui_update(dt);
    float b = ui_backdrop();
    g_blit_dim = b;
    g_blit_blur = b;
}

/* While the menu has just closed, keep the button that closed it away from the game. */
int menu_host_input_blocked(void) {
    /* Only briefly: a controller that always reports something held (a resting trigger, a fight stick's
     * switch, a second device) would otherwise leave the game ignoring every control after the menu. */
    static int blocked, frames;
    if (ui_menu_wants_pause()) { blocked = 1; frames = 0; return 1; }
    if (!blocked) return 0;
    uint32_t held = pad_held_all();
    if (!held && !game_key_held()) blocked = 0;
    else if (++frames > 30) {
        rt_log("menu: controller still reports buttons %08X held after closing the menu; controls back anyway",
               (unsigned)held);
        blocked = 0;
    }
    return blocked;
}

void menu_host_cancel_capture(void) { g_capture = -1; }
int menu_host_capturing(void) { return g_capture >= 0; }
void menu_host_apply(void) { apply(1); }
