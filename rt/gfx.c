/* RSP S2DEX2 (F3DEX2-family 2D microcode) HLE + software RDP.
 * Renders straight into the game's RDRAM colour image, like the real RDP. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rec.h"
#include "plat.h"
#include "os.h"
#include "gfx.h"

static uint32_t seg[16];
static int g_dldump;
/* ALPHA_CVG_SEL: coverage comes from alpha, so alpha-0 pixels are not written (1/2-cycle modes) */
#define CVG_ZERO_SKIP ((oml & 0x2000) != 0)
static void ring_dump(const char *why);
static uint32_t segaddr(uint32_t a) { return ((seg[(a >> 24) & 15] + (a & 0xFFFFFF)) & 0x7FFFFF) | 0x80000000u; }

/* ---------------------------------------------------------------- RDP state */
typedef struct { int fmt, siz, line, tmem, pal, cmt, maskt, shiftt, cms, masks, shifts; int uls, ult, lrs, lrt; } Tile;
static Tile tiles[8];
static uint8_t tmem[4096];
static uint32_t timg_addr; static int timg_fmt, timg_siz, timg_width;
static uint32_t cimg_addr; static int cimg_width, cimg_siz;
static uint32_t omh, oml;           /* othermode hi/lo */
static uint32_t comb_hi, comb_lo;
static uint32_t fill_color, prim_color, env_color, blend_color, fog_color;
static int scis_x0, scis_y0, scis_x1, scis_y1;   /* 10.2 */
static uint32_t rdphalf1, rdphalf2;
static int prim_lod;
uint64_t g_rdp_qclk;   /* estimated RDP time, quarter clocks at 62.5 MHz */
static void rdp_cost(int w, int h, int ct, int blend_rd) {
    if (w <= 0 || h <= 0) return;
    uint64_t px = (uint64_t)w * h;
    int q = ct == 3 ? 1 : ct == 2 ? 1 : ct == 1 ? 8 : 4;   /* fill/copy 4 px/clk, 2-cycle 2 clk, 1-cycle 1 clk */
    if (blend_rd && ct < 2) q += 4;                          /* framebuffer read for blending */
    g_rdp_qclk += px * q;
}

/* 3DS: a 640-wide colour image is shown halved.  Rendering only even pixels/rows (DEC) made the thin menu
 * text unreadable, so menus are rendered in full and averaged 2x2 (rt/layout.c); SC_DEC builds keep it. */
#if defined(__3DS__) && defined(SC_DEC)
#define DEC (cimg_width >= 640)
#elif defined(__3DS__)
static int g_dec;   /* set while a very large 640-wide background layer is drawn (see draw_bg_inner) */
#define DEC g_dec
#else
#define DEC 0
#endif
#define EVEN_UP(v) ((v) + ((v) & 1))
static int cc_fast;   /* combiner output = TEXEL0 (rgb+alpha), possibly passed through cycle 2 */
static void classify_combine(void) {
    uint32_t h = comb_hi, l = comb_lo;
    int c0 = (h >> 15) & 31, d0 = (l >> 15) & 7, Ac = (h >> 9) & 7, Ad = (l >> 9) & 7;
    int c1 = h & 31, d1 = (l >> 6) & 7, Ac1 = (l >> 18) & 7, Ad1 = l & 7;
    int first = c0 >= 16 && d0 == 1 && Ac == 7 && Ad == 1;
    int second = c1 >= 16 && d1 == 0 && Ac1 == 7 && Ad1 == 0;
    cc_fast = first ? (second ? 2 : 1) : 0;   /* 1: cycle 1 only, 2: both cycles */
}
/* inputs: 2 = texel1, 7/9 for alpha-C: comb alpha / tex1 alpha; texel1 only matters in 2-cycle mode */
static int cc_uses_tex1(void) {
    uint32_t h = comb_hi, l = comb_lo;
    int a0 = (h >> 20) & 15, c0 = (h >> 15) & 31, b0 = (l >> 28) & 15, d0 = (l >> 15) & 7;
    int a1 = (h >> 5) & 15, c1 = h & 31, b1 = (l >> 24) & 15, d1 = (l >> 6) & 7;
    int Aa = (h >> 12) & 7, Ac = (h >> 9) & 7, Ab = (l >> 12) & 7, Ad = (l >> 9) & 7;
    int Aa1 = (l >> 21) & 7, Ac1 = (l >> 18) & 7, Ab1 = (l >> 3) & 7, Ad1 = l & 7;
    return a0 == 2 || b0 == 2 || c0 == 2 || c0 == 9 || d0 == 2 || a1 == 2 || b1 == 2 || c1 == 2 || c1 == 9 || d1 == 2 ||
           Aa == 2 || Ab == 2 || Ac == 2 || Ad == 2 || Aa1 == 2 || Ab1 == 2 || Ac1 == 2 || Ad1 == 2;
}


#define CYCLE_TYPE ((omh >> 20) & 3)   /* 0 1cyc, 1 2cyc, 2 copy, 3 fill */
#define TLUT_EN ((omh >> 15) & 1)
#define TLUT_IA ((omh >> 14) & 1)

/* ---------------------------------------------------------------- framebuffer access */
static inline void fb_get(int x, int y, int *r, int *g, int *b) {
    if (cimg_siz == 2) {
        uint16_t v = MEM_HU(cimg_addr + (y * cimg_width + x) * 2);
        *r = ((v >> 11) & 31) << 3; *g = ((v >> 6) & 31) << 3; *b = ((v >> 1) & 31) << 3;
    } else {
        uint32_t v = MEM_WU(cimg_addr + (y * cimg_width + x) * 4);
        *r = v >> 24; *g = (v >> 16) & 255; *b = (v >> 8) & 255;
    }
}
static inline void fb_put(int x, int y, int r, int g, int b) {
    if (cimg_siz == 2) MEM_HU(cimg_addr + (y * cimg_width + x) * 2) = (uint16_t)(((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | 1);
    else MEM_WU(cimg_addr + (y * cimg_width + x) * 4) = ((uint32_t)r << 24) | (g << 16) | (b << 8) | 0xFF;
}

/* ---------------------------------------------------------------- TMEM loads */
static void load_tlut(int tile, int sl, int tl, int sh, int th) {
    Tile *t = &tiles[tile];
    int n = ((sh >> 2) - (sl >> 2)) + 1;
    uint32_t src = timg_addr + ((tl >> 2) * timg_width + (sl >> 2)) * 2;
    int base = t->tmem * 8;
    for (int i = 0; i < n; i++) {
        uint16_t v = MEM_HU(src + i * 2);
        int a = (base + i * 8) & 0xFFF;
        tmem[a] = v >> 8; tmem[a + 1] = (uint8_t)v;
    }
}

static void load_block(int tile, int sl, int tl, int sh, int dxt) {
    Tile *t = &tiles[tile];
    int bpp = timg_siz == 0 ? 4 : 8 << (timg_siz - 1);   /* bits */
    int texels = sh - sl + 1;
    int bytes = (texels * bpp + 7) / 8;
    bytes = (bytes + 7) & ~7;
    uint32_t src = timg_addr + ((tl * timg_width + sl) * bpp) / 8;
    int base = t->tmem * 8;
    int line_acc = 0;
    for (int w = 0; w < bytes / 8; w++) {
        int odd = (line_acc >> 11) & 1;
        for (int b = 0; b < 8; b++) {
            int ta = base + w * 8 + b;
            if (odd) ta ^= (timg_siz == 3 ? 8 : 4);
            if (timg_siz == 3) {
                /* RGBA32: split hi/lo halves (TMEM low/high banks) */
                int di = w * 8 + b;  /* byte in source */
                int texel = di / 4, part = di % 4;
                int tb = base + texel * 2 + (part & 1);
                if (odd) tb ^= 4;
                tmem[((part < 2) ? tb : tb + 2048) & 0xFFF] = MEM_BU(src + di);
                continue;
            }
            tmem[ta & 0xFFF] = MEM_BU(src + w * 8 + b);
        }
        line_acc += dxt;
    }
}

static void load_tile(int tile, int sl, int tl, int sh, int th) {
    Tile *t = &tiles[tile];
    int s0 = sl >> 2, t0 = tl >> 2, s1 = sh >> 2, t1 = th >> 2;
    int bpp = timg_siz == 0 ? 4 : 8 << (timg_siz - 1);
    int base = t->tmem * 8, line = t->line * 8;
    for (int y = t0; y <= t1; y++) {
        int row = y - t0;
        if (timg_siz == 3) {
            for (int x = s0; x <= s1; x++) {
                uint32_t a = timg_addr + (y * timg_width + x) * 4;
                int ta = base + row * line / 2 + (x - s0) * 2;  /* line counts both halves */
                if (row & 1) ta ^= 4;
                tmem[ta & 0x7FF] = MEM_BU(a); tmem[(ta + 1) & 0x7FF] = MEM_BU(a + 1);
                tmem[((ta & 0x7FF) + 2048)] = MEM_BU(a + 2); tmem[((ta + 1) & 0x7FF) + 2048] = MEM_BU(a + 3);
            }
            continue;
        }
        int nbytes = ((s1 - s0 + 1) * bpp + 7) / 8;
        uint32_t src = timg_addr + (y * timg_width * bpp + s0 * bpp) / 8;
        for (int b = 0; b < nbytes; b++) {
            int ta = base + row * line + b;
            if (row & 1) ta ^= 4;
            tmem[ta & 0xFFF] = MEM_BU(src + b);
        }
    }
    t->uls = sl; t->ult = tl; t->lrs = sh; t->lrt = th;
}

/* ---------------------------------------------------------------- texel fetch -> RGBA8 */
static inline uint32_t rgba5551(uint16_t v) {
    int r = (v >> 11) & 31, g = (v >> 6) & 31, b = (v >> 1) & 31;
    return ((r << 3 | r >> 2) << 24) | ((g << 3 | g >> 2) << 16) | ((b << 3 | b >> 2) << 8) | ((v & 1) ? 255 : 0);
}
static inline uint32_t ia16(uint16_t v) { int i = v >> 8, a = v & 255; return (i << 24) | (i << 16) | (i << 8) | a; }
static inline uint32_t tlut_entry(int idx) {
    int a = (0x800 + idx * 8) & 0xFFF;
    uint16_t v = (tmem[a] << 8) | tmem[a + 1];
    return TLUT_IA ? ia16(v) : rgba5551(v);
}

static int wrap_coord(int c, int mask, int mirror, int clamp, int lo, int hi) {
    if (clamp || !mask) {
        if (clamp) { if (c < lo) c = lo; if (c > hi) c = hi; }
    }
    if (mask) {
        int m = (1 << mask) - 1;
        if (mirror && (c >> mask) & 1) c = m - (c & m); else c &= m;
    }
    return c;
}

static uint32_t fetch(Tile *t, int s, int tt) {
    /* s, tt: integer texel coords relative to the tile origin */
    s = wrap_coord(s, t->masks, t->cms & 1, (t->cms & 2) || !t->masks, 0, (t->lrs - t->uls) >> 2);
    tt = wrap_coord(tt, t->maskt, t->cmt & 1, (t->cmt & 2) || !t->maskt, 0, (t->lrt - t->ult) >> 2);
    int base = t->tmem * 8, line = t->line * 8;
    int x4 = (tt & 1) ? 4 : 0;
    switch (t->siz) {
    case 0: { /* 4-bit */
        int a = (base + tt * line + (s >> 1)) ^ x4;
        int v = tmem[a & 0xFFF]; v = (s & 1) ? v & 15 : v >> 4;
        if (t->fmt == 2 || TLUT_EN) return tlut_entry(t->pal * 16 + v);
        if (t->fmt == 3) { int i = (v >> 1) * 255 / 7, al = (v & 1) ? 255 : 0; return (i << 24) | (i << 16) | (i << 8) | al; }
        int i = v * 17; return (i << 24) | (i << 16) | (i << 8) | i;
    }
    case 1: { /* 8-bit */
        int a = (base + tt * line + s) ^ x4;
        int v = tmem[a & 0xFFF];
        if (t->fmt == 2 || TLUT_EN) return tlut_entry(v);
        if (t->fmt == 3) { int i = (v >> 4) * 17, al = (v & 15) * 17; return (i << 24) | (i << 16) | (i << 8) | al; }
        return (v << 24) | (v << 16) | (v << 8) | v;
    }
    case 2: { /* 16-bit */
        int a = (base + tt * line + s * 2) ^ x4;
        uint16_t v = (tmem[a & 0xFFF] << 8) | tmem[(a + 1) & 0xFFF];
        if (t->fmt == 3) return ia16(v);
        if (t->fmt == 2 || TLUT_EN) return tlut_entry(v >> 8);
        return rgba5551(v);
    }
    default: { /* 32-bit */
        int a = (base + tt * line / 2 + s * 2) ^ x4;
        a &= 0x7FF;
        return ((uint32_t)tmem[a] << 24) | (tmem[a + 1] << 16) | (tmem[a + 2048] << 8) | tmem[a + 2049];
    }
    }
}

/* ---------------------------------------------------------------- combiner / blender */
typedef struct { int r, g, b, a; } C4;
static inline C4 c4(uint32_t v) { C4 c = {v >> 24, (v >> 16) & 255, (v >> 8) & 255, v & 255}; return c; }

static int cc_sub_a[16], cc_sub_b[16], cc_mul[32], cc_add[8];
static C4 combine_cycle(int cyc, C4 comb, C4 tex0, C4 tex1, C4 shade) {
    uint32_t h = comb_hi, l = comb_lo;
    int a0, b0, c0, d0, Aa, Ab, Ac, Ad;
    if (cyc == 0) {
        a0 = (h >> 20) & 15; c0 = (h >> 15) & 31; Aa = (h >> 12) & 7; Ac = (h >> 9) & 7;
        b0 = (l >> 28) & 15; d0 = (l >> 15) & 7; Ab = (l >> 12) & 7; Ad = (l >> 9) & 7;
    } else {
        a0 = (h >> 5) & 15; c0 = h & 31; Aa = (l >> 21) & 7; Ac = (l >> 18) & 7;
        b0 = (l >> 24) & 15; d0 = (l >> 6) & 7; Ab = (l >> 3) & 7; Ad = l & 7;
    }
    C4 P = c4(prim_color), E = c4(env_color);
    C4 one = {255, 255, 255, 255}, zero = {0, 0, 0, 0};
    C4 A, B, C, D;
#define SEL_AB(sel, out) switch (sel) { case 0: out = comb; break; case 1: out = tex0; break; case 2: out = tex1; break; case 3: out = P; break; \
        case 4: out = shade; break; case 5: out = E; break; case 6: out = one; break; default: out = zero; }
    SEL_AB(a0, A);
    if (a0 == 6) A = one;
    switch (b0) { case 0: B = comb; break; case 1: B = tex0; break; case 2: B = tex1; break; case 3: B = P; break; case 4: B = shade; break; case 5: B = E; break; default: B = zero; }
    switch (c0) {
    case 0: C = comb; break; case 1: C = tex0; break; case 2: C = tex1; break; case 3: C = P; break; case 4: C = shade; break; case 5: C = E; break;
    case 7: { int v = comb.a; C.r = C.g = C.b = v; break; }
    case 8: C.r = C.g = C.b = tex0.a; break; case 9: C.r = C.g = C.b = tex1.a; break; case 10: C.r = C.g = C.b = P.a; break;
    case 11: C.r = C.g = C.b = shade.a; break; case 12: C.r = C.g = C.b = E.a; break;
    case 14: C.r = C.g = C.b = prim_lod; break;
    default: C = zero;
    }
    switch (d0) { case 0: D = comb; break; case 1: D = tex0; break; case 2: D = tex1; break; case 3: D = P; break; case 4: D = shade; break; case 5: D = E; break; case 6: D = one; break; default: D = zero; }
    C4 o;
    o.r = ((A.r - B.r) * C.r) / 255 + D.r;
    o.g = ((A.g - B.g) * C.g) / 255 + D.g;
    o.b = ((A.b - B.b) * C.b) / 255 + D.b;
    /* alpha */
    int aa, ab, ac, ad;
#define SEL_A(sel, out) switch (sel) { case 0: out = comb.a; break; case 1: out = tex0.a; break; case 2: out = tex1.a; break; case 3: out = P.a; break; \
        case 4: out = shade.a; break; case 5: out = E.a; break; case 6: out = 255; break; default: out = 0; }
    SEL_A(Aa, aa); SEL_A(Ab, ab); SEL_A(Ad, ad);
    switch (Ac) { case 0: ac = prim_lod; break; case 1: ac = tex0.a; break; case 2: ac = tex1.a; break; case 3: ac = P.a; break;
        case 4: ac = shade.a; break; case 5: ac = E.a; break; case 6: ac = prim_lod; break; default: ac = 0; }
    o.a = ((aa - ab) * ac) / 255 + ad;
#define CL(x) ((x) < 0 ? 0 : (x) > 255 ? 255 : (x))
    o.r = CL(o.r); o.g = CL(o.g); o.b = CL(o.b); o.a = CL(o.a);
    return o;
}

