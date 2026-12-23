/* SPDX-License-Identifier: MIT */
/*
 * Apple M5 (G17G / HAL300-SKSM) Concurrent Multi-Channel Firmware Runtime.
 *
 * WDK-free C99 port of the Linux Asahi G17 multi-context runtime (V26A428_M5 /
 * J813 macOS 27.0+ firmware):
 *   - 58 live concurrent client TTBAT slots (5..62), with per-VM multi-slot
 *     TLBI tracking and control_witnessed()-fenced slot reclamation
 *   - 128 dynamic hardware QIDs (0..127) with render reserve (118) + >=10
 *     guaranteed compute QIDs and 256-slot (128 KiB) kick rings per QID
 *   - 12 priority x engine outer work rings (4 priorities x {TA, 3D, CL})
 *   - 126 usable QoS leases (2..127) and 0xe40-byte firmware Qos table
 *   - 127 TVB / Parameter Buffer slots (0..126), 80 scenes/PB, async TvbGrow
 *   - 255 USC page-pool slots (1..128 compute qid+1; 129..255 render pools)
 *     with J813 4-word (0x20-byte) PagePoolDescriptorTable rows
 *   - Dynamic kernel VA allocator for non-overlapping per-context firmware
 *     objects (Scheduler 0x4000 B, 63 WorkNodes, KickRings, PbGraphs)
 *   - 128-bit stamp-mask event drainer for out-of-order multi-process
 *     completion retirement + depth-32 pipelining per channel
 *   - Device-control teardown (ContextKill 0x29, M5SchedulerStateRelease 0x13,
 *     FreeListRelease 0x2e, TvbGrowReply 0x08) & per-context fault isolation
 *
 * Copyright (c) 2026 Aurora Silicon
 */

#ifndef AGXW_G17_MC_H_
#define AGXW_G17_MC_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Hardware & Firmware Capacity Constants (M5 / V26A428_M5 / J813) ---------- */

#define AGXW_G17_MC_TTBAT_TOTAL          64u
#define AGXW_G17_MC_TTBAT_FIRST          5u
#define AGXW_G17_MC_TTBAT_LAST           62u
#define AGXW_G17_MC_TTBAT_LIVE_MAX       58u  /* slots 5..62 inclusive */

#define AGXW_G17_MC_QID_COUNT            128u /* 0..127 */
#define AGXW_G17_MC_QID_MAX              0x7fu
#define AGXW_G17_MC_RENDER_QID_RESERVE   118u /* 2*58+2 -> >=10 compute QIDs guaranteed */

#define AGXW_G17_MC_PRIORITIES           4u
#define AGXW_G17_MC_ENGINES              3u   /* TA=0, 3D=1, CL=2 */
#define AGXW_G17_MC_WORK_RINGS           12u  /* 4 * 3 */
#define AGXW_G17_MC_WORK_RING_SLOTS      256u
#define AGXW_G17_MC_CTRL_RING_SLOTS      256u
#define AGXW_G17_MC_EVENT_RING_SLOTS     256u

#define AGXW_G17_MC_QOS_TOTAL            128u
#define AGXW_G17_MC_QOS_FIRST            2u   /* 0..1 reserved */
#define AGXW_G17_MC_QOS_USABLE           126u

#define AGXW_G17_MC_PB_SLOTS             127u /* 0..126 */
#define AGXW_G17_MC_PB_SCENES            80u  /* 0x50 */
#define AGXW_G17_MC_PB_FIRST_SCENE       1u
#define AGXW_G17_MC_PB_SCRATCH_SLOTS     36u  /* 0x24 */
#define AGXW_G17_MC_PB_GRAPH_SIZE        0x48000u

#define AGXW_G17_MC_POOL_SLOTS           256u
#define AGXW_G17_MC_POOL_COMPUTE_FIRST   1u   /* qid + 1 -> 1..128 */
#define AGXW_G17_MC_POOL_RENDER_FIRST    129u /* 129..255 (127 render pools) */
#define AGXW_G17_MC_POOL_RENDER_COUNT    127u
#define AGXW_G17_MC_POOL_J813_ROW_WORDS  4u

