"""MIPS III (VR4300) decoder for the StarCraft 64 recompiler.

decode(word, pc) -> Ins with fields:
  op    mnemonic (lower case, e.g. 'addiu', 'lw', 'add.s', 'bc1t')
  rs rt rd sa fs ft fd   register numbers
  imm   sign-extended 16-bit immediate (uimm = zero-extended)
  target  absolute target for j/jal and branches
  kind  'branch' | 'jump' | 'jr' | 'jalr' | 'load' | 'store' | 'alu' | 'fpu' | 'cop0' | 'other' | 'invalid'
  likely  True for branch-likely
  link    True for jal/jalr/bltzal...
"""
import struct

REG = ['zero', 'at', 'v0', 'v1', 'a0', 'a1', 'a2', 'a3', 't0', 't1', 't2', 't3', 't4', 't5', 't6', 't7',
       's0', 's1', 's2', 's3', 's4', 's5', 's6', 's7', 't8', 't9', 'k0', 'k1', 'gp', 'sp', 'fp', 'ra']


class Ins:
    __slots__ = ('word', 'pc', 'op', 'rs', 'rt', 'rd', 'sa', 'fs', 'ft', 'fd', 'imm', 'uimm', 'target',
                 'kind', 'likely', 'link', 'fmt', 'cond', 'is64')

    def __init__(self, word, pc):
        self.word = word; self.pc = pc
        self.rs = (word >> 21) & 31; self.rt = (word >> 16) & 31; self.rd = (word >> 11) & 31
        self.sa = (word >> 6) & 31
        self.ft = self.rt; self.fs = self.rd; self.fd = self.sa
        self.uimm = word & 0xFFFF
        self.imm = self.uimm - 0x10000 if self.uimm & 0x8000 else self.uimm
        self.target = None; self.kind = 'alu'; self.likely = False; self.link = False
        self.fmt = None; self.cond = None; self.is64 = False; self.op = None

    def __repr__(self):
        return '%08X: %s' % (self.pc, self.text())

    def text(self):
        R = REG; o = self.op; k = self.kind
        if o is None or k == 'invalid':
            return '.word 0x%08X' % self.word
        if o == 'nop':
            return 'nop'
        if k in ('load', 'store'):
            if o in ('lwc1', 'ldc1', 'swc1', 'sdc1'):
                return '%s $f%d, %d(%s)' % (o, self.rt, self.imm, R[self.rs])
            if o == 'cache':
                return 'cache 0x%x, %d(%s)' % (self.rt, self.imm, R[self.rs])
            return '%s %s, %d(%s)' % (o, R[self.rt], self.imm, R[self.rs])
        if k == 'branch':
            regs = []
            if o.startswith('bc1'):
                return '%s 0x%08X' % (o, self.target)
            regs.append(R[self.rs])
            if o in ('beq', 'bne', 'beql', 'bnel'):
                regs.append(R[self.rt])
            return '%s %s, 0x%08X' % (o, ', '.join(regs), self.target)
        if k == 'jump':
            return '%s 0x%08X' % (o, self.target)
        if k == 'jr':
            return 'jr %s' % R[self.rs]
        if k == 'jalr':
            return 'jalr %s, %s' % (R[self.rd], R[self.rs])
        if o in ('lui',):
            return 'lui %s, 0x%04X' % (R[self.rt], self.uimm)
        if o in ('addi', 'addiu', 'slti', 'sltiu', 'daddi', 'daddiu'):
            return '%s %s, %s, %d' % (o, R[self.rt], R[self.rs], self.imm)
        if o in ('andi', 'ori', 'xori'):
            return '%s %s, %s, 0x%X' % (o, R[self.rt], R[self.rs], self.uimm)
        if o in ('sll', 'srl', 'sra', 'dsll', 'dsrl', 'dsra', 'dsll32', 'dsrl32', 'dsra32'):
            return '%s %s, %s, %d' % (o, R[self.rd], R[self.rt], self.sa)
        if o in ('sllv', 'srlv', 'srav', 'dsllv', 'dsrlv', 'dsrav'):
            return '%s %s, %s, %s' % (o, R[self.rd], R[self.rt], R[self.rs])
        if o in ('mult', 'multu', 'div', 'divu', 'dmult', 'dmultu', 'ddiv', 'ddivu'):
            return '%s %s, %s' % (o, R[self.rs], R[self.rt])
        if o in ('mfhi', 'mflo'):
            return '%s %s' % (o, R[self.rd])
        if o in ('mthi', 'mtlo'):
            return '%s %s' % (o, R[self.rs])
        if o in ('mfc0', 'mtc0', 'dmfc0', 'dmtc0'):
            return '%s %s, $%d' % (o, R[self.rt], self.rd)
        if o in ('mfc1', 'mtc1', 'dmfc1', 'dmtc1', 'cfc1', 'ctc1'):
            return '%s %s, $f%d' % (o, R[self.rt], self.fs)
        if k == 'fpu':
            if o.startswith('c.'):
                return '%s $f%d, $f%d' % (o, self.fs, self.ft)
            if self.fmt_unary():
                return '%s $f%d, $f%d' % (o, self.fd, self.fs)
            return '%s $f%d, $f%d, $f%d' % (o, self.fd, self.fs, self.ft)
        if k in ('other', 'cop0'):
            return o
        return '%s %s, %s, %s' % (o, R[self.rd], R[self.rs], R[self.rt])

    def fmt_unary(self):
        b = self.op.split('.')[0]
        return b in ('sqrt', 'abs', 'mov', 'neg', 'round', 'trunc', 'ceil', 'floor', 'cvt')


