/* Two-screen layout (3DS, and the PC preview SC_LAYOUT=3ds).
 * Bottom (touch, 320x240): the game picture (640x480 menus averaged down 2x2).  In-game the minimap stays here
 *   (tap it to jump); the status block, the resource counters and the command card are lifted off the picture
 *   (the map pixels under them were saved by the renderer, rt/gfx.c hud_*).
 * Top (400x240): race console from hud.dat (beta console art, tools/make_hud.py) or plain;
 *   in-game: status block 1.3x (upper left), resources 1.3x (upper right), the command card in the console's
 *   minimap frame with the 3DS buttons drawn on its arrows (X/Y/A/B = C-up/left/right/down) and the hotkeys
 *   under it, the selected unit's wireframe in the info panel.
 * Pixels are N64 RGBA5551, row-major. */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "rec.h"
#include "gfx.h"
#include "layout.h"
#include "plat.h"
#include "font.h"
#include "os.h"
extern volatile uint32_t g_brief_vi;

/* hud.dat: 1 (v1) or 3 (v2: Terran, Protoss, Zerg) top backgrounds + unit wireframes */
static const uint16_t *hud_bg[3]; static int n_bg;
static const uint8_t *wire_ptr[256]; static uint8_t wire_w[256], wire_h[256]; static int nwire;
static int text_w(const char *s) {
    int x = 0;
    for (; *s; s++) { int c = *s; if (c >= 'a' && c <= 'z') c -= 32; if (c < 32 || c > 95) c = '?'; x += font_w[c - 32] + 1; }
    return x;
}
static uint16_t rgb(int r, int g, int b);
static uint16_t twire[24]; static const uint8_t *sw_tab; static int have_sw;   /* sections[10][4], alt[10][4], shield[8][2], zerg[6][4] */
static void hud_load(void) {
    static int tried; if (tried) return; tried = 1;
    uint32_t n = 0; uint8_t *d = plat_load_file("hud.dat", &n);
    if (!d || n < 8 + 400 * 240 * 2 || memcmp(d, "SCHD", 4)) return;
    n_bg = d[4] >= 2 ? 3 : 1;
    if (n < 8 + (uint32_t)n_bg * 400 * 240 * 2 + 4) { n_bg = 0; return; }
    for (int i = 0; i < n_bg; i++) hud_bg[i] = (const uint16_t *)(d + 8 + i * 400 * 240 * 2);
    uint8_t *p = d + 8 + n_bg * 400 * 240 * 2;
    nwire = p[0] | p[1] << 8; p += 4;
    if (nwire > 256) nwire = 256;
    for (int i = 0; i < nwire; i++) { wire_w[i] = p[0]; wire_h[i] = p[1]; wire_ptr[i] = p + 2; p += 2 + p[0] * p[1]; }
    if (d[4] >= 4 && p + 72 + 120 <= d + n) {   /* v4: PC statwire colours + stage tables */
        for (int i = 0; i < 24; i++) twire[i] = rgb(p[i * 3], p[i * 3 + 1], p[i * 3 + 2]);
        sw_tab = p + 72; have_sw = 1;
    }
}

/* race of a unit type (PC unit ids): 0 Terran, 1 Protoss, 2 Zerg, -1 other */
static int race_of(int t) {
    if (t <= 34 || t == 58 || (t >= 106 && t <= 129)) return 0;
    if (t == 60 || t == 61 || t == 63 || (t >= 64 && t <= 88) || (t >= 154 && t <= 172)) return 1;
    if ((t >= 35 && t <= 57) || t == 59 || t == 62 || t == 103 || (t >= 130 && t <= 153)) return 2;
    return -1;
}

/* UI blocks moved to the top screen (picture coordinates inside the overlay layer that holds them).
 * The minimap (layer 1) stays on the bottom screen. */
enum { B_STATUS, B_RES, B_CARD, NB };
static const struct { int reg, x0, y0, x1, y1; } ui_blocks[NB] = {
    {0, 16, 12, 120, 152},    /* status: name, portrait, hp, upgrade levels / training queue (x from the saved region's left edge) */
    {2, 232, 16, 304, 117},   /* resources / supply */
    {4, 176, 160, 312, 221},  /* command card (C-button arrows + labels) */
};

/* the picture is read from a private copy when the platform made one (plat_3ds: taken at present time, so the
 * game can't change it while the screen thread composes), else from RDRAM.  Same byte layout as RDRAM. */
static const uint8_t *src_copy;
void layout_set_source(const void *p) { src_copy = (const uint8_t *)p; }
static inline uint16_t fbraw(uint32_t fb, int w, int x, int y) {
    uint32_t o = (uint32_t)(y * w + x) * 2;
    return src_copy ? *(const uint16_t *)(src_copy + (o ^ 2)) : MEM_HU(fb + o);
}
static inline uint32_t fbword(uint32_t fb, uint32_t o) { return src_copy ? *(const uint32_t *)(src_copy + o) : MEM_WU(fb + o); }
/* the game cursor is the frame's last layer (48x48, over the HUD too): gfx.c keeps the picture under it.  Everything
 * here reads the picture without the cursor (fbpix); the bottom screen gets only the cursor's own pixels back over
 * the lifted blocks (it used to keep a box of raw picture around the cursor: bits of the N64 HUD, or a black patch in
 * the keyed command card area, on the map wherever the cursor rested there, e.g. after setting a rally point) */
static const uint16_t *cur_pic; static int cur_x, cur_y, cur_h;
static inline int in_cursor(int x, int y) { return cur_pic && x >= cur_x && x < cur_x + 48 && y >= cur_y && y < cur_y + cur_h; }
static inline uint16_t fbpix(uint32_t fb, int w, int x, int y) { return in_cursor(x, y) ? cur_pic[(y - cur_y) * 48 + (x - cur_x)] : fbraw(fb, w, x, y); }

