/* SPDX-License-Identifier: MIT */
/*
 * Apple M5 (G17G / HAL300-SKSM) Concurrent Multi-Channel Firmware Runtime.
 *
 * WDK-free C99 implementation matching Linux Asahi g17/ (V26A428_M5 / J813).
 *
 * Copyright (c) 2026 Aurora Silicon
 */

#include "agxw_agx3_mc.h"

#include <string.h>

/* ---- Compile-Time Wire-Format Verification (matches Linux g17/fw/) ------------ */

_Static_assert(sizeof(agxw_g17_mc_work_slot_t) == 0x18u, "WorkSlot must be 0x18 bytes");
_Static_assert(sizeof(agxw_g17_mc_scheduler_page_t) == 0x4000u, "Scheduler page must be 0x4000 bytes");
_Static_assert(sizeof(agxw_g17_mc_work_node_t) == 0xc8u, "WorkNode must be 0xc8 bytes");
_Static_assert(offsetof(agxw_g17_mc_work_node_t, completed) == 0x0cu, "WorkNode.completed @ +0xc");
_Static_assert(sizeof(agxw_g17_mc_work_head_t) == 0x18u, "WorkHead must be 0x18 bytes");
_Static_assert(sizeof(agxw_g17_mc_qos_table_t) == 0xe40u, "Qos table must be 0xe40 bytes");
_Static_assert(offsetof(agxw_g17_mc_qos_table_t, queue_submitted) == 0x400u, "Qos.queue_submitted @ 0x400");
_Static_assert(offsetof(agxw_g17_mc_qos_table_t, owner_submitted) == 0x600u, "Qos.owner_submitted @ 0x600");
_Static_assert(offsetof(agxw_g17_mc_qos_table_t, scheduler) == 0x800u, "Qos.scheduler @ 0x800");
_Static_assert(offsetof(agxw_g17_mc_qos_table_t, share) == 0xc00u, "Qos.share @ 0xc00");
_Static_assert(offsetof(agxw_g17_mc_qos_table_t, intervals) == 0xe00u, "Qos.intervals @ 0xe00");
_Static_assert(offsetof(agxw_g17_mc_qos_table_t, busy_start) == 0xe08u, "Qos.busy_start @ 0xe08");
_Static_assert(offsetof(agxw_g17_mc_qos_table_t, dm_submitted) == 0xe20u, "Qos.dm_submitted @ 0xe20");
_Static_assert(sizeof(agxw_g17_mc_event_record_t) == 0x48u, "EventRecord must be 0x48 bytes");
_Static_assert(offsetof(agxw_g17_mc_stamp_event_t, masks) == 0x04u, "StampEvent.masks @ +0x04");
_Static_assert(offsetof(agxw_g17_mc_tvb_grow_event_t, halt_count) == 0x14u, "TvbGrowEvent.halt_count @ +0x14");
_Static_assert(offsetof(agxw_g17_mc_freelist_event_t, cookie) == 0x1cu, "FreeListEvent.cookie @ +0x1c");
_Static_assert(sizeof(agxw_g17_mc_ctrl_record_t) == 0x40u, "ControlRecord must be 0x40 bytes");
_Static_assert(offsetof(agxw_g17_mc_sched_release_t, page_va) == 0x0cu, "SchedRelease.page_va @ +0x0c");
_Static_assert(offsetof(agxw_g17_mc_freelist_release_t, buffer_slot) == 0x0cu, "FreeListRelease.buffer_slot @ +0x0c");
_Static_assert(offsetof(agxw_g17_mc_context_kill_t, page_va) == 0x04u, "ContextKill.page_va @ +0x04");
_Static_assert(offsetof(agxw_g17_mc_context_kill_t, cookie) == 0x0cu, "ContextKill.cookie @ +0x0c");
_Static_assert(sizeof(agxw_g17_mc_pb_desc_t) == 0x10u, "PbDescriptor must be 0x10 bytes");
_Static_assert(sizeof(agxw_g17_mc_pool_row_j813_t) == 0x20u, "J813 PagePool row must be 0x20 bytes");

/* Per-context dynamic KVA footprint (in 16 KiB pages):
 *   Scheduler page:    1 page  (0x4000 B)
 *   WorkStorage:       2 pages (63 WorkNodes + counter page)
 *   PB Graph:          18 pages (0x48000 B)
 *   Kick ring per QID: 8 pages (128 KiB = 256 * 0x200 B)
 *   Queue + Desc ring: 4 pages per QID
 */
#define MC_PAGES_SCHEDULER     1u
#define MC_PAGES_WORK_STORAGE  2u
#define MC_PAGES_PB_GRAPH      (AGXW_G17_MC_PB_GRAPH_SIZE / AGXW_G17_MC_GPU_PAGE_SIZE)
#define MC_PAGES_KICK_RING     (AGXW_G17_MC_KICK_RING_SIZE / AGXW_G17_MC_GPU_PAGE_SIZE)
#define MC_PAGES_QUEUE_DESC    4u

#define AGXW_G17_25G76_ROOT_VER UINT64_C(0x0c8aa322039e04c0)

/* ---- Firmware Detection & Wire Helpers ---------------------------------------- */

agxw_g17_fw_caps_t agxw_g17_mc_detect_firmware(uint64_t initdata_root_ver,
                                               uint32_t rtkit_major,
                                               uint32_t rtkit_minor)
{
    agxw_g17_fw_caps_t c;
    memset(&c, 0, sizeof(c));

    if (initdata_root_ver == AGXW_G17_25G76_ROOT_VER) {
        c.gen = AGXW_G17_FW_25G76;
        c.max_live_ttbat = 1u;
        c.max_qids = 3u;
        c.qid_floor = 10u;
        c.channel_depth = 1u;
        c.concurrent_channels = false;
        c.j813_forms = false;
        c.m5_scheduler_release_0x13 = false;
        c.tvb_grow_supported = false;
        return c;
    }

    /* macOS 27.0 (26A428) & 27.2 (26B123) M5 firmware (RTKit >= 12.x / V26A428_M5) */
    if (rtkit_major >= 12u || initdata_root_ver != 0u) {
        c.gen = (rtkit_minor >= 2u) ? AGXW_G17_FW_V26B123_M5 : AGXW_G17_FW_V26A428_M5;
        c.max_live_ttbat = AGXW_G17_MC_TTBAT_LIVE_MAX;
        c.max_qids = AGXW_G17_MC_QID_COUNT;
        c.qid_floor = 0u;
        c.channel_depth = AGXW_G17_MC_CHANNEL_DEPTH;
        c.concurrent_channels = true;
        c.j813_forms = true;
        c.m5_scheduler_release_0x13 = true;
        c.tvb_grow_supported = true;
        return c;
    }

    c.gen = AGXW_G17_FW_UNKNOWN;
    return c;
}

