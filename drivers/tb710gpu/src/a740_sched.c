/*
 * a740_sched.c - Adreno 740 Multi-Priority Ring Scheduler, Preemption & DPU1 MPO Validation
 */
#include "a740_sched.h"

uint32_t A740SchedClampPrio(uint32_t prio)
{
    return (prio < A740_NR_RINGS) ? prio : (A740_NR_RINGS - 1u);
}

void A740SchedInit(A740_SCHED_STATE *s)
{
    uint32_t i;
    if (!s) return;
    for (i = 0; i < A740_NR_RINGS; i++) {
        s->rings[i].ring_id = i;
        s->rings[i].submitted_fence = 0u;
        s->rings[i].completed_fence = 0u;
        s->rings[i].pending_count = 0u;
        s->rings[i].preempt_out_count = 0u;
        s->rings[i].preempt_in_count = 0u;
        s->rings[i].submit_total = 0ULL;
    }
    s->cur_ring = 0u;
    s->next_ring = 0u;
    s->preempt_state = A740_PREEMPT_NONE;
    s->preempt_total = 0u;
    s->preempt_faults = 0u;
    s->active_fstate = 0u;
    s->ifpc_transitions = 0u;
}

void A740PreemptRecordInit(A740_PREEMPT_RECORD *rec,
                           uint64_t rbase_iova,
                           uint64_t rptr_iova,
                           uint64_t bv_rptr_iova,
                           uint64_t save_data_iova)
{
    (void)save_data_iova;
    if (!rec) return;
    rec->magic = A740_PREEMPT_MAGIC;
    rec->info = 0u;
    rec->err_no = 0u;
    rec->data = 0u;
    rec->cntl = A740_RB_CNTL_DEFAULT; /* Exact mainline a6xx_preempt_hw_init: MSM_GPU_RB_CNTL_DEFAULT */
    rec->rptr = 0u;
    rec->wptr = 0u;
    rec->_pad0 = 0u;
    rec->rptr_addr = rptr_iova;
    rec->rbase = rbase_iova;
    rec->counter = 0ULL;
    rec->bv_rptr_addr = bv_rptr_iova;
}

void A740PreemptSmmuInfoInit(A740_CP_SMMU_INFO *info,
                             uint64_t ttbr0_pa,
                             uint32_t context_idr)
{
    if (!info) return;
    info->magic = A740_SMMU_INFO_MAGIC;
    info->_pad4 = 0u;
    info->ttbr0 = ttbr0_pa;
    info->asid = 0xDECAFBADu;
    info->context_idr = context_idr;
    info->context_bank = 0u;
}

/* Exact mainline a6xx_preempt.c: preempt_prepare_postamble() (11 dwords) */
uint32_t A740BuildPreemptPostamble(uint32_t *out_dw, uint32_t cap_dw)
{
    uint32_t n = 0u;
    if (!out_dw || cap_dw < 11u) return 0u;
    out_dw[n++] = A740Pm4Type7(A740_CP_REG_RMW, 3u);
    out_dw[n++] = REG_A7XX_RBBM_PERFCTR_SRAM_INIT_CMD;
    out_dw[n++] = 0u;
    out_dw[n++] = 1u;
    out_dw[n++] = A740Pm4Type7(A740_CP_WAIT_REG_MEM, 6u);
    out_dw[n++] = 0x3u; /* WRITE_EQ, register poll */
    out_dw[n++] = REG_A7XX_RBBM_PERFCTR_SRAM_INIT_STATUS;
    out_dw[n++] = 0u;
    out_dw[n++] = 1u;
    out_dw[n++] = 1u;
    out_dw[n++] = 0u;
    return n;
}

/* Exact mainline a6xx_gpu.c: a6xx_emit_set_pseudo_reg() (17 dwords) */
uint32_t A740EmitSetPseudoReg(uint32_t *out_dw,
                              uint32_t cap_dw,
                              uint64_t preempt_rec_iova,
                              uint64_t postamble_iova,
                              uint32_t postamble_dwords)
{
    uint32_t n = 0u;
    if (!out_dw || cap_dw < 17u) return 0u;
    out_dw[n++] = A740Pm4Type7(A740_CP_SET_PSEUDO_REG, 12u);
    out_dw[n++] = A740_PSEUDO_SMMU_INFO;
    out_dw[n++] = 0u;
    out_dw[n++] = 0u;
    out_dw[n++] = A740_PSEUDO_NON_SECURE_SAVE_ADDR;
    out_dw[n++] = (uint32_t)preempt_rec_iova;
    out_dw[n++] = (uint32_t)(preempt_rec_iova >> 32);
    out_dw[n++] = A740_PSEUDO_NON_PRIV_SAVE_ADDR;
    out_dw[n++] = 0u;
    out_dw[n++] = 0u;
    out_dw[n++] = A740_PSEUDO_COUNTER;
    out_dw[n++] = 0u;
    out_dw[n++] = 0u;

    out_dw[n++] = A740Pm4Type7(A740_CP_SET_AMBLE, 3u);
    out_dw[n++] = (uint32_t)postamble_iova;
    out_dw[n++] = (uint32_t)(postamble_iova >> 32);
    out_dw[n++] = (postamble_dwords & 0xFFFFFu) | A740_AMBLE_TYPE_KMD;
    return n;
}

void A740SchedOnSubmit(A740_SCHED_STATE *s, uint32_t prio, uint32_t fence)
{
    uint32_t r;
    if (!s) return;
    r = A740SchedClampPrio(prio);
    s->rings[r].submitted_fence = fence;
    s->rings[r].pending_count++;
    s->rings[r].submit_total++;
}

void A740SchedOnComplete(A740_SCHED_STATE *s, uint32_t prio, uint32_t fence)
{
    uint32_t r;
    if (!s) return;
    r = A740SchedClampPrio(prio);
    s->rings[r].completed_fence = fence;
    if (s->rings[r].pending_count > 0u) {
        s->rings[r].pending_count--;
    }
}

