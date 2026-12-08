# Sentient – PC Native

A native port of *Sentient* (Psygnosis / Visual Sciences, 1997) for modern Windows.
The game's own Windows code (`SENTIENT.EXE`, MSVC 4.2) is converted from x86 machine code to C by a static
recompiler and runs on a new runtime that replaces Windows 95, DirectDraw, Direct3D 3 and DirectSound with code
written for today's PCs. It doesn't use compatibility layers, wrappers or an emulator.

**This repository contains no game files.** You need your own copy of the game (the PC CD).

![The docking bay, widescreen, 3D rendered at 4x](docs/media/docking_bay.jpg)

## Screenshots

| | |
|---|---|
| ![Main menu](docs/media/main_menu.jpg) | ![Thought bubble](docs/media/thought_bubble.jpg) |
| Main menu | Thought bubbles: the station's air is running out |
| ![Hangar window](docs/media/hangar_window.jpg) | ![The alarm](docs/media/alarm_steam.jpg) |
| The hangar window, widescreen at 4x | The radiation alarm and leaking steam |

### Internal resolution: the 3D is rendered again at up to 4x

![Original 320x240 vs 4x](docs/media/original_1x_vs_4x.jpg)

Left: the game's original 320x240 picture. Right: the same view rendered by the game's own 3D at 4x
(2560x1920). Menus, thought bubbles and other pictures stay as drawn, while all 3D geometry gets the extra
detail.

## What's new compared to the original

- **Real higher resolution for the 3D** – Video > Internal Resolution (3D): 1x–4x (4x default). The game
  always draws 320x240; its Direct3D scenes are now drawn at up to 2560x1920, not just scaled up.
- **Widescreen** – Video > Widescreen (on by default): the 3D fills the monitor's width as one picture,
  while the menus and pictures keep their 4:3 shape in the middle.
- **Perspective-correct textures** – Video menu, off by default (off = the original look, where floor and
  wall textures bend as you move, like on the PlayStation).
- **Mouse look** – hold the right mouse button to look around.
- **WASD** alongside the cursor keys.
- **Fixes for the original's own bugs** – sounds that came out far too quiet (the alarm took over an
  ended sound's distance), a white square that flashed when the pointer changed shape, and textures that
  bent at the screen corners.
- **Loading screens** stay up long enough to be seen (about 3 seconds).
- **Renderer** – Direct3D (sharp 3D at the internal resolution, default) or the game's own software
  renderer (the original 320x240 look).
- **Presentation** – upscale filters (edge-adaptive FSR-style, bicubic, nearest, bilinear, sharp bilinear,
  xBR), contrast-adaptive sharpening, any window size, Alt+Enter fullscreen.

## Installing

1. Download **`Sentient PC Setup.exe`** from [Releases](../../releases).
2. Run it and point it at your game CD: the disc, an image (`.iso`, `.bin`/`.cue`) or a folder with a copy of
   the disc. An image next to the setup and a disc in the drive are found by themselves. Choose a folder and
   press Install.
3. Start the game from the Start menu or desktop shortcut.

The setup copies the CD (about 450 MB, so the disc is never needed again) and lays out the hard-disk files
the way the game's own Windows installer did. Nothing is downloaded. An uninstaller is included
(Apps & features).

**Options** (menu bar of the game window, or `sentient.ini` next to the exe): Video – Internal Resolution
(3D), Smooth textures, Perspective-correct textures, Renderer, Widescreen, Upscale Filter, Sharpening;
View – Window Size, Fullscreen, Show FPS.

**Controls** (Help > Controls): W A S D or the cursor keys walk and turn, the right mouse button (held)
looks around, Page Up / Page Down look up and down, `,` and `.` sidestep. Left click talks to people, opens
doors and uses things; Space opens a door, C gives the hand cursor, Enter selects and talks. P pauses, then
Enter opens the game's menu (save, load, options, quit). Esc skips a movie.

## Status

Tested: intro movies, main menu, New Game, the loading screen, the docking bay (walking, looking around,
thought bubbles, the alarm), installing and uninstalling.

## Building

Windows Python 3 with capstone + Pillow, MSYS2 MINGW64 (gcc, SDL2), Ghidra only to remake the function list.

1. Make the play folders from a copy of the CD: `python tools/mkgame.py <extracted CD folder>`
   (`game/hd/` = the installed game folder, `game/cd/` = the CD, `gamedata/sentient.exe` = the game's
   Windows program).

```bash
make gen                     # recompile sentient.exe -> src/gen/ (uses re/sentient/functions.tsv)
make -j8                     # build Sentient.exe
make release                 # build/setup.exe with the game exe inside -> "Sentient PC Setup.exe"
./run_test.sh 30             # hidden, muted test run
```

Test switches: `SENT_SHOT=ms;ms`, `SENT_HISHOT=1`, `SENT_SHOTOUT=1`, `SENT_KEYS=ms:vk[:hold];…`,
`SENT_CLICK=x,y,ms;…`, `SENT_DRAG=ms,dx,dy,steps`, `SENT_RENDER=n`, `SENT_WIDE=n`, `SENT_PERSP=0/1`,
`SENT_WINSIZE=WxH`, `SENT_RECORD=file.mp4` (+ `_FROM`, `_MS`), `SENT_D3D320=1` (the original 320x240 picture).

## Layout

| Path | What |
|---|---|
| `src/rt/` | the runtime: Win32 (kernel/user/GDI), guest threads as fibers, virtual memory |
| `src/rt/ddraw.c`, `dsound.c`, `dinput.c` | DirectDraw (16-bit), DirectSound (SDL), DirectInput |
| `src/rt/d3d.c` | the game's Direct3D 3 (execute buffers) on Direct3D 9, 3D at N x |
| `src/rt/sentient_game.c` | game hooks: widescreen, perspective-correct textures, the original's bug fixes |
| `src/rt/present.c` | Direct3D 9 presenter, filters, Video menu, settings |
| `src/rt/recorder.c` | flight recorder (`sentient_rec_gfx.txt`, `sentient_rec_sound.txt`) |
| `tools/recomp.py`, `tools/x86an.py`, `tools/pe.py` | x86 -> C recompiler, code analysis, PE loader |
| `tools/native_sentient.txt` | game functions wrapped by native C |
| `re/sentient/functions.tsv` | Ghidra's function list of `sentient.exe` |
| `installer/` | the setup: the CD, the original Windows install's files, uninstaller |

Fan preservation project, not affiliated with Psygnosis, Visual Sciences, Sony or the game's other
publishers. All trademarks belong to their owners.
