/*
 * PS1 GPU command decoder: VRAM transfers, display state, and drawing (via gpu_raster.c).
 */
#include "gpu.h"
#include "gpu_raster.h"
#include "gpu_hd.h"
#include "log.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "gamestate.h"   /* last: what follows is part of the saved game machine */

uint16_t g_vram[1024 * 1024];   /* System 12: 2 MB VRAM, 1024 lines */

static uint32_t fifo[16 + 256];
static int fifo_n, fifo_need;
static uint32_t stat = 0x14802000u;
static GpuDisplay disp = {0, 0, 320, 240, 0, 0};
static int disp_x1 = 0x260, disp_x2 = 0x260 + 320 * 8, disp_y1 = 16, disp_y2 = 256;
static uint32_t gpuread_latch;

/* CPU->VRAM / VRAM->CPU transfer state */
static int xfer_mode;            /* 0 none, 1 write, 2 read */
static int xx, xy, xw, xh, xi;

static uint64_t prims_frame, prims_total;

static int cmd_words(uint32_t c) {
    uint32_t op = c >> 24;
    if (op >= 0x20 && op < 0x40) {
        int verts = (op & 8) ? 4 : 3, tex = (op & 4) ? 1 : 0, g = (op & 0x10) ? 1 : 0;
        return 1 + verts * (1 + tex) + (g ? verts - 1 : 0);
    }
    if (op >= 0x40 && op < 0x60) {
        if (op & 8) return -1;                                       /* polyline */
        return (op & 0x10) ? 4 : 3;
    }
    if (op >= 0x60 && op < 0x80) return 2 + ((op & 4) ? 1 : 0) + (((op >> 3) & 3) == 0 ? 1 : 0);
    if (op >= 0x80 && op < 0xA0) return 4;
    if (op >= 0xA0 && op < 0xC0) return 3;
    if (op >= 0xC0 && op < 0xE0) return 3;
    if (op == 0x02) return 3;
    return 1;
}

static void vram_put(int x, int y, uint16_t v) { g_vram[((y & 1023) << 10) | (x & 1023)] = v; }

/* debug: FGT_GPU_DUMP_FRAME=<n> logs every drawing command of that frame */
#include <stdlib.h>
#include "hw.h"
static void dump_cmd(void) {
    static long want = -2;
    if (want == -2) { const char *e = getenv("FGT_GPU_DUMP_FRAME"); want = e ? atol(e) : -1; }
    if (want < 0 || (long)g_frame != want) return;
    char b[400]; int o = 0;
    for (int i = 0; i < fifo_n && o < 360; i++) o += snprintf(b + o, sizeof b - (size_t)o, " %08X", fifo[i]);
    rt_log("gp0:%s", b);
}

/* ---------------------------------------------------------------- replays (rollback)
 * A rollback replays frames nobody sees, so their picture needn't be drawn: drawing is most of a frame's
 * cost. But the game looks at a little of what it draws: in fights it copies about 30 single pixels of the
 * finished picture into a 15x6 patch at 1009,294 and reads the patch back into RAM, every frame. Those
 * pixels must come out exactly as in a full drawing.
 *
 * So in a replay (gpu_replay(1)) drawing is deferred: each primitive is kept, with the drawing state it was
 * given, and nothing is drawn until something reads VRAM. A VRAM copy or a read-back first draws the kept
 * primitives clipped to exactly the rectangle it reads ("resolves" it). Pixels come out as in a full drawing
 * because the rasterizer interpolates from the vertices, not from the clip edge, and primitives are drawn in
 * their order. Each resolved rectangle, and each rectangle the game overwrites (fill, upload, copy target),
 * is remembered with the count of primitives kept so far: those primitives must never draw there later.
 * A primitive keeps a copy of its palette (the game rewrites palettes after drawing with them); one whose
 * texture area is overwritten while it waits is drawn first (with all the others, in order), since it has
 * to see the old texture. After the replay the rest is drawn lazily (drain_before_draw), so VRAM ends up
 * exactly as after a full drawing; only the high-resolution picture of the replayed frames is skipped.
 * This is host state, outside the saved machine: gpu_replay_discard() drops it when a state is loaded. */
