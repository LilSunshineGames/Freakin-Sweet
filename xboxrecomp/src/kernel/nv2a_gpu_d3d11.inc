/* Direct3D 11 back end for the pushbuffer executor. Included by
 * nv2a_pb_exec.c, whose decoded state (s_gpu, s_reg) it reads directly.
 *
 * RECOMP_GPU=1 turns it on. The title's vertex programs and register combiners
 * are translated to HLSL and cached, so neither vertices nor pixels are
 * computed on the CPU. The finished frame goes to the window from here
 * (nv2a_gpu_window_*, called by fb_present.c's thread; g11_lock covers the
 * shared context). Any failure to start leaves the CPU rasteriser in charge.
 *
 *   RECOMP_GPU_LINES=N       lines rendered: a number, or "auto" for the monitor's
 *   RECOMP_GPU_MSAA=N        samples per pixel (default 1)
 *   RECOMP_GPU_ANISO=N       anisotropic filtering of mipmapped textures
 *   RECOMP_GPU_FPS=N         frames shown per second. A title that draws 30 gets
 *                            in-between frames: the finished frame's draws are
 *                            played again with their vertex constants part way
 *                            from the matching draw of the frame before.
 *   RECOMP_GPU_READBACK=1    also copy each frame into guest memory
 *
 * Batches the translation does not take (fixed function, programs that write
 * constants) are transformed on the CPU and drawn through a pass-through
 * vertex shader.
 *
 * Not modelled: cube maps, depth textures, swizzled render targets, visibility
 * reports. Each is logged once when a title asks for it. */
#if defined(_WIN32)
#define COBJMACROS
#include <initguid.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#include <stdarg.h>
#include "nv2a_gpu_window.h"

#define G11_VB_BYTES (32u << 20)
#define G11_IB_BYTES (8u << 20)
#define REL(x) do { if (x) { IUnknown_Release((IUnknown *)(x)); (x) = NULL; } } while (0)

/* A surface at the rendered size, and `copy`: what sampling it reads. */
typedef struct { ID3D11Texture2D *tex, *copy; ID3D11RenderTargetView *rtv; ID3D11ShaderResourceView *copy_srv; } G11Surf;
/* `mid` is the same surface for the in-between frames, made on first use. */
typedef struct { uint32_t base, w, h, pw, ph; G11Surf s, mid; int dirty, copy_stale; } G11Rt;
typedef struct { uint32_t off, w, h, pw, ph; ID3D11Texture2D *tex, *mtex; ID3D11DepthStencilView *dsv, *mdsv; } G11Ds;
typedef struct { uint32_t off, color, w, h, pitch, levels, pal; uint64_t hash; uint32_t checked, used; int number; long turn;   /* number: nv2a_texture_known's */
                 ID3D11Texture2D *tex; ID3D11ShaderResourceView *srv; int next; } G11Tex;
typedef struct { uint64_t key; ID3D11VertexShader *vs; ID3DBlob *code; uint8_t uses[NV2A_VSH_CONSTANTS + 1]; /* and, last, where indexed reads start */ } G11Vs;
typedef struct { uint64_t key; ID3D11InputLayout *il; } G11Il;
typedef struct { uint64_t key; ID3D11PixelShader *ps; } G11Ps;
typedef struct { uint64_t key; void *obj; } G11State;

typedef struct { float vp[4], fog[4]; float imm[16][4]; } G11DrawCb;
typedef struct { float f0[8][4], f1[8][4], fc0[4], fc1[4], fogc[4], scale[4][4], misc[4]; } G11PsCb;

/* One recorded step of a frame, enough to play it again. */
enum { G11_CLEAR, G11_COPY, G11_DRAW };
typedef struct {
    int op, rt, ds;
    D3D11_RECT sc;
    uint32_t cflags; float ccol[4], cz; UINT8 cs;                  /* clear */
    ID3D11VertexShader *vs; ID3D11InputLayout *il; ID3D11PixelShader *ps;
    ID3D11BlendState *blend; ID3D11DepthStencilState *depth; ID3D11RasterizerState *rast; ID3D11RasterizerState *rast2; uint32_t count2;   /* the last count2 indices lie flat on something */
    float bf[4]; UINT sref;
    ID3D11ShaderResourceView *srv[4]; int srv_rt[4]; ID3D11SamplerState *smp[4];
    UINT ngrp, strides[16], offs[16], ib_off, count;
    G11DrawCb cb; G11PsCb pcb;
    const uint8_t *uses;                                           /* NULL: vertices from the CPU */
    int konst;                                                     /* index into the constant pool */
    uint64_t key, key2; float pos[4];                              /* identity, first vertex on screen */
    int match, next, next2, taken, rig, joint, with;
    float at[3]; int placed;                                      /* where in the world, if known */
} G11Op;
typedef struct { double inv[3][3], t[3]; float m[4][4]; int ok; } G11Eye;   /* world to screen, and part of the way back */
typedef struct { G11Op *op; int n, cap; float (*k)[NV2A_VSH_CONSTANTS][4]; int nk, kcap; int bad; G11Eye eye; } G11List;
#define G11_RING 12
typedef struct { ID3D11Texture2D *tex; ID3D11ShaderResourceView *srv; uint32_t w, h; double due; int queued; uint32_t seq; } G11Shown;

#define G11_MAX_TEX 2048
static SRWLOCK g11_lock = SRWLOCK_INIT;
static struct {
    int state;                         /* 0 untried, 1 on, -1 off */
    ID3D11Device *dev; ID3D11DeviceContext *ctx; ID3D11DeviceContext1 *ctx1;
    ID3D11Buffer *vb, *ib, *cb_const, *cb_draw, *cb_ps;
    uint32_t vb_at, ib_at;
    G11Rt rt[16]; int nrt; G11Ds ds[16]; int nds;
    G11Rt *cur_rt; G11Ds *cur_ds;
    G11Tex tex[G11_MAX_TEX]; int ntex; int tex_head[1024];
    ID3D11ShaderResourceView *white;
    G11Vs vs[256]; int nvs; G11Il il[512]; int nil; G11Ps ps[512]; int nps;
    int layer, flat;                /* how many deep this draw lies flat on others (g11_layer), and whether to look */
    G11State blend[64], depth[128], rast[128], samp[64]; int nblend, ndepth, nrast, nsamp;
    ID3D11Texture2D *staging; uint32_t st_w, st_h;
    uint32_t const_rev; int const_valid;
    uint64_t prog_hash; uint32_t prog_rev; int prog_valid;
    uint32_t draws, cpu_draws, compiles, uploads; double ms_draw, ms_read; uint32_t flips;
    LARGE_INTEGER freq;
    double sx, sy; uint32_t msaa, aniso; int wide, readback;
    G11List list[3]; int cur;          /* this frame's record and the two before it */
    G11Op now;
    int fps, smooth;                   /* RECOMP_GPU_FPS / 30, and whether it is on (F9) */
    double last_flip, interval;
    G11Shown shown[G11_RING]; uint32_t seq; int on_screen;
    uint32_t mids, cuts; double ms_mid; ID3D11Texture2D *cur_shown_real;
    /* the window */
    HWND hwnd; IDXGISwapChain *chain; ID3D11RenderTargetView *back; uint32_t bw, bh; int flip_model;
    ID3D11VertexShader *pvs; ID3D11PixelShader *pps; ID3D11SamplerState *psamp;
    ID3D11BlendState *pblend; ID3D11RasterizerState *prast; ID3D11DepthStencilState *pdepth;
    IDXGIOutput *out; double out_at; int hz; int primed; LONG presented; int shot;
    ID3D11PixelShader *opps; ID3D11BlendState *opblend;             /* the overlay */
    ID3D11Texture2D *otex; ID3D11ShaderResourceView *osrv; int ow, oh; uint32_t oserial;
    nv2a_gpu_choice want, have; int wanted, refused;
} g11;

static double g11_ms(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)g11.freq.QuadPart;
}

static void g11_once(int id, const char *fmt, ...)
{
    static uint32_t seen;
    va_list ap;
    if (seen & (1u << id)) return;
    seen |= 1u << id;
    fprintf(stderr, "[GPU11] ");
    va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fprintf(stderr, "\n"); fflush(stderr);
}

static uint64_t g11_hash(const void *p, size_t n, uint64_t h)
{
    const uint8_t *b = (const uint8_t *)p;
    uint64_t a = h ^ 0x9E3779B97F4A7C15ull, c = h + 0xC2B2AE3D27D4EB4Full, v[2];
    for (; n >= 16; n -= 16, b += 16) {
        memcpy(v, b, 16);
        a = (a ^ v[0]) * 0x9FB21C651E98DF25ull; a ^= a >> 32;
        c = (c ^ v[1]) * 0xD6E8FEB86659FD93ull; c ^= c >> 29;
    }
    if (n) {
        v[0] = v[1] = 0; memcpy(v, b, n);
        a = (a ^ v[0] ^ n) * 0x9FB21C651E98DF25ull; c = (c ^ v[1]) * 0xD6E8FEB86659FD93ull;
    }
    a ^= (c << 31) | (c >> 33);
    a = (a ^ (a >> 32)) * 0x9FB21C651E98DF25ull;
    return a ^ (a >> 29);
}

static ID3D11Buffer *g11_buffer(uint32_t bytes, UINT bind)
{
    D3D11_BUFFER_DESC d; ID3D11Buffer *b = NULL;
    memset(&d, 0, sizeof d);
    d.ByteWidth = bytes; d.Usage = D3D11_USAGE_DYNAMIC; d.BindFlags = bind;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    return SUCCEEDED(ID3D11Device_CreateBuffer(g11.dev, &d, NULL, &b)) ? b : NULL;
}

static ID3D11Texture2D *g11_tex2d(uint32_t w, uint32_t h, uint32_t levels, DXGI_FORMAT f,
                                  D3D11_USAGE u, UINT bind, UINT cpu,
                                  const D3D11_SUBRESOURCE_DATA *init, UINT samples)
{
    D3D11_TEXTURE2D_DESC d; ID3D11Texture2D *t = NULL;
    memset(&d, 0, sizeof d);
    d.Width = w; d.Height = h; d.MipLevels = levels; d.ArraySize = 1; d.Format = f;
    d.SampleDesc.Count = samples ? samples : 1; d.Usage = u; d.BindFlags = bind; d.CPUAccessFlags = cpu;
    return SUCCEEDED(ID3D11Device_CreateTexture2D(g11.dev, &d, init, &t)) ? t : NULL;
}

static int g11_env(const char *name, int dflt)
{
    const char *e = getenv(name);
    return e && *e ? atoi(e) : dflt;
}

static uint32_t g11_samples(uint32_t n)                    /* as many as the card can, up to n */
{
    UINT q = 0, z = 0;
    for (; n > 1; n >>= 1)
        if ((n == 2 || n == 4 || n == 8)
            && SUCCEEDED(ID3D11Device_CheckMultisampleQualityLevels(g11.dev, DXGI_FORMAT_B8G8R8A8_UNORM, n, &q)) && q
            && SUCCEEDED(ID3D11Device_CheckMultisampleQualityLevels(g11.dev, DXGI_FORMAT_D24_UNORM_S8_UINT, n, &z)) && z) return n;
    return 1;
}

static void g11_scale_to(int lines)                        /* 0: the monitor's */
{
    if (lines <= 0) lines = GetSystemMetrics(SM_CYSCREEN);
    if (lines < 480) lines = 480;
    if (lines > 4320) lines = 4320;
    g11.sy = lines / 480.0;
    g11.sx = g11.wide ? g11.sy * 4.0 / 3.0 : g11.sy;       /* the 640 columns cover 16:9 */
}

static void g11_settings(void)
{
    const char *e = getenv("RECOMP_GPU_LINES");
    g11.wide = g11_env("RECOMP_VIDEO_WIDESCREEN", 0) >= 1;
    g11.have.lines = e && (*e == 'a' || *e == 'A') ? 0 : e && atoi(e) > 0 ? atoi(e) : 480;
    g11_scale_to(g11.have.lines);
    g11.msaa = g11_samples((uint32_t)g11_env("RECOMP_GPU_MSAA", 1)); g11.have.samples = (int)g11.msaa;
    g11.aniso = (uint32_t)g11_env("RECOMP_GPU_ANISO", 1);
    if (g11.aniso < 1 || g11.aniso > 16) g11.aniso = 1;
    g11.fps = (g11_env("RECOMP_GPU_FPS", 30) + 15) / 30;
    if (g11.fps < 1) g11.fps = 1;
    if (g11.fps > 6) g11.fps = 6;
    g11.smooth = 1; g11.interval = 1000.0 / 30.0; g11.on_screen = -1;
    g11.flat = g11_env("RECOMP_GPU_FLATS", 1);
    g11.readback = g11_env("RECOMP_GPU_READBACK", 0) || (g11.sx == 1.0 && g11.sy == 1.0 && g11.msaa == 1 && getenv("RECOMP_FB_DUMP"));
    fprintf(stderr, "[GPU11] rendering %.0fx%.0f, %ux anti-aliasing, %ux anisotropic, %d frames per second\n",
            640 * g11.sx, 480 * g11.sy, g11.msaa, g11.aniso, g11.fps * 30);
}

static int g11_start(void);
static int gpu_on(void)
{
    if (!g11.state) {
        AcquireSRWLockExclusive(&g11_lock);
        if (!g11.state) { int ok = g11_start(); MemoryBarrier(); g11.state = ok ? 1 : -1; }
        ReleaseSRWLockExclusive(&g11_lock);
    }
    return g11.state > 0;
}

static int g11_start(void)
{
    static const D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
                                              D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    const char *e;
    HRESULT hr;
    D3D_FEATURE_LEVEL got = 0;
    uint32_t px = 0xFFFFFFFFu, i;
    D3D11_SUBRESOURCE_DATA sd = { &px, 4, 4 };
    ID3D11Texture2D *wt;

    e = getenv("RECOMP_GPU");
    if (!e || e[0] == '0') return 0;
    QueryPerformanceFrequency(&g11.freq);
    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0,
                           want, 4, D3D11_SDK_VERSION, &g11.dev, &got, &g11.ctx);
    if (hr == E_INVALIDARG)            /* a runtime without 11.1 rejects the list */
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0,
                               want + 1, 3, D3D11_SDK_VERSION, &g11.dev, &got, &g11.ctx);
    if (FAILED(hr)) {
        fprintf(stderr, "[GPU11] no Direct3D 11 device (0x%08lX); drawing on the CPU\n", (long)hr);
        return 0;
    }
    ID3D11DeviceContext_QueryInterface(g11.ctx, &IID_ID3D11DeviceContext1, (void **)&g11.ctx1);
    g11.vb = g11_buffer(G11_VB_BYTES, D3D11_BIND_VERTEX_BUFFER);
    g11.ib = g11_buffer(G11_IB_BYTES, D3D11_BIND_INDEX_BUFFER);
    g11.cb_const = g11_buffer(NV2A_VSH_CONSTANTS * 16, D3D11_BIND_CONSTANT_BUFFER);
    g11.cb_draw = g11_buffer(sizeof(G11DrawCb), D3D11_BIND_CONSTANT_BUFFER);
    g11.cb_ps = g11_buffer(sizeof(G11PsCb), D3D11_BIND_CONSTANT_BUFFER);
    wt = g11_tex2d(1, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, &sd, 1);
    if (wt) {
        ID3D11Device_CreateShaderResourceView(g11.dev, (ID3D11Resource *)wt, NULL, &g11.white);
        ID3D11Texture2D_Release(wt);
    }
    if (!g11.vb || !g11.ib || !g11.cb_const || !g11.cb_draw || !g11.cb_ps || !g11.white) {
        fprintf(stderr, "[GPU11] could not create buffers; drawing on the CPU\n");
        return 0;
    }
    for (i = 0; i < 1024; i++) g11.tex_head[i] = -1;
    g11.vb_at = G11_VB_BYTES; g11.ib_at = G11_IB_BYTES;      /* first use discards */
    {
        IDXGIDevice *dx = NULL; IDXGIAdapter *ad = NULL; DXGI_ADAPTER_DESC ds;
        if (SUCCEEDED(ID3D11Device_QueryInterface(g11.dev, &IID_IDXGIDevice, (void **)&dx))) {
            if (SUCCEEDED(IDXGIDevice_GetAdapter(dx, &ad)) && SUCCEEDED(IDXGIAdapter_GetDesc(ad, &ds)))
                fprintf(stderr, "[GPU11] drawing on %ls (feature level %X)\n", ds.Description, got);
            REL(ad); REL(dx);
        }
    }
    g11_settings();
    return 1;
}

/* ---- targets ------------------------------------------------------------ */

static int g11_surf(G11Surf *o, uint32_t w, uint32_t h)
{
    o->tex = g11_tex2d(w, h, 1, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, NULL, g11.msaa);
    o->copy = g11_tex2d(w, h, 1, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, NULL, 1);
    return o->tex && o->copy
        && SUCCEEDED(ID3D11Device_CreateRenderTargetView(g11.dev, (ID3D11Resource *)o->tex, NULL, &o->rtv))
        && SUCCEEDED(ID3D11Device_CreateShaderResourceView(g11.dev, (ID3D11Resource *)o->copy, NULL, &o->copy_srv));
}