void agxw_g17_mc_scheduler_init(agxw_g17_mc_scheduler_page_t *page)
{
    if (page == NULL)
        return;
    memset(page, 0, sizeof(*page));
    page->unk0  = UINT64_C(0x000001000000ffff);
    page->unk20 = UINT64_C(0x0002000000000000);
    page->unk30 = UINT64_C(0x00000000ff000000);
}

uint64_t agxw_g17_mc_kick_dep_encode(uint8_t qid, uint64_t kick_ts)
{
    return (kick_ts & AGXW_G17_MC_KICK_TS_MASK) |
           (((uint64_t)(qid & AGXW_G17_MC_QID_MAX)) << 40);
}

bool agxw_g17_mc_kick_dep_decode(uint64_t word, uint8_t *qid_out, uint64_t *ts_out)
{
    if ((word >> 47) != 0u)
        return false;
    if (qid_out != NULL)
        *qid_out = (uint8_t)((word >> 40) & AGXW_G17_MC_QID_MAX);
    if (ts_out != NULL)
        *ts_out = word & AGXW_G17_MC_KICK_TS_MASK;
    return true;
}

uint64_t agxw_g17_mc_kick_completion_value(uint64_t kick_ts, uint8_t pass_seq)
{
    return (kick_ts & AGXW_G17_MC_KICK_TS_MASK) | ((uint64_t)pass_seq << 40);
}

int agxw_g17_mc_work_ring_index(uint8_t priority, agxw_g17_mc_dm_t dm)
{
    if (priority >= AGXW_G17_MC_PRIORITIES || (uint32_t)dm >= AGXW_G17_MC_ENGINES)
        return AGXW_G17_MC_ERR_ARG;
    return (int)((uint32_t)priority * AGXW_G17_MC_ENGINES + (uint32_t)dm);
}

uint64_t agxw_g17_mc_work_doorbell(uint8_t priority, agxw_g17_mc_dm_t dm)
{
    /* J813 26A428/26B123 (J813_FORMS=true): (0x83 << 48) | (priority << 2) | {0 render, 2 compute} */
    uint64_t eng = (dm == AGXW_G17_MC_DM_COMPUTE) ? 2u : 0u;
    return AGXW_G17_MC_DB_WORK_PREFIX | (((uint64_t)(priority & 3u)) << 2) | eng;
}

uint64_t agxw_g17_mc_ctrl_doorbell(void)
{
    return AGXW_G17_MC_DB_CTRL_PREFIX | AGXW_G17_MC_DB_CTRL_CHANNEL;
}

bool agxw_g17_mc_ctrl_asserts_gpu_power(agxw_g17_mc_ctrl_op_t op)
{
    /* Linux g17/fw/channels.rs:365: FreeListRelease & M5SchedulerStateRelease do NOT assert power */
    return op != AGXW_G17_MC_OP_FREELIST_RELEASE &&
           op != AGXW_G17_MC_OP_M5_SCHED_RELEASE;
}

/* ---- Dynamic Kernel VA Bitmap Allocator --------------------------------------- */

static bool bm_test(const uint64_t *bm, uint32_t bit)
{
    return (bm[bit >> 6] & (UINT64_C(1) << (bit & 63u))) != 0u;
}

static void bm_set(uint64_t *bm, uint32_t bit)
{
    bm[bit >> 6] |= (UINT64_C(1) << (bit & 63u));
}

static void bm_clear(uint64_t *bm, uint32_t bit)
{
    bm[bit >> 6] &= ~(UINT64_C(1) << (bit & 63u));
}

int agxw_g17_mc_kva_alloc(agxw_g17_mc_kva_arena_t *arena, uint32_t pages, uint64_t *va_out)
{
    uint32_t pass;
    if (arena == NULL || va_out == NULL || pages == 0u || pages > arena->total_pages)
        return AGXW_G17_MC_ERR_ARG;
    if (arena->total_pages - arena->used_pages < pages)
        return AGXW_G17_MC_ERR_EXHAUSTED;

    for (pass = 0u; pass < 2u; pass++) {
        uint32_t start = (pass == 0u) ? arena->hint_page : 0u;
        uint32_t end = (pass == 0u) ? arena->total_pages : arena->hint_page;
        uint32_t run = 0u;
        uint32_t run_start = start;
        uint32_t p;

        for (p = start; p < end; p++) {
            if (bm_test(arena->bitmap, p)) {
                run = 0u;
                run_start = p + 1u;
            } else {
                run++;
                if (run == pages) {
                    uint32_t i;
                    for (i = 0u; i < pages; i++)
                        bm_set(arena->bitmap, run_start + i);
                    arena->used_pages += pages;
                    arena->hint_page = (run_start + pages < arena->total_pages)
                                           ? (run_start + pages)
                                           : 0u;
                    *va_out = arena->base_va + (uint64_t)run_start * AGXW_G17_MC_GPU_PAGE_SIZE;
                    return AGXW_G17_MC_OK;
                }
            }
        }
    }
    return AGXW_G17_MC_ERR_EXHAUSTED;
}

void agxw_g17_mc_kva_free(agxw_g17_mc_kva_arena_t *arena, uint64_t va, uint32_t pages)
{
    uint64_t off;
    uint32_t first;
    uint32_t i;

    if (arena == NULL || pages == 0u || va < arena->base_va)
        return;
    off = va - arena->base_va;
    if ((off % AGXW_G17_MC_GPU_PAGE_SIZE) != 0u)
        return;
    first = (uint32_t)(off / AGXW_G17_MC_GPU_PAGE_SIZE);
    if (first >= arena->total_pages || pages > arena->total_pages - first)
        return;
    for (i = 0u; i < pages; i++) {
        if (bm_test(arena->bitmap, first + i)) {
            bm_clear(arena->bitmap, first + i);
            if (arena->used_pages > 0u)
                arena->used_pages--;
        }
    }
    if (first < arena->hint_page)
        arena->hint_page = first;
}

/* ---- Internal Resource Bit-Allocators ----------------------------------------- */

static int alloc_range_bit(uint64_t *bm, uint32_t first, uint32_t last, uint32_t *out)
{
    uint32_t i;
    for (i = first; i <= last; i++) {
        if (!bm_test(bm, i)) {
            bm_set(bm, i);
            *out = i;
            return AGXW_G17_MC_OK;
        }
    }
    return AGXW_G17_MC_ERR_EXHAUSTED;
}

static int alloc_ttbat(agxw_g17_mc_runtime_t *rt, uint32_t *slot_out)
{
    uint32_t s;
    for (s = AGXW_G17_MC_TTBAT_FIRST; s <= AGXW_G17_MC_TTBAT_LAST; s++) {
        if ((rt->ttbat_used_mask & (UINT64_C(1) << s)) == 0u) {
            rt->ttbat_used_mask |= (UINT64_C(1) << s);
            *slot_out = s;
            return AGXW_G17_MC_OK;
        }
    }
    return AGXW_G17_MC_ERR_EXHAUSTED;
}