/* memo of combine(texel) for the current rectangle, keyed by the 16-bit texel value */
static uint32_t lut_val[65536]; static uint16_t lut_gen[65536]; static uint16_t cur_gen;
/* texel kinds for the LUT key: 0 RGBA16/CI->RGBA, 1 IA16/CI->IA, 2 I8, 3 IA8, 4 I4, 5 IA4 */
static inline uint32_t decode_kind(uint16_t v, int kind) {
    switch (kind) {
    case 0: return rgba5551(v);
    case 1: return ia16(v);
    case 2: return v * 0x01010101u;
    case 3: { int i = (v >> 4) * 17, a = (v & 15) * 17; return (i << 24) | (i << 16) | (i << 8) | a; }
    case 4: return (v * 17) * 0x01010101u;
    default: { int i = (v >> 1) * 255 / 7, a = (v & 1) ? 255 : 0; return (i << 24) | (i << 16) | (i << 8) | a; }
    }
}
static inline uint32_t comb_lut(uint16_t v, int ct, int kind) {
    if (lut_gen[v] == cur_gen) return lut_val[v];
    C4 t0 = c4(decode_kind(v, kind));
    C4 z = {0, 0, 0, 0};
    C4 c = combine_cycle(0, z, t0, t0, c4(prim_color));
    if (ct == 1) c = combine_cycle(1, c, t0, t0, c4(prim_color));
    uint32_t r = ((uint32_t)c.r << 24) | (c.g << 16) | (c.b << 8) | c.a;
    lut_gen[v] = cur_gen; lut_val[v] = r;
    return r;
}

/* standard alpha blend of a combined colour (r8 g8 b8 a8) over an RGBA5551 pixel, in 5-bit space without
 * divisions (the 3DS CPU has no divide instruction: /255 per channel cost ~150 cycles per pixel) */
static inline uint16_t blend5(uint32_t c, uint16_t d) {
    int ca = c & 255, a = ca + (ca >> 7), ia = 256 - a;
    int r = ((c >> 27) * a + ((d >> 11) & 31) * ia) >> 8;
    int g = (((c >> 19) & 31) * a + ((d >> 6) & 31) * ia) >> 8;
    int b = (((c >> 11) & 31) * a + ((d >> 1) & 31) * ia) >> 8;
    return (uint16_t)((r << 11) | (g << 6) | (b << 1) | 1);
}

static void put_pixel(int x, int y, C4 c) {
    if (x < scis_x0 >> 2 || x >= scis_x1 >> 2 || y < scis_y0 >> 2 || y >= scis_y1 >> 2) return;
    if (x < 0 || y < 0 || x >= cimg_width) return;
    if (CVG_ZERO_SKIP && c.a == 0 && CYCLE_TYPE < 2) return;
    /* alpha compare */
    int ac = oml & 3;
    if (ac == 1 && c.a < (int)(blend_color & 255)) return;
    if (ac == 1 && (blend_color & 255) == 0 && c.a == 0) return;
    int force_bl = (oml >> 14) & 1;
    if (force_bl || ((oml >> 3) & 1) /* aa_en */) {
        /* blender cycle 0: P*A + M*B */
        uint32_t m = oml >> 16;
        int p = (m >> 14) & 3, a = (m >> 10) & 3, mm = (m >> 6) & 3, b = (m >> 2) & 3;
        int mr, mg, mb; fb_get(x, y, &mr, &mg, &mb);
        C4 B = c4(blend_color), F = c4(fog_color);
        int pr, pg, pb, Mr, Mg, Mb, fa, fb2;
        switch (p) { case 0: pr = c.r; pg = c.g; pb = c.b; break; case 1: pr = mr; pg = mg; pb = mb; break; case 2: pr = B.r; pg = B.g; pb = B.b; break; default: pr = F.r; pg = F.g; pb = F.b; }
        switch (mm) { case 0: Mr = c.r; Mg = c.g; Mb = c.b; break; case 1: Mr = mr; Mg = mg; Mb = mb; break; case 2: Mr = B.r; Mg = B.g; Mb = B.b; break; default: Mr = F.r; Mg = F.g; Mb = F.b; }
        switch (a) { case 0: fa = c.a; break; case 1: fa = F.a; break; case 2: fa = c.a; break; default: fa = 0; }
        switch (b) { case 0: fb2 = 255 - fa; break; case 1: fb2 = 255; break; case 2: fb2 = 255; break; default: fb2 = 0; }
        if (!force_bl && b == 1) { fb2 = 255 - fa; }
        int den = fa + fb2; if (!den) den = 255;
        c.r = (pr * fa + Mr * fb2) / den; c.g = (pg * fa + Mg * fb2) / den; c.b = (pb * fa + Mb * fb2) / den;
    }
    fb_put(x, y, c.r, c.g, c.b);
}


/* ---------------------------------------------------------------- HUD capture (3DS layout)
 * In-game (320x240) the game draws its status panel (portrait, name, hp, upgrades) and minimap as
 * backgrounds over the map.  Just before the first of them is drawn, the map pixels under its frame are
 * saved, so the bottom screen can show the map without the HUD and the top screen shows the HUD. */
/* saved areas; the status layer's area starts 4 rows above its frame (16,16): the unit name label is there */
const HudRect gfx_hud_rects[GFX_NHUD] = {{16, 12, 160, 177}, {16, 158, 88, 225}, {232, 16, 304, 117}, {120, 16, 272, 45}, {176, 160, 312, 221}};
static const HudRect hud_frames[GFX_NHUD] = {{16, 16, 160, 177}, {16, 158, 88, 225}, {232, 16, 304, 117}, {120, 16, 272, 45}, {176, 160, 312, 221}};   /* 4 = command card */
static uint16_t hud_under[2][GFX_NHUD][160 * 166];
static uint32_t hud_fb[2]; static int hud_valid[2][GFX_NHUD]; static int hud_slot_next;
static HudRect hud_box[2][GFX_NHUD];   /* content box: pixels the layer changed */
static int hud_filled[2][GFX_NHUD];    /* the region was filled with HUD_CARD_KEY before the layer */
static int hud_taken[GFX_NHUD];
static int hud_cur_slot = -1, hud_cur_reg = -1;
/* the game cursor: the frame's last layer, a 48x48 background over everything (HUD included).  The picture under it is
 * saved before it is drawn, so the two-screen layout can take the HUD without the cursor and the map with it */
static uint16_t cur_pre[2][48 * 50]; static int cur_px[2], cur_py[2], cur_ph[2]; static uint32_t cur_fb[2]; static int cur_slot;
static void cursor_check_bg(int fx0, int fy0, int fw, int fh) {
    if (cimg_width != 320 || cimg_siz != 2 || fw != 48 || fh < 46 || fh > 50) return;
    int s = cur_fb[0] == cimg_addr ? 0 : cur_fb[1] == cimg_addr ? 1 : (cur_slot ^= 1);
    cur_fb[s] = cimg_addr; cur_px[s] = fx0; cur_py[s] = fy0; cur_ph[s] = fh;
    for (int y = 0; y < fh; y++) for (int x = 0; x < 48; x++) {
        int px = fx0 + x, py = fy0 + y;
        cur_pre[s][y * 48 + x] = px >= 0 && px < 320 && py >= 0 && py < 240 ? MEM_HU(cimg_addr + (uint32_t)(py * 320 + px) * 2) : 0;
    }
}
const uint16_t *gfx_cursor_under(uint32_t fb, int *x, int *y, int *h) {
    fb = (fb & 0x7FFFFF) | 0x80000000u;
    for (int s = 0; s < 2; s++) if (cur_fb[s] == fb && cur_ph[s]) { *x = cur_px[s]; *y = cur_py[s]; *h = cur_ph[s]; return cur_pre[s]; }
    return NULL;
}
static int hud_check_bg(int fx0, int fy0, int fw, int fh) {
    hud_cur_reg = -1;
    if (cimg_width != 320 || cimg_siz != 2) return -1;
    for (int i = 0; i < GFX_NHUD; i++) {
        const HudRect *r = &gfx_hud_rects[i], *fr = &hud_frames[i];
        if (hud_taken[i] || abs(fx0 - fr->x0) > 2 || abs(fy0 - fr->y0) > 2 || abs(fx0 + fw - fr->x1) > 2 || abs(fy0 + fh - fr->y1) > 2) continue;
        int slot = hud_fb[0] == cimg_addr ? 0 : hud_fb[1] == cimg_addr ? 1 : -1;
        if (slot < 0) { slot = hud_slot_next; hud_slot_next ^= 1; hud_fb[slot] = cimg_addr; memset(hud_valid[slot], 0, sizeof hud_valid[slot]); }
        int w = r->x1 - r->x0;
        for (int y = r->y0; y < r->y1; y++) {   /* host pointers: rows are word aligned (x0 even), halfword i at i ^ 1 */
            const uint16_t *src = (const uint16_t *)(rdram + ((cimg_addr + (uint32_t)(y * 320) * 2) & RDMASK & ~3u));
            uint16_t *d = hud_under[slot][i] + (y - r->y0) * w - r->x0;
            for (int x = r->x0; x < r->x1; x++) d[x] = src[x ^ 1];
        }
        hud_valid[slot][i] = 1; hud_taken[i] = 1;
        /* command card (2026-12-09): a 25% backing pass (prim alpha 0x40, blended over the map) + icons/labels, so the
         * lifted card carried the map under it (map bits scrolling inside the card on the top screen, arrows too dark
         * for the 3DS buttons over dark ground).  3DS layout: the area is filled with HUD_CARD_KEY (black) first, the
         * card is drawn over that; the bottom screen puts the saved map back (rt/layout.c). */
        hud_filled[slot][i] = 0;
        { extern int g_input_3ds; extern int build_box_open(void);
          if (i == 4 && g_input_3ds && !build_box_open()) {
              for (int y = r->y0; y < r->y1; y++) for (int x = r->x0; x < r->x1; x++) MEM_HU(cimg_addr + (uint32_t)(y * 320 + x) * 2) = HUD_CARD_KEY;
              hud_filled[slot][i] = 1;
          } }
        hud_cur_slot = slot; hud_cur_reg = i;
        return i;
    }
    return -1;
}
/* after the layer is drawn: its content box = pixels that differ from the saved map */
static void hud_after_bg(void) {
    if (hud_cur_reg < 0) return;
    hud_cur_reg = -1; return;   /* content boxes are not used by the layout: skip the compare */
    int s = hud_cur_slot, i = hud_cur_reg;
    const HudRect *r = &gfx_hud_rects[i];
    int w = r->x1 - r->x0;
    HudRect b = {r->x1, r->y1, r->x0, r->y0};
    for (int y = r->y0; y < r->y1; y++)
        for (int x = r->x0; x < r->x1; x++)
            if (MEM_HU(cimg_addr + (y * 320 + x) * 2) != hud_under[s][i][(y - r->y0) * w + (x - r->x0)]) {
                if (x < b.x0) b.x0 = x;
                if (y < b.y0) b.y0 = y;
                if (x >= b.x1) b.x1 = x + 1;
                if (y >= b.y1) b.y1 = y + 1;
            }
    hud_box[s][i] = b;
    hud_cur_reg = -1;
}
int gfx_hud_box(uint32_t fb, int region, HudRect *out) {
    fb = (fb & 0x7FFFFF) | 0x80000000u;
    for (int s = 0; s < 2; s++) if (hud_fb[s] == fb && hud_valid[s][region]) { *out = hud_box[s][region]; return out->x1 > out->x0; }
    return 0;
}
const uint16_t *gfx_hud_under(uint32_t fb, int region) {
    fb = (fb & 0x7FFFFF) | 0x80000000u;
    for (int s = 0; s < 2; s++) if (hud_fb[s] == fb && hud_valid[s][region]) return hud_under[s][region];
    return NULL;
}
int gfx_hud_filled(uint32_t fb, int region) {
    fb = (fb & 0x7FFFFF) | 0x80000000u;
    for (int s = 0; s < 2; s++) if (hud_fb[s] == fb && hud_valid[s][region]) return hud_filled[s][region];
    return 0;
}
void gfx_hud_invalidate(void) { memset(hud_valid, 0, sizeof hud_valid); cur_ph[0] = cur_ph[1] = 0; }

