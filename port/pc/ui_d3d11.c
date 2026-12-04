/*
 * Direct3D 11 backend for the overlay UI (port/ui): rounded rectangles drawn as signed-distance shapes in the
 * pixel shader (crisp at any size, soft shadows for free) and text from a glyph atlas rasterised with GDI at
 * the exact pixel size of the current window, so it is always sharp.
 */
#include "d3d11_internal.h"
#include "../ui/ui.h"
#include "../core/log.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    float x, y;          /* pixels */
    float u, v;
    uint32_t col;        /* RGBA8 */
    float lx, ly;        /* position relative to the rectangle centre, pixels */
    float hx, hy;        /* half size */
    float radius, border, feather, mode;   /* mode 0 = shape, 1 = text */
    uint32_t bcol;
} UVtx;

/* ---------------------------------------------------------------- fonts */
typedef struct { float u0, v0, u1, v1, w, h, xoff, adv; } Glyph;
typedef struct { Glyph g[128 + 32]; float line_h, ascent; int extra_cp[32]; int nextra; } Font;

static const int k_extra[] = {0x00D7, 0x203A, 0x2039, 0x2022, 0x25CF, 0x2014, 0x00B7, 0x2026, 0x2190, 0x2192,
                              0x2191, 0x2193, 0x2713,
                              /* the menu's section symbols (UI_FONT_ICON): play, slots, picture, note, cross, star,
                               * arrows both ways, power */
                              0x25B6, 0x25E7, 0x25A3, 0x266A, 0x271A, 0x2605, 0x21C4, 0x23FB};
static Font g_fonts[UI_FONT_COUNT];
static float g_font_scale;               /* pixels per virtual unit the atlas was built for */
static ID3D11Texture2D *atlas_tex;
static ID3D11ShaderResourceView *atlas_srv;

static const struct { const char *face, *fallback; int weight; float size; int italic; } k_font_spec[UI_FONT_COUNT] = {
    [UI_FONT_BODY] = {"Segoe UI Semibold", "Segoe UI", FW_SEMIBOLD, 25},
    [UI_FONT_VALUE] = {"Segoe UI", "Segoe UI", FW_NORMAL, 23},
    [UI_FONT_SMALL] = {"Segoe UI Semibold", "Segoe UI", FW_SEMIBOLD, 19},
    [UI_FONT_HEAD] = {"Bahnschrift SemiBold", "Segoe UI Semibold", FW_SEMIBOLD, 25},
    [UI_FONT_TITLE] = {"Bahnschrift Bold", "Segoe UI Black", FW_BOLD, 50},
    [UI_FONT_CAT] = {"Bahnschrift Bold", "Segoe UI Black", FW_BOLD, 38, 1},
    [UI_FONT_HUGE] = {"Bahnschrift Bold", "Segoe UI Black", FW_BOLD, 96, 1},
    [UI_FONT_ICON] = {"Segoe UI Symbol", "Segoe UI", FW_NORMAL, 28},
};

static Glyph *glyph_for(Font *f, int cp) {
    if (cp >= 32 && cp < 127) return &f->g[cp];
    for (int i = 0; i < f->nextra; i++) if (f->extra_cp[i] == cp) return &f->g[128 + i];
    return &f->g['?'];
}

static int build_atlas(float scale) {
    const int AW = 2048, AH = 2048;
    uint8_t *pix = calloc((size_t)AW * AH, 1);
    HDC dc = CreateCompatibleDC(NULL);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = 256; bi.bmiHeader.biHeight = -256; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void *bits = NULL;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HGDIOBJ oldbmp = SelectObject(dc, bmp);
    SetTextColor(dc, RGB(255, 255, 255));
    SetBkColor(dc, RGB(0, 0, 0));
    SetBkMode(dc, OPAQUE);
    int pen_x = 1, pen_y = 1, row_h = 0;
    for (int fi = 0; fi < UI_FONT_COUNT; fi++) {
        Font *f = &g_fonts[fi];
        memset(f, 0, sizeof *f);
        int px = (int)lroundf(k_font_spec[fi].size * scale);
        if (px < 8) px = 8;
        const DWORD it = (DWORD)k_font_spec[fi].italic;
        HFONT font = CreateFontA(-px, 0, 0, 0, k_font_spec[fi].weight, it, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, k_font_spec[fi].face);
        HGDIOBJ oldf = SelectObject(dc, font);
        char got[64] = {0};
        GetTextFaceA(dc, sizeof got, got);
        if (_stricmp(got, k_font_spec[fi].face) != 0) {         /* not installed: fall back */
            SelectObject(dc, oldf);
            DeleteObject(font);
            font = CreateFontA(-px, 0, 0, 0, k_font_spec[fi].weight, it, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
                               CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, k_font_spec[fi].fallback);
            oldf = SelectObject(dc, font);
        }
        TEXTMETRICA tm;
        GetTextMetricsA(dc, &tm);
        f->line_h = (float)tm.tmHeight;
        f->ascent = (float)tm.tmAscent;
        f->nextra = (int)(sizeof k_extra / sizeof k_extra[0]);
        for (int i = 0; i < f->nextra; i++) f->extra_cp[i] = k_extra[i];
        int total = 95 + f->nextra;
        for (int gi = 0; gi < total; gi++) {
            int cp = gi < 95 ? 32 + gi : k_extra[gi - 95];
            Glyph *g = gi < 95 ? &f->g[cp] : &f->g[128 + (gi - 95)];
            WCHAR wc = (WCHAR)cp;
            ABC abc;
            if (!GetCharABCWidthsW(dc, (UINT)cp, (UINT)cp, &abc)) { SIZE sz; GetTextExtentPoint32W(dc, &wc, 1, &sz); abc.abcA = 0; abc.abcB = (UINT)sz.cx; abc.abcC = 0; }
            int pad = 2, left = abc.abcA < 0 ? -abc.abcA : 0;
            int cw = left + (int)abc.abcB + (abc.abcA > 0 ? abc.abcA : 0) + 2 * pad + (it ? tm.tmHeight / 5 : 0), ch = tm.tmHeight;
            if (cw > 250) cw = 250;
            memset(bits, 0, 256 * 256 * 4);
            TextOutW(dc, pad + left, 0, &wc, 1);
            GdiFlush();
            if (pen_x + cw >= AW) { pen_x = 1; pen_y += row_h + 1; row_h = 0; }
            if (pen_y + ch >= AH) break;
            for (int y = 0; y < ch && y < 256; y++)
                for (int x = 0; x < cw; x++)
                    pix[(size_t)(pen_y + y) * AW + pen_x + x] = ((uint8_t *)bits)[(y * 256 + x) * 4 + 1];
            g->u0 = (float)pen_x / AW; g->v0 = (float)pen_y / AH;
            g->u1 = (float)(pen_x + cw) / AW; g->v1 = (float)(pen_y + ch) / AH;
            g->w = (float)cw; g->h = (float)ch;
            g->xoff = (float)(-pad - left);
            g->adv = (float)(abc.abcA + (int)abc.abcB + abc.abcC);
            pen_x += cw + 1;
            if (ch > row_h) row_h = ch;
        }
        SelectObject(dc, oldf);
        DeleteObject(font);
    }
    SelectObject(dc, oldbmp);
    DeleteObject(bmp);
    DeleteDC(dc);

    if (atlas_srv) { ID3D11ShaderResourceView_Release(atlas_srv); atlas_srv = NULL; }
    if (atlas_tex) { ID3D11Texture2D_Release(atlas_tex); atlas_tex = NULL; }
    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof td);
    td.Width = AW; td.Height = AH; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd = {pix, AW, 0};
    HRESULT hr = ID3D11Device_CreateTexture2D(d3d_dev(), &td, &sd, &atlas_tex);
    free(pix);
    if (FAILED(hr)) return 0;
    ID3D11Device_CreateShaderResourceView(d3d_dev(), (ID3D11Resource *)atlas_tex, NULL, &atlas_srv);
    g_font_scale = scale;
    return atlas_srv != NULL;
}

