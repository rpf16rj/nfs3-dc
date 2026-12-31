#!/usr/bin/env bash
# tools/a2l.sh <elf> endereço... : símbolo de cada endereço do ELF
set +u; source /opt/toolchains/dc/kos/environ.sh; E="$1"; shift
for a in "$@"; do echo "$a $(sh-elf-addr2line -f -e "$E" 0x$a | head -1)"; done
