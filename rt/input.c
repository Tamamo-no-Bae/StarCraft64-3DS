/* Touch + button controls (shared by the PC host and the 3DS), WC2-port style:
 *   tap           = in-game: own unit under the finger (or nothing selected) = select (N64 A); with units
 *                   selected, ground / enemy / minerals = order (N64 B: move, attack, gather).  After a command
 *                   button (C), the next tap targets the command (A).  Menus: A at the finger.
 *   L + tap       = forced order (B)
 *   drag          = cursor follows the finger with A held (box select)
 *   in-game buttons (3DS layout only): X/Y/A/L = C-up/C-left/C-right/C-down (the command card diamond; L alone),
 *   B = back (N64 B while a card sub-menu / target / placement is open; L alone also cancels a placement), L+B = deselect (game select function, no units), L+R = Z+R master build box, L+SELECT = Z+L minimap, D-pad = scroll the map.
 *   Pause menus (800A2E14 != 0): A/B/D-pad as on the N64; a tap moves the highlight to the tapped item, then A.
 * The cursor is the game's own: floats at 800AFDBC/800AFDC4 (+4 per player, player byte 800A5B0E),
 * shorts at 800AFDCC/800AFE18, all in 640x480 space (see FINDINGS.md "Controls"). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rec.h"
#include "plat.h"
#include "input.h"
#include "os.h"

static int t_down, t_x, t_y, t_sx, t_sy, t_drag, t_l;
static int pulse_btn, pulse_frames, pulse_delay;
static int l_held, l_used, cmd_pulse;
int g_deselect_req;                  /* L+B: clear the player's selection (done on the game thread) */
int g_input_3ds;                     /* 3DS button layout (3DS build, PC with SC_LAYOUT=3ds) */
static int tap_decide;               /* tap waiting for the hover check (select or order) */
static int armed; static uint64_t armed_at;   /* a command button was pressed: the next tap (within 10 s) targets it (A) */
static int menu_tap, menu_steps; static uint64_t menu_next;   /* pause-menu tap: move highlight, then A */
static int dbl_r;                    /* double tap: R after the select */
static inline int paused(void) { return MEM_BU(0x800A2E14) != 0; }
static inline int ingame(void) { extern int g_cur_ovl; return g_cur_ovl == 1; }
extern uint32_t g_vi_cur_fb_pub; extern int g_vi_width_pub;

/* the N64 command card: yellow C-button arrows at the lower right of the in-game picture */
/* + the master build box (Z+R): 3x3 icon grid at the lower right, its edge icons are the C shortcuts */
static const struct { int x, y; uint16_t btn; } cmd_icons[8] = {
    {233, 184, 0x0002 /* C-left */}, {257, 184, 0x0001 /* C-right */}, {245, 194, 0x0004 /* C-down */}, {245, 174, 0x0008 /* C-up */},
    {248, 184, 0x0002}, {296, 184, 0x0001}, {272, 208, 0x0004}, {272, 160, 0x0008}};
static int is_yellow(int x, int y) {
    uint32_t fb = g_vi_cur_fb_pub; int w = g_vi_width_pub;
    if (!fb || w != 320 || x < 0 || y < 0 || x >= 320 || y >= 240) return 0;
    uint16_t v = MEM_HU(fb + (uint32_t)(y * w + x) * 2);
    int r = (v >> 11) & 31, g = (v >> 6) & 31, b = (v >> 1) & 31;
    return r >= 24 && g >= 20 && b <= 12;
}
/* master build box (Z+R): open flags bytes 800C68C1 / 800C6A64, highlighted cell word 800AFE0C (+4*player): -1 before
 * the first use, else 0..8 (row * 3 + column; both levels: categories and the buildings/units grid) */
int build_box_cell(void) {
    if (!ingame()) return -1;
    int p = MEM_BU(0x800A5B0E) & 3;
    if (!MEM_BU(0x800C6A64)) return -1;   /* 1 while a 3x3 box (build box, larva box, ...) is shown,
                                            * not in the pause menu or during placement; the cell word keeps its value */
    int32_t v = (int32_t)MEM_WU(0x800AFE0C + p * 4);
    return v >= 0 && v <= 8 ? v : -1;
}
int build_box_open(void) { return build_box_cell() >= 0; }
/* box cell under a tap (picture coordinates): centres x 247/272/296, y 160/184/208 */
static int box_cell_at(int x, int y) {
    if (x < 234 || x >= 310 || y < 146 || y >= 222) return -1;
    int c = x < 260 ? 0 : x < 284 ? 1 : 2, r = y < 172 ? 0 : y < 196 ? 1 : 2;
    return r * 3 + c;
}
static int box_tap, box_target, box_steps, box_sx, box_sy, box_stick, box_after, box_prev; static uint64_t box_next;
static int command_icon_at(int x, int y) {
    extern int g_cur_ovl;
    if (g_cur_ovl != 1) return 0;
    int best = -1, bd = 1 << 30;
    for (int i = 0; i < 8; i++) { int dx = x - cmd_icons[i].x, dy = y - cmd_icons[i].y, d = dx * dx + dy * dy; if (d < bd) { bd = d; best = i; } }
    if (bd > 11 * 11) return 0;
    for (int dy = -5; dy <= 5; dy++) for (int dx = -5; dx <= 5; dx++)
        if (is_yellow(cmd_icons[best].x + dx, cmd_icons[best].y + dy)) return cmd_icons[best].btn;
    return 0;
}

