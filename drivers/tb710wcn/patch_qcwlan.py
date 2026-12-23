#!/usr/bin/env python3
"""
Surgical ARM64 binary patcher for Qualcomm FastConnect 7800 (qcwlanhmt8380.sys v1.0.4478.2200)
for Lenovo Xiaoxin Pad Pro GT (TB710FU / SM8650) Zero-ITS GICv3-MBI mode.

Patches:
  1. PAGE 0x439ef0 & 0x439f94 (EvtDevicePrepareHardware):
       - Force MessageCount = 16 (w23 = 16) when PCI gives a Line-based INTx resource.
       - Jump over the WdfInterruptCreate loop directly to 0x43a600 (marks interrupts OK,
         sets devCtx+0x92c0 = 16, devCtx+0x2e8 = 0x100000001, returns STATUS_SUCCESS).
  2. .text 0x1ec0b8..0x1ec0c0 (hif_msi_get_address) & 0x1ec38c..0x1ec390 (hif_msi_manager_init):
       - Keep calling 0x1b3098 so the PCI config space cache at 0x399820 is populated.
       - Force msi_addr_lo = 0x17110040, msi_addr_hi = 0 (SM8650 GICv3 MBI frame).
       - Force msi_base_data = 800 (0x320 -> GIC SPIs 800..815, bound by tb710wcn.sys).
  3. .text 0x1b367c (hif_pci_start), 0x1b3c18 (hif_pci_stop), 0x1b36cc/0x1b3794 (start error)
     + fothk 0x2eb400..0x2eb490:
       - Publish live (pAdapter, hif_sc) into unused .data BSS slot at RVA 0x42c800
         with magic 0x37315442 ("TB71") and clear it on stop/error so tb710wcn.sys
         can dispatch SPIs 800..815 into wlan_pci_schedule_msg_dpc / direct DP DPC.
  4. Strip original Authenticode signature, clear FORCE_INTEGRITY if set, and recalculate PE checksum.
"""
import hashlib
import os
import shutil
import struct
import subprocess
import sys

ORIG_DIR = "work/woa-drivers/wcn7850/orig/hmt"
OUT_DIR = "work/woa-drivers/wcn7850/out/qcwlan"
SYS_NAME = "qcwlanhmt8380.sys"

EXPECTED_SHA256_PREFIX = ""  # checked by expected original instructions below

def parse_sections(buf):
    pe_off = struct.unpack_from("<I", buf, 0x3C)[0]
    assert buf[pe_off:pe_off+4] == b"PE\x00\x00"
    nsec = struct.unpack_from("<H", buf, pe_off + 6)[0]
    opt_sz = struct.unpack_from("<H", buf, pe_off + 20)[0]
    sec_off = pe_off + 24 + opt_sz
    secs = []
    for i in range(nsec):
        s = sec_off + i * 40
        name = buf[s:s+8].rstrip(b"\x00").decode("ascii", "replace")
        vsz, vaddr, rsz, rptr, _, _, _, _, ch = struct.unpack_from("<IIIIIIHHI", buf, s + 8)
        secs.append((name, vaddr, vsz, rptr, rsz, ch))
    return pe_off, secs

def rva_to_off(secs, rva):
    for name, vaddr, vsz, rptr, rsz, ch in secs:
        if vaddr <= rva < vaddr + rsz:
            return rptr + (rva - vaddr)
    raise ValueError(f"RVA {rva:#x} not mapped in raw sections")

def enc_b(pc, target, link=False):
    delta = target - pc
    assert delta % 4 == 0
    imm26 = delta >> 2
    assert -(1 << 25) <= imm26 < (1 << 25)
    op = 0x94000000 if link else 0x14000000
    return op | (imm26 & 0x03FFFFFF)

