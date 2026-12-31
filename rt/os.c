/* libultra OS HLE: threads (one host thread per N64 thread, only one runs at a time),
 * message queues, events, VI/AI timing, PI DMA, SP task dispatch, controller. */
#include <stdio.h>
#include <stdlib.h>
#include "rec.h"
#include "plat.h"
#include "os.h"
#include "input.h"

uint8_t *rdram;
volatile int g_irq_pending;

#define A0 ((uint32_t)c->r[4])
#define A1 ((uint32_t)c->r[5])
#define A2 ((uint32_t)c->r[6])
#define A3 ((uint32_t)c->r[7])
#define SP ((uint32_t)c->r[29])
#define ARG(n) ((uint32_t)MEM_W(SP + 4 * (n)))
#define RET(v) (c->r[2] = (int64_t)(int32_t)(v))

/* ------------------------------------------------------------------ threads */
enum { TS_STOPPED, TS_READY, TS_WAIT };
enum { W_NONE, W_RECV, W_SEND };
#define MAXTH 32
typedef struct NThread {
    uint32_t addr;
    int id, pri, state;
    int wkind; uint32_t wq;
    uint64_t seq;
    uint32_t entry;
    int host_started;
    PlatSem *sem;
    Ctx ctx;
} NThread;
static NThread g_th[MAXTH];
static int g_nth;
static NThread *g_cur;
static uint64_t g_seq;
static PlatSem *g_dead;

static NThread *thread_of(uint32_t addr) {
    for (int i = 0; i < g_nth; i++) if (g_th[i].addr == addr) return &g_th[i];
    return NULL;
}

static void set_ready(NThread *t) {
    if (t->state != TS_READY) { t->state = TS_READY; t->seq = ++g_seq; }
    t->wkind = W_NONE;
    MEM_H(t->addr + 16) = 2; /* OS_STATE_RUNNABLE */
}

static NThread *pick(void) {
    NThread *best = NULL;
    for (int i = 0; i < g_nth; i++) {
        NThread *t = &g_th[i];
        if (t->state != TS_READY) continue;
        if (!best || t->pri > best->pri) best = t;
        else if (t->pri == best->pri) {
            if (t == g_cur) best = t;
            else if (best != g_cur && t->seq < best->seq) best = t;
        }
    }
    return best;
}

static void thread_main(void *p) {
    NThread *t = (NThread *)p;
    plat_sem_wait(t->sem);
    plat_log("thread %d (%08X) starts at %08X pri %d", t->id, t->addr, t->entry, t->pri);
    rec_call_ind(&t->ctx, t->entry);
    plat_log("thread %d returned", t->id);
    t->state = TS_STOPPED;
    /* hand over and die */
    g_cur = NULL;
    os_schedule();
}

static uint64_t g_prof_thr[MAXTH + 1], g_prof_mark, g_prof_gfx, g_prof_present, g_prof_idle, g_prof_last;
static void prof_account(void) {
    uint64_t n = plat_time_us();
    int i = g_cur ? (int)(g_cur - g_th) : MAXTH;
    g_prof_thr[i] += n - g_prof_mark; g_prof_mark = n;
}
static void switch_to(NThread *t) {
    NThread *prev = g_cur;
    if (t == prev) return;
    prof_account();
    g_cur = t;
    { extern int g_cur_tid; g_cur_tid = (int)(t - g_th); }
    if (!t->host_started) {
        t->host_started = 1;
        plat_thread_start(thread_main, t, 512);
    }
    plat_sem_post(t->sem);
    if (prev) plat_sem_wait(prev->sem);
    else plat_sem_wait(g_dead);  /* boot context / dead thread: never resumes */
}

static void process_irqs(void);
static void idle_wait(void);
static uint64_t next_event(void);

void os_schedule(void) {
    for (;;) {
        if (g_irq_pending) process_irqs();
        NThread *t = pick();
        if (t) { switch_to(t); return; }
        idle_wait();
    }
}

/* yield if a higher-priority thread is ready */
static void maybe_preempt(void) {
    NThread *t = pick();
    if (t && g_cur && t != g_cur && t->pri > g_cur->pri) os_schedule();
}

/* long display lists: let the other guest threads (VI / audio) run now and then, as the RSP/RDP would run in
 * parallel on the N64 (otherwise retraces are dropped and the audio buffers run dry) */
void os_gfx_yield(void) {
    if (g_irq_pending) process_irqs();
    maybe_preempt();
}

uint32_t g_last_backedge;
void rec_preempt(Ctx *c, uint32_t pc) {
    (void)c; g_last_backedge = pc;
    process_irqs();
    maybe_preempt();
}

void rec_idle(Ctx *c) {
    /* the thread spins forever (idle loop): let everything else run */
    (void)c;
    NThread *me = g_cur;
    for (;;) {
        if (g_irq_pending) process_irqs();
        NThread *best = NULL;
        for (int i = 0; i < g_nth; i++) {
            NThread *t = &g_th[i];
            if (t != me && t->state == TS_READY && (!best || t->pri > best->pri || (t->pri == best->pri && t->seq < best->seq))) best = t;
        }
        if (best) {
            me->seq = ++g_seq;
            switch_to(best);
        } else idle_wait();
    }
}

/* ------------------------------------------------------------------ message queues */
/* OSMesgQueue: mtqueue 0, fullqueue 4, validCount 8, first 12, msgCount 16, msg 20 */
static void wake_one(uint32_t mq, int kind) {
    NThread *best = NULL;
    for (int i = 0; i < g_nth; i++) {
        NThread *t = &g_th[i];
        if (t->state == TS_WAIT && t->wkind == kind && t->wq == mq)
            if (!best || t->pri > best->pri || (t->pri == best->pri && t->seq < best->seq)) best = t;
    }
    if (best) set_ready(best);
}

