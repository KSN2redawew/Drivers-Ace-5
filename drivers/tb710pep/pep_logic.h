#pragma once

/* Pure platform-independent PEP math/parsing helpers (shared by driver and host self-test). */

#include <stdint.h>

#define PEP_MAX_STATES 40u

/* Shared user/kernel boost contract (\Callback\Tb710PepBoost & \\.\Tb710Pep IOCTL) */
#define TB710_BOOST_TOUCH       1u
#define TB710_BOOST_LAUNCH      2u
#define TB710_BOOST_CLEAR       3u
#define IOCTL_TB710PEP_BOOST    0x8000A004u /* CTL_CODE(0x8000, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS) */

typedef struct _TB710_BOOST_REQ {
    uint32_t Kind;
    uint32_t DurMs;
} TB710_BOOST_REQ;

typedef struct _PEP_WIN_STATE {
    uint32_t HwIdx;
    uint32_t FreqKhz;
    uint32_t FreqMhz;
    uint32_t Perf;
} PEP_WIN_STATE;

static inline uint32_t PepUpcaseAscii(uint16_t ch) {
    if (ch >= 'a' && ch <= 'z') return (uint32_t)(ch - ('a' - 'A'));
    return (uint32_t)ch;
}

/*
 * Parse ACPI BiosDeviceName (e.g. "\_SB.SYSM.CLUS.CPU0" .. "CPU7") into HW core 0..7.
 * Requires prefix "\_SB." and suffix ".CPU<0..7>". Returns -1 if not a CPU device.
 */
static inline int32_t PepParseAcpiCpuDeviceId(const uint16_t *buf, uint32_t charCount) {
    if (!buf || charCount < 10u) return -1;
    if (buf[0] != '\\' || buf[1] != '_' ||
        PepUpcaseAscii(buf[2]) != 'S' || PepUpcaseAscii(buf[3]) != 'B' || buf[4] != '.') {
        return -1;
    }
    uint32_t tail = charCount - 5u;
    if (buf[tail] != '.' ||
        PepUpcaseAscii(buf[tail + 1u]) != 'C' ||
        PepUpcaseAscii(buf[tail + 2u]) != 'P' ||
        PepUpcaseAscii(buf[tail + 3u]) != 'U') {
        return -1;
    }
    uint16_t d = buf[tail + 4u];
    if (d < '0' || d > '7') return -1;
    return (int32_t)(d - '0');
}

/*
 * Relative top performance scale across SM8650 heterogeneous domains (X4=1000 baseline).
 * Gives Windows FxPPM accurate cross-cluster capacity ratios (A520 < A720 < X4) so
 * foreground/launch workloads promote onto A720 and X4 instead of saturating Core 0.
 */
#define PEP_PERF_NOMINAL 1000u

static inline uint32_t PepDomainTopPerf(uint32_t domainId, uint32_t heteroScale) {
    if (!heteroScale) return PEP_PERF_NOMINAL;
    switch (domainId) {
    case 0u: return 580u;  /* Cortex-A520 (max 2266 MHz) */
    case 1u: return 860u;  /* Cortex-A720h (max 2957 MHz) */
    case 2u: return 1000u; /* Cortex-X4   (max 3302 MHz) */
    case 3u: return 860u;  /* Cortex-A720m (max 2957 MHz) */
    default: return PEP_PERF_NOMINAL;
    }
}

/*
 * Build Windows descending discrete perf states (index 0 = highest, count-1 = lowest)
 * from ascending EPSS hardware LUT frequencies (in kHz), scaled to topPerf.
 */