/* ---------------------------------------------------------------- draw list */
static UVtx *uv_list;
static int uv_n, uv_cap;
static float g_scale, g_ox, g_oy;        /* virtual -> pixels */

static UVtx *push(int n) {
    if (uv_n + n > uv_cap) { uv_cap = (uv_n + n) * 2; uv_list = realloc(uv_list, sizeof(UVtx) * (size_t)uv_cap); }
    UVtx *v = &uv_list[uv_n];
    uv_n += n;
    return v;
}

static uint32_t rgba_to_abgr(uint32_t c) {     /* 0xRRGGBBAA -> bytes R,G,B,A in memory (R8G8B8A8) */
    return ((c >> 24) & 0xFF) | (((c >> 16) & 0xFF) << 8) | (((c >> 8) & 0xFF) << 16) | ((c & 0xFF) << 24);
}

void uip_rect(float x, float y, float w, float h, float radius, uint32_t top, uint32_t bottom,
              float border, uint32_t border_col, float feather) {
    if (w <= 0 || h <= 0) return;
    float s = g_scale;
    float X = g_ox + x * s, Y = g_oy + y * s, Wp = w * s, Hp = h * s;
    float R = radius * s, B = border * s, F = feather * s;
    if (R > Wp / 2) R = Wp / 2;
    if (R > Hp / 2) R = Hp / 2;
    float grow = F + 1.5f;
    float cx = X + Wp / 2, cy = Y + Hp / 2;
    float xs[2] = {X - grow, X + Wp + grow}, ys[2] = {Y - grow, Y + Hp + grow};
    uint32_t ct = rgba_to_abgr(top), cb = rgba_to_abgr(bottom), bc = rgba_to_abgr(border_col);
    int idx[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
    UVtx *v = push(6);
    for (int k = 0; k < 6; k++) {
        UVtx *q = &v[k];
        q->x = xs[idx[k][0]]; q->y = ys[idx[k][1]];
        q->u = q->v = 0;
        q->col = idx[k][1] ? cb : ct;
        q->lx = q->x - cx; q->ly = q->y - cy;
        q->hx = Wp / 2; q->hy = Hp / 2;
        q->radius = R; q->border = B; q->feather = F; q->mode = 0;
        q->bcol = bc;
    }
}

/* A parallelogram: the shape's distance is measured in "unslanted" coordinates (x moved back by the slant at
 * that height), which are still linear across the quad, so the shader needs nothing new. */
void uip_skew(float x, float y, float w, float h, float skew, uint32_t top, uint32_t bottom, float border,
              uint32_t border_col, float feather) {
    if (w <= 0 || h <= 0) return;
    const float s = g_scale;
    const float X = g_ox + x * s, Y = g_oy + y * s, Wp = w * s, Hp = h * s, B = border * s, F = feather * s;
    const float k = skew / h;                          /* x moved right per unit up */
    const float grow = F + 1.5f, cx = X + Wp / 2, cy = Y + Hp / 2;
    const float ys[2] = {Y - grow, Y + Hp + grow};
    const uint32_t ct = rgba_to_abgr(top), cb = rgba_to_abgr(bottom), bc = rgba_to_abgr(border_col);
    int idx[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
    UVtx *v = push(6);
    for (int n = 0; n < 6; n++) {
        UVtx *q = &v[n];
        const int xi = idx[n][0], yi = idx[n][1];
        q->y = ys[yi];
        const float shift = k * (cy - q->y);           /* this height's slant */
        q->x = (xi ? X + Wp + grow * 1.5f : X - grow * 1.5f) + shift;
        q->u = q->v = 0;
        q->col = yi ? cb : ct;
        q->lx = q->x - shift - cx; q->ly = q->y - cy;
        q->hx = Wp / 2; q->hy = Hp / 2;
        q->radius = 0; q->border = B; q->feather = F; q->mode = 0;
        q->bcol = bc;
    }
}

static void rect_common(float x, float y, float w, float h, float radius, uint32_t c00, uint32_t c10,
                        uint32_t c01, uint32_t c11, float mode, float u0, float v0, float u1, float v1) {
    float s = g_scale;
    float X = g_ox + x * s, Y = g_oy + y * s, Wp = w * s, Hp = h * s, R = radius * s;
    if (R > Wp / 2) R = Wp / 2;
    if (R > Hp / 2) R = Hp / 2;
    float cx = X + Wp / 2, cy = Y + Hp / 2;
    float xs[2] = {X - 1.5f, X + Wp + 1.5f}, ys[2] = {Y - 1.5f, Y + Hp + 1.5f};
    float us[2] = {u0, u1}, vs[2] = {v0, v1};
    uint32_t cols[2][2] = {{rgba_to_abgr(c00), rgba_to_abgr(c01)}, {rgba_to_abgr(c10), rgba_to_abgr(c11)}};
    int idx[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
    UVtx *v = push(6);
    for (int k = 0; k < 6; k++) {
        UVtx *q = &v[k];
        memset(q, 0, sizeof *q);
        q->x = xs[idx[k][0]]; q->y = ys[idx[k][1]];
        q->u = us[idx[k][0]]; q->v = vs[idx[k][1]];
        q->col = cols[idx[k][0]][idx[k][1]];
        q->lx = q->x - cx; q->ly = q->y - cy;
        q->hx = Wp / 2; q->hy = Hp / 2;
        q->radius = R; q->mode = mode;
    }
}

void uip_rect_hgrad(float x, float y, float w, float h, float radius, uint32_t left, uint32_t right) {
    if (w > 0 && h > 0) rect_common(x, y, w, h, radius, left, right, left, right, 0, 0, 0, 0, 0);
}

/* ---- the menu's pictures ----
 * Three kinds (settings menu_pictures picks which are used): the fighters' portraits from the game's own files
 * (SEL2/PS_xx.TIM in the ROM's file table, read when the menu first opens), the fan art (fanart\*.png, Blair Dame
 * by evatge1984: whole pictures with their own background, drawn as a dark drawing so the background vanishes into
 * the strip), and the original menu art (menu_art.png / .jpg next to the game). A different one each time the menu
 * opens. */
#include <wincodec.h>
#include "../core/hw.h"
#include "../ui/settings.h"
/* Each picture has its own framing, chosen by eye (menu art framing, 2026-12-04): the point where the face is
 * (fx, fy: 0-1 across and down the picture) and how tall it is drawn (zoom: times the screen's height). The face goes
 * at the same place in the strip for every picture. Small pictures are never blown up past ART_MAX_ZOOM times their
 * own pixels (at 1080 lines), so they don't turn blocky. */
typedef struct { ID3D11Texture2D *tex; ID3D11ShaderResourceView *srv; int w, h, kind; float fx, fy, zoom; char name[40]; } ArtTex;
#define ART_MAX_ZOOM 2.4f
typedef struct { const char *name; float fx, fy, zoom; } ArtFrame;
static const ArtFrame k_frames[] = {
    /* the select screen's portraits (256x240): zoom 1.0 is as big as ART_MAX_ZOOM allows */
    {"PS_00", 0.47f, 0.23f, 1.0f}, {"PS_01", 0.31f, 0.29f, 1.0f}, {"PS_02", 0.58f, 0.29f, 1.0f}, {"PS_03", 0.52f, 0.25f, 1.0f},
    {"PS_04", 0.39f, 0.33f, 1.0f}, {"PS_05", 0.29f, 0.37f, 1.0f}, {"PS_06", 0.38f, 0.25f, 1.0f}, {"PS_07", 0.40f, 0.44f, 1.0f},
    {"PS_08", 0.29f, 0.27f, 1.0f}, {"PS_09", 0.64f, 0.31f, 1.0f}, {"PS_0A", 0.38f, 0.33f, 1.0f}, {"PS_0B", 0.50f, 0.27f, 1.0f},
    {"PS_0C", 0.51f, 0.33f, 1.0f}, {"PS_11", 0.48f, 0.29f, 1.0f}, {"PS_12", 0.34f, 0.29f, 1.0f}, {"PS_13", 0.40f, 0.27f, 1.0f},
    /* the fan art (900x1600, Blair standing or sitting) and the original menu picture (2000x1635) */
    {"blair1", 0.53f, 0.13f, 1.05f}, {"blair2", 0.54f, 0.12f, 1.05f}, {"blair3", 0.66f, 0.15f, 1.05f},
    {"menu_art", 0.48f, 0.25f, 1.0f},
};
static void art_frame(ArtTex *a) {
    a->fx = 0.5f; a->fy = 0.2f; a->zoom = 1.0f;          /* (a picture not in the table: the top middle) */
    for (unsigned i = 0; i < sizeof k_frames / sizeof k_frames[0]; i++)
        if (!_stricmp(k_frames[i].name, a->name)) { a->fx = k_frames[i].fx; a->fy = k_frames[i].fy; a->zoom = k_frames[i].zoom; }
}
enum { ART_GAME, ART_FAN, ART_ORIGINAL };
#define MAX_ART 40
static ArtTex arts[MAX_ART];
static int n_arts, art_tried, art_cur = -1, art_for = -1;
static ID3D11ShaderResourceView *art_srv;      /* the one being shown */
static int art_w, art_h, art_kind;
static float art_fx, art_fy, art_zoom;
static int art_bag[MAX_ART], n_bag;           /* shuffled order still to show */
static const GUID k_CLSID_WICImagingFactory = {0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
static const GUID k_IID_IWICImagingFactory = {0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}};
static const GUID k_GUID_WICPixelFormat32bppPBGRA = {0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x10}};

static void add_art(const void *px, int w, int h, int kind, const char *name) {   /* premultiplied BGRA */
    if (n_arts >= MAX_ART) return;
    ArtTex a = {NULL, NULL, w, h, kind, 0, 0, 0, ""};
    snprintf(a.name, sizeof a.name, "%s", name);
    art_frame(&a);
    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof td);
    td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd = {px, (UINT)w * 4, 0};
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(d3d_dev(), &td, &sd, &a.tex)) &&
        SUCCEEDED(ID3D11Device_CreateShaderResourceView(d3d_dev(), (ID3D11Resource *)a.tex, NULL, &a.srv)))
        arts[n_arts++] = a;
    else if (a.tex) ID3D11Texture2D_Release(a.tex);
}

