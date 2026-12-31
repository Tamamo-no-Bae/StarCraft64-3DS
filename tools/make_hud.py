"""Build hud.dat (upper-screen console art + unit wireframes) from the player's own StarCraft PC files.

usage: python tools/make_hud.py [out/hud.dat] [<StarCraft> [<StarCraft for the wireframes>]]
  Without <StarCraft> the installed one is found, or asked for.  <StarCraft> = install folder of any version (current StarCraft / Remastered, older retail, beta) or a StarDat.mpq.
  The beta has no Brood War wireframes: they are taken from a newer install, if there is one.

hud.dat (little endian):
  'SCHD' u32 version=4
  3 backgrounds (Terran, Protoss, Zerg): 400*240 u16 RGBA5551 each (N64 bit order: r<<11 | g<<6 | b<<1 | 1):
    the race's debriefing art (glue/Pal?d/BackGnd.pcx, darkened) with the console strip (game/?console.pcx) over it
  u32 nwire (228), then per frame: u8 w, u8 h, w*h u8 section code [unit/wirefram/wirefram.grp]:
    0 transparent, 1/2 outline (palette 192/193: shield ring), 3..6 body sections (208..211), 8..11 Zerg shades (216..219), 7 other
  24 x u8 r,g,b: game/twire.pcx colours; then the PC statwire stage tables (twire indices) from
    StarCraft.exe (same bytes in every version): sections[10][4], sections_alt[10][4], shield[8][2], zerg[6][4]
Nothing from the game is in the port itself; this file is made on the player's machine.
"""
import os, struct, sys, io
from PIL import Image, ImageFilter

import pcdata

WIRE_CODE = {192: 1, 193: 2, 208: 3, 209: 4, 210: 5, 211: 6, 216: 8, 217: 9, 218: 10, 219: 11}
ART_CROP = {'t': (0, 0, 640, 384), 'p': (0, 0, 640, 384), 'z': (0, 40, 640, 424)}   # 5:3 parts of the 640x480 art

LAYOUT = {  # where the console pieces go on the 400x240 top screen (used by rt/layout.c too)
    'strip_y': 112,   # console strip (640x150 source rows 330..480) scaled to 400x128 at this y
}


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


# statwire.cpp stage tables, 120 bytes in a row in every StarCraft.exe: sections (alt), sections, shield ring, Zerg
STATWIRE_START = bytes([10, 10, 10, 10, 10, 10, 10, 0])


def exe_tables(src):
    for path in src.exes():
        b = open(path, 'rb').read()
        i = b.find(STATWIRE_START)
        while i >= 0:
            if b[i + 40:i + 48] == STATWIRE_START and max(b[i:i + 120]) < 24:
                return b[i + 40:i + 80] + b[i:i + 40] + b[i + 80:i + 120]
            i = b.find(STATWIRE_START, i + 1)
    raise SystemExit('%s: wireframe colour tables not found (StarCraft.exe must be in the folder)' % src.path)


def main():
    if sys.argv[1:2] in (['-h'], ['--help']): raise SystemExit(__doc__)
    out = sys.argv[1] if len(sys.argv) > 1 else 'hud.dat'
    src = pcdata.open_source(sys.argv[2] if len(sys.argv) > 2 else None)
    make(out, src, pcdata.open_source(sys.argv[3]) if len(sys.argv) > 3 else None)


def blank(img):   # units without a wireframe: the word "BLANK" in the corner
    used = [y for y, row in enumerate(img) if any(row)]
    return not used or max(used) < 16


def make(out, src, wsrc=None):
    if wsrc is None:
        wsrc = src
        if blank(grp_frames(src.need('unit/wirefram/wirefram.grp'))[34][2]):   # Medic: the beta
            newer = pcdata.find_install()
            if newer:
                print('no Brood War wireframes in %s: taking the wireframes from %s' % (src.path, newer))
                wsrc = pcdata.open_source(newer)
            else:
                print('note: no Brood War wireframes in', src.path)
    data = bytearray(b'SCHD' + struct.pack('<I', 4))
    previews = []
    for race in 'tpz':
        conp = src.image('game/%sconsole' % race)
        artp = src.image('glue/pal%sd/backgnd' % race)
        if conp is None or artp is None: raise SystemExit('%s: console art not found' % src.path)
        # transparent parts (palette index 0 / alpha; the map shows through in the PC game): the art fills them
        if conp.mode == 'P':
            con, conmask = conp.convert('RGB'), conp.point(lambda i: 0 if i == 0 else 255).convert('L')
        else:   # current version: only the console's rows, at the bottom of the 640x480 screen
            c4 = conp.convert('RGBA')
            con, conmask = Image.new('RGB', (640, 480)), Image.new('L', (640, 480))
            con.paste(c4.convert('RGB'), (0, 480 - c4.height))
            conmask.paste(c4.getchannel('A').point(lambda a: 255 if a >= 128 else 0), (0, 480 - c4.height))
        # upper area: the race's debriefing art (glue\Pal?d\BackGnd.pcx), softened and darkened so the HUD text on it
        # reads well (the console's transparent parts show it too)
        art = artp.convert('RGB').crop(ART_CROP[race]).resize((400, 240), Image.LANCZOS).filter(ImageFilter.GaussianBlur(1.2))
        bg = Image.eval(art, lambda v: v * 38 // 100)
        # the strip's layout rows are 330..480 (-> 400x128 at strip_y); the parts that rise above row 330 (the Protoss
        # crest, Terran/Zerg tops) are taken too, same scale, pasted above strip_y
        cp = conmask.load()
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
    # wireframes
    wpe = wsrc.need('tileset/badlands.wpe')
    frames = grp_frames(wsrc.need('unit/wirefram/wirefram.grp'))
    data += struct.pack('<I', len(frames))
    for w, h, img in frames:
        data += struct.pack('<BB', w, h)
        if blank(img): img = [[0] * w] * h
        for row in img:
            # v3: section codes (PC wireframe palette indices): 1/2 = outline (192/193: the Protoss shield ring),
            # 3..6 = body sections (208..211), 8..11 = Zerg shades (216..219), 7 = anything else
            data += bytes(WIRE_CODE.get(v, 7) if v else 0 for v in row)
    # v4: the PC status wireframe colouring (statwire.cpp): the 24 colours of game/twire.pcx (tileset palette) and
    # the stage tables of StarCraft.exe: body sections [10][4] (+ the alternative set), shield ring [8][2],
    # Zerg shades [6][4], all twire indices
    tw = list(Image.open(io.BytesIO(wsrc.need('game/twire.pcx'))).tobytes())[:24]
    for v in tw: data += bytes(wpe[v * 4:v * 4 + 3])
    data += exe_tables(wsrc)
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    open(out, 'wb').write(data)
    bg.save(os.path.splitext(out)[0] + '_preview.png')
    print('wrote', out, len(data), 'bytes,', len(frames), 'wireframes')


if __name__ == '__main__':
    main()
