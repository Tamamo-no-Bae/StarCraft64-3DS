/* Game-code replacements (HLE entries in tools/config.py) for saving custom (non-campaign) games.
 *
 * The N64 greys out "Save this game" outside the campaign (8004021C asks 80028878 "is campaign": settings struct
 * 800B0150 +120 == 0 && +124 == 0 && +130 != 1).  The save code itself handles custom games (map id >= 60, slot name
 * "Cust%02d"), but loading (800899F0) always rebuilt the game settings from the campaign template (80028380 =
 * resource 0x800), so a custom save came back as a campaign game: the melee map loaded with the campaign chunk list
 * and the game crashed in its object list.  Here the load picks the Melee template (800283A4, resource 0x801) for
 * custom maps, and the menu enables saving in every game but the +130 == 1 kind.  See FINDINGS.md "Custom saves". */
#include "rec.h"
#include "plat.h"
#include "os.h"
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

void f_8003F2B4(Ctx *c); void f_8003F27C(Ctx *c); void f_80019A6C(Ctx *c); void f_80034AD8(Ctx *c);
void f_8002B9EC(Ctx *c); void f_80091400(Ctx *c); void f_800912C0(Ctx *c); void f_80091300(Ctx *c);
void f_80028380(Ctx *c); void f_800283A4(Ctx *c); void f_80091524(Ctx *c); void f_80089950(Ctx *c);
void f_8003CD04(Ctx *c); void f_8003CD10(Ctx *c);

static uint32_t call(Ctx *c, void (*fn)(Ctx *), uint32_t ra, uint32_t a0, uint32_t a1, uint32_t a2) {
    c->r[4] = (int32_t)a0; c->r[5] = (int32_t)a1; c->r[6] = (int32_t)a2; c->r[31] = (int32_t)ra;
    fn(c);
    return (uint32_t)c->r[2];
}

int g_game_loaded;           /* set by every load (input.c stops the team-alliance upkeep) */
int g_custom_load_map = -1;   /* map id of the custom save being loaded (port side, see allies_update) */

/* Load / Save screen setup (item 2 = "Save this game") */
void f_8004021C(Ctx *c) {
    uint32_t sp0 = (uint32_t)c->r[29], ra0 = (uint32_t)c->r[31], s0 = (uint32_t)c->r[4];
    c->r[29] = (int32_t)(sp0 - 24);
    call(c, f_8003F2B4, 0x80040234, s0, 0, (uint32_t)c->r[6]);
    call(c, f_8003F27C, 0x8004023C, s0, 0, (uint32_t)c->r[6]);
    call(c, f_80019A6C, 0x80040250, s0, 0x800B0418, 12);
    call(c, f_80034AD8, 0x80040260, s0, 1, 0);
    MEM_WU(0x800B03D4) = s0;
    MEM_BU(0x800AFD50) = (uint8_t)(MEM_BU(0x800AFD50) + 1);
    if (MEM_BU(0x800B0150 + 130) == 1) {   /* the one game kind the port keeps unsaveable */
        void f_8001809C(Ctx *c); void f_80019944(Ctx *c);
        uint32_t it = call(c, f_8001809C, 0x80040294, s0, 2, 0);
        call(c, f_80019944, 0x8004029C, it, 2, 0);
    }
    c->r[29] = (int32_t)sp0; c->r[31] = (int32_t)ra0;
}

/* load a saved game: a0 = map id (campaign missions < 60, custom maps >= 60) */
void f_800899F0(Ctx *c) {
    uint32_t sp0 = (uint32_t)c->r[29], ra0 = (uint32_t)c->r[31];
    uint32_t sp = sp0 - 208, id = (uint32_t)c->r[4] & 0xFFFF, s0 = 0x800B1D44, s1 = sp + 48, v0 = 0;
    c->r[29] = (int32_t)sp;
    MEM_HU(s0 + 328) = (uint16_t)id;
    g_game_loaded = 1;
    if (!call(c, f_8002B9EC, 0x80089A18, id, sp + 16, 0)) goto out;
    call(c, f_80091400, 0x80089A30, s1, 0, 144);
    call(c, f_800912C0, 0x80089A44, sp + 52, 0x800AFF30, 24);
    call(c, f_800912C0, 0x80089A54, sp + 125, s0 + 3190, 32);
    MEM_BU(sp + 84) = 1; MEM_BU(sp + 85) = 1; MEM_BU(sp + 86) = MEM_BU(0x800D13E7);
    int custom = id >= 60;
    g_custom_load_map = custom ? (int)id : -1;
    uint32_t tpl = call(c, custom ? f_800283A4 : f_80028380, 0x80089A70, 0, 0, 0);
    if (custom) plat_log("load custom save: map %u (Cust%02u), melee template", id, id - 59);
    if (!tpl) goto out;
    call(c, f_80091300, 0x80089A88, sp + 160, tpl, 32);
    call(c, f_80091524, 0x80089A90, tpl, 0, 0);
    if (!call(c, f_80089950, 0x80089A98, 0, 0, 0)) goto out;
    if (custom) { void custom_setup_apply_init(void); custom_setup_apply_init(); }   /* before the map and AI set-up */
    call(c, f_8003CD04, 0x80089AA8, 0, 0, 0);
    v0 = call(c, f_8003CD10, 0x80089AB0, s1, 0, 0) != 0;
out:
    c->r[2] = (int32_t)v0; c->r[29] = (int32_t)sp0; c->r[31] = (int32_t)ra0;
}

