/*
 * Windows entry point (headless for now): load the ROM images, place the game executable in RAM the way
 * the System 12 loader does, and run the recompiled code.
 *
 *   fgtlayer.exe [--frames N] [--rom DIR] [--headless] [--fullscreen] [--wav out.wav] [--mute] [--script file]
 *                [--native] [--render-scale N] [--affine]
 *
 * Writes fgtlayer.log (everything the runtime notices), vram.bmp (GPU memory at exit) and
 * screen.bmp (the last displayed frame).
 */
#include "../core/recomp.h"
#include "../core/hw.h"
#include "../core/gpu.h"
#include "../core/log.h"
#include "video.h"
#include "audio.h"
#include "script.h"
#include "savetest.h"
#include "savestates.h"
#include "../core/coro.h"
#include "netplay.h"
#include "pad.h"
#include "menu_host.h"
#include "watchdog.h"
#include "../ui/ui.h"
#include "../ui/settings.h"
#include "game.h"
#include "../core/gpu_hd.h"
#include "../core/s12sound.h"
#include "romfs.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void f_801F0000(void);

static const char *g_rom_dir = "baserom";
static long g_max_frames = 0;
static int g_headless;
static int g_scripted;           /* --script: a test run */
static void bg_pause(void);
static uint32_t g_screen[640 * 512];
static int g_screen_w = 320, g_screen_h = 240;

/* Convert the GPU display area to RGB32 */
static void grab_display(void) {
    GpuDisplay d = gpu_display();
    int w = d.w > 640 ? 640 : d.w, h = d.h > 512 ? 512 : d.h;
    g_screen_w = w; g_screen_h = h;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t rgb = 0;
            if (d.enabled) {
                uint16_t p = g_vram[((d.y + y) & 1023) * 1024 + ((d.x + x) & 1023)];
                rgb = ((uint32_t)((p & 31) << 3) << 16) | ((uint32_t)(((p >> 5) & 31) << 3) << 8) | (uint32_t)(((p >> 10) & 31) << 3);
            }
            g_screen[y * w + x] = rgb;
        }
}

static uint64_t g_rom_hash = 1469598103934665603ull;
static void hash_rom(const uint8_t *buf, size_t n) {
    for (size_t i = 0; i < n; i++) { g_rom_hash ^= buf[i]; g_rom_hash *= 1099511628211ull; }   /* online play compares it */
}

/* Installs that keep fgtlayer.zip (2026-12-21): rom/zips.txt lists the chips, and the five images are built
 * here from them, byte for byte what tools/extract_rom.py writes (same order for the online-play hash). */
static uint8_t *chip(const char *key, size_t *n) {
    char k[64];
    snprintf(k, sizeof k, "fgtlayer/%s", key);
    uint8_t *d = romfs_read(g_rom_dir, k, n);
    if (!d) rt_fatal("Cannot read %s from the zip listed in %s/zips.txt. Run Setup again to repair the game.",
                     k, g_rom_dir);
    return d;
}
static uint8_t *interleave(const char *lo_key, const char *hi_key, uint8_t *out, size_t *n_out) {
    size_t nl, nh;
    uint8_t *lo = chip(lo_key, &nl), *hi = chip(hi_key, &nh);
    if (nl != nh) rt_fatal("%s and %s in your zip are different sizes.", lo_key, hi_key);
    if (!out) out = malloc(nl * 2);
    if (!out) rt_fatal("Out of memory reading the ROM.");
    for (size_t i = 0; i < nl; i++) { out[2 * i] = lo[i]; out[2 * i + 1] = hi[i]; }
    free(lo); free(hi);
    *n_out = nl * 2;
    return out;
}
static uint8_t *join(const char *const *keys, int count, size_t *n_out) {
    uint8_t *parts[8];
    size_t sizes[8], total = 0;
    for (int i = 0; i < count; i++) { parts[i] = chip(keys[i], &sizes[i]); total += sizes[i]; }
    uint8_t *out = malloc(total ? total : 1);
    if (!out) rt_fatal("Out of memory reading the ROM.");
    for (size_t i = 0, at = 0; i < (size_t)count; at += sizes[i], i++) { memcpy(out + at, parts[i], sizes[i]); free(parts[i]); }
    *n_out = total;
    return out;
}
static void load_from_zip(uint8_t **prg_out, uint8_t **banked_out, uint32_t *banked_size, uint8_t **main_out,
                          uint32_t *main_size, uint8_t **snd_out, uint32_t *snd_size, uint8_t **wave_out,
                          uint32_t *wave_size) {
    size_t prg_n, n;
    uint8_t *prg = interleave("prg_e", "prg_j", NULL, &prg_n);
    static const char *const masks[3] = {"rom0", "rom1", "rom2"};
    size_t mask_n, fl3_n, fl4_n;
    uint8_t *mask = join(masks, 3, &mask_n);
    uint8_t *fl3 = interleave("fl3l", "fl3h", NULL, &fl3_n), *fl4 = interleave("fl4l", "fl4h", NULL, &fl4_n);
    uint8_t *banked = malloc(mask_n + fl3_n + fl4_n);
    if (!banked) rt_fatal("Out of memory reading the ROM.");
    memcpy(banked, mask, mask_n);
    memcpy(banked + mask_n, fl3, fl3_n);
    memcpy(banked + mask_n + fl3_n, fl4, fl4_n);
    free(mask); free(fl3); free(fl4);
    *banked_size = (uint32_t)(mask_n + fl3_n + fl4_n);
    /* game image: descriptor at prg+0x24000 = [?, ?, ?, ?, src_rom_addr, dst_ram, size, entry]; trailing 0xFF cut */
    if (prg_n < 0x24020) rt_fatal("The program ROM in your zip is too small.");
    uint32_t src, size;
    memcpy(&src, prg + 0x24010, 4);
    memcpy(&size, prg + 0x24018, 4);
    src -= 0x1FC00000;
    size_t end = (size_t)src + size;
    if (src >= prg_n || end > prg_n) rt_fatal("The program ROM in your zip is not the one this game needs.");
    while (end > src && prg[end - 1] == 0xFF) end--;
    end = (end + 3) & ~(size_t)3;
    uint8_t *mainbin = malloc(end - src);
    if (!mainbin) rt_fatal("Out of memory reading the ROM.");
    memcpy(mainbin, prg + src, end - src);
    *main_size = (uint32_t)(end - src);
    uint8_t *snd = chip("sound", &n);
    *snd_size = (uint32_t)n;
    static const char *const waves[2] = {"wave0", "wave1"};
    uint8_t *wave = join(waves, 2, &n);
    *wave_size = (uint32_t)n;
    hash_rom(prg, prg_n); hash_rom(banked, *banked_size); hash_rom(mainbin, *main_size);
    hash_rom(snd, *snd_size); hash_rom(wave, *wave_size);
    *prg_out = prg; *banked_out = banked; *main_out = mainbin; *snd_out = snd; *wave_out = wave;
}

static uint8_t *load_file(const char *name, uint32_t *size_out) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", g_rom_dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) rt_fatal("Cannot open %s. The game's files are made from your fgtlayer.zip by Setup "
                     "(or by tools/extract_rom.py when building it yourself).", path);
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)n);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) { fprintf(stderr, "cannot read %s\n", path); exit(1); }
    fclose(f);
    if (size_out) *size_out = (uint32_t)n;
    hash_rom(buf, (size_t)n);
    return buf;
}
uint64_t plat_rom_hash(void) { return g_rom_hash; }

static void write_rgb_bmp(const char *path, const uint32_t *rgb, int w, int h) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    uint32_t data = (uint32_t)(w * h * 3), file = 54 + data;
    uint8_t hdr[54] = {'B', 'M'};
    memcpy(hdr + 2, &file, 4);
    hdr[10] = 54; hdr[14] = 40;
    memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4);
    hdr[26] = 1; hdr[28] = 24;
    memcpy(hdr + 34, &data, 4);
    fwrite(hdr, 1, 54, f);
    for (int y = h - 1; y >= 0; y--)
        for (int x = 0; x < w; x++) {
            uint32_t p = rgb[y * w + x];
            uint8_t bgr[3] = {(uint8_t)p, (uint8_t)(p >> 8), (uint8_t)(p >> 16)};
            fwrite(bgr, 1, 3, f);
        }
    fclose(f);
}

static void write_vram_bmp(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    const int w = 1024, h = 1024;
    uint32_t data = (uint32_t)(w * h * 3), file = 54 + data;
    uint8_t hdr[54] = {'B', 'M'};
    memcpy(hdr + 2, &file, 4);
    hdr[10] = 54; hdr[14] = 40;
    memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4);
    hdr[26] = 1; hdr[28] = 24;
    memcpy(hdr + 34, &data, 4);
    fwrite(hdr, 1, 54, f);
    for (int y = h - 1; y >= 0; y--)
        for (int x = 0; x < w; x++) {
            uint16_t p = g_vram[y * 1024 + x];
            uint8_t bgr[3] = {(uint8_t)(((p >> 10) & 31) << 3), (uint8_t)(((p >> 5) & 31) << 3), (uint8_t)((p & 31) << 3)};
            fwrite(bgr, 1, 3, f);
        }
    fclose(f);
}

