/* SPDX-License-Identifier: MIT */
#include "../AppleAneH13Core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(int cond, const char *what)
{
    if (!cond) {
        printf("apple-ane-h13: FAIL: %s\n", what);
        exit(1);
    }
}

static void test_constants_and_tables(void)
{
    uint32_t i;

    check(NTASI_ANE_H13_SOC_T6000 == 0x6000u, "T6000 SoC ID");
    check(NTASI_ANE_H13_CHIP_FAMILY == 13u, "H13 family");
    check(NTASI_ANE_H13_PS_BASE_T6000 == UINT64_C(0x28e08c000), "ane0 ps_base");
    check(NTASI_ANE_H13_DART_COUNT == 3u, "3 DART instances");
    check(NTASI_ANE_H13_TUNABLE_COUNT == 12u, "12 static tunables");
    check(NTASI_ANE_H13_PMGR_STEP_COUNT == 7u, "7 PMGR offsets");
    check(NTASI_ANE_H13_PMGR_PS_ON == 0x0fu, "PMGR active value");
    check(NTASI_ANE_H13_PMGR_PS_OFF == 0x300u, "PMGR off value");

    check(ntasi_ane_h13_static_tunables[0].offset == 0x000u &&
              ntasi_ane_h13_static_tunables[0].value == 0x10u,
          "first tunable matches aura/fw/ane.py");
    check(ntasi_ane_h13_static_tunables[11].offset == 0x430u &&
              ntasi_ane_h13_static_tunables[11].value == 0x1100u,
          "last tunable matches aura/fw/ane.py");

    for (i = 0u; i < NTASI_ANE_H13_PMGR_STEP_COUNT; i++) {
        check(ntasi_ane_h13_pmgr_offsets[i] == i * 0x08u,
              "PMGR offsets step by 0x08 from 0x00 to 0x30");
    }
}

static void test_alignment_and_iova(void)
{
    check(ntasi_ane_h13_round_up_page(0u) == 0u, "round 0");
    check(ntasi_ane_h13_round_up_page(1u) == 0x4000u, "round 1");
    check(ntasi_ane_h13_round_up_page(0x4000u) == 0x4000u, "round exact page");
    check(ntasi_ane_h13_round_up_page(0x4001u) == 0x8000u, "round page+1");
    check(ntasi_ane_h13_round_up_page(UINT64_MAX) == 0u, "round overflow returns 0");

    check(ntasi_ane_h13_iova_valid(0x4000u, 0x4000u), "valid base IOVA");
    check(ntasi_ane_h13_iova_valid(0xdfffc000u, 0x4000u), "valid top IOVA");
    check(!ntasi_ane_h13_iova_valid(0x0u, 0x4000u), "reject below IOVA_MIN");
    check(!ntasi_ane_h13_iova_valid(0x5000u, 0x4000u), "reject unaligned IOVA");
    check(!ntasi_ane_h13_iova_valid(0x4000u, 0x1000u), "reject unaligned size");
    check(!ntasi_ane_h13_iova_valid(0x4000u, 0u), "reject zero size");
    check(!ntasi_ane_h13_iova_valid(0xdfffc000u, 0x8000u), "reject past IOVA_MAX");
    check(!ntasi_ane_h13_iova_valid(UINT64_C(0xffffffffffffc000), 0x8000u),
          "reject wrap-around");
    check(ntasi_ane_h13_fifo_pool_size() == 0x4000u, "FIFO pool rounds to 16 KiB");
}

static void test_request_and_dart_validation(void)
{
    struct ntasi_ane_h13_request req;
    uint64_t ttbr_ok[3] = { 0x10001234001ULL, 0x10001234001ULL, 0x10001234001ULL };
    uint64_t ttbr_bad[3] = { 0x10001234001ULL, 0x10001234001ULL, 0ULL };
    uint64_t ttbr_zero[3] = { 0ULL, 0ULL, 0ULL };

    memset(&req, 0, sizeof(req));
    req.td_size = 0x274u;
    req.td_count = 1u;
    req.qid = 4u;
    req.nid = NTASI_ANE_H13_FIFO_NID;
    req.fifo_iova = 0x10000u;
    req.bar[0] = 0x4000u;
    req.bar_size[0] = 0x4000u;
    req.bar[1] = 0x8000u;
    req.bar_size[1] = 0x4000u;
    req.bar[4] = 0x20000u;
    req.bar_size[4] = 0x8000u;
    check(ntasi_ane_h13_request_validate(&req), "valid request passes");

    /* NULL and degenerate fields */
    check(!ntasi_ane_h13_request_validate(NULL), "reject NULL request");
    req.bar[2] = 0x30000u;
    req.bar_size[2] = 0x4000u;
    check(!ntasi_ane_h13_request_validate(&req), "reject reserved BAR 2");
    req.bar[2] = 0u;
    req.bar_size[2] = 0u;

    req.qid = NTASI_ANE_H13_MAX_QID;
    check(!ntasi_ane_h13_request_validate(&req), "reject out-of-range qid");
    req.qid = 4u;

    req.bar[0] = 0u;
    check(!ntasi_ane_h13_request_validate(&req), "reject missing task BAR 0");
    req.bar[0] = 0x4000u;

    req.bar[5] = 0x5000u;
    req.bar_size[5] = 0x4000u;
    check(!ntasi_ane_h13_request_validate(&req), "reject unaligned mutable BAR");
    req.bar[5] = 0u;
    req.bar_size[5] = 0u;

    /* DART TTBR mirror check */
    check(ntasi_ane_h13_dart_ttbr_mirror_valid(ttbr_ok), "mirrored TTBR valid");
    check(!ntasi_ane_h13_dart_ttbr_mirror_valid(ttbr_bad), "unmirrored TTBR2 rejected");
    check(!ntasi_ane_h13_dart_ttbr_mirror_valid(ttbr_zero), "zero TTBR rejected");
    check(!ntasi_ane_h13_dart_ttbr_mirror_valid(NULL), "NULL TTBR rejected");

    /* TD NID header field encoding (aura/fw/ane.py set_nid) */
    check(ntasi_ane_h13_td_set_nid(0x01ff0055u, 0x40u) == 0x01400055u,
          "set_nid replaces bits [23:16]");
    check(ntasi_ane_h13_td_set_nid(0x0f00ffffu, 0x60u) == 0x0f60ffffu,
          "set_nid preserves other bits");
}

int main(void)
{
    test_constants_and_tables();
    test_alignment_and_iova();
    test_request_and_dart_validation();
    printf("AppleAneH13Core: T6000 H13 ANE contract passed\n");
    return 0;
}