static void g11_resolve(ID3D11Texture2D *dst, ID3D11Texture2D *src)
{
    if (g11.msaa > 1)
        ID3D11DeviceContext_ResolveSubresource(g11.ctx, (ID3D11Resource *)dst, 0, (ID3D11Resource *)src, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
    else
        ID3D11DeviceContext_CopyResource(g11.ctx, (ID3D11Resource *)dst, (ID3D11Resource *)src);
}

static G11Rt *g11_rt(uint32_t base, uint32_t w, uint32_t h)
{
    int i; G11Rt *r;
    for (i = 0; i < g11.nrt; i++)
        if (g11.rt[i].base == base && g11.rt[i].w == w && g11.rt[i].h == h) return &g11.rt[i];
    if (g11.nrt == 16) { g11_once(0, "more than 16 render targets"); return NULL; }
    r = &g11.rt[g11.nrt];
    memset(r, 0, sizeof *r);
    r->pw = (uint32_t)(w * g11.sx + 0.5); r->ph = (uint32_t)(h * g11.sy + 0.5);
    if (!g11_surf(&r->s, r->pw, r->ph)) return NULL;
    r->base = base; r->w = w; r->h = h; r->copy_stale = 1;
    g11.nrt++;
    fprintf(stderr, "[GPU11] render target 0x%08X %ux%u (%ux%u)\n", base, w, h, r->pw, r->ph);
    return r;
}

static int g11_depth(uint32_t w, uint32_t h, ID3D11Texture2D **t, ID3D11DepthStencilView **v)
{
    *t = g11_tex2d(w, h, 1, DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, NULL, g11.msaa);
    if (!*t || FAILED(ID3D11Device_CreateDepthStencilView(g11.dev, (ID3D11Resource *)*t, NULL, v))) return 0;
    ID3D11DeviceContext_ClearDepthStencilView(g11.ctx, *v, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
    return 1;
}

static G11Ds *g11_ds(uint32_t off, uint32_t w, uint32_t h)
{
    int i; G11Ds *d;
    for (i = 0; i < g11.nds; i++)
        if (g11.ds[i].off == off && g11.ds[i].w == w && g11.ds[i].h == h) return &g11.ds[i];
    if (g11.nds == 16) { g11_once(1, "more than 16 depth buffers"); return NULL; }
    d = &g11.ds[g11.nds];
    d->pw = (uint32_t)(w * g11.sx + 0.5); d->ph = (uint32_t)(h * g11.sy + 0.5);
    if (!g11_depth(d->pw, d->ph, &d->tex, &d->dsv)) return NULL;
    d->off = off; d->w = w; d->h = h;
    g11.nds++;
    return d;
}

/* ---- the record of a frame ---------------------------------------------- */

static G11Op *g11_push(int op)
{
    G11List *l = &g11.list[g11.cur]; G11Op *o;
    if (g11.fps < 2 || l->bad) return NULL;
    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 512;
        G11Op *p = cap <= 8192 ? (G11Op *)realloc(l->op, sizeof *p * (size_t)cap) : NULL;
        if (!p) { l->bad = 1; return NULL; }
        l->op = p; l->cap = cap;
    }
    o = &l->op[l->n++];
    memset(o, 0, sizeof *o);
    o->op = op; o->match = -1;
    return o;
}

static float g11_zscale(void)
{
    return ((s_gpu.format >> 4) & 0xF) == 1 ? 1.0f / 65536.0f : 1.0f / 16777216.0f;
}

/* Bind the surface the title draws to. Returns 0 when there is none. */
static int g11_target(void)
{
    uint32_t base, w, h, need;
    G11Rt *rt; G11Ds *ds;
    D3D11_VIEWPORT vp; D3D11_RECT sc;

    if (!s_gpu.color_offset || !s_gpu.pitch || !s_gpu.clip_w || !s_gpu.clip_h) return 0;
    if (surface_bpp() != 4) { g11_once(2, "%u-byte colour surface not supported", surface_bpp()); return 0; }
    if (((s_gpu.format >> 8) & 0xF) == 2) g11_once(3, "swizzled render target drawn as linear");
    base = dma_resolve(s_gpu.color_offset);
    w = s_gpu.pitch / 4;
    need = s_gpu.clip_y + s_gpu.clip_h;
    h = need <= 480 && w >= 512 ? 480 : need;
    if (w > 4096 || h > 4096) return 0;
    if (!(rt = g11_rt(base, w, h))) return 0;
    ds = s_gpu.zeta_offset ? g11_ds(s_gpu.zeta_offset, w, h) : NULL;
    if (rt != g11.cur_rt || ds != g11.cur_ds) {
        ID3D11DeviceContext_OMSetRenderTargets(g11.ctx, 1, &rt->s.rtv, ds ? ds->dsv : NULL);
        g11.cur_rt = rt; g11.cur_ds = ds;
    }
    vp.TopLeftX = vp.TopLeftY = 0.0f; vp.Width = (float)rt->pw; vp.Height = (float)rt->ph;
    vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_RSSetViewports(g11.ctx, 1, &vp);
    sc.left = (LONG)(s_gpu.clip_x * g11.sx + 0.5); sc.top = (LONG)(s_gpu.clip_y * g11.sy + 0.5);
    sc.right = (LONG)((s_gpu.clip_x + s_gpu.clip_w) * g11.sx + 0.5); sc.bottom = (LONG)(need * g11.sy + 0.5);
    g11.now.rt = (int)(rt - g11.rt); g11.now.ds = ds ? (int)(ds - g11.ds) : -1; g11.now.sc = sc;
    ID3D11DeviceContext_RSSetScissorRects(g11.ctx, 1, &sc);
    return 1;
}

static void g11_clear_views(const G11Op *o, ID3D11RenderTargetView *rtv, ID3D11DepthStencilView *dsv)
{
    if (o->cflags & 0xF0) {
        const G11Rt *r = &g11.rt[o->rt];
        if (g11.ctx1 && (o->sc.left || o->sc.top || (uint32_t)o->sc.right != r->pw || (uint32_t)o->sc.bottom != r->ph))
            ID3D11DeviceContext1_ClearView(g11.ctx1, (ID3D11View *)rtv, o->ccol, &o->sc, 1);
        else
            ID3D11DeviceContext_ClearRenderTargetView(g11.ctx, rtv, o->ccol);
    }
    if ((o->cflags & 3) && dsv)
        ID3D11DeviceContext_ClearDepthStencilView(g11.ctx, dsv,
            ((o->cflags & 1) ? D3D11_CLEAR_DEPTH : 0) | ((o->cflags & 2) ? D3D11_CLEAR_STENCIL : 0), o->cz, o->cs);
}

static void g11_clear(uint32_t flags)
{
    G11Op *o, c;
    if (!g11_target()) return;
    memset(&c, 0, sizeof c);
    c.op = G11_CLEAR; c.match = -1; c.rt = g11.now.rt; c.ds = g11.now.ds; c.sc = g11.now.sc; c.cflags = flags;
    c.ccol[0] = ((s_gpu.clear_color >> 16) & 0xFF) / 255.0f; c.ccol[1] = ((s_gpu.clear_color >> 8) & 0xFF) / 255.0f;
    c.ccol[2] = (s_gpu.clear_color & 0xFF) / 255.0f; c.ccol[3] = (s_gpu.clear_color >> 24) / 255.0f;
    c.cz = zclear_value() * g11_zscale(); c.cs = (UINT8)(s_gpu.zstencil_clear & 0xFF);
    g11_clear_views(&c, g11.cur_rt->s.rtv, g11.cur_ds ? g11.cur_ds->dsv : NULL);
    if (flags & 0xF0) g11.cur_rt->dirty = g11.cur_rt->copy_stale = 1;
    if ((o = g11_push(G11_CLEAR))) *o = c;
}

static void gpu_clear(uint32_t flags)
{
    AcquireSRWLockExclusive(&g11_lock);
    g11_clear(flags);
    ReleaseSRWLockExclusive(&g11_lock);
}

/* ---- textures ----------------------------------------------------------- */

static uint32_t g11_tex_bytes(const Texture *t, uint32_t levels)
{
    uint32_t bb = d3d8_format_dxt_block_bytes(t->color), l, n = 0;
    if (!tex_size_from_format(t->color)) return t->pitch * t->height;
    for (l = 0; l < levels; l++) {
        uint32_t w = t->width >> l ? t->width >> l : 1, h = t->height >> l ? t->height >> l : 1;
        n += bb ? ((w + 3) / 4) * ((h + 3) / 4) * bb : w * h * tex_texel_bytes(t->color);
    }
    return n;
}

int (*nv2a_texture_known)(uint64_t hash, uint32_t w, uint32_t h);
void (*nv2a_texture_draw)(int number, uint32_t *px, uint32_t w, uint32_t h);
volatile long nv2a_texture_turn;

/* Half the size, by the average of each four; a texel that can't be seen lends no colour. */
static void g11_halve(const uint32_t *a, uint32_t w, uint32_t h, uint32_t *o, uint32_t ow, uint32_t oh)
{
    uint32_t x, y, c;
    for (y = 0; y < oh; y++) for (x = 0; x < ow; x++) {
        uint32_t x0 = x * w / ow, y0 = y * h / oh, x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < h ? y0 + 1 : y0, v, n;
        uint32_t p[4] = { a[y0 * w + x0], a[y0 * w + x1], a[y1 * w + x0], a[y1 * w + x1] };
        uint32_t s = (p[0] >> 24) + (p[1] >> 24) + (p[2] >> 24) + (p[3] >> 24);
        v = (s + 2) / 4 << 24;
        for (c = 0; c < 24; c += 8) {
            for (n = 0, x1 = 0; n < 4; n++) x1 += (p[n] >> c & 255) * (s ? p[n] >> 24 : 1);
            v |= x1 / (s ? s : 4) << c;
        }
        o[y * ow + x] = v;
    }
}

static int g11_upload(G11Tex *e, const Texture *t)
{
    const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset() + t->offset;
    uint32_t bb = d3d8_format_dxt_block_bytes(t->color), l, at = 0, lv = e->levels;
    int native = bb && !(t->width & 3) && !(t->height & 3) && !e->number;
    DXGI_FORMAT f = !native ? DXGI_FORMAT_B8G8R8A8_UNORM : t->color == 0x0C ? DXGI_FORMAT_BC1_UNORM
                  : t->color == 0x0E ? DXGI_FORMAT_BC2_UNORM : DXGI_FORMAT_BC3_UNORM;
    D3D11_SUBRESOURCE_DATA sd[16];
    uint32_t *px[16];
    int ok = 1;

    memset(sd, 0, sizeof sd); memset(px, 0, sizeof px);
    for (l = 0; l < lv && ok; l++) {
        uint32_t w = t->width >> l ? t->width >> l : 1, h = t->height >> l ? t->height >> l : 1, x, y;
        if (native) {
            sd[l].pSysMem = mem + at; sd[l].SysMemPitch = ((w + 3) / 4) * bb;
            at += ((w + 3) / 4) * ((h + 3) / 4) * bb;
            continue;
        }
        if (!(px[l] = (uint32_t *)malloc((size_t)w * h * 4))) { ok = 0; break; }
        sd[l].pSysMem = px[l]; sd[l].SysMemPitch = w * 4;
        if (e->number && l) {
            g11_halve(px[l - 1], t->width >> (l - 1) ? t->width >> (l - 1) : 1, t->height >> (l - 1) ? t->height >> (l - 1) : 1, px[l], w, h);
            continue;
        }
        if (t->color == 0x12) {
            for (y = 0; y < h; y++) memcpy(px[l] + (size_t)y * w, mem + (size_t)y * t->pitch, (size_t)w * 4);
        } else {
            Texture s = *t;
            s.offset = t->offset + at; s.width = w; s.height = h; s.addr_u = s.addr_v = 3; s.border_color = 0;
            for (y = 0; y < h && ok; y++)
                for (x = 0; x < w; x++)
                    if (!sample_tex(&s, 0, x, y, &px[l][(size_t)y * w + x])) { ok = 0; break; }
        }
        if (ok && e->number && nv2a_texture_draw) nv2a_texture_draw(e->number, px[0], w, h);
        at += bb ? ((w + 3) / 4) * ((h + 3) / 4) * bb : w * h * tex_texel_bytes(t->color);
    }
    if (!ok)
        g11_once(4, "texture format 0x%02X %ux%u not decoded", t->color, t->width, t->height);
    else if (e->tex) {
        for (l = 0; l < lv; l++)
            ID3D11DeviceContext_UpdateSubresource(g11.ctx, (ID3D11Resource *)e->tex, l, NULL,
                                                  sd[l].pSysMem, sd[l].SysMemPitch, 0);
    } else {
        e->tex = g11_tex2d(t->width, t->height, lv, f, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, sd, 1);
        if (!e->tex || FAILED(ID3D11Device_CreateShaderResourceView(g11.dev, (ID3D11Resource *)e->tex, NULL, &e->srv))) {
            REL(e->tex); ok = 0;
            g11_once(5, "texture 0x%02X %ux%u x%u refused", t->color, t->width, t->height, lv);
        }
    }
    for (l = 0; l < lv; l++) free(px[l]);
    g11.uploads++;
    return ok;
}

static ID3D11ShaderResourceView *g11_texture(const Texture *t)
{
    uint32_t bytes, levels = 1, k, dim;
    uint64_t h;
    int i;
    G11Tex *e;

    if (!t->valid || !t->width || !t->height || t->width > 4096 || t->height > 4096) return g11.white;
    if (depth_texel_bits(t->color)) { g11_once(6, "depth texture 0x%02X reads white", t->color); return g11.white; }
    if (t->cube) g11_once(7, "cube map drawn from its first face");
    /* A surface this back end drew, read as a texture: its pixels are on the GPU. */
    if (t->color == 0x12 || t->color == 0x1E)
        for (i = 0; i < g11.nrt; i++)
            if (g11.rt[i].base == t->offset && g11.rt[i].dirty) {
                G11Rt *r = &g11.rt[i];
                if (r->copy_stale) {
                    G11Op *o = g11_push(G11_COPY);
                    if (o) o->rt = i;
                    g11_resolve(r->s.copy, r->s.tex);
                    r->copy_stale = 0;
                }
                g11_once(8, "surface 0x%08X sampled as a %ux%u texture", r->base, t->width, t->height);
                return r->s.copy_srv;
            }
    if (tex_size_from_format(t->color) && t->levels > 1 && !t->cube) {
        dim = t->width > t->height ? t->width : t->height;
        while (levels < t->levels && levels < 13 && (dim >> levels)) levels++;
    }
    bytes = g11_tex_bytes(t, levels);
    if (!guest_span_ok(t->offset, bytes)) return g11.white;
    k = ((t->offset >> 7) ^ (t->offset >> 17) ^ t->color * 37 ^ t->width) & 1023;
    for (i = g11.tex_head[k]; i >= 0; i = g11.tex[i].next) {
        e = &g11.tex[i];
        if (e->off == t->offset && e->color == t->color && e->w == t->width && e->h == t->height
            && e->pitch == t->pitch && e->levels == levels && e->pal == t->palette) break;
    }
    if (i >= 0 && g11.tex[i].checked == g11.flips + 1) { return g11.tex[i].srv ? g11.tex[i].srv : g11.white; }
    h = g11_hash((const uint8_t *)xbox_GetMemoryOffset() + t->offset, bytes, 1);
    if (t->color == 0x0B && t->palette && guest_span_ok(t->palette, 1024))
        h = g11_hash((const uint8_t *)xbox_GetMemoryOffset() + t->palette, 1024, h);
    if (i < 0) {
        if (g11.ntex == G11_MAX_TEX) {
            g11.list[g11.cur].bad = 1;          /* start over: a level change's worth of leftovers */
            for (i = 0; i < g11.ntex; i++) { REL(g11.tex[i].srv); REL(g11.tex[i].tex); }
            for (i = 0; i < 1024; i++) g11.tex_head[i] = -1;
            g11.ntex = 0;
        }
        i = g11.ntex++;
        e = &g11.tex[i];
        memset(e, 0, sizeof *e);
        e->off = t->offset; e->color = t->color; e->w = t->width; e->h = t->height;
        e->pitch = t->pitch; e->levels = levels; e->pal = t->palette;
        e->next = g11.tex_head[k]; g11.tex_head[k] = i;
        e->hash = ~h;
    }
    e = &g11.tex[i];
    if (e->hash != h) {
        int number = nv2a_texture_known ? nv2a_texture_known(h, t->width, t->height) : 0;
        if (e->tex && !number != !e->number) {          /* one of the two is not kept as the console had it */
            g11.list[g11.cur].bad = 1; REL(e->srv); REL(e->tex);
        }
        e->number = number; e->turn = nv2a_texture_turn;
        g11_upload(e, t); e->hash = h;
    } else if (e->number && e->turn != nv2a_texture_turn) { e->turn = nv2a_texture_turn; g11_upload(e, t); }
    e->checked = g11.flips + 1;
    return e->srv ? e->srv : g11.white;
}

/* ---- shader text -------------------------------------------------------- */

typedef struct { char *s; size_t n, cap; } G11Str;
static void sb(G11Str *b, const char *fmt, ...)
{
    va_list ap; int k;
    for (;;) {
        va_start(ap, fmt);
        k = b->s ? vsnprintf(b->s + b->n, b->cap - b->n, fmt, ap) : -1;
        va_end(ap);
        if (b->s && k >= 0 && (size_t)k < b->cap - b->n) { b->n += (size_t)k; return; }
        b->cap = b->cap ? b->cap * 2 : 16384;
        b->s = (char *)realloc(b->s, b->cap);
        if (!b->s) abort();
    }
}

static ID3DBlob *g11_compile(const char *src, const char *target)
{
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr;
    if (g11_env("RECOMP_STRESS", 0)) {                /* as if on a first run: the driver takes its time */
        ULONG_PTR lo = 0, hi = 0; char here;
        GetCurrentThreadStackLimits(&lo, &hi);
        fprintf(stderr, "[STRESS] shader on thread %lu: stack %llu KB, %llu KB used\n", GetCurrentThreadId(),
                (unsigned long long)(hi - lo) >> 10, (unsigned long long)(hi - (ULONG_PTR)&here) >> 10);
        Sleep(rand() % 250);
    }
    hr = D3DCompile(src, strlen(src), NULL, NULL, NULL, "main", target,
                            D3DCOMPILE_IEEE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &code, &err);
    g11.compiles++;
    if (FAILED(hr)) {
        static int told;
        if (told++ < 4)
            fprintf(stderr, "[GPU11] %s compile failed: %s\n%s\n", target,
                    err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "?", src);
        code = NULL;
    }
    REL(err);
    return code;
}

static const char g11_vs_out[] =
    "struct O { float4 p:SV_Position; float4 d0:COLOR0; float4 d1:COLOR1; float fog:FOG;\n"
    " float4 t0:TEXCOORD0; float4 t1:TEXCOORD1; float4 t2:TEXCOORD2; float4 t3:TEXCOORD3; };\n"
    "cbuffer B:register(b1) { float4 vp; float4 fogp; float4 imm[16]; };\n"
    "float4 clippos(float4 p) { return float4(p.x*vp.x*p.w - p.w, p.w - p.y*vp.y*p.w, p.z*vp.z*p.w, p.w); }\n";

static void g11_src(G11Str *b, const uint32_t *ins, int which)
{
    static const char sw[] = "xyzw";
    uint32_t neg, swz, mux, reg;
    char sfx[8];
    if (which == 0) {
        neg = ins[1] >> 8 & 1; swz = ins[1] & 0xFF; mux = ins[2] >> 26 & 3; reg = ins[2] >> 28 & 15;
    } else if (which == 1) {
        neg = ins[2] >> 25 & 1; swz = ins[2] >> 17 & 0xFF; mux = ins[2] >> 11 & 3; reg = ins[2] >> 13 & 15;
    } else {
        neg = ins[2] >> 10 & 1; swz = ins[2] >> 2 & 0xFF; mux = ins[3] >> 28 & 3;
        reg = (ins[2] & 3) << 2 | (ins[3] >> 30 & 3);
    }
    sfx[0] = '.'; sfx[1] = sw[swz >> 6 & 3]; sfx[2] = sw[swz >> 4 & 3]; sfx[3] = sw[swz >> 2 & 3];
    sfx[4] = sw[swz & 3]; sfx[5] = 0;
    sb(b, neg ? "-" : "");
    if (mux == 1) sb(b, "r%u%s", reg <= 12 ? reg : 0, sfx);
    else if (mux == 2) sb(b, "v%u%s", ins[1] >> 9 & 15, sfx);
    else {
        uint32_t c = ins[1] >> 13 & 0xFF;
        if (ins[3] >> 1 & 1) sb(b, "crel(%u+a0)%s", c, sfx);
        else sb(b, "c[%u]%s", c < NV2A_VSH_CONSTANTS ? c : 0, sfx);
    }
}

static void g11_mask(G11Str *b, const char *dst, uint32_t idx, uint32_t mask, const char *src)
{
    char m[6]; int n = 0;
    if (mask & 8) m[n++] = 'x';
    if (mask & 4) m[n++] = 'y';
    if (mask & 2) m[n++] = 'z';
    if (mask & 1) m[n++] = 'w';
    m[n] = 0;
    if (n) sb(b, " %s%u.%s = %s.%s;\n", dst, idx, m, src, m);
}

/* How each input attribute reaches the shader. */
typedef struct { uint8_t kind, size, slot, off; } G11Attr;  /* kind: 0 constant, else type + 1 */

static ID3DBlob *g11_vs_source(const uint32_t (*prog)[4], uint32_t start, const G11Attr at[16], uint32_t fogmode)
{
    G11Str b = {0};
    ID3DBlob *code;
    uint32_t s, i;

    sb(&b, "%scbuffer C:register(b0) { float4 c[192]; };\n"
           "bool isbig(float x) { return (asuint(x) & 0x7FFFFFFF) == 0x7F800000; }\n"
           "float4 crel(int i) { return c[(i < 0 || i > 191) ? 0 : i]; }\n"
           "float rcc(float x) { precise float f = 1.0/x; float a = abs(f); float g = f < 0 ? -1.0 : 1.0;\n"
           " return a < 5.42101e-20 ? g*5.42101e-20 : (a > 1.884467e19 ? g*1.884467e19 : f); }\n"
           "float4 lg(float x) { float a = abs(x); if (a == 0) return float4(-1e38, 1, -1e38, 1);\n"
           " float e = floor(log2(a)); return float4(e, a/exp2(e), log2(a), 1); }\n"
           "float4 lt(float4 v) { float h = max(v.y, 0); float p = clamp(v.w, -127.9961, 127.9961);\n"
           " return float4(1, max(v.x, 0), v.x > 0 ? (h > 0 ? pow(h, p) : (p == 0 ? 1 : 0)) : 0, 1); }\n"
           "O main(", g11_vs_out);
    for (i = 0, s = 0; i < 16; i++)
        if (at[i].kind)
            sb(&b, "%s%s i%u:ATTR%u", s++ ? ", " : "", at[i].kind == 6 ? "int4" : at[i].kind == 7 ? "uint" : "float4", i, i);
    sb(&b, ") {\n O o; int a0 = 0; precise float4 A, B, C, m, u;\n");
    for (i = 0; i < 16; i++) {
        static const char *const fill[5] = { "", "float4(i%u.x,0,0,1)", "float4(i%u.xy,0,1)", "float4(i%u.xyz,1)", "float4(i%u)" };
        sb(&b, " precise float4 v%u = ", i);
        if (!at[i].kind) sb(&b, "imm[%u]", i);
        else if (at[i].kind == 7)
            sb(&b, "float4((int(i%u << 21) >> 21)/1023.0, (int(i%u << 10) >> 21)/1023.0, (int(i%u) >> 22)/511.0, 1)", i, i, i);
        else sb(&b, fill[at[i].kind == 1 ? 4 : at[i].size > 4 ? 4 : at[i].size], i);
        sb(&b, ";\n");
    }
    for (i = 0; i < 13; i++) sb(&b, " precise float4 r%u = float4(0,0,0,%d);\n", i, i == 12);
    for (i = 1; i < 13; i++) sb(&b, " precise float4 o%u = float4(0,0,0,%d);\n", i, i == 3 || i == 4 || i >= 9);
    for (s = start; s < NV2A_VSH_SLOTS; s++) {
        const uint32_t *ins = prog[s];
        uint32_t mac = ins[1] >> 21 & 15, ilu = ins[1] >> 25 & 7, mm = ins[3] >> 24 & 15, im = ins[3] >> 16 & 15;
        uint32_t td = ins[3] >> 20 & 15, om = ins[3] >> 12 & 15, oa = ins[3] >> 3 & 255, it = mac ? 1 : td;
        static const char *const M[16] = { "", "A", "A*B", "A+C", "A*B+C", "dot(A.xyz,B.xyz).xxxx",
            "(dot(A.xyz,B.xyz)+B.w).xxxx", "dot(A,B).xxxx", "float4(1,A.y*B.y,A.z,B.w)", "min(A,B)", "max(A,B)",
            "(A<B)?float4(1,1,1,1):float4(0,0,0,0)", "(A>=B)?float4(1,1,1,1):float4(0,0,0,0)", "A", "A", "A" };
        static const char *const I[8] = { "", "C", "(1.0/C.x).xxxx", "rcc(C.x).xxxx", "(1.0/sqrt(abs(C.x))).xxxx",
            "float4(exp2(floor(C.x)), C.x-floor(C.x), exp2(C.x), 1)", "lg(C.x)", "lt(C)" };
        if (mac) {
            sb(&b, " A = "); g11_src(&b, ins, 0); sb(&b, ";");
            if (mac == 2 || (mac >= 4 && mac <= 12)) { sb(&b, " B = "); g11_src(&b, ins, 1); sb(&b, ";"); }
        }
        if (ilu || mac == 3 || mac == 4) { sb(&b, " C = "); g11_src(&b, ins, 2); sb(&b, ";"); }
        sb(&b, "\n m = 0; u = 0;\n");
        if (mac) sb(&b, " m = %s;\n", M[mac]);
        if (ilu) sb(&b, " u = %s;\n", I[ilu]);
        if (mac == 13) sb(&b, " a0 = (int)floor(A.x + 0.001);\n");
        if (mac && mac != 13 && td <= 12) g11_mask(&b, "r", td, mm, "m");
        if (ilu && it <= 12) g11_mask(&b, "r", it, im, "u");
        if (om && (ins[3] >> 11 & 1)) {
            const char *src = ins[3] >> 2 & 1 ? "u" : "m";
            if (oa == 0) g11_mask(&b, "r", 12, om, src);
            else if (oa < 13) g11_mask(&b, "o", oa, om, src);
        }
        if (ins[3] & 1) break;
    }
    sb(&b, " float W = r12.w; if (!(asuint(W) >> 31) && (W == 0 || isbig(W))) W = 1;\n"
           " o.p = clippos(float4(r12.xyz, W)); o.d0 = saturate(o3); o.d1 = saturate(o4);\n"
           " o.t0 = o9; o.t1 = o10; o.t2 = o11; o.t3 = o12;\n float f = 1, d = o5.x;\n");
    if (fogmode) {
        const char *e = fogmode == 0x800 || fogmode == 0x802 ? "fogp.x + exp2(d*fogp.y*16) - 1.5"
                      : fogmode == 0x801 || fogmode == 0x803 ? "fogp.x + exp2(-d*d*fogp.y*fogp.y*32) - 1.5"
                      : "fogp.x + d*fogp.y - 1";
        sb(&b, " f = %s;%s if ((asuint(f) & 0x7FFFFFFF) > 0x7F800000) f = 1; f = saturate(f); if (isbig(d)) f = %d;\n", e,
           fogmode >= 0x802 ? " f = abs(f);" : "", !(fogmode >= 0x801 && fogmode <= 0x803));
    }
    sb(&b, " o.fog = f; return o; }\n");
    code = g11_compile(b.s, "vs_4_0");
    free(b.s);
    return code;
}

static void g11_in(G11Str *b, uint32_t byte, int alpha)
{
    static const char *const R[16] = { "z", "c0", "c1", "fg", "v0", "v1", "z", "z", "t0", "t1", "t2", "t3", "r0", "r1", "sm", "ef" };
    static const char *const F[8] = { "max(%s,0)", "(1-saturate(%s))", "(2*max(%s,0)-1)", "(1-2*max(%s,0))",
                                      "(max(%s,0)-0.5)", "(0.5-max(%s,0))", "(%s)", "(-%s)" };
    char r[16];
    snprintf(r, sizeof r, "%s.%s", R[byte & 15], alpha ? (byte & 0x10 ? "a" : "b") : (byte & 0x10 ? "aaa" : "rgb"));
    sb(b, F[byte >> 5 & 7], r);
}

static void g11_scale(G11Str *b, const char *v, const char *expr, uint32_t map)
{
    static const char *f;
    switch (map) {
    case 0x08: f = "((%s)-0.5)"; break;
    case 0x10: f = "((%s)*2)"; break;
    case 0x18: f = "(((%s)-0.5)*2)"; break;
    case 0x20: f = "((%s)*4)"; break;
    case 0x30: f = "((%s)*0.5)"; break;
    default:   f = "(%s)"; break;
    }
    sb(b, " %s = clamp(", v); sb(b, f, expr); sb(b, ", -1, 1);\n");
}

typedef struct { uint32_t ci[8], ai[8], co[8], ao[8], f0, f1, control, stages, clip, alpha, valid, rc, notex; } G11PsKey;

static ID3DBlob *g11_ps_source(const G11PsKey *k)
{
    static const char *const D[16] = { 0, 0, 0, 0, "v0", "v1", 0, 0, "t0", "t1", "t2", "t3", "r0", "r1", 0, 0 };
    G11Str b = {0};
    ID3DBlob *code;
    uint32_t s, i, n = k->control & 0xFF, fl = k->control >> 8;

    if (n > 8) n = 8;
    sb(&b, "cbuffer P:register(b0) { float4 F0[8]; float4 F1[8]; float4 fc0; float4 fc1; float4 fogc; float4 sc[4]; float4 misc; };\n"
           "Texture2D T0:register(t0); Texture2D T1:register(t1); Texture2D T2:register(t2); Texture2D T3:register(t3);\n"
           "SamplerState S0:register(s0); SamplerState S1:register(s1); SamplerState S2:register(s2); SamplerState S3:register(s3);\n"
           "float2 pj(float4 c, float4 s) { float q = c.w != 0 ? c.w : 1; return c.xy/q*s.xy; }\n"
           "float4 main(float4 p:SV_Position, float4 v0:COLOR0, float4 v1:COLOR1, float fog:FOG,\n"
           " float4 x0:TEXCOORD0, float4 x1:TEXCOORD1, float4 x2:TEXCOORD2, float4 x3:TEXCOORD3) : SV_Target {\n"
           " float4 z = 0, r0 = 0, r1 = 0, sm = 0, ef = 0, c0 = 0, c1 = 0, outc; float4 fg = float4(fogc.rgb, fog);\n");
    for (i = 0; i < 4; i++) {
        uint32_t m = k->stages >> (i * 5) & 31;
        if (!k->rc) m = i == 0 && !k->notex ? 1 : 0;
        switch (m) {
        case 0: sb(&b, " float4 t%u = float4(0,0,0,1);\n", i); break;
        case 1: case 2: sb(&b, " float4 t%u = T%u.Sample(S%u, pj(x%u, sc[%u]));\n", i, i, i, i, i); break;
        case 3: sb(&b, " float4 t%u = T%u.Sample(S%u, x%u.xy*sc[%u].xy);\n", i, i, i, i, i); break;
        case 4: sb(&b, " float4 t%u = saturate(x%u);\n", i, i); break;
        case 5:
            sb(&b, " float4 t%u = 0;\n", i);
            for (s = 0; s < 4; s++)
                sb(&b, " if (x%u.%c %s 0) discard;\n", i, "xyzw"[s], k->clip >> (i * 4 + s) & 1 ? ">=" : "<");
            break;
        default: sb(&b, " float4 t%u = 0;\n", i); break;
        }
    }
    if (!k->rc) {
        sb(&b, k->notex ? " outc = v0;\n" : " outc = v0*t0;\n");
    } else {
        sb(&b, " r0.a = %s;\n float3 A,B,C,D,ab,cd,ms; float aA,aB,aC,aD,xb,xd,xs; bool mx;\n", k->stages & 31 ? "t0.a" : "1");
        for (s = 0; s < n; s++) {
            uint32_t ic = k->ci[s], oc = k->co[s], ia = k->ai[s], oa = k->ao[s], f = oc >> 12, af = oa >> 12;
            const char *names[4] = { "A", "B", "C", "D" };
            sb(&b, " c0 = F0[%u]; c1 = F1[%u];\n", fl & 0x10 ? s : 0, fl & 0x100 ? s : 0);
            sb(&b, fl & 1 ? " mx = r0.a >= 0.5;\n" : " mx = fmod(floor(r0.a*255), 2) >= 1;\n");
            for (i = 0; i < 4; i++) {
                sb(&b, " %s = ", names[i]); g11_in(&b, ic >> (24 - 8 * i), 0);
                sb(&b, "; a%s = ", names[i]); g11_in(&b, ia >> (24 - 8 * i), 1); sb(&b, ";\n");
            }
            sb(&b, " { float3 P = %s, Q = %s;\n", f & 2 ? "dot(A,B).xxx" : "A*B", f & 1 ? "dot(C,D).xxx" : "C*D");
            g11_scale(&b, "ab", "P", f & 0x38); g11_scale(&b, "cd", "Q", f & 0x38);
            g11_scale(&b, "ms", f & 4 ? "mx ? Q : P" : "P+Q", f & 0x38);
            g11_scale(&b, "xb", "aA*aB", af & 0x38); g11_scale(&b, "xd", "aC*aD", af & 0x38);
            g11_scale(&b, "xs", af & 4 ? "mx ? aC*aD : aA*aB" : "aA*aB+aC*aD", af & 0x38);
            sb(&b, " }\n");
            if (D[oc >> 4 & 15]) { sb(&b, " %s.rgb = ab;\n", D[oc >> 4 & 15]); if (f & 0x80) sb(&b, " %s.a = ab.b;\n", D[oc >> 4 & 15]); }
            if (D[oc & 15])      { sb(&b, " %s.rgb = cd;\n", D[oc & 15]);      if (f & 0x40) sb(&b, " %s.a = cd.b;\n", D[oc & 15]); }
            if (D[oc >> 8 & 15]) sb(&b, " %s.rgb = ms;\n", D[oc >> 8 & 15]);
            if (D[oa >> 4 & 15]) sb(&b, " %s.a = xb;\n", D[oa >> 4 & 15]);
            if (D[oa & 15])      sb(&b, " %s.a = xd;\n", D[oa & 15]);
            if (D[oa >> 8 & 15]) sb(&b, " %s.a = xs;\n", D[oa >> 8 & 15]);
        }
        if (k->f0 || k->f1) {
            const char *names[4] = { "A", "B", "C", "D" };
            sb(&b, " c0 = fc0; c1 = fc1; sm.rgb = %s + %s;\n", k->f1 & 0x40 ? "(1-v1.rgb)" : "v1.rgb", k->f1 & 0x20 ? "(1-r0.rgb)" : "r0.rgb");
            if (k->f1 & 0x80) sb(&b, " sm.rgb = saturate(sm.rgb);\n");
            sb(&b, " ef.rgb = "); g11_in(&b, k->f1 >> 24, 0); sb(&b, " * "); g11_in(&b, k->f1 >> 16, 0); sb(&b, ";\n");
            for (i = 0; i < 4; i++) { sb(&b, " %s = ", names[i]); g11_in(&b, k->f0 >> (24 - 8 * i), 0); sb(&b, ";\n"); }
            sb(&b, " outc.rgb = D + C*(1-A) + B*A; outc.a = "); g11_in(&b, k->f1 >> 8, 1); sb(&b, ";\n");
        } else
            sb(&b, " outc = r0;\n");
    }
    sb(&b, " outc = saturate(outc);\n");
    if (k->alpha) {
        static const char *const op[8] = { 0, "<", "==", "<=", ">", "!=", ">=", 0 };
        const char *o = op[k->alpha & 7];
        if ((k->alpha & 7) == 0) sb(&b, " discard;\n");
        else if (o) sb(&b, " if (!(floor(outc.a*255 + 0.5) %s misc.x)) discard;\n", o);
    }
    sb(&b, " return outc; }\n");
    code = g11_compile(b.s, "ps_4_0");
    free(b.s);
    return code;
}

/* ---- state objects ------------------------------------------------------ */

static D3D11_BLEND g11_factor(uint32_t f, int alpha)
{
    switch (f) {
    case 0x0000: return D3D11_BLEND_ZERO;
    case 0x0300: return alpha ? D3D11_BLEND_SRC_ALPHA : D3D11_BLEND_SRC_COLOR;
    case 0x0301: return alpha ? D3D11_BLEND_INV_SRC_ALPHA : D3D11_BLEND_INV_SRC_COLOR;
    case 0x0302: return D3D11_BLEND_SRC_ALPHA;
    case 0x0303: return D3D11_BLEND_INV_SRC_ALPHA;
    case 0x0304: return D3D11_BLEND_DEST_ALPHA;
    case 0x0305: return D3D11_BLEND_INV_DEST_ALPHA;
    case 0x0306: return alpha ? D3D11_BLEND_DEST_ALPHA : D3D11_BLEND_DEST_COLOR;
    case 0x0307: return alpha ? D3D11_BLEND_INV_DEST_ALPHA : D3D11_BLEND_INV_DEST_COLOR;
    case 0x0308: return alpha ? D3D11_BLEND_ONE : D3D11_BLEND_SRC_ALPHA_SAT;
    case 0x8001: case 0x8003: return D3D11_BLEND_BLEND_FACTOR;
    case 0x8002: case 0x8004: return D3D11_BLEND_INV_BLEND_FACTOR;
    default:     return D3D11_BLEND_ONE;
    }
}

static D3D11_BLEND_OP g11_eq(uint32_t e)
{
    return e == 0x800A ? D3D11_BLEND_OP_SUBTRACT : e == 0x800B ? D3D11_BLEND_OP_REV_SUBTRACT
         : e == 0x8007 ? D3D11_BLEND_OP_MIN : e == 0x8008 ? D3D11_BLEND_OP_MAX : D3D11_BLEND_OP_ADD;
}

static D3D11_STENCIL_OP g11_sop(uint32_t o)
{
    switch (o) {
    case 0:      return D3D11_STENCIL_OP_ZERO;
    case 0x1E01: return D3D11_STENCIL_OP_REPLACE;
    case 0x1E02: return D3D11_STENCIL_OP_INCR_SAT;
    case 0x1E03: return D3D11_STENCIL_OP_DECR_SAT;
    case 0x150A: return D3D11_STENCIL_OP_INVERT;
    case 0x8507: return D3D11_STENCIL_OP_INCR;
    case 0x8508: return D3D11_STENCIL_OP_DECR;
    default:     return D3D11_STENCIL_OP_KEEP;
    }
}

static void *g11_find(G11State *t, int n, uint64_t key)
{
    int i;
    for (i = 0; i < n; i++) if (t[i].key == key) return t[i].obj;
    return NULL;
}

static void *g11_add(G11State *t, int *n, int max, uint64_t key, void *obj)
{
    if (*n == max) { int i; for (i = 0; i < max; i++) REL(t[i].obj); *n = 0; g11.list[g11.cur].bad = 1; }
    t[*n].key = key; t[(*n)++].obj = obj;
    return obj;
}

static D3D11_COMPARISON_FUNC g11_cmp(uint32_t f)
{
    return f >= 0x200 && f <= 0x207 ? (D3D11_COMPARISON_FUNC)(f - 0x200 + 1) : D3D11_COMPARISON_ALWAYS;
}

static void g11_states(void)
{
    uint32_t kb[5], kd[9], kr[6], i;
    uint64_t key;
    void *o;
    float bf[4];

    memset(kb, 0, sizeof kb);
    kb[0] = s_gpu.color_mask & 0x01010101u;
    if (s_gpu.blend_enable) { kb[1] = 1; kb[2] = s_gpu.blend_sfactor; kb[3] = s_gpu.blend_dfactor; kb[4] = s_gpu.blend_equation; }
    key = g11_hash(kb, sizeof kb, 2);
    if (!(o = g11_find(g11.blend, g11.nblend, key))) {
        D3D11_BLEND_DESC d; ID3D11BlendState *s = NULL;
        memset(&d, 0, sizeof d);
        d.RenderTarget[0].BlendEnable = kb[1] != 0;
        d.RenderTarget[0].SrcBlend = g11_factor(kb[2], 0); d.RenderTarget[0].DestBlend = g11_factor(kb[3], 0);
        d.RenderTarget[0].SrcBlendAlpha = g11_factor(kb[2], 1); d.RenderTarget[0].DestBlendAlpha = g11_factor(kb[3], 1);
        d.RenderTarget[0].BlendOp = d.RenderTarget[0].BlendOpAlpha = g11_eq(kb[4]);
        d.RenderTarget[0].RenderTargetWriteMask = (kb[0] >> 16 & 1) | (kb[0] >> 8 & 1) << 1 | (kb[0] & 1) << 2 | (kb[0] >> 24 & 1) << 3;
        ID3D11Device_CreateBlendState(g11.dev, &d, &s);
        o = g11_add(g11.blend, &g11.nblend, 64, key, s);
    }
    for (i = 0; i < 4; i++) bf[i] = ((s_gpu.blend_color >> (i == 3 ? 24 : 16 - 8 * i)) & 0xFF) / 255.0f;
    if (s_gpu.blend_sfactor >= 0x8003 || s_gpu.blend_dfactor >= 0x8003) bf[0] = bf[1] = bf[2] = bf[3];
    ID3D11DeviceContext_OMSetBlendState(g11.ctx, (ID3D11BlendState *)o, bf, 0xFFFFFFFFu);
    g11.now.blend = (ID3D11BlendState *)o; memcpy(g11.now.bf, bf, sizeof bf);

    memset(kd, 0, sizeof kd);
    kd[0] = s_gpu.depth_test ? 1 : 0; kd[1] = s_gpu.depth_mask ? 1 : 0; kd[2] = kd[0] ? s_gpu.depth_func : 0x207;
    if (s_reg[0x032C / 4]) {
        kd[3] = 1; kd[4] = (s_reg[0x0360 / 4] & 0xFF) | (s_reg[0x036C / 4] & 0xFF) << 8; kd[5] = s_reg[0x0364 / 4];
        kd[6] = s_reg[0x0370 / 4]; kd[7] = s_reg[0x0374 / 4]; kd[8] = s_reg[0x0378 / 4];
    }
    key = g11_hash(kd, sizeof kd, 3);
    if (!(o = g11_find(g11.depth, g11.ndepth, key))) {
        D3D11_DEPTH_STENCIL_DESC d; ID3D11DepthStencilState *s = NULL;
        memset(&d, 0, sizeof d);
        d.DepthEnable = kd[0] || kd[1];
        d.DepthWriteMask = kd[1] ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        d.DepthFunc = g11_cmp(kd[2]);
        d.StencilEnable = kd[3]; d.StencilWriteMask = (UINT8)kd[4]; d.StencilReadMask = (UINT8)(kd[4] >> 8);
        d.FrontFace.StencilFunc = kd[3] ? g11_cmp(kd[5]) : D3D11_COMPARISON_ALWAYS;
        d.FrontFace.StencilFailOp = kd[3] ? g11_sop(kd[6]) : D3D11_STENCIL_OP_KEEP;
        d.FrontFace.StencilDepthFailOp = kd[3] ? g11_sop(kd[7]) : D3D11_STENCIL_OP_KEEP;
        d.FrontFace.StencilPassOp = kd[3] ? g11_sop(kd[8]) : D3D11_STENCIL_OP_KEEP;
        d.BackFace = d.FrontFace;
        ID3D11Device_CreateDepthStencilState(g11.dev, &d, &s);
        o = g11_add(g11.depth, &g11.ndepth, 128, key, s);
    }
    ID3D11DeviceContext_OMSetDepthStencilState(g11.ctx, (ID3D11DepthStencilState *)o, s_reg[0x0368 / 4] & 0xFF);
    g11.now.depth = (ID3D11DepthStencilState *)o; g11.now.sref = s_reg[0x0368 / 4] & 0xFF;

    memset(kr, 0, sizeof kr);
    if (s_reg[0x0308 / 4]) { kr[0] = s_reg[0x039C / 4]; kr[1] = s_reg[0x03A0 / 4]; }
    if (s_reg[0x0338 / 4] & 1) { kr[2] = 1; kr[3] = s_reg[0x0384 / 4]; kr[4] = s_reg[0x0388 / 4]; }
    kr[5] = (uint32_t)g11.layer;
    key = g11_hash(kr, sizeof kr, 4);
    if (!(o = g11_find(g11.rast, g11.nrast, key))) {
        D3D11_RASTERIZER_DESC d; ID3D11RasterizerState *s = NULL;
        memset(&d, 0, sizeof d);
        d.FillMode = D3D11_FILL_SOLID; d.ScissorEnable = TRUE; d.DepthClipEnable = TRUE; d.MultisampleEnable = g11.msaa > 1;
        d.CullMode = kr[0] == 0x404 ? D3D11_CULL_FRONT : kr[0] == 0x405 ? D3D11_CULL_BACK : D3D11_CULL_NONE;
        d.FrontCounterClockwise = kr[1] != 0x900;
        if (kr[2]) { float f, u; memcpy(&f, &kr[3], 4); memcpy(&u, &kr[4], 4); d.SlopeScaledDepthBias = f; d.DepthBias = (INT)u; }
        d.DepthBias -= 24 * (INT)kr[5]; d.SlopeScaledDepthBias -= 0.25f * (float)kr[5];          /* see g11_layer */
        ID3D11Device_CreateRasterizerState(g11.dev, &d, &s);
        o = g11_add(g11.rast, &g11.nrast, 128, key, s);
    }
    ID3D11DeviceContext_RSSetState(g11.ctx, (ID3D11RasterizerState *)o);
    g11.now.rast = (ID3D11RasterizerState *)o;
}

static ID3D11SamplerState *g11_sampler(const Texture *t)
{
    uint32_t k[4], min = t->filter >> 16 & 0xFF, mag = t->filter >> 24 & 0xF, i;
    uint64_t key;
    void *o;
    k[0] = t->addr_u; k[1] = t->addr_v; k[2] = (t->filter & 0x1FFF) | min << 16 | mag << 24; k[3] = t->border_color ? t->border : 0;
    key = g11_hash(k, sizeof k, 5);
    if ((o = g11_find(g11.samp, g11.nsamp, key))) return (ID3D11SamplerState *)o;
    {
        D3D11_SAMPLER_DESC d; ID3D11SamplerState *s = NULL;
        int minl = min == 2 || min == 4 || min == 6, magl = mag == 2, mipl = min == 5 || min == 6;
        D3D11_TEXTURE_ADDRESS_MODE a[2];
        for (i = 0; i < 2; i++)
            a[i] = k[i] == 1 ? D3D11_TEXTURE_ADDRESS_WRAP : k[i] == 2 ? D3D11_TEXTURE_ADDRESS_MIRROR
                 : k[i] == 4 && t->border_color ? D3D11_TEXTURE_ADDRESS_BORDER : D3D11_TEXTURE_ADDRESS_CLAMP;
        memset(&d, 0, sizeof d);
        d.Filter = (D3D11_FILTER)((minl ? 0x10 : 0) | (magl ? 0x4 : 0) | (mipl ? 0x1 : 0));
        d.AddressU = a[0]; d.AddressV = a[1]; d.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        d.MipLODBias = (float)((int32_t)(t->filter << 19) >> 19) / 256.0f;
        d.MaxAnisotropy = 1;
        if (g11.aniso > 1 && min >= 3 && minl && magl) { d.Filter = D3D11_FILTER_ANISOTROPIC; d.MaxAnisotropy = g11.aniso; }
        d.ComparisonFunc = D3D11_COMPARISON_NEVER;
        d.MaxLOD = min >= 3 ? D3D11_FLOAT32_MAX : 0.0f;
        for (i = 0; i < 4; i++) d.BorderColor[i] = ((t->border >> (i == 3 ? 24 : 16 - 8 * i)) & 0xFF) / 255.0f;
        ID3D11Device_CreateSamplerState(g11.dev, &d, &s);
        return (ID3D11SamplerState *)g11_add(g11.samp, &g11.nsamp, 64, key, s);
    }
}

static void g11_put_cb(ID3D11Buffer *cb, const void *p, size_t n)
{
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(ID3D11DeviceContext_Map(g11.ctx, (ID3D11Resource *)cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, p, n);
        ID3D11DeviceContext_Unmap(g11.ctx, (ID3D11Resource *)cb, 0);
    }
}

static int g11_pixel(int notex)
{
    G11PsKey k; G11PsCb cb; uint64_t key; int i, j; float c[4];
    ID3D11ShaderResourceView *srv[4]; ID3D11SamplerState *smp[4];
    static int no_rc = -1;

    if (no_rc < 0) no_rc = getenv("RECOMP_NO_COMBINERS") != NULL;
    memset(&k, 0, sizeof k); memset(&cb, 0, sizeof cb);
    k.rc = s_gpu.rc_seen && !no_rc;
    k.notex = notex || !s_gpu.texs[0].valid;
    if (k.rc) {
        int n = (int)(s_gpu.rc.control & 0xFF);
        k.notex = 0;
        if (n > 8) n = 8;
        for (i = 0; i < n; i++) {
            k.ci[i] = s_gpu.rc.color_icw[i]; k.ai[i] = s_gpu.rc.alpha_icw[i];
            k.co[i] = s_gpu.rc.color_ocw[i]; k.ao[i] = s_gpu.rc.alpha_ocw[i];
            nv2a_rc_unpack(s_gpu.rc.factor0[i], cb.f0[i]); nv2a_rc_unpack(s_gpu.rc.factor1[i], cb.f1[i]);
        }
        k.f0 = s_gpu.rc.final0; k.f1 = s_gpu.rc.final1; k.control = s_gpu.rc.control & 0x11FF;
        k.control = s_gpu.rc.control; k.stages = s_gpu.rc.stage_program & 0xFFFFF;
        for (i = 0; i < 4; i++) if ((k.stages >> (i * 5) & 31) == 5) k.clip = s_gpu.clip_plane_mode;
        nv2a_rc_unpack(s_gpu.rc.final_c0, cb.fc0); nv2a_rc_unpack(s_gpu.rc.final_c1, cb.fc1);
    }
    if (s_gpu.alpha_test && s_gpu.alpha_func != 0x207) k.alpha = s_gpu.alpha_func;
    nv2a_rc_unpack(s_gpu.fog_color, c);
    cb.fogc[0] = c[2]; cb.fogc[1] = c[1]; cb.fogc[2] = c[0]; cb.fogc[3] = c[3];
    cb.misc[0] = (float)(s_gpu.alpha_ref & 0xFF);
    for (i = 0; i < 4; i++) {
        const Texture *t = &s_gpu.texs[i];
        uint32_t m = k.rc ? k.stages >> (i * 5) & 31 : (i == 0 && !k.notex);
        srv[i] = m >= 1 && m <= 3 ? g11_texture(t) : g11.white;
        smp[i] = g11_sampler(t);
        cb.scale[i][0] = cb.scale[i][1] = 1.0f;
        if (!tex_size_from_format(t->color) && t->width && t->height) {
            uint32_t w = t->width, h = t->height;
            for (j = 0; j < g11.nrt; j++)          /* a surface may be larger than the view of it */
                if (srv[i] == g11.rt[j].s.copy_srv) { w = g11.rt[j].w; h = g11.rt[j].h; }
            cb.scale[i][0] = 1.0f / (float)w; cb.scale[i][1] = 1.0f / (float)h;
        }
    }
    key = g11_hash(&k, sizeof k, 6);
    for (i = 0; i < g11.nps; i++) if (g11.ps[i].key == key) break;
    if (i == g11.nps) {
        ID3DBlob *code;
        if (g11.nps == 512) { for (j = 0; j < 512; j++) REL(g11.ps[j].ps); g11.nps = i = 0; g11.list[g11.cur].bad = 1; }
        g11.ps[i].key = key; g11.ps[i].ps = NULL; g11.nps++;
        if ((code = g11_ps_source(&k))) {
            ID3D11Device_CreatePixelShader(g11.dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &g11.ps[i].ps);
            REL(code);
        }
    }
    if (!g11.ps[i].ps) return 0;
    g11_put_cb(g11.cb_ps, &cb, sizeof cb);
    ID3D11DeviceContext_PSSetShader(g11.ctx, g11.ps[i].ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(g11.ctx, 0, 1, &g11.cb_ps);
    ID3D11DeviceContext_PSSetShaderResources(g11.ctx, 0, 4, srv);
    ID3D11DeviceContext_PSSetSamplers(g11.ctx, 0, 4, smp);
    g11.now.ps = g11.ps[i].ps; g11.now.pcb = cb; g11.now.key ^= key;
    for (i = 0; i < 4; i++) {
        g11.now.srv[i] = srv[i]; g11.now.smp[i] = smp[i]; g11.now.srv_rt[i] = -1;
        for (j = 0; j < g11.nrt; j++) if (srv[i] == g11.rt[j].s.copy_srv) g11.now.srv_rt[i] = j;
    }
    return 1;
}

/* Reserve space in a ring buffer; returns the write pointer and byte offset. */
static void *g11_ring(ID3D11Buffer *b, uint32_t *at, uint32_t cap, uint32_t bytes, uint32_t align, uint32_t *off)
{
    D3D11_MAPPED_SUBRESOURCE m;
    uint32_t o = (*at + align - 1) / align * align;
    D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (bytes > cap) return NULL;
    if (o + bytes > cap) { o = 0; mode = D3D11_MAP_WRITE_DISCARD; if (*at != cap) g11.list[g11.cur].bad = 1; }
    if (FAILED(ID3D11DeviceContext_Map(g11.ctx, (ID3D11Resource *)b, 0, mode, 0, &m))) return NULL;
    *at = o + bytes; *off = o;
    return (uint8_t *)m.pData + o;
}

/* The batch as a triangle list of vertex indices less `base`. */
static uint32_t g11_indices(uint32_t *o, const uint32_t *ix, uint32_t n, uint32_t base)
{
    uint32_t i, k = 0;
#define T3(a, b, c) (o[k] = ix[a] - base, o[k + 1] = ix[b] - base, o[k + 2] = ix[c] - base, k += 3)
    switch (s_gpu.prim) {
    case NV_PRIM_TRIANGLES: for (i = 0; i + 2 < n; i += 3) T3(i, i + 1, i + 2); break;
    case NV_PRIM_TRIANGLE_STRIP:
        for (i = 0; i + 2 < n; i++) {
            if (ix[i] == ix[i + 1] || ix[i + 1] == ix[i + 2] || ix[i] == ix[i + 2]) continue;   /* stitching */
            if (i & 1) T3(i + 1, i, i + 2); else T3(i, i + 1, i + 2);
        }
        break;
    case NV_PRIM_TRIANGLE_FAN: case NV_PRIM_POLYGON: for (i = 1; i + 1 < n; i++) T3(0, i, i + 1); break;
    case NV_PRIM_QUADS: for (i = 0; i + 3 < n; i += 4) { T3(i, i + 1, i + 2); T3(i, i + 2, i + 3); } break;
    case NV_PRIM_QUAD_STRIP: for (i = 0; i + 3 < n; i += 2) { T3(i, i + 1, i + 3); T3(i, i + 3, i + 2); } break;
    default: g11_once(9, "primitive %u not drawn", s_gpu.prim); break;
    }
#undef T3
    return k;
}

static DXGI_FORMAT g11_attr_format(const VertexAttr *a)
{
    static const DXGI_FORMAT fl[4] = { DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32_FLOAT, DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT };
    uint32_t n = a->size > 4 ? 4 : a->size;
    switch (a->type) {
    case 0: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case 1: return n == 1 ? DXGI_FORMAT_R16_SNORM : n == 2 ? DXGI_FORMAT_R16G16_SNORM : DXGI_FORMAT_R16G16B16A16_SNORM;
    case 2: return fl[n - 1];
    case 4: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case 5: return n == 1 ? DXGI_FORMAT_R16_SINT : n == 2 ? DXGI_FORMAT_R16G16_SINT : DXGI_FORMAT_R16G16B16A16_SINT;
    case 6: return DXGI_FORMAT_R32_UINT;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

/* Bind the title's own program and its vertex streams. 0: take the CPU path. */
static int g11_vertex_native(uint32_t lo, uint32_t count, G11DrawCb *cb)
{
    uint32_t start, rev, cxt, i, g, ngrp = 0, fogmode = s_gpu.fog_enable ? s_gpu.fog_mode : 0;
    const uint32_t (*prog)[4] = nv2a_vsh_program(&start, &rev, &cxt);
    G11Attr at[16];
    struct { uint32_t base, stride, end; } grp[16];
    ID3D11Buffer *bufs[16]; UINT strides[16], offs[16];
    D3D11_INPUT_ELEMENT_DESC el[16]; UINT nel = 0;
    uint64_t key; int v, l;

    if (cxt) return 0;
    if (!g11.prog_valid || g11.prog_rev != rev) {
        for (i = start; i < NV2A_VSH_SLOTS && !(prog[i][3] & 1); i++) ;
        if (i == NV2A_VSH_SLOTS) return 0;
        g11.prog_hash = g11_hash(prog[start], (i - start + 1) * 16, 7);
        g11.prog_rev = rev; g11.prog_valid = 1;
    }
    memset(at, 0, sizeof at); memset(el, 0, sizeof el);
    if (fogmode && (fogmode < 0x800 || fogmode > 0x804)) fogmode = 0x2601;
    for (i = 0; i < 16; i++) {
        const VertexAttr *a = &s_gpu.attr[i];
        uint32_t bytes;
        memcpy(cb->imm[i], s_gpu.imm_attr[i], 16);
        if (!a->size) continue;
        if (!a->stride || (!s_gpu.inline_active && !a->offset)) {
            cb->imm[i][0] = cb->imm[i][1] = cb->imm[i][2] = 0.0f; cb->imm[i][3] = 1.0f;
            continue;
        }
        if (g11_attr_format(a) == DXGI_FORMAT_UNKNOWN || (a->offset & 3)) return 0;
        bytes = attr_elem_bytes(a);
        for (g = 0; g < ngrp; g++)
            if (grp[g].stride == a->stride && a->offset < grp[g].base + a->stride && grp[g].base < a->offset + a->stride) break;
        if (g == ngrp) { grp[g].base = a->offset; grp[g].stride = a->stride; grp[g].end = a->offset + bytes; ngrp++; }
        if (a->offset < grp[g].base) grp[g].base = a->offset;
        if (a->offset + bytes > grp[g].end) grp[g].end = a->offset + bytes;
        at[i].kind = (uint8_t)(a->type + 1); at[i].size = (uint8_t)a->size; at[i].slot = (uint8_t)g;
    }
    if (!ngrp) return 0;
    for (i = 0; i < 16; i++)
        if (at[i].kind) {
            uint32_t o = s_gpu.attr[i].offset - grp[at[i].slot].base;
            if (o > 255) return 0;
            at[i].off = (uint8_t)o;
            el[nel].SemanticName = "ATTR"; el[nel].SemanticIndex = i; el[nel].Format = g11_attr_format(&s_gpu.attr[i]);
            el[nel].InputSlot = at[i].slot; el[nel].AlignedByteOffset = o; nel++;
        }
    key = g11_hash(at, sizeof at, g11.prog_hash + fogmode);
    for (v = 0; v < g11.nvs; v++) if (g11.vs[v].key == key) break;
    if (v == g11.nvs) {
        if (g11.nvs == 256) { for (l = 0; l < 256; l++) { REL(g11.vs[l].vs); REL(g11.vs[l].code); } g11.nvs = v = 0; g11.list[g11.cur].bad = 1; }
        g11.vs[v].key = key; g11.vs[v].vs = NULL; g11.nvs++;
        memset(g11.vs[v].uses, 0, sizeof g11.vs[v].uses);       /* the constants this program can read */
        g11.vs[v].uses[NV2A_VSH_CONSTANTS] = 255;
        for (i = start; i < NV2A_VSH_SLOTS; i++) {
            uint32_t c = prog[i][1] >> 13 & 0xFF, last = prog[i][3] >> 1 & 1 ? NV2A_VSH_CONSTANTS - 1 : c;
            if ((prog[i][2] >> 26 & 3) == 3 || (prog[i][2] >> 11 & 3) == 3 || (prog[i][3] >> 28 & 3) == 3) {
                if (last != c && c < g11.vs[v].uses[NV2A_VSH_CONSTANTS]) g11.vs[v].uses[NV2A_VSH_CONSTANTS] = (uint8_t)c;
                for (; c <= last && c < NV2A_VSH_CONSTANTS; c++) g11.vs[v].uses[c] = 1;
            }
            if (prog[i][3] & 1) break;
        }
        if ((g11.vs[v].code = g11_vs_source(prog, start, at, fogmode)))
            ID3D11Device_CreateVertexShader(g11.dev, ID3D10Blob_GetBufferPointer(g11.vs[v].code),
                                            ID3D10Blob_GetBufferSize(g11.vs[v].code), NULL, &g11.vs[v].vs);
    }
    if (!g11.vs[v].vs) return 0;
    for (l = 0; l < g11.nil; l++) if (g11.il[l].key == key) break;
    if (l == g11.nil) {
        if (g11.nil == 512) { for (l = 0; l < 512; l++) REL(g11.il[l].il); g11.nil = l = 0; g11.list[g11.cur].bad = 1; }
        g11.il[l].key = key; g11.il[l].il = NULL; g11.nil++;
        ID3D11Device_CreateInputLayout(g11.dev, el, nel, ID3D10Blob_GetBufferPointer(g11.vs[v].code),
                                       ID3D10Blob_GetBufferSize(g11.vs[v].code), &g11.il[l].il);
    }
    if (!g11.il[l].il) return 0;
    for (g = 0; g < ngrp; g++) {
        uint64_t src = (uint64_t)grp[g].base + (uint64_t)lo * grp[g].stride;
        uint64_t bytes = (uint64_t)(count - 1) * grp[g].stride + (grp[g].end - grp[g].base);
        const uint8_t *p; void *d;
        if (bytes > G11_VB_BYTES / 2) return 0;
        if (s_gpu.inline_active) {
            if (src + bytes > (uint64_t)s_gpu.inline_count * 4) return 0;
            p = (const uint8_t *)s_gpu.inline_buf + src;
        } else {
            if (!guest_span_ok(src, (uint32_t)bytes)) return 0;
            p = (const uint8_t *)xbox_GetMemoryOffset() + src;
        }
        if (!(d = g11_ring(g11.vb, &g11.vb_at, G11_VB_BYTES, (uint32_t)bytes + 16, 16, &offs[g]))) return 0;
        memcpy(d, p, (size_t)bytes);
        ID3D11DeviceContext_Unmap(g11.ctx, (ID3D11Resource *)g11.vb, 0);
        bufs[g] = g11.vb; strides[g] = grp[g].stride;
    }
    ID3D11DeviceContext_IASetInputLayout(g11.ctx, g11.il[l].il);
    ID3D11DeviceContext_IASetVertexBuffers(g11.ctx, 0, ngrp, bufs, strides, offs);
    ID3D11DeviceContext_VSSetShader(g11.ctx, g11.vs[v].vs, NULL, 0);
    g11.now.vs = g11.vs[v].vs; g11.now.il = g11.il[l].il; g11.now.ngrp = ngrp; g11.now.uses = g11.vs[v].uses;
    memcpy(g11.now.strides, strides, ngrp * sizeof *strides); memcpy(g11.now.offs, offs, ngrp * sizeof *offs);
    g11.now.key = key; g11.now.key2 = s_gpu.inline_active ? 1 : grp[0].base + (uint64_t)lo * grp[0].stride;
    if (!g11.const_valid || g11.const_rev != nv2a_vsh_constant_revision()) {
        g11_put_cb(g11.cb_const, nv2a_vsh_constant(0), NV2A_VSH_CONSTANTS * 16);
        g11.const_rev = nv2a_vsh_constant_revision(); g11.const_valid = 1;
    }
    return 1;
}

/* Vertices already transformed by the CPU, through a pass-through shader. */
static int g11_vertex_cpu(uint32_t lo, uint32_t count)
{
    static ID3D11VertexShader *vs; static ID3D11InputLayout *il; static int tried;
    uint32_t i, off, stride = sizeof(Nv2aVshOutput);
    Nv2aVshOutput *d;
    if (!tried) {
        static const char body[] =
            "O main(float4 p:ATTR0, float4 a:ATTR1, float4 b:ATTR2, float4 f:ATTR3, float4 t0:ATTR4, float4 t1:ATTR5,\n"
            " float4 t2:ATTR6, float4 t3:ATTR7) { O o; o.p = clippos(p); o.d0 = a; o.d1 = b; o.fog = f.x;\n"
            " o.t0 = t0; o.t1 = t1; o.t2 = t2; o.t3 = t3; return o; }\n";
        D3D11_INPUT_ELEMENT_DESC el[8]; char src[4096]; ID3DBlob *code;
        tried = 1;
        memset(el, 0, sizeof el);
        for (i = 0; i < 8; i++) { el[i].SemanticName = "ATTR"; el[i].SemanticIndex = i; el[i].Format = DXGI_FORMAT_R32G32B32A32_FLOAT; el[i].AlignedByteOffset = i * 16; }
        snprintf(src, sizeof src, "%s%s", g11_vs_out, body);
        if ((code = g11_compile(src, "vs_4_0"))) {
            ID3D11Device_CreateVertexShader(g11.dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &vs);
            ID3D11Device_CreateInputLayout(g11.dev, el, 8, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), &il);
            REL(code);
        }
    }
    if (!vs || !il || count > NV_MAX_INDICES) return 0;
    if (!s_xf && !(s_xf = (Nv2aVshOutput *)calloc(NV_MAX_INDICES, sizeof *s_xf))) return 0;
    for (i = 0; i < count; i++) {
        if (!transform_vertex(lo + i, &s_xf[i])) return 0;
        s_xf[i].fog[0] = fog_factor(s_xf[i].fog[0]);
        if (!batch_uses_program() && tex_size_from_format(s_gpu.texs[0].color) == 0) { /* texel units already */ }
    }
    if (!(d = (Nv2aVshOutput *)g11_ring(g11.vb, &g11.vb_at, G11_VB_BYTES, count * stride, 16, &off))) return 0;
    memcpy(d, s_xf, (size_t)count * stride);
    ID3D11DeviceContext_Unmap(g11.ctx, (ID3D11Resource *)g11.vb, 0);
    ID3D11DeviceContext_IASetInputLayout(g11.ctx, il);
    ID3D11DeviceContext_IASetVertexBuffers(g11.ctx, 0, 1, &g11.vb, &stride, &off);
    ID3D11DeviceContext_VSSetShader(g11.ctx, vs, NULL, 0);
    g11.now.vs = vs; g11.now.il = il; g11.now.ngrp = 1; g11.now.strides[0] = stride; g11.now.offs[0] = off; g11.now.uses = NULL;
    g11.cpu_draws++;
    return 1;
}

/* The order a mesh's vertices are used in, which tells one mesh from another of the same size. */
static uint64_t g11_hash_order(uint32_t lo, uint32_t n, uint64_t h)
{
    uint32_t i;
    for (i = 0; i < n; i++) h = (h ^ (s_gpu.idx[i] - lo)) * 0x100000001B3ull;
    return h;
}

/* Add the batch just drawn to the frame's record. */
static void g11_record(uint32_t lo, uint32_t n, uint32_t count, uint32_t ib_off, const G11DrawCb *cb)
{
    G11List *l = &g11.list[g11.cur]; G11Op *o = g11_push(G11_DRAW);
    static uint32_t rev; static int konst; static G11List *in;
    if (!o) return;
    *o = g11.now;
    o->op = G11_DRAW; o->match = -1; o->cb = *cb; o->count = count; o->ib_off = ib_off; o->konst = -1; o->taken = 0;
    if (!o->uses) return;
    if (in != l || !l->nk || rev != nv2a_vsh_constant_revision()) {
        if (l->nk == l->kcap) {
            int cap = l->kcap ? l->kcap * 2 : 512;
            void *p = realloc(l->k, sizeof *l->k * (size_t)cap);
            if (!p) { l->bad = 1; return; }
            l->k = p; l->kcap = cap;
        }
        memcpy(l->k[l->nk], nv2a_vsh_constant(0), sizeof *l->k);
        konst = l->nk++; rev = nv2a_vsh_constant_revision(); in = l;
    }
    o->konst = konst;
    {   /* key: this very mesh; key2: a mesh like it, for vertices the title rewrites elsewhere */
        uint64_t mesh[2]; Nv2aVshOutput v;
        mesh[0] = o->key2; mesh[1] = s_gpu.texs[0].valid ? s_gpu.texs[0].offset : 0;
        o->key2 = o->key ^ ((uint64_t)n * 0x9E3779B97F4A7C15ull) ^ (mesh[1] * 0xD6E8FEB86659FD93ull);
        if (o->uses[NV2A_VSH_CONSTANTS] <= NV2A_VSH_CONSTANTS - 4)    /* with bones, a like mesh must be the same one: its bones are numbered its own way */
            o->key2 = g11_hash_order(lo, n, o->key2);
        o->key = g11_hash(mesh, sizeof mesh, o->key2);
        memset(&v, 0, sizeof v);
        if (transform_vertex(lo, &v)) memcpy(o->pos, v.pos, sizeof o->pos);
    }
}

/* The register titles built with the XDK's usual layout keep object-to-screen in (four rows). */
#define G11_OBJECT 2

/* Pieces laid flat on others: a line of ink on a stair, a shadow on a floor. Drawn after what they lie on
 * and in the very same plane, they are meant to win the depth test by being equal. But the two are cut into
 * different triangles, so rounding makes them a few units more or less than equal, and they flicker as the
 * camera moves; the more so with many more pixels than the title was made for. So find them, by the
 * triangles of one mesh lying in the plane of an earlier one's and over it, and draw each a hair nearer
 * than what it is on. A mesh can be a handrail and also the ink under its post, so it goes by triangle: those
 * that lie flat are moved to the end of the list t, and *tail is how many indices they are. Returns how many
 * deep they are: 0 for nearly everything. */
#define G11_FLATS 32768
typedef struct { const float *v[3]; float n[3], d, lo[3], hi[3]; int next; uint32_t group, side; uint16_t draw; uint8_t layer; } G11Flat;
/* Which list a plane is kept in: by its object, the way it faces and how far out it is. */
static uint32_t g11_flat_slot(uint32_t group, uint32_t side, float d)
{
    uint32_t h = (group ^ side * 0x9E3779B1u) + (uint32_t)(int)floorf(d * 256.0f) * 0x85EBCA6Bu;
    return (h ^ h >> 15) * 0xC2B2AE35u >> 20;
}
/* Whether two triangles in one plane cover any of the same ground: side by side does not count. */
static int g11_flat_over(const G11Flat *a, const G11Flat *b)
{
    int turn, i, j, c;
    for (turn = 0; turn < 2; turn++) {
        const G11Flat *p = turn ? b : a, *q = turn ? a : b;
        for (i = 0; i < 3; i++) {
            const float *s = p->v[i], *e = p->v[(i + 1) % 3]; float d[3], in[3], l, far_in = -1e30f;
            for (c = 0; c < 3; c++) d[c] = e[c] - s[c];
            in[0] = p->n[1] * d[2] - p->n[2] * d[1]; in[1] = p->n[2] * d[0] - p->n[0] * d[2]; in[2] = p->n[0] * d[1] - p->n[1] * d[0];
            l = sqrtf(in[0] * in[0] + in[1] * in[1] + in[2] * in[2]);
            for (j = 0; j < 3; j++) {
                float r = (q->v[j][0] - s[0]) * in[0] + (q->v[j][1] - s[1]) * in[1] + (q->v[j][2] - s[2]) * in[2];
                if (r > far_in) far_in = r;
            }
            if (far_in <= 0.001f * l) return 0;       /* all of it outside this edge */
        }
    }
    return 1;
}

static int g11_layer(uint32_t *t, uint32_t k, uint32_t base, uint32_t *tail)
{
    static G11Flat f[G11_FLATS]; static int head[4096], nf, draw; static uint32_t flip = 0xFFFFFFFFu;
    static uint32_t lifted[12000]; static uint8_t deep[4000];
    const VertexAttr *a = &s_gpu.attr[0]; const uint8_t *mem = (const uint8_t *)xbox_GetMemoryOffset();
    uint32_t i, j, group, up = 0, keep = 0; int layer = 0, first;

    *tail = 0;

    if (flip != g11.flips) { flip = g11.flips; nf = draw = 0; memset(head, 255, sizeof head); }
    if (!g11.flat || !g11.now.uses || !g11.now.uses[G11_OBJECT + 3] || g11.now.uses[NV2A_VSH_CONSTANTS] != 255) return 0;
    if (!s_gpu.depth_test || s_gpu.depth_func != 0x203 || (s_reg[0x0338 / 4] & 1)) return 0;
    if (s_reg[0x0308 / 4] && s_reg[0x039C / 4] != 0x404 + (s_reg[0x03A0 / 4] != 0x900)) return 0;        /* inside out: an outline's shell */
    if (a->type != 2 || a->size != 3 || !a->stride || s_gpu.inline_active || !a->offset || k > 12000) return 0;
    first = nf; draw++; memset(deep, 0, k / 3);
    group = (uint32_t)g11_hash(nv2a_vsh_constant(G11_OBJECT), 64, a->offset);
    for (i = 0; i + 2 < k && nf < G11_FLATS; i += 3) {
        const float *v[3]; float e1[3], e2[3], l; G11Flat *q = &f[nf]; int c, probe, best = 0;
        for (j = 0; j < 3; j++) {
            uint64_t at = (uint64_t)a->offset + ((uint64_t)base + t[i + j]) * a->stride;
            if ((at & 3) || !guest_span_ok(at, 12)) return 0;
            q->v[j] = v[j] = (const float *)(mem + at);
        }
        for (c = 0; c < 3; c++) {
            e1[c] = v[1][c] - v[0][c]; e2[c] = v[2][c] - v[0][c];
            q->lo[c] = fminf(v[0][c], fminf(v[1][c], v[2][c])); q->hi[c] = fmaxf(v[0][c], fmaxf(v[1][c], v[2][c]));
        }
        q->n[0] = e1[1] * e2[2] - e1[2] * e2[1]; q->n[1] = e1[2] * e2[0] - e1[0] * e2[2]; q->n[2] = e1[0] * e2[1] - e1[1] * e2[0];
        l = sqrtf(q->n[0] * q->n[0] + q->n[1] * q->n[1] + q->n[2] * q->n[2]);
        if (!(l > 1e-9f)) continue;
        for (c = 0; c < 3; c++) q->n[c] /= l;
        q->d = q->n[0] * v[0][0] + q->n[1] * v[0][1] + q->n[2] * v[0][2];
        if (!(fabsf(q->d) < 1e6f)) continue;
        q->group = group; q->draw = (uint16_t)draw;
        c = fabsf(q->n[1]) > 0.61f ? 1 : fabsf(q->n[0]) > 0.63f ? 0 : 2;
        q->side = (uint32_t)c * 2 + (q->n[c] > 0);
        for (probe = 0; probe < 2; probe++) {              /* two lists when the plane is at the edge of one */
            uint32_t h0 = g11_flat_slot(group, q->side, q->d - 0.0005f), h1 = g11_flat_slot(group, q->side, q->d + 0.0005f);
            int m;
            if (probe && h1 == h0) break;
            for (m = head[probe ? h1 : h0]; m >= 0; m = f[m].next) {
                const G11Flat *u = &f[m];
                if (u->draw == draw || u->group != group || fabsf(u->d - q->d) > 0.0005f || u->layer + 1 <= best) continue;
                if (u->n[0] * q->n[0] + u->n[1] * q->n[1] + u->n[2] * q->n[2] < 0.99999f) continue;
                for (j = 0; j < 3; j++) if (u->lo[j] > q->hi[j] - 1e-4f && u->lo[j] > q->lo[j] + 1e-4f) break; else if (u->hi[j] < q->lo[j] + 1e-4f && u->hi[j] < q->hi[j] - 1e-4f) break;
                if (j == 3 && g11_flat_over(u, q)) best = u->layer + 1;
            }
        }
        deep[i / 3] = q->layer = (uint8_t)(best > 7 ? 7 : best);
        if (best > layer) layer = best > 7 ? 7 : best;
        nf++;
    }
    if (layer) {
        for (i = 0; i + 2 < k; i += 3) if (deep[i / 3]) up += 3;
        if (s_gpu.blend_enable) up = up * 2 >= k ? k : 0;            /* see-through: its order matters, so all or none */
        if (!up) layer = 0;
    }
    if (up && up < k)
        for (i = 0, j = 0; i + 2 < k; i += 3) {
            uint32_t *o = deep[i / 3] ? &lifted[j] : &t[keep];
            o[0] = t[i]; o[1] = t[i + 1]; o[2] = t[i + 2];
            if (deep[i / 3]) j += 3; else keep += 3;
        }
    if (up && up < k) memcpy(t + keep, lifted, up * 4);
    *tail = up;
    for (i = (uint32_t)first; i < (uint32_t)nf; i++) {
        int *h = &head[g11_flat_slot(f[i].group, f[i].side, f[i].d)];
        f[i].layer = (uint8_t)(up == k || f[i].layer ? layer : 0); f[i].next = *h; *h = (int)i;
    }
    return layer;
}

static void g11_batch(void)
{
    uint32_t n = s_gpu.idx_count, lo = 0xFFFFFFFFu, hi = 0, i, k, off, *ib;
    double t0 = g11_ms();
    G11DrawCb cb; ID3D11Buffer *vcb[2]; int native = 0, program = batch_uses_program();
    static int force_cpu = -1; static uint32_t *t, cap; uint32_t tail = 0; int layer;

    if (force_cpu < 0) force_cpu = getenv("RECOMP_GPU_CPU_VERTS") != NULL;
    if (n < 3) return;
    for (i = 0; i < n; i++) { uint32_t x = s_gpu.idx[i]; if (x < lo) lo = x; if (x > hi) hi = x; }
    if (hi - lo >= NV_MAX_INDICES) { g11_once(10, "batch spans %u vertices", hi - lo); return; }
    if (!program && !batch_is_ffp()) { g11_once(11, "pre-transformed batch without a program skipped"); return; }
    if (s_gpu.zpass_enable) g11_once(12, "visibility test asked for; reports stay 0");
    if (!g11_target()) return;
    memset(&cb, 0, sizeof cb);
    cb.vp[0] = 2.0f / (float)g11.cur_rt->w; cb.vp[1] = 2.0f / (float)g11.cur_rt->h; cb.vp[2] = g11_zscale();
    cb.fog[0] = s_gpu.fog_param[0]; cb.fog[1] = s_gpu.fog_param[1];
    if (program && !force_cpu && s_gpu.aa_sx == 1.0f && s_gpu.aa_sy == 1.0f)
        native = g11_vertex_native(lo, hi - lo + 1, &cb);
    if (!native && !g11_vertex_cpu(lo, hi - lo + 1)) return;
    if (!g11_pixel(!program && !(texcoord_attr()->offset && texcoord_attr()->stride))) return;
    if (cap < n * 3) { uint32_t *q = realloc(t, n * 12); if (!q) return; t = q; cap = n * 3; }
    k = g11_indices(t, s_gpu.idx, n, lo);
    layer = native ? g11_layer(t, k, lo, &tail) : 0;
    if (!(ib = (uint32_t *)g11_ring(g11.ib, &g11.ib_at, G11_IB_BYTES, n * 3 * 4, 4, &off))) return;
    memcpy(ib, t, k * 4);
    ID3D11DeviceContext_Unmap(g11.ctx, (ID3D11Resource *)g11.ib, 0);
    g11.ib_at = off + k * 4;
    if (k) {
        g11_put_cb(g11.cb_draw, &cb, sizeof cb);
        vcb[0] = g11.cb_const; vcb[1] = g11.cb_draw;
        ID3D11DeviceContext_VSSetConstantBuffers(g11.ctx, 0, 2, vcb);
        ID3D11DeviceContext_IASetIndexBuffer(g11.ctx, g11.ib, DXGI_FORMAT_R32_UINT, 0);
        ID3D11DeviceContext_IASetPrimitiveTopology(g11.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        if (tail == k) tail = 0;                       /* all of it, or none: one draw */
        g11.now.rast2 = NULL; g11.now.count2 = tail;
        if (tail) {
            g11.layer = layer; g11_states(); g11.now.rast2 = g11.now.rast;
            ID3D11DeviceContext_DrawIndexed(g11.ctx, tail, off / 4 + k - tail, 0);
        }
        g11.layer = tail ? 0 : layer;
        g11_states();
        ID3D11DeviceContext_DrawIndexed(g11.ctx, k - tail, off / 4, 0);
        g11_record(lo, n, k, off / 4, &cb);
        g11.cur_rt->dirty = g11.cur_rt->copy_stale = 1;
        s_gpu.tris_drawn += k / 3;
        note_drawn();
    }
    if (program) { s_gpu.batches_program++; s_gpu.verts_program += n; } else s_gpu.batches_ffp++;
    g11.draws++;
    g11.ms_draw += g11_ms() - t0;
}

static void gpu_batch(void)
{
    AcquireSRWLockExclusive(&g11_lock);
    g11.now.key = 0;
    g11_batch();
    ReleaseSRWLockExclusive(&g11_lock);
}

/* ---- in-between frames -------------------------------------------------- */

static float g11_travel(const G11Op *a, const G11Op *b)
{
    float dx = a->pos[0] - b->pos[0], dy = a->pos[1] - b->pos[1], w = a->pos[3] > b->pos[3] ? a->pos[3] : b->pos[3], d;
    d = fabsf(dx) + fabsf(dy) + (w > 0 ? 100.0f * fabsf(a->pos[3] - b->pos[3]) / w : 0.0f);
    return d < 1e6f ? d : 1e6f;                       /* NaN too */
}

static int g11_in_view(const G11Op *o)
{
    return o->pos[3] > 0.0f && o->pos[0] > -100.0f && o->pos[0] < 740.0f && o->pos[1] > -100.0f && o->pos[1] < 580.0f;
}


/* The camera: most of a scene is placed in the world already, so its object matrix is the camera's own,
 * and it is the one most draws share. With it, every object's place in the world can be told. */
static void g11_find_eye(G11List *l)
{
    static struct { uint64_t h; int n, op; } t[512];
    int i, best = -1, draws = 0; const float (*m)[4]; const float *p, *q, *w; double det; G11Eye *e = &l->eye;

    memset(t, 0, sizeof t); e->ok = 0;
    for (i = 0; i < l->n; i++) {
        G11Op *o = &l->op[i]; uint64_t h; uint32_t s; int tries;
        o->placed = 0;
        if (o->op != G11_DRAW || o->konst < 0 || !o->uses[G11_OBJECT] || !o->uses[G11_OBJECT + 3]) continue;
        m = (const float (*)[4])l->k[o->konst] + G11_OBJECT;
        if (fabsf(m[3][0]) + fabsf(m[3][1]) + fabsf(m[3][2]) < 1e-6f) continue;       /* flat: no perspective */
        draws++;
        h = g11_hash(m, 64, 1) | 1;
        for (s = (uint32_t)h & 511, tries = 0; t[s].h && t[s].h != h && tries < 512; tries++) s = (s + 1) & 511;
        if (t[s].h && t[s].h != h) continue;
        t[s].h = h; t[s].op = i;
        if (++t[s].n > (best < 0 ? 0 : t[best].n)) best = (int)s;
    }
    if (best < 0 || t[best].n < 6 || t[best].n * 5 < draws) return;
    memcpy(e->m, l->k[l->op[t[best].op].konst] + G11_OBJECT, sizeof e->m);
    p = e->m[0]; q = e->m[1]; w = e->m[3];
    e->inv[0][0] = (double)q[1] * w[2] - (double)q[2] * w[1]; e->inv[0][1] = (double)w[1] * p[2] - (double)w[2] * p[1]; e->inv[0][2] = (double)p[1] * q[2] - (double)p[2] * q[1];
    e->inv[1][0] = (double)q[2] * w[0] - (double)q[0] * w[2]; e->inv[1][1] = (double)w[2] * p[0] - (double)w[0] * p[2]; e->inv[1][2] = (double)p[2] * q[0] - (double)p[0] * q[2];
    e->inv[2][0] = (double)q[0] * w[1] - (double)q[1] * w[0]; e->inv[2][1] = (double)w[0] * p[1] - (double)w[1] * p[0]; e->inv[2][2] = (double)p[0] * q[1] - (double)p[1] * q[0];
    det = p[0] * e->inv[0][0] + p[1] * e->inv[1][0] + p[2] * e->inv[2][0];
    if (!(fabs(det) > 1e-9)) return;
    for (i = 0; i < 9; i++) e->inv[i / 3][i % 3] /= det;
    e->t[0] = p[3]; e->t[1] = q[3]; e->t[2] = w[3];
    e->ok = 1;
    for (i = 0; i < l->n; i++) {
        G11Op *o = &l->op[i]; double x, y, z; int j;
        if (o->op != G11_DRAW || o->konst < 0 || !o->uses[G11_OBJECT] || !o->uses[G11_OBJECT + 3]) continue;
        m = (const float (*)[4])l->k[o->konst] + G11_OBJECT;
        if (fabsf(m[3][0]) + fabsf(m[3][1]) + fabsf(m[3][2]) < 1e-6f) continue;
        x = m[0][3] - e->t[0]; y = m[1][3] - e->t[1]; z = m[3][3] - e->t[2];
        for (j = 0; j < 3; j++) o->at[j] = (float)(e->inv[j][0] * x + e->inv[j][1] * y + e->inv[j][2] * z);
        o->placed = 1;
    }
}

/* How unlike are two draws of the same mesh? Distance in the world if known, else on the screen. */
static float g11_apart(const G11Op *a, const G11Op *b, const G11List *la, const G11List *lb)
{
    float d;
    if (a->placed && b->placed) {
        float x = a->at[0] - b->at[0], y = a->at[1] - b->at[1], z = a->at[2] - b->at[2];
        d = sqrtf(x * x + y * y + z * z);
    } else if (a->placed != b->placed)
        return 1e6f;
    else {
        d = g11_travel(a, b);
        if (d >= 1e6f) {                              /* its first vertex says nothing: use the matrix */
            const float (*m)[4] = (const float (*)[4])la->k[a->konst] + G11_OBJECT, (*n)[4] = (const float (*)[4])lb->k[b->konst] + G11_OBJECT;
            d = fabsf(m[0][3] - n[0][3]) + fabsf(m[1][3] - n[1][3]);
        }
    }
    return d < 1e6f ? d : 1e6f;
}

/* Pair this frame's draws with the last one's. 0: they are not the same scene
 * moved on a little (a cut, a new screen, nothing moving), so show it as it is. */
static void g11_rig_up(G11List *c, const G11List *p);
static void g11_find_with(G11List *c);
static void g11_place(const G11Eye *e, const float (*m)[4], float (*w)[4]);
static int g11_match(G11List *c, G11List *p)
{
    static int head[2][1024], chead[2][1024];
    int i, j, pass, round, draws = 0, paired = 0, seen = 0, far_off = 0, moving = 0, cleared = 0;

    if (c->bad || p->bad || !c->n || !p->n) return 0;
    for (i = 0; i < c->n && !cleared; i++) {          /* a frame built on the one before cannot be replayed */
        if (c->op[i].op == G11_DRAW) break;
        cleared = c->op[i].op == G11_CLEAR && (c->op[i].cflags & 0xF0);
    }
    if (!cleared) return 0;
    g11_find_eye(c); g11_find_eye(p);
    memset(head, 255, sizeof head); memset(chead, 255, sizeof chead);
    for (j = 0; j < 2; j++) {
        G11List *l = j ? c : p; int (*h)[1024] = j ? chead : head;
        for (i = l->n - 1; i >= 0; i--) {
            G11Op *o = &l->op[i];
            o->taken = 0;
            if (o->op != G11_DRAW || o->konst < 0) continue;
            o->next = h[0][o->key & 1023]; h[0][o->key & 1023] = i;
            o->next2 = h[1][o->key2 & 1023]; h[1][o->key2 & 1023] = i;
            draws += j;
        }
    }
    /* Many draws can be of one mesh (a row of coins), and which of them are in view changes, so no order
     * can be relied on: two are paired only when each is the other's nearest. */
    for (pass = 0; pass < 2; pass++)
        for (round = 0; round < 6; round++) {
            int made = 0, left = 0;
            for (i = 0; i < c->n; i++) {
                G11Op *o = &c->op[i]; int best = -1, tries = 0, rivals = 0; float bd = 0, limit;
                if (o->op != G11_DRAW || o->konst < 0 || o->match >= 0) continue;
                for (j = head[pass][(pass ? o->key2 : o->key) & 1023]; j >= 0 && tries < 200; j = pass ? p->op[j].next2 : p->op[j].next) {
                    G11Op *q = &p->op[j]; float d;
                    if (pass ? q->key2 != o->key2 : q->key != o->key) continue;
                    rivals++;
                    if (q->taken) continue;
                    d = g11_apart(o, q, c, p); tries++;
                    if (best < 0 || d < bd) { best = j; bd = d; }
                }
                if (best < 0) continue;
                /* Further than anything moves in a frame: it is another one, or it was put somewhere else. */
                limit = !o->placed ? 1e6f : rivals > 1 ? 0.6f : 3.0f;
                if (bd > limit) continue;
                for (j = chead[pass][(pass ? o->key2 : o->key) & 1023], tries = 0; j >= 0 && tries < 200; j = pass ? c->op[j].next2 : c->op[j].next) {
                    G11Op *q = &c->op[j];
                    if (j == i || q->match >= 0 || (pass ? q->key2 != o->key2 : q->key != o->key)) continue;
                    tries++;
                    if (g11_apart(q, &p->op[best], c, p) < bd) break;
                }
                if (j >= 0 && tries < 200) { left = 1; continue; }              /* another has the better claim */
                o->match = best; p->op[best].taken = 1; paired++; made = 1;
                if (!moving && memcmp(c->k[o->konst], p->k[p->op[best].konst], sizeof *c->k)) moving = 1;
                if (g11_in_view(o) && g11_in_view(&p->op[best])) { seen++; if (g11_travel(o, &p->op[best]) > 160.0f) far_off++; }
            }
            if (!made || !left) break;
        }
    if (!draws || !moving) return 0;
    if (paired * 10 < draws * 4 || far_off * 2 > seen) { g11.cuts++; return 0; }
    if (!c->eye.ok && far_off * 7 < seen)             /* a few things jumped: those are not in between */
        for (i = 0; i < c->n; i++) {
            G11Op *o = &c->op[i];
            if (o->match >= 0 && g11_in_view(o) && g11_in_view(&p->op[o->match]) && g11_travel(o, &p->op[o->match]) > 160.0f)
                o->match = -1;
        }
    g11_rig_up(c, p);
    g11_find_with(c);
    return 1;
}

/* A draw with no partner (it has just come into view, or is made afresh each frame): take it to have
 * stood still in the world, and give it the matrix the last frame's camera would have. */
static int g11_stood_still(const G11Op *o, const G11List *c, const G11List *p, float (*a)[4])
{
    const float (*b)[4] = (const float (*)[4])c->k[o->konst] + G11_OBJECT; const G11Eye *e = &c->eye, *f = &p->eye;
    double w[3][4], n[3], x; int i, j, k;
    static const int row[3] = { 0, 1, 3 };
    if (!o->placed || !e->ok || !f->ok) return 0;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 4; j++)
            for (k = 0, w[i][j] = 0; k < 3; k++) w[i][j] += e->inv[i][k] * (b[row[k]][j] - (j == 3 ? e->t[k] : 0));
    for (i = 0; i < 3; i++) n[i] = w[i][0] * w[i][0] + w[i][1] * w[i][1] + w[i][2] * w[i][2];
    x = w[0][0] * w[1][0] + w[0][1] * w[1][1] + w[0][2] * w[1][2];
    if (!(n[0] > 1e-9) || !(fabs(n[1] / n[0] - 1) < 0.05) || !(fabs(n[2] / n[0] - 1) < 0.05) || !(fabs(x) < 0.05 * n[0])) return 0;   /* not this camera's */
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++)
            a[G11_OBJECT + i][j] = (float)(f->m[i][0] * w[0][j] + f->m[i][1] * w[1][j] + f->m[i][2] * w[2][j] + (j == 3 ? f->m[i][3] : 0));
    return 1;
}

/* Rigid motions, for blending matrices: x -> r x + d. */
typedef struct { double u[3], ang, d[3]; } G11Turn;         /* axis, angle, translation */

static int g11_turn_of(double r[3][3], const double d[3], G11Turn *o)
{
    double q[4], tr = r[0][0] + r[1][1] + r[2][2], n; int i, j, k;
    for (i = 0; i < 3; i++)                                    /* a rotation, or there is nothing to turn about */
        for (j = i; j < 3; j++) {
            n = r[i][0] * r[j][0] + r[i][1] * r[j][1] + r[i][2] * r[j][2] - (i == j);
            if (!(fabs(n) < 0.02)) return 0;
        }
    if (tr > 0) {
        n = sqrt(tr + 1) * 2; q[3] = n / 4;
        q[0] = (r[2][1] - r[1][2]) / n; q[1] = (r[0][2] - r[2][0]) / n; q[2] = (r[1][0] - r[0][1]) / n;
    } else {
        i = r[1][1] > r[0][0]; if (r[2][2] > r[i][i]) i = 2;
        j = (i + 1) % 3; k = (i + 2) % 3;
        n = sqrt(fabs(r[i][i] - r[j][j] - r[k][k] + 1)) * 2;
        if (!(n > 1e-6)) return 0;
        q[i] = n / 4; q[3] = (r[k][j] - r[j][k]) / n; q[j] = (r[j][i] + r[i][j]) / n; q[k] = (r[k][i] + r[i][k]) / n;
    }
    if (q[3] < 0) for (i = 0; i < 4; i++) q[i] = -q[i];
    n = sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
    o->ang = 2 * atan2(n, q[3]);
    for (i = 0; i < 3; i++) { o->u[i] = n > 1e-9 ? q[i] / n : i == 0; o->d[i] = d[i]; }
    return 1;
}

/* `t` of the way through the turn: linear moves the origin in a straight line,
 * otherwise the whole motion is one screw, so parts turning together stay together. */
static void g11_turn_at(const G11Turn *m, double t, int linear, double r[3][3], double d[3])
{
    double c = cos(m->ang * t), s = sin(m->ang * t), v = 1 - c, x = m->u[0], y = m->u[1], z = m->u[2]; int i;
    r[0][0] = c + x * x * v; r[0][1] = x * y * v - z * s; r[0][2] = x * z * v + y * s;
    r[1][0] = y * x * v + z * s; r[1][1] = c + y * y * v; r[1][2] = y * z * v - x * s;
    r[2][0] = z * x * v - y * s; r[2][1] = z * y * v + x * s; r[2][2] = c + z * z * v;
    if (linear || m->ang < 1e-3) { for (i = 0; i < 3; i++) d[i] = m->d[i] * t; return; }
    {
        double along = m->d[0] * x + m->d[1] * y + m->d[2] * z, k = 1 / tan(m->ang / 2), f[3], p[3];
        for (i = 0; i < 3; i++) f[i] = m->d[i] - along * m->u[i];
        p[0] = (f[0] + k * (y * f[2] - z * f[1])) / 2; p[1] = (f[1] + k * (z * f[0] - x * f[2])) / 2; p[2] = (f[2] + k * (x * f[1] - y * f[0])) / 2;
        for (i = 0; i < 3; i++) d[i] = p[i] - (r[i][0] * p[0] + r[i][1] * p[1] + r[i][2] * p[2]) + along * t * m->u[i];
    }
}

/* The turned part of a 3x3: its columns made square to each other and of unit length. A mirrored matrix
 * stays mirrored, so that two of them still differ by a plain turn. */
static int g11_turned_part(const float (*m)[4], double r[3][3])
{
    int i, j, k;
    for (j = 0; j < 3; j++) {
        double n = 0;
        for (i = 0; i < 3; i++) r[i][j] = m[i][j];
        for (k = 0; k < j; k++) {
            double d = 0;
            for (i = 0; i < 3; i++) d += r[i][j] * r[i][k];
            for (i = 0; i < 3; i++) r[i][j] -= d * r[i][k];
        }
        for (i = 0; i < 3; i++) n += r[i][j] * r[i][j];
        if (!(n > 1e-10) || !(n < 1e20)) return 0;
        n = sqrt(n);
        for (i = 0; i < 3; i++) r[i][j] /= n;
    }
    return 1;
}

/* Do these four rows make a bone? The last is 0 0 0 1, but the title gets there by multiplying, and 1 can
 * come out as 0.99999994. A bone missed for that is torn from the rest of its character. */
static int g11_is_bone(const float (*m)[4])
{
    return fabsf(m[3][3] - 1.0f) < 1e-3f && fabsf(m[3][0]) + fabsf(m[3][1]) + fabsf(m[3][2]) < 1e-3f;
}

/* A bone: four rows, the last 0 0 0 1. It may be stretched as well as turned (a jaw, a squashed head);
 * the turn is blended as a turn, the same as its neighbours', and the stretch by itself. */
static int g11_blend_bone(const float (*a)[4], const float (*b)[4], double t, float (*o)[4])
{
    double ra[3][3], rb[3][3], r[3][3], d[3], e[3][3]; G11Turn m; int i, j, k;
    if (!g11_is_bone(a) || !g11_is_bone(b)) return 0;
    if (!g11_turned_part(a, ra) || !g11_turned_part(b, rb)) return 0;
    for (i = 0; i < 3; i++) for (j = 0; j < 3; j++) for (r[i][j] = 0, k = 0; k < 3; k++) r[i][j] += rb[i][k] * ra[j][k];
    for (i = 0; i < 3; i++) d[i] = b[i][3] - (r[i][0] * a[0][3] + r[i][1] * a[1][3] + r[i][2] * a[2][3]);
    if (!g11_turn_of(r, d, &m)) return 0;
    g11_turn_at(&m, t, 0, r, d);
    for (i = 0; i < 3; i++)                                    /* the stretch part way, turned as the old bone was */
        for (j = 0; j < 3; j++) {
            double sa = 0, sb = 0;
            for (k = 0; k < 3; k++) { sa += ra[k][i] * a[k][j]; sb += rb[k][i] * b[k][j]; }
            e[i][j] = sa + (sb - sa) * t;
        }
    for (i = 0; i < 3; i++) {
        double q[3];
        for (j = 0; j < 3; j++) q[j] = r[i][0] * ra[0][j] + r[i][1] * ra[1][j] + r[i][2] * ra[2][j];
        for (j = 0; j < 3; j++) o[i][j] = (float)(q[0] * e[0][j] + q[1] * e[1][j] + q[2] * e[2][j]);
        o[i][3] = (float)(r[i][0] * a[0][3] + r[i][1] * a[1][3] + r[i][2] * a[2][3] + d[i]);
    }
    return 1;
}

/* Object to screen: x, y, z and w rows. What changed is the object moving and
 * the camera moving, which together are one rigid motion of the object. */
static int g11_blend_object(const float (*a)[4], const float (*b)[4], double t, float (*o)[4])
{
    static const int row[3] = { 0, 1, 3 };
    double v[3][3], r[3][3], d[3], e[3], det; const float *p = a[0], *q = a[1], *w = a[3]; G11Turn m; int i, j, k;
    v[0][0] = (double)q[1] * w[2] - (double)q[2] * w[1]; v[0][1] = (double)w[1] * p[2] - (double)w[2] * p[1]; v[0][2] = (double)p[1] * q[2] - (double)p[2] * q[1];
    v[1][0] = (double)q[2] * w[0] - (double)q[0] * w[2]; v[1][1] = (double)w[2] * p[0] - (double)w[0] * p[2]; v[1][2] = (double)p[2] * q[0] - (double)p[0] * q[2];
    v[2][0] = (double)q[0] * w[1] - (double)q[1] * w[0]; v[2][1] = (double)w[0] * p[1] - (double)w[1] * p[0]; v[2][2] = (double)p[0] * q[1] - (double)p[1] * q[0];
    det = p[0] * v[0][0] + p[1] * v[1][0] + p[2] * v[2][0];
    if (!(fabs(det) > 1e-9)) return 0;
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) for (k = 0, r[i][j] = 0; k < 3; k++) r[i][j] += v[i][k] * b[row[k]][j] / det;
        for (k = 0, d[i] = 0; k < 3; k++) d[i] += v[i][k] * ((double)b[row[k]][3] - a[row[k]][3]) / det;
    }
    if (!g11_turn_of(r, d, &m)) return 0;
    g11_turn_at(&m, t, 1, r, e);
    for (i = 0; i < 4; i++) {
        for (j = 0; j < 3; j++) o[i][j] = (float)(a[i][0] * r[0][j] + a[i][1] * r[1][j] + a[i][2] * r[2][j]);
        o[i][3] = (float)(a[i][3] + (b[i][3] - a[i][3]) * t);
    }
    return 1;
}