/* Melee games get their triggers (computer AI, victory/defeat) from the built-in set 0x804 (80028544) in the melee
 * setup 800287FC, which runs AFTER the saved state is restored (80022B50 before 80022BBC).  The restore (8008E834)
 * walks the existing per-player trigger lists, so a custom save needs them first: 8002F43C (restore) loads them,
 * 800287FC then skips them and the start units (8002867C) for a loaded custom game. */
void f_80028544(Ctx *c); void f_800338A8(Ctx *c); void f_8007E0F0(Ctx *c); void f_80043D2C(Ctx *c);
void f_80043C00(Ctx *c); void f_80024ECC(Ctx *c); void f_800284E0(Ctx *c); void f_80028878(Ctx *c);
void f_8002867C(Ctx *c); void f_8004CA18(Ctx *c);
static void log_trig(const char *w) {
    char b[160]; int n = 0;
    for (int i = 0; i < 8; i++) n += sprintf(b + n, "%08X/%d ", MEM_WU(0x800CD21C + 12 * i), MEM_BU(0x800AFF4C + 36 * i + 8));
    plat_log("%s: trigger lists %s", w, b);
}
static int custom_loading(void) { return g_custom_load_map >= 0 && MEM_BU(0x800AFA70); }

void f_8002F43C(Ctx *c) {
    uint32_t sp0 = (uint32_t)c->r[29], ra0 = (uint32_t)c->r[31];
    c->r[29] = (int32_t)(sp0 - 24);
    if (MEM_BU(0x800AFA70)) {
        call(c, f_800338A8, 0x8002F458, 0, 0, 0);
    }
    if (call(c, f_8007E0F0, 0x8002F460, 0, 0, 0)) call(c, f_80043D2C, 0x8002F470, 0, 0, 0);
    else call(c, f_80043C00, 0x8002F480, 0, 0, 0);
    if (!MEM_BU(0x800AFEFC)) call(c, f_80024ECC, 0x8002F498, 0, 0, 0);
    c->r[29] = (int32_t)sp0; c->r[31] = (int32_t)ra0;
}

void f_800287FC(Ctx *c) {
    uint32_t sp0 = (uint32_t)c->r[29], ra0 = (uint32_t)c->r[31], v0 = 1;
    int cl = custom_loading();
    c->r[29] = (int32_t)(sp0 - 24);
    if (call(c, f_800284E0, 0x8002880C, 0, 0, 0) && !call(c, f_80028878, 0x8002881C, 0, 0, 0)) {
        if (!cl) call(c, f_8002867C, 0x8002882C, 0, 0, 0);   /* melee start units (a loaded game has its own) */
    } else {
        for (uint32_t i = 0; i < 8; i++) call(c, f_8004CA18, 0x8002883C, i, 0, 0);
    }
    if (MEM_BU(0x800B01C8) && !cl) { v0 = call(c, f_80028544, 0x80028868, 0x80001464, 0, 0); log_trig("melee setup"); }
    if (cl) { plat_log("custom load: melee setup done (no start units, triggers already in)"); g_custom_load_map = -1; }
    c->r[2] = (int32_t)v0; c->r[29] = (int32_t)sp0; c->r[31] = (int32_t)ra0;
}

/* restore of a saved game's state (stream at 800AFBA8); for a custom game the melee triggers are added between the
 * players (800329E8) and the trigger state (8008E834) */
