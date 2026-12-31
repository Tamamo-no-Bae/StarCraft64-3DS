/* PC development host (Win32).  Env:
 *   SC_ROM      path of the .z64 (default orig/sc64.z64)
 *   SC_HEADLESS 1 = no window, no audio device
 *   SC_FRAMES   quit after N retraces
 *   SC_SHOT     comma list of retrace numbers to save as shots/fNNNNN.bmp
 *   SC_INPUT    input script: lines "frame buttons(hex) x y" (state held until next line)
 *   SC_LOG      log file (default sc64log.txt)
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <dbghelp.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "rec.h"
#include "plat.h"
#include "os.h"
#include "input.h"
#include "layout.h"

static FILE *g_log;
static CRITICAL_SECTION g_logcs;
static uint8_t *g_rom; static uint32_t g_romsize;
static int g_headless;
static long g_frames_max;
static HWND g_wnd;
static uint32_t g_fbpix[640 * 480];   /* also 400x480 in layout preview */
static int g_fbw = 320, g_fbh = 240;
static volatile int g_newframe;
static char g_shots[1024];
typedef struct { long frame; int down, x, y, l; } TouchEv;   /* input script: "frame T x y", "frame TL x y", "frame U" */
static TouchEv g_tev[8192]; static int g_ntev;
typedef struct { long frame; uint32_t addr; uint16_t val; } Poke;   /* input script: "frame P addr value" (halfword) */
static Poke g_poke[1024]; static int g_npoke;

struct PlatSem { HANDLE h; };
PlatSem *plat_sem_new(int init) { PlatSem *s = malloc(sizeof *s); s->h = CreateSemaphoreA(NULL, init, 0x7FFFFFFF, NULL); return s; }
void plat_sem_wait(PlatSem *s) { WaitForSingleObject(s->h, INFINITE); }
void plat_sem_post(PlatSem *s) { ReleaseSemaphore(s->h, 1, NULL); }
typedef struct { void (*fn)(void *); void *arg; } ThArg;
static DWORD WINAPI th_entry(LPVOID p) { ThArg a = *(ThArg *)p; free(p); a.fn(a.arg); return 0; }
void plat_thread_start(void (*fn)(void *), void *arg, int stack_kb) {
    ThArg *a = malloc(sizeof *a); a->fn = fn; a->arg = arg;
    HANDLE h = CreateThread(NULL, (SIZE_T)stack_kb * 1024 * 4, th_entry, a, 0, NULL);
    CloseHandle(h);
}
uint64_t plat_time_us(void) {
    static LARGE_INTEGER f; LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (uint64_t)(t.QuadPart / f.QuadPart) * 1000000ull + (uint64_t)(t.QuadPart % f.QuadPart) * 1000000ull / f.QuadPart;
}
void plat_sleep_us(uint64_t us) {
    if (us >= 2000) Sleep((DWORD)(us / 1000 - 1));
    uint64_t end = plat_time_us() + (us % 1000) + (us >= 2000 ? 1000 : 0);
    if (us < 2000) end = plat_time_us() + us;
    while (plat_time_us() < end) Sleep(0);
}
void plat_log(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    EnterCriticalSection(&g_logcs);
    fprintf(g_log, "[%7.3f] ", (double)plat_time_us() / 1e6);
    vfprintf(g_log, fmt, ap); fputc('\n', g_log); fflush(g_log);
    LeaveCriticalSection(&g_logcs);
    va_end(ap);
}
void plat_fatal(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    char b[1024]; vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    plat_log("FATAL: %s", b);
    { extern void rec_trace_dump(void); extern void rec_hits_dump(void); rec_trace_dump(); rec_hits_dump(); }
    os_dump();
    fflush(g_log);
    ExitProcess(3);
}