float hd_d3d_gpu_ms(void);
int hd_d3d_scale(void);

#ifdef FGT_MEMWATCH
/* FGT_MEMWATCH=<hex lo>-<hex hi> (physical RAM addresses): log each distinct caller (ra) that reads there */
uint32_t g_memwatch_lo = 0xFFFFFFFFu, g_memwatch_hi = 0;
void memwatch_hit(uint32_t addr) {
    static uint32_t seen[512];
    static int n;
    uint32_t ra = R(31);
    for (int i = 0; i < n; i++) if (seen[i] == ra) return;
    if (n < 512) seen[n++] = ra;
    rt_log("memwatch: read %08X, ra %08X, frame %llu", addr, ra, (unsigned long long)g_frame);
}
static void memwatch_init(void) {
    const char *e = getenv("FGT_MEMWATCH");
    unsigned lo, hi;
    if (e && sscanf(e, "%x-%x", &lo, &hi) == 2) { g_memwatch_lo = lo & 0x1FFFFFFFu; g_memwatch_hi = hi & 0x1FFFFFFFu; }
}
#endif

/* Ask laptop drivers for the dedicated (NVIDIA / AMD) GPU instead of the integrated one. */
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;

void plat_fatal_message(const char *msg) {
    /* started from Explorer or a shortcut there is no console to print to, so show it */
    if (!g_headless && !GetConsoleWindow())
        MessageBoxA(NULL, msg, "ReLayer", MB_OK | MB_ICONERROR);
}

/* Installed copies are started from a shortcut or Explorer: find the game's files next to the exe when the
 * current folder doesn't have them, and accept either baserom/ (developer layout) or rom/ (installed). */
static void find_game_files(int rom_given) {
    if (rom_given) return;
    if (GetFileAttributesA("baserom/main.bin") == INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesA("rom/main.bin") == INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesA("rom/zips.txt") == INVALID_FILE_ATTRIBUTES) {
        char exe[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, exe, sizeof exe);
        while (n > 0 && exe[n - 1] != '\\' && exe[n - 1] != '/') n--;
        if (n > 0) { exe[n] = 0; SetCurrentDirectoryA(exe); }
    }
    if (GetFileAttributesA("baserom/main.bin") == INVALID_FILE_ATTRIBUTES &&
        (GetFileAttributesA("rom/main.bin") != INVALID_FILE_ATTRIBUTES ||
         GetFileAttributesA("rom/zips.txt") != INVALID_FILE_ATTRIBUTES))
        g_rom_dir = "rom";
}

void plat_local_time(int *y, int *mo, int *d, int *wd, int *h, int *mi, int *s) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    static int fixed = -1;
    static int64_t fixed_at;
    if (fixed < 0) {                   /* FGT_CLOCK=<seconds since 1970> (tests): the clock online play would use */
        const char *e = getenv("FGT_CLOCK");
        fixed = e && *e;
        if (fixed) fixed_at = _atoi64(e);
    }
    if (netplay_active() || fixed) {   /* online: both players' boards see the same clock, following the frames */
        __time64_t sec = netplay_active() ? netplay_clock(g_frame) : fixed_at + (int64_t)(g_frame / 60);
        struct tm tm;
        if (!_gmtime64_s(&tm, &sec)) {
            t.wYear = (WORD)(tm.tm_year + 1900); t.wMonth = (WORD)(tm.tm_mon + 1); t.wDay = (WORD)tm.tm_mday;
            t.wDayOfWeek = (WORD)tm.tm_wday; t.wHour = (WORD)tm.tm_hour; t.wMinute = (WORD)tm.tm_min; t.wSecond = (WORD)tm.tm_sec;
        }
    } else if (getenv("FGT_FRAME_CLOCK")) {   /* experiment: a clock that follows the game's frames, not the PC */
        uint64_t sec = g_frame / 60;
        t.wYear = 2026; t.wMonth = 1; t.wDay = 1; t.wDayOfWeek = 4;
        t.wHour = (WORD)(sec / 3600 % 24); t.wMinute = (WORD)(sec / 60 % 60); t.wSecond = (WORD)(sec % 60);
    }
    *y = t.wYear; *mo = t.wMonth; *d = t.wDay; *wd = t.wDayOfWeek; *h = t.wHour; *mi = t.wMinute; *s = t.wSecond;
}

static int g_mute;
static int g_start_fullscreen;
static int g_keep_eeprom;
static int g_cli_scale;          /* --render-scale N (testing) */
static const char *g_wav_path;

/* Keyboard -> cabinet (Xbox controllers are added by pad_apply). The keys are the players' own (Controls >
 * Show: Keyboard; pad.h KB_*), by default P1: arrows, Z X C, A S D, 1 = start, 5 = coin; P2: I J K L, Q W E, R T Y,
 * 2 = start, 6 = coin. 9 = the service switch, F2 = test button, F3 held = service DIP (F1 opens the save states). */
/* Coins: a real coin closes the switch for a few hundredths of a second, and the game treats a switch held
 * much longer as a jammed coin and ignores it. So a press of the coin key / Back button becomes one short
 * pulse, however long it is held (like MAME's PORT_IMPULSE). Updated once per frame in coin_update(). */
#define COIN_PULSE_FRAMES 4
static int g_coin_pulse[2];

static int g_pad_coin_held[2];
static int g_key_start_hidden[2];   /* the keyboard's Start is kept from the game (Coin + Start, below) */
static int g_menu_chord;            /* Coin + Start on the keyboard: menu_host_take_menu_chord opens the menu */
int menu_host_take_menu_chord(void) { int r = g_menu_chord; g_menu_chord = 0; return r; }

/* Coins count when the key or button is let go, unless Start came while it was down: Coin + Start together opens
 * the menu instead. On a controller that is Back + Start; on the keyboard it is for arcade cabinets, whose
 * keyboard encoders send only the game's keys (no Esc or Tab). The same design as ReFury (TRACKER 6h): the
 * keyboard's Start goes to the game as usual, except while the coin key is down; once the menu has opened, both
 * keys are kept from the game until both are let go. */
static void coin_update(void) {
    static int key_before[2], key_used[2], key_latched[2], pad_before[2], start_seen[2];
    S12Inputs raw;
    memset(&raw, 0, sizeof raw);
    pad_apply(&raw);
    const PadMap *pm = pad_map();
    for (int i = 0; i < 2; i++) {
        int pulse = 0;
        int key = !g_headless && pm->key[i][KB_COIN] && video_key(pm->key[i][KB_COIN]);
        int ks = !g_headless && pm->key[i][KB_START] && video_key(pm->key[i][KB_START]);
        if (key_latched[i]) {                                   /* the menu opened: nothing until both are up */
            if (!key && !ks) key_latched[i] = 0;
        } else if (key && ks) {
            if (!ui_menu_wants_pause()) g_menu_chord = 1;
            key_latched[i] = key_used[i] = 1;
        } else if (key) {
            if (!key_before[i]) key_used[i] = 0;
        } else if (key_before[i] && !key_used[i]) {
            pulse = 1;                                          /* the coin key let go by itself: a coin */
        }
        key_before[i] = key;
        g_key_start_hidden[i] = key_latched[i] || key;
        int pc = raw.coin[i], ps = (raw.player[i] & 0x80) != 0;
        if (pc) {
            if (!pad_before[i]) start_seen[i] = 0;
            if (ps) start_seen[i] = 1;
        } else if (pad_before[i] && !start_seen[i] && !ui_menu_wants_pause()) {
            pulse = 1;
        }
        pad_before[i] = pc;
        g_pad_coin_held[i] = pc;
        if (pulse) g_coin_pulse[i] = COIN_PULSE_FRAMES;
        else if (g_coin_pulse[i] > 0) g_coin_pulse[i]--;
    }
}

/* Online-play tests: random but repeatable controls for one player as a function of the frame. `who` 0 is the
 * host (coin at 1500, start at 1600), 1 the joiner (coin at 1700, start at 1760); from 1900 directions held a
 * few frames and buttons tapped, never Start. Bit 0x0100 is the coin. */
static uint16_t net_test_input(long f, int who) {
    if (f >= 1500 + 200 * who && f < 1504 + 200 * who) return 0x0100;
    if (f >= 1600 + 160 * who && f < 1606 + 160 * who) return 0x80;
    if (f < 1900) return 0;
    uint32_t x = (uint32_t)(f / 3) * 2654435761u ^ (uint32_t)(who + 7) * 0x9E3779B9u;
    x ^= x >> 15; x *= 0x2C1B3C6Du; x ^= x >> 12; x *= 0x297A2D39u; x ^= x >> 15;
    static const uint16_t dirs[] = {0, 0, 0x04, 0x08, 0x10, 0x20, 0x24, 0x28, 0x14, 0x18};
    uint16_t v = dirs[x % 10];
    static const uint16_t btn[] = {0x02, 0x01, 0x8000, 0x4000, 0x2000, 0x1000};
    if ((x >> 8) % 3 == 0) v |= btn[(x >> 12) % 6];
    return v;
}
static int g_net_test = -1;      /* FGT_NET_TEST=0/1: this copy's controls are net_test_input(frame, that) */
static int g_net_solo = -1;      /* FGT_NET_SOLO=<delay>: an ordinary run given both test players, delayed */