/* the advisor / message dialog: a yellow frame whose left edge runs down x~38 over the status block area */
int layout_dialog_open(uint32_t fb, int w) {
    int yellow = 0;
    for (int y = 40; y < 100; y += 4)
        for (int x = 36; x <= 41; x++) {
            uint16_t v = fbpix(fb, w, x, y);
            int r = (v >> 11) & 31, g = (v >> 6) & 31, b = (v >> 1) & 31;
            if (r >= 22 && g >= 20 && b <= 12) { yellow++; break; }
        }
    if (yellow < 10) return 0;
    /* and its top edge: a long yellow line (frame 38..281 x 20..118); yellow map pixels alone don't make one */
    for (int y = 16; y <= 26; y++) {
        int n = 0;
        for (int x = 40; x < 280; x += 2) {
            uint16_t v = fbpix(fb, w, x, y);
            int r = (v >> 11) & 31, g = (v >> 6) & 31, b = (v >> 1) & 31;
            n += r >= 22 && g >= 20 && b <= 12;
        }
        if (n >= 75) return 1;
    }
    return 0;
}

static void put_text(uint16_t *top, int x, int y, const char *s, uint16_t col) {
    for (; *s; s++) {
        int c = *s; if (c >= 'a' && c <= 'z') c -= 32;
        if (c < 32 || c > 95) c = '?';
        const uint8_t *g = font_bits[c - 32];
        for (int r = 0; r < FONT_H; r++)
            for (int k = 0; k < 8; k++)
                if (g[r] & (0x80 >> k)) { int tx = x + k, ty = y + r; if (tx >= 0 && tx < 400 && ty >= 0 && ty < 240) top[ty * 400 + tx] = col; }
        x += font_w[c - 32] + 1;
    }
}
static uint16_t rgb(int r, int g, int b) { return (uint16_t)(((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | 1); }
/* a 3DS face button: filled circle + letter */
static void put_button(uint16_t *top, int cx, int cy, char letter, uint16_t col) {
    for (int y = -6; y <= 6; y++)
        for (int x = -6; x <= 6; x++) {
            int d = x * x + y * y; if (d > 40) continue;
            int tx = cx + x, ty = cy + y; if (tx < 0 || tx >= 400 || ty < 0 || ty >= 240) continue;
            top[ty * 400 + tx] = d > 26 ? rgb(230, 230, 230) : col;
        }
    char s[2] = {letter, 0};
    put_text(top, cx - 2, cy - 5, s, rgb(255, 255, 255));
}

static int card_key;   /* this frame's card was drawn over HUD_CARD_KEY (gfx_hud_filled): its pixels are those != key */
/* the keyed card is the game's translucent card over black (backing at prim alpha 0x40): its own colours back */
static int card_gain = 4;
static uint16_t card_bright(uint16_t v) {
    int r = ((v >> 11) & 31) * card_gain, g = ((v >> 6) & 31) * card_gain, b = ((v >> 1) & 31) * card_gain;
    if (r > 31) r = 31;
    if (g > 31) g = 31;
    if (b > 31) b = 31;
    return (uint16_t)((r << 11) | (g << 6) | (b << 1) | 1);
}
static uint16_t card_fbpix(uint32_t fb, int w, int x, int y) { uint16_t v = fbpix(fb, w, x, y); return card_key ? card_bright(v) : v; }
/* HUD pixel of a lifted block: differs from the saved map (or, for the keyed card, from the key colour) */
static inline int hud_px(int k, uint16_t v, const uint16_t *u, int i) { return k == B_CARD && card_key ? v != HUD_CARD_KEY : v != u[i]; }
/* content box of a lifted block: pixels that differ from the saved map */
static int block_box(uint32_t fb, int w, int k, const uint16_t *u, int *bx0, int *by0, int *bx1, int *by1) {
    const HudRect *r = &gfx_hud_rects[ui_blocks[k].reg];
    int rw = r->x1 - r->x0, x0 = 999, y0 = 999, x1 = -1, y1 = -1;
    for (int y = ui_blocks[k].y0; y < ui_blocks[k].y1; y++)
        for (int x = ui_blocks[k].x0; x < ui_blocks[k].x1; x++)
            if (hud_px(k, fbpix(fb, w, x, y), u, (y - r->y0) * rw + (x - r->x0))) {
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
    if (x1 < 0) return 0;
    *bx0 = x0; *by0 = y0; *bx1 = x1 + 1; *by1 = y1 + 1;
    return 1;
}
/* copy the HUD pixels of a block (not the map under it) scaled sc100/100 to the top screen */
static int yellowish(uint16_t v) { int r = (v >> 11) & 31, g = (v >> 6) & 31, b = (v >> 1) & 31; return r >= 20 && g >= 16 && b <= 12; }
static const struct { int x, y; char l; uint8_t r, g, b; } card_arrows[4] = {
    {245, 174, 'X', 40, 90, 200}, {233, 184, 'Y', 40, 160, 60}, {257, 184, 'A', 200, 40, 40}, {245, 194, 'L', 120, 120, 130}};   /* C-down = L alone (B is back) */
static int near_arrow(int x, int y) {
    for (int i = 0; i < 4; i++) { int dx = x - card_arrows[i].x, dy = y - card_arrows[i].y; if (dx * dx + dy * dy <= 81) return 1; }
    return 0;
}
static void blit_block(uint16_t *top, uint32_t fb, int w, int k, const uint16_t *u, int sx0, int sy0, int sx1, int sy1, int dx, int dy, int sc100) {
    const HudRect *r = &gfx_hud_rects[ui_blocks[k].reg];
    int rw = r->x1 - r->x0, dw = (sx1 - sx0) * sc100 / 100, dh = (sy1 - sy0) * sc100 / 100;
    for (int y = 0; y < dh; y++)
        for (int x = 0; x < dw; x++) {
            int sx = sx0 + x * 100 / sc100, sy = sy0 + y * 100 / sc100;
            uint16_t v = fbpix(fb, w, sx, sy);
            if (!hud_px(k, v, u, (sy - r->y0) * rw + (sx - r->x0))) continue;   /* map / cursor, not HUD */
            if (k == B_CARD && card_key) v = card_bright(v);
            if (k == B_CARD && yellowish(v) && near_arrow(sx, sy)) continue;   /* arrows: 3DS buttons drawn instead */
            int tx = dx + x, ty = dy + y;
            if (tx >= 0 && tx < 400 && ty >= 0 && ty < 240) top[ty * 400 + tx] = v;
        }
}

/* box-filtered copy of picture rect (sx0,sy0)-(sx1,sy1) to dw x dh at (dx,dy) on the top screen */
static void scale_region(uint16_t *top, uint32_t fb, int w, int sx0, int sy0, int sx1, int sy1, int dx, int dy, int dw, int dh) {
    int sw = sx1 - sx0, sh = sy1 - sy0;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    for (int y = 0; y < dh; y++) {
        int ty = dy + y; if (ty < 0 || ty >= 240) continue;
        int ya = sy0 + y * sh / dh, yb = sy0 + (y + 1) * sh / dh; if (yb <= ya) yb = ya + 1;
        for (int x = 0; x < dw; x++) {
            int tx = dx + x; if (tx < 0 || tx >= 400) continue;
            int xa = sx0 + x * sw / dw, xb = sx0 + (x + 1) * sw / dw; if (xb <= xa) xb = xa + 1;
            int r = 0, g = 0, b = 0, n = 0;
            for (int yy = ya; yy < yb; yy++) for (int xx = xa; xx < xb; xx++) {
                uint16_t v = fbpix(fb, w, xx, yy); r += (v >> 11) & 31; g += (v >> 6) & 31; b += (v >> 1) & 31; n++;
            }
            top[ty * 400 + tx] = (uint16_t)(((r / n) << 11) | ((g / n) << 6) | ((b / n) << 1) | 1);
        }
    }
}
/* briefing (640x480): the message panel and the objectives on the top screen, fixed layout (no jumping while the
 * text types out or the borders glow): panel text area (206,84)-(580,298), objectives (48,338)-(392,424), 0.78x */
static void brief_top(uint16_t *top, uint32_t fb, int w) {
    static const int src[2][4] = {{206, 84, 580, 298}, {48, 338, 392, 424}};
    const uint16_t frame = rgb(110, 80, 160);
    int y = 1;
    for (int i = 0; i < 2; i++) {
        int sw = src[i][2] - src[i][0], sh = src[i][3] - src[i][1];
        int dw = sw * 78 / 100, dh = sh * 78 / 100, dx = (400 - dw) / 2;
        if (i == 1) y = 239 - dh;
        for (int yy = y - 1; yy < y + dh + 1; yy++) for (int xx = dx - 2; xx < dx + dw + 2; xx++)
            if (yy >= 0 && yy < 240 && xx >= 0 && xx < 400) top[yy * 400 + xx] = frame;
        scale_region(top, fb, w, src[i][0], src[i][1], src[i][2], src[i][3], dx, y, dw, dh);
    }
}

/* darkened box behind text on the art background */
static void shade_box(uint16_t *top, int x0, int y0, int x1, int y1) {
    for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
        if (x < 0 || x >= 400 || y < 0 || y >= 240) continue;
        uint16_t v = top[y * 400 + x];
        int edge = x == x0 || y == y0 || x == x1 - 1 || y == y1 - 1;
        top[y * 400 + x] = edge ? rgb(90, 100, 120) : (uint16_t)((((v >> 11) & 31) / 3) << 11 | ((((v >> 6) & 31) / 3) << 6) | ((((v >> 1) & 31) / 3) << 1) | 1);
    }
}
/* 3DS buttons on the command card's C arrows, the N64-B order icon relabelled TAP */
static void card_buttons(uint16_t *top, uint32_t fb, int w, const uint16_t *u, int bx0, int by0, int bx1, int by1, int ox, int oy) {
    const HudRect *hr = &gfx_hud_rects[ui_blocks[B_CARD].reg]; int hw = hr->x1 - hr->x0;
    for (int i = 0; i < 4; i++) {
        int yel = 0;   /* the arrow is shown when that command exists */
        for (int dy = -3; dy <= 3; dy++) for (int dx = -3; dx <= 3; dx++)
            if (yellowish(card_fbpix(fb, w, card_arrows[i].x + dx, card_arrows[i].y + dy))) yel++;
        if (yel >= 3) put_button(top, card_arrows[i].x + ox, card_arrows[i].y + oy, card_arrows[i].l, rgb(card_arrows[i].r, card_arrows[i].g, card_arrows[i].b));
    }
    int gx0 = 999, gy0 = 999, gx1 = -1, gy1 = -1;
    for (int y = by0; y < by1; y++)
        for (int x = bx0; x < bx1; x++) {
            uint16_t v = card_fbpix(fb, w, x, y);
            int r = (v >> 11) & 31, g = (v >> 6) & 31, b = (v >> 1) & 31;
            if (g >= 16 && r <= 10 && b <= 10 && !near_arrow(x, y) &&
                hud_px(B_CARD, v, u, (y - hr->y0) * hw + (x - hr->x0))) {   /* HUD pixels only (not green map/units) */ if (x < gx0) gx0 = x; if (x > gx1) gx1 = x; if (y < gy0) gy0 = y; if (y > gy1) gy1 = y; }
        }
    if (gx1 >= 0 && gx1 - gx0 < 16 && gy1 - gy0 < 16) {
        int cx = gx1 + ox - 9, cy = (gy0 + gy1) / 2 + oy;   /* box ends at the icon's right edge (label follows) */
        for (int y = cy - 6; y <= cy + 6; y++) for (int x = cx - 11; x <= cx + 10; x++)
            if (x >= 0 && x < 400 && y >= 0 && y < 240) top[y * 400 + x] = (y == cy - 6 || y == cy + 6 || x == cx - 11 || x == cx + 10) ? rgb(230, 230, 230) : rgb(40, 140, 60);
        put_text(top, cx - 9, cy - 5, "TAP", rgb(255, 255, 255));
    }
}
/* HUD pixels of a picture rect from the status layer (map pixels skipped) to the top screen, sc100/100 */
static int status_clip = 400;   /* right edge on the top screen */
static void blit_status(uint16_t *top, uint32_t fb, int w, const uint16_t *u, int sx0, int sy0, int sx1, int sy1, int dx, int dy, int sc100) {
    const HudRect *r = &gfx_hud_rects[0];
    int rw = r->x1 - r->x0, dw = (sx1 - sx0) * sc100 / 100, dh = (sy1 - sy0) * sc100 / 100;
    for (int y = 0; y < dh; y++)
        for (int x = 0; x < dw; x++) {
            int sx = sx0 + x * 100 / sc100, sy = sy0 + y * 100 / sc100;
            if (sx < r->x0 || sx >= r->x1 || sy < r->y0 || sy >= r->y1) continue;
            uint16_t v = fbpix(fb, w, sx, sy);
            if (u[(sy - r->y0) * rw + (sx - r->x0)] == v) continue;
            int tx = dx + x, ty = dy + y;
            if (tx >= 0 && tx < status_clip && ty >= 0 && ty < 240) top[ty * 400 + tx] = v;
        }
}
static int status_hud(uint32_t fb, int w, const uint16_t *u, int x, int y) {   /* a HUD (not map) pixel */
    const HudRect *r = &gfx_hud_rects[0];
    return fbpix(fb, w, x, y) != u[(y - r->y0) * (r->x1 - r->x0) + (x - r->x0)];
}
/* PC-style wireframe: sections green -> yellow -> red as hit points go down (Zerg: purple -> blue), the shield
 * outline of shielded units in blue, fading with the shields */
static void draw_wire(uint16_t *top, int ut, uint32_t unit, int ox, int oy, int sc100) {
    int ww = wire_w[ut], wh = wire_h[ut], race = race_of(ut);
    int hp = 0, hpmax = 1, sh = 0; static uint32_t sh_unit; static int sh_max;
    if ((unit >> 23) == 0x100) {
        hp = (int32_t)MEM_WU(unit + 8) >> 8; sh = (int32_t)MEM_WU(unit + 0x60) >> 8;
        if (ut < 228) hpmax = (int32_t)MEM_WU(0x800C8AB8 + ut * 4) >> 8;
        if (unit != sh_unit) { sh_unit = unit; sh_max = sh; } else if (sh > sh_max) sh_max = sh;
    }
    if (hpmax <= 0) hpmax = 1;
    if (hp < 0) hp = 0;
    if (hp > hpmax) hp = hpmax;
    /* colours as the PC status wireframe (statwire.cpp): body sections by stage hp*9/max (4 twire colours, laid on
     * the sections in an order that is random per unit), the shield ring by shields*7/max, Zerg shades by hp*5/max */
    const uint16_t green = rgb(16, 252, 24), yellow = rgb(252, 252, 56);
    uint16_t sec[4], zc[4], o1 = 0, o2 = 0;
    if (have_sw) {
        uint32_t rnd = (unit >> 3) * 2654435761u >> 24;
        int hpr = hp > 0 ? hp : 0, st9 = hpr * 9 / hpmax, st5 = hpr * 5 / hpmax;
        if (st9 > 9) st9 = 9;
        if (st5 > 5) st5 = 5;
        const uint8_t *t = sw_tab + ((rnd & 1) ? 40 : 0) + st9 * 4;
        int used[4] = {0, 0, 0, 0};
        for (int k = 0; k < 4; k++) {
            int slot = (int)(((rnd >> k) & 7) * 3 / 7);
            while (used[slot]) slot = (slot + 1) & 3;
            used[slot] = 1; sec[slot] = twire[t[k] < 24 ? t[k] : 2];
        }
        const uint8_t *z = sw_tab + 96 + st5 * 4;
        for (int k = 0; k < 4; k++) zc[k] = twire[z[k] < 24 ? z[k] : 2];
        if (race == 1 && sh_max > 0) {
            int st7 = sh * 7 / sh_max; if (st7 > 7) st7 = 7;
            const uint8_t *q = sw_tab + 80 + st7 * 2;
            o1 = twire[q[0] < 24 ? q[0] : 2]; o2 = twire[q[1] < 24 ? q[1] : 2];
        }
    } else {
        for (int k = 0; k < 4; k++) sec[k] = zc[k] = green;
    }
    int dw = ww * sc100 / 100, dh = wh * sc100 / 100;
    for (int y = 0; y < dh; y++)
        for (int x = 0; x < dw; x++) {
            /* keep thin lines: any code in the source block, body sections first */
            int xa = x * 100 / sc100, xb = (x + 1) * 100 / sc100, ya = y * 100 / sc100, yb = (y + 1) * 100 / sc100, c = 0;
            if (xb <= xa) xb = xa + 1;
            if (yb <= ya) yb = ya + 1;
            for (int yy = ya; yy < yb && yy < wh; yy++) for (int xx = xa; xx < xb && xx < ww; xx++) {
                int v = wire_ptr[ut][yy * ww + xx];
                if ((v >= 3 && v != 7) || (v && !c)) c = v;
            }
            if (!c) continue;
            uint16_t col = c >= 3 && c <= 6 ? sec[c - 3] : c >= 8 && c <= 11 ? zc[c - 8] : c == 1 ? o1 : c == 2 ? o2 : green;
            if (!col) continue;
            int tx = ox + x, ty = oy + y;
            if (tx >= 0 && tx < 400 && ty >= 0 && ty < 240) top[ty * 400 + tx] = col;
        }
    /* hit points (and shields) under it */
    if ((unit >> 23) == 0x100) {
        char b[24];
        uint16_t hc = hp * 3 > hpmax * 2 ? green : hp * 3 > hpmax ? yellow : rgb(230, 40, 40);
        int ty = oy + dh + 1;
        #define TXT_X(str) ({ int x_ = ox + (dw - (int)strlen(str) * 7) / 2; x_ < 133 ? 133 : x_; })   /* inside the panel */
        if (race == 1 && sh_max > 0) { sprintf(b, "%d/%d", sh, sh_max); put_text(top, TXT_X(b), ty, b, rgb(90, 140, 255)); ty += 10; }
        sprintf(b, "%d/%d", hp, hpmax); put_text(top, TXT_X(b), ty, b, hc);
        #undef TXT_X
    }
}
/* portrait box: animated PC portraits (portrait.dat, tools/make_portraits.py) or the ROM's own (os.c loads them on the
 * game thread).  Grey frame as the N64's, 42x39 at (353,184). */
uint8_t g_romport_pic[30 * 28]; volatile int g_romport_want = -1, g_romport_have = -1;
extern volatile uint32_t g_talk_unit; extern volatile uint64_t g_talk_vi; extern volatile int g_talk_len;
#define PORT_X 353
#define PORT_Y 184
#define PORT_FRAME rgb(107, 115, 123)
static struct { int state, w, h, n; uint16_t unit[228]; uint8_t *clips, *buf; uint32_t cap; } pdat;   /* state: 0 untried, 1 ok, -1 none */
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void pdat_open(void) {
    uint8_t h[16 + 456];
    pdat.state = -1;
    if (plat_read_at("portrait.dat", 0, h, sizeof h) != sizeof h || memcmp(h, "SCPT", 4) || le32(h + 4) != 1) return;
    pdat.w = h[8] | h[9] << 8; pdat.h = h[10] | h[11] << 8; pdat.n = h[12] | h[13] << 8;
    if (pdat.w != 40 || pdat.h != 37 || pdat.n < 1 || pdat.n > 256) return;
    for (int i = 0; i < 228; i++) pdat.unit[i] = h[16 + 2 * i] | h[17 + 2 * i] << 8;
    pdat.clips = malloc(pdat.n * 64);
    if (!pdat.clips || plat_read_at("portrait.dat", sizeof h, pdat.clips, pdat.n * 64) != pdat.n * 64) return;
    int mx = 0;
    for (int i = 0; i < pdat.n * 8; i++) { int f = pdat.clips[i * 8 + 4] | pdat.clips[i * 8 + 5] << 8; if (f > mx) mx = f; }
    if (mx > 64) return;
    pdat.cap = 512 + mx * 40 * 37; pdat.buf = malloc(pdat.cap);
    if (pdat.buf) { pdat.state = 1; plat_log("portrait.dat: %d portraits", pdat.n); }
}
static void port_frame(uint16_t *top) {
    uint16_t f = PORT_FRAME;
    for (int x = 0; x < 42; x++) top[PORT_Y * 400 + PORT_X + x] = top[(PORT_Y + 38) * 400 + PORT_X + x] = f;
    for (int y = 0; y < 39; y++) top[(PORT_Y + y) * 400 + PORT_X] = top[(PORT_Y + y) * 400 + PORT_X + 41] = f;
}
/* 1 = drawn */
static int pc_portrait(uint16_t *top, int type, int talking) {
    static int cur = -1, clip, talk_clip; static uint64_t t0; static uint32_t seed = 12345;
    if (!pdat.state) pdat_open();
    if (pdat.state != 1 || type < 0 || type >= 228) return 0;
    int p = pdat.unit[type]; if (p >= pdat.n) return 0;
    const uint8_t *e = pdat.clips + p * 64;
    uint64_t now = g_vi_count; int load = 0, nf = 0, ms = 0;
    if (cur == p) {
        nf = e[clip * 8 + 4] | e[clip * 8 + 5] << 8; ms = e[clip * 8 + 6] | e[clip * 8 + 7] << 8; if (!ms) ms = 100;
        load = (now - t0) * 50 / 3 >= (uint64_t)nf * ms || now < t0 || talking != talk_clip;   /* clip over, or starts / stops talking */
    }
    if (cur != p || load) {
        int c[4], n = 0, base = talking ? 4 : 0, was = cur == p ? clip : -1;
        for (int k = 0; k < 4; k++) if (le32(e + (base + k) * 8)) c[n++] = base + k;
        if (!n) for (int k = 0; k < 8; k++) if (le32(e + k * 8)) { c[0] = k; n = 1; break; }
        if (!n) return 0;
        seed = seed * 1103515245u + 12345u + (uint32_t)now;
        clip = c[!talking && (seed >> 16 & 1) ? 0 : (seed >> 20) % n];   /* idle: mostly the calm first clip */
        nf = e[clip * 8 + 4] | e[clip * 8 + 5] << 8; ms = e[clip * 8 + 6] | e[clip * 8 + 7] << 8; if (!ms) ms = 100;
        int sz = 512 + nf * 40 * 37;
        if (clip != was) {
            cur = -1;
            if (nf < 1 || plat_read_at("portrait.dat", le32(e + clip * 8), pdat.buf, sz) != sz) { plat_log("portrait.dat: read failed"); pdat.state = -1; return 0; }
        }
        cur = p; t0 = now; talk_clip = talking;
    }
    int f = (int)((now - t0) * 50 / 3 / ms); if (f >= nf) f = nf - 1;
    const uint8_t *pal = pdat.buf, *s = pdat.buf + 512 + f * 40 * 37;
    port_frame(top);
    for (int y = 0; y < 37; y++) { uint16_t *d = top + (PORT_Y + 1 + y) * 400 + PORT_X + 1; for (int x = 0; x < 40; x++, s++) d[x] = pal[*s * 2] | pal[*s * 2 + 1] << 8; }
    return 1;
}
static void rom_portrait(uint16_t *top, int type) {
    int id = type >= 0 && type < 228 ? MEM_BU(0x800C6ABC + type) - 1 : -1;   /* the game's table: unit type -> portrait + 1 */
    if (id < 0) id = type >= 106 && type <= 129 ? 0x18 : type >= 130 && type <= 153 ? 0x40 : type >= 154 && type <= 175 ? 0x0A : -1;   /* buildings: Adjutant, Overmind, Aldaris */
    if (id < 0) return;
    g_romport_want = id;
    if (g_romport_have != id) return;
    port_frame(top);
    for (int y = 0; y < 37; y++) for (int x = 0; x < 40; x++)
        top[(PORT_Y + 1 + y) * 400 + PORT_X + 1 + x] = MEM_HU(0x800A5F30 + 2 * g_romport_pic[y * 28 / 37 * 30 + x * 30 / 40]) | 1;
}
/* the console's info panel (centre screen 130..340 x 160..236) and portrait box (352..396 x 182..236):
 * wireframe + hit points left, the N64 status text (name / building lines) and upgrade icons right */
static void info_panel(uint16_t *top, uint32_t fb, int w, const uint16_t *u, int race) {
    (void)race;
    int ut = MEM_HU(0x800FD0B0), single, n = 0; uint32_t who = 0, talker = g_talk_unit;
    { int p = MEM_BU(0x800A5B0E) & 3;
      for (int i = 0; i < 18; i++) { uint32_t su = MEM_WU(0x800C0C00 + p * 0x48 + i * 4); if (su) { n++; if (!who || su == talker) who = su; } } }   /* selection; the speaker, else the first */
    single = n <= 1;
    uint32_t unit = MEM_WU(0x800FD110);
#ifndef __3DS__
    {   /* debug: SC_SHOWUNIT="vi": from that retrace every unit type in turn, 10 retraces each */
        static long sv = -1; if (sv < 0) sv = getenv("SC_SHOWUNIT") ? atol(getenv("SC_SHOWUNIT")) : 0;
        if (sv && (long)g_vi_count >= sv) {
            int t = (int)(g_vi_count - sv) / 10; char b[8];
            if (t < 228) { if (t < nwire && wire_ptr[t]) draw_wire(top, t, 0, 134, 160, 80); if (!pc_portrait(top, t, 0)) rom_portrait(top, t); sprintf(b, "%d", t); put_text(top, 250, 170, b, rgb(255, 255, 255)); return; }
        }
    }
#endif
    if (ut < nwire && wire_ptr[ut] && single) draw_wire(top, ut, unit, 134, 160, 80);
    int tx = single && ut < nwire ? 192 : 136;
    /* portrait: the grey-framed box at (16,25)-(48,56) */
    int portrait = 1;
    { static const uint8_t fp[6][2] = {{16, 32}, {16, 46}, {47, 32}, {47, 46}, {28, 25}, {28, 54}};
      for (int i = 0; i < 6 && portrait; i++) {
          uint16_t v = fbpix(fb, w, fp[i][0], fp[i][1]);
          int r = (v >> 11) & 31, g = (v >> 6) & 31, b = (v >> 1) & 31, mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
          if (!status_hud(fb, w, u, fp[i][0], fp[i][1]) || mn < 9 || mx - mn > 5) portrait = 0;
      } }
    status_clip = 340;
    blit_status(top, fb, w, u, 16, 13, 120, 25, tx, 162, 100);                 /* name / "Units: n" */
    if (!portrait) blit_status(top, fb, w, u, 16, 25, 120, 56, tx, 174, 100);           /* building: its text lines */
    /* whose portrait: the selected unit (a producing building / egg: the unit being made, as the N64 shows), in a group
     * the unit that spoke last */
    if (single) who = unit;
    if ((who >> 23) == 0x100 && (n || portrait)) {
        int type = MEM_HU(who + 0x64), talking = 0;
        if (single && portrait && (type == 36 || type == 59 || (type >= 106 && type <= 175))) {
            int q = MEM_BU(who + 160); type = q < 5 ? MEM_HU(who + 148 + 2 * q) : 228;
        }
        else if (who == talker) { int len = g_talk_len / 75; if (len < 60) len = 60; if (len > 150) len = 150;   /* compressed bytes, ~4500 a second -> retraces */
            talking = g_vi_count - g_talk_vi < (uint64_t)len; }
        if (!pc_portrait(top, type, talking)) {
            if (portrait) { status_clip = 400; blit_status(top, fb, w, u, 16, 25, 49, 56, PORT_X, PORT_Y, 130); status_clip = 340; }
            else rom_portrait(top, type);
        }
    }
    /* training queue (building producing): a progress bar frame (17..67 x 56..62) and slots 2..5 below it (16..36,
     * 21 px apart from y 64) -> top of the upper screen, between the controls box and the resources */
    int queue = status_hud(fb, w, u, 60, 56) && status_hud(fb, w, u, 60, 62) && status_hud(fb, w, u, 67, 59);
    if (queue) {
        int ns = 0;
        for (int i = 0; i < 4; i++) if (status_hud(fb, w, u, 16, 64 + i * 21 + 10) || status_hud(fb, w, u, 26, 64 + i * 21 + 2)) ns = i + 1;
        shade_box(top, 156, 4, 296, 62);
        put_text(top, 162, 8, "TRAINING", rgb(150, 230, 150));
        status_clip = 296;
        blit_status(top, fb, w, u, 16, 55, 69, 64, 162, 20, 120);   /* progress bar */
        for (int i = 0; i < ns; i++) blit_status(top, fb, w, u, 16, 64 + i * 21, 37, 85 + i * 21, 162 + i * 26, 34, 120);
        status_clip = 400;
        return;
    }
    /* upgrade icons (16..40, 15 px rows from y 57) in a row */
    for (int i = 0; i < 4; i++) {
        int y0 = 57 + i * 15;
        if (!status_hud(fb, w, u, 18, y0 + 3)) break;
        blit_status(top, fb, w, u, 16, y0, 40, y0 + 15, tx + i * 26, 212, 100);
    }
    status_clip = 400;
}

int layout_compose(uint32_t fb, int w, int h, uint16_t *bottom, uint16_t *top) {
    extern int g_cur_ovl; extern int build_box_open(void);
    int ingame = 0, game = g_cur_ovl == 1 && w <= 320;
    cur_pic = game ? gfx_cursor_under(fb, &cur_x, &cur_y, &cur_h) : NULL;
    const uint16_t *under[NB] = {0};
    if (w <= 320) {
        for (int y = 0; y < 240 && y < h; y++) {
            uint32_t row = (uint32_t)(y * w) * 2;
            uint16_t *d = bottom + y * 320;
            for (int x = 0; x < 320; x += 2) { uint32_t p = fbword(fb, row + x * 2); d[x] = (uint16_t)(p >> 16); d[x + 1] = (uint16_t)p; }
        }
        card_key = game && gfx_hud_filled(fb, ui_blocks[B_CARD].reg);
        if (game && !layout_dialog_open(fb, w)) {
            int box = build_box_open();
            for (int k = 0; k < NB; k++) {
                if (k == B_CARD && box) continue;   /* the master build box sits there: keep it touchable */
                const uint16_t *u = gfx_hud_under(fb, ui_blocks[k].reg);
                if (!u) continue;
                under[k] = u; ingame = 1;
            }
        }
    } else {
        /* 640x480 menus: 2x2 blocks to one pixel */
        for (int y = 0; y < 240; y++) {
            uint32_t r0 = (uint32_t)(y * 2 * w) * 2, r1 = r0 + (uint32_t)w * 2;
            uint16_t *d = bottom + y * 320;
            for (int x = 0; x < 320; x++) {
                uint32_t a = fbword(fb, r0 + x * 4), b = fbword(fb, r1 + x * 4);
                uint32_t p0 = a >> 16, p1 = a & 0xFFFF, p2 = b >> 16, p3 = b & 0xFFFF;
                uint32_t rr = ((p0 >> 11) & 31) + ((p1 >> 11) & 31) + ((p2 >> 11) & 31) + ((p3 >> 11) & 31);
                uint32_t gg = ((p0 >> 6) & 31) + ((p1 >> 6) & 31) + ((p2 >> 6) & 31) + ((p3 >> 6) & 31);
                uint32_t bb = ((p0 >> 1) & 31) + ((p1 >> 1) & 31) + ((p2 >> 1) & 31) + ((p3 >> 1) & 31);
                /* half average, half the brightest of the four: thin light text stays crisp */
                uint32_t m = p0, lm = ((p0 >> 11) & 31) + ((p0 >> 6) & 31) + ((p0 >> 1) & 31), l;
                l = ((p1 >> 11) & 31) + ((p1 >> 6) & 31) + ((p1 >> 1) & 31); if (l > lm) { lm = l; m = p1; }
                l = ((p2 >> 11) & 31) + ((p2 >> 6) & 31) + ((p2 >> 1) & 31); if (l > lm) { lm = l; m = p2; }
                l = ((p3 >> 11) & 31) + ((p3 >> 6) & 31) + ((p3 >> 1) & 31); if (l > lm) { lm = l; m = p3; }
                rr = (rr + ((m >> 11) & 31) * 4) >> 3; gg = (gg + ((m >> 6) & 31) * 4) >> 3; bb = (bb + ((m >> 1) & 31) * 4) >> 3;
                d[x] = (uint16_t)((rr << 11) | (gg << 6) | (bb << 1) | 1);
            }
        }
    }
    /* race of the player: the game selects the player's main building at mission start; afterwards the race of
     * selections owned by that player (selection types 800FD0B0, units 800FD110, owner byte +0x4C) */
    static int my_owner = -1, race;
    if (g_cur_ovl != 1) my_owner = -1;
    else {
        uint32_t sel = MEM_WU(0x800FD110); int t = MEM_HU(0x800FD0B0);
        if (t != 0xE4 && (sel >> 23) == 0x100) {
            int own = MEM_BU(sel + 0x4C);
            if (my_owner < 0) my_owner = own;
            if (own == my_owner) { int r = race_of(t); if (r >= 0) race = r; }
        }
    }
    /* campaigns (and the menus/briefings of a chosen episode): the episode byte 800D1182 (0..5 = I..VI) decides */
    /* menus and briefings: the episode byte 800D1182 (0..5 = I..VI); in-game the race the player chose / the mission
     * gives (byte 800AFDB0 + player: 0 Zerg, 1 Terran, 2 Protoss; Brood War units of other races don't change it) */
    { static const signed char ep_race[6] = {0, 2, 1, 1, 0, 2}; int ep = MEM_BU(0x800D1182);
      if (g_cur_ovl == 1) { int pr = MEM_BU(0x800AFDB0 + (MEM_BU(0x800A5B0E) & 3)); if (pr <= 2) race = pr == 0 ? 2 : pr == 1 ? 0 : 1; }
      else if (ep < 6) race = ep_race[ep]; }
    /* top screen */
    hud_load();
    const uint16_t *bg = n_bg ? hud_bg[n_bg == 3 ? race : 0] : NULL;
    if (bg) memcpy(top, bg, 400 * 240 * 2);
    else { const uint16_t bgc = (2 << 11) | (2 << 6) | (4 << 1) | 1; for (int i = 0; i < 400 * 240; i++) top[i] = bgc; }
    const uint16_t txt = rgb(150, 230, 150), dim = rgb(120, 140, 160);
    if (ingame) {
        /* upper left: the controls */
        shade_box(top, 4, 4, 150, 66);
        if (MEM_BU(0x800A6339)) {
            put_text(top, 10, 8, "PLACE BUILDING:", txt);
            put_text(top, 10, 19, "TAP OR A: PLACE", txt);
            put_text(top, 10, 30, "B/L CANCEL", txt);
            put_text(top, 10, 41, "D-PAD SCROLL", txt);
        } else if (build_box_open()) {
            put_text(top, 10, 8, "BUILD MENU:", txt);
            put_text(top, 10, 19, "TAP AN ICON", txt);
            put_text(top, 10, 30, "B BACK", txt);
        } else {
            put_text(top, 10, 8, "L+R BUILD MENU", txt);
            put_text(top, 10, 19, "B BACK  R TYPE", txt);
            put_text(top, 10, 30, "L+B DESELECT", txt);
            put_text(top, 10, 41, "TAP SELECT/ORDER", txt);
            put_text(top, 10, 52, "D-PAD SCROLL", txt);
        }
        int bx0, by0, bx1, by1;
        if (under[B_RES] && block_box(fb, w, B_RES, under[B_RES], &bx0, &by0, &bx1, &by1)) {
            int dw = (bx1 - bx0) * 130 / 100;
            blit_block(top, fb, w, B_RES, under[B_RES], bx0, by0, bx1, by1, 394 - dw, 4, 130);
        }
        /* command card in the console's left frame (inner 8..114 x 126..236), 1:1, 3DS buttons on its arrows */
        if (under[B_CARD] && block_box(fb, w, B_CARD, under[B_CARD], &bx0, &by0, &bx1, &by1)) {
            int cw = bx1 - bx0, ch = by1 - by0, ox = 8 + (106 - cw) / 2 - bx0, oy = 126 + (110 - ch) / 2 - by0;
            if (ox + bx0 < 4) ox = 4 - bx0;
            blit_block(top, fb, w, B_CARD, under[B_CARD], bx0, by0, bx1, by1, ox + bx0, oy + by0, 100);
            card_buttons(top, fb, w, under[B_CARD], bx0, by0, bx1, by1, ox, oy);
        }
        if (under[B_STATUS]) info_panel(top, fb, w, under[B_STATUS], race);
        { extern uint64_t g_allies_shown_until; extern int g_allies_names[8], g_allies_n;
          if (g_vi_count < g_allies_shown_until && g_allies_n) {
              /* box sized from the text (font rows are FONT_H high): names used to run over its bottom edge */
              char nm[8][26]; int wmax = text_w("ALLIED:") + 12;
              for (int i = 0; i < g_allies_n; i++) {
                  int a = 0x800AFF4C + g_allies_names[i] * 36 + 11, k;
                  for (k = 0; k < 25; k++) { char ch = (char)MEM_BU((uint32_t)a + k); if (!ch) break; nm[i][k] = ch < 32 || ch > 126 ? ' ' : ch; }
                  nm[i][k] = 0;
                  while (k > 0 && text_w(nm[i]) + 18 > 190) nm[i][--k] = 0;
                  if (text_w(nm[i]) + 18 > wmax) wmax = text_w(nm[i]) + 18;
              }
              shade_box(top, 4, 70, 4 + wmax + 6, 70 + 3 + (g_allies_n + 1) * (FONT_H + 1) + 2);
              put_text(top, 10, 73, "ALLIED:", txt);
              for (int i = 0; i < g_allies_n; i++) put_text(top, 16, 73 + (i + 1) * (FONT_H + 1), nm[i], txt);
          } }
    } else if (game && build_box_open()) {
        put_text(top, 10, 192, "TAP AN ICON", txt);
        put_text(top, 10, 203, "B BACK", dim);
    } else if (game && layout_dialog_open(fb, w)) {
        put_text(top, 140, 170, "TAP OR A: NEXT", txt);
    } else if (game && MEM_BU(0x800A2E14)) {
        put_text(top, 140, 170, "TAP A MENU ITEM", txt);
        put_text(top, 140, 184, "A SELECT  B / L BACK", dim);
    } else if (g_cur_ovl == 0 && w >= 640 && MEM_WU(0x800A49B0) == 1) {
        /* score screen (word 800A49B0 = 1 only there: 0 in the menus and briefings, 6 in a game): its table
         * (640x480 picture 62..562 x 40..340, all four tabs) enlarged on the top screen, 0.8x = 1.6x the bottom */
        scale_region(top, fb, w, 62, 40, 562, 340, 0, 0, 400, 240);
    } else if (g_cur_ovl == 0 && w >= 640 && (uint32_t)g_vi_count - g_brief_vi < 90) {
        brief_top(top, fb, w);
    } else if (g_cur_ovl == 0) {
        extern int g_setup_on, g_setup_gt, g_setup_players, g_opt_allies, g_opt_teams; char b[48];
        put_text(top, 140, 214, "SELECT: QUIT GAME", dim);
        if (g_setup_on) {
            static const char *gtn[4] = {"MELEE: COMPUTERS VS YOU", "FREE FOR ALL", "ALLIED MELEE", "TEAM MELEE"};
            put_text(top, 140, 160, gtn[g_setup_gt & 3], txt);
            if (g_setup_gt == 2) { sprintf(b, "Y: ALLIES %d OF %d COMPUTERS", g_opt_allies, g_setup_players - 1); put_text(top, 140, 172, b, txt); }
            else if (g_setup_gt == 3) { sprintf(b, "Y: TEAMS %d (%d PLAYERS)", g_opt_teams, g_setup_players); put_text(top, 140, 172, b, txt); }
            put_text(top, 140, 190, "GAMETYPE: D-PAD LEFT/RIGHT", dim);
        }
    }
    /* keyed card not lifted (pop-up shown): the key colour left in its area -> the map */
    if (card_key && !under[B_CARD]) {
        const uint16_t *u = gfx_hud_under(fb, ui_blocks[B_CARD].reg);
        const HudRect *r = &gfx_hud_rects[ui_blocks[B_CARD].reg]; int rw = r->x1 - r->x0;
        if (u) for (int y = r->y0; y < r->y1; y++) for (int x = r->x0; x < r->x1; x++)
            if (bottom[y * 320 + x] == HUD_CARD_KEY) bottom[y * 320 + x] = u[(y - r->y0) * rw + (x - r->x0)];
    }
    /* bottom: the lifted blocks' map pixels back */
    for (int k = 0; k < NB; k++) {
        const uint16_t *u = under[k];
        if (!u) continue;
        const HudRect *r = &gfx_hud_rects[ui_blocks[k].reg];
        int rw = r->x1 - r->x0;
        for (int y = ui_blocks[k].y0; y < ui_blocks[k].y1; y++)
            for (int x = ui_blocks[k].x0; x < ui_blocks[k].x1; x++)
                if (!in_cursor(x, y) || fbraw(fb, w, x, y) == fbpix(fb, w, x, y)) bottom[y * 320 + x] = u[(y - r->y0) * rw + (x - r->x0)];
    }
    return ingame;
}
