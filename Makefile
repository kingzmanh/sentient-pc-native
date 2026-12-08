# Sentient PC Native - build from MSYS2 MINGW64:  make -j8
#
# src/gen/sentient is sentient.exe recompiled to C by tools/recomp.py (make gen);
# src/rt is the PC runtime that replaces Windows 95, DirectDraw, DirectSound,
# and WinMM under it.
CC    = gcc
B     = build
PY   ?= /c/Users/Msi/AppData/Local/Programs/Python/Python310/python.exe
EXE   = Sentient.exe

$(shell mkdir -p $(B)/tmp)
export TMP  := $(shell cygpath -m "$(CURDIR)/$(B)/tmp")
export TEMP := $(TMP)

SDL_CFLAGS := $(shell sdl2-config --cflags | sed 's/-Dmain=SDL_main//')
SDL_LIBS   := $(shell sdl2-config --static-libs | sed 's/-lSDL2main//;s/-mwindows//')

CFLAGS_GEN := -std=gnu11 -O2 -g0 -fwrapv -fno-strict-aliasing -w -Isrc/rt
CFLAGS_RT  := -DSDL_MAIN_HANDLED -std=gnu11 -O2 -g -Wall -Wno-unused-function -fwrapv -fno-strict-aliasing -Isrc/rt $(SDL_CFLAGS)
LIBS       := -static $(SDL_LIBS) -ld3d9 -lwinmm -lgdi32 -lcomdlg32 -lm

$(shell $(PY) tools/gen_apitab.py >/dev/null)
GEN_SRCS := $(wildcard src/gen/*/*.c)
RT_SRCS  := $(sort $(wildcard src/rt/*.c) src/rt/apitab.c)
OBJS := $(patsubst src/%.c,$(B)/%.o,$(GEN_SRCS) $(RT_SRCS))
# the dev build gets the game's icon from the local CD copy (never stored in the repo)
ICON_SRC := build/game.ico
RES_OBJ := $(if $(wildcard gamedata/sentient.exe),$(B)/game_res.o,)

all: $(EXE)

$(EXE): $(OBJS) $(RES_OBJ)
	$(CC) -mwindows -o $@ $^ $(LIBS)

$(ICON_SRC): gamedata/sentient.exe
	$(PY) tools/exe_icon.py $< $@

$(B)/game_res.o: src/rt/game.rc $(ICON_SRC)
	windres -I $(B) $< -o $@

$(B)/gen/%.o: src/gen/%.c src/rt/cpu.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_GEN) -I$(dir $<) -c $< -o $@

$(B)/rt/%.o: src/rt/%.c src/rt/rt.h src/rt/cpu.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_RT) -c $< -o $@

gen:
	$(PY) tools/recomp.py gamedata/sentient.exe re/sentient/functions.tsv tools/native_sentient.txt src/gen/sentient sentient

clean:
	rm -rf $(B)/gen $(B)/rt $(EXE)

.PHONY: all gen clean

# ---- release: the Inno Setup installer (installer/sentient.iss) around Sentient.exe;
# it asks for the player's own CD and runs `Sentient.exe --import` (src/rt/import.c) ----
ISCC ?= /c/Users/Msi/AppData/Local/Programs/Inno Setup 6/ISCC.exe
release: $(EXE)
	"$(ISCC)" -Q installer/sentient.iss

.PHONY: release