int os_send(uint32_t mq, uint32_t msg, int jam) {
    if (!mq) return -1;
    int valid = MEM_W(mq + 8), count = MEM_W(mq + 16);
    if (valid >= count) return -1;
    uint32_t first = MEM_W(mq + 12), arr = MEM_W(mq + 20);
    if (jam) {
        first = (first + count - 1) % count;
        MEM_W(mq + 12) = first;
        MEM_W(arr + first * 4) = msg;
    } else {
        MEM_W(arr + ((first + valid) % count) * 4) = msg;
    }
    MEM_W(mq + 8) = valid + 1;
    wake_one(mq, W_RECV);
    return 0;
}

static void block_on(uint32_t mq, int kind) {
    g_cur->state = TS_WAIT; g_cur->wkind = kind; g_cur->wq = mq;
    MEM_H(g_cur->addr + 16) = 8; /* OS_STATE_WAITING */
    os_schedule();
}

void f_80097DF0(Ctx *c) { /* osRecvMesg(mq, msg*, flag) */
    uint32_t mq = A0, mp = A1; int flag = A2;
    if (g_irq_pending) process_irqs();
    while (MEM_W(mq + 8) == 0) {
        if (!flag) { RET(-1); return; }
        block_on(mq, W_RECV);
    }
    int first = MEM_W(mq + 12), count = MEM_W(mq + 16);
    uint32_t arr = MEM_W(mq + 20);
    if (mp) MEM_W(mp) = MEM_W(arr + first * 4);
    MEM_W(mq + 12) = (first + 1) % count;
    MEM_W(mq + 8) = MEM_W(mq + 8) - 1;
    wake_one(mq, W_SEND);
    maybe_preempt();
    RET(0);
}

static void send_common(Ctx *c, int jam) {
    uint32_t mq = A0, msg = A1; int flag = A2;
    while (MEM_W(mq + 8) >= MEM_W(mq + 16)) {
        if (!flag) { RET(-1); return; }
        block_on(mq, W_SEND);
    }
    os_send(mq, msg, jam);
    maybe_preempt();
    RET(0);
}
void f_8009B590(Ctx *c) { send_common(c, 0); }  /* osSendMesg */
void f_8009E760(Ctx *c) { send_common(c, 1); }  /* osJamMesg */

static uint32_t g_ev_mq[16], g_ev_msg[16];
void f_800997E0(Ctx *c) { /* osSetEventMesg(event, mq, msg) */
    if (A0 < 16) { g_ev_mq[A0] = A1; g_ev_msg[A0] = A2; }
    plat_log("osSetEventMesg(%d, %08X, %08X)", A0, A1, A2);
}
void os_event(int e) { if (g_ev_mq[e]) os_send(g_ev_mq[e], g_ev_msg[e], 0); }

/* ------------------------------------------------------------------ thread API */
void f_800908D0(Ctx *c) { /* osCreateThread(t, id, entry, arg, sp, pri) */
    uint32_t t = A0;
    NThread *n = thread_of(t);
    if (!n) {
        if (g_nth >= MAXTH) plat_fatal("too many threads");
        n = &g_th[g_nth++];
        memset(n, 0, sizeof *n);
        n->sem = plat_sem_new(0);
    }
    n->addr = t; n->id = A1; n->entry = A2;
    n->pri = (int32_t)ARG(5);
    n->state = TS_STOPPED;
    memset(&n->ctx, 0, sizeof n->ctx);
    n->ctx.r[4] = (int32_t)A3;
    n->ctx.r[29] = (int32_t)ARG(4);
    n->ctx.r[31] = 0;
    n->ctx.fcr31 = 0x01000800;
    n->ctx.thr = (struct NThread *)n;
    MEM_W(t + 4) = n->pri; MEM_W(t + 20) = n->id; MEM_H(t + 16) = 1;
    plat_log("osCreateThread(%08X, id %d, entry %08X, arg %08X, sp %08X, pri %d)", t, A1, A2, A3, ARG(4), n->pri);
}

void f_80090690(Ctx *c) { /* osStartThread(t) */
    NThread *n = thread_of(A0);
    if (!n) { plat_log("osStartThread: unknown thread %08X", A0); return; }
    set_ready(n);
    if (!g_cur) os_schedule();   /* from boot: never returns */
    else maybe_preempt();
}

void f_800909A0(Ctx *c) { /* osSetThreadPri(t, pri) */
    NThread *n = A0 ? thread_of(A0) : g_cur;
    if (!n) return;
    n->pri = (int32_t)A1;
    MEM_W(n->addr + 4) = n->pri;
    maybe_preempt();
    if (n == g_cur) { NThread *b = pick(); if (b && b != g_cur && b->pri > g_cur->pri) os_schedule(); }
}

void f_8009CDB0(Ctx *c) { /* osStopThread(t) */
    NThread *n = A0 ? thread_of(A0) : g_cur;
    if (!n) return;
    n->state = TS_STOPPED; n->wkind = W_NONE;
    MEM_H(n->addr + 16) = 1;
    if (n == g_cur) os_schedule();
}

void f_8009F100(Ctx *c) { /* osYieldThread */
    (void)c;
    g_cur->seq = ++g_seq;
    os_schedule();
}

void f_80099C90(Ctx *c) { RET(1); }     /* __osDisableInt */
void f_80099D00(Ctx *c) { (void)c; }    /* __osRestoreInt */
void f_8009C8A0(Ctx *c) { RET(0x3FFF01); } /* osSetIntMask */

