/*
 * ace5adsp.c - Minimal WDM ADSP PAS/PIL Firmware Loader for OnePlus Ace 5 (SM8650 / giulia)
 *
 * Loads adsp_dtb (PAS 36 -> 0x9DE80000, 512 KB) and adsp (PAS 1 -> 0x9DF00000, 64.5 MB)
 * from \??\C:\Windows\System32\drivers\adsp_fw\ using QCOM TZ PAS SCM calls
 * (0x42000201 / 0x42000202 / 0x42000205 / 0x42000206).
 * Logs full telemetry to \??\C:\Windows\ace5adsp.log.
 */
#include <ntddk.h>
#include <stdint.h>

#define ADSP_POOL_TAG        0x50534441u /* 'ADSP' */
#define PAS_ID_ADSP          1ULL
#define PAS_ID_ADSP_DTB      36ULL

#define PA_ADSP_DTB_BASE     0x9DE80000ULL
#define SZ_ADSP_DTB_REGION   0x00080000u
#define PA_ADSP_FW_BASE      0x9DF00000ULL
#define SZ_ADSP_FW_REGION    0x05280000u /* exact adsp.mdt span: 0x9DF00000..0xA3180000 */

#define PA_SMEM_BASE         0x81D00000ULL
#define SZ_SMEM              0x00200000u
#define SMEM_HOST_APPS       0u
#define SMEM_HOST_ADSP       2u
#define SMEM_ITEM_GLINK_DESC 478u
#define SMEM_ITEM_GLINK_TX   479u
#define SMEM_ITEM_GLINK_RX   480u

#define LOG_BUF_CAP          16384u
static char   g_LogBuf[LOG_BUF_CAP];
static ULONG  g_LogLen = 0u;

static void LogChar(char c) {
    if (g_LogLen + 1u < LOG_BUF_CAP) g_LogBuf[g_LogLen++] = c;
}
static void LogStr(const char *s) {
    while (s && *s) LogChar(*s++);
}
static void LogHex64(uint64_t v) {
    static const char hx[] = "0123456789ABCDEF";
    LogStr("0x");
    BOOLEAN started = FALSE;
    for (int i = 60; i >= 0; i -= 4) {
        uint8_t d = (uint8_t)((v >> i) & 0xFu);
        if (d || started || i == 0) {
            started = TRUE;
            LogChar(hx[d]);
        }
    }
}
static void LogDec(uint64_t v) {
    char tmp[24];
    int n = 0;
    if (v == 0) { LogChar('0'); return; }
    while (v > 0 && n < 22) { tmp[n++] = (char)('0' + (v % 10)); v /= 10; }
    while (n > 0) LogChar(tmp[--n]);
}
static void LogFlush(void) {
    if (g_LogLen == 0u) return;
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK isb;
    HANDLE h = NULL;
    RtlInitUnicodeString(&path, L"\\??\\C:\\Windows\\ace5adsp.log");
    InitializeObjectAttributes(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_GENERIC_WRITE, &oa, &isb, NULL,
                                FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0))) {
        LARGE_INTEGER off; off.QuadPart = 0;
        ZwWriteFile(h, NULL, NULL, NULL, &isb, g_LogBuf, g_LogLen, &off, NULL);
        ZwClose(h);
    }
}

static void SleepMs(ULONG ms) {
    LARGE_INTEGER d;
    d.QuadPart = -10000LL * (LONGLONG)ms;
    KeDelayExecutionThread(KernelMode, FALSE, &d);
}

