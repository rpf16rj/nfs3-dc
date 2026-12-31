#!/bin/bash
# host_watch.sh <passo> <end. PS1 hex sem 0x80> <vblanks> : quem grava nesse endereço
cd "$(dirname "$0")/../work/host/m"; which gdb || exit 1
STEP=$1 timeout 50 gdb -q -batch -ex "break game_main" -ex run -ex "watch *(unsigned*)((char*)&g_ram+0x$2)" -ex "commands
silent
bt 8
printf \"val %08x\\n\", *(unsigned*)((char*)&g_ram+0x$2)
cont
end" -ex cont --args ../nfs3host ../../NFS3.PAK $1 $3 1000 2>&1 | grep -v "^\[\|^io \|^BIOS" | grep -B9 "^val" | tail -60
