#pragma once
#include <stdint.h>

/*
 * Overlay UI: the pause menu, toast notifications and the frame-rate counter.
 * Platform independent: it lays everything out in a virtual space 1080 units tall (width follows the window)
 * and draws through the small uip_* interface, implemented per platform (pc/ui_d3d11.c).
 * Colours are 0xRRGGBBAA.
 */

enum { UI_FONT_BODY, UI_FONT_VALUE, UI_FONT_SMALL, UI_FONT_HEAD, UI_FONT_TITLE,
       UI_FONT_CAT,     /* the section names down the left (italic) */
       UI_FONT_HUGE,    /* PAUSE (italic) */
       UI_FONT_ICON,    /* the sections' symbols */
       UI_FONT_COUNT };

/* The pause menu's colours: a steel black strip down the left, gold for the accents. */
#define MENU_STRIP   0x30323AFFu
#define MENU_ACCENT  0xE8B64CFFu
#define MENU_ACCENT2 0xC98E2AFFu
#define MENU_INK     0x17120AFFu

/* ---- drawing, provided by the platform ---- */
/* rounded rectangle with a vertical gradient, optional border; feather > 0 makes a soft shadow */
void  uip_rect(float x, float y, float w, float h, float radius, uint32_t top, uint32_t bottom,
               float border, uint32_t border_col, float feather);
void  uip_text(float x, float y, int font, uint32_t col, const char *utf8);   /* y = top of the line */
float uip_text_w(int font, const char *utf8);
float uip_line_h(int font);
/* horizontal gradient rectangle (left -> right) */
void  uip_rect_hgrad(float x, float y, float w, float h, float radius, uint32_t left, uint32_t right);
/* a parallelogram: the rectangle with its top moved `skew` to the right (and the bottom left as it is) */
void  uip_skew(float x, float y, float w, float h, float skew, uint32_t top, uint32_t bottom, float border,
               uint32_t border_col, float feather);
/* The menu's pictures (the fighters' portraits from the game, the fan art, the original menu art; settings
 * menu_pictures). uip_art_next: another one (the menu opening). uip_art_toned: the current one with its face at
 * (x, y) (each picture has its own face point and size, `h` being the screen's height), in two colours (its dark
 * parts `dark`, its light parts `light`), see-through towards the left and the bottom of the shape, and cut off
 * outside the slanted shape (cx, cy, cw, ch, cskew) as uip_skew draws it. (Tests: uip_art_count / uip_art_pick
 * show each picture in turn; pick returns its name.) */
int   uip_art_available(void);
void  uip_art_next(void);
int   uip_art_count(void);
const char *uip_art_pick(int i);
void  uip_art_toned(float x, float y, float h, float alpha, uint32_t dark, uint32_t light,
                    float cx, float cy, float cw, float ch, float cskew);
/* Save state pictures: one per slot (cell 0-7) and one for the notice (8). 0x00RRGGBB pixels, at most
 * UI_THUMB_W x UI_THUMB_H (bigger ones are shrunk); NULL takes it away. */
#define UI_THUMB_W 256
#define UI_THUMB_H 192
#define UI_THUMB_CELLS 9
void  uip_thumb_set(int cell, const uint32_t *pixels, int w, int h, int shape_x1000);   /* shape: as shown, 1333 = 4:3 */
int   uip_thumb_aspect_x1000(int cell);                 /* width / height x 1000, 0 = none */
int   uip_thumb_shape_x1000(int cell);                  /* the shape to show it at (4:3, or wider) */
void  uip_thumb(int cell, float x, float y, float w, float h, float radius, float alpha);
/* The screen filter's preview card: the paused game close up through the filter as it is set, made by the
 * platform at exactly the card's size in pixels, cut off along the card's slanted outline (as uip_skew). */
void  uip_preview(float x, float y, float w, float h, float skew, float alpha);

/* ---- input ---- */
enum { UI_UP, UI_DOWN, UI_LEFT, UI_RIGHT, UI_OK, UI_BACK, UI_PREV_TAB, UI_NEXT_TAB, UI_CLOSE, UI_X, UI_Y };
/* the menu's sections, down the left */
enum { UI_PAGE_RESUME, UI_PAGE_SAVES, UI_PAGE_PICTURE, UI_PAGE_SOUND, UI_PAGE_CONTROLS, UI_PAGE_SYSTEM, UI_PAGE_ONLINE,
       UI_PAGE_QUIT };
enum { UI_DEV_KEYBOARD, UI_DEV_PAD };