GAMESTATE_END
#define PEND_MAX 8192
#define PEND_WORDS 16              /* polygons need at most 12, sprites 4; longer polylines are drawn at once */
#define DONE_MAX 4096
#define CLUT_POOL (1 << 20)
typedef struct {
    uint32_t w[PEND_WORDS]; int n;
    RasterState rs;
    int x1, y1, x2, y2;          /* what it can touch: its bounding box inside its drawing area */
    int tex, tx1, ty1, tx2, ty2; /* textured: the texture page and palette rows it reads (conservative) */
    int cx1, cy1, cx2, cy2;
    int clut_at, clut_n;  /* its palette as it was when drawn, in g_clut_pool: the game may rewrite the
                           * palette before the primitive is resolved (it does, every frame) */
    uint32_t id;
} Pend;
typedef struct { int x1, y1, x2, y2; uint32_t seq; } Done;   /* primitives with id < seq never draw here */
static Pend g_pend[PEND_MAX];
static uint16_t g_clut_pool[CLUT_POOL];
static int16_t g_clut_x1[1024], g_clut_x2[1024];   /* palette rows waiting primitives read: x range */
static int g_clut_used;
static int g_npend;
static Done g_done[DONE_MAX];
static int g_ndone;
static uint32_t g_next_id;
static int g_replay;
static int g_drain_frames;          /* frames since the replay ended, while primitives still wait */
/* Where waiting primitives draw and where they read textures, in tiles of 32 halfwords x 16 lines (one bit
 * per tile column, a word per tile row): quick conservative checks for drawing onto a texture still to be
 * read and for reading a texture that is still to be drawn. */
static uint32_t g_tiles_drawn[64], g_tiles_read[64];
GAMESTATE_BEGIN
typedef struct { int r1, r2; uint32_t cols; } Tiles;
static Tiles tiles_of(int x1, int y1, int x2, int y2) {
    Tiles t = {1, 0, 0};
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 > 1023) x2 = 1023;
    if (y2 > 1023) y2 = 1023;
    if (x1 > x2 || y1 > y2) return t;
    int c1 = x1 >> 5, c2 = x2 >> 5;
    t.cols = (c2 == 31 ? 0xFFFFFFFFu : (1u << (c2 + 1)) - 1u) & ~((1u << c1) - 1u);
    t.r1 = y1 >> 4; t.r2 = y2 >> 4;
    return t;
}
static int tiles_hit(const uint32_t *map, Tiles t) {
    for (int r = t.r1; r <= t.r2; r++) if (map[r] & t.cols) return 1;
    return 0;
}
static void tiles_set(uint32_t *map, Tiles t) {
    for (int r = t.r1; r <= t.r2; r++) map[r] |= t.cols;
}

static int sx11(uint32_t v) { return (int)((v & 0x7FF) ^ 0x400) - 0x400; }
static int rect_hit(int ax1, int ay1, int ax2, int ay2, int bx1, int by1, int bx2, int by2) {
    return ax1 <= bx2 && ax2 >= bx1 && ay1 <= by2 && ay2 >= by1;
}

static void raster_any(uint32_t op, const uint32_t *w, int n) {
    if (op < 0x40) raster_poly(w);
    else if (op < 0x60) raster_line(w, n);
    else raster_rect(w);
}