static void read_local(S12Inputs *in);
void plat_read_inputs(S12Inputs *in) {
    if (netplay_active()) {      /* online: the frame's agreed controls, nothing else */
        uint16_t b[2];
        netplay_inputs(b);
        for (int i = 0; i < 2; i++) { in->player[i] = (uint16_t)(b[i] & ~0x0100); in->coin[i] = (uint8_t)((b[i] >> 8) & 1); }
        return;
    }
    read_local(in);
    if (g_net_solo >= 0) {
        long f = (long)g_frame - g_net_solo;
        for (int i = 0; i < 2; i++) {
            uint16_t v = f > 0 ? net_test_input(f, i) : 0;
            in->player[i] |= (uint16_t)(v & ~0x0100);
            if (v & 0x0100) in->coin[i] = 1;
        }
    }
}

/* This player's controls for online play: both keyboard layouts and both controllers count (whichever the
 * player uses), as cabinet bits with the coin as 0x0100. Read once a frame. */
uint16_t plat_netplay_local_input(void) {
    pad_poll();
    coin_update();
    S12Inputs in;
    memset(&in, 0, sizeof in);
    read_local(&in);
    uint16_t v = (uint16_t)((in.player[0] | in.player[1]) & ~0x0140);   /* (0x40: the service switch, not online) */
    if (in.coin[0] || in.coin[1]) v |= 0x0100;
    if (g_net_test >= 0) v |= net_test_input((long)g_frame, g_net_test);
    return v;
}

static void read_local(S12Inputs *in) {
    int blocked = !g_headless && menu_host_input_blocked();     /* menu open, or its button still held */
    if (!blocked) pad_apply(in);
    for (int i = 0; i < 2; i++) if (g_pad_coin_held[i]) in->player[i] &= (uint16_t)~0x80;   /* coin+start = menu */
    in->coin[0] = in->coin[1] = 0;              /* keyboard/controller coins arrive as the pulse below */
    script_inputs((long)g_frame, in);           /* scripted coins are already short presses */
    if (savetest_active()) { in->player[0] |= savetest_input(0); in->player[1] |= savetest_input(1); }
    if (g_coin_pulse[0]) in->coin[0] = 1;
    if (g_coin_pulse[1]) in->coin[1] = 1;
    if (g_test_pulse > 0) in->test = 1;
    if (g_headless || blocked) return;
    /* cabinet bits for pad.h's KB_*: up down left right, buttons 1-6, start (the coin is coin_update's pulse) */
    static const uint16_t kb_bits[KB_COUNT] = {0x20, 0x10, 0x08, 0x04, 0x02, 0x01, 0x8000, 0x4000, 0x2000, 0x1000, 0x80, 0};
    const PadMap *pm = pad_map();
    for (int pl = 0; pl < 2; pl++)
        for (int k = 0; k < KB_COUNT; k++)
            if (kb_bits[k] && pm->key[pl][k] && video_key(pm->key[pl][k]) && !(k == KB_START && g_key_start_hidden[pl]))
                in->player[pl] |= kb_bits[k];
    if (video_key('9')) in->player[0] |= 0x40;
    if (video_key(VK_F2)) in->test = 1;
    if (video_key(VK_F3)) in->service_dip = 1;
}

static void at_exit(void) {
    wav_close();
    eeprom_flush();
    if (g_headless) {                 /* debugging aids for test runs; players don't need them */
        write_vram_bmp("vram.bmp");
        write_rgb_bmp("screen.bmp", g_screen, g_screen_w, g_screen_h);
    }
    rt_log("exit after %llu frames", (unsigned long long)g_frame);
}

/* Audio, once per frame. The display sets the pace, so the sound card's clock can drift against it.
 * Rate control: each frame's audio is stretched or squeezed by a fraction of a percent so that about three
 * buffers stay queued. The pitch change is far below what anyone can hear, and the card never runs dry. */
static void audio_frame(void) {
    static int16_t raw[2048 * 2], dec[1024 * 2], out[800 * 2];
    int n = s12sound_audio_take_raw(raw, 2048);
    int m = n / 2;                                  /* 88.2 kHz -> 44.1 kHz: average pairs */
    for (int i = 0; i < m; i++) {
        dec[i * 2] = (int16_t)((raw[i * 4] + raw[i * 4 + 2]) / 2);
        dec[i * 2 + 1] = (int16_t)((raw[i * 4 + 1] + raw[i * 4 + 3]) / 2);
    }
    wav_write(dec, m);                              /* recordings are exact, no rate control */
    if (g_mute || g_headless || m == 0) return;
    if (g_volume < 100) {                           /* volume from the menu (perceptual curve) */
        int v = g_volume * g_volume / 100;
        for (int i = 0; i < m * 2; i++) dec[i] = (int16_t)(dec[i] * v / 100);
    }
    int q = audio_queued();
    if (q < 0) return;
    if (q == 0) {                                   /* ran dry (start-up, or a stall): add a cushion */
        static const int16_t silence[735 * 2];
        audio_push(silence, 735);
        audio_push(silence, 735);
    }
    int target = m - (q - 3) * 3;                   /* fewer samples when too much is queued, more when too little */
    if (target < m - 12) target = m - 12;
    if (target > m + 12) target = m + 12;
    if (target > 800) target = 800;
    for (int i = 0; i < target; i++) {              /* linear resample m -> target frames */
        int64_t pos = (int64_t)i * (m - 1) * 65536 / (target > 1 ? target - 1 : 1);
        int k = (int)(pos >> 16), f = (int)(pos & 0xFFFF);
        int k2 = k + 1 < m ? k + 1 : k;
        out[i * 2] = (int16_t)(dec[k * 2] + (((dec[k2 * 2] - dec[k * 2]) * f) >> 16));
        out[i * 2 + 1] = (int16_t)(dec[k * 2 + 1] + (((dec[k2 * 2 + 1] - dec[k * 2 + 1]) * f) >> 16));
    }
    audio_push(out, target);
}

/* frame work-time statistics (time spent emulating, excluding the wait for the next frame) */
static LARGE_INTEGER g_work_start;
static double g_work_max, g_work_sum;
static int g_work_over;
static double g_gap_max, g_gap_min = 1e9;   /* time between displayed frames */
static int g_late;                          /* frames that missed a display refresh */
static int g_hd_frames;                     /* frames drawn by the high-resolution renderer */
static const char *g_pending_hd_shot;
int hd_d3d_save(const char *path);
extern int g_hd_scale_override, g_hd_affine;
static double g_t_audio, g_t_present;
float g_ui_fps = 60;
void d3d_request_backbuffer_save(const char *path);
static void ui_demo(const char *prefix);

/* Opt out of Windows 10/11 power throttling ("efficiency mode"), which runs the CPU slowly for processes it
 * thinks are idle; our frames are mostly waiting, so it kicks in and makes some frames miss the display. */
static void disable_power_throttling(void) {
    typedef struct { ULONG Version, ControlMask, StateMask; } PowerThrottle;
    typedef BOOL (WINAPI *SetProcInfoFn)(HANDLE, int, LPVOID, DWORD);
    SetProcInfoFn fn = (SetProcInfoFn)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetProcessInformation");
    if (!fn) return;
    PowerThrottle pt = {1, 0x1 /* EXECUTION_SPEED */, 0 /* off */};
    BOOL ok = fn(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &pt, sizeof pt);
    rt_log("power throttling opt-out: %s", ok ? "ok" : "not available");
}

/* FGT_STRESS=<start frame>:<steps>: while the game runs, switch display modes and open the menu over and over
 * (one action every few frames, keys sent the way the keyboard sends them). Exits when done. */
