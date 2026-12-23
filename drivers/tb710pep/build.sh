#!/usr/bin/env bash
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)"
LIBDIR="$DIR/../wdk-arm64/lib"
OUT="$DIR/out"
mkdir -p "$OUT"

# Host self-check on pure PEP logic first
cc -std=c11 -O2 -Wall -Wextra -Werror "$DIR/test_pep_math.c" -o "$OUT/test_pep_math"
"$OUT/test_pep_math"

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
  -c "$DIR/tb710pep.c" \
  -o "$OUT/tb710pep.obj"

lld-link \
  /DRIVER \
  /SUBSYSTEM:NATIVE,10.0 \
  /ENTRY:DriverEntry \
  /NODEFAULTLIB \
  /MACHINE:ARM64 \
  /DYNAMICBASE \
  /TSAWARE:NO \
  /RELEASE \
  /OPT:REF \
  /OPT:ICF \
  /OUT:"$OUT/tb710pep.sys" \
  "$OUT/tb710pep.obj" \
  "$LIBDIR/ntoskrnl.lib"

cp "$DIR/install_pep.ps1" "$OUT/install_pep.ps1"

# Build tiny native ARM64 foreground-switch LaunchBoost helper (zero idle CPU)
MINGW_CLANG="$DIR/../mesa-build/llvm-mingw-20261117-ucrt-ubuntu-22.04-x86_64/bin/aarch64-w64-mingw32-clang"
if [ -x "$MINGW_CLANG" ]; then
  "$MINGW_CLANG" -std=c11 -O2 -Wall -Wextra -Werror -mwindows -municode -s \
    "$DIR/tb710boost.c" -o "$OUT/tb710boost.exe" -luser32 -lkernel32
fi

ls -la "$OUT/tb710pep.sys" "$OUT/tb710boost.exe"
llvm-objdump -p "$OUT/tb710pep.sys" | sed -n '/The Import Tables/,$p'
