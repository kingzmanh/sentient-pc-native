/* Sentient-specific hooks and tweaks (natives listed in tools/native_sentient.txt). */
#include <stdlib.h>
#include "rt.h"

static int voicedebug(void) { static int v = -1; if (v < 0) v = getenv(ENV("VOICEDEBUG")) != NULL; return v; }

/* WASD = the arrow keys (walk, turn) while the game is showing its 3D view:
   the view's draw (thunk 401d75 -> 405a20) ran in the last 300 ms.  In menus
   (save names, the Control screen) the letters stay letters. */
static u32 view_drawn_ms;
static int view_dbg = -1;
void N_view_draw(void)
{
    view_drawn_ms = now_ms();
    if (view_dbg < 0) view_dbg = getenv(ENV("VIEWDEBUG")) != NULL;
    if (view_dbg) { static u32 last; if (now_ms() - last > 1000) { last = now_ms(); rt_log("view draw %u\n", now_ms()); } }
    rt_wrap_orig("N_view_draw", NULL)();
}
/* nothing in Sentient takes typed text (saves are 10 slots): WASD always */
int game_wasd_active(void) { return 1; }

/* ddraw.c: game-specific presenters (none yet) */
int movie_present(u32 mem, int pitch) { (void)mem; (void)pitch; return 0; }
int pano_present(u32 mem, int pitch) { (void)mem; (void)pitch; return 0; }

/* DEBUG (SENT_VOICEDEBUG): who destroyed an object - 408b40 is the base
   class destructor; a ring of (object, code addresses on the stack). */
#define DRING 4096
static struct { u32 obj, ms, ra[8]; } dring[DRING];
static int dpos;
void N_base_dtor(void)
{
    if (voicedebug()) {
        int i = dpos++ % DRING, k = 0;
        dring[i].obj = cpu.r[R_ECX];
        dring[i].ms = now_ms();
        for (u32 sp = cpu.r[R_ESP]; sp < cpu.r[R_ESP] + 0x400 && k < 8; sp += 4) {
            u32 v = RD32(sp);
            if (v >= 0x401000u && v < 0x4f8000u) dring[i].ra[k++] = v;
        }
        while (k < 8) dring[i].ra[k++] = 0;
    }
    rt_wrap_orig("N_base_dtor", NULL)();
}
static void dring_find(u32 obj)
{
    for (int j = 0; j < DRING; j++)
        if (dring[j].obj == obj) {
            rt_log("  destroyed at %u ms by:", dring[j].ms);
            for (int k = 0; k < 8; k++) rt_log(" %08x", dring[j].ra[k]);
            rt_log("\n");
        }
}

/* DEBUG (SENT_VOICEDEBUG): 49e060 scans a sound's 8 voices (handle at
   this+0x1c: +4 lock count, +8 base, +0xc offset -> 8 buffer pointers) for a
   free one.  Logs the table when an entry is not a DirectSound buffer. */
u32 dsound_buf_vtable(void);
void N_voice_scan(void)
{
    u32 self = cpu.r[R_ECX];
    if (voicedebug()) {
        u32 h = RD32(self + 0x1c), base = RD32(h + 8), off = RD32(h + 0xc), t = base + off;
        for (int i = 0; i < 8; i++) {
            u32 e = RD32(t + 4 * i);
            if (e && RD32(e) != dsound_buf_vtable()) {
                static int n;
                if (n++ < 20) {
                    rt_log("voicescan: sound %08x vt %08x handle %08x base %08x off %08x ra %08x entry %d = %08x:", self, RD32(self), h, base, off, RD32(cpu.r[R_ESP]), i, e);
                    for (int k = 0; k < 8; k++) rt_log(" %08x", RD32(t + 4 * k));
                    rt_log("\n");
                    dring_find(self);
                }
                break;
            }
        }
    }
    rt_wrap_orig("N_voice_scan", NULL)();
}

/* channel -> the sound (bank << 16 | sample) last started on it */
static u32 chan_owner[9];

/* DEBUG (SENT_VOICEDEBUG): 49d250 = play a sound request (arg: +0x1c id =
   bank << 16 | sample). */
void N_snd_play(void)
{
    u32 req = RD32(cpu.r[R_ESP] + 4);
    if (voicedebug()) {
        static int n;
        if (n++ < 200) rt_log("sndplay: this %08x req %08x id %08x [0] %08x [4] %08x ra %08x\n", cpu.r[R_ECX], req, RD32(req + 0x1c), RD32(req), RD32(req + 4), RD32(cpu.r[R_ESP]));
    }
    u32 id = RD32(req + 0x1c), ra = RD32(cpu.r[R_ESP]);
    rt_wrap_orig("N_snd_play", NULL)();
    {   /* the channel (1..8) this sound now owns - see N_script_levels */
        int ch = (int)(s16)cpu.r[R_EAX];
        if (ch >= 1 && ch <= 8) chan_owner[ch] = id;
    }
    /* recorder: the game asks for a sound (bank << 16 | sample), the voice it got (-1 = none free) */
    rec_snd("GAME plays sound %02x:%04x (bank %u sample %u) priority %08x mode %u -> voice %d (from %08x)", id >> 16, id & 0xffff, (id >> 16) & 0xff, id & 0xffff,
            RD32(req), RD32(req + 4), (int)(s16)cpu.r[R_EAX], ra);
}

/* ---- Direct3D at full size (d3d.c draws it at N x) ----
   The game's D3D driver lays its screen out at a fixed 320x240 (47b050,
   GetSize) and shows it by copying that from the back buffer into the
   middle of the 640x480 primary, or stretching it (47b0a0) - for the 3D
   cards of 1997.  The DirectDraw driver's GetSize returns its real size,
   this + 0x20 (640x480): so does the D3D driver now, and the frame is
   shown whole, through d3d.c's N x picture. */
void N_d3d_getsize(void)
{
    if (getenv(ENV("D3D320"))) { rt_wrap_orig("N_d3d_getsize", NULL)(); return; }   /* test: the original 320x240 */
    static int n;
    if (n++ < 5) rt_log("d3d GetSize %dx%d ra %08x\n", RD16(cpu.r[R_ECX] + 0x20), RD16(cpu.r[R_ECX] + 0x22), RD32(cpu.r[R_ESP]));
    RET(cpu.r[R_ECX] + 0x20, 0);
}
void d3d_show(u32 back, u32 primary);
void N_d3d_show(void)
{
    if (getenv(ENV("D3D320"))) { rt_wrap_orig("N_d3d_show", NULL)(); return; }
    u32 self = cpu.r[R_ECX];
    static int n;
    if (n++ < 3 || !(n % 300)) rt_log("d3d show back %08x primary %08x zoom shift %u\n", RD32(self + 0x9c), RD32(self + 0x98), RD32(0x521ef8u));
    d3d_show(RD32(self + 0x9c), RD32(self + 0x98));
    cpu.r[R_ECX] = self;
    guest_call(0x47b140u, 0);      /* the original then clears the back buffer's z (viewport Clear) */
    RET(0, 0);
}

