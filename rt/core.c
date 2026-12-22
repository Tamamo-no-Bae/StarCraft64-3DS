/* Recompiler support: indirect calls, HLE memcpy/memset, arithmetic helpers, traps. */
#include <stdio.h>
#include <stdlib.h>
#include "rec.h"
#include "plat.h"
#include "os.h"

uint32_t rec_ind_pc;
int g_cur_tid;
uint32_t rec_cycles;
extern const FuncEntry *const rec_otables[]; extern const int rec_otable_counts[];
extern const uint32_t rec_ovl_rom[]; extern const uint32_t rec_ovl_lo, rec_ovl_hi; extern const int rec_ovl_count;
int g_cur_ovl = -1;

static RecFunc bsearch_fn(const FuncEntry *t, int n, uint32_t addr) {
    int lo = 0, hi = n - 1;
    while (lo <= hi) {
        int m = (lo + hi) >> 1;
        uint32_t a = t[m].addr;
        if (a == addr) return t[m].fn;
        if (a < addr) lo = m + 1; else hi = m - 1;
    }
    return NULL;
}

/* called by the PI DMA HLE: track which overlay is in memory */
void rec_note_dma(uint32_t dram, uint32_t romoff, uint32_t len) {
    if ((dram | 0x80000000u) != rec_ovl_lo) return;
    for (int k = 0; k < rec_ovl_count; k++)
        if (rec_ovl_rom[k] == romoff) { g_cur_ovl = k;
#ifdef REC_TRACE
            rec_seq_log(0xEEEE0000u | k);
#endif
 plat_log("overlay %d loaded (rom %X len %X)", k, romoff, len); return; }
    plat_log("unknown DMA to overlay area from rom %X", romoff);
}

static RecFunc lookup(uint32_t addr) {
    if (addr >= rec_ovl_lo && addr < rec_ovl_hi) {
        if (g_cur_ovl < 0) return NULL;
        return bsearch_fn(rec_otables[g_cur_ovl], rec_otable_counts[g_cur_ovl], addr);
    }
    return bsearch_fn(rec_ftable, rec_ftable_count, addr);
}

RecFunc rec_lookup_pub(uint32_t a) { return lookup(a); }
extern int g_interp; void interp_run(Ctx *c, uint32_t entry);
void rec_call_ind(Ctx *c, uint32_t addr) {
    if (g_interp) { interp_run(c, addr); return; }
    RecFunc f = lookup(addr);
    if (!f) {
        if (addr >= 0x80000400 && addr < 0x80800000 && (addr & 3) == 0) {
            static uint32_t warned[64]; static int nw; int seen = 0;
            for (int i = 0; i < nw; i++) if (warned[i] == addr) seen = 1;
            if (!seen && nw < 64) { warned[nw++] = addr; plat_log("no recompiled function at %08X (from %08X, ovl %d): interpreting", addr, rec_ind_pc, g_cur_ovl); }
            interp_run(c, addr);
            return;
        }
        plat_fatal("indirect call to bad address %08X (from %08X)", addr, rec_ind_pc);
    }
    f(c);
}

void rec_bad(Ctx *c, uint32_t addr) { plat_fatal("call to bad function %08X (ra %08X)", addr, (uint32_t)c->r[31]); }
void rec_badjump(Ctx *c, uint32_t pc, uint32_t addr) { (void)c; plat_fatal("jump table at %08X: unknown target %08X", pc, addr); }
void rec_trap(Ctx *c, uint32_t pc) {
    plat_log("trap/break at %08X (ra %08X a0 %08X)", pc, (uint32_t)c->r[31], (uint32_t)c->r[4]);
}
int32_t cop0_read(Ctx *c, int n) {
    (void)c;
    if (n == 12) return 0x20000000 | 0xFF01;
    if (n == 9) { extern void f_8009B6C0(Ctx *); Ctx t; f_8009B6C0(&t); return (int32_t)t.r[2]; }
    return 0;
}
void cop0_write(Ctx *c, int n, int64_t v) { (void)c; (void)n; (void)v; }