SPECIAL = {0: 'sll', 2: 'srl', 3: 'sra', 4: 'sllv', 6: 'srlv', 7: 'srav', 8: 'jr', 9: 'jalr', 12: 'syscall',
           13: 'break', 15: 'sync', 16: 'mfhi', 17: 'mthi', 18: 'mflo', 19: 'mtlo', 20: 'dsllv', 22: 'dsrlv',
           23: 'dsrav', 24: 'mult', 25: 'multu', 26: 'div', 27: 'divu', 28: 'dmult', 29: 'dmultu', 30: 'ddiv',
           31: 'ddivu', 32: 'add', 33: 'addu', 34: 'sub', 35: 'subu', 36: 'and', 37: 'or', 38: 'xor', 39: 'nor',
           42: 'slt', 43: 'sltu', 44: 'dadd', 45: 'daddu', 46: 'dsub', 47: 'dsubu', 48: 'tge', 49: 'tgeu',
           50: 'tlt', 51: 'tltu', 52: 'teq', 54: 'tne', 56: 'dsll', 58: 'dsrl', 59: 'dsra', 60: 'dsll32',
           62: 'dsrl32', 63: 'dsra32'}
REGIMM = {0: 'bltz', 1: 'bgez', 2: 'bltzl', 3: 'bgezl', 8: 'tgei', 9: 'tgeiu', 10: 'tlti', 11: 'tltiu',
          12: 'teqi', 14: 'tnei', 16: 'bltzal', 17: 'bgezal', 18: 'bltzall', 19: 'bgezall'}
PRIMARY = {2: 'j', 3: 'jal', 4: 'beq', 5: 'bne', 6: 'blez', 7: 'bgtz', 8: 'addi', 9: 'addiu', 10: 'slti',
           11: 'sltiu', 12: 'andi', 13: 'ori', 14: 'xori', 15: 'lui', 20: 'beql', 21: 'bnel', 22: 'blezl',
           23: 'bgtzl', 24: 'daddi', 25: 'daddiu', 26: 'ldl', 27: 'ldr', 32: 'lb', 33: 'lh', 34: 'lwl', 35: 'lw',
           36: 'lbu', 37: 'lhu', 38: 'lwr', 39: 'lwu', 40: 'sb', 41: 'sh', 42: 'swl', 43: 'sw', 44: 'sdl',
           45: 'sdr', 46: 'swr', 47: 'cache', 48: 'll', 49: 'lwc1', 52: 'lld', 53: 'ldc1', 55: 'ld', 56: 'sc',
           57: 'swc1', 60: 'scd', 61: 'sdc1', 63: 'sd'}
LOADS = {'ldl', 'ldr', 'lb', 'lh', 'lwl', 'lw', 'lbu', 'lhu', 'lwr', 'lwu', 'll', 'lwc1', 'lld', 'ldc1', 'ld'}
STORES = {'sb', 'sh', 'swl', 'sw', 'sdl', 'sdr', 'swr', 'sc', 'swc1', 'scd', 'sdc1', 'sd'}
OPS64 = {'dsllv', 'dsrlv', 'dsrav', 'dmult', 'dmultu', 'ddiv', 'ddivu', 'dadd', 'daddu', 'dsub', 'dsubu',
         'dsll', 'dsrl', 'dsra', 'dsll32', 'dsrl32', 'dsra32', 'daddi', 'daddiu', 'ldl', 'ldr', 'sdl', 'sdr',
         'ld', 'sd', 'lld', 'scd', 'dmfc1', 'dmtc1', 'dmfc0', 'dmtc0', 'lwu'}
