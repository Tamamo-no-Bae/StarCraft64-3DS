"""Minimal MPQ v1 reader (StarCraft 1 era): hash/block tables, file keys,
PKWARE DCL implode (via blast port) and zlib. Usage:
  python mpq.py <archive> list <listfile.txt>     # check which names exist
  python mpq.py <archive> x <name> <outfile>
"""
import struct, sys, zlib

def _crypt_table():
    t = [0] * 0x500
    seed = 0x00100001
    for i in range(0x100):
        idx = i
        for _ in range(5):
            seed = (seed * 125 + 3) % 0x2AAAAB
            hi = (seed & 0xFFFF) << 16
            seed = (seed * 125 + 3) % 0x2AAAAB
            t[idx] = hi | (seed & 0xFFFF)
            idx += 0x100
    return t
CT = _crypt_table()

def hs(s, typ):
    s1, s2 = 0x7FED7FED, 0xEEEEEEEE
    for ch in s.upper().replace('/', '\\').encode('latin1'):
        s1 = (CT[typ * 0x100 + ch] ^ (s1 + s2)) & 0xFFFFFFFF
        s2 = (ch + s1 + s2 + (s2 << 5) + 3) & 0xFFFFFFFF
    return s1

def decrypt(data, key):
    out = bytearray(len(data)); s2 = 0xEEEEEEEE
    for i in range(0, len(data) - 3, 4):
        s2 = (s2 + CT[0x400 + (key & 0xFF)]) & 0xFFFFFFFF
        v = struct.unpack_from('<I', data, i)[0] ^ ((key + s2) & 0xFFFFFFFF)
        key = ((((~key) << 0x15) + 0x11111111) | (key >> 0x0B)) & 0xFFFFFFFF
        s2 = (v + s2 + (s2 << 5) + 3) & 0xFFFFFFFF
        struct.pack_into('<I', out, i, v)
    out[len(data) & ~3:] = data[len(data) & ~3:]
    return bytes(out)

# ---- PKWARE DCL explode (port of Mark Adler's blast.c) ----
class _Blast:
    LITLEN = [11,124,8,7,28,7,188,13,76,4,10,8,12,10,12,10,8,23,8,9,7,6,7,8,7,6,55,8,23,24,12,11,7,9,11,12,6,7,22,5,7,24,6,11,9,6,7,22,7,11,38,7,9,8,11,9,12,8,11,7,10,11,9,12,10,11,12,10,7,24,7,10,6,11,11,12,10,9,10,9,12,11,12,8,9,11,10,11,12,10,7,24,7,10,10,7,12,26,7,23,8,10,9,25,10,25,9,10,11,9,12,12,11,8,24,9,25,10,25,9,26,8,59,10,9,12,10,10,11]
    LENLEN = [2,35,36,53,38,23]
    DISTLEN = [2,20,53,230,247,151,248]
    BASE = [3,2,4,5,6,7,8,9,10,12,16,24,40,72,136,264]
    EXTRA = [0,0,0,0,0,0,0,0,1,2,3,4,5,6,7,8]
    @staticmethod
    def construct(rep):
        length = []
        for b in rep:
            n = (b >> 4) + 1; l = b & 15
            length += [l] * n
        count = [0] * 14
        for l in length: count[l] += 1
        offs = [0] * 14
        for i in range(1, 13): offs[i + 1] = offs[i] + count[i]
        sym = [0] * len(length)
        for s, l in enumerate(length):
            if l: sym[offs[l]] = s; offs[l] += 1
        return count, sym
    def __init__(s, data):
        s.d = data; s.p = 0; s.bitbuf = 0; s.bitcnt = 0
        s.lit = s.construct(s.LITLEN); s.len = s.construct(s.LENLEN); s.dist = s.construct(s.DISTLEN)
    def bits(s, need):
        val = s.bitbuf
        while s.bitcnt < need:
            val |= s.d[s.p] << s.bitcnt; s.p += 1; s.bitcnt += 8
        s.bitbuf = val >> need; s.bitcnt -= need
        return val & ((1 << need) - 1)
    def decode(s, h):
        count, sym = h
        code = first = index = 0
        bitbuf = s.bitbuf; left = s.bitcnt; ln = 1
        while True:
            while left:
                code |= (bitbuf & 1) ^ 1; bitbuf >>= 1
                cnt = count[ln]
                if code < first + cnt:
                    s.bitbuf = bitbuf; s.bitcnt = (s.bitcnt - ln) & 7
                    return sym[index + (code - first)]
                index += cnt; first += cnt; first <<= 1; code <<= 1; ln += 1; left -= 1
            left = 16 - ln
            if left == 0: raise ValueError('blast: bad code')
            bitbuf = s.d[s.p]; s.p += 1
            if left > 8: left = 8
    def run(s):
        lit = s.bits(8); dict_ = s.bits(8)
        out = bytearray()
        while True:
            if s.bits(1):
                sym = s.decode(s.len)
                ln = s.BASE[sym] + s.bits(s.EXTRA[sym])
                if ln == 519: break
                sym = 2 if ln == 2 else dict_
                dist = s.decode(s.dist) << sym
                dist += s.bits(sym) + 1
                for _ in range(ln): out.append(out[-dist])
            else:
                out.append(s.decode(s.lit) if lit else s.bits(8))
        return bytes(out)