void rec_dmult(int64_t a, int64_t b, int64_t *hi, int64_t *lo, int sgn) {
    uint64_t ua = (uint64_t)a, ub = (uint64_t)b; int neg = 0;
    if (sgn) {
        if (a < 0) { ua = (uint64_t)(-a); neg ^= 1; }
        if (b < 0) { ub = (uint64_t)(-b); neg ^= 1; }
    }
    uint64_t a0 = (uint32_t)ua, a1 = ua >> 32, b0 = (uint32_t)ub, b1 = ub >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    uint64_t l = (mid << 32) | (uint32_t)p00;
    uint64_t h = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    if (neg) { l = ~l + 1; h = ~h + (l == 0); }
    *lo = (int64_t)l; *hi = (int64_t)h;
}

int32_t rec_cvt_w(Ctx *c, double x) {
    switch (c->fcr31 & 3) {
    case 0: return rec_trunc_w(nearbyint(x));
    case 1: return rec_trunc_w(x);
    case 2: return rec_trunc_w(ceil(x));
    default: return rec_trunc_w(floor(x));
    }
}

/* memcpy(dst, src, n) -> dst */
void f_80091300(Ctx *c) {
    uint32_t d = (uint32_t)c->r[4], s = (uint32_t)c->r[5], n = (uint32_t)c->r[6];
    c->r[2] = c->r[4];
    if ((int32_t)n <= 0) return;
    if (((d ^ s) & 3) == 0) {
        while (n && (d & 3)) { MEM_BU(d) = MEM_BU(s); d++; s++; n--; }
        while (n >= 4 && ((d & RDMASK) + 4 <= RDMASK + 1)) { MEM_WU(d) = MEM_WU(s); d += 4; s += 4; n -= 4; }
    }
    while (n) { MEM_BU(d) = MEM_BU(s); d++; s++; n--; }
}
/* memset(dst, c, n) */
void f_80091400(Ctx *c) {
    uint32_t d = (uint32_t)c->r[4], n = (uint32_t)c->r[6];
    uint8_t v = (uint8_t)c->r[5];
    c->r[2] = c->r[4];
    if ((int32_t)n <= 0) return;
    while (n && (d & 3)) { MEM_BU(d) = v; d++; n--; }
    uint32_t w = v * 0x01010101u;
    while (n >= 4) { MEM_WU(d) = w; d += 4; n -= 4; }
    while (n) { MEM_BU(d) = v; d++; n--; }
}

#ifdef REC_TRACE
volatile uint32_t rec_trace_ring[256]; volatile unsigned rec_trace_pos;
uint32_t rec_hits[0x60000];
int rec_slow;
uint32_t rec_break_addr;
uint32_t rec_arg_addr;
void rec_trace_dump(void);
void rec_argtrace(Ctx *c, uint32_t a) { static int n;
    { static long v = -2; if (v == -2) { const char *e = getenv("SC_ARGVAL"); v = e ? strtol(e, NULL, 16) : -1; }
      if (v >= 0 && (uint32_t)c->r[5] == (uint32_t)v) rec_trace_dump(); }
    { static int dn = -2; if (dn == -2) dn = getenv("SC_ARGDUMPN") ? atoi(getenv("SC_ARGDUMPN")) : -1; if (n == dn || n == dn - 1 || n == dn + 1) rec_trace_dump(); }
    { static int lim = -1; if (lim < 0) lim = getenv("SC_ARGN") ? atoi(getenv("SC_ARGN")) : 400;
    if (n++ < lim) plat_log("call %08X a0 %08X a1 %08X a2 %08X a3 %08X prev %08X %08X t %d f %08X ra %08X (vi %llu ovl %d) pos %X next %02X%02X%02X%02X", a, (uint32_t)c->r[4], (uint32_t)c->r[5], (uint32_t)c->r[6], (uint32_t)c->r[7], rec_trace_ring[(rec_trace_pos - 1) & 255], rec_trace_ring[(rec_trace_pos - 2) & 255], ((uint32_t)c->r[4] >> 24) == 0x80 ? MEM_HU((uint32_t)c->r[4] + 100) : -1, ((uint32_t)c->r[4] >> 24) == 0x80 ? MEM_WU((uint32_t)c->r[4] + 216) : 0, (uint32_t)c->r[31], (unsigned long long)g_vi_count, g_cur_ovl, MEM_WU(0x800AFBB4), MEM_BU(MEM_WU(0x800AFBA8) + MEM_WU(0x800AFBB4)), MEM_BU(MEM_WU(0x800AFBA8) + MEM_WU(0x800AFBB4) + 1), MEM_BU(MEM_WU(0x800AFBA8) + MEM_WU(0x800AFBB4) + 2), MEM_BU(MEM_WU(0x800AFBA8) + MEM_WU(0x800AFBB4) + 3)); } }