uint32_t A740SchedPickNextRing(const A740_SCHED_STATE *s)
{
    uint32_t i;
    if (!s) return 0u;
    for (i = 0; i < A740_NR_RINGS; i++) {
        if (s->rings[i].pending_count > 0u) {
            return i;
        }
    }
    return s->cur_ring;
}

int A740SchedBeginPreempt(A740_SCHED_STATE *s, uint32_t target_ring)
{
    uint32_t r;
    if (!s) return -1;
    r = A740SchedClampPrio(target_ring);
    if (s->preempt_state != A740_PREEMPT_NONE) {
        return 0; /* Preemption already in flight */
    }
    if (r == s->cur_ring) {
        return 0; /* Already on target ring */
    }
    s->next_ring = r;
    s->preempt_state = A740_PREEMPT_TRIGGERED;
    return 1;
}

int A740SchedMarkPending(A740_SCHED_STATE *s)
{
    if (!s || s->preempt_state != A740_PREEMPT_TRIGGERED) {
        return -1;
    }
    s->preempt_state = A740_PREEMPT_PENDING;
    return 0;
}

int A740SchedCompletePreempt(A740_SCHED_STATE *s)
{
    if (!s) return -1;
    if (s->preempt_state != A740_PREEMPT_TRIGGERED &&
        s->preempt_state != A740_PREEMPT_PENDING) {
        return -1;
    }
    if (s->cur_ring < A740_NR_RINGS) {
        s->rings[s->cur_ring].preempt_out_count++;
    }
    s->cur_ring = A740SchedClampPrio(s->next_ring);
    s->rings[s->cur_ring].preempt_in_count++;
    s->preempt_total++;
    s->preempt_state = A740_PREEMPT_NONE;
    return 0;
}

void A740SchedFaultPreempt(A740_SCHED_STATE *s)
{
    if (!s) return;
    s->preempt_state = A740_PREEMPT_FAULTED;
    s->preempt_faults++;
}

void A740IfpcFStateToOpp(uint32_t fstate, uint32_t *out_gpu_lvl, uint32_t *out_bw_lvl, uint64_t *out_freq_hz)
{
    /* SM8650 Adreno 750 OPPs: 1=231MHz .. 5=500MHz .. 11=834MHz (BW: 1=2.14GB/s, 3=8.17GB/s, 6=14.4GB/s) */
    uint32_t gl = 11u, bl = 6u;
    uint64_t hz = 834000000ULL;

    if (fstate == 1u) {
        /* F1: Light Idle (500 MHz OPP5, BW level 3) */
        gl = 5u; bl = 3u; hz = 500000000ULL;
    } else if (fstate >= 2u) {
        /* F2: Deep Idle (231 MHz OPP1, BW level 0 = 0 GB/s releases GPU DDR vote) */
        gl = 1u; bl = 0u; hz = 231000000ULL;
    }
    if (out_gpu_lvl) *out_gpu_lvl = gl;
    if (out_bw_lvl)  *out_bw_lvl  = bl;
    if (out_freq_hz) *out_freq_hz = hz;
}

/* D3DDDIFORMAT numeric constants (from d3dukmdt.h) so this stays host-testable */
#define A740_D3DFMT_A8R8G8B8   21u
#define A740_D3DFMT_X8R8G8B8   22u
#define A740_D3DFMT_A8B8G8R8   32u
#define A740_D3DFMT_X8B8G8R8   33u
#define A740_D3DFMT_A2B10G10R10 31u
#define A740_D3DFMT_NV12       0x3231564Eu /* MAKEFOURCC('N','V','1','2') */

int A740DpuValidateMpoPlane(int32_t src_w, int32_t src_h,
                            int32_t dst_w, int32_t dst_h,
                            uint32_t rotation,
                            uint32_t d3d_format)
{
    if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) {
        return 0;
    }
    /* SM8550 DPU 9.0 max SSPP fetch width (dual-SSPP supports up to 8192) */
    if (src_w > 8192 || src_h > 8192 || dst_w > 8192 || dst_h > 8192) {
        return 0;
    }
    /* Only identity rotation (1 == D3DDDI_ROTATION_IDENTITY) on direct scanout pipes */
    if (rotation != 1u) {
        return 0;
    }
    /* QSEED4 scaling range: max 8x upscale, max 4x downscale (0.25x shrink) */
    if ((int64_t)dst_w > (int64_t)src_w * 8 || (int64_t)dst_h > (int64_t)src_h * 8) {
        return 0;
    }
    if ((int64_t)dst_w * 4 < (int64_t)src_w || (int64_t)dst_h * 4 < (int64_t)src_h) {
        return 0;
    }
    switch (d3d_format) {
    case 0u: /* unknown/default X8R8G8B8 */
    case A740_D3DFMT_A8R8G8B8:
    case A740_D3DFMT_X8R8G8B8:
    case A740_D3DFMT_A8B8G8R8:
    case A740_D3DFMT_X8B8G8R8:
    case A740_D3DFMT_A2B10G10R10:
    case A740_D3DFMT_NV12:
        return 1;
    default:
        return 0;
    }
}

/* ===== P4: Per-Process GpuMmu Virtual Address Isolation & CP_SMMU_TABLE_UPDATE ===== */

uint32_t A740Pm4Parity(uint32_t v)
{
    uint32_t x = v ^ (v >> 4) ^ (v >> 8) ^ (v >> 12) ^
                 (v >> 16) ^ (v >> 20) ^ (v >> 24) ^ (v >> 28);
    return (0x9669u >> (x & 0xFu)) & 1u;
}

