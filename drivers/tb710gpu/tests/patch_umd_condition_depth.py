#!/usr/bin/env python3
"""Cap dxbc_spv::ir::ConditionPass recursion depth in adreno740_d3d11umd.dll (ARM64 + ARM64EC).

Fixes exponential O(2^N) shader compilation hangs (~144s/core, GPUProcessKill in Firefox
WebRender video playback) caused by MaxRecursionDepth=64 in ConditionPass::evaluateBoolExpression,
evaluateOp, and rewriteOp without memoization or short-circuiting.
"""
import hashlib
import os
import struct
import subprocess
import sys

# (rva, expected_insn_u32, patched_insn_u32, expected_disasm_substr, desc)
PATCH_PROFILES = {
    "v1.1.17": [
        # ARM64 native: ConditionPass::evaluateBoolExpression (MaxDepth 64 -> 6)
        (0x37C4E8, 0xF100FF9F, 0xF100179F, "cmp\tx28, #0x5",  "ARM64 evaluateBoolExpression depth > 5"),
        (0x37C8C0, 0x52800804, 0x528000C4, "mov\tw4, #0x6",   "ARM64 evaluateBoolExpression neg-op depth=6"),
        (0x37C904, 0xF100FD1F, 0xF100151F, "cmp\tx8, #0x5",   "ARM64 evaluateBoolExpression depth == 5"),
        (0x37CA30, 0x528007E4, 0x528000A4, "mov\tw4, #0x5",   "ARM64 evaluateBoolExpression implied-op depth=5"),
        # ARM64 native: ConditionPass::evaluateOp / rewriteOp (MaxDepth 64 -> 6)
        (0x37CEC4, 0xF101049F, 0xF1001C9F, "cmp\tx4, #0x7",   "ARM64 evaluateOp depth < 7"),
        (0x37D2C8, 0xF101029F, 0xF1001A9F, "cmp\tx20, #0x6",  "ARM64 rewriteOp depth > 6"),
        # ARM64EC mirror: ConditionPass::evaluateBoolExpression (MaxDepth 64 -> 6)
        (0x74A59C, 0xF100FD1F, 0xF100151F, "cmp\tx8, #0x5",   "ARM64EC evaluateBoolExpression depth > 5"),
        (0x74A98C, 0x52800804, 0x528000C4, "mov\tw4, #0x6",   "ARM64EC evaluateBoolExpression neg-op depth=6"),
        (0x74A9D0, 0xF100FD1F, 0xF100151F, "cmp\tx8, #0x5",   "ARM64EC evaluateBoolExpression depth == 5"),
        (0x74AAF8, 0x528007E4, 0x528000A4, "mov\tw4, #0x5",   "ARM64EC evaluateBoolExpression implied-op depth=5"),
        # ARM64EC mirror: ConditionPass::evaluateOp / rewriteOp (MaxDepth 64 -> 6)
        (0x74AF94, 0xF101049F, 0xF1001C9F, "cmp\tx4, #0x7",   "ARM64EC evaluateOp depth < 7"),
        (0x74B388, 0xF101029F, 0xF1001A9F, "cmp\tx20, #0x6",  "ARM64EC rewriteOp depth > 6"),
    ],
    "v1.8.1": [
        # ARM64 native: ConditionPass::evaluateBoolExpression (MaxDepth 64 -> 6)
        (0x37686C, 0xF100FF9F, 0xF100179F, "cmp\tx28, #0x5",  "ARM64 evaluateBoolExpression depth > 5"),
        (0x376C44, 0x52800804, 0x528000C4, "mov\tw4, #0x6",   "ARM64 evaluateBoolExpression neg-op depth=6"),
        (0x376C88, 0xF100FD1F, 0xF100151F, "cmp\tx8, #0x5",   "ARM64 evaluateBoolExpression depth == 5"),
        (0x376DB4, 0x528007E4, 0x528000A4, "mov\tw4, #0x5",   "ARM64 evaluateBoolExpression implied-op depth=5"),
        # ARM64 native: ConditionPass::evaluateOp / rewriteOp (MaxDepth 64 -> 6)
        (0x377248, 0xF101049F, 0xF1001C9F, "cmp\tx4, #0x7",   "ARM64 evaluateOp depth < 7"),
        (0x37764C, 0xF101029F, 0xF1001A9F, "cmp\tx20, #0x6",  "ARM64 rewriteOp depth > 6"),
        # ARM64EC mirror: ConditionPass::evaluateBoolExpression (MaxDepth 64 -> 6)
        (0x761194, 0xF100FD1F, 0xF100151F, "cmp\tx8, #0x5",   "ARM64EC evaluateBoolExpression depth > 5"),
        (0x761584, 0x52800804, 0x528000C4, "mov\tw4, #0x6",   "ARM64EC evaluateBoolExpression neg-op depth=6"),
        (0x7615C8, 0xF100FD1F, 0xF100151F, "cmp\tx8, #0x5",   "ARM64EC evaluateBoolExpression depth == 5"),
        (0x7616F0, 0x528007E4, 0x528000A4, "mov\tw4, #0x5",   "ARM64EC evaluateBoolExpression implied-op depth=5"),
        # ARM64EC mirror: ConditionPass::evaluateOp / rewriteOp (MaxDepth 64 -> 6)
        (0x761B8C, 0xF101049F, 0xF1001C9F, "cmp\tx4, #0x7",   "ARM64EC evaluateOp depth < 7"),
        (0x761F80, 0xF101029F, 0xF1001A9F, "cmp\tx20, #0x6",  "ARM64EC rewriteOp depth > 6"),
    ],
}


