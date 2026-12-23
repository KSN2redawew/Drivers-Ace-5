/*
 * probe2_main.c - Live Phase B2 Adreno 750 Silicon Smoke-Test Harness
 * Links the exact production hw.c + a740_sched.c + log.c + smc_arm64.S from tb710gpu
 * to verify full SM8650 GPU bring-up (RPMh, GPUCC, qcom_scm_gpu_init_regs, GMU, HFI,
 * OOB, P2S HWCG, LLCC, CB0 split TTBR1, SQE, ZAP PAS13, 4-ring preempt, PM4 IB1,
 * DCVS, TSENS2) and clean HwStop() teardown BEFORE installing the WDDM display driver.
 */
#include "adreno740.h"

/* Minimal stubs for the 2 msm.c helpers referenced by hw.c recovery/crash paths */
VOID MsmRemapAllBos(VOID) {}
ULONG MsmReadIovaDwords(ULONGLONG Ttbr0Pa, ULONGLONG Iova, PULONG OutDwords, ULONG MaxDwords)
{
    UNREFERENCED_PARAMETER(Ttbr0Pa);
    UNREFERENCED_PARAMETER(Iova);
    UNREFERENCED_PARAMETER(OutDwords);
    UNREFERENCED_PARAMETER(MaxDwords);
    return 0u;
}

static VOID Probe2Unload(PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
    LogPrint("probe2: Unload\n");
    LogFlush();
    LogClose();
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(RegistryPath);
    DriverObject->DriverUnload = Probe2Unload;

    LogOpen();
    LogPrint("==== TB710FU Phase B2 Live Adreno 750 Hardware Bring-Up Test ====\n");
    LogFlush();

    HwInit();
    BOOLEAN started = HwStart();
    LogPrint("probe2: HwStart() -> %u (ready=%u wedged=%u split=%u rt=%u maxFreq=%lluMHz curFreq=%lluMHz tsens=%u)\n",
             started ? 1u : 0u,
             HwReady() ? 1u : 0u,
             HwWedged() ? 1u : 0u,
             HwSplitPagetables() ? 1u : 0u,
             HwHasRayTracing() ? 1u : 0u,
             HwMaxFreqHz() / 1000000ULL,
             HwCurrentFreqHz() / 1000000ULL,
             HwReadTsens());
    LogFlush();

    if (started) {
        /* Allocate 1-page GPU BO, write a valid PM4 NOP IB1, submit and wait for hardware fence */
        ULONGLONG ibIova = 0ULL;
        PVOID ibKva = NULL;
        PMDL ibMdl = TgAllocContiguousPages(PAGE_SIZE, 0u, &ibIova, &ibKva);
        if (ibMdl != NULL && ibKva != NULL && ibIova != 0ULL) {
            volatile ULONG *dw = (volatile ULONG *)ibKva;
            dw[0] = A740Pm4Type7(0x10u, 1u); /* CP_NOP(1) */
            dw[1] = 0x1337BEEFu;
            dw[2] = A740Pm4Type7(0x10u, 1u);
            dw[3] = 0xCAFEBABEu;
            KeMemoryBarrier();

            ULONG ibDwords = 4u;
            ULONG fence = 0u;
            NTSTATUS st = HwSubmit(&ibIova, &ibDwords, 1u, &fence);
            BOOLEAN waited = NT_SUCCESS(st) ? HwWaitFenceEx(fence, 1000u, FALSE) : FALSE;
            LogPrint("probe2: PM4 IB1 submit st=0x%08x fence=%u done=%u waited=%u ts=0x%llx busy=%llu\n",
                     st, fence, HwCompletedFence(), waited ? 1u : 0u,
                     HwTimestamp(), HwReadGpuBusyCycles());
            TgFreeContiguousPages(ibMdl, ibKva, PAGE_SIZE, ibIova);
        } else {
            LogPrint("probe2: TgAllocContiguousPages failed!\n");
        }
        LogFlush();

        /* Clean full teardown back to cold state */
        HwStop();
        LogPrint("probe2: HwStop() clean teardown complete\n");
    }

    LogPrint("==== Phase B2 Test Complete ====\n");
    LogFlush();
    return STATUS_SUCCESS;
}
