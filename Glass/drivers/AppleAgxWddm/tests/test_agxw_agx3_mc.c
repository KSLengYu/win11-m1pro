/* SPDX-License-Identifier: MIT */
/*
 * Host unit test suite for Apple M5 (G17G / V26A428_M5) Concurrent Multi-Channel
 * Runtime (core/agxw_agx3_mc.c).
 *
 * Build & run with:
 *   clang -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *     -I../core ../core/agxw_agx3_mc.c test_agxw_agx3_mc.c -o /tmp/test_agxw_g17_mc
 */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agxw_agx3_mc.h"

typedef struct test_env {
    agxw_g17_mc_qos_table_t     qos;
    uint32_t                    stamps[AGXW_G17_MC_QID_COUNT];
    agxw_g17_mc_pb_desc_t       pb_descs[AGXW_G17_MC_PB_SLOTS];
    agxw_g17_mc_pool_row_j813_t pool_rows[AGXW_G17_MC_POOL_SLOTS];
    agxw_g17_mc_work_slot_t     work_rings[AGXW_G17_MC_WORK_RINGS][AGXW_G17_MC_WORK_RING_SLOTS];
    agxw_g17_mc_ctrl_record_t   ctrl_ring[AGXW_G17_MC_CTRL_RING_SLOTS];

    uint64_t ttbat_roots[AGXW_G17_MC_TTBAT_TOTAL];
    uint32_t tlbi_count;
    uint32_t doorbell_count;
    uint64_t last_doorbell;

    uint32_t completed_count;
    uint32_t completed_ctx[4096];
    uint64_t completed_fence[4096];
    uint32_t fault_count;
    uint32_t last_fault_ctx;
    uint32_t tvb_grow_calls;
} test_env_t;

static int cb_ttbat_publish(void *c, uint32_t slot, uint64_t root_pa)
{
    test_env_t *e = (test_env_t *)c;
    assert(slot >= AGXW_G17_MC_TTBAT_FIRST && slot <= AGXW_G17_MC_TTBAT_LAST);
    assert(e->ttbat_roots[slot] == 0u); /* never overwrite a live TTBAT slot */
    e->ttbat_roots[slot] = root_pa;
    return 0;
}

static void cb_ttbat_retract(void *c, uint32_t slot)
{
    test_env_t *e = (test_env_t *)c;
    assert(slot >= AGXW_G17_MC_TTBAT_FIRST && slot <= AGXW_G17_MC_TTBAT_LAST);
    assert(e->ttbat_roots[slot] != 0u);
    e->ttbat_roots[slot] = 0u;
}

static void cb_tlbi(void *c, uint32_t slot)
{
    test_env_t *e = (test_env_t *)c;
    assert(slot >= AGXW_G17_MC_TTBAT_FIRST && slot <= AGXW_G17_MC_TTBAT_LAST);
    e->tlbi_count++;
}

static void cb_complete(void *c, uint32_t ctx_handle, uint64_t vm_id,
                        agxw_g17_mc_dm_t dm, uint64_t fence_id)
{
    test_env_t *e = (test_env_t *)c;
    (void)vm_id;
    (void)dm;
    if (e->completed_count < 4096u) {
        e->completed_ctx[e->completed_count] = ctx_handle;
        e->completed_fence[e->completed_count] = fence_id;
    }
    e->completed_count++;
}

static bool cb_tvb_grow(void *c, uint32_t ctx_handle, uint32_t pb_id,
                        const agxw_g17_mc_tvb_grow_event_t *req)
{
    test_env_t *e = (test_env_t *)c;
    (void)ctx_handle;
    (void)pb_id;
    (void)req;
    e->tvb_grow_calls++;
    return true;
}

static void cb_fault(void *c, uint32_t ctx_handle, uint64_t vm_id,
                     uint8_t qid, uint32_t stamp)
{
    test_env_t *e = (test_env_t *)c;
    (void)vm_id;
    (void)qid;
    (void)stamp;
    e->fault_count++;
    e->last_fault_ctx = ctx_handle;
}