void plat_rom_read(uint32_t off, void *dst, uint32_t len) {
    if (off >= g_romsize) { memset(dst, 0, len); return; }
    if (off + len > g_romsize) { memset((uint8_t *)dst + (g_romsize - off), 0, off + len - g_romsize); len = g_romsize - off; }
    memcpy(dst, g_rom + off, len);
}
uint32_t plat_rom_size(void) { return g_romsize; }

static void save_bmp(const char *path, const uint32_t *px, int w, int h) {
    FILE *f = fopen(path, "wb"); if (!f) return;
    uint32_t sz = 54 + w * h * 4;
    uint8_t hd[54] = {'B', 'M'};
    memcpy(hd + 2, &sz, 4); hd[10] = 54; hd[14] = 40;
    memcpy(hd + 18, &w, 4); int nh = -h; memcpy(hd + 22, &nh, 4);
    hd[26] = 1; hd[28] = 32;
    fwrite(hd, 1, 54, f); fwrite(px, 4, w * h, f); fclose(f);
}

void plat_vi_tick(void) {
    {   /* touch: script events, or the mouse in the window (left = tap/drag, right = L+tap) */
        static int down, x, y, l;
        static int lkey;   /* script "frame LD" / "frame LU": the 3DS L button held / released */
        for (int i = 0; i < g_ntev; i++) if (g_tev[i].frame == (long)g_vi_count) {
            if (g_tev[i].down >= 2) { lkey = g_tev[i].down == 2; continue; }
            down = g_tev[i].down; if (down) { x = g_tev[i].x; y = g_tev[i].y; l = g_tev[i].l; } }
        { extern void input_l(int); if (g_ntev) input_l(lkey); }
        if (g_wnd && !g_headless && GetForegroundWindow() == g_wnd) {
            POINT pt; GetCursorPos(&pt); ScreenToClient(g_wnd, &pt); RECT r; GetClientRect(g_wnd, &r);
            int lb = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0, rb = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
            int mx = pt.x, my = pt.y, inside = pt.x >= 0 && pt.y >= 0 && pt.x < r.right && pt.y < r.bottom;
            if (getenv("SC_LAYOUT")) { mx = pt.x * 400 / r.right - 40; my = pt.y * 480 / r.bottom - 240; inside = mx >= 0 && my >= 0 && mx < 320 && my < 240; }
            else { mx = pt.x * 320 / r.right; my = pt.y * 240 / r.bottom; }
            if ((lb || rb) && inside) { down = 1; x = mx; y = my; l = rb; }
            else if (!g_ntev) down = 0;
        }
        input_touch(down, x, y, l);
    }
    for (int i = 0; i < g_npoke; i++) if (g_poke[i].frame == (long)g_vi_count) MEM_HU(g_poke[i].addr) = g_poke[i].val;
    if (g_frames_max && (long)g_vi_count >= g_frames_max) { plat_log("frame limit reached"); { extern void rec_hits_dump(void); rec_hits_dump(); } os_dump(); fflush(g_log); TerminateProcess(GetCurrentProcess(), 0); }
}
static inline uint32_t c5551(uint16_t v) {
    uint32_t r = (v >> 11) & 31, g = (v >> 6) & 31, b = (v >> 1) & 31;
    return (r << 19 | (r >> 2) << 16) | (g << 11 | (g >> 2) << 8) | (b << 3 | b >> 2);
}
int plat_fb_busy(uint32_t fb) { (void)fb; return 0; }
void plat_present(uint32_t fb, int w, int h, int bpp) {
    if (getenv("SC_LAYOUT") && bpp == 16) {   /* 3DS screen preview: top 400x240 above bottom 320x240 */
        static uint16_t bot[320 * 240], top[400 * 240];
        layout_compose(fb, w, h, bot, top);
        for (int i = 0; i < 400 * 480; i++) g_fbpix[i] = 0;
        for (int y = 0; y < 240; y++) for (int x = 0; x < 400; x++) g_fbpix[y * 400 + x] = c5551(top[y * 400 + x]);
        for (int y = 0; y < 240; y++) for (int x = 0; x < 320; x++) g_fbpix[(240 + y) * 400 + 40 + x] = c5551(bot[y * 320 + x]);
        w = 400; h = 480; g_fbw = w; g_fbh = h;
        goto shots;
    }
    if (w > 640) w = 640;
    if (h > 480) h = 480;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t a = fb + (y * w + x) * (bpp / 8);
            uint32_t p;
            if (bpp == 16) {
                uint16_t v = MEM_HU(a);
                uint32_t r = (v >> 11) & 31, g = (v >> 6) & 31, b = (v >> 1) & 31;
                p = (r << 19 | (r >> 2) << 16) | (g << 11 | (g >> 2) << 8) | (b << 3 | b >> 2);
            } else {
                uint32_t v = MEM_WU(a);
                p = (v >> 8) & 0xFFFFFF;
            }
            g_fbpix[y * w + x] = p;
        }
    g_fbw = w; g_fbh = h;
