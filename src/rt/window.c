/* The game's window, its message queue, input and presentation.
 *
 * The game registers a window class and runs a classic PeekMessage /
 * GetMessage loop; its window procedure (guest code) gets the messages a
 * Windows 95 window would: WM_ACTIVATEAPP, keys, WM_CHAR, mouse in 640x480
 * coordinates.  The real window here is ours: resizable, the 640x480
 * picture scaled into it at 4:3.
 *
 * Test switches: NH_HIDDEN=1 (no window shown, no dialogs), NH_KEYS=
 * "ms:vk[:hold];..." (virtual-key presses), NH_CLICK="x,y,ms;..." (left
 * clicks at game coordinates), NH_SHOT="ms;ms..." (frames -> shots\),
 * NH_QUIT=ms (close after that time). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include "rt.h"

void wm_mouse(u32 msg, u32 keys, int x, int y);
void wm_key(u32 msg, u32 vk, u32 lp);
void wm_activate_app(int on);
void wm_close(void);
static HCURSOR host_cursor;
void di_mouse_move(int dx, int dy);
void di_mouse_button(int b, int down);
void di_mouse_wheel(int dz);
void di_key(int dik, int down);
u8 dik_state[256];
u32 win_input_count;   /* key presses and clicks (game_tweaks.c) */
static int last_gx = -1, last_gy = -1;
/* C (use mode): the game puts its hand at the view centre and moves it only
   on the next mouse message - tell it again where the pointer really is */
static int pointer_resend;

/* DirectInput mouse: motion in guest pixels between host mouse messages */
void di_mouse_to(int x, int y);
static void di_motion(u32 glp)
{
    int gx = (s16)(glp & 0xffff), gy = (s16)(glp >> 16);
    di_mouse_to(gx, gy);
    last_gx = gx; last_gy = gy;
}

/* away missions: W A S D move like the arrow keys (forward, turn left, back,
   turn right).  Only while the away-mission 3D runs - elsewhere letters stay
   letters (save names).  A key keeps the meaning it had when pressed. */
int game_wasd_active(void);
static u8 wasd_down[256];
static int wasd_held;
static void wasd_map(WPARAM *wp, LPARAM *lp, int down)
{
    /* WASD = the arrow keys; X = the game's own S key (Sentient: S = sad
       face in conversations, now "back") */
    static const struct { u8 vk, to, sc, ext; } m[] = { {'W', VK_UP, 0x48, 1}, {'A', VK_LEFT, 0x4b, 1}, {'S', VK_DOWN, 0x50, 1},
                                                        {'D', VK_RIGHT, 0x4d, 1}, {'X', 'S', 0x1f, 0} };
    for (int i = 0; i < 5; i++) {
        if (*wp != m[i].vk) continue;
        if (down && !wasd_down[m[i].vk] && game_wasd_active()) { wasd_down[m[i].vk] = 1; wasd_held++; }
        if (!wasd_down[m[i].vk]) return;
        if (!down) { wasd_down[m[i].vk] = 0; if (wasd_held) wasd_held--; }
        *wp = m[i].to;
        *lp = (*lp & ~(LPARAM)0x01ff0000) | ((LPARAM)m[i].sc << 16) | (m[i].ext ? (1 << 24) : 0);
        return;
    }
}

static void dik_event(LPARAM lp, int down)
{
    int sc = (lp >> 16) & 0xff;
    if (lp & (1 << 24)) sc |= 0x80;
    dik_state[sc] = down ? 0x80 : 0;
    di_key(sc, down);
}

u32 g_hwnd;
u32 g_wndproc;
int quit_requested;
static HWND hwnd;
static int hidden, cursor_hidden, game_cursor_hidden, in_menu;
static int look_on, look_gx, look_gy, look_px, look_py;   /* right-button look (see look_begin) */
static int guest_cursor_count = 0;
static u32 guest_cursor;   /* the game's cursor shape (SetCursor) */
static void host_set_cursor(HCURSOR c, const char *why);
static u8 keys[256];
u32 t0;   /* test clock start (d3d.c SENT_TRIDUMP too) */

/* ---------------- message queue ---------------- */
typedef struct { u32 hwnd, msg, wp, lp, time, x, y; } GMsg;
#define QN 512
static GMsg q[QN];
static int qh, qt;
static int quit_posted, quit_code;

void msgq_post(u32 h, u32 msg, u32 wp, u32 lp)
{
    if ((qt + 1) % QN == qh) return;
    q[qt] = (GMsg){ h, msg, wp, lp, now_ms(), 0, 0 };
    qt = (qt + 1) % QN;
}

void msgq_quit(int code) { quit_posted = 1; quit_code = code; }

/* ---------------- scripted input / screenshots (tests) ---------------- */
typedef struct { u32 at, kind, a, b, hold; int done; } Ev;
static Ev evs[256];
static int nev;
static u32 shots[64];
static int nshots, shot_next;
static u32 quit_at;

static void script_init(void)
{
    const char *k = getenv(ENV("KEYS"));
    while (k && *k && nev < 256) {
        unsigned ms, vk, hold = 100;
        int used = 0;
        if (sscanf(k, "%u:%x%n", &ms, &vk, &used) < 2) break;
        k += used;
        if (*k == ':') { sscanf(k + 1, "%u%n", &hold, &used); k += 1 + used; }
        evs[nev++] = (Ev){ ms, 0, vk, 0, hold, 0 };
        if (*k == ';') k++;
    }
    const char *c = getenv(ENV("CLICK"));
    while (c && *c && nev < 256) {
        unsigned x, y, ms;
        int used = 0;
        if (sscanf(c, "%u,%u,%u%n", &x, &y, &ms, &used) < 3) break;
        c += used;
        int kind = 1;
        if (c[0] == ',' && c[1] == 'r') { kind = 2; c += 2; }   /* "x,y,ms,r": right button */
        else if (c[0] == ',' && c[1] == 'h') { kind = 3; c += 2; }   /* "x,y,ms,h": left button through the host window (map_mouse) */
        else if (c[0] == ',' && c[1] == 'm') { kind = 4; c += 2; }   /* "x,y,ms,m": only move the pointer there (host window) */
        evs[nev++] = (Ev){ ms, kind, x, y, 150, 0 };
        if (*c == ';') c++;
    }
    const char *s = getenv(ENV("SHOT"));
    while (s && *s && nshots < 64) {
        shots[nshots++] = (u32)strtoul(s, (char **)&s, 10);
        if (*s == ';' || *s == ',') s++; else break;
    }
    if (getenv(ENV("QUIT"))) quit_at = (u32)atoi(getenv(ENV("QUIT")));
}