static int cb_doorbell(void *c, uint64_t db)
{
    test_env_t *e = (test_env_t *)c;
    e->doorbell_count++;
    e->last_doorbell = db;
    return 0;
}

static void init_runtime(agxw_g17_mc_runtime_t *rt, test_env_t *env)
{
    agxw_g17_fw_caps_t caps = agxw_g17_mc_detect_firmware(UINT64_C(0x26a4280000000001), 12u, 0u);
    agxw_g17_mc_callbacks_t cb;
    uint32_t i;

    memset(env, 0, sizeof(*env));
    memset(&cb, 0, sizeof(cb));
    cb.ctx = env;
    cb.ttbat_publish = cb_ttbat_publish;
    cb.ttbat_retract = cb_ttbat_retract;
    cb.tlbi_slot = cb_tlbi;
    cb.on_complete = cb_complete;
    cb.on_tvb_grow = cb_tvb_grow;
    cb.on_fault = cb_fault;
    cb.ring_doorbell = cb_doorbell;

    assert(caps.gen == AGXW_G17_FW_V26A428_M5);
    assert(caps.concurrent_channels == true);
    assert(caps.max_live_ttbat == 58u);
    assert(caps.max_qids == 128u);

    assert(agxw_g17_mc_init(rt, &caps, UINT64_C(0xfffffc20c0000000), 8192u, &cb) == 0);
    rt->qos_table = &env->qos;
    rt->host_stamps = env->stamps;
    rt->pb_desc_table = env->pb_descs;
    rt->pool_desc_table = env->pool_rows;
    rt->ctrl_ring = env->ctrl_ring;
    for (i = 0u; i < AGXW_G17_MC_WORK_RINGS; i++)
        rt->work_rings[i] = env->work_rings[i];
}

static void test_fw_detection_and_encoders(void)
{
    agxw_g17_fw_caps_t c25 = agxw_g17_mc_detect_firmware(UINT64_C(0x0c8aa322039e04c0), 12u, 0u);
    assert(c25.gen == AGXW_G17_FW_25G76);
    assert(c25.concurrent_channels == false);
    assert(c25.max_live_ttbat == 1u);

    agxw_g17_fw_caps_t c27 = agxw_g17_mc_detect_firmware(UINT64_C(0x1111111111111111), 12u, 0u);
    assert(c27.gen == AGXW_G17_FW_V26A428_M5);
    assert(c27.concurrent_channels == true);
    assert(c27.m5_scheduler_release_0x13 == true);

    /* KickDependency encode/decode roundtrip */
    uint64_t dep = agxw_g17_mc_kick_dep_encode(73u, UINT64_C(0x123456789a));
    uint8_t q = 0u;
    uint64_t ts = 0u;
    assert(agxw_g17_mc_kick_dep_decode(dep, &q, &ts));
    assert(q == 73u && ts == UINT64_C(0x123456789a));
    assert(!agxw_g17_mc_kick_dep_decode(UINT64_C(1) << 47, &q, &ts));

    /* Doorbells & power-assert policy */
    assert(agxw_g17_mc_work_doorbell(2u, AGXW_G17_MC_DM_TILING) == UINT64_C(0x0083000000000008));
    assert(agxw_g17_mc_work_doorbell(2u, AGXW_G17_MC_DM_COMPUTE) == UINT64_C(0x008300000000000a));
    assert(agxw_g17_mc_ctrl_doorbell() == UINT64_C(0x0084000000000011));
    assert(agxw_g17_mc_ctrl_asserts_gpu_power(AGXW_G17_MC_OP_TVB_GROW_REPLY) == true);
    assert(agxw_g17_mc_ctrl_asserts_gpu_power(AGXW_G17_MC_OP_CONTEXT_KILL) == true);
    assert(agxw_g17_mc_ctrl_asserts_gpu_power(AGXW_G17_MC_OP_M5_SCHED_RELEASE) == false);
    assert(agxw_g17_mc_ctrl_asserts_gpu_power(AGXW_G17_MC_OP_FREELIST_RELEASE) == false);

    /* Scheduler page init matches Linux g17/fw/context.rs */
    agxw_g17_mc_scheduler_page_t sp;
    agxw_g17_mc_scheduler_init(&sp);
    assert(sp.unk0 == UINT64_C(0x000001000000ffff));
    assert(sp.unk20 == UINT64_C(0x0002000000000000));
    assert(sp.unk30 == UINT64_C(0x00000000ff000000));

    printf("[PASS] firmware detection, KickDependency, doorbells, Scheduler wire layout\n");
}

