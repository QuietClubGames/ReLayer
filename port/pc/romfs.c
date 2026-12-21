/* ROM chips from the player's own zip (2026-12-21, ReSho64 #6; ported from ReSho 64 2's runtime/romfs.cpp):
 * Setup keeps fgtlayer.zip in the install's rom folder instead of the unpacked images, and writes rom/zips.txt
 * saying which zip entry each chip is ("fgtlayer/<chip>" <tab> "<zip in rom/>" <tab> "<name inside the zip>").
 * main.c builds prg.bin, banked.bin, ... from the chips in memory, the same way tools/extract_rom.py does.
 * A small zip reader (stored and Deflate entries, what MAME sets use) and a Deflate decoder (RFC 1951). */
#include "romfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- Deflate */
#define FAST 10

typedef struct {
    uint16_t fast[1 << FAST];      /* (length << 12) | symbol, 0 = longer code */
    uint16_t count[16];
    uint16_t symbol[320];
} Huff;

static void build(Huff *h, const uint8_t *len, int n) {
    uint16_t offs[16];
    memset(h->count, 0, sizeof h->count);
    memset(h->fast, 0, sizeof h->fast);
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    h->count[0] = 0;
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = (uint16_t)(offs[i] + h->count[i]);
    for (int i = 0; i < n; i++)
        if (len[i]) h->symbol[offs[len[i]]++] = (uint16_t)i;
    uint32_t code = 0;
    int k = 0;
    for (int l = 1; l <= FAST; l++) {
        for (int j = 0; j < h->count[l]; j++, k++, code++) {
            uint32_t rev = 0;
            for (int b = 0; b < l; b++) rev |= ((code >> b) & 1) << (l - 1 - b);
            for (uint32_t f = rev; f < (1u << FAST); f += 1u << l) h->fast[f] = (uint16_t)(l << 12 | h->symbol[k]);
        }
        code <<= 1;
    }
}

typedef struct {
    const uint8_t *in; size_t pos, size;
    uint8_t *out; size_t at, cap;
    uint64_t bits; int nbits;
    int bad;
} Inflater;

static void refill(Inflater *z) {
    while (z->nbits <= 56) {
        uint64_t b = 0;
        if (z->pos < z->size) b = z->in[z->pos];
        else if (z->pos > z->size + 8) { z->bad = 1; return; }
        z->pos++;
        z->bits |= b << z->nbits;
        z->nbits += 8;
    }
}

static uint32_t get(Inflater *z, int n) {
    if (z->nbits < n) refill(z);
    uint32_t v = (uint32_t)(z->bits & ((1ull << n) - 1));
    z->bits >>= n; z->nbits -= n;
    return v;
}

static int decode(Inflater *z, const Huff *h) {
    if (z->nbits < 15) refill(z);
    uint16_t e = h->fast[z->bits & ((1u << FAST) - 1)];
    if (e) { z->bits >>= e >> 12; z->nbits -= e >> 12; return e & 0xFFF; }
    int code = 0, first = 0, index = 0;
    for (int l = 1; l <= 15; l++) {
        code |= (int)((z->bits >> (l - 1)) & 1);
        int c = h->count[l];
        if (code - c < first) { z->bits >>= l; z->nbits -= l; return h->symbol[index + (code - first)]; }
        index += c; first += c; first <<= 1; code <<= 1;
    }
    z->bad = 1;
    return 0;
}

static int stored(Inflater *z) {
    int drop = z->nbits & 7;
    z->bits >>= drop; z->nbits -= drop;
    z->pos -= (size_t)(z->nbits / 8); z->bits = 0; z->nbits = 0;
    if (z->pos + 4 > z->size) return 0;
    uint32_t len = z->in[z->pos] | z->in[z->pos + 1] << 8, nlen = z->in[z->pos + 2] | z->in[z->pos + 3] << 8;
    z->pos += 4;
    if ((len ^ 0xFFFF) != nlen || z->pos + len > z->size || z->at + len > z->cap) return 0;
    memcpy(z->out + z->at, z->in + z->pos, len);
    z->pos += len; z->at += len;
    return 1;
}

static int codes(Inflater *z, const Huff *lit, const Huff *dist) {
    static const uint16_t lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59,
                                       67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513,
                                       769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const uint8_t dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10,
                                     11, 11, 12, 12, 13, 13};
    for (;;) {
        int s = decode(z, lit);
        if (z->bad) return 0;
        if (s < 256) {
            if (z->at >= z->cap) return 0;
            z->out[z->at++] = (uint8_t)s;
        } else if (s == 256) {
            return 1;
        } else {
            s -= 257;
            if (s >= 29) return 0;
            size_t len = lbase[s] + get(z, lext[s]);
            int d = decode(z, dist);
            if (z->bad || d >= 30) return 0;
            size_t back = dbase[d] + get(z, dext[d]);
            if (back > z->at || z->at + len > z->cap) return 0;
            uint8_t *o = z->out + z->at;
            const uint8_t *from = o - back;
            if (back >= len) memcpy(o, from, len);
            else for (size_t i = 0; i < len; i++) o[i] = from[i];
            z->at += len;
        }
    }
}

static int fixed_block(Inflater *z) {
    static Huff lit, dist;
    static int made;
    if (!made) {
        uint8_t l[288], d[30];
        for (int i = 0; i < 144; i++) l[i] = 8;
        for (int i = 144; i < 256; i++) l[i] = 9;
        for (int i = 256; i < 280; i++) l[i] = 7;
        for (int i = 280; i < 288; i++) l[i] = 8;
        build(&lit, l, 288);
        for (int i = 0; i < 30; i++) d[i] = 5;
        build(&dist, d, 30);
        made = 1;
    }
    return codes(z, &lit, &dist);
}

