/* SPDX-License-Identifier: MIT */
#include "AppleAneH13Core.h"

#include <stddef.h>

/* Exact 12-entry static tunable table from aura/proxyclient/aura/fw/ane.py:57-62. */
const struct ntasi_ane_h13_tunable
    ntasi_ane_h13_static_tunables[NTASI_ANE_H13_TUNABLE_COUNT] = {
        { 0x000u, 0x00000010u },
        { 0x038u, 0x00050020u },
        { 0x03cu, 0x000a0030u },
        { 0x400u, 0x40010001u },
        { 0x600u, 0x01ffffffu },
        { 0x738u, 0x00200020u },
        { 0x798u, 0x00100030u },
        { 0x7f8u, 0x0100000au },
        { 0x900u, 0x00000101u },
        { 0x410u, 0x00001100u },
        { 0x420u, 0x00001100u },
        { 0x430u, 0x00001100u },
};

/* PMGR sub-domain offsets relative to 0x28e08c000 (aura/fw/ane.py:70,75). */
const uint32_t ntasi_ane_h13_pmgr_offsets[NTASI_ANE_H13_PMGR_STEP_COUNT] = {
    0x00u, 0x08u, 0x10u, 0x18u, 0x20u, 0x28u, 0x30u,
};

uint64_t ntasi_ane_h13_round_up_page(uint64_t size)
{
    const uint64_t mask = NTASI_ANE_H13_PAGE_SIZE - 1u;

    if (size > UINT64_MAX - mask)
        return 0u;
    return (size + mask) & ~mask;
}

bool ntasi_ane_h13_iova_valid(uint64_t iova, uint64_t size)
{
    uint64_t end;

    if (size == 0u)
        return false;
    if ((iova & (NTASI_ANE_H13_PAGE_SIZE - 1u)) != 0u)
        return false;
    if ((size & (NTASI_ANE_H13_PAGE_SIZE - 1u)) != 0u)
        return false;
    if (iova < NTASI_ANE_H13_IOVA_MIN)
        return false;
    end = iova + size;
    if (end < iova || end > NTASI_ANE_H13_IOVA_MAX)
        return false;
    return true;
}

bool ntasi_ane_h13_request_validate(const struct ntasi_ane_h13_request *req)
{
    uint32_t i;

    if (req == NULL)
        return false;
    if (req->td_size == 0u || req->td_count == 0u)
        return false;
    if (req->qid >= NTASI_ANE_H13_MAX_QID)
        return false;
    if (!ntasi_ane_h13_iova_valid(req->bar[0], req->bar_size[0]))
        return false;
    if (!ntasi_ane_h13_iova_valid(req->bar[1], req->bar_size[1]))
        return false;
    /* BAR 2 is reserved on H13 (aura/fw/ane.py:160 skips bdx < 3 for mutable tiles). */
    if (req->bar[2] != 0u || req->bar_size[2] != 0u)
        return false;
    if (req->fifo_iova != 0u &&
        !ntasi_ane_h13_iova_valid(req->fifo_iova, ntasi_ane_h13_fifo_pool_size())) {
        return false;
    }
    for (i = 3u; i < NTASI_ANE_H13_BAR_COUNT; i++) {
        if (req->bar[i] != 0u || req->bar_size[i] != 0u) {
            if (!ntasi_ane_h13_iova_valid(req->bar[i], req->bar_size[i]))
                return false;
        }
    }
    return true;
}

bool ntasi_ane_h13_dart_ttbr_mirror_valid(const uint64_t ttbr0[NTASI_ANE_H13_DART_COUNT])
{
    if (ttbr0 == NULL || ttbr0[0] == 0u)
        return false;
    return ttbr0[1] == ttbr0[0] && ttbr0[2] == ttbr0[0];
}

uint64_t ntasi_ane_h13_fifo_pool_size(void)
{
    return ntasi_ane_h13_round_up_page((uint64_t)NTASI_ANE_H13_FIFO_WIDTH * 2u);
}

uint32_t ntasi_ane_h13_td_set_nid(uint32_t hdr0, uint32_t nid)
{
    return (hdr0 & UINT32_C(0x0f00ffff)) | ((nid & 0xffu) << 16);
}

uint32_t ntasi_ane_h13_tq_prty(uint32_t qid)
{
    static const uint32_t k_prty[NTASI_ANE_H13_MAX_QID] = {
        1u, 2u, 3u, 4u, 5u, 6u, 0x1eu, 0x1fu
    };

    if (qid >= NTASI_ANE_H13_MAX_QID)
        return 0u;
    return k_prty[qid];
}

uint32_t ntasi_ane_h13_tq_req_size1(uint32_t td_size)
{
    return ((td_size << 14) + UINT32_C(0x01ff0000)) & UINT32_C(0x01ff0000);
}

uint32_t ntasi_ane_h13_tq_req_nid1(uint32_t nid)
{
    return ((nid & 0xffu) << 8) | 1u;
}

uint32_t ntasi_ane_h13_tm_req_push(uint32_t qid)
{
    if (qid >= NTASI_ANE_H13_MAX_QID)
        return 0u;
    return ntasi_ane_h13_tq_prty(qid) | ((qid & 7u) << 8);
}

uint32_t ntasi_ane_h13_committed_nid(uint32_t commit_info)
{
    return (commit_info >> 16) & 0xffu;
}
