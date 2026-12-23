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
  -c "$DIR/tb710wcn.c" \
  -o "$OUT/tb710wcn.obj"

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
  /OUT:"$OUT/tb710wcn.sys" \
  "$OUT/tb710wcn.obj" \
  "$LIBDIR/ntoskrnl.lib"

cp "$DIR/tb710wcn.inf" "$OUT/tb710wcn.inf"
ls -la "$OUT/tb710wcn.sys" "$OUT/tb710wcn.inf"
llvm-objdump -p "$OUT/tb710wcn.sys" | grep -E "Machine|Subsystem|AddressOfEntryPoint|CheckSum|DLL Name|IoConnectInterruptEx|ZwQuerySystemInformation|KeInitializeDpc|MmMapIoSpaceEx|PsCreateSystemThread" -A 1