/* ---- services the menu needs from the platform ---- */
typedef struct {
    void        (*settings_changed)(void);          /* apply g_settings and save them */
    const char *(*controller_name)(int index);      /* NULL when not connected */
    const char *(*binding_name)(int action);        /* "X", "RB", "VIEW"... for buttons 1-6, start, coin */
    void        (*start_capture)(int action);       /* remap: wait for the next button press */
    int         (*capturing)(void);                 /* index being captured, or -1 */
    void        (*reset_bindings)(void);
    int         (*get_deadzone)(void);              /* percent */
    void        (*set_deadzone)(int percent);
    void        (*operator_menu)(void);
    void        (*restart)(void);
    void        (*quit)(void);
    int         (*monitor_count)(void);
    const char *(*monitor_name)(int index);
    int         (*gpu_count)(void);
    const char *(*gpu_name)(int index);
    /* online play (pc/netplay.c) */
    int         (*online_active)(void);
    const char *(*online_status)(void);
    const char *(*local_address)(void);
    void        (*online_host)(void);
    void        (*online_join)(void);
    void        (*online_leave)(void);
    int         (*online_ping)(void);           /* ms, -1 unknown */
    /* save states (slots 1-8): state 0 empty, 1 can be loaded, 2 from another version */
    int         (*slots_allowed)(void);
    int         (*slot_state)(int n);
    const char *(*slot_when)(int n);
    int         (*slot_selected)(void);         /* the quick slot */
    void        (*slot_select)(int n);
    void        (*slot_save)(int n);
    void        (*slot_load)(int n);
    void        (*slot_delete)(int n);
    /* the save state buttons (pad.h SS_*): their key or controller buttons as text, the hold button (SRC_*) */
    const char *(*save_key_text)(int ss, int pad);
    int         (*get_ss_hold)(void);
    void        (*set_ss_hold)(int src);
    /* Sound output: the PC's playback devices (g_settings.audio_device holds the chosen one's name) */
    int         (*audio_device_count)(void);
    const char *(*audio_device_name)(int index);
    /* the keyboard controls: back to the defaults for one player (0/1) */
    void        (*reset_keys)(int player);
} UiHost;
/* binding actions from 32 on are the save state buttons (32 + SS_*), from 64 the keyboard controls (64 + player * 16 +
 * pad.h KB_*): start_capture / capturing / binding_name take them too */
#define UI_BIND_SS 32
#define UI_BIND_KEY 64

void ui_init(const UiHost *host);
void ui_menu_toggle(int device);
void ui_menu_set_page(int page);  /* UI_PAGE_*: the section the menu shows (before opening it): opens inside it */
void ui_menu_set_focus(int inside);   /* (tests) the two-step menu: 0 choosing a section, 1 inside its page */
void ui_menu_peek(int held);     /* every frame: is the Peek button (Y, P, the middle mouse button) held? */
void ui_menu_test_peek(void);    /* (tests) hold Peek */
void ui_menu_test_row(const char *label);   /* (tests) choose the row with this label on the open page */
void ui_menu_test_quitbox(void); /* (tests) open the Quit box */
/* The mouse over the menu (Menu mouse), in the menu's own coordinates (1080 units tall, as ui_draw): pointing at a
 * row chooses it, a click does what a press of A would, right click is B, the wheel moves up and down. */
enum { UI_MOUSE_MOVE, UI_MOUSE_LEFT, UI_MOUSE_RIGHT, UI_MOUSE_WHEEL_UP, UI_MOUSE_WHEEL_DOWN };
void ui_mouse(int event, float x, float y);
int  ui_menu_mouse_on(void);      /* the menu is open and Menu mouse is on: mouse events are wanted */
int  ui_menu_pointer_shown(void); /* ... and the pointer is in use (not hidden because the controller took over) */
/* A notice with a slot's picture (thumbnail cell) at the top left: quick save, load, choosing the slot. */
void ui_slot_popup(int cell, const char *title, const char *line);
int  ui_menu_visible(void);      /* drawn (including the closing animation) */
int  ui_menu_wants_pause(void);  /* the game should stay paused */
void ui_key(int key, int device);
void ui_toast(const char *msg);
void ui_update(float dt);
void ui_draw(float vw, float vh, float fps);
float ui_backdrop(void);         /* 0..1: how much to darken and blur the game behind the menu */
/* A line of text being typed in the menu (the address on the Online page). While ui_text_editing(), the
 * platform sends characters here instead of menu keys: printable ASCII, 8 = backspace, 13 = accept, 27 = cancel. */
int  ui_text_editing(void);
void ui_text_input(int ch);
/* A message box over everything (online play: waiting for the other player, the game has ended...). The body
 * may have several lines. key / label: the hint at the bottom ("Esc", "Cancel"). title = NULL takes it away. */
void ui_dialog(const char *title, const char *body, const char *key, const char *label);
/* A small notice at the top of the picture until it is set to NULL ("Waiting for the other player"). */
void ui_notice(const char *text);
