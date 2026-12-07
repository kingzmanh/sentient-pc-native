/* Sentient-specific hooks and tweaks (natives listed in tools/native_sentient.txt). */
#include <stdlib.h>
#include "rt.h"

/* window.c: WASD -> arrow keys while this says so (none yet) */
int game_wasd_active(void) { return 0; }

/* ddraw.c: game-specific presenters (none yet) */
int movie_present(u32 mem, int pitch) { (void)mem; (void)pitch; return 0; }
int pano_present(u32 mem, int pitch) { (void)mem; (void)pitch; return 0; }