/* Draw primitive p clipped to x1..y2, leaving out every remembered rectangle it must not draw in. */
static void pend_draw(const Pend *p, int x1, int y1, int x2, int y2, int from) {
    if (x1 < p->x1) x1 = p->x1;
    if (y1 < p->y1) y1 = p->y1;
    if (x2 > p->x2) x2 = p->x2;
    if (y2 > p->y2) y2 = p->y2;
    if (x1 > x2 || y1 > y2) return;
    for (int k = from; k < g_ndone; k++) {
        const Done *d = &g_done[k];
        if (d->seq <= p->id || !rect_hit(x1, y1, x2, y2, d->x1, d->y1, d->x2, d->y2)) continue;
        /* split what is left around d */
        if (y1 < d->y1) pend_draw(p, x1, y1, x2, d->y1 - 1, k + 1);
        if (y2 > d->y2) pend_draw(p, x1, d->y2 + 1, x2, y2, k + 1);
        int my1 = y1 > d->y1 ? y1 : d->y1, my2 = y2 < d->y2 ? y2 : d->y2;
        if (x1 < d->x1) pend_draw(p, x1, my1, d->x1 - 1, my2, k + 1);
        if (x2 > d->x2) pend_draw(p, d->x2 + 1, my1, x2, my2, k + 1);
        return;
    }
    RasterState *r = raster_state();
    RasterState now = *r;
    *r = p->rs;
    r->clip_x1 = x1; r->clip_y1 = y1; r->clip_x2 = x2; r->clip_y2 = y2;
    uint16_t cur[256];
    uint16_t *row = p->clut_n ? &g_vram[((p->cy1 & 1023) << 10) | p->cx1] : NULL;
    if (row) { memcpy(cur, row, sizeof(uint16_t) * (size_t)p->clut_n); memcpy(row, g_clut_pool + p->clut_at, sizeof(uint16_t) * (size_t)p->clut_n); }
    raster_any(p->w[0] >> 24, p->w, p->n);
    if (row) memcpy(row, cur, sizeof(uint16_t) * (size_t)p->clut_n);
    *r = now;
}

static void done_add(int x1, int y1, int x2, int y2);
/* Make the rectangle exact: draw what is waiting into it. */
static void resolve(int x1, int y1, int x2, int y2) {
    if (!g_npend) return;
    for (int i = 0; i < g_npend; i++)
        if (rect_hit(g_pend[i].x1, g_pend[i].y1, g_pend[i].x2, g_pend[i].y2, x1, y1, x2, y2))
            pend_draw(&g_pend[i], x1, y1, x2, y2, 0);
    done_add(x1, y1, x2, y2);
}
/* Draw everything that is waiting, in order, and forget it. */
static void resolve_all(void) {
    for (int i = 0; i < g_npend; i++) pend_draw(&g_pend[i], 0, 0, 1023, 1023, 0);
    g_npend = 0;
    g_ndone = 0;
    memset(g_tiles_drawn, 0, sizeof g_tiles_drawn); memset(g_tiles_read, 0, sizeof g_tiles_read);
    g_clut_used = 0;
    for (int y = 0; y < 1024; y++) { g_clut_x1[y] = 1024; g_clut_x2[y] = -1; }
}
static void done_add(int x1, int y1, int x2, int y2) {
    if (!g_npend) return;                       /* nothing waiting: nothing to keep out */
    if (g_ndone == DONE_MAX) { resolve_all(); return; }
    g_done[g_ndone++] = (Done){x1, y1, x2, y2, g_next_id};
}
/* The game is about to overwrite a rectangle (fill, upload, copy target). */
static void replay_write(int x, int y, int w, int h) {
    if (!g_npend) return;
    int x2 = x + w - 1, y2 = y + h - 1;
    if (x2 > 1023) x2 = 1023;
    if (y2 > 1023) y2 = 1023;
    /* palettes about to be overwritten: the waiting primitives that use them keep a copy */
    int last_cx = -1, last_cy = -1, last_n = 0, last_at = 0;
    for (int i = 0; i < g_npend; i++) {
        Pend *p = &g_pend[i];
        if (!p->tex || p->clut_n || p->cx1 > p->cx2 || !rect_hit(p->cx1, p->cy1, p->cx2, p->cy2, x, y, x2, y2)) continue;
        int n = p->cx2 - p->cx1 + 1;
        if (p->cx1 != last_cx || p->cy1 != last_cy || n != last_n) {
            if (g_clut_used + n > CLUT_POOL) { resolve_all(); return; }
            last_cx = p->cx1; last_cy = p->cy1; last_n = n; last_at = g_clut_used;
            memcpy(g_clut_pool + g_clut_used, &g_vram[((p->cy1 & 1023) << 10) | p->cx1], sizeof(uint16_t) * (size_t)n);
            g_clut_used += n;
        }
        p->clut_at = last_at; p->clut_n = n;
    }
    for (int i = 0; i < g_npend; i++) {
        const Pend *p = &g_pend[i];
        if (p->tex && rect_hit(p->tx1, p->ty1, p->tx2, p->ty2, x, y, x2, y2)) { resolve_all(); return; }
    }
    done_add(x, y, x2, y2);
    /* primitives now hidden under it for good can go (moving the list only when one does) */
    int k = 0;
    while (k < g_npend && !(g_pend[k].x1 >= x && g_pend[k].y1 >= y && g_pend[k].x2 <= x2 && g_pend[k].y2 <= y2)) k++;
    if (k == g_npend) return;
    for (int i = k + 1; i < g_npend; i++) {
        const Pend *p = &g_pend[i];
        if (p->x1 >= x && p->y1 >= y && p->x2 <= x2 && p->y2 <= y2) continue;
        g_pend[k++] = *p;
    }
    g_npend = k;
    if (!g_npend) { resolve_all(); return; }      /* (also empties the palette pool) */
    /* remembered rectangles that only kept out primitives which are gone */
    uint32_t oldest = g_pend[0].id;
    k = 0;
    for (int i = 0; i < g_ndone; i++) if (g_done[i].seq > oldest) g_done[k++] = g_done[i];
    g_ndone = k;
}
static void replay_read(int x, int y, int w, int h) {
    int x2 = x + w - 1, y2 = y + h - 1;
    resolve(x, y, x2 > 1023 ? 1023 : x2, y2 > 1023 ? 1023 : y2);
}

