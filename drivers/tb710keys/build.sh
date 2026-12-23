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
  -c "$DIR/tb710keys.c" \
  -o "$OUT/tb710keys.obj"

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
  /OUT:"$OUT/tb710keys.sys" \
  "$OUT/tb710keys.obj" \
  "$LIBDIR/ntoskrnl.lib" \
  "$LIBDIR/hidclass.lib"

cp "$DIR/tb710keys.inf" "$OUT/tb710keys.inf"
cp "$DIR/install_keys.ps1" "$OUT/install_keys.ps1"
ls -la "$OUT/tb710keys.sys" "$OUT/tb710keys.inf"
llvm-objdump -p "$OUT/tb710keys.sys" | grep -E "Machine|Subsystem|AddressOfEntryPoint|CheckSum|DLL Name|HidRegister|MmMapIo|KeAcquire|IofComplete|PoCallDriver" -A 1
