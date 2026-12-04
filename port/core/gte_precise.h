#pragma once
#include <stdint.h>

/* Look up the unrounded screen position (and depth) of a vertex the GTE projected in the last couple of
 * frames, by the packed 16:16 screen coordinate the game wrote into its drawing packet. 0 if unknown. */
int gte_precise_lookup(uint32_t packed_xy, float *x, float *y, float *z);

/* Online play (netplay.c): write down every change to the cache, so that a rollback can put it back as it
 * was when the state it returns to was saved. mark: where the record is now (keep it with a saved state). */
void gte_precise_journal(int on);
uint64_t gte_precise_mark(void);
void gte_precise_rewind(uint64_t mark);
void gte_precise_reset(void);           /* a save state was loaded: forget everything */

/* Widescreen (gte.c): g_gte_wide_want is the setting (4096 = off, else how much the projection's x is squeezed,
 * 4.12 fixed point: 3072 for 16:9); g_gte_wide_x is what the frame being made uses (4096 outside 3D scenes).
 * gte_vblank (each frame boundary) decides it for the next frame. */
#define GTE_WIDE_MIN_POINTS 300
extern int32_t g_gte_wide_x, g_gte_wide_want;
void gte_vblank(void);
void gte_wide_env(void);     /* FGT_GTE_WIDE (tests) */
