#!/bin/bash
# tools/prof.sh <nome> [n]: resumo do perfilador (Git Bash)
cd "$(dirname "$0")/.."
W="$(pwd -W 2>/dev/null || pwd)"; W="$(wsl -d "${WSL_DISTRO:-KOS}" -- wslpath "$W" </dev/null | tr -d '\r')"   # raiz do projeto vista do WSL
MSYS_NO_PATHCONV=1 wsl -d "${WSL_DISTRO:-KOS}" -- bash -c "source /opt/toolchains/dc/kos/environ.sh >/dev/null 2>&1; sh-elf-nm -nC $W/test/$1.elf" </dev/null > test/$1.nm
python -X utf8 tools/prof.py test/$1.log test/$1.nm ${2:-45}