static inline uint32_t PepBuildDiscreteStatesScaled(
    const uint32_t *lutKhz, uint32_t lutRows, uint32_t topPerf,
    PEP_WIN_STATE *outStates, uint32_t maxOut)
{
    if (!lutKhz || !outStates || lutRows == 0u || maxOut == 0u || topPerf == 0u) return 0u;
    uint32_t maxKhz = 0u;
    for (uint32_t i = 0u; i < lutRows; i++) {
        if (lutKhz[i] > maxKhz) maxKhz = lutKhz[i];
    }
    if (maxKhz == 0u) return 0u;
    uint32_t out = 0u;
    for (uint32_t rev = lutRows; rev > 0u && out < maxOut; rev--) {
        uint32_t hw = rev - 1u;
        uint32_t khz = lutKhz[hw];
        uint32_t mhz = (khz + 500u) / 1000u;
        uint32_t perf = (uint32_t)(((uint64_t)khz * (uint64_t)topPerf + (maxKhz / 2u)) / (uint64_t)maxKhz);
        if (khz == maxKhz) perf = topPerf;
        if (mhz == 0u || perf == 0u) continue;
        if (out > 0u) {
            if (mhz >= outStates[out - 1u].FreqMhz || perf >= outStates[out - 1u].Perf) {
                continue;
            }
        }
        outStates[out].HwIdx = hw;
        outStates[out].FreqKhz = khz;
        outStates[out].FreqMhz = mhz;
        outStates[out].Perf = perf;
        out++;
    }
    return out;
}

static inline uint32_t PepBuildDiscreteStates(
    const uint32_t *lutKhz, uint32_t lutRows,
    PEP_WIN_STATE *outStates, uint32_t maxOut)
{
    return PepBuildDiscreteStatesScaled(lutKhz, lutRows, PEP_PERF_NOMINAL, outStates, maxOut);
}

/* Find lowest-frequency (largest index) descending state with Perf >= minPerf. */
static inline uint32_t PepFindPerfFloorIdx(
    const PEP_WIN_STATE *states, uint32_t stateCount, uint32_t minPerf)
{
    if (!states || stateCount == 0u) return 0u;
    uint32_t best = 0u;
    for (uint32_t i = 0u; i < stateCount; i++) {
        if (states[i].Perf >= minPerf) best = i;
        else break;
    }
    return best;
}

/* Find lowest-frequency (largest index) descending state with FreqMhz >= minFreqMhz. */
static inline uint32_t PepFindFreqFloorIdx(
    const PEP_WIN_STATE *states, uint32_t stateCount, uint32_t minFreqMhz)
{
    if (!states || stateCount == 0u) return 0u;
    if (minFreqMhz == 0u) return stateCount; /* sentinel: no floor */
    uint32_t best = 0u;
    for (uint32_t i = 0u; i < stateCount; i++) {
        if (states[i].FreqMhz >= minFreqMhz) best = i;
        else break;
    }
    return best;
}

/* Combine up to 4 optional floor indices (smallest valid index = highest freq wins). */
static inline uint32_t PepPickStrongestFloor(
    uint32_t stateCount, uint32_t f0, uint32_t f1, uint32_t f2, uint32_t f3)
{
    uint32_t best = stateCount;
    if (f0 < best) best = f0;
    if (f1 < best) best = f1;
    if (f2 < best) best = f2;
    if (f3 < best) best = f3;
    return best;
}

/* 3-sample median rejects single-tick TSENS hotspot micro-spikes during app launch bursts. */
static inline int32_t PepMedian3(int32_t a, int32_t b, int32_t c) {
    if (a > b) { int32_t t = a; a = b; b = t; }
    if (b > c) { int32_t t = b; b = c; c = t; }
    if (a > b) { int32_t t = a; a = b; b = t; }
    return b;
}

/*
 * Dual-stage thermal budget controller (1000=full, 0=emergency floor, 500ms tick):
 * - True silicon emergency cutoff at raw >= 103.0C (SM8650 passive=95C, critical=115C).
 * - Hot-spot guard at raw >= 96.0C steps down smoothly to floor 350 (no 365 MHz freeze cliff).
 * - Smooth proportional step-down above maxTempDc (floor 350) on 3-sample median.
 * - Fast recovery (+100/tick) once median drops 3.0C below maxTempDc.
 */
static inline uint32_t PepUpdateThermalBudget(
    int32_t rawDc, int32_t medDc, int32_t maxTempDc, uint32_t curBudget)
{
    if (rawDc >= 1030) return 0u;
    if (rawDc >= 960) {
        return (curBudget > 500u) ? (curBudget - 150u) : 350u;
    }
    if (medDc > maxTempDc) {
        uint32_t dec = 20u + (uint32_t)(medDc - maxTempDc) / 2u;
        if (dec > 100u) dec = 100u;
        return (curBudget > dec + 350u) ? (curBudget - dec) : 350u;
    }
    if (medDc <= maxTempDc - 30) {
        uint32_t nxt = curBudget + 100u;
        return (nxt > 1000u) ? 1000u : nxt;
    }
    return curBudget;
}