/* DEBUG (SENT_D3DDEBUG): 47d6e0 = the D3D driver's "software drawing" switch
   (this + 0x12208: 1 = the game's own rasteriser, 0 = Direct3D) */
void N_d3d_setsw(void)
{
    static int dbgsw = -1, n;
    if (dbgsw < 0) dbgsw = getenv(ENV("D3DDEBUG")) != NULL;
    if (dbgsw && n++ < 80) rt_log("d3d software=%u (was %u) ra %08x %08x\n", RD32(cpu.r[R_ESP] + 4), RD32(cpu.r[R_ECX] + 0x12208),
                                RD32(cpu.r[R_ESP]), RD32(cpu.r[R_ESP] + 0x10));
    rt_wrap_orig("N_d3d_setsw", NULL)();
}

/* Right-button look.  The game view's event handler 44c540 (thunk 40105f),
   event 7 = the pointer moved: it STORES the move since the last position
   in 501290/501292 (consumed and cleared by the player update 4095f0 once a
   frame), then warps the pointer back to the view's centre.  The next poll
   reports that warp as a move of 0, which overwrote the real move before the
   frame used it: nearly all of the look was lost (it felt extremely slow).
   Here the moves made within a frame add up instead. */
void N_view_event(void)
{
    static int dbg = -1, n;
    if (dbg < 0) dbg = getenv(ENV("LOOKDEBUG")) != NULL;
    u32 ev = RD32(cpu.r[R_ESP] + 4);
    u16 type = RD16(ev);
    s16 dx0 = (s16)RD16(0x501290u), dy0 = (s16)RD16(0x501292u);
    u32 pos = RD32(ev + 8);
    s16 px = (s16)RD16(0x58e830u), py = (s16)RD16(0x58e832u);
    rt_wrap_orig("N_view_event", NULL)();
    if (type == 7 && RD32(0x501288u)) {
        s16 dx = (s16)RD16(0x501290u), dy = (s16)RD16(0x501292u);
        WR16(0x501290u, (u16)(s16)(dx0 + dx));
        WR16(0x501292u, (u16)(s16)(dy0 + dy));
    }
    if (dbg && (type == 6 || type == 7 || type == 5) && n++ < 200)
        rt_log("view event %u pos %d,%d prev %d,%d -> delta %d,%d look %u\n", type, (s16)(pos & 0xffff), (s16)(pos >> 16), px, py,
               (s16)RD16(0x501290u), (s16)RD16(0x501292u), RD32(0x501288u));
}

/* recorder: 49dec0 = the game sets a playing sound's left / right levels
   (0-65535, from where the sound is): volume = (max / 65535 - 1) * 4000
   hundredths of a dB (0 .. -40 dB), pan = (left - right) * 4000 / 65535 */
void N_snd_levels(void)
{
    u32 l = RD32(cpu.r[R_ESP] + 4) & 0xffff, r = RD32(cpu.r[R_ESP] + 8) & 0xffff, v = RD32(cpu.r[R_ESP] + 12), self = cpu.r[R_ECX];
    u32 mx = l > r ? l : r;
    rec_snd("GAME levels sound %08x voice %d: left %u right %u (%.0f%% / %.0f%%) -> volume %d pan %d", self, (int)v, l, r, l * 100.0 / 65535, r * 100.0 / 65535,
            (int)(((int)mx * 5 - 0x4fffb) * 800) / 0xffff, (int)(((int)l - (int)r) * 4000) / 0xffff);
    rt_wrap_orig("N_snd_levels", NULL)();
}

/* recorder: 49c210 = sound manager method +0x20, set one channel's left /
   right levels (the per-frame 3D sound update); who calls it, for which channel */
void N_chan_levels(void)
{
    u32 ch = RD32(cpu.r[R_ESP] + 4), l = RD32(cpu.r[R_ESP] + 8) & 0xffff, r = RD32(cpu.r[R_ESP] + 12) & 0xffff;
    u32 ra = RD32(cpu.r[R_ESP]), sm = cpu.r[R_ECX];
    u32 c = sm + 0x184 + ch * 0x18;
    rec_snd("GAME channel %u levels %u/%u (channel %04x %04x busy %u, from %08x, caller's caller %08x)", ch, l, r, RD16(c), RD16(c + 2), RD32(c + 0x10), ra,
            RD32(cpu.r[R_EBP] + 4));
    rt_wrap_orig("N_chan_levels", NULL)();
}

/* recorder: 465340 = script "set the levels of my sound" (bank, sample, channel, l, r) */
void N_script_levels(void)
{
    u32 a1 = RD32(cpu.r[R_ESP] + 4), a2 = RD32(cpu.r[R_ESP] + 8), ch = RD32(cpu.r[R_ESP] + 12);
    u32 sm = RD32(0x52b17cu);
    u32 smo = sm ? RD32(sm + 8) + RD32(sm + 0xc) : 0;
    u32 c = smo ? smo + 0x184 + ch * 0x18 : 0;
    /* Game bug: a script keeps the channel number of a positional sound and
       goes on setting that channel's 3D levels after the sound has ended -
       when another sound (the docking bay alarm) gets the channel, it is
       turned down to the old sound's distance (-37 dB).  The game's own
       "still playing?" check (465300) always says yes.  An update is only
       passed on while the channel still holds the script's sound. */
    u32 want = ((a1 >> 16) & 0xff) << 16 | ((a2 + 1) & 0xffff);
    if (ch >= 1 && ch <= 8 && chan_owner[ch] && chan_owner[ch] != want) {
        static u32 last_ch, last_owner, last_want;
        if (last_ch != ch || last_owner != chan_owner[ch] || last_want != want) {   /* once per case */
            last_ch = ch; last_owner = chan_owner[ch]; last_want = want;
            rec_snd("GAME script levels for sound %02x:%04x on channel %u DROPPED: the channel now plays %02x:%04x", want >> 16, want & 0xffff, ch,
                    chan_owner[ch] >> 16, chan_owner[ch] & 0xffff);
        }
        cpu.r[R_EAX] = 1;
        RET(1, 0);   /* cdecl: the caller pops the arguments */
    }
    (void)c;
    rt_wrap_orig("N_script_levels", NULL)();
}

/* recorder: 47e940 = the D3D driver takes a primitive (+0x18 type: 1 = line);
   for lines, the primitive's class and who made it (code addresses on the stack) */
