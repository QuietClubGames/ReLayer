/*
 * Save states in files (savestates.h).
 *
 * A save holds the whole machine (gamestate.h), the used part of the game threads' stacks (coro.h) and a
 * picture of the screen. The stacks hold return addresses into the program, so a file only loads into the
 * same build of the program: the program is linked at a fixed address (CMakeLists.txt, no address
 * randomisation), the stacks sit at fixed addresses (coro_win32.c; coro_relocate fixes up a file if they
 * could not), and nothing in the machine's state points into memory allocated at run time.
 *
 * Saving and loading run on the program's own stack with every game thread parked (coro_host_call), at the
 * start of a frame or while the menu holds the game. After a load the game goes on from wherever that save
 * was made. The settings memory (EEPROM: the operator settings) stays as it is in this run.
 *
 * File: "RLSV", version, program hash, frame, time, picture size, state size, stacks size, stack addresses,
 * then the picture (32-bit pixels), the state and the stacks. Written to a .tmp file, then renamed.
 */
#include "savestates.h"
#include "netplay.h"
#include "pad.h"
#include "../core/gamestate.h"
#pragma clang section bss="" data=""
#include "../core/bios.h"
#include "../core/coro.h"
#include "../core/gpu.h"
#include "../core/gpu_hd.h"
#include "../core/gte_precise.h"
#include "../core/hw.h"
#include "../core/log.h"
#include "../ui/ui.h"
#include <windows.h>
#include <direct.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern uint64_t g_frame;

#define MAGIC 0x56534C52u     /* "RLSV" */
#define VERSION 1u
typedef struct {
    uint32_t magic, version;
    uint64_t program, frame;
    int64_t time;
    uint32_t pic_w, pic_h, state_size, stack_size;
    uint32_t stack_lo[CORO_MAX];
    uint32_t pic_wide_x;     /* the widescreen squeeze the picture was drawn with (0 or 4096 = none) */
    uint32_t reserved[7];
} Header;

enum { REQ_NONE, REQ_SAVE, REQ_LOAD, REQ_UNDO };
static int g_req, g_req_slot;

static SaveSlotInfo g_info[SAVE_SLOTS];
static uint32_t *g_pic[SAVE_SLOTS];
static int g_scanned;
static uint32_t g_version_counter;

/* the machine as it was before the last load (undo), and whether the undo has been used (then it holds the load) */
static uint8_t *g_undo_state, *g_undo_stack;
static size_t g_undo_stack_n;
static uint32_t g_undo_lo[CORO_MAX];
static int g_have_undo;

static uint64_t program_hash(void) {
    static uint64_t h;
    if (h) return h;
    char path[MAX_PATH];
    GetModuleFileNameA(NULL, path, sizeof path);
    FILE *f = fopen(path, "rb");
    h = 1469598103934665603ull;
    if (f) {
        static uint8_t buf[1 << 16];
        size_t got;
        while ((got = fread(buf, 1, sizeof buf, f)) > 0)
            for (size_t i = 0; i < got; i++) { h ^= buf[i]; h *= 1099511628211ull; }
        fclose(f);
    }
    return h ? h : 1;
}

static void slot_path(int slot, char *out, size_t n, const char *ext) { snprintf(out, n, "saves\\slot%d.%s", slot + 1, ext); }

static void scan_slot(int i) {
    SaveSlotInfo *s = &g_info[i];
    free(g_pic[i]);
    g_pic[i] = NULL;
    memset(s, 0, sizeof *s);
    s->version = ++g_version_counter;
    char path[64];
    slot_path(i, path, sizeof path, "rls");
    FILE *f = fopen(path, "rb");
    if (!f) return;
    Header h;
    if (fread(&h, sizeof h, 1, f) == 1 && h.magic == MAGIC && h.pic_w <= 1024 && h.pic_h <= 1024) {
        s->exists = 1;
        s->usable = h.version == VERSION && h.program == program_hash() && h.state_size == gamestate_size();
        s->time = h.time;
        g_pic[i] = malloc((size_t)h.pic_w * h.pic_h * 4 + 4);
        if (g_pic[i] && fread(g_pic[i], 4, (size_t)h.pic_w * h.pic_h, f) == (size_t)h.pic_w * h.pic_h) {
            s->pic = g_pic[i];
            s->pic_w = (int)h.pic_w;
            s->pic_h = (int)h.pic_h;
            s->pic_shape_x1000 = h.pic_wide_x >= 1024 && h.pic_wide_x < 4096 ? (int)(1333LL * 4096 / h.pic_wide_x) : 1333;
        }
    }
    fclose(f);
}

const SaveSlotInfo *savestates_slot(int slot) {
    if (slot < 0 || slot >= SAVE_SLOTS) return NULL;
    if (!g_scanned) { g_scanned = 1; for (int i = 0; i < SAVE_SLOTS; i++) scan_slot(i); }
    return &g_info[slot];
}

