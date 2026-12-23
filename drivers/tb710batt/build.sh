#!/usr/bin/env bash
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)"
LIBDIR="$DIR/../wdk-arm64/lib"
OUT="$DIR/out"
mkdir -p "$OUT"

clang \
  --target=aarch64-pc-windows-msvc \
  -std=c11 \
  -O2 \
  -Wall -Wextra -Werror \
  -ffreestanding \
  -fno-stack-protector \
  -fno-exceptions \
  -mno-outline-atomics \
  -mgeneral-regs-only \
  -c "$DIR/tb710batt.c" \
  -o "$OUT/tb710batt.obj"

lld-link \
  /DRIVER:WDM \
  /SUBSYSTEM:NATIVE,10.0 \
  /ENTRY:DriverEntry \
  /NODEFAULTLIB \
  /MACHINE:ARM64 \
  /DYNAMICBASE \
  /TSAWARE:NO \
  /RELEASE \
  /OPT:REF \
  /OPT:ICF \
  /OUT:"$OUT/tb710batt.sys" \
  "$OUT/tb710batt.obj" \
  "$LIBDIR/ntoskrnl.lib" \
  "$LIBDIR/battc.lib"

cp "$DIR/tb710batt.inf" "$OUT/tb710batt.inf"
cp "$DIR/install_batt.ps1" "$OUT/install_batt.ps1"
ls -la "$OUT/tb710batt.sys" "$OUT/tb710batt.inf"
llvm-objdump -p "$OUT/tb710batt.sys" | grep -E "Machine|Subsystem|AddressOfEntryPoint|CheckSum|DLL Name|BatteryClass|MmMapIo|PsCreateSystem|IoCreateDevice" -A 1