/* Keep a primitive for later (and apply what drawing it does to the drawing state right away). */
/* Fill in what a primitive (in fifo) touches: its bounding box inside the drawing area, and for a textured
 * one the texels and palette it reads. */
static void pend_describe(Pend *p, uint32_t op) {
    RasterState *r = raster_state();
    memcpy(p->w, fifo, sizeof(uint32_t) * (size_t)fifo_n);
    p->n = fifo_n;
    p->rs = *r;
    p->id = g_next_id;
    /* bounding box, inside the drawing area */
    int bx1 = 0, by1 = 0, bx2 = 1023, by2 = 1023;
    if (op < 0x40 || op >= 0x60) {
        int xs[4], ys[4], n = 0;
        if (op < 0x40) {
            int verts = (op & 8) ? 4 : 3, tex = (op & 4) != 0, g = (op & 0x10) != 0, w = 1;
            for (int v = 0; v < verts; v++) {
                if (v > 0 && g) w++;
                xs[n] = sx11(fifo[w]) + r->off_x; ys[n] = sx11(fifo[w] >> 16) + r->off_y; n++;
                w += 1 + tex;
            }
        } else {
            int x = sx11(fifo[1]) + r->off_x, y = sx11(fifo[1] >> 16) + r->off_y, ww, hh, i = 2 + ((op & 4) != 0);
            switch ((op >> 3) & 3) {
            case 0: ww = (int)(fifo[i] & 0x3FF); hh = (int)((fifo[i] >> 16) & 0x1FF); break;
            case 1: ww = hh = 1; break;
            case 2: ww = hh = 8; break;
            default: ww = hh = 16; break;
            }
            xs[0] = x; ys[0] = y; xs[1] = x + ww - 1; ys[1] = y + hh - 1; n = 2;
        }
        bx1 = bx2 = xs[0]; by1 = by2 = ys[0];
        for (int k = 1; k < n; k++) {
            if (xs[k] < bx1) bx1 = xs[k];
            if (xs[k] > bx2) bx2 = xs[k];
            if (ys[k] < by1) by1 = ys[k];
            if (ys[k] > by2) by2 = ys[k];
        }
    }
    p->x1 = bx1 > r->clip_x1 ? bx1 : r->clip_x1;
    p->y1 = by1 > r->clip_y1 ? by1 : r->clip_y1;
    p->x2 = bx2 < r->clip_x2 ? bx2 : r->clip_x2;
    p->y2 = by2 < r->clip_y2 ? by2 : r->clip_y2;
    /* textured: the texture page and palette it reads (pages are at most 256 halfwords wide and tall) */
    p->tex = (op < 0x40 || op >= 0x60) && (op & 4);
    if (p->tex) {
        uint32_t page = r->texpage, clut;
        if (op < 0x40) {
            int g = (op & 0x10) != 0;
            clut = fifo[2] >> 16;
            page = fifo[g ? 5 : 4] >> 16;               /* vertex 1's uv word */
        } else clut = fifo[2] >> 16;
        p->tx1 = (int)(page & 0xF) * 64;
        p->ty1 = (int)((page >> 4) & 1) * 256 + (int)((page >> 11) & 1) * 512;
        int depth = (int)((page >> 7) & 3);           /* 4-bit: 16 colours, 8-bit: 256, 15-bit: no palette */
        /* the texels it can read: its u, v range (the whole 256 x 256 page with a texture window or flips) */
        int umin = 0, umax = 255, vmin = 0, vmax = 255;
        if (!r->tw_mask_x && !r->tw_mask_y) {
            int us[4], vs[4], nuv = 0;
            if (op < 0x40) {
                int verts = (op & 8) ? 4 : 3, g = (op & 0x10) != 0, w = 2;
                for (int v = 0; v < verts; v++) {
                    if (v > 0 && g) w++;
                    us[nuv] = (int)(fifo[w] & 0xFF); vs[nuv] = (int)((fifo[w] >> 8) & 0xFF); nuv++;
                    w += 2;
                }
            } else if (!r->flip_x && !r->flip_y) {
                int u0 = (int)(fifo[2] & 0xFF), v0 = (int)((fifo[2] >> 8) & 0xFF);
                int ww = p->x2 - p->x1, hh = p->y2 - p->y1;       /* at most the drawn size */
                int sw, sh;
                switch ((op >> 3) & 3) {
                case 0: sw = (int)(fifo[3] & 0x3FF); sh = (int)((fifo[3] >> 16) & 0x1FF); break;
                case 1: sw = sh = 1; break;
                case 2: sw = sh = 8; break;
                default: sw = sh = 16; break;
                }
                (void)ww; (void)hh;
                us[0] = u0; vs[0] = v0; us[1] = u0 + sw - 1; vs[1] = v0 + sh - 1; nuv = 2;
            }
            if (nuv) {
                umin = umax = us[0]; vmin = vmax = vs[0];
                for (int k = 1; k < nuv; k++) {
                    if (us[k] < umin) umin = us[k];
                    if (us[k] > umax) umax = us[k];
                    if (vs[k] < vmin) vmin = vs[k];
                    if (vs[k] > vmax) vmax = vs[k];
                }
                if (umax > 255 || vmax > 255) { umin = vmin = 0; umax = vmax = 255; }   /* wraps */
            }
        }
        int sh = depth == 0 ? 2 : depth == 1 ? 1 : 0;   /* texels per halfword: 4, 2, 1 */
        p->tx2 = p->tx1 + (umax >> sh); p->tx1 += umin >> sh;
        p->ty2 = p->ty1 + vmax; p->ty1 += vmin;
        if (p->tx2 > 1023) p->tx2 = 1023;
        if (p->ty2 > 1023) p->ty2 = 1023;
        p->cx1 = (int)(clut & 0x3F) * 16; p->cy1 = (int)((clut >> 6) & 0x3FF);
        p->cx2 = depth == 0 ? p->cx1 + 15 : depth == 1 ? p->cx1 + 255 : p->cx1 - 1; p->cy2 = p->cy1;
        if (p->cx2 > 1023) p->cx2 = 1023;
    }
}

