#!/bin/bash
# compila e roda no Flycast: tools/go.sh <nome> "<flags>" <segundos> "<fotos>" [slot]   (Git Bash)
cd "$(dirname "$0")/.."; N=$1
rm -f test/$N.log
F="$2"; case "$F" in *DC_FLAGS*|*MENU*) ;; *) F="$F -DDC_FLAGS=512";; esac   # sem o menu inicial
W="$(pwd -W 2>/dev/null || pwd)"; W="$(wsl -d "${WSL_DISTRO:-KOS}" -- wslpath "$W" </dev/null | tr -d '\r')"   # raiz do projeto vista do WSL
MSYS_NO_PATHCONV=1 wsl -d "${WSL_DISTRO:-KOS}" -- bash "$W"/tools/wsl_build.sh $N "$F" </dev/null || exit 1
rm -f test/${N}_*.png; powershell -ExecutionPolicy Bypass -File tools/run_flycast.ps1 -Name $N -Slot ${5:-0} -Seconds $3 -Keys "${6:-}" -Shots "$4"
python -X utf8 tools/shots.py $N 480 3
cp test/_f.png test/_$N.png
