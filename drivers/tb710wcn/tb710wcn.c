/*
 * tb710wcn.c - Native ARM64 WDM GICv3-MBI -> qcwlanhmt8380 Interrupt Bridge
 * Target: Lenovo Xiaoxin Pad Pro GT (TB710FU / Qualcomm SM8650 / WCN7850)
 *
 * Binds to ACPI\TBI0001 (DSDT Device WIRQ) which declares 16 exclusive
 * edge-triggered GIC SPIs (800..815) fed by SM8650 GICv3 MBI frame 0x17110040.
 *
 * Responsibilities:
 *   1. Connect SPIs 800..815 via IoConnectInterruptEx(CONNECT_FULLY_SPECIFIED).
 *   2. Map WCN7850 PCIe ECAM (0x60100000) and keep PCI MSI Capability (0x50)
 *      programmed to Addr=0x17110040, Data=800, MME=4 (16 vectors), MSI_EN=1,
 *      CMD.INTxDis=1 (even if Windows pci.sys clears MSI_EN on START_DEVICE).
 *   3. Locate loaded qcwlanhmt8380.sys via ZwQuerySystemInformation(11) and read
 *      its exported (pAdapter, hif_sc) block at RVA 0x42C800.
 *   4. On every SPI 800+vec ISR -> DPC, dispatch directly into qcwlanhmt8380's
 *      native wlan_pci_schedule_msg_dpc (RVA 0x1B4EB0) or direct DP DPC
 *      (RVA 0x1B4FE8) matching its own DirectDpc mode flags ([pAdapter+0x93CC]).
 *   5. Write diagnostic log to \SystemRoot\tb710wcn.log.
 */

#include "../tb710touch/wdm_arm64.h"

/* Additional WDK definitions verified against Windows 11 26300.9457 ARM64 ntoskrnl.exe */
#define FILE_DEVICE_UNKNOWN             0x00000022u
#define DO_DEVICE_INITIALIZING          0x00000080u
#define NonPagedPoolNx                  512u
#define SystemModuleInformation         11u
#define STATUS_INFO_LENGTH_MISMATCH     ((NTSTATUS)0xC0000004L)

#define CmResourceTypeInterrupt         2
#define CmResourceShareShared           3
#define CM_RESOURCE_INTERRUPT_LATCHED   0x0001

#define LevelSensitive                  0
#define Latched                         1
#define CONNECT_FULLY_SPECIFIED         1u

#define TBWCN_MAX_VECS                  16
#define TBWCN_SPI_BASE                  800u
#define TBWCN_MBI_ADDR                  0x17110040u
#define TBWCN_EP_ECAM_PHYS              0x60100000ULL
#define TBWCN_EP_VIDDID                 0x110717CBu

/* Patched qcwlanhmt8380.sys v1.0.4478.2200 RVAs */
#define QCL_RVA_EXPORT                  0x0042C800u
#define QCL_RVA_DP_BASE_U16             0x00391AC8u
#define QCL_RVA_SCHED_MSG_DPC           0x001B4EB0u
#define QCL_RVA_DIRECT_DP_DPC           0x001B4FE8u
#define QCL_EXPORT_MAGIC                0x37315442u /* "TB71" */
#define QCL_ADAPTER_FLAGS_OFF           0x0054u
#define QCL_ADAPTER_FLAG_STARTED        0x00040000u /* bit 18 */
#define QCL_ADAPTER_FLAG_STOPPING       0x00000080u /* bit 7  */
#define QCL_ADAPTER_DPCMODE_OFF         0x93CCu

#define TBWCN_POOL_TAG                  0x4E435754u /* 'TWCN' */

typedef struct _KINTERRUPT KINTERRUPT, *PKINTERRUPT;
typedef BOOLEAN (*PKSERVICE_ROUTINE)(PKINTERRUPT Interrupt, PVOID ServiceContext);

typedef struct _KDPC {
    UCHAR Opaque[128]; /* actual ARM64 KDPC is 64 bytes */
} KDPC, *PKDPC;

typedef VOID (*PKDEFERRED_ROUTINE)(PKDPC Dpc, PVOID DeferredContext, PVOID SystemArgument1, PVOID SystemArgument2);

/* Verified from Win11 26300.9457 ARM64 qcwlanhmt8380.sys (sizeof = 0x14) */
#pragma pack(push, 4)
typedef struct _CM_PARTIAL_RESOURCE_DESCRIPTOR {
    UCHAR  Type;
    UCHAR  ShareDisposition;
    USHORT Flags;
    union {
        struct {
            ULONG     Level;
            ULONG     Vector;
            KAFFINITY Affinity;
        } Interrupt;
        struct {
            PHYSICAL_ADDRESS Start;
            ULONG            Length;
        } Memory;
        struct {
            ULONG Data[4];
        } Raw;
    } u;
} CM_PARTIAL_RESOURCE_DESCRIPTOR, *PCM_PARTIAL_RESOURCE_DESCRIPTOR;

typedef struct _CM_PARTIAL_RESOURCE_LIST {
    USHORT Version;
    USHORT Revision;
    ULONG  Count;
    CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[1];
} CM_PARTIAL_RESOURCE_LIST, *PCM_PARTIAL_RESOURCE_LIST;

typedef struct _CM_FULL_RESOURCE_DESCRIPTOR {
    ULONG InterfaceType;
    ULONG BusNumber;
    CM_PARTIAL_RESOURCE_LIST PartialResourceList;
} CM_FULL_RESOURCE_DESCRIPTOR, *PCM_FULL_RESOURCE_DESCRIPTOR;

typedef struct _CM_RESOURCE_LIST {
    ULONG Count;
    CM_FULL_RESOURCE_DESCRIPTOR List[1];
} CM_RESOURCE_LIST, *PCM_RESOURCE_LIST;
#pragma pack(pop)

_Static_assert(sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR) == 0x14, "CM_PARTIAL_RESOURCE_DESCRIPTOR size");

/* Verified directly from Win11 26300.9457 ARM64 ntoskrnl.exe IoConnectInterruptEx disassembly */
typedef struct _IO_CONNECT_INTERRUPT_FULLY_SPECIFIED {
    PDEVICE_OBJECT    PhysicalDeviceObject;   /* +0x08 */
    PKINTERRUPT      *InterruptObject;        /* +0x10 */
    PKSERVICE_ROUTINE ServiceRoutine;         /* +0x18 */
    PVOID             ServiceContext;         /* +0x20 */
    PKSPIN_LOCK       SpinLock;               /* +0x28 */
    KIRQL             SynchronizeIrql;        /* +0x30 */
    BOOLEAN           FloatingSave;           /* +0x31 */
    BOOLEAN           ShareVector;            /* +0x32 */
    UCHAR             _pad0;                  /* +0x33 */
    ULONG             Vector;                 /* +0x34 */
    KIRQL             Irql;                   /* +0x38 */
    UCHAR             _pad1[3];               /* +0x39 */
    ULONG             InterruptMode;          /* +0x3C */
    KAFFINITY         ProcessorEnableMask;    /* +0x40 */
    USHORT            Group;                  /* +0x48 */
    USHORT            _pad2[3];
} IO_CONNECT_INTERRUPT_FULLY_SPECIFIED;