#define AGXW_G17_MC_KICK_SLOTS           256u
#define AGXW_G17_MC_KICK_STRIDE          0x200u
#define AGXW_G17_MC_KICK_RING_SIZE       (AGXW_G17_MC_KICK_SLOTS * AGXW_G17_MC_KICK_STRIDE)
#define AGXW_G17_MC_KICK_BARRIERS_MAX    31u
#define AGXW_G17_MC_KICK_TS_MASK         ((UINT64_C(1) << 40) - 1u)

#define AGXW_G17_MC_CHANNEL_DEPTH        32u  /* rotating descriptor depth per channel */
#define AGXW_G17_MC_WORK_NODES           63u  /* per logical context */
#define AGXW_G17_MC_SCHEDULER_SIZE       0x4000u
#define AGXW_G17_MC_GPU_PAGE_SIZE        0x4000u
#define AGXW_G17_MC_MAX_CONTEXTS         58u

/* Primary EP 0x21 doorbells (J813 V26A428_M5 / V26B123) */
#define AGXW_G17_MC_DB_WORK_PREFIX       (UINT64_C(0x83) << 48)
#define AGXW_G17_MC_DB_CTRL_PREFIX       (UINT64_C(0x84) << 48)
#define AGXW_G17_MC_DB_CTRL_CHANNEL      UINT64_C(0x11)

/* ---- Firmware Generation & Capabilities --------------------------------------- */

typedef enum agxw_g17_fw_gen {
    AGXW_G17_FW_UNKNOWN    = 0,
    AGXW_G17_FW_25G76      = 1, /* macOS 26.6.1 single-slot Item-50 path */
    AGXW_G17_FW_V26A428_M5 = 2, /* macOS 27.0 concurrent 58-slot M5 multi-channel */
    AGXW_G17_FW_V26B123_M5 = 3  /* macOS 27.2 concurrent 58-slot M5 multi-channel */
} agxw_g17_fw_gen_t;

typedef struct agxw_g17_fw_caps {
    agxw_g17_fw_gen_t gen;
    uint32_t max_live_ttbat;
    uint32_t max_qids;
    uint32_t qid_floor;
    uint32_t channel_depth;
    bool concurrent_channels;
    bool j813_forms;
    bool m5_scheduler_release_0x13;
    bool tvb_grow_supported;
} agxw_g17_fw_caps_t;

typedef enum agxw_g17_mc_dm {
    AGXW_G17_MC_DM_TILING   = 0u,
    AGXW_G17_MC_DM_FRAGMENT = 1u,
    AGXW_G17_MC_DM_COMPUTE  = 2u
} agxw_g17_mc_dm_t;

typedef enum agxw_g17_mc_ctrl_op {
    AGXW_G17_MC_OP_TVB_GROW_REPLY     = 0x08u,
    AGXW_G17_MC_OP_CHANNEL_ERROR_ACK  = 0x09u,
    AGXW_G17_MC_OP_IDLE_POWER_OFF     = 0x0au,
    AGXW_G17_MC_OP_M5_SCHED_RELEASE   = 0x13u,
    AGXW_G17_MC_OP_SCHED_RELEASE      = 0x14u,
    AGXW_G17_MC_OP_CONTEXT_KILL       = 0x29u,
    AGXW_G17_MC_OP_FREELIST_RELEASE   = 0x2eu
} agxw_g17_mc_ctrl_op_t;

typedef enum agxw_g17_mc_event_tag {
    AGXW_G17_MC_EVT_STAMP          = 1u,
    AGXW_G17_MC_EVT_RESTART        = 4u,
    AGXW_G17_MC_EVT_TVB_GROW       = 6u,
    AGXW_G17_MC_EVT_COMPUTE_FAULT  = 7u,
    AGXW_G17_MC_EVT_CONTEXT_KILLED = 12u,
    AGXW_G17_MC_EVT_FREELIST_GROW  = 13u
} agxw_g17_mc_event_tag_t;