static void free_ttbat(agxw_g17_mc_runtime_t *rt, uint32_t slot)
{
    if (slot >= AGXW_G17_MC_TTBAT_FIRST && slot <= AGXW_G17_MC_TTBAT_LAST)
        rt->ttbat_used_mask &= ~(UINT64_C(1) << slot);
}

static int alloc_render_qids(agxw_g17_mc_runtime_t *rt, uint8_t *ta_out, uint8_t *frag_out)
{
    uint32_t q0, q1;
    uint32_t floor = rt->caps.qid_floor;
    if (rt->render_qids_in_use + 2u > AGXW_G17_MC_RENDER_QID_RESERVE)
        return AGXW_G17_MC_ERR_EXHAUSTED;
    if (alloc_range_bit(rt->qid_used_mask, floor, AGXW_G17_MC_QID_MAX, &q0) != AGXW_G17_MC_OK)
        return AGXW_G17_MC_ERR_EXHAUSTED;
    if (alloc_range_bit(rt->qid_used_mask, floor, AGXW_G17_MC_QID_MAX, &q1) != AGXW_G17_MC_OK) {
        bm_clear(rt->qid_used_mask, q0);
        return AGXW_G17_MC_ERR_EXHAUSTED;
    }
    rt->render_qids_in_use += 2u;
    *ta_out = (uint8_t)q0;
    *frag_out = (uint8_t)q1;
    return AGXW_G17_MC_OK;
}

static int alloc_compute_qid(agxw_g17_mc_runtime_t *rt, uint8_t *qid_out)
{
    uint32_t q;
    if (alloc_range_bit(rt->qid_used_mask, rt->caps.qid_floor, AGXW_G17_MC_QID_MAX, &q) !=
        AGXW_G17_MC_OK)
        return AGXW_G17_MC_ERR_EXHAUSTED;
    *qid_out = (uint8_t)q;
    return AGXW_G17_MC_OK;
}

static int alloc_work_node(agxw_g17_mc_context_t *ctx, uint32_t *node_out)
{
    uint32_t n;
    for (n = 0u; n < AGXW_G17_MC_WORK_NODES; n++) {
        if ((ctx->work_node_mask & (UINT64_C(1) << n)) == 0u) {
            ctx->work_node_mask |= (UINT64_C(1) << n);
            *node_out = n;
            return AGXW_G17_MC_OK;
        }
    }
    return AGXW_G17_MC_ERR_EXHAUSTED;
}

static void free_work_node(agxw_g17_mc_context_t *ctx, uint32_t node)
{
    if (node < AGXW_G17_MC_WORK_NODES)
        ctx->work_node_mask &= ~(UINT64_C(1) << node);
}

static int alloc_pb_scene(agxw_g17_mc_context_t *ctx, uint32_t *scene_out)
{
    uint32_t i;
    /* Scenes 1..79 (FIRST_SCENE = 1, SCENES = 80) */
    for (i = 0u; i < AGXW_G17_MC_PB_SCENES - AGXW_G17_MC_PB_FIRST_SCENE; i++) {
        uint32_t s = AGXW_G17_MC_PB_FIRST_SCENE +
                     ((ctx->pb_scene_cursor + i) %
                      (AGXW_G17_MC_PB_SCENES - AGXW_G17_MC_PB_FIRST_SCENE));
        if (!bm_test(ctx->pb_scene_mask, s)) {
            bm_set(ctx->pb_scene_mask, s);
            ctx->pb_scene_cursor = (s + 1u) % (AGXW_G17_MC_PB_SCENES - AGXW_G17_MC_PB_FIRST_SCENE);
            *scene_out = s;
            return AGXW_G17_MC_OK;
        }
    }
    return AGXW_G17_MC_ERR_EXHAUSTED;
}

static void free_pb_scene(agxw_g17_mc_context_t *ctx, uint32_t scene)
{
    if (scene >= AGXW_G17_MC_PB_FIRST_SCENE && scene < AGXW_G17_MC_PB_SCENES)
        bm_clear(ctx->pb_scene_mask, scene);
}

/* ---- Control Ring & Work Ring Publishers -------------------------------------- */

static int push_ctrl_record(agxw_g17_mc_runtime_t *rt,
                            const agxw_g17_mc_ctrl_record_t *rec,
                            uint64_t *seq_out)
{
    uint64_t inflight = rt->ctrl_prod_seq - rt->ctrl_witnessed_seq;
    uint32_t slot;

    if (inflight >= AGXW_G17_MC_CTRL_RING_SLOTS)
        return AGXW_G17_MC_ERR_RING_FULL;

    slot = (uint32_t)(rt->ctrl_prod_seq % AGXW_G17_MC_CTRL_RING_SLOTS);
    if (rt->ctrl_ring != NULL)
        memcpy(&rt->ctrl_ring[slot], rec, sizeof(*rec));

    rt->ctrl_prod_seq++;
    rt->stats.ctrl_records_sent++;
    if (agxw_g17_mc_ctrl_asserts_gpu_power((agxw_g17_mc_ctrl_op_t)rec->opcode))
        rt->stats.power_assert_tally++;

    if (rt->cb.ring_doorbell != NULL) {
        int rc = rt->cb.ring_doorbell(rt->cb.ctx, agxw_g17_mc_ctrl_doorbell());
        if (rc != 0)
            return rc;
    }
    if (seq_out != NULL)
        *seq_out = rt->ctrl_prod_seq;
    return AGXW_G17_MC_OK;
}

static int push_work_slot(agxw_g17_mc_runtime_t *rt,
                          agxw_g17_mc_hw_channel_t *ch,
                          uint8_t priority,
                          uint64_t *doorbell_out)
{
    int ring_idx = agxw_g17_mc_work_ring_index(priority, ch->dm);
    uint32_t slot_idx;
    bool first;
    agxw_g17_mc_work_slot_t ws;
    uint64_t db;

    if (ring_idx < 0)
        return AGXW_G17_MC_ERR_ARG;

    ch->items_producer++;
    first = (ch->ring_announced_mask & (uint8_t)(1u << priority)) == 0u;
    ch->ring_announced_mask |= (uint8_t)(1u << priority);

    memset(&ws, 0, sizeof(ws));
    ws.queue_va = ch->queue_va;
    ws.data_master = (uint32_t)ch->dm;
    ws.items_end = ch->items_producer;
    ws.qid = ch->qid;
    ws.first = first ? 1u : 0u;

    slot_idx = rt->work_ring_prod[ring_idx] % AGXW_G17_MC_WORK_RING_SLOTS;
    if (rt->work_rings[ring_idx] != NULL)
        rt->work_rings[ring_idx][slot_idx] = ws;
    rt->work_ring_prod[ring_idx]++;

    db = agxw_g17_mc_work_doorbell(priority, ch->dm);
    if (doorbell_out != NULL)
        *doorbell_out = db;
    if (rt->cb.ring_doorbell != NULL)
        return rt->cb.ring_doorbell(rt->cb.ctx, db);
    return AGXW_G17_MC_OK;
}

/* ---- Runtime Init & Context Lookup -------------------------------------------- */

