StarCraft 64 for 3DS - source, @DATE@
=====================================

The port's own code: the runtime (rt/), the 3DS build files (port3ds/) and the tools (tools/).
The game code itself is not included: tools/rec.py translates it (MIPS -> C) from your own ROM.

Building
--------
1. Put your StarCraft 64 (U) ROM (.z64) at orig/sc64.z64.
2. python tools/rec.py gen               -> gen/ (the translated game code, ~30 C files)
3. 3DS: devkitPro with devkitARM + libctru (https://devkitpro.org), then
        sh tools/build_3ds.sh             -> port3ds/sc64.3dsx
   (tools/dkp.sh runs make in the devkitPro MSYS2 shell; on Linux / macOS run make in port3ds/.)
4. PC test host (optional): python -m pip install ziglang, then
        sh tools/build_pc.sh              -> build/pc/sc64.exe   (run it from run/ with orig/ beside it;
        SC_LAYOUT=3ds shows the two-screen layout, see rt/plat_win.c for the test switches)

Layout
------
   rt/core.c, interp.c   recompiled-code runtime, reference interpreter
   rt/os.c, audio.c      libultra (N64 OS) replacements, audio
   rt/gfx.c              software renderer for the game's display lists (S2DEX2 / RDP)
   rt/layout.c           the two-screen layout (upper-screen HUD, menus, briefings, score)
   rt/input.c            touch and button controls
   rt/game_patches.c     game-function replacements (custom-game saves, load list, init)
   rt/plat_3ds.c         3DS platform layer; plat_win.c the PC one
   tools/config.py       recompiler settings (function seeds, replaced (HLE) functions)
   tools/make_all.py, make_hud.py, make_portraits.py, make_brief.py, save_tool.py, pcdata.py, casc.py, mpq.py: player tools (see README.txt)
