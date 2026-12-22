/* Reference MIPS III interpreter (SC_INTERP=1): runs the original code from RDRAM over the same
 * HLE layer, to tell recompiler bugs from HLE bugs.  Slow, debug only. */
#include <stdio.h>
#include <stdlib.h>
#include "rec.h"
#include "plat.h"
#include "os.h"

extern const uint32_t rec_hle_addrs[]; extern const RecFunc rec_hle_fns[]; extern const int rec_hle_count;
int g_interp;
uint32_t g_watch_addr; static int g_watch_hits;
static __thread int g_deep;
void interp_run(Ctx *c, uint32_t entry);
uint8_t *rec_divert_map;
int rec_divert_shallow;
void interp_run_deep(Ctx *c, uint32_t entry) { if (rec_divert_shallow) { int d = g_deep; g_deep = 0; interp_run(c, entry); g_deep = d; return; } g_deep++; interp_run(c, entry); g_deep--; }
#define RETMAGIC 0x8FFFFFF0u

static RecFunc hle_of(uint32_t a) {
    for (int i = 0; i < rec_hle_count; i++) if (rec_hle_addrs[i] == a) return rec_hle_fns[i];
    return NULL;
}

static inline int64_t sx32(int64_t v) { return (int64_t)(int32_t)v; }

