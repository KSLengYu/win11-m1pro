/* SPDX-License-Identifier: MIT */
#ifndef NTASI_APPLE_ANE_H13_CORE_H
#define NTASI_APPLE_ANE_H13_CORE_H

/*
 * Host-testable hardware contract for the Apple M1 Pro (T6000 / J316s) H13
 * Neural Engine (ane0).
 *
 * Provenance:
 *   aura/proxyclient/aura/fw/ane.py
 *     - ps_base_addr for "ane0": 0x028e08c000
 *     - PAGE_SIZE / TILE_SIZE: 0x4000 (16 KiB)
 *     - DART instance count: 3 (TTBR[0, 0] mirrored across instances 1 and 2)
 *     - IOVA range: [0x4000, 0xe0000000)
 *     - Static tunables: 12 (offset, value) writes
 *     - PMGR power-up: offsets 0x00..0x30 step 0x08 -> 0x0f (ascending)
 *     - PMGR power-down: offsets 0x30..0x00 step -0x08 -> 0x300 (descending)
 *     - FIFO: NID 0x40, COUNT 0x20, WIDTH 0x400
 *     - BARs: 32 slots (0 = immutable task, 1 = immutable kernel, 2 = reserved,
 *       3..31 = mutable tile/IO surfaces)
 *
 * Zero WDK / MMIO dependencies.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NTASI_ANE_H13_SOC_T6000        0x6000u
#define NTASI_ANE_H13_CHIP_FAMILY      13u
#define NTASI_ANE_H13_PS_BASE_T6000    UINT64_C(0x28e08c000)
#define NTASI_ANE_H13_DART_COUNT       3u
#define NTASI_ANE_H13_PAGE_SIZE        UINT64_C(0x4000)
#define NTASI_ANE_H13_TILE_SIZE        UINT64_C(0x4000)
#define NTASI_ANE_H13_IOVA_MIN         UINT64_C(0x4000)
#define NTASI_ANE_H13_IOVA_MAX         UINT64_C(0xe0000000)
#define NTASI_ANE_H13_DART_SID_COUNT   16u
#define NTASI_ANE_H13_DART_ALL_SIDS    0xffffu
#define NTASI_ANE_H13_WS_WINDOW_BASE   UINT64_C(0x7e000000)
#define NTASI_ANE_H13_WS_WINDOW_SIZE   UINT64_C(0x02000000)
#define NTASI_ANE_H13_WS_IOVA_BASE     UINT64_C(0x7f100000)
#define NTASI_ANE_H13_WS_BACKING_PAGES 64u

#define NTASI_ANE_H13_FIFO_NID         0x40u
#define NTASI_ANE_H13_FIFO_COUNT       0x20u
#define NTASI_ANE_H13_FIFO_WIDTH       0x400u
#define NTASI_ANE_H13_BAR_COUNT        32u
#define NTASI_ANE_H13_MAX_QID          8u

#define NTASI_ANE_H13_TUNABLE_COUNT    12u
#define NTASI_ANE_H13_PMGR_STEP_COUNT  7u
#define NTASI_ANE_H13_PMGR_PS_ON       UINT32_C(0x0f)
#define NTASI_ANE_H13_PMGR_PS_OFF      UINT32_C(0x300)

struct ntasi_ane_h13_tunable {
    uint32_t offset;
    uint32_t value;
};

struct ntasi_ane_h13_request {
    uint32_t td_size;
    uint32_t td_count;
    uint32_t qid;
    uint32_t nid;
    uint64_t fifo_iova;
    uint64_t bar[NTASI_ANE_H13_BAR_COUNT];
    uint64_t bar_size[NTASI_ANE_H13_BAR_COUNT];
};

extern const struct ntasi_ane_h13_tunable
    ntasi_ane_h13_static_tunables[NTASI_ANE_H13_TUNABLE_COUNT];

extern const uint32_t
    ntasi_ane_h13_pmgr_offsets[NTASI_ANE_H13_PMGR_STEP_COUNT];

/* Align size up to 16 KiB ANE page boundary; returns 0 on overflow. */
uint64_t ntasi_ane_h13_round_up_page(uint64_t size);

/* True when [iova, iova+size) is non-empty, 16 KiB aligned, no wrap, and inside [0x4000, 0xe0000000). */
bool ntasi_ane_h13_iova_valid(uint64_t iova, uint64_t size);

/* Validate an H13 engine request (task/kernel BARs, reserved BAR 2, mutable BARs 3..31, queue ID). */
bool ntasi_ane_h13_request_validate(const struct ntasi_ane_h13_request *req);

/* True when all three DART instances share the same non-zero TTBR0 entry. */
bool ntasi_ane_h13_dart_ttbr_mirror_valid(const uint64_t ttbr0[NTASI_ANE_H13_DART_COUNT]);

/* Compute the FIFO pool allocation size (two FIFO_WIDTH slots rounded to 16 KiB). */
uint64_t ntasi_ane_h13_fifo_pool_size(void);

/* Update the 8-bit NID field in TD header word 0 (matching aura/fw/ane.py set_nid). */
uint32_t ntasi_ane_h13_td_set_nid(uint32_t hdr0, uint32_t nid);

/* TaskQueue priority register value for qid 0..7 (0 if out of range). */
uint32_t ntasi_ane_h13_tq_prty(uint32_t qid);

/* TaskQueue REQ_SIZE1 register encoding from TD byte size (aura/hw/ane.py:139). */
uint32_t ntasi_ane_h13_tq_req_size1(uint32_t td_size);

/* TaskQueue REQ_NID1 register encoding from NID (aura/hw/ane.py:141). */
uint32_t ntasi_ane_h13_tq_req_nid1(uint32_t nid);

/* TaskManager REQ_PUSH register encoding for qid 0..7 (aura/hw/ane.py:152). */
uint32_t ntasi_ane_h13_tm_req_push(uint32_t qid);

/* Extract committed NID from TM COMMIT_INFO register (aura/hw/ane.py:171). */
uint32_t ntasi_ane_h13_committed_nid(uint32_t commit_info);

#endif /* NTASI_APPLE_ANE_H13_CORE_H */
