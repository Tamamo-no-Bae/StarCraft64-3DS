StarCraft 64 for 3DS - unofficial port, @DATE@
=================================================

A port of StarCraft 64 (Nintendo 64) to the Nintendo 3DS, built as homebrew. Made for and tested
on the old 3DS; the New 3DS has not been tested. It needs your own StarCraft 64 ROM: no game data is included.

The game runs as on the N64 (8 MB Expansion Pak mode: the Brood War episodes are there), with
two-screen controls: the map on the touch screen, status, resources and the command card on the
upper screen.


Installing
----------
1. Copy sc64.3dsx to the SD card, for example to sdmc:/3ds/sc64/sc64.3dsx.
2. Copy your ROM to sdmc:/3ds/sc64/sc64.z64
   - StarCraft 64 (U), 32 MB, big-endian ".z64" byte order (cartridge header begins 80 37 12 40).
     Tested with MD5 559f71b861f639b6376d891e3023414b.
     A ".v64" or ".n64" dump must be converted to .z64 first (any N64 ROM byte-order tool does this).
3. Start "StarCraft 64" from the Homebrew Launcher.

Optional extras (made from your own StarCraft PC files with the tools in tools/, see below):
   sdmc:/3ds/sc64/hud.dat     upper-screen console art + unit wireframes (without it the upper screen is plain)
   sdmc:/3ds/sc64/portrait.dat  animated unit portraits (without it: the N64's still portraits)
   sdmc:/3ds/sc64/brief.dat   Protoss and Zerg briefing rooms (the N64 only has the Terran room)


Saves
-----
   sdmc:/3ds/sc64/sc64.fla          the game's save (all slots, campaign progress)
   sdmc:/3ds/sc64/sc64_custom.dat   the setup of saved custom games (players, teams, colours, map name)
Keep the two files together when you copy saves around. Custom games (Melee, Free For All, Allied
Melee, Team Melee) can be saved and loaded; a custom save without its entry in sc64_custom.dat loads
with the map's default players.


Controls
--------
In a game (touch screen = the map):
   Tap                own unit, or nothing selected: select it.  With units selected: order (move,
                      attack, gather minerals/gas).  After a command button, the tap is its target.
   Double tap         select all units of that type on screen
   Drag               box select
   L + tap            forced order (also on the minimap: send units there)
   Tap the minimap    move the view there
   D-pad              scroll the map
   Circle Pad         move the game cursor
   X / Y / A / L      the command card's up / left / right / down buttons (shown on the upper screen;
                      L alone = the down button, e.g. a worker's Build Advanced)
   B                  back: leave a command sub-menu, cancel a target or a building placement
   A                  while a building's shadow is shown: place it there (or tap)
   L + R              build menu (all buildings / units); tap an icon, B to go back
   L + B              deselect
   L + SELECT         minimap on / off
   R                  select all units of the selected type on screen
   START              pause menu (tap a menu item, A select, B back; Load / Save is under Options)

Menus:
   A / B / D-pad as on the N64.  In the Single-Player window, tap a tab (Episode, Scenario, Load
   Saved) or a line of its list.  A during the start-up logos skips them.  SELECT on a menu screen
   quits to the Homebrew Launcher.
   Custom game setup: on the GameType row, D-left / D-right choose Melee, Free For All, Allied Melee
   or Team Melee; Y sets the number of allied computers / teams.


Tools (tools/, Python 3 with Pillow: pip install pillow)
-----
   python tools/make_all.py
       Makes hud.dat, portrait.dat and brief.dat from your StarCraft PC files; copy them to
       sdmc:/3ds/sc64/.  The portraits also need:  pip install imageio-ffmpeg
       The original StarCraft with Brood War is a free download from Battle.net and is all you need:
       only the original graphics are read, never the Remastered ones.
       The installed game is found by itself.  If not, you are asked for its folder; it can also be
       given:  python tools/make_all.py "D:/Games/StarCraft"
       Older retail versions work too, and so does the beta (its own console art, no briefing rooms).
   python tools/make_hud.py [hud.dat] [folder]            upper-screen console art + unit wireframes
   python tools/make_portraits.py [portrait.dat] [folder] animated unit portraits
   python tools/make_brief.py [brief.dat] [folder]        Protoss / Zerg briefing rooms
       The same, one file at a time.
   python tools/save_tool.py unlock sc64.fla
       Unlocks every mission of all six episodes in a save (the game must have saved once, i.e. been
       run to the main menu; a backup .bak is written).
   pcdata.py, casc.py and mpq.py find and read the PC game's files for these.


Notes
-----
- Create an empty file sdmc:/3ds/sc64/debug.txt to get a log (log.txt) for bug reports.
- The N64 two-player mode is not supported (single player only); Allied / Team Melee are the port's
  single-player versions with computer allies.
- Unofficial fan project, not affiliated with or endorsed by Blizzard Entertainment or Nintendo.
  StarCraft is a trademark of Blizzard Entertainment.