static void key_event(u32 vk, int down)
{
    if (vk == VK_F11) { if (down) rec_mark(); return; }   /* recorder mark (test keys too) */
    if (vk == 'C' && down) pointer_resend = 6;
    WPARAM w = vk;
    LPARAM l = down ? 1 : (LPARAM)0xc0000001u;
    wasd_map(&w, &l, down);
    int mapped = w != vk;
    vk = (u32)w;
    keys[vk & 0xff] = down ? 0x80 : 0;
    wm_key(down ? WM_KEYDOWN : WM_KEYUP, vk, (u32)l);
    if (down && !mapped) {
        u32 ch = 0;
        if (vk >= 'A' && vk <= 'Z') ch = vk + 32;
        else if ((vk >= '0' && vk <= '9') || vk == ' ' || vk == 13 || vk == 8 || vk == 27) ch = vk;
        if (ch) wm_key(WM_CHAR, ch, 1);
    }
}

static void save_shot(u32 t);
static int have_frame;
/* test clicks ",h": a game 640x480 position as a host client position, sent
   to the host window like a real mouse (through map_mouse) */
static LRESULT CALLBACK host_proc(HWND h, UINT m, WPARAM wp, LPARAM lp);
static void dest_rect(int cw, int ch, int *x, int *y, int *w, int *h);
int present_game_w(void);   /* the game's mouse width: 640, wider in widescreen (present.c) */
/* widescreen: the game's mouse x runs -off .. 640 + off (its 4:3 screen is the middle) */
static int game_off(void) { return (present_game_w() - 640) / 2; }
static void host_mouse(UINT m, WPARAM wp, int gx, int gy)
{
    RECT r;
    GetClientRect(hwnd, &r);
    int x, y, w, h;
    dest_rect(r.right, r.bottom, &x, &y, &w, &h);
    int cx = x + (gx + game_off()) * w / present_game_w(), cy = y + gy * h / 480;
    host_proc(hwnd, m, wp, MAKELPARAM(cx, cy));
}
/* test switch SENT_DRAG=ms,dx,dy,steps: hold the right button at the middle
   of the picture and move the pointer dx,dy host pixels in steps (one per
   frame), through the host window like a real mouse */
static void drag_poll(u32 t)
{
    static int st = -1, at, dx, dy, steps, k, cx, cy;
    if (st < 0) {
        st = 0;
        const char *e = getenv(ENV("DRAG"));
        if (!e || sscanf(e, "%d,%d,%d,%d", &at, &dx, &dy, &steps) != 4) st = 3;
    }
    if (st == 3 || (int)t < at) return;
    RECT r;
    GetClientRect(hwnd, &r);
    if (st == 0) {
        cx = r.right / 2; cy = r.bottom / 2;
        host_proc(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(cx, cy));
        host_proc(hwnd, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(cx, cy));
        st = 1; k = 0;
        rt_log("drag: right button down at %d,%d\n", cx, cy);
    } else if (st == 1) {
        if ((int)t < at + (k + 1) * 33) return;   /* one step per frame */
        k++;
        host_proc(hwnd, WM_MOUSEMOVE, MK_RBUTTON, MAKELPARAM(cx + dx * k / steps, cy + dy * k / steps));
        rt_log("drag %d: look %d delta %d,%d yaw %d pitch %d lock %d look_g %d,%d\n", k, (int)RD32(0x501288u), (s16)RD16(0x501290u), (s16)RD16(0x501292u),
               (int)RD32(0x501294u), (int)RD32(0x501298u), (int)RD32(0x5012f8u), look_gx, look_gy);
        if (k >= steps) {
            host_proc(hwnd, WM_RBUTTONUP, 0, MAKELPARAM(cx + dx, cy + dy));
            st = 3;
            rt_log("drag: released after %d steps\n", steps);
        }
    }
}

/* test switch SENT_REPLAY=<recorder gfx log>: the keys, pointer moves and
   buttons of a played session, sent to the host window at the same times
   (window positions scaled from that session's window to this one) */