static int load_picture(IWICImagingFactory *wic, const wchar_t *name, int kind) {
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICFormatConverter *conv = NULL;
    int ok = 0;
    if (FAILED(IWICImagingFactory_CreateDecoderFromFilename(wic, name, NULL, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)))
        return 0;
    UINT w = 0, h = 0;
    if (SUCCEEDED(IWICBitmapDecoder_GetFrame(dec, 0, &frame)) &&
        SUCCEEDED(IWICImagingFactory_CreateFormatConverter(wic, &conv)) &&
        SUCCEEDED(IWICFormatConverter_Initialize(conv, (IWICBitmapSource *)frame, &k_GUID_WICPixelFormat32bppPBGRA,
                                                 WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom)) &&
        SUCCEEDED(IWICFormatConverter_GetSize(conv, &w, &h)) && w > 0 && h > 0 && w <= 8192 && h <= 8192) {
        uint8_t *px = malloc((size_t)w * h * 4);
        if (px && SUCCEEDED(IWICFormatConverter_CopyPixels(conv, NULL, w * 4, w * h * 4, px))) {
            int before = n_arts;
            char nm[40];          /* the file's name without its folder and extension: the framing table's key */
            const wchar_t *b = wcsrchr(name, L'\\');
            WideCharToMultiByte(CP_UTF8, 0, b ? b + 1 : name, -1, nm, sizeof nm, NULL, NULL);
            nm[sizeof nm - 1] = 0;
            char *dot = strrchr(nm, '.');
            if (dot) *dot = 0;
            add_art(px, (int)w, (int)h, kind, nm);
            ok = n_arts > before;
            if (ok) rt_log("ui: menu picture %ls (%ux%u)", name, w, h);
        }
        free(px);
    }
    if (conv) IWICFormatConverter_Release(conv);
    if (frame) IWICBitmapFrameDecode_Release(frame);
    IWICBitmapDecoder_Release(dec);
    return ok;
}

