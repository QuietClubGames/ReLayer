/*
 * Controller -> cabinet mapping. Platform independent: the Dreamcast port can reuse it with its own
 * controller reader.
 *
 * Default layout (the usual six-button fighting game layout on an Xbox pad):
 *   cabinet top row    1 2 3  ->  X  Y  RB
 *   cabinet bottom row 4 5 6  ->  A  B  RT
 *   joystick -> D-pad and left stick (8-way), start -> Start, coin -> Back/View or LB
 * Other pads come through SDL in the same layout: on a Saturn or Mega Drive pad, X Y Z / A B C are the two rows,
 * and L (LB) inserts a coin (those pads have no Back button), so L + Start opens the menu.
 */
#include "pad.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct { const char *name; int src; } k_names[] = {
    {"none", SRC_NONE}, {"dup", SRC_DUP}, {"ddown", SRC_DDOWN}, {"dleft", SRC_DLEFT}, {"dright", SRC_DRIGHT},
    {"start", SRC_START}, {"back", SRC_BACK}, {"view", SRC_BACK}, {"menu", SRC_START},
    {"ls", SRC_LS}, {"rs", SRC_RS}, {"lb", SRC_LB}, {"rb", SRC_RB},
    {"a", SRC_A}, {"b", SRC_B}, {"x", SRC_X}, {"y", SRC_Y}, {"lt", SRC_LT}, {"rt", SRC_RT},
};

static const char *k_targets[MAP_COUNT] = {"b1", "b2", "b3", "b4", "b5", "b6", "start", "coin"};

/* XInput button bits for each digital source */
static const uint16_t k_xbits[SRC_COUNT] = {
    [SRC_DUP] = 0x0001, [SRC_DDOWN] = 0x0002, [SRC_DLEFT] = 0x0004, [SRC_DRIGHT] = 0x0008,
    [SRC_START] = 0x0010, [SRC_BACK] = 0x0020, [SRC_LS] = 0x0040, [SRC_RS] = 0x0080,
    [SRC_LB] = 0x0100, [SRC_RB] = 0x0200, [SRC_A] = 0x1000, [SRC_B] = 0x2000, [SRC_X] = 0x4000, [SRC_Y] = 0x8000,
};

/* cabinet bits for MAP_* targets */
static const uint16_t k_cab[MAP_COUNT] = {0x02, 0x01, 0x8000, 0x4000, 0x2000, 0x1000, 0x80, 0};

void padmap_defaults(PadMap *m) {
    memset(m, 0, sizeof *m);
    m->src[MAP_B1][0] = SRC_X;
    m->src[MAP_B2][0] = SRC_Y;
    m->src[MAP_B3][0] = SRC_RB;
    m->src[MAP_B4][0] = SRC_A;
    m->src[MAP_B5][0] = SRC_B;
    m->src[MAP_B6][0] = SRC_RT;
    m->src[MAP_START][0] = SRC_START;
    m->src[MAP_COIN][0] = SRC_BACK;
    m->src[MAP_COIN][1] = SRC_LB;
    m->stick_deadzone = 0.35f;
    static const int keys[SS_COUNT] = {0x74, 0x77, 0x75, 0x76, 0x73, 0x70};   /* F5 F8 F6 F7 F4 F1 */
    static const uint8_t btns[SS_COUNT] = {SRC_RB, SRC_LB, SRC_DLEFT, SRC_DRIGHT, SRC_LT, SRC_Y};
    for (int i = 0; i < SS_COUNT; i++) { m->ss_key[i] = keys[i]; m->ss_hold[i] = SRC_BACK; m->ss_btn[i] = btns[i]; }
    padmap_key_defaults(m, 0);
    padmap_key_defaults(m, 1);
}

/* ---------------------------------------------------------------- keyboard controls */
int (*padmap_sc_to_vk)(int scan);

/* the defaults: a QWERTY key and its scan code (its place on the keyboard); the arrows are the same everywhere */
static const struct { int vk, sc; } k_kb_default[2][KB_COUNT] = {
    {{0x26, 0}, {0x28, 0}, {0x25, 0}, {0x27, 0}, {'Z', 0x2C}, {'X', 0x2D}, {'C', 0x2E}, {'A', 0x1E}, {'S', 0x1F},
     {'D', 0x20}, {'1', 0x02}, {'5', 0x06}},
    {{'I', 0x17}, {'K', 0x25}, {'J', 0x24}, {'L', 0x26}, {'Q', 0x10}, {'W', 0x11}, {'E', 0x12}, {'R', 0x13},
     {'T', 0x14}, {'Y', 0x15}, {'2', 0x03}, {'6', 0x07}},
};

