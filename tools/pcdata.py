"""The player's own StarCraft PC files, from any version: used by make_hud.py, make_brief.py and make_portraits.py.

    src = pcdata.open_source(path)      path = an install folder, or an .mpq file
      current StarCraft / Remastered (1.18 and later, CASC storage):  C:/Battle.net/StarCraft
      older retail StarCraft / Brood War, or the StarCraft beta:      folder with StarDat.mpq (BrooDat.mpq is used too)
      Only the original graphics are used: the redrawn (Remastered) set is never read.
    src.read(name) -> bytes or None     src.image(name) -> PIL image (.pcx, or the current version's .dds) or None
"""
import glob
import io
import os

from PIL import Image


class Source:
    def __init__(self, path):
        self.path = path
        self.casc = None
        self.mpqs = []
        if os.path.isdir(path) and os.path.exists(os.path.join(path, '.build.info')):
            import casc
            self.casc = casc.CASC(path)
            self.folder = path
            return
        import mpq
        if os.path.isdir(path):
            self.folder = path
            names = {f.lower(): f for f in os.listdir(path)}
            for n in ('patch_rt.mpq', 'brooddat.mpq', 'broodat.mpq', 'stardat.mpq'):   # newest data first
                if n in names:
                    self.mpqs.append(mpq.MPQ(os.path.join(path, names[n])))
            if not self.mpqs:
                raise SystemExit('%s: no StarCraft data found (.build.info or StarDat.mpq)' % path)
        elif os.path.exists(path):
            self.folder = os.path.dirname(os.path.abspath(path))
            self.mpqs.append(mpq.MPQ(path))
        else:
            raise SystemExit('%s does not exist' % path)

    def read(self, name):
        if self.casc:
            # the current version keeps the original graphics under sd/; the same names outside it are the redrawn
            # (Remastered) ones, never used here
            return self.casc.read(name, sd=name.lower().endswith(('.dds', '.webm')))
        for m in self.mpqs:
            d = m.read(name.replace('/', '\\'))
            if d is not None:
                return d
        return None

    def need(self, name):
        d = self.read(name)
        if d is None:
            raise SystemExit('missing in %s: %s' % (self.path, name))
        return d

    def image(self, name):
        """a classic 640x480-era picture; the current version keeps these as sd/<name>.dds"""
        d = self.read(name + '.pcx')
        if d is None and self.casc:
            d = self.read(name + '.dds')
        return Image.open(io.BytesIO(d)) if d else None

    def exes(self):
        out = []
        for d in ('', 'x86_64', 'x86'):
            out += glob.glob(os.path.join(self.folder, d, 'StarCraft.exe'))
        return out


def open_source(path):
    return Source(path)
