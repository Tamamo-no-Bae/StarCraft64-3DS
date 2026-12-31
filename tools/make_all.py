"""Make all optional files for the 3DS port (hud.dat, portrait.dat, brief.dat) from the player's own StarCraft PC files.

usage: python tools/make_all.py [<StarCraft>]
  Without <StarCraft> the installed one is found, or asked for.  The files are written to the current folder: copy
  them to sdmc:/3ds/sc64/.
"""
import sys

import make_brief
import make_hud
import make_portraits
import pcdata


def main():
    if sys.argv[1:2] in (['-h'], ['--help']):
        raise SystemExit(__doc__)
    src = pcdata.open_source(sys.argv[1] if len(sys.argv) > 1 else None)
    bad = 0
    for tool, out in ((make_hud, 'hud.dat'), (make_brief, 'brief.dat'), (make_portraits, 'portrait.dat')):
        try:
            tool.make(out, src)
        except SystemExit as e:   # e.g. no ffmpeg, or the beta without briefing rooms: the others are still made
            print('%s not made: %s' % (out, e))
            bad = 1
    print('Copy the .dat files to sdmc:/3ds/sc64/ on the SD card.')
    return bad


if __name__ == '__main__':
    sys.exit(main())