int wide_w;   /* widescreen view width (0 = off), set by N_set_view below */
static int res_not_ready;
/* res_not_ready: times 4a1170 said "not in memory yet" */
void N_prim_add(void)
{
    {   /* widescreen: the view's size (0x52cad8 view + 0x90, the clip rectangle's source) */
        extern int wide_w;
        u32 cb = RD32(0x52cad8);
        if (wide_w && cb) {
            u32 co = RD32(RD32(cb + 100) + 4);
            if ((s16)RD16(co + 0x92 + cb) == 240 && (s16)RD16(co + 0x96 + cb) == 0 && (s16)RD16(co + 0x90 + cb) != wide_w &&
                (s16)RD16(co + 0x90 + cb) == 320 - 2 * (s16)RD16(co + 0x94 + cb)) {   /* the full view, 4:3 or widened by us */
                WR16(co + 0x90 + cb, (u16)wide_w);
                WR16(co + 0x94 + cb, (u16)(s16)(-(wide_w - 320) / 2));
            }
        } else if (cb) {   /* widescreen off again: the view back to 4:3 */
            u32 co = RD32(RD32(cb + 100) + 4);
            s16 vw = (s16)RD16(co + 0x90 + cb), vx = (s16)RD16(co + 0x94 + cb);
            if (vw > 320 && (s16)RD16(co + 0x92 + cb) == 240 && vw == 320 - 2 * vx) { WR16(co + 0x90 + cb, 320); WR16(co + 0x94 + cb, 0); }
        }
    }
    u32 p = RD32(cpu.r[R_ESP] + 4);
    {   /* recorder: every primitive class once, with its vertex writer (vtable[0]) and colour getter */
        static u32 seen_all[64]; static int na;
        u32 vt = RD32(p);
        int k = 0;
        while (k < na && seen_all[k] != vt) k++;
        if (k == na && na < 64) {
            seen_all[na++] = vt;
            rec_gfx("D3D primitive class %08x type %u flags %x verts %u: writer %08x, vt+4 %08x vt+8 %08x vt+c %08x", vt, RD32(p + 0x18), RD32(p + 0x14), RD32(p + 8),
                    RD32(vt), RD32(vt + 4), RD32(vt + 8), RD32(vt + 12));
        }
    }
    if (RD32(p + 0x18) == 1) {
        static u32 seen[16]; static int ns;
        u32 vt = RD32(p);
        int k = 0;
        while (k < ns && seen[k] != vt) k++;
        if (k == ns && ns < 16) {
            seen[ns++] = vt;
            char st[400]; int o = 0, n = 0;
            st[0] = 0;
            for (u32 sp = cpu.r[R_ESP]; sp < cpu.r[R_ESP] + 0x600 && n < 16; sp += 4) {
                u32 v = RD32(sp);
                if (v >= 0x401000u && v < 0x4e0000u) { o += snprintf(st + o, sizeof st - o, " %08x", v); n++; }
            }
            rec_gfx("D3D line primitive class %08x object %08x, stack:%s", vt, p, st);
        }
    }
    /* A sprite whose picture is not in memory yet: 4a1170 queues the load and
       says "not ready", and 47e940 then adds the sprite with no texture - a
       plain white square (the pointer, the frame after its shape changes,
       because the loader thread finishes a frame later here).  That one add is
       undone: the batch object (this, 0x4c bytes) and the two command words it
       patches are put back as they were. */
    u32 th = cpu.r[R_ECX], buf = RD32(th + 0x48), o10 = RD32(th + 0x10), o18 = RD32(th + 0x18), o1c = RD32(th + 0x1c);
    u32 snap[19], w18 = o18 >= 4 ? RD32(buf + o18 - 4) : 0, w1c = RD32(buf + o1c);
    for (int k = 0; k < 19; k++) snap[k] = RD32(th + 4 * k);
    int before = res_not_ready;
    rt_wrap_orig("N_prim_add", NULL)();
    if (res_not_ready != before && (RD32(p + 0x14) & 8) && RD32(th + 0x48) == buf && RD32(th + 0x10) == o10 + RD32(p + 8)) {   /* no flush in between */
        for (int k = 0; k < 19; k++) WR32(th + 4 * k, snap[k]);
        if (o18 >= 4) WR32(buf + o18 - 4, w18);
        WR32(buf + o1c, w1c);
        static int said;
        if (said++ < 20) rec_gfx("GAME sprite with its picture still loading not drawn (was a white square), class %08x", RD32(p));
    }
}

/* 4a1170: is a resource in memory? (0 = no: its load is queued) - see N_prim_add */
void N_res_ready(void)
{
    rt_wrap_orig("N_res_ready", NULL)();
    if (!cpu.r[R_EAX]) res_not_ready++;
}

/* 4b8c40 (fastcall, ECX = the primitive): the game's 2D clipper for a 3D
   polygon that pokes out of the view (called from 4b85fb).  It cuts the
   whole polygon (a 4-corner one as one shape) at the view's edges and draws
   the piece as a fan of triangles - but the polygon's texture is mapped per
   triangle (0 1 2) (0 2 3), as on the PlayStation, so a cut 4-corner floor
   tile mixed the two halves' mappings and its texture bent near the screen
   corners (the user's "stretching" at the bottom corners).  While it runs,
   its rectangle (a copy of the view's, refreshed for every polygon) is two
   view sizes larger on every side: polygons near the screen are no longer
   cut, keep their own triangles, and the GPU trims them at the picture's
   edge; only huge ones are still cut, far outside the picture. */