/* 3DS L: modifier for touch (L+tap = order); pressed and released without a touch = N64 Z */
void input_l(int held) {
    if (held && !l_held) l_used = 0;
    if (!held && l_held && !l_used && !pulse_frames) {
        /* L alone in a running game: C-down (advanced build etc.; B is back); placing a building, pause menus and
         * boxes: N64 B (cancel / back); old layout: Z */
        if (g_input_3ds && ingame() && !paused() && !MEM_BU(0x800A6339)) {
            pulse_btn = 0x0004; pulse_delay = 0; pulse_frames = 3; cmd_pulse = 1; t_down = 0; armed = 1; armed_at = g_vi_count;
        } else { pulse_btn = g_input_3ds ? 0x4000 : 0x2000; pulse_delay = 0; pulse_frames = 3; cmd_pulse = 1; t_down = 0; armed = 0; } }
    l_held = held;
}
static int advisor_dialog(void);
static int scr_w = 320, scr_h = 240;   /* touch space = the shown game picture */

static void put_float(uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); MEM_WU(a) = u; }

static void set_cursor(int sx, int sy) {
    int p = MEM_BU(0x800A5B0E) & 3;
    /* game space is 640x480 */
    float gx = (float)(sx * 640 / scr_w), gy = (float)(sy * 480 / scr_h);
    put_float(0x800AFDBC + p * 4, gx);
    put_float(0x800AFDC4 + p * 4, gy);
    MEM_HU(0x800AFDCC + p * 4) = (uint16_t)gx; MEM_HU(0x800AFDCE + p * 4) = (uint16_t)gy;
    MEM_HU(0x800AFE18 + p * 4) = (uint16_t)gx; MEM_HU(0x800AFE1A + p * 4) = (uint16_t)gy;
}

/* Single-Player window (640x480 menu; tabs Episode / Scenario / Load Saved at y 45..68, x 60..215 / 232..390 /
 * 412..575; list lines 24 px apart from y 147).  The highlight pulses red..yellow..white, so the menu's own
 * variables are used (locals of the ovl0 menu function, the same addresses every time; the controller is read
 * there with the game stack at 800DD630 / 800DD600): tab byte 800DDB67 (0..2), highlighted line Episode 800DDB4B,
 * Scenario 800DDB6F, Load Saved 800DDB1B.  A tap on a tab steps D-left/right to it; a tap on a line steps
 * D-up/down to it, then A (stops when the highlight does not move: locked missions, past the end). */
static const uint32_t sp_row_var[3] = {0x800DDB4B, 0x800DDB6F, 0x800DDB1B};
static int sp_menu_on(void) {
    extern int g_cur_ovl; extern uint32_t g_pad_sp;
    return g_cur_ovl == 0 && (g_pad_sp == 0x800DD630 || g_pad_sp == 0x800DD600) && MEM_BU(0x800DDB67) <= 2;
}
static int sp_tap, sp_tab_t, sp_row_t, sp_steps, sp_last_row, sp_same; static uint64_t sp_next;
static int sp_menu_tap_start(int x, int y) {
    if (!sp_menu_on()) return 0;
    if (y >= 40 && y < 74 && x >= 60 && x < 575) { sp_tab_t = x < 223 ? 0 : x < 401 ? 1 : 2; sp_row_t = -1; }
    else if (y >= 135 && y < 135 + 24 * 12 && x >= 100 && x < 620) { sp_tab_t = -1; sp_row_t = (y - 135) / 24; }
    else return 0;
    sp_tap = 1; sp_steps = 0; sp_next = 0; sp_last_row = -99; sp_same = 0;
    if (getenv("SC_BOXLOG")) plat_log("sp tap start %d,%d: tab %d -> tab %d row %d", x, y, MEM_BU(0x800DDB67), sp_tab_t, sp_row_t);
    return 1;
}
static void sp_menu_tap_step(void) {
    if (!sp_tap || pulse_frames || g_vi_count < sp_next) return;
    sp_next = g_vi_count + 8;
    if (!sp_menu_on() || ++sp_steps > 24) { sp_tap = 0; return; }
    int tab = MEM_BU(0x800DDB67);
    if (sp_tab_t >= 0) {
        if (tab == sp_tab_t) { sp_tap = 0; return; }
        pulse_btn = sp_tab_t > tab ? 0x0100 : 0x0200;
    } else {
        int row = MEM_BU(sp_row_var[tab]);
        if (getenv("SC_BOXLOG")) plat_log("sp tap: tab %d row %d -> row %d", tab, row, sp_row_t);
        if (row == sp_last_row && ++sp_same >= 2) { sp_tap = 0; return; }   /* cannot move further */
        if (row != sp_last_row) sp_same = 0;
        sp_last_row = row;
        if (row == sp_row_t) { sp_tap = 0; pulse_btn = 0x8000; }
        else pulse_btn = sp_row_t > row ? 0x0400 : 0x0800;
    }
    pulse_delay = 0; pulse_frames = 2; cmd_pulse = 1;
}