static void stress_tick(void) {
    static int checked, start, steps, step, wait, phase;
    static unsigned seed = 12345, act;
    static long t;
    if (!checked) {
        const char *e = getenv("FGT_STRESS");
        checked = 1;
        if (!e || sscanf(e, "%d:%d", &start, &steps) != 2) steps = 0;
        if (steps) {   /* the keys below work the menu the one-step way, starting on Picture */
            g_settings.menu_style = 1;
            ui_menu_set_page(UI_PAGE_PICTURE);
        }
    }
    if (!steps || (long)g_frame < start) return;
    {   /* FGT_STRESS_KEYS=k1,k2,...: one key every 20 frames (hex virtual-key codes) */
        static const char *e;
        static int checked2;
        if (!checked2) { checked2 = 1; e = getenv("FGT_STRESS_KEYS"); }
        if (e) {
            if (++t < 20) return;
            t = 0;
            if (!*e) return;
            int vk = (int)strtol(e, (char **)&e, 16);
            if (*e == ',') e++;
            rt_log("stress key %02X at frame %llu", vk, (unsigned long long)g_frame);
            video_inject_key(vk);
            return;
        }
    }
    {   /* FGT_STRESS_COMBOS: every display mode x graphics x quality x filter x shape, set directly, 20 frames each,
         * with the window minimised and restored at every display mode */
        static int combos = -1, c;
        if (combos < 0) combos = getenv("FGT_STRESS_COMBOS") != NULL;
        if (combos) {
            if (++t < wait) return;
            t = 0;
            wait = 20;
            int total = 3 * 7 * 5 * 3;
            if (getenv("FGT_STRESS_ALTTAB") && c < total) c = total + 6;   /* only the focus test */
            if (c >= total + 6 && c < total + 6 + 20) {   /* exclusive full screen, focus away and back 10 times */
                if (c == total + 6) { g_settings.display_mode = DISPLAY_EXCLUSIVE; menu_host_apply(); }
                video_test_defocus((c - total) % 2 == 0);
                rt_log("stress: focus %s", (c - total) % 2 == 0 ? "away" : "back");
                c++;
                wait = 60;
                return;
            }
            if (c == total + 26) { rt_log("stress done"); exit(0); }
            if (c >= total) {              /* finally: minimise and restore, in each display mode */
                int m = (c - total) / 2;
                if ((c - total) % 2 == 0) { g_settings.display_mode = m; menu_host_apply(); video_test_minimize(1); wait = 90; }
                else { video_test_minimize(0); wait = 90; }
                rt_log("stress: display %d, %s", m, (c - total) % 2 ? "restored" : "minimised");
                c++;
                return;
            }
            int v = c++;
            g_settings.aspect = v % 3; v /= 3;
            g_settings.filter = v % 5; v /= 5;
            int q = v % 7; v /= 7;         /* 0-5 quality with enhanced graphics, 6 = original graphics */
            g_settings.enhanced = q < 6;
            if (q < 6) g_settings.quality = q;
            g_settings.display_mode = v;
            menu_host_apply();
            if (c % 15 == 1) rt_log("stress combo %d/%d at frame %llu", c, total, (unsigned long long)g_frame);
            return;
        }
    }
    {   /* FGT_STRESS_SWEEP: instead of random actions, every option of the Picture, Sound, Controls (the game's
         * buttons) and System (the arcade's settings, not the operator menu or the menu's own rows) pages,
         * one at a time: open the menu, step through its values (or toggle it twice), close, let the fight run */
        static int sweep = -1, n, k;
        static int keys[4000][2];                  /* key, frames to wait after it */
        if (sweep < 0) {
            sweep = getenv("FGT_STRESS_SWEEP") != NULL;
            if (sweep) {
#define K(v, w) do { if (n < 4000) { keys[n][0] = (v); keys[n][1] = (w); n++; } } while (0)
                static const int rows[4] = {12, 3, 11, 11};   /* each page's last row swept */
                for (int pg = 0; pg < 4; pg++)
                    for (int r = 0; r < rows[pg] + 1; r++) {
                        K(-1, 10);
                        if (r) K(VK_DOWN, 4);
                        for (int i = 0; i < 6; i++) K(VK_RIGHT, 12);        /* every value of a choice / slider */
                        K(VK_RETURN, 12);                                   /* toggles, and a button capture... */
                        K(-3, 8);                                           /* ...cancelled */
                        K(VK_RETURN, 12);
                        K(-3, 8);
                        for (int i = 0; i < 3; i++) K(VK_LEFT, 12);
                        K(-2, 45);                                          /* close, the fight runs */
                        if (r == rows[pg]) { K(-1, 10); K('E', 8); K(-2, 30); }   /* next page */
                    }
#undef K
                rt_log("stress sweep: %d key presses", n);
            }
        }
        if (sweep) {
            if (++t < wait) return;
            t = 0;
            if (k == n) { rt_log("stress done"); exit(0); }
            if (k % 20 == 0) rt_log("stress sweep %d/%d at frame %llu", k, n, (unsigned long long)g_frame);
            int v = keys[k][0];                    /* -1 open, -2 close, -3 cancel a button capture (if any) */
            if (v == -1) v = ui_menu_wants_pause() ? 0 : VK_TAB;
            else if (v == -2) v = ui_menu_wants_pause() ? VK_TAB : 0;
            else if (v == -3) v = menu_host_capturing() ? VK_ESCAPE : 0;
            if (v) video_inject_key(v);
            wait = keys[k][1];
            k++;
            return;
        }
    }
    if (++t < wait) return;
    t = 0;
    if (phase == 0) {
        if (step == steps) { rt_log("stress done"); exit(0); }
        seed = seed * 1103515245u + 12345u;
        act = (seed >> 16) % 5;
        wait = 1 + (int)((seed >> 8) % 40);
        rt_log("stress %d at frame %llu: %s, %d frames apart", step, (unsigned long long)g_frame,
               (const char *[]){"F11", "menu open/close", "menu display mode", "menu open + F11", "F9"}[act], wait);
        step++;
    }
    static const int seq[5][4] = {{VK_F11}, {VK_TAB, VK_TAB}, {VK_TAB, VK_RIGHT, VK_TAB}, {VK_TAB, VK_F11, VK_TAB}, {VK_F9}};
    int vk = phase < 4 ? seq[act][phase] : 0;
    if (vk) { video_inject_key(vk); phase++; }
    if (!vk || phase == 4 || !seq[act][phase]) phase = 0;
}

static uint64_t ram_fingerprint(void) {
    uint64_t h = 1469598103934665603ull;
    for (uint32_t i = 0; i + 8 <= RAM_SIZE; i += 8) { uint64_t w; memcpy(&w, g_ram + i, 8); h ^= w; h *= 1099511628211ull; }
    return h;
}

const uint32_t *plat_screen(int *w, int *h) { *w = g_screen_w; *h = g_screen_h; return g_screen; }
void plat_after_load(void) { grab_display(); }

