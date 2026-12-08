/* Direct3D (DirectX 3, immediate mode with execute buffers) replacement on
 * Direct3D 9, drawn at N times the game's resolution.
 *
 * Sentient's D3D driver (its "Direct 3D (Full Screen 640*480)" mode) does
 * all transforming and lighting itself: every execute buffer holds
 * pre-transformed D3DTLVERTEX vertices (copied with PROCESSVERTICES COPY),
 * render states and triangle lists.  Here those become D3D9 draws of the
 * same 32-byte vertices with x,y scaled by N into a render-target texture
 * (rt_tex) of N x the back buffer's size - real higher internal resolution.
 *
 * The back buffer stays a plain 16-bit DirectDraw surface in guest memory
 * that the game also draws 2D into (text, icons) with Lock / Blt.  The two
 * are kept together:
 *   - snap = the picture we believe the guest memory holds; pixels where the
 *     memory differs from it were drawn in 2D since: before each 3D draw and
 *     before presenting, those are drawn over rt_tex (sync_2d);
 *   - before the game reads the surface (Lock, GetDC, Blt from it) after 3D
 *     was drawn, rt_tex is scaled down into the memory (resolve), so its own
 *     effects and the front buffer see the real picture.
 * Flip presents rt_tex through the presenter's filter chain (present.c).
 *
 * COM objects are guest memory [vtable][index] like ddraw.c's. */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "rt.h"

#define D3D_OK 0
#define DDERR_GENERIC 0x80004005u
#define DDERR_INVALIDPARAMS 0x80070057u
#define DDERR_UNSUPPORTED 0x80004001u
#define D3DERR_EXECUTE_LOCKED 0x887602c4u

/* ddraw.c */
int dd_surf_info(u32 obj, u32 *mem, int *w, int *h, int *pitch, int *bpp);
int dd_surf_index(u32 obj);
int dd_surf_colorkey(u32 obj, u32 *lo, u32 *hi);
u32 dd_surf_addref(u32 obj);
u32 dd_surf_release(u32 obj);
/* present.c */
IDirect3DDevice9 *present_device(void);
extern int opt_render;

static int dbg = -1;
int dd_crop_w, dd_crop_h, dd_crop_x, dd_crop_y;   /* ddraw.c: the shown part of the primary (Sentient's D3D driver: 320x240) */
#define DBG(...) do { if (dbg) rt_log(__VA_ARGS__); } while (0)

/* ---------------- objects ---------------- */
static u32 vt_d3d, vt_dev, vt_vp, vt_mat, vt_tex, vt_eb, vt_light;
static u32 obj_d3d;

typedef struct { u32 obj; float col[4]; u32 tex; } Mat;          /* background material */
typedef struct { u32 obj; int x, y, w, h; u32 bg; } Vp;           /* viewport */
typedef struct { u32 obj; u32 mem, size, data_set; u32 ed[12]; int locked; } EB;   /* execute buffer, ed = D3DEXECUTEDATA */
typedef struct {
    u32 obj, surf;              /* COM object, its DirectDraw surface */
    IDirect3DTexture9 *t;
    int w, h, dirty, has_ck;
} Tex;

#define NMAT 64
#define NVP 16
#define NEB 64
#define NTEX 4096
static Mat mats[NMAT];
static Vp vps[NVP];
static EB ebs[NEB];
static Tex texs[NTEX];
static int nmat = 1, nvp = 1, neb = 1, ntex = 1;     /* index 0 unused (handle 0 = none) */
static u16 surf_tex[8192];                          /* DirectDraw surface index -> texture index */

/* the handle of a texture whose surface the game has released: drawing with
   it draws nothing (handle 0 would mean "no texture" - a plain white shape) */
#define TEX_GONE 0xffffu
static int idx_of(u32 obj) { return obj ? (int)RD32(obj + 4) : 0; }
static u32 new_obj(u32 vt, int idx) { u32 o = gmalloc(8); WR32(o, vt); WR32(o + 4, (u32)idx); return o; }

/* ---------------- device state ---------------- */
static u32 dev_obj, rt_surf;          /* the device and its render target (the back buffer) */
static int rt_w, rt_h, N = 1;
static IDirect3DDevice9 *dev;
static IDirect3DTexture9 *rt_tex, *small_tex, *ov_tex;
static IDirect3DSurface9 *rt_s, *zb_s, *small_s, *sys_s;
static u16 *snap;                     /* rt_w x rt_h */
static int dirty3d;                   /* rt_tex has 3D the guest memory does not */
static int active;                    /* the presenter shows rt_tex (d3d_frame_tex) */
static int drew;                      /* something was drawn (not only cleared) since the last shown frame */
static int d3d_frames;                 /* frames shown (SENT_TRIDUMP) */
static u32 rs[256];                   /* DX3 render states */
static u32 rs_default[256];

/* Every device (one per render-target surface: the back buffer, and
   textures the game renders into) keeps the state above; select_dev swaps
   it in. */
typedef struct {
    u32 obj, surf;
    int w, h, N;
    IDirect3DTexture9 *rt_tex, *small_tex, *ov_tex;
    IDirect3DSurface9 *rt_s, *zb_s, *small_s, *sys_s;
    u16 *snap;
    int dirty3d, active;
    u32 rs[256];
} DevS;
#define NDEV 16
static DevS devs[NDEV];
static int ndev = 1, curdev = 0;
static u32 vp_dev[16];                /* viewport index -> device index (AddViewport) */
static void select_dev(int i)
{
    if (i == curdev || i <= 0 || i >= ndev) return;
    DevS *o = &devs[curdev];
    if (curdev > 0) {
        o->surf = rt_surf; o->w = rt_w; o->h = rt_h; o->N = N;
        o->rt_tex = rt_tex; o->small_tex = small_tex; o->ov_tex = ov_tex;
        o->rt_s = rt_s; o->zb_s = zb_s; o->small_s = small_s; o->sys_s = sys_s;
        o->snap = snap; o->dirty3d = dirty3d; o->active = active;
        memcpy(o->rs, rs, sizeof rs);
    }
    DevS *d = &devs[i];
    dev_obj = d->obj; rt_surf = d->surf; rt_w = d->w; rt_h = d->h; N = d->N ? d->N : 1;
    rt_tex = d->rt_tex; small_tex = d->small_tex; ov_tex = d->ov_tex;
    rt_s = d->rt_s; zb_s = d->zb_s; small_s = d->small_s; sys_s = d->sys_s;
    snap = d->snap; dirty3d = d->dirty3d; active = d->active;
    memcpy(rs, d->rs, sizeof rs);
    curdev = i;
}
static int dev_of_surf(u32 surf)
{
    if (curdev > 0 && rt_surf == surf) return curdev;
    for (int i = 1; i < ndev; i++) if (i != curdev && devs[i].surf == surf) return i;
    return 0;
}
/* a texture that is also a render target: its N x picture */
static IDirect3DTexture9 *rt_tex_of_surf(u32 surf)
{
    int i = dev_of_surf(surf);
    if (!i) return NULL;
    return i == curdev ? rt_tex : devs[i].rt_tex;
}

/* 32-byte D3DTLVERTEX */
typedef struct { float x, y, z, rhw; u32 c, s; float u, v; } TLV;
#define MAXV 65536
static TLV verts[MAXV];               /* the device's vertex array (PROCESSVERTICES dest) */
static TLV dv[MAXV];                  /* scaled copies for drawing */
static u16 idx[3 * 65536];
static int nidx;

static void rt_release(void)
{
    if (rt_s) { IDirect3DSurface9_Release(rt_s); rt_s = NULL; }
    if (rt_tex) { IDirect3DTexture9_Release(rt_tex); rt_tex = NULL; }
    if (zb_s) { IDirect3DSurface9_Release(zb_s); zb_s = NULL; }
    if (small_s) { IDirect3DSurface9_Release(small_s); small_s = NULL; }
    if (small_tex) { IDirect3DTexture9_Release(small_tex); small_tex = NULL; }
    if (sys_s) { IDirect3DSurface9_Release(sys_s); sys_s = NULL; }
    if (ov_tex) { IDirect3DTexture9_Release(ov_tex); ov_tex = NULL; }
}

static int rt_create(void)
{
    u32 mem; int pitch, bpp;
    if (!dd_surf_info(rt_surf, &mem, &rt_w, &rt_h, &pitch, &bpp)) return 0;
    dev = present_device();
    if (!dev) { rt_log("d3d: no Direct3D 9 device\n"); return 0; }
    N = opt_render < 1 ? 1 : opt_render > 8 ? 8 : opt_render;
    const char *e = getenv(ENV("RENDER"));
    if (e && atoi(e) >= 1 && atoi(e) <= 8) N = atoi(e);
    /* Sentient's whole picture is 320x240 (its DirectDraw mode doubles every
       pixel, its D3D driver draws into the top-left 320x240 of the 640x480
       back buffer): that part is the render target, at 2N x - "4x" of the
       640x480 screen = 8x of the game's own resolution */
    if (rt_w == 640 && rt_h == 480) {
        /* widescreen: the engine's view is wider (sentient_game.c N_set_view);
           the surface (640 wide) holds it, the render target follows */
        extern int wide_w;
        rt_w = wide_w ? wide_w : 320; rt_h = 240; N *= 2; dd_crop_w = 320; dd_crop_h = 240;
    }
    rt_release();
    if (FAILED(IDirect3DDevice9_CreateTexture(dev, rt_w * N, rt_h * N, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &rt_tex, NULL))) {
        rt_log("d3d: render target %dx%d failed\n", rt_w * N, rt_h * N);
        return 0;
    }
    IDirect3DTexture9_GetSurfaceLevel(rt_tex, 0, &rt_s);
    IDirect3DDevice9_CreateDepthStencilSurface(dev, rt_w * N, rt_h * N, D3DFMT_D24X8, D3DMULTISAMPLE_NONE, 0, FALSE, &zb_s, NULL);
    IDirect3DDevice9_CreateTexture(dev, rt_w, rt_h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &small_tex, NULL);
    if (small_tex) IDirect3DTexture9_GetSurfaceLevel(small_tex, 0, &small_s);
    IDirect3DDevice9_CreateOffscreenPlainSurface(dev, rt_w, rt_h, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys_s, NULL);
    IDirect3DDevice9_CreateTexture(dev, rt_w, rt_h, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &ov_tex, NULL);
    free(snap);
    snap = calloc((size_t)rt_w * rt_h, 2);
    memcpy(snap, MEM + mem, 0);   /* filled below */
    for (int y = 0; y < rt_h; y++) memcpy(snap + y * rt_w, MEM + mem + y * pitch, rt_w * 2);
    /* start from the surface's current picture */
    IDirect3DDevice9_ColorFill(dev, rt_s, NULL, 0);
    dirty3d = 0;
    rt_log("d3d: render target %dx%d at %dx (%dx%d)\n", rt_w, rt_h, N, rt_w * N, rt_h * N);
    return 1;
}