void input_touch(int down, int x, int y, int lheld) {
    if (getenv("SC_BOXLOG") && !down && t_down) plat_log("tap release %d,%d drag %d l %d 3ds %d box %d cell %d", t_x, t_y, t_drag, t_l, g_input_3ds, build_box_cell(), box_cell_at(t_x, t_y));
    if (lheld && down) l_used = 1;   /* L + a touch (called every frame on the 3DS: L alone must stay "unused") */
    if (down) {
        if (!t_down) { t_sx = x; t_sy = y; t_drag = 0; t_l = lheld; }
        t_x = x; t_y = y;
        if (!t_drag && (abs(x - t_sx) > 6 || abs(y - t_sy) > 6)) t_drag = 1;
    } else if (t_down && !t_drag && !t_l && g_input_3ds && build_box_open() && box_cell_at(t_x, t_y) >= 0) {
        /* tap on a build box cell: steer the game's highlight there (stick), then A */
        box_tap = 1; box_target = box_cell_at(t_x, t_y); box_steps = 0; box_next = 0; box_prev = -2;
    } else if (t_down && !t_drag) {
        int c = t_l ? 0 : command_icon_at(t_x, t_y);
        if (c) { pulse_btn = c; pulse_delay = 0; pulse_frames = 3; cmd_pulse = 1; if (c != 0x8000) { armed = 1; armed_at = g_vi_count; } }
        else if (ingame() && paused() && advisor_dialog()) { pulse_btn = 0x8000; pulse_delay = 0; pulse_frames = 3; cmd_pulse = 1; }   /* tutorial pop-up: next */
        else if (ingame() && paused()) { menu_tap = 1; menu_steps = 0; menu_next = 0; }
        /* tap: the cursor sits there now; press after the game has seen it (hover check in-game) */
        else if (t_l) { pulse_btn = 0x4000; pulse_delay = 1; pulse_frames = 3; cmd_pulse = 0; }
        /* minimap (picture 16..88 x 158..225): always A = move the view there (the smart tap made it an order, B,
         * whenever units were selected) */
        else if (ingame() && g_input_3ds && t_x >= 14 && t_x <= 90 && t_y >= 156 && t_y <= 227 && !MEM_BU(0x800A6339)) { pulse_btn = 0x8000; pulse_delay = 1; pulse_frames = 3; cmd_pulse = 0; armed = 0; }
        else if (ingame() && g_input_3ds) { pulse_btn = 0; tap_decide = 1; pulse_delay = 2; pulse_frames = 3; cmd_pulse = 0; }
        else if (!ingame() && sp_menu_tap_start(t_x * 2, t_y * 2)) { }   /* Single-Player window: tabs / list */
        else { pulse_btn = 0x8000; pulse_delay = 1; pulse_frames = 3; cmd_pulse = 0; }
    }
    t_down = down;
}