typedef struct { u32 at; u16 m; u16 vk; int x, y, gx, gy, look; } RpEv;
static RpEv *rp;
static int nrp, rp_next, rp_w = 2560, rp_h = 1440;
static void replay_init(void)
{
    const char *fn = getenv(ENV("REPLAY"));
    FILE *f = fn ? fopen(fn, "rb") : NULL;
    if (!f) return;
    char ln[600];
    int cap = 0;
    while (fgets(ln, sizeof ln, f)) {
        u32 ms; int x, y, w, h; unsigned vk;
        char *p;
        if (sscanf(ln, "%u", &ms) != 1) continue;
        RpEv e = { ms, 0, 0, 0, 0, -1, -1, 0 };
        if ((p = strstr(ln, " in window ")) && sscanf(p, " in window %dx%d", &w, &h) == 2 && strstr(ln, "frame shown")) { rp_w = w; rp_h = h; continue; }
        if ((p = strstr(ln, "key down ")) && sscanf(p, "key down %x", &vk) == 1) { e.m = WM_KEYDOWN; e.vk = (u16)vk; }
        else if ((p = strstr(ln, "key up ")) && sscanf(p, "key up %x", &vk) == 1) { e.m = WM_KEYUP; e.vk = (u16)vk; }
        else if ((p = strstr(ln, "mouse at window ")) && sscanf(p, "mouse at window %d,%d", &x, &y) == 2) { e.m = WM_MOUSEMOVE; e.x = x; e.y = y; }
        else if ((p = strstr(ln, "mouse left down at window ")) && sscanf(p, "mouse left down at window %d,%d", &x, &y) == 2) { e.m = WM_LBUTTONDOWN; e.x = x; e.y = y; }
        else if ((p = strstr(ln, "mouse left up at window ")) && sscanf(p, "mouse left up at window %d,%d", &x, &y) == 2) { e.m = WM_LBUTTONUP; e.x = x; e.y = y; }
        else if ((p = strstr(ln, "mouse right down at window ")) && sscanf(p, "mouse right down at window %d,%d", &x, &y) == 2) { e.m = WM_RBUTTONDOWN; e.x = x; e.y = y; }
        else if ((p = strstr(ln, "mouse right up at window ")) && sscanf(p, "mouse right up at window %d,%d", &x, &y) == 2) { e.m = WM_RBUTTONUP; e.x = x; e.y = y; }
        else continue;
        if ((p = strstr(ln, "-> game "))) sscanf(p, "-> game %d,%d", &e.gx, &e.gy);
        e.look = strstr(ln, "[look]") != NULL;
        if (nrp == cap) { cap = cap ? cap * 2 : 4096; rp = realloc(rp, cap * sizeof *rp); }
        rp[nrp++] = e;
    }
    fclose(f);
    rt_log("replay: %d events from %s (window %dx%d)\n", nrp, fn, rp_w, rp_h);
}
static void replay_poll(u32 t)
{
    while (rp_next < nrp && t >= rp[rp_next].at) {
        RpEv *e = &rp[rp_next++];
        if (e->m == WM_KEYDOWN || e->m == WM_KEYUP) {
            LPARAM lp = (LPARAM)(MapVirtualKeyA(e->vk, 0) << 16 | 1);
            if (e->m == WM_KEYUP) lp |= (LPARAM)0xc0000000u;
            host_proc(hwnd, e->m, e->vk, lp);
            continue;
        }
        WPARAM wp = e->m == WM_LBUTTONDOWN ? MK_LBUTTON : e->m == WM_RBUTTONDOWN ? MK_RBUTTON : 0;
        if (!e->look && e->gx >= 0) { host_mouse(e->m, wp, e->gx, e->gy); continue; }   /* at the same game spot */
        if (e->look && look_on && e->gx >= 0) {   /* mouse look: the same game pointer as in that session */
            host_proc(hwnd, e->m, wp, MAKELPARAM(look_px + e->gx - look_gx, look_py + e->gy - look_gy));
            continue;
        }
        RECT r;
        GetClientRect(hwnd, &r);
        int x = e->x * r.right / rp_w, y = e->y * r.bottom / rp_h;
        host_proc(hwnd, e->m, wp, MAKELPARAM(x, y));
    }
}

static void script_poll(void)
{
    u32 t = now_ms() - t0;
    drag_poll(t);
    replay_poll(t);
    while (have_frame && shot_next < nshots && t >= shots[shot_next]) { save_shot(shots[shot_next]); shot_next++; }
    for (int i = 0; i < nev; i++) {
        Ev *e = &evs[i];
        if (e->done == 2) continue;
        if (!e->done && t >= e->at) {
            e->done = 1;
            if (e->kind == 0) key_event(e->a, 1);
            else if (e->kind == 3) host_mouse(WM_MOUSEMOVE, 0, e->a, e->b);
            else if (e->kind == 4) { host_mouse(WM_MOUSEMOVE, 0, e->a, e->b); e->done = 2; }
            else {   /* a click: move there, press 300 ms later, release after the hold */
                di_motion(e->a | (e->b << 16));
                wm_mouse(WM_MOUSEMOVE, 0, e->a, e->b);
            }
        } else if (e->done == 1 && e->kind != 0 && t >= e->at + 300) {
            int r = e->kind == 2;
            e->done = 3;
            if (e->kind == 3) { host_mouse(WM_LBUTTONDOWN, MK_LBUTTON, e->a, e->b); continue; }
            keys[r ? VK_RBUTTON : VK_LBUTTON] = 0x80;
            win_input_count++;
            di_mouse_button(r, 1);
            wm_mouse(r ? WM_RBUTTONDOWN : WM_LBUTTONDOWN, r ? 2 : 1, e->a, e->b);
        } else if ((e->done == 1 && e->kind == 0 && t >= e->at + e->hold) || (e->done == 3 && t >= e->at + 300 + e->hold)) {
            e->done = 2;
            if (e->kind == 0) key_event(e->a, 0);
            else if (e->kind == 3) host_mouse(WM_LBUTTONUP, 0, e->a, e->b);
            else {
                int r = e->kind == 2;
                keys[r ? VK_RBUTTON : VK_LBUTTON] = 0; di_mouse_button(r, 0); wm_mouse(r ? WM_RBUTTONUP : WM_LBUTTONUP, 0, e->a, e->b);
            }
        }
    }
    if (quit_at && t >= quit_at) {
        void thr_dump(void);
        rt_log("test quit at %u ms\n", t);
        thr_dump();
        void api_stats_dump(void);
        api_stats_dump();
        reg_save();
        rec_flush(); if (rt_logf) fflush(rt_logf);
        TerminateProcess(GetCurrentProcess(), 0);
    }
}

/* ---------------- presentation (present.c: Direct3D 9; GDI fallback here) ---------------- */
int present_init(HWND h);
int present_rgb(const u32 *pix, int sw, int sh);
void present_dest_rect(int cw, int ch, int *dx, int *dy, int *dw, int *dh);
int present_menu_command(int id);
void present_set_fullscreen(int on);
void present_fps(double fps);
void settings_load(void);
extern int opt_fullscreen;
static int d3d_ok;
/* the last frame, 32-bit XRGB; fw x fh is 640x480 times the internal resolution */
#define FMAX (640 * 480 * 16)
static u32 *frame;
static int fw = 640, fh = 480;
static BITMAPINFOHEADER bmi;

static void dest_rect(int cw, int ch, int *x, int *y, int *w, int *h) { present_dest_rect(cw, ch, x, y, w, h); }

