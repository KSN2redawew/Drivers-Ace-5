#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "../src/a740_sched.h"
#include "../src/adreno740_dmabuf.h"

static int mock_hw_done(uint32_t hw_fence, uint32_t flags, void *ctx)
{
    uint32_t completed = *(const uint32_t *)ctx;
    (void)flags;
    return ((int32_t)(completed - hw_fence) >= 0) ? 1 : 0;
}

int main(void)
{
    /* 1. Strict-priority cross-ring ordering: only stall higher-prio submit on lower-prio BO */
    assert(A740ShouldWaitCrossRing(2u, 0u) == 1); /* Ring 0 DWM waiting on Ring 2 app */
    assert(A740ShouldWaitCrossRing(3u, 0u) == 1);
    assert(A740ShouldWaitCrossRing(2u, 1u) == 1);
    assert(A740ShouldWaitCrossRing(0u, 2u) == 0); /* Ring 2 app NEVER CPU-waits on Ring 0 DWM */
    assert(A740ShouldWaitCrossRing(0u, 1u) == 0);
    assert(A740ShouldWaitCrossRing(2u, 2u) == 0); /* Same ring is FIFO */
    assert(A740ShouldWaitCrossRing(0u, 0u) == 0);

    /* 2. Time-guarded preemption reconcile: never race in-flight CP_SW (<50ms), allow >=50ms fallback */
    const uint64_t guard = 960000ULL; /* 50 ms @ 19.2 MHz */
    assert(A740CanReconcilePreempt(A740_PREEMPT_TRIGGERED, 0u, 1000ULL + 100ULL, 1000ULL, guard) == 0);
    assert(A740CanReconcilePreempt(A740_PREEMPT_TRIGGERED, 0u, 1000ULL + guard - 1ULL, 1000ULL, guard) == 0);
    assert(A740CanReconcilePreempt(A740_PREEMPT_TRIGGERED, 0u, 1000ULL + guard, 1000ULL, guard) == 1);
    assert(A740CanReconcilePreempt(A740_PREEMPT_TRIGGERED, A7XX_CP_CTX_SW_CNTL_STOP, 1000ULL + guard * 2ULL, 1000ULL, guard) == 0);
    assert(A740CanReconcilePreempt(A740_PREEMPT_NONE, 0u, 1000ULL + guard * 2ULL, 1000ULL, guard) == 0);
    assert(A740CanReconcilePreempt(A740_PREEMPT_TRIGGERED, 0u, 500ULL, 1000ULL, guard) == 0);
    assert(A740CanReconcilePreempt(A740_PREEMPT_TRIGGERED, 0u, 1000ULL + guard, 1000ULL, 0ULL) == 0);

    /* 3. DCVS downscale hysteresis: upscale instant, downscale held for 3 polls, thermal ceiling instant */
    uint32_t streak = 0u;
    assert(A740DcvsApplyDownHysteresis(4u, 11u, 11u, &streak, 3u) == 11u && streak == 0u);
    assert(A740DcvsApplyDownHysteresis(11u, 4u, 11u, &streak, 3u) == 11u && streak == 1u);
    assert(A740DcvsApplyDownHysteresis(11u, 4u, 11u, &streak, 3u) == 11u && streak == 2u);
    assert(A740DcvsApplyDownHysteresis(11u, 11u, 11u, &streak, 3u) == 11u && streak == 0u); /* burst resets streak */
    assert(A740DcvsApplyDownHysteresis(11u, 4u, 11u, &streak, 3u) == 11u && streak == 1u);
    assert(A740DcvsApplyDownHysteresis(11u, 4u, 11u, &streak, 3u) == 11u && streak == 2u);
    assert(A740DcvsApplyDownHysteresis(11u, 4u, 11u, &streak, 3u) == 4u  && streak == 0u); /* 3rd poll steps down */
    /* Thermal cap immediately clamps even during hysteresis hold */
    assert(A740DcvsApplyDownHysteresis(11u, 4u, 7u, &streak, 3u) == 7u && streak == 1u);

    /* 3b. Proportional multi-step GPU DCVS (45% target, [35%,55%] hold, >=75% panic->903MHz, 231MHz min) */
    assert(A740_DCVS_ACTIVE_MIN_OPP_IDX == 0u);
    assert(A740DcvsComputeDesiredHz(2100ULL, 10000ULL, 500000000ULL, 903000000ULL) < 250000000ULL); /* 21% busy no longer jumps to 903MHz */
    assert(A740DcvsComputeDesiredHz(4000ULL, 10000ULL, 500000000ULL, 903000000ULL) == 500000000ULL); /* deadband holds */
    {
        uint64_t mid = A740DcvsComputeDesiredHz(6000ULL, 10000ULL, 500000000ULL, 903000000ULL);
        assert(mid > 650000000ULL && mid < 700000000ULL); /* 60% @ 500MHz -> ~667MHz intermediate OPP */
    }
    assert(A740DcvsComputeDesiredHz(7500ULL, 10000ULL, 231000000ULL, 903000000ULL) == 903000000ULL); /* >=75% panic -> max */
    assert(A740DcvsComputeDesiredHz(9000ULL, 10000ULL, 903000000ULL, 903000000ULL) == 903000000ULL); /* clamped to max */
    assert(A740DcvsComputeDesiredHz(0ULL,    10000ULL, 500000000ULL, 903000000ULL) == 0ULL);         /* idle drops to min OPP0 */
    assert(A740DcvsShouldWakeBoost(0, 0u, 20ULL, 20u) == 1); /* waking from 231MHz boosts to 500MHz */
    assert(A740DcvsShouldWakeBoost(0, A740_DCVS_WAKE_BOOST_OPP_IDX - 1u, 20ULL, 20u) == 1);
    assert(A740DcvsShouldWakeBoost(0, A740_DCVS_WAKE_BOOST_OPP_IDX, 20ULL, 20u) == 0); /* already at wake floor */
    /* Inertia-scroll boost floor & downscale hold prevent mid-scroll 231MHz/bw=2 collapse */
    assert(A740_DCVS_TOUCH_BOOST_OPP_IDX >= 4u && A740_DCVS_TOUCH_BOOST_MS >= 600u);
    assert(A740_DCVS_DOWN_HOLD_POLLS >= 6u);

    /* 3d. Cross-driver DMA-BUF ABI parity with QcomIris.sys (adreno740_dmabuf.h) */
    assert(sizeof(A740_DMABUF_REQ) == 56u);
    assert(offsetof(A740_DMABUF_REQ, Magic)        == 0u);
    assert(offsetof(A740_DMABUF_REQ, Version)      == 4u);
    assert(offsetof(A740_DMABUF_REQ, Op)           == 8u);
    assert(offsetof(A740_DMABUF_REQ, GemHandle)    == 12u);
    assert(offsetof(A740_DMABUF_REQ, OwnerProcess) == 16u);
    assert(offsetof(A740_DMABUF_REQ, Cookie)       == 24u);
    assert(offsetof(A740_DMABUF_REQ, OutMdl)       == 32u);
    assert(offsetof(A740_DMABUF_REQ, OutSize)      == 40u);
    assert(offsetof(A740_DMABUF_REQ, OutFlags)     == 48u);
    assert(offsetof(A740_DMABUF_REQ, OutStatus)    == 52u);

    /* 3c. Gated 1 GHz (>903 MHz) load & thermal hysteresis gate */
    {
        int tblk = 0;
        /* Heavy load >=75% and cool (<80C) unlocks OPP13 (1000 MHz) */
        assert(A740DcvsApplyTurboGate(13u, 11u, 80u, 72000, 0u, &tblk) == 13u && tblk == 0);
        /* Medium load <75% stays capped at stock 903 MHz (OPP11) */
        assert(A740DcvsApplyTurboGate(13u, 11u, 60u, 60000, 0u, &tblk) == 11u && tblk == 0);
        /* >=80C blocks >903 MHz and latches thermal hysteresis */
        assert(A740DcvsApplyTurboGate(13u, 11u, 90u, 80000, 0u, &tblk) == 11u && tblk == 1);
        /* Still blocked in 77..79C hysteresis band */
        assert(A740DcvsApplyTurboGate(13u, 11u, 90u, 78000, 0u, &tblk) == 11u && tblk == 1);
        /* Drops below 77C -> cleanly re-enables 1000 MHz */
        assert(A740DcvsApplyTurboGate(13u, 11u, 90u, 76900, 0u, &tblk) == 13u && tblk == 0);
        /* Cooling active immediately blocks >903 MHz even if temp <77C */
        assert(A740DcvsApplyTurboGate(12u, 11u, 95u, 70000, 1u, &tblk) == 11u && tblk == 1);
    }

    /* 4. Per-node WDDM hardware-fence tracker FIFO, eviction, deadline expiry, and force-drain */
    assert(A740TrackClampSpanMs(0u, 1000u) == 1000u);
    assert(A740TrackClampSpanMs(50u, 1000u) == 50u);
    assert(A740TrackClampSpanMs(5000u, 1000u) == 1000u);

    A740_TRACK_QUEUE tq;
    A740_TRACK_ENTRY out[A740_TRACK_QUEUE_CAP], ev = {0};
    A740TrackQueueInit(&tq);
    for (uint32_t i = 1u; i <= A740_TRACK_QUEUE_CAP; i++) {
        A740_TRACK_ENTRY e = { 2u, i, 100u + i, 0u, 1000ULL + i * 10ULL };
        assert(A740TrackQueuePush(&tq, &e, &ev) == 0);
    }
    /* Pushing past capacity evicts oldest entry (wddm_fence=1) so no fence is ever leaked */
    {
        A740_TRACK_ENTRY e = { 2u, A740_TRACK_QUEUE_CAP + 1u, 100u + A740_TRACK_QUEUE_CAP + 1u, 0u, 5000ULL };
        assert(A740TrackQueuePush(&tq, &e, &ev) == 1 && ev.wddm_fence == 1u);
    }
    /* Strict FIFO: even if entry #3 (hw=103) is done, stop at #2 (hw=102) when completed=101 */
    uint32_t completed_hw = 101u;
    uint32_t popped = A740TrackQueuePopReady(&tq, mock_hw_done, &completed_hw, 0ULL, 0, out, A740_TRACK_QUEUE_CAP);
    assert(popped == 0u);
    /* Advance completed_hw to 103 -> retires wddm_fence=2 and 3 in strict FIFO order */
    completed_hw = 103u;
    popped = A740TrackQueuePopReady(&tq, mock_hw_done, &completed_hw, 0ULL, 0, out, A740_TRACK_QUEUE_CAP);
    assert(popped == 2u && out[0].wddm_fence == 2u && out[1].wddm_fence == 3u);
    /* Expire wddm_fence=4 via deadline now_qpc=1040 (deadline 1040 <= 1040; #5 is 1050 > 1040) */
    popped = A740TrackQueuePopReady(&tq, mock_hw_done, &completed_hw, 1040ULL, 0, out, A740_TRACK_QUEUE_CAP);
    assert(popped == 1u && out[0].wddm_fence == 4u);
    /* Force-drain flushes remaining entries monotonically */
    uint32_t rem = A740TrackQueuePopReady(&tq, mock_hw_done, &completed_hw, 0ULL, 1, out, A740_TRACK_QUEUE_CAP);
    assert(rem == A740_TRACK_QUEUE_CAP - 3u && out[0].wddm_fence == 5u && out[rem - 1u].wddm_fence == A740_TRACK_QUEUE_CAP + 1u);
    assert(tq.count == 0u);

    /* 5. F2 deep-idle releases GPU DDR bandwidth vote (bw_lvl=0 -> SH0/MC0/ACV invalid/0) */
    {
        uint32_t gl = 99u, bl = 99u;
        uint64_t hz = 0ULL;
        uint32_t cmds[3] = { 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
        A740IfpcFStateToOpp(2u, &gl, &bl, &hz);
        assert(gl == 1u && bl == 0u && hz == 231000000ULL);
        A740BuildDdrBwEntry(0u, 4800000u, 64u, 1u, 4700000u, 16u, 0u, 2u, cmds);
        assert((cmds[0] & (1u << 29)) == 0u && (cmds[1] & (1u << 29)) == 0u && (cmds[2] & (1u << 29)) == 0u);
    }

    /* 6. MSM DSI embedded DMA packet packing (short 0x05/0x15, long 0x39, VESA PPS 0x0A) */
    {
        uint8_t buf[140];
        const uint8_t s1[1] = { 0x10u };
        const uint8_t s2[2] = { 0xFFu, 0x2Au };
        const uint8_t l3[3] = { 0xBCu, 0x66u, 0x06u };
        uint8_t pps[128] = { 0x12u, 0x00u, 0x00u, 0xABu };
        assert(A740DsiPackEmbeddedDma(0x05u, s1, 1u, buf, sizeof(buf)) == 4u);
        assert(buf[0] == 0x10u && buf[1] == 0x00u && buf[2] == 0x05u && buf[3] == 0x80u);
        assert(A740DsiPackEmbeddedDma(0x15u, s2, 2u, buf, sizeof(buf)) == 4u);
        assert(buf[0] == 0xFFu && buf[1] == 0x2Au && buf[2] == 0x15u && buf[3] == 0x80u);
        assert(A740DsiPackEmbeddedDma(0x39u, l3, 3u, buf, sizeof(buf)) == 8u);
        assert(buf[0] == 3u && buf[1] == 0u && buf[2] == 0x39u && buf[3] == 0xC0u &&
               buf[4] == 0xBCu && buf[5] == 0x66u && buf[6] == 0x06u && buf[7] == 0xFFu);
        assert(A740DsiPackEmbeddedDma(0x0Au, pps, 128u, buf, sizeof(buf)) == 132u);
        assert(buf[0] == 128u && buf[1] == 0u && buf[2] == 0x0Au && buf[3] == 0xC0u &&
               buf[4] == 0x12u && buf[7] == 0xABu);
        assert(A740DsiPackEmbeddedDma(0x0Au, pps, 128u, buf, 128u) == 0u);
    }

    printf("test_sched_fix_host: ALL PASSED\n");
    return 0;
}