typedef struct _IO_CONNECT_INTERRUPT_PARAMETERS {
    ULONG Version;                            /* +0x00 */
    ULONG _pad;                               /* +0x04 */
    IO_CONNECT_INTERRUPT_FULLY_SPECIFIED FullySpecified;
} IO_CONNECT_INTERRUPT_PARAMETERS, *PIO_CONNECT_INTERRUPT_PARAMETERS;

_Static_assert(offsetof(IO_CONNECT_INTERRUPT_PARAMETERS, FullySpecified.PhysicalDeviceObject) == 0x08, "PDO");
_Static_assert(offsetof(IO_CONNECT_INTERRUPT_PARAMETERS, FullySpecified.ServiceRoutine)       == 0x18, "ISR");
_Static_assert(offsetof(IO_CONNECT_INTERRUPT_PARAMETERS, FullySpecified.SynchronizeIrql)      == 0x30, "SyncIrql");
_Static_assert(offsetof(IO_CONNECT_INTERRUPT_PARAMETERS, FullySpecified.Vector)               == 0x34, "Vector");
_Static_assert(offsetof(IO_CONNECT_INTERRUPT_PARAMETERS, FullySpecified.Irql)                 == 0x38, "Irql");
_Static_assert(offsetof(IO_CONNECT_INTERRUPT_PARAMETERS, FullySpecified.InterruptMode)        == 0x3C, "Mode");
_Static_assert(offsetof(IO_CONNECT_INTERRUPT_PARAMETERS, FullySpecified.ProcessorEnableMask)  == 0x40, "Affinity");

typedef struct _IO_DISCONNECT_INTERRUPT_PARAMETERS {
    ULONG       Version;                      /* +0x00 */
    ULONG       _pad;                         /* +0x04 */
    PKINTERRUPT InterruptObject;              /* +0x08 */
} IO_DISCONNECT_INTERRUPT_PARAMETERS, *PIO_DISCONNECT_INTERRUPT_PARAMETERS;

typedef struct _RTL_PROCESS_MODULE_INFORMATION {
    HANDLE Section;                           /* +0x00 */
    PVOID  MappedBase;                        /* +0x08 */
    PVOID  ImageBase;                         /* +0x10 */
    ULONG  ImageSize;                         /* +0x18 */
    ULONG  Flags;                             /* +0x1C */
    USHORT LoadOrderIndex;                    /* +0x20 */
    USHORT InitOrderIndex;                    /* +0x22 */
    USHORT LoadCount;                         /* +0x24 */
    USHORT OffsetToFileName;                  /* +0x26 */
    UCHAR  FullPathName[256];                 /* +0x28 */
} RTL_PROCESS_MODULE_INFORMATION, *PRTL_PROCESS_MODULE_INFORMATION;
_Static_assert(sizeof(RTL_PROCESS_MODULE_INFORMATION) == 0x128, "RTL_PROCESS_MODULE_INFORMATION size");

typedef struct _RTL_PROCESS_MODULES {
    ULONG NumberOfModules;
    ULONG _pad;
    RTL_PROCESS_MODULE_INFORMATION Modules[1];
} RTL_PROCESS_MODULES, *PRTL_PROCESS_MODULES;

typedef struct _TB710_QCL_EXPORT {
    volatile ULONG     Magic;                 /* +0x00 */
    volatile ULONG     Seq;                   /* +0x04 */
    volatile ULONG_PTR pAdapter;              /* +0x08 */
    volatile ULONG_PTR hif_sc;                /* +0x10 */
} TB710_QCL_EXPORT;

typedef VOID (*PFN_QCL_IRQ)(PVOID pAdapter, ULONG Vector);

/* Extra ntoskrnl imports */
NTKERNELAPI NTSTATUS IoCreateDevice(PDRIVER_OBJECT DriverObject, ULONG DeviceExtensionSize, PUNICODE_STRING DeviceName, ULONG DeviceType, ULONG DeviceCharacteristics, BOOLEAN Exclusive, PDEVICE_OBJECT *DeviceObject);
NTKERNELAPI VOID     IoDeleteDevice(PDEVICE_OBJECT DeviceObject);
NTKERNELAPI PDEVICE_OBJECT IoAttachDeviceToDeviceStack(PDEVICE_OBJECT SourceDevice, PDEVICE_OBJECT TargetDevice);
NTKERNELAPI VOID     IoDetachDevice(PDEVICE_OBJECT TargetDevice);
NTKERNELAPI NTSTATUS IoConnectInterruptEx(PIO_CONNECT_INTERRUPT_PARAMETERS Parameters);
NTKERNELAPI VOID     IoDisconnectInterruptEx(PIO_DISCONNECT_INTERRUPT_PARAMETERS Parameters);
NTKERNELAPI VOID     KeInitializeDpc(PKDPC Dpc, PKDEFERRED_ROUTINE DeferredRoutine, PVOID DeferredContext);
NTKERNELAPI BOOLEAN  KeInsertQueueDpc(PKDPC Dpc, PVOID SystemArgument1, PVOID SystemArgument2);
NTKERNELAPI VOID     KeFlushQueuedDpcs(VOID);
NTKERNELAPI BOOLEAN  MmIsAddressValid(PVOID VirtualAddress);
NTKERNELAPI PVOID    ExAllocatePoolWithTag(ULONG PoolType, SIZE_T NumberOfBytes, ULONG Tag);
NTKERNELAPI VOID     ExFreePoolWithTag(PVOID P, ULONG Tag);
NTKERNELAPI NTSTATUS ZwQuerySystemInformation(ULONG SystemInformationClass, PVOID SystemInformation, ULONG SystemInformationLength, PULONG ReturnLength);

struct _TBWCN_DEVEXT;

typedef struct _TBWCN_IRQ_SLOT {
    struct _TBWCN_DEVEXT *Dev;
    ULONG                 VecIndex;
    ULONG                 RawGsi;
    ULONG                 TransVector;
    KIRQL                 TransIrql;
    PKINTERRUPT           IntObj;
} TBWCN_IRQ_SLOT;

typedef struct _TBWCN_DEVEXT {
    PDEVICE_OBJECT  Fdo;
    PDEVICE_OBJECT  Pdo;
    PDEVICE_OBJECT  LowerDevice;

    volatile PUCHAR EcamVa;
    volatile PUCHAR QcBase;
    volatile ULONG  QcSize;
    volatile ULONG  LastSeq;

    ULONG           NumConnected;
    TBWCN_IRQ_SLOT  Slots[TBWCN_MAX_VECS];

    KDPC            DispatchDpc;
    volatile ULONG  PendingMask;
    volatile LONG   DpcRunning;
    volatile ULONG  Started;

    volatile ULONG  IrqCount[TBWCN_MAX_VECS];
    volatile ULONG  DispatchCount[TBWCN_MAX_VECS];
    volatile ULONG  DirectCount[TBWCN_MAX_VECS];
    volatile ULONG  DropNoQc;
    volatile ULONG  DropNotReady;
    volatile ULONG  EcamRearmCount;
    volatile ULONG  KickCount;

    volatile LONG   StopThread;
    KEVENT          StopEvent;
    KEVENT          WakeEvent;
    PVOID           PowerCbReg;
    volatile LONG   DisplayOff;
    PVOID           ThreadObject;

    /* Ring log buffer flushed to \SystemRoot\tb710wcn.log at PASSIVE_LEVEL */
    KSPIN_LOCK      LogLock;
    ULONG           LogLen;
    ULONG           LogFlushedLen;
    char            LogBuf[8192];
    char            LogSnap[8192];
} TBWCN_DEVEXT, *PTBWCN_DEVEXT;