/* ------------------------------------------------------------------ time */
static uint64_t g_t0;
/* fast forward (A tapped during the boot logos, rt/input.c): the emulated clock runs 32x, more retraces per check */
volatile int g_ffwd;
/* sleeps measured on the emulated clock: shorter while it runs fast */
static int g_turbo;   /* PC soak tests: SC_TURBO="vi k" = the emulated clock runs k times faster from that retrace on */
static void sleep_emu(uint64_t us) { plat_sleep_us(g_ffwd ? us / 32 + 1 : g_turbo > 1 ? us / g_turbo + 1 : us); }
static uint64_t now_us(void) {
    static uint64_t last, extra; uint64_t t = plat_time_us();
    if (g_ffwd && last && t > last) extra += (t - last) * 31;
#ifndef __3DS__
    static long tv = -1; static int tk;
    if (tv < 0) { tv = 0; if (getenv("SC_TURBO")) sscanf(getenv("SC_TURBO"), "%ld %d", &tv, &tk); }
    if (tk > 1 && g_vi_count >= (uint64_t)tv) { g_turbo = tk; if (last && t > last && !g_ffwd) extra += (t - last) * (tk - 1); }
#endif
    last = t;
    return t - g_t0 + extra;
}
#define COUNT_HZ 46875000ull
void f_80099700(Ctx *c) { /* osGetTime -> u64 in v0:v1 */
    uint64_t t = now_us() * COUNT_HZ / 1000000ull;
    c->r[2] = (int32_t)(t >> 32); c->r[3] = (int32_t)(uint32_t)t;
}
void f_8009B6C0(Ctx *c) { RET((uint32_t)(now_us() * COUNT_HZ / 1000000ull)); } /* osGetCount */

static int g_ai_freq = 22050;
static uint64_t g_ai_end[2]; static int g_ai_n;   /* end times of queued buffers */
/* ------------------------------------------------------------------ VI */
#define VI_PERIOD_US 16683
static uint64_t g_next_vi;
static uint32_t g_vi_cur_fb, g_vi_next_fb, g_vi_mode;
static int g_vi_black;
uint64_t g_vi_count;
uint32_t g_vi_cur_fb_pub; int g_vi_width_pub;
int g_vi_width = 320, g_vi_bpp = 16;

static uint32_t g_vi_ev_mq, g_vi_ev_msg, g_vi_ev_n, g_vi_ev_cnt;
void f_8009CD30(Ctx *c) { g_vi_ev_mq = A0; g_vi_ev_msg = A1; g_vi_ev_n = A2; g_vi_ev_cnt = 0; } /* osViSetEvent */

static int g_ai_pushes, g_ai_rejects;
unsigned g_gfx_tasks;
static unsigned g_swaps, g_swap_total, g_swap_shown;
static uint32_t g_disp_fb[3]; static int g_disp_n;   /* colour images the game has shown */
int os_is_display_fb(uint32_t a) { for (int i = 0; i < 3; i++) if (g_disp_fb[i] && ((g_disp_fb[i] ^ a) & 0x7FFFFF) == 0) return 1; return 0; }
static uint64_t g_last_swap_vi;
static void vi_tick(void) {
    g_vi_count++;
#ifdef REC_TRACE
    { extern void rec_seq_log(uint32_t); rec_seq_log(0xFFFF0000u | (uint32_t)(g_vi_count & 0xFFFF)); }
#endif
    if (getenv("SC_WATCH")) {
        static int last = -1; int st = MEM_H(0x800A5AB4);
        if (st != last) { plat_log("state %d at vi %llu", st, (unsigned long long)g_vi_count); last = st; }
    }
    { extern unsigned g_gfx_tasks; static unsigned last; if (g_vi_count % 60 == 0) { if (getenv("SC_WATCH")) plat_log("gfx tasks/s %u swaps/s %u", g_gfx_tasks - last, g_swaps); last = g_gfx_tasks; g_swaps = 0; } }
    if (getenv("SC_WATCH") && g_vi_count % 60 == 0) {
        uint32_t a = MEM_WU(0x80110400);
        plat_log("watch: audio obj %08X +28=%08X ai_n=%d pushes=%d rejects=%d fb cur %08X next %08X black %d", a, a ? MEM_WU(a + 28) : 0, g_ai_n, g_ai_pushes, g_ai_rejects, g_vi_cur_fb, g_vi_next_fb, g_vi_black);
    }
    plat_vi_tick();
    { extern void input_vi(void); input_vi(); }
    if (g_vi_ev_mq && ++g_vi_ev_cnt >= g_vi_ev_n) { g_vi_ev_cnt = 0; os_send(g_vi_ev_mq, g_vi_ev_msg, 0); }
    g_vi_cur_fb = g_vi_next_fb;
    g_vi_cur_fb_pub = g_vi_cur_fb ? (g_vi_cur_fb | 0x80000000u) : 0; g_vi_width_pub = g_vi_width;
    /* present only a new picture (after a swap), or every 8th retrace for screens drawn in place */
    /* not while a display list is being drawn (gfx_run lets the VI run every few ms): the game may be drawing into
     * the shown buffer and a half-drawn picture would flash */
    extern volatile int g_in_gfx;
    /* logo skip (g_ffwd): the screens go black once, the logos run on unseen and unheard (no audio pushed) */
    { static int blanked;
      if (!g_ffwd) blanked = 0;
      else if (!blanked && g_vi_cur_fb && !g_in_gfx) {
          blanked = 1;
          int h = g_vi_width > 320 ? 480 : 240, bpp = g_vi_bpp ? g_vi_bpp : 16;
          for (uint32_t i = 0; i < (uint32_t)(g_vi_width * h * bpp / 8); i += 4) MEM_WU((g_vi_cur_fb | 0x80000000u) + i) = bpp == 16 ? 0x00010001u : 0x000000FFu;
          plat_present(g_vi_cur_fb, g_vi_width, h, bpp);
      } }
    if (g_vi_cur_fb && !g_vi_black && !g_in_gfx && !g_ffwd && (g_swap_total != g_swap_shown || (g_vi_count % 8 == 0 && g_vi_count - g_last_swap_vi > 60))) { g_swap_shown = g_swap_total; uint64_t a = plat_time_us(); plat_present(g_vi_cur_fb, g_vi_width, g_vi_width > 320 ? 480 : 240, g_vi_bpp); g_prof_present += plat_time_us() - a; }
    if (g_vi_count % 120 == 0) {
        prof_account();
        uint64_t n = plat_time_us(), span = n - g_prof_last; g_prof_last = n;
        static unsigned sw_last; unsigned sw = g_swap_total - sw_last; sw_last = g_swap_total;
        extern unsigned g_gfx_skipped; static unsigned sk_last; unsigned sk = g_gfx_skipped - sk_last; sk_last = g_gfx_skipped;
        char b[512]; int k = sprintf(b, "prof %llums: swaps %u skipped %u gfx %llu present %llu idle %llu thr", (unsigned long long)(span / 1000), sw, sk,
            (unsigned long long)(g_prof_gfx / 1000), (unsigned long long)(g_prof_present / 1000), (unsigned long long)(g_prof_idle / 1000));
        for (int i = 0; i < g_nth; i++) k += sprintf(b + k, " %d:%llu", g_th[i].id, (unsigned long long)(g_prof_thr[i] / 1000));
        plat_log("%s", b);
        memset(g_prof_thr, 0, sizeof g_prof_thr); g_prof_gfx = g_prof_present = g_prof_idle = 0;
    }
    os_event(7);
}