/* ---------------------------------------------------------------- rectangles */
static void fill_rect(int x0, int y0, int x1, int y1) {
    /* 10.2 coords */
    int ct = CYCLE_TYPE;
    rdp_cost((x1 - x0) >> 2, (y1 - y0) >> 2, ct, (oml >> 14) & 1);
    int xa = x0 >> 2, ya = y0 >> 2, xb = x1 >> 2, yb = y1 >> 2;
    if (ct >= 2) { xb++; yb++; }
    if (xa < scis_x0 >> 2) xa = scis_x0 >> 2;
    if (ya < scis_y0 >> 2) ya = scis_y0 >> 2;
    if (xb > scis_x1 >> 2) xb = scis_x1 >> 2;
    if (yb > scis_y1 >> 2) yb = scis_y1 >> 2;
    int st = DEC ? 2 : 1;
    if (DEC) { xa = EVEN_UP(xa); ya = EVEN_UP(ya); }
    for (int y = ya; y < yb; y += st)
        for (int x = xa; x < xb; x += st) {
            if (ct == 3) {
                if (cimg_siz == 2) {
                    uint16_t v = (x & 1) ? (uint16_t)fill_color : (uint16_t)(fill_color >> 16);
                    MEM_HU(cimg_addr + (y * cimg_width + x) * 2) = v;
                } else MEM_WU(cimg_addr + (y * cimg_width + x) * 4) = fill_color;
            } else {
                C4 z = {0, 0, 0, 0};
                C4 c = combine_cycle(0, z, z, z, c4(prim_color));
                if (ct == 1) c = combine_cycle(1, c, z, z, c4(prim_color));
                put_pixel(x, y, c);
            }
        }
}

/* fast path: 1:1 texture rectangle, texel-only colour, no blender, 16-bit colour image.
 * Returns 1 if drawn. */
static unsigned g_fast_px, g_slow_px, g_rej[8]; static uint32_t g_rej_comb[2], g_rej_om[2];
static int g_nofast = 0;
static int fast_tex_rect(Tile *tl, int ct, int x0, int y0, int x1, int y1, int s, int t, int dsdx, int dtdy) {
    { static int e = -1; if (e < 0) e = getenv("SC_NOFASTRECT") != NULL; if (g_nofast || e) return 0; }
    if (cimg_siz != 2) { g_rej[0]++; return 0; }
    int direct = ct == 2 || cc_fast == 2 || (cc_fast == 1 && ct == 0);
    if (!direct && ct == 1 && cc_uses_tex1()) { g_rej[1]++; g_rej_comb[0] = comb_hi; g_rej_comb[1] = comb_lo; g_rej_om[0] = omh; g_rej_om[1] = oml; return 0; }
    /* blender: none, or the standard alpha blend (in * a + mem * (1 - a)) */
    int blend = 0;
    if (ct != 2 && (((oml >> 14) & 1) || ((oml >> 3) & 1))) {
        uint32_t m = oml >> 16;
        int p = (m >> 14) & 3, a = (m >> 10) & 3, mm = (m >> 6) & 3, b = (m >> 2) & 3;
        if (p == 0 && a == 0 && mm == 1 && b == 0) blend = 1;
        else if (p == 0 && mm == 0) blend = 0;   /* in * a + in * b: just the input */
        else { g_rej[2]++; return 0; }
    }
    if (dsdx == 0 && dtdy == 0 && ct != 2) {
        /* constant colour (one texel stretched): fades / overlays */
        C4 t0c = c4(fetch(tl, (s >> 5) - (tl->uls >> 2), (t >> 5) - (tl->ult >> 2)));
        C4 z = {0, 0, 0, 0};
        C4 c = combine_cycle(0, z, t0c, t0c, c4(prim_color));
        if (ct == 1) c = combine_cycle(1, c, t0c, t0c, c4(prim_color));
        { static int n; if (n++ < 4 || (g_vi_count >= 695 && g_vi_count <= 700)) plat_log("constrect vi %llu rect %d,%d-%d,%d tile fmt %d siz %d", (unsigned long long)g_vi_count, x0, y0, x1, y1, tl->fmt, tl->siz), plat_log("constrect oml %08X omh %08X blend %d c %d,%d,%d,%d comb %06X %08X prim %08X", oml, omh, blend, c.r, c.g, c.b, c.a, comb_hi, comb_lo, prim_color); }
        int acmpc = (oml & 3) == 1, thr = (int)(blend_color & 255);
        if (acmpc && (c.a < thr || (thr == 0 && c.a == 0))) return 1;
        if (blend && c.a == 0) return 1;
        int sx0 = scis_x0 >> 2, sy0 = scis_y0 >> 2, sx1 = scis_x1 >> 2, sy1 = scis_y1 >> 2;
        int ya = y0 < sy0 ? sy0 : y0, xa = x0 < sx0 ? sx0 : x0, yb = y1 > sy1 ? sy1 : y1, xb = x1 > sx1 ? sx1 : x1;
        if (xb > cimg_width) xb = cimg_width;
        if (xa < 0) xa = 0;
        if (ya < 0) ya = 0;
        int st = DEC ? 2 : 1;
        if (DEC) { ya = EVEN_UP(ya); xa = EVEN_UP(xa); }
        uint16_t solid = (uint16_t)(((c.r >> 3) << 11) | ((c.g >> 3) << 6) | ((c.b >> 3) << 1) | 1);
        int ca = c.a, a = ca + (ca >> 7), ia = 256 - a;
        int pr = (c.r >> 3) * a, pg = (c.g >> 3) * a, pb = (c.b >> 3) * a;
        /* blend tables per 5-bit channel */
        uint16_t tr[32], tg[32], tb[32];
        for (int i = 0; i < 32; i++) { tr[i] = (uint16_t)(((pr + i * ia) >> 8) << 11); tg[i] = (uint16_t)(((pg + i * ia) >> 8) << 6); tb[i] = (uint16_t)((((pb + i * ia) >> 8) << 1) | 1); }
        for (int y = ya; y < yb; y += st) {
            uint32_t frow = cimg_addr + (uint32_t)(y * cimg_width) * 2;
            for (int x = xa; x < xb; x += st) {
                if (!blend || ca == 255) { MEM_HU(frow + x * 2) = solid; continue; }
                uint16_t d = MEM_HU(frow + x * 2);
                MEM_HU(frow + x * 2) = tr[d >> 11] | tg[(d >> 6) & 31] | tb[(d >> 1) & 31];
            }
        }
        g_fast_px += ((xb - xa) / st) * ((yb - ya) / st);
        return 1;
    }
    if (dsdx <= 0 || dtdy <= 0) {
        if (g_rej[3]++ < 3) plat_log("rej3: s %d t %d dsdx %d dtdy %d ct %d rect %d,%d-%d,%d", s, t, dsdx, dtdy, ct, x0, y0, x1, y1);
        return 0; }
    int fmt = tl->fmt, siz = tl->siz;
    int ci = fmt == 2 || TLUT_EN;
    int kind = 0;
    if (ci) kind = TLUT_IA ? 1 : 0;
    else if (siz == 2 && fmt == 3) kind = 1;
    else if (siz == 1 && fmt == 4) kind = 2;
    else if (siz == 1 && fmt == 3) kind = 3;
    else if (siz == 0 && fmt == 4) kind = 4;
    else if (siz == 0 && fmt == 3) kind = 5;
    int raw = !ci && kind >= 1;   /* the texel value itself is the LUT key */
    if (raw || (ci && TLUT_IA)) { if (direct) direct = 0; if (!direct && ct == 1 && cc_uses_tex1()) return 0; }
    if (!((siz == 2 && (fmt == 0 || ci || fmt == 3)) || (siz == 1 && (ci || fmt == 4 || fmt == 3)) || (siz == 0 && (ci || fmt == 4 || fmt == 3)))) { if (g_rej[4]++ < 2) plat_log("rej4 fmt %d siz %d tlut %d ct %d", fmt, siz, TLUT_EN, ct); return 0; }
    int sx0 = scis_x0 >> 2, sy0 = scis_y0 >> 2, sx1 = scis_x1 >> 2, sy1 = scis_y1 >> 2;
    int ya = y0 < sy0 ? sy0 : y0, xa = x0 < sx0 ? sx0 : x0;
    int yb = y1 > sy1 ? sy1 : y1, xb = x1 > sx1 ? sx1 : x1;
    if (xb > cimg_width) xb = cimg_width;
    if (xa < 0) xa = 0;
    if (ya < 0) ya = 0;
    int st = DEC ? 2 : 1;
    if (DEC) { ya = EVEN_UP(ya); xa = EVEN_UP(xa); }
    if (xa >= xb || ya >= yb) return 1;
    /* texel coordinate of pixel x: ((s << 5) + dsdx * (x - x0)) >> 10, relative to the tile origin */
    int sb = (s << 5) - ((tl->uls >> 2) << 10), tb = (t << 5) - ((tl->ult >> 2) << 10);
    int s0 = (sb + dsdx * (xa - x0)) >> 10, t0 = (tb + dtdy * (ya - y0)) >> 10;
    int sN = (sb + dsdx * (xb - 1 - x0)) >> 10, tN = (tb + dtdy * (yb - 1 - y0)) >> 10;
    if (s0 < 0 || t0 < 0) { g_rej[5]++; return 0; }
    if (tl->masks && sN >= (1 << tl->masks)) return 0;
    if (tl->maskt && tN >= (1 << tl->maskt)) return 0;
    if (!tl->masks && sN > ((tl->lrs - tl->uls) >> 2)) return 0;
    if (!tl->maskt && tN > ((tl->lrt - tl->ult) >> 2)) { g_rej[6]++; return 0; }
    int acmp = ct == 2 ? (oml & 1) : ((oml & 3) == 1);
    int zskip = ct < 2 && CVG_ZERO_SKIP;
    int athr = (int)(blend_color & 255);
    int base = tl->tmem * 8, line = tl->line * 8, palb = 0x800 + tl->pal * 16 * 8;
    if (!direct) { if (++cur_gen == 0) { memset(lut_gen, 0, sizeof lut_gen); cur_gen = 1; } }
    if (g_vi_count == 699) plat_log("fastrect %d,%d-%d,%d direct %d blend %d ct %d fmt %d siz %d ci %d comb %06X %08X oml %08X prim %08X", x0, y0, x1, y1, direct, blend, ct, fmt, siz, ci, comb_hi, comb_lo, oml, prim_color);
    int sstep = dsdx * st;
    if (!direct && sstep < 1024) {
        /* magnified texture (e.g. the fog of war layer): one texel covers several pixels, so the texel fetch and
         * the combiner run once per texel; blending uses a per-texel premultiplied colour */
        for (int y = ya; y < yb; y += st) {
            int tt = (tb + dtdy * (y - y0)) >> 10;
            int rowb = base + tt * line, x4 = (tt & 1) ? 4 : 0;
            uint16_t *frow = (uint16_t *)(rdram + ((cimg_addr + (uint32_t)(y * cimg_width) * 2) & RDMASK));
            int sacc = sb + dsdx * (xa - x0), last = -1;
            int mode = 0, pr = 0, pg = 0, pb = 0, ia = 0; uint16_t solid = 0;   /* mode 0 skip, 1 write, 2 blend */
            for (int x = xa; x < xb; x += st, sacc += sstep) {
                int sc = sacc >> 10;
                if (sc != last) {
                    last = sc;
                    uint16_t v;
                    if (siz == 2) { int a = ((rowb + sc * 2) ^ x4) & 0xFFF; v = (tmem[a] << 8) | tmem[a + 1];
                        if (ci) { int pa = (0x800 + (v >> 8) * 8) & 0xFFF; v = (tmem[pa] << 8) | tmem[pa + 1]; } }
                    else if (siz == 1) { int idx = tmem[((rowb + sc) ^ x4) & 0xFFF];
                        if (raw) v = idx; else { int pa = (0x800 + idx * 8) & 0xFFF; v = (tmem[pa] << 8) | tmem[pa + 1]; } }
                    else { int b = tmem[((rowb + (sc >> 1)) ^ x4) & 0xFFF]; int idx = (sc & 1) ? b & 15 : b >> 4;
                        if (raw) v = idx; else { int pa = (palb + idx * 8) & 0xFFF; v = (tmem[pa] << 8) | tmem[pa + 1]; } }
                    uint32_t c = comb_lut(v, ct, kind);
                    int ca = c & 255;
                    if ((acmp && (ca < athr || (athr == 0 && ca == 0))) || (zskip && ca == 0) || (blend && ca == 0)) mode = 0;
                    else if (!blend || ca == 255) { mode = 1; solid = (uint16_t)(((c >> 27) << 11) | (((c >> 19) & 31) << 6) | (((c >> 11) & 31) << 1) | 1); }
                    else { int a = ca + (ca >> 7); ia = 256 - a; pr = (c >> 27) * a; pg = ((c >> 19) & 31) * a; pb = ((c >> 11) & 31) * a; mode = 2; }
                }
                if (mode == 1) frow[x ^ 1] = solid;
                else if (mode == 2) { uint16_t d = frow[x ^ 1];
                    frow[x ^ 1] = (uint16_t)((((pr + (d >> 11) * ia) >> 8) << 11) | (((pg + ((d >> 6) & 31) * ia) >> 8) << 6) | (((pb + ((d >> 1) & 31) * ia) >> 8) << 1) | 1); }
            }
        }
        g_fast_px += ((xb - xa) / st) * ((yb - ya) / st);
        return 1;
    }
    for (int y = ya; y < yb; y += st) {
        int tt = (tb + dtdy * (y - y0)) >> 10;
        int rowb = base + tt * line, x4 = (tt & 1) ? 4 : 0;
        uint32_t frow = cimg_addr + (uint32_t)(y * cimg_width) * 2;
        int sacc = sb + dsdx * (xa - x0);
        for (int x = xa; x < xb; x += st, sacc += sstep) {
            int sc = sacc >> 10;
            uint16_t v;
            if (siz == 2) {
                int a = ((rowb + sc * 2) ^ x4) & 0xFFF;
                v = (tmem[a] << 8) | tmem[a + 1];
                if (ci) { int pa = (0x800 + (v >> 8) * 8) & 0xFFF; v = (tmem[pa] << 8) | tmem[pa + 1]; }
            } else if (siz == 1) {
                int idx = tmem[((rowb + sc) ^ x4) & 0xFFF];
                if (raw) v = idx;
                else { int pa = (0x800 + idx * 8) & 0xFFF; v = (tmem[pa] << 8) | tmem[pa + 1]; }
            } else {
                int b = tmem[((rowb + (sc >> 1)) ^ x4) & 0xFFF]; int idx = (sc & 1) ? b & 15 : b >> 4;
                if (raw) v = idx;
                else { int pa = (palb + idx * 8) & 0xFFF; v = (tmem[pa] << 8) | tmem[pa + 1]; }
            }
            if (direct) {
                if ((acmp || blend || zskip) && !(v & 1)) continue;
                MEM_HU(frow + x * 2) = v;
                continue;
            }
            uint32_t c = comb_lut(v, ct, kind);
            int ca = c & 255;
            if (acmp && (ca < athr || (athr == 0 && ca == 0))) continue;
            if (zskip && ca == 0) continue;
            if (blend) {
                if (ca == 0) continue;
                if (ca < 255) { MEM_HU(frow + x * 2) = blend5(c, MEM_HU(frow + x * 2)); continue; }
            }
            MEM_HU(frow + x * 2) = (uint16_t)(((c >> 27) << 11) | (((c >> 19) & 31) << 6) | (((c >> 11) & 31) << 1) | 1);
        }
    }
    g_fast_px += ((xb - xa) / st) * ((yb - ya) / st);
    return 1;
}

