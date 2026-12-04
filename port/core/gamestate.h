/*
 * The game machine's state, for save states and rollback.
 *
 * Every variable defined after this header is included lands in two sections of its own (.gsd for
 * initialised data, .gsb for zero-initialised), so the whole emulated machine (RAM, VRAM, CPU and GTE
 * registers, kernel threads and events, timers, DMA, the sound board) is two contiguous blocks of memory
 * that can be copied in one go. Include it LAST in a file, after the other headers. Host-only state (the
 * window, the log, the high-resolution renderer's caches) stays in the ordinary sections: switch back
 * with GAMESTATE_END before such definitions if a file has both, and back with GAMESTATE_BEGIN.
 *
 * port/core/gamestate.c holds the markers at both ends and the save / load functions.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#if defined(__clang__)
#pragma clang section bss=".gsb$m" data=".gsd$m"
#define GAMESTATE_END _Pragma("clang section bss=\"\" data=\"\"")
#define GAMESTATE_BEGIN _Pragma("clang section bss=\".gsb$m\" data=\".gsd$m\"")
#else
#define GAMESTATE_END
#define GAMESTATE_BEGIN
#endif

size_t gamestate_size(void);
void   gamestate_save(uint8_t *out);          /* gamestate_size() bytes */
void   gamestate_load(const uint8_t *in);
uint64_t gamestate_hash(void);
/* Where the machine's blocks are, for tools that look for what differs */
void   gamestate_blocks(uint8_t **data, size_t *data_n, uint8_t **bss, size_t *bss_n);