/* ============================================================================
 * Minimal string / formatting / file logging (freestanding, no CRT)
 * ============================================================================ */

static VOID MemZero(VOID *dst, SIZE_T n) {
    UCHAR *p = (UCHAR *)dst;
    for (SIZE_T i = 0; i < n; i++) p[i] = 0;
}

static UCHAR AsciiLower(UCHAR c) {
    return (c >= 'A' && c <= 'Z') ? (UCHAR)(c + 32) : c;
}

static BOOLEAN StrEndsWithI(PCSTR s, PCSTR suffix) {
    SIZE_T sl = 0, xl = 0;
    while (s[sl]) sl++;
    while (suffix[xl]) xl++;
    if (sl < xl) return FALSE;
    for (SIZE_T i = 0; i < xl; i++) {
        if (AsciiLower((UCHAR)s[sl - xl + i]) != AsciiLower((UCHAR)suffix[i]))
            return FALSE;
    }
    return TRUE;
}

static VOID LogAppendRaw(PTBWCN_DEVEXT dev, PCSTR s, ULONG len) {
    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&dev->LogLock);
    ULONG avail = (ULONG)sizeof(dev->LogBuf) - dev->LogLen;
    if (len > avail) len = avail;
    for (ULONG i = 0; i < len; i++)
        dev->LogBuf[dev->LogLen++] = s[i];
    KeReleaseSpinLock(&dev->LogLock, irql);
}

static VOID LogStr(PTBWCN_DEVEXT dev, PCSTR s) {
    ULONG n = 0;
    while (s[n]) n++;
    LogAppendRaw(dev, s, n);
}

static VOID LogHex64(PTBWCN_DEVEXT dev, ULONGLONG v, ULONG digits) {
    static const char hex[] = "0123456789ABCDEF";
    char buf[18];
    if (digits > 16) digits = 16;
    for (ULONG i = 0; i < digits; i++) {
        buf[digits - 1 - i] = hex[v & 0xF];
        v >>= 4;
    }
    LogAppendRaw(dev, buf, digits);
}

static VOID LogDec(PTBWCN_DEVEXT dev, ULONG v) {
    char buf[12];
    ULONG n = 0;
    if (v == 0) {
        buf[n++] = '0';
    } else {
        char tmp[12];
        ULONG t = 0;
        while (v > 0 && t < 12) {
            tmp[t++] = (char)('0' + (v % 10));
            v /= 10;
        }
        while (t > 0) buf[n++] = tmp[--t];
    }
    LogAppendRaw(dev, buf, n);
}

static VOID LogFlushToFile(PTBWCN_DEVEXT dev) {
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE h = NULL;
    ULONG len = 0;

    KIRQL irql = KeAcquireSpinLockRaiseToDpc(&dev->LogLock);
    len = dev->LogLen;
    if (len > sizeof(dev->LogSnap)) len = sizeof(dev->LogSnap);
    if (len == 0 || len == dev->LogFlushedLen) {
        KeReleaseSpinLock(&dev->LogLock, irql);
        return;
    }
    for (ULONG i = 0; i < len; i++) dev->LogSnap[i] = dev->LogBuf[i];
    KeReleaseSpinLock(&dev->LogLock, irql);

    RtlInitUnicodeString(&path, L"\\SystemRoot\\tb710wcn.log");
    InitObjAttr(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE);
    MemZero(&iosb, sizeof(iosb));
    NTSTATUS st = ZwCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, &oa, &iosb, NULL,
                               FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                               FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT,
                               NULL, 0);
    if (NT_SUCCESS(st) && h != NULL) {
        MemZero(&iosb, sizeof(iosb));
        st = ZwWriteFile(h, NULL, NULL, NULL, &iosb, dev->LogSnap, len, NULL, NULL);
        ZwClose(h);
        if (NT_SUCCESS(st)) {
            dev->LogFlushedLen = len;
        }
    }
}

/* ============================================================================
 * WCN7850 PCIe ECAM MSI Capability Enforcement (0x60100050 -> MBI 0x17110040)
 * ============================================================================ */

