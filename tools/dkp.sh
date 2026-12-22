#!/bin/sh
# Run a command inside devkitPro's msys2 (D:\devkitPro) in a given directory:  dkp.sh <dir> <command...>
# (msys2's login shell drops the caller's environment, so dir/command are passed as arguments.)
dir="$1"; shift
MSYSTEM=MSYS /c/devkitPro/msys2/usr/bin/bash.exe -lc '
source /etc/profile.d/devkit-env.sh
export PATH="/opt/devkitpro/devkitARM/bin:/opt/devkitpro/tools/bin:$PATH"
cd "$1" && eval "$2"' dkp "$dir" "$*"