void plat_vblank(void) {
    savetest_vblank();          /* FGT_SAVETEST only */
    if (netplay_active()) {
        netplay_vblank();                              /* may put the machine back to an earlier frame */
        if (netplay_replaying()) {                     /* a frame played again: not shown or heard */
            static int16_t raw[2048 * 2];
            while (s12sound_audio_take_raw(raw, 2048) == 2048) {}
            uncensored_frame();
            return;
        }
    } else savestates_point();                          /* a save, load or undo asked for (may go to another moment) */
    {
        LARGE_INTEGER now, freq;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&freq);
        if (g_work_start.QuadPart) {
            double ms = (double)(now.QuadPart - g_work_start.QuadPart) * 1000.0 / (double)freq.QuadPart;
            if (ms > g_work_max) g_work_max = ms;
            g_work_sum += ms;
            if (ms > 16.0) g_work_over++;
        }

    }
    if (g_frame % 60 == 0) {
        /* real (wall-clock) frame rate over the last 60 frames */
        static LARGE_INTEGER last, freq;
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
        double fps = last.QuadPart ? 60.0 * (double)freq.QuadPart / (double)(now.QuadPart - last.QuadPart) : 0;
        last = now;
        rt_log("-- frame %llu -- %.1f fps, work avg %.1f ms, worst %.1f ms, %d frames over 16 ms, high-res %d/60, frame gap %.1f-%.1f ms (%d late), repeated frames on screen %d, audio queue %d, slowest audio %.1f ms, present %.1f ms, GPU %.2f ms at %dx",
               (unsigned long long)g_frame, fps, g_work_sum / 60.0, g_work_max, g_work_over, g_hd_frames, g_gap_min, g_gap_max, g_late, g_headless ? -1 : video_take_repeats(), audio_queued(), g_t_audio, g_t_present,
               g_headless ? 0.0f : hd_d3d_gpu_ms(), g_headless ? 0 : hd_d3d_scale());
        g_late = 0; g_t_audio = g_t_present = 0; g_hd_frames = 0;
        g_gap_max = 0; g_gap_min = 1e9;
        g_work_max = g_work_sum = 0;
        g_work_over = 0;
    }
    grab_display();
    if (!netplay_active()) {    /* (online, netplay_vblank read the controls) */
        pad_poll();
        coin_update();
    }
    uncensored_frame();
    if (g_test_pulse > 0) g_test_pulse--;
    {   /* debug: FGT_RAM_DUMP=<frame>:<path> writes the 4 MB RAM image at that frame */
        static long dump_frame = -2;
        static char dump_path[260];
        if (dump_frame == -2) {
            const char *e = getenv("FGT_RAM_DUMP");
            dump_frame = -1;
            if (e && sscanf(e, "%ld:%259s", &dump_frame, dump_path) != 2) dump_frame = -1;
        }
        static long every = -2;   /* FGT_RAM_DUMP_EVERY=<N>:<prefix>: <prefix>_<frame>.bin every N frames (studies) */
        static char every_prefix[200];
        if (every == -2) {
            const char *e = getenv("FGT_RAM_DUMP_EVERY");
            every = -1;
            if (e && sscanf(e, "%ld:%199s", &every, every_prefix) != 2) every = -1;
        }
        if (every > 0 && g_frame % (uint64_t)every == 0) {
            char p[260];
            snprintf(p, sizeof p, "%s_%05llu.bin", every_prefix, (unsigned long long)g_frame);
            FILE *f = fopen(p, "wb");
            if (f) { fwrite(g_ram, 1, RAM_SIZE, f); fclose(f); }
        }
        if (dump_frame >= 0 && (long)g_frame == dump_frame) {
            FILE *f = fopen(dump_path, "wb");
            if (f) { fwrite(g_ram, 1, RAM_SIZE, f); fclose(f); rt_log("RAM dumped to %s", dump_path); }
        }
    }
    if (!g_headless) {
        char st[160];
        snprintf(st, sizeof st, "frame %llu, menu %s, display %d, enhanced %d, quality %d, filter %d",
                 (unsigned long long)g_frame, ui_menu_visible() ? "open" : "closed", g_settings.display_mode,
                 g_settings.enhanced, g_settings.quality, g_settings.filter);
        watchdog_note(st);
        {   /* FGT_TEST_HANG=<frame>: stall for 5 seconds there (checks the watchdog) */
            static long hang = -2;
            if (hang == -2) hang = getenv("FGT_TEST_HANG") ? atol(getenv("FGT_TEST_HANG")) : -1;
            if ((long)g_frame == hang) Sleep(5000);
        }
        stress_tick();
        menu_host_frame(1.0f / 60.0f);
        static const char *demo;
        static int demo_checked;
        if (!demo_checked) { demo_checked = 1; demo = getenv("FGT_UI_DEMO"); }
        if (demo && g_frame == 2400) ui_demo(demo);
    }
    {   /* FGT_WATCH=<hex address>[,2]: log every change of that RAM byte (or 16-bit value) (finding game variables) */
        static int checked, wide;
        static uint32_t watch;
        static int last = -1;
        if (!checked) {
            const char *e = getenv("FGT_WATCH");
            checked = 1;
            if (e) { char *end; watch = (uint32_t)strtoul(e, &end, 16); wide = end[0] == ',' && end[1] == '2'; }
        }
        if (watch) {
            int v = wide ? MEM_R16(watch) : MEM_R8(watch);
            if (v != last) { rt_log("watch %08X: %d -> %d at frame %llu", watch, last, v, (unsigned long long)g_frame); last = v; }
        }
    }
    for (int i = 0; ; i++) {                      /* scripted "set name=value" (arcade settings) */
        const char *set = script_set((long)g_frame, i);
        if (!set) break;
        char name[48];
        int value;
        unsigned addr;
        if (set[0] == '@' && sscanf(set + 1, "%x=%d", &addr, &value) == 2) {      /* poke */
            MEM_W8(addr, (uint8_t)value);
            rt_log("script: poke %08X = %d", addr, value);
        } else if (set[0] == '!') {                                               /* vram dump */
            char path[300];
            snprintf(path, sizeof path, "%s.vram", set + 1);
            FILE *f = fopen(path, "wb");
            if (f) { fwrite(g_vram, sizeof g_vram, 1, f); fclose(f); }
            snprintf(path, sizeof path, "%s.ram", set + 1);                   /* and main RAM */
            f = fopen(path, "wb");
            if (f) { fwrite(g_ram, RAM_SIZE, 1, f); fclose(f); }
            rt_log("script: vram and ram saved as %s.vram/.ram", set + 1);
        } else if (sscanf(set, "%47[^=]=%d", name, &value) == 2 && arcade_setting_find(name) >= 0) {
            arcade_setting_set(arcade_setting_find(name), value);
            rt_log("script: %s = %d", name, value);
        } else rt_log("script: bad setting '%s'", set);
    }
    {
        const char *shot = script_shot((long)g_frame);
        if (shot) {
            char path[300];
            snprintf(path, sizeof path, "%s.bmp", shot);
            write_rgb_bmp(path, g_screen, g_screen_w, g_screen_h);
            rt_log("screenshot %s at frame %llu", path, (unsigned long long)g_frame);
            g_pending_hd_shot = shot;      /* saved after this frame is drawn */
        }
    }
    LARGE_INTEGER t0, t1, t2, t3, qf;
    QueryPerformanceCounter(&t0);
    audio_frame();
    QueryPerformanceCounter(&t1);
    if (!g_headless) {
        static char bb_path[300];
        if (g_pending_hd_shot) {            /* also what reaches the window (filters, menu): <name>_screen.bmp */
            snprintf(bb_path, sizeof bb_path, "%s_screen.bmp", g_pending_hd_shot);
            d3d_request_backbuffer_save(bb_path);
        }
        if (!video_present(g_screen, g_screen_w, g_screen_h, gpu_hd_frame())) exit(0);
        if (video_hd_used()) g_hd_frames++;
        if (g_pending_hd_shot) {
            char path[300];
            snprintf(path, sizeof path, "%s_hd.bmp", g_pending_hd_shot);
            if (video_hd_used() && hd_d3d_save(path)) rt_log("screenshot %s (high resolution)", path);
            g_pending_hd_shot = NULL;
        }
        QueryPerformanceCounter(&t2);
        video_wait_frame();
        QueryPerformanceCounter(&t3);
        QueryPerformanceFrequency(&qf);
        double k = 1000.0 / (double)qf.QuadPart;
        double ta = (double)(t1.QuadPart - t0.QuadPart) * k, tp = (double)(t2.QuadPart - t1.QuadPart) * k;
        if (ta > g_t_audio) g_t_audio = ta;
        if (tp > g_t_present) g_t_present = tp;
        /* time between frames reaching the screen */
        static LARGE_INTEGER prev;
        LARGE_INTEGER now, freq;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&freq);
        if (prev.QuadPart) {
            double gap = (double)(now.QuadPart - prev.QuadPart) * 1000.0 / (double)freq.QuadPart;
            if (gap > g_gap_max) g_gap_max = gap;
            if (gap < g_gap_min) g_gap_min = gap;
            if (gap > 20.0) g_late++;
        }
        prev = now;
        {   /* frame rate shown by the overlay counter (smoothed) */
            static LARGE_INTEGER last_fps;
            if (last_fps.QuadPart) {
                double ms = (double)(now.QuadPart - last_fps.QuadPart) * 1000.0 / (double)freq.QuadPart;
                if (ms > 0) g_ui_fps = g_ui_fps * 0.95f + (float)(1000.0 / ms) * 0.05f;
            }
            last_fps = now;
        }
        /* menu open: the game stays paused here, the frozen frame keeps being shown under the menu */
        while (ui_menu_wants_pause()) {
            pad_poll();
            stress_tick();
            netplay_idle();     /* online: the other player waits meanwhile */
            menu_host_frame(1.0f / 60.0f);
            if (!netplay_active()) savestates_point();      /* from the menu's SAVE STATES page */
            if (!video_present(g_screen, g_screen_w, g_screen_h, gpu_hd_frame())) exit(0);
            video_wait_frame();
        }
        bg_pause();
    }
    QueryPerformanceCounter(&g_work_start);
    if (g_max_frames > 0 && (long)g_frame >= g_max_frames) {
        rt_log("frame limit reached");
        printf("[stop] reached %ld frames, RAM fingerprint %016llX\n", g_max_frames, (unsigned long long)ram_fingerprint());
        fflush(stdout);
        exit(0);
    }
}

/* System > Pause in the background (off by default): the game stands still while another window is in front, the
 * sound card held, a notice at the top, until the window is in front again (or the menu opens over it). Never
 * online, never in test runs (they run unattended, often without the focus). The watchdog sees frames all along. */
static int bg_pause_wanted(void) {
    return g_settings.bg_pause && !video_focused() && !netplay_active() && !g_headless && !g_scripted && g_max_frames <= 0 &&
           g_net_test < 0 && !getenv("FGT_UI_DEMO") && !getenv("FGT_STRESS") && !getenv("FGT_SAVETEST") && !getenv("FGT_FAKE_PAD");
}
static void bg_pause(void) {
    if (!bg_pause_wanted()) return;
    rt_log("paused while another window is in front");
    ui_notice("Paused while another window is in front");
    audio_pause(1);
    while (bg_pause_wanted() && !ui_menu_wants_pause()) {
        pad_poll();
        menu_host_frame(1.0f / 60.0f);
        if (!video_present(g_screen, g_screen_w, g_screen_h, gpu_hd_frame())) exit(0);
        video_wait_frame();
    }
    ui_notice(NULL);
    audio_pause(0);
    rt_log("carrying on (the window is in front again)");
}

static NetplayOptions g_net = {0, NULL, 7600, 2, 0, 0};
static void start_online(void);