static void paint(HDC dc)
{
    if (!have_frame) return;
    if (d3d_ok && present_rgb(frame, fw, fh)) return;
    RECT r;
    GetClientRect(hwnd, &r);
    int x, y, w, h;
    dest_rect(r.right, r.bottom, &x, &y, &w, &h);
    bmi.biSize = sizeof bmi;
    bmi.biWidth = fw;
    bmi.biHeight = -fh;
    bmi.biPlanes = 1;
    bmi.biBitCount = 32;
    bmi.biCompression = BI_RGB;
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, x, y, w, h, 0, 0, fw, fh, frame, (BITMAPINFO *)&bmi, DIB_RGB_COLORS, SRCCOPY);
    HBRUSH b = GetStockObject(BLACK_BRUSH);
    RECT bars[4] = { {0, 0, x, r.bottom}, {x + w, 0, r.right, r.bottom}, {x, 0, x + w, y}, {x, y + h, x + w, r.bottom} };
    for (int i = 0; i < 4; i++) if (bars[i].right > bars[i].left && bars[i].bottom > bars[i].top) FillRect(dc, &bars[i], b);
}

void present_shot(const char *path);
static void save_shot(u32 t)
{
    char dir[700], p[760];
    snprintf(dir, sizeof dir, "%s\\shots", rt_exe_dir);
    CreateDirectoryA(dir, NULL);
    snprintf(p, sizeof p, "%s\\shot_%06u.bmp", dir, t);
    rec_gfx("SHOT %06u", t);
    if (getenv(ENV("HISHOT"))) {   /* test switch: also the Direct3D N x render target (d3d.c) */
        void d3d_shot(const char *path);
        char hp[780];
        snprintf(hp, sizeof hp, "%s\\hishot_%06u.bmp", dir, t);
        d3d_shot(hp);
    }
    if (getenv(ENV("SHOTOUT")) && d3d_ok) {
        present_rgb(frame, fw, fh);
        present_shot(p);
        rt_log("shot %s (presented)\n", p);
        return;
    }
    FILE *f = fopen(p, "wb");
    if (!f) return;
    BITMAPFILEHEADER fh2 = { 0x4d42, sizeof fh2 + 40 + fw * fh * 4, 0, 0, sizeof fh2 + 40 };
    BITMAPINFOHEADER ih = { 40, fw, -fh, 1, 32, 0, fw * fh * 4, 0, 0, 0, 0 };
    fwrite(&fh2, sizeof fh2, 1, f);
    fwrite(&ih, 40, 1, f);
    fwrite(frame, 4, (size_t)fw * fh, f);
    fclose(f);
    rt_log("shot %s\n", p);
}

static int frames;
static void frame_done(void)
{
    have_frame = 1;
    rec_frame++;
    frames++;
    if (pointer_resend > 0) {
        pointer_resend--;
        if ((pointer_resend == 4 || pointer_resend == 0) && last_gx >= 0 && !look_on) {
            /* a move to the same place is ignored: one pixel aside, then back */
            int nx = pointer_resend ? (last_gx > 0 ? last_gx - 1 : last_gx + 1) : last_gx;
            rec_gfx("pointer told again: game %d,%d (after C)", nx, last_gy);
            wm_mouse(WM_MOUSEMOVE, 0, nx, last_gy);
        }
    }
    u32 t = now_ms() - t0;
    {   /* test switch SENT_WIDE_AT=ms,value: Widescreen set to value then (the same view in both shapes) */
        static int st = -1, at, val;
        if (st < 0) st = getenv(ENV("WIDE_AT")) && sscanf(getenv(ENV("WIDE_AT")), "%d,%d", &at, &val) == 2 ? 1 : 0;
        if (st == 1 && (int)t >= at) { extern int opt_wide; void wide_changed(void); opt_wide = val; wide_changed(); st = 0; rec_gfx("TEST widescreen set to %d", val); }
    }
    {   /* test switch SENT_PERSP_AT=ms,value: Perspective-correct textures set then */
        static int st = -1, at, val;
        if (st < 0) st = getenv(ENV("PERSP_AT")) && sscanf(getenv(ENV("PERSP_AT")), "%d,%d", &at, &val) == 2 ? 1 : 0;
        if (st == 1 && (int)t >= at) { extern int opt_persp; opt_persp = val; st = 0; rec_gfx("TEST perspective textures set to %d", val); }
    }
    while (shot_next < nshots && t >= shots[shot_next]) { save_shot(shots[shot_next]); shot_next++; }
    static int recording = -1;   /* RECORD test runs present while hidden (present.c records the picture) */
    if (recording < 0) recording = getenv(ENV("RECORD")) != NULL;
    if (hwnd && (!hidden || recording) && !IsIconic(hwnd)) {
        if (!(d3d_ok && present_rgb(frame, fw, fh))) {
            HDC dc = GetDC(hwnd);
            paint(dc);
            ReleaseDC(hwnd, dc);
        }
    }
    static u32 last_fps;
    static int last_frames;
    if (t - last_fps >= 5000) {
        rt_log("fps %.1f\n", (frames - last_frames) * 1000.0 / (t - last_fps));
        present_fps((frames - last_frames) * 1000.0 / (t - last_fps));
        last_fps = t;
        last_frames = frames;
    }
    script_poll();
}

static void frame_alloc(void) { if (!frame) frame = calloc(FMAX, 4); }

/* 640x480 8-bit with a palette (0x00BBGGRR entries) */
void present_frame(const u8 *pix, int pitch, const u32 *pal)
{
    frame_alloc();
    fw = 640; fh = 480;
    for (int y = 0; y < 480; y++)
        for (int x = 0; x < 640; x++) {
            u32 c = pal[pix[y * pitch + x]];
            frame[y * 640 + x] = ((c & 0xff) << 16) | (c & 0xff00) | ((c >> 16) & 0xff);
        }
    frame_done();
}

/* RGB565, w x h (640x480 times the internal resolution) */
static int frame_ext;
void present_frame16(const u8 *pix, int pitch, int w, int h)
{
    frame_alloc();
    if (w * h > FMAX) return;
    fw = w; fh = h;
    frame_ext = 0;
    for (int y = 0; y < h; y++) {
        const u16 *s = (const u16 *)(pix + y * pitch);
        u32 *d = frame + y * w;
        for (int x = 0; x < w; x++) {
            u32 c = s[x];
            u32 r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
            d[x] = ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
        }
    }
    frame_done();
}

/* already 32-bit XRGB (movies decoded at full colour) */
  /* widescreen: columns added on each side of the game's 640 (mouse mapping) */