/* a file from the game's ROM file table (32-byte entries at prg ROM + 0x180000: name[24], offset, size; an offset
 * with the top bit set is in the prg ROM, otherwise in the banked ROM) */
static const uint8_t *rom_file(const char *want, uint32_t *size) {
    if (!g_prg_rom) return NULL;
    for (uint32_t o = 0x180000; o + 32 <= 0x400000; o += 32) {
        const char *name = (const char *)g_prg_rom + o;
        if ((unsigned char)name[0] < 0x20 || (unsigned char)name[0] >= 0x7F) break;
        uint32_t off, sz;
        memcpy(&off, g_prg_rom + o + 24, 4);
        memcpy(&sz, g_prg_rom + o + 28, 4);
        if (strncmp(name, want, 24)) continue;
        *size = sz;
        if (off & 0x80000000u) { off &= 0x7FFFFFFFu; return off + sz <= 0x400000u ? g_prg_rom + off : NULL; }
        return g_banked_rom && off + sz <= g_banked_size ? g_banked_rom + off : NULL;
    }
    return NULL;
}

/* An 8-bit TIM (the select screen's portraits: 256 colours, colour 0x0000 see-through) -> premultiplied BGRA */
static uint8_t *decode_tim8(const uint8_t *d, uint32_t n, int *w, int *h) {
    if (n < 20) return NULL;
    uint32_t flags, clut_len;
    memcpy(&flags, d + 4, 4);
    if ((flags & 3) != 1 || !(flags & 8)) return NULL;
    memcpy(&clut_len, d + 8, 4);
    const uint8_t *clut = d + 20;
    uint32_t pos = 8 + clut_len;
    if (pos + 12 > n) return NULL;
    uint16_t w16, hh;
    memcpy(&w16, d + pos + 8, 2);
    memcpy(&hh, d + pos + 10, 2);
    int W = w16 * 2, H = hh;
    const uint8_t *px = d + pos + 12;
    if (pos + 12 + (uint32_t)W * H > n || !W || !H) return NULL;
    uint8_t *out = malloc((size_t)W * H * 4);
    if (!out) return NULL;
    for (int i = 0; i < W * H; i++) {
        uint16_t c;
        memcpy(&c, clut + px[i] * 2, 2);
        uint8_t *o = out + (size_t)i * 4;
        if (!c) { o[0] = o[1] = o[2] = o[3] = 0; continue; }
        int r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
        o[0] = (uint8_t)(b << 3 | b >> 2); o[1] = (uint8_t)(g << 3 | g >> 2); o[2] = (uint8_t)(r << 3 | r >> 2); o[3] = 255;
    }
    *w = W; *h = H;
    return out;
}

static void load_game_art(void) {
    /* the fighters (0D-10 are emblems, not people) */
    static const int ids[] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x11, 0x12, 0x13};
    int before = n_arts;
    for (unsigned i = 0; i < sizeof ids / sizeof ids[0]; i++) {
        char name[24];
        snprintf(name, sizeof name, "SEL2/PS_%02X.TIM", ids[i]);
        uint32_t n = 0;
        const uint8_t *f = rom_file(name, &n);
        int w = 0, h = 0;
        uint8_t *px = f ? decode_tim8(f, n, &w, &h) : NULL;
        char nm[16];
        snprintf(nm, sizeof nm, "PS_%02X", ids[i]);
        if (px) add_art(px, w, h, ART_GAME, nm);
        free(px);
    }
    rt_log("ui: menu pictures: %d fighter portraits from the game", n_arts - before);
}

static void load_art(void) {
    art_tried = 1;
    int want = g_settings.menu_pictures;
    art_for = want;
    if (want == PICTURES_GAME || want == PICTURES_MIXED) load_game_art();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IWICImagingFactory *wic = NULL;
    if (SUCCEEDED(CoCreateInstance(&k_CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &k_IID_IWICImagingFactory, (void **)&wic))) {
        if (want == PICTURES_FAN || want == PICTURES_MIXED) {
            WIN32_FIND_DATAW fd;
            HANDLE hf = FindFirstFileW(L"fanart\\*", &fd);
            if (hf != INVALID_HANDLE_VALUE) {
                do {
                    const wchar_t *e = wcsrchr(fd.cFileName, L'.');
                    if (!e || (_wcsicmp(e, L".png") && _wcsicmp(e, L".jpg") && _wcsicmp(e, L".jpeg"))) continue;
                    wchar_t path[MAX_PATH];
                    _snwprintf(path, MAX_PATH, L"fanart\\%ls", fd.cFileName);
                    path[MAX_PATH - 1] = 0;
                    load_picture(wic, path, ART_FAN);
                } while (FindNextFileW(hf, &fd));
                FindClose(hf);
            }
        }
        if (want == PICTURES_ORIGINAL || want == PICTURES_MIXED) {
            static const wchar_t *names[] = {L"menu_art.png", L"menu_art.jpg", L"menu_art.jpeg"};
            for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) if (load_picture(wic, names[i], ART_ORIGINAL)) break;
        }
        IWICImagingFactory_Release(wic);
    }
    if (!n_arts && want != PICTURES_GAME) load_game_art();     /* the chosen ones are missing: the fighters */
    if (art_cur >= n_arts) art_cur = -1;
    n_bag = 0;
    uip_art_next();
}