/* textured rectangle: screen rect in 10.2, s,t in s10.5, dsdx/dtdy in s5.10 */
static void tex_rect(int tile, int xh, int yh, int xl, int yl, int s, int t, int dsdx, int dtdy, int flip) {
    int ct = CYCLE_TYPE;
    Tile *tl = &tiles[tile], *tl1 = &tiles[(tile + 1) & 7];
    int x0 = xh >> 2, y0 = yh >> 2, x1 = xl >> 2, y1 = yl >> 2;
    if (ct >= 2) { x1++; y1++; if (ct == 2) dsdx >>= 2; }
    rdp_cost(x1 - x0, y1 - y0, ct, (oml >> 14) & 1);
    if (!flip && fast_tex_rect(tl, ct, x0, y0, x1, y1, s, t, dsdx, dtdy)) return;
    g_slow_px += (x1 - x0) * (y1 - y0);
    int sx0 = scis_x0 >> 2, sy0 = scis_y0 >> 2, sx1 = scis_x1 >> 2, sy1 = scis_y1 >> 2;
    int st = DEC ? 2 : 1;
    int ya = y0 < sy0 ? sy0 : y0, xa = x0 < sx0 ? sx0 : x0;
    int yb = y1 > sy1 ? sy1 : y1, xb = x1 > sx1 ? sx1 : x1;
    if (DEC) { ya = EVEN_UP(ya); xa = EVEN_UP(xa); }
    for (int y = ya; y < yb; y += st) {
        for (int x = xa; x < xb; x += st) {
            int dx = x - x0, dy = y - y0;
            if (flip) { int tt2 = dx; dx = dy; dy = tt2; }
            /* s10.5 + s5.10 * n -> texel (>> 10 for the product, >> 5 for coords) */
            int ss = (s * 32 + dsdx * dx) >> 10;   /* s10.10 -> int */
            int tt = (t * 32 + dtdy * dy) >> 10;
            ss -= tl->uls >> 2; tt -= tl->ult >> 2;
            C4 t0 = c4(fetch(tl, ss, tt));
            if (ct == 2) {
                if ((oml & 1) && t0.a == 0) continue;   /* alpha compare in copy mode */
                if (x >= 0 && x < cimg_width) fb_put(x, y, t0.r, t0.g, t0.b);
                continue;
            }
            if (cc_fast == 2 || (cc_fast == 1 && ct == 0)) { put_pixel(x, y, t0); continue; }
            C4 t1 = t0;
            if (ct == 1) t1 = c4(fetch(tl1, ss, tt));
            C4 z = {0, 0, 0, 0};
            C4 c = combine_cycle(0, z, t0, t1, c4(prim_color));
            if (ct == 1) c = combine_cycle(1, c, t0, t1, c4(prim_color));
            put_pixel(x, y, c);
        }
    }
}

/* ---------------------------------------------------------------- S2DEX objects */
static int obj_rendermode;
static int32_t mtx_A = 1 << 16, mtx_B, mtx_C, mtx_D = 1 << 16;
static int mtx_X, mtx_Y, mtx_BaseScaleX = 1024, mtx_BaseScaleY = 1024;

/* ---------------------------------------------------------------- briefing rooms
 * The N64 version has only the Terran briefing room: a 640x480 CI8 BG_COPY with its own 256-colour TLUT. In the
 * Zerg and Protoss episodes its indices and palette in RDRAM are replaced by the PC rooms from brief.dat
 * (tools/make_brief.py, built from the player's own StarDat.mpq); the Terran room is saved first and put back for
 * Terran episodes. Episode (0..5 = I..VI, 6/7 = other modes) is the byte at 800D1182. */
#define BRIEF_PIX (640 * 480)
#define BRIEF_FP_TERRAN 0x8A923B3Cu
volatile uint32_t g_brief_vi;          /* VI count of the last briefing-room frame */
static uint32_t last_tlut;              /* RDRAM address of the last full 256-entry TLUT load */
static uint8_t *brief_dat; static uint32_t brief_fps[3]; static int brief_state;   /* 0 untried, 1 ok, -1 none */
static uint16_t *brief_orig_pal; static uint8_t *brief_orig_pix;
static uint32_t brief_fp_rd(uint32_t ptr) {
    uint32_t h = 2166136261u;
    for (int k = 0; k < 64; k++) h = (h ^ MEM_BU(ptr + k * 4799)) * 16777619u;
    return h;
}
static uint32_t brief_fp_host(const uint8_t *p) {
    uint32_t h = 2166136261u;
    for (int k = 0; k < 64; k++) h = (h ^ p[k * 4799]) * 16777619u;
    return h;
}
static void brief_swap(uint32_t ptr) {
    static const signed char race_of_ep[6] = {0, 2, 1, 1, 0, 2};   /* Terran, Zerg, Protoss, Protoss, Terran, Zerg */
    int ep = MEM_BU(0x800D1182), want = ep < 6 ? race_of_ep[ep] : 0;
    { uint32_t f0 = brief_fp_rd(ptr);   /* the layout shows the briefing text on the top screen */
      if (f0 == BRIEF_FP_TERRAN || (brief_state > 0 && (f0 == brief_fps[1] || f0 == brief_fps[2]))) g_brief_vi = g_vi_count; }
    if (!last_tlut || brief_state < 0) return;
    if (!brief_state) {
        uint32_t n = 0; uint8_t *d = plat_load_file("brief.dat", &n);
        if (!d || n < 12 + 2 * (512 + BRIEF_PIX) || memcmp(d, "SCBR", 4)) { brief_state = -1; plat_log("brief.dat: %s", d ? "bad" : "missing (Terran room for all races)"); free(d); return; }
        brief_dat = d; brief_state = 1;
        brief_fps[0] = BRIEF_FP_TERRAN;
        for (int i = 0; i < 2; i++) brief_fps[i + 1] = brief_fp_host(d + 12 + i * (512 + BRIEF_PIX) + 512);
    }
    uint32_t fp = brief_fp_rd(ptr);
    int cur = -1;
    for (int i = 0; i < 3; i++) if (fp == brief_fps[i]) cur = i;
    if (cur < 0 || cur == want) return;
    if (cur == 0) {   /* keep the Terran room (and its palette) to put back later */
        if (!brief_orig_pix) { brief_orig_pix = malloc(BRIEF_PIX); brief_orig_pal = malloc(512); }
        if (!brief_orig_pix || !brief_orig_pal) return;
        for (int i = 0; i < 256; i++) brief_orig_pal[i] = MEM_HU(last_tlut + i * 2);
        for (int i = 0; i < BRIEF_PIX; i++) brief_orig_pix[i] = MEM_BU(ptr + i);
    }
    if (want == 0 && !brief_orig_pix) return;
    const uint8_t *pix = want == 0 ? brief_orig_pix : brief_dat + 12 + (want - 1) * (512 + BRIEF_PIX) + 512;
    for (int i = 0; i < 256; i++) {
        uint16_t v = want == 0 ? brief_orig_pal[i] : (uint16_t)(pix[-512 + i * 2] | (pix[-512 + i * 2 + 1] << 8));
        MEM_HU(last_tlut + i * 2) = v;
        int ta = (0x800 + i * 8) & 0xFFF; tmem[ta] = v >> 8; tmem[ta + 1] = (uint8_t)v;
    }
    for (int i = 0; i < BRIEF_PIX; i++) MEM_BU(ptr + i) = pix[i];
    plat_log("briefing room: episode %d, room %d -> %d", ep, cur, want);
}

static void obj_loadtxtr(uint32_t a) {
    uint32_t type = MEM_WU(a), image = segaddr(MEM_WU(a + 4));
    uint16_t h0 = MEM_HU(a + 8), h1 = MEM_HU(a + 10), h2 = MEM_HU(a + 12);
    if (type == 0x00000030) { /* TLUT: phead, pnum */
        int phead = h0, pnum = h1 + 1;
        if (phead == 256 && pnum == 256) last_tlut = image;
        for (int i = 0; i < pnum; i++) {
            uint16_t v = MEM_HU(image + i * 2);
            int ta = ((phead - 256) * 8 + 0x800 + i * 8) & 0xFFF;
            tmem[ta] = v >> 8; tmem[ta + 1] = (uint8_t)v;
        }
    } else if (type == 0x00001033) { /* block: tmem, tsize, tline */
        int tm = h0, tsize = h1, tline = h2;
        int bytes = (tsize + 1) * 8;
        for (int i = 0; i < bytes; i++) {
            int w = i / 8;
            int line = tline ? (w * tline) >> 11 : 0;
            int ta = tm * 8 + i;
            if (line & 1) ta ^= 4;
            tmem[ta & 0xFFF] = MEM_BU(image + i);
        }
    } else if (type == 0x00FC1034) { /* tile: tmem, twidth, theight */
        int tm = h0, tw = (h1 + 1) * 8 / 4 /* bytes per line? */, th = (h2 + 1) / 4;
        /* GS_TT_TWIDTH(W,siz) = ((W)*(1<<siz)/8)-1 in 64-bit words? use bytes = (h1+1)*8 */
        int lb = (h1 + 1) * 8;
        (void)tw;
        for (int y = 0; y < th; y++)
            for (int b = 0; b < lb; b++) {
                int ta = tm * 8 + y * lb + b;
                if (y & 1) ta ^= 4;
                tmem[ta & 0xFFF] = MEM_BU(image + y * lb + b);
            }
    } else { plat_log("obj_loadtxtr: unknown type %08X at %08X", type, a); ring_dump("loadtxtr"); }
}

