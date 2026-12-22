"""Differential test of a recompiled function against the original MIPS code (Unicorn).

usage: python tools/difftest.py run/snaps/pre_XXXXXXXX_N.bin
Build with SC_SNAPFUNCS=XXXXXXXX (rec.py) and run with SC_SNAPN=N to make the snapshots.
Calls into HLE functions (config.HLE) return 0 in the emulator.
"""
import sys, os, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from unicorn import *
from unicorn.mips_const import *
import config

RD = 8 << 20
ROM = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'orig', 'sc64.z64'), 'rb').read()
REGS = [UC_MIPS_REG_0 + i for i in range(32)]


def load(p):
    d = open(p, 'rb').read()
    r = struct.unpack('<32q', d[:256])
    hi, lo = struct.unpack('<2q', d[256:272])
    f = struct.unpack('<32I', d[272:400])
    return r, hi, lo, f, d[400:400 + RD]


def main():
    pre = sys.argv[1]
    post = pre.replace('pre_', 'post_')
    func = int(os.path.basename(pre).split('_')[1], 16)
    r, hi, lo, f, mem = load(pre)
    r2, hi2, lo2, f2, mem2 = load(post)
    uc = Uc(UC_ARCH_MIPS, UC_MODE_MIPS64 | UC_MODE_BIG_ENDIAN)
    uc.mem_map(0, RD)
    uc.mem_write(0, mem)
    MAGIC = 0x807FFF00
    for i in range(1, 32):
        uc.reg_write(REGS[i], r[i] & 0xFFFFFFFFFFFFFFFF)
    uc.reg_write(UC_MIPS_REG_31, 0xFFFFFFFF00000000 | MAGIC)
    uc.reg_write(UC_MIPS_REG_HI, hi & 0xFFFFFFFFFFFFFFFF)
    uc.reg_write(UC_MIPS_REG_LO, lo & 0xFFFFFFFFFFFFFFFF)
    hle = set(config.HLE)
    calls = [0]

    def hook(uc, addr, size, ud):
        a = addr & 0xFFFFFFFF
        if a == MAGIC:
            uc.emu_stop(); return
        if a in hle and a != func:
            calls[0] += 1
            name = config.HLE[a]
            if os.environ.get("DT_V"): print("  hle %s a0=%08X a1=%08X a2=%08X" % (name, uc.reg_read(UC_MIPS_REG_4) & 0xFFFFFFFF, uc.reg_read(UC_MIPS_REG_5) & 0xFFFFFFFF, uc.reg_read(UC_MIPS_REG_6) & 0xFFFFFFFF))
            # emulate memcpy/memset since they matter for memory comparison
            a0 = uc.reg_read(UC_MIPS_REG_4) & 0xFFFFFFFF; a1 = uc.reg_read(UC_MIPS_REG_5) & 0xFFFFFFFF
            a2 = uc.reg_read(UC_MIPS_REG_6) & 0xFFFFFFFF
            if name == 'memcpy' and 0 < a2 < RD:
                uc.mem_write(a0 & 0x7FFFFF, bytes(uc.mem_read(a1 & 0x7FFFFF, a2)))
            elif name == 'memset' and 0 < a2 < RD:
                uc.mem_write(a0 & 0x7FFFFF, bytes([a1 & 0xFF]) * a2)
            elif name == 'osEPiStartDma':
                rd = lambda a: struct.unpack('>I', bytes(uc.mem_read(a & 0x7FFFFF, 4)))[0]
                va, dev, n = rd(a1 + 8), rd(a1 + 12), rd(a1 + 16)
                dev = (rd(a0 + 12) | dev) & 0x0FFFFFFF
                if os.environ.get("DT_V"): print("  dma %08X <- %08X len %X" % (va, dev, n))
                uc.mem_write(va & 0x7FFFFF, ROM[dev:dev + n])
            elif name == 'osPiStartDma':
                spv = uc.reg_read(UC_MIPS_REG_29) & 0xFFFFFFFF
                rd = lambda a: struct.unpack('>I', bytes(uc.mem_read(a & 0x7FFFFF, 4)))[0]
                dev = uc.reg_read(UC_MIPS_REG_7) & 0x0FFFFFFF
                va, n = rd(spv + 16), rd(spv + 20)
                uc.mem_write(va & 0x7FFFFF, ROM[dev:dev + n])
            elif name == 'osSendMesg' and a0 == 0x80111960:
                # the game's DMA thread (80095438): service request slots at 801116A0
                rd = lambda a: struct.unpack('>I', bytes(uc.mem_read(a & 0x7FFFFF, 4)))[0]
                for k in range(32):
                    e = 0x801116A0 + k * 20
                    st = uc.mem_read(e & 0x7FFFFF, 2)
                    if st[0] == 1 and st[1] == 0:
                        dev, n, dram = rd(e + 4) & 0x0FFFFFFF, rd(e + 8), rd(e + 12)
                        uc.mem_write(dram & 0x7FFFFF, ROM[dev:dev + n])
                        uc.mem_write(e & 0x7FFFFF, b'')
                        if os.environ.get('DT_V'): print('  dmathread %08X <- %08X len %X' % (dram, dev, n))
            uc.reg_write(UC_MIPS_REG_2, a0 if name in ('memcpy', 'memset') else 0)
            uc.reg_write(UC_MIPS_REG_PC, uc.reg_read(UC_MIPS_REG_31))
    K = 0xFFFFFFFF00000000
    for a in list(hle) + [MAGIC]:
        uc.hook_add(UC_HOOK_CODE, hook, begin=K | a, end=K | a)
    try:
        uc.emu_start(0xFFFFFFFF00000000 | func, 0, count=20000000)
    except UcError as e:
        print('emulation error %s at %08X' % (e, uc.reg_read(UC_MIPS_REG_PC) & 0xFFFFFFFF))
    v0 = uc.reg_read(UC_MIPS_REG_2) & 0xFFFFFFFF; v1 = uc.reg_read(UC_MIPS_REG_3) & 0xFFFFFFFF
    print('function %08X: HLE calls %d' % (func, calls[0]))
    print('v0 emu %08X rec %08X %s' % (v0, r2[2] & 0xFFFFFFFF, 'OK' if v0 == r2[2] & 0xFFFFFFFF else 'DIFF'))
    print('v1 emu %08X rec %08X' % (v1, r2[3] & 0xFFFFFFFF))
    em = bytes(uc.mem_read(0, RD))
    sp = r[29] & 0x7FFFFF
    diffs = []
    for o in range(0, RD, 4):
        if em[o:o + 4] != mem2[o:o + 4]:
            if sp - 0x10000 <= o < sp: continue
            diffs.append(o)
    print('memory diffs: %d words' % len(diffs))
    for o in diffs[:40]:
        print('  %08X emu %s rec %s pre %s' % (0x80000000 + o, em[o:o + 4].hex(), mem2[o:o + 4].hex(), mem[o:o + 4].hex()))


if __name__ == '__main__':
    main()