void f_800329E8(Ctx *c); void f_8008E834(Ctx *c); void f_8007D14C(Ctx *c); 
void f_8004D6B0(Ctx *c); void f_8004A8BC(Ctx *c); void f_8005BB88(Ctx *c); void f_8002FDDC(Ctx *c);
void f_8000B678(Ctx *c); void f_8002FA10(Ctx *c);
/* overlay-1 functions: called through the runtime's dispatch (rec_call_ind) */
static void o1_8015DCEC(Ctx *c) { rec_call_ind(c, 0x8015DCEC); }
static void o1_80137BB8(Ctx *c) { rec_call_ind(c, 0x80137BB8); }
static void o1_80137BF0(Ctx *c) { rec_call_ind(c, 0x80137BF0); }
void f_800338A8(Ctx *c) {
    uint32_t sp0 = (uint32_t)c->r[29], ra0 = (uint32_t)c->r[31], sp = sp0 - 64;
    c->r[29] = (int32_t)sp;
    { void custom_setup_apply_fwd(void); if (custom_loading()) custom_setup_apply_fwd(); }
    call(c, f_800329E8, 0x800338D4, 0, 0, 0);
    if (custom_loading()) { void custom_melee_triggers(Ctx *c); custom_melee_triggers(c); }
    call(c, f_8008E834, 0x800338DC, 0, 0, 0);
    if (custom_loading()) {
        plat_log("custom load: stream at %X after the triggers", MEM_WU(0x800AFBB4));
        /* a defeated player's melee triggers (read back above so the stream stays in step) are dropped: one saved
         * mid-run (state 9/0x40) resumed after a while and its Defeat hit the human (2026-12-09 HW: units gone,
         * enemies visible ~30 s after loading).  Empty list = {self, ~self} at 800CD218 + 12p. */
        for (int p = 0; p < 8; p++) if (MEM_BU(0x800AFF4C + p * 36 + 8) == 11) {
            uint32_t l = 0x800CD218 + 12 * p;
            if ((int32_t)MEM_WU(l + 4) < 0) { MEM_WU(l) = l; MEM_WU(l + 4) = ~l; plat_log("custom load: defeated player %d's triggers dropped", p); }
        }
    }
    call(c, f_8007D14C, 0x800338E4, 0, 0, 0);
    if (custom_loading()) { void custom_ai_arrays(Ctx *c); custom_ai_arrays(c); }
    call(c, o1_8015DCEC, 0x800338EC, 0, 0, 0);
    if (custom_loading()) plat_log("custom load: stream at %X after the AI", MEM_WU(0x800AFBB4));
    call(c, f_8004D6B0, 0x800338F4, 0, 0, 0);
    call(c, f_8004A8BC, 0x800338FC, 0, 0, 0);
    call(c, f_8005BB88, 0x80033904, 0, 0, 0);
    call(c, f_8002FDDC, 0x80033910, sp + 16, 4, 0);
    uint32_t w = MEM_WU(sp + 16);
    MEM_WU(0x800A2EE8) = (w >> 22) << 3;
    MEM_WU(0x800A2EEC) = (w >> 9) & 0x1FF8;
    call(c, f_8000B678, 0x80033938, 0, 0, 0);
    int passes = MEM_BU(0x800AFEFC) ? 2 : 1;
    for (int s4 = 0; s4 < passes; s4++)
        for (int s3 = 0; s3 < 4; s3++)
            for (int s1 = 0; s1 < 18; s1++) {
                uint32_t a = 0x800B29DC + s4 * 288 + s3 * 72 + s1 * 4;
                if (MEM_WU(a)) {
                    uint32_t u = call(c, o1_80137BB8, 0x80033984, MEM_WU(a), 0, 0);
                    MEM_WU(a) = call(c, o1_80137BF0, 0x8003398C, u, 0, 0);
                }
            }
    if (custom_loading()) plat_log("custom load: stream at %X at the end", MEM_WU(0x800AFBB4));
    /* a computer defeated before the save is type 11 in the kept table; loaded like that, nothing was visible to the
     * player (black map and minimap, nothing selectable; 2026-12-09 HW save).  It has no units left: an empty slot. */
    if (custom_loading()) for (int p = 0; p < 8; p++) if (MEM_BU(0x800AFF4C + p * 36 + 8) == 11) { MEM_BU(0x800AFF4C + p * 36 + 8) = 0; plat_log("custom load: defeated player %d (type 11) -> empty slot", p); }
    call(c, f_8002FA10, 0x800339CC, 0, 0, 0);
    { void custom_colours_fwd(Ctx *c); custom_colours_fwd(c); }
    c->r[29] = (int32_t)sp0; c->r[31] = (int32_t)ra0;
}

/* ---- the custom game's setup, kept beside the save (sdmc:/3ds/sc64/sc64_custom.dat, PC: run/sc64_custom.dat) ----
 * The N64 save has no player setup: a campaign map defines its players itself, a custom game's slots (human slot,
 * computers, races, closed slots) come from the setup screen.  When a custom game's save body (0xC000 bytes) is
 * written, the player table, the local player, alliances and vision are stored here with a checksum of that body;
 * loading the save puts them back before the restore. */