/* The same for an object that is stretched: place it in the world at both ends, blend that, and look at it
 * with the camera part way. */
static void g11_place(const G11Eye *e, const float (*m)[4], float (*w)[4])
{
    static const int row[3] = { 0, 1, 3 }; int i, j, k;
    memset(w, 0, 64); w[3][3] = 1.0f;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 4; j++) {
            double v = 0;
            for (k = 0; k < 3; k++) v += e->inv[i][k] * (m[row[k]][j] - (j == 3 ? e->t[k] : 0));
            w[i][j] = (float)v;
        }
}

static int g11_blend_placed(const G11Op *o, const G11List *c, const G11List *p, const float (*a)[4], const float (*b)[4], double t, float (*out)[4])
{
    float wa[4][4], wb[4][4], w[4][4], eye[4][4]; int i, j;
    if (!o->placed || !c->eye.ok || !p->eye.ok) return 0;
    if (!g11_blend_object((const float (*)[4])p->eye.m, (const float (*)[4])c->eye.m, t, eye)) return 0;
    g11_place(&p->eye, a, wa); g11_place(&c->eye, b, wb);
    if (!g11_blend_bone((const float (*)[4])wa, (const float (*)[4])wb, t, w)) return 0;
    for (i = 0; i < 3; i++) w[i][3] = wa[i][3] + (wb[i][3] - wa[i][3]) * (float)t;
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++) out[i][j] = eye[i][0] * w[0][j] + eye[i][1] * w[1][j] + eye[i][2] * w[2][j] + (j == 3 ? eye[i][3] : 0);
    return 1;
}