shots:;
    char key[32]; sprintf(key, ",%llu,", (unsigned long long)g_vi_count);
    if (strstr(g_shots, key)) {
        char p[64]; CreateDirectoryA("shots", NULL);
        sprintf(p, "shots/f%05llu.bmp", (unsigned long long)g_vi_count);
        save_bmp(p, g_fbpix, w, h);
        plat_log("shot %s (fb %08X %dx%d %dbpp)", p, fb, w, h, bpp);
        if (getenv("SC_DUMPRAM")) { char rp[64]; sprintf(rp, "ram_%05llu.bin", (unsigned long long)g_vi_count); FILE *o = fopen(rp, "wb"); for (uint32_t i = 0; i < (8u << 20); i++) fputc(rdram[i ^ 3], o); fclose(o); }
    }
    g_newframe = 1;
    if (g_wnd) InvalidateRect(g_wnd, NULL, FALSE);
}

/* ---------------------------------------------------------------- audio */
#define NAUD 8
static HWAVEOUT g_wo; static WAVEHDR g_wh[NAUD]; static int16_t g_ab[NAUD][8192 * 2]; static int g_ai;
static FILE *g_wav; static long g_wav_n; static int g_loud_logged;
void plat_audio_push(const int16_t *fr, int n, int rate) {
    {
        int peak = 0;
        for (int i = 0; i < n * 2; i++) { int v = fr[i] < 0 ? -fr[i] : fr[i]; if (v > peak) peak = v; }
        static int last_loud;
        int loud = peak > 600;
        if (loud != last_loud) { plat_log("audio %s at vi %llu (peak %d)", loud ? "starts" : "stops", (unsigned long long)g_vi_count, peak); last_loud = loud; }
        if (getenv("SC_WAV")) {
            if (!g_wav) { g_wav = fopen(getenv("SC_WAV"), "wb"); uint8_t h[44] = {0}; fwrite(h, 1, 44, g_wav); }
            fwrite(fr, 4, n, g_wav); g_wav_n += n;
            long pos = ftell(g_wav); fseek(g_wav, 0, SEEK_SET);
            uint32_t dl = g_wav_n * 4, rl = dl + 36, sr = rate, br = rate * 4; uint16_t fmt = 1, ch = 2, ba = 4, bits = 16; uint32_t f16 = 16;
            fwrite("RIFF", 1, 4, g_wav); fwrite(&rl, 4, 1, g_wav); fwrite("WAVEfmt ", 1, 8, g_wav); fwrite(&f16, 4, 1, g_wav);
            fwrite(&fmt, 2, 1, g_wav); fwrite(&ch, 2, 1, g_wav); fwrite(&sr, 4, 1, g_wav); fwrite(&br, 4, 1, g_wav);
            fwrite(&ba, 2, 1, g_wav); fwrite(&bits, 2, 1, g_wav); fwrite("data", 1, 4, g_wav); fwrite(&dl, 4, 1, g_wav);
            fseek(g_wav, pos, SEEK_SET);
        }
    }
    if (g_headless) return;
    if (!g_wo) {
        WAVEFORMATEX wf = {WAVE_FORMAT_PCM, 2, (DWORD)rate, (DWORD)rate * 4, 4, 16, 0};
        if (waveOutOpen(&g_wo, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) { g_headless = 1; return; }
    }
    WAVEHDR *h = &g_wh[g_ai];
    if (h->dwFlags & WHDR_PREPARED) {
        if (!(h->dwFlags & WHDR_DONE)) return;   /* overrun: drop */
        waveOutUnprepareHeader(g_wo, h, sizeof *h);
    }
    if (n > 8192) n = 8192;
    memcpy(g_ab[g_ai], fr, n * 4);
    memset(h, 0, sizeof *h);
    h->lpData = (LPSTR)g_ab[g_ai]; h->dwBufferLength = n * 4;
    waveOutPrepareHeader(g_wo, h, sizeof *h);
    waveOutWrite(g_wo, h, sizeof *h);
    g_ai = (g_ai + 1) % NAUD;
}

/* ---------------------------------------------------------------- input */
typedef struct { long frame; uint16_t b; int8_t x, y; } InEv;
static InEv g_in[4096]; static int g_nin;
void plat_read_pad(PadState *p) {
    memset(p, 0, sizeof *p);
    for (int i = 0; i < g_nin; i++) if ((long)g_vi_count >= g_in[i].frame) { p->buttons = g_in[i].b; p->x = g_in[i].x; p->y = g_in[i].y; }
    if (g_wnd && !g_headless && GetForegroundWindow() == g_wnd) {
        static const struct { int vk; uint16_t b; } map[] = {
            {'X', 0x8000}, {'C', 0x4000}, {'Z', 0x2000}, {VK_RETURN, 0x1000},
            {'I', 0x0800}, {'K', 0x0400}, {'J', 0x0200}, {'L', 0x0100},
            {'Q', 0x0020}, {'W', 0x0010},
            {'T', 0x0008}, {'G', 0x0004}, {'F', 0x0002}, {'H', 0x0001}};
        for (unsigned i = 0; i < sizeof map / sizeof map[0]; i++) if (GetAsyncKeyState(map[i].vk) & 0x8000) p->buttons |= map[i].b;
        if (GetAsyncKeyState(VK_LEFT) & 0x8000) p->x = -80;
        if (GetAsyncKeyState(VK_RIGHT) & 0x8000) p->x = 80;
        if (GetAsyncKeyState(VK_UP) & 0x8000) p->y = 80;
        if (GetAsyncKeyState(VK_DOWN) & 0x8000) p->y = -80;
    }
}

/* ---------------------------------------------------------------- save */
int plat_save_read(void *buf, int len) { FILE *f = fopen("sc64.fla", "rb"); if (!f) return 0; int n = (int)fread(buf, 1, len, f); fclose(f); return n; }
void plat_save_write(const void *buf, int len) { FILE *f = fopen("sc64.fla", "wb"); if (!f) return; fwrite(buf, 1, len, f); fclose(f); }
/* port-side data kept beside the FlashRAM image (custom-game saves, rt/game_patches.c) */
int plat_aux_read(void *buf, int len) { FILE *f = fopen("sc64_custom.dat", "rb"); if (!f) return 0; int n = (int)fread(buf, 1, len, f); fclose(f); return n; }
void plat_aux_write(const void *buf, int len) { FILE *f = fopen("sc64_custom.dat", "wb"); if (!f) return; fwrite(buf, 1, len, f); fclose(f); }

/* ---------------------------------------------------------------- window */
static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_PAINT) {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        BITMAPINFO bi = {0};
        bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = g_fbw; bi.bmiHeader.biHeight = -g_fbh;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
        RECT r; GetClientRect(h, &r);
        StretchDIBits(dc, 0, 0, r.right, r.bottom, 0, 0, g_fbw, g_fbh, g_fbpix, &bi, DIB_RGB_COLORS, SRCCOPY);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_DESTROY) { ExitProcess(0); }
    return DefWindowProcA(h, m, w, l);
}