FPU_OPS = {0: 'add', 1: 'sub', 2: 'mul', 3: 'div', 4: 'sqrt', 5: 'abs', 6: 'mov', 7: 'neg', 8: 'round.l',
           9: 'trunc.l', 10: 'ceil.l', 11: 'floor.l', 12: 'round.w', 13: 'trunc.w', 14: 'ceil.w', 15: 'floor.w',
           32: 'cvt.s', 33: 'cvt.d', 36: 'cvt.w', 37: 'cvt.l'}
FCOND = ['f', 'un', 'eq', 'ueq', 'olt', 'ult', 'ole', 'ule', 'sf', 'ngle', 'seq', 'ngl', 'lt', 'nge', 'le', 'ngt']
FMT = {16: 's', 17: 'd', 20: 'w', 21: 'l'}


def decode(word, pc):
    i = Ins(word, pc)
    opc = word >> 26
    if word == 0:
        i.op = 'nop'; i.kind = 'other'; return i
    if opc == 0:
        f = word & 63
        op = SPECIAL.get(f)
        if op is None:
            i.kind = 'invalid'; return i
        i.op = op
        if op == 'jr':
            i.kind = 'jr'
        elif op == 'jalr':
            i.kind = 'jalr'; i.link = True
        elif op in ('syscall', 'break', 'sync'):
            i.kind = 'other'
        elif op.startswith('t'):
            i.kind = 'other'
    elif opc == 1:
        op = REGIMM.get(i.rt)
        if op is None:
            i.kind = 'invalid'; return i
        i.op = op
        if op.startswith('b'):
            i.kind = 'branch'; i.target = (pc + 4 + (i.imm << 2)) & 0xFFFFFFFF
            i.likely = op.endswith('l') and op not in ('bltzal', 'bgezal')
            i.link = 'al' in op
        else:
            i.kind = 'other'
    elif opc in (2, 3):
        i.op = PRIMARY[opc]; i.kind = 'jump'
        i.target = ((pc + 4) & 0xF0000000) | ((word & 0x3FFFFFF) << 2)
        i.link = opc == 3
    elif opc == 16:  # COP0
        sub = i.rs
        if sub == 0: i.op = 'mfc0'
        elif sub == 1: i.op = 'dmfc0'
        elif sub == 4: i.op = 'mtc0'
        elif sub == 5: i.op = 'dmtc0'
        elif sub == 16:
            f = word & 63
            i.op = {1: 'tlbr', 2: 'tlbwi', 6: 'tlbwr', 8: 'tlbp', 24: 'eret'}.get(f)
            if i.op is None:
                i.kind = 'invalid'; return i
        else:
            i.kind = 'invalid'; return i
        i.kind = 'cop0'
    elif opc == 17:  # COP1
        sub = i.rs
        if sub in (0, 1, 2, 4, 5, 6):
            i.op = {0: 'mfc1', 1: 'dmfc1', 2: 'cfc1', 4: 'mtc1', 5: 'dmtc1', 6: 'ctc1'}[sub]
            i.kind = 'alu'
        elif sub == 8:
            nd = (word >> 17) & 1; tf = (word >> 16) & 1
            i.op = 'bc1' + ('t' if tf else 'f') + ('l' if nd else '')
            i.kind = 'branch'; i.likely = bool(nd)
            i.target = (pc + 4 + (i.imm << 2)) & 0xFFFFFFFF
        elif sub in FMT:
            fm = FMT[sub]; f = word & 63
            if f >= 48:
                i.op = 'c.%s.%s' % (FCOND[f & 15], fm); i.cond = f & 15
            else:
                b = FPU_OPS.get(f)
                if b is None:
                    i.kind = 'invalid'; return i
                i.op = '%s.%s' % (b, fm)
            i.fmt = fm; i.kind = 'fpu'
        else:
            i.kind = 'invalid'; return i
    elif opc in PRIMARY:
        op = PRIMARY[opc]; i.op = op
        if op in ('beq', 'bne', 'blez', 'bgtz', 'beql', 'bnel', 'blezl', 'bgtzl'):
            i.kind = 'branch'; i.likely = op.endswith('l') and op != 'bnel' or op == 'bnel'
            i.likely = op in ('beql', 'bnel', 'blezl', 'bgtzl')
            i.target = (pc + 4 + (i.imm << 2)) & 0xFFFFFFFF
        elif op in LOADS:
            i.kind = 'load'
        elif op in STORES:
            i.kind = 'store'
        elif op == 'cache':
            i.kind = 'other'
    else:
        i.kind = 'invalid'; return i
    i.is64 = i.op in OPS64 or (i.kind == 'fpu' and i.fmt == 'l')
    if i.op == 'sll' and word == 0:
        i.op = 'nop'
    return i


def words(data, off, n):
    return struct.unpack('>%dI' % n, data[off:off + 4 * n])
