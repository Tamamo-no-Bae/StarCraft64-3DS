"""Align per-thread call sequences of recompiled vs interpreter runs; print first real divergence."""
import sys
def ld(p, t):
    return [l.split()[1] for l in open(p) if l.split()[0] == t]
t = sys.argv[3] if len(sys.argv) > 3 else '1'
hle = set(open('../gen/hletable.c').read().split('{')[1].split('}')[0].replace('0x', '').replace(' ', '').split(','))
r = [x for x in ld(sys.argv[1], t) if x not in hle]; i = [x for x in ld(sys.argv[2], t) if x not in hle]
ri = ii = 0; skipped = 0
while ri < len(r) and ii < len(i):
    if r[ri] == i[ii]: ri += 1; ii += 1; continue
    a = r[ri:ri + 40]; b = i[ii:ii + 40]
    if r[ri] in b and i[ii] not in a: ii += 1; skipped += 1; continue      # interp-only (jal-less / timing)
    if i[ii] in a and r[ri] not in b: ri += 1; skipped += 1; continue      # rec-only (tail calls)
    if r[ri] in b and i[ii] in a:
        if b.index(r[ri]) < a.index(i[ii]): ii += 1
        else: ri += 1
        skipped += 1; continue
    print('DIVERGE rec[%d] int[%d] (skips %d)' % (ri, ii, skipped))
    print(' rec:', ' '.join(r[max(0, ri - 15):ri]), '|', ' '.join(r[ri:ri + 10]))
    print(' int:', ' '.join(i[max(0, ii - 15):ii]), '|', ' '.join(i[ii:ii + 10]))
    break
else:
    print('no divergence; ended rec %d/%d int %d/%d' % (ri, len(r), ii, len(i)))
