#!/bin/bash
# art/openmenu.png -> disc/0GDTEX.PVR (256x256 RGB565 twiddled, com GBIX). Rodar no WSL.
cd "$(dirname "$0")/.."; /opt/toolchains/dc/kos/utils/pvrtex/pvrtex -i art/openmenu.png -o /tmp/n3.pvr -f RGB565 >/dev/null || exit 1
{ [ "$(head -c4 /tmp/n3.pvr)" = GBIX ] || printf 'GBIX\x08\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00'; cat /tmp/n3.pvr; } > disc/0GDTEX.PVR; ls -l disc
