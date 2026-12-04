/*
 * Save-state feasibility test, the first step towards rollback netplay.
 *
 *   FGT_SAVETEST=N,K[,R][,loop]      (with --headless and a script that reaches a fight, e.g. tests/moves.txt)
 *
 * From frame N both players' controls are random (a function of the frame number, so a replay gets the same
 * presses). At the first frame from N where the game can be saved, the whole machine (gamestate.h) is
 * copied. The game plays on K frames, noting a fingerprint of main RAM after each; then the copy is put back
 * and the same K frames are played again, comparing the fingerprints frame by frame and the whole machine
 * at the end.
 *   R     how many save / replay cycles (default 1)
 *   nohash no per-frame fingerprints, only the whole machine at the end of each replay (clean timings)
 *   nodraw the replays draw nothing (as a rollback will): then only main RAM must match, not VRAM
 *   plain  only the random controls, no saving: with FGT_HASH_AT=<frame> it prints RAM and VRAM
 *          fingerprints at that frame, to compare with a run that did rewind (which prints the frame to use)
 *   loop  each cycle saves again where the last replay ended, so the cycles walk through the fight the way a
 *         rollback would; without it the same K frames are replayed R times
 *
 * The machine's memory and its threads' stacks (coro.h) are saved together, so the state is put back from
 * whatever frame the pass ends on. Results go to the log and stdout, then the program stops.
 */
#include "savetest.h"
#include "../core/gamestate.h"
#pragma clang section bss="" data=""
#include "../core/bios.h"
#include "../core/coro.h"
#include "../core/log.h"
#include "../core/recomp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

extern uint64_t g_frame;
#include "../core/gpu.h"

static struct {
    int on, parsed, loop, nohash, nodraw, plain;
    long hash_at;
    uint64_t end_ram;
    long n, k, repeats;
    long span;                  /* frames per pass: the K replayed, then (nodraw) 2 normal ones that finish the drawing */
    int phase;                  /* 0 waiting for a frame to save at, 1 first pass, 2 replaying */
    uint8_t *state, *end_state; /* the saved machine; the machine at the end of the first pass */
    size_t size;
    uint8_t *stk; size_t stk_n; /* the game threads' stacks with it */
    uint64_t f0;                /* frame it was saved at */
    uint64_t *ram;              /* first pass: main RAM fingerprint after each frame */
    uint64_t full;
    long cycles, good, ram_bad, full_bad, no_restore, waits;
    long first_bad_frame, bad_at;
    double replay_ms, save_ms, load_ms, finish_ms, pass_tail_ms; long replay_frames, saves, loads;
    LARGE_INTEGER t_tail;
    LARGE_INTEGER t_replay;
} T;

static uint64_t fnv(const uint8_t *p, size_t n) {
    uint64_t h = 1469598103934665603ull;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, p + i, 8); h ^= w; h *= 1099511628211ull; }
    for (; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}
static uint64_t ram_hash(void) { return fnv(g_ram, RAM_SIZE) ^ fnv(g_scratch, SCRATCH_SIZE) * 3; }

static void parse(void) {
    T.parsed = 1;
    const char *e = getenv("FGT_SAVETEST");
    if (!e || !*e) return;
    T.repeats = 1;
    if (sscanf(e, "%ld,%ld,%ld", &T.n, &T.k, &T.repeats) < 2 || T.k < 1) { rt_log("savetest: bad FGT_SAVETEST"); return; }
    T.loop = strstr(e, "loop") != NULL;
    T.nodraw = strstr(e, "nodraw") != NULL;   /* replays skip drawing, as a rollback would */
    T.nohash = strstr(e, "nohash") != NULL;
    T.plain = strstr(e, "plain") != NULL;     /* random controls only: no saving (to compare with) */
    { const char *h = getenv("FGT_HASH_AT"); T.hash_at = h ? atol(h) : 0; }
    T.span = T.k + (T.nodraw ? 2 : 0);
    T.on = 1;
    T.size = gamestate_size();
    T.state = malloc(T.size);
    T.end_state = malloc(T.size);
    T.ram = calloc((size_t)T.k + 3, sizeof *T.ram);
    rt_log("savetest: save at frame %ld, %ld frames, %ld cycles%s; state %zu bytes", T.n, T.k, T.repeats,
           T.loop ? ", loop" : "", T.size);
}

