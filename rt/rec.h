/* Runtime interface for recompiled StarCraft 64 code (tools/rec.py output). */
#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>

typedef struct Ctx {
    int64_t r[32];
    int64_t hi, lo;
    uint32_t f[32];          /* FPU registers, FR=0: doubles in even/odd pairs (odd = high word) */
    uint32_t fcr31;
    int fcc;                 /* FP condition bit */
    struct NThread *thr;
} Ctx;

typedef void (*RecFunc)(Ctx *);
typedef struct { uint32_t addr; RecFunc fn; } FuncEntry;
extern const FuncEntry rec_ftable[];
extern const int rec_ftable_count;

/* RDRAM: 8 MB, stored as native-endian 32-bit words (byte address a lives at a^3). */
extern uint8_t *rdram;
#define RDMASK 0x7FFFFFu
#define MEM_W(a)  (*(int32_t  *)(rdram + ((uint32_t)(a) & RDMASK)))
#define MEM_WU(a) (*(uint32_t *)(rdram + ((uint32_t)(a) & RDMASK)))
#define MEM_H(a)  (*(int16_t  *)(rdram + (((uint32_t)(a) ^ 2) & RDMASK)))
#define MEM_HU(a) (*(uint16_t *)(rdram + (((uint32_t)(a) ^ 2) & RDMASK)))
#define MEM_B(a)  (*(int8_t   *)(rdram + (((uint32_t)(a) ^ 3) & RDMASK)))
#define MEM_BU(a) (*(uint8_t  *)(rdram + (((uint32_t)(a) ^ 3) & RDMASK)))

static inline int64_t MEM_D(uint32_t a) {
    return (int64_t)(((uint64_t)MEM_WU(a) << 32) | MEM_WU(a + 4));
}
#define SET_D(a, v) do { uint64_t _v = (uint64_t)(v); MEM_WU(a) = (uint32_t)(_v >> 32); MEM_WU((a) + 4) = (uint32_t)_v; } while (0)

static inline int32_t LWL(int64_t rt, uint32_t a) {
    uint32_t w = MEM_WU(a & ~3u); int s = (a & 3) * 8;
    return (int32_t)(s ? (((uint32_t)rt & ((1u << s) - 1)) | (w << s)) : w);
}
static inline int32_t LWR(int64_t rt, uint32_t a) {
    uint32_t w = MEM_WU(a & ~3u); int s = (3 - (a & 3)) * 8;
    return (int32_t)(s ? (((uint32_t)rt & ~(0xFFFFFFFFu >> s)) | (w >> s)) : w);
}
#define SWL(rt, a) do { uint32_t _a = (a); int _s = (_a & 3) * 8; uint32_t _m = 0xFFFFFFFFu >> _s; \
    MEM_WU(_a & ~3u) = (MEM_WU(_a & ~3u) & ~_m) | ((uint32_t)(rt) >> _s); } while (0)
#define SWR(rt, a) do { uint32_t _a = (a); int _s = (3 - (_a & 3)) * 8; uint32_t _m = 0xFFFFFFFFu << _s; \
    MEM_WU(_a & ~3u) = (MEM_WU(_a & ~3u) & ~_m) | ((uint32_t)(rt) << _s); } while (0)
static inline int64_t LDL(int64_t rt, uint32_t a) {
    uint64_t w = (uint64_t)MEM_D(a & ~7u); int s = (a & 7) * 8;
    return (int64_t)(s ? (((uint64_t)rt & ((1ull << s) - 1)) | (w << s)) : w);
}
static inline int64_t LDR(int64_t rt, uint32_t a) {
    uint64_t w = (uint64_t)MEM_D(a & ~7u); int s = (7 - (a & 7)) * 8;
    return (int64_t)(s ? (((uint64_t)rt & ~(~0ull >> s)) | (w >> s)) : w);
}
#define SDL(rt, a) do { uint32_t _a = (a); int _s = (_a & 7) * 8; uint64_t _m = ~0ull >> _s; \
    uint64_t _w = (uint64_t)MEM_D(_a & ~7u); SET_D(_a & ~7u, (_w & ~_m) | ((uint64_t)(rt) >> _s)); } while (0)
#define SDR(rt, a) do { uint32_t _a = (a); int _s = (7 - (_a & 7)) * 8; uint64_t _m = ~0ull << _s; \
    uint64_t _w = (uint64_t)MEM_D(_a & ~7u); SET_D(_a & ~7u, (_w & ~_m) | ((uint64_t)(rt) << _s)); } while (0)

/* multiply / divide: hi, lo are locals of the function's register width */
#define MULT(a, b, hi, lo) do { int64_t _p = (int64_t)(int32_t)(a) * (int32_t)(b); lo = (int32_t)_p; hi = (int32_t)(_p >> 32); } while (0)
#define MULTU(a, b, hi, lo) do { uint64_t _p = (uint64_t)(uint32_t)(a) * (uint32_t)(b); lo = (int32_t)_p; hi = (int32_t)(_p >> 32); } while (0)
#define DIV(a, b, hi, lo) do { int32_t _a = (int32_t)(a), _b = (int32_t)(b); \
    if (_b == 0) { lo = _a < 0 ? 1 : -1; hi = _a; } else if (_b == -1 && _a == INT32_MIN) { lo = _a; hi = 0; } \
    else { lo = _a / _b; hi = _a % _b; } } while (0)
#define DIVU(a, b, hi, lo) do { uint32_t _a = (uint32_t)(a), _b = (uint32_t)(b); \
    if (_b == 0) { lo = -1; hi = (int32_t)_a; } else { lo = (int32_t)(_a / _b); hi = (int32_t)(_a % _b); } } while (0)
