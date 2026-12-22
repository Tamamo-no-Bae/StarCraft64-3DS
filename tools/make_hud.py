"""Build hud.dat (top-screen art) from the player's StarCraft beta install (or any StarDat.mpq with the same files).

usage: python tools/make_hud.py <out/hud.dat> [StarDat.mpq]   (default: C:/Program Files/StarcraftBeta/StarDat.mpq)

hud.dat (little endian):
  'SCHD' u32 version=4
  3 backgrounds (Terran, Protoss, Zerg): 400*240 u16 RGBA5551 each (N64 bit order: r<<11 | g<<6 | b<<1 | 1):
    the race's debriefing art (glue/Pal?d/BackGnd.pcx, darkened) with the console strip (game/?console.pcx) over it
  u32 nwire (228), then per frame: u8 w, u8 h, w*h u8 section code [unit/wirefram/wirefram.grp]:
    0 transparent, 1/2 outline (palette 192/193: shield ring), 3..6 body sections (208..211), 8..11 Zerg shades (216..219), 7 other
  24 x u8 r,g,b: game/twire.pcx colours; then the PC statwire stage tables (twire indices) from the beta
    StarCraft.exe: sections[10][4], sections_alt[10][4], shield[8][2], zerg[6][4]
Nothing from the game is in the port itself; this file is made on the player's machine.
"""
import os, struct, sys, io
from PIL import Image, ImageFilter

WIRE_CODE = {192: 1, 193: 2, 208: 3, 209: 4, 210: 5, 211: 6, 216: 8, 217: 9, 218: 10, 219: 11}
ART_CROP = {'t': (0, 0, 640, 384), 'p': (0, 0, 640, 384), 'z': (0, 40, 640, 424)}   # 5:3 parts of the 640x480 art

LAYOUT = {  # where the console pieces go on the 400x240 top screen (used by rt/layout.c too)
    'strip_y': 112,   # console strip (640x150 source rows 330..480) scaled to 400x128 at this y
}


def mpq_reader(path):
    import mpq
    m = mpq.MPQ(path)
    def rd(name):
        d = m.read(name.replace('/', '\\'))
        if d is None: raise SystemExit('missing in %s: %s' % (path, name))
        return d
    return rd


def rgb5551(r, g, b):
    return ((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | 1


def grp_frames(grp):
    n, w, h = struct.unpack_from('<HHH', grp)
    out = []
    for f in range(n):
        fx, fy, fw, fh, off = struct.unpack_from('<BBBBI', grp, 6 + 8 * f)
        img = [[0] * w for _ in range(h)]
        for row in range(fh):
            p = off + struct.unpack_from('<H', grp, off + 2 * row)[0]
            x = 0
            while x < fw:
                c = grp[p]; p += 1
                if c & 0x80:
                    x += c & 0x7F
                elif c & 0x40:
                    v = grp[p]; p += 1
                    for _ in range(c & 0x3F): img[fy + row][fx + x] = v; x += 1
                else:
                    for _ in range(c): img[fy + row][fx + x] = grp[p]; p += 1; x += 1
        out.append((w, h, img))
    return out


# statwire.cpp stage tables in the beta StarCraft.exe (VA, bytes): sections, sections (alt), shield ring, Zerg
STATWIRE_TABLES = ((0x501B30, 40), (0x501B08, 40), (0x501B58, 16), (0x501B68, 24))
STATWIRE_CHECK = bytes([10, 10, 10, 10, 10, 10, 10, 0])   # first entries of the section table (version check)


def exe_tables(path):
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'SCBeta', 'lib'))
    import pefile
    pe = pefile.PE(path)
    base = pe.OPTIONAL_HEADER.ImageBase
    img = pe.get_memory_mapped_image()
    out = b''.join(img[va - base:va - base + n] for va, n in STATWIRE_TABLES)
    if out[:8] != STATWIRE_CHECK: raise SystemExit('%s: wireframe tables not found (not the StarCraft beta exe?)' % path)
    return out


