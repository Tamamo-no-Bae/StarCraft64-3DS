"""MIPS III -> C static recompiler for StarCraft 64.

usage: python tools/rec.py [outdir=gen]

Output: gen/f_NNN.c (function bodies), gen/funcs.h (prototypes), gen/ftable.c (address table),
        gen/funcs.txt (function list with sizes, for analysis).

Register model (see FINDINGS.md "Recompiler"):
  * every function keeps the GPRs it uses in C locals (int32_t, or int64_t if the function has
    64-bit instructions); ctx->r[] (int64) is the architectural register file between functions.
  * entry: load every register the function reads.  Before a call: store the written registers
    except s0-s7/fp (ABI callee-saved, the callee never needs their value).  After a call: reload v0/v1.
    Return: store v0/v1.  Functions listed in config.SAFE_FUNCS spill/reload everything.
  * FPU registers live in ctx (FR=0: doubles in even/odd pairs).
"""
import os, sys, struct, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mips import decode, REG
import config

CALLEE_SAVED = set(range(16, 24)) | {30}
UNRESOLVED_JR = []
SNAP = set(int(x, 16) for x in os.environ.get('SC_SNAPFUNCS', '').split(',') if x)


class Rom:
    """A view of the address space: main segment plus at most one overlay."""
    def __init__(self, data, seg, ovl=None):
        self.data = data
        self.ins = {}
        self.segs = []           # (lo, hi, romoff, datahi)
        parts = [seg] + ([ovl] if ovl else [])
        for rom, vram, size, datasize in parts:
            self.segs.append((vram, vram + size, rom, vram + datasize))
            for o in range(0, size, 4):
                w = struct.unpack('>I', data[rom + o:rom + o + 4])[0]
                self.ins[vram + o] = decode(w, vram + o)
        self.own = self.segs[-1]   # the segment whose functions this view defines

    def in_code(self, a):
        return any(lo <= a < hi for lo, hi, _, _ in self.segs)

    def owns(self, a):
        return self.own[0] <= a < self.own[1]

    def word(self, a):
        for lo, hi, rom, dhi in reversed(self.segs):
            if lo <= a < dhi:
                return struct.unpack('>I', self.data[rom + a - lo:rom + a - lo + 4])[0]
        return None


class Func:
    def __init__(self, start):
        self.start = start
        self.pcs = set()          # reachable instruction addresses (incl. delay slots)
        self.labels = set()       # branch targets inside the function
        self.tables = {}          # jr pc -> (table addr, [targets])
        self.calls = set()        # direct call targets
        self.tails = set()        # tail-call / external branch targets
        self.ptrs = set()         # code pointers built with lui/addiu
        self.bad = None
        self.end = start


def is_uncond(i):
    if i.op == 'beq' and i.rs == 0 and i.rt == 0: return True
    if i.op == 'bgez' and i.rs == 0: return True
    return False


def const_at(rom, reg, p, depth=0):
    """Constant value of reg just before instruction p (backward search, straight-line)."""
    if depth > 4: return None
    for k in range(1, 24):
        q = p - 4 * k
        i = rom.ins.get(q)
        if i is None: return None
        r, w = regs_rw(i)
        if reg not in w: continue
        if i.op == 'lui': return (i.uimm << 16) & 0xFFFFFFFF
        if i.op in ('addiu', 'daddiu', 'addi') and i.rt == reg:
            v = const_at(rom, i.rs, q, depth + 1)
            return None if v is None else (v + i.imm) & 0xFFFFFFFF
        if i.op == 'ori' and i.rt == reg:
            v = const_at(rom, i.rs, q, depth + 1)
            return None if v is None else v | i.uimm
        return None
    return None


def find_table(rom, f, jpc):
    """Jump table for 'jr reg' at jpc: returns (table, targets) or None."""
    ins = rom.ins
    reg = ins[jpc].rs
    lwpc = None
    for k in range(1, 12):
        p = jpc - 4 * k
        i = ins.get(p)
        if i is None: break
        if i.op == 'lw' and i.rt == reg:
            lwpc = p; break
    if lwpc is None: return None
    lw = ins[lwpc]; base = lw.rs; lo = lw.imm
    table = None
    for k in range(1, 20):
        p = lwpc - 4 * k
        i = ins.get(p)
        if i is None: break
        r, w = regs_rw(i)
        if base not in w: continue
        if i.op in ('addu', 'daddu'):
            for cand in (i.rs, i.rt):
                v = const_at(rom, cand, p)
                if v is not None:
                    table = (v + lo) & 0xFFFFFFFF; break
        elif i.op == 'lui':
            table = ((i.uimm << 16) + lo) & 0xFFFFFFFF
        break
    if table is None: return None
    n = None
    for k in range(1, 30):
        i = ins.get(lwpc - 4 * k)
        if i is None: break
        if i.op == 'sltiu':
            n = i.uimm; break
    targets = []
    for e in range(n if n else 512):
        w = rom.word(table + 4 * e)
        if w is None or not rom.in_code(w) or w < f.start or w > f.start + 0x10000:
            if n: return None
            break
        targets.append(w)
    if not targets: return None
    return table, targets