void present_frame32_ext(const u32 *pix, int w, int h, int ext_px)
{
    frame_alloc();
    if (w * h > FMAX) return;
    fw = w; fh = h;
    frame_ext = ext_px;
    memcpy(frame, pix, (size_t)w * h * 4);
    frame_done();
}
void present_frame32(const u32 *pix, int w, int h) { present_frame32_ext(pix, w, h, 0); }

/* ---------------- host window ---------------- */
/* Right button held = the game's mouse look: the pointer's movement goes to
   the game 1:1 (a screen pixel = one pixel of its 640x480 screen, as on the
   original's 640x480 display), not scaled down by a big window (3x slower in
   fullscreen on 1440p).  The real pointer is held where the button went down
   and put back where the game's pointer is when it is let go. */
static int look_on, look_gx, look_gy, look_px, look_py;
static POINT look_anchor;   /* client position the pointer is held at */
static int map_mouse(LPARAM lp, u32 *out);
static void look_begin(LPARAM lp, u32 glp)
{
    look_on = 1;
    look_gx = (s16)(glp & 0xffff); look_gy = (s16)(glp >> 16);
    look_px = (short)LOWORD(lp); look_py = (short)HIWORD(lp);
    look_anchor.x = look_px; look_anchor.y = look_py;
    if (!hidden && hwnd) {
        RECT r;
        GetClientRect(hwnd, &r);
        MapWindowPoints(hwnd, NULL, (POINT *)&r, 2);
        ClipCursor(&r);
    }
}
/* a pointer move while looking: 1 = handled (the game got the new position in *out) */
static int look_move(LPARAM lp, u32 *out)
{
    int cx = (short)LOWORD(lp), cy = (short)HIWORD(lp);
    int dx = cx - look_px, dy = cy - look_py;
    look_px = cx; look_py = cy;
    if (!hidden && hwnd && (cx != look_anchor.x || cy != look_anchor.y)) {
        POINT a = look_anchor;
        ClientToScreen(hwnd, &a);
        SetCursorPos(a.x, a.y);              /* its WM_MOUSEMOVE has dx = dy = 0 */
        look_px = look_anchor.x; look_py = look_anchor.y;
    }
    look_gx += dx; look_gy += dy;
    if (look_gx < -game_off()) look_gx = -game_off();
    if (look_gx > 639 + game_off()) look_gx = 639 + game_off();
    if (look_gy < 0) look_gy = 0;
    if (look_gy > 479) look_gy = 479;
    *out = (u32)look_gx | ((u32)look_gy << 16);
    return dx || dy;
}
static void look_end(void)
{
    rec_gfx("look end: game pointer %d,%d", look_gx, look_gy);
    look_on = 0;
    if (!hidden && hwnd) {
        ClipCursor(NULL);
        RECT r;
        GetClientRect(hwnd, &r);
        int x, y, w, h;
        dest_rect(r.right, r.bottom, &x, &y, &w, &h);
        POINT pt = { x + (look_gx + game_off()) * w / present_game_w(), y + look_gy * h / 480 };
        ClientToScreen(hwnd, &pt);
        SetCursorPos(pt.x, pt.y);
    }
}

static int map_mouse(LPARAM lp, u32 *out)
{
    RECT r;
    GetClientRect(hwnd, &r);
    int x, y, w, h;
    dest_rect(r.right, r.bottom, &x, &y, &w, &h);
    int mx = (short)LOWORD(lp), my = (short)HIWORD(lp);
    /* the game's mouse is always in its 640x480 screen (SetCursorPos maps
       back the same way), whatever size the shown frame has - Sentient's
       Direct3D frames are 320x240: x scaled by 320 put every SetCursorPos at
       half the x (the pointer jumped left on each click).  A widescreen frame:
       the game's 640 columns are the middle of fw */
    int gwid = present_game_w();   /* widescreen: the wide 3D picture is 2 x its view wide */
    int fwid = frame_ext && fw > 0 ? fw : gwid;
    int off = game_off();
    int gx = w ? (mx - x) * fwid / w - frame_ext - off : 0, gy = h ? (my - y) * 480 / h : 0;
    if (gx < -off) gx = -off;
    if (gx > 639 + off) gx = 639 + off;
    if (gy < 0) gy = 0;
    if (gy > 479) gy = 479;
    *out = (u32)(u16)gx | ((u32)(u16)gy << 16);   /* widescreen: x can be negative */
    return mx >= x && mx < x + w && my >= y && my < y + h;
}

