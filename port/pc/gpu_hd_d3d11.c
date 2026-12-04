/*
 * High-resolution renderer: redraws a recorded frame (core/gpu_hd.c) with Direct3D 11 at an integer
 * multiple of the arcade resolution, then hands the image to the presenter.
 *
 * - Textures are decoded in the pixel shader straight from a copy of the PS1 VRAM (4-bit and 8-bit palette
 *   textures, 15-bit direct), with the texture window, so results match the software renderer texel for texel.
 * - The four PS1 semi-transparency modes map onto D3D blend states. Textured semi-transparent primitives are
 *   drawn in two passes (opaque texels, then translucent texels), because the PS1 decides per texel.
 * - Vertices carry the GTE's unrounded positions and depth, so polygons don't wobble and textures are
 *   perspective-correct (the hardware divides by w). --affine turns the perspective part off.
 */
#include "d3d11_internal.h"
#include "../core/gpu.h"
#include "../core/log.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    float x, y, w;
    float u, v;
    uint8_t r, g, b, a;
    uint16_t tx, ty, cx, cy;
    uint16_t flags, twmask, twoff, pad;
} GVtx;

enum { PASS_ALL = 0, PASS_OPAQUE_TEXELS = 1, PASS_SEMI_TEXELS = 2 };
enum { BLEND_NONE = -1 };

typedef struct {
    int start, count;
    int type;            /* 0 opaque, 1 blended, 2 split (opaque texels then blended texels) */
    int mode;            /* PS1 semi-transparency mode 0-3 */
    D3D11_RECT scissor;
} Batch;

static ID3D11Texture2D *vram_tex;
static ID3D11ShaderResourceView *vram_srv;
static ID3D11Texture2D *rt_tex;
static ID3D11RenderTargetView *rt_rtv;
static ID3D11ShaderResourceView *rt_srv;
static int rt_w, rt_h, rt_scale;
static ID3D11VertexShader *hvs;
static ID3D11PixelShader *hps;
static ID3D11InputLayout *layout;
static ID3D11Buffer *vbuf, *cbuf;
static int vbuf_cap;
static ID3D11BlendState *blend[4];
static ID3D11RasterizerState *rast;
static int g_failed;

static GVtx *verts;
static int nverts, verts_cap;
static Batch *batches;
static int nbatches, batches_cap;

int g_hd_scale_override;      /* --render-scale N / quality preset (0 = fit the window) */
int g_hd_scale_cap = 8;       /* Auto quality lowers this when the GPU can't keep up */

/* GPU time of the high-resolution pass, measured with timestamp queries (read a few frames later) */
#define NQ 4
static ID3D11Query *q_dis[NQ], *q_t0[NQ], *q_t1[NQ];
static int q_n;
static float g_gpu_ms;
float hd_d3d_gpu_ms(void) { return g_gpu_ms; }

static void gpu_timer(int begin) {
    ID3D11Device *dev = d3d_dev();
    ID3D11DeviceContext *ctx = d3d_ctx();
    int i = q_n % NQ;
    if (!q_dis[i]) {
        D3D11_QUERY_DESC qd = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        ID3D11Device_CreateQuery(dev, &qd, &q_dis[i]);
        qd.Query = D3D11_QUERY_TIMESTAMP;
        ID3D11Device_CreateQuery(dev, &qd, &q_t0[i]);
        ID3D11Device_CreateQuery(dev, &qd, &q_t1[i]);
        if (!q_dis[i] || !q_t0[i] || !q_t1[i]) return;
    }
    if (begin) {
        ID3D11DeviceContext_Begin(ctx, (ID3D11Asynchronous *)q_dis[i]);
        ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)q_t0[i]);
        return;
    }
    ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)q_t1[i]);
    ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)q_dis[i]);
    q_n++;
    /* collect the oldest finished measurement */
    int j = q_n % NQ;
    if (q_n < NQ || !q_dis[j]) return;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
    UINT64 t0, t1;
    if (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)q_dis[j], &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
        ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)q_t0[j], &t0, sizeof t0, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
        ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)q_t1[j], &t1, sizeof t1, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK &&
        !dj.Disjoint && dj.Frequency) {
        float ms = (float)((double)(t1 - t0) * 1000.0 / (double)dj.Frequency);
        g_gpu_ms = g_gpu_ms * 0.9f + ms * 0.1f;
    }
}
int g_hd_affine;              /* --affine: PS1-style texture warping */

