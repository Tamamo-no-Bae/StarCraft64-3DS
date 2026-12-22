"""Linear disassembly of a ROM range: dis.py ROMOFF VRAM SIZE OUT"""
import sys, struct
import os; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mips import decode
d = open('orig/sc64.z64', 'rb').read()
rom, vram, size = (int(x, 16) for x in sys.argv[1:4])
targets = set()
for o in range(0, size, 4):
    w = struct.unpack('>I', d[rom+o:rom+o+4])[0]
    if w >> 26 == 3: targets.add(((vram + o + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2))
with open(sys.argv[4], 'w') as f:
    for o in range(0, size, 4):
        w = struct.unpack('>I', d[rom+o:rom+o+4])[0]
        pc = vram + o
        if pc in targets: f.write('\nfunc_%08X:\n' % pc)
        f.write('%08X %08X  %s\n' % (pc, w, decode(w, pc).text()))