def analyze(rom, start, seeds, nxt=None):
    f = Func(start)
    ins = rom.ins
    if nxt is None:
        nxt = next_seed(seeds, start)
    work = [start]
    regval = {}
    while work:
        pc = work.pop()
        while True:
            if pc in f.pcs: break
            i = ins.get(pc)
            if i is None or i.kind == 'invalid' or i.op is None:
                f.bad = 'invalid insn at %08X' % pc; return f
            if pc != start and pc in seeds and pc not in f.labels:
                # fell into another function: tail call
                f.tails.add(pc)
                break
            f.pcs.add(pc)
            k = i.kind
            if i.op == 'lui':
                regval[i.rt] = i.uimm << 16
            elif i.op == 'addiu' and i.rs in regval:
                a = (regval[i.rs] + i.imm) & 0xFFFFFFFF
                if rom.in_code(a) and a & 3 == 0: f.ptrs.add(a)
            if k in ('branch', 'jump', 'jr', 'jalr'):
                d = ins.get(pc + 4)
                if d is None or d.kind in ('branch', 'jump', 'jr', 'jalr', 'invalid') or d.op is None:
                    f.bad = 'bad delay slot at %08X' % (pc + 4); return f
            if k == 'branch':
                f.pcs.add(pc + 4)
                t = i.target
                if i.link:
                    f.calls.add(t)
                elif (start <= t < nxt or t in f.pcs) and t != start:
                    f.labels.add(t); work.append(t)
                elif t == start:
                    f.labels.add(t)
                else:
                    f.tails.add(t)
                if is_uncond(i) and not i.link:
                    break
                pc += 8; continue
            if k == 'jump':
                f.pcs.add(pc + 4)
                t = i.target
                if i.link:
                    f.calls.add(t); pc += 8; continue
                if t != start and (start <= t < nxt) and t not in seeds:
                    f.labels.add(t); work.append(t)
                else:
                    f.tails.add(t)
                break
            if k == 'jr':
                f.pcs.add(pc + 4)
                if i.rs != 31:
                    tb = find_table(rom, f, pc)
                    if not tb: UNRESOLVED_JR.append((start, pc))
                    if tb:
                        f.tables[pc] = tb
                        for t in tb[1]:
                            f.labels.add(t); work.append(t)
                break
            if k == 'jalr':
                f.pcs.add(pc + 4); pc += 8; continue
            pc += 4
    f.end = max(f.pcs) + 4
    return f


_sorted = []
def next_seed(seeds, start):
    import bisect
    k = bisect.bisect_right(_sorted, start)
    return _sorted[k] if k < len(_sorted) else start + 0x40000


def discover(rom, init_seeds, weak_seeds=()):
    """Strong seeds (entry, call and tail targets) bound functions; weak seeds (code pointers,
    gap filling) get their own entry functions but never cut another function's body."""
    global _sorted
    strong = set(init_seeds) | set(config.HLE)
    weak = set(t for t in weak_seeds if t not in strong)
    funcs = {}
    while True:
        changed = False
        _sorted = sorted(strong)
        for s in sorted(strong | weak):
            if s in config.HLE or not rom.owns(s) or s in funcs: continue
            funcs[s] = analyze(rom, s, strong)
        new_strong, new_weak = set(), set()
        for f in funcs.values():
            if f.bad: continue
            for t in f.calls:
                if rom.owns(t) and t not in strong and t not in config.NOT_FUNCS: new_strong.add(t)
            for t in f.tails:
                if rom.owns(t) and t not in strong and t not in weak and t not in config.NOT_FUNCS: new_weak.add(t)
            for t in f.ptrs:
                if rom.owns(t) and t not in strong and t not in weak and t not in config.NOT_FUNCS and boundary_ok(rom, t, True) and looks_like_func(rom, t):
                    new_weak.add(t)
        if new_strong:
            strong |= new_strong; funcs = {}; changed = True   # boundaries moved: reanalyze
        if new_weak - strong:
            weak |= new_weak - strong; changed = True
        if not changed:
            # gap filling: code after a function's end that nothing reached
            covered = set()
            for f in funcs.values(): covered |= f.pcs
            added = set()
            for f in funcs.values():
                if f.bad: continue
                a = f.end
                while a in rom.ins and rom.ins[a].op == 'nop': a += 4
                if a in strong or a in weak or a in covered or a not in rom.ins or a in config.NOT_FUNCS or not rom.owns(a): continue
                if boundary_ok(rom, a) and looks_like_func(rom, a): added.add(a)
            if not added: break
            weak |= added
    return funcs, strong | weak


def boundary_ok(rom, a, loose=False):
    """a follows the end of a function: jr ra + delay slot, maybe nop padding (loose: also after j)."""
    p = a - 4
    while p in rom.ins and rom.ins[p].op == 'nop' and a - p < 64: p -= 4
    for q in (p, p - 4):
        i = rom.ins.get(q)
        if i is not None and i.kind == 'jr' and i.rs == 31: return True
        if loose and i is not None and i.kind == 'jump' and not i.link: return True
    return False


def looks_like_func(rom, a):
    i = rom.ins.get(a)
    if i is None or i.kind == 'invalid' or i.op is None: return False
    if i.op == 'addiu' and i.rs == 29 and i.rt == 29 and i.imm < 0: return True
    # leaf functions: run of valid instructions up to a jr ra
    for k in range(2048):
        j = rom.ins.get(a + 4 * k)
        if j is None or j.kind == 'invalid' or j.op is None: return False
        if j.kind in ('branch', 'jump', 'jr', 'jalr'):
            d = rom.ins.get(a + 4 * k + 4)
            if d is None or d.kind in ('branch', 'jump', 'jr', 'jalr', 'invalid') or d.op is None: return False
        if j.kind == 'jr' and j.rs == 31:
            return True
    return False


# ---------------------------------------------------------------- emission

def fname(seg, a):
    return 'f_%08X' % a if seg is None else 'f_o%d_%08X' % (seg, a)


