#!/usr/bin/env bash
# Prepara work/ a partir do disco do usuário (nada daqui pode ser publicado):
#   tools/generate.sh "/caminho/NFS3.cue"      USA, SLUS-00620, .cue + .bin de 2352 bytes por setor
set -euo pipefail
CUE="$(realpath "${1:?uso: tools/generate.sh <disco.cue>}")"
cd "$(dirname "$0")/.."
PY="${PYTHON:-$(command -v python3 || command -v python)}"
BASE=8a6c3efe5547a4f56eb2ff4ea6ceeab7dd9dd588        # nfs3-psp-recomp v0.1.1 (MIT)
[ -d upstream ] || git clone -q https://github.com/gutster95/nfs3-psp-recomp.git upstream
[ "$(git -C upstream rev-parse HEAD)" = "$BASE" ] || git -C upstream checkout -q "$BASE"
mkdir -p work/gen
export PYTHONPATH=upstream/src PYTHONUTF8=1
"$PY" -m nfs3psp extract "$CUE" --out work/disc | tail -1
"$PY" -m nfs3psp pack "$CUE" --out work/NFS3.PAK
"$PY" tools/translate.py
"$PY" tools/split_gen.py
