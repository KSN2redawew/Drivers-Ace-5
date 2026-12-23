#include <assert.h>
#include <stdio.h>
#include "pep_logic.h"

static void make_u16(const char *s, uint16_t *out, uint32_t *len) {
    uint32_t i = 0;
    while (s[i]) { out[i] = (uint16_t)(unsigned char)s[i]; i++; }
    *len = i;
}

int main(void) {
    uint16_t buf[64];
    uint32_t n = 0;

    /* 1. DeviceId parser */
    make_u16("\\_SB.SYSM.CLUS.CPU0", buf, &n);
    assert(PepParseAcpiCpuDeviceId(buf, n) == 0);
    make_u16("\\_sb.sysm.clus.cpu7", buf, &n);
    assert(PepParseAcpiCpuDeviceId(buf, n) == 7);
    make_u16("\\_SB.SYSM.CLUS.CPU3", buf, &n);
    assert(PepParseAcpiCpuDeviceId(buf, n) == 3);
    make_u16("\\_SB.SYSM.CLUS.CPU8", buf, &n);
    assert(PepParseAcpiCpuDeviceId(buf, n) == -1);
    make_u16("\\_SB.SYSM.CLUS", buf, &n);
    assert(PepParseAcpiCpuDeviceId(buf, n) == -1);
    make_u16("\\_SB.GPU0", buf, &n);
    assert(PepParseAcpiCpuDeviceId(buf, n) == -1);
    make_u16("ACPI\\QCOM0750\\0", buf, &n);
    assert(PepParseAcpiCpuDeviceId(buf, n) == -1);

    /* 2. Discrete state builder (normalized Perf=1000 & hetero-scaled 580/860/1000) */
    const uint32_t lut[] = { 364800u, 364800u, 556800u, 1132800u, 1689600u, 2265600u };
    PEP_WIN_STATE st[PEP_MAX_STATES];
    uint32_t cnt = PepBuildDiscreteStates(lut, 6u, st, PEP_MAX_STATES);
    assert(cnt == 5u); /* duplicate 364800 deduplicated */
    assert(st[0].HwIdx == 5u && st[0].FreqMhz == 2266u && st[0].Perf == PEP_PERF_NOMINAL);
    assert(st[4].HwIdx == 1u && st[4].FreqMhz == 365u && st[4].Perf == 161u);
    for (uint32_t i = 1u; i < cnt; i++) {
        assert(st[i].FreqMhz < st[i - 1u].FreqMhz);
        assert(st[i].Perf < st[i - 1u].Perf);
    }

    assert(PepDomainTopPerf(0u, 1u) == 580u);
    assert(PepDomainTopPerf(1u, 1u) == 860u);
    assert(PepDomainTopPerf(2u, 1u) == 1000u);
    assert(PepDomainTopPerf(3u, 1u) == 860u);
    assert(PepDomainTopPerf(0u, 0u) == 1000u);

    PEP_WIN_STATE stA520[PEP_MAX_STATES];
    uint32_t cntA520 = PepBuildDiscreteStatesScaled(lut, 6u, 580u, stA520, PEP_MAX_STATES);
    assert(cntA520 == 5u && stA520[0].Perf == 580u && stA520[4].Perf == 93u);
    for (uint32_t i = 1u; i < cntA520; i++) {
        assert(stA520[i].Perf < stA520[i - 1u].Perf);
    }

    /* 2b. Perf & MHz floor helpers */
    assert(PepFindPerfFloorIdx(st, cnt, 400u) == 2u); /* 1133 MHz (Perf=500) */
    assert(PepFindPerfFloorIdx(st, cnt, 600u) == 1u); /* 1690 MHz (Perf=746) */
    assert(PepFindPerfFloorIdx(st, cnt, 1000u) == 0u);
    assert(PepFindPerfFloorIdx(st, cnt, 0u) == cnt - 1u);
    assert(PepFindFreqFloorIdx(st, cnt, 0u) == cnt);  /* 0 MHz = disabled sentinel */
    assert(PepFindFreqFloorIdx(st, cnt, 1459u) == 1u); /* 1690 MHz */
    assert(PepFindFreqFloorIdx(st, cnt, 2266u) == 0u);
    assert(PepFindFreqFloorIdx(st, cnt, 3000u) == 0u); /* clamps to max state */
    assert(PepPickStrongestFloor(cnt, cnt, 3u, 1u, 2u) == 1u);
    assert(PepPickStrongestFloor(cnt, cnt, cnt, cnt, cnt) == cnt);

    /* 2c. Thermal median filter & dual-stage smooth budget controller */
    assert(PepMedian3(450, 780, 460) == 460); /* rejects single 78C launch spike */
    assert(PepMedian3(780, 790, 460) == 780); /* sustained 2-sample heat passes */
    assert(PepUpdateThermalBudget(1030, 450, 800, 1000u) == 0u);   /* raw >= 103C silicon emergency cutoff */
    assert(PepUpdateThermalBudget(960, 450, 800, 1000u) == 850u);  /* raw >= 96C smooth step-down (no 365MHz cliff) */
    assert(PepUpdateThermalBudget(960, 450, 800, 400u) == 350u);   /* raw >= 96C clamps to 350 floor */
    assert(PepUpdateThermalBudget(920, 460, 800, 1000u) == 1000u); /* single 92C charging burst does not slam */
    assert(PepUpdateThermalBudget(840, 840, 800, 1000u) == 960u);  /* 20 + 40/2 = 40 drop */
    assert(PepUpdateThermalBudget(840, 840, 800, 360u) == 350u);   /* median floor 350 */
    assert(PepUpdateThermalBudget(780, 780, 800, 700u) == 700u);   /* deadband (77..80C) holds */
    assert(PepUpdateThermalBudget(770, 770, 800, 700u) == 800u);   /* <= max-3C recovers +100/tick */
    assert(PepUpdateThermalBudget(600, 600, 800, 960u) == 1000u);  /* caps at 1000 */

    /* 2c2. Big-core-first domain thermal cap & floor/cap recovery helper */
    assert(PepThermalCapWinState(0u, 18u, 1000u) == 0u);
    assert(PepThermalCapWinState(0u, 18u, 350u) == 0u);  /* A520 stays uncapped at normal floor 350 */
    assert(PepThermalCapWinState(0u, 18u, 200u) == 8u);  /* A520 mid-cap only below 350 */
    assert(PepThermalCapWinState(0u, 18u, 0u) == 17u);   /* emergency floor */
    assert(PepThermalCapWinState(2u, 35u, 350u) > PepThermalCapWinState(1u, 29u, 350u)); /* X4 caps harder than A720 */
    assert(PepThermalCapWinState(1u, 29u, 350u) == 14u); /* A720 gets +150 headroom (eff=500 -> ~halfway, ~1.7GHz) */
    assert(PepThermalCapWinState(3u, 29u, 350u) == 14u);
    assert(PepThermalCapWinState(2u, 35u, 0u) == 34u);
    assert(PepApplyFloorAndCap(18u, 0u, 18u, 17u) == 17u); /* clamped down when hot */
    assert(PepApplyFloorAndCap(18u, 0u, 18u, 0u) == 0u);   /* immediately recovers to ReqWinState=0 when cap clears */

    /* 2d. Safe DDR selector (never 548 MHz, display-on >= 2736 MHz, touch=3686, launch=4224) */
    assert(PepSelectDdrIdx(0u, 1000u, 3300u, 1u, 1u) == 1u); /* screen off -> 1557 MHz */
    assert(PepSelectDdrIdx(1u, 0u, 3300u, 1u, 1u) == 2u);    /* emergency thermal -> 2094 MHz */
    assert(PepSelectDdrIdx(1u, 1000u, 1400u, 0u, 0u) == 3u); /* display-on idle -> 2736 MHz */
    assert(PepSelectDdrIdx(1u, 1000u, 1400u, 1u, 0u) == 5u); /* touch active -> 3686 MHz */
    assert(PepSelectDdrIdx(1u, 1000u, 1400u, 0u, 1u) == 6u); /* launch active -> 4224 MHz */
    assert(PepSelectDdrIdx(1u, 1000u, 2957u, 0u, 0u) == 6u); /* high CPU -> 4224 MHz */
    assert(PepSelectDdrIdx(1u, 500u, 2957u, 0u, 1u) == 3u);  /* thermal budget caps DDR */

    /* 3. State selection & clamping (0=highest, cnt-1=lowest, max <= min) */
    uint32_t sel = 99u;
    assert(PepSelectDiscreteState(5u, 4u, 0u, 2u, 5u, 0u, &sel) && sel == 2u);
    /* Clamp desired above max (smaller index) to max */
    assert(PepSelectDiscreteState(5u, 4u, 1u, 0u, 5u, 0u, &sel) && sel == 1u);
    /* Clamp desired below min (larger index) to min */
    assert(PepSelectDiscreteState(5u, 3u, 0u, 4u, 5u, 0u, &sel) && sel == 3u);
    /* Boot floor lifts floor requests (larger index) to floorWinState */
    assert(PepSelectDiscreteState(5u, 4u, 0u, 4u, 1u, 0u, &sel) && sel == 1u);
    /* Thermal cap always beats boot floor when hot */
    assert(PepSelectDiscreteState(5u, 4u, 0u, 4u, 1u, 3u, &sel) && sel == 3u);
    assert(PepSelectDiscreteState(5u, 4u, 0u, 0u, 5u, 2u, &sel) && sel == 2u);
    /* Reject invalid max > min and autonomous 0xFF */
    assert(!PepSelectDiscreteState(5u, 1u, 3u, 2u, 5u, 0u, &sel));
    assert(!PepSelectDiscreteState(5u, 4u, 0u, 0xFFu, 5u, 0u, &sel));

    /* 4. LaunchBoost image filter & cooldown */
    assert(PepIsBackgroundImageName("svchost.exe") == 1);
    assert(PepIsBackgroundImageName("CONHOST.EXE") == 1);
    assert(PepIsBackgroundImageName("RuntimeBroker.") == 1);
    assert(PepIsBackgroundImageName("CompatTelRunne") == 1);
    assert(PepIsBackgroundImageName("tb710boost.exe") == 1);
    assert(PepIsBackgroundImageName("") == 1);
    assert(PepIsBackgroundImageName("msedge.exe") == 0);
    assert(PepIsBackgroundImageName("SystemSettings") == 0);
    assert(PepIsBackgroundImageName("explorer.exe") == 0);
    assert(PepIsBackgroundImageName("notepad.exe") == 0);
    assert(PepShouldFireCooldown(1000ULL, 0ULL, 19200000ULL, 1200u) == 1);
    assert(PepShouldFireCooldown(19200000ULL, 10000000ULL, 19200000ULL, 1200u) == 0);
    assert(PepShouldFireCooldown(35000000ULL, 10000000ULL, 19200000ULL, 1200u) == 1);
    assert(sizeof(TB710_BOOST_REQ) == 8u);

    /* 5. Parked-domain quiet detector & idle L3 floor selector */
    assert(PepIsDomainQuiet(0u, 0u) == 1);
    assert(PepIsDomainQuiet(0u, 1u) == 1);
    assert(PepIsDomainQuiet(0u, 2u) == 0);
    assert(PepIsDomainQuiet(1u, 0u) == 0);
    assert(PepComputeL3TargetKhz(0u, 0u, 1u, 1u, 3302000u) == 0u);       /* display off -> min L3 (364 MHz) */
    assert(PepComputeL3TargetKhz(1u, 1u, 0u, 0u, 600000u) == 1555000u); /* boot boost floor */
    assert(PepComputeL3TargetKhz(1u, 0u, 0u, 1u, 600000u) == 1555000u); /* launch boost floor */
    assert(PepComputeL3TargetKhz(1u, 0u, 1u, 0u, 600000u) == 1050000u); /* touch boost floor */
    assert(PepComputeL3TargetKhz(1u, 0u, 0u, 0u, 557000u) == 364000u);  /* quiet idle -> 364 MHz floor */
    assert(PepComputeL3TargetKhz(1u, 0u, 0u, 0u, 768000u) == 460800u);  /* light idle -> ~461 MHz (within 364-614) */
    assert(PepComputeL3TargetKhz(1u, 0u, 0u, 0u, 1018000u) == 610800u); /* mild active -> ~611 MHz */
    assert(PepComputeL3TargetKhz(1u, 0u, 0u, 0u, 3302000u) == 1981200u);/* full X4 load -> max L3 */

    puts("test_pep_math: ALL PASSED");
    return 0;
}
