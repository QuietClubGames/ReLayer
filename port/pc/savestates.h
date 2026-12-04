/*
 * Save states: 8 slots in files (saves\slot1.rls ... slot8.rls), each with a picture of its moment, plus an undo
 * of the last load. See savestates.c.
 */
#pragma once
#include <stdint.h>

#define SAVE_SLOTS 8

typedef struct {
    int exists;
    int usable;              /* made by this build of the program (an older one can't be loaded) */
    int64_t time;            /* when it was saved (seconds since 1970, local time as if UTC) */
    int pic_w, pic_h;
    const uint32_t *pic;     /* 0x00RRGGBB, or NULL */
    int pic_shape_x1000;     /* how wide it is shown: 1333 (4:3), or wider if it was a widescreen moment */
    uint32_t version;        /* changes whenever the slot is saved again or deleted (for picture caches) */
} SaveSlotInfo;

/* What can be asked for; it happens at the next frame boundary (or at once while the menu holds the game). */
void savestates_save(int slot);          /* 0..7 */
void savestates_load(int slot);
void savestates_undo(void);              /* undo the last load; pressed again, puts the load back */
int  savestates_can_undo(void);
void savestates_delete(int slot);
const SaveSlotInfo *savestates_slot(int slot);
int  savestates_allowed(const char **why);   /* not online, the game has started */

/* main.c: at the start of plat_vblank and in the menu's pause loop. Does what was asked for. */
void savestates_point(void);

/* provided by main.c */
const uint32_t *plat_screen(int *w, int *h);   /* the picture on screen (0x00RRGGBB) */
void plat_after_load(void);                     /* the machine was put back: refresh the picture */