void padmap_key_defaults(PadMap *m, int player) {
    player &= 1;
    for (int k = 0; k < KB_COUNT; k++) {
        int vk = k_kb_default[player][k].vk;
        if (k_kb_default[player][k].sc && padmap_sc_to_vk) {
            int v = padmap_sc_to_vk(k_kb_default[player][k].sc);
            if (v > 0 && !padmap_key_reserved(v)) vk = v;
        }
        m->key[player][k] = vk;
    }
}

int padmap_key_reserved(int vk) {
    return vk <= 0 || vk > 255 || vk == 0x1B /* Esc */ || vk == 0x09 /* Tab */ || (vk >= 0x70 && vk <= 0x87) /* F1-F24 */ ||
           vk == '9' || vk == 0x5B || vk == 0x5C /* the Windows keys */ || vk == 0x10 || vk == 0x11 || vk == 0x12;
    /* (0x10-0x12: Shift, Ctrl, Alt without a side; the left or right one is kept instead) */
}

int padmap_is_game_key(const PadMap *m, int vk) {
    if (vk <= 0) return 0;
    for (int pl = 0; pl < 2; pl++)
        for (int k = 0; k < KB_COUNT; k++) if (m->key[pl][k] == vk) return 1 + pl * KB_COUNT + k;
    return 0;
}

int padmap_set_key(PadMap *m, int player, int k, int vk) {
    if (player < 0 || player > 1 || k < 0 || k >= KB_COUNT || padmap_key_reserved(vk)) return 0;
    for (int i = 0; i < SS_COUNT; i++) if (m->ss_key[i] == vk) return 0;
    const int old = m->key[player][k];
    for (int pl = 0; pl < 2; pl++)            /* a key already on another control swaps with this one's */
        for (int j = 0; j < KB_COUNT; j++) if (m->key[pl][j] == vk) m->key[pl][j] = old;
    m->key[player][k] = vk;
    return 1;
}

uint32_t padmap_input_sources(const PadMap *m, int t) {
    if (t < 0 || t >= MAP_COUNT) return 0;
    uint32_t s = m->src[t][0] ? 1u << m->src[t][0] : 0;
    const int extra = m->src[t][1];
    if (extra) {
        int taken = 0;
        for (int u = 0; u < MAP_COUNT; u++) if (u != t && m->src[u][0] == extra) taken = 1;
        if (!taken) s |= 1u << extra;
    }
    return s;
}

static const char *k_kb_names[KB_COUNT] = {"up", "down", "left", "right", "b1", "b2", "b3", "b4", "b5", "b6", "start", "coin"};
static const char *k_ss_names[SS_COUNT] = {"quick_save", "quick_load", "slot_prev", "slot_next", "undo_load", "saves_page"};

/* Keyboard keys by name (Windows virtual-key codes): the ones a save state key can be. */
static const struct { const char *name; int vk; } k_keys[] = {
    {"Up", 0x26}, {"Down", 0x28}, {"Left", 0x25}, {"Right", 0x27}, {"Space", 0x20}, {"Enter", 0x0D},
    {"Backspace", 0x08}, {"LShift", 0xA0}, {"RShift", 0xA1}, {"LCtrl", 0xA2}, {"RCtrl", 0xA3}, {"LAlt", 0xA4},
    {"RAlt", 0xA5}, {"Semicolon", 0xBA}, {"Equals", 0xBB}, {"Comma", 0xBC}, {"Minus", 0xBD}, {"Period", 0xBE},
    {"Slash", 0xBF}, {"Backquote", 0xC0}, {"LBracket", 0xDB}, {"Backslash", 0xDC}, {"RBracket", 0xDD},
    {"Quote", 0xDE}, {"Oem102", 0xE2}, {"NumDot", 0x6E}, {"Clear", 0x0C}, {"CapsLock", 0x14},
    {"F1", 0x70}, {"F2", 0x71}, {"F3", 0x72}, {"F4", 0x73}, {"F5", 0x74}, {"F6", 0x75}, {"F7", 0x76}, {"F8", 0x77},
    {"F9", 0x78}, {"F10", 0x79}, {"F11", 0x7A}, {"F12", 0x7B}, {"Insert", 0x2D}, {"Delete", 0x2E}, {"Home", 0x24},
    {"End", 0x23}, {"PageUp", 0x21}, {"PageDown", 0x22}, {"Pause", 0x13}, {"ScrollLock", 0x91},
    {"Num0", 0x60}, {"Num1", 0x61}, {"Num2", 0x62}, {"Num3", 0x63}, {"Num4", 0x64}, {"Num5", 0x65}, {"Num6", 0x66},
    {"Num7", 0x67}, {"Num8", 0x68}, {"Num9", 0x69}, {"Num*", 0x6A}, {"Num+", 0x6B}, {"Num-", 0x6D}, {"Num/", 0x6F},
};