uint32_t A740Pm4Type7(uint32_t opcode, uint32_t count)
{
    uint32_t op = opcode & 0x7Fu;
    uint32_t cnt = count & 0x7FFFu;
    return 0x70000000u | cnt | (A740Pm4Parity(cnt) << 15) |
           (op << 16) | (A740Pm4Parity(op) << 23);
}

uint64_t A740BuildArm64Pte(uint64_t phys_addr,
                           uint32_t wddm_level,
                           int valid,
                           int zero_pte,
                           int read_only,
                           int no_execute,
                           int cache_coherent)
{
    uint64_t attr;

    if (!valid || zero_pte) {
        return 0ULL;
    }
    if ((phys_addr & A740_PT_PAGE_MASK) != 0ULL || phys_addr >= A740_PA_LIMIT) {
        return 0ULL;
    }
    if (wddm_level > 0u) {
        /* WDDM level 1 (L2) or level 2 (L1 root): ARMv8 next-level table descriptor */
        return (phys_addr & A740_PTE_PA_MASK) | A740_PTE_VALID_TABLE;
    }
    /* WDDM level 0 (ARMv8 L3 leaf 4 KiB page descriptor) */
    if (cache_coherent) {
        attr = read_only ? A740_PTE_ATTR_RO_WB : A740_PTE_ATTR_RW_WB;
    } else {
        attr = read_only ? A740_PTE_ATTR_RO_NC : A740_PTE_ATTR_RW_NC;
    }
    if (!no_execute) {
        attr &= ~A740_PTE_UXN_PXN_MASK;
    }
    return (phys_addr & A740_PTE_PA_MASK) | attr;
}

uint32_t A740EmitSmmuTableUpdate(uint32_t *out_dw,
                                 uint32_t cap_dw,
                                 uint64_t ttbr0_pa,
                                 uint16_t asid,
                                 uint32_t context_bank,
                                 uint64_t fence_va,
                                 uint32_t prev_seqno,
                                 uint64_t memptr_ttbr0_va,
                                 uint32_t ctx_seqno)
{
    uint32_t need = 22u;
    uint32_t n = 0u;
    uint32_t ttbr_lo, ttbr_hi;

    if (!out_dw || ttbr0_pa == 0ULL ||
        (ttbr0_pa & A740_PT_PAGE_MASK) != 0ULL ||
        ttbr0_pa >= A740_PA_LIMIT) {
        return 0u;
    }
    if (fence_va != 0ULL) {
        need += 5u;
    }
    if (memptr_ttbr0_va != 0ULL) {
        need += 6u;
    }
    if (cap_dw < need) {
        return 0u;
    }

    ttbr_lo = (uint32_t)(ttbr0_pa & 0xFFFFFFFFULL);
    ttbr_hi = (uint32_t)((ttbr0_pa >> 32) & 0xFFFFULL);

    /* Mainline a6xx_set_pagetable() for ADRENO_7XX_GEN1 (Adreno 740) */
    if (fence_va != 0ULL) {
        out_dw[n++] = A740Pm4Type7(A740_CP_WAIT_TIMESTAMP, 4u);
        out_dw[n++] = 0u;
        out_dw[n++] = (uint32_t)(fence_va & 0xFFFFFFFFULL);
        out_dw[n++] = (uint32_t)(fence_va >> 32);
        out_dw[n++] = prev_seqno;
    }

    out_dw[n++] = A740Pm4Type7(A740_CP_THREAD_CONTROL, 1u);
    out_dw[n++] = A740_CP_THREAD_SYNC | A740_CP_THREAD_BOTH;

    out_dw[n++] = A740Pm4Type7(A740_CP_RESET_CONTEXT_STATE, 1u);
    out_dw[n++] = A740_CP_RESET_CTX_ALL;

    out_dw[n++] = A740Pm4Type7(A740_CP_THREAD_CONTROL, 1u);
    out_dw[n++] = A740_CP_THREAD_SYNC | A740_CP_THREAD_BOTH;

    out_dw[n++] = A740Pm4Type7(A740_CP_EVENT_WRITE, 1u);
    out_dw[n++] = A740_EVENT_LRZ_FLUSH_INVALIDATE;

    out_dw[n++] = A740Pm4Type7(A740_CP_THREAD_CONTROL, 1u);
    out_dw[n++] = A740_CP_THREAD_SYNC | A740_CP_THREAD_BR;

    /* Mainline a6xx_set_pagetable(): drain all in-flight UCHE/GMEM accesses before switching TTBR0 */
    out_dw[n++] = A740Pm4Type7(A740_CP_WAIT_FOR_IDLE, 0u);

    /* CP_SMMU_TABLE_UPDATE (0x53): TTBR0_LO, TTBR0_HI[15:0] | ASID[31:16], CONTEXTIDR=0, CB */
    out_dw[n++] = A740Pm4Type7(A740_CP_SMMU_TABLE_UPDATE, 4u);
    out_dw[n++] = ttbr_lo;
    out_dw[n++] = ttbr_hi | (((uint32_t)asid) << 16);
    out_dw[n++] = 0u;
    out_dw[n++] = context_bank;

    if (memptr_ttbr0_va != 0ULL) {
        out_dw[n++] = A740Pm4Type7(A740_CP_MEM_WRITE, 5u);
        out_dw[n++] = (uint32_t)(memptr_ttbr0_va & 0xFFFFFFFFULL);
        out_dw[n++] = (uint32_t)(memptr_ttbr0_va >> 32);
        out_dw[n++] = ttbr_lo;
        out_dw[n++] = ttbr_hi | (((uint32_t)asid) << 16);
        out_dw[n++] = ctx_seqno;
    }

    out_dw[n++] = A740Pm4Type7(A740_CP_THREAD_CONTROL, 1u);
    out_dw[n++] = A740_CP_THREAD_SYNC | A740_CP_THREAD_BR;

    out_dw[n++] = A740Pm4Type7(A740_CP_EVENT_WRITE, 1u);
    out_dw[n++] = A740_EVENT_CACHE_INVALIDATE;

    /* Mainline a6xx_set_pagetable(): barrier ME + PFP/SQE so subsequent IB1/IB2 fetches
     * can NEVER prefetch through stale UCHE/SMMU lines from the previous ASID! */
    out_dw[n++] = A740Pm4Type7(A740_CP_WAIT_FOR_IDLE, 0u);
    out_dw[n++] = A740Pm4Type7(A740_CP_WAIT_FOR_ME, 0u);

    return n;
}