/* N64 CPU pacing: the recompiled code is much faster than the 93.75 MHz VR4300, and the game's
 * animations are per frame.  At each swap, wait until the emulated CPU time since the last swap
 * (instructions * CPI / 93.75 MHz) has passed in real time. */
static uint32_t g_swap_cycles; static uint64_t g_swap_time; static int g_cpi_x100 = -1;
void f_80099790(Ctx *c) {   /* osViSwapBuffer */
    g_vi_next_fb = A0; g_swaps++; g_swap_total++; g_last_swap_vi = g_vi_count;
    if (!os_is_display_fb(A0)) { g_disp_fb[g_disp_n] = A0; g_disp_n = (g_disp_n + 1) % 3; }
    /* single-buffered screens (the briefing, some menus) draw into the shown buffer, a frame in several drawing
     * tasks: the picture is taken now, complete (a present at the next retrace could catch the next frame half
     * drawn); the renderer waits while the screen thread still reads it */
    if (g_vi_cur_fb && !g_vi_black && ((A0 ^ g_vi_cur_fb) & 0x7FFFFF) == 0) {
        g_swap_shown = g_swap_total;
        uint64_t a = plat_time_us(); plat_present(g_vi_cur_fb, g_vi_width, g_vi_width > 320 ? 480 : 240, g_vi_bpp); g_prof_present += plat_time_us() - a;
    }
    extern uint32_t rec_cycles;
    if (g_cpi_x100 < 0) { const char *e = getenv("SC_CPI"); g_cpi_x100 = e ? atoi(e) : 150; }
    uint64_t n = now_us();
    uint32_t dc = rec_cycles - g_swap_cycles;
    uint64_t emu_us = (uint64_t)dc * (uint64_t)g_cpi_x100 / 9375u;   /* cycles * CPI / 93.75 */
    { extern uint64_t g_rdp_qclk; static uint64_t last; static int rdpx = -1;
      if (rdpx < 0) { const char *e = getenv("SC_RDPX100"); rdpx = e ? atoi(e) : 200; }   /* real RDP reaches ~50% of peak */
      uint64_t rdp_us = (g_rdp_qclk - last) * rdpx / 25000; last = g_rdp_qclk;   /* /4 /62.5 */
      if (getenv("SC_PACELOG")) { static int k; if (k++ % 30 == 0) plat_log("pace: cpu %llu us rdp %llu us real %llu us", (unsigned long long)emu_us, (unsigned long long)rdp_us, (unsigned long long)(n - g_swap_time)); }
      if (rdp_us > emu_us) emu_us = rdp_us; }
    uint64_t target = g_swap_time + emu_us;
    if (g_cpi_x100 > 0 && target > n && target - n < 200000) {
        while ((n = now_us()) < target) {
            uint64_t e = next_event(), w = target - n;
            if (e > n && e - n < w) w = e - n;
            if (w > 1000) w = 1000;
            prof_account();
            sleep_emu(w);
            { uint64_t m = plat_time_us(); g_prof_idle += m - g_prof_mark; g_prof_mark = m; }
            process_irqs();
            maybe_preempt();
        }
    }
    g_swap_cycles = rec_cycles;
    g_swap_time = now_us();
}              /* osViSwapBuffer */
void f_800990C0(Ctx *c) {                                    /* osViGetCurrentFramebuffer */
    if (g_irq_pending) process_irqs();
    if (g_vi_cur_fb != g_vi_next_fb) {
        /* the caller is waiting for the swap: sleep until the next retrace */
        uint64_t n = now_us();
        if (g_next_vi > n) sleep_emu(g_next_vi - n);
        process_irqs();
    }
    RET(g_vi_cur_fb | 0x80000000u);
}
void f_80099AD0(Ctx *c) { RET(g_vi_next_fb | 0x80000000u); } /* osViGetNextFramebuffer */
void f_80099100(Ctx *c) {                                    /* osViGetCurrentLine (VI_CURRENT_REG) */
    if (g_irq_pending) process_irqs();
    uint64_t n = now_us();
    uint64_t start = g_next_vi - VI_PERIOD_US;
    uint32_t line = n > start ? (uint32_t)((n - start) * 525 / VI_PERIOD_US) : 0;
    if (line > 524) line = 524;
    RET(line);
}
void f_80097CE0(Ctx *c) { g_vi_black = A0 & 0xFF; plat_log("osViBlack(%d)", g_vi_black); }         /* osViBlack */
void f_8009C4D0(Ctx *c) {                                    /* osViSetMode(mode) */
    g_vi_mode = A0;
    uint32_t ctrl = MEM_W(A0 + 4), width = MEM_W(A0 + 8);
    g_vi_width = width ? width : 320;
    g_vi_bpp = (ctrl & 3) == 3 ? 32 : 16;
    plat_log("osViSetMode(%08X): ctrl %08X width %d", A0, ctrl, width);
}
void f_8009C520(Ctx *c) { (void)c; }                         /* osViSetSpecialFeatures */
void f_800974E0(Ctx *c) { (void)c; }                         /* osViSetYScale */
void f_80090C00(Ctx *c) { (void)c; }                         /* osCreateViManager */