static LRESULT CALLBACK host_proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    u32 glp;
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        paint(dc);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_CLOSE: wm_close(); return 0;
    case WM_ACTIVATEAPP:   /* the game pauses when it loses focus (hidden test runs: never) */
        rec_gfx("window %s", wp ? "activated" : "deactivated (another program in front)");
        if (!hidden) wm_activate_app(wp ? 1 : 0);
        return 0;
    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN) { present_set_fullscreen(!opt_fullscreen); return 0; }   /* Alt+Enter */
        break;
    case WM_SYSCHAR: if (wp == VK_RETURN) return 0; break;
    case WM_COMMAND: if (present_menu_command(LOWORD(wp))) { InvalidateRect(h, NULL, FALSE); return 0; } break;
    case WM_KEYDOWN:
        if (wp == VK_F11) { if (!(lp & 0x40000000)) rec_mark(); return 0; }   /* recorder mark */
        if (!(lp & 0x40000000)) { WPARAM w0 = wp; LPARAM l0 = lp; wasd_map(&w0, &l0, 1); rec_gfx("key down %02x%s", (u32)wp, w0 != wp ? " (as arrow)" : ""); if (w0 != wp) wasd_map(&w0, &l0, 0); }
        if (wp == 'C' && !(lp & 0x40000000)) pointer_resend = 6;
        win_input_count++; wasd_map(&wp, &lp, 1); keys[wp & 0xff] = 0x80; dik_event(lp, 1); wm_key(WM_KEYDOWN, (u32)wp, (u32)lp); return 0;
    case WM_KEYUP: if (wp == VK_F11) return 0; rec_gfx("key up %02x", (u32)wp); wasd_map(&wp, &lp, 0); keys[wp & 0xff] = 0; dik_event(lp, 0); wm_key(WM_KEYUP, (u32)wp, (u32)lp); return 0;
    case WM_MOUSEWHEEL: di_mouse_wheel((short)HIWORD(wp)); return 0;
    case WM_CHAR: if (wasd_held) return 0; wm_key(WM_CHAR, (u32)wp, (u32)lp); return 0;
    case WM_MOUSEMOVE:
        if (look_on) { if (!look_move(lp, &glp)) return 0; }
        else map_mouse(lp, &glp);
        {   /* the pointer path, at most every 50 ms */
            static u32 lt;
            if (now_ms() - lt >= 50) { lt = now_ms(); rec_gfx("mouse at window %d,%d -> game %d,%d%s", (short)LOWORD(lp), (short)HIWORD(lp), (s16)(glp & 0xffff), (s16)(glp >> 16), look_on ? " [look]" : ""); }
        }
        di_motion(glp); wm_mouse(WM_MOUSEMOVE, (u32)wp, (s16)(glp & 0xffff), (s16)(glp >> 16)); return 0;
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_MBUTTONDOWN: case WM_MBUTTONUP:
        if (look_on) glp = (u32)look_gx | ((u32)look_gy << 16);
        else map_mouse(lp, &glp);
        rec_gfx("mouse %s at window %d,%d -> game %d,%d%s", m == WM_LBUTTONDOWN ? "left down" : m == WM_LBUTTONUP ? "left up" : m == WM_RBUTTONDOWN ? "right down" :
                m == WM_RBUTTONUP ? "right up" : "middle", (short)LOWORD(lp), (short)HIWORD(lp), (s16)(glp & 0xffff), (s16)(glp >> 16), look_on ? " [look]" : "");
        if (m == WM_RBUTTONDOWN && !look_on) look_begin(lp, glp);
        if (m == WM_RBUTTONUP && look_on) look_end();
        di_motion(glp);
        di_mouse_button(m <= WM_LBUTTONUP ? 0 : m <= WM_RBUTTONUP ? 1 : 2, m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN || m == WM_MBUTTONDOWN);
        if (m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN) { win_input_count++; SetCapture(h); keys[m == WM_LBUTTONDOWN ? VK_LBUTTON : VK_RBUTTON] = 0x80; }
        if (m == WM_LBUTTONUP || m == WM_RBUTTONUP) { ReleaseCapture(); keys[m == WM_LBUTTONUP ? VK_LBUTTON : VK_RBUTTON] = 0; }
        wm_mouse(m, (u32)wp, (s16)(glp & 0xffff), (s16)(glp >> 16));
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { host_set_cursor(cursor_hidden ? NULL : host_cursor ? host_cursor : LoadCursorA(NULL, IDC_ARROW), "WM_SETCURSOR"); return TRUE; }
        break;
    case WM_SIZE: rec_gfx("window client size %dx%d", LOWORD(lp), HIWORD(lp)); InvalidateRect(h, NULL, FALSE); return 0;
    case WM_ENTERMENULOOP: in_menu = 1; win_cursor(1); break;
    case WM_EXITMENULOOP: in_menu = 0; win_cursor(!game_cursor_hidden); break;
    }
    return DefWindowProcA(h, m, wp, lp);
}

void win_create(u32 wndproc, const char *title)
{
    g_wndproc = wndproc;
    hidden = getenv(ENV("HIDDEN")) != NULL;
    t0 = now_ms();
    script_init();
    replay_init();
    settings_load();
    WNDCLASSA wc = { 0 };
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = host_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hIcon = LoadIconA(wc.hInstance, MAKEINTRESOURCEA(1));
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = "SentientPC";
    RegisterClassA(&wc);
    /* default size: the largest whole multiple of 640x480 that fits the work area */
    RECT wa;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
    int k = 1;
    while (640 * (k + 1) <= wa.right - wa.left - 40 && 480 * (k + 1) <= wa.bottom - wa.top - 80) k++;
    RECT r = { 0, 0, 640 * k, 480 * k };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, TRUE);
    hwnd = CreateWindowExA(0, "SentientPC", title, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                           r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    rt_log("window %dx%d (x%d)%s\n", 640 * k, 480 * k, k, hidden ? " hidden" : "");
    {   /* no Windows open/close zoom animation: the first picture (the loading
           screen) came up scaled and settled after ~0.3 s (user) */
        HMODULE dm = LoadLibraryA("dwmapi.dll");
        typedef HRESULT (WINAPI *dwmset_t)(HWND, DWORD, LPCVOID, DWORD);
        dwmset_t set = dm ? (dwmset_t)(void *)GetProcAddress(dm, "DwmSetWindowAttribute") : NULL;
        BOOL off = TRUE;
        HRESULT hr = set ? set(hwnd, 3 /* DWMWA_TRANSITIONS_FORCEDISABLED */, &off, sizeof off) : E_FAIL;
        rt_log("window: open/close animation off (%08lx)\n", (unsigned long)hr);
    }
    d3d_ok = present_init(hwnd);
    int ww, wh;   /* NH_WINSIZE=WxH: client size for test runs / screenshots */
    const char *ws = getenv(ENV("WINSIZE"));
    if (ws && sscanf(ws, "%dx%d", &ww, &wh) == 2) {
        RECT c = { 0, 0, ww, wh };
        AdjustWindowRect(&c, (DWORD)GetWindowLongA(hwnd, GWL_STYLE), GetMenu(hwnd) != NULL);
        SetWindowPos(hwnd, NULL, 0, 0, c.right - c.left, c.bottom - c.top, SWP_NOMOVE | SWP_NOZORDER);
    }
}

void ddraw_flush(void);
int win_pump(int wait)
{
    MSG m;
    ddraw_flush();
    rec_tick();
    if (wait && qh == qt && !quit_posted) MsgWaitForMultipleObjects(0, NULL, FALSE, 5, QS_ALLINPUT);
    while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    script_poll();
    timers_poll();
    { void win_timers_poll(void); win_timers_poll(); }
    return !quit_posted;
}