/* What is jointed stays joined. Each bone's motion is told from the bone it moves least against, which is as
 * good as its parent: a turn about their joint, that leaves the joint where it is. Taken each by itself,
 * two bones that meet in both frames need not meet between them. The same goes for things drawn by
 * themselves but carried by a bone, such as a head or what a hand holds: they are given a joint here too.
 * The pieces of one character share the object's matrix, and so one rig. */
#define G11_JOINTS 128
typedef struct {
    const float (*oa)[4], (*ob)[4]; const G11Op *op; int n, bones;
    int up[G11_JOINTS]; float a[G11_JOINTS][4][4], b[G11_JOINTS][4][4], ra[G11_JOINTS][4][4], rb[G11_JOINTS][4][4];
    float ia[G11_JOINTS][4][4], ib[G11_JOINTS][4][4], wa[4][4], wb[4][4], at[G11_JOINTS][4][4], obj[4][4]; int order[G11_JOINTS], far_[G11_JOINTS], ok;
} G11Rig;
static G11Rig g11_rig[64]; static int g11_rigs;

static void g11_mul(const float (*a)[4], const float (*b)[4], float (*o)[4])     /* last row 0 0 0 1 */
{
    int i, j;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 4; j++) o[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j] + (j == 3 ? a[i][3] : 0);
    o[3][0] = o[3][1] = o[3][2] = 0; o[3][3] = 1;
}