int main(int argc, char **argv) {
    {   /* FGT_HEAP_SHIFT=<KB> (tests): allocations land elsewhere than usual (a save file must not depend on them) */
        const char *e = getenv("FGT_HEAP_SHIFT");
        if (e) { volatile char *p = malloc((size_t)atoi(e) * 1024u); if (p) p[0] = 1; }
    }
    {
        int rom_given = 0;
        for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--rom")) rom_given = 1;
        find_game_files(rom_given);
    }
#ifdef FGT_MEMWATCH
    memwatch_init();
#endif
    settings_defaults(&g_settings);
    settings_load(&g_settings, "settings.ini");
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc) g_max_frames = atol(argv[++i]);
        else if (!strcmp(argv[i], "--rom") && i + 1 < argc) g_rom_dir = argv[++i];
        else if (!strcmp(argv[i], "--headless")) g_headless = 1;
        else if (!strcmp(argv[i], "--fullscreen")) g_start_fullscreen = 1;
        else if (!strcmp(argv[i], "--keep-eeprom")) g_keep_eeprom = 1;
        else if (!strcmp(argv[i], "--native")) g_settings.enhanced = 0;
        else if (!strcmp(argv[i], "--affine")) g_settings.perspective = 0;
        else if (!strcmp(argv[i], "--render-scale") && i + 1 < argc) { extern int g_hd_scale_override; g_hd_scale_override = atoi(argv[++i]); g_cli_scale = g_hd_scale_override; }
        else if (!strcmp(argv[i], "--wav") && i + 1 < argc) g_wav_path = argv[++i];
        else if (!strcmp(argv[i], "--mute")) g_mute = 1;
        else if (!strcmp(argv[i], "--script") && i + 1 < argc) { if (!script_load(argv[++i])) return 1; g_scripted = 1; }
        else if (!strcmp(argv[i], "--netplay-host") && i + 1 < argc) { g_net.host = 1; g_net.port = atoi(argv[++i]); }
        else if (!strcmp(argv[i], "--netplay-join") && i + 1 < argc) g_net.join = argv[++i];
        else if (!strcmp(argv[i], "--netplay-delay") && i + 1 < argc) g_net.delay = atoi(argv[++i]);
    }
    /* Scripted / headless runs always start from a blank EEPROM (first power-on) and never overwrite the
     * player's eeprom.bin. --keep-eeprom opts back in. */
    if (g_headless && !g_keep_eeprom) g_eeprom_volatile = 1;
    uint32_t main_size, snd_size, wave_size;
    uint8_t *mainbin, *snd, *wave;
    char main_path[512];
    snprintf(main_path, sizeof main_path, "%s/main.bin", g_rom_dir);
    if (GetFileAttributesA(main_path) == INVALID_FILE_ATTRIBUTES && romfs_listed(g_rom_dir)) {
        load_from_zip(&g_prg_rom, &g_banked_rom, &g_banked_size, &mainbin, &main_size, &snd, &snd_size, &wave,
                      &wave_size);
    } else {
        g_prg_rom = load_file("prg.bin", NULL);
        g_banked_rom = load_file("banked.bin", &g_banked_size);
        mainbin = load_file("main.bin", &main_size);
        /* sound / I-O board: H8 program and C352 sample ROM */
        snd = load_file("sound.bin", &snd_size);
        wave = load_file("wave.bin", &wave_size);
    }
    s12sound_init(snd, snd_size, wave, wave_size);
    free(snd);

    /* System 12 loader: copy the game image from ROM 0x1FC28000 to RAM 0x801F0000 */
    memcpy(g_ram + 0x1F0000, mainbin, main_size);
    free(mainbin);

    atexit(at_exit);
    if (!g_headless) {
        if (g_start_fullscreen) g_settings.display_mode = DISPLAY_BORDERLESS;   /* --fullscreen overrides settings.ini */
        g_gpu_choice = g_settings.gpu;              /* the graphics card is picked once, at start-up */
        g_aspect_mode = g_settings.aspect;
        video_init("ReLayer", 960, 720);
        /* keep background programs from stealing time slices mid-frame */
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        disable_power_throttling();
    }
    audio_set_device(g_settings.audio_device);     /* (Sound output: opened straight onto the chosen device) */
    if (!g_headless && !g_mute) audio_init(S12SND_OUT_RATE);
    if (!g_headless || getenv("FGT_FAKE_PAD")) pad_init("controls.ini");
    if (!g_headless) { watchdog_start(); menu_host_init(); }          /* applies the settings (full screen, graphics, volume...) */
    g_unlock_all = g_settings.unlock_all;
    g_uncensored = g_settings.uncensored;
    {   /* FGT_UNCENSORED=0/1 overrides settings.ini (tests) */
        const char *e = getenv("FGT_UNCENSORED");
        if (e && *e) g_uncensored = atoi(e) != 0;
    }
    if (g_cli_scale) { extern int g_hd_scale_override; g_hd_scale_override = g_cli_scale; }
    if (g_wav_path) wav_open(g_wav_path, S12SND_OUT_RATE);
    hw_init();
    { extern int h8_idle_skip; if (getenv("FGT_NO_IDLESKIP")) h8_idle_skip = 0; }   /* to compare: the sound CPU's idle skip off */
    {   /* online-play tests (tools/netplay_test.py) */
        const char *e = getenv("FGT_NET_TEST");
        if (e && *e) g_net_test = atoi(e) ? 1 : 0;
        e = getenv("FGT_NET_SOLO");
        if (e && *e) g_net_solo = atoi(e);
    }
    if (g_net.host || g_net.join) start_online();
    cpu_set_sr(0x40000000u);       /* COP2 enabled, interrupts off */
    R(29) = 0x801FFFF0u;
    R(31) = 0;
    rt_log("starting game at 801F0000");
    coro_run_main(f_801F0000);     /* the game's main thread, on a stack that save states include (coro.h) */
    rt_log("game returned to the loader");
    return 0;
}

/* ---- FGT_UI_DEMO=<prefix>: open the menu mid-fight, step through every page and save screenshots ---- */
void menu_host_cancel_capture(void);
static int demo_frames_ss;   /* do save state requests meanwhile, as the menu's pause loop does */
static void demo_frames(int n) {
    for (int i = 0; i < n; i++) {
        pad_poll();
        menu_host_frame(1.0f / 60.0f);
        if (demo_frames_ss) savestates_point();
        if (!video_present(g_screen, g_screen_w, g_screen_h, gpu_hd_frame())) exit(0);
        video_wait_frame();
    }
}
static void demo_shot(const char *prefix, const char *name) {
    static char path[8][200];
    static int n;
    char *p = path[n++ & 7];
    snprintf(p, 200, "%s_%s.bmp", prefix, name);
    d3d_request_backbuffer_save(p);
    demo_frames(1);
}
/* Menu style Tabs, one picture per section: the preview card (Sharp, CRT curved), every section in turn with the
 * Quit box, the System page's last rows and the save states page with the keyboard's hints, a tab under the mouse
 * and clicked, then Peek. */