static void test_58_concurrent_vms_and_out_of_order_completion(void)
{
    agxw_g17_mc_runtime_t *rt = calloc(1, sizeof(*rt));
    test_env_t *env = calloc(1, sizeof(*env));
    uint32_t handles[AGXW_G17_MC_MAX_CONTEXTS];
    agxw_g17_mc_render_submit_out_t subs[AGXW_G17_MC_MAX_CONTEXTS];
    uint32_t i;

    init_runtime(rt, env);

    /* Open ALL 58 live client processes simultaneously on TTBAT slots 5..62!
     * First 10 also attach dedicated Compute channels (116 render + 10 compute = 126 QIDs). */
    for (i = 0u; i < AGXW_G17_MC_MAX_CONTEXTS; i++) {
        uint8_t prio = (uint8_t)(i % AGXW_G17_MC_PRIORITIES);
        bool with_comp = (i < 10u);
        int rc = agxw_g17_mc_context_create(rt, 1000u + i,
                                            UINT64_C(0x100000000) + (uint64_t)i * 0x4000u,
                                            prio, with_comp, &handles[i]);
        assert(rc == 0);
    }
    assert(rt->live_context_count == 58u);
    assert(rt->stats.peak_live_contexts == 58u);

    /* 59th context must fail cleanly with EXHAUSTED */
    uint32_t extra = 0u;
    assert(agxw_g17_mc_context_create(rt, 9999u, UINT64_C(0x200000000), 0u, false, &extra) ==
           AGXW_G17_MC_ERR_EXHAUSTED);

    /* Submit 1 render + (for first 10) 1 compute concurrently across ALL 58 processes */
    for (i = 0u; i < AGXW_G17_MC_MAX_CONTEXTS; i++) {
        assert(agxw_g17_mc_submit_render(rt, handles[i], 100u + i, &subs[i]) == 0);
        if (i < 10u) {
            agxw_g17_mc_compute_submit_out_t cout;
            assert(agxw_g17_mc_submit_compute(rt, handles[i], 500u + i, &cout) == 0);
            assert(cout.doorbell_word == agxw_g17_mc_work_doorbell((uint8_t)(i % 4u),
                                                                   AGXW_G17_MC_DM_COMPUTE));
        }
    }

    /* Out-of-order completion: high-priority DWM context #57 completes BEFORE slow app #0! */
    uint8_t q57 = subs[57].frag_qid;
    env->stamps[q57] = subs[57].frag_stamp;
    agxw_g17_mc_event_record_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.stamp.tag = AGXW_G17_MC_EVT_STAMP;
    evt.stamp.masks[q57 >> 6] = UINT64_C(1) << (q57 & 63u);
    assert(agxw_g17_mc_process_event(rt, &evt) == 0);
    assert(env->completed_count == 1u);
    assert(env->completed_ctx[0] == handles[57]);
    assert(env->completed_fence[0] == 157u);

    /* Now complete all remaining 58 TA + 57 Fragment QIDs in ONE 128-bit stamp event! */
    memset(&evt, 0, sizeof(evt));
    evt.stamp.tag = AGXW_G17_MC_EVT_STAMP;
    for (i = 0u; i < AGXW_G17_MC_MAX_CONTEXTS; i++) {
        env->stamps[subs[i].ta_qid] = subs[i].ta_stamp;
        evt.stamp.masks[subs[i].ta_qid >> 6] |= UINT64_C(1) << (subs[i].ta_qid & 63u);
        env->stamps[subs[i].frag_qid] = subs[i].frag_stamp;
        evt.stamp.masks[subs[i].frag_qid >> 6] |= UINT64_C(1) << (subs[i].frag_qid & 63u);
    }
    assert(agxw_g17_mc_process_event(rt, &evt) == 0);
    assert(env->completed_count == 116u); /* 58 TA + 58 Fragment retired */

    /* Async TvbGrow (event 6) on context #3 -> emits TvbGrowReply (0x08) */
    memset(&evt, 0, sizeof(evt));
    evt.tvb.tag = AGXW_G17_MC_EVT_TVB_GROW;
    evt.tvb.vm_slot = (int32_t)rt->contexts[3].ttbat_slot;
    evt.tvb.buffer_slot = rt->contexts[3].pb_id;
    evt.tvb.counter = 42u;
    evt.tvb.subpipe = 1u;
    evt.tvb.halt_count = 7u;
    assert(agxw_g17_mc_process_event(rt, &evt) == 0);
    assert(env->tvb_grow_calls == 1u);
    assert(rt->stats.tvb_grow_succeeded == 1u);
    assert(env->ctrl_ring[0].tvb_reply.opcode == AGXW_G17_MC_OP_TVB_GROW_REPLY);
    assert(env->ctrl_ring[0].tvb_reply.grew == 1u);
    assert(env->ctrl_ring[0].tvb_reply.halt_count == 7u);

    /* Fault isolation: ComputeFault on context #0 quarantines ONLY context #0; context #1 keeps submitting! */
    memset(&evt, 0, sizeof(evt));
    evt.words[0] = AGXW_G17_MC_EVT_COMPUTE_FAULT;
    evt.words[3] = rt->contexts[0].compute.qid;
    evt.words[4] = 0x100u;
    assert(agxw_g17_mc_process_event(rt, &evt) == 0);
    assert(env->fault_count == 1u && env->last_fault_ctx == handles[0]);
    assert(agxw_g17_mc_submit_render(rt, handles[0], 999u, NULL) == AGXW_G17_MC_ERR_QUARANTINED);
    assert(agxw_g17_mc_submit_render(rt, handles[1], 1000u, NULL) == 0);

    /* Destroy all 58 contexts; verify resources stay fenced until control_witnessed() advances */
    for (i = 0u; i < AGXW_G17_MC_MAX_CONTEXTS; i++)
        assert(agxw_g17_mc_context_destroy(rt, handles[i]) == 0);
    assert(rt->ttbat_used_mask != 0u); /* still fenced! */
    uint32_t reclaimed = agxw_g17_mc_advance_control_witness(rt, rt->ctrl_prod_seq);
    assert(reclaimed == 58u);
    assert(rt->ttbat_used_mask == 0u);
    assert(rt->qid_used_mask[0] == 0u && rt->qid_used_mask[1] == 0u);
    assert(rt->kva.used_pages == 0u);

    free(env);
    free(rt);
    printf("[PASS] 58 simultaneous live VMs, 126 QIDs, out-of-order 128-bit stamps, TvbGrow, fault isolation, fenced teardown\n");
}