static void draw_sprite_rect(uint32_t a, int use_mtx) {
    int16_t objX = (int16_t)MEM_HU(a + 0); uint16_t scaleW = MEM_HU(a + 2), imageW = MEM_HU(a + 4);
    int16_t objY = (int16_t)MEM_HU(a + 8); uint16_t scaleH = MEM_HU(a + 10), imageH = MEM_HU(a + 12);
    uint16_t stride = MEM_HU(a + 16), adrs = MEM_HU(a + 18);
    uint8_t fmt = MEM_BU(a + 20), siz = MEM_BU(a + 21), pal = MEM_BU(a + 22), flags = MEM_BU(a + 23);
    Tile t = {0};
    t.fmt = fmt; t.siz = siz; t.line = stride; t.tmem = adrs; t.pal = pal;
    t.lrs = (imageW >> 5) << 2; t.lrt = (imageH >> 5) << 2;
    t.cms = t.cmt = 2;
    float sx = 1024.0f / (scaleW ? scaleW : 1024), sy = 1024.0f / (scaleH ? scaleH : 1024);
    float x0 = objX / 4.0f, y0 = objY / 4.0f;
    if (use_mtx) {
        x0 = x0 * 1024 / mtx_BaseScaleX + mtx_X / 4.0f; y0 = y0 * 1024 / mtx_BaseScaleY + mtx_Y / 4.0f;
        sx *= 1024.0f / mtx_BaseScaleX; sy *= 1024.0f / mtx_BaseScaleY;
    }
    float w = (imageW / 32.0f) * sx, h = (imageH / 32.0f) * sy;
    rdp_cost((int)w, (int)h, CYCLE_TYPE, (oml >> 14) & 1);
    int ix0 = (int)x0, iy0 = (int)y0, ix1 = (int)(x0 + w), iy1 = (int)(y0 + h);
    int ct = CYCLE_TYPE;
    int st = DEC ? 2 : 1;
    if (DEC) { iy0 = EVEN_UP(iy0); ix0 = EVEN_UP(ix0); }
    for (int y = iy0; y < iy1; y += st) {
        if (y < scis_y0 >> 2 || y >= scis_y1 >> 2) continue;
        for (int x = ix0; x < ix1; x += st) {
            if (x < scis_x0 >> 2 || x >= scis_x1 >> 2) continue;
            int s = (int)((x - x0) / sx), tt = (int)((y - y0) / sy);
            if (flags & 1) s = (imageW >> 5) - 1 - s;
            if (flags & 16) tt = (imageH >> 5) - 1 - tt;
            C4 t0 = c4(fetch(&t, s, tt));
            if (ct == 2) {
                if ((oml & 1) && t0.a == 0) continue;
                fb_put(x, y, t0.r, t0.g, t0.b);
                continue;
            }
            C4 z = {0, 0, 0, 0};
            C4 c = combine_cycle(0, z, t0, t0, c4(prim_color));
            if (ct == 1) c = combine_cycle(1, c, t0, t0, c4(prim_color));
            put_pixel(x, y, c);
        }
    }
}

/* fast background: 16-bit RGBA or CI8/CI4 image in RDRAM, 16-bit colour image */
static int fast_bg(uint32_t ptr, int fmt, int bpp, int pal, int flip, float ix, float iy, int iw, int ih,
                   int fx0, int fy0, int fw, int fh, float scaleW, float scaleH, int ct) {
    { static int e = -1; if (e < 0) e = getenv("SC_NOFASTBG") != NULL; if (e) return 0; }
    if (g_nofast || cimg_siz != 2 || iw <= 0 || ih <= 0) return 0;
    int ci = fmt == 2;
    if (!((bpp == 16 && fmt == 0) || (ci && (bpp == 8 || bpp == 4)))) return 0;
    if (ci && TLUT_IA) return 0;
    int direct = ct == 2 || cc_fast == 2 || (cc_fast == 1 && ct == 0);
    if (!direct && ct == 1 && cc_uses_tex1()) return 0;
    int blend = 0;
    if (ct != 2 && (((oml >> 14) & 1) || ((oml >> 3) & 1))) {
        uint32_t m = oml >> 16;
        int p = (m >> 14) & 3, a = (m >> 10) & 3, mm = (m >> 6) & 3, b = (m >> 2) & 3;
        if (p == 0 && a == 0 && mm == 1 && b == 0) blend = 1;
        else if (!(p == 0 && mm == 0)) return 0;
    }
    int acmp = ct == 2 ? (oml & 1) : ((oml & 3) == 1);
    int zskip = ct < 2 && CVG_ZERO_SKIP;
    int athr = (int)(blend_color & 255);
    if (!direct) { if (++cur_gen == 0) { memset(lut_gen, 0, sizeof lut_gen); cur_gen = 1; } }
    int st = DEC ? 2 : 1;
    int sx0 = scis_x0 >> 2, sy0 = scis_y0 >> 2, sx1 = scis_x1 >> 2, sy1 = scis_y1 >> 2;
    int xs = fx0 < sx0 ? sx0 : fx0, xe = fx0 + fw > sx1 ? sx1 : fx0 + fw;
    int ys = fy0 < sy0 ? sy0 : fy0, ye = fy0 + fh > sy1 ? sy1 : fy0 + fh;
    if (xe > cimg_width) xe = cimg_width;
    if (xs < 0) xs = 0;
    if (ys < 0) ys = 0;
    if (DEC) { xs = EVEN_UP(xs); ys = EVEN_UP(ys); }
    /* 16.16 fixed point image coordinates */
    int32_t sxf = (int32_t)(scaleW * 65536.0f), syf = (int32_t)(scaleH * 65536.0f);
    int32_t ix0 = (int32_t)(ix * 65536.0f), iy0 = (int32_t)(iy * 65536.0f);
    int palb = pal * 16;
    int32_t iwf = iw << 16;
    static uint16_t pal16[256]; int pal_dirty = 1;
    { static uint32_t seen[32]; static int ns; uint32_t key = (fmt << 24) | (bpp << 16) | (direct << 8) | (blend << 4) | (acmp << 2) | (flip ? 2 : 0) | (ct == 2);
      int f = 0; for (int i = 0; i < ns; i++) if (seen[i] == key) f = 1;
      if (!f && ns < 32) { seen[ns++] = key; plat_log("bg: fmt %d bpp %d direct %d blend %d acmp %d flip %d ct %d frame %d,%d %dx%d img %dx%d scale %.3f,%.3f ptr %08X cimg %08X w %d comb %06X %08X",
          fmt, bpp, direct, blend, acmp, flip, ct, fx0, fy0, fw, fh, iw, ih, scaleW, scaleH, ptr, cimg_addr, cimg_width, comb_hi, comb_lo); } }
    for (int y = ys; y < ye; y += st) {
        int ty = (int)((iy0 + (int64_t)syf * (y - fy0)) >> 16) % ih;
        uint32_t frow = cimg_addr + (uint32_t)(y * cimg_width) * 2;
        uint32_t irow = ptr + (uint32_t)(ty * iw) * bpp / 8;
        int32_t txf = (ix0 + sxf * (xs - fx0)) % iwf, txs = sxf * st;
        if (txf < 0) txf += iwf;
        /* direct palette copy (CI8/CI4): palette converted once, host pointers (byte i of an aligned row is at i ^ 3) */
        if (direct && (bpp == 8 || bpp == 4) && !flip && !((irow | frow) & 3) && txs < iwf) {
            const uint8_t *src = rdram + (irow & RDMASK);
            uint16_t *dst = (uint16_t *)(rdram + (frow & RDMASK));
            int skip0 = acmp || blend || zskip;
            if (y == ys || pal_dirty) {
                for (int i = 0; i < (bpp == 8 ? 256 : 16); i++) {
                    int pa = (0x800 + ((bpp == 8 ? 0 : palb) + i) * 8) & 0xFFF;
                    pal16[i] = (tmem[pa] << 8) | tmem[pa + 1];
                }
                pal_dirty = 0;
            }
            int x = xs;
            if (bpp == 8 && st == 1 && !skip0 && sxf == 65536 && !(txf & 0xFFFF) && (txf >> 16) + (xe - xs) <= iw && !(((txf >> 16) ^ xs) & 3)) {
                /* 1:1 CI8 row, no wrap, same alignment: 4 pixels per source word */
                int tx = txf >> 16;
                while (x < xe && (x & 3)) { dst[x ^ 1] = pal16[src[tx ^ 3]]; x++; tx++; }
                const uint32_t *sw = (const uint32_t *)src; uint32_t *dw = (uint32_t *)dst;
                while (x + 4 <= xe) {
                    uint32_t w = sw[tx >> 2];
                    dw[x >> 1] = ((uint32_t)pal16[w >> 24] << 16) | pal16[(w >> 16) & 255];
                    dw[(x >> 1) + 1] = ((uint32_t)pal16[(w >> 8) & 255] << 16) | pal16[w & 255];
                    x += 4; tx += 4;
                }
                txf = tx << 16;
            }
            for (; x < xe; x += st) {
                int tx = txf >> 16;
                int idx = bpp == 8 ? src[tx ^ 3] : ((src[(tx >> 1) ^ 3] >> ((tx & 1) ? 0 : 4)) & 15);
                uint16_t v = pal16[idx];
                if (!skip0 || (v & 1)) dst[x ^ 1] = v;
                txf += txs; if (txf >= iwf) txf -= iwf;
            }
            continue;
        }
        /* direct 16-bit copy: host pointers (word-swapped RDRAM: halfword i of an aligned row is at i ^ 1) */
        if (direct && bpp == 16 && !flip && !acmp && !blend && !zskip && !((irow | frow) & 3) && txs < iwf) {
            const uint16_t *src = (const uint16_t *)(rdram + (irow & RDMASK));
            uint16_t *dst = (uint16_t *)(rdram + (frow & RDMASK));
            if (st == 1 && sxf == 65536 && !(((txf >> 16) ^ xs) & 1) && (txf >> 16) + (xe - xs) <= iw && !(txf & 0xFFFF)) {
                /* 1:1 row without wrap, same word parity: plain word copy (+ odd ends) */
                int tx = txf >> 16, x = xs;
                if (x & 1) { dst[x ^ 1] = src[tx ^ 1]; x++; tx++; }
                int nw = (xe - x) >> 1;
                memcpy(dst + x, src + tx, (size_t)nw * 4);
                x += nw * 2; tx += nw * 2;
                if (x < xe) dst[x ^ 1] = src[tx ^ 1];
                continue;
            }
            for (int x = xs; x < xe; x += st) {
                dst[x ^ 1] = src[(txf >> 16) ^ 1];
                txf += txs; if (txf >= iwf) txf -= iwf;
            }
            continue;
        }
        if (!direct && ci && !TLUT_IA && !flip && txs < iwf) {
            /* CI image through the combiner (translucent HUD / menu panels): per palette index the result is
             * precomputed: skip, solid colour, or blend with a premultiplied colour */
            static uint8_t cty[256]; static uint16_t csol[256], cpr[256], cpg[256], cpb[256], cia[256];
            int n = bpp == 8 ? 256 : 16;
            if (y == ys) {
                for (int i = 0; i < n; i++) {
                    int pa = (0x800 + ((bpp == 8 ? 0 : palb) + i) * 8) & 0xFFF;
                    uint32_t c = comb_lut((uint16_t)((tmem[pa] << 8) | tmem[pa + 1]), ct, 0);
                    int ca = c & 255;
                    if ((acmp && (ca < athr || (athr == 0 && ca == 0))) || (zskip && ca == 0) || (blend && ca == 0)) cty[i] = 0;
                    else if (!blend || ca == 255) { cty[i] = 1; csol[i] = (uint16_t)(((c >> 27) << 11) | (((c >> 19) & 31) << 6) | (((c >> 11) & 31) << 1) | 1); }
                    else { int a = ca + (ca >> 7); cty[i] = 2; cia[i] = (uint16_t)(256 - a); cpr[i] = (uint16_t)((c >> 27) * a); cpg[i] = (uint16_t)(((c >> 19) & 31) * a); cpb[i] = (uint16_t)(((c >> 11) & 31) * a); }
                }
            }
            const uint8_t *src = rdram + (irow & RDMASK & ~3u);
            uint16_t *dst = (uint16_t *)(rdram + (frow & RDMASK & ~3u));
            int ib = (int)(irow & 3), fh2 = (int)((frow & 2) >> 1);
            for (int x = xs; x < xe; x += st) {
                int tx = txf >> 16;
                int idx = bpp == 8 ? src[(tx + ib) ^ 3] : ((src[((tx >> 1) + ib) ^ 3] >> ((tx & 1) ? 0 : 4)) & 15);
                txf += txs; if (txf >= iwf) txf -= iwf;
                int ty = cty[idx];
                if (!ty) continue;
                uint16_t *dp = &dst[(x + fh2) ^ 1];
                if (ty == 1) { *dp = csol[idx]; continue; }
                uint16_t d = *dp; int ia = cia[idx];
                *dp = (uint16_t)((((cpr[idx] + (d >> 11) * ia) >> 8) << 11) | (((cpg[idx] + ((d >> 6) & 31) * ia) >> 8) << 6) | (((cpb[idx] + ((d >> 1) & 31) * ia) >> 8) << 1) | 1);
            }
            continue;
        }
        for (int x = xs; x < xe; x += st, txf += txs) {
            if (txf >= iwf) txf -= iwf;
            int tx = txf >> 16;
            if (flip) tx = iw - 1 - tx;
            uint16_t v;
            if (bpp == 16) v = MEM_HU(irow + tx * 2);
            else if (bpp == 8) { int pa = (0x800 + MEM_BU(irow + tx) * 8) & 0xFFF; v = (tmem[pa] << 8) | tmem[pa + 1]; }
            else { int b = MEM_BU(irow + (tx >> 1)); int idx = (tx & 1) ? b & 15 : b >> 4;
                   int pa = (0x800 + (palb + idx) * 8) & 0xFFF; v = (tmem[pa] << 8) | tmem[pa + 1]; }
            if (direct) {
                if ((acmp || blend || zskip) && !(v & 1)) continue;
                MEM_HU(frow + x * 2) = v;
                continue;
            }
            uint32_t c = comb_lut(v, ct, ci && TLUT_IA ? 1 : 0);
            int ca = c & 255;
            if (acmp && (ca < athr || (athr == 0 && ca == 0))) continue;
            if (zskip && ca == 0) continue;
            if (blend) {
                if (ca == 0) continue;
                if (ca < 255) { MEM_HU(frow + x * 2) = blend5(c, MEM_HU(frow + x * 2)); continue; }
            }
            MEM_HU(frow + x * 2) = (uint16_t)(((c >> 27) << 11) | (((c >> 19) & 31) << 6) | (((c >> 11) & 31) << 1) | 1);
        }
    }
    return 1;
}

