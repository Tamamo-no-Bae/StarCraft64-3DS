/* Nintendo 3DS platform layer (libctru), old 3DS target.
 *
 * Files: sdmc:/3ds/sc64/sc64.z64  (the player's own StarCraft 64 (U) ROM, big-endian .z64)
 *        sdmc:/3ds/sc64/sc64.fla  (FlashRAM save), log.txt (only if debug.txt exists)
 * Screens: bottom = the N64 picture (320x240 1:1, 640x480 menus halved), top = info / help.
 * Controls: touch = rt/input.c (tap = cursor + A, L+tap = cursor + B, drag = A held, command arrows = C),
 *          A/B = N64 A/B, X = C-up, Y = C-left, L alone = Z, R = R, SELECT = N64 L, START = Start,
 *          D-pad = D-pad, circle pad = stick.  Top screen in-game: minimap + status panel (rt/layout.c).
 */
#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/stat.h>
#include "rec.h"
#include "plat.h"
#include "os.h"
#include "input.h"
#include "layout.h"

#define BASE_DIR "sdmc:/3ds/sc64/"
u32 __ctru_heap_size = 30 * 1024 * 1024;
u32 __ctru_linear_heap_size = 4 * 1024 * 1024;

static FILE *logfp;
static LightLock log_lock;
static u64 t0;

uint64_t plat_time_us(void) { return (svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000000ULL); }
void plat_sleep_us(uint64_t us) { svcSleepThread((s64)us * 1000LL); }

void plat_log(const char *fmt, ...) {
    if (!logfp) return;
    va_list ap; char buf[1024];
    va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    LightLock_Lock(&log_lock);
    uint64_t t = plat_time_us() / 1000;
    fprintf(logfp, "[%6lu.%03lu] %s\n", (unsigned long)(t / 1000), (unsigned long)(t % 1000), buf);
    fflush(logfp);
    LightLock_Unlock(&log_lock);
}
static volatile int fatal_flag; static char fatal_msg[512];
void plat_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt); vsnprintf(fatal_msg, sizeof fatal_msg, fmt, ap); va_end(ap);
    plat_log("FATAL: %s", fatal_msg);
    fatal_flag = 1;
    for (;;) svcSleepThread(1000000000LL);
}

struct PlatSem { LightSemaphore s; };
PlatSem *plat_sem_new(int init) { PlatSem *p = malloc(sizeof *p); LightSemaphore_Init(&p->s, init, 0x7FFF); return p; }
void plat_sem_wait(PlatSem *p) { LightSemaphore_Acquire(&p->s, 1); }
void plat_sem_post(PlatSem *p) { LightSemaphore_Release(&p->s, 1); }

typedef struct { void (*fn)(void *); void *arg; } TStart;
static void tstart(void *p) { TStart s = *(TStart *)p; free(p); s.fn(s.arg); }
void plat_thread_start(void (*fn)(void *), void *arg, int stack_kb) {
    TStart *s = malloc(sizeof *s); s->fn = fn; s->arg = arg;
    int st = stack_kb <= 64 ? 32 * 1024 : 256 * 1024;
    /* small stacks = timer helper: above the guest threads */
    Thread t = threadCreate(tstart, s, st, stack_kb <= 64 ? 0x2E : 0x31, 0, true);
    if (!t) plat_fatal("threadCreate failed");
}

