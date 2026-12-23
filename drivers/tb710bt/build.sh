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
  -c "$DIR/tb710bt.c" \
  -o "$OUT/tb710bt.obj"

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
  /OUT:"$OUT/tb710bt.sys" \
  "$OUT/tb710bt.obj" \
  "$LIBDIR/ntoskrnl.lib"

cp "$DIR/tb710bt.inf" "$OUT/tb710bt.inf"
ls -la "$OUT/tb710bt.sys" "$OUT/tb710bt.inf"
llvm-objdump -p "$OUT/tb710bt.sys" | grep -E "Machine|Subsystem|AddressOfEntryPoint|CheckSum|SizeOfImage|DLL Name|MmMapIoSpaceEx|PsCreateSystemThread|ZwCreateFile|ZwReadFile|IoConnectInterrupt" -A 1