/* pause menus: the highlighted item is drawn with a light frame / white text (r,g >= 20, b >= 25) */
static int menu_hx0, menu_hx1;   /* x range of the highlighted item's text */
static int menu_highlight(int x, int *y0, int *y1) {
    /* the selected item's box has a bright bottom border (~189,189,239; the other boxes' borders are darker): the
     * first row with a long run of it gives the item (box = 18 rows above it) and its x range */
    (void)x;
    uint32_t fb = g_vi_cur_fb_pub; int w = g_vi_width_pub;
    if (!fb || w != 320) return 0;
    for (int y = 8; y < 236; y++) {
        int run = 0, best = 0, bx0 = 0, rx0 = 0;
        for (int xx = 0; xx < 320; xx++) {
            uint16_t v = MEM_HU(fb + (uint32_t)(y * w + xx) * 2);
            int r = (v >> 11) & 31, g = (v >> 6) & 31, b = (v >> 1) & 31;
            if (r >= 21 && g >= 21 && b >= 27 && b > r + 2) { if (!run) rx0 = xx; run++; if (run > best) { best = run; bx0 = rx0; } }
            else run = 0;
        }
        if (best >= 20) { *y0 = y - 18; *y1 = y; menu_hx0 = bx0; menu_hx1 = bx0 + best - 1; return 1; }
    }
    return 0;
}
/* the advisor / tutorial pop-up (yellow frame, also sets the pause flag): see rt/layout.c */
static int advisor_dialog(void) {
    extern int layout_dialog_open(uint32_t fb, int w);
    return g_vi_cur_fb_pub && g_vi_width_pub == 320 && layout_dialog_open(g_vi_cur_fb_pub, 320);
}
/* one camera step on an axis (0 x, 1 y) as the game's scroll functions do it: camera 800A2EE8/EC clamped to
 * min 800A2EB4/B8 .. max 800A2EBC/C0, tile 800B1D44 + 224/226, last-change copies 800A2EE0/E4 + 800A2EDC/DE */
static void cam_step(int axis, int d) {
    uint32_t cam = 0x800A2EE8 + 4 * axis;
    int32_t v = (int32_t)MEM_WU(cam) + d, lo = (int32_t)MEM_WU(0x800A2EB4 + 4 * axis), hi = (int32_t)MEM_WU(0x800A2EBC + 4 * axis);
    if (v > hi) v = hi;
    if (v < lo) v = lo;
    MEM_WU(cam) = (uint32_t)v;
    int16_t tile = (int16_t)(v >= 0 ? v >> 5 : (((v + 1 >= 0) ? v + 1 : v + 32) >> 5) - 1);
    MEM_HU(0x800B1D44 + 224 + 2 * axis) = (uint16_t)tile;
    if ((int32_t)MEM_WU(0x800A2EE0 + 4 * axis) != v) { MEM_WU(0x800A2EE0 + 4 * axis) = (uint32_t)v; MEM_HU(0x800A2EDC + 2 * axis) = (uint16_t)tile; }
}
static float get_float(uint32_t a) { uint32_t u = MEM_WU(a); float f; memcpy(&f, &u, 4); return f; }

/* Custom game types in single player.  The N64 offers only Melee (computers allied against you) and Free For All
 * (no alliances) without its two-player mode; Allied Melee and Team Melee exist (game type word 800D1250 = 2 / 3,
 * names in the setup list) but the single-player start (80125AB8 -> 800283A4) has no team logic.  The port:
 *  - setup screen (custom game; found by the game's stack at the controller read + the game-type row's string):
 *    D-left/right on the GameType row cycles Melee / Free For All / Allied Melee / Team Melee,
 *    Y sets the option: Allied Melee = number of allied computers, Team Melee = number of teams (limited by the
 *    map's player slots: setup rows 800DD040 + 0x14*k: +0 kind 3 you / 5 computer, +1 in use, +4 name pointer)
 *  - the game starts as a Melee; 90 VIs in, the alliance table 800B92A4 [12][12] (2 = allied, shared victory) and
 *    the vision masks 800B1E34 are rewritten for the teams (player table 800AFF4C, 36 bytes: +8 type 1 computer /
 *    2 human, +11 name). */