/* ------------------------------------------------------------------ AI */

void f_800907B0(Ctx *c) {   /* osAiSetFrequency(freq) */
    g_ai_freq = A0;
    plat_log("osAiSetFrequency(%d)", A0);
    RET(A0);
}
static void ai_update(void) {
    uint64_t n = now_us();
    while (g_ai_n && g_ai_end[0] <= n) {
        g_ai_end[0] = g_ai_end[1]; g_ai_n--;
        os_event(6);
    }
}
void f_80090F40(Ctx *c) {   /* osAiSetNextBuffer(ptr, len) */
    uint32_t p = A0, len = A1;
    ai_update();
    if (g_ai_n >= 2) { g_ai_rejects++; RET(-1); return; }
    g_ai_pushes++;
    int frames = len / 4;
    static int16_t buf[16384];
    if (frames > 8192) frames = 8192;
    for (int i = 0; i < frames; i++) {
        uint32_t w = MEM_WU(p + i * 4);
        buf[i * 2] = (int16_t)(w >> 16); buf[i * 2 + 1] = (int16_t)w;
    }
    if (!g_ffwd) plat_audio_push(buf, frames, g_ai_freq);   /* logo skip: silent */
    uint64_t n = now_us();
    uint64_t start = g_ai_n ? g_ai_end[g_ai_n - 1] : n;
    if (start < n) start = n;
    g_ai_end[g_ai_n++] = start + (uint64_t)frames * 1000000ull / (g_ai_freq ? g_ai_freq : 22050);
    RET(0);
}
void f_8009C690(Ctx *c) {   /* osAiGetStatus */
    ai_update();
    RET((g_ai_n >= 2 ? 0x80000000u : 0) | (g_ai_n >= 1 ? 0x40000000u : 0));
}
void f_8009B6D0(Ctx *c) { ai_update(); RET(g_ai_n >= 2); } /* __osAiDeviceBusy */

/* ------------------------------------------------------------------ PI */
static void pi_dma(uint32_t dram, uint32_t dev, uint32_t len, int dir) {
    dev &= 0x1FFFFFFF;
    if (dir != 0) { plat_log("PI write dev %08X <- %08X len %X (ignored)", dev, dram, len); return; }
    if (dev >= 0x10000000 && dev < 0x14000000) {
        uint32_t off = dev - 0x10000000;
        { extern void rec_note_dma(uint32_t, uint32_t, uint32_t); rec_note_dma(dram, off, len); }
        static uint8_t tmp[65536];
        while (len) {
            uint32_t n = len > sizeof tmp ? sizeof tmp : len;
            plat_rom_read(off, tmp, n);
            for (uint32_t i = 0; i < n; i++) MEM_BU(dram + i) = tmp[i];
            off += n; dram += n; len -= n;
        }
    } else {
        plat_log("PI read from unknown dev %08X len %X", dev, len);
    }
}

void f_80097D40(Ctx *c) { /* osPiStartDma(mb, pri, dir, devAddr, vAddr, nbytes, mq) */
    uint32_t mb = A0, dir = A2, dev = A3, va = ARG(4), n = ARG(5), mq = ARG(6);
    pi_dma(va, dev, n, dir);
    if (mb) { MEM_W(mb + 4) = mq; MEM_W(mb + 8) = va; MEM_W(mb + 12) = dev; MEM_W(mb + 16) = n; }
    os_send(mq, mb, 0);
    maybe_preempt();
    RET(0);
}
void f_8009CB10(Ctx *c) { /* osEPiStartDma(handle, mb, dir) */
    uint32_t h = A0, mb = A1, dir = A2;
    uint32_t base = MEM_W(h + 12);
    uint32_t mq = MEM_W(mb + 4), va = MEM_W(mb + 8), dev = MEM_W(mb + 12), n = MEM_W(mb + 16);
    pi_dma(va, base | dev, n, dir);
    os_send(mq, mb, 0);
    maybe_preempt();
    RET(0);
}
#define CART_HANDLE 0x80000200u
void f_8009CBB0(Ctx *c) { /* osCartRomInit */
    for (int i = 0; i < 0x74; i += 4) MEM_W(CART_HANDLE + i) = 0;
    MEM_B(CART_HANDLE + 4) = 0;            /* type DEVICE_TYPE_CART */
    MEM_W(CART_HANDLE + 12) = 0xB0000000;  /* baseAddress */
    RET(CART_HANDLE);
}
void f_80090A70(Ctx *c) { (void)c; }       /* osCreatePiManager */