/* ---------------------------------------------------------------- ROM (streamed, page cache) */
static FILE *romfp; static uint32_t romsize;
#define PAGE 0x10000
#define NPAGES 96
static uint8_t *pages; static int32_t page_id[NPAGES]; static uint32_t page_age[NPAGES], age_ctr;
static LightLock rom_lock; static unsigned rom_errors;
uint32_t plat_rom_size(void) { return romsize; }
static uint8_t *rom_page(uint32_t pid) {
    int best = 0;
    for (int i = 0; i < NPAGES; i++) {
        if (page_id[i] == (int32_t)pid) { page_age[i] = ++age_ctr; return pages + (size_t)i * PAGE; }
        if (page_age[i] < page_age[best]) best = i;
    }
    uint8_t *p = pages + (size_t)best * PAGE;
    /* a failed or short SD read must not stay in the cache: everything loaded from that page would be wrong from then
     * on (sprites turning into other data).  Checked, retried, the file reopened; a page is cached only when complete */
    uint32_t off = pid * PAGE, want = romsize - off < PAGE ? romsize - off : PAGE;
    page_id[best] = -1;
    for (int tries = 0; ; tries++) {
        size_t n = 0;
#ifdef TEST_ROMFAIL   /* test build: every 9th page read fails */
        { static int k; if (++k % 9 == 0) { memset(p, 0xEE, want); goto failed; } }
#endif
        if (romfp && fseek(romfp, (long)off, SEEK_SET) == 0) n = fread(p, 1, want, romfp);
        if (n == want) { if (tries) plat_log("ROM read ok after %d retries (page %lX)", tries, (unsigned long)pid); break; }
#ifdef TEST_ROMFAIL
failed:
#endif
        rom_errors++;
        plat_log("ROM read error: page %lX got %u of %lu bytes, try %d", (unsigned long)pid, (unsigned)n, (unsigned long)want, tries);
        svcSleepThread(tries < 5 ? 20000000LL : 250000000LL);
        if (romfp) fclose(romfp);
        romfp = fopen(BASE_DIR "sc64.z64", "rb");
        if (romfp) setvbuf(romfp, NULL, _IONBF, 0);
        if (tries >= 40) plat_fatal("SD card: can't read sc64.z64");
    }
    if (want < PAGE) memset(p + want, 0, PAGE - want);
    page_id[best] = pid; page_age[best] = ++age_ctr;
    return p;
}
void plat_rom_read(uint32_t off, void *dst, uint32_t len) {
    LightLock_Lock(&rom_lock);
    uint8_t *d = dst;
    while (len) {
        uint32_t po = off % PAGE, n = PAGE - po;
        if (n > len) n = len;
        if (off >= romsize) memset(d, 0, n);
        else memcpy(d, rom_page(off / PAGE) + po, n);
        d += n; off += n; len -= n;
    }
    LightLock_Unlock(&rom_lock);
}

/* ---------------------------------------------------------------- video */
static u16 *shadow;            /* bottom screen image, already rotated (240 x 320): the shown one */
static u16 *shadow_work, *shadow_top_work;   /* the screen thread rotates into these, then swaps them in */
static LightLock shadow_lock;  /* held while the main loop copies the shown images, and for the swap */
static volatile int frame_ready;
static uint32_t shot_at[64]; static int nshots;
static long quit_at; static volatile int test_quit;
static u16 *shadow_top;   /* top screen image, rotated (240 x 400) */
static void save_bmp(const char *p, const u16 *src, int w) {   /* src: rotated screen image (w x 240) */
    FILE *f = fopen(p, "wb"); if (!f) return;
    int h = 240; uint32_t sz = 54 + w * h * 3;
    uint8_t hd[54] = {'B', 'M'};
    memcpy(hd + 2, &sz, 4); hd[10] = 54; hd[14] = 40; memcpy(hd + 18, &w, 4); int nh = -h; memcpy(hd + 22, &nh, 4); hd[26] = 1; hd[28] = 24;
    fwrite(hd, 1, 54, f);
    static uint8_t row[400 * 3];
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) { u16 v = src[x * 240 + 239 - y]; int r = (v >> 11) & 31, g = (v >> 6) & 31, b = (v >> 1) & 31;
            row[x * 3] = b << 3; row[x * 3 + 1] = g << 3; row[x * 3 + 2] = r << 3; }
        fwrite(row, 1, w * 3, f);
    }
    fclose(f);
}
static void save_shot(void) {
    char p[96]; sprintf(p, BASE_DIR "shots/f%05llu.bmp", (unsigned long long)g_vi_count);
    save_bmp(p, shadow, 320);
    sprintf(p, BASE_DIR "shots/t%05llu.bmp", (unsigned long long)g_vi_count);
    save_bmp(p, shadow_top, 400);
    plat_log("shot %s", p);
}
extern unsigned a_drops, a_underruns; static unsigned blit_drops;
void plat_vi_tick(void) {
    if (g_vi_count % 600 == 0) { static unsigned bd; plat_log("audio drops %u underruns %u, frames dropped by the screen thread %u", a_drops, a_underruns, blit_drops - bd); bd = blit_drops; }
    if (quit_at && (long)g_vi_count >= quit_at) test_quit = 1;   /* test script: the main loop shuts down cleanly */
}
static u16 lay_bot[320 * 240], lay_top[400 * 240];
static volatile int top_ready, blit_busy, blit_core1;
static LightSemaphore blit_sem;
/* 3DS framebuffers are column-major: (x, y) -> [x * 240 + 239 - y]; rotate in bands of 8 rows (cache) */
static void rotate(const u16 *src, u16 *dst, int w) {
    for (int y0 = 0; y0 < 240; y0 += 8) {
        const u16 *s = src + y0 * w;
        for (int x = 0; x < w; x++) {
            u16 *d = dst + x * 240 + 239 - y0;
            d[0] = s[x]; d[-1] = s[w + x]; d[-2] = s[2 * w + x]; d[-3] = s[3 * w + x];
            d[-4] = s[4 * w + x]; d[-5] = s[5 * w + x]; d[-6] = s[6 * w + x]; d[-7] = s[7 * w + x];
        }
    }
}
static uint32_t blit_fb; static int blit_w, blit_h;
/* the screen thread (core 1) is still reading this colour image: the renderer must not draw into it yet */
int plat_fb_busy(uint32_t fb) { return blit_busy && ((blit_fb ^ fb) & 0x7FFFFF) == 0; }
static void blit_frame(void) {
    layout_compose(blit_fb, blit_w, blit_h, lay_bot, lay_top);
    rotate(lay_bot, shadow_work, 320);
    static u16 last_top[400 * 240]; static int have_top; int top_new = 0;
    if (!have_top || memcmp(last_top, lay_top, sizeof last_top)) {   /* the top screen changes rarely */
        memcpy(last_top, lay_top, sizeof last_top); have_top = 1;
        rotate(lay_top, shadow_top_work, 400); top_new = 1;
    }
    /* publish: the main loop copies the shown images under the same lock (no half-old, half-new pictures) */
    LightLock_Lock(&shadow_lock);
    { u16 *t = shadow; shadow = shadow_work; shadow_work = t; }
    if (top_new) { u16 *t = shadow_top; shadow_top = shadow_top_work; shadow_top_work = t; }
    top_ready = 1;
    frame_ready = 1;
    LightLock_Unlock(&shadow_lock);
}
/* runs on the system core (core 1): the layout and the rotation take no time from the game.  The picture is
 * read while the game draws into its other framebuffer. */