/* ---- Bit-Exact Firmware Wire Structures (matches Linux g17/fw/) --------------- */

#if defined(_MSC_VER)
#pragma pack(push, 1)
#define AGXW_MC_PACKED
#else
#define AGXW_MC_PACKED __attribute__((packed))
#endif

typedef struct agxw_g17_mc_work_slot {
    uint64_t unk_00;
    uint64_t queue_va;
    uint32_t data_master;
    uint16_t items_end;
    uint8_t  qid;
    uint8_t  first;
} AGXW_MC_PACKED agxw_g17_mc_work_slot_t;

typedef struct agxw_g17_mc_scheduler_page {
    uint64_t unk0;
    uint64_t unk8[3];
    uint64_t unk20;
    uint64_t unk28;
    uint64_t unk30;
    uint8_t  unk38[0x3fc8];
} AGXW_MC_PACKED agxw_g17_mc_scheduler_page_t;

typedef struct agxw_g17_mc_work_node {
    uint64_t submitted;
    uint32_t word;
    uint32_t completed;
    uint32_t threshold;
    uint32_t unk14[45];
} AGXW_MC_PACKED agxw_g17_mc_work_node_t;

typedef struct agxw_g17_mc_work_head {
    uint64_t next;
    uint64_t previous;
    uint32_t unk10;
    uint32_t unk14;
} AGXW_MC_PACKED agxw_g17_mc_work_head_t;

typedef struct agxw_g17_mc_qos_table {
    uint8_t  rows[128][8];         /* 0x000 */
    uint32_t queue_submitted[128]; /* 0x400 */
    uint32_t owner_submitted[128]; /* 0x600 */
    uint64_t scheduler[128];       /* 0x800 */
    uint32_t share[128];           /* 0xc00 */
    uint64_t intervals;            /* 0xe00 */
    uint64_t busy_start[3];        /* 0xe08 */
    uint64_t dm_submitted[4];      /* 0xe20 */
} AGXW_MC_PACKED agxw_g17_mc_qos_table_t;

typedef struct agxw_g17_mc_stamp_event {
    uint32_t tag;
    uint64_t masks[2];
    uint16_t diagnostic_pairs;
    uint8_t  unk_16[0x32];
} AGXW_MC_PACKED agxw_g17_mc_stamp_event_t;

typedef struct agxw_g17_mc_restart_event {
    uint32_t tag;
    uint64_t generation;
    int32_t  stamp;
    uint8_t  unk_10[0x38];
} AGXW_MC_PACKED agxw_g17_mc_restart_event_t;

typedef struct agxw_g17_mc_tvb_grow_event {
    uint32_t tag;
    int32_t  vm_slot;
    uint32_t buffer_slot;
    uint32_t counter;
    uint32_t subpipe;
    uint64_t halt_count;
    uint8_t  unk_1c[0x2c];
} AGXW_MC_PACKED agxw_g17_mc_tvb_grow_event_t;

typedef struct agxw_g17_mc_freelist_event {
    uint32_t tag;
    int32_t  stamp;
    uint32_t buffer_slot;
    uint64_t control_va;
    uint64_t ring_va;
    uint64_t cookie;
    uint32_t result;
    uint8_t  unk_28[0x20];
} AGXW_MC_PACKED agxw_g17_mc_freelist_event_t;

typedef union agxw_g17_mc_event_record {
    uint32_t                     words[18];
    agxw_g17_mc_stamp_event_t    stamp;
    agxw_g17_mc_restart_event_t  restart;
    agxw_g17_mc_tvb_grow_event_t tvb;
    agxw_g17_mc_freelist_event_t freelist;
} agxw_g17_mc_event_record_t;

typedef struct agxw_g17_mc_tvb_grow_reply {
    uint32_t opcode;      /* 0x08 */
    uint32_t grew;
    uint32_t buffer_slot;
    int32_t  vm_slot;
    uint32_t counter;
    uint32_t subpipe;
    uint64_t halt_count;
    uint8_t  unk_20[0x20];
} AGXW_MC_PACKED agxw_g17_mc_tvb_grow_reply_t;