def detect_profile(buf: bytes) -> tuple[str, list]:
    for name, patches in PATCH_PROFILES.items():
        try:
            if all(struct.unpack_from("<I", buf, rva_to_file_offset(buf, rva))[0] == old
                   for rva, old, _, _, _ in patches):
                return name, patches
        except (ValueError, struct.error):
            continue
    raise AssertionError("Input DLL does not match any supported adreno740_d3d11umd.dll profile")


def rva_to_file_offset(buf: bytes, rva: int) -> int:
    pe_off = struct.unpack_from("<I", buf, 0x3C)[0]
    assert buf[pe_off:pe_off + 4] == b"PE\0\0", "Not a PE file"
    num_sec = struct.unpack_from("<H", buf, pe_off + 6)[0]
    opt_sz = struct.unpack_from("<H", buf, pe_off + 20)[0]
    sec_off = pe_off + 24 + opt_sz
    for i in range(num_sec):
        off = sec_off + i * 40
        vsize, vaddr, rsize, rptr = struct.unpack_from("<IIII", buf, off + 8)
        if vaddr <= rva < vaddr + max(vsize, rsize):
            return rptr + (rva - vaddr)
    raise ValueError(f"RVA 0x{rva:x} not in any PE section")


def pe_checksum(buf: bytes) -> int:
    pe_off = struct.unpack_from("<I", buf, 0x3C)[0]
    csum_off = pe_off + 24 + 64
    total = 0
    n = len(buf)
    for i in range(0, n - (n & 1), 2):
        if i == csum_off or i == csum_off + 2:
            continue
        total += buf[i] | (buf[i + 1] << 8)
        total = (total & 0xFFFF) + (total >> 16)
    if n & 1:
        total += buf[-1]
        total = (total & 0xFFFF) + (total >> 16)
    total = (total & 0xFFFF) + (total >> 16)
    return (total + n) & 0xFFFFFFFF


def patch_dll(src_path: str, dst_path: str) -> None:
    raw = bytearray(open(src_path, "rb").read())
    pe_off = struct.unpack_from("<I", raw, 0x3C)[0]
    opt_magic = struct.unpack_from("<H", raw, pe_off + 24)[0]
    assert opt_magic == 0x20B, f"Expected PE32+ (0x20b), got 0x{opt_magic:x}"
    image_base = struct.unpack_from("<Q", raw, pe_off + 24 + 24)[0]
    # Verify input is unsigned (Security Directory RVA/Size == 0)
    sec_dir_rva, sec_dir_sz = struct.unpack_from("<II", raw, pe_off + 24 + 144)
    assert sec_dir_rva == 0 and sec_dir_sz == 0, "Expected unsigned input DLL"

    profile_name, patches = detect_profile(raw)
    for rva, old_insn, new_insn, _, desc in patches:
        foff = rva_to_file_offset(raw, rva)
        cur = struct.unpack_from("<I", raw, foff)[0]
        assert cur == old_insn, f"{desc}: at RVA 0x{rva:x} (file 0x{foff:x}) got 0x{cur:08x}, expected 0x{old_insn:08x}"
        struct.pack_into("<I", raw, foff, new_insn)

    csum = pe_checksum(raw)
    struct.pack_into("<I", raw, pe_off + 24 + 64, csum)

    os.makedirs(os.path.dirname(os.path.abspath(dst_path)), exist_ok=True)
    with open(dst_path, "wb") as f:
        f.write(raw)

    # Self-check: disassemble every patched instruction via llvm-objdump
    for rva, _, new_insn, expected_sub, desc in patches:
        va = image_base + rva
        out = subprocess.check_output(
            ["llvm-objdump", "-d", f"--start-address={hex(va)}", f"--stop-address={hex(va + 4)}", dst_path],
            text=True,
        )
        assert expected_sub in out, f"Disasm mismatch for {desc}:\n{out}"
        assert f"{new_insn:08x}" in out, f"Encoding mismatch for {desc}:\n{out}"

    # Verify exact byte-diff count (12 instructions * 4 bytes + up to 4 checksum bytes)
    orig = open(src_path, "rb").read()
    changed = sum(1 for a, b in zip(orig, raw) if a != b)
    assert len(orig) == len(raw) and changed <= 12 * 4 + 4, f"Unexpected diff size: {changed}"
    print(f"[OK] Patched {len(patches)} sites ({profile_name}, {changed} bytes changed, checksum=0x{csum:08x})")
    print(f"[OK] {dst_path}: {len(raw):,} B sha256={hashlib.sha256(raw).hexdigest()}")


if __name__ == "__main__":
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    src = sys.argv[1] if len(sys.argv) > 1 else os.path.join(root, "pkg", "driver", "adreno740_d3d11umd.dll")
    dst = sys.argv[2] if len(sys.argv) > 2 else os.path.join(root, "out", "adreno740_d3d11umd.dll")
    patch_dll(src, dst)