static void demo_tabs(const char *prefix, const Settings *saved) {
    g_settings.menu_style = 2;
    ui_menu_set_page(UI_PAGE_PICTURE);
    ui_menu_toggle(UI_DEV_PAD);
    demo_frames(45);
    demo_shot(prefix, "tabs_picture");
    ui_menu_test_row("Screen filter");              /* the preview card, bigger on the left */
    demo_frames(40);
    demo_shot(prefix, "tabs_filter");
    for (int i = 0; i < 4; i++) ui_key(UI_RIGHT, UI_DEV_PAD);   /* Sharp -> CRT (curved) */
    demo_frames(30);
    demo_shot(prefix, "tabs_filter_crt");
    static const char *const pages[] = {"tabs_sound", "tabs_controls", "tabs_system", "tabs_online", "tabs_quit"};
    for (int k = 0; k < 5; k++) {
        ui_key(UI_NEXT_TAB, UI_DEV_PAD);
        demo_frames(30);
        demo_shot(prefix, pages[k]);
        if (k == 1) {                               /* Controls: player 1's keys (Show: Keyboard, player 1) */
            ui_key(UI_RIGHT, UI_DEV_PAD);
            ui_key(UI_RIGHT, UI_DEV_PAD);
            demo_frames(20);
            demo_shot(prefix, "tabs_controls_keys");
            ui_key(UI_LEFT, UI_DEV_PAD);
            ui_key(UI_LEFT, UI_DEV_PAD);
        }
        if (k == 2) {                               /* System's last rows (Menu style, Game buttons in the menu), keyboard hints */
            for (int i = 0; i < 15; i++) ui_key(UI_DOWN, UI_DEV_KEYBOARD);
            demo_frames(20);
            demo_shot(prefix, "tabs_system_end_keys");
            for (int i = 0; i < 15; i++) ui_key(UI_UP, UI_DEV_PAD);
        }
        if (k == 4) {                               /* QUIT: its box */
            ui_key(UI_OK, UI_DEV_PAD);
            demo_frames(30);
            demo_shot(prefix, "tabs_quitbox");
            ui_key(UI_BACK, UI_DEV_PAD);
            demo_frames(10);
        }
    }
    ui_key(UI_NEXT_TAB, UI_DEV_PAD);               /* (round to RESUME) */
    demo_frames(30);
    demo_shot(prefix, "tabs_resume");
    ui_key(UI_NEXT_TAB, UI_DEV_PAD);
    demo_frames(30);
    demo_shot(prefix, "tabs_saves");
    ui_key(UI_DOWN, UI_DEV_KEYBOARD);               /* keyboard hints (Q / E at the band's ends) */
    demo_frames(20);
    demo_shot(prefix, "tabs_saves_keys");
    ui_key(UI_UP, UI_DEV_PAD);
    g_settings.menu_mouse = 1;                      /* the mouse over a tab, then a click on it */
    ui_mouse(UI_MOUSE_MOVE, 900, 150);
    demo_frames(10);
    demo_shot(prefix, "tabs_mouse_hover");
    ui_mouse(UI_MOUSE_LEFT, 900, 150);
    demo_frames(30);
    demo_shot(prefix, "tabs_mouse_click");
    ui_mouse(UI_MOUSE_MOVE, -1, -1);
    g_settings.menu_mouse = saved->menu_mouse;
    ui_key(UI_PREV_TAB, UI_DEV_PAD);                /* Picture, Screen filter (CRT curved): Peek */
    ui_menu_test_row("Screen filter");
    demo_frames(30);
    ui_menu_test_peek();
    demo_frames(30);
    demo_shot(prefix, "tabs_peek");
    g_settings = *saved;
    settings_save(&g_settings, "settings.ini");
    rt_log("ui demo done");
    exit(0);
}
static void ui_demo(const char *prefix_env) {
    /* (in the program's own memory, at the same address in every run: this stack can be loaded by a later run,
     * and getenv's string is somewhere else then) */
    static char prefix[200];
    snprintf(prefix, sizeof prefix, "%s", prefix_env);
    Settings saved = g_settings;
    if (!getenv("FGT_UI_DEMO_AS_SET"))            /* (the walkthroughs below are written for Two steps; FGT_UI_DEMO_TABS */
        g_settings.menu_style = 0;                 /* sets Tabs; FGT_UI_DEMO_AS_SET keeps the style settings.ini gave) */
    if (getenv("FGT_UI_DEMO_BORDERLESS")) {        /* the menu's own way of switching to borderless */
        ui_menu_toggle(UI_DEV_PAD);
        demo_frames(30);
        ui_key(UI_RIGHT, UI_DEV_PAD);               /* Display mode: Window -> Borderless */
        demo_frames(60);
        demo_shot(prefix, "b1_menu_borderless");
        ui_key(UI_CLOSE, UI_DEV_PAD);
        demo_frames(90);
        demo_shot(prefix, "b2_game_borderless");
        g_settings = saved;
        settings_save(&g_settings, "settings.ini");
        rt_log("ui demo done");
        exit(0);
    }
    if (getenv("FGT_UI_DEMO_MOUSE")) {             /* the menu by mouse (Menu mouse on): sections, a row, B, the Quit box */
        g_settings.menu_mouse = 1;
        ui_menu_toggle(UI_DEV_PAD);
        demo_frames(60);
        ui_mouse(UI_MOUSE_MOVE, 215, 545); ui_mouse(UI_MOUSE_LEFT, 215, 545);     /* SOUND: in one click */
        demo_frames(30);
        demo_shot(prefix, "mouse_1_sound");
        ui_mouse(UI_MOUSE_MOVE, 1300, 420);                                      /* pointing at a row */
        demo_frames(20);
        demo_shot(prefix, "mouse_2_row");
        ui_mouse(UI_MOUSE_RIGHT, 1300, 420);                                     /* right click: back to the list */
        demo_frames(30);
        demo_shot(prefix, "mouse_3_back");
        ui_mouse(UI_MOUSE_WHEEL_DOWN, 1300, 420);                                /* the wheel: next section */
        demo_frames(30);
        demo_shot(prefix, "mouse_4_wheel");
        ui_mouse(UI_MOUSE_MOVE, 195, 880); ui_mouse(UI_MOUSE_LEFT, 195, 880);     /* QUIT: its box */
        demo_frames(30);
        demo_shot(prefix, "mouse_5_quitbox");
        ui_mouse(UI_MOUSE_RIGHT, 195, 880);
        demo_frames(30);
        demo_shot(prefix, "mouse_6_quitbox_closed");
        g_settings = saved;
        settings_save(&g_settings, "settings.ini");
        rt_log("ui demo done");
        exit(0);
    }
    if (getenv("FGT_UI_DEMO_ART")) {               /* every menu picture in the strip in turn (the contact sheet) */
        ui_menu_toggle(UI_DEV_PAD);
        demo_frames(60);
        const int n = uip_art_count();
        for (int i = 0; i < n; i++) {
            char name[64];
            snprintf(name, sizeof name, "art_%02d_%s", i, uip_art_pick(i));
            demo_frames(4);
            demo_shot(prefix, name);
        }
        g_settings = saved;
        settings_save(&g_settings, "settings.ini");
        rt_log("ui demo done");
        exit(0);
    }
    if (getenv("FGT_UI_DEMO_TABS")) {              /* Menu style: Tabs, one picture per section (b: borderless) */
        if (getenv("FGT_UI_DEMO_TABS")[0] == 'b') { video_apply_display(DISPLAY_BORDERLESS, saved.window_size, 0); demo_frames(90); }
        if (getenv("FGT_UI_DEMO_PICTURES")) g_settings.menu_pictures = atoi(getenv("FGT_UI_DEMO_PICTURES"));
        demo_tabs(prefix, &saved);
    }
    if (getenv("FGT_UI_DEMO_MENU")) {              /* just the menu open over the game: one picture per page */
        /* FGT_UI_DEMO_MENU: b = borderless full screen; s = the save state keys first (F5, F6, F8, F4); sl = load slot 1
         * saved by an earlier s run instead (a fresh-run load). FGT_UI_DEMO_PICTURES=0-3: the menu's pictures. */
        if (getenv("FGT_UI_DEMO_MENU")[0] == 'b') { video_apply_display(DISPLAY_BORDERLESS, saved.window_size, 0); demo_frames(90); }
        demo_shot(prefix, "fight");                 /* the fight as it is, before the menu */
        if (getenv("FGT_UI_DEMO_PICTURES")) g_settings.menu_pictures = atoi(getenv("FGT_UI_DEMO_PICTURES"));
        if (strchr(getenv("FGT_UI_DEMO_MENU"), 's')) {   /* 's': the save state keys first (saves into saves\) */
            /* A load goes back into the middle of an earlier step (this stack is part of the saved moment), so
             * the step count is a host global, and each wait shoots the latest step's picture. */
            static const int keys[6] = {SS_SAVE, SS_NEXT, SS_SAVE, SS_PREV, SS_LOAD, SS_UNDO};
            static const char *const shots[6] = {"ss1_saved", "ss2_slot", NULL, NULL, "ss3_loaded", "ss4_undone"};
            static int step, shot_done[6];
            demo_frames_ss = 1;
            if (strchr(getenv("FGT_UI_DEMO_MENU"), 'l')) {   /* 'l': load slot 1 from an earlier run's 's' instead */
                step = 6;                                    /* (that moment is inside this loop: it shoots ss4) */
                video_inject_key(pad_map()->ss_key[SS_LOAD]);
                demo_frames(60);
                rt_log("ui demo: still here, so the load didn't happen");
            }
            while (step < 6) {
                video_inject_key(pad_map()->ss_key[keys[step++]]);   /* the keyboard keys (F5 ...), as pressed */
                demo_frames(20);
                if (shots[step - 1] && !shot_done[step - 1]) { shot_done[step - 1] = 1; demo_shot(prefix, shots[step - 1]); }
                demo_frames(150);
            }
            demo_frames_ss = 0;
        }
        if (strchr(getenv("FGT_UI_DEMO_MENU"), 't')) demo_tabs(prefix, &saved);   /* 't': the pages in Tabs instead */
        /* the two-step menu: it opens on the list of sections (Picture's page dimmed), A goes in, B comes back */
        ui_menu_set_page(UI_PAGE_PICTURE);
        ui_menu_toggle(UI_DEV_PAD);
        ui_menu_set_focus(0);
        demo_frames(45);
        demo_shot(prefix, "menu_list_picture");
        ui_key(UI_OK, UI_DEV_PAD);
        demo_frames(30);
        demo_shot(prefix, "menu_picture");
        ui_menu_test_row("Screen filter");          /* the preview card */
        demo_frames(40);
        demo_shot(prefix, "menu_filter_card");
        ui_key(UI_BACK, UI_DEV_PAD);
        static const char *pages[] = {"menu_sound", "menu_controls", "menu_system", "menu_online"};
        for (int k = 0; k < 4; k++) {
            ui_key(UI_DOWN, UI_DEV_PAD);
            ui_key(UI_OK, UI_DEV_PAD);
            demo_frames(30);
            demo_shot(prefix, pages[k]);
            if (k == 1) {                          /* Controls: the save state buttons */
                ui_key(UI_RIGHT, UI_DEV_PAD);        /* (the cursor starts on Show) */
                demo_frames(20);
                demo_shot(prefix, "menu_controls_ss");
                ui_key(UI_LEFT, UI_DEV_PAD);
            }
            if (k == 2) {                          /* System's lower rows (Menu style, Menu mouse), keyboard hints */
                for (int i = 0; i < 15; i++) ui_key(UI_DOWN, UI_DEV_KEYBOARD);   /* (16 rows: the last one) */
                demo_frames(20);
                demo_shot(prefix, "menu_system_end_keys");
            }
            ui_key(UI_BACK, UI_DEV_PAD);
        }
        ui_key(UI_DOWN, UI_DEV_PAD);               /* QUIT, then its box */
        demo_frames(30);
        demo_shot(prefix, "menu_list_quit");
        ui_key(UI_OK, UI_DEV_PAD);
        demo_frames(30);
        demo_shot(prefix, "menu_quitbox");
        ui_key(UI_BACK, UI_DEV_PAD);
        ui_key(UI_DOWN, UI_DEV_PAD);               /* RESUME (the page slides away) */
        demo_frames(30);
        demo_shot(prefix, "menu_list_resume");
        ui_key(UI_DOWN, UI_DEV_PAD);               /* SAVE STATES */
        ui_key(UI_OK, UI_DEV_PAD);
        demo_frames(30);
        demo_shot(prefix, "menu_saves");
        demo_frames_ss = 1;                        /* (saves from the page are made where the paused menu loop makes them) */
        ui_key(UI_X, UI_DEV_PAD);                  /* X on a filled slot: saved at once (no second press) */
        demo_frames(30);
        demo_frames_ss = 0;
        demo_shot(prefix, "menu_saves_x");
        ui_key(UI_BACK, UI_DEV_PAD);
        ui_key(UI_DOWN, UI_DEV_PAD);               /* Peek on Picture, Screen filter */
        ui_key(UI_OK, UI_DEV_PAD);
        ui_menu_test_row("Screen filter");
        for (int i = 0; i < 4; i++) ui_key(UI_RIGHT, UI_DEV_PAD);   /* Sharp -> CRT (curved) */
        demo_frames(30);
        demo_shot(prefix, "menu_filter_card_crt");
        ui_menu_test_peek();
        demo_frames(30);
        demo_shot(prefix, "menu_peek");
        g_settings = saved;
        settings_save(&g_settings, "settings.ini");
        rt_log("ui demo done");
        exit(0);
    }
    if (getenv("FGT_UI_DEMO_FILTER")) {            /* the menu's screen filter: Sharp -> Smooth -> Scanlines -> CRT -> CRT (curved) -> Sharp */
        static const char *names[] = {"f1_smooth", "f2_scanlines", "f3_crt", "f4_crt_curved", "f5_sharp"};
        if (getenv("FGT_UI_DEMO_FILTER")[0] == 'b') { video_apply_display(DISPLAY_BORDERLESS, saved.window_size, 0); demo_frames(90); }
        if (strchr(getenv("FGT_UI_DEMO_FILTER"), 'x')) { video_apply_display(DISPLAY_EXCLUSIVE, saved.window_size, 0); demo_frames(120); }
        if (strchr(getenv("FGT_UI_DEMO_FILTER"), 'o')) { extern int g_hd_enabled; g_settings.enhanced = 0; g_hd_enabled = 0; demo_frames(30); }
        for (int k = 0; k < 5; k++) {
            ui_menu_toggle(UI_DEV_PAD);
            demo_frames(30);
            if (k == 0) for (int i = 0; i < 7; i++) { ui_key(UI_DOWN, UI_DEV_PAD); demo_frames(3); }   /* Screen filter (the menu
                                                                                                    * keeps its row) */
            ui_key(UI_RIGHT, UI_DEV_PAD);
            demo_frames(10);
            ui_key(UI_CLOSE, UI_DEV_PAD);
            demo_frames(60);
            demo_shot(prefix, names[k]);
        }
        g_settings = saved;
        settings_save(&g_settings, "settings.ini");
        rt_log("ui demo done");
        exit(0);
    }
    ui_toast("Controller 1 connected");
    demo_frames(30);
    demo_shot(prefix, "0_toast");
    ui_menu_toggle(UI_DEV_PAD);
    demo_frames(40);
    demo_shot(prefix, "1_display");
    for (int i = 0; i < 9; i++) { ui_key(UI_DOWN, UI_DEV_PAD); demo_frames(3); }   /* frame rate counter */
    ui_key(UI_OK, UI_DEV_PAD);
    demo_frames(30);
    demo_shot(prefix, "2_display_fps");
    ui_key(UI_NEXT_TAB, UI_DEV_PAD);
    demo_frames(30);
    demo_shot(prefix, "3_audio");
    ui_key(UI_NEXT_TAB, UI_DEV_PAD);
    for (int i = 0; i < 2; i++) { ui_key(UI_DOWN, UI_DEV_PAD); demo_frames(4); }
    ui_key(UI_OK, UI_DEV_PAD);
    demo_frames(30);
    demo_shot(prefix, "4_controls_capture");
    menu_host_cancel_capture();
    ui_key(UI_NEXT_TAB, UI_DEV_PAD);
    demo_frames(30);
    demo_shot(prefix, "5_game");
    ui_key(UI_NEXT_TAB, UI_DEV_KEYBOARD);
    demo_frames(30);
    demo_shot(prefix, "6_system_keyboard");
    ui_key(UI_CLOSE, UI_DEV_KEYBOARD);
    demo_frames(30);
    /* display modes and picture shapes, without the menu */
    video_apply_display(DISPLAY_BORDERLESS, saved.window_size, 0);
    demo_frames(60);
    demo_shot(prefix, "7_borderless");
    g_aspect_mode = ASPECT_INTEGER;
    demo_frames(10);
    demo_shot(prefix, "8_borderless_integer");
    g_aspect_mode = ASPECT_STRETCH;
    demo_frames(10);
    demo_shot(prefix, "9_borderless_stretch");
    g_aspect_mode = saved.aspect;
    video_apply_display(DISPLAY_EXCLUSIVE, saved.window_size, 0);
    demo_frames(120);
    demo_shot(prefix, "10_exclusive");
    video_apply_display(DISPLAY_WINDOW, 3, 0);
    demo_frames(60);
    demo_shot(prefix, "11_window_1440x1080");
    video_apply_display(saved.display_mode, saved.window_size, saved.monitor);
    demo_frames(30);
    g_settings = saved;
    settings_save(&g_settings, "settings.ini");
    rt_log("ui demo done");
    exit(0);
}