const char *padmap_key_name(int vk) {
    static char b[2][8];
    static int k;
    if (vk <= 0) return "";
    for (unsigned i = 0; i < sizeof k_keys / sizeof k_keys[0]; i++) if (k_keys[i].vk == vk) return k_keys[i].name;
    k ^= 1;
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) snprintf(b[k], sizeof b[k], "%c", vk);
    else snprintf(b[k], sizeof b[k], "vk%d", vk);   /* (not "#": the settings file reads that as a comment) */
    return b[k];
}

static int key_from_name(const char *s) {
    for (unsigned i = 0; i < sizeof k_keys / sizeof k_keys[0]; i++) {
        const char *a = k_keys[i].name, *b = s;
        while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) { a++; b++; }
        if (!*a && !*b) return k_keys[i].vk;
    }
    if (!strcmp(s, "none")) return 0;
    if (s[0] && !s[1] && isalnum((unsigned char)s[0])) return toupper((unsigned char)s[0]);
    if (s[0] == '#') return atoi(s + 1);
    if (tolower((unsigned char)s[0]) == 'v' && tolower((unsigned char)s[1]) == 'k' && isdigit((unsigned char)s[2])) return atoi(s + 2);
    return -1;
}

/* the friendly name of a button in a sentence ("Back + RB") */
static const char *friendly(int src) {
    static const char *n[SRC_COUNT] = {
        [SRC_DUP] = "D-pad up", [SRC_DDOWN] = "D-pad down", [SRC_DLEFT] = "D-pad left", [SRC_DRIGHT] = "D-pad right",
        [SRC_START] = "Start", [SRC_BACK] = "Back", [SRC_LS] = "Left stick click", [SRC_RS] = "Right stick click",
        [SRC_LB] = "LB", [SRC_RB] = "RB", [SRC_A] = "A", [SRC_B] = "B", [SRC_X] = "X", [SRC_Y] = "Y",
        [SRC_LT] = "LT", [SRC_RT] = "RT",
    };
    return src > 0 && src < SRC_COUNT && n[src] ? n[src] : "";
}

const char *padmap_ss_text(const PadMap *m, int ss, int pad) {
    static char b[8][40];   /* (the menu asks for all six at once) */
    static int k;
    k = (k + 1) & 7;
    b[k][0] = 0;
    if (ss < 0 || ss >= SS_COUNT) return b[k];
    if (!pad) snprintf(b[k], sizeof b[k], "%s", padmap_key_name(m->ss_key[ss]));
    else if (m->ss_btn[ss] && m->ss_hold[ss]) snprintf(b[k], sizeof b[k], "%s + %s", friendly(m->ss_hold[ss]), friendly(m->ss_btn[ss]));
    else if (m->ss_btn[ss]) snprintf(b[k], sizeof b[k], "%s", friendly(m->ss_btn[ss]));
    return b[k];
}

int padmap_ss_hold(const PadMap *m) {
    for (int i = 0; i < SS_COUNT; i++) if (m->ss_btn[i] && m->ss_hold[i]) return m->ss_hold[i];
    return SRC_BACK;
}

void padmap_set_ss_hold(PadMap *m, int src) {
    if (src <= 0 || src >= SRC_COUNT) return;
    for (int i = 0; i < SS_COUNT; i++)
        if (m->ss_btn[i] && m->ss_hold[i]) {
            if (m->ss_btn[i] == src) m->ss_btn[i] = m->ss_hold[i];   /* (swap rather than lose the button) */
            m->ss_hold[i] = (uint8_t)src;
        }
}