void rec_trace_dump(void);
void rec_break_hit(uint32_t a) { static int n; if (n++ < 12) { plat_log("break %08X (vi %llu)", a, (unsigned long long)g_vi_count); rec_trace_dump(); } }
void rec_slow_spin(void) { static unsigned n; if ((++n & 15) == 0) { uint64_t e = plat_time_us() + rec_slow; while (plat_time_us() < e); } }
#define SEQN (1 << 20)
static uint32_t seqbuf[SEQN]; static uint8_t seqtid[SEQN]; static unsigned seqn;
void rec_seq_log(uint32_t a) { seqtid[seqn & (SEQN - 1)] = (uint8_t)g_cur_tid; seqbuf[seqn & (SEQN - 1)] = a; seqn++; }
void rec_seq_dump(void) {
    if (!getenv("SC_SEQ")) return;
    FILE *f = fopen(getenv("SC_SEQ"), "w"); if (!f) return;
    for (unsigned i = 0; i < seqn && i < SEQN; i++) fprintf(f, "%d %08X\n", seqtid[i], seqbuf[i]);
    fclose(f);
}
void rec_hits_dump(void) {
    rec_seq_dump();
    FILE *f = fopen(getenv("SC_HITS") ? getenv("SC_HITS") : "hits.txt", "w");
    if (!f) return;
    for (int i = 0; i < 0x60000; i++) if (rec_hits[i]) fprintf(f, "%08X %u\n", 0x80000000u + i * 4, rec_hits[i]);
    fclose(f);
}
void rec_trace_dump(void) {
    unsigned p = rec_trace_pos;
    char b[4096]; int n = 0;
    for (int i = 64; i > 0; i--) n += sprintf(b + n, "%08X ", rec_trace_ring[(p - i) & 255]);
    plat_log("trace (%u calls): %s", p, b);
}
#else
void rec_trace_dump(void) {}
void rec_hits_dump(void) {}
#endif

/* differential-test snapshots (tools/difftest.py): SC_SNAPN = number of calls to dump per function */
static void snap_write(const char *kind, Ctx *c, uint32_t f, int n) {
    char p[96];
    sprintf(p, "snaps/%s_%08X_%d.bin", kind, f, n);
    FILE *o = fopen(p, "wb");
    if (!o) return;
    fwrite(c->r, 8, 32, o); fwrite(&c->hi, 8, 1, o); fwrite(&c->lo, 8, 1, o); fwrite(c->f, 4, 32, o);
    static uint8_t buf[8 << 20];
    for (uint32_t i = 0; i < (8u << 20); i++) buf[i] = rdram[i ^ 3];
    fwrite(buf, 1, sizeof buf, o);
    fclose(o);
}
static uint32_t snap_f[64]; static int snap_cnt[64], snap_depth[64];
static int snap_slot(uint32_t f) {
    for (int i = 0; i < 64; i++) { if (snap_f[i] == f) return i; if (!snap_f[i]) { snap_f[i] = f; return i; } }
    return 0;
}
void snap_pre(Ctx *c, uint32_t f) {
    int s = snap_slot(f);
    int max = getenv("SC_SNAPN") ? atoi(getenv("SC_SNAPN")) : 1;
    if (snap_depth[s]++ == 0 && snap_cnt[s] < max) snap_write("pre", c, f, snap_cnt[s]);
}
void snap_post(Ctx *c, uint32_t f) {
    int s = snap_slot(f);
    int max = getenv("SC_SNAPN") ? atoi(getenv("SC_SNAPN")) : 1;
    if (--snap_depth[s] == 0 && snap_cnt[s] < max) { snap_write("post", c, f, snap_cnt[s]); snap_cnt[s]++; }
}