int agxw_g17_mc_init(agxw_g17_mc_runtime_t *rt,
                     const agxw_g17_fw_caps_t *caps,
                     uint64_t kva_base,
                     uint32_t kva_pages,
                     const agxw_g17_mc_callbacks_t *cb)
{
    uint32_t i;
    if (rt == NULL || caps == NULL || kva_pages == 0u ||
        kva_pages > AGXW_G17_MC_KVA_MAX_PAGES ||
        (kva_base % AGXW_G17_MC_GPU_PAGE_SIZE) != 0u)
        return AGXW_G17_MC_ERR_ARG;

    memset(rt, 0, sizeof(*rt));
    rt->caps = *caps;
    if (cb != NULL)
        rt->cb = *cb;

    rt->kva.base_va = kva_base;
    rt->kva.total_pages = kva_pages;
    rt->next_ctx_handle = 1u;
    rt->next_pool_gen = 1u;
    rt->next_kill_cookie = 1u;

    for (i = 0u; i < AGXW_G17_MC_QID_COUNT; i++)
        rt->qid_to_ctx_idx[i] = -1;
    for (i = 0u; i < AGXW_G17_MC_PB_SLOTS; i++)
        rt->pb_to_ctx_idx[i] = -1;

    return AGXW_G17_MC_OK;
}

static agxw_g17_mc_context_t *find_ctx_by_handle(agxw_g17_mc_runtime_t *rt,
                                                 uint32_t handle,
                                                 int32_t *idx_out)
{
    uint32_t i;
    if (rt == NULL || handle == 0u)
        return NULL;
    for (i = 0u; i < AGXW_G17_MC_MAX_CONTEXTS; i++) {
        if (rt->contexts[i].state != AGXW_G17_MC_CTX_FREE &&
            rt->contexts[i].ctx_handle == handle) {
            if (idx_out != NULL)
                *idx_out = (int32_t)i;
            return &rt->contexts[i];
        }
    }
    return NULL;
}

/* ---- Context Creation (Dedicated TTBAT + QIDs + QoS + PB + USC + KVA) --------- */

static int init_hw_channel(agxw_g17_mc_runtime_t *rt,
                           agxw_g17_mc_hw_channel_t *ch,
                           uint8_t qid,
                           uint8_t priority,
                           agxw_g17_mc_dm_t dm)
{
    int rc;
    memset(ch, 0, sizeof(*ch));
    rc = agxw_g17_mc_kva_alloc(&rt->kva, MC_PAGES_KICK_RING, &ch->kick_ring_va);
    if (rc != AGXW_G17_MC_OK)
        return rc;
    rc = agxw_g17_mc_kva_alloc(&rt->kva, MC_PAGES_QUEUE_DESC, &ch->queue_va);
    if (rc != AGXW_G17_MC_OK) {
        agxw_g17_mc_kva_free(&rt->kva, ch->kick_ring_va, MC_PAGES_KICK_RING);
        ch->kick_ring_va = 0u;
        return rc;
    }
    ch->desc_ring_va = ch->queue_va + AGXW_G17_MC_GPU_PAGE_SIZE;
    ch->allocated = true;
    ch->qid = qid;
    ch->priority = priority;
    ch->dm = dm;
    ch->next_kick_ts = 1u;
    ch->next_stamp = 0x100u;
    return AGXW_G17_MC_OK;
}

static void free_hw_channel_kva(agxw_g17_mc_runtime_t *rt, agxw_g17_mc_hw_channel_t *ch)
{
    if (!ch->allocated)
        return;
    if (ch->kick_ring_va != 0u)
        agxw_g17_mc_kva_free(&rt->kva, ch->kick_ring_va, MC_PAGES_KICK_RING);
    if (ch->queue_va != 0u)
        agxw_g17_mc_kva_free(&rt->kva, ch->queue_va, MC_PAGES_QUEUE_DESC);
    ch->allocated = false;
}

static void bind_qos_row(agxw_g17_mc_runtime_t *rt, const agxw_g17_mc_context_t *ctx,
                         uint8_t qid, agxw_g17_mc_dm_t dm, uint8_t priority)
{
    if (rt->qos_table == NULL)
        return;
    rt->qos_table->rows[qid][0] = (uint8_t)ctx->qos_id;
    rt->qos_table->rows[qid][1] = priority;
    rt->qos_table->rows[qid][2] = (uint8_t)dm;
    rt->qos_table->rows[qid][3] = (uint8_t)ctx->ttbat_slot;
    rt->qos_table->queue_submitted[qid] = 0u;
    rt->qos_table->scheduler[ctx->qos_id] = ctx->scheduler_va;
    rt->qos_table->share[ctx->qos_id] = 1u;
}