/* ---------------- 2D <-> 3D ---------------- */
static inline u32 c565(u16 c)
{
    u32 r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    return 0xff000000u | ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
}

static void set_target(void)
{
    IDirect3DDevice9_SetRenderTarget(dev, 0, rt_s);
    IDirect3DDevice9_SetDepthStencilSurface(dev, zb_s);
    D3DVIEWPORT9 v = { 0, 0, (DWORD)(rt_w * N), (DWORD)(rt_h * N), 0, 1 };
    IDirect3DDevice9_SetViewport(dev, &v);
}

/* the pixels the game drew into the surface itself since snap was taken go over rt_tex */
static void sync_2d(void)
{
    if (!rt_s || !ov_tex) return;
    u32 mem; int w, h, pitch, bpp;
    if (!dd_surf_info(rt_surf, &mem, &w, &h, &pitch, &bpp) || w < rt_w || h < rt_h) return;
    /* widescreen: right of column 320 the surface holds other things of the game's */
    int gw = rt_w > 320 ? 320 : rt_w;
    int x0 = gw, y0 = rt_h, x1 = -1, y1 = -1;
    for (int y = 0; y < rt_h; y++) {
        const u16 *m = (const u16 *)(MEM + mem + y * pitch), *s = snap + y * rt_w;
        if (!memcmp(m, s, gw * 2)) continue;
        for (int x = 0; x < gw; x++) if (m[x] != s[x]) { if (x < x0) x0 = x; if (x > x1) x1 = x; }
        if (y < y0) y0 = y;
        y1 = y;
    }
    if (x1 < 0) return;
    D3DLOCKED_RECT lr;
    RECT r = { x0, y0, x1 + 1, y1 + 1 };
    if (FAILED(IDirect3DTexture9_LockRect(ov_tex, 0, &lr, &r, 0))) return;
    for (int y = y0; y <= y1; y++) {
        u16 *m = (u16 *)(MEM + mem + y * pitch), *s = snap + y * rt_w;
        u32 *d = (u32 *)((u8 *)lr.pBits + (y - y0) * lr.Pitch);
        for (int x = x0; x <= x1; x++) {
            d[x - x0] = m[x] != s[x] ? c565(m[x]) : 0;
            s[x] = m[x];
        }
    }
    IDirect3DTexture9_UnlockRect(ov_tex, 0);
    drew = 1;
    /* draw the changed rectangle, transparent where nothing changed */
    IDirect3DDevice9_BeginScene(dev);
    set_target();
    IDirect3DDevice9_SetVertexShader(dev, NULL);
    IDirect3DDevice9_SetPixelShader(dev, NULL);
    IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZRHW | D3DFVF_TEX1);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZWRITEENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHATESTENABLE, TRUE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHAREF, 0x80);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHAFUNC, D3DCMP_GREATEREQUAL);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_FOGENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SPECULARENABLE, FALSE);
    IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)ov_tex);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    IDirect3DDevice9_SetTextureStageState(dev, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    float u0 = 0, v0 = 0, u1 = (float)(x1 + 1 - x0) / rt_w, v1 = (float)(y1 + 1 - y0) / rt_h;
    int E = (rt_w - 320) / 2;   /* widescreen: the game's 4:3 picture is the middle */
    if (E < 0) E = 0;
    float X0 = (x0 + E) * N - 0.5f, Y0 = y0 * N - 0.5f, X1 = (x1 + 1 + E) * N - 0.5f, Y1 = (y1 + 1) * N - 0.5f;
    struct { float x, y, z, w, u, v; } q[4] = {
        { X0, Y0, 0, 1, u0, v0 }, { X1, Y0, 0, 1, u1, v0 }, { X0, Y1, 0, 1, u0, v1 }, { X1, Y1, 0, 1, u1, v1 } };
    IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0]);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHATESTENABLE, FALSE);
    IDirect3DDevice9_EndScene(dev);
}

/* rt_tex scaled down into the guest surface (the game reads what it drew) */
static void resolve(void)
{
    if (!dirty3d || !rt_s || !small_s || !sys_s) return;
    dirty3d = 0;
    u32 mem; int w, h, pitch, bpp;
    if (!dd_surf_info(rt_surf, &mem, &w, &h, &pitch, &bpp) || w < rt_w || h < rt_h) return;
    if (FAILED(IDirect3DDevice9_StretchRect(dev, rt_s, NULL, small_s, NULL, D3DTEXF_LINEAR))) return;
    if (FAILED(IDirect3DDevice9_GetRenderTargetData(dev, small_s, sys_s))) return;
    D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DSurface9_LockRect(sys_s, &lr, NULL, D3DLOCK_READONLY))) return;
    int gw = rt_w > 320 ? 320 : rt_w;   /* widescreen: the game's surface is its only right of 320 */
    int gE = rt_w > 320 ? (rt_w - 320) / 2 : 0;   /* ... and its 4:3 picture is the middle of ours */
    for (int y = 0; y < rt_h; y++) {
        const u32 *s = (const u32 *)((const u8 *)lr.pBits + y * lr.Pitch) + gE;
        u16 *m = (u16 *)(MEM + mem + y * pitch);
        for (int x = 0; x < gw; x++) {
            u32 c = s[x];
            m[x] = (u16)(((c >> 8) & 0xf800) | ((c >> 5) & 0x07e0) | ((c >> 3) & 0x001f));
        }
        memcpy(snap + y * rt_w, m, rt_w * 2);
    }
    IDirect3DSurface9_UnlockRect(sys_s);
}

/* ddraw.c: the game is about to read the surface */
void d3d_surface_read(u32 obj)
{
    int i = dev_of_surf(obj);
    if (!i) return;
    select_dev(i);
    if (rt_s) { sync_2d(); resolve(); }
}
/* ddraw.c: the game wrote a surface (texture contents changed) */
void d3d_surface_written(u32 obj)
{
    int i = dd_surf_index(obj);
    if (i > 0 && i < 8192 && surf_tex[i]) texs[surf_tex[i]].dirty = 1;
}
/* ddraw.c: a flip of the chain whose back buffer is ours: present rt_tex */
static int main_dev;                   /* the device whose picture is shown */
int d3d_flip(u32 back_obj)
{
    int i = dev_of_surf(back_obj);
    if (!i) return 0;
    select_dev(i);
    main_dev = i;
    if (!rt_s) return 0;
    sync_2d();
    resolve();          /* the front buffer (and later reads) get the full picture */
    active = 1;
    return 1;
}
/* ddraw.c: after the flip swapped the memory: the new back buffer's picture */
void d3d_after_flip(void)
{
    u32 mem; int w, h, pitch, bpp;
    if (!rt_s || !dd_surf_info(rt_surf, &mem, &w, &h, &pitch, &bpp) || w < rt_w || h < rt_h) return;
    for (int y = 0; y < rt_h; y++) memcpy(snap + y * rt_w, MEM + mem + y * pitch, rt_w * 2);
}
/* sentient_game.c (the game's "show the frame", 47b0a0): the back buffer's
   picture goes to the primary (1x, for anything that reads it) and its
   N x picture to the screen */
void dd_present_d3d(void);
void d3d_show(u32 back, u32 prim)
{
    int i = dev_of_surf(back);
    if (!i) return;
    select_dev(i);
    main_dev = i;
    if (!rt_s) return;
    sync_2d();
    /* a frame that was only cleared (the game shows two empty ones when its
       driver starts) is not shown: it flashed black over the loading screen */
    if (!drew) { rec_gfx("D3D frame: nothing drawn since the last one - not shown (the picture stays)"); return; }
    drew = 0;
    rec_gfx("D3D frame shown (device %d, %dx%d at %dx)", i, rt_w, rt_h, N);
    d3d_frames++;
    resolve();
    u32 bm, pm; int bw, bh, bp, bb, pw, ph, pp, pb;
    /* the picture into the primary's top-left, where the game's own software
       frames (movies) go too: that part is what gets shown (dd_crop_w/h) */
    if (dd_surf_info(back, &bm, &bw, &bh, &bp, &bb) && dd_surf_info(prim, &pm, &pw, &ph, &pp, &pb) && bb == pb && pw >= rt_w && ph >= rt_h) {
        int ox = 0, oy = 0;
        /* widescreen: the game's own 2D pictures (loading screen, quotes) stay
           320 wide - only our 3D picture is wider */
        int gw = rt_w > 320 ? 320 : rt_w;
        dd_crop_w = gw; dd_crop_h = rt_h; dd_crop_x = dd_crop_y = 0;
        for (int y = 0; y < rt_h; y++) memcpy(MEM + pm + (oy + y) * pp + ox * pb / 8, MEM + bm + y * bp, gw * bb / 8);
    }
    active = 1;
    dd_present_d3d();
}