static int g11_undo(const float (*m)[4], float (*o)[4])
{
    double v[3][3], det, s = 0; int i, j;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++) {
            int a = (j + 1) % 3, b = (j + 2) % 3, c = (i + 1) % 3, d = (i + 2) % 3;
            v[i][j] = (double)m[a][c] * m[b][d] - (double)m[a][d] * m[b][c]; s += fabs(m[i][j]);
        }
    det = m[0][0] * v[0][0] + m[0][1] * v[1][0] + m[0][2] * v[2][0];
    if (!(fabs(det) > 1e-5 * s * s * s / 27) || !(s < 1e6)) return 0;
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) o[i][j] = (float)(v[i][j] / det);
        o[i][3] = -(o[i][0] * m[0][3] + o[i][1] * m[1][3] + o[i][2] * m[2][3]);
    }
    o[3][0] = o[3][1] = o[3][2] = 0; o[3][3] = 1;
    return 1;
}

/* How far apart two places of one thing are: the turn, in radians, and the distance, in units. */
static float g11_moved(const float (*a)[4], const float (*b)[4], float *turn)
{
    float la = 0, lb = 0, tr = 0, d = 0, x; int i, j;
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) { la += a[i][j] * a[i][j]; lb += b[i][j] * b[i][j]; tr += a[i][j] * b[i][j]; }
        d += (a[i][3] - b[i][3]) * (a[i][3] - b[i][3]);
    }
    if (!(la > 1e-12f && lb > 1e-12f && la < 1e12f && lb < 1e12f && d < 1e12f)) { *turn = 9; return 1e6f; }
    x = (3 * tr / sqrtf(la * lb) - 1) / 2;
    *turn = acosf(x > 1 ? 1 : x < -1 ? -1 : x);
    return *turn * 0.3f + sqrtf(d);
}