int savestates_allowed(const char **why) {
    const char *w = NULL;
    if (netplay_active()) w = "Save states are off in online play";
    else if (g_frame < 2) w = "The game has not started yet";
    if (why) *why = w;
    return w == NULL;
}

void savestates_save(int slot) { if (slot >= 0 && slot < SAVE_SLOTS) { g_req = REQ_SAVE; g_req_slot = slot; } }
void savestates_load(int slot) { if (slot >= 0 && slot < SAVE_SLOTS) { g_req = REQ_LOAD; g_req_slot = slot; } }
void savestates_undo(void) { g_req = REQ_UNDO; }
int  savestates_can_undo(void) { return g_have_undo; }

void savestates_delete(int slot) {
    if (slot < 0 || slot >= SAVE_SLOTS) return;
    char path[64];
    slot_path(slot, path, sizeof path, "rls");
    remove(path);
    savestates_slot(0);
    scan_slot(slot);
}

/* ---------------------------------------------------------------- on the program's own stack */
static int write_slot(int slot) {
    _mkdir("saves");
    char tmp[64], path[64];
    slot_path(slot, tmp, sizeof tmp, "tmp");
    slot_path(slot, path, sizeof path, "rls");
    size_t stack_n = coro_snapshot_size();
    uint8_t *stack = malloc(stack_n ? stack_n : 1);
    if (!stack) return 0;
    coro_snapshot(stack);
    gpu_replay_flush();
    Header h;
    memset(&h, 0, sizeof h);
    h.magic = MAGIC; h.version = VERSION; h.program = program_hash(); h.frame = g_frame; h.time = (int64_t)time(NULL);
    int pw = 0, ph = 0;
    const uint32_t *pic = plat_screen(&pw, &ph);
    if (!pic || pw <= 0 || ph <= 0 || pw > 1024 || ph > 1024) pw = ph = 0;
    h.pic_w = (uint32_t)pw; h.pic_h = (uint32_t)ph;
    h.pic_wide_x = (uint32_t)gpu_hd_shown_wide_x();
    h.state_size = (uint32_t)gamestate_size(); h.stack_size = (uint32_t)stack_n;
    for (int i = 0; i < CORO_MAX; i++) h.stack_lo[i] = coro_stack_base(i);
    uint8_t *state = malloc(gamestate_size());
    int ok = 0;
    FILE *f = state ? fopen(tmp, "wb") : NULL;
    if (f) {
        gamestate_save(state);
        ok = fwrite(&h, sizeof h, 1, f) == 1 && (!pw || fwrite(pic, 4, (size_t)pw * ph, f) == (size_t)pw * ph) &&
             fwrite(state, 1, h.state_size, f) == h.state_size && (!stack_n || fwrite(stack, 1, stack_n, f) == stack_n);
        ok = fclose(f) == 0 && ok;
    }
    free(state);
    free(stack);
    if (ok) ok = MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING) != 0;
    if (!ok) remove(tmp);
    rt_log("savestates: %s slot %d at frame %llu", ok ? "saved" : "could not save", slot + 1, (unsigned long long)g_frame);
    savestates_slot(0);
    scan_slot(slot);
    return ok;
}

static int g_loaded_now;

/* Put back a machine: memory, then the threads' stacks (moved if this run has them elsewhere). The settings
 * memory stays as it is. */
static void put_back(const uint8_t *state, uint8_t *stack, const uint32_t lo[CORO_MAX]) {
    uint8_t eeprom[0x800];
    memcpy(eeprom, eeprom_data(), sizeof eeprom);
    int vol = g_eeprom_volatile;
    gamestate_load(state);
    memcpy(eeprom_data(), eeprom, sizeof eeprom);
    g_eeprom_volatile = vol;
    coro_relocate(stack, lo);
    coro_restore(stack);
    gpu_replay_discard();
    gte_precise_reset();
    g_loaded_now = 1;
}

/* The machine now, kept in memory (the undo of a load) */
static int keep_undo(void) {
    if (!g_undo_state) g_undo_state = malloc(gamestate_size());
    size_t n = coro_snapshot_size();
    uint8_t *s = realloc(g_undo_stack, n ? n : 1);
    if (!g_undo_state || !s) return 0;
    g_undo_stack = s;
    g_undo_stack_n = n;
    gpu_replay_flush();
    gamestate_save(g_undo_state);
    coro_snapshot(g_undo_stack);
    for (int i = 0; i < CORO_MAX; i++) g_undo_lo[i] = coro_stack_base(i);
    return 1;
}

