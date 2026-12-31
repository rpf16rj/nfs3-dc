#!/usr/bin/env bash
# Compila e monta a CDI (dentro do WSL, na pasta de trabalho). BUILD_FLAGS="-D..."  CD_MB=700 enche o disco.
set -euo pipefail
set +u; source /opt/toolchains/dc/kos/environ.sh >/dev/null; set -u
cd "$(dirname "$0")/.."
CDI4DC="${CDI4DC:-$HOME/cdi4dc}"
FL="${BUILD_FLAGS:-}"
[ "$(cat build/.flags 2>/dev/null)" = "$FL" ] || { mkdir -p build; for f in core io bios gte pgxp gpu cdrom sio card cardfs mdec aica strdec movie dcsys main pvr plat_dc dc_menu; do rm -f build/$f.o; done; echo "$FL" > build/.flags; }
rm -f nfs3.elf
make -j16 EXTRA="$FL"
sh-elf-size nfs3.elf
sh-elf-objcopy -R .stack -O binary nfs3.elf nfs3.bin
mkdir -p cd
"$KOS_BASE/utils/scramble/scramble" nfs3.bin cd/1ST_READ.BIN
L=""; [ -f disc/iplogo.png ] && L="-l disc/iplogo.png"
MK="$KOS_BASE/utils/makeip/makeip"; [ -x "$MK" ] || MK=$(command -v makeip)
"$MK" -f -g "NEED FOR SPEED III" -c "COMMUNITY PORT" -n "DCNFS3" $L IP.BIN >/dev/null
[ -f disc/0GDTEX.PVR ] && cp -u disc/0GDTEX.PVR cd/
rm -f nfs3.iso; ls cd >/dev/null
bash tools/fill_cd.sh NFS3 IP.BIN cd nfs3.iso "${CD_MB:-0}"
"$CDI4DC" nfs3.iso nfs3.cdi | tail -1; ls -l nfs3.cdi