static void free_art(void) {
    for (int i = 0; i < n_arts; i++) {
        if (arts[i].srv) ID3D11ShaderResourceView_Release(arts[i].srv);
        if (arts[i].tex) ID3D11Texture2D_Release(arts[i].tex);
    }
    n_arts = 0;
    n_bag = 0;
    art_srv = NULL;
    art_tried = 0;
}

void uip_art_next(void) {
    if (art_tried && art_for != g_settings.menu_pictures) { free_art(); art_cur = -1; }   /* the setting changed */
    if (!art_tried) { if (d3d_dev()) load_art(); return; }
    if (!n_arts) return;
    if (!n_bag) {           /* a new shuffled round, never starting with the one just shown */
        for (int i = 0; i < n_arts; i++) art_bag[n_bag++] = i;
        for (int i = n_bag - 1; i > 0; i--) { int j = rand() % (i + 1), t = art_bag[i]; art_bag[i] = art_bag[j]; art_bag[j] = t; }
        if (n_bag > 1 && art_bag[n_bag - 1] == art_cur) { int t = art_bag[0]; art_bag[0] = art_bag[n_bag - 1]; art_bag[n_bag - 1] = t; }
    }
    art_cur = art_bag[--n_bag];
    art_srv = arts[art_cur].srv; art_w = arts[art_cur].w; art_h = arts[art_cur].h; art_kind = arts[art_cur].kind;
    art_fx = arts[art_cur].fx; art_fy = arts[art_cur].fy; art_zoom = arts[art_cur].zoom;
}
/* (tests: the contact sheet of every picture) */
int uip_art_count(void) { if (!art_tried && d3d_dev()) load_art(); return n_arts; }
const char *uip_art_pick(int i) {
    if (i < 0 || i >= n_arts) return "";
    art_cur = i;
    art_srv = arts[i].srv; art_w = arts[i].w; art_h = arts[i].h; art_kind = arts[i].kind;
    art_fx = arts[i].fx; art_fy = arts[i].fy; art_zoom = arts[i].zoom;
    return arts[i].name;
}

int uip_art_available(void) {
    if (!art_tried && d3d_dev()) load_art();
    return art_srv != NULL;
}

