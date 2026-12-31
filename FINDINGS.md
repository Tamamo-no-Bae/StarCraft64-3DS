# StarCraft 64 (U) → Nintendo 3DS (old 3DS) — static recompilation port

ROM: `orig/sc64.z64` (copy of Project64's `StarCraft 64 (U) [!].z64`, sha1 a36d91b5aac7bb95df0d7de5f9814f5270e25c2b).
Approach as in the Evolution port: MIPS→C static recompiler + own host runtime. The PC host comes first, then the 3DS target
(WC2 3DS port = reference for layout and controls).

## Build / run (PC dev host)
- `python tools/rec.py gen` → gen/*.c (≈4,200 functions), funcs.h, ftable.c (main + overlay tables), hletable.c, funcs.txt
- `sh tools/build_pc.sh` → build/pc/sc64.exe (zig cc, -DREC_TRACE debug build by default)
- Run from `run/`: env SC_ROM, SC_HEADLESS=1, SC_FRAMES=N (quit), SC_SHOT=n,n (shots/fNNNNN.bmp), SC_INPUT=file
  ("frame buttonshex x y"), SC_LOG, SC_INTERP=1 (reference MIPS interpreter instead of recompiled code),
  SC_DIVERT=lo-hi,... (run those functions deep in the interpreter), SC_SLOW=us, SC_WATCH=1,
  SC_SEQ/SC_HITS (per-thread call sequence / hit counts), SC_DUMPRAM=1 (rdram.bin at shot).
- Debug tools: tools/difftest.py (Unicorn replay of a snapshotted function: rec.py with SC_SNAPFUNCS=addr, run with
  SC_SNAPN), tools/seqalign.py (rec vs interp call sequences), tools/abicheck.py, tools/menutest.sh + bisect_divert.py.
- Disassembly: `python tools/disasm.py ROMOFF VRAM SIZE out` (work/main.s, work/ovl0.s). NOTE: never name a tool dis.py
  (it shadows the stdlib module and breaks unicorn).

## Memory map
- Main segment: ROM 0x1000 → 0x80000400 (IPL3 copies 1 MB), code to 0x800A1760, data to 0x800D5A40, bss to 0x80112760.
  0x80000400–0x800046FF is mostly rodata (strings, jump tables); C++ ctor table 0x80004680.
- TWO OVERLAYS at the same VRAM 0x8011FBF0, loaded by 8002B584(n): ovl0 ROM 0xD6640 size 0xD2A0 (intro/menus),
  ovl1 ROM 0xE38E0 size 0x48E30 (game). Runtime tracks the loaded one in the PI DMA HLE (rec_note_dma).
- Microcode: only S2DEX2 ("S2DEX xbus 2.08", F3DEX2-family opcodes). Video 640x480 16-bit (ctrl 0x324E) for logos/menus,
  320x240 (0x311E) for movies. Audio is mixed on the CPU in the VI callback (8009484C) → osAiSetNextBuffer at 11025 Hz.
  Saves: FlashRAM, through game wrappers 80097A40/A94/AC4/B24/C1C (HLE'd: sc64.fla).
- Resource archives: "BOLT" format (e.g. ROM 0x12CA10); loader 8009361C, ids = group<<8|index.

## Recompiler model (tools/rec.py)
- GPRs in C locals per function (int32, int64 if any 64-bit op); ctx->r[] between functions. Calls spill written
  non-callee-saved regs, reload v0/v1. TAIL CALLS / fall-throughs spill ALL written regs (fixed a real bug).
- Back-edges call PREEMPT (threads switch on VI etc.); `b .` loops → REC_IDLE.
- Jump tables via backward constant tracking (lui/addiu); jr/jalr targets in `jt` (not `addr`: delay slots clobbered it).
- Overlay seeding: a main→overlay target seeds an overlay only where it is a function boundary there.
- Missing functions at runtime fall back to the interpreter (logged "interpreting").

## libultra HLE (rt/os.c) — addresses in tools/config.py HLE table
Threads = host threads, only one runs (semaphore handoff, priority scheduling). Message queues on the RDRAM structs.
VI 60 Hz with osViSetEvent (8009CD30 — drives the game's retrace thread), osViGetCurrentLine time-based, PI DMA
synchronous, osEPiStartDma/osCartRomInit (handle at 0x80000200), memcpy/memset (80091300/80091400) native.
The game also has its own DMA thread (80095438, request slots at 0x801116A0, queue 0x80111960).

## Recompiler fixes (2026-12-07 day)
- Every register a function uses is loaded from ctx at entry (a register written later could be spilled to a
  callee before being assigned: 8000DF68 passed garbage a0/a1 -> mission start bounced back to the menu).
- Seeds: only jal targets bound functions ("strong"); tail targets, code pointers, gap fill and main->overlay
  targets are "weak" (own entry function, never cut another body). Gap fill only after jr ra.
- Overlay 1 size is 0x49130 (not 0x48E30). Interpreter<->compiled calls preserve s0-s8/sp/ra.
- Tools: SC_DIVERT=lo-hi (+SC_SHALLOW=1) runs functions in the interpreter (bisect_game.py / gametest.sh),
  SC_SEQ (per-thread call sequence with VI markers), SC_BREAK, SC_WATCHREC=addr (page-protection watchpoint),
  SC_WATCHADDR (interpreter store watch), input script "frame P addr val" pokes, "frame T x y"/"TL"/"U" touch.

## Renderer performance (3DS)
- Fast paths in rt/gfx.c: texture rectangles (any positive step, constant-colour fades, CI/RGBA16/I/IA) and
  backgrounds (BG_1CYC/BG_COPY, palette + RGBA16 pointer loops); texel-only combiners memoised per rectangle.
- 3DS: a 640-wide colour image is shown halved, so only even pixels/rows are rendered (DEC).
- 3DS log (debug.txt): "prof" (per thread, gfx, present), "gfx op time" per opcode.

## N64 speed pacing
- Menus are not retrace-locked and animate per frame. Generated code counts instructions per block (CYC);
  osViSwapBuffer waits until max(instr*CPI/93.75 MHz, estimated RDP time). SC_CPI (x100, default 150),
  SC_RDPX100 (default 200). Menus ~24-34 fps, gameplay 60.

## Controls (touch, WC2 style) - rt/input.c
- Game cursor: floats at 800AFDBC (x) / 800AFDC4 (y), +4 per player (player byte 800A5B0E), shorts at
  800AFDCC and 800AFE18, 640x480 space (80037FE0 = set-cursor routine). Pad struct per player at 800AFE24+p*16
  (stick floats, buttons +8, pressed +10, released +12, previous +14; 80037E60 polls).
- Tap = cursor + A, L+tap = cursor + B (order), drag = cursor follows with A held.
- Black areas in the tutorial map are fog of war (the interpreter renders the same).

## Renderer: alpha-coverage transparency (2026-12-07 evening)
- The in-game "black boxes" were NOT fog: HUD/overlay layers use ALPHA_CVG_SEL (othermode L 0x2000) + AA, so
  alpha-0 pixels get no coverage and are not written. All draw paths now skip alpha-0 pixels in that mode.

## N64 in-game UI (tutorial)
- Status panel: background layer at frame (16,16) 144x161 (portrait 32x32 top left, name, hp, armour/weapon
  levels); minimap: background at (16,158) 72x67. Command card: yellow C-button arrows at the lower right
  (C-left 233,184 / C-right 257,184 / C-down 245,194 / C-up ~245,174 in 320x240), labels Hold/Move/Stop.
  The quick build/train/research menu did not open in the tutorial with R/Z/L/C-up holds (needs workers?).

## Two-screen layout (rt/layout.c, rt/gfx.c hud_*)
- gfx saves the map pixels under the status panel and the minimap right before their background command is
  drawn (in-game, overlay 1, 320x240); bottom screen = picture with those regions restored, top = minimap 2x
  (left) + status panel 1.45x (right; pixels the panel did not change stay dark). Menus: bottom only.
- PC preview: SC_LAYOUT=3ds (400x480 window/shots, mouse on the bottom part = touch).
- Touch: taps on a yellow command arrow send that C-button (PC-style commands after selecting a unit or
  structure); L alone = Z, L+tap = B order.

## Top screen art + wireframes (2026-12-07 night)
- tools/make_hud.py builds hud.dat from the player's StarCraft beta (C:/Program Files/StarcraftBeta/StarDat.mpq via
  ../SCBeta/scripts/mpq.py): 400x240 background (game	console.pcx console strip + tiled metal) and the 228 frames of
  unit\wirefram\wirefram.grp (intensity, tinted green at runtime). Not part of the build; SD: sdmc:/3ds/sc64/hud.dat,
  PC: run/hud.dat. tools/run_emu.py copies it to the emulated SD.
- Selected unit types: u16[6] at 800FD0B0 (0xE4 = empty slot; ids = PC unit ids, e.g. Marine 0, SCV 7, CC 106).
- Top layout: status block 1.3x upper left, minimap 1.4x in the console's minimap frame, wireframe in the info panel.
  Message/advisor dialogs (yellow frame at x~38) keep the status block on the bottom screen.
- The in-game HUD overlay is uploaded as dirty-rectangle background tiles that also carry world markers (health
  bars), so only fixed UI blocks are moved: status block (14,12)-(120,95), minimap (16,158)-(88,225).

## N64 controls found (skirmish via Single-Player > Scenario)
- R = select all units in view ("Units: N"); D-pad = map location bookmarks; Start = pause menu
  (Options/Goals/Abort Mission/Resume); C-buttons = command card (CC: Liftoff C-down / Build C-right;
  SCV: Build C-left, Build Adv. C-down, Move C-right, Repair C-up); A-drag = box select; B = order.
- Master build box = Z + R (3x3 grid at the lower right; edge icons = C shortcuts, blue centre frame at x 260/281,
  y 174..194). Z + L = minimap on/off. 3DS: L held + button = Z + button (L+R build box, L+SELECT minimap);
  taps inside the open box send the C direction from its centre (centre = A). First level verified; deeper levels
  (building portraits) not verified.
- Expansion Pak: osMemSize = 8 MB; the game's copy at 800CF10C = 0x800000 (intro takes the >4 MB branch).
  Brood War episodes ARE present: Episodes IV-VI (Protoss IV "Escape from Aiur".."Countdown", 8 missions; Terran V,
  Zerg VI) show once the save's progress allows; D-pad left/right on the Single-Player screen cycles episodes.

## FlashRAM save + campaign unlock (tools/save_tool.py)
- Block at 0xC000 (copy 0x1C000): u32 BE Adler-32, seed 0xCAFEBABE, over the next 252 bytes; 52 bytes from +4 are
  copied to 800D13C4. Bytes 4..9 = mission progress of Episodes I..VI.
- `python tools/save_tool.py unlock sc64.fla` sets all six to 16 (all missions), re-signs both blocks, writes .bak.
  Needs an existing save (game run once to the main menu). 3DS: sdmc:/3ds/sc64/sc64.fla, PC: run/sc64.fla.
  Verified on PC: Episode IV mission list opens (shots/ep4.png).

## Status (2026-12-07 evening)
- PC + 3DS: intro, menus, briefing, mission 1 play; 3DS gameplay smooth in Azahar (user).
- Open (user): top screen = smaller minimap + portrait + unit wireframe; touch buttons for the N64 build/train
  functions; PC-style building from selected structures; music order (code starts song 0 before screen 518).

## Status (2026-12-07 night)
- Boots, Mass Media logo and title screen render correctly (software RDP/S2DEX2 in rt/gfx.c, 640x480).
- OPEN BUG: after pressing Start, the intro movie ends after ~1 s in the recompiled build and the next state loads
  resource id 0x0CFF (table at 0x800A6454, filled by 8000FEE0, still zero) → null handler call at 8009374C.
  The interpreter (SC_INTERP=1) plays the movie (~7 s) and reaches the main menu correctly, so it is a recompiler bug.
  Diverting the movie blitters (8009D7DC–8009DE70) to the interpreter makes it work, but SC_SLOW=300 does NOT,
  so it is probably not just timing. Suspects: the movie player f_o0_801299A8 / loop f_o0_8012A57C; struct locals at
  sp+636 left unset when the movie exits early. Next: SC_DIVERT single blitters again with SC_SLOW comparisons,
  and difftest the blitters (8009D7DC, 8009D82C, 8009D88C, 8009D8FC, 8009D9FC, 8009DABC, 8009DCCC) on real snapshots.
- Not started: in-game rendering check, audio output check, 3DS target (GPU path, layout/controls per WC2 port).

## First real-hardware test (2026-12-07 evening) and fix
- Old 3DS: ~1 min of console text, then the top background appeared, bottom stayed black, system unresponsive
  (HOME/power). Cause: game threads ran at the main thread's priority (0x30) on the cooperative app core and never
  sleep when behind (Azahar logs already showed idle 0, present ~35% of time), so the main loop (screens, HOME)
  starved. Fix: main 0x30, game threads 0x31, timer 0x2E; the screen rotation runs on core 1
  (APT_SetAppCpuTimeLimit(30)), banded for cache; a picture is presented only after a swap (or every 8th
  retrace); a frame is dropped while core 1 is still busy. Present cost in Azahar 730 -> ~75 ms per 2 s.
- shots.txt / input.txt were never parsed in plat_3ds.c (fixed). debug.txt on the SD -> log.txt with "prof" lines.

## Second hardware test fixes (2026-12-07 night)
- HW log: in-game ~85 ms of rendering per frame; the fog layer (full-screen I8 texrect, prim colour, blend) and the
  HUD panels did 3 divisions per pixel (no divide on ARM11). Now: blend in 5-bit space (blend5), magnified
  textures combine once per texel, CI layers precompute skip/solid/blend per palette index, 1:1 CI8 copies 4 px
  per word, HUD capture via host pointers. Azahar in-game 12.5 -> ~30 fps game rate; screen work (layout +
  rotation) on core 1 (APT_SetAppCpuTimeLimit up to 80), top screen rotated only when it changed.
- Dashed "glitch" lines = the last image row of each BG_1CYC HUD layer (game keeps stray health-bar pixels
  there); BG_1CYC now skips its last row.
- Stale HUD captures (pause menu clipped top-left): captures are invalidated at SETCIMG.
- Menus: rendered full-res + averaged 2x2 (text readable); only layers >= 100k px are drawn at even pixels and
  replicated. (Menus were already ~13 fps on HW before; not a regression.)
- RAM: unit under cursor 800D3A00 (unit struct: +0x4C owner, +0x64 type, HP at +8 <<8); selection type slots
  800FD0B0 (0xE4 empty), shown unit 800FD110 (NOT the selection list: selection lives in the unit structs, so
  no deselect yet); pause/menu flag 800A2E14; camera x/y s32 at 800A2EE8/800A2EEC (pokeable); the game selects
  the main building at mission start (used for the player's owner id / race).
- Controls (rt/input.c, g_input_3ds): smart tap (own unit / nothing selected = A, else B order; after a
  C command the next tap = A), X/Y/A/B = C-up/left/right/down in-game, L alone = B (cancel), L+R build box,
  D-pad = edge scroll (cursor at the edge + stick, restored), pause menus: tap = move highlight (D-pad) then A.
- Top screen: race console (hud.dat v2: T/P/Z from the beta t/p/zconsole.pcx), status 1.3x, resources 1.3x,
  command card in the minimap frame with 3DS button glyphs (game's green N64-B icon -> TAP), hotkey list,
  wireframe; minimap stays on the bottom (user). Cursor box is never lifted.
- Exit: HOME close / SELECT on menu screens park the guest thread (g_quit in process_irqs) before ndsp/gfx exit.
- Audio: +6 dB, 16 buffers, pause/refill on underrun; log lines "audio drops/underruns" every 600 VIs.
- Deselect: done 2026-12-08 (see below).

## Briefing rooms (2026-12-08)
- The N64 has only the Terran room: a 640x480 CI8 BG_COPY (image e.g. 802B3B00, its 256-entry TLUT right after,
  e.g. 802FEB16), a darker repaint of PC glue\PalRt\Backgnd.pcx (N64 luminance ~ PC luminance - 48).
- Episode byte 800D1182: 0..5 = Episodes I..VI (6/7 = other modes; used e.g. at 800228F0 for resource 0x900+2*ep).
  Race per episode: T, Z, P, P, T, Z. Main menu: D-left cycles episodes (in60/in61 = Episodes II/III).
- tools/make_brief.py -> brief.dat ('SCBR' v1: Protoss + Zerg, 256 u16 palette + 640x480 indices each) from the
  player's retail StarDat.mpq (glue\PalRp / PalRz; default C:/Program Files/BroodWar/StarDat.mpq - the beta MPQ has
  no rooms), black level 40. rt/gfx.c brief_swap(): on a 640x480 CI8 BG_COPY whose sampled fingerprint is the Terran
  room (0x8A923B3C) or one of ours, writes the wanted room's indices + palette into RDRAM and TMEM (Terran room saved
  first and restored for Terran episodes). Logs "briefing room: episode E, room A -> B". No brief.dat = Terran room.
- Top-screen console race also follows the episode byte (campaigns, their menus and briefings); scenario/custom
  keep the selection heuristic. Verified on PC (Ep I/II/III) and Azahar (Ep II); installed on SD 2026-12-08.

## Readable briefings, layer cache, audio, deselect (2026-12-08 night)
- Briefing text lives in the 600x305 CI8 BG_1CYC panel layer (802FF3A0), drawn twice (50% prim-alpha pass, then
  texel-alpha pass with ~73 palette entries cycling every frame = glowing borders). The 3DS used to draw layers
  >=100k px at even pixels only (DEC) -> broken glyphs. Now DEC only for BG_COPY (opaque rooms/backgrounds).
- rt/gfx.c bg_cached(): 640-wide, 1:1 CI, non-opaque BG layers: per (BG struct, colour image) the result + the
  colour under each pixel, a row hash of the image, a 256-bit palette-index set per 32-pixel chunk; per frame only
  chunks with changed palette rules / changed underlying pixels are recomputed. ~4 MB heap (malloc; 30 MB heap).
  Log line "gfx op time ... bgcache calls/nores/keychg/allocfail/fullrows/slowchunks". SC_NOBGCACHE=1 disables.
  Briefing 09 time on Azahar ~34 ms/frame at full resolution (was ~40 ms at half).
- Audio stutter cause: gfx_run is one long call on the game thread; the cooperative 3DS core then can't run the
  VI/audio threads and process_irqs drops retraces (>2) -> missing audio buffers. gfx_run now calls os_gfx_yield()
  (process_irqs + maybe_preempt) every ~3 ms of display-list work. Briefing underruns 21 -> 2-8 per run.
  Frame skip (gfx_skip: copy last frame + HUD slot when >1 VI late) is in place but rarely triggers (VIs stay on time).
- Top screen during briefings (gfx g_brief_vi): message panel + objectives at full resolution (text_rows bbox,
  stops at a >28 px gap). Bottom 640->320: half 2x2 average, half brightest pixel (crisper thin text).
- hud.dat consoles: palette index 0 (transparent in the PC game) filled with the tiled metal background.
- Deselect = L+B: input.c sets g_deselect_req; osContGetReadData HLE (game thread) calls 8006A65C(0, buf, 0, 0,
  player byte 800A5B0E) = the game's own select call (as at 80028EEC) with no units. 8006A3FC(count, units, player)
  = per-player selection array 800C0C00 + player*0x48 (18 slots; 80130F24 unselect / 80130F6C select). PC input
  script: "frame LD" / "frame LU" = 3DS L held/released (in71/in72 tests). Verified on PC, reselect works.

## Third hardware test fixes (2026-12-08, late)
HW log (work/hw2_log.txt): menus 6-9 fps (full-res layers every frame), game ~15 fps, 33 audio underruns all in
menus/briefing.
- Layer cache (rt/gfx.c bg_cached): a layer is new/moving (key = BG struct + combiner/othermode, NOT prim/env/blend:
  those are in the per-index rules) -> normal path (DEC on 3DS) this frame; still -> full resolution + cached. More
  than half the image rows changed -> normal path once, cached when it repeats. Identified by image ptr + frame
  position + combiner (menus reorder their BG structs every frame), 24 entries, LRU entries freed when malloc fails.
- Presents are held while gfx_run runs (g_in_gfx): with os_gfx_yield the VI could show a half-drawn shown buffer
  (briefing flashing on both screens).
- Briefing top screen: fixed layout (panel (206,84)-(580,298) + objectives (48,338)-(392,424) at 0.78x).
- Status-block lift started 2 px left of the saved HUD region -> moving map strip on both screens (x0 16 now).
- Build box (Z+R): open = bytes 800C68C1 && 800C6A64 (1 only while shown; pause flag 800A2E14 is also 1 then);
  highlighted cell word 800AFE0C + 4*player (row*3+col, keeps its value after closing; 800AFEBC is the cursor y,
  not a flag). Cells (picture) x 247/272/296, y 160/184/208. Tap on a cell: stick pulses move the highlight (both
  levels), then A; if the highlight does not move, the edge's C button. After a pick: cursor to the screen centre,
  armed (next tap = A = place). Verified on PC: Pylon placed, Gateway picked ("Build near a Pylon").
- Minerals for tests: poke 800B1D44/800B1DD4/800B1DD8/800F0E7C/800FD458/8026E600 (low halves) continuously.
- Player race in-game: byte 800AFDB0 + player (0 Zerg, 1 Terran, 2 Protoss; skirmish choice / campaign race).
  Episode byte only for menus/briefings. Skirmish setup: D-down twice to the race row, D-right = Protoss, D-left
  = Zerg (in74 / in84).
- Unit struct: +8 HP<<8, +0x60 shields<<8; max HP s32<<8 per type at 800C8AB8 (N64 values: Zealot 80). No shield
  max table found: the highest value seen for the shown unit is used. Selection array 800C0C00 + player*0x48
  (18 words) counts the group.
- Top screen redesign (rt/layout.c info_panel): hotkeys upper left (shaded box), resources upper right, command
  card in the left frame, centre panel = wireframe 0.8x (PC colours: sections green->yellow->red, Zerg purple->
  blue, Protoss shield ring 192/193 in blue fading with shields) + HP / shield numbers, N64 name / building text +
  upgrade icons in a row; portrait (grey frame (16,25)-(47,54), colour 107,115,123) -> portrait box at 1.3x.
- hud.dat v3 (make_hud.py): backgrounds = race debriefing art glue/Pal?d/BackGnd.pcx darkened + console strip
  (index 0 filled with the art); wireframes stored as section codes.

## Fourth hardware test fixes (2026-12-08 night)
HW log work/hw3_log.txt: menus ~9 fps, briefing ~10 fps, audio OK (15 underruns / 4 min).
- Flicker (briefing/menus, both screens): the main loop copied shadow/shadow_top to the 3DS framebuffers while the
  core-1 thread rotated the next picture into them. Now work/ready buffers swapped under shadow_lock (plat_3ds.c).
  Also: gfx_run / gfx_skip wait while core 1 still reads their colour image (plat_fb_busy).
- Menus/briefings (overlay 0): when a frame took > 20 ms to draw, every other frame is skipped (gfx_skip copies the
  last picture): menus animate per drawn frame, so they keep their speed (Azahar: 40 swaps/2 s, 20 skipped).
- Main menu (800CF168 != 0 in overlay 0): D-pad left/right swapped (right = next episode).
- Boxes: 800C6A64 = any 3x3 box shown (build box AND the Hatchery's Select Larva box; 800C68C1 is build box only).
- Advisor/tutorial pop-ups (yellow frame, also set the pause flag 800A2E14): tap = A (next), D-pad blocked (it
  jumped to map bookmarks); top screen "TAP OR A: NEXT".
- Wireframes exactly as the PC (beta StarCraft.exe statwire.cpp 0x4AC130/0x4AC210/0x4AC2B0; twire.pcx at
  0x76CD28): palette remap of 208..211 (sections) = twire[sect[hp*9/max][k]] laid on slots
  ((rand>>k)&7)*3/7 (next free), rand&1 = alt table; 192/193 (shield ring) = twire[shield[sh*7/max]], black without
  shields; 216..219 (Zerg) = twire[zerg[hp*5/max]]. Tables VA 0x501B30 (sect), 0x501B08 (alt), 0x501B58 (shield),
  0x501B68 (zerg). hud.dat v4 carries the twire colours + these tables (make_hud.py reads the beta exe next to the
  MPQ); wire codes 3..6 = 208..211, 8..11 = 216..219.

## Fifth hardware report fixes (2026-12-08 evening)
- Briefing flicker (both Azahar and HW; vanished while capturing because capture slowed frames below the skip
  threshold): (1) the briefing is SINGLE-buffered and one frame = several SP tasks (objectives drawn by a later
  task) -> the picture is now taken inside osViSwapBuffer when the swap names the shown buffer; the periodic
  re-present only after 60 VIs without a swap. (2) Frame skip decided per frame (first task after a swap), only tasks
  drawing into a shown colour image (os_is_display_fb: buffers passed to osViSwapBuffer) are skipped; helper images
  always drawn; single-buffered skip = keep picture. (3) 1-cycle panel layers never DEC.
- Pop-up detection (yellow frame 38..281 x 20..118): left edge column AND a 150+ px yellow top-edge row (y 16..26);
  yellow map pixels no longer disable the HUD lift (N64 HUD showing on the bottom).
- TAP box: only HUD pixels (not map) count as the green N64-B icon.
- HP text clamped inside the panel (x >= 133).
- Double tap (same own unit within 30 VIs) = select + N64 R (all of that type in view).
- Boot: A held before the main menu was seen = Start + emulated clock 8x (g_ffwd in now_us) -> logos ~2.5x faster.
- Placement mode flag: byte 800A6339 (also 800A634D/E) = building ghost shown: tap = A (place); top "PLACE BUILDING".
- Pause menus: highlight = the selected box's bright bottom border (~189,189,239 run >= 20 px; the item box = 18 rows
  above); tap row inside -> A, else up/down; on the row but outside the box -> left/right (Confirm Abort No/Yes).
- Larva box: 800C6A64 alone = a 3x3 box shown (800C68C1 = build box only).
- Allies: alliance table 800B92A4 [12][12] (1 self / 2 allied, shared victory; init 8003DAB0), vision masks
  800B1E34 u32[12]; player table 800AFF4C 36 B each (+8 type 1 comp / 2 human, +9 race, +10 force, +11 name). The
  local slot 800A5B0E is NOT the game player id (human can be player 2/3 in scenarios). Game type word 800D1250
  (0 Melee, 1 FFA, 2 Allied Melee, 3 Team Melee, 4 Scenario; 2..4 only with the 2-player flag, ovl0 80124F88).
  Scenario presets already team computers up (1v2 Hunters: the two computers value 2).
  Port: Y on menu screens = allied computers 0..7 (top screen); in a game without a briefing before it, 90 VIs after
  start (re-applied every 60 VIs): human + first N computers = team (2 both ways + vision), leave alliances with
  the others; top screen lists the allies for 10 s.

## Logo skip, ally cap, Allied/Team Melee research (2026-12-08 evening)
- Boot logos: stage counter byte 800D119B = 1..4 (Pak notice, Nintendo, Blizzard, Mass Media), 5 = title. The logos
  don't read the controller, so input_vi() (called from vi_tick) watches the raw pad: A before the title = fast
  forward (g_ffwd): emulated clock 32x, up to 32 retraces per process_irqs, emulated-time sleeps / 32 (sleep_emu),
  no gfx drawn and no presents. Title reached ~0.9 s after the tap on Azahar, ~0.3 s on PC.
- Allies: menu 0..6, applied N = min(chosen, computers - 1) (one enemy computer always remains; 8 player slots).
- Allied Melee / Team Melee: game type word 800D1250 = 2/3 only selectable with the 2-player flag (stack var in
  ovl0 8012404C, check at 80124F88). Starting a custom game (80125AB8): 2-player flag -> 80021D90(map, game type)
  (the N64 two-player mode); single player -> 800283EC (type 1 FFA) or 800283A4 (melee) - the single-player path has
  no team logic. Custom map list (single player) includes 3/4/6/8-slot maps (Three Kingdoms, Meltdown, Blood Bath,
  Spaced Out, Out of Time, Brushfire, Divided Factions, The Hunters): with the Y ally setting = allied melee with AI.
  Real Team Melee (shared control) would need the 2-player start with a computer as player 2: not done.

## Single-player Allied Melee / Team Melee (2026-12-08 evening)
- N64 semantics (in-game alliance table, Three Kingdoms): Melee = all computers allied (value 2) against the human;
  Free For All = no alliances. Allied/Team Melee (types 2/3) only in the 2-player mode: the game itself resets the
  type to 0/1 every frame without the 2-player flag (ovl0 80124F88).
- Setup screen detection: overlay 0, game stack at the controller read (g_pad_sp, set in osContGetReadData HLE)
  0x800DCF00..0x800DCFC0 (setup) vs ~0x800DD600 (single-player screen / lists), and the game-type row string
  (0x800DD01C) one of Melee 800D02F8 / FFA 800D0300 / Allied Melee 800D0310 / Team Melee 800D0320. GameType row
  selected = byte 800DD020; name list (stack) 800DD1A0[type]; player rows 800DD040 + 0x14*k (+0 kind 3 human / 5
  computer, +1 in use, +4 name ptr, "Closed" 800D02DC).
- Port (rt/input.c allies_update): own game type (D-left/right on the GameType row: Melee / FFA / Allied / Team),
  game kept at Melee (single-player start for all but FFA) or FFA; row string + name list entry patched; Y = option
  (Allied: allied computers 1..players-2; Team: teams 2..min(4, players)), shown on the top screen. Game start from
  the setup (within 600 VIs, no briefing): 90 VIs in, alliance table / vision rewritten (teammates 2 + shared vision,
  others 0; Team Melee round-robin in player order, human on team 1). Old Y-ally setting on all menus removed.
- Verified: PC (Three Kingdoms Allied 1 of 2; Monkey Business Team 2 teams) and Azahar; user confirmed an active
  friendly AI. Allied victory with value 2 not yet verified.

## Briefing flicker - real cause, exit crash, allied victory (2026-12-08 evening)
- The top-screen objectives flicker (and later a dark blur) was a race: core 1 composed the picture from RDRAM while
  the game (CPU + next frame) changed the single-buffered briefing picture. plat_present now copies the colour image
  (<= 640x480x2) into a private buffer on the game thread and layout_compose reads that (layout_set_source; fbpix /
  fbword). User confirmed: no flicker. (The layer cache was not at fault; back at >= 20000 px. Single-buffered
  targets are never frame-skipped.) Debug used: a per-copy checksum of the top objectives area (removed).
- Exit crash ("Undefined Instruction" in layout_compose, Azahar log user/log/azahar_log.txt): the test-script quit
  called exit(0) from the VI tick while core 1 composed. Now test_quit -> main loop -> clean shutdown; the screen
  thread is joined (blit_exit + threadJoin) and plat_present refuses work once quitting.
- Allied victory: 0x800887C4 counts a player's remaining enemies: its team = itself + players with alliance value 2
  in BOTH directions (types 3/7 ignored); everyone else active = enemy. Victory at 0 enemies, so mutual value 2 is
  the allied-victory flag - Allied/Team Melee write exactly that.

## Custom-game saves, build box D-pad, A placement, training queue (2026-12-08)
- Save greyed outside the campaign: Load/Save screen setup 8004021C asks 80028878 ("campaign": settings 800B0150
  +120 == 0 && +124 == 0 && +130 != 1; custom games have +120 = 1, +124 = 2). The save code handles custom games
  (map id >= 60, slot name "Cust%02d" from 800015D0), loading did not. rt/game_patches.c (HLE entries in
  tools/config.py, `python tools/rec.py gen` after changing them) fixes the chain:
  - 8004021C: "Save this game" enabled unless +130 == 1.
  - 800899F0 (load, a0 = map id): settings template 800283A4 (resource 0x801, Melee) for map ids >= 60 instead of
    80028380 (0x800, campaign) -> the map loads with the melee chunk list (STR MTXM THG2 UNIT).
  - The setup screen's players are not in the save (campaign maps define them with OWNR): when a custom game's save
    body (flash write size 0xC000) is written, os.c calls custom_save_written(): player table 800AFF4C (12x36), local
    player 800B00FC/0104, alliances 800B92A4, vision 800B1E34 + FNV checksum of the body go to sc64_custom.dat
    (sdmc:/3ds/sc64/, PC run/), entry = flash offset >> 16. Put back after 80089950 in the load (before map + AI
    init: the computer AI arrays *(800D5A14 + 4p) are allocated by ovl1 8015D9A8 from the player types) and again
    at the start of the restore.
  - Melee triggers (resource 0x804 via 80028544(0x80001464), per-player lists 800CD21C + 12p) are added by the melee
    setup 800287FC, which runs AFTER the restore (80022B50 before 80022BBC). The trigger-state reader 8008E834 walks
    the existing lists, so 800338A8 (restore, re-implemented) adds them between 800329E8 and 8008E834; 800287FC
    then skips the triggers and the melee start units (8002867C) for a loaded custom game. 8002F43C re-implemented
    (unchanged behaviour).
  - Save stream: writer 8002FD68(src, n), reader 8002FDDC(dst, n), buffer 800AFBA8 + pos 800AFBB4. Section order
    80033644 (save) / 800338A8 (load). Debug: SC_DIVERT on the callers + SC_SHALLOW gives real ra in SC_ARGS logs;
    compare cumulative byte positions (the writer writes counted blocks the reader reads item by item).
  - Verified on PC: team melee save -> load from main menu and in-game; computers' AI arrays present and changing,
    alliances/types as saved; tutorial save/load unchanged.
- Build/train box (800C6A64) sets the pause flag 800A2E14, so the D-pad reached the game (map bookmarks "Map Location
  R Selected"): with the box open the D-pad now moves the box highlight (stick pulse, one cell per press).
- Placement (ghost 800A6339): A = N64 A (places at the shadow, same as a tap there); top hint "TAP OR A: PLACE".
- Training queue: progress bar frame (17..67 x 56..62) + slots 2..5 (16..36, y 64 + 21i) were cut by the status
  block lift (y to 105): lift now to y 152; the queue goes to a "TRAINING" box at the top of the upper screen
  (156..296 x 4..62, 1.2x), upgrade icons are skipped while it shows.

## Sixth hardware report fixes (2026-12-09)
- Icon: port3ds/icon.png (APP_ICON in port3ds/Makefile) = the beta StarCraft.exe icon (group 102, 32x32 16 colours;
  extracted with pefile, 3x nearest then 2x box down to 48x48; work/icon/).
- Episode carousel D-pad swap: 800CF168 is only set on the first visit of the main menu; after backing out of a
  submenu it is 0 and the swap stopped. Main menu = controller read with game stack g_pad_sp == 800DD838 (the
  mission list reads at 800DD630/600, the setup screen at 800DCF60..90).
- Allied box (team/allied melee start): sized from the text (FONT_H 11 + 1 per row); names used to run past it.
- Consoles (hud.dat, make_hud.py): the strip's layout rows stay 330..480 -> 400x128 at y 112, but the parts above
  row 330 (first opaque row: Terran 293, Protoss 302 (crest), Zerg 290) are taken at the same scale above it.
  hud.dat must be copied to the SD card too.
- D-pad scroll: camera moved directly (800A2EE8/EC, clamp 800A2EB4..C0, tile 800B1D44+224/226, change copies
  800A2EE0/E4 + 800A2EDC/DE, as the game's own steps 8000B758/B7E4 (y -/+) and 8000B870/B8FC (x -/+)); 3 px ramping
  to 9 px per VI (by retraces, not controller reads). The cursor is not moved, so no scroll-arrow cursor.
  Stylus edge scrolling unchanged.
- A in placement: the meaning of A (place = N64 A, else C-right) is fixed when A goes down; the placement ends on
  the first frame and the rest of the press became C-right = the worker's Move, which replaced the build order.
- Smart tap: own Refinery/Extractor/Assimilator (PC ids 110/149/157, unit u16 +0x64) with a worker (7/41/64) among
  the selected units (array 800C0C00 + player*0x48; the type slot 800FD0B0 reads 230 while placing) = order (B, gather) instead of select.
- Player colours on custom loads: colour index per player = u32[8] at 800B1E64, shuffled by 8001A12C (from 8003E7A4,
  skipped when the load flag 800AFA70 is set); 8001A05C (in-game init 80022B70, after 80022328 = map load + restore,
  when 800B1D40 == 0) permutes the remap tables 800B36F4 (8 bytes a player; 8001A214 copies one to 800B178C for
  drawing) and minimap colours 800B3754 from the identity order. Loads kept 0..7 -> other colours. sc64_custom.dat
  entries are now 'SCU2' with the colour words (written back in custom_setup_apply); 'SCU1' files still load (no
  colours). Names come from the player table (kept since 12-08).

## Seventh hardware report fixes (2026-12-09, later)
HW log + save: work/hw7 (log_full.txt, sc64.fla, sc64_custom.dat = the original sidecar, sc64_custom_fixed.dat).
- Team melee allies swapping on a defeat: allies_update re-applied alliances every 60 VIs from a team list rebuilt
  from the current types; a defeated computer becomes type 11, so the round-robin shifted (ally 3 hostile, enemy 2
  friendly). Teams are now fixed at the first apply; any load (g_game_loaded, set in 800899F0) stops the upkeep.
- Loading that save (defeated computer = type 11): three problems, all in rt/game_patches.c:
  1. Trigger state (8008E834): per player 1 flag byte, then per existing trigger a word + 1 byte per action; the
     defeated player's list still had its 2 melee triggers (stream: flag 02 + 2x5 bytes at 4FBF) but the load made
     none (80028544 skips non-playing types). custom_melee_triggers sets the types for the creation from the
     sidecar's per-player counts ('SCU3' trig[8]) or, for older entries, type 11 = had triggers.
  2. AI state (ovl1 8015DCEC: player byte + 8-byte records into *(800D5A14 + 4p)): the arrays are allocated by
     ovl1 8015D9A8 (n = 8004A73C() x 52 bytes; any non-zero type when 800BAA3D is set, else type 1) from the map's
     default slots, not the kept setup -> computers 0/3 had none, their records went to address 0+ (crashes in
     the iscript interpreter 80011E5C / dialog handler 80036A28 via the table at 800010AC). custom_ai_arrays
     allocates missing arrays before the reader (non-zero type or 'SCU3' ai[p]).
  3. A type-11 player in the table at the end of the load -> nothing visible (black map/minimap, nothing
     selectable; type 0 fixes it): set to 0 (empty slot) after the restore.
  Save header word +4 = stream length (0x6674 here); the restore ended exactly there.
  Debug: SC_ARGS=8002FDDC logs every stream read with its position (pos) and the next bytes (core.c).
  The user's sidecar was repaired to the original teams (1,3,5 vs 0,2: alliances + vision of entry 1) and put on
  the SD card.
- Minerals/gas: tap decision uses the selection array (800C0C00 + slot*0x48) for "has selection"/owner/worker;
  with a worker selected, minerals 176-178, geyser 188 and refineries 110/149/157 = order. Not reproduced on PC
  (hover 800D3A00 reads 0 over minerals there; taps were orders already).
- Buttons: B = back in-game (N64 B, sent only while a card sub-menu/target is armed or a placement is shown);
  L alone in a running game = C-down (worker advanced build; card glyph "L"), L alone while placing / in boxes /
  pause menus = N64 B. SELECT unchanged (N64 L). Top hints "B BACK".
- Minimap taps (picture 14..90 x 156..227): always A (move the view); L+tap still orders there.
- Logo skip: no audio pushed during g_ffwd, both screens blanked once (os.c).
- 3DS DEC (even pixels) only for copy-mode (ct 2) background layers: large 1-cycle text layers (score screen
  counters) were drawn at half resolution. Score screen = overlay 0, reached via pause > Abort Mission > Yes
  (run/in140.txt). Not checked in Azahar (its save leads elsewhere).
- Top-screen command card scrolling with the map / N64 arrows showing: the card layer (frame 176,160 136x60) is a
  translucent pass (comb 119623/FF2FFFFF, prim alpha 0x40, blender in*a + mem*(1-a)) over the map, so the lifted
  card carried the map under it (moving bits inside it while scrolling; over dark ground the arrows failed the
  yellow test -> no 3DS buttons, N64 arrows + green B icon). Fix (3DS layout, build box closed): hud_check_bg fills
  region 4 with HUD_CARD_KEY (0x0001) after saving the map; layout treats pixels != key as card, brightens them 4x
  (card_bright) for the top screen and the arrow/TAP detection; the bottom gets the saved map back (key pixels ->
  map when the card is not lifted, e.g. advisor pop-up). Verified: SCV card identical while scrolling 800 VIs over
  explored/unexplored ground, X/Y/A/L + TAP drawn (run/in145.txt). SC_CARDLOG=1 logs the card layer state.

## Eighth hardware report fixes (2026-12-09, night)
- Reloaded defeat save lost all units / enemies visible after ~30 s (PC: map black ~80 s after the load):
  1. The defeated ally's melee trigger was saved mid-run (state 9/0x40) and resumed; its list is now emptied after
     the trigger state is read (empty list = {self, ~self} at 800CD218 + 12p).
  2. Root cause of the varying black map: the in-game init 8003E7A4 (from 80022B34, before the map load) calls
     8003E458, which deals the melee start slots at random into the player table AFTER the first kept-setup apply
     (800899F0 -> after 80089950); AI arrays / vision were then built for random players (the "AI arrays allocated
     for ..." list changed every run). 8003E7A4 re-implemented (HLE): kept setup applied again right after 8003E458.
     Now no AI arrays are missing and the view is the same in every run (3 runs + one to VI 16000).
  Debug: SC_WATCHREC=800AFF54 (player 0 type) shows every writer of the player table.
- Load list details for custom saves: decoder 800333B8 (map id -> name "Cust%02d", ep, mission, race) re-implemented
  (HLE, same results). For a custom map with a sidecar entry (matched by map id = byte 800D13F9 at save time; the
  old e->map read 800B1E8C, which only a load writes): ep 6 -> episodes[6] = 800D138C (unused zero word) set to
  "<game type>\n<map name>" kept at 800D0C18 (the <4 MB format, unused with 8 MB), format 800D0C5C swapped to
  "%s\n%s\n%.0s%s" (type, map, race, time) and put back on the next non-custom call. Patching episodes[0] leaked
  into the "Episode I" tab title (same frame). The decoder's detail call has name/ep/mission/race at
  sp+1096/+1128/+1129/+1130.
- Sidecar entries grew (still 'SCU3' magic for trig/ai): mapname[32] (settings 800B0150 + 4, e.g. "The Hunters")
  and mode (game type from the setup screen, g_game_mode in input.c, carried over by loads). Older files (1288,
  1352, 1384 bytes) still load. The user's file was converted (work/hw7/sc64_custom_scu4.dat: map 84 "The Hunters",
  Team Melee).
- Score screen: word 800A49B0 = 1 only there (0 in menus/briefing, 6 in a game). Its table (640x480 picture 62..562 x
  40..340, all tabs) is shown on the top screen at 0.8x (1.6x the bottom screen's size).

## Ninth hardware report fixes (2026-12-09, evening)
- L alone never worked on the 3DS (neither the 12-08 "L = back" nor the 12-09 "L = C-down"): plat_3ds.c calls
  input_touch() every frame with the L state, and input_touch set l_used whenever L was held, touch or not, so
  input_l() saw every L press as "L + tap". Now only L held during a touch counts. (PC scripts call input_l directly,
  which is why PC tests passed.)
- Score screen still garbled on HW: the 3DS DEC path (copy-mode >= 20000 px layers drawn at even pixels, then 2x2)
  also hit the score panel; zoomed on the top screen that is unreadable. DEC is off while word 800A49B0 = 1.
  Verified in Azahar (work/emu81, input timings x1.6 of run/in140.txt, a test save copied into its SD card).
- Single-Player window taps (tabs + list): the highlight pulses red..yellow..white, so the menu's locals are used:
  tab 800DDB67 (0 Episode, 1 Scenario, 2 Load Saved), line Episode 800DDB4B, Scenario 800DDB6F, Load 800DDB1B
  (found by dumps after known D-pad moves; same addresses every run; controller read there with game stack
  800DD630/800DD600). Tap on a tab = D-left/right to it; tap on a line (y 147 + 24k in 640 space) = D-up/down to
  it, then A; stops when the line no longer moves. Verified on PC: Load Saved -> Cust25 loads; Scenario ->
  1v1 Challenger starts.

## Release 2026-12-09
- tools/make_release.py [date] -> release/SC64_3DS_<date>.zip (sc64.3dsx, README.txt, tools/make_hud.py,
  make_brief.py, save_tool.py, mpq.py copied from SCBeta/scripts) + _source.zip (rt/, port3ds Makefile+icon,
  tools/*.py/*.sh, README_SOURCE.txt; never gen/ or orig/). READMEs: port3ds/README.txt, README_SOURCE.txt.
  An existing dated zip stops the script (released zips are never rewritten).
- Packed 2026-12-09: 3dsx identical to the SD-card build the user tested; the shipped tools run from an extracted
  copy and rebuild hud.dat / brief.dat byte-identical to the SD files. No CIA (3dsx only).

## GitHub release 2026-12-22
- Repo: github.com/Tamamo-no-Bae/StarCraft64-3DS (public, this folder; whitelist .gitignore: orig/, gen/, run/, work/,
  release/ stay local; commits use the noreply address). Release v2026-12-22: sc64.3dsx (identical to the
  hardware-tested 2026-12-09 build) + the player zip. A fresh clone + own ROM rebuilds the same 3dsx.
- APP_ICON in port3ds/Makefile must be `:=`: 3ds_rules sets a default before it, so `?=` gives the libctru icon.
- First run without hud.dat / brief.dat / save checked in Azahar (work/emu83): plain upper screen, all fine.

## Tenth hardware report (2026-12-30): advisor portraits, garbled graphics
- Portraits: the N64 shows no portrait for buildings (text only; not a port bug). Group 0x16 = 95 unit portraits,
  30x28 CI8 in the game palette (RGBA5551 at 800A5F30): 0x18 Adjutant, 0x2A Aldaris, 0x43/0x44 Overmind. os.c loads the
  three on the game thread (80064EFC(id, dest)) once per run, layout.c advisor_portrait() draws them for single
  buildings by race (unit type +0x64: 106-129 / 130-153 / 154-175) when the N64 shows no trained unit there.
  Group 0x11 = cursors.
- Garbled graphics, three causes found in the port:
  1. Cursor over a lifted panel area: layout kept a 20x20 box of raw picture around the cursor, so bits of the N64
     HUD (supply icon, status text) or a black patch (keyed command card) stayed on the map where the cursor
     rested, e.g. after setting a rally point. The cursor is the frame's last layer (48x48 BG_1CYC): gfx.c now saves
     the picture under it (gfx_cursor_under), panels are read without it, the bottom screen gets only its own pixels.
  2. gfx_skip() (skipped frames) did not copy hud_filled with the other HUD data.
  3. 3DS only: a failed/short SD read of a ROM page was zero-filled (or read from the wrong place when fseek failed)
     and cached as good; everything loaded from that 64 KB page was wrong from then on. Reads are now checked,
     retried (file reopened) and only complete pages cached; errors are logged ("ROM read error", total on exit).
     Not seen in a log so far (the old build did not check). -DTEST_ROMFAIL makes every 9th read fail.
- Ruled out: game heap (4.4 MB free in the late-game save; sprites stay right even with it starved to 20 KB,
  the purge 80064944 works), texture reload skipping (always reloads), sprite drawing (done by the game's CPU code).
- Debug (PC): SC_MEMLOG=1, SC_HOG="vi keep", SC_TURBO="vi k" (clock k times faster: 13 game minutes in ~3), SC_RESDUMP=
  "vi group" (BOLT group to res_GGII.bin). 3DS input.txt takes "frame T x y" / "frame U" like the PC scripts.

## Eleventh hardware report (2026-12-31): portraits, Brood War wireframes, current StarCraft as import source
- ROM portrait table: byte 800C6ABC[unit type] = portrait + 1 (0 = none), resource 0x1600 + portrait. 0x18 Adjutant,
  0x0A Aldaris, 0x40 Overmind (the tenth report's 0x2A = Fenix, 0x43 = chrysalis were wrong). os.c loads the one the
  layout asks for (g_romport_want / _have); buildings without an entry get their race's advisor.
- Whole PC units.dat is in RAM (e.g. 800CA398 whatSoundStart, 800CA8D0 yesSoundStart). 8002609C(type, count) picks a
  "what" line, 80026048(type) a "yes" line; both end in 8007A670(unit, len, alert, 17), what is left of the PC game's
  talking-portrait call (only the alert part does something on the N64). Replaced in game_patches.c: same behaviour +
  g_talk_unit. len = compressed bytes of the line (~4500/s). Groups ("Units: n", no portrait on the N64) show the
  selected unit that spoke last, else the first.
- portrait.dat (tools/make_portraits.py): 40x37 CI8 clips, 4 idle + 3 talking per portrait, 10 fps; the layout reads one
  clip (~15 KB) at a time from the SD card on the screen thread. Making unit: u16 unit+148+2*[unit+160].
- The beta's wirefram.grp has the word "BLANK" for the Brood War units; retail / current have all (Aldaris: BLANK everywhere).
- tools/casc.py: CASC of StarCraft 1.18+: .build.info -> build config -> encoding (BLTE) -> .idx -> data.NNN; root = text
  "name|content key". Original graphics are under sd/ (portraits .webm 60x56, consoles / glue .dds 640 wide); the same
  names outside sd/ are the Remastered ones (never used). unit/wirefram/wirefram.grp, arr/*, *.wpe, twire.pcx are the
  classic files. Briefing rooms identical to the retail MPQ's. statwire tables: same 120 bytes in every StarCraft.exe
  (found by pattern). tools/pcdata.py = one reader for CASC / MPQ folders.
- Debug (PC): SC_TALKLOG=1, SC_SHOWUNIT="vi" (every unit type's wireframe + portrait, 10 retraces each).
- Finding the PC install (tools/pcdata.py): Battle.net's %ProgramData%/Battle.net/Agent/product.db (protobuf, paths are
  length-prefixed strings) is the reliable record; on the dev PC the registry has no path for it (Blizzard
  Entertainment\Starcraft exists without InstallPath). Then the registry, common folders, else the user is asked.
  tools/make_all.py makes all three files.
