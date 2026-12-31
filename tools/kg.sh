#!/bin/bash
# procura no fonte do KOS (várias expressões): wsl -d KOS -- bash tools/kg.sh <regex> [regex...]
cd /opt/toolchains/dc/kos/kernel/arch/dreamcast; a=(); for e in "$@"; do a+=(-e "$e"); done
grep -rnE "${a[@]}" include/dc/pvr hardware/pvr | head -40
