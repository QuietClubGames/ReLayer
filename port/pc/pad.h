#pragma once
#include <stdint.h>
#include "../core/s12sound.h"

/* Raw game-controller state (XInput layout: buttons bitfield, triggers 0-255, sticks -32768..32767). */
typedef struct {
    int connected;
    uint16_t buttons;
    uint8_t lt, rt;
    int16_t lx, ly;
} PadRaw;

/* Physical controller inputs that can be assigned to a cabinet input. */
enum {
    SRC_NONE = 0,
    SRC_DUP, SRC_DDOWN, SRC_DLEFT, SRC_DRIGHT, SRC_START, SRC_BACK, SRC_LS, SRC_RS,
    SRC_LB, SRC_RB, SRC_A, SRC_B, SRC_X, SRC_Y, SRC_LT, SRC_RT,
    SRC_COUNT
};

/* Cabinet inputs that can be mapped (per player). */
enum { MAP_B1, MAP_B2, MAP_B3, MAP_B4, MAP_B5, MAP_B6, MAP_START, MAP_COIN, MAP_COUNT };

/* Save state buttons (Controls > Save states): each a keyboard key, and a controller button on its own or with a
 * button held (the hold button: Back by default). Defaults: F5 / Back+RB quick save, F8 / Back+LB quick load,
 * F6 F7 / Back+D-pad left right the slot, F4 / Back+LT undo a load, F1 / Back+Y the SAVES page. */
enum { SS_SAVE, SS_LOAD, SS_PREV, SS_NEXT, SS_UNDO, SS_PAGE, SS_COUNT };

typedef struct {
    uint8_t src[MAP_COUNT][2];    /* up to two physical inputs per cabinet input */
    float stick_deadzone;         /* 0..1 of full deflection */
    int ss_key[SS_COUNT];         /* Windows virtual-key code, 0 = none */
    uint8_t ss_hold[SS_COUNT];    /* SRC_*: held with ss_btn; SRC_NONE = ss_btn on its own */
    uint8_t ss_btn[SS_COUNT];     /* SRC_*, SRC_NONE = no controller button */
} PadMap;

/* ---- pure mapping logic (pad_map.c), testable without hardware ---- */
void        padmap_defaults(PadMap *m);
int         padmap_load(PadMap *m, const char *path);   /* returns 0 if the file is missing */
int         padmap_source_from_name(const char *name);
const char *padmap_source_name(int src);
/* Cabinet player bits (S12Inputs layout) for one pad; *coin set if the coin input is held. */
uint16_t    padmap_player_bits(const PadMap *m, const PadRaw *p, int *coin);

/* The same, from a set of held sources (bit = SRC_*) instead of the pad's own buttons (the stick still counts). */
uint16_t    padmap_bits_from(const PadMap *m, const PadRaw *p, uint32_t held, int *coin);

const char *padmap_display_name(int src);
uint32_t    padmap_held_sources(const PadRaw *p);

/* Save state buttons. padmap_ss_filter: what the game sees of one pad (`pl` 0/1) once a hold button and the buttons
 * that go with it are taken out; the hold button pressed and let go on its own comes back as a short press. */
uint32_t    padmap_ss_filter(const PadMap *m, int pl, uint32_t held);
const char *padmap_key_name(int vk);                      /* "F5", "Z"... ("" for none) */
const char *padmap_ss_text(const PadMap *m, int ss, int pad);   /* "F5", "Back + RB" ("" for none) */
int         padmap_ss_hold(const PadMap *m);              /* the hold button the pairs use (SRC_BACK by default) */
void        padmap_set_ss_hold(PadMap *m, int src);
/* returns a warning: 1 = the button is also a game button (the game won't see it), 2 = the hold button is one */
int         padmap_set_ss_pad(PadMap *m, int ss, int hold, int btn);
void        padmap_set_ss_key(PadMap *m, int ss, int vk);
int         padmap_save(const PadMap *m, const char *path);

/* ---- platform part (pad_xinput.c; most controllers through SDL, pad_sdl.c) ---- */
void pad_init(const char *config_path);
void pad_poll(void);                       /* once per frame */
void pad_apply(S12Inputs *in);             /* OR controller 1 -> player 1, controller 2 -> player 2 */
PadMap  *pad_map(void);                    /* the live mapping (edit, then pad_save_map) */
void     pad_save_map(void);
int      pad_player_connected(int player); /* 0/1 */
const char *pad_player_name(int player);   /* the controller's own name (SDL) or "Xbox controller"; NULL if none */
uint32_t pad_held_all(void);               /* SRC_* bits held on any connected pad */
int      pad_stick_dir(void);              /* left stick on any pad: bit0 up, 1 down, 2 left, 3 right */

/* ---- SDL (pad_sdl.c): SDL2.dll and gamecontrollerdb.txt next to the exe; every pad in the Xbox layout ---- */
int         sdl_pad_init(void);             /* 0: no SDL2.dll (or it failed), use XInput */
void        sdl_pad_poll(PadRaw out[4]);
const char *sdl_pad_name(int slot);