static const char k_hd_shader[] =
    "cbuffer C : register(b0) { float2 region; float2 origin; uint pass_mode; uint3 pad; };\n"
    "Texture2DArray<uint> vram : register(t0);\n"
    "static uint g_gen;\n"
    "struct VI { float3 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR; uint4 tp : TEXCOORD1; uint4 fl : TEXCOORD2; };\n"
    "struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR;\n"
    "            nointerpolation uint4 tp : TEXCOORD1; nointerpolation uint4 fl : TEXCOORD2; };\n"
    "VO vs(VI i) {\n"
    "  VO o; float2 p = (i.pos.xy - origin) / region; float w = i.pos.z;\n"
    "  o.pos = float4((p.x * 2 - 1) * w, (1 - p.y * 2) * w, 0, w);\n"
    "  o.uv = i.uv; o.col = i.col; o.tp = i.tp; o.fl = i.fl; return o; }\n"
    "uint fetch(uint x, uint y) { return vram.Load(int4(x & 1023, y & 1023, g_gen, 0)); }\n"
    "float4 ps(VO i) : SV_Target {\n"
    "  uint flags = i.fl.x; float3 rgb = i.col.rgb; g_gen = i.fl.w;\n"
    "  if (flags & 1) {\n"
    "    uint u = ((uint)(int)floor(i.uv.x)) & 255, v = ((uint)(int)floor(i.uv.y)) & 255;\n"
    "    uint mx = i.fl.y & 31, my = (i.fl.y >> 5) & 31, ox = i.fl.z & 31, oy = (i.fl.z >> 5) & 31;\n"
    "    u = (u & ~(mx * 8)) | ((ox & mx) * 8); v = (v & ~(my * 8)) | ((oy & my) * 8);\n"
    "    uint depth = (flags >> 2) & 3; uint t;\n"
    "    if (depth == 0) { uint w = fetch(i.tp.x + (u >> 2), i.tp.y + v); t = fetch(i.tp.z + ((w >> ((u & 3) * 4)) & 15), i.tp.w); }\n"
    "    else if (depth == 1) { uint w = fetch(i.tp.x + (u >> 1), i.tp.y + v); t = fetch(i.tp.z + ((w >> ((u & 1) * 8)) & 255), i.tp.w); }\n"
    "    else t = fetch(i.tp.x + u, i.tp.y + v);\n"
    "    if (t == 0) discard;\n"
    "    bool semi_px = (flags & 16) != 0 && (t & 0x8000) != 0;\n"
    "    if (pass_mode == 1 && semi_px) discard;\n"
    "    if (pass_mode == 2 && !semi_px) discard;\n"
    "    float3 tc = float3(t & 31, (t >> 5) & 31, (t >> 10) & 31) / 31.0;\n"
    "    rgb = (flags & 2) ? tc : saturate(tc * i.col.rgb * (255.0 / 128.0));\n"
    "  }\n"
    "  return float4(rgb, 1); }\n";

void hd_d3d_release(void) {
#define REL(p, T) do { if (p) { T##_Release(p); p = NULL; } } while (0)
    REL(vram_srv, ID3D11ShaderResourceView); REL(vram_tex, ID3D11Texture2D);
    REL(rt_srv, ID3D11ShaderResourceView); REL(rt_rtv, ID3D11RenderTargetView); REL(rt_tex, ID3D11Texture2D);
    REL(hvs, ID3D11VertexShader); REL(hps, ID3D11PixelShader); REL(layout, ID3D11InputLayout);
    REL(vbuf, ID3D11Buffer); REL(cbuf, ID3D11Buffer); REL(rast, ID3D11RasterizerState);
    for (int i = 0; i < 4; i++) REL(blend[i], ID3D11BlendState);
#undef REL
    rt_w = rt_h = 0;
    vbuf_cap = 0;
}