static BOOLEAN TbWcnEnsureEcamMsi(PTBWCN_DEVEXT dev, BOOLEAN forceLog) {
    volatile PUCHAR ecam = dev->EcamVa;
    if (!ecam) return FALSE;

    ULONG viddid = ReadReg32((volatile ULONG *)(ecam + 0x00));
    if (viddid != TBWCN_EP_VIDDID) {
        if (forceLog) {
            LogStr(dev, "[TBWCN] ECAM vid/did=0x");
            LogHex64(dev, viddid, 8);
            LogStr(dev, " (not 0x110717CB, skipping MSI arm)\r\n");
        }
        return FALSE;
    }

    /* Skip if pci.sys is mid-BAR sizing */
    ULONG bar0 = ReadReg32((volatile ULONG *)(ecam + 0x10));
    if (bar0 == 0xFFFFFFFFu) {
        return FALSE;
    }

    /* Check PCI Power Management status (PMCSR): only arm MSI in D0 */
    ULONG cmdSts = ReadReg32((volatile ULONG *)(ecam + 0x04));
    if ((cmdSts >> 16) & 0x0010u) {
        ULONG capPtr = ReadReg32((volatile ULONG *)(ecam + 0x34)) & 0xFCu;
        for (ULONG hop = 0; hop < 16 && capPtr >= 0x40u && capPtr <= 0xF8u; hop++) {
            ULONG hdr = ReadReg32((volatile ULONG *)(ecam + capPtr));
            if (hdr == 0xFFFFFFFFu) return FALSE;
            if ((hdr & 0xFFu) == 0x01u) {
                ULONG pmcsr = ReadReg32((volatile ULONG *)(ecam + capPtr + 4u));
                if ((pmcsr & 0x3u) != 0u) {
                    return FALSE;
                }
                break;
            }
            ULONG nextPtr = (hdr >> 8) & 0xFCu;
            if (nextPtr == capPtr) break;
            capPtr = nextPtr;
        }
    }

    /* Verify capability at 0x50 is MSI (CapID = 0x05) */
    ULONG cap50 = ReadReg32((volatile ULONG *)(ecam + 0x50));
    if ((cap50 & 0xFFu) != 0x05u) {
        if (forceLog) {
            LogStr(dev, "[TBWCN] ECAM cap@0x50=0x");
            LogHex64(dev, cap50, 8);
            LogStr(dev, " (unexpected cap ID)\r\n");
        }
        return FALSE;
    }

    USHORT msiCtl  = (USHORT)(cap50 >> 16);
    BOOLEAN is64   = (msiCtl & 0x0080u) != 0; /* WCN7850: 0 (32-bit MSI!) */
    BOOLEAN hasMsk = (msiCtl & 0x0100u) != 0; /* WCN7850: 1 (Per-Vector Maskable!) */
    ULONG dataOff  = is64 ? 0x5Cu : 0x58u;
    ULONG maskOff  = is64 ? 0x60u : 0x5Cu;

    ULONG addrLo = ReadReg32((volatile ULONG *)(ecam + 0x54));
    ULONG addrHi = is64 ? ReadReg32((volatile ULONG *)(ecam + 0x58)) : 0u;
    USHORT msiDat = (USHORT)(ReadReg32((volatile ULONG *)(ecam + dataOff)) & 0xFFFFu);
    ULONG msiMsk = hasMsk ? ReadReg32((volatile ULONG *)(ecam + maskOff)) : 0u;
    USHORT pciCmd = (USHORT)(ReadReg32((volatile ULONG *)(ecam + 0x04)) & 0xFFFFu);

    /*
     * Desired state (32-bit maskable MSI on WCN7850: 0x54=Addr, 0x58=Data, 0x5C=Mask):
     *   AddrLo = 0x17110040, AddrHi = 0 (if 64-bit)
     *   Data   = 800 (0x0320) -> vectors 0..15 hit GIC SPIs 800..815
     *   Mask   = bits[15:0] == 0 (all 16 vectors unmasked!)
     *   MsiCtl: MME[6:4] = 4 (16 vectors, 0x0040) | MSI_EN[0] = 1 -> (ctl & 0x71) == 0x41
     */
    BOOLEAN needArm = (addrLo != TBWCN_MBI_ADDR) ||
                      (is64 && addrHi != 0u) ||
                      (msiDat != (USHORT)TBWCN_SPI_BASE) ||
                      (hasMsk && ((msiMsk & 0xFFFFu) != 0u)) ||
                      ((msiCtl & 0x0071u) != 0x0041u);

    if (needArm) {
        /* 1. Disable MSI briefly while updating address/data/mask */
        USHORT ctlDis = (USHORT)((msiCtl & ~0x0071u) | 0x0040u);
        *(volatile USHORT *)(ecam + 0x52) = ctlDis;
        KeMemoryBarrier();

        /* 2. Program MBI address + SPI base data 800 + unmask all 16 vectors */
        WriteReg32((volatile ULONG *)(ecam + 0x54), TBWCN_MBI_ADDR);
        if (is64) {
            WriteReg32((volatile ULONG *)(ecam + 0x58), 0u);
        }
        *(volatile USHORT *)(ecam + dataOff) = (USHORT)TBWCN_SPI_BASE;
        if (hasMsk) {
            WriteReg32((volatile ULONG *)(ecam + maskOff), 0u);
        }
        KeMemoryBarrier();

        /* 3. Enable 16-vector MSI (MME=4, MSI_EN=1); never touch pci.sys CMD.MEM/BME */
        USHORT ctlEn = (USHORT)(ctlDis | 0x0001u);
        *(volatile USHORT *)(ecam + 0x52) = ctlEn;
        KeMemoryBarrier();

        ULONG post50  = ReadReg32((volatile ULONG *)(ecam + 0x50));
        ULONG post54  = ReadReg32((volatile ULONG *)(ecam + 0x54));
        USHORT postDt = (USHORT)(ReadReg32((volatile ULONG *)(ecam + dataOff)) & 0xFFFFu);
        ULONG postMsk = hasMsk ? ReadReg32((volatile ULONG *)(ecam + maskOff)) : 0u;
        USHORT postCm = (USHORT)(ReadReg32((volatile ULONG *)(ecam + 0x04)) & 0xFFFFu);

        ULONG cnt = __atomic_add_fetch(&dev->EcamRearmCount, 1, __ATOMIC_RELAXED);
        if (forceLog || cnt <= 16) {
            LogStr(dev, "[TBWCN] ECAM MSI(");
            LogStr(dev, is64 ? "64b" : "32b");
            LogStr(dev, ") armed #"); LogDec(dev, cnt);
            LogStr(dev, " bar0=0x");  LogHex64(dev, bar0, 8);
            LogStr(dev, " cmd=0x");   LogHex64(dev, postCm, 4);
            LogStr(dev, " pre(ctl=0x"); LogHex64(dev, msiCtl, 4);
            LogStr(dev, " dat=0x");   LogHex64(dev, msiDat, 4);
            LogStr(dev, " msk=0x");   LogHex64(dev, msiMsk, 8);
            LogStr(dev, ")->post(ctl=0x"); LogHex64(dev, post50 >> 16, 4);
            LogStr(dev, " lo=0x");    LogHex64(dev, post54, 8);
            LogStr(dev, " dat=0x");   LogHex64(dev, postDt, 4);
            LogStr(dev, " msk=0x");   LogHex64(dev, postMsk, 8);
            LogStr(dev, ")\r\n");
        }
        return TRUE;
    } else if (forceLog) {
        LogStr(dev, "[TBWCN] ECAM MSI(");
        LogStr(dev, is64 ? "64b" : "32b");
        LogStr(dev, ") armed: bar0=0x"); LogHex64(dev, bar0, 8);
        LogStr(dev, " cmd=0x"); LogHex64(dev, pciCmd, 4);
        LogStr(dev, " ctl=0x"); LogHex64(dev, msiCtl, 4);
        LogStr(dev, " lo=0x");  LogHex64(dev, addrLo, 8);
        LogStr(dev, " dat=");   LogDec(dev, msiDat);
        LogStr(dev, " msk=0x"); LogHex64(dev, msiMsk, 8);
        LogStr(dev, "\r\n");
    }
    return FALSE;
}

/* ============================================================================
 * Kernel Module Discovery (find qcwlanhmt8380.sys base address)
 * ============================================================================ */

static BOOLEAN TbWcnFindQcWlan(PUCHAR *OutBase, ULONG *OutSize) {
    ULONG needed = 64 * 1024;
    PVOID buf = NULL;
    NTSTATUS st = STATUS_UNSUCCESSFUL;

    *OutBase = NULL;
    *OutSize = 0;

    for (int attempt = 0; attempt < 4; attempt++) {
        buf = ExAllocatePoolWithTag(NonPagedPoolNx, needed, TBWCN_POOL_TAG);
        if (!buf) return FALSE;
        ULONG retLen = 0;
        st = ZwQuerySystemInformation(SystemModuleInformation, buf, needed, &retLen);
        if (NT_SUCCESS(st)) break;
        ExFreePoolWithTag(buf, TBWCN_POOL_TAG);
        buf = NULL;
        if (st == STATUS_INFO_LENGTH_MISMATCH && retLen > needed) {
            needed = retLen + 8192;
            continue;
        }
        return FALSE;
    }
    if (!buf) return FALSE;

    PRTL_PROCESS_MODULES mods = (PRTL_PROCESS_MODULES)buf;
    ULONG count = mods->NumberOfModules;
    if (count > 4096) count = 4096;

    BOOLEAN found = FALSE;
    for (ULONG i = 0; i < count; i++) {
        PRTL_PROCESS_MODULE_INFORMATION m = &mods->Modules[i];
        m->FullPathName[255] = 0;
        PCSTR path = (PCSTR)m->FullPathName;
        if (StrEndsWithI(path, "qcwlanhmt8380.sys")) {
            *OutBase = (PUCHAR)m->ImageBase;
            *OutSize = m->ImageSize;
            found = TRUE;
            break;
        }
    }

    ExFreePoolWithTag(buf, TBWCN_POOL_TAG);
    return found;
}