/* ---------------------------------------------------------------- 640-wide layer cache
 * Menus and briefings redraw the same large palette layers every frame (the briefing: room + text panel twice,
 * ~40 ms on the 3DS), while only a few palette colours cycle (the glowing panel borders) or a few rows change
 * (text being typed). For a 1:1 CI layer, per output pixel the palette index, the colour under it and the result
 * are kept; each frame only pixels whose palette rule or underlying colour changed are computed again, the rest is
 * copied. Always full resolution (text stays sharp). Other layers use the normal path. */
#define NBGC 24
typedef struct {
    uint32_t bg, cimg, key, lru; int xs, xe, ys, ye, has, wds;
    uint32_t *rowh; uint16_t *res, *dst; uint8_t *idx; uint64_t *bloom; int cap;   /* cap = pixels (word-aligned rows) */
    uint8_t rty[256]; uint16_t rcol[256], rpr[256], rpg[256], rpb[256], ria[256];
} BgCache;
static BgCache bgc[NBGC]; static uint32_t bgc_clock; static unsigned bgc_stat[6];   /* calls, no result, key changed, alloc failed, full rows, slow chunks */
static inline uint32_t hash_words(uint32_t h, const uint32_t *p, int n) {
    for (int i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u + (uint32_t)i;
    return h;
}
static inline uint16_t rule_px(const uint8_t *ty, const uint16_t *col, const uint16_t *pr, const uint16_t *pg, const uint16_t *pb, const uint16_t *ia, int i, uint16_t d) {
    if (ty[i] == 0) return d;
    if (ty[i] == 1) return col[i];
    int a = ia[i];
    return (uint16_t)((((pr[i] + (d >> 11) * a) >> 8) << 11) | (((pg[i] + ((d >> 6) & 31) * a) >> 8) << 6) | (((pb[i] + ((d >> 1) & 31) * a) >> 8) << 1) | 1);
}
static int bg_cached(uint32_t a, uint32_t ptr, int fmt, int bpp, int pal, int flip, float ix, float iy, int iw, int ih,
                     int fx0, int fy0, int fw, int fh, float scaleW, float scaleH, int ct) {
    { static int e = -1; if (e < 0) { e = getenv("SC_NOBGCACHE") != NULL;
#ifdef __3DS__
        FILE *f = fopen("sdmc:/3ds/sc64/nocache.txt", "r"); if (f) { e = 1; fclose(f); }
#endif
      } if (e || g_nofast) return 0; }
    /* 1:1 CI layers only, integer image offset, no flip */
    if (fmt != 2 || (bpp != 8 && bpp != 4) || flip || TLUT_IA || scaleW != 1.0f || scaleH != 1.0f) return 0;
    if (ix != (float)(int)ix || iy != (float)(int)iy) return 0;
    if (ct == 2) return 0;   /* copy mode (opaque full-screen backgrounds): the normal path is cheap enough */
    int direct = ct == 2 || cc_fast == 2 || (cc_fast == 1 && ct == 0);
    if (!direct && ct == 1 && cc_uses_tex1()) return 0;
    int blend = 0;
    if (ct != 2 && (((oml >> 14) & 1) || ((oml >> 3) & 1))) {
        uint32_t m = oml >> 16;
        int p = (m >> 14) & 3, aa = (m >> 10) & 3, mm = (m >> 6) & 3, b = (m >> 2) & 3;
        if (p == 0 && aa == 0 && mm == 1 && b == 0) blend = 1;
        else if (!(p == 0 && mm == 0)) return 0;
    }
    int acmp = ct == 2 ? (oml & 1) : ((oml & 3) == 1), zskip = ct < 2 && CVG_ZERO_SKIP, athr = (int)(blend_color & 255);
    if (direct && !acmp && !blend && !zskip) return 0;   /* opaque copy: nothing to save */
    int sx0 = scis_x0 >> 2, sy0 = scis_y0 >> 2, sx1 = scis_x1 >> 2, sy1 = scis_y1 >> 2;
    int xs = fx0 < sx0 ? sx0 : fx0, xe = fx0 + fw > sx1 ? sx1 : fx0 + fw, ys = fy0 < sy0 ? sy0 : fy0, ye = fy0 + fh > sy1 ? sy1 : fy0 + fh;
    if (xs < 0) xs = 0;
    if (ys < 0) ys = 0;
    if (xe > cimg_width) xe = cimg_width;
    if (xe - xs < 8 || ye <= ys || ih <= 0 || iw <= 0 || ye - ys > 1024) return 0;
    int tx0 = (int)ix + (xs - fx0);
    if (tx0 < 0 || tx0 + (xe - xs) > iw) return 0;   /* no horizontal wrap */
    int wx0 = xs & ~1, wx1 = (xe + 1) & ~1, wds = (wx1 - wx0) / 2;
    int nr = ye - ys, npx = wds * 2 * nr;
    /* state key (the palette is handled per index) */
    uint32_t key = 2166136261u;
    for (int i = 0; i < 10; i++) key = (key ^ MEM_WU(a + i * 4)) * 16777619u;
    uint32_t st[12] = {comb_hi, comb_lo, 0, 0, 0, oml, omh, (uint32_t)ct, (uint32_t)xs, (uint32_t)xe, (uint32_t)ys, (uint32_t)ye};   /* prim/env/blend colours: in the per-index rules */
    key = hash_words(key, st, 12);
    /* a layer is identified by its image, place and combiner (menus reorder their BG structs every frame) */
    uint32_t id = ptr ^ ((uint32_t)fx0 * 2654435761u) ^ ((uint32_t)fy0 << 7) ^ (comb_lo * 40503u) ^ comb_hi;
    BgCache *c = NULL, *victim = &bgc[0];
    for (int i = 0; i < NBGC; i++) {
        if (bgc[i].bg == id && bgc[i].cimg == cimg_addr) { c = &bgc[i]; break; }
        if (bgc[i].lru < victim->lru) victim = &bgc[i];
    }
    if (!c) { c = victim; c->bg = id; c->cimg = cimg_addr; c->has = 0; }
    c->lru = ++bgc_clock;
    if (c->cap < npx || !c->rowh) {
        free(c->res); free(c->dst); free(c->idx); free(c->rowh); free(c->bloom);
        c->res = c->dst = NULL; c->idx = NULL; c->rowh = NULL; c->bloom = NULL; c->cap = 0;
        for (;;) {   /* short of memory: give up the least recently used other layers first */
            c->res = malloc((size_t)npx * 2); c->dst = malloc((size_t)npx * 2); c->idx = malloc(1); c->rowh = malloc(1025 * 4); c->bloom = malloc(((size_t)npx / 32 + nr + 1) * 32);
            if (c->res && c->dst && c->idx && c->rowh && c->bloom) break;
            free(c->res); free(c->dst); free(c->idx); free(c->rowh); free(c->bloom);
            c->res = c->dst = NULL; c->idx = NULL; c->rowh = NULL; c->bloom = NULL;
            BgCache *old = NULL;
            for (int i = 0; i < NBGC; i++) if (&bgc[i] != c && bgc[i].cap && (!old || bgc[i].lru < old->lru)) old = &bgc[i];
            if (!old) break;
            free(old->res); free(old->dst); free(old->idx); free(old->rowh); free(old->bloom);
            old->res = old->dst = NULL; old->idx = NULL; old->rowh = NULL; old->bloom = NULL; old->cap = 0; old->bg = 0; old->has = 0;
        }
        c->cap = npx;
        if (!c->res || !c->dst || !c->idx || !c->rowh || !c->bloom) { free(c->res); free(c->dst); free(c->idx); free(c->rowh); free(c->bloom); c->res = c->dst = NULL; c->idx = NULL; c->rowh = NULL; c->bloom = NULL; c->cap = 0; c->bg = 0; bgc_stat[3]++; return 0; }
        c->has = 0;
    }
    bgc_stat[0]++; if (!c->has) bgc_stat[1]++; if (c->key != key) bgc_stat[2]++;
    if (g_dldump) plat_log("  bgc %08X cimg %08X has %d keyok %d", a, cimg_addr, c->has, c->key == key);
    if (c->key != key || c->xs != xs || c->xe != xe || c->ys != ys || c->ye != ye || c->wds != wds) {
        /* new or moving/animated layer: the normal (fast, on the 3DS half-resolution) path; once it holds still
         * for a frame it is drawn at full resolution and kept */
        c->key = key; c->xs = xs; c->xe = xe; c->ys = ys; c->ye = ye; c->wds = wds; c->has = 0;
        return 0;
    }
    /* rule per palette index: 0 keep, 1 solid, 2 blend (premultiplied); changed rules -> those pixels again */
    int n = bpp == 8 ? 256 : 16, skip0 = acmp || blend || zskip;
    uint8_t ty[256], rch[256]; uint16_t col[256], pr[256], pg[256], pb[256], ia[256];
    int anych = 0; uint64_t chb[4] = {0, 0, 0, 0};   /* set of the indices whose rule changed */
    for (int i = 0; i < n; i++) {
        int pa = (0x800 + ((bpp == 8 ? 0 : pal * 16) + i) * 8) & 0xFFF;
        uint16_t v = (uint16_t)((tmem[pa] << 8) | tmem[pa + 1]);
        col[i] = pr[i] = pg[i] = pb[i] = ia[i] = 0;
        if (direct) { if (skip0 && !(v & 1)) ty[i] = 0; else { ty[i] = 1; col[i] = v; } }
        else {
            uint32_t cc = comb_lut(v, ct, 0); int ca = cc & 255;
            if ((acmp && (ca < athr || (athr == 0 && ca == 0))) || (zskip && ca == 0) || (blend && ca == 0)) ty[i] = 0;
            else if (!blend || ca == 255) { ty[i] = 1; col[i] = (uint16_t)(((cc >> 27) << 11) | (((cc >> 19) & 31) << 6) | (((cc >> 11) & 31) << 1) | 1); }
            else { int al = ca + (ca >> 7); ty[i] = 2; ia[i] = (uint16_t)(256 - al); pr[i] = (uint16_t)((cc >> 27) * al); pg[i] = (uint16_t)(((cc >> 19) & 31) * al); pb[i] = (uint16_t)(((cc >> 11) & 31) * al); }
        }
        rch[i] = !c->has || ty[i] != c->rty[i] || col[i] != c->rcol[i] || pr[i] != c->rpr[i] || pg[i] != c->rpg[i] || pb[i] != c->rpb[i] || ia[i] != c->ria[i];
        anych |= rch[i]; if (rch[i]) chb[i >> 6] |= 1ull << (i & 63);
    }
    for (int i = n; i < 256; i++) { ty[i] = 0; rch[i] = 0; col[i] = pr[i] = pg[i] = pb[i] = ia[i] = 0; }
    int rowbytes = iw * bpp / 8;
    int keep_dst = 0; for (int i = 0; i < n; i++) if (ty[i] != 1) keep_dst = 1;   /* opaque layers ignore what is under them */
    /* image row hashes; a layer whose image changes in most rows (animation, first frame) takes the normal path
     * this frame and is drawn at full resolution once it holds still */
    static uint32_t nh[1024]; int nfull = 0;
    for (int y = ys; y < ye; y++) {
        int tyy = ((int)iy + (y - fy0)) % ih; if (tyy < 0) tyy += ih;
        uint32_t ia_ = ptr + (uint32_t)(tyy * rowbytes), ia0 = ia_ & ~3u, ia1 = (ia_ + rowbytes + 3) & ~3u;
        nh[y - ys] = hash_words(0x811C9DC5u, (const uint32_t *)(rdram + (ia0 & RDMASK)), (int)(ia1 - ia0) / 4);
        nfull += !c->has || c->rowh[y - ys] != nh[y - ys];
    }
    if (nfull * 2 > nr && (c->rowh[nr] != 1 || memcmp(c->rowh, nh, (size_t)nr * 4))) {
        memcpy(c->rowh, nh, (size_t)nr * 4); c->rowh[nr] = 1;   /* [nr] = 1: these hashes were seen, not drawn */
        c->has = 0; return 0;
    }
    c->rowh[nr] = 0;
    for (int y = ys; y < ye; y++) {
        int r = y - ys;
        int tyy = ((int)iy + (y - fy0)) % ih; if (tyy < 0) tyy += ih;
        uint32_t ia_ = ptr + (uint32_t)(tyy * rowbytes);
        uint32_t h = nh[r];
        int full = !c->has || c->rowh[r] != h || nfull * 2 > nr; bgc_stat[4] += full;
        c->rowh[r] = h;
        int npr = wds * 2, nch = (npr + 31) / 32;   /* 32-pixel chunks, each with a bloom of its palette indices */
        uint64_t *bl = c->bloom + (size_t)r * nch * 4;
        /* palette index of entry k (host order: pixel wx0 + (k ^ 1)), read from the image itself */
        #define PIX_IDX(k) ({ int x_ = wx0 + ((k) ^ 1), tx_ = tx0 + (x_ - xs);             bpp == 8 ? MEM_BU(ia_ + tx_) : (uint8_t)((MEM_BU(ia_ + (tx_ >> 1)) >> ((tx_ & 1) ? 0 : 4)) & 15); })
        if (full) {
            for (int q = 0; q < nch; q++) {
                uint64_t *b = bl + q * 4; b[0] = b[1] = b[2] = b[3] = 0; int k1 = q * 32 + 32 > npr ? npr : q * 32 + 32;
                for (int k = q * 32; k < k1; k++) { int x = wx0 + (k ^ 1); if (x >= xs && x < xe) { int i = PIX_IDX(k); b[i >> 6] |= 1ull << (i & 63); } }
            }
        }
        uint16_t *fbr = (uint16_t *)(rdram + (((cimg_addr + (uint32_t)(y * cimg_width + wx0) * 2) & ~3u) & RDMASK));
        uint16_t *R = c->res + (size_t)r * npr, *D = c->dst + (size_t)r * npr;
        if (!full && !anych && (!keep_dst || !memcmp(fbr, D, (size_t)npr * 2))) { memcpy(fbr, R, (size_t)npr * 2); continue; }
        for (int q = 0; q < nch; q++) {
            int k0 = q * 32, k1 = k0 + 32 > npr ? npr : k0 + 32;
            const uint64_t *b = bl + q * 4;
            if (!full && !((b[0] & chb[0]) | (b[1] & chb[1]) | (b[2] & chb[2]) | (b[3] & chb[3])) && (!keep_dst || !memcmp(fbr + k0, D + k0, (size_t)(k1 - k0) * 2))) {
                memcpy(fbr + k0, R + k0, (size_t)(k1 - k0) * 2); continue;
            }
            bgc_stat[5]++;
            for (int k = k0; k < k1; k++) {
                int x = wx0 + (k ^ 1);
                uint16_t d = fbr[k];
                if (x < xs || x >= xe) { R[k] = d; D[k] = d; continue; }   /* outside the layer (word padding) */
                int i = PIX_IDX(k);
                if (full || rch[i] || (keep_dst && d != D[k])) { D[k] = d; R[k] = rule_px(ty, col, pr, pg, pb, ia, i, d); }
                fbr[k] = R[k];
            }
        }
        #undef PIX_IDX
    }
    if (g_dldump) { int nb = 0, nrc = 0; for (int i = 0; i < 256; i++) nb += (chb[i >> 6] >> (i & 63)) & 1; for (int i = 0; i < n; i++) nrc += rch[i]; plat_log("  bgc done anych %d keep_dst %d chb bits %d changed rules %d", anych, keep_dst, nb, nrc); }
    memcpy(c->rty, ty, 256); memcpy(c->rcol, col, 512); memcpy(c->rpr, pr, 512); memcpy(c->rpg, pg, 512); memcpy(c->rpb, pb, 512); memcpy(c->ria, ia, 512);
    c->has = 1;
    return 1;
}

static void draw_bg_inner(uint32_t a, int scaled);
static void draw_bg(uint32_t a, int scaled) {
    uint64_t t0 = g_dldump ? plat_time_us() : 0;
    draw_bg_inner(a, scaled); hud_after_bg();
    if (g_dldump) plat_log("  bg time %llu us", (unsigned long long)(plat_time_us() - t0));
}
static void draw_bg_inner(uint32_t a, int scaled) {
    if (g_dldump) { uint32_t w[10]; for (int i = 0; i < 10; i++) w[i] = MEM_WU(a + i * 4);
        plat_log("  bg%s %08X: %08X %08X %08X %08X img %08X %08X %08X %08X %08X", scaled ? "1cyc" : "copy", a, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8]); }
    uint16_t imageX = MEM_HU(a + 0), imageW = MEM_HU(a + 2); int16_t frameX = (int16_t)MEM_HU(a + 4); uint16_t frameW = MEM_HU(a + 6);
    uint16_t imageY = MEM_HU(a + 8), imageH = MEM_HU(a + 10); int16_t frameY = (int16_t)MEM_HU(a + 12); uint16_t frameH = MEM_HU(a + 14);
    uint32_t ptr = segaddr(MEM_WU(a + 16));
    uint8_t fmt = MEM_BU(a + 22), siz = MEM_BU(a + 23); uint16_t pal = MEM_HU(a + 24), flip = MEM_HU(a + 26);
    float scaleW = 1, scaleH = 1;
    if (scaled) { scaleW = MEM_HU(a + 28) / 1024.0f; scaleH = MEM_HU(a + 30) / 1024.0f; if (scaleW <= 0) scaleW = 1; if (scaleH <= 0) scaleH = 1; }
    int iw = imageW >> 2, ih = imageH >> 2;
    float ix = imageX / 32.0f, iy = imageY / 32.0f;
    int fx0 = frameX >> 2, fy0 = frameY >> 2, fw = frameW >> 2, fh = frameH >> 2;
    /* BG_1CYC draws its frame with 1-cycle rectangles whose bottom edge is exclusive: the last image row is not
     * shown (the game's HUD layers keep stray health-bar pixels there, seen as dashed lines) */
    if (scaled && fh > 1) fh--;
    int bpp = siz == 0 ? 4 : 8 << (siz - 1);
    int ct = CYCLE_TYPE;
    if (!scaled && iw == 640 && ih == 480 && bpp == 8 && fmt == 2) brief_swap(ptr);
    { extern int g_cur_ovl; if (g_cur_ovl == 1) { hud_check_bg(fx0, fy0, fw, fh); cursor_check_bg(fx0, fy0, fw, fh); } }
    rdp_cost(frameW >> 2, frameH >> 2, ct, (oml >> 14) & 1);
    g_rdp_qclk += (uint64_t)(frameW >> 2) * (frameH >> 2) * bpp / 16;   /* texture loads */
    if (cimg_width >= 640 && cimg_siz == 2 && fw * fh >= 20000 &&
        bg_cached(a, ptr, fmt, bpp, pal, flip, ix, iy, iw, ih, fx0, fy0, fw, fh, scaleW, scaleH, ct)) return;
#if defined(__3DS__) && !defined(SC_DEC)
    /* 640x480 menus are averaged 2x2 for the 320x240 screen: very large layers (full-screen backgrounds, big
     * opaque copies) are drawn at even pixels only and each pixel is then copied to its 2x2 block; smaller layers and
     * text are drawn in full so they stay readable */
    /* never on the score screen (word 800A49B0 = 1): its table is shown enlarged on the top screen (rt/layout.c) */
    if (cimg_width >= 640 && cimg_siz == 2 && fw * fh >= 20000 && !scaled && ct == 2 && MEM_WU(0x800A49B0) != 1) {   /* BG_COPY backgrounds only: 1-cycle
                                                                            * panels carry text (no blurry frames) */
        g_dec = 1;
        int ok = fast_bg(ptr, fmt, bpp, pal, flip, ix, iy, iw, ih, fx0, fy0, fw, fh, scaleW, scaleH, ct);
        g_dec = 0;
        if (ok) {
            int sx0 = scis_x0 >> 2, sy0 = scis_y0 >> 2, sx1 = scis_x1 >> 2, sy1 = scis_y1 >> 2;
            int xs = fx0 < sx0 ? sx0 : fx0, xe = fx0 + fw > sx1 ? sx1 : fx0 + fw, ys = fy0 < sy0 ? sy0 : fy0, ye = fy0 + fh > sy1 ? sy1 : fy0 + fh;
            if (xs < 0) xs = 0;
            if (ys < 0) ys = 0;
            if (xe > cimg_width) xe = cimg_width;
            xs = EVEN_UP(xs); ys = EVEN_UP(ys);
            for (int y = ys; y + 1 < ye; y += 2) {
                uint32_t *r0 = (uint32_t *)(rdram + ((cimg_addr + (uint32_t)(y * cimg_width) * 2) & RDMASK));
                uint32_t *r1 = (uint32_t *)(rdram + ((cimg_addr + (uint32_t)((y + 1) * cimg_width) * 2) & RDMASK));
                for (int x = xs; x + 1 < xe; x += 2) { uint32_t v = r0[x >> 1] >> 16; v |= v << 16; r0[x >> 1] = v; r1[x >> 1] = v; }
            }
            return;
        }
    }
#endif
    if (fast_bg(ptr, fmt, bpp, pal, flip, ix, iy, iw, ih, fx0, fy0, fw, fh, scaleW, scaleH, ct)) return;
    { static int n; if (n < 12) { n++; plat_log("slow bg: fmt %d bpp %d ct %d frame %d,%d %dx%d img %dx%d scale %.3f,%.3f flip %d tlut_ia %d comb %06X %08X oml %08X cc_fast %d", fmt, bpp, ct, fx0, fy0, fw, fh, iw, ih, scaleW, scaleH, flip, TLUT_IA, comb_hi, comb_lo, oml, cc_fast); } }
    int st = DEC ? 2 : 1;
    for (int y = DEC ? (fy0 & 1) : 0; y < fh; y += st) {
        int sy = fy0 + y;
        if (sy < scis_y0 >> 2 || sy >= scis_y1 >> 2) continue;
        int ty = (int)(iy + y * scaleH) % (ih ? ih : 1);
        for (int x = DEC ? (fx0 & 1) : 0; x < fw; x += st) {
            int sxp = fx0 + x;
            if (sxp < scis_x0 >> 2 || sxp >= scis_x1 >> 2) continue;
            int tx = (int)(ix + x * scaleW) % (iw ? iw : 1);
            if (flip) tx = iw - 1 - tx;
            uint32_t col;
            uint32_t off = (ty * iw + tx);
            if (bpp == 16) col = (fmt == 3) ? ia16(MEM_HU(ptr + off * 2)) : rgba5551(MEM_HU(ptr + off * 2));
            else if (bpp == 32) col = MEM_WU(ptr + off * 4);
            else if (bpp == 8) { int v = MEM_BU(ptr + off); col = (fmt == 2) ? tlut_entry(v) : (uint32_t)(v * 0x01010101u); }
            else { int v = MEM_BU(ptr + off / 2); v = (off & 1) ? v & 15 : v >> 4; col = (fmt == 2) ? tlut_entry(pal * 16 + v) : (uint32_t)(v * 17 * 0x01010101u); }
            C4 t0 = c4(col);
            if (ct == 2) { if ((oml & 1) && t0.a == 0) continue; fb_put(sxp, sy, t0.r, t0.g, t0.b); continue; }
            C4 z = {0, 0, 0, 0};
            C4 c = combine_cycle(0, z, t0, t0, c4(prim_color));
            if (ct == 1) c = combine_cycle(1, c, t0, t0, c4(prim_color));
            put_pixel(sxp, sy, c);
        }
    }
}

