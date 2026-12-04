/*
 * Coroutines for the game's threads (coro.h), 32-bit Windows.
 *
 * Each coroutine has a stack of its own, allocated once at a fixed address. Switching pushes the registers a
 * function must keep (ebx, esi, edi, ebp), the thread block's exception chain and stack bounds (fs:0, fs:4,
 * fs:8, fs:0xE0C: Windows checks them when it unwinds or handles an exception) and the FPU / SSE control
 * words onto the running stack, stores the stack pointer, and pops the same from the other stack. So a parked
 * coroutine is entirely its stack pointer plus the stack above it, and saving that (coro_snapshot) next to
 * the machine's state makes the state restorable from anywhere: the game's threads come back parked where
 * they were. (Windows fibers, used before, keep their registers where a program cannot save them.)
 *
 * Coroutine 0 is the game's main thread; the program's own stack (the host) runs coro_run_main's loop, which
 * is where coro_host_call's functions run.
 */
#include "../core/coro.h"
#include "../core/log.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>

void coro_jump(uint32_t *save_sp, uint32_t to_sp);
__asm__(
    ".text\n"
    ".globl _coro_jump\n"
    "_coro_jump:\n"
    "  movl 4(%esp), %eax\n"            /* where to store this stack's pointer */
    "  movl 8(%esp), %edx\n"            /* the stack to go on with */
    "  pushl %ebp\n"
    "  pushl %ebx\n"
    "  pushl %esi\n"
    "  pushl %edi\n"
    "  pushl %fs:0\n"                   /* exception chain */
    "  pushl %fs:4\n"                   /* stack base */
    "  pushl %fs:8\n"                   /* stack limit */
    "  pushl %fs:0xE0C\n"               /* deallocation stack */
    "  subl $8, %esp\n"
    "  fnstcw (%esp)\n"
    "  stmxcsr 4(%esp)\n"
    "  movl %esp, (%eax)\n"
    "  movl %edx, %esp\n"
    "  fldcw (%esp)\n"
    "  ldmxcsr 4(%esp)\n"
    "  addl $8, %esp\n"
    "  popl %fs:0xE0C\n"
    "  popl %fs:8\n"
    "  popl %fs:4\n"
    "  popl %fs:0\n"
    "  popl %edi\n"
    "  popl %esi\n"
    "  popl %ebx\n"
    "  popl %ebp\n"
    "  ret\n");

/* host side: not part of the saved machine */
static uint8_t *g_lo[CORO_MAX], *g_hi[CORO_MAX];
static uint32_t g_host_sp, g_final_handler;
static void (*g_host_fn)(void);
static void (*g_main_fn)(void);
static int g_running, g_main_done;

#include "../core/gamestate.h"   /* what follows is part of the saved machine */
static uint32_t g_sp[CORO_MAX];  /* parked stack pointers (0: never started) */
static int g_cur;                /* the coroutine running (or that runs next) */
static void (*g_fn[CORO_MAX])(void *);
static void *g_arg[CORO_MAX];
#pragma clang section bss="" data=""

static void boot(void) {
    int i = g_cur;
    if (i == 0) {
        g_main_fn();
        g_main_done = 1;
        coro_jump(&g_sp[0], g_host_sp);
    } else g_fn[i](g_arg[i]);
    rt_fatal("coroutine %d returned", i);
}

static void make_stacks(void) {
    if (g_lo[0]) return;
    /* the end of this thread's exception chain (on Windows with SEHOP the chain must end there for exceptions
     * to be handled at all), copied to the top of every coroutine's stack */
    uint32_t *r;
    __asm__ volatile("movl %%fs:0, %0" : "=r"(r));
    while (r && (uint32_t)r != 0xFFFFFFFFu && r[0] != 0xFFFFFFFFu) r = (uint32_t *)r[0];
    g_final_handler = r && (uint32_t)r != 0xFFFFFFFFu ? r[1] : 0;
    /* At the same address in every run if Windows allows (a save state file holds addresses on these stacks;
     * coro_relocate fixes them up if not). FGT_STACK_SHIFT=<KB> (tests) puts them elsewhere. */
    uintptr_t at = 0x38000000u;
    const char *e = getenv("FGT_STACK_SHIFT");
    if (e) at += (uintptr_t)atoi(e) * 1024u;
    for (int i = 0; i < CORO_MAX; i++) {
        size_t size = i == 0 ? (8u << 20) : (2u << 20);   /* the main thread also draws and runs the menus */
        g_lo[i] = VirtualAlloc((void *)at, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!g_lo[i]) {
            g_lo[i] = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            if (g_lo[i]) rt_log("coro: thread %d's stack is not at its usual address", i);
        }
        if (!g_lo[i]) rt_fatal("could not allocate the stack for game thread %d", i);
        g_hi[i] = g_lo[i] + size;
        at += size;
    }
}

