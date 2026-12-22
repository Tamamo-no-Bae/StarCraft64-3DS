#!/bin/sh
# Build port3ds/sc64.3dsx (generated C must be current: python tools/rec.py gen)
ROOT=$(cd "$(dirname "$0")/.." && pwd)
sh "$ROOT/tools/dkp.sh" "$ROOT/port3ds" "make -j8 $*" 2>&1 | grep -E " error|undefined|multiple def|sc64.3dsx|Error" || true
ls -la "$ROOT/port3ds/sc64.3dsx" 2>/dev/null