typedef struct agxw_g17_mc_sched_release {
    uint32_t opcode;      /* 0x13 on M5, 0x14 legacy */
    uint32_t unk_04;
    uint8_t  id[4];       /* scheduler page bytes at offsets 0x26, 0, 1, 4 */
    uint64_t page_va;     /* +0x0c */
    uint8_t  unk_14[0x2c];
} AGXW_MC_PACKED agxw_g17_mc_sched_release_t;

typedef struct agxw_g17_mc_freelist_release {
    uint32_t opcode;      /* 0x2e */
    uint64_t generation;  /* +0x04 */
    uint32_t buffer_slot; /* +0x0c */
    uint8_t  unk_10[0x30];
} AGXW_MC_PACKED agxw_g17_mc_freelist_release_t;

typedef struct agxw_g17_mc_context_kill {
    uint32_t opcode;      /* 0x29 */
    uint64_t page_va;     /* +0x04 */
    uint64_t cookie;      /* +0x0c */
    uint8_t  reserved[0x2c];
} AGXW_MC_PACKED agxw_g17_mc_context_kill_t;

typedef union agxw_g17_mc_ctrl_record {
    uint8_t                        bytes[0x40];
    uint32_t                       opcode;
    agxw_g17_mc_tvb_grow_reply_t   tvb_reply;
    agxw_g17_mc_sched_release_t    sched_release;
    agxw_g17_mc_freelist_release_t freelist_release;
    agxw_g17_mc_context_kill_t     context_kill;
} agxw_g17_mc_ctrl_record_t;

typedef struct agxw_g17_mc_pb_desc {
    uint64_t low_va;
    uint64_t high_va;
} AGXW_MC_PACKED agxw_g17_mc_pb_desc_t;

typedef struct agxw_g17_mc_pool_row_j813 {
    uint64_t words[AGXW_G17_MC_POOL_J813_ROW_WORDS];
} AGXW_MC_PACKED agxw_g17_mc_pool_row_j813_t;

#if defined(_MSC_VER)
#pragma pack(pop)
#endif

/* ---- Error Codes -------------------------------------------------------------- */

#define AGXW_G17_MC_OK                0
#define AGXW_G17_MC_ERR_ARG          (-1)
#define AGXW_G17_MC_ERR_EXHAUSTED    (-2)
#define AGXW_G17_MC_ERR_BUSY         (-3)
#define AGXW_G17_MC_ERR_QUARANTINED  (-4)
#define AGXW_G17_MC_ERR_RING_FULL    (-5)
#define AGXW_G17_MC_ERR_NOT_FOUND    (-6)
#define AGXW_G17_MC_ERR_MALFORMED    (-7)

/* ---- Dynamic Kernel VA Allocator (bitmap over 16 KiB pages) ------------------- */

#define AGXW_G17_MC_KVA_MAX_PAGES    16384u /* 256 MiB firmware high VA arena */

typedef struct agxw_g17_mc_kva_arena {
    uint64_t base_va;
    uint32_t total_pages;
    uint32_t used_pages;
    uint32_t hint_page;
    uint64_t bitmap[AGXW_G17_MC_KVA_MAX_PAGES / 64u];
} agxw_g17_mc_kva_arena_t;

/* ---- Per-Channel Depth-32 Rotating In-Flight Tracker -------------------------- */

typedef struct agxw_g17_mc_inflight_cmd {
    bool     active;
    uint64_t fence_id;      /* Windows WDDM / caller monotonic fence */
    uint64_t kick_ts;       /* 40-bit hardware kick timestamp */
    uint32_t stamp_value;   /* Expected value in stamps[0][qid] */
    uint32_t pb_scene;      /* Allocated PB scene (0 if compute) */
    uint32_t work_node;     /* Allocated WorkNode index (0..62) */
} agxw_g17_mc_inflight_cmd_t;