int savetest_active(void) {
    if (!T.parsed) parse();
    return T.on && (long)g_frame >= T.n;
}

/* Random but repeatable presses: directions held a few frames, buttons tapped; never Start. */
uint16_t savetest_input(int player) {
    uint32_t x = (uint32_t)(g_frame / 4) * 2654435761u ^ (uint32_t)(player + 1) * 0x9E3779B9u;
    x ^= x >> 15; x *= 0x2C1B3C6Du; x ^= x >> 12; x *= 0x297A2D39u; x ^= x >> 15;
    static const uint16_t dirs[] = {0, 0, 0x04, 0x08, 0x10, 0x20, 0x24, 0x28, 0x14, 0x18};
    uint16_t v = dirs[x % 10];
    static const uint16_t btn[] = {0x02, 0x01, 0x8000, 0x4000, 0x2000, 0x1000};
    if ((x >> 8) % 3 == 0) v |= btn[(x >> 12) % 6];
    return v;
}

static void finish(void) {
    char msg[400];
    snprintf(msg, sizeof msg,
             "savetest: %ld cycles of %ld frames: %ld identical, %ld RAM differed (first at frame %ld), %ld whole "
             "machine differed; %ld times the threads were parked differently at restore time; %ld frames "
             "waited for a place to save; state %zu bytes",
             T.cycles, T.k, T.good, T.ram_bad, T.first_bad_frame, T.full_bad, T.no_restore, T.waits, T.size);
    rt_log("%s", msg);
    printf("%s\n", msg);
    snprintf(msg, sizeof msg, "savetest: timing: replayed frame %.2f ms (%s), save %.2f ms, load %.2f ms, "
             "the 2 frames after a replay %.2f ms (the same 2 frames without a replay before them %.2f ms)",
             T.replay_frames ? T.replay_ms / T.replay_frames : 0, T.nohash ? "no fingerprints" : "fingerprints included",
             T.saves ? T.save_ms / T.saves : 0, T.loads ? T.load_ms / T.loads : 0, T.cycles ? T.finish_ms / T.cycles : 0,
             T.cycles ? T.pass_tail_ms / T.cycles : 0);
    rt_log("%s", msg);
    printf("%s\n", msg);
    printf("savetest: %s\n", T.good == T.cycles && T.cycles > 0 ? "PASS" : "FAIL");
    fflush(stdout);
    T.phase = 3;     /* play on without rewinding: FGT_HASH_AT=<this frame + 300> in a plain run must match */
    printf("savetest: compare with a plain run at frame %llu\n", (unsigned long long)(g_frame + 300));
    if (!T.hash_at) T.hash_at = (long)g_frame + 300;
}

/* Log which variables differ between the machine now and the end of the first pass (offsets into the
 * blocks; tools: llvm-nm on the exe gives the names). */
static void report_diff(void) {
    uint8_t *d, *b; size_t dn, bn;
    gamestate_blocks(&d, &dn, &b, &bn);
    uint8_t *now = malloc(T.size);
    gamestate_save(now);
    int shown = 0;
    size_t lo = 0, hi = T.size;
    if (T.nodraw) { lo = dn + (size_t)(g_ram - b); hi = lo + RAM_SIZE; }   /* only main RAM has to match */
    for (size_t i = lo; i < hi && shown < 24; i++) {
        if (now[i] == T.end_state[i]) continue;
        size_t j = i;
        while (j < hi && now[j] != T.end_state[j] && j - i < 4096) j++;
        if (T.nodraw) { rt_log("savetest: RAM %08X differs, %zu bytes", 0x80000000u + (unsigned)(i - lo), j - i); shown++; i = j; continue; }
        uintptr_t addr = i < dn ? (uintptr_t)(d + i) : (uintptr_t)(b + (i - dn));
        rt_log("savetest: differs at %s+%zu (address %08X), %zu bytes", i < dn ? "data" : "bss",
               i < dn ? i : i - dn, (unsigned)addr, j - i);
        shown++;
        i = j;
    }
    free(now);
}

