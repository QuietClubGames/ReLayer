/* Tests for the controller -> cabinet mapping (port/pc/pad_map.c). Run: ctest --test-dir build/pc */
#include "../port/pc/pad.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static PadRaw pad(uint16_t buttons, int lx, int ly, int lt, int rt) {
    PadRaw p = {1, buttons, (uint8_t)lt, (uint8_t)rt, (int16_t)lx, (int16_t)ly};
    return p;
}

/* a pretend AZERTY layout for the keyboard defaults: the key at each place (scan code) */
static int azerty(int sc) {
    switch (sc) {
    case 0x10: return 'A'; case 0x1E: return 'Q'; case 0x11: return 'Z'; case 0x2C: return 'W';
    case 0x2D: return 'X'; case 0x2E: return 'C'; case 0x1F: return 'S'; case 0x20: return 'D';
    case 0x02: return '1'; case 0x03: return '2'; case 0x06: return '5'; case 0x07: return '6';
    case 0x17: return 'I'; case 0x24: return 'J'; case 0x25: return 'K'; case 0x26: return 'L';
    case 0x12: return 'E'; case 0x13: return 'R'; case 0x14: return 'T'; case 0x15: return 'Y';
    }
    return 0;
}

int main(void) {
    PadMap m;
    padmap_defaults(&m);
    int coin;

    /* default face buttons: X Y RB = 1 2 3, A B RT = 4 5 6 */
    CHECK(padmap_player_bits(&m, &(PadRaw){1, 0x4000}, NULL) == 0x02, "X -> b1");
    CHECK(padmap_player_bits(&m, &(PadRaw){1, 0x8000}, NULL) == 0x01, "Y -> b2");
    CHECK(padmap_player_bits(&m, &(PadRaw){1, 0x0200}, NULL) == 0x8000, "RB -> b3");
    CHECK(padmap_player_bits(&m, &(PadRaw){1, 0x1000}, NULL) == 0x4000, "A -> b4");
    CHECK(padmap_player_bits(&m, &(PadRaw){1, 0x2000}, NULL) == 0x2000, "B -> b5");
    PadRaw rt = pad(0, 0, 0, 0, 255);
    CHECK(padmap_player_bits(&m, &rt, NULL) == 0x1000, "RT -> b6");
    PadRaw rt_light = pad(0, 0, 0, 0, 20);
    CHECK(padmap_player_bits(&m, &rt_light, NULL) == 0, "RT barely touched does nothing");
    CHECK(padmap_player_bits(&m, &(PadRaw){1, 0x0010}, NULL) == 0x80, "START -> start");
    CHECK(padmap_player_bits(&m, &(PadRaw){1, 0x0020}, &coin) == 0 && coin == 1, "BACK -> coin");

    /* D-pad */
    CHECK(padmap_player_bits(&m, &(PadRaw){1, 0x0001}, NULL) == 0x20, "dpad up");
    CHECK(padmap_player_bits(&m, &(PadRaw){1, 0x0009}, NULL) == 0x24, "dpad up-right");
    CHECK(padmap_player_bits(&m, &(PadRaw){1, 0x000C}, NULL) == 0, "dpad left+right cancel");

    /* left stick, 8 sectors */
    struct { int x, y; uint16_t want; const char *name; } st[] = {
        {30000, 0, 0x04, "right"}, {21000, 21000, 0x24, "up-right"}, {0, 30000, 0x20, "up"},
        {-21000, 21000, 0x28, "up-left"}, {-30000, 0, 0x08, "left"}, {-21000, -21000, 0x18, "down-left"},
        {0, -30000, 0x10, "down"}, {21000, -21000, 0x14, "down-right"},
        {30000, 9000, 0x04, "mostly right stays right"}, {5000, 5000, 0, "inside deadzone"},
    };
    for (unsigned i = 0; i < sizeof st / sizeof st[0]; i++) {
        PadRaw p = pad(0, st[i].x, st[i].y, 0, 0);
        uint16_t got = padmap_player_bits(&m, &p, NULL);
        CHECK(got == st[i].want, "stick %s: got %04X want %04X", st[i].name, got, st[i].want);
    }

    /* disconnected pad gives nothing */
    PadRaw off = {0, 0xFFFF, 255, 255, 30000, 30000};
    CHECK(padmap_player_bits(&m, &off, &coin) == 0 && coin == 0, "disconnected pad is ignored");

    /* config file remapping */
    FILE *f = fopen("pad_map_test.ini", "w");
    fprintf(f, "# test\nb1 = A\nb4 = x\ncoin = BACK LB\nb6 = none\nstick_deadzone = 0.8\nbogus = A\n");
    fclose(f);
    PadMap c;
    padmap_defaults(&c);
    CHECK(padmap_load(&c, "pad_map_test.ini") == 1, "config loads");
    CHECK(padmap_player_bits(&c, &(PadRaw){1, 0x1000}, NULL) == 0x02, "remapped A -> b1");
    CHECK(padmap_player_bits(&c, &(PadRaw){1, 0x4000}, NULL) == 0x4000, "remapped X -> b4 (lower case name)");
    CHECK(padmap_player_bits(&c, &(PadRaw){1, 0x0100}, &coin) == 0 && coin == 1, "second coin button LB");
    CHECK(padmap_player_bits(&c, &rt, NULL) == 0, "b6 unmapped");
    PadRaw half = pad(0, 20000, 0, 0, 0);
    CHECK(padmap_player_bits(&c, &half, NULL) == 0, "larger deadzone from config");
    remove("pad_map_test.ini");
    CHECK(padmap_load(&c, "does_not_exist.ini") == 0, "missing file reported");

    /* save state buttons: Back held hides Back and its partners (RB, LB, D-pad left/right, LT, Y) and Start from
     * the game; Back pressed and let go on its own still reaches the game (a coin) for a few frames */
    PadMap s;
    padmap_defaults(&s);
    const uint32_t BACK = 1u << SRC_BACK, RB = 1u << SRC_RB, A = 1u << SRC_A, DL = 1u << SRC_DLEFT, ST = 1u << SRC_START;
    CHECK(padmap_ss_filter(&s, 0, RB) == RB, "RB alone is a game button: gets through");
    CHECK(padmap_ss_filter(&s, 0, 0) == 0, "nothing");
    CHECK(padmap_ss_filter(&s, 0, BACK) == 0, "Back held: hidden");
    CHECK(padmap_ss_filter(&s, 0, BACK | RB | A) == A, "Back + RB: only A gets through");
    CHECK(padmap_ss_filter(&s, 0, BACK | A) == A, "still held");
    CHECK(padmap_ss_filter(&s, 0, 0) == 0, "Back let go after a pair: no coin");
    CHECK(padmap_ss_filter(&s, 0, BACK | ST) == 0, "Back + Start: both hidden");
    CHECK(padmap_ss_filter(&s, 0, DL) == DL, "D-pad left on its own reaches the game");
    CHECK(padmap_ss_filter(&s, 0, BACK) == 0, "Back held again");
    int pulses = 0;
    for (int i = 0; i < 6; i++) pulses += (padmap_ss_filter(&s, 0, 0) & BACK) != 0;
    CHECK(pulses == 3, "Back let go on its own: 3 frames of Back for the game (got %d)", pulses);
    CHECK(padmap_ss_filter(&s, 1, 0) == 0, "player 2 untouched by player 1");

    /* save state buttons survive a save and load of the file */
    padmap_set_ss_key(&s, SS_UNDO, 0x41);          /* the A key */
    padmap_set_ss_pad(&s, SS_SAVE, SRC_BACK, SRC_X);
    padmap_set_ss_hold(&s, SRC_LS);
    CHECK(padmap_save(&s, "pad_map_test2.ini") == 1, "saves");
    PadMap t;
    padmap_defaults(&t);
    CHECK(padmap_load(&t, "pad_map_test2.ini") == 1, "loads back");
    remove("pad_map_test2.ini");
    CHECK(t.ss_key[SS_UNDO] == 0x41 && t.ss_btn[SS_SAVE] == SRC_X && t.ss_hold[SS_SAVE] == SRC_LS &&
          t.ss_hold[SS_LOAD] == SRC_LS && t.ss_btn[SS_LOAD] == SRC_LB, "save state buttons round trip");
    CHECK(padmap_ss_hold(&t) == SRC_LS, "hold button round trip");

    /* keyboard controls: the QWERTY defaults, changing one (a key already used swaps), keys kept for the PC and
     * the save states refused, and a round trip through the file */
    PadMap k;
    padmap_defaults(&k);
    CHECK(k.key[0][KB_UP] == 0x26 && k.key[0][KB_B1] == 'Z' && k.key[0][KB_B4] == 'A' && k.key[0][KB_START] == '1' &&
          k.key[0][KB_COIN] == '5', "player 1's default keys");
    CHECK(k.key[1][KB_UP] == 'I' && k.key[1][KB_B1] == 'Q' && k.key[1][KB_B6] == 'Y' && k.key[1][KB_COIN] == '6',
          "player 2's default keys");
    CHECK(padmap_set_key(&k, 0, KB_B1, 0xA2) == 1 && k.key[0][KB_B1] == 0xA2, "Button 1 on L Ctrl");
    CHECK(padmap_set_key(&k, 0, KB_B2, 0xA2) == 1 && k.key[0][KB_B2] == 0xA2 && k.key[0][KB_B1] == 'X',
          "L Ctrl moved to Button 2: Button 1 gets Button 2's X");
    CHECK(padmap_set_key(&k, 1, KB_START, '1') == 1 && k.key[1][KB_START] == '1' && k.key[0][KB_START] == '2',
          "a key of the other player's swaps too");
    CHECK(padmap_set_key(&k, 0, KB_B3, 0x1B) == 0 && padmap_set_key(&k, 0, KB_B3, 0x09) == 0 &&
          padmap_set_key(&k, 0, KB_B3, 0x74) == 0 && padmap_set_key(&k, 0, KB_B3, '9') == 0 && k.key[0][KB_B3] == 'C',
          "Esc, Tab, F5 and 9 refused");
    k.ss_key[SS_UNDO] = 'M';
    CHECK(padmap_set_key(&k, 0, KB_B3, 'M') == 0, "a save state key refused");
    CHECK(padmap_is_game_key(&k, 'Y') == 1 + KB_COUNT + KB_B6 && padmap_is_game_key(&k, 'M') == 0, "game key lookup");
    k.key[1][KB_B5] = 0xBA;                        /* ; */
    k.key[1][KB_B6] = 0;
    CHECK(padmap_save(&k, "pad_map_test3.ini") == 1, "saves keys");
    PadMap k2;
    padmap_defaults(&k2);
    CHECK(padmap_load(&k2, "pad_map_test3.ini") == 1, "loads keys");
    remove("pad_map_test3.ini");
    CHECK(!memcmp(k.key, k2.key, sizeof k.key), "keys round trip (L Ctrl, ;, none)");

    /* the defaults go by position: a pretend AZERTY layout (Q and A, Z and W swapped) */
    padmap_sc_to_vk = azerty;
    padmap_defaults(&k);
    padmap_sc_to_vk = NULL;
    CHECK(k.key[0][KB_B1] == 'W' && k.key[0][KB_B4] == 'Q' && k.key[1][KB_B1] == 'A' && k.key[1][KB_B2] == 'Z' &&
          k.key[0][KB_B2] == 'X' && k.key[0][KB_UP] == 0x26, "AZERTY: the keys in the QWERTY places");

    /* LB, the coin's extra button, gives way to a game button put on it */
    PadMap g;
    padmap_defaults(&g);
    PadRaw lb = {1, 0x0100, 0, 0, 0, 0};
    coin = 0;
    CHECK(padmap_player_bits(&g, &lb, &coin) == 0 && coin, "LB inserts a coin by default");
    g.src[MAP_B3][0] = SRC_LB;
    CHECK(padmap_player_bits(&g, &lb, &coin) == 0x8000 && !coin, "LB on Button 3: Button 3 only, no coin");
    PadRaw back = {1, 0x0020, 0, 0, 0, 0};
    CHECK(padmap_player_bits(&g, &back, &coin) == 0 && coin, "Back still inserts a coin");

    if (fails) { printf("%d check(s) failed\n", fails); return 1; }
    printf("all controller mapping checks passed\n");
    return 0;
}