void win_cursor(int show)
{
    if (!in_menu) game_cursor_hidden = !show;
    int h = in_menu ? 0 : !show;
    if (h == cursor_hidden) return;
    rec_gfx("cursor: %s (game count %d, game shape %08x%s)", h ? "hidden" : "SHOWN", guest_cursor_count, guest_cursor, in_menu ? ", menu bar open" : "");
    cursor_hidden = h;
    /* set it straight away (never SetCursorPos to refresh it: that makes
       mouse-move messages, and games that set the cursor on every move loop) */
    if (hwnd) {
        POINT p;
        GetCursorPos(&p);
        if (WindowFromPoint(p) == hwnd) host_set_cursor(h ? NULL : host_cursor ? host_cursor : LoadCursorA(NULL, IDC_ARROW), "visibility changed");
    }
}

u32 win_key_state(int vk) { return keys[vk & 0xff]; }

/* the cursor the window really shows (the recorder logs every change) */
static void host_set_cursor(HCURSOR c, const char *why)
{
    static HCURSOR last = (HCURSOR)-1;
    static HCURSOR arrow;
    if (!arrow) arrow = LoadCursorA(NULL, IDC_ARROW);
    if (c != last) {
        rec_gfx("cursor: window shows %s (%p) - %s", !c ? "NOTHING" : c == arrow ? "Windows arrow" : "game cursor", (void *)c, why);
        last = c;
    }
    SetCursor(c);
}

/* ---------------- USER32 natives (queue, cursor, keys) ---------------- */
void wm_mouse_fetched(u32 h, u32 msg);
int wm_paint_pending(u32 msg_addr);
void wm_get_cursor(int *x, int *y);

static void write_msg(u32 a, GMsg *m)
{
    WR32(a, m->hwnd); WR32(a + 4, m->msg); WR32(a + 8, m->wp); WR32(a + 12, m->lp);
    WR32(a + 16, m->time); WR32(a + 20, m->x); WR32(a + 24, m->y);
}

int msgq_pending(void) { return qh != qt || quit_posted; }

int msgq_get(u32 msg_addr, u32 h, u32 lo, u32 hi, int remove)
{
    (void)h;
    for (int i = qh; i != qt; i = (i + 1) % QN) {
        if ((lo || hi) && (q[i].msg < lo || q[i].msg > hi)) continue;
        GMsg m = q[i];
        int mx, my;
        wm_get_cursor(&mx, &my);
        m.x = mx; m.y = my;
        write_msg(msg_addr, &m);
        if (remove) {
            for (int j = i; j != qh; ) { int p = (j - 1 + QN) % QN; q[j] = q[p]; j = p; }
            qh = (qh + 1) % QN;
            if (m.msg >= WM_MOUSEFIRST && m.msg <= WM_MOUSELAST) wm_mouse_fetched(m.hwnd, m.msg);
        }
        return 1;
    }
    if (quit_posted && (!lo || lo <= WM_QUIT) && (!hi || hi >= WM_QUIT)) {
        GMsg m = { 0, WM_QUIT, (u32)quit_code, 0, now_ms(), 0, 0 };
        write_msg(msg_addr, &m);
        return 1;
    }
    if ((!lo && !hi) || (lo <= WM_PAINT && hi >= WM_PAINT)) return wm_paint_pending(msg_addr);
    return 0;
}

/* GetMessageA(msg, hwnd, min, max) */
void api_GetMessageA(void)
{
    for (;;) {
        win_pump(0);
        if (msgq_get(ARG(0), ARG(1), ARG(2), ARG(3), 1)) RET(RD32(ARG(0) + 4) != WM_QUIT, 4);
        thr_yield();
        if (!msgq_pending()) win_pump(1);
    }
}

/* PeekMessageA(msg, hwnd, min, max, remove) */
void api_PeekMessageA(void)
{
    static u32 n;
    win_pump(0);
    if ((++n & 3) == 0) thr_yield();
    RET(msgq_get(ARG(0), ARG(1), ARG(2), ARG(3), ARG(4) & 1), 5);
}

void api_TranslateMessage(void) { RET(0, 1); }   /* WM_CHAR comes from the host window */
void api_PostQuitMessage(void) { extern int rt_closing; rt_closing = 1; rt_log("PostQuitMessage(%d)\n", ARG(0)); msgq_quit((int)ARG(0)); RET(0, 1); }
void api_GetMessageTime(void) { RET(now_ms(), 0); }
void api_GetMessagePos(void) { int x, y; wm_get_cursor(&x, &y); RET((u32)(x & 0xffff) | ((u32)y << 16), 0); }

/* show the host window when the game first shows one of its own */
void win_guest_shown(void)
{
    static int shown;
    if (shown) return;
    shown = 1;
    if (!hwnd) win_create(0, GAME_TITLE);
    if (hwnd && !hidden) { ShowWindow(hwnd, SW_SHOWNORMAL); SetForegroundWindow(hwnd); }
}

/* cursors: the game's own (resources of sentient.exe) become host cursors */
HCURSOR res_cursor(u32 id);
static u32 guest_cursor;
void win_set_guest_cursor(u32 c)
{
    if (c != guest_cursor) rec_gfx("cursor: game SetCursor %08x (was %08x)", c, guest_cursor);
    guest_cursor = c;
    host_cursor = (c >= 0x00050000u && c < 0x00060000u) ? res_cursor(c & 0xffff) : c ? LoadCursorA(NULL, IDC_ARROW) : NULL;
    win_cursor(c != 0 && guest_cursor_count >= 0);
}
void api_SetCursor(void) { u32 o = guest_cursor; win_set_guest_cursor(ARG(0)); RET(o, 1); }
/* like Windows: a shown cursor whose shape the game set to none (SetCursor
   NULL; its window class has no cursor) stays invisible - Sentient hides the
   Windows cursor and draws its own, then calls ShowCursor(TRUE) every frame */