/*
 * Map thermal budget (1000=uncapped, 0=emergency min) to descending WinState cap index.
 * Big-core-first budgeting: X4 (DOM2) sheds heat first, A720 (DOM1/DOM3) gets +150 headroom
 * so 144Hz UI stays smooth, and A520 (DOM0) stays uncapped unless budget < 350.
 */
static inline uint32_t PepThermalCapWinState(
    uint32_t domainId, uint32_t stateCount, uint32_t thermBudget)
{
    if (stateCount <= 1u || thermBudget >= 1000u) return 0u;
    uint32_t maxIdx = stateCount - 1u;
    if (thermBudget == 0u) return maxIdx;
    if (domainId == 0u) {
        return (thermBudget < 350u) ? (maxIdx / 2u) : 0u;
    }
    uint32_t eff = thermBudget;
    if (domainId == 1u || domainId == 3u) {
        eff = (thermBudget + 150u > 1000u) ? 1000u : (thermBudget + 150u);
    }
    uint32_t allowedUp = (uint32_t)(((uint64_t)maxIdx * (uint64_t)eff + 500u) / 1000u);
    return (allowedUp <= maxIdx) ? (maxIdx - allowedUp) : 0u;
}

static inline uint32_t PepApplyFloorAndCap(
    uint32_t stateCount, uint32_t reqWinState,
    uint32_t floorWinState, uint32_t thermCapWinState)
{
    if (stateCount == 0u) return 0u;
    uint32_t sel = (reqWinState < stateCount) ? reqWinState : (stateCount - 1u);
    if (floorWinState < stateCount && sel > floorWinState) {
        sel = floorWinState;
    }
    if (thermCapWinState < stateCount && sel < thermCapWinState) {
        sel = thermCapWinState;
    }
    return sel;
}

/*
 * Safe RPMh DDR level selector (0=548, 1=1557, 2=2094, 3=2736, 4=3196, 5=3686, 6=4224 MHz).
 * Never drops to 548 MHz even when display is off (uses 1557 MHz to prevent ADSP/FastRPC choke);
 * keeps >= 2736 MHz when display is on and boosts to 3686/4224 MHz on touch/launch/load.
 */
static inline uint32_t PepSelectDdrIdx(
    uint32_t dispState, uint32_t thermBudget, uint32_t maxCpuMhz,
    uint32_t touchActive, uint32_t launchActive)
{
    if (dispState == 0u) return 1u; /* 1557 MHz: low power without choking ADSP */
    if (thermBudget == 0u) return 2u; /* 2094 MHz emergency thermal floor */

    uint32_t ddrCap = 6u;
    if (thermBudget < 1000u) {
        ddrCap = (uint32_t)(((uint64_t)6u * (uint64_t)thermBudget + 500u) / 1000u);
        if (ddrCap < 2u) ddrCap = 2u;
        if (ddrCap > 6u) ddrCap = 6u;
    }

    uint32_t want;
    if (launchActive || maxCpuMhz >= 2400u)      want = 6u; /* 4224 MHz */
    else if (touchActive || maxCpuMhz >= 1900u)  want = 5u; /* 3686 MHz */
    else                                         want = 3u; /* 2736 MHz display-on baseline */

    return (want > ddrCap) ? ddrCap : want;
}

/*
 * Select target Windows discrete state index (0 = highest, count-1 = lowest).
 * Enforces Windows contract: maxState <= minState < stateCount, desired < stateCount.
 * Applies optional boot floor (floorWinState: larger index = lower freq, >= stateCount = none),
 * then thermal ceiling (thermCapWinState: 0 = uncapped, larger = lower freq, always wins).
 */