/* ============================================================================
 * Core Interrupt Service Routine (DIRQL) + Lock-Free DPC Dispatcher
 * ============================================================================ */

static BOOLEAN TbWcnIsr(PKINTERRUPT Interrupt, PVOID ServiceContext) {
    (void)Interrupt;
    TBWCN_IRQ_SLOT *slot = (TBWCN_IRQ_SLOT *)ServiceContext;
    PTBWCN_DEVEXT dev = slot->Dev;
    ULONG vec = slot->VecIndex;

    if (vec < TBWCN_MAX_VECS) {
        __atomic_add_fetch(&dev->IrqCount[vec], 1, __ATOMIC_RELAXED);
        __atomic_fetch_or(&dev->PendingMask, (1u << vec), __ATOMIC_SEQ_CST);
        KeInsertQueueDpc(&dev->DispatchDpc, NULL, NULL);
    }
    return TRUE;
}

static VOID TbWcnDispatchMask(PTBWCN_DEVEXT dev, ULONG mask) {
    PUCHAR qcBase = __atomic_load_n(&dev->QcBase, __ATOMIC_ACQUIRE);
    if (!qcBase) {
        __atomic_add_fetch(&dev->DropNoQc, 1, __ATOMIC_RELAXED);
        return;
    }

    TB710_QCL_EXPORT *exp = (TB710_QCL_EXPORT *)(qcBase + QCL_RVA_EXPORT);
    if (!MmIsAddressValid(exp)) {
        __atomic_add_fetch(&dev->DropNoQc, 1, __ATOMIC_RELAXED);
        return;
    }

    if (exp->Magic != QCL_EXPORT_MAGIC) {
        __atomic_add_fetch(&dev->DropNotReady, 1, __ATOMIC_RELAXED);
        return;
    }

    PUCHAR pAdapter = (PUCHAR)exp->pAdapter;
    if (!pAdapter || !MmIsAddressValid(pAdapter + QCL_ADAPTER_FLAGS_OFF)) {
        __atomic_add_fetch(&dev->DropNotReady, 1, __ATOMIC_RELAXED);
        return;
    }

    ULONG flags = *(volatile ULONG *)(pAdapter + QCL_ADAPTER_FLAGS_OFF);
    if (!(flags & QCL_ADAPTER_FLAG_STARTED) || (flags & QCL_ADAPTER_FLAG_STOPPING)) {
        __atomic_add_fetch(&dev->DropNotReady, 1, __ATOMIC_RELAXED);
        return;
    }

    USHORT dpBase = *(volatile USHORT *)(qcBase + QCL_RVA_DP_BASE_U16);
    ULONG dpcMode = 0;
    if (MmIsAddressValid(pAdapter + QCL_ADAPTER_DPCMODE_OFF))
        dpcMode = *(volatile ULONG *)(pAdapter + QCL_ADAPTER_DPCMODE_OFF);

    PFN_QCL_IRQ fnSched  = (PFN_QCL_IRQ)(qcBase + QCL_RVA_SCHED_MSG_DPC);
    PFN_QCL_IRQ fnDirect = (PFN_QCL_IRQ)(qcBase + QCL_RVA_DIRECT_DP_DPC);

    for (ULONG vec = 0; vec < TBWCN_MAX_VECS; vec++) {
        if (!(mask & (1u << vec))) continue;

        /* Re-verify magic before each vector in case stop occurred mid-batch */
        if (exp->Magic != QCL_EXPORT_MAGIC) break;

        BOOLEAN useDirect = ((vec == dpBase) && (dpcMode & 2u)) ||
                            ((vec >  dpBase) && (dpcMode & 1u));
        if (useDirect) {
            __atomic_add_fetch(&dev->DirectCount[vec], 1, __ATOMIC_RELAXED);
            fnDirect(pAdapter, vec);
        } else {
            __atomic_add_fetch(&dev->DispatchCount[vec], 1, __ATOMIC_RELAXED);
            fnSched(pAdapter, vec);
        }
    }
}

static VOID TbWcnDispatchDpc(PKDPC Dpc, PVOID DeferredContext, PVOID Arg1, PVOID Arg2) {
    (void)Dpc; (void)Arg1; (void)Arg2;
    PTBWCN_DEVEXT dev = (PTBWCN_DEVEXT)DeferredContext;

    if (__atomic_exchange_n(&dev->DpcRunning, 1, __ATOMIC_ACQUIRE) != 0)
        return;

    for (;;) {
        ULONG mask = __atomic_exchange_n(&dev->PendingMask, 0, __ATOMIC_ACQ_REL);
        if (mask == 0) {
            __atomic_store_n(&dev->DpcRunning, 0, __ATOMIC_RELEASE);
            if (__atomic_load_n(&dev->PendingMask, __ATOMIC_ACQUIRE) == 0)
                break;
            if (__atomic_exchange_n(&dev->DpcRunning, 1, __ATOMIC_ACQUIRE) != 0)
                break;
            continue;
        }
        TbWcnDispatchMask(dev, mask);
    }
}

/* ============================================================================
 * Background Monitor Thread (PASSIVE_LEVEL)
 *   - Fast 5 ms ECAM MSI watchdog during boot/attach (catches pci.sys MSI clear!)
 *   - Discovers qcwlanhmt8380.sys base and logs state transitions
 *   - Flushes diagnostic status to \SystemRoot\tb710wcn.log
 * ============================================================================ */

static VOID TbWcnLogStats(PTBWCN_DEVEXT dev, PCSTR tag) {
    PUCHAR qcBase = __atomic_load_n(&dev->QcBase, __ATOMIC_ACQUIRE);
    ULONG magic = 0, seq = 0, flags = 0, dpcMode = 0;
    USHORT dpBase = 0;
    ULONG_PTR pAdp = 0, hifSc = 0;

    if (qcBase && MmIsAddressValid(qcBase + QCL_RVA_EXPORT)) {
        TB710_QCL_EXPORT *exp = (TB710_QCL_EXPORT *)(qcBase + QCL_RVA_EXPORT);
        magic = exp->Magic;
        seq   = exp->Seq;
        pAdp  = exp->pAdapter;
        hifSc = exp->hif_sc;
        dpBase = *(volatile USHORT *)(qcBase + QCL_RVA_DP_BASE_U16);
        if (pAdp && MmIsAddressValid((PVOID)(pAdp + QCL_ADAPTER_FLAGS_OFF)))
            flags = *(volatile ULONG *)(pAdp + QCL_ADAPTER_FLAGS_OFF);
        if (pAdp && MmIsAddressValid((PVOID)(pAdp + QCL_ADAPTER_DPCMODE_OFF)))
            dpcMode = *(volatile ULONG *)(pAdp + QCL_ADAPTER_DPCMODE_OFF);
    }

    LogStr(dev, "[TBWCN] "); LogStr(dev, tag);
    LogStr(dev, ": qc=0x"); LogHex64(dev, (ULONGLONG)(ULONG_PTR)qcBase, 16);
    LogStr(dev, " mag=0x"); LogHex64(dev, magic, 8);
    LogStr(dev, " seq=");   LogDec(dev, seq);
    LogStr(dev, " adp=0x"); LogHex64(dev, (ULONGLONG)pAdp, 16);
    LogStr(dev, " hif=0x"); LogHex64(dev, (ULONGLONG)hifSc, 16);
    LogStr(dev, " flg=0x"); LogHex64(dev, flags, 8);
    LogStr(dev, " dpB=");   LogDec(dev, dpBase);
    LogStr(dev, " dpcM=0x"); LogHex64(dev, dpcMode, 2);
    LogStr(dev, " rearm="); LogDec(dev, dev->EcamRearmCount);
    LogStr(dev, " drop=");  LogDec(dev, dev->DropNoQc);
    LogStr(dev, "/");       LogDec(dev, dev->DropNotReady);
    LogStr(dev, "\r\n  irqs:");
    for (ULONG i = 0; i < TBWCN_MAX_VECS; i++) {
        LogStr(dev, " "); LogDec(dev, dev->IrqCount[i]);
    }
    LogStr(dev, "\r\n  disp:");
    for (ULONG i = 0; i < TBWCN_MAX_VECS; i++) {
        LogStr(dev, " "); LogDec(dev, dev->DispatchCount[i] + dev->DirectCount[i]);
    }
    LogStr(dev, "\r\n");
}