typedef struct agxw_g17_mc_hw_channel {
    bool                       allocated;
    uint8_t                    qid;
    uint8_t                    priority;
    agxw_g17_mc_dm_t           dm;
    uint64_t                   queue_va;
    uint64_t                   kick_ring_va;
    uint64_t                   desc_ring_va;
    uint64_t                   next_kick_ts;      /* starts at 1 */
    uint32_t                   next_stamp;        /* monotonic stamp increment */
    uint32_t                   completed_stamp;
    uint16_t                   items_producer;    /* item ring cursor */
    uint8_t                    ring_announced_mask; /* bit per priority class */
    uint32_t                   inflight_head;
    uint32_t                   inflight_tail;
    uint32_t                   inflight_count;
    agxw_g17_mc_inflight_cmd_t inflight[AGXW_G17_MC_CHANNEL_DEPTH];
} agxw_g17_mc_hw_channel_t;

/* ---- Per-Process Concurrent Logical Context ----------------------------------- */

typedef enum agxw_g17_mc_ctx_state {
    AGXW_G17_MC_CTX_FREE        = 0,
    AGXW_G17_MC_CTX_LIVE        = 1,
    AGXW_G17_MC_CTX_QUARANTINED = 2, /* fault isolated; other contexts keep running */
    AGXW_G17_MC_CTX_RETIRING    = 3  /* waiting for control_witnessed >= release_seq */
} agxw_g17_mc_ctx_state_t;

typedef struct agxw_g17_mc_context {
    agxw_g17_mc_ctx_state_t  state;
    uint32_t                 ctx_handle;    /* 1-based unique handle */
    uint64_t                 vm_id;         /* Windows process / VM identifier */
    uint64_t                 vm_root_pa;    /* Page table root physical address */
    uint32_t                 ttbat_slot;    /* Dedicated live TTBAT slot 5..62 */
    uint32_t                 qos_id;        /* Dedicated QoS lease 2..127 */
    uint32_t                 pb_id;         /* Dedicated TVB/PB slot 0..126 */
    uint32_t                 render_pool_id;/* Dedicated render USC pool 129..255 */
    uint32_t                 compute_pool_id;/* Compute USC pool qid+1 (0 if none) */
    uint64_t                 pool_generation;
    uint64_t                 kill_cookie;
    uint64_t                 release_seq;   /* control ring seq fencing reuse */

    /* Dynamic non-overlapping kernel VAs */
    uint64_t                 scheduler_va;
    uint64_t                 work_storage_va;
    uint64_t                 pb_graph_va;
    uint8_t                  sched_id_bytes[4]; /* offsets 0x26, 0, 1, 4 */

    /* Per-context 63 WorkNodes & 80 PB scenes bitmaps */
    uint64_t                 work_node_mask;
    uint64_t                 pb_scene_mask[2]; /* 80 bits */
    uint32_t                 pb_scene_cursor;
    uint8_t                  render_pass_seq;

    /* Hardware channels owned by this context */
    agxw_g17_mc_hw_channel_t ta;
    agxw_g17_mc_hw_channel_t frag;
    agxw_g17_mc_hw_channel_t compute;
    bool                     has_compute;
} agxw_g17_mc_context_t;

/* ---- Runtime Callbacks & Global State ----------------------------------------- */

typedef struct agxw_g17_mc_callbacks {
    void *ctx;
    /* Called when a TTBAT slot [5..62] is published or retracted. */
    int  (*ttbat_publish)(void *ctx, uint32_t slot, uint64_t root_pa);
    void (*ttbat_retract)(void *ctx, uint32_t slot);
    void (*tlbi_slot)(void *ctx, uint32_t slot);
    /* Called when a command completes on a context channel. */
    void (*on_complete)(void *ctx, uint32_t ctx_handle, uint64_t vm_id,
                        agxw_g17_mc_dm_t dm, uint64_t fence_id);
    /* Called when firmware requests async TVB parameter-buffer growth (event 6).
     * Return true if the backing buffer grew cleanly, false otherwise. */
    bool (*on_tvb_grow)(void *ctx, uint32_t ctx_handle, uint32_t pb_id,
                        const agxw_g17_mc_tvb_grow_event_t *req);
    /* Called when a context faults and is isolated (other contexts keep running). */
    void (*on_fault)(void *ctx, uint32_t ctx_handle, uint64_t vm_id,
                     uint8_t qid, uint32_t stamp);
    /* Called to ring primary EP 0x21 doorbell. */
    int  (*ring_doorbell)(void *ctx, uint64_t doorbell_word);
} agxw_g17_mc_callbacks_t;