/* ---------------------------------------------------------------- display list */
static unsigned g_unknown[256];

static uint64_t g_op_us[256];
volatile uint32_t g_gfx_cmd, g_gfx_w0, g_gfx_w1; volatile int g_in_gfx;
static uint32_t ring_a[16], ring_w0[16], ring_w1[16]; static unsigned ring_n;
static int dumped;
static void ring_dump(const char *why) {
    if (dumped++ > 3) return;
    plat_log("gfx ring dump (%s):", why);
    for (unsigned i = ring_n - 16; i != ring_n; i++) plat_log("  %08X: %08X %08X", ring_a[i & 15], ring_w0[i & 15], ring_w1[i & 15]);
    plat_log("  segs: %06X %06X %06X %06X %06X %06X %06X %06X", seg[0], seg[1], seg[2], seg[3], seg[4], seg[5], seg[6], seg[7]);
}

/* ---------------------------------------------------------------- frame skip (os.c: when the game is late)
 * A skipped task is not drawn: its colour image gets a copy of the last drawn frame (and that frame's saved HUD
 * map pixels), so what the VI shows next is the latest picture. */
static uint32_t last_frame_cimg; static int last_frame_w;
static int task_frame(uint32_t task, uint32_t *cimg, int *w) {   /* first SETCIMG of the task's top-level list */
    uint32_t dl = (MEM_WU(task + 48) & 0x7FFFFF) | 0x80000000u;
    for (int i = 0; i < 64; i++) {
        uint32_t w0 = MEM_WU(dl + i * 8), w1 = MEM_WU(dl + i * 8 + 4);
        if ((w0 >> 24) == 0xFF) { if (((w0 >> 19) & 3) != 2) return 0; *cimg = segaddr(w1); *w = (int)(w0 & 0xFFF) + 1; return 1; }
        if ((w0 >> 24) == 0xDF) return 0;
    }
    return 0;
}
int gfx_skip(uint32_t task, int first) {
    /* skipped frame: tasks drawing into a shown colour image are not drawn; a double-buffered target gets a copy
     * of the last picture (with its saved HUD map pixels), a single-buffered one keeps what it shows */
    extern int os_is_display_fb(uint32_t);
    uint32_t cimg; int w;
    if (!task_frame(task, &cimg, &w) || !os_is_display_fb(cimg)) return 0;   /* helper image: draw it */
    (void)first;
    /* single-buffered (the target is the picture on screen, e.g. the briefing): never skipped - the game changes
     * parts of it between its drawing tasks, a skipped frame would show them half done */
    if (cimg == last_frame_cimg) return 0;
    if (!last_frame_cimg || w != last_frame_w || (w != 320 && w != 640)) return 1;
    uint32_t bytes = (uint32_t)w * (w > 320 ? 480 : 240) * 2;
    for (int i = 0; i < 200 && plat_fb_busy(cimg); i++) plat_sleep_us(250);
    memmove(rdram + (cimg & RDMASK), rdram + (last_frame_cimg & RDMASK), bytes);
    int s = hud_fb[0] == last_frame_cimg ? 0 : hud_fb[1] == last_frame_cimg ? 1 : -1;
    if (s >= 0) {
        int d = s ^ 1;
        hud_fb[d] = cimg; memcpy(hud_valid[d], hud_valid[s], sizeof hud_valid[d]);
        memcpy(hud_under[d], hud_under[s], sizeof hud_under[d]); memcpy(hud_box[d], hud_box[s], sizeof hud_box[d]);
        memcpy(hud_filled[d], hud_filled[s], sizeof hud_filled[d]);
    }
    s = cur_fb[0] == last_frame_cimg ? 0 : cur_fb[1] == last_frame_cimg ? 1 : -1;
    if (s >= 0) {
        int d = s ^ 1;
        cur_fb[d] = cimg; cur_px[d] = cur_px[s]; cur_py[d] = cur_py[s]; cur_ph[d] = cur_ph[s]; memcpy(cur_pre[d], cur_pre[s], sizeof cur_pre[d]);
    }
    last_frame_cimg = cimg;
    return 1;
}