void coro_prepare(int i, void (*fn)(void *), void *arg) {
    make_stacks();
    g_fn[i] = fn;
    g_arg[i] = arg;
    uint32_t *seh = (uint32_t *)(g_hi[i] - 16);
    seh[0] = 0xFFFFFFFFu;
    seh[1] = g_final_handler;
    uint32_t *p = (uint32_t *)(((uintptr_t)g_hi[i] - 96) & ~(uintptr_t)15);   /* boot finds p + 12 16-aligned */
    uint16_t cw; uint32_t mx;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    __asm__ volatile("stmxcsr %0" : "=m"(mx));
    memset(p, 0, 12 * sizeof *p);
    p[0] = cw;
    p[1] = mx;
    p[2] = (uint32_t)g_lo[i];                              /* deallocation stack */
    p[3] = (uint32_t)g_lo[i];                              /* stack limit (all of it is committed) */
    p[4] = (uint32_t)g_hi[i];                              /* stack base */
    p[5] = g_final_handler ? (uint32_t)seh : 0xFFFFFFFFu;  /* exception chain */
    /* p[6..9]: edi esi ebx ebp */
    p[10] = (uint32_t)boot;                                /* where the first switch returns to */
    p[11] = 0;                                             /* boot's own return address: none */
    g_sp[i] = (uint32_t)p;
}

void coro_switch(int i) {
    if (i == g_cur) return;
    if (!g_sp[i]) rt_fatal("coroutine %d was never prepared", i);
    int from = g_cur;
    g_cur = i;
    coro_jump(&g_sp[from], g_sp[i]);
}

void coro_run_main(void (*fn)(void)) {
    g_main_fn = fn;
    coro_prepare(0, NULL, NULL);
    g_cur = 0;
    g_running = 1;
    for (;;) {
        coro_jump(&g_host_sp, g_sp[g_cur]);
        if (g_main_done) break;
        void (*f)(void) = g_host_fn;
        g_host_fn = NULL;
        if (f) f();
    }
    g_running = 0;
}

void coro_host_call(void (*fn)(void)) {
    if (!g_running) { fn(); return; }
    g_host_fn = fn;
    coro_jump(&g_sp[g_cur], g_host_sp);
}

/* snapshot: for each started coroutine, the bytes from its parked stack pointer to the top of its stack */
size_t coro_snapshot_size(void) {
    size_t n = 0;
    for (int i = 0; i < CORO_MAX; i++)
        if (g_sp[i]) n += (size_t)(g_hi[i] - (uint8_t *)g_sp[i]);
    return n;
}

void coro_snapshot(uint8_t *out) {
    for (int i = 0; i < CORO_MAX; i++)
        if (g_sp[i]) {
            size_t k = (size_t)(g_hi[i] - (uint8_t *)g_sp[i]);
            memcpy(out, (uint8_t *)g_sp[i], k);
            out += k;
        }
}

uint32_t coro_stack_base(int i) { make_stacks(); return (uint32_t)g_lo[i]; }

void coro_relocate(uint8_t *snap, const uint32_t old_lo[CORO_MAX]) {
    make_stacks();
    int32_t delta[CORO_MAX];
    uint32_t size[CORO_MAX];
    int moved = 0;
    for (int i = 0; i < CORO_MAX; i++) {
        delta[i] = (int32_t)((uint32_t)g_lo[i] - old_lo[i]);
        size[i] = (uint32_t)(g_hi[i] - g_lo[i]);
        moved |= delta[i] != 0;
    }
    if (!moved) return;
    for (int i = 0; i < CORO_MAX; i++) if (g_sp[i]) g_sp[i] += (uint32_t)delta[i];
    size_t n = coro_snapshot_size();          /* (the same layout as when it was saved, now the pointers moved) */
    for (size_t k = 0; k + 4 <= n; k += 4) {  /* every word that points into an old stack moves with it */
        uint32_t w;
        memcpy(&w, snap + k, 4);
        for (int i = 0; i < CORO_MAX; i++)
            if (w - old_lo[i] < size[i]) { w += (uint32_t)delta[i]; memcpy(snap + k, &w, 4); break; }
    }
}

void coro_restore(const uint8_t *in) {      /* g_sp[] are the restored state's */
    for (int i = 0; i < CORO_MAX; i++)
        if (g_sp[i]) {
            size_t k = (size_t)(g_hi[i] - (uint8_t *)g_sp[i]);
            memcpy((uint8_t *)g_sp[i], in, k);
            in += k;
        }
}