typedef struct agxw_g17_mc_stats {
    uint64_t contexts_created;
    uint64_t contexts_retired;
    uint64_t contexts_quarantined;
    uint64_t render_submits;
    uint64_t compute_submits;
    uint64_t commands_completed;
    uint64_t stamp_events;
    uint64_t tvb_grow_requests;
    uint64_t tvb_grow_succeeded;
    uint64_t ctrl_records_sent;
    uint64_t power_assert_tally;
    uint32_t peak_live_contexts;
    uint32_t peak_inflight_commands;
} agxw_g17_mc_stats_t;

typedef struct agxw_g17_mc_runtime {
    agxw_g17_fw_caps_t       caps;
    agxw_g17_mc_callbacks_t  cb;
    agxw_g17_mc_kva_arena_t  kva;

    /* Firmware-shared live tables (pointed into mapped shared memory or test RAM) */
    agxw_g17_mc_qos_table_t      *qos_table;
    uint32_t                     *host_stamps;       /* 128 u32s on stamps[0] page */
    agxw_g17_mc_pb_desc_t        *pb_desc_table;     /* 127 entries */
    agxw_g17_mc_pool_row_j813_t  *pool_desc_table;   /* 256 entries */
    agxw_g17_mc_work_slot_t      *work_rings[AGXW_G17_MC_WORK_RINGS];
    uint32_t                      work_ring_prod[AGXW_G17_MC_WORK_RINGS];
    agxw_g17_mc_ctrl_record_t    *ctrl_ring;
    uint64_t                      ctrl_prod_seq;     /* monotonic control record seq */
    uint64_t                      ctrl_witnessed_seq;/* firmware-consumed control seq */

    /* Resource bitmaps */
    uint64_t ttbat_used_mask;               /* bits 5..62 */
    uint64_t qid_used_mask[2];              /* 128 bits */
    uint32_t render_qids_in_use;
    uint64_t qos_used_mask[2];              /* bits 2..127 */
    uint64_t pb_used_mask[2];               /* bits 0..126 */
    uint64_t render_pool_used_mask[2];      /* 127 bits representing slots 129..255 */

    /* Context table (58 simultaneous live/retiring slots) */
    uint32_t              next_ctx_handle;
    uint64_t              next_pool_gen;
    uint64_t              next_kill_cookie;
    uint32_t              live_context_count;
    uint32_t              total_inflight_commands;
    agxw_g17_mc_context_t contexts[AGXW_G17_MC_MAX_CONTEXTS];
    int32_t               qid_to_ctx_idx[AGXW_G17_MC_QID_COUNT]; /* -1 if unowned */
    int32_t               pb_to_ctx_idx[AGXW_G17_MC_PB_SLOTS];   /* -1 if unowned */

    agxw_g17_mc_stats_t   stats;
} agxw_g17_mc_runtime_t;

/* ---- Public API --------------------------------------------------------------- */

/* Detect firmware capabilities from RTKit/initdata root version & firmware build. */
agxw_g17_fw_caps_t agxw_g17_mc_detect_firmware(uint64_t initdata_root_ver,
                                               uint32_t rtkit_major,
                                               uint32_t rtkit_minor);

/* Initialize runtime over firmware shared tables & high KVA arena. */
int agxw_g17_mc_init(agxw_g17_mc_runtime_t *rt,
                     const agxw_g17_fw_caps_t *caps,
                     uint64_t kva_base,
                     uint32_t kva_pages,
                     const agxw_g17_mc_callbacks_t *cb);