void A740AsidPoolInit(A740_ASID_POOL *pool)
{
    uint32_t i;
    if (!pool) return;
    for (i = 0u; i < 4u; i++) {
        pool->bitmap[i] = 0ULL;
    }
    /* Reserve ASIDs 0..15 (0=global, 1=kernel CB0, 2=GMU CB2, 3..15=system reserved) */
    pool->bitmap[0] = 0x0000FFFFULL;
    pool->active_count = 0u;
}

uint16_t A740AsidAlloc(A740_ASID_POOL *pool)
{
    uint32_t asid;
    if (!pool) return 0u;
    for (asid = A740_ASID_MIN; asid <= A740_ASID_MAX; asid++) {
        uint32_t word = asid >> 6;
        uint64_t mask = 1ULL << (asid & 63u);
        if ((pool->bitmap[word] & mask) == 0ULL) {
            pool->bitmap[word] |= mask;
            pool->active_count++;
            return (uint16_t)asid;
        }
    }
    return 0u;
}

void A740AsidFree(A740_ASID_POOL *pool, uint16_t asid)
{
    uint32_t word;
    uint64_t mask;
    if (!pool || asid < A740_ASID_MIN || asid > A740_ASID_MAX) return;
    word = ((uint32_t)asid) >> 6;
    mask = 1ULL << (asid & 63u);
    if ((pool->bitmap[word] & mask) != 0ULL) {
        pool->bitmap[word] &= ~mask;
        if (pool->active_count > 0u) {
            pool->active_count--;
        }
    }
}

void A740VmInit(A740_VM_SPACE *vm, uint16_t asid, uint64_t ttbr0_pa)
{
    uint32_t i;
    if (!vm) return;
    vm->asid = asid;
    vm->reserved0 = 0u;
    vm->tlb_generation = 1u;
    vm->ttbr0_pa = ttbr0_pa;
    vm->range_count = 0u;
    vm->switch_count = 0u;
    vm->mapped_bytes = 0ULL;
    for (i = 0u; i < A740_VM_MAX_RANGES; i++) {
        vm->ranges[i].va = 0ULL;
        vm->ranges[i].pa = 0ULL;
        vm->ranges[i].size = 0ULL;
        vm->ranges[i].flags = 0u;
        vm->ranges[i].valid = 0u;
    }
}

static int a740_vm_find_free_slot(const A740_VM_SPACE *vm)
{
    uint32_t i;
    for (i = 0u; i < A740_VM_MAX_RANGES; i++) {
        if (!vm->ranges[i].valid) {
            return (int)i;
        }
    }
    return -1;
}

int A740VmUnmapRange(A740_VM_SPACE *vm, uint64_t va, uint64_t size)
{
    uint64_t end;
    uint32_t i;

    if (!vm || size == 0ULL || (va & A740_PT_PAGE_MASK) != 0ULL ||
        (size & A740_PT_PAGE_MASK) != 0ULL || va >= A740_VA_LIMIT ||
        size > A740_VA_LIMIT - va) {
        return -1;
    }
    end = va + size;

    for (i = 0u; i < A740_VM_MAX_RANGES; i++) {
        A740_VM_RANGE *r = &vm->ranges[i];
        uint64_t r_end;
        if (!r->valid) continue;
        r_end = r->va + r->size;
        if (r_end <= va || r->va >= end) {
            continue; /* Disjoint */
        }
        if (va <= r->va && end >= r_end) {
            /* Fully covered -> remove */
            vm->mapped_bytes -= r->size;
            r->valid = 0u;
            r->size = 0ULL;
            if (vm->range_count > 0u) vm->range_count--;
        } else if (va <= r->va && end < r_end) {
            /* Trim prefix */
            uint64_t cut = end - r->va;
            r->va = end;
            r->pa += cut;
            r->size -= cut;
            vm->mapped_bytes -= cut;
        } else if (va > r->va && end >= r_end) {
            /* Trim suffix */
            uint64_t cut = r_end - va;
            r->size -= cut;
            vm->mapped_bytes -= cut;
        } else {
            /* Split in middle: keep prefix in r, move suffix to free slot */
            int slot = a740_vm_find_free_slot(vm);
            uint64_t prefix_sz = va - r->va;
            uint64_t suffix_sz = r_end - end;
            uint64_t suffix_off = end - r->va;
            if (slot >= 0) {
                A740_VM_RANGE *tail = &vm->ranges[slot];
                tail->va = end;
                tail->pa = r->pa + suffix_off;
                tail->size = suffix_sz;
                tail->flags = r->flags;
                tail->valid = 1u;
                vm->range_count++;
                r->size = prefix_sz;
                vm->mapped_bytes -= (end - va);
            } else {
                /* Table full: drop suffix cleanly to keep state consistent */
                vm->mapped_bytes -= (r->size - prefix_sz);
                r->size = prefix_sz;
            }
        }
    }
    return 0;
}