int agxw_g17_mc_context_create(agxw_g17_mc_runtime_t *rt,
                               uint64_t vm_id,
                               uint64_t vm_root_pa,
                               uint8_t priority,
                               bool with_compute,
                               uint32_t *ctx_handle_out)
{
    int32_t free_idx = -1;
    uint32_t i;
    agxw_g17_mc_context_t *ctx;
    uint32_t ttbat = 0u, qos = 0u, pb = 0u, rpool_rel = 0u;
    uint8_t ta_qid = 0u, frag_qid = 0u, comp_qid = 0u;
    int rc;

    if (rt == NULL || ctx_handle_out == NULL || vm_root_pa == 0u ||
        priority >= AGXW_G17_MC_PRIORITIES)
        return AGXW_G17_MC_ERR_ARG;

    for (i = 0u; i < AGXW_G17_MC_MAX_CONTEXTS; i++) {
        if (rt->contexts[i].state == AGXW_G17_MC_CTX_FREE) {
            free_idx = (int32_t)i;
            break;
        }
    }
    if (free_idx < 0)
        return AGXW_G17_MC_ERR_EXHAUSTED;

    ctx = &rt->contexts[free_idx];
    memset(ctx, 0, sizeof(*ctx));

    if ((rc = alloc_ttbat(rt, &ttbat)) != AGXW_G17_MC_OK)
        return rc;
    if ((rc = alloc_range_bit(rt->qos_used_mask, AGXW_G17_MC_QOS_FIRST,
                              AGXW_G17_MC_QOS_TOTAL - 1u, &qos)) != AGXW_G17_MC_OK)
        goto fail_ttbat;
    if ((rc = alloc_range_bit(rt->pb_used_mask, 0u, AGXW_G17_MC_PB_SLOTS - 1u, &pb)) !=
        AGXW_G17_MC_OK)
        goto fail_qos;
    if ((rc = alloc_range_bit(rt->render_pool_used_mask, 0u,
                              AGXW_G17_MC_POOL_RENDER_COUNT - 1u, &rpool_rel)) !=
        AGXW_G17_MC_OK)
        goto fail_pb;
    if ((rc = alloc_render_qids(rt, &ta_qid, &frag_qid)) != AGXW_G17_MC_OK)
        goto fail_rpool;
    if (with_compute) {
        if ((rc = alloc_compute_qid(rt, &comp_qid)) != AGXW_G17_MC_OK)
            goto fail_render_qids;
    }

    if ((rc = agxw_g17_mc_kva_alloc(&rt->kva, MC_PAGES_SCHEDULER, &ctx->scheduler_va)) != 0)
        goto fail_comp_qid;
    if ((rc = agxw_g17_mc_kva_alloc(&rt->kva, MC_PAGES_WORK_STORAGE, &ctx->work_storage_va)) != 0)
        goto fail_sched_kva;
    if ((rc = agxw_g17_mc_kva_alloc(&rt->kva, MC_PAGES_PB_GRAPH, &ctx->pb_graph_va)) != 0)
        goto fail_work_kva;
    if ((rc = init_hw_channel(rt, &ctx->ta, ta_qid, priority, AGXW_G17_MC_DM_TILING)) != 0)
        goto fail_pb_kva;
    if ((rc = init_hw_channel(rt, &ctx->frag, frag_qid, priority, AGXW_G17_MC_DM_FRAGMENT)) != 0)
        goto fail_ta_ch;
    if (with_compute) {
        if ((rc = init_hw_channel(rt, &ctx->compute, comp_qid, priority,
                                  AGXW_G17_MC_DM_COMPUTE)) != 0)
            goto fail_frag_ch;
    }

    /* Publish live TTBAT slot [5..62] + issue slot TLBI */
    if (rt->cb.ttbat_publish != NULL) {
        rc = rt->cb.ttbat_publish(rt->cb.ctx, ttbat, vm_root_pa);
        if (rc != 0)
            goto fail_comp_ch;
    }
    if (rt->cb.tlbi_slot != NULL)
        rt->cb.tlbi_slot(rt->cb.ctx, ttbat);

    ctx->state = AGXW_G17_MC_CTX_LIVE;
    ctx->ctx_handle = rt->next_ctx_handle++;
    ctx->vm_id = vm_id;
    ctx->vm_root_pa = vm_root_pa;
    ctx->ttbat_slot = ttbat;
    ctx->qos_id = qos;
    ctx->pb_id = pb;
    ctx->render_pool_id = AGXW_G17_MC_POOL_RENDER_FIRST + rpool_rel;
    ctx->compute_pool_id = with_compute ? ((uint32_t)comp_qid + 1u) : 0u;
    ctx->pool_generation = rt->next_pool_gen++;
    ctx->has_compute = with_compute;
    /* Scheduler ID bytes at offsets 0x26, 0, 1, 4 after agxw_g17_mc_scheduler_init() */
    ctx->sched_id_bytes[0] = 0x02u;
    ctx->sched_id_bytes[1] = 0xffu;
    ctx->sched_id_bytes[2] = 0xffu;
    ctx->sched_id_bytes[3] = 0x00u;

    rt->qid_to_ctx_idx[ta_qid] = free_idx;
    rt->qid_to_ctx_idx[frag_qid] = free_idx;
    if (with_compute)
        rt->qid_to_ctx_idx[comp_qid] = free_idx;
    rt->pb_to_ctx_idx[pb] = free_idx;

    /* Populate live firmware tables: Qos, PbDescriptorTable, PagePoolDescriptorTable */
    bind_qos_row(rt, ctx, ta_qid, AGXW_G17_MC_DM_TILING, priority);
    bind_qos_row(rt, ctx, frag_qid, AGXW_G17_MC_DM_FRAGMENT, priority);
    if (with_compute)
        bind_qos_row(rt, ctx, comp_qid, AGXW_G17_MC_DM_COMPUTE, priority);

    if (rt->pb_desc_table != NULL) {
        rt->pb_desc_table[pb].low_va = ctx->pb_graph_va & ((UINT64_C(1) << 42) - 1u);
        rt->pb_desc_table[pb].high_va = ctx->pb_graph_va;
    }
    if (rt->pool_desc_table != NULL) {
        agxw_g17_mc_pool_row_j813_t *row = &rt->pool_desc_table[ctx->render_pool_id];
        row->words[0] = (ctx->work_storage_va >> 7) | ((ctx->pool_generation & 1u) << 61);
        row->words[1] = (uint64_t)ctx->ttbat_slot;
        row->words[2] = ctx->pool_generation;
        row->words[3] = 0u;
    }

    rt->live_context_count++;
    rt->stats.contexts_created++;
    if (rt->live_context_count > rt->stats.peak_live_contexts)
        rt->stats.peak_live_contexts = rt->live_context_count;

    *ctx_handle_out = ctx->ctx_handle;
    return AGXW_G17_MC_OK;

fail_comp_ch:
    if (with_compute) free_hw_channel_kva(rt, &ctx->compute);
fail_frag_ch:
    free_hw_channel_kva(rt, &ctx->frag);
fail_ta_ch:
    free_hw_channel_kva(rt, &ctx->ta);
fail_pb_kva:
    agxw_g17_mc_kva_free(&rt->kva, ctx->pb_graph_va, MC_PAGES_PB_GRAPH);
fail_work_kva:
    agxw_g17_mc_kva_free(&rt->kva, ctx->work_storage_va, MC_PAGES_WORK_STORAGE);
fail_sched_kva:
    agxw_g17_mc_kva_free(&rt->kva, ctx->scheduler_va, MC_PAGES_SCHEDULER);
fail_comp_qid:
    if (with_compute) bm_clear(rt->qid_used_mask, comp_qid);
fail_render_qids:
    bm_clear(rt->qid_used_mask, ta_qid);
    bm_clear(rt->qid_used_mask, frag_qid);
    rt->render_qids_in_use -= 2u;
fail_rpool:
    bm_clear(rt->render_pool_used_mask, rpool_rel);
fail_pb:
    bm_clear(rt->pb_used_mask, pb);
fail_qos:
    bm_clear(rt->qos_used_mask, qos);
fail_ttbat:
    free_ttbat(rt, ttbat);
    return rc;
}

/* ---- Fenced Teardown & Control-Witnessed Reclamation -------------------------- */

