# Sentient — PC native

Sentient (Psygnosis / Visual Sciences, 1997, the Windows version) running as a native Windows program.
The game's own x86 code (`SENTIENT.EXE`, MSVC 4.2) is translated to C ahead of time by our recompiler (`tools/recomp.py`) and compiled into `Sentient.exe`; Windows 95, DirectDraw, Direct3D 3 and DirectSound are replaced by PC code written for today's Windows (`src/rt`).
No game data is included: you supply your own copy of the PC CD.

| | |
|---|---|
| ![Main menu](docs/menu.png) | ![A thought bubble in the docking bay](docs/thought.png) |
| ![The docking bay window](docs/window.png) | ![The docking bay](docs/docking-bay.png) |

Features: the original game; its 3D drawn again at up to 4x (2560x1920) instead of 320x240; widescreen 3D; optional perspective-correct textures; fixes for two of the original's own bugs (sounds that came out far too quiet, textures that bent at the screen corners); loading screens that stay up long enough to read; WASD; upscale filters and sharpening; fullscreen.

## Install

Run `Sentient-PC-Native-Setup.exe`. It asks for your own copy of the game:

- the **CD image** (`.iso`, `.cue` or `.bin`), or
- **WINSENT.EXE** on the disc in your drive, or in a folder with a copy of the disc.

Setup copies the CD into the game folder (about 450 MB, so the disc is never needed again) and lays out the files the game's own Windows installer put on the hard disk. Nothing else is needed.

Without the installer: start `Sentient.exe`; on first start it asks for the same files. `Sentient.exe --import FILE` does the same step from the command line.

The installer is built with Inno Setup: `ISCC installer\sentient.iss` (or `make release`).

## Play

| Key / mouse | Does |
|---|---|
| W A S D or the cursor keys | Walk and turn |
| Right mouse button (held) | Look around |
| Page Up / Page Down | Look up / down |
| `,` / `.` | Sidestep left / right |
| Left click | Talk to people, open doors, use things |
| Space | Open a door / access |
| C | Hand cursor |
| Enter | Select / talk |
| H / X | Happy / sad face |
| P, then Enter | Pause, then the game's menu (save, load, options, quit) |
| Esc | Skip a movie / cancel |
| Alt+Enter | Fullscreen |

The menu bar of the game window (in window mode) has the PC options:

| Menu | Options |
|---|---|
| Video | Internal Resolution (3D) 1x–4x (4x default), Smooth textures, Perspective-correct textures (off = the original look), Renderer (Direct3D or the game's own software renderer), Widescreen (on by default), Upscale Filter, Sharpening |
| View | Window Size, Fullscreen, Show FPS |
| Help | Controls, About |

Settings are kept in `sentient.ini`, the game's own settings in `sentient_registry.txt`, both next to the exe.
Uninstalling leaves the `game` folder (your copied CD and the game's own files), so nothing the game wrote there is lost; delete it by hand if you no longer want it.
`sentient.log` records what the runtime did; `sentient_rec_gfx.txt` and `sentient_rec_sound.txt` record the pictures shown and the sounds played (F11 puts a mark in them).

## Build

Needs an MSYS2 MINGW64 shell, Windows Python 3 with capstone and Pillow, and a copy of your CD. Ghidra is only needed to remake the function list.

```
pacman -S --needed make mingw-w64-x86_64-gcc mingw-w64-x86_64-SDL2
python tools/mkgame.py <folder with a copy of the CD>   # game/hd, game/cd and gamedata/sentient.exe
make gen       # recompiles gamedata/sentient.exe to src/gen/ (uses re/sentient/functions.tsv)
make -j8       # Sentient.exe
make release   # installer/Output/Sentient-PC-Native-Setup.exe
```

The generated C in `src/gen/` is made from the game's program, so it is not in this repository.

## How it is put together

| Part | What it is |
|---|---|
| `tools/recomp.py`, `tools/x86an.py`, `tools/pe.py` | x86 to C recompiler, code analysis, PE loader |
| `re/sentient/functions.tsv` | Ghidra's function list of `sentient.exe`, where the recompiler starts |
| `tools/native_sentient.txt` | game functions replaced or wrapped by native C |
| `src/rt/main.c`, `pe.c`, `win32.c`, `threads.c`, `vmem.c` | the runtime: loads the game's program, Windows (kernel / user / GDI), guest threads as fibers, virtual memory |
| `src/rt/d3d.c` | the game's Direct3D 3 (execute buffers) drawn on Direct3D 9 at N x |
| `src/rt/ddraw.c`, `dsound.c`, `dinput.c` | DirectDraw, DirectSound (mixed through SDL2), DirectInput |
| `src/rt/present.c` | Direct3D 9 output: upscale filters, sharpening, the menu bar, settings |
| `src/rt/sentient_game.c` | game hooks: widescreen, perspective-correct textures, the original's bug fixes, mouse look |
| `src/rt/import.c`, `cdsrc.c` | your CD (image, drive or folder) to the game folder |
| `src/rt/recorder.c` | the flight recorder logs |
| `installer/sentient.iss` | the Windows installer |

- The game always draws a 320x240 picture. Its Direct3D scenes are drawn into a render target 2N times that size (2560x1920 at 4x); 2D pictures drawn by the game are laid over it at their own size.
- Widescreen widens what the game's 3D engine keeps on screen (its clip rectangle and visibility tests) while the projection stays the same, so the middle of the picture is exactly the 4:3 one.
- Perspective-correct textures: the game maps textures without perspective, like the PlayStation version. The option keeps each polygon's depth from the game's own transform and gives Direct3D the 1/depth it needs.
- Code that modifies itself (the movie decoder and span drawers patch their own instructions) is read from the game's memory at run time.

## Testing

Everything here runs with no window on screen and no sound.

```
./run_test.sh 30                                 # hidden, muted 30 s run; sentient.log and sentient_rec_test_*.txt
SENT_KEYS="1000:1b;2000:1b" SENT_CLICK="144,64,30000" ./run_test.sh 50   # Esc past the intro, start a new game
SENT_SHOT="44000" SENT_HISHOT=1 ./run_test.sh 46   # screenshots: shots/shot_*.bmp (320x240) and hishot_*.bmp (the N x picture)
SENT_RECORD=run.mp4 SENT_RECORD_FROM=20000 SENT_RECORD_MS=20000 ./run_test.sh 45   # the presented picture as a video
Sentient.exe --import FILE                       # the installer's step: copies the CD into game\
```

Other switches: `SENT_DRAG=ms,dx,dy,steps` (right-button look), `SENT_RENDER=n`, `SENT_WIDE=n`, `SENT_PERSP=0/1`, `SENT_WINSIZE=WxH`, `SENT_SHOTOUT=1`, `SENT_D3D320=1` (the game's original 320x240 picture).

## Credits

Sentient © 1997 Psygnosis / Visual Sciences. This repository contains none of the game's code or data.
Sound output, audio mixing and timers use SDL2.