/* ------------------------------------------------------------------ misc */
void f_80090FE0(Ctx *c) { /* osInitialize */
    (void)c;
    MEM_W(0x80000300) = 1;           /* osTvType NTSC */
    MEM_W(0x80000304) = 0;           /* osRomType */
    MEM_W(0x80000308) = 0xB0000000;  /* osRomBase */
    MEM_W(0x8000030C) = 0;           /* osResetType */
    MEM_W(0x80000310) = 6102;        /* osCicId */
    MEM_W(0x80000314) = 0;           /* osVersion */
    MEM_W(0x80000318) = 0x800000;    /* osMemSize: Expansion Pak */
}
void f_8009B6F0(Ctx *c) { RET(A0 & 0x1FFFFFFF); }  /* osVirtualToPhysical */
void f_8009B820(Ctx *c) { (void)c; }  /* osWritebackDCache */
void f_80004F30(Ctx *c) { (void)c; }  /* osInvalDCache */
void f_80004F00(Ctx *c) { (void)c; }  /* osWritebackDCacheAll */
void f_80004FE0(Ctx *c) { (void)c; }  /* osInvalICache */

/* ------------------------------------------------------------------ SP tasks */
static uint32_t g_task;
unsigned g_gfx_skipped;
uint32_t g_pad_sp, g_pad_ra;   /* game stack / return address at the last controller read */
void f_80099890(Ctx *c) { g_task = A0; }   /* osSpTaskLoad */
void f_80099A9C(Ctx *c) {                   /* osSpTaskStartGo */
    (void)c;
    uint32_t t = g_task;
    uint32_t type = MEM_W(t + 0);
    if (type == 1) {
        g_gfx_tasks++;
        /* frame skip: more than one retrace late (the game, and with it the audio, would slow down): this frame is
         * not drawn (at most 2 in a row), the last picture is copied into its colour image */
        /* menus and briefings animate per drawn frame: when a frame took long to draw, every other one is skipped
         * (the menu keeps its speed, half the pictures are shown) */
        /* decided once per frame (first task after a buffer swap; a frame can be several tasks, some drawing helper
         * images): a skipped frame does not draw into the shown buffers, helper images are still drawn */
        { extern int gfx_skip(uint32_t, int); extern int g_cur_ovl; static int skips, skip_frame; static uint64_t frame_us, last_frame_us;
          static unsigned frame_swap = ~0u;
          if (frame_swap != g_swap_total) {   /* a new frame */
              frame_swap = g_swap_total; last_frame_us = frame_us; frame_us = 0;
              int late = now_us() > g_next_vi + VI_PERIOD_US && skips < 2;
              int menu = g_cur_ovl == 0 && last_frame_us > 20000 && skips < 1;
              skip_frame = late || menu;
              if (skip_frame) { skips++; g_gfx_skipped++; } else skips = 0;
          }
          if (g_ffwd) frame_us += 1;   /* logo fast-forward: nothing is shown, nothing drawn */
          else if (!(skip_frame && gfx_skip(t, frame_us == 0))) { uint64_t a = plat_time_us(); gfx_run(t); uint64_t d = plat_time_us() - a; frame_us += d; g_prof_gfx += d; }
          else frame_us += 1; }
        os_event(4);
        os_event(9);
    } else if (type == 2) {
        audio_run(t);
        os_event(4);
    } else {
        plat_log("SP task type %d", type);
        os_event(4);
    }
    maybe_preempt();
}