static int init(void) {
    ID3D11Device *dev = d3d_dev();
    D3DCompileFn compile = d3d_compiler();
    if (!dev || !compile) return 0;
    ID3DBlob *vb = NULL, *pb = NULL, *err = NULL;
    if (FAILED(compile(k_hd_shader, sizeof k_hd_shader - 1, "hd", NULL, NULL, "vs", "vs_4_0", 0, 0, &vb, &err)) ||
        FAILED(compile(k_hd_shader, sizeof k_hd_shader - 1, "hd", NULL, NULL, "ps", "ps_4_0", 0, 0, &pb, &err))) {
        if (err) { rt_log("hd: shader: %s", (const char *)ID3D10Blob_GetBufferPointer(err)); ID3D10Blob_Release(err); }
        if (vb) ID3D10Blob_Release(vb);
        return 0;
    }
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &hvs);
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &hps);
    D3D11_INPUT_ELEMENT_DESC el[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R16G16B16A16_UINT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 2, DXGI_FORMAT_R16G16B16A16_UINT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    ID3D11Device_CreateInputLayout(dev, el, 5, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), &layout);
    ID3D10Blob_Release(vb);
    ID3D10Blob_Release(pb);

    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof td);
    td.Width = 1024; td.Height = 1024; td.MipLevels = 1; td.ArraySize = HD_MAX_GEN;   /* one slice per VRAM generation */
    td.Format = DXGI_FORMAT_R16_UINT; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ID3D11Device_CreateTexture2D(dev, &td, NULL, &vram_tex);
    if (vram_tex) ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)vram_tex, NULL, &vram_srv);

    D3D11_BUFFER_DESC bd;
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 32; bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Device_CreateBuffer(dev, &bd, NULL, &cbuf);

    /* PS1 semi-transparency: 0 = B/2+F/2, 1 = B+F, 2 = B-F, 3 = B+F/4 (blend factor supplies 0.5 / 0.25) */
    for (int m = 0; m < 4; m++) {
        D3D11_BLEND_DESC b;
        memset(&b, 0, sizeof b);
        D3D11_RENDER_TARGET_BLEND_DESC *t = &b.RenderTarget[0];
        t->BlendEnable = TRUE;
        t->RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        t->SrcBlendAlpha = D3D11_BLEND_ONE; t->DestBlendAlpha = D3D11_BLEND_ZERO; t->BlendOpAlpha = D3D11_BLEND_OP_ADD;
        switch (m) {
        case 0: t->SrcBlend = D3D11_BLEND_BLEND_FACTOR; t->DestBlend = D3D11_BLEND_BLEND_FACTOR; t->BlendOp = D3D11_BLEND_OP_ADD; break;
        case 1: t->SrcBlend = D3D11_BLEND_ONE; t->DestBlend = D3D11_BLEND_ONE; t->BlendOp = D3D11_BLEND_OP_ADD; break;
        case 2: t->SrcBlend = D3D11_BLEND_ONE; t->DestBlend = D3D11_BLEND_ONE; t->BlendOp = D3D11_BLEND_OP_REV_SUBTRACT; break;
        default: t->SrcBlend = D3D11_BLEND_BLEND_FACTOR; t->DestBlend = D3D11_BLEND_ONE; t->BlendOp = D3D11_BLEND_OP_ADD; break;
        }
        ID3D11Device_CreateBlendState(dev, &b, &blend[m]);
    }
    D3D11_RASTERIZER_DESC rd;
    memset(&rd, 0, sizeof rd);
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.ScissorEnable = TRUE; rd.DepthClipEnable = FALSE;
    ID3D11Device_CreateRasterizerState(dev, &rd, &rast);
    if (!hvs || !hps || !layout || !vram_srv || !cbuf || !rast || !blend[0]) return 0;
    rt_log("hd: high-resolution renderer ready%s", g_hd_affine ? " (affine textures)" : "");
    return 1;
}

static int ensure_target(int w, int h) {
    int scale = g_hd_scale_override;
    if (scale <= 0) {
        int ph = d3d_picture_height();
        scale = (ph + h - 1) / h;              /* at least as tall as the picture on screen */
        if (scale > g_hd_scale_cap) scale = g_hd_scale_cap;
    }
    if (scale < 1) scale = 1;
    if (scale > 8) scale = 8;
    if (rt_tex && rt_w == w * scale && rt_h == h * scale) return 1;
    if (rt_srv) { ID3D11ShaderResourceView_Release(rt_srv); rt_srv = NULL; }
    if (rt_rtv) { ID3D11RenderTargetView_Release(rt_rtv); rt_rtv = NULL; }
    if (rt_tex) { ID3D11Texture2D_Release(rt_tex); rt_tex = NULL; }
    D3D11_TEXTURE2D_DESC td;
    memset(&td, 0, sizeof td);
    td.Width = (UINT)(w * scale); td.Height = (UINT)(h * scale); td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Device *dev = d3d_dev();
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &rt_tex))) return 0;
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)rt_tex, NULL, &rt_rtv);
    ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)rt_tex, NULL, &rt_srv);
    rt_w = w * scale; rt_h = h * scale; rt_scale = scale;
    rt_log("hd: rendering at %dx (%dx%d)", scale, rt_w, rt_h);
    return rt_rtv && rt_srv;
}

/* ---------------------------------------------------------------- building the vertex list */
static GVtx *push_verts(int n) {
    if (nverts + n > verts_cap) {
        verts_cap = (nverts + n) * 2;
        verts = realloc(verts, sizeof(GVtx) * (size_t)verts_cap);
    }
    GVtx *v = &verts[nverts];
    nverts += n;
    return v;
}