int A740VmMapRange(A740_VM_SPACE *vm, uint64_t va, uint64_t pa, uint64_t size, uint32_t flags)
{
    uint32_t i;
    int slot;

    if (!vm || size == 0ULL ||
        (va & A740_PT_PAGE_MASK) != 0ULL ||
        (pa & A740_PT_PAGE_MASK) != 0ULL ||
        (size & A740_PT_PAGE_MASK) != 0ULL ||
        va >= A740_VA_LIMIT || size > A740_VA_LIMIT - va ||
        pa >= A740_PA_LIMIT || size > A740_PA_LIMIT - pa) {
        return -1;
    }

    /* Replace any overlapping mapping first */
    if (A740VmUnmapRange(vm, va, size) != 0) {
        return -1;
    }

    /* Coalesce with immediately preceding or following contiguous range if flags match */
    for (i = 0u; i < A740_VM_MAX_RANGES; i++) {
        A740_VM_RANGE *r = &vm->ranges[i];
        if (!r->valid || r->flags != flags) continue;
        if (r->va + r->size == va && r->pa + r->size == pa) {
            r->size += size;
            vm->mapped_bytes += size;
            return 0;
        }
        if (va + size == r->va && pa + size == r->pa) {
            r->va = va;
            r->pa = pa;
            r->size += size;
            vm->mapped_bytes += size;
            return 0;
        }
    }

    slot = a740_vm_find_free_slot(vm);
    if (slot < 0) {
        return -2;
    }
    vm->ranges[slot].va = va;
    vm->ranges[slot].pa = pa;
    vm->ranges[slot].size = size;
    vm->ranges[slot].flags = flags;
    vm->ranges[slot].valid = 1u;
    vm->range_count++;
    vm->mapped_bytes += size;
    return 0;
}

int A740VmResolveVa(const A740_VM_SPACE *vm, uint64_t va, uint64_t *out_pa, uint32_t *out_flags)
{
    uint32_t i;
    if (!vm || va >= A740_VA_LIMIT) {
        return -1;
    }
    for (i = 0u; i < A740_VM_MAX_RANGES; i++) {
        const A740_VM_RANGE *r = &vm->ranges[i];
        if (!r->valid) continue;
        if (va >= r->va && (va - r->va) < r->size) {
            if (out_pa) {
                *out_pa = r->pa + (va - r->va);
            }
            if (out_flags) {
                *out_flags = r->flags;
            }
            return 0;
        }
    }
    return -1;
}

void A740VmFlushTlb(A740_VM_SPACE *vm)
{
    if (!vm) return;
    vm->tlb_generation++;
    if (vm->tlb_generation == 0u) {
        vm->tlb_generation = 1u;
    }
}

int A740PtWalk3Level(const uint64_t *root_l1,
                     uint64_t gpu_va,
                     A740_PT_PA_TO_PTR pa_to_ptr,
                     void *ctx,
                     uint64_t *out_pa,
                     uint64_t *out_pte)
{
    uint64_t l1e, l2e, l3e;
    const uint64_t *l2, *l3;

    if (!root_l1 || !pa_to_ptr || gpu_va >= A740_VA_LIMIT) {
        return -1;
    }
    l1e = root_l1[A740PtL1Index(gpu_va)];
    if ((l1e & 0x3ULL) != A740_PTE_VALID_TABLE) {
        return -1;
    }
    l2 = pa_to_ptr(l1e & A740_PTE_PA_MASK, ctx);
    if (!l2) {
        return -1;
    }
    l2e = l2[A740PtL2Index(gpu_va)];
    if ((l2e & 0x3ULL) != A740_PTE_VALID_TABLE) {
        return -1;
    }
    l3 = pa_to_ptr(l2e & A740_PTE_PA_MASK, ctx);
    if (!l3) {
        return -1;
    }
    l3e = l3[A740PtL3Index(gpu_va)];
    if ((l3e & 0x3ULL) != 0x3ULL) {
        return -1;
    }
    if (out_pa) {
        *out_pa = (l3e & A740_PTE_PA_MASK) | (gpu_va & A740_PT_PAGE_MASK);
    }
    if (out_pte) {
        *out_pte = l3e;
    }
    return 0;
}

/* Exact Linux mainline arm_smmu_lpae_tcr() + qcom_adreno_smmu_set_ttbr0_cfg() split TCR builder */
uint32_t A740BuildSplitSmmuTcr(uint32_t ias_bits, int coherent_walk)
{
    uint32_t tsz;
    uint32_t sh   = coherent_walk ? 3u : 2u; /* ISH vs OSH */
    uint32_t rgn  = coherent_walk ? 1u : 0u; /* WBWA vs NC */
    uint32_t tcr0, tcr1;

    if (ias_bits < 32u || ias_bits > 48u) {
        ias_bits = 39u;
    }
    tsz = 64u - ias_bits;
    /* TTBR0: TG0=0 (4KB), SH0, ORGN0, IRGN0, EPD0=0, T0SZ */
    tcr0 = (0u << 14) | (sh << 12) | (rgn << 10) | (rgn << 8) | (tsz & 0x3Fu);
    /* TTBR1: TG1=2 (4KB), SH1, ORGN1, IRGN1, EPD1=0, A1=0 (TTBR0 defines ASID), T1SZ */
    tcr1 = ((2u << 14) | (sh << 12) | (rgn << 10) | (rgn << 8) | (tsz & 0x3Fu)) << 16;
    return tcr1 | tcr0;
}

