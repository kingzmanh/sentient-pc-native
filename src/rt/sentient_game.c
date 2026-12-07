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
