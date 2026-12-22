"""Bisect main functions with tools/gametest.sh (diverting [lo,hi) to the interpreter fixes game entry)."""
import subprocess
import os
def good(lo, hi):
    for frames in (4400, 6500, 9000):
        env = dict(os.environ, GT_FRAMES=str(frames))
        out = subprocess.run(['sh', 'tools/gametest.sh', '%08X-%08X' % (lo, hi)], capture_output=True, text=True, env=env).stdout.strip()
        print(frames, out, flush=True)
        if not out.endswith('unknown'): return out.endswith('good')
    return False
funcs = sorted(int(l.split()[0][2:], 16) for l in open('gen/funcs.txt') if l.startswith('f_8') and int(l.split()[0][2:], 16) != 0x800049AC)
funcs.append(0x800A1760)
lo, hi = 0, len(funcs) - 1
while hi - lo > 1:
    mid = (lo + hi) // 2
    if good(funcs[lo], funcs[mid]): hi = mid
    else: lo = mid
print('culprit: f_%08X (verify alone!)' % funcs[lo])
good(funcs[lo], funcs[lo] + 4)