static void replay_keep(uint32_t op) {
    RasterState *r = raster_state();
    if (fifo_n > PEND_WORDS || g_npend == PEND_MAX) {
        /* too long to keep / too many: draw everything waiting, then this */
        resolve_all();
        raster_any(op, fifo, fifo_n);
        return;
    }
    Pend *p = &g_pend[g_npend];
    pend_describe(p, op);
    if (p->x1 <= p->x2 && p->y1 <= p->y2) {
        /* drawing onto a texture or palette a waiting primitive still has to read: draw them all first */
        Tiles mine = tiles_of(p->x1, p->y1, p->x2, p->y2);
        int clut_hit = 0;           /* drawing onto a palette a waiting primitive reads */
        for (int y = p->y1; y <= p->y2 && !clut_hit; y++) clut_hit = g_clut_x1[y] <= p->x2 && g_clut_x2[y] >= p->x1;
        if (tiles_hit(g_tiles_read, mine) || clut_hit) {
            Pend keep = *p;
            resolve_all();
            p = &g_pend[0];
            *p = keep;
        }
        /* reading a texture that waiting primitives draw on: make that area exact now */
        if (p->tex && tiles_hit(g_tiles_drawn, tiles_of(p->tx1, p->ty1, p->tx2, p->ty2))) {
            Pend keep = *p;
            resolve(p->tx1, p->ty1, p->tx2 > 1023 ? 1023 : p->tx2, p->ty2 > 1023 ? 1023 : p->ty2);
            p = &g_pend[g_npend];
            *p = keep;
        }
        if (p->tex && g_npend && p->cx1 <= p->cx2 && tiles_hit(g_tiles_drawn, tiles_of(p->cx1, p->cy1, p->cx2, p->cy2))) {
            Pend keep = *p;
            resolve(p->cx1, p->cy1, p->cx2 > 1023 ? 1023 : p->cx2, p->cy2);
            p = &g_pend[g_npend];
            *p = keep;
        }
        p->clut_n = 0;                                   /* copied only if the game overwrites it: replay_write */
        if (p->tex && p->cx1 <= p->cx2) {
            int y = p->cy1 & 1023;
            if (p->cx1 < g_clut_x1[y]) g_clut_x1[y] = (int16_t)p->cx1;
            if (p->cx2 > g_clut_x2[y]) g_clut_x2[y] = (int16_t)p->cx2;
        }
        tiles_set(g_tiles_drawn, mine);
        if (p->tex) {
            tiles_set(g_tiles_read, tiles_of(p->tx1, p->ty1, p->tx2, p->ty2));
        }
        g_npend++; g_next_id++;
    }
    /* the drawing state changes a textured polygon makes (its texture page), as if it had been drawn */
    if (op < 0x40 && (op & 4)) {             /* as raster_poly does: vertex 1's uv word carries the page */
        uint32_t page = fifo[(op & 0x10) ? 5 : 4] >> 16;
        r->texpage = (r->texpage & ~0x9FFu) | (page & 0x9FFu);
    }
}