/* Exact Linux mainline a6xx_gpu.c: a6xx_fault_block() + a6xx_uche_fault_block() for A7xx (Adreno 740) */
const char *A740DecodeFaultBlock(uint32_t fsynr1_mid, uint32_t uche_client_pf)
{
    static const char *const uche_clients_a7xx[16] = {
        "BR_VFD", "BR_SP", "BR_VSC", "BR_VPC",
        "BR_HLSQ", "BR_PC", "BR_LRZ", "BR_TP",
        "BV_VFD", "BV_SP", "BV_VSC", "BV_VPC",
        "BV_HLSQ", "BV_PC", "BV_LRZ", "BV_TP",
    };
    static const char *const uche_clients_lpac_a7xx[8] = {
        "-", "LPAC_SP", "-", "-",
        "LPAC_HLSQ", "-", "-", "LPAC_TP",
    };
    uint32_t mid = fsynr1_mid & 0xFFu;
    uint32_t client = uche_client_pf & 0x7Fu;

    if (mid == 0u) return "CP";
    if (mid == 4u) return "CCU";
    if (mid == 5u) return "Flag cache";
    if (mid == 6u) return "CDP Prefetch";
    if (mid == 7u) return "GMU";
    if (mid == 3u) {
        return (client < 16u) ? uche_clients_a7xx[client] : "UCHE";
    }
    if (mid == 8u) {
        return (client < 8u) ? uche_clients_lpac_a7xx[client] : "UCHE_LPAC";
    }
    if (mid == 2u) return "UCHE_LPAC";
    if (mid == 1u) return "UCHE";
    return "UNKNOWN";
}

/* Wake-boost when exiting deep idle OR after an idle gap >= polling_ms while clocked
 * below the wake floor (OPP3 = 422 MHz) so first 144 Hz UI frames never lag at 231 MHz. */
int A740DcvsShouldWakeBoost(int gpu_inactive, uint32_t cur_opp_idx,
                            uint64_t idle_gap_ms, uint32_t poll_ms)
{
    if (gpu_inactive != 0) {
        return 1;
    }
    if (cur_opp_idx < A740_DCVS_WAKE_BOOST_OPP_IDX && poll_ms > 0u && idle_gap_ms >= (uint64_t)poll_ms) {
        return 1;
    }
    return 0;
}

uint64_t A740DcvsWakeBoostMinHz(uint64_t base_opp_hz, uint64_t min_floor_hz)
{
    uint64_t boosted = base_opp_hz * 2ULL;
    return (boosted >= min_floor_hz) ? boosted : min_floor_hz;
}

/* Proportional target-utilization governor (45% target, [35%,55%] deadband, >=75% panic->max):
 * eliminates binary 500<->903 MHz ping-pong and utilizes all 12 SM8650 OPPs (231..903 MHz). */
uint64_t A740DcvsComputeDesiredHz(uint64_t busy_us, uint64_t elapsed_us,
                                  uint64_t cur_hz, uint64_t max_hz)
{
    if (elapsed_us == 0ULL || cur_hz == 0ULL || max_hz == 0ULL) {
        return cur_hz;
    }
    if (busy_us > elapsed_us) {
        busy_us = elapsed_us;
    }
    if (busy_us * 100ULL >= elapsed_us * A740_DCVS_PANIC_UTIL) {
        return max_hz;
    }
    if (busy_us * 100ULL >= elapsed_us * A740_DCVS_DEADBAND_LO &&
        busy_us * 100ULL <= elapsed_us * A740_DCVS_DEADBAND_HI) {
        return cur_hz;
    }
    uint64_t desired = (busy_us * cur_hz) / elapsed_us;
    desired = (desired * 100ULL) / A740_DCVS_TARGET_UTIL;
    if (desired > max_hz) {
        desired = max_hz;
    }
    return desired;
}

/* Gate >903 MHz (960/1000 MHz TURBO_L1/L2) strictly to heavy >=75% GPU load below 80C
 * (with 77C hysteresis release and instant block whenever thermal cooling is active). */
uint32_t A740DcvsApplyTurboGate(uint32_t target_opp, uint32_t stock_max_opp,
                                uint32_t busy_pct, int32_t peak_mc,
                                uint32_t cool_state, int *turbo_therm_blocked)
{
    int blocked = (turbo_therm_blocked != 0) ? *turbo_therm_blocked : 0;
    if (cool_state > 0u || peak_mc >= A740_GPU_TURBO_MAX_TEMP_MC) {
        blocked = 1;
    } else if (peak_mc < A740_GPU_TURBO_REL_TEMP_MC) {
        blocked = 0;
    }
    if (turbo_therm_blocked != 0) {
        *turbo_therm_blocked = blocked;
    }
    if (target_opp > stock_max_opp && (blocked != 0 || busy_pct < A740_GPU_TURBO_MIN_BUSY_PCT)) {
        return stock_max_opp;
    }
    return target_opp;
}

uint32_t A740DcvsApplyDownHysteresis(uint32_t cur_opp, uint32_t target_opp,
                                     uint32_t max_allowed_opp, uint32_t *low_streak,
                                     uint32_t hold_polls)
{
    if (cur_opp > max_allowed_opp) {
        cur_opp = max_allowed_opp;
    }
    if (target_opp > max_allowed_opp) {
        target_opp = max_allowed_opp;
    }
    if (target_opp >= cur_opp || hold_polls <= 1u || low_streak == 0) {
        if (low_streak) {
            *low_streak = 0u;
        }
        return target_opp;
    }
    (*low_streak)++;
    if (*low_streak < hold_polls) {
        return cur_opp;
    }
    *low_streak = 0u;
    return target_opp;
}

/* Only stall CPU when a higher-priority ring (smaller index, e.g. Ring 0 DWM) could preempt
 * an unfinished lower-priority producer (larger index, e.g. Ring 2 app). Lower-priority submits
 * never need to CPU-wait on higher-priority rings because strict HW priority drains Ring 0 first. */
int A740ShouldWaitCrossRing(uint32_t bo_ring, uint32_t submit_ring)
{
    return (bo_ring > submit_ring) ? 1 : 0;
}

/* Never finish PREEMPT_TRIGGERED outside HwIsr while CP_SW may still be propagating through
 * RBBM (prevents delayed CP_SW from falsely tripping PREEMPT_FAULTED after re-arming STOP). */
