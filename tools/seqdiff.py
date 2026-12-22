"""Compare per-thread call sequences of the recompiled run and the interpreter run."""
import sys
def ld(p):
    d = {}
    for l in open(p):
        t, a = l.split(); d.setdefault(t, []).append(a)
    return d
r = ld(sys.argv[1]); i = ld(sys.argv[2])
for t in sorted(set(r) | set(i)):
    rr = r.get(t, []); ii = i.get(t, [])
    both = set(rr) & set(ii); rf = [x for x in rr if x in both]; inf = [x for x in ii if x in both]
    k = next((k for k, (a, b) in enumerate(zip(rf, inf)) if a != b), None)
    print('thread', t, len(rr), len(ii), 'diverge', k)
    if k is not None:
        print(' rec:', ' '.join(rf[max(0, k - 10):k + 6])); print(' int:', ' '.join(inf[max(0, k - 10):k + 6]))