static int game_uses(const PadMap *m, int src) {
    if (src >= SRC_DUP && src <= SRC_DRIGHT) return 1;              /* the joystick */
    for (int t = 0; t < MAP_COUNT; t++) if (padmap_input_sources(m, t) & (1u << src)) return 1;
    return 0;
}

int padmap_set_ss_pad(PadMap *m, int ss, int hold, int btn) {
    if (ss < 0 || ss >= SS_COUNT || btn <= 0 || btn >= SRC_COUNT || hold < 0 || hold >= SRC_COUNT || hold == btn) return 0;
    for (int i = 0; i < SS_COUNT; i++)                  /* another save state button on the same buttons loses them */
        if (i != ss && m->ss_btn[i] == btn && m->ss_hold[i] == hold) m->ss_hold[i] = m->ss_btn[i] = SRC_NONE;
    m->ss_hold[ss] = (uint8_t)hold;
    m->ss_btn[ss] = (uint8_t)btn;
    int warn = 0;
    if (!hold && game_uses(m, btn)) warn |= 1;
    if (hold && hold != SRC_BACK && hold != SRC_START && game_uses(m, hold)) warn |= 2;
    return warn;
}

void padmap_set_ss_key(PadMap *m, int ss, int vk) {
    if (ss < 0 || ss >= SS_COUNT) return;
    for (int i = 0; i < SS_COUNT; i++) if (i != ss && m->ss_key[i] == vk) m->ss_key[i] = 0;   /* it moves here */
    m->ss_key[ss] = vk;
}

/* While a hold button is down the game doesn't see it, nor the buttons that go with it, nor Start / Back (the menu
 * is Back + Start); when it's let go with nothing pressed alongside, the game gets a short press of it (Back alone
 * still puts a coin in, Start alone still starts). A button that is a save state button on its own is only that. */
uint32_t padmap_ss_filter(const PadMap *m, int pl, uint32_t held) {
    static uint32_t prev[2], down[2], used[2], pulse_bits[2];
    static int pulse[2];
    pl &= 1;
    const uint32_t newly = held & ~prev[pl];
    prev[pl] = held;
    uint32_t mask = 0;
    for (int s = 1; s < SRC_COUNT; s++) {
        const uint32_t h = 1u << s;
        uint32_t chord = 0;
        for (int i = 0; i < SS_COUNT; i++) if (m->ss_btn[i] && m->ss_hold[i] == s) chord |= 1u << m->ss_btn[i];
        if (!chord) continue;
        chord |= ((1u << SRC_START) | (1u << SRC_BACK)) & ~h;
        if (held & h) {
            if (!(down[pl] & h)) { down[pl] |= h; used[pl] &= ~h; }
            if (newly & chord) used[pl] |= h;
            mask |= chord | h;
        } else if (down[pl] & h) {
            down[pl] &= ~h;
            if (!(used[pl] & h)) { pulse_bits[pl] |= h; pulse[pl] = 3; }   /* a few frames: the game counts the press */
        }
    }
    for (int i = 0; i < SS_COUNT; i++) if (m->ss_btn[i] && !m->ss_hold[i]) mask |= 1u << m->ss_btn[i];
    held &= ~mask;
    if (pulse[pl] > 0) { pulse[pl]--; held |= pulse_bits[pl]; }
    else pulse_bits[pl] = 0;
    return held;
}

int padmap_source_from_name(const char *name) {
    char low[16];
    size_t i = 0;
    for (; name[i] && i < sizeof low - 1; i++) low[i] = (char)tolower((unsigned char)name[i]);
    low[i] = 0;
    for (unsigned k = 0; k < sizeof k_names / sizeof k_names[0]; k++)
        if (!strcmp(low, k_names[k].name)) return k_names[k].src;
    return -1;
}