static int in_clip_poly;   /* N_scene_tlv's view recorder: our larger rectangle is not a change */
void N_clip_poly(void)
{
    u32 th = cpu.r[R_ECX];
    u32 R = RD32(RD32(th - 0x70) + 0x18) + th;
    s16 w = (s16)RD16(R - 0x54), h = (s16)RD16(R - 0x52), x = (s16)RD16(R - 0x50), y = (s16)RD16(R - 0x4e);
    static int off = -1;
    if (off < 0) off = getenv("SENT_GAMECLIP") != NULL;   /* test switch: the game's own cut */
    /* only when every corner is inside the larger rectangle: a polygon that
       reaches past it (a corner close to or behind the eye, projected far
       away) would be cut out there and came out as big flat shapes - those
       keep the game's own cut at the view's edges */
    int all_in = 0;
    u32 P = RD32(RD32(RD32(th - 0x70) + 8) - 0x24 + th);
    if (!off && P && w > 0 && h > 0 && w <= 2000 && h <= 2000) {
        u32 cb = RD32(0x52cad8), co = cb ? RD32(RD32(cb + 100) + 4) : 0;
        int ox = cb ? (s16)RD16(co + 0x98 + cb) : 0, oy = cb ? (s16)RD16(co + 0x9a + cb) : 0;
        int n0 = (s16)RD16(P + 0x40);
        all_in = n0 >= 3 && n0 <= 4;
        int px[4], py[4];
        for (int i = 0; i < n0 && all_in; i++) {
            px[i] = (s16)RD16(P + i * 12) + ox; py[i] = (s16)RD16(P + i * 12 + 2) + oy;
            all_in = px[i] >= x - 2 * w && px[i] < x + 3 * w && py[i] >= y - 2 * h && py[i] < y + 3 * h;
        }
        /* a 4-corner polygon must be a clean (convex) shape: one with a corner
           near or behind the eye is twisted (a bow tie) on screen, and its two
           triangles would cover far more than the game's cut of it */
        if (all_in && n0 == 4) {
            int pos = 0, neg = 0;
            for (int i = 0; i < 4; i++) {
                int a2 = (i + 1) & 3, b2 = (i + 2) & 3;
                long long cr = (long long)(px[a2] - px[i]) * (py[b2] - py[a2]) - (long long)(py[a2] - py[i]) * (px[b2] - px[a2]);
                if (cr > 0) pos++; else if (cr < 0) neg++;
            }
            all_in = pos == 4 || neg == 4;
        }
    }
    if (all_in) {
        WR16(R - 0x54, (u16)(5 * w)); WR16(R - 0x52, (u16)(5 * h));
        WR16(R - 0x50, (u16)(x - 2 * w)); WR16(R - 0x4e, (u16)(y - 2 * h));
    }
    in_clip_poly = 1;
    rt_wrap_orig("N_clip_poly", NULL)();
    in_clip_poly = 0;
    WR16(R - 0x54, (u16)w); WR16(R - 0x52, (u16)h); WR16(R - 0x50, (u16)x); WR16(R - 0x4e, (u16)y);
}

/* 4b8290 (thiscall: dest TLVs, dest instructions, first index) writes the 3D
   scene's triangles: x, y, draw order as z, rhw 0, and the PlayStation-style
   colour bytes of the primitive as the diffuse colour - 0x80 = normal
   brightness, up to 2x (texture * colour / 128, as on the PlayStation and in
   the game's own software renderer).  Direct3D's MODULATE divides by 255:
   every lit surface came out at half brightness and the tinted lights could
   not brighten anything.  The writer leaves the specular colour 0 and the game
   never turns specular on: its vertices are marked there (1), and d3d.c draws
   marked textured triangles with MODULATE2X. */
static void persp_tlv(u32 P, int n0, u32 dest, u32 n, int ox, int oy, float tw, float thh);
void N_scene_tlv(void)
{
    u32 th = cpu.r[R_ECX], dest = RD32(cpu.r[R_ESP] + 4);
    rt_wrap_orig("N_scene_tlv", NULL)();
    u32 n = RD32(RD32(RD32(th - 0x70) + 0x18) - 0x68 + th);
    if (n > 8) n = 8;
    for (u32 k = 0; k < n; k++) WR32(dest + k * 32 + 20, 1);

    /* Game bug: the screen-edge clipper 4b8c40 (a polygon that pokes out of
       the view) adds the view's corner as a new vertex when a polygon leaves
       through two edges, but gives it the texture position of its neighbour on
       the edge - the floor under the crate at the start folded and streaked in
       the bottom-right corner.  Vertices on the edges themselves are right.  A
       vertex exactly on a corner of the clip rectangle gets its texture
       position again from the game's own unclipped polygon (the same
       triangles (0 1 2) (0 2 3), the same affine mapping). */
    {
        u32 R = RD32(RD32(th - 0x70) + 0x18) + th;
        int x0 = (s16)RD16(R - 0x50), y0 = (s16)RD16(R - 0x4e);
        int x1 = x0 + (s16)RD16(R - 0x54) - 1, y1 = y0 + (s16)RD16(R - 0x52) - 1;
        u32 P = RD32(RD32(RD32(th - 0x70) + 8) - 0x24 + th);
        int n0 = P ? (s16)RD16(P + 0x40) : 0;
        u32 cb = RD32(0x52cad8), co = cb ? RD32(RD32(cb + 100) + 4) : 0;
        {   /* recorder: the view's globals (0x52cad8 + 0x90.. and the clip rectangle), when they change */
            static u32 last[4];
            u32 cur[4] = { cb ? RD32(co + 0x90 + cb) : 0, cb ? RD32(co + 0x94 + cb) : 0, cb ? RD32(co + 0x98 + cb) : 0, RD32(R - 0x54) };
            if (!in_clip_poly && memcmp(cur, last, sizeof cur)) {
                memcpy(last, cur, sizeof cur);
                rec_gfx("GAME view: +90 %d,%d +94 %d,%d +98 %d,%d | clip w,h %d,%d x,y %d,%d | object %08x+%x",
                        (s16)cur[0], (s16)(cur[0] >> 16), (s16)cur[1], (s16)(cur[1] >> 16), (s16)cur[2], (s16)(cur[2] >> 16),
                        (s16)RD16(R - 0x54), (s16)RD16(R - 0x52), (s16)RD16(R - 0x50), (s16)RD16(R - 0x4e), cb, co);
            }
        }
        int ox = cb ? (s16)RD16(co + 0x98 + cb) : 0, oy = cb ? (s16)RD16(co + 0x9a + cb) : 0;
        {   /* test switch SENT_BIGLOG: a triangle from one corner of the view to the opposite one - its polygon */
            static int on = -1, said;
            if (on < 0) on = getenv("SENT_BIGLOG") != NULL;
            if (on && P && said < 300) {
                int c00 = 0, c11 = 0, c01 = 0, c10 = 0;
                for (u32 k = 0; k < n; k++) {
                    float *v = (float *)(MEM + dest + k * 32);
                    c00 |= v[0] == x0 && v[1] == y0; c11 |= v[0] == x1 && v[1] == y1;
                    c01 |= v[0] == x0 && v[1] == y1; c10 |= v[0] == x1 && v[1] == y0;
                }
                if ((c00 && c11) || (c01 && c10)) {
                    char b[400]; int o = 0, n0 = (s16)RD16(P + 0x40);
                    for (int i = 0; i < n0 && i < 4; i++) o += snprintf(b + o, sizeof b - o, " %d,%d", (s16)RD16(P + i * 12), (s16)RD16(P + i * 12 + 2));
                    float *v = (float *)(MEM + dest);
                    rec_gfx("BIG tri: polygon%s (n %d) colour %08x", b, n0, RD32(dest + 16));
                    (void)v; said++;
                }
            }
        }
        float tw = (float)(s16)RD16(0x57f030) - 1.f, thh = (float)(s16)RD16(0x57f032) - 1.f;
        if ((n0 == 3 || n0 == 4) && tw > 0 && thh > 0)
            for (u32 k = 0; k < n; k++) {
                float *v = (float *)(MEM + dest + k * 32);
                int x = (int)v[0], y = (int)v[1];
                if (!((x == x0 || x == x1) && (y == y0 || y == y1)) || v[0] != (float)x || v[1] != (float)y) continue;
                float px[4], py[4], pu[4], pv[4];
                for (int i = 0; i < n0; i++) {
                    px[i] = (float)((s16)RD16(P + i * 12) + ox); py[i] = (float)((s16)RD16(P + i * 12 + 2) + oy);
                    pu[i] = (float)(s16)RD16(P + i * 12 + 8); pv[i] = (float)(s16)RD16(P + i * 12 + 10);
                }
                int tri[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } }, done = 0;
                for (int t = 0; t < (n0 == 4 ? 2 : 1) && !done; t++) {
                    int a = tri[t][0], b = tri[t][1], c = tri[t][2];
                    float d = (py[b] - py[c]) * (px[a] - px[c]) + (px[c] - px[b]) * (py[a] - py[c]);
                    if (d > -1e-6f && d < 1e-6f) continue;
                    float la = ((py[b] - py[c]) * (x - px[c]) + (px[c] - px[b]) * (y - py[c])) / d;
                    float lb = ((py[c] - py[a]) * (x - px[c]) + (px[a] - px[c]) * (y - py[c])) / d;
                    float lc = 1.f - la - lb;
                    if (n0 == 4 && t == 0 && (la < -0.001f || lb < -0.001f || lc < -0.001f)) continue;   /* in the other half */
                    float u = la * pu[a] + lb * pu[b] + lc * pu[c], w = la * pv[a] + lb * pv[b] + lc * pv[c];
                    static int said;
                    if (said++ < 10)
                        rec_gfx("GAME clip corner %d,%d texture %.3f,%.3f -> %.3f,%.3f (game's clipper gave the neighbour's)", x, y, v[6], v[7], u / tw, w / thh);
                    v[6] = u / tw; v[7] = w / thh;
                    done = 1;
                }
            }
        persp_tlv(P, n0, dest, n, ox, oy, tw, thh);
    }
}