#define DMULT(a, b, hi, lo) rec_dmult((int64_t)(a), (int64_t)(b), &hi, &lo, 1)
#define DMULTU(a, b, hi, lo) rec_dmult((int64_t)(a), (int64_t)(b), &hi, &lo, 0)
#define DDIV(a, b, hi, lo) do { int64_t _a = (a), _b = (b); \
    if (_b == 0) { lo = _a < 0 ? 1 : -1; hi = _a; } else if (_b == -1 && _a == INT64_MIN) { lo = _a; hi = 0; } \
    else { lo = _a / _b; hi = _a % _b; } } while (0)
#define DDIVU(a, b, hi, lo) do { uint64_t _a = (uint64_t)(a), _b = (uint64_t)(b); \
    if (_b == 0) { lo = -1; hi = (int64_t)_a; } else { lo = (int64_t)(_a / _b); hi = (int64_t)(_a % _b); } } while (0)
void rec_dmult(int64_t a, int64_t b, int64_t *hi, int64_t *lo, int sgn);

/* FPU */
#define FS(n) (*(float *)&c->f[n])
static inline double rec_getd(Ctx *c, int n) {
    uint64_t v = ((uint64_t)c->f[n | 1] << 32) | c->f[n & ~1]; double d; memcpy(&d, &v, 8); return d;
}
static inline void rec_setd(Ctx *c, int n, double d) {
    uint64_t v; memcpy(&v, &d, 8); c->f[n & ~1] = (uint32_t)v; c->f[n | 1] = (uint32_t)(v >> 32);
}
#define GETD(n) rec_getd(c, n)
#define SETD(n, v) rec_setd(c, n, (v))
#define GETL(n) ((int64_t)(((uint64_t)c->f[(n) | 1] << 32) | c->f[(n) & ~1]))
static inline int32_t rec_trunc_w(double x) {
    if (x != x) return 0x7FFFFFFF;
    if (x >= 2147483648.0 || x < -2147483648.0) return 0x7FFFFFFF;
    return (int32_t)x;
}
#define TRUNC_W(x) rec_trunc_w((double)(x))
#define TRUNC_WD(x) rec_trunc_w(x)
#define ROUND_W(x) rec_trunc_w(nearbyint((double)(x)))
#define ROUND_WD(x) rec_trunc_w(nearbyint(x))
int32_t rec_cvt_w(Ctx *c, double x);
#define CVT_W(c, x) rec_cvt_w(c, (double)(x))
#define CVT_WD(c, x) rec_cvt_w(c, (x))
#define CFC1(c, n) ((n) == 31 ? (int32_t)(((c)->fcr31 & ~0x800000u) | ((c)->fcc ? 0x800000u : 0)) : ((n) == 0 ? 0xA00 : 0))
#define CTC1(c, n, v) do { if ((n) == 31) { (c)->fcr31 = (uint32_t)(v); (c)->fcc = ((uint32_t)(v) >> 23) & 1; } } while (0)

/* control */
extern volatile int g_irq_pending;
void rec_call_ind(Ctx *c, uint32_t addr);
void rec_preempt(Ctx *c, uint32_t pc);
void rec_idle(Ctx *c);
void rec_bad(Ctx *c, uint32_t addr);
void rec_badjump(Ctx *c, uint32_t pc, uint32_t addr);
void rec_trap(Ctx *c, uint32_t pc);
int32_t cop0_read(Ctx *c, int n);
void cop0_write(Ctx *c, int n, int64_t v);
#define REC_CALL_IND(c, a) rec_call_ind(c, (uint32_t)(a))
#define REC_BAD(c, a) rec_bad(c, a)
#define REC_BADJUMP(c, pc, a) rec_badjump(c, pc, a)
#define REC_TRAP(c, pc) rec_trap(c, pc)
#define REC_IDLE(c) rec_idle(c)
#define PREEMPT(c, pc) do { if (g_irq_pending) rec_preempt(c, pc); } while (0)

#ifdef REC_TRACE
extern volatile uint32_t rec_trace_ring[256]; extern volatile unsigned rec_trace_pos;
extern uint32_t rec_hits[0x60000]; void rec_seq_log(uint32_t a); extern uint32_t rec_break_addr; void rec_break_hit(uint32_t a);
extern int rec_slow; void rec_slow_spin(void);
#define TRACE(a) (rec_slow ? rec_slow_spin() : (void)0, rec_trace_ring[rec_trace_pos++ & 255] = (a), rec_hits[(((a) - 0x80000000u) >> 2) % 0x60000]++, rec_seq_log(a), (a) == rec_break_addr ? rec_break_hit(a) : (void)0)
#else
#define TRACE(a) ((void)0)
#endif
extern uint32_t rec_ind_pc;
#define REC_CALL_INDP(c, a, pc) (rec_ind_pc = (pc), rec_call_ind(c, (uint32_t)(a)))
void snap_pre(Ctx *c, uint32_t f);
void snap_post(Ctx *c, uint32_t f);

#ifdef REC_TRACE
extern uint8_t *rec_divert_map; void interp_run_deep(Ctx *c, uint32_t entry);
void rec_argtrace(Ctx *c, uint32_t a); extern uint32_t rec_arg_addr;
#define REC_ENTRY(c, a) do { if ((a) == rec_arg_addr) rec_argtrace(c, a); if (rec_divert_map && rec_divert_map[((a) >> 2) & 0x7FFFF]) { interp_run_deep(c, a); return; } TRACE(a); } while (0)
#else
#define REC_ENTRY(c, a) ((void)0)
#endif

/* emulated N64 CPU time: instructions executed (block granularity) */
extern uint32_t rec_cycles;
#define CYC(n) (rec_cycles += (n))
