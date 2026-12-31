#!/bin/bash
# tools/monkey.sh <semente inicial> <quantos> <vblanks> : roda tudo em paralelo e mostra os erros
cd "$(dirname "$0")/.."; python3 tools/${M:-monkey}.py $1 $2 $3
for s in $(seq $1 $(($1+$2-1))); do bash tools/hrun.sh mk$s $3 ${E:-1500} > /tmp/mk$s.out 2>&1 & done; wait
for s in $(seq $1 $(($1+$2-1))); do echo "mk$s: $(head -1 /tmp/mk$s.out) $(grep -a -h -A1 "FATAL\|unhandled\|Segm" work/host/out_mk$s/log.txt | head -2 | cut -c1-150) | $(grep -a '^\[vb' work/host/out_mk$s/log.txt | tail -1 | cut -c1-40)"; done