typedef struct {
    uint32_t magic, sum, off;
    uint16_t map, local, local2, pad;
    uint8_t players[12 * 36], alli[12 * 12], vision[12 * 4];
    uint32_t colours[8];   /* 'SCU2': player colour indices 800B1E64 (shuffled by 8001A12C at a new game's start) */
    uint8_t trig[8];   /* 'SCU3': triggers in each player's list (800CD21C + 12p) when saved, 0xFF unknown */
    uint8_t ai[8];     /* 'SCU3': the player had an AI array *(800D5A14 + 4p) when saved */
    char mapname[32];  /* 'SCU4' size (any magic): the map's name (settings 800B0150 + 4); [0] 0 or 0xFF = none */
    uint8_t mode, pad2[3];   /* game type 0 Melee, 1 FFA, 2 Allied Melee, 3 Team Melee; 0xFF unknown */
} CustomSetup;
#define CS_MAGIC1 0x53435531u   /* 'SCU1' (2026-12-08, no colours) */
#define CS_MAGIC2 0x53435532u   /* 'SCU2' (2026-12-09, no trigger counts) */
#define CS_MAGIC 0x53435533u    /* 'SCU3': trig/ai valid (the 'SCU4' size adds map name + mode, magic unchanged) */
#define CS_SIZE3 offsetof(CustomSetup, mapname)
#define CS_SIZE2 offsetof(CustomSetup, trig)
#define CS_SIZE1 offsetof(CustomSetup, colours)
static CustomSetup g_cs[2];
static int g_cs_loaded;
static uint32_t body_sum(const uint8_t *p, uint32_t n) { uint32_t h = 2166136261u; for (uint32_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u; return h; }
static void cs_load(void) {
    if (g_cs_loaded) return;
    g_cs_loaded = 1; memset(g_cs, 0, sizeof g_cs);
    int n = plat_aux_read(g_cs, sizeof g_cs);
    int es = n == (int)(2 * CS_SIZE1) ? (int)CS_SIZE1 : n == (int)(2 * CS_SIZE2) ? (int)CS_SIZE2 :
             n == (int)(2 * CS_SIZE3) ? (int)CS_SIZE3 : (int)sizeof(CustomSetup);
    if (es != (int)sizeof(CustomSetup)) {   /* an older file: two shorter entries */
        memmove((uint8_t *)&g_cs[1], (uint8_t *)g_cs + es, es);
        memset((uint8_t *)&g_cs[0] + es, 0xFF, sizeof(CustomSetup) - es);
        memset((uint8_t *)&g_cs[1] + es, 0xFF, sizeof(CustomSetup) - es);
    }
}
static int g_cs_pick = -1;          /* entry used by the load in progress */
/* triggers in player p's list: head 800CD21C + 12p, nodes are pointers (< 0 as s32), next at +8 */
static int trig_count(int p) {
    int n = 0; uint32_t t = MEM_WU(0x800CD21C + 12 * p);
    while ((int32_t)t < 0 && n < 255) { n++; t = MEM_WU(t + 8); }
    return n;
}
static int g_colour_pending = -1;   /* entry whose colours are put back after the restore */
static void copy_out(uint8_t *dst, uint32_t a, int n) { for (int i = 0; i < n; i++) dst[i] = MEM_BU(a + i); }
static void copy_in(uint32_t a, const uint8_t *src, int n) { for (int i = 0; i < n; i++) MEM_BU(a + i) = src[i]; }

void custom_save_written(uint32_t off, uint32_t size, const uint8_t *flash) {
    extern int g_cur_ovl;
    if (size != 0xC000 || off + size > 0x20000 || g_cur_ovl != 1 || !MEM_BU(0x800B01C8)) return;   /* custom game body only */
    cs_load();
    CustomSetup *e = &g_cs[(off >> 16) & 1];
    e->magic = CS_MAGIC; e->off = off; e->sum = body_sum(flash + off, size);
    e->map = MEM_BU(0x800D13F9) ? MEM_BU(0x800D13F9) : MEM_HU(0x800B1E8C);   /* map id: progress copy 800D13C4 + 0x35 */ e->local = (uint16_t)MEM_WU(0x800B00FC); e->local2 = (uint16_t)MEM_WU(0x800B0104);
    copy_out(e->players, 0x800AFF4C, sizeof e->players);
    copy_out(e->alli, 0x800B92A4, sizeof e->alli);
    copy_out(e->vision, 0x800B1E34, sizeof e->vision);
    for (int i = 0; i < 8; i++) e->colours[i] = MEM_WU(0x800B1E64 + 4 * i);
    for (int i = 0; i < 8; i++) e->trig[i] = (uint8_t)trig_count(i);
    for (int i = 0; i < 8; i++) e->ai[i] = MEM_WU(0x800D5A14 + 4 * i) != 0;
    { extern int g_game_mode; int k;
      for (k = 0; k < 31; k++) { char ch = (char)MEM_BU(0x800B0154 + k); if (ch < 32 || ch > 126) break; e->mapname[k] = ch; }
      e->mapname[k] = 0; e->mode = g_game_mode >= 0 && g_game_mode <= 3 ? (uint8_t)g_game_mode : 0xFF; }
    plat_aux_write(g_cs, sizeof g_cs);
    plat_log("custom save at %05X: setup kept (local player %u)", off, e->local);
}

static void custom_setup_apply(void) {
    extern const uint8_t *os_flash_image(void);
    const uint8_t *fl = os_flash_image();
    cs_load();
    int slot = MEM_HU(0x800AFBCC), pick = -1;
    for (int k = 0; k < 2; k++) {
        int i = (slot + k) & 1;
        CustomSetup *e = &g_cs[i];
        if ((e->magic == CS_MAGIC || e->magic == CS_MAGIC2 || e->magic == CS_MAGIC1) && e->off + 0xC000 <= 0x20000 && body_sum(fl + e->off, 0xC000) == e->sum) { pick = i; break; }
    }
    g_cs_pick = pick;
    if (pick < 0) { plat_log("custom load: no kept setup for this save (slot %d), map defaults", slot); return; }
    CustomSetup *e = &g_cs[pick];
    copy_in(0x800AFF4C, e->players, sizeof e->players);
    copy_in(0x800B92A4, e->alli, sizeof e->alli);
    copy_in(0x800B1E34, e->vision, sizeof e->vision);
    MEM_WU(0x800B00FC) = e->local; MEM_WU(0x800B0104) = e->local2;
    g_colour_pending = -1;
    if (e->magic != CS_MAGIC1) {
        /* colour indices back before the in-game init's 8001A05C (80022B70, after the load) permutes the tables */
        int ok = 1, seen = 0;
        for (int i = 0; i < 8; i++) { if (e->colours[i] > 7 || (seen >> e->colours[i]) & 1) ok = 0; else seen |= 1 << e->colours[i]; }
        if (ok) { for (int i = 0; i < 8; i++) MEM_WU(0x800B1E64 + 4 * i) = e->colours[i]; g_colour_pending = pick; }
    }
    { extern int g_game_mode; if (e->mode <= 3) g_game_mode = e->mode; }   /* kept for the next save */
    plat_log("custom load: setup restored from entry %d (local player %u)", pick, e->local);
}

void custom_setup_apply_fwd(void) { custom_setup_apply(); }
/* The AI state reader (ovl1 8015DCEC) writes each saved AI record (player byte + 8 bytes) into *(800D5A14 + 4p).
 * The AI set-up (ovl1 8015D9A8, n = 8004A73C() entries of 52 bytes) allocates those arrays from the player types it
 * finds, and for a loaded custom map those are the map's own default slots, not the kept setup: a computer outside
 * them had no array and its records went to address 0 and up (2026-12-09 HW: invisible base, nothing selectable; PC:
 * crashes in the iscript / dialog tables in low memory).  Missing arrays are allocated here, before the reader, for
 * every player that is not an empty slot or that had an array when saved. */
void f_800649F8(Ctx *c); void f_8004A73C(Ctx *c);
void custom_setup_apply_init(void) { custom_setup_apply(); }
void custom_ai_arrays(Ctx *c) {
    const CustomSetup *e = g_cs_pick >= 0 ? &g_cs[g_cs_pick] : NULL;
    uint32_t n = call(c, f_8004A73C, 0x800338EC, 0, 0, 0), size = n * 52;
    char b[160]; int k = 0;
    for (int p = 0; p < 8; p++) {
        uint32_t slot = 0x800D5A14 + 4 * p; int t = MEM_BU(0x800AFF4C + p * 36 + 8);
        int need = t != 0 || (e && e->magic == CS_MAGIC && e->ai[p]);
        if (!MEM_WU(slot) && need && size) {
            uint32_t a = call(c, f_800649F8, 0x800338EC, size, 0, 0);
            if (a) { call(c, f_80091400, 0x800338EC, a, 0, size); MEM_WU(slot) = a; }
            k += sprintf(b + k, "%d ", p);
        }
    }
    if (k) plat_log("custom load: AI arrays allocated for player(s) %s(%u x 52 bytes)", b, n);
}
static void custom_colours_apply(Ctx *c);

/* The trigger-state reader 8008E834 walks the lists that exist at load time: per player 1 byte, then per trigger a
 * word + 1 byte per condition/action.  The lists must hold the same triggers as when the game was saved, or every
 * later part of the stream is read out of step (2026-12-09 HW: a defeated ally (type 11) had kept its melee trigger,
 * the load created none for it -> invisible base, nothing selectable).  The melee triggers (80028544) are made for
 * the playing types only, so the types are set for the creation: a list that had triggers -> computer (1), one that
 * had none -> 0, then put back.  Older sidecar entries have no counts: a defeated player (11) kept its two melee
 * triggers (seen in the 2026-12-09 HW save's stream: list flag 02 + two 5-byte entries). */
void custom_melee_triggers(Ctx *c) {
    const CustomSetup *e = g_cs_pick >= 0 ? &g_cs[g_cs_pick] : NULL;
    int known = e && e->magic == CS_MAGIC;
    uint8_t keep[8];
    for (int p = 0; p < 8; p++) {
        uint32_t a = 0x800AFF4C + p * 36 + 8; int t = MEM_BU(a), want;
        keep[p] = (uint8_t)t;
        want = known ? (e->trig[p] > 0) : (t == 11 ? 1 : -1);
        if (want == 1 && t != 1 && t != 2) MEM_BU(a) = 1;
        if (want == 0 && (t == 1 || t == 2)) MEM_BU(a) = 0;
    }
    call(c, f_80028544, 0x800338D4, 0x80001464, 0, 0);
    for (int p = 0; p < 8; p++) MEM_BU(0x800AFF4C + p * 36 + 8) = keep[p];
    char b[128]; int n = 0, bad = 0;
    for (int p = 0; p < 8; p++) {
        int have = trig_count(p);
        n += sprintf(b + n, "%d/%d ", have, known ? e->trig[p] : -1);
        if (known && have != e->trig[p]) bad = 1;
    }
    plat_log("custom load, melee triggers before their saved state (now/saved): %s%s", b, bad ? " MISMATCH" : "");
}
void custom_colours_fwd(Ctx *c) { custom_colours_apply(c); }

/* player colours: a new game shuffles the colour indices 800B1E64 (8001A12C from 8003E7A4, skipped while loading);
 * the in-game init then runs 8001A05C (80022B70, after the map load + restore in 80022328), which permutes the remap
 * tables 800B36F4 (8 bytes a player) and the minimap colours 800B3754 from them, starting from the identity order.
 * A load left the indices at 0..7, so the computers came back in other colours.  custom_setup_apply puts the kept
 * indices back during the load; this only checks them at the end of the restore. */
static void custom_colours_apply(Ctx *c) {
    (void)c;
    int k = g_colour_pending; g_colour_pending = -1;
    if (k < 0) return;
    const uint32_t *col = g_cs[k].colours; int same = 1;
    for (int i = 0; i < 8; i++) if (MEM_WU(0x800B1E64 + 4 * i) != col[i]) same = 0;
    plat_log("custom load: player colours %s (%u %u %u %u %u %u %u %u)", same ? "kept" : "CHANGED after the restore",
             col[0], col[1], col[2], col[3], col[4], col[5], col[6], col[7]);
}

/* ---- load list details for custom saves ----
 * The Single-Player menu's Load list (ovl0 80127624) shows the highlighted save as
 * sprintf(fmt 800D0C5C "Episode %s\n%s\n%s\n%s", episodes[ep] (800D1374), race, missions[ep][mission] (800D1254),
 * time), with ep/mission/race from 800333B8(map id, name buf, &ep, &mission, &race).  Custom maps (id >= 60) came
 * out as "Episode I" + a campaign mission name.  800333B8 is re-implemented (same results); for a custom map with a
 * kept setup it returns ep 6 (episodes[6] = 800D138C, an unused zero word, set to "<game type>\n<map name>" kept at
 * 800D0C18, the 4 MB format nobody uses with 8 MB) and the format becomes "%s\n%s\n%.0s%s" (type, map, race,
 * time).  Only that format is shared with nothing else; it is put back by the next non-custom call.  (Patching
 * episodes[0] instead leaked into the "Episode I" tab title, built in the same frame.) */
void f_80091EA0(Ctx *c);
static int detail_on;
static const char fmt_orig[] = "Episode %s\n%s\n%s\n%s";
static void put_str(uint32_t a, const char *t, int max) { int i = 0; for (; t[i] && i < max - 1; i++) MEM_BU(a + i) = (uint8_t)t[i]; MEM_BU(a + i) = 0; }
static void detail_restore(void) { if (detail_on) { put_str(0x800D0C5C, fmt_orig, 22); detail_on = 0; } }
void custom_detail_tick(void) { }
static int detail_custom(int id, uint32_t pep, uint32_t pmis) {
    cs_load();
    const CustomSetup *e = NULL;
    for (int k = 0; k < 2; k++) if ((g_cs[k].magic == CS_MAGIC || g_cs[k].magic == CS_MAGIC2 || g_cs[k].magic == CS_MAGIC1) && g_cs[k].map == id) e = &g_cs[k];
    if (!e) return 0;
    static const char *modes[4] = {"Melee", "Free For All", "Allied Melee", "Team Melee"};
    char txt[80];
    const char *mode = e->mode <= 3 ? modes[e->mode] : "Custom Game";
    if (e->mapname[0] && (uint8_t)e->mapname[0] != 0xFF) snprintf(txt, sizeof txt, "%s\n%.31s", mode, e->mapname);
    else snprintf(txt, sizeof txt, "%s\nCustom map %d", mode, id - 59);
    put_str(0x800D0C18, txt, 68);
    MEM_WU(0x800D138C) = 0x800D0C18;
    put_str(0x800D0C5C, "%s\n%s\n%.0s%s", 22);
    MEM_BU(pep) = 6; MEM_BU(pmis) = 6;
    detail_on = 1;
    return 1;
}
void f_800333B8(Ctx *c) {
    uint32_t sp0 = (uint32_t)c->r[29], ra0 = (uint32_t)c->r[31];
    int32_t id = (int32_t)c->r[4];
    uint32_t name = (uint32_t)c->r[5], pep = (uint32_t)c->r[6], pmis = (uint32_t)c->r[7], prace = MEM_WU(sp0 + 16);
    uint32_t v0 = 1;
    detail_restore();
    c->r[29] = (int32_t)(sp0 - 24);
    if (id >= 60) {
        MEM_BU(pmis) = (uint8_t)(id - 60); MEM_BU(pep) = 0;
        uint32_t local = MEM_WU(0x800B00FC);
        int race = MEM_BU(0x800AFF4C + local * 36 + 9);
        cs_load();
        for (int k = 0; k < 2; k++) if ((g_cs[k].magic == CS_MAGIC || g_cs[k].magic == CS_MAGIC2) && g_cs[k].map == id && g_cs[k].local < 12) race = g_cs[k].players[g_cs[k].local * 36 + 9];
        MEM_BU(prace) = (uint8_t)race;
        v0 = call(c, f_80091EA0, 0x800335C4, name, 0x800015D0, (uint32_t)(id - 60 + 1));
        if (pep == name + 32 && pmis == pep + 1 && prace == pep + 2) detail_custom(id, pep, pmis);   /* the Load list's
                                                         * detail box (ovl0 80127650: sp+1096 name, +1128 ep, +1129, +1130) */
    } else if (id >= 49) {
        MEM_BU(pep) = 5; MEM_BU(prace) = 0; MEM_BU(pmis) = (uint8_t)(id - 49);
        v0 = call(c, f_80091EA0, 0x800335C4, name, 0x800015DC, (uint32_t)(id - 49 + 1));
    } else if (id >= 40) {
        int t0 = id - 39;
        MEM_BU(pep) = 4; MEM_BU(prace) = 1; MEM_BU(pmis) = (uint8_t)(id - 40);
        if (t0 < 5) v0 = call(c, f_80091EA0, 0x800335C4, name, 0x800015E8, (uint32_t)t0);
        else if (t0 == 5) v0 = call(c, f_80091EA0, 0x800334BC, name, 0x800015F4, 0);
        else if (t0 == 6) v0 = call(c, f_80091EA0, 0x800334D8, name, 0x800015FC, 0);
        else v0 = call(c, f_80091EA0, 0x800335C4, name, 0x800015E8, (uint32_t)(t0 - 1));
    } else if (id >= 32) {
        MEM_BU(pep) = 3; MEM_BU(prace) = 2; MEM_BU(pmis) = (uint8_t)(id - 32);
        v0 = call(c, f_80091EA0, 0x800335C4, name, 0x80001604, (uint32_t)(id - 31));
    } else if (id >= 22) {
        MEM_BU(pep) = 2; MEM_BU(prace) = 2; MEM_BU(pmis) = (uint8_t)(id - 22);
        v0 = call(c, f_80091EA0, 0x800335C4, name, 0x80001610, (uint32_t)(id - 21));
    } else if (id >= 12) {
        MEM_BU(pep) = 1; MEM_BU(prace) = 0; MEM_BU(pmis) = (uint8_t)(id - 12);
        v0 = call(c, f_80091EA0, 0x800335C4, name, 0x8000161C, (uint32_t)(id - 11));
    } else if (id >= 0) {
        MEM_BU(pep) = 0; MEM_BU(prace) = 1; MEM_BU(pmis) = (uint8_t)id;
        if (id < 2) v0 = call(c, f_80091EA0, 0x800335C4, name, 0x80001628, (uint32_t)(id + 1));
        else v0 = call(c, f_80091EA0, 0x800335C4, name, 0x80001630, (uint32_t)(id - 1));
    }
    if (getenv("SC_DECLOG")) { static int n; if (n++ < 60) plat_log("decode id %d name %08X ep %08X mis %08X race %08X ra %08X -> %d %d %d", id, name, pep, pmis, prace, ra0, MEM_BU(pep), MEM_BU(pmis), MEM_BU(prace)); }
    c->r[2] = (int32_t)v0; c->r[29] = (int32_t)sp0; c->r[31] = (int32_t)ra0;
}

/* in-game init, player part (called from 80022B34, before the map load 80022328): player types 6 -> 0, 5 -> 1,
 * 8 -> 0; a saved game being loaded (8007E0F0) -> 8007E4C8, a campaign -> 8003E684, else 8003E458 (sets up the
 * player table for the map: start slots are dealt at random), then the colour shuffle 8001A12C unless loading.
 * For a custom save the kept setup used to be put back before this (after 80089950), so 8003E458 dealt the slots
 * again and the AI arrays / vision were set up for random players (2026-12-09: black map and minimap, nothing
 * selectable, depending on the deal).  Re-implemented to put the kept setup back after it. */
void f_8007E0F0(Ctx *c); void f_8007E4C8(Ctx *c); void f_8003E684(Ctx *c); void f_8003E458(Ctx *c); void f_8001A12C(Ctx *c);
void f_8003E7A4(Ctx *c) {
    uint32_t sp0 = (uint32_t)c->r[29], ra0 = (uint32_t)c->r[31];
    c->r[29] = (int32_t)(sp0 - 24);
    for (int p = 11; p >= 0; p--) {
        uint32_t a = 0x800AFF4C + p * 36 + 8; int t = MEM_BU(a);
        if (t == 6 || t == 8) MEM_BU(a) = 0;
        else if (t == 5) MEM_BU(a) = 1;
    }
    uint32_t s0 = 0;
    if (call(c, f_8007E0F0, 0x8003E824, 0, 0, 0)) call(c, f_8007E4C8, 0x8003E834, 0, 0, 0);
    else if (call(c, f_80028878, 0x8003E844, 0, 0, 0)) s0 = call(c, f_8003E684, 0x8003E854, 0, 0, 0);
    else {
        call(c, f_8003E458, 0x8003E864, 0, 0, 0);
        if (custom_loading()) { custom_setup_apply(); plat_log("custom load: setup restored after the player deal (8003E458)"); }
    }
    if (!MEM_BU(0x800AFA70)) call(c, f_8001A12C, 0x8003E87C, s0, 0, 0);
    c->r[29] = (int32_t)sp0; c->r[31] = (int32_t)ra0;
}

/* 8007A670(unit, duration, alert, kind): called with every unit voice line.  On the N64 only the alert part is left
 * (minimap ping + the unit's flash); the PC game animates the unit's portrait here.  Same behaviour, plus: who speaks
 * is remembered for the upper screen's portrait (rt/layout.c). */
volatile uint32_t g_talk_unit; volatile uint64_t g_talk_vi; volatile int g_talk_len;
void f_8007A5F4(Ctx *c); void f_800375C8(Ctx *c);
void f_8007A670(Ctx *c) {
    uint32_t sp0 = (uint32_t)c->r[29], ra0 = (uint32_t)c->r[31], unit = (uint32_t)c->r[4], kind = (uint32_t)c->r[7] & 0xFF;
    int alert = c->r[6] & 0xFF;
    if (unit) {
        g_talk_unit = unit; g_talk_len = c->r[5]; g_talk_vi = g_vi_count;
#ifndef __3DS__
        if (getenv("SC_TALKLOG")) plat_log("talk: unit %08X type %d len %d alert %d kind %u", unit, MEM_HU(unit + 0x64), (int)c->r[5], alert, kind);
#endif
    }
    if (MEM_BU(0x800FD444) || !unit || !alert) return;
    c->r[29] = (int32_t)(sp0 - 32);
    uint32_t p = 0, spr = MEM_WU(unit + 12);
    if (MEM_BU(0x800AFEFC) && (uint32_t)MEM_WU(0x800B00FC) != MEM_BU(unit + 76) && (uint32_t)MEM_WU(0x800B0100) == MEM_BU(unit + 76)) p = 1;
    MEM_W(0x800C6BF0 + 4 * p) = (int32_t)unit;
    call(c, f_8007A5F4, 0x8007A70C, p, (uint32_t)(int32_t)MEM_H(spr + 20), (uint32_t)(int32_t)MEM_H(spr + 22));
    MEM_B(unit + 138) = 8; MEM_B(unit + 139) = (int8_t)kind;
    spr = MEM_WU(unit + 12);
    c->r[7] = (int32_t)kind;
    call(c, f_800375C8, 0x8007A754, p, (uint32_t)(int32_t)MEM_H(spr + 20), (uint32_t)(int32_t)MEM_H(spr + 22));
    c->r[29] = (int32_t)sp0; c->r[31] = (int32_t)ra0;
}