/* ---------------- Video > Perspective-correct textures ----------------
   The game maps textures without perspective (TEXTUREPERSPECTIVE off, rhw 0,
   as on the PlayStation): big floor polygons bend, and the picture changes
   when the game switches between one big polygon and 4 smaller ones by
   distance.  The polygon the triangle writer gets (P, a 0x44-byte copy) has
   lost the depth, so 462c50 (cdecl: polygon, the submit of 462d20 / 462e10)
   is wrapped: its vertices still index the transformed vertices (+0x44 ->
   0x55896c + i * 32, depth at +8), or for polygons cut at the near plane they
   are the records at 0x558b68 / 0x558a78 (28 bytes, depth +8, screen +0xc).
   The depths are kept by the polygon's screen positions and texture
   positions; N_scene_tlv gives its vertices rhw = 16 / depth. */
typedef struct { s16 k[16]; int n; u32 frame; float z[4]; } PolyZ;
static PolyZ polyz[65536];
static u32 polyz_slot(u32 P, int n, s16 *k)
{
    u32 h = 2166136261u;
    for (int i = 0; i < n; i++) {
        k[i * 4] = (s16)RD16(P + i * 12); k[i * 4 + 1] = (s16)RD16(P + i * 12 + 2);
        k[i * 4 + 2] = (s16)RD16(P + i * 12 + 8); k[i * 4 + 3] = (s16)RD16(P + i * 12 + 10);
        for (int j = 0; j < 4; j++) h = (h ^ (u16)k[i * 4 + j]) * 16777619u;
    }
    return h & 65535;
}
static u32 polyz_stored, polyz_hit, polyz_miss, polyz_calls, polyz_noxy, polyz_noz;
static void polyz_store(u32 p);
void N_poly_submit(void)
{
    /* stored before the call: the game draws (writes the triangles) inside it */
    u32 p = RD32(cpu.r[R_ESP] + 4);
    extern int opt_persp;
    if (opt_persp && p) polyz_store(p);
    rt_wrap_orig("N_poly_submit", NULL)();
}
static void polyz_store(u32 p)
{
    polyz_calls++;
    int n = (s16)RD16(p + 0x40);
    if (n < 3 || n > 4) return;
    float z[4];
    u32 vb = RD32(0x55896c);
    for (int i = 0; i < n; i++) {
        s16 x = (s16)RD16(p + i * 12), y = (s16)RD16(p + i * 12 + 2);
        s32 d = 0;
        if (p == 0x558b08) {   /* cut at the near plane: one of the records */
            for (int r = 0; r < 10 && !d; r++) {
                u32 a = (r < 5 ? 0x558b68 : 0x558a78) + (r % 5) * 28;
                if ((s16)RD16(a + 0xc) == x && (s16)RD16(a + 0xe) == y) d = (s32)RD32(a + 8);
            }
        } else if (vb) {
            u32 a = vb + (s16)RD16(p + 0x44 + 2 * i) * 32;
            if ((s16)RD16(a + 0xc) == x && (s16)RD16(a + 0xe) == y) d = (s32)RD32(a + 8);
            else { polyz_noxy++; return; }
        }
        if (d <= 0) {
            static int said;
            if (said < 12 && getenv("SENT_PZLOG") && p != 0x558b08) {
                u32 a = vb + (s16)RD16(p + 0x44 + 2 * i) * 32;
                said++;
                rec_gfx("PZ no depth: vertex %d record %08x %08x %08x %04x,%04x %08x %08x %08x %08x", (s16)RD16(p + 0x44 + 2 * i), RD32(a), RD32(a + 4), RD32(a + 8),
                        RD16(a + 0xc), RD16(a + 0xe), RD32(a + 0x10), RD32(a + 0x14), RD32(a + 0x18), RD32(a + 0x1c));
            }
            polyz_noz++; return;
        }
        z[i] = (float)d;
    }
    s16 k[16];
    u32 h = polyz_slot(p, n, k), fr = rec_frame;
    PolyZ *e = &polyz[h];
    for (int t = 0; t < 8; t++) {   /* this frame's other polygons keep their slots */
        e = &polyz[(h + t) & 65535];
        if (e->frame != fr || (e->n == n && !memcmp(e->k, k, n * 4 * sizeof(s16)))) break;
    }
    memcpy(e->k, k, sizeof k); e->n = n; e->frame = fr;
    for (int i = 0; i < n; i++) e->z[i] = z[i];
    polyz_stored++;
}