def main():
    out = sys.argv[1]
    arc = sys.argv[2] if len(sys.argv) > 2 else r'C:/Program Files/StarcraftBeta/StarDat.mpq'
    rd = mpq_reader(arc)
    data = bytearray(b'SCHD' + struct.pack('<I', 4))
    previews = []
    for race in 'tpz':
        conp = Image.open(io.BytesIO(rd('game/%sconsole.pcx' % race)))
        con = conp.convert('RGB')
        # palette index 0 = transparent (the map shows through in the PC game): the art fills it
        conmask = conp.point(lambda i: 0 if i == 0 else 255).convert('L')
        # upper area: the race's debriefing art (glue\Pal?d\BackGnd.pcx), softened and darkened so the HUD text on it
        # reads well (the console's transparent parts show it too)
        art = Image.open(io.BytesIO(rd('glue/pal%sd/backgnd.pcx' % race))).convert('RGB')
        art = art.crop(ART_CROP[race]).resize((400, 240), Image.LANCZOS).filter(ImageFilter.GaussianBlur(1.2))
        bg = Image.eval(art, lambda v: v * 38 // 100)
        # the strip's layout rows are 330..480 (-> 400x128 at strip_y); the parts that rise above row 330 (the Protoss
        # crest, Terran/Zerg tops) are taken too, same scale, pasted above strip_y
        cp = conp.load()
        top = min(next((y for y in range(330) if any(cp[x, y] for x in range(470))), 330), 330)
        hh = round((480 - top) * 128 / 150)
        strip = con.crop((0, top, 470, 480)).resize((400, hh), Image.LANCZOS)
        smask = conmask.crop((0, top, 470, 480)).resize((400, hh), Image.LANCZOS).point(lambda v: 255 if v >= 128 else 0)
        bg.paste(strip, (0, LAYOUT['strip_y'] + 128 - hh), smask)
        px = bg.load()
        for y in range(240):
            for x in range(400):
                data += struct.pack('<H', rgb5551(*px[x, y]))
        previews.append(bg)
    bg = Image.new('RGB', (400, 720))
    for i, b in enumerate(previews): bg.paste(b, (0, 240 * i))
    # wireframes: brightness from the tileset palette
    wpe = rd('tileset/badlands.wpe')
    lum = [min(255, (wpe[i * 4] * 30 + wpe[i * 4 + 1] * 59 + wpe[i * 4 + 2] * 11) // 100) for i in range(256)]
    frames = grp_frames(rd('unit/wirefram/wirefram.grp'))
    data += struct.pack('<I', len(frames))
    for w, h, img in frames:
        data += struct.pack('<BB', w, h)
        for row in img:
            # v3: section codes (PC wireframe palette indices): 1/2 = outline (192/193: the Protoss shield ring),
            # 3..6 = body sections (208..211), 8..11 = Zerg shades (216..219), 7 = anything else
            data += bytes(WIRE_CODE.get(v, 7) if v else 0 for v in row)
    # v4: the PC status wireframe colouring (statwire.cpp): the 24 colours of game/twire.pcx (tileset palette) and
    # the stage tables of the beta StarCraft.exe: body sections [10][4] (+ the alternative set), shield ring [8][2],
    # Zerg shades [6][4], all twire indices
    tw = list(Image.open(io.BytesIO(rd('game/twire.pcx'))).getdata())[:24]
    for v in tw: data += bytes(wpe[v * 4:v * 4 + 3])
    exe = os.path.join(os.path.dirname(arc), 'StarCraft.exe')
    data += exe_tables(exe)
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    open(out, 'wb').write(data)
    bg.save(os.path.splitext(out)[0] + '_preview.png')
    print('wrote', out, len(data), 'bytes,', len(frames), 'wireframes')


if __name__ == '__main__':
    main()