void interp_run(Ctx *c, uint32_t entry) {
    int64_t *r = c->r;
    uint32_t saved_ra = (uint32_t)r[31];
    r[31] = (int32_t)RETMAGIC;
    uint32_t pc = entry, npc = pc + 4;
    int64_t hi = c->hi, lo = c->lo;
    uint32_t call_target = 1;
    for (;;) {
        if (pc == RETMAGIC) break;
        RecFunc h = hle_of(pc);
        if (!h && !g_interp && !g_deep && pc == call_target) { extern RecFunc rec_lookup_pub(uint32_t); h = rec_lookup_pub(pc); }
        if (pc == call_target) call_target = 1;
        if (h) {
            c->hi = hi; c->lo = lo;
            int64_t keep[10]; uint32_t ret = (uint32_t)r[31];
            for (int k = 0; k < 8; k++) keep[k] = r[16 + k];
            keep[8] = r[29]; keep[9] = r[30];
            h(c);
            for (int k = 0; k < 8; k++) r[16 + k] = keep[k];
            r[29] = keep[8]; r[30] = keep[9];
            pc = ret; npc = pc + 4;
            continue;
        }
        if (g_irq_pending) rec_preempt(c, pc);
        uint32_t w = MEM_WU(pc);
        uint32_t op = w >> 26, rs = (w >> 21) & 31, rt = (w >> 16) & 31, rd = (w >> 11) & 31, sa = (w >> 6) & 31;
        int32_t imm = (int16_t)w; uint32_t uimm = w & 0xFFFF;
        uint32_t cur = pc; pc = npc; npc = pc + 4;
        uint32_t ea = (uint32_t)r[rs] + imm;
        if (g_watch_addr && op >= 40 && op <= 46 && ((ea ^ g_watch_addr) & ~3u) == 0 && g_watch_hits < 40) {
            g_watch_hits++;
            plat_log("watch: store op %d to %08X at pc %08X (ra %08X) value %08X vi %llu", op, ea, cur, (uint32_t)r[31], (uint32_t)r[rt], (unsigned long long)g_vi_count);
        }
        int64_t res; int wr = -1;
#define BR(cond) do { if (cond) npc = cur + 4 + (imm << 2); } while (0)
#define BRL(cond) do { if (cond) npc = cur + 4 + (imm << 2); else { pc = npc; npc = pc + 4; } } while (0)
        switch (op) {
        case 0: {
            uint32_t f = w & 63;
            switch (f) {
            case 0: res = sx32((uint32_t)r[rt] << sa); wr = rd; break;
            case 2: res = sx32((uint32_t)r[rt] >> sa); wr = rd; break;
            case 3: res = sx32((int32_t)r[rt] >> sa); wr = rd; break;
            case 4: res = sx32((uint32_t)r[rt] << (r[rs] & 31)); wr = rd; break;
            case 6: res = sx32((uint32_t)r[rt] >> (r[rs] & 31)); wr = rd; break;
            case 7: res = sx32((int32_t)r[rt] >> (r[rs] & 31)); wr = rd; break;
            case 8: npc = (uint32_t)r[rs]; break;
            case 9: { uint32_t t = (uint32_t)r[rs]; TRACE(t); call_target = t; r[rd] = (int32_t)(cur + 8); npc = t; break; }
            case 12: case 13: rec_trap(c, cur); break;
            case 15: break;
            case 16: res = hi; wr = rd; break;
            case 17: hi = r[rs]; break;
            case 18: res = lo; wr = rd; break;
            case 19: lo = r[rs]; break;
            case 20: res = (int64_t)((uint64_t)r[rt] << (r[rs] & 63)); wr = rd; break;
            case 22: res = (int64_t)((uint64_t)r[rt] >> (r[rs] & 63)); wr = rd; break;
            case 23: res = r[rt] >> (r[rs] & 63); wr = rd; break;
            case 24: { int64_t p = (int64_t)(int32_t)r[rs] * (int32_t)r[rt]; lo = sx32(p); hi = sx32(p >> 32); break; }
            case 25: { uint64_t p = (uint64_t)(uint32_t)r[rs] * (uint32_t)r[rt]; lo = sx32(p); hi = sx32(p >> 32); break; }
            case 26: { int32_t a = (int32_t)r[rs], b = (int32_t)r[rt];
                if (b == 0) { lo = a < 0 ? 1 : -1; hi = a; } else if (b == -1 && a == INT32_MIN) { lo = a; hi = 0; } else { lo = a / b; hi = a % b; } break; }
            case 27: { uint32_t a = (uint32_t)r[rs], b = (uint32_t)r[rt];
                if (b == 0) { lo = -1; hi = sx32(a); } else { lo = sx32(a / b); hi = sx32(a % b); } break; }
            case 28: rec_dmult(r[rs], r[rt], &hi, &lo, 1); break;
            case 29: rec_dmult(r[rs], r[rt], &hi, &lo, 0); break;
            case 30: { int64_t a = r[rs], b = r[rt]; if (b) { lo = a / b; hi = a % b; } break; }
            case 31: { uint64_t a = r[rs], b = r[rt]; if (b) { lo = a / b; hi = a % b; } break; }
            case 32: case 33: res = sx32((uint32_t)r[rs] + (uint32_t)r[rt]); wr = rd; break;
            case 34: case 35: res = sx32((uint32_t)r[rs] - (uint32_t)r[rt]); wr = rd; break;
            case 36: res = r[rs] & r[rt]; wr = rd; break;
            case 37: res = r[rs] | r[rt]; wr = rd; break;
            case 38: res = r[rs] ^ r[rt]; wr = rd; break;
            case 39: res = ~(r[rs] | r[rt]); wr = rd; break;
            case 42: res = r[rs] < r[rt]; wr = rd; break;
            case 43: res = (uint64_t)r[rs] < (uint64_t)r[rt]; wr = rd; break;
            case 44: case 45: res = r[rs] + r[rt]; wr = rd; break;
            case 46: case 47: res = r[rs] - r[rt]; wr = rd; break;
            case 56: res = (int64_t)((uint64_t)r[rt] << sa); wr = rd; break;
            case 58: res = (int64_t)((uint64_t)r[rt] >> sa); wr = rd; break;
            case 59: res = r[rt] >> sa; wr = rd; break;
            case 60: res = (int64_t)((uint64_t)r[rt] << (sa + 32)); wr = rd; break;
            case 62: res = (int64_t)((uint64_t)r[rt] >> (sa + 32)); wr = rd; break;
            case 63: res = r[rt] >> (sa + 32); wr = rd; break;
            default: if (f >= 48 && f <= 54) break; plat_fatal("interp: special %d at %08X", f, cur);
            }
            break;
        }
        case 1:
            switch (rt) {
            case 0: BR(r[rs] < 0); break;
            case 1: BR(r[rs] >= 0); break;
            case 2: BRL(r[rs] < 0); break;
            case 3: BRL(r[rs] >= 0); break;
            case 16: { int t = r[rs] < 0; r[31] = (int32_t)(cur + 8); BR(t); break; }
            case 17: { int t = r[rs] >= 0; r[31] = (int32_t)(cur + 8); BR(t); break; }
            default: plat_fatal("interp: regimm %d at %08X", rt, cur);
            }
            break;
        case 2: npc = (cur & 0xF0000000) | ((w & 0x3FFFFFF) << 2); break;
        case 3: TRACE((cur & 0xF0000000) | ((w & 0x3FFFFFF) << 2)); call_target = (cur & 0xF0000000) | ((w & 0x3FFFFFF) << 2); r[31] = (int32_t)(cur + 8); npc = (cur & 0xF0000000) | ((w & 0x3FFFFFF) << 2); break;
        case 4: BR(r[rs] == r[rt]); break;
        case 5: BR(r[rs] != r[rt]); break;
        case 6: BR(r[rs] <= 0); break;
        case 7: BR(r[rs] > 0); break;
        case 20: BRL(r[rs] == r[rt]); break;
        case 21: BRL(r[rs] != r[rt]); break;
        case 22: BRL(r[rs] <= 0); break;
        case 23: BRL(r[rs] > 0); break;
        case 8: case 9: res = sx32((uint32_t)r[rs] + imm); wr = rt; break;
        case 10: res = r[rs] < imm; wr = rt; break;
        case 11: res = (uint64_t)r[rs] < (uint64_t)(int64_t)imm; wr = rt; break;
        case 12: res = r[rs] & uimm; wr = rt; break;
        case 13: res = r[rs] | uimm; wr = rt; break;
        case 14: res = r[rs] ^ uimm; wr = rt; break;
        case 15: res = sx32(uimm << 16); wr = rt; break;
        case 24: case 25: res = r[rs] + imm; wr = rt; break;
        case 26: res = LDL(r[rt], ea); wr = rt; break;
        case 27: res = LDR(r[rt], ea); wr = rt; break;
        case 32: res = MEM_B(ea); wr = rt; break;
        case 33: res = MEM_H(ea); wr = rt; break;
        case 34: res = LWL(r[rt], ea); wr = rt; break;
        case 35: case 48: res = MEM_W(ea); wr = rt; break;
        case 36: res = MEM_BU(ea); wr = rt; break;
        case 37: res = MEM_HU(ea); wr = rt; break;
        case 38: res = LWR(r[rt], ea); wr = rt; break;
        case 39: res = (uint32_t)MEM_W(ea); wr = rt; break;
        case 40: MEM_B(ea) = (int8_t)r[rt]; break;
        case 41: MEM_H(ea) = (int16_t)r[rt]; break;
        case 42: SWL(r[rt], ea); break;
        case 43: MEM_W(ea) = (int32_t)r[rt]; break;
        case 44: SDL(r[rt], ea); break;
        case 45: SDR(r[rt], ea); break;
        case 46: SWR(r[rt], ea); break;
        case 47: break;
        case 56: MEM_W(ea) = (int32_t)r[rt]; res = 1; wr = rt; break;
        case 49: c->f[rt] = MEM_WU(ea); break;
        case 53: c->f[rt & ~1] = MEM_WU(ea + 4); c->f[rt | 1] = MEM_WU(ea); break;
        case 55: res = MEM_D(ea); wr = rt; break;
        case 57: MEM_WU(ea) = c->f[rt]; break;
        case 61: MEM_WU(ea + 4) = c->f[rt & ~1]; MEM_WU(ea) = c->f[rt | 1]; break;
        case 63: SET_D(ea, r[rt]); break;
        case 16: /* COP0 */
            if (rs == 0) { res = cop0_read(c, rd); wr = rt; }
            else if (rs == 4) cop0_write(c, rd, r[rt]);
            break;
        case 17: { /* COP1 */
            uint32_t fs = rd, ft = rt, fd = sa, fn = w & 63;
            if (rs == 0) { res = (int32_t)c->f[fs]; wr = rt; break; }
            if (rs == 1) { res = (int64_t)(((uint64_t)c->f[fs | 1] << 32) | c->f[fs & ~1]); wr = rt; break; }
            if (rs == 2) { res = CFC1(c, fs); wr = rt; break; }
            if (rs == 4) { c->f[fs] = (uint32_t)r[rt]; break; }
            if (rs == 5) { c->f[fs & ~1] = (uint32_t)r[rt]; c->f[fs | 1] = (uint32_t)((uint64_t)r[rt] >> 32); break; }
            if (rs == 6) { CTC1(c, fs, r[rt]); break; }
            if (rs == 8) {
                int t = (rt & 1) ? c->fcc : !c->fcc;
                if (rt & 2) BRL(t); else BR(t);
                break;
            }
            if (rs == 16) { /* S */
                float a = FS(fs), b = FS(ft);
                switch (fn) {
                case 0: FS(fd) = a + b; break; case 1: FS(fd) = a - b; break;
                case 2: FS(fd) = a * b; break; case 3: FS(fd) = a / b; break;
                case 4: FS(fd) = sqrtf(a); break; case 5: FS(fd) = fabsf(a); break;
                case 6: c->f[fd] = c->f[fs]; break; case 7: FS(fd) = -a; break;
                case 12: c->f[fd] = (uint32_t)ROUND_W(a); break;
                case 13: c->f[fd] = (uint32_t)TRUNC_W(a); break;
                case 14: c->f[fd] = (uint32_t)TRUNC_W(ceilf(a)); break;
                case 15: c->f[fd] = (uint32_t)TRUNC_W(floorf(a)); break;
                case 33: SETD(fd, (double)a); break;
                case 36: c->f[fd] = (uint32_t)CVT_W(c, a); break;
                default:
                    if (fn >= 48) { int cd = fn & 7; c->fcc = cd == 0 ? 0 : cd == 1 ? (a != a || b != b) : cd <= 3 ? a == b : cd <= 5 ? a < b : a <= b; }
                    else plat_fatal("interp: fpu.s %d at %08X", fn, cur);
                }
                break;
            }
            if (rs == 17) { /* D */
                double a = GETD(fs), b = GETD(ft);
                switch (fn) {
                case 0: SETD(fd, a + b); break; case 1: SETD(fd, a - b); break;
                case 2: SETD(fd, a * b); break; case 3: SETD(fd, a / b); break;
                case 4: SETD(fd, sqrt(a)); break; case 5: SETD(fd, fabs(a)); break;
                case 6: c->f[fd & ~1] = c->f[fs & ~1]; c->f[fd | 1] = c->f[fs | 1]; break;
                case 7: SETD(fd, -a); break;
                case 12: c->f[fd] = (uint32_t)ROUND_WD(a); break;
                case 13: c->f[fd] = (uint32_t)TRUNC_WD(a); break;
                case 14: c->f[fd] = (uint32_t)TRUNC_WD(ceil(a)); break;
                case 15: c->f[fd] = (uint32_t)TRUNC_WD(floor(a)); break;
                case 32: FS(fd) = (float)a; break;
                case 36: c->f[fd] = (uint32_t)CVT_WD(c, a); break;
                default:
                    if (fn >= 48) { int cd = fn & 7; c->fcc = cd == 0 ? 0 : cd == 1 ? (a != a || b != b) : cd <= 3 ? a == b : cd <= 5 ? a < b : a <= b; }
                    else plat_fatal("interp: fpu.d %d at %08X", fn, cur);
                }
                break;
            }
            if (rs == 20) { /* W */
                if (fn == 32) { FS(fd) = (float)(int32_t)c->f[fs]; break; }
                if (fn == 33) { SETD(fd, (double)(int32_t)c->f[fs]); break; }
            }
            plat_fatal("interp: cop1 rs %d fn %d at %08X", rs, fn, cur);
            break;
        }
        default: plat_fatal("interp: opcode %d at %08X (word %08X)", op, cur, w);
        }
        if (wr > 0) r[wr] = res;
    }
    c->hi = hi; c->lo = lo;
    r[31] = (int32_t)saved_ra;
}
