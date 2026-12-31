"""Build portrait.dat (animated unit portraits for the upper screen) from the player's own StarCraft PC files.

usage: python tools/make_portraits.py [out/portrait.dat] [<StarCraft>]
  Without <StarCraft> the installed one is found, or asked for.
  <StarCraft> = install folder of any version, or a StarDat.mpq.  Always the original portraits, not the redrawn
  (Remastered) ones.  The beta has no Brood War units.
  Needs ffmpeg for the video clips: pip install imageio-ffmpeg   (or an ffmpeg on the PATH)

portrait.dat (little endian):
  'SCPT' u32 version=1, u16 width, u16 height, u16 nport, u16 0
  228 x u16: portrait of each unit type (0xFFFF none)            [arr/units.dat]
  nport x 8 clips (0..3 idle, 4..7 talking): u32 offset (0 = none), u16 frames, u16 ms per frame
  clip data: 256 x u16 RGBA5551 palette, frames x width*height u8
Nothing from the game is in the port itself; this file is made on the player's machine.
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

from PIL import Image

import pcdata

W, H = 40, 37          # inside the 42x39 frame of the upper screen's portrait box
MAX_FRAMES = 40


def ffmpeg():
    p = shutil.which('ffmpeg')
    if p:
        return p
    try:
        import imageio_ffmpeg
        return imageio_ffmpeg.get_ffmpeg_exe()
    except ImportError:
        raise SystemExit('ffmpeg not found: pip install imageio-ffmpeg')


def tbl(b):
    n = struct.unpack_from('<H', b)[0]
    return [b[o:b.index(b'\0', o)].decode('latin-1') for o in struct.unpack_from('<%dH' % n, b, 2)]


def unit_portraits(b):
    """the portrait column of units.dat (u16 x 228; its place depends on the version: found by its known start)"""
    for off in range(0, len(b) - 455, 2):
        v = struct.unpack_from('<228H', b, off)
        # Marine = 0, Ghost < Vulture; Goliath body = turret; the four tank parts the same; Barracks..Starport the same
        if (v[0] == 0 and 0 < v[1] < v[2] and v[3] == v[4] and v[5] == v[6] == v[30] == v[31] and v[5] != v[3] and v[32]
                and len(set(v[108:115])) == 1 and max(x for x in v if x != 0xFFFF) < 256):
            return v
    raise SystemExit('units.dat: portrait column not found')


def convert(ff, data, ext, tmp, key):
    """clip -> (ms per frame, bytes: palette + frames)"""
    fn = os.path.join(tmp, key + ext)
    with open(fn, 'wb') as f:
        f.write(data)
    vf = "scale=%d:%d:flags=area" % (W, H)
    r = subprocess.run([ff, '-hide_banner', '-threads', '1', '-i', fn, '-an', '-vf', vf, '-fps_mode', 'passthrough', '-pix_fmt', 'rgb24', '-f', 'rawvideo', '-'],
                       capture_output=True)
    os.remove(fn)
    n = min(len(r.stdout) // (W * H * 3), MAX_FRAMES)
    if not n:
        return None
    m = re.search(rb'([\d.]+) fps', r.stderr)
    ms = round(1000 / float(m.group(1))) if m and float(m.group(1)) > 0 else 100
    im = Image.frombytes('RGB', (W, H * n), r.stdout[:W * H * 3 * n])
    q = im.quantize(256, dither=Image.Dither.NONE)
    pal = (q.getpalette() + [0] * 768)[:768]
    p5 = b''.join(struct.pack('<H', (pal[i] >> 3) << 11 | (pal[i + 1] >> 3) << 6 | (pal[i + 2] >> 3) << 1 | 1) for i in range(0, 768, 3))
    return ms, n, p5 + q.tobytes(), im


def main():
    if sys.argv[1:2] in (['-h'], ['--help']):
        raise SystemExit(__doc__)
    make(sys.argv[1] if len(sys.argv) > 1 else 'portrait.dat', pcdata.open_source(sys.argv[2] if len(sys.argv) > 2 else None))


def make(out, src):
    ff = ffmpeg()
    names = tbl(src.need('arr/portdata.tbl'))
    pd = src.need('arr/portdata.dat')
    nport = len(pd) // 12               # u32 idle name, u32 talk name, 4 x u8 per portrait
    idle = struct.unpack_from('<%dI' % nport, pd)
    talk = struct.unpack_from('<%dI' % nport, pd, 4 * nport)
    units = unit_portraits(src.need('arr/units.dat'))

    jobs = []
    with tempfile.TemporaryDirectory() as tmp, ThreadPoolExecutor(max(1, min(6, (os.cpu_count() or 2) // 2))) as ex:
        for p in range(nport):
            for base, ref in ((0, idle[p]), (4, talk[p])):
                if not 0 < ref <= len(names):
                    continue
                for k in range(4):
                    for ext in ('.smk', '.webm'):
                        d = src.read('portrait/%s%d%s' % (names[ref - 1].replace('\\', '/'), k, ext))
                        if d:
                            jobs.append((p, base + k, ex.submit(convert, ff, d, ext, tmp, '%d_%d' % (p, base + k))))
                            break
        clips = {(p, k): j.result() for p, k, j in jobs}
    clips = {k: v for k, v in clips.items() if v}
    if not clips:
        raise SystemExit('%s: no portraits found' % src.path)

    head = 16 + 456 + nport * 64
    data = bytearray(b'SCPT' + struct.pack('<IHHHH', 1, W, H, nport, 0))
    data += struct.pack('<228H', *(u if u < nport and any((u, k) in clips for k in range(8)) else 0xFFFF for u in units))
    body = bytearray()
    prev = Image.new('RGB', (W * 20, H * -(-nport // 10)))
    for p in range(nport):
        for k in range(8):
            c = clips.get((p, k))
            data += struct.pack('<IHH', head + len(body), c[1], c[0]) if c else bytes(8)
            if c:
                body += c[2]
                if k in (0, 4):
                    prev.paste(c[3].crop((0, 0, W, H)), (W * (p % 10 * 2 + k // 4), H * (p // 10)))
    assert len(data) == head
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, 'wb') as f:
        f.write(data + body)
    prev.save(os.path.splitext(out)[0] + '_preview.png')
    print('wrote', out, head + len(body), 'bytes,', nport, 'portraits,', len(clips), 'clips')


if __name__ == '__main__':
    main()