static void reclaim_context(agxw_g17_mc_runtime_t *rt, agxw_g17_mc_context_t *ctx)
{
    uint32_t pending = ctx->ta.inflight_count + ctx->frag.inflight_count +
                       (ctx->has_compute ? ctx->compute.inflight_count : 0u);
    if (pending <= rt->total_inflight_commands)
        rt->total_inflight_commands -= pending;
    else
        rt->total_inflight_commands = 0u;

    if (rt->cb.ttbat_retract != NULL)
        rt->cb.ttbat_retract(rt->cb.ctx, ctx->ttbat_slot);
    if (rt->cb.tlbi_slot != NULL)
        rt->cb.tlbi_slot(rt->cb.ctx, ctx->ttbat_slot);

    if (rt->pb_desc_table != NULL && ctx->pb_id < AGXW_G17_MC_PB_SLOTS) {
        rt->pb_desc_table[ctx->pb_id].low_va = 0u;
        rt->pb_desc_table[ctx->pb_id].high_va = 0u;
    }
    if (rt->pool_desc_table != NULL && ctx->render_pool_id < AGXW_G17_MC_POOL_SLOTS)
        memset(&rt->pool_desc_table[ctx->render_pool_id], 0, sizeof(agxw_g17_mc_pool_row_j813_t));

    rt->qid_to_ctx_idx[ctx->ta.qid] = -1;
    rt->qid_to_ctx_idx[ctx->frag.qid] = -1;
    bm_clear(rt->qid_used_mask, ctx->ta.qid);
    bm_clear(rt->qid_used_mask, ctx->frag.qid);
    if (rt->render_qids_in_use >= 2u)
        rt->render_qids_in_use -= 2u;

    if (ctx->has_compute) {
        rt->qid_to_ctx_idx[ctx->compute.qid] = -1;
        bm_clear(rt->qid_used_mask, ctx->compute.qid);
    }

    rt->pb_to_ctx_idx[ctx->pb_id] = -1;
    bm_clear(rt->pb_used_mask, ctx->pb_id);
    if (ctx->render_pool_id >= AGXW_G17_MC_POOL_RENDER_FIRST)
        bm_clear(rt->render_pool_used_mask, ctx->render_pool_id - AGXW_G17_MC_POOL_RENDER_FIRST);
    bm_clear(rt->qos_used_mask, ctx->qos_id);
    free_ttbat(rt, ctx->ttbat_slot);

    free_hw_channel_kva(rt, &ctx->ta);
    free_hw_channel_kva(rt, &ctx->frag);
    if (ctx->has_compute)
        free_hw_channel_kva(rt, &ctx->compute);
    agxw_g17_mc_kva_free(&rt->kva, ctx->pb_graph_va, MC_PAGES_PB_GRAPH);
    agxw_g17_mc_kva_free(&rt->kva, ctx->work_storage_va, MC_PAGES_WORK_STORAGE);
    agxw_g17_mc_kva_free(&rt->kva, ctx->scheduler_va, MC_PAGES_SCHEDULER);

    memset(ctx, 0, sizeof(*ctx));
    ctx->state = AGXW_G17_MC_CTX_FREE;
    rt->stats.contexts_retired++;
}

int agxw_g17_mc_context_destroy(agxw_g17_mc_runtime_t *rt, uint32_t ctx_handle)
{
    agxw_g17_mc_context_t *ctx = find_ctx_by_handle(rt, ctx_handle, NULL);
    agxw_g17_mc_ctrl_record_t rec;
    uint64_t seq = rt->ctrl_prod_seq;
    int rc;

    if (ctx == NULL)
        return AGXW_G17_MC_ERR_NOT_FOUND;
    if (ctx->state == AGXW_G17_MC_CTX_RETIRING)
        return AGXW_G17_MC_OK;

    if (ctx->state == AGXW_G17_MC_CTX_LIVE && rt->live_context_count > 0u)
        rt->live_context_count--;

    /* 1. If commands are still in flight (or quarantined), emit ContextKill (0x29). */
    if (ctx->ta.inflight_count > 0u || ctx->frag.inflight_count > 0u ||
        (ctx->has_compute && ctx->compute.inflight_count > 0u) ||
        ctx->state == AGXW_G17_MC_CTX_QUARANTINED) {
        memset(&rec, 0, sizeof(rec));
        rec.context_kill.opcode = AGXW_G17_MC_OP_CONTEXT_KILL;
        rec.context_kill.page_va = ctx->scheduler_va;
        ctx->kill_cookie = rt->next_kill_cookie++;
        rec.context_kill.cookie = ctx->kill_cookie;
        if ((rc = push_ctrl_record(rt, &rec, &seq)) != AGXW_G17_MC_OK)
            return rc;
    }

    /* 2. Emit M5SchedulerStateRelease (0x13 on M5, 0x14 legacy). */
    memset(&rec, 0, sizeof(rec));
    rec.sched_release.opcode = rt->caps.m5_scheduler_release_0x13
                                   ? AGXW_G17_MC_OP_M5_SCHED_RELEASE
                                   : AGXW_G17_MC_OP_SCHED_RELEASE;
    memcpy(rec.sched_release.id, ctx->sched_id_bytes, 4u);
    rec.sched_release.page_va = ctx->scheduler_va;
    if ((rc = push_ctrl_record(rt, &rec, &seq)) != AGXW_G17_MC_OK)
        return rc;

    /* 3. Emit FreeListRelease (0x2e) for the context's dedicated RenderPool. */
    memset(&rec, 0, sizeof(rec));
    rec.freelist_release.opcode = AGXW_G17_MC_OP_FREELIST_RELEASE;
    rec.freelist_release.generation = ctx->pool_generation;
    rec.freelist_release.buffer_slot = ctx->render_pool_id;
    if ((rc = push_ctrl_record(rt, &rec, &seq)) != AGXW_G17_MC_OK)
        return rc;

    ctx->release_seq = seq;
    ctx->state = AGXW_G17_MC_CTX_RETIRING;
    return AGXW_G17_MC_OK;
}

uint32_t agxw_g17_mc_advance_control_witness(agxw_g17_mc_runtime_t *rt, uint64_t witnessed_seq)
{
    uint32_t reclaimed = 0u;
    uint32_t i;

    if (rt == NULL)
        return 0u;
    if (witnessed_seq > rt->ctrl_prod_seq)
        witnessed_seq = rt->ctrl_prod_seq;
    if (witnessed_seq > rt->ctrl_witnessed_seq)
        rt->ctrl_witnessed_seq = witnessed_seq;

    for (i = 0u; i < AGXW_G17_MC_MAX_CONTEXTS; i++) {
        agxw_g17_mc_context_t *ctx = &rt->contexts[i];
        if (ctx->state == AGXW_G17_MC_CTX_RETIRING &&
            rt->ctrl_witnessed_seq >= ctx->release_seq) {
            reclaim_context(rt, ctx);
            reclaimed++;
        }
    }
    return reclaimed;
}

uint32_t agxw_g17_mc_vm_active_slots(const agxw_g17_mc_runtime_t *rt,
                                     uint64_t vm_id,
                                     uint32_t *slots_out,
                                     uint32_t max_slots)
{
    uint32_t count = 0u;
    uint32_t i;

    if (rt == NULL)
        return 0u;
    for (i = 0u; i < AGXW_G17_MC_MAX_CONTEXTS; i++) {
        const agxw_g17_mc_context_t *ctx = &rt->contexts[i];
        if (ctx->state != AGXW_G17_MC_CTX_FREE && ctx->vm_id == vm_id) {
            if (slots_out != NULL && count < max_slots)
                slots_out[count] = ctx->ttbat_slot;
            count++;
        }
    }
    return count;
}

/* ---- Concurrent Depth-32 Render & Compute Submission -------------------------- */