/* present.c: the picture to show instead of the 1x frame (NULL = none) */
IDirect3DTexture9 *d3d_frame_tex(int *w, int *h)
{
    if (main_dev <= 0) return NULL;
    select_dev(main_dev);
    if (!active || !rt_tex) return NULL;
    *w = rt_w * N; *h = rt_h * N;
    return rt_tex;
}
/* ddraw.c: a surface went away - the render target with it */
void d3d_surface_released(u32 obj)
{
    int si = dd_surf_index(obj);
    if (si > 0 && si < 8192 && surf_tex[si]) {
        Tex *t = &texs[surf_tex[si]];
        if (t->surf == obj) {
            if (t->t) { IDirect3DTexture9_Release(t->t); t->t = NULL; }
            t->surf = 0;
            rec_gfx("D3D texture %d freed with its surface", surf_tex[si]);
            if (t->obj) WR32(t->obj + 4, TEX_GONE);   /* the old interface now points nowhere */
            t->obj = 0;
        }
        surf_tex[si] = 0;
    }
    int i = obj ? dev_of_surf(obj) : 0;
    if (!i) return;
    select_dev(i);
    if (rt_w == 320 && rt_h == 240) dd_crop_w = dd_crop_h = 0;
    rt_release(); rt_surf = 0; active = 0;
    devs[i].surf = 0;
    if (main_dev == i) main_dev = 0;
}

/* ---------------- textures ---------------- */
static IDirect3DTexture9 *tex_get(int h)
{
    if (h <= 0 || h >= ntex || !texs[h].obj) return NULL;
    Tex *t = &texs[h];
    IDirect3DTexture9 *rtt = rt_tex_of_surf(t->surf);   /* rendered by Direct3D: the N x picture */
    if (rtt && rtt != rt_tex) { t->has_ck = 0; return rtt; }
    u32 mem; int w, hh, pitch, bpp;
    if (!dd_surf_info(t->surf, &mem, &w, &hh, &pitch, &bpp)) return NULL;
    if (t->t && (t->w != w || t->h != hh)) { IDirect3DTexture9_Release(t->t); t->t = NULL; }
    if (!t->t) {
        if (FAILED(IDirect3DDevice9_CreateTexture(dev, w, hh, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t->t, NULL))) return NULL;
        t->w = w; t->h = hh; t->dirty = 1;
    }
    if (t->dirty) {
        u32 lo = 0, hi = 0;
        t->has_ck = dd_surf_colorkey(t->surf, &lo, &hi);
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(IDirect3DTexture9_LockRect(t->t, 0, &lr, NULL, D3DLOCK_DISCARD))) {
            for (int y = 0; y < hh; y++) {
                u32 *d = (u32 *)((u8 *)lr.pBits + y * lr.Pitch);
                if (bpp == 16) {
                    const u16 *s = (const u16 *)(MEM + mem + y * pitch);
                    for (int x = 0; x < w; x++) d[x] = (t->has_ck && s[x] >= lo && s[x] <= hi) ? 0 : c565(s[x]);
                    if (t->has_ck)   /* see-through texels take their neighbours' colour (still see-through):
                                        smoothed texels at a sprite's or polygon's edge then do not blend with black */
                        for (int x = 0; x < w; x++) {
                            if (!(s[x] >= lo && s[x] <= hi)) continue;
                            u32 r = 0, g = 0, b = 0, n = 0;
                            for (int dy = -1; dy <= 1; dy++) {
                                int yy = y + dy;
                                if (yy < 0 || yy >= hh) continue;
                                const u16 *sr = (const u16 *)(MEM + mem + yy * pitch);
                                for (int dx = -1; dx <= 1; dx++) {
                                    int xx = x + dx;
                                    if (xx < 0 || xx >= w || (sr[xx] >= lo && sr[xx] <= hi)) continue;
                                    u32 c = c565(sr[xx]);
                                    r += c >> 16 & 0xff; g += c >> 8 & 0xff; b += c & 0xff; n++;
                                }
                            }
                            if (n) d[x] = (r / n) << 16 | (g / n) << 8 | (b / n);
                        }
                } else {
                    const u8 *s = MEM + mem + y * pitch;
                    for (int x = 0; x < w; x++) d[x] = 0xff000000u | (s[x] * 0x010101u);
                }
            }
            IDirect3DTexture9_UnlockRect(t->t, 0);
        }
        t->dirty = 0;
        rec_gfx("D3D texture %d uploaded %dx%d %d-bit%s", h, w, hh, bpp, t->has_ck ? " colour-keyed" : "");
    }
    return t->t;
}