static void test_depth32_pipelining_multislot_tlbi_and_churn(void)
{
    agxw_g17_mc_runtime_t *rt = calloc(1, sizeof(*rt));
    test_env_t *env = calloc(1, sizeof(*env));
    uint32_t h1 = 0u, h2 = 0u;
    uint32_t slots[4];
    uint32_t i;

    init_runtime(rt, env);

    /* Two contexts sharing the same vm_id -> agxw_g17_mc_vm_active_slots returns BOTH TTBAT slots */
    assert(agxw_g17_mc_context_create(rt, 777u, UINT64_C(0x100000000), 1u, false, &h1) == 0);
    assert(agxw_g17_mc_context_create(rt, 777u, UINT64_C(0x100000000), 2u, false, &h2) == 0);
    assert(agxw_g17_mc_vm_active_slots(rt, 777u, slots, 4u) == 2u);
    assert(slots[0] != slots[1]);

    /* Depth-32 pipelining without stalling: submit 32 renders back-to-back, 33rd returns RING_FULL */
    agxw_g17_mc_render_submit_out_t last;
    for (i = 0u; i < AGXW_G17_MC_CHANNEL_DEPTH; i++)
        assert(agxw_g17_mc_submit_render(rt, h1, i + 1u, &last) == 0);
    assert(agxw_g17_mc_submit_render(rt, h1, 33u, NULL) == AGXW_G17_MC_ERR_RING_FULL);

    /* Single stamp update retires all 32 pipelined commands in one pass */
    env->stamps[last.ta_qid] = last.ta_stamp;
    env->stamps[last.frag_qid] = last.frag_stamp;
    agxw_g17_mc_event_record_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.stamp.tag = AGXW_G17_MC_EVT_STAMP;
    evt.stamp.masks[last.ta_qid >> 6] |= UINT64_C(1) << (last.ta_qid & 63u);
    evt.stamp.masks[last.frag_qid >> 6] |= UINT64_C(1) << (last.frag_qid & 63u);
    assert(agxw_g17_mc_process_event(rt, &evt) == 0);
    assert(env->completed_count == 64u);

    assert(agxw_g17_mc_context_destroy(rt, h1) == 0);
    assert(agxw_g17_mc_context_destroy(rt, h2) == 0);
    assert(agxw_g17_mc_advance_control_witness(rt, rt->ctrl_prod_seq) == 2u);

    /* 1,000-cycle process churn: zero resource or KVA leaks */
    for (i = 0u; i < 1000u; i++) {
        uint32_t h = 0u;
        agxw_g17_mc_render_submit_out_t r;
        assert(agxw_g17_mc_context_create(rt, 2000u + i, UINT64_C(0x300000000) + i * 0x4000u,
                                          (uint8_t)(i & 3u), (i & 1u) != 0u, &h) == 0);
        assert(agxw_g17_mc_submit_render(rt, h, i + 1u, &r) == 0);
        env->stamps[r.ta_qid] = r.ta_stamp;
        env->stamps[r.frag_qid] = r.frag_stamp;
        memset(&evt, 0, sizeof(evt));
        evt.stamp.tag = AGXW_G17_MC_EVT_STAMP;
        evt.stamp.masks[r.ta_qid >> 6] |= UINT64_C(1) << (r.ta_qid & 63u);
        evt.stamp.masks[r.frag_qid >> 6] |= UINT64_C(1) << (r.frag_qid & 63u);
        assert(agxw_g17_mc_process_event(rt, &evt) == 0);
        assert(agxw_g17_mc_context_destroy(rt, h) == 0);
        assert(agxw_g17_mc_advance_control_witness(rt, rt->ctrl_prod_seq) == 1u);
    }
    assert(rt->live_context_count == 0u);
    assert(rt->ttbat_used_mask == 0u);
    assert(rt->kva.used_pages == 0u);
    assert(rt->stats.contexts_retired == 1002u);

    free(env);
    free(rt);
    printf("[PASS] depth-32 pipelining, multi-slot TLBI, and 1,000-cycle zero-leak process churn\n");
}

int main(void)
{
    test_fw_detection_and_encoders();
    test_58_concurrent_vms_and_out_of_order_completion();
    test_depth32_pipelining_multislot_tlbi_and_churn();
    printf("=== ALL G17 MULTI-CHANNEL RUNTIME TESTS PASSED (3/3) ===\n");
    return 0;
}