static void fill_common(GVtx *g, const HdPrim *p, int textured) {
    g->tx = p->tx; g->ty = p->ty; g->cx = p->cx; g->cy = p->cy;
    g->flags = (uint16_t)((textured ? 1 : 0) | ((p->flags & HD_RAW) ? 2 : 0) | ((p->depth & 3) << 2) |
                          ((p->flags & HD_SEMI) ? 16 : 0));
    g->twmask = (uint16_t)(p->tw_mask_x | (p->tw_mask_y << 5));
    g->twoff = (uint16_t)(p->tw_off_x | (p->tw_off_y << 5));
    g->pad = p->gen;            /* which VRAM generation (texture array slice) */
}

static void vtx(GVtx *g, const HdPrim *p, float x, float y, float w, float u, float v, const HdVtx *c, int textured) {
    g->x = x; g->y = y; g->w = w; g->u = u; g->v = v;
    g->r = c->r; g->g = c->g; g->b = c->b; g->a = 255;
    fill_common(g, p, textured);
}

static void add_batch(int start, int count, int type, int mode, D3D11_RECT sc) {
    if (nbatches > 0) {
        Batch *b = &batches[nbatches - 1];
        if (b->start + b->count == start && b->type == type && b->mode == mode &&
            !memcmp(&b->scissor, &sc, sizeof sc)) { b->count += count; return; }
    }
    if (nbatches == batches_cap) {
        batches_cap = batches_cap ? batches_cap * 2 : 1024;
        batches = realloc(batches, sizeof(Batch) * (size_t)batches_cap);
    }
    batches[nbatches++] = (Batch){start, count, type, mode, sc};
}

/* Widescreen. A frame the game drew with the GTE's x squeezed (gte.c: it saw a wider view inside its 4:3 screen)
 * is stretched back out by k = 4096 / wide_x into a wider target. The flat display drawn over the whole screen
 * (health bars, timer, names, ROUND / K.O. lettering) would come out stretched too, so it is squeezed back to
 * its own shape, into the middle 4:3 (Arcade position).
 *
 * Screen edges: the top and bottom strips reach the screen edges. The top's outer ends move out by the extra width
 * and its health bars stretch to bridge the gap (`hud_off`: a fixed, continuous offset per x, so the bars stay on
 * their frames and nothing opens by the timer); its letters keep their shape and move with their inner edge. The
 * bottom strip (names, super meters, stock boxes) is made bigger as a whole, as much taller as it is wider, so it
 * stays connected and keeps its shape. Anything big (ROUND 1, K.O.) or away from the strips stays in the middle 4:3. What covers most of the width
 * (flashes, fades, letterbox bands) and everything drawn inside the 3D view is stretched with the scene. */
#include "../core/gte_precise.h"
int g_hd_wide_hud;               /* 0 = screen edges, 1 = arcade position (settings) */
static float g_last_wide_k = 1;  /* the last frame drawn: 1, or how much wider than 4:3 it is */
float hd_d3d_wide(void) { return g_last_wide_k; }

/* Is this primitive part of the flat display? Its box in frame pixels if so. */
static int hud_box(const HdFrame *f, const HdPrim *p, float box[4]) {
    if (p->kind == HD_FILL || p->kind == HD_LINE || (p->flags & HD_GTE)) return 0;
    if (p->clip_x1 > f->x || p->clip_y1 > f->y || p->clip_x2 + 1 < f->x + f->w || p->clip_y2 + 1 < f->y + f->h) return 0;
    int nv = p->kind == HD_TRI ? 3 : 2;
    float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
    for (int k = 0; k < nv; k++) {
        x0 = fminf(x0, p->v[k].x); x1 = fmaxf(x1, p->v[k].x);
        y0 = fminf(y0, p->v[k].y); y1 = fmaxf(y1, p->v[k].y);
    }
    if (x1 - x0 >= f->w * 0.75f) return 0;
    box[0] = x0 - f->x; box[1] = y0 - f->y; box[2] = x1 - f->x; box[3] = y1 - f->y;
    return 1;
}

/* For each primitive: 0 not flat display, 1 flat display in the middle 4:3, 2 part of a strip (Screen edges),
 * 3 any other piece in a strip (a box, letter or icon: keeps its shape, moves with its edge nearest the middle). */