static void g11_rig_up(G11List *c, const G11List *p)
{
    int i, j, m, k;
    g11_rigs = 0;
    for (i = 0; i < c->n; i++) {                        /* the bones of each character */
        G11Op *o = &c->op[i]; const float (*a)[4], (*b)[4]; G11Rig *r;
        o->rig = o->joint = -1;
        if (o->op != G11_DRAW || o->match < 0 || !o->uses || o->uses[NV2A_VSH_CONSTANTS] > NV2A_VSH_CONSTANTS - 4) continue;
        a = (const float (*)[4])p->k[p->op[o->match].konst]; b = (const float (*)[4])c->k[o->konst];
        for (j = 0; j < g11_rigs; j++) if (!memcmp(g11_rig[j].oa, a + G11_OBJECT, 64) && !memcmp(g11_rig[j].ob, b + G11_OBJECT, 64)) break;
        if (j == (int)(sizeof g11_rig / sizeof *g11_rig)) continue;
        r = &g11_rig[j];
        if (j == g11_rigs) {
            g11_rigs++; r->oa = a + G11_OBJECT; r->ob = b + G11_OBJECT; r->op = o; r->n = 1;
            memset(r->a[0], 0, 64); for (k = 0; k < 4; k++) r->a[0][k][k] = 1;       /* the object itself */
            memcpy(r->b[0], r->a[0], 64); memcpy(r->ia[0], r->a[0], 64); memcpy(r->ib[0], r->a[0], 64);
        }
        o->rig = j;
        for (m = o->uses[NV2A_VSH_CONSTANTS]; m + 3 < NV2A_VSH_CONSTANTS && r->n < G11_JOINTS; m += 4) {
            if (!g11_is_bone(a + m) || !g11_is_bone(b + m)) continue;
            for (k = 0; k < r->n; k++) if (!memcmp(r->b[k], b[m], 48) && !memcmp(r->a[k], a[m], 48)) break;
            if (k < r->n || !g11_undo(a + m, r->ia[k]) || !g11_undo(b + m, r->ib[k])) continue;
            memcpy(r->a[k], a[m], 64); memcpy(r->b[k], b[m], 64); r->n++;
        }
    }
    for (i = 0; i < g11_rigs; i++) {                    /* join them, nearest first */
        G11Rig *r = &g11_rig[i]; float cost[G11_JOINTS]; int last = 0; uint8_t in[G11_JOINTS] = { 1 };
        r->bones = r->n; r->order[0] = 0;
        r->ok = r->op->placed && c->eye.ok && p->eye.ok;
        if (r->ok) { g11_place(&p->eye, r->oa, r->wa); g11_place(&c->eye, r->ob, r->wb); }
        for (k = 0; k < r->n; k++) cost[k] = 1e9f;
        for (m = 1; m < r->n; m++) {
            int best = -1;
            for (k = 1; k < r->n; k++) {
                float x[4][4], y[4][4], turn, w;
                if (in[k]) continue;
                g11_mul((const float (*)[4])r->ia[last], (const float (*)[4])r->a[k], x); g11_mul((const float (*)[4])r->ib[last], (const float (*)[4])r->b[k], y);
                w = g11_moved((const float (*)[4])x, (const float (*)[4])y, &turn);
                if (w < cost[k]) { cost[k] = w; r->up[k] = last; r->far_[k] = turn > 2.4f; memcpy(r->ra[k], x, 64); memcpy(r->rb[k], y, 64); }
                if (best < 0 || cost[k] < cost[best]) best = k;
            }
            if (cost[best] >= 1e9f) r->up[best] = 0, r->far_[best] = 1, memcpy(r->rb[best], r->b[best], 64);
            in[best] = 1; r->order[m] = last = best;
        }
    }
    for (i = 0; i < c->n && g11_rigs; i++) {            /* and what they carry */
        G11Op *o = &c->op[i]; float wa[4][4], wb[4][4], own, turn, least = 1e9f; int at = -1, to = 0; G11Rig *r;
        if (o->op != G11_DRAW || o->match < 0 || !o->uses || o->rig >= 0 || !o->placed || !c->eye.ok || !p->eye.ok) continue;
        g11_place(&p->eye, (const float (*)[4])p->k[p->op[o->match].konst] + G11_OBJECT, wa); g11_place(&c->eye, (const float (*)[4])c->k[o->konst] + G11_OBJECT, wb);
        own = g11_moved((const float (*)[4])wa, (const float (*)[4])wb, &turn);
        if (!(own > 0.004f) || own > 1e5f) continue;
        for (j = 0; j < g11_rigs; j++) {
            float ia[4][4], ib[4][4], xa[4][4], xb[4][4], x[4][4], y[4][4], w, d = 0;
            r = &g11_rig[j];
            for (k = 0; k < 3; k++) d += fabsf(r->wb[k][3] - wb[k][3]);
            if (!r->ok || !(d < 5.0f) || !g11_undo((const float (*)[4])r->wa, ia) || !g11_undo((const float (*)[4])r->wb, ib)) continue;
            g11_mul((const float (*)[4])ia, (const float (*)[4])wa, xa); g11_mul((const float (*)[4])ib, (const float (*)[4])wb, xb);
            for (k = 0; k < r->bones; k++) {
                g11_mul((const float (*)[4])r->ia[k], (const float (*)[4])xa, x); g11_mul((const float (*)[4])r->ib[k], (const float (*)[4])xb, y);
                w = g11_moved((const float (*)[4])x, (const float (*)[4])y, &turn);
                if (w < least) { least = w; at = j; to = k; }
            }
        }
        if (at < 0 || least > 0.35f * own) continue;    /* it goes its own way */
        r = &g11_rig[at];
        if (r->n == G11_JOINTS) continue;
        {
            float ia[4][4], ib[4][4], x[4][4]; k = r->n++;
            g11_undo((const float (*)[4])r->wa, ia); g11_undo((const float (*)[4])r->wb, ib);
            g11_mul((const float (*)[4])ia, (const float (*)[4])wa, x); g11_mul((const float (*)[4])r->ia[to], (const float (*)[4])x, r->ra[k]);
            g11_mul((const float (*)[4])ib, (const float (*)[4])wb, x); g11_mul((const float (*)[4])r->ib[to], (const float (*)[4])x, r->rb[k]);
            r->up[k] = to; r->far_[k] = 0; r->order[k] = k; o->rig = at; o->joint = k;
        }
    }
}

/* A draw with no partner that is in the same place as one with (an eyelid, when a blink puts another model
 * there) is part of the same thing, and came the same way. */
static void g11_find_with(G11List *c)
{
    int i, j;
    for (i = 0; i < c->n; i++) {
        G11Op *o = &c->op[i]; const float *m;
        o->with = -1;
        if (o->op != G11_DRAW || o->konst < 0 || o->match >= 0 || !o->uses) continue;
        m = c->k[o->konst][G11_OBJECT];
        for (j = 0; j < c->n; j++) {
            const G11Op *q = &c->op[j];
            if (q->op != G11_DRAW || q->konst < 0 || q->match < 0 || !q->uses || memcmp(c->k[q->konst][G11_OBJECT], m, 64)) continue;
            if (o->with >= 0 && q->rig < 0) continue;
            o->with = j; o->rig = q->rig; o->joint = q->joint;
            if (q->rig >= 0) break;                           /* else look on for one that knows the bones */
        }
    }
}

/* Every joint `t` of the way. */
static void g11_rig_pose(const G11List *c, const G11List *p, double t)
{
    int i, m;
    for (i = 0; i < g11_rigs; i++) {
        G11Rig *r = &g11_rig[i];
        memcpy(r->at[0], r->a[0], 64);
        if (!g11_blend_object(r->oa, r->ob, t, r->obj) && !g11_blend_placed(r->op, c, p, r->oa, r->ob, t, r->obj)) r->ok = 0;
        for (m = 1; m < r->n; m++) {
            int k = r->order[m]; float x[4][4];
            if (r->far_[k] || !g11_blend_bone((const float (*)[4])r->ra[k], (const float (*)[4])r->rb[k], t, x)) memcpy(x, r->rb[k], 64);
            x[3][0] = x[3][1] = x[3][2] = 0; x[3][3] = 1;
            g11_mul((const float (*)[4])r->at[r->up[k]], (const float (*)[4])x, r->at[k]);
        }
    }
}

static int g11_rig_bone(const G11Op *o, const float (*a)[4], const float (*b)[4], float (*out)[4])
{
    const G11Rig *r; int k;
    if (o->rig < 0) return 0;
    for (r = &g11_rig[o->rig], k = 0; k < r->bones; k++)
        if (!memcmp(r->b[k], b, 48) && !memcmp(r->a[k], a, 48)) { memcpy(out, r->at[k], 48); return 1; }
    return 0;
}

/* A model that was not there the frame before (a hand of another shape, put in place of the last), when its
 * character's skeleton knows every one of its bones: it moves with them. If one is not known, or could be
 * either of two, the model is left whole as the title drew it, since some bones without the others tear it. */
