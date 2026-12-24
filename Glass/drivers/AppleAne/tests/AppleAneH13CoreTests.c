/* SPDX-License-Identifier: MIT */
#include "../AppleAneH13Core.h"
#include "../../../common/adt/AppleAdtCore.h"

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
    check(NTASI_ANE_H13_DART_SID_COUNT == 16u, "16 DART SIDs");
    check(NTASI_ANE_H13_DART_ALL_SIDS == 0xffffu, "all 16 DART SIDs mask");
    check(NTASI_ANE_H13_WS_WINDOW_BASE == UINT64_C(0x7e000000), "workspace window base");
    check((NTASI_ANE_H13_WS_IOVA_BASE >> 25) == 0x3fu, "workspace maps root slot 0x3f");
    check(NTASI_ANE_H13_WS_IOVA_BASE >= NTASI_ANE_H13_WS_WINDOW_BASE &&
              NTASI_ANE_H13_WS_IOVA_BASE +
                      (uint64_t)NTASI_ANE_H13_WS_BACKING_PAGES * NTASI_ANE_H13_PAGE_SIZE <=
                  NTASI_ANE_H13_WS_WINDOW_BASE + NTASI_ANE_H13_WS_WINDOW_SIZE,
          "workspace backing lies inside root[0x3f] window");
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

static void adt_put_u32(uint8_t *buf, size_t *pos, uint32_t v)
{
    buf[*pos + 0u] = (uint8_t)v;
    buf[*pos + 1u] = (uint8_t)(v >> 8);
    buf[*pos + 2u] = (uint8_t)(v >> 16);
    buf[*pos + 3u] = (uint8_t)(v >> 24);
    *pos += 4u;
}

static void adt_put_prop(uint8_t *buf, size_t *pos, const char *name,
                         const void *val, uint32_t len)
{
    uint32_t aligned = (len + 3u) & ~3u;
    memset(buf + *pos, 0, 36u + aligned);
    strncpy((char *)(buf + *pos), name, 32u);
    *pos += 32u;
    adt_put_u32(buf, pos, len);
    if (len > 0u)
        memcpy(buf + *pos, val, len);
    *pos += aligned;
}