static volatile int blit_exit; static Thread blit_thr;
static void blit_thread(void *p) {
    (void)p;
    for (;;) { LightSemaphore_Acquire(&blit_sem, 1); if (blit_exit) break; blit_frame(); blit_busy = 0; }
    blit_busy = 0;
}
void plat_present(uint32_t fb, int w, int h, int bpp) {
    { extern volatile int g_quit; if (bpp != 16 || g_quit || blit_exit) return; }
    if (blit_busy) { blit_drops++; return; }   /* previous picture still being prepared: drop this one */
    blit_fb = fb; blit_w = w; blit_h = h;
    /* the screen thread composes from a copy taken now (the game may change the picture - single-buffered screens
     * like the briefing, CPU-drawn parts - while core 1 works) */
    { static uint8_t *snap; uint32_t bytes = (uint32_t)w * h * 2;
      if (!snap) snap = malloc(640 * 480 * 2);
      if (snap && bytes <= 640 * 480 * 2) { memcpy(snap, rdram + ((fb & ~3u) & 0x7FFFFF), bytes); layout_set_source(snap); }
      else layout_set_source(NULL); }
    if (blit_core1) { blit_busy = 1; LightSemaphore_Release(&blit_sem, 1); }
    else blit_frame();
    static int next_shot;
    if (next_shot < nshots && g_vi_count >= shot_at[next_shot]) { next_shot++; while (blit_busy) svcSleepThread(1000000); save_shot(); }
}

