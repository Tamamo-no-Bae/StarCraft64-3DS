"""The player's own StarCraft PC files, from any version: used by make_hud.py, make_brief.py and make_portraits.py.

    src = pcdata.open_source(path)      path = an install folder, or an .mpq file; None = find StarCraft, else ask
      current StarCraft / Remastered (1.18 and later, CASC storage):  C:/Battle.net/StarCraft
      older retail StarCraft / Brood War, or the StarCraft beta:      folder with StarDat.mpq (BrooDat.mpq is used too)
      Only the original graphics are used: the redrawn (Remastered) set is never read.
    src.read(name) -> bytes or None     src.image(name) -> PIL image (.pcx, or the current version's .dds) or None
"""
import glob
import io
import os
import re
import sys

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


def tidy(path):
    """what people paste: quotes, a program or data file's path, or a folder inside the install -> the install"""
    path = os.path.expanduser(path.strip().strip('"\'').strip())
    if os.path.isfile(path) and not path.lower().endswith('.mpq'):
        path = os.path.dirname(path)
    up = os.path.dirname(os.path.abspath(path))
    if os.path.isdir(path) and not is_install(path) and is_install(up):
        return up
    return path


def is_install(d):
    """a StarCraft 1 folder with game data (StarCraft II and other Battle.net games have a .build.info too)"""
    if not d or not os.path.isdir(d):
        return False
    names = {n.lower() for n in os.listdir(d)}
    if 'stardat.mpq' in names:
        return True
    return '.build.info' in names and any(os.path.exists(os.path.join(d, *p)) for p in
                                          (('x86_64', 'StarCraft.exe'), ('x86', 'StarCraft.exe'), ('StarCraft Launcher.exe',), ('StarCraft.app',), ('StarCraft Launcher.app',)))


def candidates():
    """places StarCraft may be, best first"""
    # Battle.net's own list of installed games: length-prefixed UTF-8 paths in a protobuf file
    for db in (os.path.join(os.environ.get('ProgramData', 'C:/ProgramData'), 'Battle.net', 'Agent', 'product.db'),
               '/Users/Shared/Battle.net/Agent/product.db'):
        try:
            with open(db, 'rb') as f:
                b = f.read()
        except OSError:
            continue
        for m in re.finditer(rb'\n(?=([\x01-\x7f]|[\x80-\xff][\x01-\x7f])([A-Za-z]:[/\\]|/))', b):
            p = m.end()
            n = b[p]
            p += 1
            if n & 0x80:
                n = n & 0x7F | b[p] << 7
                p += 1
            yield b[p:p + n].decode('utf-8', 'replace')
    if sys.platform == 'win32':
        import winreg
        for root in (winreg.HKEY_LOCAL_MACHINE, winreg.HKEY_CURRENT_USER):
            for view in (winreg.KEY_WOW64_32KEY, winreg.KEY_WOW64_64KEY):
                for key, val in ((r'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\StarCraft', 'InstallLocation'),
                                 (r'SOFTWARE\Blizzard Entertainment\Starcraft', 'InstallPath'),
                                 (r'SOFTWARE\Blizzard Entertainment\Starcraft', 'Program')):
                    try:
                        with winreg.OpenKey(root, key, 0, winreg.KEY_READ | view) as k:
                            v = str(winreg.QueryValueEx(k, val)[0]).strip('"')
                            yield os.path.dirname(v) if v.lower().endswith('.exe') else v
                    except OSError:
                        pass
        for d in 'CDEFGH':
            for p in ('Program Files (x86)', 'Program Files', 'Games', 'Battle.net', ''):
                yield os.path.join(d + ':/', p, 'StarCraft')
    else:
        yield '/Applications/StarCraft'


def find_install():
    for p in candidates():
        if is_install(p):
            return p
    return None


HELP = """StarCraft was not found on this computer.
The original StarCraft (with Brood War) is a free download from Battle.net; Remastered is not needed.
If it is installed, enter its folder (the one with "StarCraft Launcher.exe", or with StarDat.mpq)."""


def open_source(path=None):
    if path:
        return Source(tidy(path))
    path = find_install()
    if path:
        print('using StarCraft in', path)
        return Source(path)
    print(HELP)
    while True:
        try:
            path = tidy(input('StarCraft folder (empty = stop): '))
        except EOFError:
            path = ''
        if not path or path == '.':
            raise SystemExit('stopped: no StarCraft folder. It can also be given on the command line.')
        if is_install(path) or path.lower().endswith('.mpq') and os.path.isfile(path):
            return Source(path)
        print('No StarCraft data in', path)