enum { HUD_NONE, HUD_MIDDLE, HUD_STRIP, HUD_PIECE };
static uint8_t *g_hud_kind;
static int g_hud_cap;
static void hud_kinds(const HdFrame *f) {
    if (f->count > g_hud_cap) {
        uint8_t *n = (uint8_t *)realloc(g_hud_kind, (size_t)f->count);
        if (!n) { g_hud_cap = 0; return; }
        g_hud_kind = n; g_hud_cap = f->count;
    }
    /* is the bottom bar up (its backing: a wide textured strip along the bottom)? Without it (the PERFECT and
     * continue screens' bands) small lettering at the bottom is a caption, which stays in the middle 4:3 */
    int bar = 0;
    for (int i = 0; i < f->count && !bar; i++) {
        float b[4];
        const HdPrim *p = &f->prims[i];
        bar = (p->flags & HD_TEX) && p->kind == HD_RECT && hud_box(f, p, b) && b[2] - b[0] >= 128 && b[1] >= f->h - 30 &&
              b[3] - b[1] <= 24;
    }
    for (int i = 0; i < f->count; i++) {
        float b[4];
        int k = HUD_NONE;
        if (hud_box(f, &f->prims[i], b)) {
            k = HUD_MIDDLE;
            int strip = b[3] - b[1] <= 24 && (b[3] <= 60 || b[1] >= f->h - 60);
            /* top: only bars (thin) and the strip itself (wide) stretch, letters keep their shape; bottom: all of it
             * is made bigger as one (build), so every piece follows the map */
            if (!g_hd_wide_hud && strip && (b[3] <= 60 || bar))
                k = b[1] >= f->h * 0.5f || b[3] - b[1] <= 8 || b[2] - b[0] >= 128 ? HUD_STRIP : HUD_PIECE;
        }
        g_hud_kind[i] = (uint8_t)k;
    }
}

typedef struct {                 /* a strip's offset along x: knots (frame x, offset), straight lines between */
    int n;
    float x[4], off[4];
} HudMap;

/* Screen edges: the extra x for frame x (0..w) in a strip, as a fraction of the extra width at one side.
 * Fighting Layer's strips (frame pixels, 512 wide). Top: the health bars 24-224 and 288-488 around the timer;
 * outside the bars all the way, along them growing, between them none. Bottom: evenly from the middle, so with its
 * height scaled the same (build) the strip is simply bigger. */
static void hud_zone(const HdFrame *f, float y, HudMap *m) {
    const float k = (float)f->w / 512.0f;
    static const float top_x[4] = {24, 224, 288, 488}, top_o[4] = {-1, 0, 0, 1};
    static const float bot_x[3] = {0, 256, 512}, bot_o[3] = {-1, 0, 1};
    const int top = y < f->h * 0.5f;
    m->n = top ? 4 : 3;
    for (int i = 0; i < m->n; i++) {
        m->x[i] = (top ? top_x[i] : bot_x[i]) * k;
        m->off[i] = top ? top_o[i] : bot_o[i];
    }
}
static float hud_off(const HudMap *m, float x) {
    if (x <= m->x[0]) return m->off[0];
    for (int i = 1; i < m->n; i++)
        if (x < m->x[i]) return m->off[i - 1] + (m->off[i] - m->off[i - 1]) * (x - m->x[i - 1]) / (m->x[i] - m->x[i - 1]);
    return m->off[m->n - 1];
}

