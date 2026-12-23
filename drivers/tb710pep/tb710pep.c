/*
 * tb710pep.sys v1.0.0 - Native Windows 11 ARM64 PPM PEP for Lenovo TB710FU (SM8650)
 *
 * Replaces out-of-band tb710cpu.sys polling governor by registering directly with
 * Windows Power Management Framework (PoFxRegisterPluginEx) so inbox FxPPM natively
 * controls SM8650 EPSS CPU performance domains and reads live hardware frequencies:
 *   - DOM0 (0x17D91000): A520  (HW cores 0..1)  364..2265 MHz
 *   - DOM1 (0x17D92000): A720h (HW cores 5..6)  499..2956 MHz
 *   - DOM2 (0x17D93000): X4    (HW core  7)     480..3302 MHz
 *   - DOM3 (0x17D94000): A720m (HW cores 2..4)  499..2956 MHz
 *
 * Keeps ACPI _LPI idle states untouched (inbox FxPPM continues managing WFI/PC/C3/DRIPS).
 * Companion low-rate PASSIVE_LEVEL maintenance thread handles TSENS thermal limits
 * (reported via PEP_NOTIFY_PPM_PERF_CONSTRAINTS), RPMh DDR (SH0/MC0 on TCS2), and logging.
 */

#include "wdm_pep.h"
#include "pep_logic.h"

#define EPSS_L3_PA       0x17D90000ULL
#define EPSS_DOM0_PA     0x17D91000ULL
#define EPSS_NUM_DOM     4u
#define MAX_HW_CORES     8u
#define LUT_MAX_ROWS     40u
#define XO_KHZ           19200u
#define ALT_KHZ          300000u

/* EPSS registers (Linux qcom-cpufreq-hw / osm-l3) */
#define R_ENABLE         0x000u
#define R_DOMAIN_STATE   0x020u
#define R_FREQ_LUT       0x100u
#define R_PERF_STATE     0x320u
#define R_L3_VOTE        0x090u

/* SM8650 TSENS TM blocks */
#define TSENS0_PA        0x0C228000ULL
#define TSENS1_PA        0x0C229000ULL
#define TSENS2_PA        0x0C22A000ULL
#define TSENS_S0_OFF     0x0A0u

/* SM8650 CMD-DB + APPS RPMh RSC DRV2 (TCS 2 reserved for CPU/DDR) */
#define PA_CMD_DB        0x81C60000ULL
#define SZ_CMD_DB        0x00020000u
#define PA_APPS_RSC_DRV2 0x17A20000ULL
#define SZ_APPS_RSC_DRV2 0x00010000u
#define RSC_TCS_TOP      0x0D00u
#define RSC_TCS_STRIDE   672u
#define RSC_CPU_TCS_IDX  2u
#define BCM_TCS_COMMIT   (1u << 30)
#define BCM_TCS_VALID    (1u << 29)
#define BCM_VOTE_MASK    0x3FFFu
#define DDR_NUM_LEVELS   7u

#define LOG_CAP          16384u

static const GUID GUID_CONSOLE_DISPLAY_STATE =
    { 0x6FE69556u, 0x704Au, 0x47A0u, { 0x8F, 0x24, 0xC2, 0x8D, 0x93, 0x6F, 0xDA, 0x47 } };

#define BOOT_BOOST_MS      45000u /* keep clocks snappy during full ADSP/FastRPC/GPU/Explorer boot */
#define NONLINEAR_PCT      25u    /* ~25% of domain top perf (SM8650 min-voltage knee for lower idle clocks) */
#define BOOT_FLOOR_PCT     60u    /* ~60% of domain top perf during initial boot window */
#define TOUCH_BOOST_DEF_MS 250u   /* active touch sweet-spot floor window */
#define TOUCH_RAMP_MS      250u   /* smooth 2nd-stage ramp-down tail after touch window */
#define LAUNCH_BOOST_DEF_MS 1000u /* short app-launch burst window */
#define PARK_QUIET_TICKS   4u     /* 4 x 250ms = 1.0s quiet before dropping a parked domain & its L3 vote */
#define SYS_LATENCY_THRESH 10000ULL /* <= 1.0 ms (100ns units) triggers low-latency floor */

typedef struct _EPSS_DOM {
    PUCHAR         Base;
    ULONG          DomainId;
    ULONG          DomainMembers;
    ULONG          HwCoreMask; /* bitmask of online HW cores 0..7 in this domain */
    ULONG          LutKhz[LUT_MAX_ROWS];
    ULONG          LutRows;
    PEP_WIN_STATE  States[PEP_MAX_STATES]; /* descending: 0=highest, StateCount-1=lowest */
    ULONG          StateCount;
    ULONG          LowestNonlinearIdx;
    ULONG          BootFloorWinState;
    ULONG          TouchFloorWinState;
    ULONG          TouchRampWinState;
    ULONG          LaunchFloorWinState;
    ULONG          LatencyFloorWinState;
    ULONG          OrigHwIdx;
    volatile ULONG CurWinState;
    volatile ULONG ReqWinState;      /* last uncapped Windows PERF_SET_STATE target (for thermal recovery) */
    volatile ULONG ThermCapWinState; /* 0 = uncapped, larger = thermally capped */
    volatile ULONG ThermClamped;     /* 1 while thermal cap actively held domain below ReqWinState/floor */
    volatile ULONG BoostRaised;      /* 1 while KickDomainToFloor raised CurWinState above ReqWinState */
    volatile ULONG IdleParked;       /* 1 while all cores in domain appear parked/deep-idle */
    volatile ULONG PerfSetHits;
    volatile ULONG FeedbackHits;
} EPSS_DOM;

typedef struct _PEP_CPU_SLOT {
    ULONG          HwCore;
    ULONG          DomainId;
    volatile ULONG Online;
    volatile ULONG Prepared;
    volatile ULONG Registered;
    PVOID          KernelHandle;
} PEP_CPU_SLOT;

typedef struct _EPSS_L3 {
    PUCHAR         Base;
    ULONG          Khz[LUT_MAX_ROWS];
    ULONG          Rows;
    ULONG          OrigVote;
    volatile ULONG CurIdx;
    BOOLEAN        Ready;
} EPSS_L3;

typedef struct _BCM_INFO {
    ULONG  Addr;
    ULONG  Unit;
    USHORT Width;
    UCHAR  Vcd;
    UCHAR  Valid;
} BCM_INFO;

typedef struct _DDR_SCALER {
    PUCHAR    RscBase;
    ULONG     DrvMajor;
    BCM_INFO  Sh0;
    BCM_INFO  Mc0;
    ULONG     CurIdx;
    ULONG     DownVotes;
    ULONG     FailCount;
    BOOLEAN   Ready;
} DDR_SCALER;

static const ULONG g_DdrBwKbps[DDR_NUM_LEVELS] = {
    2086000u, 5931000u, 7980000u, 10437000u, 12157000u, 14060000u, 16113000u
};
static const ULONG g_DdrMhz[DDR_NUM_LEVELS] = {
    548u, 1557u, 2094u, 2736u, 3196u, 3686u, 4224u
};

static PEP_KERNEL_INFORMATION    g_KernelInfo;
static EPSS_DOM                  g_Dom[EPSS_NUM_DOM];
static PEP_CPU_SLOT              g_Cpu[MAX_HW_CORES];
static EPSS_L3                   g_L3;
static DDR_SCALER                g_Ddr;
static PUCHAR                    g_Tsens[3];
static const ULONGLONG           g_TsensPa[3]  = { TSENS0_PA, TSENS1_PA, TSENS2_PA };
static const ULONG               g_TsensCnt[3] = { 15u, 16u, 13u };

static ULONG          g_NumOnlineCpus;
static ULONG          g_ScaleL3     = 1u;
static ULONG          g_ScaleDdr    = 0u; /* MUST stay off: PA_APPS_RSC_DRV2 TCS2 collides with QcomIris (IRIS_OWNED_TCS=2), Adreno750 DRV_IRQ_ENABLE, and stalls ADSP GLINK/GPR */
static ULONG          g_ThermalCap  = 1u;
static LONG           g_MaxTempDc   = 800; /* 80.0 C median junction target */
static ULONG          g_TouchBoost  = 1u;
static ULONG          g_LaunchBoost = 1u;
static ULONG          g_HeteroScale = 1u;

static ULONGLONG      g_QpcFreq     = 19200000ULL;
static volatile ULONGLONG g_TouchBoostUntilQpc;
static volatile ULONGLONG g_TouchRampUntilQpc;
static volatile ULONGLONG g_LaunchBoostUntilQpc;
static volatile ULONGLONG g_LastProcBoostQpc;
static volatile ULONGLONG g_LastIoctlBoostQpc;
static volatile ULONG g_SysLowLatency;
static volatile ULONG g_TouchBoostHits;
static volatile ULONG g_LaunchBoostHits;
static volatile ULONG g_ProcBoostHits;
static volatile ULONG g_IoctlBoostHits;

static PVOID          g_BoostCbObj;
static PVOID          g_BoostCbReg;
static PDEVICE_OBJECT g_CtrlDevObj;

static volatile ULONG g_Ready;
static volatile ULONG g_BootBoost    = 1u;
static volatile ULONG g_DisplayState = 1u;
static volatile ULONG g_PrepTotal;
static volatile ULONG g_PrepAccepted;
static volatile ULONG g_RegAccepted;
static volatile ULONG g_QueryCapsHits;
static volatile ULONG g_QueryPerfCapsHits;
static volatile ULONG g_QueryDiscreteHits;
static volatile ULONG g_QueryDomainHits;
static volatile ULONG g_QueryFeedbackHits;
static volatile ULONG g_PerfCheckHits;
static volatile ULONG g_PerfSetErrors;
static volatile ULONG g_ParkedDrops;
static volatile ULONG g_BoostDrops;

#define SEEN_ID_SLOTS 12u
#define SEEN_ID_LEN   48u
static volatile ULONG g_SeenIdCount;
static char           g_SeenIds[SEEN_ID_SLOTS][SEEN_ID_LEN];

static KEVENT         g_WakeEv;
static PVOID          g_RegDisp;

static CHAR           g_Log[LOG_CAP];
static ULONG          g_LogLen;
static ULONG          g_HeaderLen;

/* ---- Minimal Freestanding Helpers ---- */
void *memset(void *dst, int val, size_t n) {
    volatile unsigned char *p = (volatile unsigned char *)dst;
    while (n--) *p++ = (unsigned char)val;
    return dst;
}

void *memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
    return dst;
}

static VOID LogStr(PCSTR s) {
    while (*s && g_LogLen < LOG_CAP - 1u) g_Log[g_LogLen++] = *s++;
}

static VOID LogU32(ULONG v) {
    CHAR tmp[16];
    ULONG n = 0;
    if (v == 0u) tmp[n++] = '0';
    else while (v && n < 12u) { tmp[n++] = (CHAR)('0' + (v % 10u)); v /= 10u; }
    while (n && g_LogLen < LOG_CAP - 1u) g_Log[g_LogLen++] = tmp[--n];
}