static inline uint16_t Le16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static inline uint32_t Le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void SmcCall64(uint64_t fid, uint64_t arginfo,
                      uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                      uint64_t *r0, uint64_t *r1) {
    uint64_t x0 = fid, x1 = arginfo, x2 = a0, x3 = a1, x4 = a2, x5 = a3, x6 = 0, x7 = 0;
    ULONG busy = 0;
    for (ULONG t = 0; t < 10000u; t++) {
        register uint64_t rx0 __asm__("x0") = x0;
        register uint64_t rx1 __asm__("x1") = x1;
        register uint64_t rx2 __asm__("x2") = x2;
        register uint64_t rx3 __asm__("x3") = x3;
        register uint64_t rx4 __asm__("x4") = x4;
        register uint64_t rx5 __asm__("x5") = x5;
        register uint64_t rx6 __asm__("x6") = x6;
        register uint64_t rx7 __asm__("x7") = x7;
        __asm__ volatile(
            "smc #0\n"
            : "+r"(rx0), "+r"(rx1), "+r"(rx2), "+r"(rx3), "+r"(rx4), "+r"(rx5), "+r"(rx6), "+r"(rx7)
            :
            : "memory", "cc"
        );
        x0 = rx0; x1 = rx1; x2 = rx2; x3 = rx3; x4 = rx4; x5 = rx5; x6 = rx6; x7 = rx7;
        if (x0 == 1ULL) {
            /* QCOM_SCM_INTERRUPTED: resume preserving x6 */
            x0 = 1ULL;
            continue;
        }
        if (x0 == (uint64_t)(int64_t)-12 && busy < 20u) {
            busy++;
            SleepMs(30u);
            x0 = fid; x1 = arginfo; x2 = a0; x3 = a1; x4 = a2; x5 = a3; x6 = 0; x7 = 0;
            continue;
        }
        break;
    }
    if (r0) *r0 = x0;
    if (r1) *r1 = x1;
}

static PVOID AllocContig32(SIZE_T size, uint64_t *outPa) {
    PHYSICAL_ADDRESS lo, hi, bnd;
    lo.QuadPart = 0;
    hi.QuadPart = 0xFFFFFFFFLL;
    bnd.QuadPart = 0;
    PVOID va = MmAllocateContiguousMemorySpecifyCache(size, lo, hi, bnd, MmNonCached);
    if (!va) return NULL;
    RtlZeroMemory(va, size);
    if (outPa) *outPa = (uint64_t)MmGetPhysicalAddress(va).QuadPart;
    return va;
}

static void CopyToIo64(volatile uint8_t *dst, const uint8_t *src, SIZE_T len) {
    SIZE_T i = 0;
    while (i + 8 <= len && (((uintptr_t)(dst + i)) & 7) == 0 && (((uintptr_t)(src + i)) & 7) == 0) {
        *(volatile uint64_t *)(dst + i) = *(const uint64_t *)(src + i);
        i += 8;
    }
    while (i < len) { dst[i] = src[i]; i++; }
}
static void ZeroIo64(volatile uint8_t *dst, SIZE_T len) {
    SIZE_T i = 0;
    while (i + 8 <= len && (((uintptr_t)(dst + i)) & 7) == 0) {
        *(volatile uint64_t *)(dst + i) = 0ULL;
        i += 8;
    }
    while (i < len) { dst[i] = 0; i++; }
}

