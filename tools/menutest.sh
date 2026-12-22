#!/bin/sh
# menutest.sh DIVERT -> prints "good"/"bad" + colour counts of frames 1600..2400 (menu reached?)
cd "$(dirname "$0")/../run"
SC_DIVERT="$1" SC_LOG=mt.txt SC_INPUT=in1.txt SC_ROM=../orig/sc64.z64 SC_HEADLESS=1 SC_FRAMES=2410 SC_SHOT=1600,2000,2400 timeout 900 ../build/pc/sc64.exe
python -c "
from PIL import Image
r=[]
for f in ('f01600','f02000','f02400'):
    try:
        im=Image.open('shots/%s.bmp'%f).convert('RGB'); r.append((im.size[0], len(set(im.get_flattened_data()))))
    except Exception: r.append((0,0))
good = any(w==640 and n>200 for w,n in r)
print('$1', r, 'good' if good else 'bad')"