/* ---------------- drawing ---------------- */
static void apply_states(void)
{
    IDirect3DDevice9_SetVertexShader(dev, NULL);
    IDirect3DDevice9_SetPixelShader(dev, NULL);
    IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX1);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, rs[7] ? D3DZB_TRUE : D3DZB_FALSE);
    /* see-through untextured shapes (the red alarm pulse over the whole picture,
       panel backgrounds) do not write depth: the pulse is drawn at z 0.100
       just before the 2D screens (the medical scanner at z ~0.16), which
       then failed the depth test every other half second - in the game's own
       software picture these tints never hide anything */
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZWRITEENABLE, rs[14] && !(rs[27] && !rs[1]) ? TRUE : FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZFUNC, rs[23] >= 1 && rs[23] <= 8 ? rs[23] : D3DCMP_LESSEQUAL);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SHADEMODE, rs[9] == 1 ? D3DSHADE_FLAT : D3DSHADE_GOURAUD);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, rs[22] >= 1 && rs[22] <= 3 ? rs[22] : D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_FILLMODE, rs[8] >= 1 && rs[8] <= 3 ? rs[8] : D3DFILL_SOLID);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, rs[27] ? TRUE : FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SRCBLEND, rs[19] ? rs[19] : D3DBLEND_SRCALPHA);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_DESTBLEND, rs[20] ? rs[20] : D3DBLEND_INVSRCALPHA);
    int tex_h = (int)rs[1];
    IDirect3DTexture9 *t = tex_get(tex_h);
    int ck = t && texs[tex_h].has_ck;
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHATESTENABLE, (rs[15] || ck) ? TRUE : FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHAREF, ck && !rs[15] ? 0x80 : (rs[24] & 0xff));
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHAFUNC, ck && !rs[15] ? D3DCMP_GREATEREQUAL : (rs[25] >= 1 && rs[25] <= 8 ? rs[25] : D3DCMP_ALWAYS));
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SPECULARENABLE, rs[29] ? TRUE : FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_FOGENABLE, rs[28] ? TRUE : FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_FOGCOLOR, rs[34]);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_FOGTABLEMODE, D3DFOG_NONE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_FOGVERTEXMODE, D3DFOG_NONE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_DITHERENABLE, FALSE);
    IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)t);
    extern int opt_texsmooth;   /* Video > Smooth textures (present.c) */
    int lin = opt_texsmooth || rs[17] >= 2 || rs[18] >= 2;
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MAGFILTER, lin ? D3DTEXF_LINEAR : D3DTEXF_POINT);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_MINFILTER, lin ? D3DTEXF_LINEAR : D3DTEXF_POINT);
    u32 ad = rs[3] == 3 ? D3DTADDRESS_CLAMP : rs[3] == 2 ? D3DTADDRESS_MIRROR : D3DTADDRESS_WRAP;
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSU, ad);
    IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSV, ad);
    /* TEXTUREMAPBLEND */
    u32 mb = rs[21] ? rs[21] : 2;
    if (!t) {
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG2);
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
    } else switch (mb) {
    case 1: case 5: case 7:   /* DECAL, DECALMASK, COPY */
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        break;
    case 3:                    /* DECALALPHA */
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_BLENDTEXTUREALPHA);
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
        break;
    case 4:                    /* MODULATEALPHA */
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
        break;
    case 8:                    /* ADD */
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_ADD);
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
        break;
    default:                   /* MODULATE, MODULATEMASK: colour key -> texture alpha, else vertex alpha */
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_MODULATE);
        IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP, ck ? D3DTOP_MODULATE : D3DTOP_SELECTARG2);
        break;
    }
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    IDirect3DDevice9_SetTextureStageState(dev, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    IDirect3DDevice9_SetTextureStageState(dev, 1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
}

static int states_dirty = 1;
static int rc_tris, rc_points, rc_lines, rc_states, rc_tex[8], rc_ntex, rc_blend;   /* recorder: this Execute */
static float rc_zmin, rc_zmax, rc_wmin, rc_wmax;   /* recorder: depth and rhw of this Execute's triangles */
static int rc_zout, rc_persp;
static u32 rc_hist[8], rc_hn, rc_tint, rc_sr, rc_sg, rc_sb;   /* + tinted vertices (channels differ by > 8), colour sums */   /* recorder: brightest-channel histogram of textured vertices (8 bins of 32) */
static u32 rc_dmax, rc_samin = 255, rc_samax, rc_fog, rc_spec, rc_mb;   /* recorder: brightest diffuse channel, specular alpha range, fog/specular on, map blends seen */                     /* vertices with z outside 0..1; TEXTUREPERSPECTIVE values seen (bit 0 = off, 1 = on) */
static u32 exec_ra, exec_sp;   /* recorder: who called Execute */
static void flush_tris(void)
{
    if (!nidx) return;
    if (rs[1] == TEX_GONE) {   /* e.g. the pointer, the frame its picture is swapped for another one */
        static int said;
        if (!said++) rec_gfx("D3D triangles with a released texture skipped (were drawn plain white)");
        nidx = 0;
        return;
    }
    rc_tris += nidx / 3;
    {   /* test switch SENT_TRIDUMP=frame,x0,y0,x1,y1: every triangle of that frame touching the box (game pixels) */
        static int on = -1, fr, bx0, by0, bx1, by1;
        if (on < 0) on = getenv("SENT_TRIDUMP") && sscanf(getenv("SENT_TRIDUMP"), "%d,%d,%d,%d,%d", &fr, &bx0, &by0, &bx1, &by1) == 5;
        static int lock_fr = -1;   /* fr >= 10000: the first frame at or after that many ms */
        extern u32 t0;
        if (on && fr >= 10000 && lock_fr < 0 && now_ms() - t0 >= (u32)fr) lock_fr = d3d_frames;
        static int all = -1, all0, all1;   /* SENT_TRIALL=from_ms,to_ms: every scene triangle of every frame then */
        if (all < 0) all = getenv("SENT_TRIALL") && sscanf(getenv("SENT_TRIALL"), "%d,%d", &all0, &all1) == 2;
        if (all) { on = 1; bx0 = -100000; by0 = -100000; bx1 = 100000; by1 = 100000; }
        if (on && (all ? (now_ms() - t0 >= (u32)all0 && now_ms() - t0 <= (u32)all1) : fr >= 10000 ? d3d_frames == lock_fr : d3d_frames == fr))
            for (int k = 0; k + 2 < nidx; k += 3) {
                TLV *a = &verts[idx[k]], *b = &verts[idx[k + 1]], *c = &verts[idx[k + 2]];
                int in = 0;
                TLV *t3[3] = { a, b, c };
                for (int j = 0; j < 3; j++) if (t3[j]->x >= bx0 && t3[j]->x <= bx1 && t3[j]->y >= by0 && t3[j]->y <= by1) in = 1;
                if (!in) continue;
                rec_gfx("TRI tex %u mb %u | %.1f,%.1f uv %.4f,%.4f c %08x s %x | %.1f,%.1f uv %.4f,%.4f c %08x | %.1f,%.1f uv %.4f,%.4f c %08x | z %.4f",
                        rs[1], rs[21], a->x, a->y, a->u, a->v, a->c, a->s, b->x, b->y, b->u, b->v, b->c, c->x, c->y, c->u, c->v, c->c, a->z);
            }
    }
    rc_persp |= rs[4] ? 2 : 1;
    if (rs[28]) rc_fog = 1;
    if (rs[29]) rc_spec = 1;
    if (rs[21] < 32) rc_mb |= 1u << rs[21];
    if (rs[27]) rc_blend += nidx / 3;
    if (rs[1] && rc_ntex < 8) { int k = 0; while (k < rc_ntex && rc_tex[k] != (int)rs[1]) k++; if (k == rc_ntex) rc_tex[rc_ntex++] = (int)rs[1]; }
    if (states_dirty) { apply_states(); states_dirty = 0; }
    int minv = 65535, maxv = 0;
    for (int i = 0; i < nidx; i++) { if (idx[i] < minv) minv = idx[i]; if (idx[i] > maxv) maxv = idx[i]; }
    float umin = 1e30f, umax = -1e30f, vmin = 1e30f, vmax = -1e30f;
    /* widescreen: everything is in the game's 4:3 coordinates, the visible area
       -E .. 320 + E (sentient_game.c): drawn E to the right; a full-width 2D
       triangle (x 0 and 320: black background, alarm pulse, fades) covers the
       wide picture */
    static unsigned char vfull[MAXV];   /* per vertex: part of a full-width triangle (x 0 and x 320) */
    if (rt_w > 320) {
        for (int i = minv; i <= maxv; i++) vfull[i] = 0;
        for (int k = 0; k + 2 < nidx; k += 3) {
            int a = idx[k], b = idx[k + 1], c = idx[k + 2];
            if (verts[a].s == 1 || verts[b].s == 1 || verts[c].s == 1) continue;   /* the 3D scene: never */
            int z0 = verts[a].x == 0.f || verts[b].x == 0.f || verts[c].x == 0.f;
            int z3 = verts[a].x == 320.f || verts[b].x == 320.f || verts[c].x == 320.f;
            if (z0 && z3) vfull[a] = vfull[b] = vfull[c] = 1;
        }
    }
    for (int i = minv; i <= maxv; i++) {
        if (verts[i].u < umin) umin = verts[i].u;
        if (verts[i].u > umax) umax = verts[i].u;
        if (verts[i].v < vmin) vmin = verts[i].v;
        if (verts[i].v > vmax) vmax = verts[i].v;
        if (verts[i].z < rc_zmin) rc_zmin = verts[i].z;
        if (verts[i].z > rc_zmax) rc_zmax = verts[i].z;
        if (verts[i].rhw < rc_wmin) rc_wmin = verts[i].rhw;
        if (verts[i].rhw > rc_wmax) rc_wmax = verts[i].rhw;
        if (verts[i].z < 0.f || verts[i].z > 1.f) rc_zout++;
        {
            u32 c = verts[i].c, m = c >> 16 & 0xff;
            if ((c >> 8 & 0xff) > m) m = c >> 8 & 0xff;
            if ((c & 0xff) > m) m = c & 0xff;
            if (m > rc_dmax) rc_dmax = m;
            if (rs[1]) {
                u32 r = c >> 16 & 0xff, g = c >> 8 & 0xff, b = c & 0xff, mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
                rc_hist[m >> 5]++; rc_hn++;
                if (m - mn > 8) rc_tint++;
                rc_sr += r; rc_sg += g; rc_sb += b;
            }
            u32 sa = verts[i].s >> 24;
            if (sa < rc_samin) rc_samin = sa;
            if (sa > rc_samax) rc_samax = sa;
        }
        dv[i] = verts[i];
        /* The game turns TEXTUREPERSPECTIVE off and leaves rhw at 0: the
           original drivers then mapped textures affinely and never used rhw.
           Direct3D 9 always divides by rhw - with 0 the textures smeared into
           streaks and polygons near the camera vanished.  rhw 1 everywhere
           = the same affine mapping (depth comes from z) */
        {   /* Video > Perspective-correct textures: the scene's vertices carry
               1/depth from the game's transform (N_scene_tlv) */
            extern int opt_persp;
            if (!(opt_persp && verts[i].s == 1 && dv[i].rhw > 0.f) && (!rs[4] || !(dv[i].rhw > 0.f))) dv[i].rhw = 1.f;
        }
        /* 1997 drivers did not clip pre-transformed vertices on depth;
           Direct3D 9 drops pixels outside 0..1 (polygons right at the camera,
           e.g. a low ceiling, would vanish) - keep them inside */
        if (dv[i].z < 0.f) dv[i].z = 0.f; else if (dv[i].z > 1.f) dv[i].z = 1.f;
        /* a triangle edge at game x covers the game pixels whose centres
           are inside, as at 320x240: x maps to x * N (- 0.5 for Direct3D 9's
           pixel centres).  (x + 0.5) * N shifted the whole picture half a game
           pixel right and down: a black strip at the left and top edges.
           Lines (below) go through pixel centres and keep (x + 0.5) * N. */
        int E = (rt_w - 320) / 2;
        dv[i].x = (verts[i].x + E) * N - 0.5f;
        dv[i].y = verts[i].y * N - 0.5f;
        /* the game clips its 3D scene at x = 319 / y = 239, so its last
           column and row stay black (1 pixel at 320x240, a strip at N x):
           a vertex exactly on that clip edge reaches the picture's edge */
        if (rt_h == 240 && verts[i].x + E > rt_w - 1.01f && verts[i].x + E < rt_w - 0.99f) dv[i].x = (float)rt_w * N - 0.5f;
        /* widescreen: the game's full-picture 2D quads (black background, the red
           alarm pulse) end at its 4:3 width - they cover the wide picture */
        if (rt_w > 320 && vfull[i]) dv[i].x = verts[i].x == 320.f ? (float)rt_w * N - 0.5f : verts[i].x == 0.f ? -0.5f : dv[i].x;
        if (rt_h == 240 && verts[i].y > 238.99f && verts[i].y < 239.01f) dv[i].y = 240.f * N - 0.5f;
    }
    if (rs[27] && !rs[1]) {   /* recorder: untextured see-through shapes (overlays) - colours + blend modes when they change */
        static u32 last[6];
        u32 cur[6] = { verts[idx[0]].c, verts[idx[nidx - 1]].c, rs[19], rs[20], rs[21], (u32)nidx };
        if (memcmp(cur, last, sizeof cur)) {
            memcpy(last, cur, sizeof cur);
            rec_gfx("D3D see-through untextured %d triangles: colour %08x..%08x (alpha %u..%u) blend src %u dst %u mapblend %u stipple %u at %.0f,%.0f-%.0f,%.0f z %.3f zenable %u zwrite %u zfunc %u", nidx / 3,
                    cur[0], cur[1], cur[0] >> 24, cur[1] >> 24, rs[19], rs[20], rs[21], rs[33], verts[minv].x, verts[minv].y, verts[maxv].x, verts[maxv].y, verts[minv].z, rs[7], rs[14], rs[23]);
        }
    }
    if (!rs[27] && !rs[1] && nidx <= 6) {   /* recorder: small solid untextured shapes (the one-frame white box) */
        char st[400]; int k = 0, n = 0;
        st[0] = 0;
        for (u32 sp = exec_sp; sp < exec_sp + 0x400 && n < 14; sp += 4) {
            u32 v = RD32(sp);
            if (v >= 0x401000u && v < 0x4e0000u) { k += snprintf(st + k, sizeof st - k, " %08x", v); n++; }
        }
        rec_gfx("D3D solid untextured %d triangles: colour %08x %08x %08x %08x at %.1f,%.1f %.1f,%.1f %.1f,%.1f %.1f,%.1f z %.3f uv %.3f,%.3f %.3f,%.3f mapblend %u alphatest %u (Execute from %08x) stack:%s",
                nidx / 3, verts[minv].c, verts[minv + 1].c, verts[minv + 2].c, verts[maxv].c, verts[minv].x, verts[minv].y, verts[minv + 1].x, verts[minv + 1].y,
                verts[minv + 2].x, verts[minv + 2].y, verts[maxv].x, verts[maxv].y, verts[minv].z, verts[minv].u, verts[minv].v, verts[maxv].u, verts[maxv].v, rs[21], rs[15], exec_ra, st);
    }
    if (dbg) {   /* SENT_D3DDEBUG: each new combination of blend states and vertex colours once */
        static u32 seen[256][4];
        static int nseen;
        u32 key[4] = { rs[21], rs[27] | rs[19] << 8 | rs[20] << 16, verts[idx[0]].c, verts[idx[0]].s };
        int found = 0;
        for (int k = 0; k < nseen; k++) if (!memcmp(seen[k], key, sizeof key)) { found = 1; break; }
        if (!found && nseen < 256) {
            memcpy(seen[nseen++], key, sizeof key);
            rt_log("d3d draw: mapblend %u blend %u src %u dst %u tex %u colour %08x specular %08x fog %u spec %u alphatest %u\n", rs[21], rs[27], rs[19], rs[20], rs[1],
                   verts[idx[0]].c, verts[idx[0]].s, rs[28], rs[29], rs[15]);
        }
    }
    {   /* the 3D scene's colours are PlayStation-style (0x80 = normal, see
           N_scene_tlv in sentient_game.c): texture * colour * 2.  Other vertices
           in the same batch (full-range colours) are halved to stay the same. */
        int ps = 0;
        for (int i = minv; i <= maxv; i++) if (verts[i].s == 1) { ps = 1; break; }
        u32 mb = rs[21] ? rs[21] : 2;
        int modu = rs[1] && (mb == 2 || mb == 4 || mb == 6) && tex_get((int)rs[1]);
        int x2 = ps && modu;
        if (modu) IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLOROP, x2 ? D3DTOP_MODULATE2X : D3DTOP_MODULATE);
        for (int i = minv; i <= maxv; i++) {
            dv[i].s = 0;
            if (x2 && verts[i].s != 1) {
                u32 c = dv[i].c;
                dv[i].c = (c & 0xff000000u) | ((c >> 1) & 0x007f7f7fu);
            }
        }
    }
    {   /* Smooth textures: a polygon whose texture coordinates stay inside the
           texture is clamped at its edges - wrapping blended in the texture's
           opposite edge, a thin dark line where two polygons meet (sky, hedges) */
        extern int opt_texsmooth;
        u32 ad = rs[3] == 3 ? D3DTADDRESS_CLAMP : rs[3] == 2 ? D3DTADDRESS_MIRROR : D3DTADDRESS_WRAP;
        int lin = opt_texsmooth || rs[17] >= 2 || rs[18] >= 2;
        const float e = 1.f / 512;
        IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSU, lin && rs[1] && umin >= -e && umax <= 1.f + e ? D3DTADDRESS_CLAMP : ad);
        IDirect3DDevice9_SetSamplerState(dev, 0, D3DSAMP_ADDRESSV, lin && rs[1] && vmin >= -e && vmax <= 1.f + e ? D3DTADDRESS_CLAMP : ad);
    }
    {   /* Smooth textures: each triangle's texture coordinates are pulled half a
           texel towards its middle, so the smoothing never reaches texels outside
           its own part of the texture (the opposite edge, a neighbouring picture
           on the same page, a dark border) - those made thin dark lines where two
           polygons meet (sky, hedges).  Blocky texels (the default) are untouched. */
        extern int opt_texsmooth;
        int ti = (int)rs[1];
        if (opt_texsmooth && ti > 0 && ti < ntex && texs[ti].w > 0 && texs[ti].h > 0) {
            static TLV q[3 * 65536];
            float hu = 0.5f / texs[ti].w, hv = 0.5f / texs[ti].h;
            for (int k = 0; k + 2 < nidx; k += 3) {
                TLV *a3[3] = { &dv[idx[k]], &dv[idx[k + 1]], &dv[idx[k + 2]] };
                float uc = (a3[0]->u + a3[1]->u + a3[2]->u) / 3, vc = (a3[0]->v + a3[1]->v + a3[2]->v) / 3;
                for (int j = 0; j < 3; j++) {
                    TLV v = *a3[j];
                    float du = uc - v.u, dvv = vc - v.v;
                    v.u += du > hu ? hu : du < -hu ? -hu : du;
                    v.v += dvv > hv ? hv : dvv < -hv ? -hv : dvv;
                    q[k + j] = v;
                }
            }
            IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, nidx / 3, q, sizeof(TLV));
            dirty3d = 1; drew = 1;
            nidx = 0;
            return;
        }
    }
    IDirect3DDevice9_DrawIndexedPrimitiveUP(dev, D3DPT_TRIANGLELIST, minv, maxv - minv + 1, nidx / 3, idx, D3DFMT_INDEX16, dv, sizeof(TLV));
    dirty3d = 1; drew = 1;
    nidx = 0;
}