void uip_art_toned(float x, float y, float h, float alpha, uint32_t dark, uint32_t light,
                   float cx, float cy, float cw, float ch, float cskew) {
    if (!art_srv || h <= 0 || cw <= 0 || ch <= 0) return;
    /* the picture's own framing: its face at (x, y), its height zoom x the screen's (h), at most ART_MAX_ZOOM times
     * its own pixels at 1080 lines */
    float ph = h * art_zoom;
    const float most = (float)art_h * ART_MAX_ZOOM * (h / 1080.0f);
    if (ph > most) ph = most;
    const float pw = ph * (float)art_w / (float)art_h, s = g_scale;
    const float X0 = x - art_fx * pw, Y0 = y - art_fy * ph, X1 = X0 + pw, Y1 = Y0 + ph;
    /* the cut-off shape, in pixels: distances are measured as for uip_skew (the art modes use the same shape test) */
    const float CX = g_ox + (cx + cw / 2) * s, CY = g_oy + (cy + ch / 2) * s, HX = cw * s / 2, HY = ch * s / 2;
    const float k = cskew / ch;
    /* see-through towards the shape's left end and its bottom, wherever the picture sits (the same for every
     * picture), and softly at the picture's own edges, so a small one's background never shows as a box */
    const float fl0 = cx + cw * 0.40f, fl1 = fl0 + h * 0.30f;     /* shape, left: 0 at fl0, full at fl1 */
    const float fb0 = cy + ch * 0.80f, fb1 = cy + ch;            /* shape, bottom: full at fb0, 0 at fb1 */
    const float el = pw * 0.25f, er = pw * 0.12f, et = ph * 0.10f, eb = ph * 0.25f;   /* the picture's edges */
#define CLAMPF(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
    /* the grid's breaks: wherever any fade starts or ends, so each piece is near enough straight */
    float xs[8] = {X0, X0 + el, X1 - er, CLAMPF(fl0, X0, X1), CLAMPF(fl1, X0, X1), X1}, ys[8] = {Y0, Y0 + et, Y1 - eb,
        CLAMPF(fb0, Y0, Y1), CLAMPF(fb1, Y0, Y1), Y1};
    int nx = 6, ny = 6;
    for (int i = 1; i < nx; i++) for (int j = i; j > 0 && xs[j] < xs[j - 1]; j--) { float t = xs[j]; xs[j] = xs[j - 1]; xs[j - 1] = t; }
    for (int i = 1; i < ny; i++) for (int j = i; j > 0 && ys[j] < ys[j - 1]; j--) { float t = ys[j]; ys[j] = ys[j - 1]; ys[j - 1] = t; }
    /* the fan art is a dark drawing on the strip (shader mode 5: only `dark` is used) */
    const int ink = art_kind == ART_FAN;
    const uint32_t dk = rgba_to_abgr(dark | 0xFFu), lt = rgba_to_abgr(light | 0xFFu);
    static const int idx[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
    for (int i = 0; i + 1 < nx; i++)
        for (int j = 0; j + 1 < ny; j++) {
            if (xs[i + 1] - xs[i] < 0.01f || ys[j + 1] - ys[j] < 0.01f) continue;
            UVtx *v = push(6);
            for (int n = 0; n < 6; n++) {
                UVtx *q = &v[n];
                const float vx = xs[i + idx[n][0]], vy = ys[j + idx[n][1]];
                q->x = g_ox + vx * s; q->y = g_oy + vy * s;
                q->u = (vx - X0) / pw; q->v = (vy - Y0) / ph;
                const float ax = CLAMPF((vx - fl0) / (fl1 - fl0), 0.0f, 1.0f) * CLAMPF((vx - X0) / el, 0.0f, 1.0f)
                               * CLAMPF((X1 - vx) / er, 0.0f, 1.0f);
                const float ay = CLAMPF((fb1 - vy) / (fb1 - fb0), 0.0f, 1.0f) * CLAMPF((vy - Y0) / et, 0.0f, 1.0f)
                               * CLAMPF((Y1 - vy) / eb, 0.0f, 1.0f);
                const uint32_t al = (uint32_t)(alpha * (ink ? 1.8f : 1.0f) * ax * ay * 255.0f + 0.5f);
                q->col = (dk & 0x00FFFFFFu) | ((al > 255 ? 255 : al) << 24);
                q->bcol = lt;
                q->lx = q->x - k * (CY - q->y) - CX; q->ly = q->y - CY;
                q->hx = HX; q->hy = HY;
                q->radius = 0; q->border = 0; q->feather = 0; q->mode = ink ? 5.0f : 4.0f;
            }
        }
#undef CLAMPF
}

/* ---- the screen filter's preview card ----
 * An upright picture (made by video_d3d11.c at exactly the card's size in pixels, last frame's) cut off along the
 * card's slanted outline, as uip_art_toned is (mode 6: the same shape test, the picture as it is). */
static int g_prev_w, g_prev_h, g_prev_drawn_w, g_prev_drawn_h;
ID3D11ShaderResourceView *d3d_preview_srv(void);
void uip_preview(float x, float y, float w, float h, float skew, float alpha) {
    if (w <= 0 || h <= 0) return;
    const float s = g_scale;
    const float X0 = g_ox + (x - fabsf(skew) / 2) * s, X1 = g_ox + (x + w + fabsf(skew) / 2) * s;
    const float Y0 = g_oy + y * s, Y1 = g_oy + (y + h) * s;
    g_prev_drawn_w = (int)(X1 - X0 + 0.5f); g_prev_drawn_h = (int)(Y1 - Y0 + 0.5f);
    const float CX = g_ox + (x + w / 2) * s, CY = g_oy + (y + h / 2) * s, HX = w * s / 2, HY = h * s / 2, k = skew / h;
    const uint32_t c = rgba_to_abgr(0xFFFFFF00u | (uint32_t)(alpha * 255.0f + 0.5f));
    const float xs[2] = {X0 - 1.5f, X1 + 1.5f}, ys[2] = {Y0 - 1.5f, Y1 + 1.5f};
    static const int idx[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
    UVtx *v = push(6);
    for (int n = 0; n < 6; n++) {
        UVtx *q = &v[n];
        memset(q, 0, sizeof *q);
        q->x = xs[idx[n][0]]; q->y = ys[idx[n][1]];
        q->u = (q->x - X0) / (X1 - X0); q->v = (q->y - Y0) / (Y1 - Y0);
        q->col = c;
        q->lx = q->x - k * (CY - q->y) - CX; q->ly = q->y - CY;
        q->hx = HX; q->hy = HY;
        q->mode = 6;
    }
}
void ui_d3d_preview_size(int *w, int *h) { *w = g_prev_w; *h = g_prev_h; }

/* ---- save state pictures ----
 * One texture holds them all (UI_THUMB_CELLS cells of UI_THUMB_W x UI_THUMB_H, 3 across), kept on the CPU as well
 * so a device reset only has to upload it again. */
#define THUMB_ATLAS_W (UI_THUMB_W * 3)
#define THUMB_ATLAS_H (UI_THUMB_H * 3)
static uint8_t thumb_px[THUMB_ATLAS_W * THUMB_ATLAS_H * 4];
static int thumb_w[UI_THUMB_CELLS], thumb_h[UI_THUMB_CELLS], thumb_shape[UI_THUMB_CELLS], thumb_dirty = 1;
static ID3D11Texture2D *thumb_tex;
static ID3D11ShaderResourceView *thumb_srv;

void uip_thumb_set(int cell, const uint32_t *pixels, int w, int h, int shape_x1000) {
    if (cell < 0 || cell >= UI_THUMB_CELLS) return;
    thumb_shape[cell] = shape_x1000 > 0 ? shape_x1000 : 1333;
    if (!pixels || w <= 0 || h <= 0) { thumb_w[cell] = thumb_h[cell] = 0; return; }
    /* shrink each way to fit the cell (each output pixel the average of its box). Not keeping the pixel count's
     * shape: the game's pixels aren't square, and the menu draws its pictures 4:3. */
    int tw = w < UI_THUMB_W ? w : UI_THUMB_W, th = h < UI_THUMB_H ? h : UI_THUMB_H;
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;
    const int cx = (cell % 3) * UI_THUMB_W, cy = (cell / 3) * UI_THUMB_H;
    for (int y = 0; y < th; y++) {
        int y0 = y * h / th, y1 = (y + 1) * h / th;
        if (y1 <= y0) y1 = y0 + 1;
        uint8_t *d = &thumb_px[((size_t)(cy + y) * THUMB_ATLAS_W + cx) * 4];
        for (int x = 0; x < tw; x++) {
            int x0 = x * w / tw, x1 = (x + 1) * w / tw;
            if (x1 <= x0) x1 = x0 + 1;
            uint32_t sr = 0, sg = 0, sb = 0, n = 0;
            for (int yy = y0; yy < y1; yy++)
                for (int xx = x0; xx < x1; xx++) {
                    uint32_t c = pixels[(size_t)yy * w + xx];
                    sr += (c >> 16) & 255; sg += (c >> 8) & 255; sb += c & 255; n++;
                }
            d[x * 4] = (uint8_t)(sb / n); d[x * 4 + 1] = (uint8_t)(sg / n); d[x * 4 + 2] = (uint8_t)(sr / n); d[x * 4 + 3] = 255;
        }
    }
    thumb_w[cell] = tw; thumb_h[cell] = th;
    thumb_dirty = 1;
}

int uip_thumb_aspect_x1000(int cell) {
    return cell >= 0 && cell < UI_THUMB_CELLS && thumb_h[cell] ? thumb_w[cell] * 1000 / thumb_h[cell] : 0;
}

int uip_thumb_shape_x1000(int cell) {
    return cell >= 0 && cell < UI_THUMB_CELLS && thumb_shape[cell] ? thumb_shape[cell] : 1333;
}

void uip_thumb(int cell, float x, float y, float w, float h, float radius, float alpha) {
    if (cell < 0 || cell >= UI_THUMB_CELLS || !thumb_w[cell] || w <= 0 || h <= 0) return;
    const uint32_t c = 0xFFFFFF00u | (uint32_t)(alpha * 255.0f + 0.5f);
    /* (half a texel in from the cell's edges, so the linear filter doesn't pick up the next cell) */
    const float u0 = ((cell % 3) * UI_THUMB_W + 0.5f) / THUMB_ATLAS_W, v0 = ((cell / 3) * UI_THUMB_H + 0.5f) / THUMB_ATLAS_H;
    const float u1 = u0 + (thumb_w[cell] - 1.0f) / THUMB_ATLAS_W, v1 = v0 + (thumb_h[cell] - 1.0f) / THUMB_ATLAS_H;
    rect_common(x, y, w, h, radius, c, c, c, c, 3, u0, v0, u1, v1);
}

static void thumb_upload(void) {
    if (!thumb_tex) {
        D3D11_TEXTURE2D_DESC td;
        memset(&td, 0, sizeof td);
        td.Width = THUMB_ATLAS_W; td.Height = THUMB_ATLAS_H; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(d3d_dev(), &td, NULL, &thumb_tex))) { thumb_tex = NULL; return; }
        if (FAILED(ID3D11Device_CreateShaderResourceView(d3d_dev(), (ID3D11Resource *)thumb_tex, NULL, &thumb_srv))) {
            ID3D11Texture2D_Release(thumb_tex); thumb_tex = NULL; thumb_srv = NULL; return;
        }
        thumb_dirty = 1;
    }
    if (thumb_dirty) {
        ID3D11DeviceContext_UpdateSubresource(d3d_ctx(), (ID3D11Resource *)thumb_tex, 0, NULL, thumb_px, THUMB_ATLAS_W * 4, 0);
        thumb_dirty = 0;
    }
}