/* ------------------------------------------------------------------ controller */
void f_8009D200(Ctx *c) { /* osContInit(mq, bitpattern*, status*) */
    uint32_t bp = A1, st = A2;
    MEM_BU(bp) = 1;
    for (int i = 0; i < 4; i++) {
        MEM_HU(st + i * 4) = i == 0 ? 0x0005 : 0;
        MEM_BU(st + i * 4 + 2) = 0;               /* no pak */
        MEM_BU(st + i * 4 + 3) = i == 0 ? 0 : 8;  /* CONT_NO_RESPONSE_ERROR */
    }
    RET(0);
}
void f_8009D510(Ctx *c) { os_send(A0, 0, 0); RET(0); }  /* osContStartReadData(mq) */
void f_8009D598(Ctx *c) { /* osContGetReadData(pad[4]) */
    PadState p; plat_read_pad(&p);
    { extern uint32_t g_pad_sp, g_pad_ra; g_pad_sp = (uint32_t)c->r[29]; g_pad_ra = (uint32_t)c->r[31]; }
    input_apply(&p);
    {   /* the ROM's unit portraits (resources 0x16xx, 30x28 CI8 in the game palette) for the layout, where the N64 draws
         * none (buildings, groups): the one it asks for is loaded here, on the game thread */
        extern int g_cur_ovl; extern uint8_t g_romport_pic[30 * 28]; extern volatile int g_romport_want, g_romport_have;
        static uint64_t from; static int busy_ovl;
        int want = g_romport_want;
        if (g_cur_ovl != 1) { busy_ovl = 0; g_romport_want = -1; }
        else if (!busy_ovl) { busy_ovl = 1; from = g_vi_count + 30; }
        else if (want >= 0 && want != g_romport_have && g_vi_count >= from) {
            Ctx t = *c; uint32_t buf = ((uint32_t)c->r[29] - 0x600) & ~15u;
            t.r[29] = (int32_t)(buf - 0x200); t.r[4] = 0x1600 + want; t.r[5] = (int32_t)buf;
            rec_call_ind(&t, 0x80064EFC);   /* load resource id, copy it to a1, release it */
            if ((uint32_t)t.r[2]) {
                g_romport_have = -1; __sync_synchronize();
                for (int k = 0; k < 30 * 28; k++) g_romport_pic[k] = MEM_BU(buf + k);
                __sync_synchronize(); g_romport_have = want;
            } else from = g_vi_count + 300;
        }
    }
#ifndef __3DS__
    {   /* debug: SC_RESDUMP="vi group" writes every resource of a BOLT group (unpacked) to res_GGII.bin */
        static long rv = -1; static unsigned rg;
        if (rv < 0) { rv = 0; if (getenv("SC_RESDUMP")) sscanf(getenv("SC_RESDUMP"), "%ld %x", &rv, &rg); }
        if (rv && g_vi_count >= (uint64_t)rv) {
            rv = 0;
            { Ctx t = *c; t.r[29] = (int32_t)(((uint32_t)c->r[29] - 0x800) & ~7u); t.r[4] = rg << 8; rec_call_ind(&t, 0x80064D60); }   /* reads the group's directory */
            for (unsigned i = 0; i < 256; i++) {
                Ctx t = *c; t.r[29] = (int32_t)(((uint32_t)c->r[29] - 0x800) & ~7u);
                t.r[4] = MEM_W(0x800C0960); t.r[5] = rg << 8 | i; rec_call_ind(&t, 0x8009398C); uint32_t n = (uint32_t)t.r[2];
                if (!n || n > 0x100000) continue;
                t.r[4] = rg << 8 | i; rec_call_ind(&t, 0x80064D60); uint32_t q = (uint32_t)t.r[2];
                if ((q >> 23) != 0x100) continue;
                char nm[32]; sprintf(nm, "res_%04X.bin", rg << 8 | i); FILE *f = fopen(nm, "wb"); if (!f) break;
                for (uint32_t k = 0; k < n; k++) fputc(MEM_BU(q + k), f);
                fclose(f);
            }
        }
    }
#endif
#ifndef __3DS__
    {   /* debug: SC_MEMLOG=1 logs the game heap's largest free block, SC_HOG="vi keep" takes all of it but `keep` bytes */
        static int on = -1; static long hv, hk; static uint64_t nx;
        if (on < 0) { on = getenv("SC_MEMLOG") != NULL; if (getenv("SC_HOG")) sscanf(getenv("SC_HOG"), "%ld %ld", &hv, &hk); }
        if ((on || hv) && g_vi_count >= nx) {
            nx = g_vi_count + 60;
            Ctx t = *c; t.r[29] = (int32_t)(((uint32_t)c->r[29] - 0x400) & ~7u);
            t.r[4] = 1; rec_call_ind(&t, 0x80091DB4); int32_t big = (int32_t)t.r[2];
            if (hv && g_vi_count >= (uint64_t)hv) {
                if (big > hk + 64) { t.r[4] = big - hk - 32; rec_call_ind(&t, 0x800914C0); plat_log("hog: largest %d, took %d -> %08X", big, (int)(big - hk - 32), (uint32_t)t.r[2]); }
                else hv = 0;
            } else if (on) plat_log("heap: largest free %d (vi %llu)", big, (unsigned long long)g_vi_count);
        }
    }
#endif
    { extern int g_deselect_req, g_cur_ovl;
      if (g_deselect_req) {
          g_deselect_req = 0;
          if (g_cur_ovl == 1 && !MEM_BU(0x800A2E14)) {
              /* 8006A65C(count, units*, sound, a3, player): the game's select call (as at 80028EEC), no units */
              Ctx t = *c; uint32_t sp = ((uint32_t)c->r[29] - 0x200) & ~7u;
              t.r[29] = (int32_t)sp; t.r[4] = 0; t.r[5] = (int32_t)(sp + 0x40); t.r[6] = 0; t.r[7] = 0;
              MEM_WU(sp + 0x40) = 0; MEM_WU(sp + 16) = MEM_BU(0x800A5B0E);
              rec_call_ind(&t, 0x8006A65C);
              plat_log("deselect (player %d)", MEM_BU(0x800A5B0E));
          }
      } }
    for (int i = 0; i < 4; i++) {
        uint32_t a = A0 + i * 6;
        MEM_HU(a) = i == 0 ? p.buttons : 0;
        MEM_B(a + 2) = i == 0 ? p.x : 0;
        MEM_B(a + 3) = i == 0 ? p.y : 0;
        MEM_BU(a + 4) = i == 0 ? 0 : 8;
    }
}
void f_8009D6F0(Ctx *c) { os_send(A0, 0, 0); RET(0); }  /* osContStartQuery(mq) */
void f_8009D770(Ctx *c) { /* osContGetQuery(status*) */
    for (int i = 0; i < 4; i++) {
        MEM_HU(A0 + i * 4) = i == 0 ? 0x0005 : 0;
        MEM_BU(A0 + i * 4 + 2) = 0;
        MEM_BU(A0 + i * 4 + 3) = i == 0 ? 0 : 8;
    }
}
void f_8009CE70(Ctx *c) { RET(1); }  /* pak access: PFS_ERR_NOPACK */
void f_8009CFB4(Ctx *c) { RET(1); }