class Emitter:
    def __init__(self, rom, f, funcs, seeds, seg=None, mainfuncs=None):
        self.rom = rom; self.f = f; self.funcs = funcs; self.seeds = seeds
        self.seg = seg; self.mainfuncs = mainfuncs if mainfuncs is not None else funcs
        self.out = []
        ins = [rom.ins[p] for p in sorted(f.pcs)]
        self.is64 = any(i.is64 for i in ins) or f.start in getattr(config, 'FORCE64', ())
        self.safe = f.start in getattr(config, 'SAFE_FUNCS', ())
        rd, wr = set(), set()
        for i in ins:
            r, w = regs_rw(i)
            rd |= r; wr |= w
        rd.discard(0); wr.discard(0)
        self.read, self.written = rd, wr
        self.used = rd | wr
        self.T = 'int64_t' if self.is64 else 'int32_t'
        self.uses_hilo = any(i.op in ('mult', 'multu', 'div', 'divu', 'dmult', 'dmultu', 'ddiv', 'ddivu',
                                      'mfhi', 'mflo', 'mthi', 'mtlo') for i in ins)

    def R(self, n):
        return '0' if n == 0 else REG[n]

    def emit(self, s):
        self.out.append(s)

    # 32-bit result wrapper
    def w32(self, e):
        return '(int32_t)(%s)' % e if self.is64 else e

    def spill_call(self):
        regs = self.used if self.safe else (self.written - CALLEE_SAVED)
        return ''.join('c->r[%d]=%s; ' % (n, REG[n]) for n in sorted(regs) if n != 31 or self.safe)

    def reload_call(self):
        regs = self.used if self.safe else (self.used & {2, 3})
        return ''.join('%s=c->r[%d]; ' % (REG[n], n) for n in sorted(regs))

    def ret_store(self):
        regs = self.written if self.safe else (self.written & {2, 3})
        return ''.join('c->r[%d]=%s; ' % (n, REG[n]) for n in sorted(regs))

    def call(self, t):
        if t in config.HLE:
            return '%sf_%08X(c); %s' % (self.spill_call(), t, self.reload_call())
        if self.seg is not None and t in self.funcs:
            return '%s%s(c); %s' % (self.spill_call(), fname(self.seg, t), self.reload_call())
        if t in self.mainfuncs:
            return '%sf_%08X(c); %s' % (self.spill_call(), t, self.reload_call())
        return '%sREC_CALL_IND(c, 0x%08X); %s' % (self.spill_call(), t, self.reload_call())

    def ret(self):
        return '%sreturn;' % self.ret_store()

    def gen(self):
        f = self.f
        name = fname(self.seg, f.start)
        if f.start in SNAP:
            self.emit('void %s__body(Ctx *c);' % name)
            self.emit('void %s(Ctx *c) { snap_pre(c, 0x%08X); %s__body(c); snap_post(c, 0x%08X); }' % (name, f.start, name, f.start))
            name += '__body'
        self.emit('void %s(Ctx *c) {' % name)
        regs = sorted(self.used - {31})
        if regs:
            self.emit('  %s %s;' % (self.T, ', '.join(REG[n] for n in regs)))
        if 31 in self.used:
            self.emit('  int32_t ra = (int32_t)c->r[31];')
        if self.uses_hilo:
            self.emit('  %s hi = c->hi, lo = c->lo;' % self.T)
        self.emit('  int cond; uint32_t addr, jt; (void)cond; (void)addr; (void)jt; REC_ENTRY(c, 0x%08X);' % f.start)
        for n in regs:
            # every used register: a register written later may be spilled (and passed on)
            # before this function assigns it
            self.emit('  %s = c->r[%d];' % (REG[n], n))
        pcs = sorted(f.pcs)
        ins = self.rom.ins
        skip = set()
        prev = None
        for pc in pcs:
            if pc in skip:
                if pc in f.labels:
                    # a branch target that is also a delay slot: emit standalone copy
                    self.forced = getattr(self, 'forced', set())
                    if pc + 4 in f.pcs:
                        self.forced.add(pc + 4)
                        self.emit('  goto L_%08X; /* skip delay-slot copy */' % (pc + 4))
                    self.emit('L_%08X:' % pc)
                    self.emit('  ' + self.insn(ins[pc]))
                    if pc + 4 not in f.pcs:
                        self.emit('  /* falls out */ %s' % self.tail(pc + 4))
                continue
            if prev is not None and pc != prev + 4 and prev + 4 not in skip:
                pass
            newblock = prev is None or pc in f.labels or pc in getattr(self, "forced", set()) or pc != prev + 4 or                 ins[prev].kind in ('branch', 'jump', 'jr', 'jalr') or (prev - 4 in f.pcs and ins[prev - 4].kind in ('branch', 'jump', 'jr', 'jalr'))
            if pc in f.labels or pc in getattr(self, "forced", set()) or (prev is not None and pc != prev + 4):
                self.emit('L_%08X:' % pc)
            if newblock:
                n = 0; q = pc
                while q in f.pcs:
                    n += 1
                    if ins[q].kind in ('branch', 'jump', 'jr', 'jalr'): n += 1; break
                    q += 4
                    if q in f.labels: break
                self.emit('  CYC(%d);' % n)
            i = ins[pc]
            k = i.kind
            if k in ('branch', 'jump', 'jr', 'jalr'):
                skip.add(pc + 4)
                self.emit('  ' + self.ctrl(i, ins[pc + 4]))
                prev = pc + 4
                # fall-through after a conditional branch continues at pc+8
                if k == 'branch' and not (is_uncond(i) and not i.link) and pc + 8 not in f.pcs:
                    self.emit('  ' + self.tail(pc + 8))
                elif k in ('jalr',) or (k == 'jump' and i.link) or (k == 'branch' and i.link):
                    if pc + 8 not in f.pcs:
                        self.emit('  ' + self.tail(pc + 8))
            else:
                self.emit('  ' + self.insn(i))
                prev = pc
                if pc + 4 not in f.pcs:
                    self.emit('  ' + self.tail(pc + 4))
        self.emit('}')
        return '\n'.join(self.out)

    def spill_all(self):
        return ''.join('c->r[%d]=%s; ' % (n, REG[n]) for n in sorted(self.written))

    def tail(self, t):
        # control continues in another function with our register state: spill everything
        if t in config.HLE:
            return '{ %sf_%08X(c); return; }' % (self.spill_all(), t)
        if self.seg is not None and t in self.funcs:
            return '{ %s%s(c); return; }' % (self.spill_all(), fname(self.seg, t))
        if t in self.mainfuncs:
            return '{ %sf_%08X(c); return; }' % (self.spill_all(), t)
        return '{ %sREC_CALL_IND(c, 0x%08X); return; }' % (self.spill_all(), t)

    def cond(self, i):
        R = self.R; o = i.op.rstrip('l') if i.op not in ('bltzal', 'bgezal', 'bltzall', 'bgezall') else i.op
        b = i.op
        if b in ('beq', 'beql'): return '%s == %s' % (R(i.rs), R(i.rt))
        if b in ('bne', 'bnel'): return '%s != %s' % (R(i.rs), R(i.rt))
        if b in ('blez', 'blezl'): return '%s <= 0' % R(i.rs)
        if b in ('bgtz', 'bgtzl'): return '%s > 0' % R(i.rs)
        if b in ('bltz', 'bltzl', 'bltzal', 'bltzall'): return '%s < 0' % R(i.rs)
        if b in ('bgez', 'bgezl', 'bgezal', 'bgezall'): return '%s >= 0' % R(i.rs)
        if b in ('bc1t', 'bc1tl'): return 'c->fcc'
        if b in ('bc1f', 'bc1fl'): return '!c->fcc'
        raise Exception('cond ' + b)

    def ctrl(self, i, d):
        f = self.f
        ds = self.insn(d) if d.op != 'nop' else ''
        k = i.kind
        if k == 'branch':
            t = i.target
            if i.link:
                c = self.cond(i)
                ra = 'ra = 0x%X; ' % ((i.pc + 8) & 0xFFFFFFFF) if 31 in self.used else ''
                if i.likely:
                    return 'if (%s) { %s %s%s }' % (c, ds, ra, self.call(t))
                return 'cond = %s; %s if (cond) { %s%s }' % (c, ds, ra, self.call(t))
            goto = 'goto L_%08X;' % t if t in f.labels else self.tail(t)
            if t in f.labels and t <= i.pc:
                goto = '{ ' + ('REC_IDLE(c); ' if t == i.pc and d.op == 'nop' else 'PREEMPT(c, 0x%X); ' % i.pc) + goto + ' }'
            if is_uncond(i):
                return '%s %s' % (ds, goto)
            c = self.cond(i)
            if i.likely:
                return 'if (%s) { %s %s }' % (c, ds, goto)
            if not ds:
                return 'if (%s) %s' % (c, goto)
            return 'cond = %s; %s if (cond) %s' % (c, ds, goto)
        if k == 'jump':
            t = i.target
            if i.link:
                ra = 'ra = 0x%X; ' % ((i.pc + 8) & 0xFFFFFFFF) if 31 in self.used else ''
                return '%s %s%s' % (ds, ra, self.call(t))
            if t in f.labels:
                pre = ''
                if t <= i.pc:
                    pre = 'REC_IDLE(c); ' if t == i.pc and d.op == 'nop' else 'PREEMPT(c, 0x%X); ' % i.pc
                return '%s { %sgoto L_%08X; }' % (ds, pre, t)
            return '%s %s' % (ds, self.tail(t))
        if k == 'jr':
            if i.rs == 31:
                return '%s %s' % (ds, self.ret())
            tgt = REG[i.rs]
            if i.pc in f.tables:
                tab, targets = f.tables[i.pc]
                cases = ' '.join('case 0x%X: goto L_%08X;' % (t, t) for t in sorted(set(targets)))
                return 'jt = (uint32_t)%s; %s switch (jt) { %s default: REC_BADJUMP(c, 0x%08X, jt); }' % (
                    tgt, ds, cases, i.pc)
            return 'jt = (uint32_t)%s; %s { %sREC_CALL_INDP(c, jt, 0x%X); return; }' % (tgt, ds, self.spill_all(), i.pc)
        if k == 'jalr':
            tgt = REG[i.rs]
            ra = '%s = 0x%X; ' % (REG[i.rd], (i.pc + 8) & 0xFFFFFFFF) if i.rd in self.used and i.rd != 31 else ''
            if i.rd == 31 and 31 in self.used:
                ra = 'ra = 0x%X; ' % ((i.pc + 8) & 0xFFFFFFFF)
            return 'jt = (uint32_t)%s; %s %s%sREC_CALL_INDP(c, jt, 0x%X); %s' % (tgt, ds, ra, self.spill_call(), i.pc, self.reload_call())
        raise Exception('ctrl')

    def insn(self, i):
        R = self.R; o = i.op; T = self.T
        rs, rt, rd = R(i.rs), R(i.rt), R(i.rd)
        is64 = self.is64

        def setd(dst, e):
            if dst == 0: return '/* $0 */;'
            return '%s = %s;' % (REG[dst], e)
        u32 = lambda r: '(uint32_t)%s' % r
        if o == 'nop' or o in ('sync', 'cache'): return ';'
        if o in ('addu', 'add'): return setd(i.rd, self.w32('%s + %s' % (u32(rs), u32(rt))) if is64 else '%s + %s' % (rs, rt))
        if o in ('subu', 'sub'): return setd(i.rd, self.w32('%s - %s' % (u32(rs), u32(rt))) if is64 else '%s - %s' % (rs, rt))
        if o in ('addiu', 'addi'):
            if i.rs == 0: return setd(i.rt, '%d' % i.imm)
            return setd(i.rt, self.w32('%s + %d' % (u32(rs), i.imm)) if is64 else '%s + %d' % (rs, i.imm))
        if o == 'and': return setd(i.rd, '%s & %s' % (rs, rt))
        if o == 'or': return setd(i.rd, '%s | %s' % (rs, rt))
        if o == 'xor': return setd(i.rd, '%s ^ %s' % (rs, rt))
        if o == 'nor': return setd(i.rd, '~(%s | %s)' % (rs, rt))
        if o == 'andi': return setd(i.rt, '%s & 0x%X' % (rs, i.uimm))
        if o == 'ori': return setd(i.rt, '%s | 0x%X' % (rs, i.uimm))
        if o == 'xori': return setd(i.rt, '%s ^ 0x%X' % (rs, i.uimm))
        if o == 'lui': return setd(i.rt, '(int32_t)0x%X' % ((i.uimm << 16) & 0xFFFFFFFF))
        if o == 'slt': return setd(i.rd, '%s < %s' % (rs, rt))
        if o == 'sltu':
            if is64: return setd(i.rd, '(uint64_t)%s < (uint64_t)%s' % (rs, rt))
            return setd(i.rd, '(uint32_t)%s < (uint32_t)%s' % (rs, rt))
        if o == 'slti': return setd(i.rt, '%s < %d' % (rs, i.imm))
        if o == 'sltiu':
            if is64: return setd(i.rt, '(uint64_t)%s < (uint64_t)(int64_t)%d' % (rs, i.imm))
            return setd(i.rt, '(uint32_t)%s < 0x%Xu' % (rs, i.imm & 0xFFFFFFFF))
        if o == 'sll': return setd(i.rd, '(int32_t)((uint32_t)%s << %d)' % (rt, i.sa))
        if o == 'srl': return setd(i.rd, '(int32_t)((uint32_t)%s >> %d)' % (rt, i.sa))
        if o == 'sra': return setd(i.rd, '(int32_t)%s >> %d' % (rt, i.sa))
        if o == 'sllv': return setd(i.rd, '(int32_t)((uint32_t)%s << (%s & 31))' % (rt, rs))
        if o == 'srlv': return setd(i.rd, '(int32_t)((uint32_t)%s >> (%s & 31))' % (rt, rs))
        if o == 'srav': return setd(i.rd, '(int32_t)%s >> (%s & 31)' % (rt, rs))
        if o == 'mult': return 'MULT(%s, %s, hi, lo);' % (rs, rt)
        if o == 'multu': return 'MULTU(%s, %s, hi, lo);' % (rs, rt)
        if o == 'div': return 'DIV(%s, %s, hi, lo);' % (rs, rt)
        if o == 'divu': return 'DIVU(%s, %s, hi, lo);' % (rs, rt)
        if o == 'dmult': return 'DMULT(%s, %s, hi, lo);' % (rs, rt)
        if o == 'dmultu': return 'DMULTU(%s, %s, hi, lo);' % (rs, rt)
        if o == 'ddiv': return 'DDIV(%s, %s, hi, lo);' % (rs, rt)
        if o == 'ddivu': return 'DDIVU(%s, %s, hi, lo);' % (rs, rt)
        if o == 'mfhi': return setd(i.rd, 'hi')
        if o == 'mflo': return setd(i.rd, 'lo')
        if o == 'mthi': return 'hi = %s;' % rs
        if o == 'mtlo': return 'lo = %s;' % rs
        if o in ('daddu', 'dadd'): return setd(i.rd, '(int64_t)((uint64_t)%s + (uint64_t)%s)' % (rs, rt))
        if o in ('dsubu', 'dsub'): return setd(i.rd, '(int64_t)((uint64_t)%s - (uint64_t)%s)' % (rs, rt))
        if o in ('daddiu', 'daddi'): return setd(i.rt, '(int64_t)((uint64_t)%s + (int64_t)%d)' % (rs, i.imm))
        if o == 'dsll': return setd(i.rd, '(int64_t)((uint64_t)%s << %d)' % (rt, i.sa))
        if o == 'dsrl': return setd(i.rd, '(int64_t)((uint64_t)%s >> %d)' % (rt, i.sa))
        if o == 'dsra': return setd(i.rd, '%s >> %d' % (rt, i.sa))
        if o == 'dsll32': return setd(i.rd, '(int64_t)((uint64_t)%s << %d)' % (rt, i.sa + 32))
        if o == 'dsrl32': return setd(i.rd, '(int64_t)((uint64_t)%s >> %d)' % (rt, i.sa + 32))
        if o == 'dsra32': return setd(i.rd, '%s >> %d' % (rt, i.sa + 32))
        if o == 'dsllv': return setd(i.rd, '(int64_t)((uint64_t)%s << (%s & 63))' % (rt, rs))
        if o == 'dsrlv': return setd(i.rd, '(int64_t)((uint64_t)%s >> (%s & 63))' % (rt, rs))
        if o == 'dsrav': return setd(i.rd, '%s >> (%s & 63)' % (rt, rs))
        # memory
        if i.kind in ('load', 'store'):
            a = 'addr = (uint32_t)%s + %d; ' % (rs, i.imm) if i.rs else 'addr = %d; ' % i.imm
            if o == 'lw': return a + setd(i.rt, 'MEM_W(addr)')
            if o == 'lwu': return a + setd(i.rt, '(int64_t)(uint32_t)MEM_W(addr)')
            if o == 'lh': return a + setd(i.rt, 'MEM_H(addr)')
            if o == 'lhu': return a + setd(i.rt, 'MEM_HU(addr)')
            if o == 'lb': return a + setd(i.rt, 'MEM_B(addr)')
            if o == 'lbu': return a + setd(i.rt, 'MEM_BU(addr)')
            if o == 'ld': return a + setd(i.rt, 'MEM_D(addr)')
            if o == 'lwl': return a + setd(i.rt, 'LWL(%s, addr)' % rt)
            if o == 'lwr': return a + setd(i.rt, 'LWR(%s, addr)' % rt)
            if o == 'ldl': return a + setd(i.rt, 'LDL(%s, addr)' % rt)
            if o == 'ldr': return a + setd(i.rt, 'LDR(%s, addr)' % rt)
            if o == 'sw': return a + 'MEM_W(addr) = (int32_t)%s;' % rt
            if o == 'sh': return a + 'MEM_H(addr) = (int16_t)%s;' % rt
            if o == 'sb': return a + 'MEM_B(addr) = (int8_t)%s;' % rt
            if o == 'sd': return a + 'SET_D(addr, %s);' % rt
            if o == 'swl': return a + 'SWL(%s, addr);' % rt
            if o == 'swr': return a + 'SWR(%s, addr);' % rt
            if o == 'sdl': return a + 'SDL(%s, addr);' % rt
            if o == 'sdr': return a + 'SDR(%s, addr);' % rt
            if o == 'lwc1': return a + 'c->f[%d] = MEM_W(addr);' % i.rt
            if o == 'swc1': return a + 'MEM_W(addr) = c->f[%d];' % i.rt
            if o == 'ldc1': return a + 'c->f[%d] = MEM_W(addr + 4); c->f[%d] = MEM_W(addr);' % (i.rt, i.rt | 1)
            if o == 'sdc1': return a + 'MEM_W(addr + 4) = c->f[%d]; MEM_W(addr) = c->f[%d];' % (i.rt, i.rt | 1)
            if o == 'll': return a + setd(i.rt, 'MEM_W(addr)')
            if o == 'sc': return a + 'MEM_W(addr) = (int32_t)%s; %s' % (rt, setd(i.rt, '1'))
            raise Exception('mem op %s at %08X' % (o, i.pc))
        # COP1 moves
        if o == 'mfc1': return setd(i.rt, '(int32_t)c->f[%d]' % i.fs)
        if o == 'mtc1': return 'c->f[%d] = (uint32_t)%s;' % (i.fs, rt)
        if o == 'dmfc1': return setd(i.rt, '(int64_t)((uint64_t)c->f[%d] | (uint64_t)c->f[%d] << 32)' % (i.fs, i.fs | 1))
        if o == 'dmtc1': return 'c->f[%d] = (uint32_t)%s; c->f[%d] = (uint32_t)((uint64_t)%s >> 32);' % (i.fs, rt, i.fs | 1, rt)
        if o == 'cfc1': return setd(i.rt, 'CFC1(c, %d)' % i.fs)
        if o == 'ctc1': return 'CTC1(c, %d, %s);' % (i.fs, rt)
        if i.kind == 'fpu': return self.fpu(i)
        if o in ('mfc0', 'dmfc0'): return setd(i.rt, 'cop0_read(c, %d)' % i.rd)
        if o in ('mtc0', 'dmtc0'): return 'cop0_write(c, %d, %s);' % (i.rd, rt)
        if o in ('syscall', 'break') or (i.kind == 'other' and o.startswith('t')):
            return 'REC_TRAP(c, 0x%08X); /* %s */' % (i.pc, o)
        if o in ('eret', 'tlbwi', 'tlbwr', 'tlbp', 'tlbr'):
            return 'REC_TRAP(c, 0x%08X); /* %s */' % (i.pc, o)
        raise Exception('unhandled %s at %08X' % (o, i.pc))

    def fpu(self, i):
        o = i.op; fm = i.fmt
        b = o.split('.')[0]
        fs, ft, fd = i.fs, i.ft, i.fd
        if fm == 's':
            S = lambda n: 'FS(%d)' % n
            if b == 'add': return 'FS(%d) = FS(%d) + FS(%d);' % (fd, fs, ft)
            if b == 'sub': return 'FS(%d) = FS(%d) - FS(%d);' % (fd, fs, ft)
            if b == 'mul': return 'FS(%d) = FS(%d) * FS(%d);' % (fd, fs, ft)
            if b == 'div': return 'FS(%d) = FS(%d) / FS(%d);' % (fd, fs, ft)
            if b == 'sqrt': return 'FS(%d) = sqrtf(FS(%d));' % (fd, fs)
            if b == 'abs': return 'FS(%d) = fabsf(FS(%d));' % (fd, fs)
            if b == 'mov': return 'c->f[%d] = c->f[%d];' % (fd, fs)
            if b == 'neg': return 'FS(%d) = -FS(%d);' % (fd, fs)
            if o == 'cvt.d.s': return 'SETD(%d, (double)FS(%d));' % (fd, fs)
            if o == 'cvt.w.s': return 'c->f[%d] = (uint32_t)CVT_W(c, FS(%d));' % (fd, fs)
            if o == 'trunc.w.s': return 'c->f[%d] = (uint32_t)TRUNC_W(FS(%d));' % (fd, fs)
            if o == 'round.w.s': return 'c->f[%d] = (uint32_t)ROUND_W(FS(%d));' % (fd, fs)
            if o == 'floor.w.s': return 'c->f[%d] = (uint32_t)TRUNC_W(floorf(FS(%d)));' % (fd, fs)
            if o == 'ceil.w.s': return 'c->f[%d] = (uint32_t)TRUNC_W(ceilf(FS(%d)));' % (fd, fs)
            if o.startswith('c.'): return 'c->fcc = ' + fcmp(i.cond, 'FS(%d)' % fs, 'FS(%d)' % ft) + ';'
        if fm == 'd':
            D = lambda n: 'GETD(%d)' % n
            if b in ('add', 'sub', 'mul', 'div'):
                op = {'add': '+', 'sub': '-', 'mul': '*', 'div': '/'}[b]
                return 'SETD(%d, GETD(%d) %s GETD(%d));' % (fd, fs, op, ft)
            if b == 'sqrt': return 'SETD(%d, sqrt(GETD(%d)));' % (fd, fs)
            if b == 'abs': return 'SETD(%d, fabs(GETD(%d)));' % (fd, fs)
            if b == 'mov': return 'c->f[%d] = c->f[%d]; c->f[%d] = c->f[%d];' % (fd, fs, fd | 1, fs | 1)
            if b == 'neg': return 'SETD(%d, -GETD(%d));' % (fd, fs)
            if o == 'cvt.s.d': return 'FS(%d) = (float)GETD(%d);' % (fd, fs)
            if o == 'cvt.w.d': return 'c->f[%d] = (uint32_t)CVT_WD(c, GETD(%d));' % (fd, fs)
            if o == 'trunc.w.d': return 'c->f[%d] = (uint32_t)TRUNC_WD(GETD(%d));' % (fd, fs)
            if o == 'round.w.d': return 'c->f[%d] = (uint32_t)ROUND_WD(GETD(%d));' % (fd, fs)
            if o == 'floor.w.d': return 'c->f[%d] = (uint32_t)TRUNC_WD(floor(GETD(%d)));' % (fd, fs)
            if o == 'ceil.w.d': return 'c->f[%d] = (uint32_t)TRUNC_WD(ceil(GETD(%d)));' % (fd, fs)
            if o.startswith('c.'): return 'c->fcc = ' + fcmp(i.cond, 'GETD(%d)' % fs, 'GETD(%d)' % ft) + ';'
        if fm == 'w':
            if o == 'cvt.s.w': return 'FS(%d) = (float)(int32_t)c->f[%d];' % (fd, fs)
            if o == 'cvt.d.w': return 'SETD(%d, (double)(int32_t)c->f[%d]);' % (fd, fs)
        if fm == 'l':
            if o == 'cvt.s.l': return 'FS(%d) = (float)GETL(%d);' % (fd, fs)
            if o == 'cvt.d.l': return 'SETD(%d, (double)GETL(%d));' % (fd, fs)
        raise Exception('fpu %s at %08X' % (o, i.pc))