void gpu_replay_discard(void) {
    g_npend = 0; g_ndone = 0;
    memset(g_tiles_drawn, 0, sizeof g_tiles_drawn); memset(g_tiles_read, 0, sizeof g_tiles_read);
    g_clut_used = 0;
    for (int y = 0; y < 1024; y++) { g_clut_x1[y] = 1024; g_clut_x2[y] = -1; }
}
void gpu_replay_flush(void) { if (g_npend) resolve_all(); }
void gpu_replay(int on) {
    if (on && !g_replay) gpu_replay_discard();
    g_replay = on;
    g_drain_frames = 0;
}

/* After a replay what still waits is drawn lazily: most of it is in the two picture buffers, which the next
 * frames clear (replay_write drops what a clear covers) and redraw. A primitive drawn now first makes the
 * area it draws on and the texture it reads exact; two frames on, whatever is left is drawn. */
static void drain_before_draw(uint32_t op) {
    Pend d;
    memcpy(d.w, fifo, sizeof(uint32_t) * (size_t)(fifo_n < PEND_WORDS ? fifo_n : PEND_WORDS));
    pend_describe(&d, op);
    if (d.x1 > d.x2 || d.y1 > d.y2) return;
    Tiles mine = tiles_of(d.x1, d.y1, d.x2, d.y2);
    int clut_hit = 0;
    for (int y = d.y1; y <= d.y2 && !clut_hit; y++) clut_hit = g_clut_x1[y] <= d.x2 && g_clut_x2[y] >= d.x1;
    if (tiles_hit(g_tiles_read, mine) || clut_hit) { resolve_all(); return; }   /* onto a texture still to be read */
    if (tiles_hit(g_tiles_drawn, mine)) resolve(d.x1, d.y1, d.x2, d.y2);
    if (d.tex && g_npend && tiles_hit(g_tiles_drawn, tiles_of(d.tx1, d.ty1, d.tx2, d.ty2))) resolve(d.tx1, d.ty1, d.tx2, d.ty2);
    if (d.tex && g_npend && d.cx1 <= d.cx2 && tiles_hit(g_tiles_drawn, tiles_of(d.cx1, d.cy1, d.cx2, d.cy2)))
        resolve(d.cx1, d.cy1, d.cx2, d.cy2);
}