static void persp_tlv(u32 P, int n0, u32 dest, u32 n, int ox, int oy, float tw, float thh)
{
    extern int opt_persp;
    if (!opt_persp || !P || (n0 != 3 && n0 != 4)) return;
    s16 k[16];
    memset(k, 0, sizeof k);
    u32 h = polyz_slot(P, n0, k);
    PolyZ *e = &polyz[h];
    for (int t = 0; t < 8; t++) {
        e = &polyz[(h + t) & 65535];
        if (e->n == n0 && !memcmp(e->k, k, n0 * 4 * sizeof(s16))) break;
    }
    if (e->n != n0 || memcmp(e->k, k, n0 * 4 * sizeof(s16))) {
        static int on = -1, said;   /* TEST SENT_PZLOG: polygons without a depth */
        if (on < 0) on = getenv("SENT_PZLOG") != NULL;
        extern u32 t0;
        if (on && said < 200 && now_ms() - t0 > 42200) {
            said++;
            {
                char tb[300]; int o = 0;
                for (u32 q = 0; q < n && q < 6; q++) { float *v = (float *)(MEM + dest + q * 32); o += snprintf(tb + o, sizeof tb - o, " %.0f,%.0f %.1f,%.1f", v[0] - ox, v[1] - oy, v[6] * tw, v[7] * thh); }
                rec_gfx("PZ miss TLVs (minus view offset, uv x size):%s", tb);
            }
            if (said == 1) rec_gfx("PZ state-0 polygon function %08x", RD32(0x557740));
            rec_gfx("PZ miss n %d: %d,%d %d,%d | %d,%d %d,%d | %d,%d %d,%d | %d,%d %d,%d flags %02x | slot n %d %d,%d %d,%d", n0, k[0], k[1], k[2], k[3], k[4], k[5], k[6], k[7],
                    k[8], k[9], k[10], k[11], k[12], k[13], k[14], k[15], MEM[P + 0x43], e->n, e->k[0], e->k[1], e->k[2], e->k[3]);
        }
        polyz_miss++; return;
    }
    polyz_hit++;
    {   /* recorder: how many polygons got their depth (every ~4000) */
        static u32 last;
        if (polyz_hit + polyz_miss - last >= 4000) {
            last = polyz_hit + polyz_miss;
            rec_gfx("GAME perspective: polygons with depth %u, without %u (stored %u of %u, screen differs %u, no depth %u)", polyz_hit, polyz_miss, polyz_stored, polyz_calls, polyz_noxy, polyz_noz);
        }
    }
    float px[4], py[4], pu[4], pv[4];
    for (int i = 0; i < n0; i++) {
        px[i] = (float)(k[i * 4] + ox); py[i] = (float)(k[i * 4 + 1] + oy);
        pu[i] = (float)k[i * 4 + 2]; pv[i] = (float)k[i * 4 + 3];
    }
    for (u32 q = 0; q < n; q++) {
        float *v = (float *)(MEM + dest + q * 32);
        int i;
        for (i = 0; i < n0; i++) if (v[0] == px[i] && v[1] == py[i]) break;
        if (i < n0) { v[3] = 16.f / e->z[i]; continue; }
        /* a point the clipper made: 1 / depth and texture / depth are linear on screen */
        int tri[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } }, best = -1;
        float bl[3] = { 0, 0, 0 }, bmin = -1e30f;
        for (int t = 0; t < (n0 == 4 ? 2 : 1); t++) {
            int a = tri[t][0], b = tri[t][1], c = tri[t][2];
            float d = (py[b] - py[c]) * (px[a] - px[c]) + (px[c] - px[b]) * (py[a] - py[c]);
            if (d > -1e-6f && d < 1e-6f) continue;
            float la = ((py[b] - py[c]) * (v[0] - px[c]) + (px[c] - px[b]) * (v[1] - py[c])) / d;
            float lb = ((py[c] - py[a]) * (v[0] - px[c]) + (px[a] - px[c]) * (v[1] - py[c])) / d;
            float lc = 1.f - la - lb, mn = la < lb ? (la < lc ? la : lc) : (lb < lc ? lb : lc);
            if (mn > bmin) { bmin = mn; best = t; bl[0] = la; bl[1] = lb; bl[2] = lc; }
        }
        if (best < 0) { v[3] = 16.f / e->z[0]; continue; }
        float W = 0, U = 0, V = 0;
        for (int j = 0; j < 3; j++) {
            int vi = tri[best][j];
            float w = bl[j] / e->z[vi];
            W += w; U += w * pu[vi]; V += w * pv[vi];
        }
        if (!(W > 0)) { v[3] = 16.f / e->z[0]; continue; }
        v[3] = 16.f * W;
        if (tw > 0 && thh > 0) { v[6] = U / W / tw; v[7] = V / W / thh; }
    }
}

/* ---------------- widescreen (Video > Widescreen) ----------------
   Everything stays in the game's own 4:3 coordinates (320 x 240, centre 160):
   the 3D, its menus and 2D, the mouse.  The visible area is widened to
   -E .. 320 + E (E = (wide_w - 320) / 2): the clip rectangle (view + 0x90 /
   + 0x94, N_prim_add) and the engine's point visibility tests (45d600,
   45d560) take the wider range, the projection is unchanged (so the middle
   is exactly the 4:3 picture), and d3d.c draws everything E to the right in
   a wide_w wide picture; the mouse goes -2E .. 640 + 2E (window.c). */
void N_set_view(void)
{
    extern int opt_wide_on(void);
    u32 w = RD32(cpu.r[R_ESP] + 4), h = RD32(cpu.r[R_ESP] + 8);
    if (w == 320 && h == 240) {
        int nw = opt_wide_on();
        if (nw != wide_w) rec_gfx("GAME view %s (picture %d x 240)", nw ? "widescreen" : "4:3", nw ? nw : 320);
        wide_w = nw;
    }
    rt_wrap_orig("N_set_view", NULL)();
}
/* the visibility flag of a projected point (out[3]): 1 = on screen, 2 left, 3 right, 4 above, 5 below, 6 behind */
static void wide_flag(u32 out, int full)
{
    int E = (wide_w - 320) / 2;
    s16 x = (s16)RD16(out), y = (s16)RD16(out + 2);
    u16 f = RD16(out + 6);
    if (full) {
        if (f == 6 || f == 0) return;   /* behind the eye / too far out: as the game said */
        if (x >= -E && x < 320 + E && y >= 0 && y < 240) f = 1;
        else if (x >= 320 + E) f = 3;
        else if (x < -E) f = 2;
        else if (y >= 240) f = 5;
        else f = 4;
    } else {
        s16 z = (s16)RD16(out + 4);
        f = (z > 0x40 && x >= -E && x < 320 + E && y >= 0 && y < 240) ? 1 : 0;
    }
    WR16(out + 6, f);
}
void N_proj_point(void)   /* 45d600 (cdecl: obj, out, work) */
{
    u32 out = RD32(cpu.r[R_ESP] + 8);
    rt_wrap_orig("N_proj_point", NULL)();
    if (wide_w) wide_flag(out, 1);
}
void N_proj_point2(void)   /* 45d560 (cdecl: obj, out) */
{
    u32 out = RD32(cpu.r[R_ESP] + 8);
    rt_wrap_orig("N_proj_point2", NULL)();
    if (wide_w) wide_flag(out, 0);
}
/* 473470 (thiscall: the pointer, a view): is the pointer (this + 0x18) over
   the view (+0x20 size, +0x24 place)?  Widescreen: a full-screen view
   (0,0 640x480) also has the pointer over it in the wide sides, -2E .. 640 + 2E */