/* ---------------------------------------------------------------- online play (netplay.c) */
/* One frame of a waiting screen before the game starts: the message box over a black picture. 1: cancelled
 * (Esc, or B on a controller). */
int plat_netplay_lobby(const char *title, const char *body) {
    if (g_headless) { Sleep(2); return 0; }
    static uint32_t black[320 * 240];
    ui_dialog(title, body, "Esc", "Cancel");
    ui_update(1.0f / 60.0f);
    pad_poll();
    int cancel = 0, vk;
    while ((vk = video_pop_key()) != 0) if (vk == VK_ESCAPE) cancel = 1;
    {
        static uint32_t before;
        uint32_t held = pad_held_all();
        if ((held & ~before) & (1u << SRC_B)) cancel = 1;
        before = held;
    }
    {   /* FGT_LOBBY_SHOT=<path> (tests): save the waiting screen after a second, then stop */
        static int frames;
        const char *shot = getenv("FGT_LOBBY_SHOT");
        if (shot && ++frames == 60) d3d_request_backbuffer_save(shot);
        if (shot && frames == 62) exit(0);
    }
    if (!video_present(black, 320, 240, NULL)) exit(0);
    video_wait_frame();
    if (cancel) ui_dialog(NULL, NULL, NULL, NULL);
    return cancel;
}

/* While the game waits for the other player: the window keeps working, and after a moment the picture shows
 * a notice. NULL: not waiting (any more). */
void plat_netplay_stall(const char *notice) {
    static int shown;
    if (g_headless) return;
    if (!notice) {
        if (shown) { shown = 0; ui_notice(NULL); }
        if (!video_pump()) exit(0);
        return;
    }
    shown = 1;
    ui_notice(notice);
    ui_update(1.0f / 60.0f);
    if (!video_present(g_screen, g_screen_w, g_screen_h, gpu_hd_frame())) exit(0);
    video_wait_frame();
}

/* A message box until Enter / Esc / A / B. */
static void message_box(const char *title, const char *body) {
    ui_dialog(title, body, "Enter", "OK");
    static uint32_t black[320 * 240];
    uint32_t before = ~0u;
    for (int done = 0; !done;) {
        ui_update(1.0f / 60.0f);
        pad_poll();
        int vk;
        while ((vk = video_pop_key()) != 0) if (vk == VK_ESCAPE || vk == VK_RETURN || vk == VK_SPACE) done = 1;
        uint32_t held = pad_held_all();
        if ((held & ~before) & ((1u << SRC_A) | (1u << SRC_B))) done = 1;
        before = held;
        if (!video_present(g_frame ? g_screen : black, g_frame ? g_screen_w : 320, g_frame ? g_screen_h : 240, NULL)) exit(0);
        video_wait_frame();
    }
    ui_dialog(NULL, NULL, NULL, NULL);
}

void plat_netplay_ended(const char *why) {
    if (g_headless) { fprintf(stderr, "Online play ended: %s\n", why); exit(3); }
    message_box("THE ONLINE GAME HAS ENDED", why);
    menu_host_relaunch("");          /* back to ordinary play: the game starts again */
    exit(0);
}

/* --netplay-host / --netplay-join: connect before the game starts. If it fails, say why and play offline. */
static void start_online(void) {
    g_net.max_frames = g_max_frames;
    g_net.headless = g_headless;
    if (g_net.delay < 0) g_net.delay = 0;
    if (g_net.delay > 8) g_net.delay = 8;
    const char *why = "";
    if (netplay_start(&g_net, &why)) {
        g_eeprom_volatile = 1;       /* the session's settings memory stays in memory: eeprom.bin is left alone */
        ui_dialog(NULL, NULL, NULL, NULL);
        ui_toast(netplay_is_host() ? "Connected: you are player 1" : "Connected: you are player 2");
        return;
    }
    rt_log("netplay: not started: %s", *why ? why : "cancelled");
    if (g_headless) { fprintf(stderr, "Online play could not start: %s\n", why); exit(2); }
    ui_dialog(NULL, NULL, NULL, NULL);
    if (*why) message_box("ONLINE PLAY COULD NOT START", why);
}
