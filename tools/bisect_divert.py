"""Bisect which recompiled function breaks the menu: diverting [lo,hi) to the interpreter fixes it."""
import subprocess, sys
def good(lo, hi):
    out = subprocess.run(['sh', 'tools/menutest.sh', '%08X-%08X' % (lo, hi)], capture_output=True, text=True).stdout
    print(out.strip(), flush=True)
    return out.strip().endswith('good')
funcs = sorted(int(l.split()[0].split('_')[-1], 16) for l in open('gen/funcs.txt') if l.startswith('f_o0_'))
lo, hi = 0, len(funcs)   # function index range that contains the culprit
end = 0x8012CE90
while hi - lo > 1:
    mid = (lo + hi) // 2
    a = funcs[lo]; b = funcs[mid]
    if good(a, b): hi = mid
    else: lo = mid
print('culprit: f_o0_%08X' % funcs[lo])
