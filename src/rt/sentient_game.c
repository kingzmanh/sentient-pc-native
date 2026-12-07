/* Sentient-specific hooks and tweaks (natives listed in tools/native_sentient.txt). */
#include <stdlib.h>
#include "rt.h"

static int voicedebug(void) { static int v = -1; if (v < 0) v = getenv(ENV("VOICEDEBUG")) != NULL; return v; }

/* window.c: WASD -> arrow keys while this says so (none yet) */
int game_wasd_active(void) { return 0; }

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
    if (voicedebug()) {
        u32 req = RD32(cpu.r[R_ESP] + 4);
        static int n;
        if (n++ < 200) rt_log("sndplay: this %08x req %08x id %08x [0] %08x [4] %08x ra %08x\n", cpu.r[R_ECX], req, RD32(req + 0x1c), RD32(req), RD32(req + 4), RD32(cpu.r[R_ESP]));
    }
    rt_wrap_orig("N_snd_play", NULL)();
}
