/* The markers around the game machine's sections (see gamestate.h). The linker sorts ".gsd$a", ".gsd$m",
 * ".gsd$z" by the part after '$', so these land first and last. */
#include "gamestate.h"
#include <string.h>

#if defined(__clang__)
#pragma clang section bss=".gsb$a" data=".gsd$a"
static char gs_bss_begin;
static char gs_data_begin = 1;
#pragma clang section bss=".gsb$z" data=".gsd$z"
static char gs_bss_end;
static char gs_data_end = 1;
#pragma clang section bss="" data=""
#endif

void gamestate_blocks(uint8_t **data, size_t *data_n, uint8_t **bss, size_t *bss_n) {
    uint8_t *d0 = (uint8_t *)&gs_data_begin, *d1 = (uint8_t *)&gs_data_end;
    uint8_t *b0 = (uint8_t *)&gs_bss_begin, *b1 = (uint8_t *)&gs_bss_end;
    *data = d0; *data_n = (size_t)(d1 - d0);
    *bss = b0;  *bss_n = (size_t)(b1 - b0);
}

size_t gamestate_size(void) {
    uint8_t *d, *b; size_t dn, bn;
    gamestate_blocks(&d, &dn, &b, &bn);
    return dn + bn;
}

void gamestate_save(uint8_t *out) {
    uint8_t *d, *b; size_t dn, bn;
    gamestate_blocks(&d, &dn, &b, &bn);
    memcpy(out, d, dn);
    memcpy(out + dn, b, bn);
}

void gamestate_load(const uint8_t *in) {
    uint8_t *d, *b; size_t dn, bn;
    gamestate_blocks(&d, &dn, &b, &bn);
    memcpy(d, in, dn);
    memcpy(b, in + dn, bn);
}

static uint64_t fnv(const uint8_t *p, size_t n, uint64_t h) {
    size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, p + i, 8); h ^= w; h *= 1099511628211ull; }
    for (; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

uint64_t gamestate_hash(void) {
    uint8_t *d, *b; size_t dn, bn;
    gamestate_blocks(&d, &dn, &b, &bn);
    return fnv(b, bn, fnv(d, dn, 1469598103934665603ull));
}