def explode(data): return _Blast(data).run()

class MPQ:
    def __init__(s, path):
        s.f = open(path, 'rb'); d = s.f.read()
        s.raw = d
        s.off = d.find(b'MPQ\x1a')
        while s.off > 0 and (s.off % 512 or struct.unpack_from('<I', d, s.off + 4)[0] != 32):
            s.off = d.find(b'MPQ\x1a', s.off + 1)
        (_, hsz, s.arcsize, ver, bs, ht, bt, hn, bn) = struct.unpack_from('<4sIIHHIIII', d, s.off)
        s.sector = 512 << bs
        s.hash = decrypt(d[s.off + ht:s.off + ht + hn * 16], hs('(hash table)', 3))
        s.block = decrypt(d[s.off + bt:s.off + bt + bn * 16], hs('(block table)', 3))
        s.hn = hn
    def find(s, name):
        # storm masks with (size - 1), also for non power-of-two sizes (Patch_rt.mpq has 3000)
        mask = s.hn - 1
        start = i = hs(name, 0) & mask; a, b = hs(name, 1), hs(name, 2)
        while True:
            ha, hb, loc, plat, bi = struct.unpack_from('<IIHHI', s.hash, i * 16)
            if bi == 0xFFFFFFFF: return None
            if ha == a and hb == b and bi != 0xFFFFFFFE: return bi
            i = (i + 1) & mask
            if i == start: return None
        return None
    def read(s, name):
        bi = s.find(name)
        if bi is None: return None
        pos, csize, fsize, flags = struct.unpack_from('<IIII', s.block, bi * 16)
        base = s.off + pos; d = s.raw
        key = 0
        if flags & 0x10000:
            key = hs(name.replace('/', '\\').split('\\')[-1], 3)
            if flags & 0x20000: key = ((key + pos) ^ fsize) & 0xFFFFFFFF
        if not (flags & 0x300):
            data = d[base:base + fsize]
            return decrypt(data, key) if flags & 0x10000 else data
        ns = (fsize + s.sector - 1) // s.sector
        tbl = d[base:base + (ns + 1) * 4]
        if flags & 0x10000: tbl = decrypt(tbl, (key - 1) & 0xFFFFFFFF)
        offs = struct.unpack('<%dI' % (ns + 1), tbl)
        out = bytearray()
        for k in range(ns):
            chunk = d[base + offs[k]:base + offs[k + 1]]
            if flags & 0x10000: chunk = decrypt(chunk, (key + k) & 0xFFFFFFFF)
            want = min(s.sector, fsize - k * s.sector)
            if len(chunk) < want:
                if flags & 0x100: chunk = explode(chunk)
                else:
                    m = chunk[0]; chunk = chunk[1:]
                    if m == 2: chunk = zlib.decompress(chunk)
                    elif m == 8: chunk = explode(chunk)
                    else: raise ValueError('unsupported compression %x' % m)
            out += chunk[:want]
        return bytes(out)

if __name__ == '__main__':
    m = MPQ(sys.argv[1])
    if sys.argv[2] == 'x':
        data = m.read(sys.argv[3])
        if data is None: sys.exit('not found')
        open(sys.argv[4], 'wb').write(data); print(len(data))
    elif sys.argv[2] == 'list':
        for n in open(sys.argv[3]).read().split():
            if m.find(n) is not None: print(n)