static void build(const HdFrame *f) {
    nverts = nbatches = 0;
    const float s = (float)rt_scale, sxk = (float)rt_w / (float)f->w;   /* x: target pixels per VRAM pixel */
    const int wide = f->wide_x != 4096;
    const float q = (float)f->wide_x / 4096.0f, hcx = f->x + f->w * 0.5f, edge = f->w * 0.5f * (1 - q);
    if (wide) hud_kinds(f);
    for (int i = 0; i < f->count; i++) {
        const HdPrim *p = &f->prims[i];
        HdPrim bar;
        if (p->kind == HD_RECT && (p->flags & HD_TEX)) {
            /* The arcade's health bars sit unevenly in their frame: player 2's starts 7 pixels after the timer emblem
             * where player 1's ends 4 before it, and at full health player 2's reaches the bracket at the screen edge
             * where player 1's stops 14 short. Start player 2's bars (top strip, 8 high or less, from frame x 288)
             * 3 pixels sooner, and spread player 1's (24-224) out to 10-224, so both look the same. */
            float hb[4];
            const float kx = (float)f->w / 512.0f;
            if (hud_box(f, p, hb) && hb[3] <= 24 && hb[3] - hb[1] <= 8) {
                if (fabsf(hb[0] - 288 * kx) < 0.5f * kx) {
                    bar = *p;
                    HdVtx *l = bar.v[0].x <= bar.v[1].x ? &bar.v[0] : &bar.v[1];
                    l->x -= 3 * kx;
                    p = &bar;
                } else if (hb[0] >= 24 * kx - 0.5f && hb[2] <= 224 * kx + 0.5f && hb[2] - hb[0] >= kx) {
                    bar = *p;
                    for (int k = 0; k < 2; k++)
                        bar.v[k].x = f->x + 224 * kx - (f->x + 224 * kx - bar.v[k].x) * (214.0f / 200.0f);
                    p = &bar;
                }
            }
        }
        float xa = 1, xb = 0;                       /* x -> x * xa + xb (the flat display in widescreen) */
        int hk = wide && i < g_hud_cap ? g_hud_kind[i] : HUD_NONE;
        HdPrim zoomed;
        if (wide && !g_hd_wide_hud) {   /* Screen edges: the bottom strip (and its lines) as much taller as it is wider */
            int nv = p->kind == HD_TRI ? 3 : 2, bottom = 1, horiz_line = 0;
            for (int k = 0; k < nv; k++) if (p->v[k].y - f->y < f->h - 60) bottom = 0;
            if (p->kind == HD_LINE && !(p->flags & HD_GTE)) horiz_line = fabsf(p->v[1].y - p->v[0].y) < 1;
            if (bottom && ((hk == HUD_STRIP || hk == HUD_PIECE) || horiz_line)) {
                zoomed = *p;
                const float base = (float)(f->y + f->h), zk = 4096.0f / (float)f->wide_x;
                for (int k = 0; k < nv; k++) zoomed.v[k].y = base - (base - zoomed.v[k].y) * zk;
                p = &zoomed;
            }
        }
        HudMap zone = {0};
        if (hk != HUD_NONE) { xa = q; xb = hcx * (1 - q); }
        if (hk == HUD_STRIP || hk == HUD_PIECE) {
            float y0 = p->v[0].y, y1 = p->v[0].y, x0 = p->v[0].x, x1 = p->v[0].x;
            for (int k = 1; k < (p->kind == HD_TRI ? 3 : 2); k++) {
                y0 = fminf(y0, p->v[k].y); y1 = fmaxf(y1, p->v[k].y);
                x0 = fminf(x0, p->v[k].x); x1 = fmaxf(x1, p->v[k].x);
            }
            hud_zone(f, (y0 + y1) * 0.5f - f->y, &zone);
            if (hk == HUD_PIECE) {                  /* held by its edge nearest the middle, so it stays by its neighbours */
                /* bottom strip: by its centre (a name plate's box runs past its letters, over the frame's end cap) */
                const float anchor = (y0 + y1) * 0.5f - f->y >= f->h * 0.5f ? (x0 + x1) * 0.5f : (x0 + x1) * 0.5f < hcx ? x1 : x0;
                xb += edge * hud_off(&zone, anchor - f->x);
                hk = HUD_MIDDLE;
            }
        }
        int textured = (p->flags & HD_TEX) != 0, semi = (p->flags & HD_SEMI) != 0;
        int type = !semi ? 0 : textured ? 2 : 1;
        D3D11_RECT sc;
        if (p->kind == HD_FILL) {
            sc.left = 0; sc.top = 0; sc.right = rt_w; sc.bottom = rt_h;
            type = 0;
        } else {
            sc.left = (LONG)((p->clip_x1 - f->x) * sxk); sc.top = (LONG)((p->clip_y1 - f->y) * s);
            sc.right = (LONG)((p->clip_x2 + 1 - f->x) * sxk); sc.bottom = (LONG)((p->clip_y2 + 1 - f->y) * s);
            if (sc.left < 0) sc.left = 0;
            if (sc.top < 0) sc.top = 0;
            if (sc.right > rt_w) sc.right = rt_w;
            if (sc.bottom > rt_h) sc.bottom = rt_h;
            if (sc.right <= sc.left || sc.bottom <= sc.top) continue;
        }
        int start = nverts;
        switch (p->kind) {
        case HD_TRI: {
            GVtx *g = push_verts(3);
            for (int k = 0; k < 3; k++) {
                const HdVtx *a = &p->v[k];
                float w = g_hd_affine ? 1.0f : (a->w > 0 ? a->w : 1.0f);
                /* flat-shaded polygons use the first vertex colour everywhere */
                float x = a->x * xa + xb;
                if (hk == HUD_STRIP) x += edge * hud_off(&zone, a->x - f->x);
                vtx(&g[k], p, x, a->y, w, a->u, a->v, (p->flags & HD_GOURAUD) ? a : &p->v[0], textured);
            }
            break;
        }
        case HD_RECT:
        case HD_FILL: {
            const HdVtx *a = &p->v[0], *b = &p->v[1];
            if (hk == HUD_STRIP) {                  /* cut where the offset bends, so the texture follows it */
                float cut[6];
                int nc = 0;
                const float lo = fminf(a->x, b->x) - f->x, hi = fmaxf(a->x, b->x) - f->x;
                cut[nc++] = lo;
                for (int z = 0; z < zone.n; z++) if (zone.x[z] > lo && zone.x[z] < hi) cut[nc++] = zone.x[z];
                cut[nc++] = hi;
                for (int c = 0; c + 1 < nc; c++) {
                    const float t0 = (cut[c] + f->x - a->x) / (b->x - a->x), t1 = (cut[c + 1] + f->x - a->x) / (b->x - a->x);
                    const float sx0 = (cut[c] + f->x) * xa + xb + edge * hud_off(&zone, cut[c]);
                    const float sx1 = (cut[c + 1] + f->x) * xa + xb + edge * hud_off(&zone, cut[c + 1]);
                    const float u0 = a->u + (b->u - a->u) * t0, u1 = a->u + (b->u - a->u) * t1;
                    GVtx *g = push_verts(6);
                    float xs[6] = {sx0, sx1, sx0, sx1, sx1, sx0}, ys[6] = {a->y, a->y, b->y, a->y, b->y, b->y};
                    float us[6] = {u0, u1, u0, u1, u1, u0}, vs[6] = {a->v, a->v, b->v, a->v, b->v, b->v};
                    for (int k = 0; k < 6; k++) vtx(&g[k], p, xs[k], ys[k], 1, us[k], vs[k], a, textured);
                }
                break;
            }
            GVtx *g = push_verts(6);
            float ax = a->x * xa + xb, bx = b->x * xa + xb;
            float xs[6] = {ax, bx, ax, bx, bx, ax}, ys[6] = {a->y, a->y, b->y, a->y, b->y, b->y};
            float us[6] = {a->u, b->u, a->u, b->u, b->u, a->u}, vs[6] = {a->v, a->v, b->v, a->v, b->v, b->v};
            for (int k = 0; k < 6; k++) vtx(&g[k], p, xs[k], ys[k], 1, us[k], vs[k], a, p->kind == HD_RECT && textured);
            break;
        }
        case HD_LINE: {
            /* a quad one native pixel thick that covers both end pixels */
            const HdVtx *a = &p->v[0], *b = &p->v[1];
            const HdVtx *ca = a, *cb = (p->flags & HD_GOURAUD) ? b : a;
            int horiz = fabsf(b->x - a->x) >= fabsf(b->y - a->y);
            if ((horiz && b->x < a->x) || (!horiz && b->y < a->y)) {     /* draw left-to-right / top-to-bottom */
                const HdVtx *t = a; a = b; b = t;
                const HdVtx *tc = ca; ca = cb; cb = tc;
            }
            float x0 = a->x, y0 = a->y, x1 = b->x, y1 = b->y;
            float tx = horiz ? 0.0f : 1.0f, ty = horiz ? 1.0f : 0.0f;   /* thickness direction */
            if (horiz) x1 += 1; else y1 += 1;                            /* include the last pixel */
            GVtx *g = push_verts(6);
            vtx(&g[0], p, x0, y0, 1, 0, 0, ca, 0);
            vtx(&g[1], p, x1, y1, 1, 0, 0, cb, 0);
            vtx(&g[2], p, x0 + tx, y0 + ty, 1, 0, 0, ca, 0);
            vtx(&g[3], p, x1, y1, 1, 0, 0, cb, 0);
            vtx(&g[4], p, x1 + tx, y1 + ty, 1, 0, 0, cb, 0);
            vtx(&g[5], p, x0 + tx, y0 + ty, 1, 0, 0, ca, 0);
            break;
        }
        }
        add_batch(start, nverts - start, type, p->semi_mode & 3, sc);
    }
}