def fcmp(cond, a, b):
    base = cond & 7
    if base == 0: return '0'
    if base == 1: return '(%s != %s || %s != %s)' % (a, a, b, b)  # unordered
    if base in (2, 3): return '(%s == %s)' % (a, b)
    if base in (4, 5): return '(%s < %s)' % (a, b)
    if base in (6, 7): return '(%s <= %s)' % (a, b)


def regs_rw(i):
    """(read, written) GPR sets of an instruction."""
    o = i.op; k = i.kind
    r, w = set(), set()
    if o is None or o == 'nop': return r, w
    if k == 'branch':
        if o.startswith('bc1'): pass
        elif o in ('beq', 'bne', 'beql', 'bnel'): r |= {i.rs, i.rt}
        else: r.add(i.rs)
        if i.link: w.add(31)
        return r, w
    if k == 'jump':
        if i.link: w.add(31)
        return r, w
    if k == 'jr': r.add(i.rs); return r, w
    if k == 'jalr': r.add(i.rs); w.add(i.rd); return r, w
    if k == 'load':
        r.add(i.rs)
        if o not in ('lwc1', 'ldc1'): w.add(i.rt)
        if o in ('lwl', 'lwr', 'ldl', 'ldr'): r.add(i.rt)
        return r, w
    if k == 'store':
        r.add(i.rs)
        if o not in ('swc1', 'sdc1'): r.add(i.rt)
        if o == 'sc': w.add(i.rt)
        return r, w
    if o in ('mult', 'multu', 'div', 'divu', 'dmult', 'dmultu', 'ddiv', 'ddivu'):
        r |= {i.rs, i.rt}; return r, w
    if o in ('mfhi', 'mflo'): w.add(i.rd); return r, w
    if o in ('mthi', 'mtlo'): r.add(i.rs); return r, w
    if o in ('mfc1', 'dmfc1', 'cfc1', 'mfc0', 'dmfc0'): w.add(i.rt); return r, w
    if o in ('mtc1', 'dmtc1', 'ctc1', 'mtc0', 'dmtc0'): r.add(i.rt); return r, w
    if k in ('fpu', 'other', 'cop0'): return r, w
    if o in ('addi', 'addiu', 'slti', 'sltiu', 'andi', 'ori', 'xori', 'daddi', 'daddiu'):
        r.add(i.rs); w.add(i.rt); return r, w
    if o == 'lui': w.add(i.rt); return r, w
    if o in ('sll', 'srl', 'sra', 'dsll', 'dsrl', 'dsra', 'dsll32', 'dsrl32', 'dsra32'):
        r.add(i.rt); w.add(i.rd); return r, w
    r |= {i.rs, i.rt}; w.add(i.rd)
    return r, w


