# StarCraft 64 for 3DS

![StarCraft 64 for 3DS](port3ds/banner.png)

An unofficial homebrew port of **StarCraft 64** (Nintendo 64) to the Nintendo 3DS. It is a static recompilation: the
game's code is translated from MIPS to C and runs natively, on a runtime that replaces the N64's operating system,
graphics and audio hardware.

**You need your own StarCraft 64 (U) ROM.** There is no ROM, sound, map or in-game art in this repository or in the releases.

- The map is on the touch screen: tap to select and order, drag to box-select, tap the minimap to jump
- Status, resources and the command card, with 3DS button labels, are on the upper screen
- All six episodes, including Brood War (the game's Expansion Pak mode)
- Custom games: Melee, Free For All, and Allied / Team Melee with computer allies, which the N64 only had for two players
- Custom games can be saved and loaded, which the N64 did not allow

Made for and tested on the old 3DS. The New 3DS has not been tested. Single player only.

## Installing

1. Download `sc64.3dsx` from [Releases](../../releases) and copy it to `sdmc:/3ds/sc64/sc64.3dsx`.
2. Copy your ROM to `sdmc:/3ds/sc64/sc64.z64`: StarCraft 64 (U), 32 MB, big-endian `.z64`
   (SHA-1 `a36d91b5aac7bb95df0d7de5f9814f5270e25c2b`).
3. Start it from the Homebrew Launcher.

`SC64_3DS_<date>.zip` in the same release also has the readme and the player tools. With those and your own StarCraft
PC files you can add console art and unit wireframes to the upper screen (`hud.dat`), animated unit portraits
(`portrait.dat`) and Protoss / Zerg briefing rooms (`brief.dat`). All optional: run `python tools/make_all.py` and copy
the three files to `sdmc:/3ds/sc64/`. It finds the installed game, or asks for its folder.

The original StarCraft with Brood War is a free download from Battle.net and is all you need. Only the original graphics
are used, not the Remastered ones. Older versions work too.

## Controls

| In a game | |
|---|---|
| Tap | select an own unit; with units selected, order them (move, attack, gather) |
| Double tap | select all units of that type on screen |
| Drag | box select |
| L + tap | force an order, also on the minimap |
| D-pad / Circle Pad | scroll the map / move the cursor |
| X, Y, A, L | the command card, as labelled on the upper screen (L pressed alone) |
| B | back / cancel |
| L + R | build menu |
| L + B | deselect |
| R | select all units of the selected type |
| START | pause menu (saving is under Options) |

SELECT on a menu screen quits. The full list, and how saves work, is in [`port3ds/README.txt`](port3ds/README.txt).

## Building

Put your ROM at `orig/sc64.z64`, then:

```
python tools/rec.py gen      # translate the game code from your ROM into gen/
sh tools/build_3ds.sh        # Windows: port3ds/sc64.3dsx, with devkitPro in C:\devkitPro
make -C port3ds              # Linux / macOS, with devkitARM and libctru
```

A PC test host builds with `python -m pip install ziglang` and `sh tools/build_pc.sh`; its test switches are listed at
the top of `rt/plat_win.c`.

| Path | What |
|---|---|
| `rt/` | the runtime: N64 OS replacement, display-list renderer, two-screen layout, controls, game-function replacements |
| `tools/` | the recompiler (`rec.py`, `config.py`), player tools, test and debug tools |
| `port3ds/` | 3DS makefile, icon, player readme |
| `FINDINGS.md` | research notes: how the game works, every fix and why |

## Bugs

Create an empty file `sdmc:/3ds/sc64/debug.txt`, reproduce the problem, and attach `log.txt` from the same folder to an
[issue](../../issues).

## Credits

- Tamamo-no-Bae: for creating the port alongside Claude. Most of the code was written by Claude (an LLM), and tested
  on real hardware by Tamamo-no-Bae.
- Banner lettering: the [Starcraft font](https://www.dafont.com/starcraft.font) from dafont.com.

StarCraft is a trademark of Blizzard Entertainment. This is an unofficial fan project, not affiliated with or endorsed
by Blizzard or Nintendo. The port's own code is under the [MIT license](LICENSE).
