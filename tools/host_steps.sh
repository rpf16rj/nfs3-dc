#!/bin/bash
# roda a versão de PC com vários passos de tempo virtual: host_steps.sh <vblanks> <passo>...
cd "$(dirname "$0")/../work/host"; mkdir -p m; cd m; n=$1; shift
for s in "$@"; do mkdir -p $s; (STEP=$s timeout 45 ../nfs3host ../../NFS3.PAK $s $n 60 > $s.txt) & done; wait
for s in "$@"; do echo "== $s"; grep "^alive" $s.txt | tail -1; grep "XA stream\|mdec: .*mac" $s.txt | tail -2; grep "^trace" $s.txt | tail -1; grep "^.vb" $s.txt | tail -1; grep "^dma\|^dpcr" $s.txt; done
