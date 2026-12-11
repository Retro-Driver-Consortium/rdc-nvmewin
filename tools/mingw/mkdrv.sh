#!/bin/bash
# mkdrv.sh <nt|9x|2k> OUT [extra cflags]: MinGW-w64 (i686) cross build of the
# RDC NVMe driver for Windows, as the 3.5 release was built.
#   nt  NT 3.1-4.0 nvmewin.sys
#   9x  Windows 9x NVMEWIN.MPD
#   2k  2000/XP x86 nvmewin.sys
# Needs gcc-mingw-w64-i686 (GCC 13, binutils 2.41) with its DDK headers, python3
# with pefile. NT and 9x keep no uninitialized section: NT 3.1's boot loader and
# the 9x loader do not clear one (NOBSS=1 keeps it, as the first 3.5 NT build
# of 2026-11-30 did). From the 3.5 source of 2026-11-30 this gives that NT
# file (NOBSS=1) and the 9x file byte for byte, and the 2k file's code except
# the order of two stores in memcpy's 8-byte loop.
set -e
T=$1; OUT=$(readlink -f "$2"); X=$3
H=$(cd "$(dirname "$0")" && pwd); R=$(cd "$H/../../src" && pwd)
SRC="nvmemain.c nvmecmd.c nvmecpl.c nvmesatl.c nvmeutil.c nvmevmd.c"
case $T in
  nt) DEF="-D_WIN32_WINNT=0x0400"; NAME=nvmewin-nt.sys; MARCH=-march=i486
      L="-Wl,--subsystem,native:3.50 -Wl,--major-os-version,4 -Wl,--minor-os-version,0 -Wl,--export-all-symbols -Wl,--section-alignment,0x1000"; CH=0x10e;;
  9x) DEF="-DNVMEWIN_W9X -D_WIN32_WINNT=0x0400"; NAME=nvmew9x.mpd; MARCH=-march=i486
      L="-Wl,--subsystem,native:4.00 -Wl,--major-os-version,4 -Wl,--minor-os-version,0 -Wl,--section-alignment,0x200 -Wl,--kill-at x.def"; CH=0x106;;
  2k) DEF="-D_WIN32_WINNT=0x0500"; NAME=nvmewin-2k.sys; MARCH=-march=i586; SRC="$SRC nvmepdo.c"
      L="-Wl,--subsystem,native:5.00 -Wl,--major-os-version,5 -Wl,--minor-os-version,0 -Wl,--export-all-symbols -Wl,--section-alignment,0x1000"; CH=0x122;;
  *) echo "usage: mkdrv.sh <nt|9x|2k> OUT [cflags]"; exit 1;;
esac
CC=i686-w64-mingw32-gcc
# the MinGW-w64 DDK headers: the ddk folder next to the C headers
DDK=$(dirname "$(echo '#include <ntdef.h>' | $CC -xc -E -M - | tr ' \\' '\n\n' | grep -m1 '/ntdef\.h$')")/ddk
CF="-O2 -ffreestanding -fno-builtin -mrtd $MARCH -fno-asynchronous-unwind-tables -fno-stack-protector $DEF $X"
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
for s in $SRC; do
  INC="-I$H/inc"; [ $s = nvmepdo.c ] && INC="-I$H/pdo $INC"
  $CC $CF $INC -I"$DDK" -I"$R" -c "$R/$s" -o "$W/${s%.c}.o"
done
$CC $CF -c "$H/nvcrt.c" -o "$W/zcrt.o"
if [ $T != 2k ] && [ -z "$NOBSS" ]; then
  for o in "$W"/*.o; do i686-w64-mingw32-objcopy --rename-section .bss=.data,alloc,load,contents,data "$o"; done
fi
i686-w64-mingw32-windres $(echo "$DEF $X" | tr " " "\n" | grep "^-D" | tr "\n" " ") -I"$R" -i "$R/nvmewin.rc" -o "$W/res.o"
cd "$W"
python3 "$H/mkimp.py" $(for s in $SRC; do echo ${s%.c}.o; done) zcrt.o > /dev/null
printf 'LIBRARY %s\nEXPORTS\n  DriverEntry@8\n' $NAME > x.def
$CC -shared -nostdlib -Wl,--entry,_DriverEntry@8 -Wl,--image-base,0x10000 -Wl,--file-alignment,0x200 \
  -Wl,--disable-dynamicbase -Wl,--no-insert-timestamp $L -s -o $NAME \
  $(for s in $SRC; do echo ${s%.c}.o; done) zcrt.o res.o -L. $(ls lib*.a | sed 's#lib\(.*\)\.a#-l\1#') 2>&1 \
  | grep -v "stdcall-fixup\|resolving _DriverEntry" || true
python3 - $NAME $CH <<'PY'
import pefile, sys
f, ch = sys.argv[1], int(sys.argv[2], 16)
p = pefile.PE(f); p.OPTIONAL_HEADER.DllCharacteristics = 0; p.FILE_HEADER.Characteristics = ch
d = p.write(); p.close(); open(f, 'wb').write(d)
p = pefile.PE(f); p.OPTIONAL_HEADER.CheckSum = p.generate_checksum(); d = p.write(); p.close(); open(f, 'wb').write(d)
PY
cp $NAME "$OUT"