const char *padmap_source_name(int src) {
    for (unsigned k = 0; k < sizeof k_names / sizeof k_names[0]; k++)
        if (k_names[k].src == src) return k_names[k].name;
    return "?";
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

/* File format:  target = SOURCE [SOURCE]     e.g.  "b1 = X",  "coin = BACK LB",  "stick_deadzone = 0.35" */
int padmap_load(PadMap *m, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[256];
    int lineno = 0;
    while (fgets(line, sizeof line, f)) {
        lineno++;
        char *h = strchr(line, '#');
        if (h) *h = 0;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = trim(line), *val = trim(eq + 1);
        if (!strcmp(key, "stick_deadzone")) {
            float dz = 0;
            if (sscanf(val, "%f", &dz) == 1 && dz > 0 && dz < 1) m->stick_deadzone = dz;
            continue;
        }
        int ss = -1, is_key = 0;
        for (int k = 0; k < SS_COUNT; k++) {
            size_t n = strlen(k_ss_names[k]);
            if (!strncmp(key, k_ss_names[k], n) && (!strcmp(key + n, "_key") || !strcmp(key + n, "_pad"))) { ss = k; is_key = key[n + 1] == 'k'; }
        }
        if (ss >= 0) {
            if (is_key) { int vk = key_from_name(val); if (vk >= 0) m->ss_key[ss] = vk; continue; }
            int t2[2], nt = 0, ok = 1;
            for (char *tok = strtok(val, " \t,+"); tok && ok; tok = strtok(NULL, " \t,+")) {
                int sv = padmap_source_from_name(tok);
                if (sv < 0 || nt == 2) ok = 0; else t2[nt++] = sv;
            }
            if (ok && nt == 1) { m->ss_hold[ss] = SRC_NONE; m->ss_btn[ss] = (uint8_t)t2[0]; }
            if (ok && nt == 2 && t2[0] != t2[1]) { m->ss_hold[ss] = (uint8_t)t2[0]; m->ss_btn[ss] = (uint8_t)t2[1]; }
            continue;
        }
        int pl = 0;
        char kn[16];
        if (sscanf(key, "p%d_%15s", &pl, kn) == 2 && (pl == 1 || pl == 2)) {    /* a keyboard control: p1_b1 = Z */
            int k = -1;
            for (int j = 0; j < KB_COUNT; j++) if (!strcmp(kn, k_kb_names[j])) k = j;
            int vk = key_from_name(val);
            if (k < 0 || (vk != 0 && (vk < 0 || padmap_key_reserved(vk)))) {
                fprintf(stderr, "%s:%d: unknown key '%s'\n", path, lineno, key);
                continue;
            }
            m->key[pl - 1][k] = vk;
            continue;
        }
        int t = -1;
        for (int k = 0; k < MAP_COUNT; k++) if (!strcmp(key, k_targets[k])) t = k;
        if (t < 0) { fprintf(stderr, "%s:%d: unknown input '%s'\n", path, lineno, key); continue; }
        m->src[t][0] = m->src[t][1] = SRC_NONE;
        int n = 0;
        for (char *tok = strtok(val, " \t,"); tok && n < 2; tok = strtok(NULL, " \t,")) {
            int s = padmap_source_from_name(tok);
            if (s < 0) { fprintf(stderr, "%s:%d: unknown controller button '%s'\n", path, lineno, tok); continue; }
            m->src[t][n++] = (uint8_t)s;
        }
    }
    fclose(f);
    return 1;
}

static int src_held(int src, const PadRaw *p) {
    if (src == SRC_NONE) return 0;
    if (src == SRC_LT) return p->lt > 30;
    if (src == SRC_RT) return p->rt > 30;
    return (p->buttons & k_xbits[src]) != 0;
}

uint16_t padmap_player_bits(const PadMap *m, const PadRaw *p, int *coin) {
    return padmap_bits_from(m, p, padmap_held_sources(p), coin);
}

uint16_t padmap_bits_from(const PadMap *m, const PadRaw *p, uint32_t held, int *coin) {
    uint16_t bits = 0;
    if (coin) *coin = 0;
    if (!p->connected) return 0;
    /* digital pad */
    if (held & (1u << SRC_DUP)) bits |= 0x20;
    if (held & (1u << SRC_DDOWN)) bits |= 0x10;
    if (held & (1u << SRC_DLEFT)) bits |= 0x08;
    if (held & (1u << SRC_DRIGHT)) bits |= 0x04;
    /* left stick: 8 sectors of 45 degrees, so diagonals are as easy as straight directions */
    float x = p->lx / 32767.0f, y = p->ly / 32767.0f;
    if (sqrtf(x * x + y * y) > m->stick_deadzone) {
        float a = atan2f(y, x) * (180.0f / 3.14159265f);   /* 0 = right, 90 = up */
        int sector = (int)floorf((a + 22.5f) / 45.0f);
        sector = ((sector % 8) + 8) % 8;
        static const uint16_t dir[8] = {0x04, 0x24, 0x20, 0x28, 0x08, 0x18, 0x10, 0x14};
        bits |= dir[sector];
    }
    for (int t = 0; t < MAP_COUNT; t++) {
        if (!(held & padmap_input_sources(m, t))) continue;
        if (t == MAP_COIN) { if (coin) *coin = 1; }
        else bits |= k_cab[t];
    }
    /* opposite directions cancel (a worn stick or D-pad + stick fighting each other) */
    if ((bits & 0x30) == 0x30) bits &= (uint16_t)~0x30;
    if ((bits & 0x0C) == 0x0C) bits &= (uint16_t)~0x0C;
    return bits;
}

/* Friendly names for on-screen display */
const char *padmap_display_name(int src) {
    static const char *n[SRC_COUNT] = {
        [SRC_NONE] = "—", [SRC_DUP] = "D-UP", [SRC_DDOWN] = "D-DOWN", [SRC_DLEFT] = "D-LEFT",
        [SRC_DRIGHT] = "D-RIGHT", [SRC_START] = "MENU", [SRC_BACK] = "VIEW", [SRC_LS] = "LS", [SRC_RS] = "RS",
        [SRC_LB] = "LB", [SRC_RB] = "RB", [SRC_A] = "A", [SRC_B] = "B", [SRC_X] = "X", [SRC_Y] = "Y",
        [SRC_LT] = "LT", [SRC_RT] = "RT",
    };
    return (src >= 0 && src < SRC_COUNT && n[src]) ? n[src] : "?";
}

/* Bitmask of physical inputs held on one pad (bit = SRC_*), for menus and remapping */
uint32_t padmap_held_sources(const PadRaw *p) {
    uint32_t m = 0;
    if (!p->connected) return 0;
    for (int s = 1; s < SRC_COUNT; s++) if (src_held(s, p)) m |= 1u << s;
    return m;
}

int padmap_save(const PadMap *m, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return 0;
    fprintf(f, "# Xbox controller mapping for Fighting Layer (also editable in the in-game menu: Controls).\n"
               "# Cabinet buttons: top row 1 2 3, bottom row 4 5 6.\n"
               "# Names: A B X Y LB RB LT RT START BACK LS RS DUP DDOWN DLEFT DRIGHT NONE\n\n");
    for (int t = 0; t < MAP_COUNT; t++) {
        fprintf(f, "%s = %s", k_targets[t], padmap_source_name(m->src[t][0]));
        if (m->src[t][1]) fprintf(f, " %s", padmap_source_name(m->src[t][1]));
        fprintf(f, "\n");
    }
    fprintf(f, "\nstick_deadzone = %.2f\n", m->stick_deadzone);
    fprintf(f, "\n# Save states: a key (F1-F12, letters, numbers, Num0-Num9...), and a controller button on its own or\n"
               "# held with another (\"back rb\" = hold Back, press RB). \"none\" for neither.\n");
    for (int i = 0; i < SS_COUNT; i++) {
        fprintf(f, "%s_key = %s\n", k_ss_names[i], m->ss_key[i] ? padmap_key_name(m->ss_key[i]) : "none");
        if (!m->ss_btn[i]) fprintf(f, "%s_pad = none\n", k_ss_names[i]);
        else if (m->ss_hold[i]) fprintf(f, "%s_pad = %s %s\n", k_ss_names[i], padmap_source_name(m->ss_hold[i]), padmap_source_name(m->ss_btn[i]));
        else fprintf(f, "%s_pad = %s\n", k_ss_names[i], padmap_source_name(m->ss_btn[i]));
    }
    fprintf(f, "\n# Keyboard: p1_ / p2_ up down left right b1-b6 start coin = a key (letters, numbers, Up, Space, LCtrl,\n"
               "# LAlt, LShift, Enter, Num0...; none for no key).\n");
    for (int pl = 0; pl < 2; pl++)
        for (int k = 0; k < KB_COUNT; k++)
            fprintf(f, "p%d_%s = %s\n", pl + 1, k_kb_names[k], m->key[pl][k] ? padmap_key_name(m->key[pl][k]) : "none");
    fclose(f);
    return 1;
}