static const uint32_t gt_str[4] = {0x800D02F8, 0x800D0300, 0x800D0310, 0x800D0320};   /* Melee, FFA, Allied, Team */
int g_setup_on, g_setup_gt, g_setup_players, g_opt_allies = 1, g_opt_teams = 2;
int g_game_mode = -1;   /* custom game type of the running game (0..3, -1 none): kept in custom saves (game_patches.c) */
uint64_t g_allies_shown_until; int g_allies_names[8], g_allies_n;
static int setup_screen(void) {
    extern int g_cur_ovl; extern uint32_t g_pad_sp;
    if (g_cur_ovl != 0 || g_pad_sp < 0x800DCF00 || g_pad_sp > 0x800DCFC0) return 0;
    uint32_t sp = MEM_WU(0x800DD01C);
    for (int i = 0; i < 4; i++) if (sp == gt_str[i]) return 1;
    return 0;
}
static int setup_players(void) {
    int n = 0;
    for (int k = 0; k < 8; k++) {
        uint32_t r = 0x800DD040 + 0x14 * k;
        int kind = MEM_BU(r), on = MEM_BU(r + 1);
        if ((kind == 3 || kind == 5) && on && MEM_WU(r + 4) != 0x800D02DC /* "Closed" */) n++;
    }
    return n;
}
static void clamp_opts(int players) {
    int amax = players - 2 < 1 ? 1 : players - 2, tmax = players < 4 ? players : 4;
    if (tmax < 2) tmax = 2;
    if (g_opt_allies > amax) g_opt_allies = amax;
    if (g_opt_allies < 1) g_opt_allies = 1;
    if (g_opt_teams > tmax) g_opt_teams = tmax;
    if (g_opt_teams < 2) g_opt_teams = 2;
}
static void allies_update(PadState *p) {
    extern int g_cur_ovl;
    static int prev_ovl = -1, pending, applied, mode, opt, from_setup; static uint64_t game_start, setup_last; static uint16_t prev_b;
    uint16_t raw = p->buttons;
    if (g_cur_ovl == 0) {
        g_setup_on = setup_screen();
        if (g_setup_on) {
            /* the port keeps the type (the game itself skips types 2/3 without its two-player flag every frame);
             * the game is left at Melee (its single-player start for every type but FFA) or FFA */
            static int gt_mode = -1, was_on;
            if (!was_on || gt_mode < 0) { int g0 = (int)MEM_WU(0x800D1250); gt_mode = g0 == 1 ? 1 : (gt_mode >= 2 ? gt_mode : 0); }
            int gt = gt_mode;
            g_setup_players = setup_players();
            clamp_opts(g_setup_players);
            if (MEM_BU(0x800DD020)) {   /* the GameType row is selected: four types instead of two */
                int dir = (raw & 0x0100) && !(prev_b & 0x0100) ? 1 : (raw & 0x0200) && !(prev_b & 0x0200) ? -1 : 0;
                if (dir) gt = gt_mode = (gt + dir + 4) % 4;
                p->buttons &= ~0x0300;
            }
            MEM_WU(0x800D1250) = (uint32_t)(gt == 1 ? 1 : 0);
            was_on = 1;
            /* shown name: the row's string and the game's name list entry for its type (the game is at Melee) */
            if (MEM_WU(0x800DD1A0) == gt_str[0] || MEM_WU(0x800DD1A0) == gt_str[2] || MEM_WU(0x800DD1A0) == gt_str[3])
                MEM_WU(0x800DD1A0) = gt == 1 ? gt_str[0] : gt_str[gt];
            MEM_WU(0x800DD01C) = gt_str[gt];
            if ((raw & 0x0002) && !(prev_b & 0x0002)) {
                if (gt == 2) { g_opt_allies++; if (g_opt_allies > g_setup_players - 2) g_opt_allies = 1; }
                if (gt == 3) { g_opt_teams++; if (g_opt_teams > (g_setup_players < 4 ? g_setup_players : 4)) g_opt_teams = 2; }
            }
            p->buttons &= ~0x0002;
            g_setup_gt = gt; setup_last = g_vi_count; (void)was_on;
            mode = gt; opt = gt == 2 ? g_opt_allies : g_opt_teams;
        }
        { extern volatile uint32_t g_brief_vi; if (g_brief_vi && (uint32_t)g_vi_count - g_brief_vi < 90) setup_last = 0; }   /* campaign briefing */
        pending = setup_last && g_vi_count - setup_last < 600 && (mode == 2 || mode == 3);   /* the game started from the setup */
        from_setup = setup_last && g_vi_count - setup_last < 600;
        applied = 0;
    } else if (g_cur_ovl == 1) {
        extern int g_game_loaded;   /* rt/game_patches.c: a saved game was loaded (its alliances are its own) */
        g_setup_on = 0;
        if (prev_ovl != 1 && !g_game_loaded) g_game_mode = from_setup ? mode : -1;   /* a new game (a load sets it) */
        if (g_game_loaded) { g_game_loaded = 0; pending = 0; }
        if (prev_ovl != 1) game_start = g_vi_count;
        if (pending && g_vi_count - game_start > 90 && (!applied || g_vi_count % 60 == 0)) {
            /* teams are decided once from the player types at the start and kept: a defeated computer changes its
             * type (11), and recounting the computers then moved the others to other teams (allies turned hostile) */
            static int team[8];
            int h = -1, nc = 0, cid[8];
            if (!applied) for (int i = 0; i < 8; i++) {
                int t = MEM_BU(0x800AFF4C + i * 36 + 8);
                team[i] = -1;
                if (t == 2 && h < 0) h = i;
                else if (t == 1) cid[nc++] = i;
            }
            if (applied) h = 0, nc = 1;   /* teams already set: only rewrite the tables */
            if (h >= 0 && nc > 0) {
                int nal = 0;
                if (!applied) {
                    team[h] = 0;
                    if (mode == 2) {   /* Allied Melee: you + N computers vs the rest (one enemy at least) */
                        int want = opt < nc ? opt : nc - 1;
                        for (int k = 0; k < nc; k++) { team[cid[k]] = k < want ? 0 : 1; }
                    } else {           /* Team Melee: teams round-robin in player order, you on team 1 */
                        int nt = opt < nc + 1 ? opt : nc + 1;
                        for (int k = 0; k < nc; k++) team[cid[k]] = (k + 1) % nt;
                    }
                }
                for (int i = 0; i < 8; i++) for (int j = 0; j < 8; j++) {
                    if (i == j || team[i] < 0 || team[j] < 0) continue;
                    int same = team[i] == team[j];
                    MEM_BU(0x800B92A4 + i * 12 + j) = same ? 2 : 0;
                    if (same) MEM_WU(0x800B1E34 + i * 4) |= 1u << j; else MEM_WU(0x800B1E34 + i * 4) &= ~(1u << j);
                }
                if (!applied) {
                    for (int k = 0; k < nc; k++) if (team[cid[k]] == 0) g_allies_names[nal++] = cid[k];
                    g_allies_n = nal; g_allies_shown_until = g_vi_count + 600;
                    plat_log("%s: human %d, %d computer(s), %d allied", mode == 2 ? "allied melee" : "team melee", h, nc, nal);
                }
                applied = 1;
            }
        }
    }
    prev_ovl = g_cur_ovl; prev_b = raw;
}