static VOID LogI32(LONG v) {
    if (v < 0) { LogStr("-"); LogU32((ULONG)(-v)); }
    else { LogU32((ULONG)v); }
}

static VOID LogHex32(ULONG v) {
    static const CHAR hex[] = "0123456789ABCDEF";
    LogStr("0x");
    for (int sh = 28; sh >= 0; sh -= 4) {
        if (g_LogLen < LOG_CAP - 1u) g_Log[g_LogLen++] = hex[(v >> sh) & 0xFu];
    }
}

static VOID LogCheckRoll(VOID) {
    if (g_LogLen > LOG_CAP - 512u && g_HeaderLen > 0u && g_HeaderLen < LOG_CAP / 2u) {
        g_LogLen = g_HeaderLen;
        LogStr("--- log rolled ---\r\n");
    }
}

/* PASSIVE_LEVEL ONLY — called from deferred worker thread once NTFS is mounted */
static BOOLEAN LogFlush(VOID) {
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hFile = NULL;
    RtlInitUnicodeString(&path, L"\\??\\C:\\Windows\\tb710pep.log");
    InitObjAttr(&oa, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL);
    memset(&iosb, 0, sizeof(iosb));
    NTSTATUS st = ZwCreateFile(
        &hFile, GENERIC_WRITE | SYNCHRONIZE, &oa, &iosb, NULL,
        FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ, FILE_OVERWRITE_IF,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st) || !hFile) return FALSE;
    LARGE_INTEGER off;
    off.QuadPart = 0;
    ZwWriteFile(hFile, NULL, NULL, NULL, &iosb, g_Log, g_LogLen, &off, NULL);
    ZwClose(hFile);
    return TRUE;
}

static ULONG QueryParamDword(PUNICODE_STRING RegPath, PCWSTR Name, ULONG DefaultVal) {
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL, hSub = NULL;
    UNICODE_STRING subName, valName;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 16];
    ULONG retLen = 0, val = DefaultVal;

    InitObjAttr(&oa, RegPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&hKey, KEY_READ, &oa))) return DefaultVal;

    RtlInitUnicodeString(&subName, L"Parameters");
    InitObjAttr(&oa, &subName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, hKey);
    if (NT_SUCCESS(ZwOpenKey(&hSub, KEY_READ, &oa))) {
        RtlInitUnicodeString(&valName, Name);
        if (NT_SUCCESS(ZwQueryValueKey(hSub, &valName, KeyValuePartialInformation, buf, sizeof(buf), &retLen))) {
            PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
            if (info->Type == REG_DWORD && info->DataLength == 4u) {
                memcpy(&val, info->Data, 4u);
            }
        }
        ZwClose(hSub);
    }
    ZwClose(hKey);
    return val;
}

static ULONG LutRowKhz(ULONG row) {
    ULONG src = (row >> 30) & 3u;
    ULONG lval = row & 0xFFu;
    return src ? (lval * XO_KHZ) : ALT_KHZ;
}

static LONG HwCoreToDomain(ULONG hwCore) {
    switch (hwCore) {
    case 0: case 1: return 0; /* A520  @ 0x17D91000 */
    case 5: case 6: return 1; /* A720h @ 0x17D92000 */
    case 7:         return 2; /* X4    @ 0x17D93000 */
    case 2: case 3: case 4: return 3; /* A720m @ 0x17D94000 */
    default: return -1;
    }
}

static ULONG LowestL3IdxForKhz(ULONG targetKhz) {
    if (!g_L3.Ready || g_L3.Rows == 0u) return 0u;
    ULONG lim = g_L3.Rows - 1u;
    ULONG idx = 0u;
    while (idx < lim && g_L3.Khz[idx] < targetKhz) idx++;
    return idx;
}

