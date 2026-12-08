# Sentient – PC Native

A native port of *Sentient* (Psygnosis / Visual Sciences, 1997) for modern Windows.
The game's own Windows code (`SENTIENT.EXE`, MSVC 4.2) is converted from x86 machine code to C by a static
recompiler and runs on a new runtime that replaces Windows 95, DirectDraw, Direct3D and DirectSound with code
written for today's PCs. It doesn't use compatibility layers, wrappers or an emulator.

**This repository contains no game files.** You need your own copy of the game (the PC CD).

![Main menu](docs/media/menu.jpg)
![A thought bubble in the docking bay, widescreen](docs/media/thought_bubble.jpg)
![The hangar window](docs/media/hangar_window.jpg)
![Walking through the docking bay](docs/media/walking.jpg)

## Building (dev)

MSYS2 MinGW64 with SDL2:

    python tools/mkgame.py <extracted CD folder>   # game/hd = C:\SENTIENT, game/cd = D:\
    python tools/ghidra.py sentient                # function list -> re/sentient/functions.tsv
    ./build.sh gen
