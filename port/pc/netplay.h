/*
 * Online play for two players: rollback netcode over a direct UDP link (netplay.c).
 *
 * Both copies run the whole arcade board from power on with the same settings memory, options and clock, and
 * feed it the same controls for every frame: each player's own, sent to the other and applied a few frames
 * later (the input delay). While the other player's controls for a frame have not arrived yet the game carries
 * on with a guess (the last ones seen); when the real ones turn out different, the machine is put back to its
 * saved state from that frame and the frames since are played again without being shown (a rollback).
 * See docs/DEVELOPING.md, "Online play".
 */
#pragma once
#include <stdint.h>

typedef struct {
    int host;              /* --netplay-host PORT */
    const char *join;      /* --netplay-join ADDRESS[:PORT] */
    int port;
    int delay;             /* --netplay-delay N: frames between pressing and the game seeing it (the host decides) */
    long max_frames;       /* --frames (tests): stop there, once every frame before it is settled */
    int headless;          /* no window: keep to 60 frames a second by the clock */
} NetplayOptions;

/* After hw_init (the ROMs are loaded), before the game starts. Waits for the other player, checks both have
 * the same game and build, and gives the joiner the host's settings memory, options and clock. Returns 0 (with
 * a message in *error, "" when the player cancelled) if that fails. */
int netplay_start(const NetplayOptions *opt, const char **error);

int netplay_active(void);
int netplay_replaying(void);      /* inside a rollback: nothing is shown or heard */
int netplay_is_host(void);

/* plat_vblank, first thing, once per frame. May put the machine back to an earlier frame: then it returns
 * at the boundary of that frame, with netplay_replaying() true. */
void netplay_vblank(void);
/* plat_read_inputs: the two players' controls for the frame being played (cabinet bits, 0x0100 = coin). */
void netplay_inputs(uint16_t bits[2]);
/* The agreed clock: seconds (the host's local time at the start, as if UTC), advancing with the frames. */
int64_t netplay_clock(uint64_t frame);
/* While this copy stands still on purpose (its menu is open): keeps telling the other copy it is there. */
void netplay_idle(void);
/* For the Online page: who this player is, the ping, the rollbacks; the ping in ms (-1 unknown); and this PC's
 * address on its own network. */
const char *netplay_status(void);
int netplay_ping(void);
const char *netplay_local_address(void);

/* Provided by main.c */
uint16_t plat_netplay_local_input(void);                 /* this player's controls now, as bits (coin = 0x0100) */
int  plat_netplay_lobby(const char *title, const char *body);   /* one waiting-screen frame; 1 = cancelled */
void plat_netplay_stall(const char *notice);             /* a frame while waiting for the other player (NULL: done) */
void plat_netplay_ended(const char *why);                /* the session is over: say so and restart (no return) */
uint64_t plat_rom_hash(void);                            /* the game files that were loaded */