static inline int PepSelectDiscreteState(
    uint32_t stateCount, uint32_t minState, uint32_t maxState,
    uint32_t desiredState, uint32_t floorWinState, uint32_t thermCapWinState,
    uint32_t *outWinState)
{
    if (!outWinState || stateCount == 0u) return 0;
    if (desiredState == 0xFFu) return 0;
    if (minState >= stateCount || maxState >= stateCount || desiredState >= stateCount) return 0;
    if (maxState > minState) return 0;

    uint32_t sel = desiredState;
    if (sel < maxState) sel = maxState;
    if (sel > minState) sel = minState;
    *outWinState = PepApplyFloorAndCap(stateCount, sel, floorWinState, thermCapWinState);
    return 1;
}

static inline int PepAsciiPrefixCi(const char *s, const char *prefix) {
    if (!s || !prefix) return 0;
    while (*prefix) {
        uint32_t a = PepUpcaseAscii((uint8_t)*s);
        uint32_t b = PepUpcaseAscii((uint8_t)*prefix);
        if (a != b) return 0;
        s++;
        prefix++;
    }
    return 1;
}

/*
 * Reject known Session >= 1 background/shell utility helpers so kernel LaunchBoost
 * only fires on genuine interactive user app cold-starts (not helper churn).
 * Note: PsGetProcessImageFileName is truncated to 14 chars + NUL.
 */
static inline int PepIsBackgroundImageName(const char *img) {
    if (!img || !img[0]) return 1;
    static const char *const kSkip[] = {
        "conhost.exe",
        "OpenConsole",
        "backgroundTask",
        "RuntimeBroker",
        "dllhost.exe",
        "taskhostw.exe",
        "WmiPrvSE.exe",
        "SearchProtocol",
        "SearchFilterHo",
        "SearchIndexer",
        "WerFault",
        "smartscreen",
        "CompatTelRunne",
        "MsMpEng",
        "TiWorker",
        "svchost.exe",
        "OneDrive",
        "WidgetService",
        "MoUsoCoreWorke",
        "audiodg.exe",
        "fontdrvhost",
        "sihost.exe",
        "ctfmon.exe",
        "spoolsv.exe",
        "tb710boost"
    };
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(kSkip) / sizeof(kSkip[0])); i++) {
        if (PepAsciiPrefixCi(img, kSkip[i])) return 1;
    }
    return 0;
}

/*
 * Detect a parked / deep-idle domain from 250ms PERF_SET_STATE & FEEDBACK_READ deltas.
 * Active cores see ~8..45 feedback reads per 250ms (15-30ms PERFCHECK); parked domains see 0..1.
 */
static inline int PepIsDomainQuiet(uint32_t dSet, uint32_t dFb) {
    return (dSet == 0u && dFb <= 1u) ? 1 : 0;
}

/*
 * Compute target EPSS L3 frequency (kHz) from max active (non-parked) CPU domain clock.
 * Screen-off returns 0 (min LUT step 364 MHz); idle screen-on scales at 60% with 364 MHz floor
 * (lands at 364-614 MHz when cores idle), while touch/launch/boot keep responsive L3 floors.
 */
static inline uint32_t PepComputeL3TargetKhz(
    uint32_t dispState, uint32_t bootBoost,
    uint32_t touchActive, uint32_t launchActive,
    uint32_t maxActiveDomKhz)
{
    if (dispState == 0u) return 0u;
    uint32_t ratio = (bootBoost || launchActive || touchActive) ? 70u : 60u;
    uint32_t target = (uint32_t)(((uint64_t)maxActiveDomKhz * (uint64_t)ratio) / 100ULL);
    uint32_t floorKhz = 364000u;
    if (bootBoost || launchActive) {
        floorKhz = 1555000u;
    } else if (touchActive) {
        floorKhz = 1050000u;
    }
    return (target < floorKhz) ? floorKhz : target;
}

static inline int PepShouldFireCooldown(
    uint64_t nowQpc, uint64_t lastQpc, uint64_t qpcFreq, uint32_t cooldownMs)
{
    if (lastQpc == 0ULL) return 1;
    if (nowQpc < lastQpc || qpcFreq == 0ULL) return 0;
    return (((nowQpc - lastQpc) * 1000ULL) / qpcFreq) >= (uint64_t)cooldownMs;
}
