/* Flight recorder: everything graphical and everything the sound does, as two
 * text logs next to the exe, for matching against a video of the game:
 *
 *   sentient_rec_gfx.txt    frames shown (path, size), Direct3D draws, clears
 *                           and shown frames, surfaces / textures, blits to the
 *                           screen, the window, and every cursor change (the
 *                           game's calls and what the window really shows)
 *   sentient_rec_sound.txt  every DirectSound call, every sound the game
 *                           plays (its id), the game's left / right levels
 *                           behind each volume, and every 100 ms the real
 *                           output loudness and the sounds playing
 *
 * Each line: milliseconds since start, local clock time (for the video),
 * frame number, event.  F11 writes a numbered MARK line into both logs.
 * On unless sentient.ini [debug] Recorder=0; SENT_REC=0 / 1 overrides.  The
 * last three runs' logs are kept as *_prev.txt, *_prev2.txt, *_prev3.txt;
 * hidden test runs write sentient_rec_test_*.txt instead. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "rt.h"

int rec_on = -1;
u32 rec_frame;                      /* frames shown so far (present.c) */
static FILE *fg, *fs;
static CRITICAL_SECTION cs;
static u32 t0, last_flush;
static long long bytes_g, bytes_s;
#define REC_MAX (400ll << 20)       /* each log stops at 400 MB (summaries go on) */

static void open_one(FILE **f, const char *name)
{
    /* hidden test runs (SENT_HIDDEN) write their own *_test_* logs, so they
       never push a played session's logs out; played sessions keep the
       last three before this one (_prev, _prev2, _prev3) */
    const char *tag = getenv(ENV("HIDDEN")) ? "test_" : "";
    char p[700], a[720], b[720];
    snprintf(p, sizeof p, "%s\\" GAME_SHORT "_rec_%s%s.txt", rt_exe_dir, tag, name);
    for (int k = 3; k >= 1; k--) {
        snprintf(a, sizeof a, "%s\\" GAME_SHORT "_rec_%s%s_prev%s.txt", rt_exe_dir, tag, name, k == 3 ? "3" : k == 2 ? "2" : "");
        if (k == 3) DeleteFileA(a);
        if (k > 1) snprintf(b, sizeof b, "%s\\" GAME_SHORT "_rec_%s%s_prev%s.txt", rt_exe_dir, tag, name, k == 3 ? "2" : "");
        else snprintf(b, sizeof b, "%s", p);
        MoveFileA(b, a);
    }
    *f = fopen(p, "wb");
    if (*f) setvbuf(*f, NULL, _IOFBF, 1 << 20);
}

void rec_init(void)
{
    if (rec_on >= 0) return;
    char ini[700];
    snprintf(ini, sizeof ini, "%s\\" GAME_SHORT ".ini", rt_exe_dir);
    rec_on = GetPrivateProfileIntA("debug", "Recorder", 1, ini) != 0;
    const char *e = getenv(ENV("REC"));
    if (e) rec_on = atoi(e) != 0;
    if (!rec_on) return;
    InitializeCriticalSection(&cs);
    atexit(rec_flush);
    t0 = now_ms();
    open_one(&fg, "gfx");
    open_one(&fs, "sound");
    SYSTEMTIME st;
    GetLocalTime(&st);
    const char *hdr = "# " GAME_TITLE " PC Native recorder - columns: ms since start, clock time, frame, event\n";
    if (fg) { fputs(hdr, fg); fprintf(fg, "# started %04d-%02d-%02d %02d:%02d:%02d\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond); }
    if (fs) { fputs(hdr, fs); fprintf(fs, "# started %04d-%02d-%02d %02d:%02d:%02d\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond); }
}

static void put(FILE *f, long long *bytes, int summary, const char *fmt, va_list ap)
{
    if (!f || (*bytes > REC_MAX && !summary)) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    EnterCriticalSection(&cs);
    int n = fprintf(f, "%8u %02d:%02d:%02d.%03d f%-6u ", now_ms() - t0, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, rec_frame);
    n += vfprintf(f, fmt, ap);
    fputc('\n', f);
    *bytes += n + 1;
    LeaveCriticalSection(&cs);
}

void rec_gfx(const char *fmt, ...)
{
    if (rec_on <= 0) return;
    va_list ap;
    va_start(ap, fmt);
    put(fg, &bytes_g, 0, fmt, ap);
    va_end(ap);
}
void rec_snd(const char *fmt, ...)
{
    if (rec_on <= 0) return;
    va_list ap;
    va_start(ap, fmt);
    put(fs, &bytes_s, 0, fmt, ap);
    va_end(ap);
}
/* once-a-second / 100 ms summaries keep going past the size limit */
void rec_snd_summary(const char *fmt, ...)
{
    if (rec_on <= 0) return;
    va_list ap;
    va_start(ap, fmt);
    put(fs, &bytes_s, 1, fmt, ap);
    va_end(ap);
}
void rec_gfx_summary(const char *fmt, ...)
{
    if (rec_on <= 0) return;
    va_list ap;
    va_start(ap, fmt);
    put(fg, &bytes_g, 1, fmt, ap);
    va_end(ap);
}

/* F11 (window.c): a mark the user puts where the problem is */
void rec_mark(void)
{
    if (rec_on <= 0) return;
    static int n;
    n++;
    rec_gfx_summary("===== MARK %d (F11) =====", n);
    rec_snd_summary("===== MARK %d (F11) =====", n);
    rec_flush();
}

void rec_flush(void)
{
    if (rec_on <= 0) return;
    EnterCriticalSection(&cs);
    if (fg) fflush(fg);
    if (fs) fflush(fs);
    LeaveCriticalSection(&cs);
    last_flush = now_ms();
}

/* called from the message pump: logs on disk at most 1 s behind (a crash loses little) */
void rec_tick(void)
{
    if (rec_on <= 0) return;
    void dsound_rec_tick(void);
    dsound_rec_tick();
    if (now_ms() - last_flush >= 1000) rec_flush();
}