/* SC_WATCHREC=addr: page-protection watchpoint on an RDRAM word in the recompiled build */
static uint8_t *g_wp_page; static uintptr_t g_wp_lo, g_wp_hi; static int g_wp_n;
static LONG WINAPI wp_handler(EXCEPTION_POINTERS *e) {
    DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_ACCESS_VIOLATION && g_wp_page && e->ExceptionRecord->ExceptionInformation[0] == 1) {
        uintptr_t a = (uintptr_t)e->ExceptionRecord->ExceptionInformation[1];
        if (a >= (uintptr_t)g_wp_page && a < (uintptr_t)g_wp_page + 4096) {
            if (a >= g_wp_lo && a < g_wp_hi && g_wp_n < 60) {
                g_wp_n++;
                HANDLE pr = GetCurrentProcess();
                char buf[sizeof(SYMBOL_INFO) + 256]; SYMBOL_INFO *si = (SYMBOL_INFO *)buf;
                memset(buf, 0, sizeof buf); si->SizeOfStruct = sizeof(SYMBOL_INFO); si->MaxNameLen = 255;
                DWORD64 disp = 0;
                const char *nm = SymFromAddr(pr, (DWORD64)e->ExceptionRecord->ExceptionAddress, &disp, si) ? si->Name : "?";
                { extern const FuncEntry rec_ftable[]; extern const int rec_ftable_count;
                  extern const FuncEntry *const rec_otables[]; extern const int rec_otable_counts[]; extern int g_cur_ovl;
                  uintptr_t rip = (uintptr_t)e->ExceptionRecord->ExceptionAddress, best = 0; uint32_t ba = 0; int bo = -1;
                  for (int i = 0; i < rec_ftable_count; i++) { uintptr_t f = (uintptr_t)rec_ftable[i].fn; if (f <= rip && f > best) { best = f; ba = rec_ftable[i].addr; bo = -1; } }
                  if (g_cur_ovl >= 0) for (int i = 0; i < rec_otable_counts[g_cur_ovl]; i++) { uintptr_t f = (uintptr_t)rec_otables[g_cur_ovl][i].fn; if (f <= rip && f > best) { best = f; ba = rec_otables[g_cur_ovl][i].addr; bo = g_cur_ovl; } }
                  static char nb[64]; sprintf(nb, "%s%08X", bo >= 0 ? "ovl:" : "f_", ba); nm = nb; disp = rip - best; }
                plat_log("watch write by %s+0x%llx (vi %llu)", nm, (unsigned long long)disp, (unsigned long long)g_vi_count);
            }
            DWORD old; VirtualProtect(g_wp_page, 4096, PAGE_READWRITE, &old);
            e->ContextRecord->EFlags |= 0x100;   /* single step, then re-protect */
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (code == EXCEPTION_SINGLE_STEP && g_wp_page) {
        DWORD old; VirtualProtect(g_wp_page, 4096, PAGE_READONLY, &old);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
static void wp_arm(void) {
    if (!getenv("SC_WATCHREC")) return;
    uint32_t a = (uint32_t)strtoul(getenv("SC_WATCHREC"), NULL, 16);
    uintptr_t host = (uintptr_t)rdram + ((a & ~3u) & RDMASK);
    g_wp_lo = host; g_wp_hi = host + 4;
    g_wp_page = (uint8_t *)(host & ~(uintptr_t)4095);
    SymInitialize(GetCurrentProcess(), NULL, TRUE);
    AddVectoredExceptionHandler(1, wp_handler);
    DWORD old; VirtualProtect(g_wp_page, 4096, PAGE_READONLY, &old);
    plat_log("watchpoint on %08X", a);
}

static LONG WINAPI crash_handler(EXCEPTION_POINTERS *e) {
    {
        HANDLE pr = GetCurrentProcess(); SymInitialize(pr, NULL, TRUE);
        char buf[sizeof(SYMBOL_INFO) + 256]; SYMBOL_INFO *si = (SYMBOL_INFO *)buf;
        memset(buf, 0, sizeof buf); si->SizeOfStruct = sizeof(SYMBOL_INFO); si->MaxNameLen = 255;
        DWORD64 disp = 0;
        if (SymFromAddr(pr, (DWORD64)e->ExceptionRecord->ExceptionAddress, &disp, si)) plat_log("crash in %s+0x%llx", si->Name, (unsigned long long)disp);
        CONTEXT *cx = e->ContextRecord;
        plat_log("rax %llx rbx %llx rcx %llx rdx %llx rsi %llx rdi %llx r8 %llx", cx->Rax, cx->Rbx, cx->Rcx, cx->Rdx, cx->Rsi, cx->Rdi, cx->R8);
    }
    plat_log("HOST CRASH code %08lX at %p (module base %p) addr %p", e->ExceptionRecord->ExceptionCode,
             e->ExceptionRecord->ExceptionAddress, (void *)GetModuleHandle(NULL),
             e->ExceptionRecord->NumberParameters > 1 ? (void *)e->ExceptionRecord->ExceptionInformation[1] : NULL);
    { extern volatile uint32_t g_gfx_cmd, g_gfx_w0, g_gfx_w1; extern volatile int g_in_gfx;
      plat_log("in gfx %d, last cmd %08X: %08X %08X", g_in_gfx, g_gfx_cmd, g_gfx_w0, g_gfx_w1); }
    { extern void rec_trace_dump(void); rec_trace_dump(); }
    os_dump();
    fflush(g_log);
    ExitProcess(4);
    return EXCEPTION_EXECUTE_HANDLER;
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    SetUnhandledExceptionFilter(crash_handler);
    InitializeCriticalSection(&g_logcs);
    const char *lp = getenv("SC_LOG");
    g_log = fopen(lp ? lp : "sc64log.txt", "w");
    const char *rp = getenv("SC_ROM"); if (!rp) rp = "orig/sc64.z64";
    FILE *f = fopen(rp, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", rp); return 1; }
    fseek(f, 0, SEEK_END); g_romsize = ftell(f); fseek(f, 0, SEEK_SET);
    g_rom = malloc(g_romsize); fread(g_rom, 1, g_romsize, f); fclose(f);
    { extern int g_input_3ds; g_input_3ds = getenv("SC_LAYOUT") != NULL; }
    g_headless = getenv("SC_HEADLESS") && atoi(getenv("SC_HEADLESS"));
    g_frames_max = getenv("SC_FRAMES") ? atol(getenv("SC_FRAMES")) : 0;
    snprintf(g_shots, sizeof g_shots, ",%s,", getenv("SC_SHOT") ? getenv("SC_SHOT") : "");
    if (getenv("SC_INPUT")) {
        FILE *in = fopen(getenv("SC_INPUT"), "r");
        char ln[256];
        while (in && fgets(ln, sizeof ln, in) && g_nin < 4096) {
            long fr; unsigned b; int x = 0, y = 0;
            if (ln[0] == '#') continue;
            { long fr; int x, y; if (g_ntev < 8192) {
                if (sscanf(ln, "%ld TL %d %d", &fr, &x, &y) == 3) { g_tev[g_ntev++] = (TouchEv){fr, 1, x, y, 1}; continue; }
                if (sscanf(ln, "%ld T %d %d", &fr, &x, &y) == 3) { g_tev[g_ntev++] = (TouchEv){fr, 1, x, y, 0}; continue; }
                char lu[3]; if (sscanf(ln, "%ld L%2[DU]", &fr, lu) == 2) { g_tev[g_ntev++] = (TouchEv){fr, lu[0] == 'D' ? 2 : 3, 0, 0, 0}; continue; }
                char u; if (sscanf(ln, "%ld %c", &fr, &u) == 2 && u == 'U') { g_tev[g_ntev++] = (TouchEv){fr, 0, 0, 0, 0}; continue; } } }
            { long fr; unsigned a, v; if (sscanf(ln, "%ld P %x %x", &fr, &a, &v) == 3 && g_npoke < 1024) { g_poke[g_npoke].frame = fr; g_poke[g_npoke].addr = a; g_poke[g_npoke].val = v; g_npoke++; continue; } }
            if (sscanf(ln, "%ld %x %d %d", &fr, &b, &x, &y) >= 2) { g_in[g_nin].frame = fr; g_in[g_nin].b = b; g_in[g_nin].x = x; g_in[g_nin].y = y; g_nin++; }
        }
        if (in) fclose(in);
    }
    rdram = VirtualAlloc(NULL, 8 * 1024 * 1024, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    { extern int g_interp; g_interp = getenv("SC_INTERP") && atoi(getenv("SC_INTERP")); }
    { extern uint32_t rec_arg_addr; rec_arg_addr = getenv("SC_ARGS") ? (uint32_t)strtoul(getenv("SC_ARGS"), NULL, 16) : 0; }
    { extern uint32_t rec_break_addr; rec_break_addr = getenv("SC_BREAK") ? (uint32_t)strtoul(getenv("SC_BREAK"), NULL, 16) : 0; }
    { extern uint32_t g_watch_addr; g_watch_addr = getenv("SC_WATCHADDR") ? (uint32_t)strtoul(getenv("SC_WATCHADDR"), NULL, 16) : 0; }
    { extern int rec_slow; rec_slow = getenv("SC_SLOW") ? atoi(getenv("SC_SLOW")) : 0; }
    { extern int rec_divert_shallow; rec_divert_shallow = getenv("SC_SHALLOW") != NULL; }
    if (getenv("SC_DIVERT")) {   /* ranges lo-hi,lo-hi: run these functions in the interpreter */
        extern uint8_t *rec_divert_map; rec_divert_map = calloc(1, 0x80000);
        const char *p = getenv("SC_DIVERT");
        while (*p) { unsigned lo, hi; int n = 0; if (sscanf(p, "%x-%x%n", &lo, &hi, &n) < 2) break;
            for (unsigned a = lo; a < hi; a += 4) rec_divert_map[(a >> 2) & 0x7FFFF] = 1;
            p += n; if (*p == ',') p++; }
    }
    plat_log("ROM %s, %u bytes", rp, g_romsize);
    if (!g_headless) {
        WNDCLASSA wc = {0}; wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandle(NULL);
        wc.lpszClassName = "sc64"; wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        RegisterClassA(&wc);
        RECT r = {0, 0, 640, 480}; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        g_wnd = CreateWindowA("sc64", "StarCraft 64 (recompiled)", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
                              r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    }
    wp_arm();
    os_start();
    if (g_headless) { extern void rec_trace_dump(void); for (;;) { Sleep(2000); rec_trace_dump(); os_dump(); } }
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    return 0;
}

void *plat_load_file(const char *name, uint32_t *size) {
    FILE *f = fopen(name, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    void *b = malloc(n); if (b) fread(b, 1, n, f); fclose(f);
    if (size) *size = (uint32_t)n;
    return b;
}

/* one caller (the layout), one file at a time */
int plat_read_at(const char *name, uint32_t off, void *buf, int n) {
    static FILE *f; static char cur[32];
    if (!f || strcmp(cur, name)) {
        char p[128]; snprintf(p, sizeof p, "%s", name);
        if (f) fclose(f);
        f = fopen(p, "rb"); if (!f) return -1;
        setvbuf(f, NULL, _IONBF, 0);
        snprintf(cur, sizeof cur, "%s", name);
    }
    for (int t = 0; t < 3; t++) if (fseek(f, (long)off, SEEK_SET) == 0 && (int)fread(buf, 1, n, f) == n) return n;
    return 0;
}