static int g11_rig_join(const G11Op *o, const float (*b)[4], float (*out)[4])
{
    const G11Rig *r; int i, k, pass, base = o->uses[NV2A_VSH_CONSTANTS];
    if (o->rig < 0) return 0;
    r = &g11_rig[o->rig];
    for (pass = 0; pass < 2; pass++)
        for (i = base; i + 3 < NV2A_VSH_CONSTANTS; i += 4) {
            int at = -1;
            if (!g11_is_bone(b + i)) continue;
            for (k = 0; k < r->bones; k++)
                if (!memcmp(r->b[k], b[i], 48)) { if (at >= 0) return 0; at = k; }
            if (at < 0) return 0;
            if (pass) memcpy(out[i], r->at[at], 48);
        }
    return 1;
}

static int g11_rig_object(const G11Op *o, float (*out)[4])
{
    const G11Rig *r; int i, j;
    if (o->rig < 0 || o->joint < 0 || !(r = &g11_rig[o->rig])->ok) return 0;
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++)
            out[i][j] = r->obj[i][0] * r->at[o->joint][0][j] + r->obj[i][1] * r->at[o->joint][1][j] + r->obj[i][2] * r->at[o->joint][2][j] + (j == 3 ? r->obj[i][3] : 0);
    return 1;
}

/* The constants for draw `o`, `t` of the way from the frame before. */
static void g11_blend_constants(const G11Op *o, const G11List *c, const G11List *p, const G11List *pp, float t, float (*out)[4])
{
    static float alone[NV2A_VSH_CONSTANTS][4];
    const G11Op *q = o->match >= 0 ? &p->op[o->match] : NULL;
    const float (*a)[4] = q ? (const float (*)[4])p->k[q->konst] : (const float (*)[4])alone, (*b)[4] = (const float (*)[4])c->k[o->konst], (*z)[4] = NULL;
    int i, j;
    if (!q) {
        memcpy(alone, b, sizeof alone);
        if (o->with >= 0) memcpy(alone + G11_OBJECT, p->k[p->op[c->op[o->with].match].konst] + G11_OBJECT, 64);
        else g11_stood_still(o, c, p, alone);
    }
    if (q && q->match >= 0 && q->match < pp->n && pp->op[q->match].konst >= 0) z = (const float (*)[4])pp->k[pp->op[q->match].konst];
    memcpy(out, b, sizeof *c->k);
    if (!q) g11_rig_join(o, b, out);
    for (i = 0; i < NV2A_VSH_CONSTANTS; i++) {
        int wrapped = 0, base = o->uses[NV2A_VSH_CONSTANTS]; float la, lb, lo, dot;
        if (i >= base && (i - base) % 4 == 0 && i + 3 < NV2A_VSH_CONSTANTS && g11_is_bone(a + i) && g11_is_bone(b + i)) {
            /* All of a bone or none of it: rows blended by themselves would tear it off its neighbours. */
            if (q && memcmp(a[i], b[i], 48) && !g11_rig_bone(o, a + i, b + i, out + i)) g11_blend_bone(a + i, b + i, t, out + i);
            i += 3; continue;
        }
        if (i == G11_OBJECT && g11_rig_object(o, out + i)) { i += 3; continue; }
        if (!o->uses[i] || !memcmp(a[i], b[i], 16)) continue;
        if (i >= base) {                                      /* some other kind of bone: straight from one to the other. */
            for (j = 0; j < 4; j++) if (fabsf(b[i][j] - a[i][j]) < 1e30f) out[i][j] = a[i][j] + (b[i][j] - a[i][j]) * t;
            continue;                                         /* No rule for single rows below may touch part of it. */
        }
        if (i + 3 < NV2A_VSH_CONSTANTS && i + 3 < base && o->uses[i + 1] && o->uses[i + 2] && o->uses[i + 3]
            && (g11_blend_object(a + i, b + i, t, out + i)
                || (i == G11_OBJECT && g11_blend_placed(o, c, p, a + i, b + i, t, out + i)))) { i += 3; continue; }
        la = a[i][0] * a[i][0] + a[i][1] * a[i][1] + a[i][2] * a[i][2];
        lb = b[i][0] * b[i][0] + b[i][1] * b[i][1] + b[i][2] * b[i][2];
        for (j = 0; j < 4; j++) {
            float d = b[i][j] - a[i][j];
            if (!(fabsf(d) < 1e30f)) continue;
            if (z && !(i >= G11_OBJECT && i < G11_OBJECT + 4) && !(fabsf(la - 1) < 0.02f && fabsf(lb - 1) < 0.02f)) {   /* a scroll that wrapped from 1 to 0 went on, not back */
                float e = a[i][j] - z[i][j];
                if (fabsf(e) < 0.3f && e != 0.0f && fabsf(fabsf(d - e) - 1.0f) < 0.02f) { d = e; wrapped = 1; }
            }
            out[i][j] = a[i][j] + d * t;
        }
        /* A setting that jumped (which picture of a sheet to show, a switch) has no value in between. */
        if (!wrapped && i >= G11_OBJECT + 4 && i < base) {
            for (j = 0; j < 4 && fabsf(b[i][j] - a[i][j]) < 0.1f; j++) ;
            if (j < 4) { memcpy(out[i], b[i], 16); continue; }
        }
        /* A row of a matrix that turned: keep its length, or what it turns shrinks on the way. */
        if (wrapped) continue;
        dot = a[i][0] * b[i][0] + a[i][1] * b[i][1] + a[i][2] * b[i][2];
        if (!(la > 1e-12f && lb > 1e-12f && la < 1e24f && lb < 1e24f) || dot > 0.9995f * sqrtf(la * lb)) continue;
        lo = out[i][0] * out[i][0] + out[i][1] * out[i][1] + out[i][2] * out[i][2];
        la = sqrtf(la); lb = sqrtf(lb); lo = sqrtf(lo); la += (lb - la) * t;
        if (lo < 0.1f * la) memcpy(out[i], b[i], 16);             /* about turned round: no way between */
        else for (j = 0; j < 3; j++) out[i][j] *= la / lo;
    }
}

static int g11_mid_targets(const G11List *c)
{
    int i;
    for (i = 0; i < c->n; i++) {
        G11Rt *r = &g11.rt[c->op[i].rt]; G11Ds *d = c->op[i].ds >= 0 && c->op[i].op != G11_COPY ? &g11.ds[c->op[i].ds] : NULL;
        if (!r->mid.rtv && !g11_surf(&r->mid, r->pw, r->ph)) return 0;
        if (d && !d->mdsv && !g11_depth(d->pw, d->ph, &d->mtex, &d->mdsv)) return 0;
    }
    return 1;
}

