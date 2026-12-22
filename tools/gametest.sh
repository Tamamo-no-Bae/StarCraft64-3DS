#!/bin/sh
# gametest.sh DIVERT -> good if the game overlay (1) stays loaded after the briefing
cd "$(dirname "$0")/../run"
SC_DIVERT="$1" SC_LOG=gt.txt SC_INPUT=in7.txt SC_ROM=../orig/sc64.z64 SC_HEADLESS=1 SC_FRAMES=${GT_FRAMES:-4400} timeout 1500 ../build/pc/sc64.exe
python -c "
L=[l for l in open('gt.txt') if 'overlay' in l]
n1=sum('overlay 1' in l for l in L)
good = n1>0 and 'overlay 1' in L[-1]
print('$1', 'ovl1 loads', n1, 'good' if good else ('bad' if n1 else 'unknown'))"