static int enqueue_channel_cmd(agxw_g17_mc_runtime_t *rt,
                               agxw_g17_mc_context_t *ctx,
                               agxw_g17_mc_hw_channel_t *ch,
                               uint64_t fence_id,
                               uint32_t pb_scene,
                               uint32_t work_node,
                               uint64_t *kick_ts_out,
                               uint32_t *stamp_out,
                               uint64_t *db_out)
{
    agxw_g17_mc_inflight_cmd_t *slot;
    uint64_t ts;
    uint32_t stamp;
    int rc;

    if (ch->inflight_count >= AGXW_G17_MC_CHANNEL_DEPTH)
        return AGXW_G17_MC_ERR_RING_FULL;

    ts = ch->next_kick_ts;
    ch->next_kick_ts = (ch->next_kick_ts + 1u) & AGXW_G17_MC_KICK_TS_MASK;
    if (ch->next_kick_ts == 0u)
        ch->next_kick_ts = 1u;

    stamp = ch->next_stamp;
    ch->next_stamp += 0x100u;

    rc = push_work_slot(rt, ch, ch->priority, db_out);
    if (rc != AGXW_G17_MC_OK)
        return rc;

    if (rt->qos_table != NULL) {
        rt->qos_table->queue_submitted[ch->qid]++;
        rt->qos_table->owner_submitted[ctx->qos_id]++;
        rt->qos_table->dm_submitted[(uint32_t)ch->dm]++;
    }

    slot = &ch->inflight[ch->inflight_tail];
    slot->active = true;
    slot->fence_id = fence_id;
    slot->kick_ts = ts;
    slot->stamp_value = stamp;
    slot->pb_scene = pb_scene;
    slot->work_node = work_node;
    ch->inflight_tail = (ch->inflight_tail + 1u) % AGXW_G17_MC_CHANNEL_DEPTH;
    ch->inflight_count++;

    rt->total_inflight_commands++;
    if (rt->total_inflight_commands > rt->stats.peak_inflight_commands)
        rt->stats.peak_inflight_commands = rt->total_inflight_commands;

    if (kick_ts_out != NULL) *kick_ts_out = ts;
    if (stamp_out != NULL)   *stamp_out = stamp;
    return AGXW_G17_MC_OK;
}

int agxw_g17_mc_submit_render(agxw_g17_mc_runtime_t *rt,
                              uint32_t ctx_handle,
                              uint64_t fence_id,
                              agxw_g17_mc_render_submit_out_t *out)
{
    agxw_g17_mc_context_t *ctx = find_ctx_by_handle(rt, ctx_handle, NULL);
    uint32_t scene = 0u, node_frag = 0u;
    uint64_t ta_ts = 0u, frag_ts = 0u, db = 0u;
    uint32_t ta_stamp = 0u, frag_stamp = 0u;
    int rc;

    if (ctx == NULL)
        return AGXW_G17_MC_ERR_NOT_FOUND;
    if (ctx->state == AGXW_G17_MC_CTX_QUARANTINED)
        return AGXW_G17_MC_ERR_QUARANTINED;
    if (ctx->state != AGXW_G17_MC_CTX_LIVE)
        return AGXW_G17_MC_ERR_BUSY;
    if (ctx->ta.inflight_count >= AGXW_G17_MC_CHANNEL_DEPTH ||
        ctx->frag.inflight_count >= AGXW_G17_MC_CHANNEL_DEPTH)
        return AGXW_G17_MC_ERR_RING_FULL;

    if ((rc = alloc_pb_scene(ctx, &scene)) != AGXW_G17_MC_OK)
        return rc;
    if ((rc = alloc_work_node(ctx, &node_frag)) != AGXW_G17_MC_OK) {
        free_pb_scene(ctx, scene);
        return rc;
    }

    /* Enqueue TA first, then Fragment referencing TA's kick timestamp via
     * KickDependency. The render pair shares one WorkNode (released on
     * Fragment retirement), allowing full depth-32 render + 31 compute
     * commands concurrently within the 63 per-context WorkNodes. */
    rc = enqueue_channel_cmd(rt, ctx, &ctx->ta, fence_id, 0u, UINT32_MAX,
                             &ta_ts, &ta_stamp, NULL);
    if (rc != AGXW_G17_MC_OK) {
        free_work_node(ctx, node_frag);
        free_pb_scene(ctx, scene);
        return rc;
    }

    rc = enqueue_channel_cmd(rt, ctx, &ctx->frag, fence_id, scene, node_frag,
                             &frag_ts, &frag_stamp, &db);
    if (rc != AGXW_G17_MC_OK) {
        free_work_node(ctx, node_frag);
        free_pb_scene(ctx, scene);
        return rc;
    }

    ctx->render_pass_seq++;
    rt->stats.render_submits++;

    if (out != NULL) {
        out->ta_qid = ctx->ta.qid;
        out->frag_qid = ctx->frag.qid;
        out->ta_kick_ts = ta_ts;
        out->frag_kick_ts = frag_ts;
        out->ta_to_frag_dep_word = agxw_g17_mc_kick_dep_encode(ctx->ta.qid, ta_ts);
        out->ta_stamp = ta_stamp;
        out->frag_stamp = frag_stamp;
        out->pb_scene = scene;
        out->work_node = node_frag;
        out->doorbell_word = db;
    }
    return AGXW_G17_MC_OK;
}

int agxw_g17_mc_submit_compute(agxw_g17_mc_runtime_t *rt,
                               uint32_t ctx_handle,
                               uint64_t fence_id,
                               agxw_g17_mc_compute_submit_out_t *out)
{
    agxw_g17_mc_context_t *ctx = find_ctx_by_handle(rt, ctx_handle, NULL);
    uint32_t node = 0u;
    uint64_t ts = 0u, db = 0u;
    uint32_t stamp = 0u;
    int rc;

    if (ctx == NULL)
        return AGXW_G17_MC_ERR_NOT_FOUND;
    if (ctx->state == AGXW_G17_MC_CTX_QUARANTINED)
        return AGXW_G17_MC_ERR_QUARANTINED;
    if (ctx->state != AGXW_G17_MC_CTX_LIVE || !ctx->has_compute)
        return AGXW_G17_MC_ERR_ARG;

    if ((rc = alloc_work_node(ctx, &node)) != AGXW_G17_MC_OK)
        return rc;

    rc = enqueue_channel_cmd(rt, ctx, &ctx->compute, fence_id, 0u, node,
                             &ts, &stamp, &db);
    if (rc != AGXW_G17_MC_OK) {
        free_work_node(ctx, node);
        return rc;
    }

    rt->stats.compute_submits++;
    if (out != NULL) {
        out->compute_qid = ctx->compute.qid;
        out->kick_ts = ts;
        out->stamp = stamp;
        out->work_node = node;
        out->doorbell_word = db;
    }
    return AGXW_G17_MC_OK;
}

/* ---- 128-Bit Stamp-Mask Event Drainer & Fault Isolation ----------------------- */

