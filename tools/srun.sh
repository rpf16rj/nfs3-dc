#!/bin/bash
# roda a versão de PC: tools/hrun.sh <roteiro> <vblanks> [a cada n quadros uma foto]   -> work/host/out_<roteiro>/
cd "$(dirname "$0")/../work/host"; mkdir -p san_$1 run_$1; cp ../../test/$1.txt run_$1/input.txt; cd run_$1
timeout 100 ../nfs3san ${PAK:-$HOME/NFS3.PAK} ../san_$1 $2 ${3:-100000} > ../san_$1/log.txt 2>&1; echo "saida $?"; tail -2 ../san_$1/log.txt
