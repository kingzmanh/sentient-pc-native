"""Ghidra headless analysis of the game binaries -> re/<tag>/ghidra (functions.tsv + decomp.c).

usage: python tools/ghidra.py [tag...]      tags: sentient
"""
import os, shutil, subprocess, sys

GHIDRA = os.environ.get('GHIDRA', r'C:\Users\Msi\Tools\ghidra_12.1.4_PUBLIC')
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BINS = {'sentient': 'sentient.exe'}


def run(tag):
    # FULL=1: also make functions at every entry of the recompiler
    # (re/<tag>/entries.txt) and export to re/<tag>/ghidra_full; the function
    # list the recompiler reads (re/<tag>/functions.tsv) is left alone
    full = os.environ.get('FULL') == '1'
    head = os.path.join(GHIDRA, 'support', 'analyzeHeadless.bat')
    d = os.path.join(ROOT, 're', tag)
    pd = os.path.join(d, 'proj_full' if full else 'proj')
    shutil.rmtree(pd, ignore_errors=True)
    os.makedirs(pd)
    od = os.path.join(d, 'ghidra_full' if full else 'ghidra')
    os.makedirs(od, exist_ok=True)
    extra = [os.path.join(d, 'entries.txt')] if full else []
    with open(os.path.join(d, 'ghidra_headless.log'), 'w') as log:
        subprocess.call([head, pd, tag, '-import', os.path.join(ROOT, 'gamedata', BINS[tag]),
                         '-scriptPath', os.path.join(ROOT, 'tools', 'ghidra'), '-max-cpu', '6',
                         '-postScript', 'ExportAll.java', od] + extra,
                        stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
    src = os.path.join(od, 'functions.tsv')
    if full:
        print('%s: %d functions (full) in %s' % (tag, sum(1 for _ in open(src)) if os.path.exists(src) else 0, od))
    elif os.path.exists(src):
        shutil.copy(src, os.path.join(d, 'functions.tsv'))
        print('%s: %d functions' % (tag, sum(1 for _ in open(src))))
    else:
        print('%s: no function list - see %s' % (tag, os.path.join(d, 'ghidra_headless.log')))


if __name__ == '__main__':
    for t in sys.argv[1:] or BINS:
        run(t)