static int utf8_next(const char **p) {
    /* never steps past the terminating zero, even in a sequence cut short (a name truncated mid-character) */
    const unsigned char *s = (const unsigned char *)*p;
    int c = *s++, more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (more) c &= more == 3 ? 7 : more == 2 ? 15 : 31;
    for (; more > 0; more--) {
        if ((*s & 0xC0) != 0x80) { c = '?'; break; }
        c = (c << 6) | (*s++ & 63);
    }
    *p = (const char *)s;
    return c;
}

float uip_text_w(int font, const char *s) {
    Font *f = &g_fonts[font];
    float w = 0;
    while (*s) w += glyph_for(f, utf8_next(&s))->adv;
    return w / g_font_scale;
}

float uip_line_h(int font) { return g_fonts[font].line_h / g_font_scale; }

void uip_text(float x, float y, int font, uint32_t col, const char *s) {
    Font *f = &g_fonts[font];
    float px = floorf(g_ox + x * g_scale + 0.5f), py = floorf(g_oy + y * g_scale + 0.5f);
    uint32_t c = rgba_to_abgr(col);
    while (*s) {
        Glyph *g = glyph_for(f, utf8_next(&s));
        if (g->w > 0) {
            float x0 = px + g->xoff, y0 = py, x1 = x0 + g->w, y1 = y0 + g->h;
            float xs[2] = {x0, x1}, ys[2] = {y0, y1}, us[2] = {g->u0, g->u1}, vs[2] = {g->v0, g->v1};
            int idx[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
            UVtx *v = push(6);
            for (int k = 0; k < 6; k++) {
                memset(&v[k], 0, sizeof v[k]);
                v[k].x = xs[idx[k][0]]; v[k].y = ys[idx[k][1]];
                v[k].u = us[idx[k][0]]; v[k].v = vs[idx[k][1]];
                v[k].col = c; v[k].mode = 1;
            }
        }
        px += g->adv;
    }
}

/* ---------------------------------------------------------------- GPU objects */
static ID3D11VertexShader *uvs;
static ID3D11PixelShader *ups;
static ID3D11InputLayout *ulayout;
static ID3D11Buffer *ubuf, *ucb;
static int ubuf_cap;
static ID3D11BlendState *ublend;
static ID3D11SamplerState *usamp;
static int g_ui_failed;
int ui_d3d_failed(void) { return g_ui_failed; }

static const char k_ui_shader[] =
    "cbuffer C : register(b0) { float2 screen; float2 pad; };\n"
    "Texture2D<float> atlas : register(t0); SamplerState s0 : register(s0); Texture2D art : register(t1);\n"
    "Texture2D thumbs : register(t2); Texture2D prev : register(t3);\n"
    "struct VI { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; float2 lp : TEXCOORD1;\n"
    "            float2 hs : TEXCOORD2; float4 prm : TEXCOORD3; float4 bcol : COLOR1; };\n"
    "struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; float2 lp : TEXCOORD1;\n"
    "            nointerpolation float2 hs : TEXCOORD2; nointerpolation float4 prm : TEXCOORD3; nointerpolation float4 bcol : COLOR1; };\n"
    "VO vs(VI i) { VO o; o.pos = float4(i.pos.x / screen.x * 2 - 1, 1 - i.pos.y / screen.y * 2, 0, 1);\n"
    "  o.uv = i.uv; o.col = i.col; o.lp = i.lp; o.hs = i.hs; o.prm = i.prm; o.bcol = i.bcol; return o; }\n"
    "float sdbox(float2 p, float2 b, float r) { float2 q = abs(p) - b + r; return length(max(q, 0)) + min(max(q.x, q.y), 0) - r; }\n"
    "float4 ps(VO i) : SV_Target {\n"
    "  if (i.prm.w > 0.5 && i.prm.w < 1.5) { float a = atlas.Sample(s0, i.uv) * i.col.a; return float4(i.col.rgb * a, a); }\n"
    /* 6: the preview card's picture, cut off outside the slanted shape */
    "  if (i.prm.w > 5.5) { float d6 = sdbox(i.lp, i.hs, 0); float a6 = (1 - smoothstep(-0.7, 0.7, d6)) * i.col.a;\n"
    "    return float4(prev.Sample(s0, i.uv).rgb * a6, a6); }\n"
    /* 4: a picture in two colours (col: its dark parts, bcol: its light parts), cut off outside the slanted shape;
     * 5: a dark drawing (the picture's light background becomes nothing, its darker parts darken towards col) */
    "  if (i.prm.w > 3.5) { float d4 = sdbox(i.lp, i.hs, 0); float cv = 1 - smoothstep(-0.7, 0.7, d4);\n"
    "    float4 t = art.Sample(s0, i.uv); float L = dot(t.rgb / max(t.a, 0.0001), float3(0.299, 0.587, 0.114));\n"
    "    if (i.prm.w > 4.5) { float k = saturate((0.96 - L) * 3.2); float a5 = cv * i.col.a * t.a * k; return float4(i.col.rgb * a5, a5); }\n"
    "    float a4 = cv * i.col.a * t.a; return float4(lerp(i.col.rgb, i.bcol.rgb, saturate(L * 1.15)) * a4, a4); }\n"
    /* 2: art, 3: a save state picture */
    "  if (i.prm.w > 1.5) { float d2 = sdbox(i.lp, i.hs, i.prm.x); float cov = 1 - smoothstep(-0.7, 0.7, d2);\n"
    "    float4 t = i.prm.w > 2.5 ? thumbs.Sample(s0, i.uv) : art.Sample(s0, i.uv); float a = cov * i.col.a; return t * a; }\n"
    "  float d = sdbox(i.lp, i.hs, i.prm.x);\n"
    "  float aa = max(i.prm.z, 0.7);\n"
    "  float cover = 1 - smoothstep(-aa, aa, d);\n"
    "  float4 c = i.col;\n"
    "  if (i.prm.y > 0) {\n"
    "    float bd = abs(d + i.prm.y * 0.5) - i.prm.y * 0.5;\n"
    "    float bm = (1 - smoothstep(-0.7, 0.7, bd)) * i.bcol.a;\n"
    "    c.rgb = lerp(c.rgb * c.a, i.bcol.rgb, bm); c.a = bm + c.a * (1 - bm);\n"
    "    if (c.a > 0) c.rgb /= c.a;\n"
    "  }\n"
    "  float a = c.a * cover; return float4(c.rgb * a, a); }\n";

static int ui_init_gpu(void) {
    ID3D11Device *dev = d3d_dev();
    D3DCompileFn compile = d3d_compiler();
    if (!dev || !compile) return 0;
    ID3DBlob *vb = NULL, *pb = NULL, *err = NULL;
    if (FAILED(compile(k_ui_shader, sizeof k_ui_shader - 1, "ui", NULL, NULL, "vs", "vs_4_0", 0, 0, &vb, &err)) ||
        FAILED(compile(k_ui_shader, sizeof k_ui_shader - 1, "ui", NULL, NULL, "ps", "ps_4_0", 0, 0, &pb, &err))) {
        if (err) { rt_log("ui: shader: %s", (const char *)ID3D10Blob_GetBufferPointer(err)); ID3D10Blob_Release(err); }
        if (vb) ID3D10Blob_Release(vb);
        return 0;
    }
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &uvs);
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &ups);
    D3D11_INPUT_ELEMENT_DESC el[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 52, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    ID3D11Device_CreateInputLayout(dev, el, 7, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), &ulayout);
    ID3D10Blob_Release(vb);
    ID3D10Blob_Release(pb);
    D3D11_BUFFER_DESC bd;
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 16; bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Device_CreateBuffer(dev, &bd, NULL, &ucb);
    D3D11_BLEND_DESC b;
    memset(&b, 0, sizeof b);
    b.RenderTarget[0].BlendEnable = TRUE;
    b.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE; b.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    b.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    b.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; b.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    b.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    b.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ID3D11Device_CreateBlendState(dev, &b, &ublend);
    D3D11_SAMPLER_DESC sm;
    memset(&sm, 0, sizeof sm);
    sm.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sm.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11Device_CreateSamplerState(dev, &sm, &usamp);
    return uvs && ups && ulayout && ucb && ublend && usamp;
}

