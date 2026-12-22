import sys, os, struct, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mips import decode
d = open('orig/sc64.z64', 'rb').read()
SEGS = [(0x1000, 0x80000400, 0xd5640), (0xd6640, 0x80112760, 0x60000)]
ins = {}
for rom, vram, size in SEGS:
    for o in range(0, size, 4):
        w = struct.unpack('>I', d[rom+o:rom+o+4])[0]
        ins[vram+o] = decode(w, vram+o)
targets = sorted({i.target for i in ins.values() if i.op == 'jal'} | {0x80000400})
callers = collections.defaultdict(set)
lo, hi = int(sys.argv[1], 16), int(sys.argv[2], 16)
info = []
for n, t in enumerate(targets):
    if t not in ins: continue
    end = targets[n+1] if n+1 < len(targets) else t+0x1000
    hw = set(); cp = []; calls = []
    pc = t
    while pc < end and pc in ins:
        i = ins[pc]
        if i.op == 'jal': callers[i.target].add(t); calls.append(i.target)
        if i.op == 'lui' and i.uimm >= 0xA000: hw.add('%04X' % i.uimm)
        if i.kind == 'cop0' or i.op in ('cache', 'syscall', 'break') or (i.op and i.op.startswith('t') and i.kind == 'other'): cp.append(i.op if i.op not in ('mfc0','mtc0') else '%s%d' % (i.op, i.rd))
        pc += 4
    info.append((t, end - t, hw, cp, calls))
for t, sz, hw, cp, calls in info:
    if lo <= t < hi:
        print('%08X %5X hw=%s cp=%s calls=%s callers=%d' % (t, sz, ','.join(sorted(hw)), ','.join(sorted(set(cp))), ' '.join('%X' % c for c in calls[:8]), len(callers[t])))
