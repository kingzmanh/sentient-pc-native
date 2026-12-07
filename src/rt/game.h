/* The game's names (runtime and installer) */
#pragma once
#define GAME_TITLE "Sentient"
#define GAME_TITLE_FS "Sentient"   /* for file / folder / shortcut names (no ':') */
#define GAME_SHORT "sentient"
#define GAME_ID    "Sentient"
#define GAME_ENV   "SENT_"
/* widescreen (present.c menu): off until the game's 3D gets it */
#define WIDESCREEN_ENABLED 0
/* the game's CD and files that identify it (installer) */
#define GAME_DISCS 1
#define GAME_DISC_FILES { \
    { "WINSENT.EXE", "VSRS\\CHARS.VSR", "VSRS\\INTRO.VSR", NULL } }
/* icon: from WINSENT.EXE's own resources */
#define GAME_ICON_ICO NULL
#define GAME_ICON_LBM NULL
