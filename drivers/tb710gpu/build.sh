#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
WDK="${WDK_ROOT:-/run/media/asus/Work/PadProGT/work/woa-drivers/wdk-26100/c}"
VER="$(ls "$WDK/Include" | head -n 1)"
CC="${WIN_CC:-clang}"
LLD="${WIN_LLD:-lld-link}"
SRC="$ROOT/src"
OUT="${1:-$ROOT/out}"

mkdir -p "$OUT"
rm -f "$OUT"/*.obj "$OUT/Adreno750.sys"

CFLAGS=(
  --target=aarch64-pc-windows-msvc
  -fms-extensions -fms-compatibility -fms-compatibility-version=19.38
  -D_ARM64_ -DARM64 -D_WIN64 -D_KERNEL_MODE -DNTDDI_VERSION=0x0A00000F
  -DPOOL_ZERO_DOWN_LEVEL_SUPPORT=1
  -ffreestanding -fno-builtin -fno-stack-protector -mno-stack-arg-probe
  -O2 -Wall -Wextra -Wno-unknown-pragmas -Wno-microsoft-anon-tag -Wno-pragma-pack
  -Wno-missing-field-initializers -Wno-unused-parameter -Wno-ignored-attributes
  -Wno-incompatible-pointer-types-discards-qualifiers
  -I"$SRC"
  -I"$ROOT"
  -ivfsoverlay "$WDK/../vfs.json"
  -isystem "$WDK/Include/$VER/km"
  -isystem "$WDK/Include/$VER/shared"
  -isystem "$WDK/Include/$VER/km/crt"
)

for f in a740_sched.c ddi.c disp.c eng.c hw.c log.c msm.c; do
  echo "[CC] $f"
  "$CC" "${CFLAGS[@]}" -c "$SRC/$f" -o "$OUT/${f%.c}.obj"
done
echo "[AS] smc_arm64.S"
"$CC" --target=aarch64-pc-windows-msvc -c "$SRC/smc_arm64.S" -o "$OUT/smc_arm64.obj"

echo "[LD] Adreno750.sys"
"$LLD" /NOLOGO /DRIVER /SUBSYSTEM:NATIVE,10.00 /OSVERSION:10.0 \
  /BASE:0x1C0000000 /DYNAMICBASE /HIGHENTROPYVA /FIXED:NO /NXCOMPAT \
  /TSAWARE:NO /INTEGRITYCHECK /INCREMENTAL:NO /MERGE:.rdata=.text \
  /ENTRY:GsDriverEntry \
  /OUT:"$OUT/Adreno750.sys" \
  "$OUT"/*.obj \
  "$WDK/Lib/$VER/km/ARM64/ntoskrnl.lib" \
  "$WDK/Lib/$VER/km/ARM64/hal.lib" \
  "$WDK/Lib/$VER/km/ARM64/displib.lib" \
  "$WDK/Lib/$VER/km/ARM64/libcntpr.lib" \
  "$WDK/Lib/$VER/km/ARM64/bufferoverflowfastfailk.lib"

python3 - "$OUT/Adreno750.sys" << 'PY'
import sys, struct, hashlib
p = sys.argv[1]
d = open(p, "rb").read()
pe = struct.unpack_from("<I", d, 0x3c)[0]
mach = struct.unpack_from("<H", d, pe+4)[0]
sub = struct.unpack_from("<H", d, pe+24+68)[0]
dllc = struct.unpack_from("<H", d, pe+24+70)[0]
print(f"[OK] {p}: {len(d):,} B | mach=0x{mach:04x} sub={sub} dllc=0x{dllc:04x} | sha256={hashlib.sha256(d).hexdigest()}")
assert mach == 0xaa64 and sub == 1 and dllc == 0x01e0
PY