static ULONGLONG NowQpc(VOID) {
    return (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
}

/* Lock-free, HIGH_LEVEL-safe L3 update proportional to max active (non-parked) CPU domain clock */
static VOID UpdateL3FromDomains(VOID) {
    if (!g_ScaleL3 || !g_L3.Ready || !g_L3.Base || g_L3.Rows == 0u) return;
    ULONG maxKhz = 0u;
    for (ULONG d = 0u; d < EPSS_NUM_DOM; d++) {
        EPSS_DOM *dom = &g_Dom[d];
        if (!dom->Base || dom->StateCount == 0u || dom->DomainMembers == 0u) continue;
        if (__atomic_load_n(&dom->IdleParked, __ATOMIC_ACQUIRE)) continue;
        ULONG ws = __atomic_load_n(&dom->CurWinState, __ATOMIC_ACQUIRE);
        if (ws >= dom->StateCount) ws = dom->StateCount - 1u;
        ULONG khz = dom->States[ws].FreqKhz;
        if (khz > maxKhz) maxKhz = khz;
    }
    ULONG dispState = __atomic_load_n(&g_DisplayState, __ATOMIC_ACQUIRE);
    ULONG bootBoost = __atomic_load_n(&g_BootBoost, __ATOMIC_ACQUIRE);
    ULONGLONG now = (dispState != 0u && !bootBoost) ? NowQpc() : 0ULL;
    ULONG touchAct  = (dispState != 0u && g_TouchBoost &&
                       now < __atomic_load_n(&g_TouchBoostUntilQpc, __ATOMIC_ACQUIRE)) ? 1u : 0u;
    ULONG launchAct = (dispState != 0u && g_LaunchBoost &&
                       now < __atomic_load_n(&g_LaunchBoostUntilQpc, __ATOMIC_ACQUIRE)) ? 1u : 0u;
    ULONG target = PepComputeL3TargetKhz(dispState, bootBoost, touchAct, launchAct, maxKhz);
    ULONG want = (target == 0u) ? 0u : LowestL3IdxForKhz(target);
    ULONG prev = __atomic_exchange_n(&g_L3.CurIdx, want, __ATOMIC_ACQ_REL);
    if (want != prev) {
        WriteReg32((volatile ULONG *)(g_L3.Base + R_L3_VOTE), want);
    }
}

/* Lock-free, HIGH_LEVEL-safe EPSS domain state write */
static VOID ApplyDomainWinState(EPSS_DOM *dom, ULONG winState, BOOLEAN force) {
    if (!dom || !dom->Base || winState >= dom->StateCount) return;
    ULONG prev = __atomic_exchange_n(&dom->CurWinState, winState, __ATOMIC_ACQ_REL);
    if (force || winState != prev) {
        WriteReg32((volatile ULONG *)(dom->Base + R_PERF_STATE), dom->States[winState].HwIdx);
        UpdateL3FromDomains();
    }
}

/* Lock-free PASSIVE_LEVEL frequency drop that never stomps a concurrent PERF_SET_STATE */
static BOOLEAN DropDomainIfUnchanged(
    EPSS_DOM *dom, ULONG expectedCur, ULONG targetWin, ULONG expectedSetHits, BOOLEAN resetReq)
{
    if (!dom || !dom->Base || targetWin >= dom->StateCount || targetWin <= expectedCur) return FALSE;
    if (__atomic_load_n(&dom->PerfSetHits, __ATOMIC_ACQUIRE) != expectedSetHits) return FALSE;
    ULONG cur = expectedCur;
    if (!__atomic_compare_exchange_n(&dom->CurWinState, &cur, targetWin, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return FALSE;
    }
    if (resetReq) {
        __atomic_store_n(&dom->ReqWinState, targetWin, __ATOMIC_RELEASE);
    }
    WriteReg32((volatile ULONG *)(dom->Base + R_PERF_STATE), dom->States[targetWin].HwIdx);
    /* If PERF_SET_STATE raced while preempted, re-assert its newer hardware state */
    ULONG latest = __atomic_load_n(&dom->CurWinState, __ATOMIC_ACQUIRE);
    if (latest != targetWin && latest < dom->StateCount) {
        WriteReg32((volatile ULONG *)(dom->Base + R_PERF_STATE), dom->States[latest].HwIdx);
    }
    UpdateL3FromDomains();
    return TRUE;
}

static ULONG ReadDomainLiveMhz(const EPSS_DOM *dom) {
    if (!dom || !dom->Base || dom->StateCount == 0u) return 0u;
    ULONG lval = ReadReg32((volatile ULONG *)(dom->Base + R_DOMAIN_STATE)) & 0xFFu;
    ULONG mhz = (lval * XO_KHZ + 500u) / 1000u;
    ULONG minMhz = dom->States[dom->StateCount - 1u].FreqMhz;
    ULONG maxMhz = dom->States[0].FreqMhz;
    if (mhz >= minMhz && mhz <= maxMhz + 50u) {
        return mhz;
    }
    ULONG ws = __atomic_load_n(&dom->CurWinState, __ATOMIC_ACQUIRE);
    if (ws >= dom->StateCount) ws = dom->StateCount - 1u;
    return dom->States[ws].FreqMhz;
}

static VOID AtomicExtendU64(volatile ULONGLONG *target, ULONGLONG newVal) {
    ULONGLONG cur = __atomic_load_n(target, __ATOMIC_ACQUIRE);
    while (newVal > cur) {
        if (__atomic_compare_exchange_n(target, &cur, newVal, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            break;
        }
    }
}

/* Compute active boost/latency floor for a domain (StateCount = no active floor). */
static ULONG ComputeDomainFloorWinState(const EPSS_DOM *dom, ULONGLONG now) {
    /* During initial boot window, ignore transient display-off modesets so ADSP/Explorer never starve at 365 MHz. */
    if (__atomic_load_n(&g_BootBoost, __ATOMIC_ACQUIRE)) {
        return dom->BootFloorWinState;
    }
    if (__atomic_load_n(&g_DisplayState, __ATOMIC_ACQUIRE) == 0u) {
        return dom->StateCount;
    }
    ULONG fLaunch = (now < __atomic_load_n(&g_LaunchBoostUntilQpc, __ATOMIC_ACQUIRE))
                    ? dom->LaunchFloorWinState : dom->StateCount;
    ULONG fTouch = dom->StateCount;
    if (g_TouchBoost) {
        if (now < __atomic_load_n(&g_TouchBoostUntilQpc, __ATOMIC_ACQUIRE)) {
            fTouch = dom->TouchFloorWinState;
        } else if (now < __atomic_load_n(&g_TouchRampUntilQpc, __ATOMIC_ACQUIRE)) {
            fTouch = dom->TouchRampWinState;
        }
    }
    ULONG fLat = (g_TouchBoost && __atomic_load_n(&g_SysLowLatency, __ATOMIC_ACQUIRE))
                 ? dom->LatencyFloorWinState : dom->StateCount;
    return PepPickStrongestFloor(dom->StateCount, dom->StateCount, fLaunch, fTouch, fLat);
}

/* Lock-free 0 ms EPSS boost kick on touch/launch (respects thermal cap). */
static VOID KickDomainToFloor(EPSS_DOM *dom, ULONG floorWin, BOOLEAN skipIfParked) {
    if (!dom || !dom->Base || floorWin >= dom->StateCount || dom->DomainMembers == 0u) return;
    if (skipIfParked && __atomic_load_n(&dom->IdleParked, __ATOMIC_ACQUIRE)) return;
    ULONG tcap = __atomic_load_n(&dom->ThermCapWinState, __ATOMIC_ACQUIRE);
    if (tcap >= dom->StateCount) tcap = dom->StateCount - 1u;
    ULONG want = (floorWin < tcap) ? tcap : floorWin;
    ULONG cur = __atomic_load_n(&dom->CurWinState, __ATOMIC_ACQUIRE);
    if (cur > want) {
        __atomic_store_n(&dom->BoostRaised, 1u, __ATOMIC_RELEASE);
        ApplyDomainWinState(dom, want, FALSE);
    }
}

/* Non-paged, DISPATCH_LEVEL-safe boost callback (\Callback\Tb710PepBoost). */
static VOID PepBoostCallback(PVOID Context, PVOID Argument1, PVOID Argument2) {
    (void)Context;
    if (!__atomic_load_n(&g_Ready, __ATOMIC_ACQUIRE)) return;

    ULONG kind = (ULONG)(ULONG_PTR)Argument1;
    ULONG durMs = (ULONG)(ULONG_PTR)Argument2;

    if (kind == TB710_BOOST_CLEAR) {
        __atomic_store_n(&g_TouchBoostUntilQpc, 0ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&g_TouchRampUntilQpc, 0ULL, __ATOMIC_RELEASE);
        __atomic_store_n(&g_LaunchBoostUntilQpc, 0ULL, __ATOMIC_RELEASE);
        return;
    }
    if (!g_TouchBoost || __atomic_load_n(&g_DisplayState, __ATOMIC_ACQUIRE) == 0u) return;

    ULONGLONG now = NowQpc();
    if (kind == TB710_BOOST_TOUCH) {
        if (durMs < 50u || durMs > 1000u) durMs = TOUCH_BOOST_DEF_MS;
        ULONGLONG until = now + (g_QpcFreq * (ULONGLONG)durMs) / 1000ULL;
        ULONGLONG ramp  = until + (g_QpcFreq * (ULONGLONG)TOUCH_RAMP_MS) / 1000ULL;
        AtomicExtendU64(&g_TouchBoostUntilQpc, until);
        AtomicExtendU64(&g_TouchRampUntilQpc, ramp);
        __atomic_fetch_add(&g_TouchBoostHits, 1u, __ATOMIC_RELAXED);
        /* Kick active A720 domains (DOM1/DOM3) and A520 (DOM0) to sweet spot; skip parked domains & X4. */
        KickDomainToFloor(&g_Dom[3], g_Dom[3].TouchFloorWinState, TRUE);
        KickDomainToFloor(&g_Dom[1], g_Dom[1].TouchFloorWinState, TRUE);
        KickDomainToFloor(&g_Dom[0], g_Dom[0].TouchFloorWinState, TRUE);
        UpdateL3FromDomains();
        if (g_ScaleDdr && g_Ddr.Ready && g_Ddr.CurIdx < 5u) {
            KeSetEvent(&g_WakeEv, IO_NO_INCREMENT, FALSE);
        }
    } else if (kind == TB710_BOOST_LAUNCH) {
        if (!g_LaunchBoost) return;
        if (durMs < 100u || durMs > 2000u) durMs = LAUNCH_BOOST_DEF_MS;
        ULONGLONG until = now + (g_QpcFreq * (ULONGLONG)durMs) / 1000ULL;
        AtomicExtendU64(&g_LaunchBoostUntilQpc, until);
        __atomic_fetch_add(&g_LaunchBoostHits, 1u, __ATOMIC_RELAXED);
        for (ULONG d = 0u; d < EPSS_NUM_DOM; d++) {
            KickDomainToFloor(&g_Dom[d], g_Dom[d].LaunchFloorWinState, FALSE);
        }
        UpdateL3FromDomains();
        if (g_ScaleDdr && g_Ddr.Ready && g_Ddr.CurIdx < 6u) {
            KeSetEvent(&g_WakeEv, IO_NO_INCREMENT, FALSE);
        }
    }
}

/* Broadcast boost to all \Callback\Tb710PepBoost listeners (CPU tb710pep + GPU Adreno750). */
static VOID PepNotifyBoost(ULONG kind, ULONG durMs) {
    if (g_BoostCbObj && g_BoostCbReg) {
        ExNotifyCallback(g_BoostCbObj, (PVOID)(ULONG_PTR)kind, (PVOID)(ULONG_PTR)durMs);
    } else {
        PepBoostCallback(NULL, (PVOID)(ULONG_PTR)kind, (PVOID)(ULONG_PTR)durMs);
    }
}

/* Kernel cold-launch detector (PASSIVE_LEVEL): boosts interactive Session >= 1 app starts at t=0ms. */
static VOID PepProcessNotify(HANDLE ParentId, HANDLE ProcessId, BOOLEAN Create) {
    (void)ParentId;
    if (!Create || !__atomic_load_n(&g_Ready, __ATOMIC_ACQUIRE)) return;
    if (!g_LaunchBoost || __atomic_load_n(&g_BootBoost, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&g_DisplayState, __ATOMIC_ACQUIRE) == 0u) {
        return;
    }
    PVOID proc = NULL;
    if (!NT_SUCCESS(PsLookupProcessByProcessId(ProcessId, &proc)) || !proc) return;
    ULONG sess = PsGetProcessSessionId(proc);
    BOOLEAN boost = (sess > 0u) && !PepIsBackgroundImageName(PsGetProcessImageFileName(proc));
    ObfDereferenceObject(proc);
    if (!boost) return;

    ULONGLONG now = NowQpc();
    ULONGLONG prev = __atomic_load_n(&g_LastProcBoostQpc, __ATOMIC_ACQUIRE);
    if (!PepShouldFireCooldown(now, prev, g_QpcFreq, 1200u)) return;
    if (__atomic_compare_exchange_n(&g_LastProcBoostQpc, &prev, now, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        __atomic_fetch_add(&g_ProcBoostHits, 1u, __ATOMIC_RELAXED);
        PepNotifyBoost(TB710_BOOST_LAUNCH, 900u);
    }
}

/* Control device dispatch (\Device\Tb710Pep -> \\.\Tb710Pep) for foreground-switch LaunchBoost */
static NTSTATUS PepDispatchCreateClose(PDEVICE_OBJECT DevObj, PIRP Irp) {
    (void)DevObj;
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0u;
    IofCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS PepDispatchIoctl(PDEVICE_OBJECT DevObj, PIRP Irp) {
    (void)DevObj;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS st = STATUS_INVALID_DEVICE_REQUEST;

    if (sp && sp->Parameters.DeviceIoControl.IoControlCode == IOCTL_TB710PEP_BOOST) {
        if (sp->Parameters.DeviceIoControl.InputBufferLength == sizeof(TB710_BOOST_REQ) &&
            Irp->SystemBuffer != NULL) {
            const TB710_BOOST_REQ *req = (const TB710_BOOST_REQ *)Irp->SystemBuffer;
            if (req->Kind == TB710_BOOST_TOUCH || req->Kind == TB710_BOOST_LAUNCH) {
                ULONG dur = req->DurMs;
                if (dur < 100u) dur = 100u;
                if (dur > 1500u) dur = 1500u;
                ULONGLONG now = NowQpc();
                ULONGLONG prev = __atomic_load_n(&g_LastIoctlBoostQpc, __ATOMIC_ACQUIRE);
                if (PepShouldFireCooldown(now, prev, g_QpcFreq, 150u) &&
                    __atomic_compare_exchange_n(&g_LastIoctlBoostQpc, &prev, now, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                    __atomic_fetch_add(&g_IoctlBoostHits, 1u, __ATOMIC_RELAXED);
                    PepNotifyBoost(req->Kind, dur);
                }
                st = STATUS_SUCCESS;
            } else {
                st = STATUS_INVALID_PARAMETER;
            }
        } else {
            st = STATUS_INVALID_PARAMETER;
        }
    }

    Irp->IoStatus.Status = st;
    Irp->IoStatus.Information = 0u;
    IofCompleteRequest(Irp, IO_NO_INCREMENT);
    return st;
}

/* ---- PoFx PEP Callbacks (Non-Paged, Lock-Free, IRQL <= HIGH_LEVEL) ---- */

static PEP_CPU_SLOT *LookupCpuByDeviceId(PCUNICODE_STRING DeviceId) {
    if (!DeviceId || !DeviceId->Buffer || (DeviceId->Length & 1u) ||
        DeviceId->Length == 0u || DeviceId->Length > DeviceId->MaximumLength) {
        return NULL;
    }
    int32_t hw = PepParseAcpiCpuDeviceId(DeviceId->Buffer, (ULONG)(DeviceId->Length >> 1));
    if (hw < 0 || hw >= (int32_t)MAX_HW_CORES) return NULL;
    PEP_CPU_SLOT *slot = &g_Cpu[hw];
    if (!__atomic_load_n(&slot->Online, __ATOMIC_ACQUIRE)) return NULL;
    return slot;
}

static PEP_CPU_SLOT *LookupCpuByHandle(PVOID Handle) {
    if (!Handle) return NULL;
    for (ULONG i = 0u; i < MAX_HW_CORES; i++) {
        if (Handle == &g_Cpu[i] && __atomic_load_n(&g_Cpu[i].Registered, __ATOMIC_ACQUIRE)) {
            return &g_Cpu[i];
        }
    }
    return NULL;
}

static BOOLEAN RegistrationValid(const PEP_DEVICE_REGISTER_V2 *reg) {
    if (!reg || reg->ComponentCount > 1u) return FALSE;
    if (reg->ComponentCount == 0u) return TRUE;
    const PEP_COMPONENT_V2 *comp = reg->Components[0];
    return comp && comp->Flags == 0ULL && comp->DeepestWakeableIdleState == 0u &&
           comp->IdleStateCount == 1u && comp->IdleStates != NULL;
}

static VOID RecordSeenDeviceId(PCUNICODE_STRING DeviceId) {
    if (!DeviceId || !DeviceId->Buffer || DeviceId->Length == 0u) return;
    ULONG idx = __atomic_fetch_add(&g_SeenIdCount, 1u, __ATOMIC_RELAXED);
    if (idx >= SEEN_ID_SLOTS) return;
    ULONG n = (ULONG)(DeviceId->Length >> 1);
    if (n >= SEEN_ID_LEN) n = SEEN_ID_LEN - 1u;
    for (ULONG i = 0u; i < n; i++) {
        USHORT ch = DeviceId->Buffer[i];
        g_SeenIds[idx][i] = (ch >= 0x20u && ch < 0x7Fu) ? (char)ch : '?';
    }
    g_SeenIds[idx][n] = '\0';
}

static BOOLEAN PepAcceptDeviceNotification(ULONG Notification, PVOID Data) {
    if (!Data || !__atomic_load_n(&g_Ready, __ATOMIC_ACQUIRE)) return FALSE;

    switch (Notification) {
    case PEP_DPM_PREPARE_DEVICE: {
        PPEP_PREPARE_DEVICE req = (PPEP_PREPARE_DEVICE)Data;
        __atomic_fetch_add(&g_PrepTotal, 1u, __ATOMIC_RELAXED);
        RecordSeenDeviceId(req->DeviceId);
        PEP_CPU_SLOT *slot = LookupCpuByDeviceId(req->DeviceId);
        if (!slot) {
            /* Mandatory PoFx contract: return TRUE even when DeviceAccepted == FALSE (else 0xA0/0x605) */
            req->DeviceAccepted = FALSE;
            return TRUE;
        }
        __atomic_store_n(&slot->Prepared, 1u, __ATOMIC_RELEASE);
        req->DeviceAccepted = TRUE;
        __atomic_fetch_add(&g_PrepAccepted, 1u, __ATOMIC_RELAXED);
        return TRUE;
    }
    case PEP_DPM_ABANDON_DEVICE: {
        PPEP_ABANDON_DEVICE req = (PPEP_ABANDON_DEVICE)Data;
        PEP_CPU_SLOT *slot = LookupCpuByDeviceId(req->DeviceId);
        if (!slot) {
            req->DeviceAccepted = FALSE;
            return TRUE;
        }
        __atomic_store_n(&slot->Prepared, 0u, __ATOMIC_RELEASE);
        req->DeviceAccepted = TRUE;
        return TRUE;
    }
    case PEP_DPM_REGISTER_DEVICE: {
        PPEP_REGISTER_DEVICE_V2 req = (PPEP_REGISTER_DEVICE_V2)Data;
        PEP_CPU_SLOT *slot = LookupCpuByDeviceId(req->DeviceId);
        if (!slot) {
            req->DeviceHandle = NULL;
            req->DeviceAccepted = PepDeviceNotAccepted;
            return TRUE;
        }
        req->DeviceHandle = NULL;
        req->DeviceAccepted = PepDeviceNotAccepted;
        if (req->KernelHandle && RegistrationValid(req->Register) &&
            __atomic_load_n(&slot->Prepared, __ATOMIC_ACQUIRE)) {
            ULONG expected = 0u;
            if (__atomic_compare_exchange_n(&slot->Registered, &expected, 1u, FALSE, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                slot->KernelHandle = req->KernelHandle;
                req->DeviceHandle = (PVOID)slot;
                req->DeviceAccepted = PepDeviceAccepted;
                __atomic_fetch_add(&g_RegAccepted, 1u, __ATOMIC_RELAXED);
            }
        }
        return TRUE;
    }
    case PEP_DPM_UNREGISTER_DEVICE: {
        PPEP_UNREGISTER_DEVICE req = (PPEP_UNREGISTER_DEVICE)Data;
        PEP_CPU_SLOT *slot = LookupCpuByHandle(req->DeviceHandle);
        if (!slot) return FALSE;
        __atomic_store_n(&slot->Registered, 0u, __ATOMIC_RELEASE);
        slot->KernelHandle = NULL;
        return TRUE;
    }
    case PEP_DPM_WORK: {
        PPEP_WORK req = (PPEP_WORK)Data;
        req->NeedWork = FALSE;
        return TRUE;
    }
    case PEP_DPM_SYSTEM_LATENCY_UPDATE: {
        PPEP_SYSTEM_LATENCY lat = (PPEP_SYSTEM_LATENCY)Data;
        ULONG low = (lat->Latency > 0ULL && lat->Latency <= SYS_LATENCY_THRESH) ? 1u : 0u;
        __atomic_store_n(&g_SysLowLatency, low, __ATOMIC_RELEASE);
        return TRUE;
    }
    default:
        return FALSE;
    }
}

static BOOLEAN PepAcceptProcessorNotification(PVOID Handle, ULONG Notification, PVOID Data) {
    if (!__atomic_load_n(&g_Ready, __ATOMIC_ACQUIRE)) return FALSE;

    /* System-wide PPM notifications may arrive with Handle == NULL */
    if (Notification == PEP_NOTIFY_PPM_PERF_CHECK_COMPLETE) {
        __atomic_fetch_add(&g_PerfCheckHits, 1u, __ATOMIC_RELAXED);
        return TRUE;
    }
    if (Notification == PEP_NOTIFY_PPM_QUERY_VETO_REASONS) {
        if (!Data) return FALSE;
        ((PPEP_PPM_QUERY_VETO_REASONS)Data)->VetoReasonCount = 0u;
        return TRUE;
    }
    if (Notification == PEP_NOTIFY_PPM_ENTER_SYSTEM_STATE) {
        return TRUE;
    }
    if (Notification == PEP_NOTIFY_PPM_RESUME_FROM_SYSTEM_STATE) {
        /* Re-assert current EPSS CPU & L3 states after system resume */
        for (ULONG d = 0u; d < EPSS_NUM_DOM; d++) {
            EPSS_DOM *dom = &g_Dom[d];
            if (dom->Base && dom->StateCount > 0u && dom->DomainMembers > 0u) {
                ULONG ws = __atomic_load_n(&dom->CurWinState, __ATOMIC_ACQUIRE);
                if (ws < dom->StateCount) {
                    WriteReg32((volatile ULONG *)(dom->Base + R_PERF_STATE), dom->States[ws].HwIdx);
                }
            }
        }
        if (g_ScaleL3 && g_L3.Ready && g_L3.Base) {
            ULONG l3 = __atomic_load_n(&g_L3.CurIdx, __ATOMIC_ACQUIRE);
            if (l3 < g_L3.Rows) WriteReg32((volatile ULONG *)(g_L3.Base + R_L3_VOTE), l3);
        }
        return TRUE;
    }

    if (!Data) return FALSE;
    PEP_CPU_SLOT *slot = LookupCpuByHandle(Handle);
    if (!slot || slot->DomainId >= EPSS_NUM_DOM) return FALSE;
    EPSS_DOM *dom = &g_Dom[slot->DomainId];
    if (!dom->Base || dom->StateCount < 2u || dom->StateCount > 255u) return FALSE;

    switch (Notification) {
    case PEP_NOTIFY_PPM_QUERY_CAPABILITIES: {
        PPEP_PPM_QUERY_CAPABILITIES caps = (PPEP_PPM_QUERY_CAPABILITIES)Data;
        memset(caps, 0, sizeof(*caps));
        caps->FeedbackCounterCount = 1u;
        caps->IdleStateCount = 0u; /* Leave ACPI _LPI idle states to inbox FxPPM */
        caps->PerformanceStatesSupported = TRUE;
        caps->ParkingSupported = FALSE;
        caps->DiscretePerformanceStateCount = (UCHAR)dom->StateCount;
        __atomic_fetch_add(&g_QueryCapsHits, 1u, __ATOMIC_RELAXED);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_FEEDBACK_COUNTERS: {
        PPEP_PPM_QUERY_FEEDBACK_COUNTERS q = (PPEP_PPM_QUERY_FEEDBACK_COUNTERS)Data;
        if (q->Count != 1u) return FALSE;
        q->Counters[0].Flags = 0u; /* Instantaneous, Frequency, Non-Affinitized */
        q->Counters[0].NominalRate = dom->States[0].FreqMhz;
        __atomic_fetch_add(&g_QueryFeedbackHits, 1u, __ATOMIC_RELAXED);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_FEEDBACK_READ: {
        PPEP_PPM_FEEDBACK_READ q = (PPEP_PPM_FEEDBACK_READ)Data;
        if (q->CounterIndex != 0u) return FALSE;
        q->InstantaneousValue = (ULONGLONG)ReadDomainLiveMhz(dom);
        __atomic_fetch_add(&dom->FeedbackHits, 1u, __ATOMIC_RELAXED);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_PERF_CAPABILITIES: {
        PPEP_PPM_QUERY_PERF_CAPABILITIES caps = (PPEP_PPM_QUERY_PERF_CAPABILITIES)Data;
        caps->HighestPerformance         = dom->States[0].Perf;
        caps->NominalPerformance         = dom->States[0].Perf;
        caps->LowestNonlinearPerformance = dom->States[dom->LowestNonlinearIdx].Perf;
        caps->LowestPerformance          = dom->States[dom->StateCount - 1u].Perf;
        caps->DomainId                   = dom->DomainId;
        caps->DomainMembers              = dom->DomainMembers;
        __atomic_fetch_add(&g_QueryPerfCapsHits, 1u, __ATOMIC_RELAXED);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_PERF_CONSTRAINTS: {
        PPEP_PPM_PERF_CONSTRAINTS c = (PPEP_PPM_PERF_CONSTRAINTS)Data;
        ULONG tcap = __atomic_load_n(&dom->ThermCapWinState, __ATOMIC_ACQUIRE);
        if (tcap >= dom->StateCount) tcap = dom->StateCount - 1u;
        c->GuaranteedPerformanceLimit = dom->States[tcap].Perf;
        c->LimitReasons = (tcap > 0u) ? PERFORMANCE_LIMIT_THERMAL : 0u;
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_DISCRETE_PERF_STATES: {
        PPEP_PPM_QUERY_DISCRETE_PERF_STATES q = (PPEP_PPM_QUERY_DISCRETE_PERF_STATES)Data;
        if (!q->States || q->Count != dom->StateCount) return FALSE;
        for (ULONG i = 0u; i < dom->StateCount; i++) {
            memset(&q->States[i], 0, sizeof(q->States[i]));
            q->States[i].Performance = dom->States[i].Perf;
            q->States[i].Frequency   = dom->States[i].FreqMhz;
        }
        __atomic_fetch_add(&g_QueryDiscreteHits, 1u, __ATOMIC_RELAXED);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_DOMAIN_INFO: {
        PPEP_PPM_QUERY_DOMAIN_INFO q = (PPEP_PPM_QUERY_DOMAIN_INFO)Data;
        memset(q, 0, sizeof(*q));
        q->DomainId = dom->DomainId;
        q->CoordinationType = PROCESSOR_DOMAIN_COORDINATION_SW_ANY;
        q->WorstCaseTransitionLatency = 1000u; /* 100 us in 100ns units */
        __atomic_fetch_add(&g_QueryDomainHits, 1u, __ATOMIC_RELAXED);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_PERF_SET_STATE: {
        PPEP_PPM_PERF_SET_STATE req = (PPEP_PPM_PERF_SET_STATE)Data;
        ULONG tcap = __atomic_load_n(&dom->ThermCapWinState, __ATOMIC_ACQUIRE);
        ULONG floorWin = ComputeDomainFloorWinState(dom, NowQpc());
        uint32_t reqWin = 0u;
        if (!PepSelectDiscreteState(dom->StateCount,
                                    req->MinimumPerformanceState,
                                    req->MaximumPerformanceState,
                                    req->DesiredPerformanceState,
                                    dom->StateCount, 0u, &reqWin)) {
            __atomic_fetch_add(&g_PerfSetErrors, 1u, __ATOMIC_RELAXED);
            return FALSE;
        }
        __atomic_store_n(&dom->IdleParked, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&dom->ReqWinState, reqWin, __ATOMIC_RELEASE);
        if (floorWin >= dom->StateCount || reqWin <= floorWin) {
            __atomic_store_n(&dom->BoostRaised, 0u, __ATOMIC_RELEASE);
        }
        ULONG uncapped = PepApplyFloorAndCap(dom->StateCount, reqWin, floorWin, 0u);
        ULONG sel = PepApplyFloorAndCap(dom->StateCount, reqWin, floorWin, tcap);
        if (sel > uncapped) {
            __atomic_store_n(&dom->ThermClamped, 1u, __ATOMIC_RELEASE);
        }
        ApplyDomainWinState(dom, sel, FALSE);
        __atomic_fetch_add(&dom->PerfSetHits, 1u, __ATOMIC_RELAXED);
        return TRUE;
    }
    case PEP_NOTIFY_PPM_QUERY_PERF_EPP_SUPPORT:
        ((PPEP_PPM_QUERY_PERF_EPP_SUPPORT)Data)->EnergyPerformancePreferenceSupported = FALSE;
        return TRUE;
    case PEP_NOTIFY_PPM_QUERY_AUTONOMOUS_SUPPORT:
        ((PPEP_PPM_QUERY_PERF_AUTONOMOUS_SUPPORT)Data)->AutonomousCapability =
            PROCESSOR_AUTONOMOUS_CAPABILITY_UNSUPPORTED;
        return TRUE;
    default:
        return FALSE;
    }
}

/* ---- SM8650 CMD-DB + RPMh RSC DRV2 TCS2 DDR Scaler (PASSIVE_LEVEL only) ---- */
static USHORT CmdDbRead16(const volatile UCHAR *p) {
    return (USHORT)((USHORT)p[0] | ((USHORT)p[1] << 8));
}

static ULONG CmdDbRead32(const volatile UCHAR *p) {
    return (ULONG)CmdDbRead16(p) | ((ULONG)CmdDbRead16(p + 2) << 16);
}

static BOOLEAN CmdDbLookupBcm(const volatile UCHAR *db, PCSTR name, BCM_INFO *out) {
    memset(out, 0, sizeof(*out));
    if (!db || CmdDbRead32(db + 4u) != 0x0C0330DBu) return FALSE;
    UCHAR key[8];
    memset(key, 0, sizeof(key));
    for (ULONG i = 0; i < 8u && name[i]; i++) key[i] = (UCHAR)name[i];

    for (ULONG s = 0; s < 8u; s++) {
        const volatile UCHAR *r = db + 8u + 16u * s;
        if (CmdDbRead16(r) == 0u) break;
        ULONG hOff = 144u + (ULONG)CmdDbRead16(r + 2u);
        ULONG dOff = 144u + (ULONG)CmdDbRead16(r + 4u);
        ULONG cnt  = (ULONG)CmdDbRead16(r + 6u);
        if (hOff + 24u * cnt > SZ_CMD_DB) continue;
        for (ULONG j = 0; j < cnt; j++) {
            const volatile UCHAR *e = db + hOff + 24u * j;
            BOOLEAN match = TRUE;
            for (ULONG k = 0; k < 8u; k++) {
                if (e[k] != key[k]) { match = FALSE; break; }
            }
            if (!match) continue;
            ULONG addr = CmdDbRead32(e + 16u);
            ULONG alen = (ULONG)CmdDbRead16(e + 20u);
            ULONG absOff = dOff + (ULONG)CmdDbRead16(e + 22u);
            if (addr != 0u && alen >= 8u && absOff + 8u <= SZ_CMD_DB) {
                ULONG unit = CmdDbRead32(db + absOff);
                USHORT wid = CmdDbRead16(db + absOff + 4u);
                UCHAR vcd  = db[absOff + 6u];
                if (unit >= 1000u && wid >= 1u && wid <= 64u) {
                    out->Addr = addr; out->Unit = unit; out->Width = wid; out->Vcd = vcd; out->Valid = 1u;
                    return TRUE;
                }
            }
            return FALSE;
        }
    }
    return FALSE;
}

static BOOLEAN RpmhSendTcs2(ULONG addr, ULONG data) {
    if (!g_Ddr.RscBase || addr == 0u) return FALSE;
    PUCHAR rsc = g_Ddr.RscBase;
    const ULONG tcsBit = (1u << RSC_CPU_TCS_IDX);
    const ULONG top    = RSC_TCS_TOP;
    const ULONG base   = top + RSC_TCS_STRIDE * RSC_CPU_TCS_IDX;
    const ULONG rWait  = (g_Ddr.DrvMajor >= 3u) ? 0x20u : 0x10u;
    const ULONG rCtrl  = (g_Ddr.DrvMajor >= 3u) ? 0x24u : 0x14u;
    const ULONG rStat  = (g_Ddr.DrvMajor >= 3u) ? 0x28u : 0x18u;
    const ULONG rCmdEn = (g_Ddr.DrvMajor >= 3u) ? 0x2Cu : 0x1Cu;
    const ULONG rMsgId = (g_Ddr.DrvMajor >= 3u) ? 0x34u : 0x30u;
    const ULONG rAddr  = (g_Ddr.DrvMajor >= 3u) ? 0x38u : 0x34u;
    const ULONG rData  = (g_Ddr.DrvMajor >= 3u) ? 0x3Cu : 0x38u;

    for (ULONG i = 0; i < 200u; i++) {
        if (ReadReg32((volatile ULONG *)(rsc + base + rStat)) & 1u) break;
        KeStallExecutionProcessor(10u);
    }
    if (!(ReadReg32((volatile ULONG *)(rsc + base + rStat)) & 1u)) return FALSE;

    ULONG irqEn = ReadReg32((volatile ULONG *)(rsc + top));
    if (!(irqEn & tcsBit)) WriteReg32((volatile ULONG *)(rsc + top), irqEn | tcsBit);

    WriteReg32((volatile ULONG *)(rsc + base + rCtrl),  0u);
    WriteReg32((volatile ULONG *)(rsc + top  + 0x08u),  tcsBit);
    WriteReg32((volatile ULONG *)(rsc + base + rCmdEn), 0u);
    WriteReg32((volatile ULONG *)(rsc + base + rMsgId), 8u | (1u << 8) | (1u << 16));
    WriteReg32((volatile ULONG *)(rsc + base + rAddr),  addr);
    WriteReg32((volatile ULONG *)(rsc + base + rData),  data);
    WriteReg32((volatile ULONG *)(rsc + base + rWait),  1u);
    WriteReg32((volatile ULONG *)(rsc + base + rCmdEn), 1u);

    ULONG c = ReadReg32((volatile ULONG *)(rsc + base + rCtrl));
    c &= ~(1u << 24); WriteReg32((volatile ULONG *)(rsc + base + rCtrl), c); (void)ReadReg32((volatile ULONG *)(rsc + base + rCtrl));
    c &= ~(1u << 16); WriteReg32((volatile ULONG *)(rsc + base + rCtrl), c); (void)ReadReg32((volatile ULONG *)(rsc + base + rCtrl));
    c |=  (1u << 16); WriteReg32((volatile ULONG *)(rsc + base + rCtrl), c); (void)ReadReg32((volatile ULONG *)(rsc + base + rCtrl));
    c |=  (1u << 24); WriteReg32((volatile ULONG *)(rsc + base + rCtrl), c);

    BOOLEAN acked = FALSE;
    for (ULONG i = 0; i < 500u; i++) {
        if (ReadReg32((volatile ULONG *)(rsc + top + 0x04u)) & tcsBit) { acked = TRUE; break; }
        KeStallExecutionProcessor(10u);
    }
    WriteReg32((volatile ULONG *)(rsc + top  + 0x08u), tcsBit);
    WriteReg32((volatile ULONG *)(rsc + base + rCtrl), 0u);
    WriteReg32((volatile ULONG *)(rsc + base + rCmdEn), 0u);
    return acked;
}

static ULONG BcmComputeVote(ULONG bwKbps, ULONG busWidth, const BCM_INFO *bcm) {
    if (bwKbps == 0u || busWidth == 0u || !bcm->Valid || bcm->Unit == 0u) return 0u;
    ULONGLONG peak = ((ULONGLONG)bwKbps * (ULONGLONG)bcm->Width + (ULONGLONG)busWidth - 1ULL) / (ULONGLONG)busWidth;
    peak = (peak * 1000ULL + (ULONGLONG)bcm->Unit - 1ULL) / (ULONGLONG)bcm->Unit;
    if (peak < 1ULL) peak = 1ULL;
    if (peak > (ULONGLONG)BCM_VOTE_MASK) peak = (ULONGLONG)BCM_VOTE_MASK;
    return (ULONG)peak;
}

static VOID SetDdrIdx(ULONG idx) {
    if (!g_Ddr.Ready) return;
    if (idx >= DDR_NUM_LEVELS) idx = DDR_NUM_LEVELS - 1u;
    if (idx == g_Ddr.CurIdx) return;

    ULONG bw = g_DdrBwKbps[idx];
    ULONG vSh0 = BcmComputeVote(bw, 16u, &g_Ddr.Sh0);
    ULONG vMc0 = BcmComputeVote(bw,  4u, &g_Ddr.Mc0);
    ULONG cmdSh0 = BCM_TCS_COMMIT | BCM_TCS_VALID | ((((vSh0 + 3u) / 4u) & BCM_VOTE_MASK) << 14) | (vSh0 & BCM_VOTE_MASK);
    ULONG cmdMc0 = BCM_TCS_COMMIT | BCM_TCS_VALID | ((((vMc0 + 3u) / 4u) & BCM_VOTE_MASK) << 14) | (vMc0 & BCM_VOTE_MASK);

    if (RpmhSendTcs2(g_Ddr.Sh0.Addr, cmdSh0) && RpmhSendTcs2(g_Ddr.Mc0.Addr, cmdMc0)) {
        g_Ddr.CurIdx = idx;
    } else {
        g_Ddr.FailCount++;
    }
}

static LONG ReadHottestTsensDc(VOID) {
    LONG best = -2000;
    for (ULONG b = 0u; b < 3u; b++) {
        if (!g_Tsens[b]) continue;
        for (ULONG s = 0u; s < g_TsensCnt[b]; s++) {
            ULONG v = ReadReg32((volatile ULONG *)(g_Tsens[b] + TSENS_S0_OFF + 4u * s));
            if (!(v & (1u << 21))) continue;
            LONG t = (LONG)(v & 0xFFFu);
            if (t & 0x800) t -= 0x1000;
            if (t >= -200 && t <= 1250 && t > best) best = t;
        }
    }
    return best;
}

static NTSTATUS DisplayStateCb(LPCGUID SettingGuid, PVOID Value, ULONG ValueLength, PVOID Context) {
    (void)SettingGuid; (void)Context;
    if (Value && ValueLength >= sizeof(ULONG)) {
        ULONG st = *(const ULONG *)Value;
        __atomic_store_n(&g_DisplayState, st, __ATOMIC_RELEASE);
        if (st == 0u) {
            __atomic_store_n(&g_TouchBoostUntilQpc, 0ULL, __ATOMIC_RELEASE);
            __atomic_store_n(&g_TouchRampUntilQpc, 0ULL, __ATOMIC_RELEASE);
            __atomic_store_n(&g_LaunchBoostUntilQpc, 0ULL, __ATOMIC_RELEASE);
            UpdateL3FromDomains();
        }
        KeSetEvent(&g_WakeEv, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_SUCCESS;
}

/* ---- Low-rate PASSIVE_LEVEL Maintenance Thread (TSENS, DDR, Deferred Logging) ---- */
static VOID MaintThread(PVOID Ctx) {
    (void)Ctx;
    LONG tRing[3] = { 400, 400, 400 };
    ULONG tRingPos = 0u;
    LONG hottestDc = 400;
    LONG peakRawDc = -2000;
    ULONG thermBudget = 1000u;
    ULONG msSinceTemp = 500u;
    ULONG msSinceLog = 0u;
    ULONG bootMs = 0u;
    ULONG tickNum = 0u;
    BOOLEAN headerFlushed = FALSE;
    ULONG prevSet[EPSS_NUM_DOM] = { 0u, 0u, 0u, 0u };
    ULONG prevFb[EPSS_NUM_DOM]  = { 0u, 0u, 0u, 0u };
    ULONG quietTicks[EPSS_NUM_DOM] = { 0u, 0u, 0u, 0u };
    BOOLEAN prevBoostActive = FALSE;
    PVOID waitObjs[1] = { &g_WakeEv };

    KeSetPriorityThread(KeGetCurrentThread(), 12);

    for (;;) {
        LARGE_INTEGER timeout;
        timeout.QuadPart = -10000LL * 250LL; /* 250 ms */
        KeWaitForMultipleObjects(1u, waitObjs, WaitAny, Executive, KernelMode, FALSE, &timeout, NULL);

        if (__atomic_load_n(&g_BootBoost, __ATOMIC_ACQUIRE)) {
            bootMs += 250u;
            if (bootMs >= BOOT_BOOST_MS) {
                __atomic_store_n(&g_BootBoost, 0u, __ATOMIC_RELEASE);
                UpdateL3FromDomains();
            } else {
                /* Actively prevent 365/499/480 MHz boot starvation before user logon */
                for (ULONG d = 0u; d < EPSS_NUM_DOM; d++) {
                    KickDomainToFloor(&g_Dom[d], g_Dom[d].BootFloorWinState, FALSE);
                }
            }
        }

        ULONG dispState = __atomic_load_n(&g_DisplayState, __ATOMIC_ACQUIRE);

        /* 0.5. Expired-boost recovery & parked-domain idle sync (250 ms) */
        if (!__atomic_load_n(&g_BootBoost, __ATOMIC_ACQUIRE)) {
            ULONGLONG now = NowQpc();
            BOOLEAN anyBoost = (dispState != 0u) && (
                (g_TouchBoost && now < __atomic_load_n(&g_TouchBoostUntilQpc, __ATOMIC_ACQUIRE)) ||
                (g_LaunchBoost && now < __atomic_load_n(&g_LaunchBoostUntilQpc, __ATOMIC_ACQUIRE)));
            BOOLEAN l3Dirty = (prevBoostActive && !anyBoost);
            prevBoostActive = anyBoost;

            for (ULONG d = 0u; d < EPSS_NUM_DOM; d++) {
                EPSS_DOM *dom = &g_Dom[d];
                if (!dom->Base || dom->StateCount == 0u || dom->DomainMembers == 0u) continue;
                ULONG curSet = __atomic_load_n(&dom->PerfSetHits, __ATOMIC_ACQUIRE);
                ULONG curFb  = __atomic_load_n(&dom->FeedbackHits, __ATOMIC_ACQUIRE);
                ULONG dSet   = curSet - prevSet[d];
                ULONG dFb    = curFb  - prevFb[d];
                prevSet[d]   = curSet;
                prevFb[d]    = curFb;

                ULONG floor = ComputeDomainFloorWinState(dom, now);
                ULONG tcap  = __atomic_load_n(&dom->ThermCapWinState, __ATOMIC_ACQUIRE);
                ULONG cur   = __atomic_load_n(&dom->CurWinState, __ATOMIC_ACQUIRE);

                /* Relax any domain previously raised by Touch/Launch boost once its floor expires */
                if (__atomic_load_n(&dom->BoostRaised, __ATOMIC_ACQUIRE)) {
                    ULONG req  = __atomic_load_n(&dom->ReqWinState, __ATOMIC_ACQUIRE);
                    ULONG want = PepApplyFloorAndCap(dom->StateCount, req, floor, tcap);
                    if (floor >= dom->StateCount) {
                        __atomic_store_n(&dom->BoostRaised, 0u, __ATOMIC_RELEASE);
                    }
                    if (want > cur && DropDomainIfUnchanged(dom, cur, want, curSet, FALSE)) {
                        __atomic_fetch_add(&g_BoostDrops, 1u, __ATOMIC_RELAXED);
                        cur = want;
                    }
                }

                /* Detect fully parked / deep-idle domains so stale high clocks cannot pin L3 */
                if (PepIsDomainQuiet(dSet, dFb)) {
                    if (quietTicks[d] < PARK_QUIET_TICKS) quietTicks[d]++;
                    if (quietTicks[d] >= PARK_QUIET_TICKS && floor >= dom->StateCount) {
                        if (__atomic_exchange_n(&dom->IdleParked, 1u, __ATOMIC_ACQ_REL) == 0u) {
                            l3Dirty = TRUE;
                        }
                        ULONG minState = dom->StateCount - 1u;
                        if (cur < minState && DropDomainIfUnchanged(dom, cur, minState, curSet, TRUE)) {
                            __atomic_fetch_add(&g_ParkedDrops, 1u, __ATOMIC_RELAXED);
                            l3Dirty = FALSE; /* DropDomainIfUnchanged already updated L3 */
                        }
                    }
                } else {
                    quietTicks[d] = 0u;
                    if (__atomic_exchange_n(&dom->IdleParked, 0u, __ATOMIC_ACQ_REL) != 0u) {
                        l3Dirty = TRUE;
                    }
                }
            }
            if (l3Dirty) {
                UpdateL3FromDomains();
            }
        }

        /* 1. TSENS thermal monitor (500 ms) -> 3-sample median + smooth big-core-first cap & auto-recovery */
        msSinceTemp += 250u;
        if (msSinceTemp >= 500u) {
            msSinceTemp = 0u;
            if (g_ThermalCap) {
                LONG t = ReadHottestTsensDc();
                if (t > -1000) {
                    if (t > peakRawDc) peakRawDc = t;
                    tRing[tRingPos % 3u] = t;
                    tRingPos++;
                    LONG med = PepMedian3(tRing[0], tRing[1], tRing[2]);
                    hottestDc = med;
                    thermBudget = PepUpdateThermalBudget(t, med, g_MaxTempDc, thermBudget);

                    ULONGLONG now = NowQpc();
                    for (ULONG d = 0u; d < EPSS_NUM_DOM; d++) {
                        EPSS_DOM *dom = &g_Dom[d];
                        if (!dom->Base || dom->StateCount == 0u || dom->DomainMembers == 0u) continue;
                        ULONG capWin = PepThermalCapWinState(d, dom->StateCount, thermBudget);
                        ULONG prevCap = __atomic_exchange_n(&dom->ThermCapWinState, capWin, __ATOMIC_ACQ_REL);
                        ULONG cur = __atomic_load_n(&dom->CurWinState, __ATOMIC_ACQUIRE);
                        if (cur < capWin) {
                            __atomic_store_n(&dom->ThermClamped, 1u, __ATOMIC_RELEASE);
                            ApplyDomainWinState(dom, capWin, FALSE);
                        } else if ((capWin < prevCap || capWin == 0u) &&
                                   __atomic_load_n(&dom->ThermClamped, __ATOMIC_ACQUIRE)) {
                            /* Restore trapped busy cores back toward Windows' requested state as cap relaxes */
                            ULONG req = __atomic_load_n(&dom->ReqWinState, __ATOMIC_ACQUIRE);
                            ULONG floor = ComputeDomainFloorWinState(dom, now);
                            ULONG want = PepApplyFloorAndCap(dom->StateCount, req, floor, capWin);
                            if (want < cur) {
                                ApplyDomainWinState(dom, want, FALSE);
                            }
                            if (capWin == 0u) {
                                __atomic_store_n(&dom->ThermClamped, 0u, __ATOMIC_RELEASE);
                            }
                        }
                    }
                }
            }
        }

        /* 2. Safe RPMh DDR scaling (after 25s boot boost; >=2736MHz display-on, >=1557MHz off) */
        if (g_ScaleDdr && g_Ddr.Ready && !__atomic_load_n(&g_BootBoost, __ATOMIC_ACQUIRE)) {
            ULONG maxMhz = 0u;
            for (ULONG d = 0u; d < EPSS_NUM_DOM; d++) {
                EPSS_DOM *dom = &g_Dom[d];
                if (!dom->Base || dom->DomainMembers == 0u) continue;
                ULONG m = ReadDomainLiveMhz(dom);
                if (m > maxMhz) maxMhz = m;
            }
            ULONGLONG now = NowQpc();
            ULONG touchAct  = (g_TouchBoost && now < __atomic_load_n(&g_TouchBoostUntilQpc, __ATOMIC_ACQUIRE)) ? 1u : 0u;
            ULONG launchAct = (g_TouchBoost && now < __atomic_load_n(&g_LaunchBoostUntilQpc, __ATOMIC_ACQUIRE)) ? 1u : 0u;
            ULONG wantDdr = PepSelectDdrIdx(dispState, thermBudget, maxMhz, touchAct, launchAct);

            if (wantDdr > g_Ddr.CurIdx) {
                g_Ddr.DownVotes = 0u;
                SetDdrIdx(wantDdr);
            } else if (wantDdr < g_Ddr.CurIdx) {
                if (dispState == 0u || thermBudget < 1000u || ++g_Ddr.DownVotes >= 4u) {
                    g_Ddr.DownVotes = 0u;
                    SetDdrIdx(wantDdr);
                }
            } else {
                g_Ddr.DownVotes = 0u;
            }
        }

        /* 3. Deferred diagnostic log flush (safe for BOOT_START / SYSTEM_START; skip disk I/O while display off) */
        msSinceLog += 250u;
        if ((!headerFlushed && msSinceLog >= 3000u) || (dispState != 0u && msSinceLog >= 15000u)) {
            msSinceLog = 0u;
            tickNum++;
            LogCheckRoll();
            LogStr("STAT #"); LogU32(tickNum);
            LogStr(" prep="); LogU32(__atomic_load_n(&g_PrepAccepted, __ATOMIC_RELAXED));
            LogStr("/"); LogU32(__atomic_load_n(&g_PrepTotal, __ATOMIC_RELAXED));
            LogStr(" reg="); LogU32(__atomic_load_n(&g_RegAccepted, __ATOMIC_RELAXED));
            LogStr(" qCap="); LogU32(__atomic_load_n(&g_QueryCapsHits, __ATOMIC_RELAXED));
            LogStr(" qPerf="); LogU32(__atomic_load_n(&g_QueryPerfCapsHits, __ATOMIC_RELAXED));
            LogStr(" qDisc="); LogU32(__atomic_load_n(&g_QueryDiscreteHits, __ATOMIC_RELAXED));
            LogStr(" qDom="); LogU32(__atomic_load_n(&g_QueryDomainHits, __ATOMIC_RELAXED));
            LogStr(" qFb="); LogU32(__atomic_load_n(&g_QueryFeedbackHits, __ATOMIC_RELAXED));
            LogStr(" chk="); LogU32(__atomic_load_n(&g_PerfCheckHits, __ATOMIC_RELAXED));
            LogStr(" err="); LogU32(__atomic_load_n(&g_PerfSetErrors, __ATOMIC_RELAXED));
            LogStr(" T=");
            if (hottestDc > -1000) {
                LogI32(hottestDc / 10); LogStr("."); LogU32((ULONG)((hottestDc < 0 ? -hottestDc : hottestDc) % 10));
                if (peakRawDc > -1000) {
                    LogStr("/"); LogI32(peakRawDc / 10); LogStr("."); LogU32((ULONG)((peakRawDc < 0 ? -peakRawDc : peakRawDc) % 10));
                }
                LogStr("C");
            } else {
                LogStr("n/a");
            }
            peakRawDc = -2000;
            LogStr(" B="); LogU32(thermBudget);
            LogStr(" boot="); LogU32(__atomic_load_n(&g_BootBoost, __ATOMIC_ACQUIRE));
            LogStr(" tb="); LogU32(__atomic_load_n(&g_TouchBoostHits, __ATOMIC_RELAXED));
            LogStr(" lb="); LogU32(__atomic_load_n(&g_LaunchBoostHits, __ATOMIC_RELAXED));
            LogStr("(p"); LogU32(__atomic_load_n(&g_ProcBoostHits, __ATOMIC_RELAXED));
            LogStr(",i"); LogU32(__atomic_load_n(&g_IoctlBoostHits, __ATOMIC_RELAXED));
            LogStr(") pd="); LogU32(__atomic_load_n(&g_ParkedDrops, __ATOMIC_RELAXED));
            LogStr(" bd="); LogU32(__atomic_load_n(&g_BoostDrops, __ATOMIC_RELAXED));
            ULONG pm = 0u;
            for (ULONG d = 0u; d < EPSS_NUM_DOM; d++) {
                if (__atomic_load_n(&g_Dom[d].IdleParked, __ATOMIC_ACQUIRE)) pm |= (1u << d);
            }
            LogStr(" pm="); LogU32(pm);
            LogStr(" lat="); LogU32(__atomic_load_n(&g_SysLowLatency, __ATOMIC_RELAXED));
            LogStr(" |");
            for (ULONG d = 0u; d < EPSS_NUM_DOM; d++) {
                EPSS_DOM *dom = &g_Dom[d];
                ULONG live = ReadDomainLiveMhz(dom);
                ULONG setHits = __atomic_load_n(&dom->PerfSetHits, __ATOMIC_RELAXED);
                ULONG fbHits  = __atomic_load_n(&dom->FeedbackHits, __ATOMIC_RELAXED);
                LogStr(" d"); LogU32(d); LogStr("="); LogU32(live);
                LogStr("MHz(s"); LogU32(setHits); LogStr(",f"); LogU32(fbHits); LogStr(")");
            }
            if (g_L3.Ready) {
                ULONG l3i = __atomic_load_n(&g_L3.CurIdx, __ATOMIC_ACQUIRE);
                if (l3i >= g_L3.Rows) l3i = g_L3.Rows - 1u;
                LogStr(" L3="); LogU32(g_L3.Khz[l3i] / 1000u);
            }
            if (g_Ddr.Ready) {
                LogStr(" DDR="); LogU32(g_DdrMhz[g_Ddr.CurIdx]);
                if (g_Ddr.FailCount) { LogStr("(err"); LogU32(g_Ddr.FailCount); LogStr(")"); }
            }
            LogStr("\r\n");
            if (tickNum == 1u) {
                ULONG seen = __atomic_load_n(&g_SeenIdCount, __ATOMIC_RELAXED);
                if (seen > SEEN_ID_SLOTS) seen = SEEN_ID_SLOTS;
                for (ULONG si = 0u; si < seen; si++) {
                    LogStr("  SEEN["); LogU32(si); LogStr("]="); LogStr(g_SeenIds[si]); LogStr("\r\n");
                }
            }
            if (LogFlush()) headerFlushed = TRUE;
        }
    }
}

static VOID CleanupBeforeRegister(VOID) {
    for (ULONG d = 0u; d < EPSS_NUM_DOM; d++) {
        if (g_Dom[d].Base) { MmUnmapIoSpace(g_Dom[d].Base, 0x1000u); g_Dom[d].Base = NULL; }
    }
    if (g_L3.Base) { MmUnmapIoSpace(g_L3.Base, 0x1000u); g_L3.Base = NULL; g_L3.Ready = FALSE; }
    if (g_Ddr.RscBase) { MmUnmapIoSpace(g_Ddr.RscBase, SZ_APPS_RSC_DRV2); g_Ddr.RscBase = NULL; g_Ddr.Ready = FALSE; }
    for (ULONG b = 0u; b < 3u; b++) {
        if (g_Tsens[b]) { MmUnmapIoSpace(g_Tsens[b], 0x1000u); g_Tsens[b] = NULL; }
    }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    memset(&g_KernelInfo, 0, sizeof(g_KernelInfo));
    memset(g_Dom, 0, sizeof(g_Dom));
    memset(g_Cpu, 0, sizeof(g_Cpu));
    memset(&g_L3, 0, sizeof(g_L3));
    memset(&g_Ddr, 0, sizeof(g_Ddr));
    memset(g_Tsens, 0, sizeof(g_Tsens));
    g_LogLen = 0u;
    g_HeaderLen = 0u;

    LogStr("TB710PEP v1.2.2 starting (Native Windows PPM PEP: ParkedSync/LowIdleL3/HeteroScale/SmoothThermal/Boost, No-RPMh-Race)\r\n");

    if (QueryParamDword(RegistryPath, L"Disable", 0u)) {
        LogStr("Disabled via Parameters\\Disable=1\r\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    g_ScaleL3     = QueryParamDword(RegistryPath, L"ScaleL3", 1u);
    g_ScaleDdr    = QueryParamDword(RegistryPath, L"ScaleDdr", 0u);
    g_ThermalCap  = QueryParamDword(RegistryPath, L"ThermalCap", 1u);
    g_TouchBoost  = QueryParamDword(RegistryPath, L"TouchBoost", 1u);
    g_LaunchBoost = QueryParamDword(RegistryPath, L"LaunchBoost", 1u);
    g_HeteroScale = QueryParamDword(RegistryPath, L"HeteroScale", 1u);
    ULONG maxTC   = QueryParamDword(RegistryPath, L"MaxTempC", 80u);
    if (maxTC < 55u || maxTC > 90u) maxTC = 80u;
    g_MaxTempDc = (LONG)(maxTC * 10u);

    {
        LARGE_INTEGER qf;
        qf.QuadPart = 0;
        (void)KeQueryPerformanceCounter(&qf);
        if (qf.QuadPart > 0) g_QpcFreq = (ULONGLONG)qf.QuadPart;
    }
    LogStr("Config: MaxTempC="); LogU32(maxTC);
    LogStr(" HeteroScale="); LogU32(g_HeteroScale);
    LogStr(" TouchBoost="); LogU32(g_TouchBoost);
    LogStr(" LaunchBoost="); LogU32(g_LaunchBoost);
    LogStr(" ScaleL3="); LogU32(g_ScaleL3);
    LogStr(" ScaleDdr="); LogU32(g_ScaleDdr); LogStr("\r\n");

    /* 1. Discover online HW cores via MPIDR_EL1 and populate EPSS domain membership */
    g_NumOnlineCpus = KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS);
    if (g_NumOnlineCpus == 0u || g_NumOnlineCpus > MAX_HW_CORES) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    LogStr("Active CPUs="); LogU32(g_NumOnlineCpus); LogStr(":");
    for (ULONG c = 0u; c < g_NumOnlineCpus; c++) {
        KAFFINITY prev = KeSetSystemAffinityThreadEx((KAFFINITY)1ULL << c);
        ULONGLONG mpidr = ReadMpidrEl1();
        KeRevertToUserAffinityThreadEx(prev);
        ULONG hwCore = (ULONG)((mpidr >> 8) & 0xFFu);
        LONG domId = HwCoreToDomain(hwCore);
        if (hwCore < MAX_HW_CORES && domId >= 0 && domId < (LONG)EPSS_NUM_DOM) {
            g_Cpu[hwCore].HwCore = hwCore;
            g_Cpu[hwCore].DomainId = (ULONG)domId;
            g_Cpu[hwCore].Online = 1u;
            g_Dom[domId].HwCoreMask |= (1u << hwCore);
            g_Dom[domId].DomainMembers++;
        }
        LogStr(" c"); LogU32(c); LogStr("(hw"); LogU32(hwCore); LogStr("->d"); LogI32(domId); LogStr(")");
    }
    LogStr("\r\n");

    /* 2. Map & validate 4 EPSS CPU domains and build descending Windows discrete states */
    for (ULONG d = 0u; d < EPSS_NUM_DOM; d++) {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = (LONGLONG)(EPSS_DOM0_PA + 0x1000ULL * d);
        EPSS_DOM *dom = &g_Dom[d];
        dom->DomainId = d;
        dom->Base = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000u, PAGE_READWRITE | PAGE_NOCACHE);
        if (!dom->Base) goto fail;

        if (!(ReadReg32((volatile ULONG *)(dom->Base + R_ENABLE)) & 1u)) goto fail;

        ULONG prevFreq = 0u, rows = 0u;
        for (ULONG i = 0u; i < LUT_MAX_ROWS; i++) {
            ULONG frow = ReadReg32((volatile ULONG *)(dom->Base + R_FREQ_LUT + 4u * i));
            ULONG freq = LutRowKhz(frow);
            if (i > 0u && freq == prevFreq) break;
            dom->LutKhz[i] = freq;
            prevFreq = freq;
            rows++;
        }
        dom->LutRows = rows;
        ULONG topPerf = PepDomainTopPerf(d, g_HeteroScale);
        dom->StateCount = PepBuildDiscreteStatesScaled(dom->LutKhz, rows, topPerf, dom->States, PEP_MAX_STATES);
        if (dom->StateCount < 2u) goto fail;
        dom->LowestNonlinearIdx   = PepFindPerfFloorIdx(dom->States, dom->StateCount, (topPerf * NONLINEAR_PCT) / 100u);
        dom->BootFloorWinState    = PepFindPerfFloorIdx(dom->States, dom->StateCount, (topPerf * BOOT_FLOOR_PCT) / 100u);
        dom->TouchFloorWinState   = PepFindFreqFloorIdx(dom->States, dom->StateCount,
                                                        (d == 0u) ? 1459u : ((d == 2u) ? 0u : 1824u));
        dom->TouchRampWinState    = PepFindFreqFloorIdx(dom->States, dom->StateCount,
                                                        (d == 0u) ? 1018u : ((d == 2u) ? 0u : 1402u));
        dom->LaunchFloorWinState  = PepFindFreqFloorIdx(dom->States, dom->StateCount,
                                                        (d == 0u) ? 1805u : ((d == 2u) ? 2803u : 2573u));
        dom->LatencyFloorWinState = PepFindFreqFloorIdx(dom->States, dom->StateCount,
                                                        (d == 1u || d == 3u) ? 1709u : 0u);

        dom->OrigHwIdx = ReadReg32((volatile ULONG *)(dom->Base + R_PERF_STATE));
        ULONG curWin = dom->StateCount - 1u;
        for (ULONG i = 0u; i < dom->StateCount; i++) {
            if (dom->States[i].HwIdx == dom->OrigHwIdx) { curWin = i; break; }
        }
        dom->CurWinState = curWin;
        dom->ReqWinState = curWin;

        LogStr("  DOM"); LogU32(d);
        LogStr(": members="); LogU32(dom->DomainMembers);
        LogStr(" states="); LogU32(dom->StateCount);
        LogStr(" "); LogU32(dom->States[dom->StateCount - 1u].FreqMhz);
        LogStr(".."); LogU32(dom->States[0].FreqMhz); LogStr("MHz");
        LogStr(" nl="); LogU32(dom->States[dom->LowestNonlinearIdx].FreqMhz);
        LogStr(" boot="); LogU32(dom->States[dom->BootFloorWinState].FreqMhz);
        LogStr(" perf="); LogU32(dom->States[dom->StateCount - 1u].Perf);
        LogStr(".."); LogU32(dom->States[0].Perf); LogStr("\r\n");
    }

    /* 3. Map EPSS L3 interconnect */
    if (g_ScaleL3) {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = (LONGLONG)EPSS_L3_PA;
        g_L3.Base = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000u, PAGE_READWRITE | PAGE_NOCACHE);
        if (g_L3.Base && (ReadReg32((volatile ULONG *)(g_L3.Base + R_ENABLE)) & 1u)) {
            ULONG prevFreq = 0u, rows = 0u;
            for (ULONG i = 0u; i < LUT_MAX_ROWS; i++) {
                ULONG freq = LutRowKhz(ReadReg32((volatile ULONG *)(g_L3.Base + R_FREQ_LUT + 4u * i)));
                if (i > 0u && freq == prevFreq) break;
                g_L3.Khz[i] = freq;
                prevFreq = freq;
                rows++;
            }
            if (rows >= 2u) {
                g_L3.Rows = rows;
                g_L3.OrigVote = ReadReg32((volatile ULONG *)(g_L3.Base + R_L3_VOTE));
                g_L3.CurIdx = (g_L3.OrigVote < rows) ? g_L3.OrigVote : (rows - 1u);
                g_L3.Ready = TRUE;
                LogStr("  EPSS L3: steps="); LogU32(rows);
                LogStr(" "); LogU32(g_L3.Khz[0] / 1000u); LogStr(".."); LogU32(g_L3.Khz[rows - 1u] / 1000u); LogStr("MHz\r\n");
            }
        }
    }

    /* 4. Map CMD-DB & RPMh RSC DRV2 for DDR scaling */
    if (g_ScaleDdr) {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = (LONGLONG)PA_CMD_DB;
        PUCHAR db = (PUCHAR)MmMapIoSpaceEx(pa, SZ_CMD_DB, PAGE_READWRITE | PAGE_NOCACHE);
        if (db) {
            (void)CmdDbLookupBcm(db, "SH0", &g_Ddr.Sh0);
            (void)CmdDbLookupBcm(db, "MC0", &g_Ddr.Mc0);
            MmUnmapIoSpace(db, SZ_CMD_DB);
        }
        if (g_Ddr.Sh0.Valid && g_Ddr.Mc0.Valid) {
            pa.QuadPart = (LONGLONG)PA_APPS_RSC_DRV2;
            g_Ddr.RscBase = (PUCHAR)MmMapIoSpaceEx(pa, SZ_APPS_RSC_DRV2, PAGE_READWRITE | PAGE_NOCACHE);
            if (g_Ddr.RscBase) {
                g_Ddr.DrvMajor = (ReadReg32((volatile ULONG *)g_Ddr.RscBase) >> 16) & 0xFFu;
                g_Ddr.CurIdx = 3u;
                g_Ddr.Ready = TRUE;
                LogStr("  RPMh DDR: drvMaj="); LogU32(g_Ddr.DrvMajor);
                LogStr(" SH0="); LogHex32(g_Ddr.Sh0.Addr);
                LogStr(" MC0="); LogHex32(g_Ddr.Mc0.Addr); LogStr("\r\n");
            }
        }
    }

    /* 5. Map TSENS0..2 */
    if (g_ThermalCap) {
        for (ULONG b = 0u; b < 3u; b++) {
            PHYSICAL_ADDRESS pa;
            pa.QuadPart = (LONGLONG)g_TsensPa[b];
            g_Tsens[b] = (PUCHAR)MmMapIoSpaceEx(pa, 0x1000u, PAGE_READWRITE | PAGE_NOCACHE);
        }
    }

    /* 6. Initialize wake event, publish ready flag, and register native PoFx PEP plugin */
    KeInitializeEvent(&g_WakeEv, SynchronizationEvent, FALSE);
    __atomic_store_n(&g_Ready, 1u, __ATOMIC_RELEASE);

    PEP_INFORMATION pepInfo;
    memset(&pepInfo, 0, sizeof(pepInfo));
    pepInfo.Version = PEP_INFORMATION_V3;
    pepInfo.Size = (USHORT)sizeof(pepInfo);
    pepInfo.AcceptDeviceNotification = PepAcceptDeviceNotification;
    pepInfo.AcceptProcessorNotification = PepAcceptProcessorNotification;
    pepInfo.AcceptAcpiNotification = NULL;

    g_KernelInfo.Version = PEP_KERNEL_INFORMATION_V3;
    g_KernelInfo.Size = (USHORT)sizeof(g_KernelInfo);

    NTSTATUS st = PoFxRegisterPluginEx(&pepInfo, 0ULL, &g_KernelInfo);
    if (!NT_SUCCESS(st)) {
        __atomic_store_n(&g_Ready, 0u, __ATOMIC_RELEASE);
        LogStr("PoFxRegisterPluginEx FAILED st="); LogHex32((ULONG)st); LogStr("\r\n");
        goto fail;
    }
    LogStr("PoFxRegisterPluginEx: OK\r\n");

    /* 6b. Register kernel TouchBoost/LaunchBoost callback (\Callback\Tb710PepBoost, non-fatal) */
    if (g_TouchBoost) {
        UNICODE_STRING cbName;
        OBJECT_ATTRIBUTES cbOa;
        RtlInitUnicodeString(&cbName, TB710_PEP_BOOST_CALLBACK_NAME);
        InitObjAttr(&cbOa, &cbName, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT | OBJ_KERNEL_HANDLE, NULL);
        NTSTATUS cbSt = ExCreateCallback(&g_BoostCbObj, &cbOa, TRUE, TRUE);
        if (NT_SUCCESS(cbSt) && g_BoostCbObj) {
            g_BoostCbReg = ExRegisterCallback(g_BoostCbObj, PepBoostCallback, NULL);
            if (g_BoostCbReg) {
                LogStr("BoostCallback: OK\r\n");
            } else {
                LogStr("BoostCallback: REGFAIL\r\n");
            }
        } else {
            LogStr("BoostCallback: SKIP st="); LogHex32((ULONG)cbSt); LogStr("\r\n");
        }
    }
    /* 6c. Expose control device (\\.\Tb710Pep) & cold-launch process notify (non-fatal) */
    if (g_LaunchBoost) {
        UNICODE_STRING devName, dosName;
        RtlInitUnicodeString(&devName, TB710_PEP_DEVICE_NAME);
        RtlInitUnicodeString(&dosName, TB710_PEP_DOS_NAME);
        DriverObject->MajorFunction[IRP_MJ_CREATE]         = PepDispatchCreateClose;
        DriverObject->MajorFunction[IRP_MJ_CLOSE]          = PepDispatchCreateClose;
        DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = PepDispatchIoctl;
        NTSTATUS dSt = IoCreateDevice(DriverObject, 0u, &devName, FILE_DEVICE_UNKNOWN,
                                      FILE_DEVICE_SECURE_OPEN, FALSE, &g_CtrlDevObj);
        if (NT_SUCCESS(dSt) && g_CtrlDevObj) {
            g_CtrlDevObj->Flags |= DO_BUFFERED_IO;
            g_CtrlDevObj->Flags &= ~DO_DEVICE_INITIALIZING;
            NTSTATUS lSt = IoCreateSymbolicLink(&dosName, &devName);
            LogStr(NT_SUCCESS(lSt) ? "CtrlDev: OK\r\n" : "CtrlDev: LINKFAIL\r\n");
        } else {
            LogStr("CtrlDev: SKIP st="); LogHex32((ULONG)dSt); LogStr("\r\n");
        }
        NTSTATUS pSt = PsSetCreateProcessNotifyRoutine(PepProcessNotify, FALSE);
        LogStr(NT_SUCCESS(pSt) ? "ProcNotify: OK\r\n" : "ProcNotify: SKIP\r\n");
    }
    g_HeaderLen = g_LogLen;

    /* 7. Start low-rate PASSIVE_LEVEL maintenance thread (TSENS, DDR, deferred log flush) */
    (void)PoRegisterPowerSettingCallback(NULL, &GUID_CONSOLE_DISPLAY_STATE, DisplayStateCb, NULL, &g_RegDisp);

    HANDLE hThread = NULL;
    if (NT_SUCCESS(PsCreateSystemThread(&hThread, THREAD_ALL_ACCESS, NULL, NULL, NULL, MaintThread, NULL)) && hThread) {
        ZwClose(hThread);
    }

    /* PoFx has no Unregister API: intentionally leave DriverUnload == NULL */
    return STATUS_SUCCESS;

fail:
    CleanupBeforeRegister();
    return STATUS_DEVICE_CONFIGURATION_ERROR;
}