def enc_adrp(pc, target_page, rd):
    assert (target_page & 0xFFF) == 0
    delta_pages = (target_page - (pc & ~0xFFF)) >> 12
    assert -(1 << 20) <= delta_pages < (1 << 20)
    u = delta_pages & 0x1FFFFF
    immlo = u & 3
    immhi = (u >> 2) & 0x7FFFF
    return 0x90000000 | (immlo << 29) | (immhi << 5) | (rd & 31)

def enc_add_imm(rd, rn, imm12):
    assert 0 <= imm12 < 4096
    return 0x91000000 | (imm12 << 10) | ((rn & 31) << 5) | (rd & 31)

def enc_movz_w(rd, imm16, hw=0):
    return 0x52800000 | ((hw & 3) << 21) | ((imm16 & 0xFFFF) << 5) | (rd & 31)

def enc_movk_w(rd, imm16, hw=0):
    return 0x72800000 | ((hw & 3) << 21) | ((imm16 & 0xFFFF) << 5) | (rd & 31)

def enc_str_x(rt, rn, off):
    assert off % 8 == 0 and 0 <= off < 32768
    return 0xF9000000 | ((off // 8) << 10) | ((rn & 31) << 5) | (rt & 31)

def enc_str_w(rt, rn, off):
    assert off % 4 == 0 and 0 <= off < 16384
    return 0xB9000000 | ((off // 4) << 10) | ((rn & 31) << 5) | (rt & 31)

def enc_ldr_w(rt, rn, off):
    assert off % 4 == 0 and 0 <= off < 16384
    return 0xB9400000 | ((off // 4) << 10) | ((rn & 31) << 5) | (rt & 31)

def enc_stp_x(rt, rt2, rn, off):
    assert off % 8 == 0 and -512 <= off < 512
    imm7 = (off // 8) & 0x7F
    return 0xA9000000 | (imm7 << 15) | ((rt2 & 31) << 10) | ((rn & 31) << 5) | (rt & 31)

def enc_stp_w(rt, rt2, rn, off):
    assert off % 4 == 0 and -256 <= off < 256
    imm7 = (off // 4) & 0x7F
    return 0x29000000 | (imm7 << 15) | ((rt2 & 31) << 10) | ((rn & 31) << 5) | (rt & 31)

def patch_u32(buf, secs, rva, expected, new_val, desc):
    off = rva_to_off(secs, rva)
    cur = struct.unpack_from("<I", buf, off)[0]
    if expected is not None and cur != expected:
        raise RuntimeError(
            f"Mismatch at RVA {rva:#x} ({desc}): got {cur:#010x}, expected {expected:#010x}"
        )
    struct.pack_into("<I", buf, off, new_val)
    print(f"  [PATCH] {rva:#010x} (file {off:#08x}): {cur:#010x} -> {new_val:#010x}  ({desc})")

def pe_checksum(data, checksum_off):
    # Standard Windows ImageHlp CheckSumMappedFile algorithm
    s = 0
    n = len(data)
    # Pad odd length with 0 for summing
    mv = memoryview(data)
    for i in range(0, n - (n & 1), 2):
        if i == checksum_off or i == checksum_off + 2:
            continue
        w = data[i] | (data[i + 1] << 8)
        s += w
        s = (s & 0xFFFF) + (s >> 16)
    if n & 1:
        s += data[-1]
        s = (s & 0xFFFF) + (s >> 16)
    s = (s & 0xFFFF) + (s >> 16)
    return (s + n) & 0xFFFFFFFF

def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    # Copy all driver files from ORIG_DIR except .cat and .sys (we write patched .sys; .cat regenerated on Windows)
    copied = 0
    for fn in sorted(os.listdir(ORIG_DIR)):
        if fn.lower() in (SYS_NAME.lower(), "qcwlanhmt8380.cat"):
            continue
        src = os.path.join(ORIG_DIR, fn)
        dst = os.path.join(OUT_DIR, fn)
        if os.path.isfile(src):
            shutil.copy2(src, dst)
            copied += 1
    print(f"Copied {copied} supporting INF/firmware files to {OUT_DIR}")

    orig_path = os.path.join(ORIG_DIR, SYS_NAME)
    buf = bytearray(open(orig_path, "rb").read())
    pe_off, secs = parse_sections(buf)

    # Check OptionalHeader (PE32+ magic 0x20B)
    opt_off = pe_off + 24
    opt_magic = struct.unpack_from("<H", buf, opt_off)[0]
    assert opt_magic == 0x20B, f"Unexpected PE optional magic {opt_magic:#x}"
    checksum_off = opt_off + 64
    dll_char_off = opt_off + 70
    sec_dir_off = opt_off + 112 + 4 * 8  # IMAGE_DIRECTORY_ENTRY_SECURITY

    orig_csum = struct.unpack_from("<I", buf, checksum_off)[0]
    dll_char = struct.unpack_from("<H", buf, dll_char_off)[0]
    cert_rva, cert_sz = struct.unpack_from("<II", buf, sec_dir_off)
    print(f"Orig PE: size={len(buf)}, CheckSum={orig_csum:#x}, DllChar={dll_char:#x}, Cert=({cert_rva:#x}, {cert_sz:#x})")

    # Strip trailing Authenticode signature cleanly if it sits at EOF
    if cert_rva and cert_sz:
        if cert_rva + cert_sz == len(buf):
            del buf[cert_rva:]
            print(f"Stripped trailing Authenticode blob ({cert_sz} bytes), new size={len(buf)}")
        struct.pack_into("<II", buf, sec_dir_off, 0, 0)

    # Clear IMAGE_DLLCHARACTERISTICS_FORCE_INTEGRITY (0x0080) if set
    if dll_char & 0x0080:
        dll_char &= ~0x0080
        struct.pack_into("<H", buf, dll_char_off, dll_char)
        print(f"Cleared FORCE_INTEGRITY -> DllChar={dll_char:#x}")

    print("\nApplying surgical ARM64 patches:")

    # --- Patch 1: EvtDevicePrepareHardware (PAGE) ---
    # 1a) If an Interrupt resource IS present: force MessageCount=16 & skip WdfInterruptCreate loop
    patch_u32(buf, secs, 0x439ef0, 0x79400ef7, enc_movz_w(23, 16), "PrepareHardware: force MessageCount=16")
    patch_u32(buf, secs, 0x439f94, 0x34003377, enc_b(0x439f94, 0x43a600, link=False),
              "PrepareHardware: bypass WdfInterruptCreate loop")

    # 1b) If NO Interrupt resource is present (WCN7850 IntPin=0 + MSISupported=0 -> ZERO Code 12!):
    #     At 0x43a664 (w21 == 0, BAR0 already mapped): call tb_hook_noirq(x19=devCtx, [sp+0xf0])
    #     instead of setting devCtx+0xbdc=1 and calling WlanSaveNewMSIRequirement!
    HOOK_NOIRQ = 0x2eb4a0
    patch_u32(buf, secs, 0x43a664, 0x52800028, 0xAA1303E0, "PrepareHardware no-IRQ: mov x0, x19 (devCtx)")
    patch_u32(buf, secs, 0x43a668, 0xAA1303E0, 0xF9407BE1, "PrepareHardware no-IRQ: ldr x1, [sp, #0xf0]")
    patch_u32(buf, secs, 0x43a66c, 0xB90BDE68, enc_b(0x43a66c, HOOK_NOIRQ, link=True),
              "PrepareHardware no-IRQ: bl tb_hook_noirq")
    patch_u32(buf, secs, 0x43a670, 0x97EFF3BC, 0xD503201F, "PrepareHardware no-IRQ: nop (skip WlanSaveNewMSIRequirement)")

    # --- Patch 2: Force GICv3 MBI address 0x17110040 and base data 800 (0x320) ---
    # hif_msi_get_address: keep `bl 0x1b3098` at 0x1ec0b4, then overwrite 0x1ec0b8..0x1ec0c0:
    patch_u32(buf, secs, 0x1ec0b8, 0x35000060, enc_movz_w(9, 0x0040, 0), "hif_msi_get_address: movz w9, #0x0040")
    patch_u32(buf, secs, 0x1ec0bc, 0x294123e9, enc_movk_w(9, 0x1711, 1), "hif_msi_get_address: movk w9, #0x1711<<16")
    patch_u32(buf, secs, 0x1ec0c0, 0x2906a2a9, enc_stp_w(9, 31, 21, 0x34), "hif_msi_get_address: stp w9, wzr, [x21, #0x34]")

    # hif_msi_manager_init: keep `bl 0x1b3098` at 0x1ec388, then overwrite 0x1ec38c..0x1ec390:
    patch_u32(buf, secs, 0x1ec38c, 0x35000040, enc_movz_w(19, 800, 0), "hif_msi_manager_init: mov w19, #800 (SPI 800)")
    patch_u32(buf, secs, 0x1ec390, 0x794013f3, 0xD503201F, "hif_msi_manager_init: nop")

    # --- Patch 3: Export live (pAdapter, hif_sc) to unused .data BSS RVA 0x42c800 ---
    # Trampolines placed in unused executable section `fothk` at RVA 0x2eb400..0x2eb490
    EXPORT_PAGE = 0x42c000
    EXPORT_OFF  = 0x800
    HOOK_START  = 0x2eb400
    HOOK_STOP   = 0x2eb440
    HOOK_ERR    = 0x2eb470

    # Verify fothk 0x2eb400..0x2eb4c0 is all zeros
    fothk_off = rva_to_off(secs, HOOK_START)
    assert all(b == 0 for b in buf[fothk_off:fothk_off + 0xC0]), "fothk target region is not empty!"

    # 3a) tb_hook_start at 0x2eb400 (called from hif_pci_start 0x1b367c):
    #     On entry: x8 = [x20 + 0x9e0], x20 = hif_sc.
    #     Performs original `ldr x19, [x8]`, stores pAdapter(x19), hif_sc(x20), increments Seq, sets Magic="TB71"
    start_stub = [
        0xF9400113,                             # ldr  x19, [x8]         (original insn)
        enc_adrp(HOOK_START + 4, EXPORT_PAGE, 9),
        enc_add_imm(9, 9, EXPORT_OFF),          # x9 = &g_tb710_export (0x42c800)
        enc_str_x(19, 9, 0x08),                 # [x9+0x08] = pAdapter
        enc_str_x(20, 9, 0x10),                 # [x9+0x10] = hif_sc
        enc_ldr_w(10, 9, 0x04),                 # w10 = Seq
        0x1100054A,                             # add w10, w10, #1
        enc_str_w(10, 9, 0x04),                 # Seq = w10
        0xD5033ABF,                             # dmb ishst
        enc_movz_w(10, 0x5442, 0),              # 'TB'
        enc_movk_w(10, 0x3731, 1),              # '71' -> 0x37315442
        enc_str_w(10, 9, 0x00),                 # Magic = 0x37315442
        0xD65F03C0,                             # ret
    ]
    for idx, ins in enumerate(start_stub):
        patch_u32(buf, secs, HOOK_START + idx * 4, 0, ins, f"fothk tb_hook_start+{idx*4:#x}")

    # 3b) tb_hook_stop at 0x2eb440 (called from hif_pci_stop 0x1b3c18):
    #     On entry: w8 = 1, x19 = hif_sc, x0 = x19 (must preserve x0, x8, x19!)
    stop_stub = [
        0xB9043268,                             # str w8, [x19, #0x430]  (original insn)
        enc_adrp(HOOK_STOP + 4, EXPORT_PAGE, 9),
        enc_add_imm(9, 9, EXPORT_OFF),
        enc_str_w(31, 9, 0x00),                 # Magic = 0
        0xD5033ABF,                             # dmb ishst
        enc_stp_x(31, 31, 9, 0x08),             # pAdapter = 0, hif_sc = 0
        0xD65F03C0,                             # ret
    ]
    for idx, ins in enumerate(stop_stub):
        patch_u32(buf, secs, HOOK_STOP + idx * 4, 0, ins, f"fothk tb_hook_stop+{idx*4:#x}")

    # 3c) tb_hook_stop_err at 0x2eb470 (replaces `bl 0x1b41c8` on hif_pci_start error paths 0x1b36cc & 0x1b3794):
    #     Clears export slot and tail-branches to stop_ce_thread (0x1b41c8). Preserves x0.
    err_stub = [
        enc_adrp(HOOK_ERR + 0, EXPORT_PAGE, 9),
        enc_add_imm(9, 9, EXPORT_OFF),
        enc_str_w(31, 9, 0x00),                 # Magic = 0
        0xD5033ABF,                             # dmb ishst
        enc_stp_x(31, 31, 9, 0x08),             # pAdapter = 0, hif_sc = 0
        enc_b(HOOK_ERR + 20, 0x1b41c8, link=False),  # b stop_ce_thread
    ]
    for idx, ins in enumerate(err_stub):
        patch_u32(buf, secs, HOOK_ERR + idx * 4, 0, ins, f"fothk tb_hook_stop_err+{idx*4:#x}")

    # 3d) tb_hook_noirq at 0x2eb4a0 (called from PrepareHardware 0x43a66c when pci.sys gave BAR0 only):
    #     x0 = devCtx, x1 = [sp+0xf0]. Static globals at 0x391ac0..0x391acc are already 16-vector defaults!
    #     Sets devCtx+0x92c0 = 16, devCtx+0x2e8 = 0x100000001, [x1+0x58] = 1, returns.
    noirq_stub = [
        0xD2925808,                             # mov x8, #0x92c0
        enc_movz_w(9, 16, 0),                   # mov w9, #16
        0xB8286809,                             # str w9, [x0, x8]        ; devCtx+0x92c0 = 16
        0xB20003E8,                             # mov x8, #0x100000001
        0xF9017408,                             # str x8, [x0, #0x2e8]    ; devCtx+0x2e8 = 0x100000001
        enc_movz_w(9, 1, 0),                    # mov w9, #1
        0xB9005829,                             # str w9, [x1, #0x58]     ; [sp+0xf0]+0x58 = 1
        0xD65F03C0,                             # ret
    ]
    for idx, ins in enumerate(noirq_stub):
        patch_u32(buf, secs, HOOK_NOIRQ + idx * 4, 0, ins, f"fothk tb_hook_noirq+{idx*4:#x}")

    # Wire call sites in hif_pci_start & hif_pci_stop
    patch_u32(buf, secs, 0x1b367c, 0xF9400113, enc_b(0x1b367c, HOOK_START, link=True),
              "hif_pci_start: bl tb_hook_start")
    patch_u32(buf, secs, 0x1b3c18, 0xB9043268, enc_b(0x1b3c18, HOOK_STOP, link=True),
              "hif_pci_stop: bl tb_hook_stop")
    patch_u32(buf, secs, 0x1b36cc, enc_b(0x1b36cc, 0x1b41c8, link=True),
              enc_b(0x1b36cc, HOOK_ERR, link=True), "hif_pci_start err1: bl tb_hook_stop_err")
    patch_u32(buf, secs, 0x1b3794, enc_b(0x1b3794, 0x1b41c8, link=True),
              enc_b(0x1b3794, HOOK_ERR, link=True), "hif_pci_start err2: bl tb_hook_stop_err")

    # Recalculate PE CheckSum
    new_csum = pe_checksum(buf, checksum_off)
    struct.pack_into("<I", buf, checksum_off, new_csum)
    print(f"\nUpdated PE CheckSum: {orig_csum:#x} -> {new_csum:#x}")

    out_path = os.path.join(OUT_DIR, SYS_NAME)
    with open(out_path, "wb") as f:
        f.write(buf)
    h = hashlib.sha256(buf).hexdigest()
    print(f"Wrote {out_path} ({len(buf)} bytes, SHA256={h})")

    # Patch out/qcwlan/qcwlanhmt8380.inf:
    #   - MSISupported = 0 AND MessageNumberLimit = 0!
    #     Verified directly in Win11 26300 pci.sys (0x1400713fc..0x140071504 & 0x140079dcc):
    #     For MSI-only endpoints (InterruptPin==0), pci.sys skips MSISupported and checks
    #     MessageNumberLimit directly! Setting MessageNumberLimit=0 makes pci.sys emit
    #     ZERO MSI descriptors -> 2 MB BAR0 allocated with ZERO Code 12 conflict!
    #   - Bump DriverVer to 1.0.4478.2202 so pnputil upgrades cleanly over previous installs.
    inf_path = os.path.join(OUT_DIR, "qcwlanhmt8380.inf")
    inf_raw = open(inf_path, "rb").read()
    has_bom = inf_raw.startswith(b"\xff\xfe")
    inf_txt = inf_raw.decode("utf-16-le")
    old_msi = 'HKR, "Interrupt Management\\MessageSignaledInterruptProperties", MSISupported, 0x00010001, 1'
    new_msi = 'HKR, "Interrupt Management\\MessageSignaledInterruptProperties", MSISupported, 0x00010001, 0'
    old_lim = 'HKR, "Interrupt Management\\MessageSignaledInterruptProperties", MessageNumberLimit, 0x00010001, 16'
    new_lim = 'HKR, "Interrupt Management\\MessageSignaledInterruptProperties", MessageNumberLimit, 0x00010001, 0'
    assert old_msi in inf_txt, "MSISupported=1 line not found in INF!"
    assert old_lim in inf_txt, "MessageNumberLimit=16 line not found in INF!"
    inf_txt = inf_txt.replace(old_msi, new_msi, 1).replace(old_lim, new_lim, 1)
    assert "1.0.4478.2200" in inf_txt, "DriverVer not found in INF!"
    inf_txt = inf_txt.replace("1.0.4478.2200", "1.0.4478.2202", 1)
    out_inf = inf_txt.encode("utf-16-le")
    if has_bom and not out_inf.startswith(b"\xff\xfe"):
        out_inf = b"\xff\xfe" + out_inf
    open(inf_path, "wb").write(out_inf)
    print(f"Patched {inf_path}: MSISupported=0, MessageNumberLimit=0, DriverVer=1.0.4478.2202")

    # Disassemble all patched sites for visual verification
    print("\n=== Disassembly Verification ===")
    ranges = [
        (0x140439ee8, 0x140439efc, "PrepareHardware Force16"),
        (0x140439f88, 0x140439fa0, "PrepareHardware SkipLoop"),
        (0x14043a658, 0x14043a680, "PrepareHardware NoIRQ"),
        (0x1401ec0b0, 0x1401ec0cc, "hif_msi_get_address"),
        (0x1401ec384, 0x1401ec3a0, "hif_msi_manager_init"),
        (0x1401b3674, 0x1401b3688, "hif_pci_start hook"),
        (0x1401b36c4, 0x1401b36d4, "hif_pci_start err1"),
        (0x1401b3788, 0x1401b379c, "hif_pci_start err2"),
        (0x1401b3c10, 0x1401b3c24, "hif_pci_stop hook"),
        (0x1402eb400, 0x1402eb4c4, "fothk trampolines"),
    ]
    for s, e, lbl in ranges:
        print(f"--- {lbl} ---")
        out = subprocess.check_output([
            "llvm-objdump", "-d", f"--start-address={hex(s)}", f"--stop-address={hex(e)}", out_path
        ], text=True)
        for line in out.splitlines():
            if line.startswith("140"):
                print(" ", line)

if __name__ == "__main__":
    main()