static BOOLEAN OpenReadFile(PCWSTR fullPath, uint8_t *buf, ULONG bufCap, ULONG *outLen) {
    UNICODE_STRING u;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK isb;
    HANDLE fh = NULL;
    RtlInitUnicodeString(&u, fullPath);
    InitializeObjectAttributes(&oa, &u, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS st = ZwCreateFile(&fh, GENERIC_READ, &oa, &isb, NULL, 0,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                               FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
    if (!NT_SUCCESS(st)) {
        LogStr("[PIL] open failed st="); LogHex64((uint32_t)st); LogStr("\r\n");
        return FALSE;
    }
    LARGE_INTEGER off; off.QuadPart = 0;
    st = ZwReadFile(fh, NULL, NULL, NULL, &isb, buf, bufCap, &off, NULL);
    ZwClose(fh);
    if (!NT_SUCCESS(st) || isb.Information == 0) {
        LogStr("[PIL] read failed st="); LogHex64((uint32_t)st); LogStr("\r\n");
        return FALSE;
    }
    *outLen = (ULONG)isb.Information;
    return TRUE;
}

static void AppendTwoDigits(WCHAR *dst, ULONG n) {
    dst[0] = (WCHAR)(L'0' + ((n / 10u) % 10u));
    dst[1] = (WCHAR)(L'0' + (n % 10u));
    dst[2] = 0;
}

static BOOLEAN BuildSegPath(WCHAR *out, SIZE_T cap, PCWSTR imgName, ULONG idx, BOOLEAN isMdt) {
    static const WCHAR kPrefix[] = L"\\??\\C:\\Windows\\System32\\drivers\\adsp_fw\\";
    SIZE_T p = 0;
    for (SIZE_T i = 0; kPrefix[i]; i++) { if (p + 2 >= cap) return FALSE; out[p++] = kPrefix[i]; }
    for (SIZE_T i = 0; imgName[i]; i++) { if (p + 2 >= cap) return FALSE; out[p++] = imgName[i]; }
    if (isMdt) {
        const WCHAR ext[] = L".mdt";
        for (SIZE_T i = 0; ext[i]; i++) { if (p + 2 >= cap) return FALSE; out[p++] = ext[i]; }
        out[p] = 0;
    } else {
        if (p + 5 >= cap) return FALSE;
        out[p++] = L'.'; out[p++] = L'b';
        AppendTwoDigits(&out[p], idx);
    }
    return TRUE;
}

static BOOLEAN LoadAndAuthPas(PCWSTR imgName, const char *tag, uint64_t pasId,
                              uint64_t carvePa, uint32_t carveSz,
                              PVOID *outMetaVa, SIZE_T *outMetaSz) {
    WCHAR path[160];
    uint8_t *mdt = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 65536u, ADSP_POOL_TAG);
    if (!mdt) return FALSE;
    if (!BuildSegPath(path, 160, imgName, 0, TRUE)) { ExFreePoolWithTag(mdt, ADSP_POOL_TAG); return FALSE; }

    ULONG mdtLen = 0;
    LogStr("[PIL] Loading "); LogStr(tag); LogStr(" pas="); LogDec(pasId); LogStr("\r\n");
    if (!OpenReadFile(path, mdt, 65536u, &mdtLen) || mdtLen < 52u ||
        mdt[0] != 0x7F || mdt[1] != 'E' || mdt[2] != 'L' || mdt[3] != 'F') {
        LogStr("[PIL] Bad ELF mdt len="); LogDec(mdtLen); LogStr("\r\n");
        ExFreePoolWithTag(mdt, ADSP_POOL_TAG);
        return FALSE;
    }

    uint32_t phoff = Le32(mdt + 28), phnum = Le16(mdt + 44);
    if (phoff + phnum * 32u > mdtLen) {
        LogStr("[PIL] Truncated phdrs\r\n");
        ExFreePoolWithTag(mdt, ADSP_POOL_TAG);
        return FALSE;
    }

    uint64_t minPa = 0xFFFFFFFFFFFFFFFFULL, maxPa = 0ULL;
    BOOLEAN reloc = FALSE;
    for (uint32_t i = 0; i < phnum; i++) {
        const uint8_t *ph = mdt + phoff + i * 32u;
        uint32_t pt = Le32(ph + 0), fl = Le32(ph + 24), pa = Le32(ph + 12), ms = Le32(ph + 20);
        if (pt != 1u || ((fl >> 24) & 7u) == 2u || ms == 0u) continue;
        if (fl & (1u << 27)) reloc = TRUE;
        if ((uint64_t)pa < minPa) minPa = (uint64_t)pa;
        uint64_t e = ((uint64_t)pa + (uint64_t)ms + 0xFFFULL) & ~0xFFFULL;
        if (e > maxPa) maxPa = e;
    }
    LogStr("[PIL] "); LogStr(tag);
    LogStr(" phnum="); LogDec(phnum);
    LogStr(" reloc="); LogDec(reloc ? 1 : 0);
    LogStr(" minPa="); LogHex64(minPa);
    LogStr(" maxPa="); LogHex64(maxPa);
    LogStr(" span="); LogHex64(maxPa > minPa ? (maxPa - minPa) : 0);
    LogStr(" carve="); LogHex64(carvePa);
    LogStr(" sz="); LogHex64(carveSz);
    LogStr("\r\n");
    LogFlush();

    if (minPa >= maxPa || (maxPa - minPa) > (uint64_t)carveSz) {
        LogStr("[PIL] Span exceeds carveout!\r\n");
        ExFreePoolWithTag(mdt, ADSP_POOL_TAG);
        return FALSE;
    }

    SIZE_T metaBytes = ((SIZE_T)mdtLen + 0xFFFu) & ~(SIZE_T)0xFFFu;
    uint64_t metaPa = 0;
    PVOID metaVa = AllocContig32(metaBytes, &metaPa);
    if (!metaVa) {
        LogStr("[PIL] AllocContig32 meta failed\r\n");
        ExFreePoolWithTag(mdt, ADSP_POOL_TAG);
        return FALSE;
    }
    RtlCopyMemory(metaVa, mdt, mdtLen);
    KeMemoryBarrier();

    uint64_t r0 = ~0ULL, r1 = 0;
    SmcCall64(0x42000201ULL, 2ULL | (2ULL << 6), pasId, metaPa, 0, 0, &r0, &r1);
    LogStr("[PIL] PAS_INIT_IMAGE("); LogDec(pasId); LogStr(") r0="); LogHex64(r0); LogStr(" r1="); LogHex64(r1); LogStr("\r\n");
    LogFlush();
    if (r0 != 0 || r1 != 0) {
        MmFreeContiguousMemorySpecifyCache(metaVa, metaBytes, MmNonCached);
        ExFreePoolWithTag(mdt, ADSP_POOL_TAG);
        return FALSE;
    }

    if (reloc) {
        SmcCall64(0x42000202ULL, 3ULL, pasId, carvePa, maxPa - minPa, 0, &r0, &r1);
        LogStr("[PIL] PAS_MEM_SETUP("); LogDec(pasId); LogStr(") r0="); LogHex64(r0); LogStr(" r1="); LogHex64(r1); LogStr("\r\n");
        LogFlush();
        if (r0 != 0 || r1 != 0) {
            MmFreeContiguousMemorySpecifyCache(metaVa, metaBytes, MmNonCached);
            ExFreePoolWithTag(mdt, ADSP_POOL_TAG);
            return FALSE;
        }
    }

    uint8_t *chunk = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 65536u, ADSP_POOL_TAG);
    BOOLEAN ok = (chunk != NULL);
    uint64_t baseOff = reloc ? minPa : carvePa;
    ULONG segLoaded = 0;

    for (uint32_t i = 0; i < phnum && ok; i++) {
        const uint8_t *ph = mdt + phoff + i * 32u;
        uint32_t pt = Le32(ph + 0), fl = Le32(ph + 24), pa32 = Le32(ph + 12);
        uint32_t fs = Le32(ph + 16), ms = Le32(ph + 20);
        if (pt != 1u || ((fl >> 24) & 7u) == 2u || ms == 0u) continue;

        uint64_t dstPhys = carvePa + ((uint64_t)pa32 - baseOff);
        uint64_t mapPhys = dstPhys & ~0xFFFULL;
        uint32_t lead = (uint32_t)(dstPhys - mapPhys);
        SIZE_T mapSz = ((SIZE_T)lead + (SIZE_T)ms + 0xFFFu) & ~(SIZE_T)0xFFFu;
        PHYSICAL_ADDRESS mpa; mpa.QuadPart = (LONGLONG)mapPhys;
        volatile uint8_t *dst = (volatile uint8_t *)MmMapIoSpaceEx(mpa, mapSz, PAGE_READWRITE | PAGE_WRITECOMBINE);
        if (!dst) {
            LogStr("[PIL] MmMapIoSpaceEx failed pa="); LogHex64(mapPhys); LogStr("\r\n");
            ok = FALSE;
            break;
        }

        if (fs > 0u) {
            if (!BuildSegPath(path, 160, imgName, i, FALSE)) {
                MmUnmapIoSpace((PVOID)dst, mapSz); ok = FALSE; break;
            }
            UNICODE_STRING su; OBJECT_ATTRIBUTES soa; IO_STATUS_BLOCK sisb; HANDLE sh = NULL;
            RtlInitUnicodeString(&su, path);
            InitializeObjectAttributes(&soa, &su, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
            if (!NT_SUCCESS(ZwCreateFile(&sh, GENERIC_READ, &soa, &sisb, NULL, 0,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                                         FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0))) {
                LogStr("[PIL] Missing segment b"); LogDec(i); LogStr("\r\n");
                MmUnmapIoSpace((PVOID)dst, mapSz); ok = FALSE; break;
            }
            ULONG rdTotal = 0;
            while (rdTotal < fs) {
                LARGE_INTEGER roff; roff.QuadPart = (LONGLONG)rdTotal;
                ULONG want = fs - rdTotal;
                if (want > 65536u) want = 65536u;
                NTSTATUS rst = ZwReadFile(sh, NULL, NULL, NULL, &sisb, chunk, want, &roff, NULL);
                if (!NT_SUCCESS(rst) || sisb.Information == 0u) break;
                CopyToIo64(dst + lead + rdTotal, chunk, (SIZE_T)sisb.Information);
                rdTotal += (ULONG)sisb.Information;
            }
            ZwClose(sh);
            if (rdTotal != fs) {
                LogStr("[PIL] Short read seg b"); LogDec(i); LogStr("\r\n");
                MmUnmapIoSpace((PVOID)dst, mapSz); ok = FALSE; break;
            }
        }
        if (ms > fs) ZeroIo64(dst + lead + fs, (SIZE_T)(ms - fs));
        KeMemoryBarrier();
        MmUnmapIoSpace((PVOID)dst, mapSz);
        segLoaded++;
    }
    if (chunk) ExFreePoolWithTag(chunk, ADSP_POOL_TAG);
    ExFreePoolWithTag(mdt, ADSP_POOL_TAG);
    if (!ok) {
        MmFreeContiguousMemorySpecifyCache(metaVa, metaBytes, MmNonCached);
        return FALSE;
    }
    LogStr("[PIL] "); LogStr(tag); LogStr(" loaded segments="); LogDec(segLoaded); LogStr("\r\n");
    LogFlush();

    SmcCall64(0x42000205ULL, 1ULL, pasId, 0, 0, 0, &r0, &r1);
    LogStr("[PIL] PAS_AUTH_AND_RESET("); LogDec(pasId); LogStr(") r0="); LogHex64(r0); LogStr(" r1="); LogHex64(r1); LogStr("\r\n");
    LogFlush();
    if (r0 != 0 || r1 != 0) {
        MmFreeContiguousMemorySpecifyCache(metaVa, metaBytes, MmNonCached);
        return FALSE;
    }
    *outMetaVa = metaVa;
    *outMetaSz = metaBytes;
    return TRUE;
}

static void CheckSmemGlink(void) {
    PHYSICAL_ADDRESS spa; spa.QuadPart = (LONGLONG)PA_SMEM_BASE;
    volatile uint8_t *smem = (volatile uint8_t *)MmMapIoSpaceEx(spa, SZ_SMEM, PAGE_READWRITE | PAGE_NOCACHE);
    if (!smem) { LogStr("[SMEM] map failed\r\n"); return; }
    uint32_t magic = Le32((const uint8_t *)(smem + 0x1FF000u));
    uint32_t nent = Le32((const uint8_t *)(smem + 0x1FF008u));
    LogStr("[SMEM] TOC magic="); LogHex64(magic); LogStr(" entries="); LogDec(nent); LogStr("\r\n");
    MmUnmapIoSpace((PVOID)smem, SZ_SMEM);
}

static void Ace5AdspWorker(PVOID Ctx) {
    UNREFERENCED_PARAMETER(Ctx);
    LogStr("=== ACE5ADSP v1.0.0.1 START ===\r\n");
    LogFlush();

    PVOID dtbVa = NULL, fwVa = NULL;
    SIZE_T dtbSz = 0, fwSz = 0;

    if (LoadAndAuthPas(L"adsp_dtb", "adsp_dtb", PAS_ID_ADSP_DTB,
                       PA_ADSP_DTB_BASE, SZ_ADSP_DTB_REGION, &dtbVa, &dtbSz)) {
        if (LoadAndAuthPas(L"adsp", "adsp", PAS_ID_ADSP,
                           PA_ADSP_FW_BASE, SZ_ADSP_FW_REGION, &fwVa, &fwSz)) {
            LogStr("[PIL] ADSP AUTH+RESET OK! Waiting 500ms...\r\n");
            LogFlush();
            SleepMs(500u);
            CheckSmemGlink();
        }
        if (fwVa) MmFreeContiguousMemorySpecifyCache(fwVa, fwSz, MmNonCached);
        if (dtbVa) MmFreeContiguousMemorySpecifyCache(dtbVa, dtbSz, MmNonCached);
    }
    LogStr("=== ACE5ADSP DONE ===\r\n");
    LogFlush();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static NTSTATUS ForwardIrp(PDEVICE_OBJECT Dev, PIRP Irp) {
    PDEVICE_OBJECT lower = *(PDEVICE_OBJECT *)Dev->DeviceExtension;
    IoSkipCurrentIrpStackLocation(Irp);
    return IofCallDriver(lower, Irp);
}

static NTSTATUS DispatchPnp(PDEVICE_OBJECT Dev, PIRP Irp) {
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    PDEVICE_OBJECT lower = *(PDEVICE_OBJECT *)Dev->DeviceExtension;
    if (sp->MinorFunction == IRP_MN_START_DEVICE) {
        HANDLE th = NULL;
        if (NT_SUCCESS(PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, Ace5AdspWorker, NULL))) {
            ZwClose(th);
        }
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }
    if (sp->MinorFunction == IRP_MN_REMOVE_DEVICE) {
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        NTSTATUS st = IofCallDriver(lower, Irp);
        IoDetachDevice(lower);
        IoDeleteDevice(Dev);
        return st;
    }
    return ForwardIrp(Dev, Irp);
}

static NTSTATUS AddDevice(PDRIVER_OBJECT Drv, PDEVICE_OBJECT Pdo) {
    PDEVICE_OBJECT fdo = NULL;
    NTSTATUS st = IoCreateDevice(Drv, sizeof(PDEVICE_OBJECT), NULL, FILE_DEVICE_UNKNOWN, 0, FALSE, &fdo);
    if (!NT_SUCCESS(st)) return st;
    PDEVICE_OBJECT lower = IoAttachDeviceToDeviceStack(fdo, Pdo);
    if (!lower) { IoDeleteDevice(fdo); return STATUS_NO_SUCH_DEVICE; }
    *(PDEVICE_OBJECT *)fdo->DeviceExtension = lower;
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID Unload(PDRIVER_OBJECT Drv) { UNREFERENCED_PARAMETER(Drv); }

NTSTATUS DriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING RegPath) {
    UNREFERENCED_PARAMETER(RegPath);
    Drv->DriverExtension->AddDevice = AddDevice;
    Drv->DriverUnload = Unload;
    for (ULONG i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) Drv->MajorFunction[i] = ForwardIrp;
    Drv->MajorFunction[IRP_MJ_PNP] = DispatchPnp;
    return STATUS_SUCCESS;
}