void ui_d3d_release(void) {
#define REL(p, T) do { if (p) { T##_Release(p); p = NULL; } } while (0)
    REL(uvs, ID3D11VertexShader); REL(ups, ID3D11PixelShader); REL(ulayout, ID3D11InputLayout);
    REL(ubuf, ID3D11Buffer); REL(ucb, ID3D11Buffer); REL(ublend, ID3D11BlendState); REL(usamp, ID3D11SamplerState);
    REL(atlas_srv, ID3D11ShaderResourceView); REL(atlas_tex, ID3D11Texture2D);
    REL(thumb_srv, ID3D11ShaderResourceView); REL(thumb_tex, ID3D11Texture2D);
    free_art();
#undef REL
    ubuf_cap = 0;
    g_font_scale = 0;
}

extern float g_ui_fps;

/* Draw the overlay UI on top of the current render target (the window's back buffer). */
void ui_d3d_render(int w, int h) {
    if (g_ui_failed || w <= 0 || h <= 0) return;
    if (!uvs && !ui_init_gpu()) { g_ui_failed = 1; rt_log("ui: overlay unavailable"); return; }
    float scale = (float)h / 1080.0f;
    if (fabsf(scale - g_font_scale) > 0.001f && !build_atlas(scale)) { g_ui_failed = 1; return; }
    g_scale = scale; g_ox = 0; g_oy = 0;
    uv_n = 0;
    g_prev_drawn_w = g_prev_drawn_h = 0;
    ui_draw((float)w / scale, 1080.0f, g_ui_fps);
    g_prev_w = g_prev_drawn_w; g_prev_h = g_prev_drawn_h;     /* (for the next frame's picture) */
    if (!uv_n) return;
    ID3D11DeviceContext *ctx = d3d_ctx();
    if (uv_n > ubuf_cap) {
        if (ubuf) ID3D11Buffer_Release(ubuf);
        ubuf_cap = uv_n * 2;
        D3D11_BUFFER_DESC bd;
        memset(&bd, 0, sizeof bd);
        bd.ByteWidth = (UINT)(sizeof(UVtx) * (size_t)ubuf_cap); bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(ID3D11Device_CreateBuffer(d3d_dev(), &bd, NULL, &ubuf))) { ubuf = NULL; ubuf_cap = 0; return; }
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)ubuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    memcpy(m.pData, uv_list, sizeof(UVtx) * (size_t)uv_n);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)ubuf, 0);
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)ucb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        float *f = (float *)m.pData;
        f[0] = (float)w; f[1] = (float)h; f[2] = f[3] = 0;
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)ucb, 0);
    }
    D3D11_VIEWPORT vp = {0, 0, (FLOAT)w, (FLOAT)h, 0, 1};
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(ctx, NULL);
    UINT stride = sizeof(UVtx), offset = 0;
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &ubuf, &stride, &offset);
    ID3D11DeviceContext_IASetInputLayout(ctx, ulayout);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, uvs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, ups, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &ucb);
    thumb_upload();
    ID3D11ShaderResourceView *srvs[4] = {atlas_srv, art_srv, thumb_srv, d3d_preview_srv()};
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 4, srvs);
    ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &usamp);
    ID3D11DeviceContext_OMSetBlendState(ctx, ublend, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_Draw(ctx, (UINT)uv_n, 0);
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
    ID3D11ShaderResourceView *none[4] = {NULL, NULL, NULL, NULL};
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 4, none);   /* (the preview's picture is drawn into next frame) */
}