static void set_rs(u32 type, u32 val)
{
    if (type >= 256) return;
    if (rs[type] == val) return;
    flush_tris();
    rc_states++;
    rs[type] = val;
    states_dirty = 1;
}

static int unknown_op_logged[16];
static void execute(EB *e)
{
    u32 base = e->mem;
    u32 voff = e->ed[1], vcnt = e->ed[2], ioff = e->ed[3], ilen = e->ed[4];
    if (!rt_s && !rt_create()) return;
    {   /* the widescreen width changed (Video > Widescreen, a new view): a new render target */
        extern int wide_w;
        int want = wide_w ? wide_w : 320;
        if (rt_h == 240 && rt_w != want && (rt_w == 320 || rt_w == want || rt_w > 320)) {
            rec_gfx("D3D render target width %d -> %d (widescreen)", rt_w, want);
            if (!rt_create()) return;
        }
    }
    sync_2d();
    IDirect3DDevice9_BeginScene(dev);
    set_target();
    states_dirty = 1;
    nidx = 0;
    rc_tris = rc_points = rc_lines = rc_states = rc_ntex = rc_blend = 0;
    rc_zmin = rc_wmin = 1e30f; rc_zmax = rc_wmax = -1e30f; rc_zout = rc_persp = 0;
    memset(rc_hist, 0, sizeof rc_hist); rc_hn = rc_tint = rc_sr = rc_sg = rc_sb = 0;
    rc_dmax = 0; rc_samin = 255; rc_samax = 0; rc_fog = rc_spec = rc_mb = 0;
    u32 p = base + ioff, end = base + ioff + ilen;
    while (p < end) {
        u32 op = RD8(p), sz = RD8(p + 1), cnt = RD16(p + 2);
        u32 d = p + 4;
        p = d + sz * cnt;
        switch (op) {
        case 3:   /* TRIANGLE: v1 v2 v3 flags (words) */
            for (u32 i = 0; i < cnt; i++, d += sz) {
                if (nidx + 3 > (int)(sizeof idx / sizeof idx[0])) flush_tris();
                idx[nidx++] = RD16(d); idx[nidx++] = RD16(d + 2); idx[nidx++] = RD16(d + 4);
            }
            break;
        case 8:   /* STATERENDER: type value */
            for (u32 i = 0; i < cnt; i++, d += sz) set_rs(RD32(d), RD32(d + 4));
            break;
        case 9:   /* PROCESSVERTICES: flags, start, dest, count */
            for (u32 i = 0; i < cnt; i++, d += sz) {
                u32 fl = RD32(d), st = RD16(d + 4), de = RD16(d + 6), n = RD32(d + 8);
                if ((fl & 7) != 2) { static int l; if (l++ < 5) rt_log("d3d: PROCESSVERTICES op %u (only COPY done)\n", fl & 7); }
                flush_tris();
                for (u32 k = 0; k < n && de + k < MAXV && st + k < vcnt; k++)
                    memcpy(&verts[de + k], MEM + base + voff + (st + k) * 32, 32);
            }
            break;
        case 1:   /* POINT: count, first - a pixel of the original = an N x N square */
            flush_tris();
            if (states_dirty) { apply_states(); states_dirty = 0; }
            for (u32 i = 0; i < cnt; i++, d += sz) {
                u32 n = RD16(d), f = RD16(d + 2);
                rc_points += n;
                static TLV q[6 * 1024];
                int k = 0;
                for (u32 j = 0; j < n && f + j < MAXV; j++) {
                    TLV v = verts[f + j];
                    if (!(v.rhw > 0.f)) v.rhw = 1.f;   /* see flush_tris */
                    v.x += (rt_w - 320) / 2;           /* widescreen: E to the right */
                    float x0 = floorf(v.x) * N, y0 = floorf(v.y) * N, x1 = x0 + N, y1 = y0 + N;
                    TLV c[4] = { v, v, v, v };
                    c[0].x = x0; c[0].y = y0; c[1].x = x1; c[1].y = y0; c[2].x = x0; c[2].y = y1; c[3].x = x1; c[3].y = y1;
                    q[k++] = c[0]; q[k++] = c[1]; q[k++] = c[2]; q[k++] = c[2]; q[k++] = c[1]; q[k++] = c[3];
                    if (k == 6 * 1024) { IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, k / 3, q, sizeof(TLV)); k = 0; }
                }
                if (k) IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLELIST, k / 3, q, sizeof(TLV));
                dirty3d = 1; drew = 1;
            }
            break;
        case 2:   /* LINE: v1 v2 */
            flush_tris();
            if (states_dirty) { apply_states(); states_dirty = 0; }
            for (u32 i = 0; i < cnt; i++, d += sz) {
                u32 a = RD16(d), b = RD16(d + 2);
                rc_lines++;
                if (a >= MAXV || b >= MAXV) continue;
                TLV l[2] = { verts[a], verts[b] };
                for (int k = 0; k < 2; k++) if (!(l[k].rhw > 0.f)) l[k].rhw = 1.f;   /* see flush_tris */
                for (int k = 0; k < 2; k++) l[k].x += (rt_w - 320) / 2;   /* widescreen: E to the right */
                {   /* recorder: where each line is (only when the set changes) */
                    static float last[64][4];
                    static u32 lastc[64];
                    int li = rc_lines - 1;
                    if (li < 64 && (last[li][0] != l[0].x || last[li][1] != l[0].y || last[li][2] != l[1].x || last[li][3] != l[1].y || lastc[li] != l[0].c)) {
                        last[li][0] = l[0].x; last[li][1] = l[0].y; last[li][2] = l[1].x; last[li][3] = l[1].y; lastc[li] = l[0].c;
                        rec_gfx("D3D line %d: %.1f,%.1f -> %.1f,%.1f colour %08x/%08x (Execute from %08x)", li, l[0].x, l[0].y, l[1].x, l[1].y, l[0].c, l[1].c, exec_ra);
                        if (li == 0) {   /* who drew it: code addresses on the guest stack */
                            char st[400]; int k = 0, n = 0;
                            st[0] = 0;
                            for (u32 sp = exec_sp; sp < exec_sp + 0x400 && n < 14; sp += 4) {
                                u32 v = RD32(sp);
                                if (v >= 0x401000u && v < 0x4e0000u) { k += snprintf(st + k, sizeof st - k, " %08x", v); n++; }
                            }
                            rec_gfx("D3D line stack:%s", st);
                        }
                    }
                }
                /* one game pixel wide, as at 320x240: a quad N render pixels thick
                   (a plain line would be 1/N as thick as in the original) */
                for (int k = 0; k < 2; k++) { l[k].x = (l[k].x + 0.5f) * N; l[k].y = (l[k].y + 0.5f) * N; }
                float dx = l[1].x - l[0].x, dy = l[1].y - l[0].y, len = sqrtf(dx * dx + dy * dy);
                if (len < 0.001f) { dx = 1; dy = 0; len = 1; }
                float ux = dx / len * N * 0.5f, uy = dy / len * N * 0.5f;   /* half a game pixel along, and across: (-uy, ux) */
                TLV q[4] = { l[0], l[0], l[1], l[1] };
                q[0].x = l[0].x - ux - uy; q[0].y = l[0].y - uy + ux;
                q[1].x = l[0].x - ux + uy; q[1].y = l[0].y - uy - ux;
                q[2].x = l[1].x + ux - uy; q[2].y = l[1].y + uy + ux;
                q[3].x = l[1].x + ux + uy; q[3].y = l[1].y + uy - ux;
                for (int k = 0; k < 4; k++) { q[k].x -= 0.5f; q[k].y -= 0.5f; }
                IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);   /* either winding */
                IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, sizeof(TLV));
                states_dirty = 1;
                dirty3d = 1; drew = 1;
            }
            break;
        case 13:  /* SPAN */
            if (!unknown_op_logged[op]++) rt_log("d3d: execute op %u not drawn\n", op);
            break;
        case 4: case 5: case 6: case 7: case 14:   /* matrices, transform/light state, status: nothing for TL vertices */
            break;
        case 10:  /* TEXTURELOAD dest src */
            for (u32 i = 0; i < cnt; i++, d += sz) {
                u32 dh = RD32(d), sh = RD32(d + 4);
                if (dh > 0 && dh < (u32)ntex && sh > 0 && sh < (u32)ntex) {
                    u32 dm, sm; int dw, dhh, dp, db, sw, shh, sp, sb;
                    if (dd_surf_info(texs[dh].surf, &dm, &dw, &dhh, &dp, &db) && dd_surf_info(texs[sh].surf, &sm, &sw, &shh, &sp, &sb) && dw == sw && dhh == shh && db == sb) {
                        for (int y = 0; y < dhh; y++) memcpy(MEM + dm + y * dp, MEM + sm + y * sp, dw * db / 8);
                        texs[dh].dirty = 1;
                        if ((int)rs[1] == (int)dh) states_dirty = 1;
                    }
                }
            }
            break;
        case 11:  /* EXIT */
            p = end;
            break;
        case 12:  /* BRANCHFORWARD: not used by Sentient */
            if (!unknown_op_logged[op]++) rt_log("d3d: execute op BRANCHFORWARD ignored\n");
            break;
        default:
            if (op < 16 && !unknown_op_logged[op]++) rt_log("d3d: unknown execute op %u\n", op);
            if (op >= 16) { static int l; if (l++ < 5) rt_log("d3d: bad execute op %u at +%x\n", op, d - 4 - base); p = end; }
            break;
        }
    }
    flush_tris();
    IDirect3DDevice9_EndScene(dev);
    {
        char tl[64] = "";
        for (int k = 0; k < rc_ntex; k++) snprintf(tl + strlen(tl), sizeof tl - strlen(tl), "%s%d", k ? "," : "", rc_tex[k]);
        rec_gfx("D3D draw device %d: %d triangles (%d blended) %d points %d lines, %d state changes, %u vertices, textures %s | z %.4f..%.4f (%d outside 0..1) rhw %g..%g perspective %s | diffuse max %02x, specular alpha %02x..%02x, fog %u (colour %06x), specular %u, mapblends %x | light %% per 32: %u %u %u %u %u %u %u %u, tinted %u%%, mean %02x%02x%02x", curdev,
                rc_tris, rc_blend, rc_points, rc_lines, rc_states, vcnt, rc_ntex ? tl : "none", rc_tris ? rc_zmin : 0.f, rc_tris ? rc_zmax : 0.f, rc_zout,
                rc_tris ? rc_wmin : 0.f, rc_tris ? rc_wmax : 0.f, rc_persp == 3 ? "off+on" : rc_persp == 2 ? "on" : rc_persp == 1 ? "off" : "-",
                rc_dmax, rc_samin, rc_samax, rc_fog, rs[34] & 0xffffff, rc_spec, rc_mb,
                rc_hn ? rc_hist[0] * 100 / rc_hn : 0, rc_hn ? rc_hist[1] * 100 / rc_hn : 0, rc_hn ? rc_hist[2] * 100 / rc_hn : 0, rc_hn ? rc_hist[3] * 100 / rc_hn : 0,
                rc_hn ? rc_hist[4] * 100 / rc_hn : 0, rc_hn ? rc_hist[5] * 100 / rc_hn : 0, rc_hn ? rc_hist[6] * 100 / rc_hn : 0, rc_hn ? rc_hist[7] * 100 / rc_hn : 0,
                rc_hn ? rc_tint * 100 / rc_hn : 0, rc_hn ? rc_sr / rc_hn : 0, rc_hn ? rc_sg / rc_hn : 0, rc_hn ? rc_sb / rc_hn : 0);
    }
}