/* ---------------------------------------------------------------- drawing */
static void set_pass(int pass, float rw, float rh, float ox, float oy) {
    ID3D11DeviceContext *ctx = d3d_ctx();
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)cbuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        float *fl = (float *)m.pData;
        fl[0] = rw; fl[1] = rh; fl[2] = ox; fl[3] = oy;
        ((uint32_t *)m.pData)[4] = (uint32_t)pass;
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)cbuf, 0);
    }
}

ID3D11ShaderResourceView *hd_d3d_render(const HdFrame *f) {
    if (g_failed) return NULL;
    if (!hvs && !init()) { g_failed = 1; rt_log("hd: renderer unavailable, using the software picture"); return NULL; }
    const float k = f && f->wide_x != 4096 && f->wide_x > 0 ? 4096.0f / (float)f->wide_x : 1.0f;
    if (!f || f->count == 0 || !ensure_target((int)(f->w * k + 0.5f), f->h)) return NULL;
    g_last_wide_k = k;
    ID3D11DeviceContext *ctx = d3d_ctx();
    gpu_timer(1);

    /* textures come from the PS1 VRAM as it was when this frame went on screen, plus earlier snapshots for
     * primitives whose textures the game replaced while still drawing the frame */
    for (int g = 0; g < f->ngen && g < HD_MAX_GEN; g++)
        if (f->vram[g]) ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)vram_tex, (UINT)g, NULL, f->vram[g], 2048, 0);
    D3D11_MAPPED_SUBRESOURCE m;

    build(f);
    if (!nverts) return NULL;
    if (nverts > vbuf_cap) {
        if (vbuf) ID3D11Buffer_Release(vbuf);
        vbuf_cap = nverts * 2;
        D3D11_BUFFER_DESC bd;
        memset(&bd, 0, sizeof bd);
        bd.ByteWidth = (UINT)(sizeof(GVtx) * (size_t)vbuf_cap); bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(ID3D11Device_CreateBuffer(d3d_dev(), &bd, NULL, &vbuf))) { vbuf = NULL; vbuf_cap = 0; return NULL; }
    }
    if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)vbuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return NULL;
    memcpy(m.pData, verts, sizeof(GVtx) * (size_t)nverts);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)vbuf, 0);

    D3D11_VIEWPORT vp = {0, 0, (FLOAT)rt_w, (FLOAT)rt_h, 0, 1};
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rt_rtv, NULL);
    static const FLOAT black[4] = {0, 0, 0, 1};
    ID3D11DeviceContext_ClearRenderTargetView(ctx, rt_rtv, black);
    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(ctx, rast);
    UINT stride = sizeof(GVtx), offset = 0;
    ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &vbuf, &stride, &offset);
    ID3D11DeviceContext_IASetInputLayout(ctx, layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(ctx, hvs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(ctx, hps, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &cbuf);
    ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &cbuf);
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &vram_srv);

    float rw = (float)f->w, rh = (float)f->h, ox = (float)f->x, oy = (float)f->y;
    int cur_pass = -1;
    static const FLOAT half[4] = {0.5f, 0.5f, 0.5f, 0.5f}, quarter[4] = {0.25f, 0.25f, 0.25f, 0.25f};
    for (int i = 0; i < nbatches; i++) {
        Batch *b = &batches[i];
        ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &b->scissor);
        int passes[2], blends[2], np = 0;
        if (b->type == 0) { passes[np] = PASS_ALL; blends[np++] = BLEND_NONE; }
        else if (b->type == 1) { passes[np] = PASS_ALL; blends[np++] = b->mode; }
        else { passes[np] = PASS_OPAQUE_TEXELS; blends[np++] = BLEND_NONE; passes[np] = PASS_SEMI_TEXELS; blends[np++] = b->mode; }
        for (int k = 0; k < np; k++) {
            if (passes[k] != cur_pass) { set_pass(passes[k], rw, rh, ox, oy); cur_pass = passes[k]; }
            if (blends[k] == BLEND_NONE) ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
            else ID3D11DeviceContext_OMSetBlendState(ctx, blend[blends[k]], blends[k] == 3 ? quarter : half, 0xFFFFFFFF);
            ID3D11DeviceContext_Draw(ctx, (UINT)b->count, (UINT)b->start);
        }
    }
    ID3D11DeviceContext_OMSetBlendState(ctx, NULL, NULL, 0xFFFFFFFF);
    ID3D11DeviceContext_RSSetState(ctx, NULL);
    ID3D11ShaderResourceView *none = NULL;
    ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &none);
    gpu_timer(0);
    return rt_srv;
}