/* ---------------------------------------------------------------- audio (ndsp) */
#define NBUF 16
#define BUFFR 1024
unsigned a_drops, a_underruns;
static ndspWaveBuf wbuf[NBUF]; static int16_t *abuf; static int wcur, audio_ok, audio_rate;
void plat_audio_push(const int16_t *fr, int n, int rate) {
    if (!audio_ok) return;
    if (rate != audio_rate) { ndspChnSetRate(0, (float)rate); audio_rate = rate; }
    while (n > 0) {
        ndspWaveBuf *b = &wbuf[wcur];
        if (b->status == NDSP_WBUF_QUEUED || b->status == NDSP_WBUF_PLAYING) { a_drops++; return; }   /* overrun: drop */
        {   /* ran dry: pause the channel until 3 buffers are queued again (one short gap instead of crackling) */
            static int refill; int busy = 0;
            for (int i = 0; i < NBUF; i++) busy += wbuf[i].status == NDSP_WBUF_QUEUED || wbuf[i].status == NDSP_WBUF_PLAYING;
            if (!busy && !refill) { a_underruns++; refill = 1; ndspChnSetPaused(0, true); }
            if (refill && busy >= 2) { refill = 0; ndspChnSetPaused(0, false); }
        }
        int m = n > BUFFR ? BUFFR : n;
        int16_t *d = abuf + wcur * BUFFR * 2;
        for (int i = 0; i < m * 2; i++) { int v = fr[i] * 2; d[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }   /* +6 dB */
        DSP_FlushDataCache(d, m * 4);
        b->data_pcm16 = d; b->nsamples = m;
        ndspChnWaveBufAdd(0, b);
        wcur = (wcur + 1) % NBUF;
        fr += m * 2; n -= m;
    }
}

/* ---------------------------------------------------------------- input */
static volatile u32 keys_held; static volatile circlePosition cpad;
typedef struct { long frame; uint16_t b; int8_t x, y; } InEv;
static InEv in_ev[2048]; static int n_in;
static struct { long frame; int down, x, y; } tc_ev[2048]; static int n_tc;   /* test script taps: "frame T x y" / "frame U" */
void plat_read_pad(PadState *p) {
    if (n_in) {   /* test input script (input.txt): "frame buttonshex x y" */
        memset(p, 0, sizeof *p);
        for (int i = 0; i < n_in; i++) if ((long)g_vi_count >= in_ev[i].frame) { p->buttons = in_ev[i].b; p->x = in_ev[i].x; p->y = in_ev[i].y; }
        return;
    }
    u32 k = keys_held;
    uint16_t b = 0;
    if (k & KEY_A) b |= 0x8000;
    if (k & KEY_B) b |= 0x4000;
    if (k & KEY_START) b |= 0x1000;
    if (k & KEY_DUP) b |= 0x0800;
    if (k & KEY_DDOWN) b |= 0x0400;
    if (k & KEY_DLEFT) b |= 0x0200;
    if (k & KEY_DRIGHT) b |= 0x0100;
    if (k & KEY_SELECT) b |= 0x0020;     /* N64 L */
    if (k & KEY_R) b |= 0x0010;
    if (k & KEY_X) b |= 0x0008;          /* C-up */
    if (k & KEY_Y) b |= 0x0002;          /* C-left */
    p->buttons = b;
    int x = cpad.dx * 80 / 156, y = cpad.dy * 80 / 156;
    if (x > 80) x = 80;
    if (x < -80) x = -80;
    if (y > 80) y = 80;
    if (y < -80) y = -80;
    p->x = (int8_t)x; p->y = (int8_t)y;
}

/* ---------------------------------------------------------------- save */
int plat_save_read(void *buf, int len) { FILE *f = fopen(BASE_DIR "sc64.fla", "rb"); if (!f) return 0; int n = (int)fread(buf, 1, len, f); fclose(f); return n; }
void plat_save_write(const void *buf, int len) { FILE *f = fopen(BASE_DIR "sc64.fla", "wb"); if (!f) return; fwrite(buf, 1, len, f); fclose(f); }
/* port-side data kept beside the FlashRAM image (custom-game saves, rt/game_patches.c) */
int plat_aux_read(void *buf, int len) { FILE *f = fopen(BASE_DIR "sc64_custom.dat", "rb"); if (!f) return 0; int n = (int)fread(buf, 1, len, f); fclose(f); return n; }
void plat_aux_write(const void *buf, int len) { FILE *f = fopen(BASE_DIR "sc64_custom.dat", "wb"); if (!f) return; fwrite(buf, 1, len, f); fclose(f); }

/* ---------------------------------------------------------------- main */
int main(int argc, char **argv) {
    (void)argc; (void)argv;
    t0 = svcGetSystemTick();
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x30);   /* main loop above the game threads (0x31) */
    { extern int g_input_3ds; g_input_3ds = 1; }      /* 3DS button layout (rt/input.c) */
    LightLock_Init(&log_lock); LightLock_Init(&rom_lock);
    gfxInit(GSP_BGR8_OES, GSP_RGB5_A1_OES, false);
    consoleInit(GFX_TOP, NULL);
    FILE *dbg = fopen(BASE_DIR "debug.txt", "r");
    if (dbg) { fclose(dbg); logfp = fopen(BASE_DIR "log.txt", "w"); }
    printf("StarCraft 64 - unofficial 3DS port\n\n");
    {   /* test aids: shots.txt (retrace numbers, "quit N"), input.txt ("frame buttonshex x y") */
        FILE *f = fopen(BASE_DIR "shots.txt", "r"); char ln[64];
        if (f) { while (fgets(ln, sizeof ln, f)) { long v; if (sscanf(ln, "quit %ld", &v) == 1) quit_at = v; else if (sscanf(ln, "%ld", &v) == 1 && nshots < 64) shot_at[nshots++] = (uint32_t)v; } fclose(f); mkdir(BASE_DIR "shots", 0777); }
        f = fopen(BASE_DIR "input.txt", "r");
        if (f) { while (n_in < 2048 && n_tc < 2048 && fgets(ln, sizeof ln, f)) { long fr; unsigned b; int x = 0, y = 0; char ch;
            if (sscanf(ln, "%ld T %d %d", &fr, &x, &y) == 3) { tc_ev[n_tc].frame = fr; tc_ev[n_tc].down = 1; tc_ev[n_tc].x = x; tc_ev[n_tc].y = y; n_tc++; continue; }
            if (sscanf(ln, "%ld %c", &fr, &ch) == 2 && ch == 'U') { tc_ev[n_tc].frame = fr; tc_ev[n_tc].down = 0; n_tc++; continue; }
            if (sscanf(ln, "%ld %x %d %d", &fr, &b, &x, &y) >= 2) { in_ev[n_in].frame = fr; in_ev[n_in].b = (uint16_t)b; in_ev[n_in].x = (int8_t)x; in_ev[n_in].y = (int8_t)y; n_in++; } } fclose(f); }
    }
    romfp = fopen(BASE_DIR "sc64.z64", "rb");
    if (!romfp) {
        printf("Missing " BASE_DIR "sc64.z64\n(your own StarCraft 64 (U) ROM, .z64 byte order)\n\nPress START to exit.\n");
        while (aptMainLoop()) { hidScanInput(); if (hidKeysDown() & KEY_START) break; gspWaitForVBlank(); }
        gfxExit(); return 0;
    }
    setvbuf(romfp, NULL, _IONBF, 0);   /* whole 64 KB pages are read: no stdio buffer in between */
    fseek(romfp, 0, SEEK_END); romsize = (uint32_t)ftell(romfp); fseek(romfp, 0, SEEK_SET);
    pages = malloc((size_t)NPAGES * PAGE);
    for (int i = 0; i < NPAGES; i++) page_id[i] = -1;
    rdram = calloc(1, 8 * 1024 * 1024);
    shadow = calloc(320 * 240, 2); shadow_work = calloc(320 * 240, 2); shadow_top_work = calloc(400 * 240, 2);
    LightLock_Init(&shadow_lock);
    shadow_top = calloc(400 * 240, 2);
    if (!pages || !rdram || !shadow || !shadow_work || !shadow_top_work) { printf("Out of memory\n"); for (;;) gspWaitForVBlank(); }
    if (R_SUCCEEDED(ndspInit())) {
        audio_ok = 1;
        ndspSetOutputMode(NDSP_OUTPUT_STEREO);
        ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
        ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
        audio_rate = 11025; ndspChnSetRate(0, 11025.0f);
        abuf = linearAlloc(NBUF * BUFFR * 4);
        memset(wbuf, 0, sizeof wbuf);
    } else printf("(no audio: run the DSP dumper once)\n");
    /* core 1 for the screen rotation (old 3DS: up to 30% of the system core) */
    LightSemaphore_Init(&blit_sem, 0, 1);
    int lim = 80; while (lim > 30 && R_FAILED(APT_SetAppCpuTimeLimit(lim))) lim -= 10;
    if ((lim > 30 || R_SUCCEEDED(APT_SetAppCpuTimeLimit(30))) && (blit_thr = threadCreate(blit_thread, NULL, 16 * 1024, 0x30, 1, false)) != NULL) blit_core1 = lim;
    plat_log("ROM %u bytes, starting (core 1 time limit %d%%) shots %d quit %ld input %d", romsize, blit_core1, nshots, quit_at, n_in);
    printf("ROM loaded (%lu KB). Starting...\n", (unsigned long)(romsize / 1024));
    os_start();
    while (aptMainLoop()) {
        hidScanInput();
        keys_held = hidKeysHeld();
        { extern int g_cur_ovl; if (g_cur_ovl == 0 && (hidKeysDown() & KEY_SELECT)) break; }   /* menus: SELECT = quit */
        if (test_quit) break;
        circlePosition c; hidCircleRead(&c); cpad = c;
        { touchPosition tp; hidTouchRead(&tp); int down = (keys_held & KEY_TOUCH) != 0;
          
          if (n_tc) { static int ti, td, tx, ty; while (ti < n_tc && (long)g_vi_count >= tc_ev[ti].frame) { td = tc_ev[ti].down; if (td) { tx = tc_ev[ti].x; ty = tc_ev[ti].y; } ti++; break; } down = td; tp.px = (u16)tx; tp.py = (u16)ty; }
          input_touch(down, tp.px, tp.py, (keys_held & KEY_L) != 0); input_l((keys_held & KEY_L) != 0); }
        if (fatal_flag) { printf("\nFATAL: %s\n", fatal_msg); fatal_flag = 0; }
        if (frame_ready) {
            LightLock_Lock(&shadow_lock);
            frame_ready = 0;
            static int top_gfx;
            if (top_ready && !top_gfx && !fatal_flag) { top_gfx = 1; gfxSetScreenFormat(GFX_TOP, GSP_RGB5_A1_OES); gfxSetDoubleBuffering(GFX_TOP, true); }
            if (top_gfx) { u16 *ft = (u16 *)gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL); memcpy(ft, shadow_top, 400 * 240 * 2);}
            u16 *fbb = (u16 *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
            memcpy(fbb, shadow, 320 * 240 * 2);
            LightLock_Unlock(&shadow_lock);
            gfxFlushBuffers();
            gfxSwapBuffers();
        }
        gspWaitForVBlank();
    }
    /* clean exit: park the game thread (it may be inside a service call otherwise), then shut down */
    { extern volatile int g_quit, g_parked; g_quit = 1;
      for (int i = 0; i < 100 && !g_parked; i++) svcSleepThread(10000000LL);
      for (int i = 0; i < 100 && blit_busy; i++) svcSleepThread(10000000LL);
      /* the screen thread (core 1) ends before the shutdown (it could still be composing a picture) */
      if (blit_thr) { blit_exit = 1; LightSemaphore_Release(&blit_sem, 1); threadJoin(blit_thr, 1000000000ULL); threadFree(blit_thr); blit_thr = NULL; } }
    plat_log("exit (audio drops %u underruns %u, ROM read errors %u)", a_drops, a_underruns, rom_errors);
    if (test_quit) plat_log("done");
    if (logfp) fclose(logfp);
    if (audio_ok) ndspExit();
    if (romfp) fclose(romfp);
    gfxExit();
    return 0;
}

void *plat_load_file(const char *name, uint32_t *size) {
    char p[128]; snprintf(p, sizeof p, BASE_DIR "%s", name);
    FILE *f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    void *b = malloc(n); if (b) fread(b, 1, n, f); fclose(f);
    if (size) *size = (uint32_t)n;
    return b;
}

/* one caller (the layout), one file at a time */
int plat_read_at(const char *name, uint32_t off, void *buf, int n) {
    static FILE *f; static char cur[32];
    if (!f || strcmp(cur, name)) {
        char p[128]; snprintf(p, sizeof p, BASE_DIR "%s", name);
        if (f) fclose(f);
        f = fopen(p, "rb"); if (!f) return -1;
        setvbuf(f, NULL, _IONBF, 0);
        snprintf(cur, sizeof cur, "%s", name);
    }
    for (int t = 0; t < 3; t++) if (fseek(f, (long)off, SEEK_SET) == 0 && (int)fread(buf, 1, n, f) == n) return n;
    return 0;
}