def report(tag, funcs):
    good = {s: f for s, f in funcs.items() if not f.bad}
    bad = {s: f for s, f in funcs.items() if f.bad}
    print('%s: %d good, %d bad' % (tag, len(good), len(bad)))
    for s, f in sorted(bad.items())[:20]:
        print('  bad %08X: %s' % (s, f.bad))
    return good


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else 'gen'
    os.makedirs(out, exist_ok=True)
    data = open(config.ROM, 'rb').read()
    mainv = Rom(data, config.MAIN)
    ovv = [Rom(data, config.MAIN, o) for o in config.OVERLAYS]
    main_seeds = set([config.ENTRY] + list(config.EXTRA_SEEDS))
    lo, hi = config.OVERLAYS[0][1], max(o[1] + o[2] for o in config.OVERLAYS)
    for it in range(4):
        mfuncs, mseeds = discover(mainv, main_seeds)
        mgood = {s: f for s, f in mfuncs.items() if not f.bad}
        # main -> overlay call targets seed every overlay
        into_ovl = set(); into_ovl_ptr = set()
        for f in mgood.values():
            for t in f.calls | f.tails:
                if lo <= t < hi: into_ovl.add(t)
            for t in f.ptrs:   # code pointers built in main code: only real function boundaries
                if lo <= t < hi: into_ovl_ptr.add(t)
        ores = []
        extra_main = set()
        for k, v in enumerate(ovv):
            wseeds = set(t for t in into_ovl | into_ovl_ptr if v.owns(t) and looks_like_func(v, t))
            seeds = set(config.OVL_SEEDS.get(k, ()))
            of, osd = discover(v, seeds, wseeds)
            ores.append((of, osd))
            for f in of.values():
                if f.bad: continue
                for t in f.calls | f.tails:
                    if mainv.owns(t) and t not in mseeds: extra_main.add(t)
        if not extra_main: break
        main_seeds |= extra_main
    good = report('main', mfuncs)
    ogood = [report('overlay %d' % k, of) for k, (of, osd) in enumerate(ores)]
    ujr = sorted(set(p for s, p in UNRESOLVED_JR))
    print('unresolved jr: %d %s' % (len(ujr), ' '.join('%08X' % p for p in ujr[:40])))
    names = sorted(good)
    with open(os.path.join(out, 'funcs.h'), 'w') as h:
        h.write('/* generated by tools/rec.py */\n#pragma once\n#include "rec.h"\n')
        for s in names: h.write('void f_%08X(Ctx *c);\n' % s)
        for k, og in enumerate(ogood):
            for s in sorted(og): h.write('void %s(Ctx *c);\n' % fname(k, s))
        for s in sorted(config.HLE): h.write('void f_%08X(Ctx *c); /* HLE %s */\n' % (s, config.HLE[s]))
    with open(os.path.join(out, 'ftable.c'), 'w') as t:
        t.write('/* generated */\n#include "funcs.h"\nconst FuncEntry rec_ftable[] = {\n')
        allm = sorted(set(names) | set(config.HLE))
        for s in allm:
            t.write('  {0x%08X, f_%08X},\n' % (s, s))
        t.write('};\nconst int rec_ftable_count = %d;\n' % len(allm))
        for k, og in enumerate(ogood):
            t.write('static const FuncEntry ot%d[] = {\n' % k)
            for s in sorted(og): t.write('  {0x%08X, %s},\n' % (s, fname(k, s)))
            t.write('  {0xFFFFFFFF, 0}};\n')
        t.write('const FuncEntry *const rec_otables[] = {%s};\n' % ', '.join('ot%d' % k for k in range(len(ogood))))
        t.write('const int rec_otable_counts[] = {%s};\n' % ', '.join(str(len(og)) for og in ogood))
        t.write('const uint32_t rec_ovl_rom[] = {%s};\n' % ', '.join('0x%X' % o[0] for o in config.OVERLAYS))
        t.write('const uint32_t rec_ovl_lo = 0x%08X, rec_ovl_hi = 0x%08X;\nconst int rec_ovl_count = %d;\n' % (lo, hi, len(ogood)))
    with open(os.path.join(out, 'hletable.c'), 'w') as t:
        t.write('/* generated */\n#include "funcs.h"\n')
        hs = sorted(config.HLE)
        t.write('const uint32_t rec_hle_addrs[] = {%s};\n' % ', '.join('0x%08X' % a for a in hs))
        t.write('const RecFunc rec_hle_fns[] = {%s};\n' % ', '.join('f_%08X' % a for a in hs))
        t.write('const int rec_hle_count = %d;\n' % len(hs))
    jobs = [(None, s, mainv, good, mseeds) for s in names]
    for k, og in enumerate(ogood):
        jobs += [(k, s, ovv[k], og, ores[k][1]) for s in sorted(og)]
    per = 150
    nfiles = 0
    for n in range(0, len(jobs), per):
        nfiles += 1
        with open(os.path.join(out, 'f_%03d.c' % (n // per)), 'w') as fo:
            fo.write('/* generated by tools/rec.py */\n#include "funcs.h"\n\n')
            for seg, s, view, funcs, seeds in jobs[n:n + per]:
                try:
                    fo.write(Emitter(view, funcs[s], funcs, seeds, seg, good).gen() + '\n\n')
                except Exception as e:
                    print('emit error in %s: %s' % (fname(seg, s), e))
                    fo.write('void %s(Ctx *c) { REC_BAD(c, 0x%08X); }\n\n' % (fname(seg, s), s))
    with open(os.path.join(out, 'funcs.txt'), 'w') as fl:
        for seg, s, view, funcs, seeds in jobs:
            f = funcs[s]
            fl.write('%s %6X calls=%d %s\n' % (fname(seg, s), f.end - s, len(f.calls), 'tables=%d' % len(f.tables) if f.tables else ''))
    for fn in os.listdir(out):
        if fn.startswith('f_') and fn.endswith('.c') and fn[2:5].isdigit() and int(fn[2:5]) >= nfiles:
            os.remove(os.path.join(out, fn))


if __name__ == '__main__':
    main()