int hd_d3d_scale(void) { return rt_scale; }

/* Save the last high-resolution image as a 24-bit BMP (for tests and comparisons). */
#include <stdio.h>
int hd_d3d_save(const char *path) {
    if (!rt_tex) return 0;
    ID3D11Device *dev = d3d_dev();
    ID3D11DeviceContext *ctx = d3d_ctx();
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc(rt_tex, &td);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *st = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &st))) return 0;
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)rt_tex);
    D3D11_MAPPED_SUBRESOURCE m;
    int ok = 0;
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        FILE *f = fopen(path, "wb");
        if (f) {
            int w = (int)td.Width, h = (int)td.Height, row = (w * 3 + 3) & ~3;
            uint32_t data = (uint32_t)(row * h), file = 54 + data;
            uint8_t hdr[54] = {'B', 'M'};
            memcpy(hdr + 2, &file, 4); hdr[10] = 54; hdr[14] = 40;
            memcpy(hdr + 18, &w, 4); memcpy(hdr + 22, &h, 4); hdr[26] = 1; hdr[28] = 24; memcpy(hdr + 34, &data, 4);
            fwrite(hdr, 1, 54, f);
            uint8_t *line = malloc((size_t)row);
            for (int y = h - 1; y >= 0; y--) {
                const uint8_t *src = (const uint8_t *)m.pData + (size_t)y * m.RowPitch;
                memset(line, 0, (size_t)row);
                for (int x = 0; x < w; x++) { line[x * 3] = src[x * 4 + 2]; line[x * 3 + 1] = src[x * 4 + 1]; line[x * 3 + 2] = src[x * 4]; }
                fwrite(line, 1, (size_t)row, f);
            }
            free(line);
            fclose(f);
            ok = 1;
        }
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
    }
    ID3D11Texture2D_Release(st);
    return ok;
}
