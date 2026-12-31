"""Build brief.dat (Protoss and Zerg briefing rooms) from the player's own StarCraft PC files.

The N64 version only has the Terran briefing room (a darker repaint of glue\\PalRt\\Backgnd.pcx). The port swaps in the
PC rooms glue\\PalRp (Protoss) and glue\\PalRz (Zerg) for those episodes, with the N64 room's tone curve applied
(measured against PalRt: the N64 room is about the PC luminance minus 48, hue kept).

usage: python tools/make_brief.py [out/brief.dat] [<StarCraft>]
  Without <StarCraft> the installed one is found, or asked for.
  <StarCraft> = install folder of the current StarCraft / Remastered or an older retail version, or a StarDat.mpq
  (the StarCraft beta has no briefing rooms)

brief.dat (little endian):
  'SCBR' u32 version=1, u32 count=2 (Protoss, Zerg); per room: 256 u16 palette (N64 RGBA5551, r<<11|g<<6|b<<1|1),
  640*480 u8 indices (row-major)
Nothing from the game is in the port itself; this file is made on the player's machine.
"""
import os, struct, sys
from PIL import Image

import pcdata

BLACK = 40   # N64 tone: L' = max(0, L - BLACK) (measured 48; a little lighter so the dark rooms keep their shapes)


def main():
    if sys.argv[1:2] in (['-h'], ['--help']): raise SystemExit(__doc__)
    make(sys.argv[1] if len(sys.argv) > 1 else 'brief.dat', pcdata.open_source(sys.argv[2] if len(sys.argv) > 2 else None))


def make(out, src):
    data = bytearray(b'SCBR' + struct.pack('<II', 1, 2))
    prev = Image.new('RGB', (640, 960))
    for i, room in enumerate(('palrp', 'palrz')):
        im = src.image('glue/%s/backgnd' % room)
        if im is None: raise SystemExit('missing in %s: glue/%s/backgnd' % (src.path, room))
        if im.mode != 'P':   # current version: true-colour copy of the same 256-colour picture
            im = im.convert('RGB').quantize(256, dither=Image.Dither.NONE)
        if im.mode != 'P' or im.size != (640, 480): raise SystemExit('unexpected %s: %s %s' % (room, im.mode, im.size))
        pal = im.getpalette()[:768] + [0] * max(0, 768 - len(im.getpalette()))
        newpal = []
        for k in range(256):
            r, g, b = pal[k * 3:k * 3 + 3]
            L = (r + g + b) / 3.0
            s = max(0.0, L - BLACK) / L if L > 0 else 0.0
            r, g, b = (min(255, int(c * s + 0.5)) for c in (r, g, b))
            newpal.append((r, g, b))
            data += struct.pack('<H', ((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | 1)
        data += im.tobytes()
        p = im.copy(); p.putpalette([c for rgb in newpal for c in rgb]); prev.paste(p.convert('RGB'), (0, 480 * i))
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    open(out, 'wb').write(data)
    prev.save(os.path.splitext(out)[0] + '_preview.png')
    print('wrote', out, len(data), 'bytes')


if __name__ == '__main__':
    main()
