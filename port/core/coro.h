#pragma once
#include <stddef.h>
#include <stdint.h>

/* Coroutines for the game's kernel threads (OpenTh/ChangeTh). Implemented per platform: port/pc/coro_win32.c
 * (its own stacks and a few instructions to switch between them); a KallistiOS version later.
 *
 * Thread i of the game always runs on coroutine i; coroutine 0 is the game's main thread. Each has a stack of
 * its own at a fixed address, and where every coroutine is parked is part of the saved machine: with
 * coro_snapshot / coro_restore beside gamestate_save / gamestate_load, a state can be put back from any frame
 * boundary, wherever the game's threads happen to be. */
#define CORO_MAX 8

void coro_run_main(void (*fn)(void));                      /* fn as coroutine 0; returns when fn does */
void coro_prepare(int i, void (*fn)(void *), void *arg);   /* coroutine i starts at fn(arg) when next switched to */
void coro_switch(int i);                                   /* park the running coroutine, go on with coroutine i */

/* From a coroutine: run fn on the host's own stack with every coroutine parked (so the whole machine can be
 * saved, or put back), then go on with whichever coroutine is current by then. */
void coro_host_call(void (*fn)(void));

/* The parked coroutines' stacks (only the part in use). Call from coro_host_call's fn; coro_restore after
 * gamestate_load, with the snapshot taken together with that state. */
size_t coro_snapshot_size(void);
void   coro_snapshot(uint8_t *out);
void   coro_restore(const uint8_t *in);
/* Save files (a later run): where coroutine i's stack is in this run; and, after gamestate_load, before
 * coro_restore, make a snapshot taken with the stacks at old_lo[] fit where they are now. */
uint32_t coro_stack_base(int i);
void   coro_relocate(uint8_t *snap, const uint32_t old_lo[CORO_MAX]);
