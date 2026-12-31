#!/bin/bash
# versão de PC para diagnóstico (WSL): tools/host_build.sh  -> work/host/nfs3host
cd "$(dirname "$0")/.."; R=$PWD; B=/tmp/n3san; W=; [ -n "$1" ] && W="-DWATCH=0x$1"; mkdir -p $B work/host
F="-DHOST $HF $W -O1 -g -fsanitize=alignment,bounds -fsanitize-recover=all -fno-pie -fno-strict-aliasing -fwrapv -w -I$R/src -I$R/work/gen"
for p in work/gen/*.c; do f=g_$(basename $p .c); [ $B/$f.o -nt $p ] || gcc $F -c $p -o $B/$f.o & done; wait
for f in core io bios gte gpu raster cdrom sio card cardfs mdec spu main; do gcc $F -c src/$f.c -o $B/$f.o & done; gcc $F -c src/host/host.c -o $B/host.o; wait
gcc -fsanitize=alignment,bounds -rdynamic -no-pie $B/*.o -lm -o work/host/nfs3san && echo ok