static int can_save(void) { return bios_can_save(); }

static double ms_since(LARGE_INTEGER t0) {
    LARGE_INTEGER now, f; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&f);
    return (double)(now.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
}
static void put_back(void) {
    gamestate_load(T.state);
    coro_restore(T.stk);
}
static void save_here(void) {
    LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
    gamestate_save(T.state);
    T.stk_n = coro_snapshot_size();
    T.stk = realloc(T.stk, T.stk_n);
    coro_snapshot(T.stk);
    T.save_ms += ms_since(t0); T.saves++;
    T.f0 = g_frame;
    T.phase = 1;
}

static void step(void) {
    if (T.phase == 0) {
        if (can_save()) save_here();
        else T.waits++;
        return;
    }
    long i = (long)(g_frame - T.f0);
    if (T.phase == 1) {
        if (i >= 1 && i <= T.span && !T.nohash) T.ram[i] = ram_hash();
        if (i == T.k) QueryPerformanceCounter(&T.t_tail);
        if (i < T.span) return;
        if (T.span > T.k) T.pass_tail_ms += ms_since(T.t_tail);
        T.full = gamestate_hash();
        T.end_ram = ram_hash();
        gamestate_save(T.end_state);
        { LARGE_INTEGER t0; QueryPerformanceCounter(&t0); put_back(); T.load_ms += ms_since(t0); T.loads++; }
        T.phase = 2;
        gpu_replay_discard();
        if (T.nodraw) gpu_replay(1);
        QueryPerformanceCounter(&T.t_replay);
        return;
    }
    /* phase 2: replaying K frames (drawing deferred with nodraw), then the normal frames that finish it */
    if (i >= 1 && i <= T.span && !T.nohash && !T.bad_at && ram_hash() != T.ram[i]) {
        T.bad_at = i;
        rt_log("savetest: RAM differs %ld frames after the save (frame %llu)", i, (unsigned long long)g_frame);
        if (!T.first_bad_frame) T.first_bad_frame = (long)g_frame;
    }
    if (i == T.k) {
        T.replay_ms += ms_since(T.t_replay); T.replay_frames += T.k;
        gpu_replay(0);
        QueryPerformanceCounter(&T.t_tail);
    }
    if (i < T.span) return;
    if (T.span > T.k) T.finish_ms += ms_since(T.t_tail);
    T.cycles++;
    int full_ok = gamestate_hash() == T.full;   /* VRAM too: by now the replay's drawing is finished */
    if (T.bad_at) T.ram_bad++;
    if (!full_ok) T.full_bad++;
    if (T.bad_at || !full_ok) { rt_log("savetest: cycle %ld differs at the end", T.cycles); report_diff(); }
    else T.good++;
    T.bad_at = 0;
    if (T.cycles % 20 == 0 || T.cycles == T.repeats)
        rt_log("savetest: cycle %ld/%ld at frame %llu, %ld identical", T.cycles, T.repeats, (unsigned long long)g_frame, T.good);
    if (T.cycles >= T.repeats) { finish(); return; }
    if (T.loop) { T.phase = 0; step(); return; }
    put_back();
    gpu_replay_discard();
    if (T.nodraw) gpu_replay(1);
}

static void print_hash(void) {
    printf("savetest: frame %llu: RAM %016llX VRAM %016llX\n", (unsigned long long)g_frame,
           (unsigned long long)ram_hash(), (unsigned long long)fnv((const uint8_t *)g_vram, sizeof(uint16_t) * 1024 * 1024));
    fflush(stdout);
}

void savetest_vblank(void) {
    if (!savetest_active()) return;
    if (T.hash_at && (long)g_frame == T.hash_at) { print_hash(); exit(0); }
    if (T.plain || T.phase == 3) return;
    coro_host_call(step);   /* on the program's own stack: the game's threads parked, so they can be put back */
}