static const GUID kWcnGuidConsoleDisplayState = {
    0x6FE69556u, 0x704Au, 0x47A0u, { 0x8Fu, 0x24u, 0xC2u, 0x8Du, 0x93u, 0x6Fu, 0xDAu, 0x47u }
};

static NTSTATUS TbWcnDisplayStateCb(LPCGUID SettingGuid, PVOID Value, ULONG ValueLength, PVOID Context) {
    (void)SettingGuid;
    PTBWCN_DEVEXT dev = (PTBWCN_DEVEXT)Context;
    if (dev && Value && ValueLength >= sizeof(ULONG)) {
        LONG off = (*(const ULONG *)Value == 0u) ? 1 : 0;
        if (__atomic_exchange_n(&dev->DisplayOff, off, __ATOMIC_ACQ_REL) != off) {
            KeSetEvent(&dev->WakeEvent, IO_NO_INCREMENT, FALSE);
        }
    }
    return STATUS_SUCCESS;
}

static VOID TbWcnMonitorThread(PVOID Context) {
    PTBWCN_DEVEXT dev = (PTBWCN_DEVEXT)Context;
    ULONG ticks = 0;
    ULONG fastTicksLeft = 4000; /* 20 seconds of 5ms polling at boot */
    ULONG lastLoggedSeq = 0;
    BOOLEAN loggedStarted = FALSE;
    PVOID waitObjs[2] = { &dev->StopEvent, &dev->WakeEvent };

    LogFlushToFile(dev);

    while (__atomic_load_n(&dev->StopThread, __ATOMIC_ACQUIRE) == 0) {
        /* 1. Keep WCN7850 ECAM 0x50 armed with MBI 0x17110040 / SPI 800 */
        BOOLEAN rearmed = TbWcnEnsureEcamMsi(dev, FALSE);
        if (rearmed) {
            fastTicksLeft = 2000; /* stay in 5ms fast mode for 10s after any ECAM MSI rearm */
        }

        /* 2. Discover or verify qcwlanhmt8380.sys module */
        BOOLEAN doModScan = (dev->QcBase == NULL) ? ((ticks % 40) == 0) : ((ticks % 400) == 0);
        if (doModScan || rearmed) {
            PUCHAR base = NULL;
            ULONG sz = 0;
            BOOLEAN found = TbWcnFindQcWlan(&base, &sz);
            PUCHAR prev = __atomic_load_n(&dev->QcBase, __ATOMIC_ACQUIRE);
            if (found && base != prev) {
                __atomic_store_n(&dev->QcSize, sz, __ATOMIC_RELEASE);
                __atomic_store_n(&dev->QcBase, base, __ATOMIC_RELEASE);
                fastTicksLeft = 2000; /* stay in 5ms fast mode for 10s after qcwlan loads */
                LogStr(dev, "[TBWCN] Found qcwlanhmt8380.sys at 0x");
                LogHex64(dev, (ULONGLONG)(ULONG_PTR)base, 16);
                LogStr(dev, " size=0x");
                LogHex64(dev, sz, 8);
                LogStr(dev, "\r\n");
                LogFlushToFile(dev);
            } else if (!found && prev != NULL) {
                __atomic_store_n(&dev->QcBase, NULL, __ATOMIC_RELEASE);
                __atomic_store_n(&dev->QcSize, 0, __ATOMIC_RELEASE);
                loggedStarted = FALSE;
                LogStr(dev, "[TBWCN] qcwlanhmt8380.sys unloaded\r\n");
                LogFlushToFile(dev);
            }
        }

        /* 3. Detect qcwlan hif_pci_start + started flag transition */
        PUCHAR qcBase = __atomic_load_n(&dev->QcBase, __ATOMIC_ACQUIRE);
        if (qcBase && MmIsAddressValid(qcBase + QCL_RVA_EXPORT)) {
            TB710_QCL_EXPORT *exp = (TB710_QCL_EXPORT *)(qcBase + QCL_RVA_EXPORT);
            if (exp->Magic == QCL_EXPORT_MAGIC) {
                ULONG seq = exp->Seq;
                if (seq != lastLoggedSeq) {
                    lastLoggedSeq = seq;
                    loggedStarted = FALSE;
                    fastTicksLeft = 2000;
                    TbWcnEnsureEcamMsi(dev, TRUE);
                    TbWcnLogStats(dev, "QCL_START");
                    LogFlushToFile(dev);
                }

                PUCHAR pAdp = (PUCHAR)exp->pAdapter;
                if (pAdp && MmIsAddressValid(pAdp + QCL_ADAPTER_FLAGS_OFF)) {
                    ULONG flg = *(volatile ULONG *)(pAdp + QCL_ADAPTER_FLAGS_OFF);
                    if ((flg & QCL_ADAPTER_FLAG_STARTED) && !(flg & QCL_ADAPTER_FLAG_STOPPING)) {
                        if (!loggedStarted) {
                            loggedStarted = TRUE;
                            TbWcnEnsureEcamMsi(dev, FALSE);
                            /* Kick vec 0..1 once in case MHI fired during pci.sys MSI-disable window */
                            __atomic_add_fetch(&dev->KickCount, 1, __ATOMIC_RELAXED);
                            __atomic_fetch_or(&dev->PendingMask, 0x3u, __ATOMIC_SEQ_CST);
                            KeInsertQueueDpc(&dev->DispatchDpc, NULL, NULL);
                            TbWcnLogStats(dev, "QCL_ACTIVE_KICK");
                            LogFlushToFile(dev);
                        } else if (rearmed) {
                            /* Kick MHI/CE vectors after post-D3/reset MSI rearm so no wake IRQ is lost */
                            __atomic_add_fetch(&dev->KickCount, 1, __ATOMIC_RELAXED);
                            __atomic_fetch_or(&dev->PendingMask, 0x3u, __ATOMIC_SEQ_CST);
                            KeInsertQueueDpc(&dev->DispatchDpc, NULL, NULL);
                        }
                    }
                }
            }
        }

        /* 4. Flush diagnostics only on ECAM rearm or boot milestones (no steady-state disk churn) */
        if (rearmed || (ticks == 200) || (ticks == 1000)) {
            if (ticks == 200 || ticks == 1000) {
                TbWcnLogStats(dev, "STAT");
            }
            LogFlushToFile(dev);
        }

        /* Sleep 5 ms in fast mode, 50 ms steady awake, 500 ms while screen off */
        KeClearEvent(&dev->WakeEvent);
        if (__atomic_load_n(&dev->StopThread, __ATOMIC_ACQUIRE) != 0) break;
        LARGE_INTEGER delay;
        if (fastTicksLeft > 0) {
            fastTicksLeft--;
            delay.QuadPart = -50000LL;   /* 5 ms */
        } else if (__atomic_load_n(&dev->DisplayOff, __ATOMIC_ACQUIRE) != 0) {
            delay.QuadPart = -5000000LL; /* 500 ms */
        } else {
            delay.QuadPart = -500000LL;  /* 50 ms */
        }
        ticks++;
        KeWaitForMultipleObjects(2u, waitObjs, WaitAny, Executive, KernelMode, FALSE, &delay, NULL);
    }

    TbWcnLogStats(dev, "STOP");
    LogFlushToFile(dev);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ============================================================================
 * PnP / Power / WDM Boilerplate
 * ============================================================================ */

static NTSTATUS TbWcnSyncCompletion(PDEVICE_OBJECT DevObj, PIRP Irp, PVOID Context) {
    (void)DevObj; (void)Irp;
    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS TbWcnForwardSync(PTBWCN_DEVEXT dev, PIRP Irp) {
    KEVENT ev;
    KeInitializeEvent(&ev, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, TbWcnSyncCompletion, &ev);
    NTSTATUS st = IofCallDriver(dev->LowerDevice, Irp);
    if (st == STATUS_PENDING) {
        KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
        st = Irp->IoStatus.Status;
    }
    return st;
}

static VOID TbWcnStopHardware(PTBWCN_DEVEXT dev) {
    if (dev->PowerCbReg) {
        (VOID)PoUnregisterPowerSettingCallback(dev->PowerCbReg);
        dev->PowerCbReg = NULL;
    }
    __atomic_store_n(&dev->Started, 0, __ATOMIC_RELEASE);

    /* Stop monitor thread */
    if (dev->ThreadObject) {
        __atomic_store_n(&dev->StopThread, 1, __ATOMIC_RELEASE);
        KeSetEvent(&dev->StopEvent, IO_NO_INCREMENT, FALSE);
        KeSetEvent(&dev->WakeEvent, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(dev->ThreadObject, Executive, KernelMode, FALSE, NULL);
        ObfDereferenceObject(dev->ThreadObject);
        dev->ThreadObject = NULL;
    }

    /* Disconnect all interrupts */
    for (ULONG i = 0; i < TBWCN_MAX_VECS; i++) {
        if (dev->Slots[i].IntObj) {
            IO_DISCONNECT_INTERRUPT_PARAMETERS dp;
            MemZero(&dp, sizeof(dp));
            dp.Version = CONNECT_FULLY_SPECIFIED;
            dp.InterruptObject = dev->Slots[i].IntObj;
            IoDisconnectInterruptEx(&dp);
            dev->Slots[i].IntObj = NULL;
        }
    }
    dev->NumConnected = 0;

    KeFlushQueuedDpcs();

    /* Unmap ECAM */
    if (dev->EcamVa) {
        MmUnmapIoSpace(dev->EcamVa, 0x1000);
        dev->EcamVa = NULL;
    }
}

static NTSTATUS TbWcnStartDevice(PTBWCN_DEVEXT dev, PIRP Irp) {
    NTSTATUS st = TbWcnForwardSync(dev, Irp);
    if (!NT_SUCCESS(st))
        return st;

    LogStr(dev, "=== TB710FU WCN7850 GICv3-MBI Bridge (tb710wcn.sys) START ===\r\n");

    /* 1. Map WCN7850 ECAM 0x60100000 (Bus 1 Dev 0 Fn 0) */
    PHYSICAL_ADDRESS ecamPa;
    ecamPa.QuadPart = (LONGLONG)TBWCN_EP_ECAM_PHYS;
    dev->EcamVa = (PUCHAR)MmMapIoSpaceEx(ecamPa, 0x1000, PAGE_READWRITE | PAGE_NOCACHE);
    if (!dev->EcamVa) {
        LogStr(dev, "[TBWCN] ERROR: MmMapIoSpaceEx(0x60100000) failed\r\n");
        LogFlushToFile(dev);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    TbWcnEnsureEcamMsi(dev, TRUE);

    /* 2. Walk AllocatedResources & AllocatedResourcesTranslated for SPIs 800..815 */
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    PCM_RESOURCE_LIST rawList   = (PCM_RESOURCE_LIST)sp->Parameters.Others.Argument1;
    PCM_RESOURCE_LIST transList = (PCM_RESOURCE_LIST)sp->Parameters.Others.Argument2;

    if (!transList || transList->Count == 0) {
        LogStr(dev, "[TBWCN] ERROR: No translated resources in START_DEVICE\r\n");
        LogFlushToFile(dev);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    PCM_PARTIAL_RESOURCE_LIST prlTrans = &transList->List[0].PartialResourceList;
    PCM_PARTIAL_RESOURCE_LIST prlRaw   = (rawList && rawList->Count > 0) ? &rawList->List[0].PartialResourceList : NULL;

    LogStr(dev, "[TBWCN] Resources: transCount=");
    LogDec(dev, prlTrans->Count);
    LogStr(dev, "\r\n");

    ULONG seqIdx = 0;
    for (ULONG i = 0; i < prlTrans->Count && seqIdx < TBWCN_MAX_VECS; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR td = &prlTrans->PartialDescriptors[i];
        if (td->Type != CmResourceTypeInterrupt) continue;

        ULONG rawGsi = TBWCN_SPI_BASE + seqIdx;
        if (prlRaw && i < prlRaw->Count && prlRaw->PartialDescriptors[i].Type == CmResourceTypeInterrupt) {
            rawGsi = prlRaw->PartialDescriptors[i].u.Interrupt.Vector;
        }
        ULONG vecIdx = (rawGsi >= TBWCN_SPI_BASE && rawGsi < TBWCN_SPI_BASE + TBWCN_MAX_VECS)
                       ? (rawGsi - TBWCN_SPI_BASE) : seqIdx;

        TBWCN_IRQ_SLOT *slot = &dev->Slots[vecIdx];
        slot->Dev         = dev;
        slot->VecIndex    = vecIdx;
        slot->RawGsi      = rawGsi;
        slot->TransVector = td->u.Interrupt.Vector;
        slot->TransIrql   = (KIRQL)td->u.Interrupt.Level;
        slot->IntObj      = NULL;

        IO_CONNECT_INTERRUPT_PARAMETERS cp;
        MemZero(&cp, sizeof(cp));
        cp.Version = CONNECT_FULLY_SPECIFIED;
        cp.FullySpecified.PhysicalDeviceObject = dev->Pdo;
        cp.FullySpecified.InterruptObject      = &slot->IntObj;
        cp.FullySpecified.ServiceRoutine       = TbWcnIsr;
        cp.FullySpecified.ServiceContext       = slot;
        cp.FullySpecified.SpinLock             = NULL;
        cp.FullySpecified.SynchronizeIrql      = (KIRQL)td->u.Interrupt.Level;
        cp.FullySpecified.FloatingSave         = FALSE;
        cp.FullySpecified.ShareVector          = (td->ShareDisposition == CmResourceShareShared) ? TRUE : FALSE;
        cp.FullySpecified.Vector               = td->u.Interrupt.Vector;
        cp.FullySpecified.Irql                 = (KIRQL)td->u.Interrupt.Level;
        cp.FullySpecified.InterruptMode        = (td->Flags & CM_RESOURCE_INTERRUPT_LATCHED) ? Latched : LevelSensitive;
        cp.FullySpecified.ProcessorEnableMask  = td->u.Interrupt.Affinity;

        NTSTATUS cst = IoConnectInterruptEx(&cp);
        if (NT_SUCCESS(cst)) {
            dev->NumConnected++;
        }
        if (seqIdx < 4 || !NT_SUCCESS(cst) || seqIdx == TBWCN_MAX_VECS - 1) {
            LogStr(dev, "  vec["); LogDec(dev, vecIdx);
            LogStr(dev, "] gsi="); LogDec(dev, rawGsi);
            LogStr(dev, " tv=0x"); LogHex64(dev, td->u.Interrupt.Vector, 4);
            LogStr(dev, " irql="); LogDec(dev, td->u.Interrupt.Level);
            LogStr(dev, " flg=0x"); LogHex64(dev, td->Flags, 4);
            LogStr(dev, " aff=0x"); LogHex64(dev, td->u.Interrupt.Affinity, 4);
            LogStr(dev, " st=0x"); LogHex64(dev, (ULONG)cst, 8);
            LogStr(dev, "\r\n");
        }
        seqIdx++;
    }

    LogStr(dev, "[TBWCN] Connected ");
    LogDec(dev, dev->NumConnected);
    LogStr(dev, "/16 GICv3-MBI SPI vectors!\r\n");

    if (dev->NumConnected == 0) {
        LogFlushToFile(dev);
        TbWcnStopHardware(dev);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* 3. Start background ECAM watchdog & qcwlan discovery thread */
    __atomic_store_n(&dev->StopThread, 0, __ATOMIC_RELEASE);
    KeInitializeEvent(&dev->StopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&dev->WakeEvent, NotificationEvent, FALSE);
    if (!dev->PowerCbReg) {
        (VOID)PoRegisterPowerSettingCallback(NULL, &kWcnGuidConsoleDisplayState, TbWcnDisplayStateCb, dev, &dev->PowerCbReg);
    }

    HANDLE th = NULL;
    st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, TbWcnMonitorThread, dev);
    if (NT_SUCCESS(st) && th != NULL) {
        ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, NULL, KernelMode, &dev->ThreadObject, NULL);
        ZwClose(th);
    } else {
        LogStr(dev, "[TBWCN] WARNING: PsCreateSystemThread failed st=0x");
        LogHex64(dev, (ULONG)st, 8);
        LogStr(dev, "\r\n");
        LogFlushToFile(dev);
    }

    __atomic_store_n(&dev->Started, 1, __ATOMIC_RELEASE);
    return STATUS_SUCCESS;
}

static NTSTATUS TbWcnDispatchPnp(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PTBWCN_DEVEXT dev = (PTBWCN_DEVEXT)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS st = STATUS_SUCCESS;

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        st = TbWcnStartDevice(dev, Irp);
        Irp->IoStatus.Status = st;
        IofCompleteRequest(Irp, IO_NO_INCREMENT);
        return st;

    case IRP_MN_QUERY_STOP_DEVICE:
    case IRP_MN_CANCEL_STOP_DEVICE:
    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_CANCEL_REMOVE_DEVICE:
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoCopyCurrentIrpStackLocationToNext(Irp);
        return IofCallDriver(dev->LowerDevice, Irp);

    case IRP_MN_STOP_DEVICE:
        TbWcnStopHardware(dev);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoCopyCurrentIrpStackLocationToNext(Irp);
        return IofCallDriver(dev->LowerDevice, Irp);

    case IRP_MN_SURPRISE_REMOVAL:
        TbWcnStopHardware(dev);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoCopyCurrentIrpStackLocationToNext(Irp);
        return IofCallDriver(dev->LowerDevice, Irp);

    case IRP_MN_REMOVE_DEVICE:
        TbWcnStopHardware(dev);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoCopyCurrentIrpStackLocationToNext(Irp);
        st = IofCallDriver(dev->LowerDevice, Irp);
        IoDetachDevice(dev->LowerDevice);
        IoDeleteDevice(DevObj);
        return st;

    default:
        IoCopyCurrentIrpStackLocationToNext(Irp);
        return IofCallDriver(dev->LowerDevice, Irp);
    }
}

static NTSTATUS TbWcnDispatchPower(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PTBWCN_DEVEXT dev = (PTBWCN_DEVEXT)DevObj->DeviceExtension;
    PoStartNextPowerIrp(Irp);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    return PoCallDriver(dev->LowerDevice, Irp);
}

static NTSTATUS TbWcnDispatchSystemControl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    PTBWCN_DEVEXT dev = (PTBWCN_DEVEXT)DevObj->DeviceExtension;
    IoCopyCurrentIrpStackLocationToNext(Irp);
    return IofCallDriver(dev->LowerDevice, Irp);
}

static NTSTATUS TbWcnDispatchSuccess(PDEVICE_OBJECT DevObj, PIRP Irp) {
    (void)DevObj;
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IofCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS TbWcnAddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT PhysicalDeviceObject) {
    PDEVICE_OBJECT fdo = NULL;
    NTSTATUS st = IoCreateDevice(DriverObject, sizeof(TBWCN_DEVEXT), NULL,
                                 FILE_DEVICE_UNKNOWN, 0, FALSE, &fdo);
    if (!NT_SUCCESS(st))
        return st;

    PTBWCN_DEVEXT dev = (PTBWCN_DEVEXT)fdo->DeviceExtension;
    MemZero(dev, sizeof(*dev));
    dev->Fdo = fdo;
    dev->Pdo = PhysicalDeviceObject;
    KeInitializeSpinLock(&dev->LogLock);
    KeInitializeDpc(&dev->DispatchDpc, TbWcnDispatchDpc, dev);

    dev->LowerDevice = IoAttachDeviceToDeviceStack(fdo, PhysicalDeviceObject);
    if (!dev->LowerDevice) {
        IoDeleteDevice(fdo);
        return STATUS_NO_SUCH_DEVICE;
    }

    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID TbWcnUnload(PDRIVER_OBJECT DriverObject) {
    (void)DriverObject;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    (void)RegistryPath;

    DriverObject->DriverExtension->AddDevice = TbWcnAddDevice;
    DriverObject->DriverUnload = TbWcnUnload;

    for (ULONG i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        DriverObject->MajorFunction[i] = TbWcnDispatchSuccess;

    DriverObject->MajorFunction[IRP_MJ_PNP]            = TbWcnDispatchPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER]          = TbWcnDispatchPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = TbWcnDispatchSystemControl;

    return STATUS_SUCCESS;
}
