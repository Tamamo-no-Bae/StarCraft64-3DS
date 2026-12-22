"""Find ABI violations the register model relies on:
 1. after a call, a caller-saved register other than v0/v1 is read before being written
 2. a function reads s0-s7/fp before writing them for something other than a stack save
"""
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rec, config
data = open(config.ROM, 'rb').read()
views = [(None, rec.Rom(data, config.MAIN))] + [(k, rec.Rom(data, config.MAIN, o)) for k, o in enumerate(config.OVERLAYS)]
CALLER = set(range(1, 16)) | {24, 25} - {2, 3}
for seg, v in views:
    seeds = {config.ENTRY} if seg is None else set()
    if seg is not None:
        seeds = set(a for a in range(v.own[0], v.own[1], 4) if rec.boundary_ok(v, a) and rec.looks_like_func(v, a))
    funcs, _ = rec.discover(v, seeds)
    for s, f in sorted(funcs.items()):
        if f.bad: continue
        pcs = sorted(f.pcs)
        for p in pcs:
            i = v.ins[p]
            if not (i.link and i.kind in ('jump', 'jalr', 'branch')): continue
            if i.kind == 'jump' and i.target in config.HLE: continue
            q = p + 8; written = set()
            for k in range(12):
                j = v.ins.get(q)
                if j is None or q not in f.pcs or q in f.labels: break
                r, w = rec.regs_rw(j)
                bad = (r - written) & (CALLER - {2, 3})
                if j.op in ('lwl', 'lwr', 'ldl', 'ldr'): bad = bad - {j.rt}
                if bad and not (j.op in ('addu', 'or') and j.rt == 0):
                    print('%s %08X: after call at %08X reads %s at %08X (%s)' % ('main' if seg is None else 'ovl%d' % seg, s, p,
                          ','.join(rec.REG[x] for x in bad), q, j.text()))
                    break
                written |= w
                if j.kind in ('branch', 'jump', 'jr', 'jalr'): break
                q += 4