static int read_slot(int slot) {
    char path[64];
    slot_path(slot, path, sizeof path, "rls");
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    Header h;
    int ok = fread(&h, sizeof h, 1, f) == 1 && h.magic == MAGIC && h.version == VERSION &&
             h.program == program_hash() && h.state_size == gamestate_size() && h.stack_size < (64u << 20) &&
             h.pic_w <= 1024 && h.pic_h <= 1024;
    uint8_t *state = ok ? malloc(h.state_size) : NULL, *stack = ok ? malloc(h.stack_size + 4) : NULL;
    ok = ok && state && stack && fseek(f, (long)(sizeof h + (size_t)h.pic_w * h.pic_h * 4), SEEK_SET) == 0 &&
         fread(state, 1, h.state_size, f) == h.state_size && fread(stack, 1, h.stack_size, f) == h.stack_size;
    fclose(f);
    if (ok && keep_undo()) {
        put_back(state, stack, h.stack_lo);
        g_have_undo = 1;
    } else ok = 0;
    free(state);
    free(stack);
    rt_log("savestates: %s slot %d (saved at frame %llu)", ok ? "loaded" : "could not load", slot + 1,
           (unsigned long long)h.frame);
    return ok;
}

static void undo(void) {
    if (!g_have_undo) return;
    /* swap: the machine now becomes the undo, so pressing it again puts the load back */
    uint8_t *state = g_undo_state, *stack = g_undo_stack;
    uint32_t lo[CORO_MAX];
    memcpy(lo, g_undo_lo, sizeof lo);
    g_undo_state = NULL;
    g_undo_stack = NULL;
    if (!keep_undo()) { free(g_undo_state); g_undo_state = state; g_undo_stack = stack; return; }
    put_back(state, stack, lo);
    free(state);
    free(stack);
    rt_log("savestates: undo at frame %llu", (unsigned long long)g_frame);
}

/* what was just done (outside the machine: after a load the code below goes on in the saved moment's copy of
 * savestates_point, whose own variables are that moment's) */
static int g_result, g_done_req, g_done_slot;
static void run_request(void) {
    int req = g_req, slot = g_req_slot;
    g_req = REQ_NONE;
    g_done_req = req;
    g_done_slot = slot;
    g_result = req == REQ_SAVE ? write_slot(slot) : req == REQ_LOAD ? read_slot(slot) : (undo(), 1);
}

/* FGT_STATEFILE=save:N:slot or load:N:slot (several, ';'): at frame N (tests) */
static void test_hook(void) {
    static int checked;
    static char spec[512];
    if (!checked) {
        checked = 1;
        const char *e = getenv("FGT_STATEFILE");
        if (e) snprintf(spec, sizeof spec, "%s", e);
    }
    if (!spec[0]) return;
    for (char *p = spec; *p;) {
        char what[8];
        unsigned long long f;
        int slot, used = 0;
        if (sscanf(p, "%7[a-z]:%llu:%d%n", what, &f, &slot, &used) == 3 && f == g_frame) {
            if (!strcmp(what, "save")) savestates_save(slot - 1);
            else if (!strcmp(what, "load")) savestates_load(slot - 1);
            else if (!strcmp(what, "undo")) savestates_undo();
            memset(p, ' ', (size_t)used);
            return;
        }
        char *semi = strchr(p, ';');
        if (!semi) break;
        p = semi + 1;
    }
}

void savestates_point(void) {
    test_hook();
    if (g_req == REQ_NONE) return;
    const char *why;
    if (!savestates_allowed(&why)) { g_req = REQ_NONE; ui_toast(why); return; }
    if (!bios_can_save()) return;              /* inside an interrupt handler: at the next frame */
    int req = g_req, slot = g_req_slot;
    if (req == REQ_LOAD && !savestates_slot(slot)->usable) {
        rt_log("savestates: slot %d %s", slot + 1, savestates_slot(slot)->exists ? "is from another build: not loaded" : "is empty");
        g_req = REQ_NONE;
        ui_toast(savestates_slot(slot)->exists ? "That save is from another version of ReLayer" : "That slot is empty");
        return;
    }
    if (req == REQ_UNDO && !g_have_undo) { g_req = REQ_NONE; ui_toast("Nothing to undo"); return; }
    coro_host_call(run_request);
    /* After a load or undo this goes on from where that save was made: only globals from here. */
    static char msg[96], title[32];
    snprintf(title, sizeof title, "Slot %d", g_done_slot + 1);
    if (g_loaded_now) {
        g_loaded_now = 0;
        plat_after_load();
        if (g_done_req == REQ_UNDO) { ui_toast("Load undone"); return; }
        const char *k = padmap_ss_text(pad_map(), SS_UNDO, 0), *p = padmap_ss_text(pad_map(), SS_UNDO, 1);
        if (*k && *p) snprintf(msg, sizeof msg, "Loaded   (undo: %s / %s)", k, p);
        else if (*k || *p) snprintf(msg, sizeof msg, "Loaded   (undo: %s)", *k ? k : p);
        else snprintf(msg, sizeof msg, "Loaded");
        ui_slot_popup(g_done_slot, title, msg);
    } else if (g_done_req == REQ_SAVE && g_result) ui_slot_popup(g_done_slot, title, "Saved");
    else {
        snprintf(msg, sizeof msg, g_done_req == REQ_SAVE ? "Could not save to slot %d" : "Could not load slot %d", g_done_slot + 1);
        ui_toast(msg);
    }
}
