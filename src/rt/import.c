/* Your copy of the game -> the game folder.
 *
 * Sentient comes on one CD.  `Sentient.exe --import <copy>` (the installer's
 * step) and the first start without game files both build <exe>\game from it:
 *   game\cd  the whole CD (the game's D: drive; its data is read from D:\VSRS)
 *   game\hd  C:\SENTIENT as the game's own Windows "Minimum" install leaves it
 *            (FILES.SCP [WIN_MINIMUM_FILES]): WINSENT.EXE as SENTIENT.EXE,
 *            SENTMOG.VSR and the help file.
 * <copy> is an ISO / BIN+CUE image, a CD drive, a folder holding a copy of the
 * disc, or WINSENT.EXE in one of those (cdsrc.c reads them all). */
#include "rt.h"
#include "cdsrc.h"
#include "game.h"
#include <string.h>
#include <commdlg.h>

void setup_log(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    rt_log("import: %s\n", buf);
}

static const char *const disc_files[] = { "WINSENT.EXE", "VSRS\\CHARS.VSR", "VSRS\\INTRO.VSR" };

/* 1 = the game files are in place */
int import_have_game(void)
{
    char p[700];
    snprintf(p, sizeof p, "%s\\hd\\SENTIENT.EXE", rt_root);
    if (!path_exists(p)) return 0;
    snprintf(p, sizeof p, "%s\\cd\\VSRS\\CHARS.VSR", rt_root);
    return path_exists(p);
}

/* 0 = done, else a reason (logged) */
int game_import(const char *from)
{
    char src[MAX_PATH * 2];
    snprintf(src, sizeof src, "%s", from);
    size_t n = strlen(src);
    while (n > 3 && (src[n - 1] == '\\' || src[n - 1] == '/')) src[--n] = 0;
    const char *base = strrchr(src, '\\');
    base = base ? base + 1 : src;
    if (!_stricmp(base, "WINSENT.EXE") && base > src) src[base - src - 1] = 0;   /* the program on the disc: its folder */
    if (n == 2 && src[1] == ':') strcat(src, "\\");                               /* "D:" -> "D:\" */
    rt_log("import: from %s\n", src);
    CdSrc *c = cd_open(src);
    if (!c) { rt_log("import: not a readable disc, image or folder\n"); return 2; }
    for (size_t i = 0; i < sizeof disc_files / sizeof *disc_files; i++)
        if (!cd_exists(c, disc_files[i])) {
            rt_log("import: %s is missing - this is not the " GAME_TITLE " PC CD\n", disc_files[i]);
            cd_close(c);
            return 3;
        }
    char cd[700], hd[700];
    snprintf(cd, sizeof cd, "%s\\cd", rt_root);
    snprintf(hd, sizeof hd, "%s\\hd", rt_root);
    if (!make_dirs(cd) || !make_dirs(hd)) { cd_close(c); rt_log("import: cannot create %s\n", rt_root); return 4; }
    rt_log("import: copying %s (%llu MB) ...\n", cd_describe(c), (unsigned long long)(cd_total_bytes(c) >> 20));
    int ok = cd_copy_all(c, cd, NULL);
    cd_close(c);
    if (!ok) { rt_log("import: copying the CD failed\n"); return 5; }
    static const struct { const char *from, *to; int needed; } hd_files[] = {
        { "WINSENT.EXE",  "SENTIENT.EXE", 1 },
        { "SENTMOG.VSR",  "SENTMOG.VSR",  1 },
        { "SENTIENT.HLP", "SENTIENT.HLP", 0 },
        { "SENTIENT.GID", "SENTIENT.GID", 0 },
    };
    for (size_t i = 0; i < sizeof hd_files / sizeof *hd_files; i++) {
        char s[800], d[800];
        snprintf(s, sizeof s, "%s\\%s", cd, hd_files[i].from);
        snprintf(d, sizeof d, "%s\\%s", hd, hd_files[i].to);
        if (!CopyFileA(s, d, FALSE)) {
            if (!hd_files[i].needed) continue;
            rt_log("import: cannot copy %s\n", s);
            return 6;
        }
        SetFileAttributesA(d, FILE_ATTRIBUTE_NORMAL);   /* files from a CD are read-only */
    }
    rt_log("import: done\n");
    return 0;
}

/* first start without the game files: ask for the copy (0 = go on) */
int import_ask(void)
{
    for (;;) {
        if (MessageBoxA(NULL, GAME_TITLE " needs your copy of the game (the PC CD).\n\n"
                        "Pick the CD image (.iso, .cue or .bin), or WINSENT.EXE on the disc or in a copied folder.\n"
                        "The CD is copied into the game folder once, so it is never needed again.",
                        GAME_TITLE, MB_OKCANCEL | MB_ICONINFORMATION) != IDOK) return 1;
        char f[MAX_PATH * 2] = "";
        OPENFILENAMEA o = { sizeof o };
        o.lpstrFilter = "Sentient CD (*.iso, *.cue, *.bin, WINSENT.EXE)\0*.iso;*.cue;*.bin;WINSENT.EXE\0All files\0*.*\0";
        o.lpstrFile = f;
        o.nMaxFile = sizeof f;
        o.lpstrTitle = "Your " GAME_TITLE " CD";
        o.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
        if (!GetOpenFileNameA(&o)) return 1;
        HCURSOR old = SetCursor(LoadCursor(NULL, IDC_WAIT));
        int r = game_import(f);
        SetCursor(old);
        if (!r) return 0;
        MessageBoxA(NULL, r == 3 ? "That is not the " GAME_TITLE " PC CD." : "The game could not be copied from there (see sentient.log).",
                    GAME_TITLE, MB_ICONERROR);
    }
}