/* Helper encoders matching Linux g17/fw/ bit-for-bit. */
void     agxw_g17_mc_scheduler_init(agxw_g17_mc_scheduler_page_t *page);
uint64_t agxw_g17_mc_kick_dep_encode(uint8_t qid, uint64_t kick_ts);
bool     agxw_g17_mc_kick_dep_decode(uint64_t word, uint8_t *qid_out, uint64_t *ts_out);
uint64_t agxw_g17_mc_kick_completion_value(uint64_t kick_ts, uint8_t pass_seq);
int      agxw_g17_mc_work_ring_index(uint8_t priority, agxw_g17_mc_dm_t dm);
uint64_t agxw_g17_mc_work_doorbell(uint8_t priority, agxw_g17_mc_dm_t dm);
uint64_t agxw_g17_mc_ctrl_doorbell(void);
bool     agxw_g17_mc_ctrl_asserts_gpu_power(agxw_g17_mc_ctrl_op_t op);

/* Dynamic KVA arena (16 KiB pages). */
int  agxw_g17_mc_kva_alloc(agxw_g17_mc_kva_arena_t *arena, uint32_t pages, uint64_t *va_out);
void agxw_g17_mc_kva_free(agxw_g17_mc_kva_arena_t *arena, uint64_t va, uint32_t pages);

/* Per-process context lifecycle (58 concurrent processes simultaneously). */
int agxw_g17_mc_context_create(agxw_g17_mc_runtime_t *rt,
                               uint64_t vm_id,
                               uint64_t vm_root_pa,
                               uint8_t priority,
                               bool with_compute,
                               uint32_t *ctx_handle_out);

/* Begin teardown: emits ContextKill + M5SchedulerStateRelease + FreeListRelease;
 * actual TTBAT/QID/QoS/PB/USC/KVA reclamation waits for control_witnessed(). */
int agxw_g17_mc_context_destroy(agxw_g17_mc_runtime_t *rt, uint32_t ctx_handle);

/* Advance firmware-witnessed control ring sequence and reclaim all ready contexts. */
uint32_t agxw_g17_mc_advance_control_witness(agxw_g17_mc_runtime_t *rt,
                                             uint64_t witnessed_seq);

/* Multi-slot TLBI helper: returns every live TTBAT slot referencing vm_id. */
uint32_t agxw_g17_mc_vm_active_slots(const agxw_g17_mc_runtime_t *rt,
                                     uint64_t vm_id,
                                     uint32_t *slots_out,
                                     uint32_t max_slots);

/* Concurrent render (TA + 3D linked via KickDependency) and compute submission. */
typedef struct agxw_g17_mc_render_submit_out {
    uint8_t  ta_qid;
    uint8_t  frag_qid;
    uint64_t ta_kick_ts;
    uint64_t frag_kick_ts;
    uint64_t ta_to_frag_dep_word; /* explicit KickDependency for Fragment -> TA */
    uint32_t ta_stamp;
    uint32_t frag_stamp;
    uint32_t pb_scene;
    uint32_t work_node;
    uint64_t doorbell_word;
} agxw_g17_mc_render_submit_out_t;

typedef struct agxw_g17_mc_compute_submit_out {
    uint8_t  compute_qid;
    uint64_t kick_ts;
    uint32_t stamp;
    uint32_t work_node;
    uint64_t doorbell_word;
} agxw_g17_mc_compute_submit_out_t;

int agxw_g17_mc_submit_render(agxw_g17_mc_runtime_t *rt,
                              uint32_t ctx_handle,
                              uint64_t fence_id,
                              agxw_g17_mc_render_submit_out_t *out);

int agxw_g17_mc_submit_compute(agxw_g17_mc_runtime_t *rt,
                               uint32_t ctx_handle,
                               uint64_t fence_id,
                               agxw_g17_mc_compute_submit_out_t *out);

/* Event ring processing (128-bit QID stamp masks, TvbGrow, ContextKilled, Faults). */
int agxw_g17_mc_process_event(agxw_g17_mc_runtime_t *rt,
                              const agxw_g17_mc_event_record_t *evt);

#ifdef __cplusplus
}
#endif

#endif /* AGXW_G17_MC_H_ */
