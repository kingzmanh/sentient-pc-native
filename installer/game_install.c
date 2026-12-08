/* What the installer does that is particular to Sentient.
 *
 * The game comes on one CD, copied whole to <install>\game\cd (the game's
 * D: drive; its data is read from D:\VSRS), so the disc is never asked for.
 * <install>\game\hd is C:\SENTIENT, what the game's own Windows "Minimum"
 * install puts on the hard disk (FILES.SCP [WIN_MINIMUM_FILES]): the Windows
 * program WINSENT.EXE as SENTIENT.EXE, SENTMOG.VSR and the help file.  The
 * port's runtime loads hd\SENTIENT.EXE and keeps the game's registry
 * settings in sentient_registry.txt next to the exe (src/rt). */
#include "setup.h"
#include <string.h>
#include "install.h"

int game_is_disc(CdSrc *c, int n)
{
    static const char *const files[GAME_DISCS][4] = GAME_DISC_FILES;
    if (!c || n < 0 || n >= GAME_DISCS) return 0;
    for (int i = 0; files[n][i]; i++)
        if (!cd_exists(c, files[n][i])) return 0;
    return 1;
}

int game_install_files(const char *cd, const char *hd)
{
    static const struct { const char *from, *to; int needed; } files[] = {
        { "WINSENT.EXE",  "SENTIENT.EXE", 1 },
        { "SENTMOG.VSR",  "SENTMOG.VSR",  1 },
        { "SENTIENT.HLP", "SENTIENT.HLP", 0 },
        { "SENTIENT.GID", "SENTIENT.GID", 0 },
    };
    int n = 0;
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) {
        char s[MAX_PATH * 2], d[MAX_PATH * 2];
        snprintf(s, sizeof s, "%s\\%s", cd, files[i].from);
        snprintf(d, sizeof d, "%s\\%s", hd, files[i].to);
        if (!CopyFileA(s, d, FALSE)) {
            if (!files[i].needed) continue;
            setup_log("ERROR: cannot copy %s", s);
            return 0;
        }
        SetFileAttributesA(d, FILE_ATTRIBUTE_NORMAL);   /* files from a CD are read-only */
        n++;
    }
    setup_log("%d game files set up", n);
    return 1;
}

/* the exe's icon: the game's own Windows program's */
const char *game_icon_exe(void) { return "SENTIENT.EXE"; }
const char *game_icon_lbm(void) { return GAME_ICON_LBM; }
const char *game_icon_ico(void) { return GAME_ICON_ICO; }