static bool stamp_reached(uint32_t observed, uint32_t target)
{
    return (int32_t)(observed - target) >= 0;
}

static void retire_qid_channel(agxw_g17_mc_runtime_t *rt, uint8_t qid)
{
    int32_t ctx_idx;
    agxw_g17_mc_context_t *ctx;
    agxw_g17_mc_hw_channel_t *ch = NULL;
    uint32_t observed;

    if (qid >= AGXW_G17_MC_QID_COUNT || rt->host_stamps == NULL)
        return;
    ctx_idx = rt->qid_to_ctx_idx[qid];
    if (ctx_idx < 0 || (uint32_t)ctx_idx >= AGXW_G17_MC_MAX_CONTEXTS)
        return;
    ctx = &rt->contexts[ctx_idx];
    if (ctx->state == AGXW_G17_MC_CTX_FREE)
        return;

    if (ctx->ta.allocated && ctx->ta.qid == qid)
        ch = &ctx->ta;
    else if (ctx->frag.allocated && ctx->frag.qid == qid)
        ch = &ctx->frag;
    else if (ctx->has_compute && ctx->compute.allocated && ctx->compute.qid == qid)
        ch = &ctx->compute;
    if (ch == NULL)
        return;

    observed = rt->host_stamps[qid];
    ch->completed_stamp = observed;

    while (ch->inflight_count > 0u) {
        agxw_g17_mc_inflight_cmd_t *cmd = &ch->inflight[ch->inflight_head];
        if (!cmd->active || !stamp_reached(observed, cmd->stamp_value))
            break;

        uint64_t fence = cmd->fence_id;
        if (cmd->pb_scene != 0u)
            free_pb_scene(ctx, cmd->pb_scene);
        free_work_node(ctx, cmd->work_node);

        cmd->active = false;
        ch->inflight_head = (ch->inflight_head + 1u) % AGXW_G17_MC_CHANNEL_DEPTH;
        ch->inflight_count--;
        if (rt->total_inflight_commands > 0u)
            rt->total_inflight_commands--;
        rt->stats.commands_completed++;

        if (rt->cb.on_complete != NULL)
            rt->cb.on_complete(rt->cb.ctx, ctx->ctx_handle, ctx->vm_id, ch->dm, fence);
    }
}

static void quarantine_by_qid(agxw_g17_mc_runtime_t *rt, uint8_t qid, uint32_t stamp)
{
    int32_t ctx_idx;
    agxw_g17_mc_context_t *ctx;

    if (qid >= AGXW_G17_MC_QID_COUNT)
        return;
    ctx_idx = rt->qid_to_ctx_idx[qid];
    if (ctx_idx < 0 || (uint32_t)ctx_idx >= AGXW_G17_MC_MAX_CONTEXTS)
        return;
    ctx = &rt->contexts[ctx_idx];
    if (ctx->state != AGXW_G17_MC_CTX_LIVE)
        return;

    ctx->state = AGXW_G17_MC_CTX_QUARANTINED;
    if (rt->live_context_count > 0u)
        rt->live_context_count--;
    rt->stats.contexts_quarantined++;

    if (rt->cb.on_fault != NULL)
        rt->cb.on_fault(rt->cb.ctx, ctx->ctx_handle, ctx->vm_id, qid, stamp);
}

int agxw_g17_mc_process_event(agxw_g17_mc_runtime_t *rt,
                              const agxw_g17_mc_event_record_t *evt)
{
    uint32_t tag;
    if (rt == NULL || evt == NULL)
        return AGXW_G17_MC_ERR_ARG;

    tag = evt->words[0];
    switch (tag) {
    case AGXW_G17_MC_EVT_STAMP: {
        uint32_t half;
        if (evt->stamp.diagnostic_pairs > 5u)
            return AGXW_G17_MC_ERR_MALFORMED;
        rt->stats.stamp_events++;
        for (half = 0u; half < 2u; half++) {
            uint64_t mask = evt->stamp.masks[half];
            while (mask != 0u) {
                uint32_t bit = (uint32_t)__builtin_ctzll(mask);
                uint8_t qid = (uint8_t)(half * 64u + bit);
                retire_qid_channel(rt, qid);
                mask &= mask - 1u;
            }
        }
        return AGXW_G17_MC_OK;
    }

    case AGXW_G17_MC_EVT_TVB_GROW: {
        uint32_t pb = evt->tvb.buffer_slot;
        int32_t ctx_idx;
        bool grew = false;
        agxw_g17_mc_ctrl_record_t reply;

        if (evt->tvb.vm_slot < -1 || pb >= AGXW_G17_MC_PB_SLOTS || evt->tvb.subpipe >= 64u)
            return AGXW_G17_MC_ERR_MALFORMED;

        rt->stats.tvb_grow_requests++;
        ctx_idx = rt->pb_to_ctx_idx[pb];
        if (ctx_idx >= 0 && (uint32_t)ctx_idx < AGXW_G17_MC_MAX_CONTEXTS &&
            rt->contexts[ctx_idx].state == AGXW_G17_MC_CTX_LIVE &&
            rt->cb.on_tvb_grow != NULL) {
            grew = rt->cb.on_tvb_grow(rt->cb.ctx, rt->contexts[ctx_idx].ctx_handle, pb, &evt->tvb);
            if (grew)
                rt->stats.tvb_grow_succeeded++;
        }

        memset(&reply, 0, sizeof(reply));
        reply.tvb_reply.opcode = AGXW_G17_MC_OP_TVB_GROW_REPLY;
        reply.tvb_reply.grew = grew ? 1u : 0u;
        reply.tvb_reply.buffer_slot = evt->tvb.buffer_slot;
        reply.tvb_reply.vm_slot = evt->tvb.vm_slot;
        reply.tvb_reply.counter = evt->tvb.counter;
        reply.tvb_reply.subpipe = evt->tvb.subpipe;
        reply.tvb_reply.halt_count = evt->tvb.halt_count;
        return push_ctrl_record(rt, &reply, NULL);
    }

    case AGXW_G17_MC_EVT_RESTART: {
        if (evt->restart.stamp >= 0 && evt->restart.stamp < (int32_t)AGXW_G17_MC_QID_COUNT)
            quarantine_by_qid(rt, (uint8_t)evt->restart.stamp, 0u);
        return AGXW_G17_MC_OK;
    }

    case AGXW_G17_MC_EVT_COMPUTE_FAULT: {
        uint32_t qid = evt->words[3];
        uint32_t stamp = evt->words[4];
        if (qid < AGXW_G17_MC_QID_COUNT && (stamp & 0xffu) == 0u)
            quarantine_by_qid(rt, (uint8_t)qid, stamp);
        return AGXW_G17_MC_OK;
    }

    case AGXW_G17_MC_EVT_CONTEXT_KILLED:
    case AGXW_G17_MC_EVT_FREELIST_GROW:
    default:
        /* Unknown or informational events are consumed cleanly without stalling. */
        return AGXW_G17_MC_OK;
    }
}