int A740CanReconcilePreempt(int preempt_state, uint32_t cntl_reg,
                            uint64_t now_ticks, uint64_t trigger_ticks,
                            uint64_t guard_ticks)
{
    if (preempt_state != (int)A740_PREEMPT_TRIGGERED) {
        return 0;
    }
    if ((cntl_reg & A7XX_CP_CTX_SW_CNTL_STOP) != 0u) {
        return 0;
    }
    if (guard_ticks == 0ULL || now_ticks < trigger_ticks) {
        return 0;
    }
    return ((now_ticks - trigger_ticks) >= guard_ticks) ? 1 : 0;
}

uint32_t A740MapHashBucket(uint64_t proc_key, uint64_t user_va, uint32_t bucket_mask)
{
    uint64_t h = (user_va >> 12) ^ ((proc_key >> 4) * 0x9E3779B97F4A7C15ULL);
    h ^= h >> 30;
    h *= 0xBF58476D1CE4E5B9ULL;
    h ^= h >> 27;
    h *= 0x94D049BB133111EBULL;
    h ^= h >> 31;
    return (uint32_t)h & bucket_mask;
}

/* Exact mainline include/soc/qcom/tcs.h BCM_TCS_CMD(commit, valid, vote_x, vote_y) */
uint32_t A740BcmTcsCmd(int commit, int valid, uint32_t vote_x, uint32_t vote_y)
{
    uint32_t vx = (vote_x > A740_BCM_TCS_VOTE_MASK) ? A740_BCM_TCS_VOTE_MASK : vote_x;
    uint32_t vy = (vote_y > A740_BCM_TCS_VOTE_MASK) ? A740_BCM_TCS_VOTE_MASK : vote_y;
    return (commit ? A740_BCM_TCS_COMMIT_BIT : 0u) |
           (valid  ? A740_BCM_TCS_VALID_BIT  : 0u) |
           (vx << A740_BCM_TCS_VOTE_X_SHIFT) | vy;
}

/* Exact mainline a6xx_gmu.c:1700-1707 peak bandwidth -> 14-bit BCM vote conversion */
uint32_t A740BcmComputeVote(uint32_t bw_kbps, uint32_t buswidth,
                            uint32_t bcm_unit, uint16_t bcm_width)
{
    uint64_t peak;
    if (bw_kbps == 0u || buswidth == 0u || bcm_unit == 0u || bcm_width == 0u) {
        return 0u;
    }
    peak = ((uint64_t)bw_kbps * (uint64_t)bcm_width) / (uint64_t)buswidth;
    peak = (peak * 1000ULL) / (uint64_t)bcm_unit;
    if (peak < 1ULL) {
        peak = 1ULL;
    } else if (peak > (uint64_t)A740_BCM_TCS_VOTE_MASK) {
        peak = (uint64_t)A740_BCM_TCS_VOTE_MASK;
    }
    return (uint32_t)peak;
}

/* Exact mainline a6xx_gmu.c:1667-1714 + a7xx_catalog.c A740 BCMs (SH0=16, MC0=4, ACV fixed):
 * On A7xx GMU, SH0 and MC0 MUST vote on BOTH vote_x (AB, [27:14]) and vote_y (IB, [13:0]);
 * ACV is fixed and votes perfmode=BIT(3) ONLY when bw_kbps >= 16500000. */
void A740BuildDdrBwEntry(uint32_t bw_kbps,
                         uint32_t sh0_unit, uint16_t sh0_width, uint8_t sh0_vcd,
                         uint32_t mc0_unit, uint16_t mc0_width, uint8_t mc0_vcd,
                         uint8_t acv_vcd,
                         uint32_t out_cmds[3])
{
    int commit0 = (sh0_vcd != mc0_vcd) ? 1 : 0;
    int commit1 = (mc0_vcd != acv_vcd) ? 1 : 0;
    int commit2 = 1; /* last BCM always commits */

    if (bw_kbps == 0u) {
        out_cmds[0] = A740BcmTcsCmd(commit0, 0, 0u, 0u);
        out_cmds[1] = A740BcmTcsCmd(commit1, 0, 0u, 0u);
        out_cmds[2] = A740BcmTcsCmd(commit2, 0, 0u, 0u);
        return;
    }
    {
        uint32_t v_sh0 = A740BcmComputeVote(bw_kbps, 16u, sh0_unit, sh0_width);
        uint32_t v_mc0 = A740BcmComputeVote(bw_kbps,  4u, mc0_unit, mc0_width);
        uint32_t perf  = (bw_kbps >= A740_SM8550_ACV_PERFMODE_BW_KBPS) ? A740_SM8550_ACV_PERFMODE_BIT : 0u;
        out_cmds[0] = A740BcmTcsCmd(commit0, 1, v_sh0, v_sh0);
        out_cmds[1] = A740BcmTcsCmd(commit1, 1, v_mc0, v_mc0);
        out_cmds[2] = A740BcmTcsCmd(commit2, 1, 0u, perf);
    }
}

/* Exact mainline a6xx_gmu.c:192-209 A750 AB_VOTE encoder for HFI_H2F_MSG_GX_BW_PERF_VOTE */
uint32_t A750EncodeBwVote(uint32_t bw_idx, uint32_t bw_kbps, uint32_t max_bw_kbps)
{
    uint32_t out = bw_idx & 0xFFu;
    if (bw_kbps != 0u && max_bw_kbps != 0u) {
        uint64_t tmp = ((uint64_t)bw_kbps * 25ULL) / 100ULL;
        tmp = (tmp * (uint64_t)A750_HFI_AB_VOTE_MAX) / (uint64_t)max_bw_kbps;
        if (tmp < 1ULL) tmp = 1ULL;
        if (tmp > (uint64_t)A750_HFI_AB_VOTE_MAX) tmp = (uint64_t)A750_HFI_AB_VOTE_MAX;
        out |= (((uint32_t)tmp) << 16) | A750_HFI_AB_VOTE_ENABLE;
    }
    return out;
}