void api_ShowCursor(void) { static int last_n = 0x7fffffff; guest_cursor_count += ARG(0) ? 1 : -1;
    if ((guest_cursor_count >= 0) != (last_n >= 0)) {
        u32 c[6] = { 0 }; int n = 0;
        for (u32 sp = cpu.r[R_ESP]; sp < cpu.r[R_ESP] + 0x100 && n < 6; sp += 4) { u32 v = RD32(sp); if (v >= 0x401000u && v < 0x4e0000u) c[n++] = v; }
        rec_gfx("cursor: game ShowCursor(%d) -> count %d (from %08x %08x %08x %08x %08x %08x)", ARG(0), guest_cursor_count, c[0], c[1], c[2], c[3], c[4], c[5]);
    }
    last_n = guest_cursor_count; win_cursor(guest_cursor_count >= 0 && guest_cursor != 0); RET(guest_cursor_count, 1); }
/* cursor handles: 0x5xxxx = resource id of sentient.exe, 0x6xxxx = system cursor */
void api_LoadCursorA(void) { u32 id = ARG(1); RET(ARG(0) ? 0x00050000u | (id & 0xffff) : 0x00060000u | (id & 0xffff), 2); }
void api_LoadIconA(void) { RET(0x00070000u | (ARG(1) & 0xffff), 2); }
void api_GetKeyState(void) { u32 s = keys[ARG(0) & 0xff]; RET(s ? 0xff80u : 0, 1); }
/* the key state is live on Windows: games poll it in tight loops ("wait until
   Esc is released") without reading messages, so the host's input is taken in here */
void api_GetAsyncKeyState(void)
{
    static u32 last;
    if (now_ms() - last >= 2) { last = now_ms(); win_pump(0); thr_yield(); }
    u32 s = keys[ARG(0) & 0xff];
    RET(s ? 0x8000u : 0, 1);
}
void api_GetKeyboardState(void) { memcpy(MEM + ARG(0), keys, 256); RET(1, 1); }
void api_GetCursorPos(void) { int x, y; wm_get_cursor(&x, &y); WR32(ARG(0), x); WR32(ARG(0) + 4, y); RET(1, 1); }
void api_SetCursorPos(void)
{
    int gx = (s32)ARG(0), gy = (s32)ARG(1);
    rec_gfx("cursor: game SetCursorPos %d,%d%s (from %08x)", gx, gy, look_on ? " [look]" : "", RD32(cpu.r[R_ESP]));
    if (look_on) {   /* the game centres its pointer for the look: that is where the 1:1 movement starts */
        look_gx = gx; look_gy = gy;
        wm_mouse(WM_MOUSEMOVE, 0, gx, gy);
        RET(1, 2);
    }
    if (hwnd && !hidden && GetForegroundWindow() == hwnd) {
        RECT r;
        GetClientRect(hwnd, &r);
        int x, y, w, h;
        dest_rect(r.right, r.bottom, &x, &y, &w, &h);
        POINT p = { x + (gx + game_off()) * w / present_game_w(), y + gy * h / 480 };
        ClientToScreen(hwnd, &p);
        SetCursorPos(p.x, p.y);
    }
    wm_mouse(WM_MOUSEMOVE, 0, gx, gy);
    RET(1, 2);
}
void api_GetWindowThreadProcessId(void) { if (ARG(1)) WR32(ARG(1), 0x40); RET(0x44, 2); }
void api_GetSystemMetrics(void)
{
    u32 i = ARG(0);
    RET(i == SM_CXSCREEN ? 640 : i == SM_CYSCREEN ? 480 : i == SM_CXCURSOR || i == SM_CYCURSOR ? 32 :
        i == SM_MOUSEPRESENT ? 1 : i == SM_CXFULLSCREEN ? 640 : i == SM_CYFULLSCREEN ? 460 : i == SM_CMOUSEBUTTONS ? 3 : 0, 1);
}

/* whole-number scale of the presented picture (cursor size) */
int win_scale(void)
{
    if (!hwnd) return 1;
    RECT r;
    GetClientRect(hwnd, &r);
    int x, y, w, h;
    dest_rect(r.right, r.bottom, &x, &y, &w, &h);
    int s = (w + 320) / 640;
    return s < 1 ? 1 : s > 4 ? 4 : s;
}

/* ms since the window was created (test timeline) */
u32 win_time(void) { return now_ms() - t0; }

/* ---------------- SetTimer / KillTimer (WM_TIMER into the queue), WaitMessage ---------------- */
typedef struct { int used; u32 hwnd, id, ms, next, proc; } WTimer;
static WTimer wtimers[16];
static void wtimers_poll(void)
{
    u32 t = now_ms();
    for (int i = 0; i < 16; i++) {
        WTimer *w = &wtimers[i];
        if (!w->used || (s32)(t - w->next) < 0) continue;
        w->next = t + w->ms;
        int dup = 0;   /* like Windows: at most one WM_TIMER per timer waiting */
        for (int k = qh; k != qt; k = (k + 1) % QN) if (q[k].msg == WM_TIMER && q[k].wp == w->id && q[k].hwnd == w->hwnd) dup = 1;
        if (!dup) msgq_post(w->hwnd, WM_TIMER, w->id, w->proc);
    }
}
/* SetTimer(hwnd, id, ms, proc) */
void api_SetTimer(void)
{
    u32 h = ARG(0), id = ARG(1), ms = ARG(2) ? ARG(2) : 1;
    int k = -1;
    for (int i = 0; i < 16; i++) if (wtimers[i].used && wtimers[i].hwnd == h && wtimers[i].id == id) k = i;
    for (int i = 0; i < 16 && k < 0; i++) if (!wtimers[i].used) k = i;
    if (k < 0) RET(0, 4);
    if (!h) id = 0x7000 + k;
    wtimers[k] = (WTimer){ 1, h, id, ms, now_ms() + ms, ARG(3) };
    RET(id, 4);
}
void api_KillTimer(void)
{
    int found = 0;
    for (int i = 0; i < 16; i++)
        if (wtimers[i].used && wtimers[i].hwnd == ARG(0) && wtimers[i].id == ARG(1)) { wtimers[i].used = 0; found = 1; }
    RET(found, 2);
}
void api_WaitMessage(void)
{
    for (;;) {
        win_pump(0);
        wtimers_poll();
        if (msgq_pending()) break;
        thr_yield();
        if (!msgq_pending()) win_pump(1);
    }
    RET(1, 0);
}
void win_timers_poll(void) { wtimers_poll(); }