static int dynamic_block(Inflater *z) {
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    int nlen = (int)get(z, 5) + 257, ndist = (int)get(z, 5) + 1, ncode = (int)get(z, 4) + 4;
    if (nlen > 286 || ndist > 30) return 0;
    uint8_t l[320];
    memset(l, 0, sizeof l);
    for (int i = 0; i < ncode; i++) l[order[i]] = (uint8_t)get(z, 3);
    Huff *h = malloc(sizeof(Huff) * 3);
    if (!h) return 0;
    build(&h[0], l, 19);
    memset(l, 0, sizeof l);
    int ok = 1;
    for (int i = 0; i < nlen + ndist && ok;) {
        int s = decode(z, &h[0]);
        if (z->bad) { ok = 0; break; }
        if (s < 16) { l[i++] = (uint8_t)s; continue; }
        int rep, v = 0;
        if (s == 16) { if (!i) { ok = 0; break; } v = l[i - 1]; rep = 3 + (int)get(z, 2); }
        else if (s == 17) rep = 3 + (int)get(z, 3);
        else rep = 11 + (int)get(z, 7);
        if (i + rep > nlen + ndist) { ok = 0; break; }
        while (rep--) l[i++] = (uint8_t)v;
    }
    if (ok && !l[256]) ok = 0;
    if (ok) {
        build(&h[1], l, nlen);
        build(&h[2], l + nlen, ndist);
        ok = codes(z, &h[1], &h[2]);
    }
    free(h);
    return ok;
}

static int inflate_all(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size) {
    Inflater z;
    memset(&z, 0, sizeof z);
    z.in = in; z.size = in_size; z.out = out; z.cap = out_size;
    for (;;) {
        int last = (int)get(&z, 1), type = (int)get(&z, 2);
        int ok = type == 0 ? stored(&z) : type == 1 ? fixed_block(&z) : type == 2 ? dynamic_block(&z) : 0;
        if (!ok || z.bad) return 0;
        if (last) return z.at == z.cap;
    }
}

/* ---------------------------------------------------------------- zips */
static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t u32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static int read_at(FILE *f, long long at, void *dst, size_t n) {
    return _fseeki64(f, at, SEEK_SET) == 0 && fread(dst, 1, n, f) == n;
}

/* The entry `entry` of the zip at `zpath`, unpacked into a new buffer. */
static uint8_t *read_zip_entry(const char *zpath, const char *entry, size_t *size_out) {
    FILE *f = fopen(zpath, "rb");
    if (!f) return NULL;
    uint8_t *result = NULL;
    _fseeki64(f, 0, SEEK_END);
    long long size = _ftelli64(f);
    size_t tail = (size_t)(size < 65536 + 22 ? size : 65536 + 22);
    uint8_t *t = malloc(tail ? tail : 1), *cd = NULL, *packed = NULL;
    if (!t || !read_at(f, size - (long long)tail, t, tail)) goto done;
    long long eocd = -1;
    for (long long i = (long long)tail - 22; i >= 0; i--)
        if (u32(t + i) == 0x06054b50) { eocd = i; break; }
    if (eocd < 0) goto done;
    uint32_t cd_size = u32(t + eocd + 12), cd_at = u32(t + eocd + 16);
    cd = malloc(cd_size ? cd_size : 1);
    if (!cd || !read_at(f, cd_at, cd, cd_size)) goto done;
    size_t elen = strlen(entry);
    for (size_t p = 0; p + 46 <= cd_size && u32(cd + p) == 0x02014b50;) {
        size_t n = u16(cd + p + 28), e = u16(cd + p + 30), c = u16(cd + p + 32);
        if (p + 46 + n > cd_size) break;
        if (n == elen && !memcmp(cd + p + 46, entry, n)) {
            uint16_t method = u16(cd + p + 10);
            uint32_t csize = u32(cd + p + 20), usize = u32(cd + p + 24), local = u32(cd + p + 42);
            uint8_t h[30];
            if ((method != 0 && method != 8) || !read_at(f, local, h, 30) || u32(h) != 0x04034b50) goto done;
            packed = malloc(csize ? csize : 1);
            if (!packed || !read_at(f, (long long)local + 30 + u16(h + 26) + u16(h + 28), packed, csize)) goto done;
            if (method == 0) {
                if (csize != usize) goto done;
                result = packed; packed = NULL;
            } else {
                result = malloc(usize ? usize : 1);
                if (result && !inflate_all(packed, csize, result, usize)) { free(result); result = NULL; }
            }
            if (result) *size_out = usize;
            goto done;
        }
        p += 46 + n + e + c;
    }
done:
    fclose(f);
    free(t); free(cd); free(packed);
    return result;
}

/* ---------------------------------------------------------------- <rom_dir>/zips.txt */
uint8_t *romfs_read(const char *rom_dir, const char *key, size_t *size_out) {
    char path[600], line[1024];
    snprintf(path, sizeof path, "%s/zips.txt", rom_dir);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t *data = NULL;
    size_t klen = strlen(key);
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (line[0] == '#' || strncmp(line, key, klen) || line[klen] != '\t') continue;
        char *zip = line + klen + 1, *tab = strchr(zip, '\t');
        if (!tab) break;
        *tab = 0;
        char zpath[700];
        snprintf(zpath, sizeof zpath, "%s/%s", rom_dir, zip);
        data = read_zip_entry(zpath, tab + 1, size_out);
        if (!data) fprintf(stderr, "[roms] %s: could not unpack %s from %s\n", key, tab + 1, zpath);
        break;
    }
    fclose(f);
    return data;
}

int romfs_listed(const char *rom_dir) {
    char path[600];
    snprintf(path, sizeof path, "%s/zips.txt", rom_dir);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}
