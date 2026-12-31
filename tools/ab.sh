#!/bin/bash
# corrida medida + autoteste do GTE ao mesmo tempo; resumo curto   tools/ab.sh [flags extras]
cd "$(dirname "$0")/.."; cp test/dev.txt test/gte.txt
[ -n "$GTE" ] && (bash tools/go.sh gte "-DDC_LOG -DGTE_TEST $1" 30 "28" 1 "7:13" > test/go_gte.txt 2>&1; grep -i gte test/gte.log || cat test/go_gte.txt | tail -5) &
bash tools/go.sh dev "-DDC_LOG -DDC_PROF=1750 $1" ${T:-66} "${S:-50,56,60}" 0 "7:13" > test/go_dev.txt 2>&1
[ -f test/dev.log ] || { grep -v kos-cc test/go_dev.txt | tail; wait; exit 1; }
bash tools/prof.sh dev ${P:-30}; grep STAT test/dev.log | awk 'NR>17' | sed 's/trab 0 us //;s/ovl 0 //' | cut -c1-${C:-190}; wait
