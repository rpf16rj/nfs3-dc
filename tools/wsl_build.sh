#!/usr/bin/env bash
# wsl -d KOS -- bash /mnt/c/.../tools/wsl_build.sh <nome> ["flags -D"]   -> test/<nome>.cdi e .elf
set -euo pipefail
SRC="$(cd "$(dirname "$0")/.." && pwd)"; NAME="${1:-dev}"; W="$HOME/n3_$NAME"
mkdir -p "$W/cd" "$SRC/test" "$W/disc"; cd "$SRC"
rsync -rc --delete src tools "$W/"; [ -d disc ] && rsync -rc disc "$W/"
rsync -rc --delete work/gen/ "$W/generated/"; cp Makefile "$W/"
[ -f "$HOME/NFS3.PAK" ] || cp work/NFS3.PAK "$HOME/NFS3.PAK"
[ -f "$W/cd/NFS3.PAK" ] || ln "$HOME/NFS3.PAK" "$W/cd/NFS3.PAK"
if [ -f "test/$NAME.txt" ]; then cp "test/$NAME.txt" "$W/cd/input.txt"; else rm -f "$W/cd/input.txt"; fi
cd "$W"
BUILD_FLAGS="${2:-}" bash tools/build.sh > build.log 2>&1 || { grep -E "error:|undefined ref|Error [0-9]|overflow" build.log | head -40; tail -5 build.log; exit 1; }
grep -A1 "text" build.log | tail -2; tail -1 build.log
cp nfs3.cdi "$SRC/test/$NAME.cdi"; cp nfs3.elf "$SRC/test/$NAME.elf"