/* Exact mainline arch/arm64/boot/dts/qcom/sm8650.dtsi gpu_opp_table qcom,opp-acd-level words
 * ordered ascending to match PERF_TBL levels 1..11 (231..834 MHz); level 0 (0 kHz) disabled. */
void A740BuildSm8550AcdPayload(uint32_t out_pay[A740_HFI_ACD_PAYLOAD_DWORDS])
{
    static const uint32_t kSm8650AcdLevels[11] = {
        0xC82F5FFDu, /* PERF_TBL[1]  = 231 MHz */
        0xC82C5FFDu, /* PERF_TBL[2]  = 310 MHz */
        0xC02E5FFDu, /* PERF_TBL[3]  = 366 MHz */
        0xC02D5FFDu, /* PERF_TBL[4]  = 422 MHz */
        0xC02A5FFDu, /* PERF_TBL[5]  = 500 MHz */
        0x882C5FFDu, /* PERF_TBL[6]  = 578 MHz */
        0x882A5FFDu, /* PERF_TBL[7]  = 629 MHz */
        0x882A5FFDu, /* PERF_TBL[8]  = 680 MHz */
        0x882A5FFDu, /* PERF_TBL[9]  = 720 MHz */
        0x882A5FFDu, /* PERF_TBL[10] = 770 MHz */
        0x882A5FFDu, /* PERF_TBL[11] = 834 MHz */
    };
    for (uint32_t i = 0u; i < A740_HFI_ACD_PAYLOAD_DWORDS; i++) {
        out_pay[i] = 0u;
    }
    out_pay[0] = 1u;          /* version = 1 */
    out_pay[1] = 0x00000FFEu; /* enable_by_level: bits 1..11 (231..834 MHz) */
    out_pay[2] = 1u;          /* stride = 1 */
    out_pay[3] = 11u;         /* num_levels = 11 */
    for (uint32_t i = 0u; i < 11u; i++) {
        out_pay[4u + i] = kSm8650AcdLevels[i];
    }
}

uint32_t A740TrackClampSpanMs(uint32_t req_ms, uint32_t max_ms)
{
    if (max_ms == 0u) {
        return 1u;
    }
    if (req_ms == 0u || req_ms > max_ms) {
        return max_ms;
    }
    return req_ms;
}

void A740TrackQueueInit(A740_TRACK_QUEUE *q)
{
    if (!q) return;
    q->head = 0u;
    q->count = 0u;
}

int A740TrackQueuePush(A740_TRACK_QUEUE *q, const A740_TRACK_ENTRY *entry, A740_TRACK_ENTRY *evicted)
{
    int did_evict = 0;
    if (!q || !entry) return 0;
    if (q->count >= A740_TRACK_QUEUE_CAP) {
        /* Evict oldest entry so a full ring never leaks an incomplete WDDM SubmissionFenceId. */
        if (evicted) {
            *evicted = q->entries[q->head];
        }
        q->head = (q->head + 1u) % A740_TRACK_QUEUE_CAP;
        q->count--;
        did_evict = 1;
    }
    uint32_t tail = (q->head + q->count) % A740_TRACK_QUEUE_CAP;
    q->entries[tail] = *entry;
    q->count++;
    return did_evict;
}

uint32_t A740TrackQueuePopReady(A740_TRACK_QUEUE *q,
                                A740_TRACK_HW_DONE_FN is_done,
                                void *ctx,
                                uint64_t now_qpc,
                                int force_all,
                                A740_TRACK_ENTRY *out,
                                uint32_t out_cap)
{
    uint32_t popped = 0u;
    if (!q || !out || out_cap == 0u) return 0u;
    /* Strictly FIFO per node: WDDM SubmissionFenceId must retire monotonically. */
    while (q->count > 0u && popped < out_cap) {
        const A740_TRACK_ENTRY *e = &q->entries[q->head];
        int expired = (e->deadline_qpc != 0ULL && now_qpc >= e->deadline_qpc) ? 1 : 0;
        int done = force_all || expired || (is_done != 0 && is_done(e->hw_fence, e->flags, ctx) != 0);
        if (!done) {
            break;
        }
        out[popped++] = *e;
        q->head = (q->head + 1u) % A740_TRACK_QUEUE_CAP;
        q->count--;
    }
    return popped;
}

uint32_t A740DsiPackEmbeddedDma(uint8_t dt, const uint8_t *payload, uint32_t len,
                                uint8_t *out_buf, uint32_t out_cap)
{
    if (!payload || !out_buf || len == 0u) return 0u;
    if (dt == 0x05u || dt == 0x15u) {
        if (out_cap < 4u) return 0u;
        out_buf[0] = payload[0];
        out_buf[1] = (len > 1u) ? payload[1] : 0x00u;
        out_buf[2] = dt;
        out_buf[3] = 0x80u; /* BIT(7)=LAST, BIT(6)=0 SHORT */
        return 4u;
    }
    if (dt == 0x39u || dt == 0x0Au) {
        uint32_t dma_len = 4u + ((len + 3u) & ~3u);
        if (len > 0xFFFFu || dma_len > out_cap) return 0u;
        out_buf[0] = (uint8_t)(len & 0xFFu);
        out_buf[1] = (uint8_t)((len >> 8) & 0xFFu);
        out_buf[2] = dt;
        out_buf[3] = 0xC0u; /* BIT(7)=LAST | BIT(6)=LONG */
        for (uint32_t i = 0u; i < len; i++) {
            out_buf[4u + i] = payload[i];
        }
        for (uint32_t i = 4u + len; i < dma_len; i++) {
            out_buf[i] = 0xFFu;
        }
        return dma_len;
    }
    return 0u;
}