/* ---------------- IDirect3D ---------------- */
static void x_AddRef(void) { RET(2, 1); }
static void x_Release(void) { RET(1, 1); }
static void x_ok1(void) { RET(D3D_OK, 1); }
static void x_ok2(void) { RET(D3D_OK, 2); }
static void x_ok3(void) { RET(D3D_OK, 3); }
static void x_ok4(void) { RET(D3D_OK, 4); }
static void x_unsup2(void) { RET(DDERR_UNSUPPORTED, 2); }
static void x_unsup3(void) { RET(DDERR_UNSUPPORTED, 3); }
static void x_unsup4(void) { RET(DDERR_UNSUPPORTED, 4); }
static void x_unsup5(void) { RET(DDERR_UNSUPPORTED, 5); }
static void x_QI(void) { WR32(ARG(2), ARG(0)); RET(D3D_OK, 3); }

/* the D3DDEVICEDESC (DirectX 3, 0xac bytes) of a hardware RGB device */
static void dev_desc(u32 d, int hw)
{
    memset(MEM + d, 0, 0xac);
    WR32(d, 0xac);
    if (!hw) return;                      /* software description: empty */
    WR32(d + 4, 0x7ff);                   /* every D3DDD_ field valid */
    WR32(d + 8, 2);                       /* D3DCOLOR_RGB */
    WR32(d + 0xc, 0x1 | 0x10 | 0x40 | 0x200 | 0x400 | 0x800);   /* FLOATTLVERTEX, EXECUTESYSTEMMEMORY, TLVERTEXSYSTEMMEMORY, TEXTUREVIDEOMEMORY, DRAWPRIMTLVERTEX, CANRENDERAFTERFLIP */
    WR32(d + 0x10, 8); WR32(d + 0x14, 1);                          /* transform caps: CLIP */
    WR32(d + 0x18, 1);                                             /* bClipping */
    WR32(d + 0x1c, 16); WR32(d + 0x20, 7); WR32(d + 0x24, 2); WR32(d + 0x28, 8);   /* lighting caps */
    for (int k = 0; k < 2; k++) {        /* line caps (0x2c), triangle caps (0x64) */
        u32 c = d + (k ? 0x64 : 0x2c);
        WR32(c + 0x00, 0x38);
        WR32(c + 0x04, 0x7f);            /* misc: masks, culling */
        WR32(c + 0x08, 0x1 | 0x10 | 0x20 | 0x80);   /* raster: DITHER ZTEST SUBPIXEL FOGVERTEX */
        WR32(c + 0x0c, 0xff);            /* z compare: all */
        WR32(c + 0x10, 0x1fff);          /* src blend: all */
        WR32(c + 0x14, 0x1fff);          /* dest blend: all */
        WR32(c + 0x18, 0xff);            /* alpha compare: all */
        WR32(c + 0x1c, 0xfffff);         /* shade: colour/specular/alpha/fog gouraud+flat */
        WR32(c + 0x20, 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x20);   /* texture: PERSPECTIVE POW2 ALPHA TRANSPARENCY BORDER SQUAREONLY */
        WR32(c + 0x24, 0x3f);            /* filter: nearest, linear, mip* */
        WR32(c + 0x28, 0xff);            /* texture blend: all */
        WR32(c + 0x2c, 0x7);             /* address: wrap, mirror, clamp */
    }
    WR32(d + 0x9c, 0x400 | 0x100);       /* render bit depth: DDBD_16, DDBD_32 */
    WR32(d + 0xa0, 0x400);               /* z-buffer: DDBD_16 */
    WR32(d + 0xa4, 0);                   /* no buffer size limit */
    WR32(d + 0xa8, 65535);               /* vertices */
}