/* every retrace (rt/os.c vi_tick): the boot logos don't read the controller, so a tap on A is seen here; it
 * fast-forwards to the title (stage counter 800D119B = 5) */
void input_vi(void) {
    extern int g_cur_ovl; extern volatile int g_ffwd; static int menu_seen, ff_req;
    if (g_cur_ovl == 1 || (g_cur_ovl == 0 && MEM_BU(0x800D119B) >= 5)) menu_seen = 1;   /* the title has been reached once */
    PadState p; plat_read_pad(&p);
    if (!menu_seen && g_cur_ovl == 0 && (p.buttons & 0x8000) && MEM_BU(0x800D119B) < 5 && !ff_req) { ff_req = 1; plat_log("logo skip (stage %d)", MEM_BU(0x800D119B)); }
    if (ff_req && (menu_seen || g_cur_ovl == 1)) { ff_req = 0; plat_log("logo skip done"); }
    g_ffwd = ff_req;
}

void input_apply(PadState *p) {
    { void custom_detail_tick(void); custom_detail_tick(); }   /* Load list details for custom saves (game_patches.c) */
    allies_update(p);
    /* main menu (controller read with the game stack at 800DD838; 800CF168 is only set on the first visit): the N64
     * cycles the episodes the other way round; D-right = next */
    { extern int g_cur_ovl; extern uint32_t g_pad_sp;
      if (g_cur_ovl == 0 && (g_pad_sp == 0x800DD838 || MEM_BU(0x800CF168))) { uint16_t b = p->buttons, lr = b & 0x0300; if (lr == 0x0100 || lr == 0x0200) p->buttons = (uint16_t)((b & ~0x0300) | (lr ^ 0x0300)); } }
    int game = ingame() && g_input_3ds, pz = game && paused();
    if (game && pz && advisor_dialog()) p->buttons &= ~0x0F00;   /* pop-up: no map bookmarks from the D-pad */
    /* build / train box open (it sets the pause flag too): the D-pad moves the box's highlight (the stick, one cell
     * per press) instead of reaching the game, which took it as map bookmarks ("Map Location R Selected") */
    { static uint16_t prev_d;
      uint16_t d = p->buttons & 0x0F00;
      if (game && build_box_open()) {
          uint16_t e = d & ~prev_d;
          if (e && !box_tap && !box_stick) {
              box_sx = (e & 0x0100) ? 70 : (e & 0x0200) ? -70 : 0;
              box_sy = (e & 0x0800) ? 70 : (e & 0x0400) ? -70 : 0;
              box_stick = 6;
          }
          p->buttons &= ~0x0F00;
      }
      prev_d = d; }
    if (game && !pz) {
        uint16_t b = p->buttons;
        /* L + B = deselect: the game's own select function with no units (os.c, osContGetReadData) */
        { static int prev_lb; int lb = l_held && (b & 0x4000);
          if (lb && !prev_lb) { g_deselect_req = 1; armed = 0; }
          prev_lb = lb;
          if (lb) { b &= ~0x4000; l_used = 1; } }
        uint16_t nb = b & ~(0x8000 | 0x4000 | 0x0F00);
        /* A = C-right; placing a building: A places it at the shadow.  Decided when A goes down and kept until it is
         * released: the placement ends on the first frame, and the rest of the press used to become C-right = the
         * worker's Move command, which took over the build order */
        { static uint16_t a_as;
          if (!(b & 0x8000)) a_as = 0;
          else { if (!a_as) a_as = MEM_BU(0x800A6339) ? 0x8000 : 0x0001; nb |= a_as; } }
        /* B = back (N64 B: leaves a command card sub-menu, cancels a target or a placement), sent only while one
         * of those is open, so it never becomes a move order; C-down (it used to be B) is L alone (input_l) */
        if (b & 0x4000) { if (armed || MEM_BU(0x800A6339)) { nb |= 0x4000; armed = 0; } }
        if (nb & 0x000F) { armed = 1; armed_at = g_vi_count; }
        /* D-pad: move the camera directly, the way the game's scroll steps do (8000B758/B7E4 y, 8000B870/B8FC x):
         * the cursor stays where it is, so no scroll-arrow cursor (it used to be parked at the screen edge) */
        int dx = (b & 0x0100) ? 1 : (b & 0x0200) ? -1 : 0, dy = (b & 0x0800) ? -1 : (b & 0x0400) ? 1 : 0;
        { static int held; static uint64_t last_vi;
          int dvi = (int)(g_vi_count - last_vi); last_vi = g_vi_count;
          if (dvi < 1) dvi = 1;
          if (dvi > 6) dvi = 6;
          if ((dx || dy) && !t_down) {
              /* per retrace, not per controller read (the game's frame rate varies): 3 px ramping up to 9 px a VI */
              int speed = 3 + held / 4; if (speed > 9) speed = 9; held += dvi;
              int step = speed * dvi;
              if (dx) cam_step(0, dx * step);
              if (dy) cam_step(1, dy * step);
          } else held = 0; }
        p->buttons = nb;
    }
    /* L held + another button = Z + that button (Z+R master build box, Z+L(SELECT) minimap) */
    if (l_held && (p->buttons & ~0x2000) && !(game && !pz && g_deselect_req)) { p->buttons |= 0x2000; l_used = 1; }
    sp_menu_tap_step();
    if (menu_tap) {
        if (!pz) menu_tap = 0;
        else if (g_vi_count >= menu_next) {
            int y0, y1;
            menu_next = g_vi_count + 8;
            if (++menu_steps > 12 || !menu_highlight(t_x, &y0, &y1)) { menu_tap = 0; pulse_btn = 0x8000; pulse_delay = 0; pulse_frames = 3; cmd_pulse = 0; }
            else if (t_y >= y0 - 3 && t_y <= y1 + 3) {
                /* on the highlighted row: inside its text (+ margin) = A, else left/right (side-by-side buttons) */
                if (t_x >= menu_hx0 - 4 && t_x <= menu_hx1 + 4) { menu_tap = 0; pulse_btn = 0x8000; pulse_delay = 0; pulse_frames = 3; cmd_pulse = 1; }
                else { pulse_btn = t_x < menu_hx0 ? 0x0200 : 0x0100; pulse_delay = 0; pulse_frames = 2; cmd_pulse = 1; }
            }
            else { pulse_btn = t_y < y0 ? 0x0800 : 0x0400; pulse_delay = 0; pulse_frames = 2; cmd_pulse = 1; }
        }
    }
    if (box_after && !pulse_frames) {
        /* a building/unit was chosen: placement starts at the screen centre, the next tap places it (A) */
        box_after = 0;
        if (!build_box_open()) { set_cursor(160, 110); t_x = 160; t_y = 110; armed = 1; armed_at = g_vi_count; }
    }
    if (box_tap) {
        int cur = build_box_cell();
        if (cur < 0) box_tap = 0;
        else if (!box_stick && g_vi_count >= box_next) {
            box_next = g_vi_count + 8;
            if (getenv("SC_BOXLOG")) plat_log("box tap: cur %d prev %d target %d steps %d", cur, box_prev, box_target, box_steps);
            if (box_steps > 0 && cur == box_prev && cur != box_target) {
                /* the highlight does not move: first level (categories), its edge icons are C shortcuts */
                static const uint16_t cbtn[9] = {0, 0x0008, 0, 0x0002, 0x8000, 0x0001, 0, 0x0004, 0};
                box_tap = 0;
                if (cbtn[box_target]) { pulse_btn = cbtn[box_target]; pulse_delay = 0; pulse_frames = 3; cmd_pulse = 1; }
            } else if (cur == box_target || ++box_steps > 8) {
                box_tap = 0; pulse_btn = 0x8000; pulse_delay = 0; pulse_frames = 3; cmd_pulse = 1; box_after = 1;
            } else {
                box_prev = cur;
                int dc = box_target % 3 - cur % 3, dr = box_target / 3 - cur / 3;
                box_sx = dc > 0 ? 70 : dc < 0 ? -70 : 0; box_sy = dr > 0 ? -70 : dr < 0 ? 70 : 0; box_stick = 6;
            }
        }
    }
    if (box_stick) { box_stick--; p->x = (int8_t)box_sx; p->y = (int8_t)box_sy; }
    if (t_down) {
        set_cursor(t_x, t_y);
        p->x = p->y = 0;                       /* the stick would move the cursor away */
        if (t_drag && !t_l) p->buttons |= 0x8000;
    } else if (pulse_frames) {
        if (!cmd_pulse && pulse_btn != 0x2000) { set_cursor(t_x, t_y); p->x = p->y = 0; }
        if (pulse_delay) pulse_delay--;
        else {
            if (tap_decide) {
                /* unit under the cursor (800D3A00, owner byte +0x4C) vs the selection (types 800FD0B0, units 800FD110) */
                tap_decide = 0;
                uint32_t hov = MEM_WU(0x800D3A00), sel = MEM_WU(0x800FD110);
                int has_sel = MEM_HU(0x800FD0B0) != 0xE4 && (sel >> 23) == 0x100;
                int hov_ok = (hov >> 23) == 0x100;
                int own = hov_ok && has_sel && MEM_BU(hov + 0x4C) == MEM_BU(sel + 0x4C);
                if (armed && g_vi_count - armed_at > 600) armed = 0;
                int placing = MEM_BU(0x800A6339) != 0;   /* building ghost shown: the tap places it */
                /* own refinery / extractor / assimilator (PC unit ids 110 / 149 / 157, u16 +0x64) with a worker
                 * (SCV 7, Drone 41, Probe 64) among the selected units: an order (gather gas), not a select */
                /* the selection itself (array 800C0C00 + slot * 0x48): a worker in it (SCV 7, Drone 41, Probe 64) */
                int worker = 0, nsel = 0;
                for (int k = 0; k < 18; k++) {
                    uint32_t u = MEM_WU(0x800C0C00 + (MEM_BU(0x800A5B0E) & 3) * 0x48 + k * 4);
                    if ((u >> 23) != 0x100) continue;
                    if (!nsel && hov_ok) own = MEM_BU(hov + 0x4C) == MEM_BU(u + 0x4C);
                    nsel++;
                    int st = MEM_HU(u + 0x64); if (st == 7 || st == 41 || st == 64) worker = 1;
                }
                if (nsel) has_sel = 1;
                /* resources and the player's own refinery / extractor / assimilator (PC ids 176-178 minerals, 188 geyser,
                 * 110 / 149 / 157) with a worker selected: an order (gather), never a select */
                int gas = 0;
                if (worker && hov_ok && !armed && !placing) {
                    int ht = MEM_HU(hov + 0x64);
                    if (ht == 176 || ht == 177 || ht == 178 || ht == 188 || ht == 110 || ht == 149 || ht == 157) gas = 1;
                }
                pulse_btn = (armed || placing || !has_sel || (own && !gas)) && !gas ? 0x8000 : 0x4000;
                if (getenv("SC_BOXLOG")) plat_log("tap: hover %08X type %d own %d sel %08X type %d has %d armed %d placing %d gas %d -> %s", hov, hov_ok ? MEM_HU(hov + 0x64) : -1, own, sel, MEM_HU(0x800FD0B0), has_sel, armed, placing, gas, pulse_btn == 0x8000 ? "A" : "B");
                /* double tap on the same own unit: + N64 R (all of that type in view), like a double click on PC */
                { static uint32_t last_unit; static uint64_t last_vi;
                  if (pulse_btn == 0x8000 && !armed && hov_ok && hov == last_unit && g_vi_count - last_vi < 30) { dbl_r = 1; last_unit = 0; }
                  else { last_unit = pulse_btn == 0x8000 && hov_ok ? hov : 0; last_vi = g_vi_count; } }
                armed = 0;
            }
            p->buttons |= pulse_btn; pulse_frames--;
            if (!pulse_frames && dbl_r) { dbl_r = 0; pulse_btn = 0x0010; pulse_delay = 2; pulse_frames = 3; cmd_pulse = 1; }
        }
    }
}
