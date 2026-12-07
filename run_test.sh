#!/bin/sh
# Hidden, muted test run: ./run_test.sh <seconds> ; extra SENT_* env vars pass through.
# The switches are exported (a mixed MSYS2 PATH lost inline assignments once,
# and the game came up visible with sound).
cd "$(dirname "$0")"
PATH=/usr/bin:/bin:$PATH
S=${1:-15}
export SENT_HIDDEN=1 SENT_MUTE=1 SENT_QUIT=$((S*1000))
export SDL_AUDIODRIVER=dummy SDL_AUDIO_DRIVER=dummy
export MSYS2_ENV_CONV_EXCL=SENT_ARGS   # "/+ddraw" must not become a path
export SENT_REGFILE=${SENT_REGFILE:-test_registry.txt}
timeout $((S+20)) ./Sentient.exe
echo "exit $?"
tail -n ${TAIL:-40} sentient.log
