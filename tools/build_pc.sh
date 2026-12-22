#!/bin/sh
# Build the PC development host: build/pc/sc64.exe   (OPT=-O1 for faster builds)
set -e
cd "$(dirname "$0")/.."
OUT=${OUT:-build/pc}; mkdir -p $OUT
CC="python -m ziglang cc -target x86_64-windows-gnu"
CFLAGS="${OPT:--O2} -g -w -DREC_TRACE -Irt -Igen -fno-strict-aliasing -fwrapv ${EXTRA_CFLAGS}"
for o in $OUT/f_*.o; do [ -f "gen/$(basename $o .o).c" ] || rm -f "$o"; done
ls gen/f_*.c gen/ftable.c gen/hletable.c | xargs -P 12 -I{} sh -c 'o='$OUT'/$(basename {} .c).o; if [ ! -f $o ] || [ {} -nt $o ] || [ rt/rec.h -nt $o ]; then '"$CC $CFLAGS"' -c {} -o $o || exit 255; fi'
for f in rt/core.c rt/interp.c rt/os.c rt/input.c rt/game_patches.c rt/layout.c rt/gfx.c rt/audio.c rt/plat_win.c; do
  echo "$CC $CFLAGS -c $f -o $OUT/rt_$(basename $f .c).o"
done | xargs -P 8 -I{} sh -c '{}'
$CC -g -o $OUT/sc64.exe $OUT/*.o -lgdi32 -luser32 -lwinmm -ldbghelp
echo built $OUT/sc64.exe