static void test_adt_query_ane_h13(void)
{
    uint8_t buf[2048];
    size_t pos = 0u;
    uint32_t chip = 0x6000u;
    uint32_t ane_type = 0x110u;
    uint32_t gates_ane[1] = { 10u };
    uint32_t gates_dart[1] = { 11u };
    uint64_t ranges[3] = { 0x6c000000ULL, 0x26c000000ULL, 0x24000000ULL };
    uint64_t ane_reg[2] = { 0x6c000000ULL, 0x2000000ULL };
    uint64_t dart_reg[6] = {
        0x6e000000ULL, 0x4000ULL,
        0x6e010000ULL, 0x4000ULL,
        0x6e020000ULL, 0x4000ULL,
    };
    uint64_t pmgr_reg[2] = { 0x8e000000ULL, 0x100000ULL };
    uint32_t ps_regs[3] = { 0u, 0x80000u, 0x1000u };
    uint8_t devs[3u * APPLE_ADT_PMGR_DEVICE_SIZE];
    APPLE_ADT_ANE_H13_TOPOLOGY topo;

    memset(buf, 0, sizeof(buf));
    memset(devs, 0, sizeof(devs));

    /* Dev 0: id1=9 (parent), addr_offset=2 -> +0x10 */
    devs[0u * 48u + 0x03u] = 9u;
    devs[0u * 48u + 0x0au] = 2u;
    /* Dev 1: id1=10 (ane0), parent=9, addr_offset=4 -> +0x20 */
    devs[1u * 48u + 0x03u] = 10u;
    devs[1u * 48u + 0x04u] = 9u;
    devs[1u * 48u + 0x0au] = 4u;
    /* Dev 2: id1=11 (dart-ane0), parent=9, addr_offset=6 -> +0x30 */
    devs[2u * 48u + 0x03u] = 11u;
    devs[2u * 48u + 0x04u] = 9u;
    devs[2u * 48u + 0x0au] = 6u;

    /* root: device-tree (1 prop, 2 children: chosen, arm-io) */
    adt_put_u32(buf, &pos, 1u);
    adt_put_u32(buf, &pos, 2u);
    adt_put_prop(buf, &pos, "name", "device-tree", 12u);

    /* /chosen */
    adt_put_u32(buf, &pos, 2u);
    adt_put_u32(buf, &pos, 0u);
    adt_put_prop(buf, &pos, "name", "chosen", 7u);
    adt_put_prop(buf, &pos, "chip-id", &chip, sizeof(chip));

    /* /arm-io (3 children: pmgr, ane0, dart-ane0) */
    adt_put_u32(buf, &pos, 2u);
    adt_put_u32(buf, &pos, 3u);
    adt_put_prop(buf, &pos, "name", "arm-io", 7u);
    adt_put_prop(buf, &pos, "ranges", ranges, sizeof(ranges));

    /* /arm-io/pmgr */
    adt_put_u32(buf, &pos, 4u);
    adt_put_u32(buf, &pos, 0u);
    adt_put_prop(buf, &pos, "name", "pmgr", 5u);
    adt_put_prop(buf, &pos, "reg", pmgr_reg, sizeof(pmgr_reg));
    adt_put_prop(buf, &pos, "ps-regs", ps_regs, sizeof(ps_regs));
    adt_put_prop(buf, &pos, "devices", devs, sizeof(devs));

    /* /arm-io/ane0 */
    adt_put_u32(buf, &pos, 4u);
    adt_put_u32(buf, &pos, 0u);
    adt_put_prop(buf, &pos, "name", "ane0", 5u);
    adt_put_prop(buf, &pos, "reg", ane_reg, sizeof(ane_reg));
    adt_put_prop(buf, &pos, "ane-type", &ane_type, sizeof(ane_type));
    adt_put_prop(buf, &pos, "clock-gates", gates_ane, sizeof(gates_ane));

    /* /arm-io/dart-ane0 */
    adt_put_u32(buf, &pos, 4u);
    adt_put_u32(buf, &pos, 0u);
    adt_put_prop(buf, &pos, "name", "dart-ane0", 10u);
    adt_put_prop(buf, &pos, "compatible", "dart,t6000", 11u);
    adt_put_prop(buf, &pos, "reg", dart_reg, sizeof(dart_reg));
    adt_put_prop(buf, &pos, "clock-gates", gates_dart, sizeof(gates_dart));

    check(AppleAdtQueryAneH13(buf, (uint32_t)pos, &topo) == 1, "synthetic T6000 ADT parses");
    check(topo.ChipId == 0x6000u, "ADT chip-id");
    check(topo.AneType == 0x110u, "ADT ane-type");
    check(topo.EnginePa == UINT64_C(0x26c000000), "translated ane0 PA");
    check(topo.DartCount == 3u && topo.DartIsT6000 == 1u, "3x dart,t6000");
    check(topo.DartPa[2] == UINT64_C(0x26e020000), "translated dart2 PA");
    check(topo.PmgrPowerCount == 3u, "deduped parent+2 children");
    check(topo.PmgrPowerAddrs[0] == UINT64_C(0x28e080010), "parent before child");
    check(topo.PmgrPowerAddrs[1] == UINT64_C(0x28e080020), "ane0 gate second");
    check(topo.PmgrPowerAddrs[2] == UINT64_C(0x28e080030), "dart-ane0 gate third");
}

static void test_tq_tm_helpers(void)
{
    check(ntasi_ane_h13_tq_prty(0u) == 1u, "qid 0 prty");
    check(ntasi_ane_h13_tq_prty(4u) == 5u, "qid 4 prty");
    check(ntasi_ane_h13_tq_prty(6u) == 0x1eu, "qid 6 prty");
    check(ntasi_ane_h13_tq_prty(7u) == 0x1fu, "qid 7 prty");
    check(ntasi_ane_h13_tq_prty(8u) == 0u, "qid 8 out of range prty");

    check(ntasi_ane_h13_tq_req_size1(0x274u) == 0x009c0000u, "req_size1 for 0x274");
    check(ntasi_ane_h13_tq_req_size1(0x400u) == 0x00ff0000u, "req_size1 for 0x400");
    check(ntasi_ane_h13_tq_req_nid1(0x40u) == 0x4001u, "req_nid1 for 0x40");
    check(ntasi_ane_h13_tq_req_nid1(0x140u) == 0x4001u, "req_nid1 masks to 8 bits");
    check(ntasi_ane_h13_tm_req_push(4u) == 0x405u, "tm_req_push for qid 4");
    check(ntasi_ane_h13_tm_req_push(7u) == 0x71fu, "tm_req_push for qid 7");
    check(ntasi_ane_h13_tm_req_push(8u) == 0u, "tm_req_push out of range");
    check(ntasi_ane_h13_committed_nid(0x00401234u) == 0x40u, "committed_nid extracts [23:16]");
    check(ntasi_ane_h13_committed_nid(0xff600000u) == 0x60u, "committed_nid masks top byte");
}

int main(void)
{
    test_constants_and_tables();
    test_alignment_and_iova();
    test_request_and_dart_validation();
    test_adt_query_ane_h13();
    test_tq_tm_helpers();
    printf("AppleAneH13Core: T6000 H13 ANE contract passed\n");
    return 0;
}
