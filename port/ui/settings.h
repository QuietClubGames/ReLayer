#pragma once

/* Player settings, saved to settings.ini. Platform independent. */
enum { DISPLAY_WINDOW, DISPLAY_BORDERLESS, DISPLAY_EXCLUSIVE };
enum { ASPECT_ARCADE, ASPECT_STRETCH, ASPECT_INTEGER, ASPECT_WIDE };
enum { PICTURES_GAME, PICTURES_FAN, PICTURES_ORIGINAL, PICTURES_MIXED };
enum { QUALITY_AUTO, QUALITY_PERFORMANCE, QUALITY_BALANCED, QUALITY_HIGH, QUALITY_ULTRA, QUALITY_EXTREME };

typedef struct {
    int display_mode;     /* DISPLAY_* */
    int window_size;      /* index into the window sizes (640x480 steps) */
    int monitor;          /* 0 = the monitor the window is on / primary, else 1-based display number */
    int aspect;           /* ASPECT_* */
    int wide_hud;         /* widescreen fights: 0 = health bars etc. at the screen edges, 1 = where the arcade had them */
    int wide_sides;       /* widescreen, screens drawn only for 4:3: 0 = black sides, 1 = a blurred copy of the picture */
    int enhanced;         /* 1 = high-resolution renderer, 0 = original picture */
    int quality;          /* QUALITY_* (render scale; Auto adapts to keep 60 fps) */
    int perspective;      /* 1 = perspective-correct textures, 0 = PS1 warping */
    int filter;           /* 0 sharp, 1 smooth, 2 scanlines, 3 CRT, 4 CRT (curved) */
    int gpu;              /* 0 = automatic (fastest), else 1-based adapter number; applies after restart */
    int show_fps;
    int volume;           /* 0-100 */
    int mute;
    int unlock_all;       /* secret characters available from the start */
    int uncensored;       /* 1 = the Japanese version (region Japan, Regulation off, red sparks) */
    int online_port;      /* online play: the UDP port to host on / join at */
    int online_delay;     /* online play: input delay in frames (the host's choice) */
    int menu_pictures;    /* PICTURES_*: the pictures in the pause menu's strip */
    int save_slot;        /* 1-8: the slot quick save and quick load use */
    int bg_sound;         /* 1 = the sound carries on while another window is in front, 0 = quiet then */
    int bg_pause;         /* 1 = the game stands still while another window is in front (not online, not in tests) */
    int menu_style;       /* the pause menu: 0 two steps (choose a section, A to go in, B back), 1 quick (LB / RB, rows at once),
                          * 2 tabs (as quick, with the sections as tabs across the top; the default) */
    int menu_mouse;       /* 1 = the pointer shows over the open pause menu and works it */
    int menu_game_buttons;    /* 1 = Game buttons in the menu: the players' game buttons and keys work it too (arcade cabinets; menu_host.c) */
    char audio_device[160];    /* Sound output: the device's name as Windows shows it, "" = Automatic (sound_output) */
    char online_address[64];   /* online play: the host's address, as typed on the Online page */
} Settings;

extern Settings g_settings;

void settings_defaults(Settings *s);
int  settings_load(Settings *s, const char *path);     /* 0 if the file doesn't exist */
int  settings_save(const Settings *s, const char *path);
int  settings_quality_scale(int quality);              /* render scale for a preset, 0 = auto */