static void g11_replay(const G11List *c, const G11List *p, const G11List *pp, float t)
{
    static float k[NV2A_VSH_CONSTANTS][4];
    ID3D11Buffer *vcb[2] = { g11.cb_const, g11.cb_draw }, *vbs[16];
    int i, j, rt = -1, ds = -2, ka = -2, kb = -2;
    const uint8_t *uses = NULL;

    g11_rig_pose(c, p, t);
    for (i = 0; i < 16; i++) vbs[i] = g11.vb;
    ID3D11DeviceContext_VSSetConstantBuffers(g11.ctx, 0, 2, vcb);
    ID3D11DeviceContext_PSSetConstantBuffers(g11.ctx, 0, 1, &g11.cb_ps);
    ID3D11DeviceContext_IASetIndexBuffer(g11.ctx, g11.ib, DXGI_FORMAT_R32_UINT, 0);
    ID3D11DeviceContext_IASetPrimitiveTopology(g11.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    for (i = 0; i < c->n; i++) {
        const G11Op *o = &c->op[i]; G11Rt *r = &g11.rt[o->rt];
        ID3D11ShaderResourceView *srv[4]; int q;
        if (o->op == G11_COPY) { g11_resolve(r->mid.copy, r->mid.tex); continue; }
        if (o->op == G11_CLEAR) { g11_clear_views(o, r->mid.rtv, o->ds >= 0 ? g11.ds[o->ds].mdsv : NULL); continue; }
        if (rt != o->rt || ds != o->ds) {
            D3D11_VIEWPORT vp = { 0, 0, (float)r->pw, (float)r->ph, 0, 1 };
            ID3D11DeviceContext_OMSetRenderTargets(g11.ctx, 1, &r->mid.rtv, o->ds >= 0 ? g11.ds[o->ds].mdsv : NULL);
            ID3D11DeviceContext_RSSetViewports(g11.ctx, 1, &vp);
            rt = o->rt; ds = o->ds;
        }
        if (o->uses) {
            q = o->match >= 0 ? p->op[o->match].konst : -1;
            if (ka != o->konst || kb != q || uses != o->uses) {
                g11_blend_constants(o, c, p, pp, t, k);
                g11_put_cb(g11.cb_const, k, sizeof k);
                ka = o->konst; kb = q; uses = o->uses;
            }
        }
        for (j = 0; j < 4; j++) srv[j] = o->srv_rt[j] >= 0 && g11.rt[o->srv_rt[j]].mid.copy_srv ? g11.rt[o->srv_rt[j]].mid.copy_srv : o->srv[j];
        ID3D11DeviceContext_RSSetScissorRects(g11.ctx, 1, &o->sc);
        ID3D11DeviceContext_IASetInputLayout(g11.ctx, o->il);
        ID3D11DeviceContext_IASetVertexBuffers(g11.ctx, 0, o->ngrp, vbs, o->strides, o->offs);
        ID3D11DeviceContext_VSSetShader(g11.ctx, o->vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(g11.ctx, o->ps, NULL, 0);
        ID3D11DeviceContext_PSSetShaderResources(g11.ctx, 0, 4, srv);
        ID3D11DeviceContext_PSSetSamplers(g11.ctx, 0, 4, o->smp);
        ID3D11DeviceContext_OMSetBlendState(g11.ctx, o->blend, o->bf, 0xFFFFFFFFu);
        ID3D11DeviceContext_OMSetDepthStencilState(g11.ctx, o->depth, o->sref);
        ID3D11DeviceContext_RSSetState(g11.ctx, o->rast);
        g11_put_cb(g11.cb_draw, &o->cb, sizeof o->cb);
        g11_put_cb(g11.cb_ps, &o->pcb, sizeof o->pcb);
        ID3D11DeviceContext_DrawIndexed(g11.ctx, o->count - o->count2, o->ib_off, 0);
        if (o->count2) {
            ID3D11DeviceContext_RSSetState(g11.ctx, o->rast2);
            ID3D11DeviceContext_DrawIndexed(g11.ctx, o->count2, o->ib_off + o->count - o->count2, 0);
        }
    }
    g11.const_valid = 0;
    g11.cur_rt = NULL;
}

/* ---- pictures ----------------------------------------------------------- */

static uint32_t g11_crc(uint32_t c, const uint8_t *p, size_t n)
{
    static uint32_t t[256]; uint32_t i, j;
    if (!t[1]) for (i = 0; i < 256; i++) { uint32_t v = i; for (j = 0; j < 8; j++) v = v & 1 ? 0xEDB88320u ^ v >> 1 : v >> 1; t[i] = v; }
    for (; n; n--) c = t[(c ^ *p++) & 255] ^ c >> 8;
    return c;
}

static void g11_chunk(FILE *f, const char *id, const uint8_t *p, uint32_t n)
{
    uint32_t c = ~g11_crc(g11_crc(~0u, (const uint8_t *)id, 4), p, n);
    uint8_t h[8] = { (uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n, (uint8_t)id[0], (uint8_t)id[1], (uint8_t)id[2], (uint8_t)id[3] };
    uint8_t e[4] = { (uint8_t)(c >> 24), (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c };
    fwrite(h, 1, 8, f); fwrite(p, 1, n, f); fwrite(e, 1, 4, f);
}

/* An uncompressed PNG of `t` (single-sampled B8G8R8A8). */
static void g11_save(ID3D11Texture2D *t, uint32_t w, uint32_t h, const char *path)
{
    ID3D11Texture2D *st = g11_tex2d(w, h, 1, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, NULL, 1);
    D3D11_MAPPED_SUBRESOURCE m; FILE *f; uint32_t x, y, row = 1 + w * 3, a = 1, b = 0; uint8_t *z, *o;
    if (!st) return;
    ID3D11DeviceContext_CopyResource(g11.ctx, (ID3D11Resource *)st, (ID3D11Resource *)t);
    z = (uint8_t *)malloc((size_t)h * (row + 5) + 6);
    if (z && row < 65536 && SUCCEEDED(ID3D11DeviceContext_Map(g11.ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m))) {
        o = z; *o++ = 0x78; *o++ = 1;
        for (y = 0; y < h; y++) {
            const uint8_t *s = (const uint8_t *)m.pData + (size_t)y * m.RowPitch; uint8_t *r;
            *o++ = y == h - 1; *o++ = (uint8_t)row; *o++ = (uint8_t)(row >> 8); *o++ = (uint8_t)~row; *o++ = (uint8_t)(~row >> 8);
            r = o; *o++ = 0;
            for (x = 0; x < w; x++, s += 4) { *o++ = s[2]; *o++ = s[1]; *o++ = s[0]; }
            for (x = 0; x < row; x++) { a = (a + r[x]) % 65521; b = (b + a) % 65521; }
        }
        *o++ = (uint8_t)(b >> 8); *o++ = (uint8_t)b; *o++ = (uint8_t)(a >> 8); *o++ = (uint8_t)a;
        ID3D11DeviceContext_Unmap(g11.ctx, (ID3D11Resource *)st, 0);
        if ((f = fopen(path, "wb"))) {
            uint8_t hd[13] = { (uint8_t)(w >> 24), (uint8_t)(w >> 16), (uint8_t)(w >> 8), (uint8_t)w, (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h, 8, 2, 0, 0, 0 };
            fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
            g11_chunk(f, "IHDR", hd, 13); g11_chunk(f, "IDAT", z, (uint32_t)(o - z)); g11_chunk(f, "IEND", hd, 0);
            fclose(f);
            fprintf(stderr, "[GPU11] saved %s\n", path);
        }
    }
    free(z);
    REL(st);
}

/* ---- the flip ----------------------------------------------------------- */

/* Queue a finished picture for the window: due at `due`, held `hold` refreshes. */
static void g11_publish(ID3D11Texture2D *tex, uint32_t w, uint32_t h, double due, int hold)
{
    int i, s = -1;
    for (i = 0; i < G11_RING; i++)
        if (!g11.shown[i].queued && i != g11.on_screen && (s < 0 || g11.shown[i].seq < g11.shown[s].seq)) s = i;
    if (s < 0) {                                      /* window not keeping up: replace the oldest */
        for (i = 0; i < G11_RING; i++)
            if (i != g11.on_screen && (s < 0 || g11.shown[i].seq < g11.shown[s].seq)) s = i;
    }
    if (!g11.shown[s].tex || g11.shown[s].w != w || g11.shown[s].h != h) {
        REL(g11.shown[s].srv); REL(g11.shown[s].tex);
        g11.shown[s].tex = g11_tex2d(w, h, 1, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, NULL, 1);
        if (!g11.shown[s].tex || FAILED(ID3D11Device_CreateShaderResourceView(g11.dev, (ID3D11Resource *)g11.shown[s].tex, NULL, &g11.shown[s].srv)))
            { REL(g11.shown[s].tex); return; }
        g11.shown[s].w = w; g11.shown[s].h = h;
    }
    g11_resolve(g11.shown[s].tex, tex);
    g11.shown[s].due = due; g11.shown[s].seq = ++g11.seq; g11.shown[s].queued = hold;
    {   /* RECOMP_GPU_SHOTS=<prefix>: while <prefix>go exists, every picture is saved */
        static const char *pre; static int tried;
        char path[512]; FILE *f;
        if (!tried) { tried = 1; pre = getenv("RECOMP_GPU_SHOTS"); }
        if (pre) {
            snprintf(path, sizeof path, "%sgo", pre);
extern volatile int g_vblank_hz;                       /* RECOMP_GPU_SHOTS_HZ: the title's clock meanwhile */
            f = fopen(path, "rb");
            g_vblank_hz = f ? g11_env("RECOMP_GPU_SHOTS_HZ", 60) : 60;
                        if (f) { fclose(f); snprintf(path, sizeof path, "%s%06u%s.png", pre, g11.seq, tex == g11.cur_shown_real ? "r" : "m"); g11_save(g11.shown[s].tex, w, h, path); }
        }
    }
    if (g11.shot && hold) {
        char path[64]; SYSTEMTIME t;
        g11.shot = 0; GetLocalTime(&t);
        CreateDirectoryA("screenshots", NULL);
        snprintf(path, sizeof path, "screenshots\\%04u-%02u-%02u %02u.%02u.%02u.png", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        g11_save(g11.shown[s].tex, w, h, path);
    }
}

static void g11_readback(G11Rt *r)
{
    D3D11_MAPPED_SUBRESOURCE m; uint32_t x, y;
    if (!guest_span_ok(r->base, r->w * r->h * 4)) return;
    if (!g11.staging || g11.st_w != r->pw || g11.st_h != r->ph) {
        REL(g11.staging);
        g11.staging = g11_tex2d(r->pw, r->ph, 1, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, NULL, 1);
        g11.st_w = r->pw; g11.st_h = r->ph;
    }
    if (!g11.staging) return;
    g11_resolve(r->s.copy, r->s.tex); r->copy_stale = 0;
    ID3D11DeviceContext_CopyResource(g11.ctx, (ID3D11Resource *)g11.staging, (ID3D11Resource *)r->s.copy);
    if (SUCCEEDED(ID3D11DeviceContext_Map(g11.ctx, (ID3D11Resource *)g11.staging, 0, D3D11_MAP_READ, 0, &m))) {
        uint32_t *d = (uint32_t *)((uint8_t *)xbox_GetMemoryOffset() + r->base);
        for (y = 0; y < r->h; y++) {
            const uint32_t *s = (const uint32_t *)((const uint8_t *)m.pData + (size_t)(uint32_t)(y * g11.sy) * m.RowPitch);
            for (x = 0; x < r->w; x++) *d++ = s[(uint32_t)(x * g11.sx)];
        }
        ID3D11DeviceContext_Unmap(g11.ctx, (ID3D11Resource *)g11.staging, 0);
    } else
        g11_once(13, "frame read-back failed (device removed: 0x%08lX)", (long)ID3D11Device_GetDeviceRemovedReason(g11.dev));
}

/* The surfaces again, at the present size and samples; 0 if one could not be made. What was in them is lost: the
 * title draws its picture afresh each frame. */
static int g11_remake(void)
{
    ID3D11ShaderResourceView *none[4] = { NULL, NULL, NULL, NULL }; int i, ok = g11_env("RECOMP_GPU_NO_ROOM", 0) != (int)(480 * g11.sy + 0.5);      /* =lines: pretend, to try the way back */
    ID3D11DeviceContext_OMSetRenderTargets(g11.ctx, 0, NULL, NULL);
    ID3D11DeviceContext_PSSetShaderResources(g11.ctx, 0, 4, none);
    ID3D11DeviceContext_RSSetState(g11.ctx, NULL);
    g11.cur_rt = NULL; g11.cur_ds = NULL;
    for (i = 0; i < g11.nrt; i++) {
        G11Rt *r = &g11.rt[i]; G11Surf *s; int j;
        for (j = 0; j < 2; j++) { s = j ? &r->mid : &r->s; REL(s->rtv); REL(s->copy_srv); REL(s->tex); REL(s->copy); }
        r->dirty = 0; r->copy_stale = 1;
    }
    for (i = 0; i < g11.nds; i++) { G11Ds *d = &g11.ds[i]; REL(d->dsv); REL(d->mdsv); REL(d->tex); REL(d->mtex); }
    for (i = 0; i < g11.nrast; i++) { ID3D11RasterizerState *s = (ID3D11RasterizerState *)g11.rast[i].obj; REL(s); }
    g11.nrast = 0; memset(g11.rast, 0, sizeof g11.rast);    /* they hold whether there are samples */
    ID3D11DeviceContext_Flush(g11.ctx);                     /* the old ones go before the new ones come */
    for (i = 0; i < g11.nrt && ok; i++) {
        G11Rt *r = &g11.rt[i];
        r->pw = (uint32_t)(r->w * g11.sx + 0.5); r->ph = (uint32_t)(r->h * g11.sy + 0.5);
        ok = g11_surf(&r->s, r->pw, r->ph) && (g11.fps < 2 || g11_surf(&r->mid, r->pw, r->ph));
    }
    for (i = 0; i < g11.nds && ok; i++) {
        G11Ds *d = &g11.ds[i];
        d->pw = (uint32_t)(d->w * g11.sx + 0.5); d->ph = (uint32_t)(d->h * g11.sy + 0.5);
        ok = g11_depth(d->pw, d->ph, &d->tex, &d->dsv) && (g11.fps < 2 || g11_depth(d->pw, d->ph, &d->mtex, &d->mdsv));
    }
    return ok;
}

/* Between two frames: take up what nv2a_gpu_choose asked for. */
static void g11_take_choice(void)
{
    nv2a_gpu_choice was = g11.have, now = g11.want; int i;
    g11.wanted = 0;
    if (now.fps > 0) {
        i = (now.fps + 15) / 30; if (i < 1) i = 1; if (i > 6) i = 6;
        if (i != g11.fps) for (g11.fps = i, i = 0; i < G11_RING; i++) if (i != g11.on_screen) g11.shown[i].queued = 0;
        g11.primed = 0; g11.smooth = 1;
    }
    /* the records name surfaces, samplers and states that are about to go */
    for (i = 0; i < 3; i++) g11.list[i].n = g11.list[i].nk = g11.list[i].bad = 0;
    if (now.aniso >= 1 && now.aniso <= 16 && (uint32_t)now.aniso != g11.aniso) {
        ID3D11SamplerState *none[4] = { NULL, NULL, NULL, NULL };
        ID3D11DeviceContext_PSSetSamplers(g11.ctx, 0, 4, none);
        g11.aniso = (uint32_t)now.aniso;
        for (i = 0; i < g11.nsamp; i++) { ID3D11SamplerState *s = (ID3D11SamplerState *)g11.samp[i].obj; REL(s); }
        g11.nsamp = 0; memset(g11.samp, 0, sizeof g11.samp);
    }
    now.samples = (int)g11_samples((uint32_t)now.samples);
    if (now.lines != was.lines || now.samples != was.samples) {
        g11_scale_to(now.lines); g11.msaa = (uint32_t)now.samples;
        if (!g11_remake()) {
            fprintf(stderr, "[GPU11] no room for %d lines, %dx; back to %d, %dx\n", now.lines, now.samples, was.lines, was.samples);
            g11_scale_to(was.lines); g11.msaa = (uint32_t)was.samples; now.lines = was.lines; now.samples = was.samples;
            g11_remake(); g11.refused = 1;
        }
    }
    g11.have = now;
    fprintf(stderr, "[GPU11] now %.0fx%.0f, %ux anti-aliasing, %ux anisotropic, %d frames per second\n",
            640 * g11.sx, 480 * g11.sy, g11.msaa, g11.aniso, g11.fps * 30);
}

/* The title has finished a frame: show it, after the frames in between. */
static void g11_flip(void)
{
    uint32_t base = dma_resolve(s_gpu.drawn_offset ? s_gpu.drawn_offset : s_gpu.color_offset);
    double t0 = g11_ms(), d = t0 - g11.last_flip, t1;
    G11List *c = &g11.list[g11.cur], *p = &g11.list[(g11.cur + 2) % 3], *pp = &g11.list[(g11.cur + 1) % 3];
    G11Rt *r = NULL;
    int i, n = g11.smooth ? g11.fps : 1;

    if (d > 15.0 && d < 70.0) g11.interval += (d - g11.interval) * 0.1;
    g11.last_flip = t0;
    for (i = 0; i < g11.nrt; i++)
        if (g11.rt[i].base == base && g11.rt[i].dirty) r = &g11.rt[i];
    if (r) {
        int mids = 0;
        g11.cur_shown_real = r->s.tex;
        if (n > 1 && (d < 120.0 || getenv("RECOMP_GPU_SHOTS")) && g11_match(c, p) && g11_mid_targets(c))
            for (i = 1; i < n; i++) {
                g11_replay(c, p, pp, (float)i / (float)n);
                g11_publish(r->mid.tex, r->pw, r->ph, t0 + g11.interval * (i - 1) / n, 1);
                mids++; g11.mids++;
            }
        t1 = g11_ms(); g11.ms_mid += t1 - t0;
        g11_publish(r->s.tex, r->pw, r->ph, t0 + g11.interval * mids / n, mids ? 1 : n);
        if (g11.readback) g11_readback(r);
        ID3D11DeviceContext_Flush(g11.ctx);
        g11.ms_read += g11_ms() - t1;
    }
    g11.cur = (g11.cur + 1) % 3;
    c = &g11.list[g11.cur];
    c->n = c->nk = c->bad = 0;
    if (g11.vb_at > G11_VB_BYTES / 2) g11.vb_at = G11_VB_BYTES;        /* wrap between frames, not within one */
    if (g11.ib_at > G11_IB_BYTES / 2) g11.ib_at = G11_IB_BYTES;
    if (++g11.flips % 300 == 0) {
        fprintf(stderr, "[GPU11] per frame: %.0f draws (%.0f transformed on the CPU), %.2f ms submitting, %.2f ms in-between"
                        " (%u made, %u cuts), %.2f ms showing; %u shaders, %u textures, %u uploads; %ld pictures shown\n",
                g11.draws / 300.0, g11.cpu_draws / 300.0, g11.ms_draw / 300.0, g11.ms_mid / 300.0, g11.mids, g11.cuts,
                g11.ms_read / 300.0, g11.compiles, (unsigned)g11.ntex, g11.uploads, g11.presented);
        fflush(stderr);
        g11.draws = g11.cpu_draws = g11.uploads = g11.mids = g11.cuts = 0; g11.ms_draw = g11.ms_read = g11.ms_mid = 0.0;
    }
}

static void gpu_flip(void)
{
    AcquireSRWLockExclusive(&g11_lock);
    g11_flip();
    if (g11.wanted) g11_take_choice();
    ReleaseSRWLockExclusive(&g11_lock);
}

/* ---- the window --------------------------------------------------------- */

static int g11_back(void)
{
    ID3D11Texture2D *t = NULL; HRESULT hr;
    if (FAILED(IDXGISwapChain_GetBuffer(g11.chain, 0, &IID_ID3D11Texture2D, (void **)&t))) return 0;
    hr = ID3D11Device_CreateRenderTargetView(g11.dev, (ID3D11Resource *)t, NULL, &g11.back);
    ID3D11Texture2D_Release(t);
    return SUCCEEDED(hr);
}

static int g11_window(HWND hwnd)
{
    static const char vs[] = "struct V { float4 p:SV_Position; float2 u:TEXCOORD0; };\n"
        "V main(uint i:SV_VertexID) { V o; float2 q = float2((i << 1) & 2, i & 2); o.u = q; o.p = float4(q*float2(2,-2) + float2(-1,1), 0, 1); return o; }\n";
    static const char ps[] = "Texture2D t:register(t0); SamplerState s:register(s0);\n"
        "float4 main(float4 p:SV_Position, float2 u:TEXCOORD0) : SV_Target { return float4(t.Sample(s, u).rgb, 1); }\n";
    static const char ops[] = "Texture2D t:register(t0); SamplerState s:register(s0);\n"
        "float4 main(float4 p:SV_Position, float2 u:TEXCOORD0) : SV_Target { return t.Sample(s, u); }\n";
    IDXGIDevice *dx = NULL; IDXGIAdapter *ad = NULL; IDXGIFactory *fac = NULL;
    DXGI_SWAP_CHAIN_DESC sd; ID3DBlob *a, *b; RECT rc; HRESULT hr = E_FAIL; int i;
    D3D11_SAMPLER_DESC smp; D3D11_BLEND_DESC bl; D3D11_RASTERIZER_DESC ra; D3D11_DEPTH_STENCIL_DESC de;

    GetClientRect(hwnd, &rc);
    g11.bw = rc.right > 0 ? (uint32_t)rc.right : 1; g11.bh = rc.bottom > 0 ? (uint32_t)rc.bottom : 1;
    if (FAILED(ID3D11Device_QueryInterface(g11.dev, &IID_IDXGIDevice, (void **)&dx))) return 0;
    if (SUCCEEDED(IDXGIDevice_GetAdapter(dx, &ad)) && SUCCEEDED(IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory, (void **)&fac)))
        for (i = 0; i < 2 && FAILED(hr); i++) {       /* the flip model where Windows has it (10+), else the old one */
            memset(&sd, 0, sizeof sd);
            sd.BufferDesc.Width = g11.bw; sd.BufferDesc.Height = g11.bh; sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.OutputWindow = hwnd; sd.Windowed = TRUE;
            sd.BufferCount = i ? 1 : 3; sd.SwapEffect = i ? DXGI_SWAP_EFFECT_DISCARD : (DXGI_SWAP_EFFECT)4 /* FLIP_DISCARD */;
            hr = IDXGIFactory_CreateSwapChain(fac, (IUnknown *)g11.dev, &sd, &g11.chain);
            g11.flip_model = !i;
        }
    if (fac) IDXGIFactory_MakeWindowAssociation(fac, hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    REL(fac); REL(ad); REL(dx);
    if (FAILED(hr) || !g11_back()) { fprintf(stderr, "[GPU11] no swap chain (0x%08lX)\n", (long)hr); REL(g11.chain); return 0; }
    if ((a = g11_compile(vs, "vs_4_0"))) { ID3D11Device_CreateVertexShader(g11.dev, ID3D10Blob_GetBufferPointer(a), ID3D10Blob_GetBufferSize(a), NULL, &g11.pvs); REL(a); }
    if ((b = g11_compile(ps, "ps_4_0"))) { ID3D11Device_CreatePixelShader(g11.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g11.pps); REL(b); }
    if ((b = g11_compile(ops, "ps_4_0"))) { ID3D11Device_CreatePixelShader(g11.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g11.opps); REL(b); }
    memset(&smp, 0, sizeof smp); smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = smp.AddressV = smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; smp.ComparisonFunc = D3D11_COMPARISON_NEVER;
    memset(&bl, 0, sizeof bl); bl.RenderTarget[0].RenderTargetWriteMask = 15;
    bl.RenderTarget[0].SrcBlend = bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bl.RenderTarget[0].DestBlend = bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bl.RenderTarget[0].BlendOp = bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    memset(&ra, 0, sizeof ra); ra.FillMode = D3D11_FILL_SOLID; ra.CullMode = D3D11_CULL_NONE;
    memset(&de, 0, sizeof de); de.DepthFunc = D3D11_COMPARISON_ALWAYS;
    de.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
    de.FrontFace.StencilFailOp = de.FrontFace.StencilDepthFailOp = de.FrontFace.StencilPassOp = D3D11_STENCIL_OP_KEEP; de.BackFace = de.FrontFace;
    ID3D11Device_CreateSamplerState(g11.dev, &smp, &g11.psamp); ID3D11Device_CreateBlendState(g11.dev, &bl, &g11.pblend);
    bl.RenderTarget[0].BlendEnable = TRUE; bl.RenderTarget[0].DestBlend = bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    ID3D11Device_CreateBlendState(g11.dev, &bl, &g11.opblend);
    ID3D11Device_CreateRasterizerState(g11.dev, &ra, &g11.prast); ID3D11Device_CreateDepthStencilState(g11.dev, &de, &g11.pdepth);
    if (!g11.pvs || !g11.pps || !g11.psamp || !g11.pblend || !g11.prast || !g11.pdepth) { REL(g11.back); REL(g11.chain); return 0; }
    g11.hwnd = hwnd;
    fprintf(stderr, "[GPU11] window %ux%u, %s swap chain\n", g11.bw, g11.bh, g11.flip_model ? "flip" : "blit");
    return 1;
}

/* Take over the window. 0: this back end is off or cannot; use another way. */
int nv2a_gpu_window_init(void *hwnd)
{
    int ok;
    if (!gpu_on()) return 0;
    AcquireSRWLockExclusive(&g11_lock);
    ok = g11_window((HWND)hwnd);
    ReleaseSRWLockExclusive(&g11_lock);
    return ok;
}

/* Which picture belongs on the screen for this refresh; -1 for the one there. */
static int g11_pick(double now)
{
    int i, total = 0, first = -1, last = -1, n = g11.smooth ? g11.fps : 1;
    static int left;
    for (i = 0; i < G11_RING; i++) {
        if (!g11.shown[i].queued) continue;
        total += g11.shown[i].queued;
        if (first < 0 || g11.shown[i].seq < g11.shown[first].seq) first = i;
    }
    if (first < 0) { g11.primed = 0; if (left > 0) left--; return -1; }
    if (n > 1 && abs(g11.hz - 30 * n) <= 3) {
        /* The monitor runs at the rate asked for: one picture per refresh, from
         * a queue deep enough to absorb the two clocks drifting past each other. */
        if (!g11.primed && total < n + 1) { if (left > 0) left--; return -1; }
        g11.primed = 1;
        if (left > 1 && total <= 2 * n + 1) { left--; return -1; }
        left = g11.shown[first].queued; g11.shown[first].queued = 0;
        return first;
    }
    left = 0;
    for (i = 0; i < G11_RING; i++)
        if (g11.shown[i].queued && g11.shown[i].due <= now && (last < 0 || g11.shown[i].seq > g11.shown[last].seq)) last = i;
    if (last >= 0)
        for (i = 0; i < G11_RING; i++)
            if (g11.shown[i].queued && g11.shown[i].seq <= g11.shown[last].seq) g11.shown[i].queued = 0;
    return last;
}

int (*nv2a_gpu_overlay)(int w, int h, nv2a_gpu_picture *p);

/* The title's own picture over the finished one. */
static void g11_overlay(const nv2a_gpu_picture *p)
{
    D3D11_VIEWPORT vp = { (float)p->x, (float)p->y, (float)p->w, (float)p->h, 0, 1 }; ID3D11ShaderResourceView *none = NULL;
    if (!g11.opps || !g11.opblend) return;
    if (!g11.osrv || g11.ow != p->w || g11.oh != p->h) {
        REL(g11.osrv); REL(g11.otex);
        g11.otex = g11_tex2d((uint32_t)p->w, (uint32_t)p->h, 1, DXGI_FORMAT_B8G8R8A8_UNORM, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, NULL, 1);
        if (!g11.otex || FAILED(ID3D11Device_CreateShaderResourceView(g11.dev, (ID3D11Resource *)g11.otex, NULL, &g11.osrv))) { REL(g11.otex); return; }
        g11.ow = p->w; g11.oh = p->h; g11.oserial = p->serial - 1;
    }
    if (g11.oserial != p->serial) {
        ID3D11DeviceContext_UpdateSubresource(g11.ctx, (ID3D11Resource *)g11.otex, 0, NULL, p->px, (UINT)p->w * 4, 0);
        g11.oserial = p->serial;
    }
    ID3D11DeviceContext_RSSetViewports(g11.ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(g11.ctx, g11.prast);
    ID3D11DeviceContext_OMSetBlendState(g11.ctx, g11.opblend, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(g11.ctx, g11.pdepth, 0);
    ID3D11DeviceContext_IASetInputLayout(g11.ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(g11.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(g11.ctx, g11.pvs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(g11.ctx, g11.opps, NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(g11.ctx, 0, 1, &g11.osrv);
    ID3D11DeviceContext_PSSetSamplers(g11.ctx, 0, 1, &g11.psamp);
    ID3D11DeviceContext_Draw(g11.ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(g11.ctx, 0, 1, &none);
}

/* RECOMP_GPU_SHOTS=<prefix>: once <prefix>win exists, the window itself is saved as <prefix>win.png. */
static void g11_window_shot(void)
{
    static const char *pre; static int tried; char a[512], b[512]; ID3D11Texture2D *t = NULL;
    if (!tried) { tried = 1; pre = getenv("RECOMP_GPU_SHOTS"); }
    if (!pre) return;
    snprintf(a, sizeof a, "%swin", pre); snprintf(b, sizeof b, "%swin.png", pre);
    if (GetFileAttributesA(a) == INVALID_FILE_ATTRIBUTES || FAILED(IDXGISwapChain_GetBuffer(g11.chain, 0, &IID_ID3D11Texture2D, (void **)&t))) return;
    g11_save(t, g11.bw, g11.bh, b); ID3D11Texture2D_Release(t); DeleteFileA(a);
}

/* Called over and over by the window's thread: waits for a refresh, then shows
 * whatever is due. */
void nv2a_gpu_window_show(void)
{
    static double before; static int black = 1;
    static const float none[4] = { 0, 0, 0, 1 };
    double now; RECT rc; int s, resized, over = 0, redraw; static int had; static uint32_t drawn; nv2a_gpu_picture pic;

    now = g11_ms();
    if (now - g11.out_at > 1000.0) {
        MONITORINFOEXA mi; DEVMODEA dm;
        g11.out_at = now; REL(g11.out);
        AcquireSRWLockExclusive(&g11_lock);
        IDXGISwapChain_GetContainingOutput(g11.chain, &g11.out);
        ReleaseSRWLockExclusive(&g11_lock);
        memset(&mi, 0, sizeof mi); mi.cbSize = sizeof mi; memset(&dm, 0, sizeof dm); dm.dmSize = sizeof dm;
        s = g11.hz;
        if (GetMonitorInfoA(MonitorFromWindow(g11.hwnd, MONITOR_DEFAULTTONEAREST), (MONITORINFO *)&mi)
            && EnumDisplaySettingsA(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) g11.hz = (int)dm.dmDisplayFrequency;
        else g11.hz = 60;
        if (s != g11.hz) fprintf(stderr, "[GPU11] monitor refreshes at %d Hz\n", g11.hz);
    }
    if (!g11.out || FAILED(IDXGIOutput_WaitForVBlank(g11.out)) || g11_ms() - before < 1.5) {
        double left = 1000.0 / (g11.hz ? g11.hz : 60) - (g11_ms() - before);      /* no refresh to wait for */
        if (left > 1.0) Sleep((DWORD)left);
        while (g11_ms() - before < 1000.0 / (g11.hz ? g11.hz : 60) && g11_ms() >= before) YieldProcessor();
    }
    now = before = g11_ms();
    if (nv2a_gpu_overlay) {
        GetClientRect(g11.hwnd, &rc);
        if (rc.right > 0 && rc.bottom > 0) over = nv2a_gpu_overlay(rc.right, rc.bottom, &pic);      /* may change the window: ask again */
    }
    redraw = over != had || (over && pic.serial != drawn); had = over; if (over) drawn = pic.serial;
    GetClientRect(g11.hwnd, &rc);
    AcquireSRWLockExclusive(&g11_lock);
    s = g11_pick(now);
    resized = rc.right > 0 && rc.bottom > 0 && ((uint32_t)rc.right != g11.bw || (uint32_t)rc.bottom != g11.bh);
    if (s < 0 && !resized && !black && !redraw) { ReleaseSRWLockExclusive(&g11_lock); return; }
    if (s >= 0) { g11.on_screen = s; g11.presented++; }
    if (resized) {
        ID3D11DeviceContext_OMSetRenderTargets(g11.ctx, 0, NULL, NULL);
        g11.cur_rt = NULL; REL(g11.back);
        g11.bw = (uint32_t)rc.right; g11.bh = (uint32_t)rc.bottom;
        if (FAILED(IDXGISwapChain_ResizeBuffers(g11.chain, 0, g11.bw, g11.bh, DXGI_FORMAT_UNKNOWN, 0)) || !g11_back())
            g11_once(14, "the window could not be resized");
    }
    if (g11.back) {
        ID3D11DeviceContext_OMSetRenderTargets(g11.ctx, 1, &g11.back, NULL);
        ID3D11DeviceContext_ClearRenderTargetView(g11.ctx, g11.back, none);
        if (g11.on_screen >= 0 && g11.shown[g11.on_screen].srv) {
            float asp = g11.wide ? 16.0f / 9.0f : 4.0f / 3.0f, w = (float)g11.bw, h = (float)g11.bh;
            D3D11_VIEWPORT vp; ID3D11ShaderResourceView *none_srv = NULL;
            if (w > h * asp) w = h * asp; else h = w / asp;
            vp.Width = (float)(int)(w + 0.5f); vp.Height = (float)(int)(h + 0.5f);
            vp.TopLeftX = (float)(int)((g11.bw - vp.Width) / 2); vp.TopLeftY = (float)(int)((g11.bh - vp.Height) / 2);
            vp.MinDepth = 0; vp.MaxDepth = 1;
            ID3D11DeviceContext_RSSetViewports(g11.ctx, 1, &vp);
            ID3D11DeviceContext_RSSetState(g11.ctx, g11.prast);
            ID3D11DeviceContext_OMSetBlendState(g11.ctx, g11.pblend, NULL, 0xFFFFFFFFu);
            ID3D11DeviceContext_OMSetDepthStencilState(g11.ctx, g11.pdepth, 0);
            ID3D11DeviceContext_IASetInputLayout(g11.ctx, NULL);
            ID3D11DeviceContext_IASetPrimitiveTopology(g11.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ID3D11DeviceContext_VSSetShader(g11.ctx, g11.pvs, NULL, 0);
            ID3D11DeviceContext_PSSetShader(g11.ctx, g11.pps, NULL, 0);
            ID3D11DeviceContext_PSSetShaderResources(g11.ctx, 0, 1, &g11.shown[g11.on_screen].srv);
            ID3D11DeviceContext_PSSetSamplers(g11.ctx, 0, 1, &g11.psamp);
            ID3D11DeviceContext_Draw(g11.ctx, 3, 0);
            ID3D11DeviceContext_PSSetShaderResources(g11.ctx, 0, 1, &none_srv);
        }
        if (over) g11_overlay(&pic);
        g11_window_shot();
        IDXGISwapChain_Present(g11.chain, 0, 0);
        black = 0;
    }
    ID3D11DeviceContext_OMSetRenderTargets(g11.ctx, 0, NULL, NULL);
    g11.cur_rt = NULL;                                /* the title's next draw binds everything again */
    ReleaseSRWLockExclusive(&g11_lock);
}

void nv2a_gpu_window_key(int vk)
{
    if (g11.state <= 0) return;
    AcquireSRWLockExclusive(&g11_lock);
    if (vk == VK_F9 && g11.fps > 1) {
        g11.smooth = !g11.smooth;
        fprintf(stderr, "[GPU11] in-between frames %s\n", g11.smooth ? "on" : "off");
    }
    if (vk == VK_F12) g11.shot = 1;
    ReleaseSRWLockExclusive(&g11_lock);
}

long nv2a_gpu_window_frames(void) { return g11.presented; }

void nv2a_gpu_choose(const nv2a_gpu_choice *c)
{
    if (g11.state <= 0) return;
    AcquireSRWLockExclusive(&g11_lock); g11.want = *c; g11.wanted = 1; ReleaseSRWLockExclusive(&g11_lock);
}
int nv2a_gpu_refused(nv2a_gpu_choice *c)
{
    int r = 0;
    if (g11.state <= 0 || !g11.refused) return 0;
    AcquireSRWLockExclusive(&g11_lock); if (g11.refused && !g11.wanted) { r = 1; g11.refused = 0; *c = g11.have; } ReleaseSRWLockExclusive(&g11_lock);
    return r;
}
int nv2a_gpu_samples_ok(int n) { return n <= 1 || (g11.state > 0 && g11_samples((uint32_t)n) == (uint32_t)n); }
int nv2a_gpu_refresh_rate(void) { return g11.hz; }
void nv2a_gpu_smooth_on(void) { AcquireSRWLockExclusive(&g11_lock); g11.smooth = 1; ReleaseSRWLockExclusive(&g11_lock); }
#else
static int  gpu_on(void) { return 0; }
static void gpu_clear(uint32_t flags) { (void)flags; }
static void gpu_batch(void) { }
static void gpu_flip(void) { }
int  nv2a_gpu_window_init(void *hwnd) { (void)hwnd; return 0; }
void nv2a_gpu_window_show(void) { }
void nv2a_gpu_window_key(int vk) { (void)vk; }
long nv2a_gpu_window_frames(void) { return 0; }
#endif
