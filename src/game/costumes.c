/*
 * Costumes on the attack buttons: every outfit the game has, picked on the select screen without codes.
 *
 * func_802AA43C(work, player, side) sets the colour (player + 3) when a fighter is picked: any punch gives
 * colour 0, any kick colour 1, no button (the timer ran out) one of the two at random. The buttons pressed
 * this frame are the halfword at work + 0xC + 2 * side; D_8036B528 + 8 * side holds the input bit of each of
 * the six attack buttons (light, medium, heavy punch, then light, medium, heavy kick). Three fighters have more:
 *
 * - Exodus (05): colours 0-11, in the arcade only after a code (hold Start, Up Up Up Right Right Left Up Down
 *   Down, then a button; still holding Start gives 6-11). Here: light punch / kick 0 / 1, medium 2 / 3,
 *   heavy 4 / 5, and holding Start (bit 0x800 of the held buttons at D_80368CC0 + 2 * side) adds 6.
 * - Blair (16): files P16_0-3 (func_802B46EC loads colour + 2 when the region is World). Japanese version:
 *   0 white leotard, 1 red mesh, then after the code Up Up Down Down Up Down, 2 black and 3 teal bodysuits.
 *   Here: light and medium punch / kick 0 / 1, heavy punch / kick 2 / 3. World version (Uncensored off): only
 *   the bodysuits exist (colours 0 / 1), so it is left as the arcade has it.
 * - Joe (0C): colour 2 is a human model (P0CX), in the arcade only on the hidden PLAYER TEST screen.
 *   Here: medium punch or kick. Light and heavy give his usual two.
 * Everyone else has two colours and is unchanged. The old codes do no harm: the button decides.
 *
 * Only the buttons decide, so both sides of an online game pick the same, and nothing here is kept between
 * frames (nothing for save states).
 */
#include "recomp.h"
#include "log.h"

#define BTN_MAP     0x8036B528u   /* + 8 * side: the input bit of LP MP HP LK MK HK */
#define HELD        0x80368CC0u   /* + 2 * side: buttons held */
#define HELD_START  0x0800u
#define RAM_REGION  0x803689B8u
#define REGION_WORLD 3

#define ID_EXODUS 0x05
#define ID_JOE    0x0C
#define ID_BLAIR  0x16

void f_802AA43C_orig(void);

void f_802AA43C(void) {
    uint32_t work = R(4), player = R(5), side = R(6) & 1;
    f_802AA43C_orig();

    uint16_t pressed = MEM_R16(work + 0xCu + 2u * side);
    int b = -1;
    for (int i = 0; i < 6 && b < 0; i++)
        if (pressed & MEM_R8(BTN_MAP + 8u * side + (uint32_t)i)) b = i;
    if (b < 0) return;   /* picked by the timer: the arcade's random pick */

    static const uint8_t exodus[6] = {0, 2, 4, 1, 3, 5};
    static const uint8_t blair[6] = {0, 0, 2, 1, 1, 3};
    uint8_t id = MEM_R8(player + 2), colour = MEM_R8(player + 3);
    switch (id) {
    case ID_EXODUS:
        colour = (uint8_t)(exodus[b] + ((MEM_R16(HELD + 2u * side) & HELD_START) ? 6 : 0));
        break;
    case ID_BLAIR:
        if (MEM_R8(RAM_REGION) != REGION_WORLD) colour = blair[b];
        break;
    case ID_JOE:
        if (b == 1 || b == 4) colour = 2;
        break;
    default:
        return;
    }
    MEM_W8(player + 3, colour);
    rt_log("costumes: side %u picked %02X with button %d: colour %u", side + 1, id, b, colour);
}
