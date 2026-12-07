"""Builds the dev game folders from the extracted CD (hardlinks, no copies):
  game/hd = C:\\SENTIENT, what the game's Windows "Minimum" install puts on the
            hard disk (FILES.SCP [WIN_MINIMUM_FILES]; WINSENT.EXE -> SENTIENT.EXE)
  game/cd = the CD (D:\\)
usage: python tools/mkgame.py <extracted CD folder>"""
import os, sys, shutil

HD_FILES = [('WINSENT.EXE', 'SENTIENT.EXE'), ('SENTMOG.VSR', 'SENTMOG.VSR'),
            ('SENTIENT.HLP', 'SENTIENT.HLP'), ('SENTIENT.GID', 'SENTIENT.GID')]


def link(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    if os.path.exists(dst):
        return
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


def main():
    disc = sys.argv[1]
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    hd = os.path.join(root, 'game', 'hd')
    cd = os.path.join(root, 'game', 'cd')
    for s, d in HD_FILES:
        link(os.path.join(disc, s), os.path.join(hd, d))
    m = 0
    for base, dirs, files in os.walk(disc):
        for f in files:
            rel = os.path.relpath(os.path.join(base, f), disc)
            link(os.path.join(base, f), os.path.join(cd, rel))
            m += 1
    os.makedirs(os.path.join(root, 'gamedata'), exist_ok=True)
    link(os.path.join(disc, 'WINSENT.EXE'), os.path.join(root, 'gamedata', 'sentient.exe'))
    print('hd: %d files, cd: %d files' % (len(HD_FILES), m))


main()