void N_ptr_in_view(void)
{
    u32 ptr = cpu.r[R_ECX], view = RD32(cpu.r[R_ESP] + 4);
    rt_wrap_orig("N_ptr_in_view", NULL)();
    if (cpu.r[R_EAX] || !wide_w || !view) return;
    if ((s16)RD16(view + 0x20) != 640 || (s16)RD16(view + 0x22) != 480 || RD32(view + 0x24) != 0) return;
    int E2 = wide_w - 320;   /* 2E in the game's 640-wide units */
    s16 x = (s16)RD16(ptr + 0x18), y = (s16)RD16(ptr + 0x1a);
    if (x >= -E2 && x < 640 + E2 && y >= 0 && y < 479) cpu.r[R_EAX] = 1;
}
/* present.c: Video > Widescreen changed - at once, if the game's 3D view is up */
void wide_changed(void)
{
    extern int opt_wide_on(void);
    if (RD32(0x524f44) != 320 || RD32(0x524f48) != 240) return;   /* not the 320 x 240 game view */
    wide_w = opt_wide_on();
    rec_gfx("GAME widescreen %s from the menu (picture %d x 240)", wide_w ? "on" : "off", wide_w ? wide_w : 320);
}

/* 463638 / 4636f5 (cdecl: source vertices, destination 0x5389a8, segments):
   the engine's vertex transform.  Each destination vertex (32 bytes: x y z,
   screen x at +0xc, y at +0xe, bits at +0x10) gets screen bits: 0x20 left of
   0, 0x10 right of 320, 2 / 1 beyond the guard band (256 more); a polygon
   with every vertex off one side is dropped.  Widescreen: the side bits are
   worked out again for -E .. 320 + E, so the sides get their polygons. */
/* one segment (count << 16 | first) of transformed vertices: side bits for -E .. 320 + E */
static void wide_seg_bits(u32 dst, u32 u)
{
    int E = (wide_w - 320) / 2;
    s32 W = (s32)RD32(0x524f44);   /* the view's width (320) */
    u32 start = u & 0xffff, cnt = u >> 16;
    if (!cnt || cnt > 8192 || W <= 0) return;
    for (u32 v = start; v < start + cnt; v++) {
        u32 a = dst + v * 32;
        /* the screen x as the game works it out (32-bit; the stored one is
           only 16-bit and wraps for points close to the eye) */
        s32 z = (s32)RD32(a + 8);
        long long zz = z < 1 ? (z == 0 ? -1 : z) : z;
        long long x = (long long)(s32)RD32(a) * W / (zz * 2) + (W >> 1);
        u32 f = RD32(a + 0x10) & ~0x33u;
        if (z < 1) {   /* behind the eye: the game's mirrored bits, wider */
            if (x > -E - 0x101) f |= 2;
            if (x >= -E) f |= 0x20;
            if (x <= 320 + E) f |= 0x10;
            if (x <= 320 + E + 0x100) f |= 1;
            WR32(a + 0x10, f);
            continue;
        }
        if (x < -E - 0xff) f |= 2;
        if (x < -E) f |= 0x20;
        if (x >= 320 + E) f |= 0x10;
        if (x >= 320 + E + 0x100) f |= 1;
        WR32(a + 0x10, f);
    }
}
/* the segment list: n, n segments (one per part); m, m pairs (segment, the
   two parts sharing it); a last segment (count 0 = none).  Only the segments
   the game gives the full treatment (bits written): a part in state 2
   (DAT_00523f10, low 3 bits), a shared segment with a part exactly 2, the
   last segment.  Other states write no bits or 0 - left alone. */
static void wide_xform_bits(u32 dst, u32 segs)
{
    u32 p = segs, n = RD32(p);
    if (n > 256) return;
    p += 4;
    for (u32 i = 0; i < n; i++, p += 4)
        if ((MEM[0x523f10 + i] & 7) == 2) wide_seg_bits(dst, RD32(p));
    u32 m = RD32(p);
    p += 4;
    if (m > 256) return;
    for (u32 i = 0; i < m; i++, p += 8) {
        u32 parts = RD32(p + 4);
        if (MEM[0x523f10 + (parts & 0xffff)] == 2 || MEM[0x523f10 + (parts >> 16)] == 2) wide_seg_bits(dst, RD32(p));
    }
    wide_seg_bits(dst, RD32(p));
}
/* Video > Perspective-correct textures: the transform's fast path (part
   state 0: the camera matrix at *0x558a68, 9 s16 / 4096 + translation at
   +0x14) stores only the screen position; its depth (z = row 3 . v >> 12 +
   tz, the divisor of that projection) goes to the record's +8 as the other
   paths do - nothing reads +8 of these records (their flags stay 0) */