/* ------------------------------------------------------------------ interrupts */
volatile int g_quit, g_parked;   /* host shutdown: the running guest thread parks here (no more service calls) */
static void process_irqs(void) {
    if (g_quit) { g_parked = 1; for (;;) plat_sleep_us(50000); }
    g_irq_pending = 0;
    uint64_t n = now_us();
    int ticks = 0;
    while (g_next_vi <= n) {
        g_next_vi += VI_PERIOD_US;
        if (++ticks <= (g_ffwd ? 32 : 2)) vi_tick();
    }
    if (ticks > (g_ffwd ? 32 : 2)) g_next_vi = n + VI_PERIOD_US;   /* fell behind: drop retraces */
    ai_update();
}

static uint64_t next_event(void) {
    uint64_t e = g_next_vi;
    if (g_ai_n && g_ai_end[0] < e) e = g_ai_end[0];
    return e;
}

static void idle_wait(void) {
    uint64_t n = now_us(), e = next_event();
    prof_account();
    if (e > n) sleep_emu(e - n);
    { uint64_t m = plat_time_us(); g_prof_idle += m - g_prof_mark; g_prof_mark = m; }
    process_irqs();
}

static void timer_thread(void *p) {
    (void)p;
    for (;;) {
        if (g_quit) { plat_sleep_us(50000); continue; }
        uint64_t n = now_us(), e = next_event();
        uint64_t d = e > n ? e - n : 0;
        if (g_irq_pending || d < 1000) d = d < 1000 ? 1000 : d;   /* never spin: the 3DS core is cooperative */
        sleep_emu(d < 20000 ? d : 20000);
        if (now_us() >= next_event()) g_irq_pending = 1;
    }
}

/* ------------------------------------------------------------------ boot */
static void boot_main(void *p) {
    (void)p;
    static Ctx bootctx;
    memset(&bootctx, 0, sizeof bootctx);
    bootctx.r[29] = (int32_t)0x80400000;
    rec_call_ind(&bootctx, 0x80000400);
    plat_fatal("boot code returned");
}

void os_start(void) {
    g_t0 = plat_time_us();
    g_next_vi = VI_PERIOD_US;
    g_dead = plat_sem_new(0);
    /* IPL3: the first 1 MB after the header is copied to the entry point */
    static uint8_t tmp[0x100000];
    plat_rom_read(0x1000, tmp, sizeof tmp);
    for (uint32_t i = 0; i < sizeof tmp; i++) MEM_BU(0x80000400 + i) = tmp[i];
    MEM_W(0x80000318) = 0x800000;
    plat_thread_start(timer_thread, NULL, 64);
    plat_thread_start(boot_main, NULL, 512);
}

/* debug: dump thread states */
void os_dump(void) {
    plat_log("last back-edge %08X irq_pending %d now %llu next_vi %llu cur %d vi %llu", g_last_backedge, g_irq_pending,
             (unsigned long long)now_us(), (unsigned long long)g_next_vi, g_cur ? g_cur->id : -1, (unsigned long long)g_vi_count);
    for (int i = 0; i < g_nth; i++) {
        NThread *t = &g_th[i];
        plat_log("thread %d addr %08X pri %d state %d wait %d/%08X%s", t->id, t->addr, t->pri, t->state, t->wkind, t->wq, t == g_cur ? " (current)" : "");
    }
}

/* ------------------------------------------------------------------ FlashRAM (game wrappers) */
#define FLASH_SIZE 0x20000
static uint8_t g_flash[FLASH_SIZE];
static int g_flash_loaded;
static void flash_load(void) {
    if (g_flash_loaded) return;
    g_flash_loaded = 1;
    memset(g_flash, 0xFF, sizeof g_flash);
    int n = plat_save_read(g_flash, FLASH_SIZE);
    plat_log("flash: loaded %d bytes", n);
}
static void flash_store(void) { plat_save_write(g_flash, FLASH_SIZE); }
const uint8_t *os_flash_image(void) { flash_load(); return g_flash; }
void f_80097A40(Ctx *c) { flash_load(); RET(1); }
void f_80097A94(Ctx *c) { flash_load(); memset(g_flash, 0xFF, FLASH_SIZE); flash_store(); RET(1); }
void f_80097AC4(Ctx *c) {   /* erase(addr, size) in 16 KB sectors */
    flash_load();
    uint32_t a = A0 & ~0x3FFFu, n = A1;
    while (n && a < FLASH_SIZE) { memset(g_flash + a, 0xFF, 0x4000); a += 0x4000; n = n > 0x4000 ? n - 0x4000 : 0; }
    flash_store();
    plat_log("flash erase %05X size %X", A0, A1);
    RET(1);
}
void f_80097B24(Ctx *c) {   /* write(addr, buf, size) */
    flash_load();
    for (uint32_t i = 0; i < A2; i++) if (A0 + i < FLASH_SIZE) g_flash[A0 + i] &= MEM_BU(A1 + i);
    flash_store();
    plat_log("flash write %05X size %X", A0, A2);
    { extern void custom_save_written(uint32_t off, uint32_t size, const uint8_t *flash); custom_save_written(A0, A2, g_flash); }
    RET(1);
}
void f_80097C1C(Ctx *c) {   /* read(addr, buf, size) */
    flash_load();
    for (uint32_t i = 0; i < A2; i++) MEM_BU(A1 + i) = A0 + i < FLASH_SIZE ? g_flash[A0 + i] : 0xFF;
    RET(1);
}