static const u8 GUID_HAL[16] = { 0xe0, 0x3d, 0xe6, 0x84, 0xaa, 0x46, 0xcf, 0x11, 0x81, 0x6f, 0x00, 0x00, 0xc0, 0x20, 0x15, 0x6e };

/* EnumDevices(this, cb, ctx): one hardware RGB device */
static void d3d_EnumDevices(void)
{
    u32 g = gmalloc(16), hw = gmalloc(0xac), sw = gmalloc(0xac);
    memcpy(MEM + g, GUID_HAL, 16);
    dev_desc(hw, 1);
    dev_desc(sw, 0);
    u32 desc = gstrdup("PC Native Direct3D"), name = gstrdup("Direct3D HAL");
    guest_call(ARG(1), 6, g, desc, name, hw, sw, ARG(2));
    RET(D3D_OK, 3);
}
static void d3d_CreateMaterial(void)
{
    if (nmat >= NMAT) RET(DDERR_GENERIC, 3);
    Mat *m = &mats[nmat];
    memset(m, 0, sizeof *m);
    m->obj = new_obj(vt_mat, nmat);
    nmat++;
    WR32(ARG(1), m->obj);
    RET(D3D_OK, 3);
}
static void d3d_CreateViewport(void)
{
    if (nvp >= NVP) RET(DDERR_GENERIC, 3);
    Vp *v = &vps[nvp];
    memset(v, 0, sizeof *v);
    v->obj = new_obj(vt_vp, nvp);
    v->w = 640; v->h = 480;
    nvp++;
    WR32(ARG(1), v->obj);
    RET(D3D_OK, 3);
}
static void d3d_CreateLight(void) { WR32(ARG(1), new_obj(vt_light, 0)); RET(D3D_OK, 3); }

/* ---------------- IDirect3DMaterial ---------------- */
/* SetMaterial(this, D3DMATERIAL*): diffuse colour at +4 (r,g,b,a floats) */
static void m_SetMaterial(void)
{
    int i = idx_of(ARG(0));
    if (i > 0 && i < NMAT) for (int k = 0; k < 4; k++) { u32 b = RD32(ARG(1) + 4 + 4 * k); memcpy(&mats[i].col[k], &b, 4); }
    RET(D3D_OK, 2);
}
static void m_GetMaterial(void) { RET(D3D_OK, 2); }
static void m_GetHandle(void) { WR32(ARG(2), (u32)idx_of(ARG(0))); RET(D3D_OK, 3); }

/* ---------------- IDirect3DViewport ---------------- */
static void v_SetViewport(void)
{
    int i = idx_of(ARG(0));
    u32 d = ARG(1);
    if (i > 0 && i < NVP) { vps[i].x = RD32(d + 4); vps[i].y = RD32(d + 8); vps[i].w = RD32(d + 12); vps[i].h = RD32(d + 16); }
    RET(D3D_OK, 2);
}
static void v_GetViewport(void)
{
    int i = idx_of(ARG(0));
    u32 d = ARG(1);
    if (i > 0 && i < NVP) { WR32(d + 4, vps[i].x); WR32(d + 8, vps[i].y); WR32(d + 12, vps[i].w); WR32(d + 16, vps[i].h); }
    RET(D3D_OK, 2);
}
static void v_SetBackground(void) { int i = idx_of(ARG(0)); if (i > 0 && i < NVP) vps[i].bg = ARG(1); RET(D3D_OK, 2); }
static void v_GetBackground(void) { int i = idx_of(ARG(0)); WR32(ARG(1), i > 0 && i < NVP ? vps[i].bg : 0); WR32(ARG(2), 1); RET(D3D_OK, 3); }
/* Clear(this, count, rects, flags): 1 = target (background material), 2 = z-buffer */
static void v_Clear(void)
{
    int i = idx_of(ARG(0));
    u32 n = ARG(1), r = ARG(2), fl = ARG(3);
    if (i > 0 && i < 16 && vp_dev[i]) select_dev((int)vp_dev[i]);
    if (!rt_s && rt_surf) rt_create();
    if (!rt_s) RET(D3D_OK, 4);
    sync_2d();
    u32 col = 0;
    if (i > 0 && i < NVP && vps[i].bg > 0 && vps[i].bg < (u32)NMAT) {
        Mat *m = &mats[vps[i].bg];
        int cr = (int)(m->col[0] * 255 + 0.5f), cg = (int)(m->col[1] * 255 + 0.5f), cb = (int)(m->col[2] * 255 + 0.5f);
        col = ((u32)(cr < 0 ? 0 : cr > 255 ? 255 : cr) << 16) | ((u32)(cg < 0 ? 0 : cg > 255 ? 255 : cg) << 8) | (u32)(cb < 0 ? 0 : cb > 255 ? 255 : cb);
    }
    D3DRECT rr[16];
    if (n > 16) n = 16;
    for (u32 k = 0; k < n; k++) {
        rr[k].x1 = (s32)RD32(r + 16 * k) * N; rr[k].y1 = (s32)RD32(r + 16 * k + 4) * N;
        rr[k].x2 = (s32)RD32(r + 16 * k + 8) * N; rr[k].y2 = (s32)RD32(r + 16 * k + 12) * N;
        /* widescreen: the game clears its 4:3 view (320 x 240) - the whole wide picture */
        if (rt_w > 320 && rr[k].x1 == 0 && rr[k].x2 == 320 * N) rr[k].x2 = rt_w * N;
    }
    IDirect3DDevice9_BeginScene(dev);
    set_target();
    DWORD f = ((fl & 1) ? D3DCLEAR_TARGET : 0) | ((fl & 2) && zb_s ? D3DCLEAR_ZBUFFER : 0);
    if (f) IDirect3DDevice9_Clear(dev, n, n ? rr : NULL, f, col, 1.0f, 0);
    rec_gfx("D3D clear device %d:%s%s colour %06x, %u rect(s)%s", curdev, (fl & 1) ? " picture" : "", (fl & 2) ? " depth" : "", col, n,
            n ? "" : " (whole)");
    IDirect3DDevice9_EndScene(dev);
    if (fl & 1) dirty3d = 1;
    RET(D3D_OK, 4);
}

/* ---------------- IDirect3DTexture ---------------- */
/* a texture or device interface is the surface's: one reference count */
static void t_AddRef(void) { int i = idx_of(ARG(0)); RET(i > 0 && i < ntex && texs[i].surf ? dd_surf_addref(texs[i].surf) : 1, 1); }
static void t_Release(void) { int i = idx_of(ARG(0)); RET(i > 0 && i < ntex && texs[i].surf ? dd_surf_release(texs[i].surf) : 0, 1); }
static void dv_AddRef(void) { int i = idx_of(ARG(0)); RET(i > 0 && i < ndev && devs[i].surf ? dd_surf_addref(devs[i].surf) : 1, 1); }
static void dv_Release(void) { int i = idx_of(ARG(0)); RET(i > 0 && i < ndev && devs[i].surf ? dd_surf_release(devs[i].surf) : 0, 1); }
/* GetHandle(this, device, &handle) */
static void t_GetHandle(void) { WR32(ARG(2), (u32)idx_of(ARG(0))); RET(D3D_OK, 3); }
/* Load(this, src texture): copy the source surface's pixels into ours */
static void t_Load(void)
{
    int di = idx_of(ARG(0)), si = idx_of(ARG(1));
    if (di <= 0 || di >= ntex || si <= 0 || si >= ntex) RET(DDERR_INVALIDPARAMS, 2);
    u32 dm, sm; int dw, dh, dp, db, sw, sh, sp, sb;
    if (!dd_surf_info(texs[di].surf, &dm, &dw, &dh, &dp, &db) || !dd_surf_info(texs[si].surf, &sm, &sw, &sh, &sp, &sb)) RET(DDERR_INVALIDPARAMS, 2);
    if (dw != sw || dh != sh || db != sb) { rt_log("d3d: Load %dx%d/%d -> %dx%d/%d\n", sw, sh, sb, dw, dh, db); RET(DDERR_INVALIDPARAMS, 2); }
    for (int y = 0; y < dh; y++) memcpy(MEM + dm + y * dp, MEM + sm + y * sp, dw * db / 8);
    texs[di].dirty = 1;
    RET(D3D_OK, 2);
}
static void t_PaletteChanged(void) { int i = idx_of(ARG(0)); if (i > 0 && i < ntex) texs[i].dirty = 1; RET(D3D_OK, 3); }

/* ---------------- IDirect3DExecuteBuffer ---------------- */
/* Lock(this, D3DEXECUTEBUFFERDESC*): size, flags, caps, buffer size, lpData */
static void e_Lock(void)
{
    int i = idx_of(ARG(0));
    if (i <= 0 || i >= NEB) RET(DDERR_INVALIDPARAMS, 2);
    WR32(ARG(1) + 4, 1 | 4);
    WR32(ARG(1) + 12, ebs[i].size);
    WR32(ARG(1) + 16, ebs[i].mem);
    ebs[i].locked = 1;
    RET(D3D_OK, 2);
}
static void e_Unlock(void) { int i = idx_of(ARG(0)); if (i > 0 && i < NEB) ebs[i].locked = 0; RET(D3D_OK, 1); }
static void e_SetExecuteData(void)
{
    int i = idx_of(ARG(0));
    if (i > 0 && i < NEB) for (int k = 0; k < 12; k++) ebs[i].ed[k] = RD32(ARG(1) + 4 * k);
    RET(D3D_OK, 2);
}
static void e_GetExecuteData(void)
{
    int i = idx_of(ARG(0));
    if (i > 0 && i < NEB) for (int k = 0; k < 12; k++) WR32(ARG(1) + 4 * k, ebs[i].ed[k]);
    RET(D3D_OK, 2);
}