static void exec_cmd(void) {
    uint32_t c = fifo[0], op = c >> 24;
    dump_cmd();
    if (op == 0x02) {                                                /* fill rectangle */
        int x = fifo[1] & 0x3F0, y = (fifo[1] >> 16) & 0x3FF;
        int w = ((fifo[2] & 0x3FF) + 15) & ~15, h = (fifo[2] >> 16) & 0x1FF;
        uint16_t col = (uint16_t)(((c >> 3) & 0x1F) | (((c >> 11) & 0x1F) << 5) | (((c >> 19) & 0x1F) << 10));
        if (g_npend) replay_write(x, y, w, h);
        for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) vram_put(x + i, y + j, col);
        hd_fill(x, y, w, h, c & 0xFFFFFF);
        return;
    }
    if (g_replay && op >= 0x20 && op < 0x80) {
        prims_frame++;
        replay_keep(op);
        return;
    }
    if (g_npend && op >= 0x20 && op < 0x80) drain_before_draw(op);
    if (op >= 0x20 && op < 0x40) { prims_frame++; raster_poly(fifo); hd_record(fifo, fifo_n); return; }
    if (op >= 0x40 && op < 0x60) { prims_frame++; raster_line(fifo, fifo_n); hd_record(fifo, fifo_n); return; }
    if (op >= 0x60 && op < 0x80) { prims_frame++; raster_rect(fifo); hd_record(fifo, fifo_n); return; }
    if (op >= 0x80 && op < 0xA0) {                                   /* VRAM -> VRAM */
        int sx = fifo[1] & 0x3FF, sy = (fifo[1] >> 16) & 0x3FF, dx = fifo[2] & 0x3FF, dy = (fifo[2] >> 16) & 0x3FF;
        int w = fifo[3] & 0xFFFF, h = fifo[3] >> 16;
        if (!w) w = 1024;
        if (!h) h = 512;
        if (g_npend && (sx != dx || sy != dy)) { replay_read(sx, sy, w, h); replay_write(dx, dy, w, h); }   /* onto itself: nothing */
        if (sx != dx || sy != dy) hd_vram_written(dx, dy, w, h);   /* before it happens; onto itself changes nothing */
        for (int j = 0; j < h; j++) for (int i = 0; i < w; i++)
            vram_put(dx + i, dy + j, g_vram[(((sy + j) & 1023) << 10) | ((sx + i) & 1023)]);
        return;
    }
    if (op >= 0xA0 && op < 0xE0) {                                   /* start CPU<->VRAM transfer */
        xx = fifo[1] & 0x3FF; xy = (fifo[1] >> 16) & 0x3FF;
        xw = fifo[2] & 0xFFFF; xh = fifo[2] >> 16;
        if (!xw) xw = 1024;
        if (!xh) xh = 512;
        xi = 0;
        xfer_mode = op < 0xC0 ? 1 : 2;
        if (xfer_mode == 1) hd_vram_written(xx, xy, xw, xh);
        if (g_npend) { if (xfer_mode == 1) replay_write(xx, xy, xw, xh); else replay_read(xx, xy, xw, xh); }
        return;
    }
    if (op >= 0xE1 && op <= 0xE6) {
        if (op == 0xE1) stat = (stat & ~0x87FFu) | (c & 0x7FFu) | ((c & 0x800u) << 4);
        raster_env(c);
        return;
    }
}