static void persp_plain_seg(u32 src, u32 dst, u32 u, u32 m)
{
    u32 start = u & 0xffff, cnt = u >> 16;
    s32 m6 = (s16)RD16(m + 12), m7 = (s16)RD16(m + 14), m8 = (s16)RD16(m + 16), tz = (s32)RD32(m + 0x1c);
    for (u32 j = start; j < start + cnt && j < 65536; j++) {
        u32 v = src + j * 8;
        s32 z = (s32)((u32)((s16)RD16(v) * m6) + (u32)((s16)RD16(v + 2) * m7) + (u32)((s16)RD16(v + 4) * m8)) >> 12;
        WR32(dst + j * 32 + 8, (u32)(z + tz));
    }
}
static void persp_xform_depth(u32 src, u32 dst, u32 segs, u32 m)
{
    u32 p = segs, n = RD32(p);
    if (n > 256 || !m) return;
    {   /* TEST SENT_ZUNITS: full-path depth (+8) vs the fast path's formula, same vertex */
        static int on = -1, said;
        if (on < 0) on = getenv("SENT_ZUNITS") != NULL;
        if (on && said < 40) {
            u32 q = segs + 4;
            for (u32 i = 0; i < n && said < 40; i++, q += 4) {
                if ((MEM[0x523f10 + i] & 7) != 2 || !RD32(q)) continue;
                u32 u = RD32(q), j = u & 0xffff, v = src + j * 8, r = dst + j * 32;
                s32 m6 = (s16)RD16(m + 12), m7 = (s16)RD16(m + 14), m8 = (s16)RD16(m + 16), tz = (s32)RD32(m + 0x1c);
                s32 z = ((s32)((u32)((s16)RD16(v) * m6) + (u32)((s16)RD16(v + 2) * m7) + (u32)((s16)RD16(v + 4) * m8)) >> 12) + tz;
                s32 x = ((s32)((u32)((s16)RD16(v) * (s16)RD16(m))) + (s32)((s16)RD16(v + 2) * (s16)RD16(m + 2)) + (s32)((s16)RD16(v + 4) * (s16)RD16(m + 4))) >> 12;
                x += (s32)RD32(m + 0x14);
                rec_gfx("ZUNITS full z %d x %d sx %d | fast z %d x %d sx %d (h %d c %d) | global m %d %d %d", (s32)RD32(r + 8), (s32)RD32(r), (s16)RD16(r + 0xc),
                        z, x, z ? (int)((long long)x * (s32)RD32(0x55898c) / z) + (s16)RD16(0x558980) : 0, (s32)RD32(0x55898c), (s16)RD16(0x558980),
                        (s16)RD16(0x558a54), (s16)RD16(0x558a56), (s16)RD16(0x558a58));
                said++;
            }
        }
    }
    p += 4;
    for (u32 i = 0; i < n; i++, p += 4)
        if ((MEM[0x523f10 + i] & 7) == 0 && RD32(p)) persp_plain_seg(src, dst, RD32(p), m);
    u32 k = RD32(p);
    p += 4;
    if (k > 256) return;
    for (u32 i = 0; i < k; i++, p += 8) {
        u32 parts = RD32(p + 4);
        u8 a = MEM[0x523f10 + (parts & 0xffff)], b = MEM[0x523f10 + (parts >> 16)];
        if (a == 2 || b == 2 || a == 4 || b == 4) continue;
        if (a == 0 || b == 0) persp_plain_seg(src, dst, RD32(p), m);
    }
}
void N_xform(void)
{
    u32 src = RD32(cpu.r[R_ESP] + 4), dst = RD32(cpu.r[R_ESP] + 8), segs = RD32(cpu.r[R_ESP] + 12), m = RD32(0x558a68);
    rt_wrap_orig("N_xform", NULL)();
    if (wide_w && dst && segs) wide_xform_bits(dst, segs);
    extern int opt_persp;
    if (opt_persp && src && dst && segs) persp_xform_depth(src, dst, segs, m);
}
void N_xform2(void)
{
    u32 src = RD32(cpu.r[R_ESP] + 4), dst = RD32(cpu.r[R_ESP] + 8), segs = RD32(cpu.r[R_ESP] + 12), m = RD32(0x558a68);
    rt_wrap_orig("N_xform2", NULL)();
    if (wide_w && dst && segs) wide_xform_bits(dst, segs);
    extern int opt_persp;
    if (opt_persp && src && dst && segs) persp_xform_depth(src, dst, segs, m);
}

/* 461670 (cdecl: a view-space point x y z): its outcode.  The camera scales x
   so that the 4:3 picture's edge is |x| = z: 0x10 right of it, 0x20 left,
   1 / 2 beyond the guard band z + 512z/320; objects and polygons wholly out
   one side are skipped.  Widescreen: the edge is |x| = z * wide_w / 320 -
   the side bits are worked out again for it (points in front of the eye). */
void N_outcode(void)
{
    u32 p = RD32(cpu.r[R_ESP] + 4);
    s32 x = (s32)RD32(p), z = (s32)RD32(p + 8);
    rt_wrap_orig("N_outcode", NULL)();
    if (!wide_w) return;
    u32 f = cpu.r[R_EAX] & ~0x33u;
    if (z < 1) {   /* behind the eye: the game's own mirrored test (x >= z means right), wider */
        if (z == 0) z = -1;
        long long edge = (long long)z * wide_w / 320, guard = ((long long)z + ((long long)z << 9) / 320) * wide_w / 320;
        if (x >= edge) f |= 0x10;
        if (x >= guard) f |= 1;
        if (-(long long)x >= edge) f |= 0x20;
        if (-(long long)x >= guard) f |= 2;
        cpu.r[R_EAX] = f;
        return;
    }
    long long ax = x < 0 ? -(long long)x : x;
    long long edge = (long long)z * wide_w / 320, guard = ((long long)z + ((long long)z << 9) / 320) * wide_w / 320;
    if (x < 0) { if (ax >= edge) f |= 0x20; if (ax >= guard) f |= 2; }
    else { if (ax >= edge) f |= 0x10; if (ax >= guard) f |= 1; }
    cpu.r[R_EAX] = f;
}

/* TEST (SENT_ROOMLOG=1): 4614f0 (cdecl short room): which rooms are drawn, each frame's set when it changes */
void N_draw_room(void)
{
    static int on = -1;
    if (on < 0) on = getenv("SENT_ROOMLOG") != NULL;
    if (on) {
        static u32 frame_mark, set[8], last[8];
        u32 f = rec_frame;
        if (f != frame_mark) {
            if (memcmp(set, last, sizeof set)) {
                memcpy(last, set, sizeof set);
                char b[300]; int k = 0;
                for (int i = 0; i < 256; i++) if (set[i >> 5] >> (i & 31) & 1) k += snprintf(b + k, sizeof b - k, " %d", i);
                rec_gfx("GAME rooms drawn:%s", b);
            }
            memset(set, 0, sizeof set);
            frame_mark = f;
        }
        int r = (s16)RD32(cpu.r[R_ESP] + 4);
        if (r >= 0 && r < 256) set[r >> 5] |= 1u << (r & 31);
    }
    rt_wrap_orig("N_draw_room", NULL)();
}

/* TEST (SENT_POLYLOG=1): 462e10 (cdecl: polygon): log polygons whose vertices
   all share a bit (the game drops those) - screen x, y and bits */
void N_poly_clip(void)
{
    static int on = -1;
    if (on < 0) on = getenv("SENT_POLYLOG") != NULL;
    if (on && wide_w) {
        u32 p = RD32(cpu.r[R_ESP] + 4), vb = RD32(0x55896c);
        int n = (s16)RD16(p + 0x40);
        if (n >= 3 && n <= 8 && vb) {
            u32 andf = 0xffffffffu, orf = 0;
            char b[400]; int k = 0;
            for (int i = 0; i < n; i++) {
                int vi = (s16)RD16(p + 0x44 + 2 * i);
                u32 a = vb + vi * 32, f = RD32(a + 0x10);
                andf &= f; orf |= f;
                k += snprintf(b + k, sizeof b - k, " (%d,%d z%d f%x)", (s16)RD16(a + 0xc), (s16)RD16(a + 0xe), (s32)RD32(a + 8), f);
            }
            static int cnt;
            if (andf && cnt++ < 400) rec_gfx("POLY dropped: and %x or %x:%s", andf, orf, b);
        }
    }
    rt_wrap_orig("N_poly_clip", NULL)();
}