/* ---------------- IDirect3DDevice ---------------- */
static void dv_GetCaps(void) { dev_desc(ARG(1), 1); dev_desc(ARG(2), 0); RET(D3D_OK, 3); }
/* CreateExecuteBuffer(this, desc, &eb, outer) */
static void dv_CreateExecuteBuffer(void)
{
    if (neb >= NEB) RET(DDERR_GENERIC, 4);
    u32 d = ARG(1), fl = RD32(d + 4);
    EB *e = &ebs[neb];
    memset(e, 0, sizeof *e);
    e->size = RD32(d + 12);
    e->mem = (fl & 4) && RD32(d + 16) ? RD32(d + 16) : gcalloc(e->size ? e->size : 4);
    e->obj = new_obj(vt_eb, neb);
    neb++;
    DBG("d3d: execute buffer %u bytes\n", e->size);
    WR32(ARG(2), e->obj);
    RET(D3D_OK, 4);
}
/* Execute(this, eb, viewport, flags) */
static void dv_Execute(void)
{
    int i = idx_of(ARG(1));
    select_dev(idx_of(ARG(0)));
    static int n;
    if (dbg && n++ < 20) rt_log("d3d: Execute device %d eb %d (%u vertices, %u instruction bytes)\n", curdev, i, i > 0 && i < NEB ? ebs[i].ed[2] : 0, i > 0 && i < NEB ? ebs[i].ed[4] : 0);
    exec_ra = RD32(cpu.r[R_ESP]); exec_sp = cpu.r[R_ESP];
    if (i > 0 && i < NEB) execute(&ebs[i]);
    RET(D3D_OK, 4);
}
/* EnumTextureFormats(this, cb, ctx): 16-bit RGB 565 (the display's format) */
static void dv_EnumTextureFormats(void)
{
    u32 d = gcalloc(0x6c);
    WR32(d, 0x6c);
    WR32(d + 4, 0x1000);
    WR32(d + 0x48, 32); WR32(d + 0x48 + 4, 0x40); WR32(d + 0x48 + 12, 16);
    WR32(d + 0x48 + 16, 0xf800); WR32(d + 0x48 + 20, 0x07e0); WR32(d + 0x48 + 24, 0x001f);
    guest_call(ARG(1), 2, d, ARG(2));
    RET(D3D_OK, 3);
}
static void dv_GetStats(void) { RET(D3D_OK, 2); }
/* AddViewport(this, viewport): which device a viewport's Clear draws on */
static void dv_AddViewport(void) { int v = idx_of(ARG(1)); if (v > 0 && v < 16) vp_dev[v] = (u32)idx_of(ARG(0)); RET(D3D_OK, 2); }
static void dv_GetDirect3D(void) { WR32(ARG(1), obj_d3d); RET(D3D_OK, 2); }

/* ---------------- creation (ddraw.c) ---------------- */
static u32 make_vt(const NativeFn *fns, const char *pfx, int n)
{
    u32 vt = gmalloc(4 * n);
    for (int i = 0; i < n; i++) {
        char *nm = malloc(48);
        snprintf(nm, 48, "%s#%d", pfx, i);
        WR32(vt + 4 * i, thunk_new(fns[i], nm));
    }
    return vt;
}

static void init_vtables(void)
{
    if (vt_d3d) return;
    dbg = getenv(ENV("D3DDEBUG")) != NULL;
    static const NativeFn d3[] = { x_QI, x_AddRef, x_Release, x_ok2, d3d_EnumDevices, d3d_CreateLight, d3d_CreateMaterial,
                                   d3d_CreateViewport, x_unsup3 };
    vt_d3d = make_vt(d3, "IDirect3D", 9);
    static const NativeFn dv[] = { x_QI, dv_AddRef, dv_Release, x_ok4, dv_GetCaps, x_ok3, dv_CreateExecuteBuffer, dv_GetStats,
                                   dv_Execute, dv_AddViewport, x_ok2, x_unsup4, x_unsup5, x_unsup3, dv_EnumTextureFormats, x_unsup2,
                                   x_ok3, x_ok3, x_ok2, x_ok1, x_ok1, dv_GetDirect3D };
    vt_dev = make_vt(dv, "IDirect3DDevice", 22);
    static const NativeFn vp[] = { x_QI, x_AddRef, x_Release, x_ok2, v_GetViewport, v_SetViewport, x_unsup5, x_unsup5,
                                   v_SetBackground, v_GetBackground, x_ok2, x_unsup3, v_Clear, x_ok2, x_ok2, x_unsup4 };
    vt_vp = make_vt(vp, "IDirect3DViewport", 16);
    static const NativeFn mt[] = { x_QI, x_AddRef, x_Release, x_ok2, m_SetMaterial, m_GetMaterial, m_GetHandle, x_ok1, x_ok1 };
    vt_mat = make_vt(mt, "IDirect3DMaterial", 9);
    static const NativeFn tx[] = { x_QI, t_AddRef, t_Release, x_ok3, t_GetHandle, t_PaletteChanged, t_Load, x_ok1 };
    vt_tex = make_vt(tx, "IDirect3DTexture", 8);
    static const NativeFn eb[] = { x_QI, x_AddRef, x_Release, x_ok3, e_Lock, e_Unlock, e_SetExecuteData, e_GetExecuteData, x_ok4, x_ok2 };
    vt_eb = make_vt(eb, "IDirect3DExecuteBuffer", 10);
    static const NativeFn lt[] = { x_QI, x_AddRef, x_Release, x_ok2, x_ok2, x_ok2 };
    vt_light = make_vt(lt, "IDirect3DLight", 6);
    u32 *r = rs_default;
    r[7] = 1; r[14] = 1; r[23] = 4; r[9] = 2; r[22] = 1; r[21] = 2; r[19] = 5; r[20] = 6; r[8] = 3; r[3] = 1;
}

/* DirectDraw::QueryInterface(IID_IDirect3D) */
u32 d3d_object(void)
{
    init_vtables();
    if (!obj_d3d) obj_d3d = new_obj(vt_d3d, 0);
    return obj_d3d;
}

/* Surface::QueryInterface: a device (render target = this surface) or a
   texture interface for it; 0 = not ours */
u32 d3d_surface_qi(u32 surf, u32 iid)
{
    static const u8 IID_TEX[16] = { 0xe0, 0xd9, 0xdc, 0x2c, 0xa0, 0x25, 0xcf, 0x11, 0xa3, 0x1a, 0x00, 0xaa, 0x00, 0xb9, 0x33, 0x56 };
    init_vtables();
    if (!memcmp(MEM + iid, GUID_HAL, 16)) {
        int i = dev_of_surf(surf);
        if (!i) {
            if (ndev >= NDEV) return 0;
            i = ndev++;
            memset(&devs[i], 0, sizeof devs[i]);
            devs[i].obj = new_obj(vt_dev, i);
            devs[i].surf = surf;
            memcpy(devs[i].rs, rs_default, sizeof rs_default);
            select_dev(i);
            rt_create();
        }
        rt_log("d3d: device %d on surface %08x\n", i, surf);
        rec_gfx("D3D device %d on surface %08x (picture %dx%d at %dx)", i, surf, devs[i].w ? devs[i].w : rt_w, devs[i].h ? devs[i].h : rt_h, N);
        return devs[i].obj;
    }
    if (!memcmp(MEM + iid, IID_TEX, 16)) {
        int si = dd_surf_index(surf);
        if (si > 0 && si < 8192 && surf_tex[si] && texs[surf_tex[si]].surf == surf) return texs[surf_tex[si]].obj;
        int k = 1;
        while (k < ntex && texs[k].obj) k++;
        if (k == ntex) { if (ntex >= NTEX) { rt_log("d3d: out of textures\n"); return 0; } ntex++; }
        Tex *t = &texs[k];
        memset(t, 0, sizeof *t);
        t->obj = new_obj(vt_tex, k);
        t->surf = surf;
        t->dirty = 1;
        if (si > 0 && si < 8192) surf_tex[si] = (u16)k;
        return t->obj;
    }
    return 0;
}

/* Video > Internal Resolution changed: every render target again at the new
   size (the next frame draws into it) */
void d3d_rescale(void)
{
    int keep = curdev;
    for (int i = 1; i < ndev; i++) {
        if (!devs[i].surf) continue;
        select_dev(i);
        sync_2d();
        resolve();
        rt_create();
    }
    if (keep > 0) select_dev(keep);
}

/* test switch SENT_HISHOT: the N x picture as a BMP */
void d3d_shot(const char *path)
{
    if (main_dev > 0) select_dev(main_dev);
    if (!rt_s || !dev) return;
    IDirect3DSurface9 *sys = NULL;
    if (FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(dev, rt_w * N, rt_h * N, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL))) return;
    if (SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(dev, rt_s, sys))) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY))) {
            FILE *f = fopen(path, "wb");
            int w = rt_w * N, h = rt_h * N;
            if (f) {
                BITMAPFILEHEADER fh = { 0x4d42, (DWORD)(sizeof fh + 40 + w * h * 4), 0, 0, sizeof fh + 40 };
                BITMAPINFOHEADER ih = { 40, w, -h, 1, 32, 0, (DWORD)(w * h * 4), 0, 0, 0, 0 };
                fwrite(&fh, sizeof fh, 1, f);
                fwrite(&ih, 40, 1, f);
                for (int y = 0; y < h; y++) fwrite((u8 *)lr.pBits + y * lr.Pitch, 4, w, f);
                fclose(f);
            }
            IDirect3DSurface9_UnlockRect(sys);
        }
    }
    IDirect3DSurface9_Release(sys);
}
