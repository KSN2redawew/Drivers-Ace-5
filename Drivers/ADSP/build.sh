#!/usr/bin/env bash
set -euo pipefail
ROOT="/mnt/c/Users/KSN/.gemini/antigravity/scratch/ace5_adsp"
WDK="/mnt/k/Program Files/Windows Kits/10"
VER="10.0.26100.0"
mkdir -p "$ROOT/out"

clang --target=aarch64-pc-windows-msvc \
  -fms-extensions -fms-compatibility -fms-compatibility-version=19.38 \
  -D_ARM64_ -DARM64 -D_WIN64 -D_KERNEL_MODE -DNTDDI_VERSION=0x0A00000F \
  -DPOOL_ZERO_DOWN_LEVEL_SUPPORT=1 \
  -ffreestanding -fno-builtin -fno-stack-protector -mno-stack-arg-probe \
  -O2 -Wall -Wextra -Wno-unknown-pragmas -Wno-microsoft-anon-tag -Wno-pragma-pack \
  -Wno-missing-field-initializers -Wno-unused-parameter -Wno-ignored-attributes \
  -isystem "$WDK/Include/$VER/km" \
  -isystem "$WDK/Include/$VER/shared" \
  -isystem "$WDK/Include/$VER/km/crt" \
  -c "$ROOT/ace5adsp.c" -o "$ROOT/out/ace5adsp.obj"

lld-link /NOLOGO /DRIVER:WDM /SUBSYSTEM:NATIVE,10.00 /OSVERSION:10.0 \
  /MACHINE:ARM64 /DYNAMICBASE /TSAWARE:NO /INTEGRITYCHECK /ENTRY:DriverEntry \
  /OUT:"$ROOT/out/ace5adsp.sys" \
  "$ROOT/out/ace5adsp.obj" \
  "$WDK/Lib/$VER/km/ARM64/ntoskrnl.lib"

ls -la "$ROOT/out/ace5adsp.sys"
