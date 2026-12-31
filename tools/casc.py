"""Minimal reader for Blizzard's local CASC storage (StarCraft 1.18+ / Remastered installs), same use as mpq.MPQ:

    c = CASC(r'C:/Battle.net/StarCraft'); data = c.read('unit\\\\wirefram\\\\wirefram.grp')

Install folder -> .build.info (build key) -> Data/config (build config: root + encoding) -> encoding file (content key ->
encoded key) -> Data/data/*.idx (encoded key -> archive, offset) -> Data/data/data.NNN (BLTE blocks).  The StarCraft
root is a text file "name|content key" per line.  Read only; nothing is downloaded: a file the install does not have
locally reads as None.
usage: python casc.py <install folder> list [text]   |   python casc.py <install folder> x <name> <outfile>
"""
import glob
import os
import struct
import sys
import zlib


class CASC:
    def __init__(self, path):
        self.base = path
        info = open(os.path.join(path, '.build.info'), encoding='utf-8').read().split('\n')
        cols = [c.split('!')[0] for c in info[0].split('|')]
        rows = [dict(zip(cols, l.split('|'))) for l in info[1:] if l.strip()]
        row = next((r for r in rows if r.get('Active') == '1' and r.get('Product', 's1') in ('', 's1')), rows[0])
        self.version = row.get('Version', '')
        self.data = os.path.join(path, 'Data', 'data')
        self._index()
        cfg = {}
        key = row['Build Key']
        for l in open(os.path.join(path, 'Data', 'config', key[:2], key[2:4], key), encoding='utf-8'):
            if ' = ' in l:
                k, v = l.strip().split(' = ', 1)
                cfg[k] = v.split()
        self.enc = {}
        self._encoding(self._ekey(bytes.fromhex(cfg['encoding'][1])))
        self.names = {}
        root = self._ckey(bytes.fromhex(cfg['root'][0]))
        for l in root.decode('utf-8', 'replace').split('\n'):
            p = l.strip().split('|')
            if len(p) >= 2 and len(p[1]) == 32:
                self.names[self.norm(p[0])] = bytes.fromhex(p[1])

    @staticmethod
    def norm(n):
        return n.replace('\\', '/').lower()

    def _index(self):
        """newest .idx of each of the 16 buckets: 9-byte key -> (archive, offset, size)"""
        self.idx = {}
        newest = {}
        for f in glob.glob(os.path.join(self.data, '*.idx')):
            n = os.path.basename(f)
            if len(n) == 14:
                newest[n[:2]] = max(newest.get(n[:2], ''), f)
        for f in newest.values():
            b = open(f, 'rb').read()
            hs = struct.unpack_from('<I', b)[0]
            ver, _, _, szb, offb, keyb, bits = struct.unpack_from('<HBBBBBB', b, 8)
            p = (8 + hs + 15) & ~15
            n = struct.unpack_from('<I', b, p)[0]
            p += 8
            el = keyb + offb + szb
            for q in range(p, p + n - el + 1, el):
                o = int.from_bytes(b[q + keyb:q + keyb + offb], 'big')
                self.idx.setdefault(b[q:q + keyb], (o >> bits, o & ((1 << bits) - 1), int.from_bytes(b[q + keyb + offb:q + el], 'little')))

    def _ekey(self, ekey):
        e = self.idx.get(ekey[:9])
        if e is None:
            return None
        with open(os.path.join(self.data, 'data.%03d' % e[0]), 'rb') as f:
            f.seek(e[1])
            return self._blte(f.read(e[2])[30:])   # 30-byte entry header before the BLTE data

    def _blte(self, b):
        if b[:4] != b'BLTE':
            raise ValueError('not BLTE data')
        hs = struct.unpack_from('>I', b, 4)[0]
        if not hs:
            return self._chunk(b[8:])
        n = int.from_bytes(b[9:12], 'big')
        p = hs
        out = []
        for i in range(n):
            cs, ds = struct.unpack_from('>II', b, 12 + 24 * i)
            out.append(self._chunk(b[p:p + cs]))
            p += cs
        return b''.join(out)

    def _chunk(self, c):
        m = c[:1]
        if m == b'N':
            return c[1:]
        if m == b'Z':
            return zlib.decompress(c[1:])
        if m == b'F':
            return self._blte(c[1:])
        raise ValueError('BLTE chunk type %r (encrypted) not supported' % m)

    def _encoding(self, b):
        if b is None or b[:2] != b'EN':
            raise ValueError('encoding file not found')
        cl, el = b[3], b[4]
        cp = struct.unpack_from('>H', b, 5)[0] * 1024
        cn = struct.unpack_from('>I', b, 9)[0]
        spec = struct.unpack_from('>I', b, 18)[0]
        p = 22 + spec + cn * 32
        for i in range(cn):
            q, end = p + i * cp, p + (i + 1) * cp
            while q + 6 + cl <= end and b[q]:
                self.enc[b[q + 6:q + 6 + cl]] = b[q + 6 + cl:q + 6 + cl + el]
                q += 6 + cl + el * b[q]

    def _ckey(self, ckey):
        e = self.enc.get(ckey)
        return self._ekey(e) if e else None

    def read(self, name, sd=False):
        """file content, or None; sd=True: only the original (classic) graphics tree sd/"""
        n = self.norm(name)
        k = self.names.get('sd/' + n if sd else n)
        return self._ckey(k) if k else None


def main():
    c = CASC(sys.argv[1])
    if sys.argv[2] == 'list':
        t = sys.argv[3].lower() if len(sys.argv) > 3 else ''
        for n in sorted(c.names):
            if t in n:
                print(n, '' if c.enc.get(c.names[n], b'')[:9] in c.idx else '(not installed)')
    else:
        d = c.read(sys.argv[3])
        if d is None:
            raise SystemExit('not found: ' + sys.argv[3])
        open(sys.argv[4], 'wb').write(d)


if __name__ == '__main__':
    main()