static void gfx_run2(uint32_t task);
void gfx_run(uint32_t task) {
    { static long at = -2; if (at == -2) { const char *e = getenv("SC_DLDUMP"); at = e ? atol(e) : -1; }
      g_dldump = at >= 0 && (long)g_vi_count >= at && (long)g_vi_count < at + 6; }
    { static int init; if (!init) { init = 1; g_nofast = getenv("SC_NOFAST") != NULL; } }
    { extern int os_is_display_fb(uint32_t); uint32_t c; int w; if (task_frame(task, &c, &w) && os_is_display_fb(c)) { last_frame_cimg = c; last_frame_w = w;
        for (int i = 0; i < 200 && plat_fb_busy(c); i++) plat_sleep_us(250); } }   /* core 1 still shows it from there */
    g_in_gfx = 1; gfx_run2(task); g_in_gfx = 0;
    static int n; if (++n % 120 == 0) {
        { char b[600]; int k = 0; for (int i = 0; i < 256; i++) if (g_op_us[i] > 20000) k += sprintf(b + k, "%02X:%llums ", i, (unsigned long long)(g_op_us[i] / 1000));
          plat_log("gfx op time: %s  bgcache calls %u nores %u keychg %u allocfail %u fullrows %u slowchunks %u", b, bgc_stat[0], bgc_stat[1], bgc_stat[2], bgc_stat[3], bgc_stat[4], bgc_stat[5]); memset(bgc_stat, 0, sizeof bgc_stat); memset(g_op_us, 0, sizeof g_op_us); } plat_log("gfx px fast %u slow %u rej %u %u %u %u %u %u %u comb %06X %08X om %06X %08X", g_fast_px, g_slow_px, g_rej[0], g_rej[1], g_rej[2], g_rej[3], g_rej[4], g_rej[5], g_rej[6], g_rej_comb[0], g_rej_comb[1], g_rej_om[0], g_rej_om[1]); g_fast_px = g_slow_px = 0; memset(g_rej, 0, sizeof g_rej); }
}
static void gfx_run2(uint32_t task) {
    memset(hud_taken, 0, sizeof hud_taken);
    {
        static uint32_t seen[8]; static int ns;
        uint32_t uc = MEM_WU(task + 16), ud = MEM_WU(task + 24);
        int f = 0; for (int i = 0; i < ns; i++) if (seen[i] == uc) f = 1;
        if (!f && ns < 8) {
            seen[ns++] = uc;
            char str[80]; int k = 0;
            /* find the version string in ucode data */
            for (uint32_t a = ud; a < ud + 0x800 && k == 0; a++)
                if (MEM_BU(a) == 'R' && MEM_BU(a + 1) == 'S' && MEM_BU(a + 2) == 'P') { for (; k < 79 && MEM_BU(a + k) >= 32; k++) str[k] = MEM_BU(a + k); }
            str[k] = 0;
            plat_log("gfx ucode %08X data %08X: %s", uc, ud, str);
        }
    }
    uint32_t dl = (MEM_WU(task + 48) & 0x7FFFFF) | 0x80000000u;
    uint32_t stack[18]; int sp = 0;
    for (int guard = 0; guard < 200000; guard++) {
        if ((guard & 7) == 7) {
            static uint64_t ly; uint64_t nt = plat_time_us();
            if (nt - ly > 3000) { extern void os_gfx_yield(void); ly = nt; os_gfx_yield(); ly = plat_time_us(); }
        }
        uint32_t w0 = MEM_WU(dl), w1 = MEM_WU(dl + 4);
        uint32_t cmdaddr = dl;
        dl += 8;
        uint32_t op = w0 >> 24;
        g_gfx_cmd = cmdaddr; g_gfx_w0 = w0; g_gfx_w1 = w1;
        uint64_t tcmd = plat_time_us();
        if (g_dldump) plat_log("DL %08X: %08X %08X  cyc %d tile0 fmt %d siz %d timg %08X fmt %d siz %d w %d prim %08X comb %06X %08X oml %08X", cmdaddr, w0, w1, CYCLE_TYPE, tiles[0].fmt, tiles[0].siz, timg_addr, timg_fmt, timg_siz, timg_width, prim_color, comb_hi, comb_lo, oml);
        ring_a[ring_n & 15] = cmdaddr; ring_w0[ring_n & 15] = w0; ring_w1[ring_n & 15] = w1; ring_n++;
        switch (op) {
        case 0x00: break;                                   /* SPNOOP */
        case 0x01: draw_sprite_rect(segaddr(w1), 0); break; /* OBJ_RECTANGLE */
        case 0x02: draw_sprite_rect(segaddr(w1), 1); break; /* OBJ_SPRITE (rotation ignored) */
        case 0x04: break;                                   /* SELECT_DL */
        case 0x05: obj_loadtxtr(segaddr(w1)); break;        /* OBJ_LOADTXTR */
        case 0x06: obj_loadtxtr(segaddr(w1)); draw_sprite_rect(segaddr(w1) + 24, 1); break; /* LDTX_SPRITE */
        case 0x07: obj_loadtxtr(segaddr(w1)); draw_sprite_rect(segaddr(w1) + 24, 0); break; /* LDTX_RECT */
        case 0x08: obj_loadtxtr(segaddr(w1)); draw_sprite_rect(segaddr(w1) + 24, 1); break; /* LDTX_RECT_R */
        case 0x09: draw_bg(segaddr(w1), 1); break;          /* BG_1CYC */
        case 0x0A: draw_bg(segaddr(w1), 0); break;          /* BG_COPY */
        case 0x0B: obj_rendermode = w1; break;              /* OBJ_RENDERMODE */
        case 0xDA: draw_sprite_rect(segaddr(w1), 1); break; /* OBJ_RECTANGLE_R */
        case 0xDC: {                                        /* OBJ_MOVEMEM */
            uint32_t a = segaddr(w1);
            int len = ((w0 >> 16) & 0xFF);
            if (len >= 0x17) { /* uObjMtx: A,B,C,D (s15.16), X,Y (s10.2), BaseScaleX/Y */
                mtx_A = MEM_W(a); mtx_B = MEM_W(a + 4); mtx_C = MEM_W(a + 8); mtx_D = MEM_W(a + 12);
                mtx_X = (int16_t)MEM_HU(a + 16); mtx_Y = (int16_t)MEM_HU(a + 18);
                mtx_BaseScaleX = MEM_HU(a + 20); mtx_BaseScaleY = MEM_HU(a + 22);
            } else { /* uObjSubMtx: X,Y,BaseScaleX/Y */
                mtx_X = (int16_t)MEM_HU(a); mtx_Y = (int16_t)MEM_HU(a + 2);
                mtx_BaseScaleX = MEM_HU(a + 4); mtx_BaseScaleY = MEM_HU(a + 6);
            }
            if (!mtx_BaseScaleX) mtx_BaseScaleX = 1024;
            if (!mtx_BaseScaleY) mtx_BaseScaleY = 1024;
            break;
        }
        case 0xDB: if (((w0 >> 16) & 0xFF) == 6) seg[((w0 & 0xFFFF) >> 2) & 15] = w1 & 0xFFFFFF; break; /* MOVEWORD segment */
        case 0xDE: if (!(w0 & 0x10000)) { if (sp < 18) stack[sp++] = dl; } dl = segaddr(w1); break;
        case 0xDF: if (!sp) return; dl = stack[--sp]; break;
        case 0xE1: rdphalf1 = w1; break;
        case 0xF1: rdphalf2 = w1; break;
        case 0xE2: { int sft = 32 - ((w0 >> 8) & 0xFF) - ((w0 & 0xFF) + 1), len = (w0 & 0xFF) + 1;
            uint32_t m = (len >= 32 ? 0xFFFFFFFFu : ((1u << len) - 1)) << sft; oml = (oml & ~m) | (w1 & m); break; }
        case 0xE3: { int sft = 32 - ((w0 >> 8) & 0xFF) - ((w0 & 0xFF) + 1), len = (w0 & 0xFF) + 1;
            uint32_t m = (len >= 32 ? 0xFFFFFFFFu : ((1u << len) - 1)) << sft; omh = (omh & ~m) | (w1 & m); break; }
        case 0xE4: case 0xE5: { /* TEXRECT(FLIP): followed by E1 (s,t) and F1 (dsdx,dtdy) */
            uint32_t h1w = MEM_WU(dl + 4), h2w = MEM_WU(dl + 12);
            if ((MEM_WU(dl) >> 24) == 0xE1) { dl += 16; } else { h1w = rdphalf1; h2w = rdphalf2; }
            int xl = (w0 >> 12) & 0xFFF, yl = w0 & 0xFFF, tile = (w1 >> 24) & 7, xh = (w1 >> 12) & 0xFFF, yh = w1 & 0xFFF;
            int s = (int16_t)(h1w >> 16), t = (int16_t)h1w, dsdx = (int16_t)(h2w >> 16), dtdy = (int16_t)h2w;
            tex_rect(tile, xh, yh, xl, yl, s, t, dsdx, dtdy, op == 0xE5);
            break;
        }
        case 0xE6: case 0xE7: case 0xE8: case 0xE9: break;  /* syncs */
        case 0xED: scis_x0 = (w0 >> 12) & 0xFFF; scis_y0 = w0 & 0xFFF; scis_x1 = (w1 >> 12) & 0xFFF; scis_y1 = w1 & 0xFFF; break;
        case 0xEF: { /* SETOTHERMODE (full) */ omh = w0 & 0xFFFFFF; oml = w1; break; }
        case 0xF0: load_tlut((w1 >> 24) & 7, (w0 >> 12) & 0xFFF, w0 & 0xFFF, (w1 >> 12) & 0xFFF, w1 & 0xFFF); break;
        case 0xF2: { Tile *t = &tiles[(w1 >> 24) & 7]; t->uls = (w0 >> 12) & 0xFFF; t->ult = w0 & 0xFFF; t->lrs = (w1 >> 12) & 0xFFF; t->lrt = w1 & 0xFFF; break; }
        case 0xF3: load_block((w1 >> 24) & 7, (w0 >> 12) & 0xFFF, w0 & 0xFFF, (w1 >> 12) & 0xFFF, w1 & 0xFFF); break;
        case 0xF4: load_tile((w1 >> 24) & 7, (w0 >> 12) & 0xFFF, w0 & 0xFFF, (w1 >> 12) & 0xFFF, w1 & 0xFFF); break;
        case 0xF5: { Tile *t = &tiles[(w1 >> 24) & 7];
            t->fmt = (w0 >> 21) & 7; t->siz = (w0 >> 19) & 3; t->line = (w0 >> 9) & 0x1FF; t->tmem = w0 & 0x1FF;
            t->pal = (w1 >> 20) & 15; t->cmt = (w1 >> 18) & 3; t->maskt = (w1 >> 14) & 15; t->shiftt = (w1 >> 10) & 15;
            t->cms = (w1 >> 8) & 3; t->masks = (w1 >> 4) & 15; t->shifts = w1 & 15; break; }
        case 0xF6: fill_rect((w1 >> 12) & 0xFFF, w1 & 0xFFF, (w0 >> 12) & 0xFFF, w0 & 0xFFF); break;
        case 0xF7: fill_color = w1; break;
        case 0xF8: fog_color = w1; break;
        case 0xF9: blend_color = w1; break;
        case 0xFA: prim_color = w1; prim_lod = w0 & 0xFF; break;
        case 0xFB: env_color = w1; break;
        case 0xFC: comb_hi = w0 & 0xFFFFFF; comb_lo = w1; classify_combine(); break;
        case 0xFD: timg_fmt = (w0 >> 21) & 7; timg_siz = (w0 >> 19) & 3; timg_width = (w0 & 0xFFF) + 1; timg_addr = segaddr(w1); break;
        case 0xFE: break;                                   /* SETZIMG */
        case 0xFF: cimg_siz = (w0 >> 19) & 3; cimg_width = (w0 & 0xFFF) + 1; cimg_addr = segaddr(w1);
            /* a new picture in this framebuffer: HUD layers saved for its previous picture are stale
             * (e.g. the pause menu draws no HUD) */
            for (int s2 = 0; s2 < 2; s2++) { if (hud_fb[s2] == cimg_addr) memset(hud_valid[s2], 0, sizeof hud_valid[s2]); if (cur_fb[s2] == cimg_addr) cur_ph[s2] = 0; }
            break;
        default:
            if (!g_unknown[op]++) { plat_log("gfx: unhandled opcode %02X (%08X %08X) at %08X", op, w0, w1, cmdaddr); ring_dump("opcode"); }
        }
        g_op_us[op] += plat_time_us() - tcmd;
#ifndef __3DS__
        {   /* SC_PIXWATCH=x,y: log the commands that change that pixel of a 320-wide picture */
            static int px = -2, py; if (px == -2) { const char *e = getenv("SC_PIXWATCH"); px = -1; if (e) sscanf(e, "%d,%d", &px, &py); }
            if (px >= 0 && cimg_width == 320) { static uint16_t last; static uint32_t lastimg; uint16_t v = MEM_HU(cimg_addr + (py * 320 + px) * 2);
                if (cimg_addr != lastimg) { lastimg = cimg_addr; last = v; }
                else if (v != last) { plat_log("pixwatch vi %llu: %08X %08X %08X -> %04X (was %04X) tile0 fmt %d siz %d timg %08X comb %06X %08X oml %08X prim %08X", (unsigned long long)g_vi_count, cmdaddr, w0, w1, v, last, tiles[0].fmt, tiles[0].siz, timg_addr, comb_hi, comb_lo, oml, prim_color); last = v; } }
        }
#endif
    }
}