void gpu_gp0(uint32_t v) {
    if (xfer_mode == 1) {
        for (int k = 0; k < 2; k++) {
            int px = xi % xw, py = xi / xw;
            if (py < xh) vram_put(xx + px, xy + py, (uint16_t)(v >> (16 * k)));
            xi++;
        }
        if (xi >= xw * xh) xfer_mode = 0;
        return;
    }
    if (fifo_n == 0) {
        fifo_need = cmd_words(v);
        if (fifo_need < 0) fifo_need = 256;                          /* polyline: until terminator */
    }
    fifo[fifo_n++] = v;
    if (fifo_need == 256 && fifo_n > 2 && (v & 0xF000F000u) == 0x50005000u) { exec_cmd(); fifo_n = 0; return; }
    if (fifo_n >= fifo_need) { exec_cmd(); fifo_n = 0; }
}

void gpu_gp1(uint32_t v) {
    uint32_t op = (v >> 24) & 0x3F;
    {
        static long want = -2;
        if (want == -2) { const char *e = getenv("FGT_GPU_DUMP_FRAME"); want = e ? atol(e) : -1; }
        if (want >= 0 && (long)g_frame >= want - 2 && (long)g_frame <= want) rt_log("gp1: %08X (frame %ld)", v, (long)g_frame);
    }
    switch (op) {
    case 0x00: stat = 0x14802000u; disp.enabled = 0; fifo_n = 0; xfer_mode = 0; break;
    case 0x01: fifo_n = 0; xfer_mode = 0; break;
    case 0x03: disp.enabled = !(v & 1); stat = (stat & ~0x800000u) | ((v & 1) << 23); break;
    case 0x04: stat = (stat & ~0x60000000u) | ((v & 3) << 29); break;
    case 0x05: disp.x = v & 0x3FE; disp.y = (v >> 10) & 0x3FF; hd_set_display(disp.x, disp.y, disp.w, disp.h); break;
    case 0x06: disp_x1 = v & 0xFFF; disp_x2 = (v >> 12) & 0xFFF; break;
    case 0x07: disp_y1 = v & 0x3FF; disp_y2 = (v >> 10) & 0x3FF; break;
    case 0x08: {
        static const int widths[] = {256, 320, 512, 640};
        disp.w = (v & 0x40) ? 368 : widths[v & 3];
        disp.h = (v & 4) ? 480 : 240;
        disp.depth24 = (v >> 4) & 1;
        stat = (stat & ~0x7F4000u) | ((v & 0x3F) << 17) | ((v & 0x40) << 10) | ((v & 0x80) << 7);
        break;
    }
    case 0x10: gpuread_latch = 2; break;                             /* GPU info: version 2 */
    default:
        if (rt_once(ONCE_GPU, 0x100u | op)) rt_log("GP1 %02X (%08X) not handled", op, v);
    }
    (void)disp_x1; (void)disp_x2; (void)disp_y1; (void)disp_y2;
}

uint32_t gpu_read(void) {
    if (xfer_mode == 2) {
        uint32_t v = 0;
        for (int k = 0; k < 2; k++) {
            int px = xi % xw, py = xi / xw;
            v |= (uint32_t)g_vram[(((xy + py) & 1023) << 10) | ((xx + px) & 1023)] << (16 * k);
            xi++;
        }
        if (xi >= xw * xh) xfer_mode = 0;
        return v;
    }
    return gpuread_latch;
}

uint32_t gpu_stat(void) {
    /* always ready: commands, VRAM->CPU, DMA */
    uint32_t s = stat | 0x1C000000u;
    s ^= 0x80000000u * (uint32_t)(prims_total & 1);
    return s;
}

void gpu_vblank(void) {
    if (!g_replay && g_npend && ++g_drain_frames >= 2) resolve_all();
    static uint64_t last_log;
    prims_total += prims_frame + 1;
    stat ^= 0x80000000u;
    if (prims_frame && (prims_total - last_log) > 2000) {
        rt_log("gpu: %llu primitives this frame", (unsigned long long)prims_frame);
        last_log = prims_total;
    }
    prims_frame = 0;
}

GpuDisplay gpu_display(void) { return disp; }
