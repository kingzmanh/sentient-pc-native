# Sentient – PC Native

A native port of *Sentient* (Psygnosis / Visual Sciences, 1997) for modern Windows.
The game's own Windows code (`SENTIENT.EXE`, MSVC 4.2) is converted from x86 machine code to C by a static
recompiler and runs on a new runtime that replaces Windows 95, DirectDraw, Direct3D and DirectSound with code
written for today's PCs. It doesn't use compatibility layers, wrappers or an emulator.

**This repository contains no game files.** You need your own copy of the game (the PC CD).

## Building (dev)

MSYS2 MinGW64 with SDL2:

    python tools/mkgame.py <extracted CD folder>   # game/hd = C:\SENTIENT, game/cd = D:\
    python tools/ghidra.py sentient                # function list -> re/sentient/functions.tsv
    ./build.sh gen
