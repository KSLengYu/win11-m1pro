/* SPDX-License-Identifier: MIT */
/*
 * Offline replay of the WDK-free pieces the G17 render start adds
 * (FAILURE-MODEL.md):
 * - the root-index setter (S3);
 * - the J813 private range and the profile validators (M4, and items 1-2 of
 *   the test client's list);
 * - the TTBAT context picker (P1);
 * - the aperture-only plan (M2/S6);
 * - the boot core's replace/clear primitive under the handoff lock
 *   (P2/P3/P5/P6);
 * - the DDI journal ring (D1/D2);
 * - the A9 stall probe's timing, as the km service pass drives it.
 * It writes journal.bin and journal-a9.bin for decode-ddi-journal.py.
 *
 * The km glue (AppleAgxWddmUnifiedRender.c and the DDI hooks) is only verified
 * by the WDK build; nothing here runs it.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#include "agxw_contract.h"
#include "agxw_agx3_boot.h"
#include "agxw_memory.h"
#include "agxw_paging.h"
#include "agxw_profile.h"
#include "agxw_vm.h"

static int checks, failures;
#define check(cond, ...)                                                                 \
    do                                                                                   \
    {                                                                                    \
        int ok_ = (cond) ? 1 : 0; /* evaluated once: conditions have side effects */    \
        checks++;                                                                        \
        printf(ok_ ? "ok   " : "FAIL ");                                                 \
        if (!ok_)                                                                        \
            failures++;                                                                  \
        printf(__VA_ARGS__);                                                             \
        printf("\n");                                                                    \
    } while (0)

/* ---- A fake boot session: only what the TTBAT primitives touch ---- */
static uint8_t handoff[0x4000], ttbs[0x4000];
static unsigned tlbis, barriers;
static void fake_barrier(void *c)
{
    (void)c;
    barriers++;
}
static void fake_tlbi(void *c)
{
    (void)c;
    tlbis++;
}
static uint64_t ld(const uint8_t *p, size_t off)
{
    uint64_t v;
    memcpy(&v, p + off, 8);
    return v;
}
static struct agxw_g17_boot boot; /* large: static */
/* Stage B (waits design 1j): the handoff spin is measured on ops.counter; each
 * read costs 20 ns of model time, so a held lock expires at 20 ms. */
static uint64_t counter_ps;
static uint64_t fake_counter(void *c)
{
    (void)c;
    counter_ps += 20000u;
    return counter_ps * 24u / 1000000u;
}

static void boot_reset(void)
{
    memset(&boot, 0, sizeof(boot));
    memset(handoff, 0, sizeof(handoff));
    memset(ttbs, 0, sizeof(ttbs));
    boot.ops.barrier = fake_barrier;
    boot.ops.tlbi_all = fake_tlbi;
    boot.ops.counter = fake_counter;
    counter_ps = 0;
    boot.config.regions[AGXW_G17_REGION_HANDOFF].cpu = handoff;
    boot.config.regions[AGXW_G17_REGION_HANDOFF].size = sizeof(handoff);
    boot.config.regions[AGXW_G17_REGION_TTBS].cpu = ttbs;
    boot.config.regions[AGXW_G17_REGION_TTBS].size = sizeof(ttbs);
    boot.running = 1;
    /* The admit sets the wait rate (COUNTER-RATE-FAILURES.md); this model builds a
     * running boot without one, at its fake counter's 24 ticks per microsecond. */
    boot.ticks_per_us = 24u;
    tlbis = barriers = 0;
}

static uint64_t ttb(uint64_t root, uint32_t ctx)
{
    return root | 1u | ((uint64_t)ctx << 48);
}

static void test_root_bits(void)
{
    const struct agxw_hardware_profile *g14 = agxw_profile_lookup(AGXW_PROFILE_G14);
    const struct agxw_hardware_profile *j813 = agxw_profile_lookup(AGXW_PROFILE_J813);
    uint32_t dst = 0, out = 0;

    check(agxw_paging_root_index_bits() == 3 && agxw_page_table_entry_count(2) == 8,
          "S3: the default root decodes 8 entries (G14 unchanged)");
    check(agxw_profile_root_index_bits(g14) == 3 && agxw_profile_root_index_bits(j813) == 6 &&
              agxw_profile_root_index_bits(NULL) == 0,
          "S3: profile root bits G14=3, J813=6 (AgxwProfileLevelDesc's l0_bit-36); invalid=0");
    check(agxw_update_page_table_span(2, 0, 64, AGXW_PTE_GROUP_NATIVE_16K, 0, &dst, &out) != 0,
          "S3: a 64-entry root update is refused at the G14 default");
    check(agxw_paging_set_root_index_bits(agxw_profile_root_index_bits(j813)) == 0 &&
              agxw_page_table_entry_count(2) == 64,
          "S3: the J813 setter makes the root 64 entries");
    check(agxw_update_page_table_span(2, 0, 64, AGXW_PTE_GROUP_NATIVE_16K, 0, &dst, &out) == 0 &&
              dst == 0 && out == 64,
          "S3: a full 64-entry root update spans 64 hardware entries");
    check(agxw_update_page_table_span(2, 1, 64, AGXW_PTE_GROUP_NATIVE_16K, 0, &dst, &out) != 0,
          "S3: an update past entry 63 is refused");
    check(agxw_page_table_entry_count(0) == 2048 && agxw_page_table_entry_count(1) == 2048,
          "S3: the setter leaves the two lower levels alone");
    check(agxw_paging_set_root_index_bits(0) != 0 && agxw_paging_set_root_index_bits(12) != 0 &&
              agxw_page_table_entry_count(2) == 64,
          "S3: out-of-range root bits refused, value unchanged");
    check(agxw_paging_set_root_index_bits(3) == 0 && agxw_page_table_entry_count(2) == 8,
          "S3: restoring the default restores 8 entries");
}

static int vm_calls;
static int32_t vm_backend(void *c, uint32_t id, const struct agxw_vm_description *d)
{
    (void)c;
    (void)id;
    (void)d;
    vm_calls++;
    return 0;
}

static void test_profile(void)
{
    const struct agxw_hardware_profile *g14 = agxw_profile_lookup(AGXW_PROFILE_G14);
    const struct agxw_hardware_profile *j = agxw_profile_lookup(AGXW_PROFILE_J813);
    struct agxw_vm_description d;
    struct agxw_vm_table table;
    struct agxw_vm_backend backend = {(void *)1, vm_backend, vm_backend};
    uint32_t id = 0;
    int32_t bs = 0;
    const uint64_t page = 0x4000;

    check(j->private_start == UINT64_C(0x1000400000) && j->private_end == UINT64_C(0x1800000000),
          "M4: the J813 driver range is [0x10_0040_0000, 0x18_0000_0000)");
    check(agxw_profile_user_range(j, UINT64_C(0x1000018000), page),
          "M4: the M5 VDM page 0x10_0001_8000 is user address space");
    check(agxw_profile_user_range(j, UINT64_C(0x1000400000) - page, page),
          "M4: the last page below the driver range is user");
    check(!agxw_profile_user_range(j, UINT64_C(0x1000400000), page) &&
              !agxw_profile_user_range(j, UINT64_C(0x1000400000) - page, 2 * page) &&
              !agxw_profile_user_range(j, UINT64_C(0x17ffffc000), page),
          "M4: the driver range, and anything straddling it, is refused");
    check(agxw_profile_user_range(j, UINT64_C(0x1800000000), page) &&
              agxw_profile_user_range(j, UINT64_C(0x10000000000), UINT64_C(1) << 32),
          "M4: above the driver range, and the whole USC window, is user");
    check(j->user_start == UINT64_C(0x4000) && j->user_end == (UINT64_C(1) << 42) - 0x8000 &&
              j->driver_base == UINT64_C(0x1000000000),
          "VA1: the J813 user window is Linux's [0x4000, 2^42 - 0x8000); DRIVER_BASE 0x10_0000_0000");
    check(agxw_profile_user_range(j, UINT64_C(0x100000000), UINT64_C(0x20000)) &&
              agxw_profile_user_range(j, UINT64_C(0x4000), page) &&
              agxw_profile_user_range(j, UINT64_C(0xffc000), page),
          "VA1: Honeykrisp's zero/scratch pages at 4 GiB, and vm_start's page, are user");
    check(!agxw_profile_user_range(j, 0, page) && !agxw_profile_user_range(j, 0, 2 * page) &&
              !agxw_profile_user_range(j, (UINT64_C(1) << 42) - 0x8000, page),
          "M4: below user_start, and the final reserved pages, are refused");
    check(agxw_profile_user_range(g14, 0x4000, page) &&
              !agxw_profile_user_range(g14, AGXW_VM_KERNEL_CARVEOUT_BASE, page) &&
              !agxw_profile_user_range(g14, UINT64_C(0x10000000000), page),
          "G14 user admission unchanged (carveout and >39-bit refused)");
    check(agxw_vm_description_init_profile(&d, j) == 0 &&
              d.kernel_start == UINT64_C(0x1000400000) && d.kernel_end == UINT64_C(0x1800000000),
          "M4: the VM description follows the profile");
    agxw_vm_table_init(&table);
    vm_calls = 0;
    check(agxw_vm_create_profile(j, &table, &backend, &d, &id, &bs) == 0 && id == 1 &&
              vm_calls == 1,
          "M4: CreateDevice's J813 VM is admitted with the new range");
    d.kernel_start = UINT64_C(0x1000000000);
    vm_calls = 0;
    check(agxw_vm_create_profile(j, &table, &backend, &d, &id, &bs) != 0 && vm_calls == 0,
          "M4: the old range is refused before the backend");
}

static void test_context_private(void)
{
    const struct agxw_hardware_profile *g14 = agxw_profile_lookup(AGXW_PROFILE_G14);
    const struct agxw_hardware_profile *j = agxw_profile_lookup(AGXW_PROFILE_J813);
    struct agxw_context_private c;

    memset(&c, 0, sizeof(c));
    c.version = AGXW_CONTEXT_PRIVATE_VERSION;
    c.struct_size = sizeof(c);
    c.priority = AGXW_PRIORITY_MEDIUM;
    c.usc_exec_base = UINT64_C(0x10000000000);
    check(agxw_profile_context_private_validate(j, &c, sizeof(c)) == 0,
          "client 1: the client's context private data (MEDIUM, USC 0x100_0000_0000) passes on J813");
    check(agxw_context_private_validate(&c, sizeof(c), 0, 0) != 0 &&
              agxw_profile_context_private_validate(g14, &c, sizeof(c)) != 0,
          "client 1: the same base is refused by the 39-bit validator and the G14 profile");
    c.usc_exec_base = UINT64_C(0x1000400000);
    check(agxw_profile_context_private_validate(j, &c, sizeof(c)) != 0,
          "client 1: a USC window starting in the driver range is refused");
    c.usc_exec_base = (UINT64_C(1) << 42) - (UINT64_C(1) << 32);
    check(agxw_profile_context_private_validate(j, &c, sizeof(c)) != 0,
          "client 1: a USC window running into the reserved top pages is refused");
    c.usc_exec_base = UINT64_C(0x10000000000) + 0x1000;
    check(agxw_profile_context_private_validate(j, &c, sizeof(c)) != 0,
          "client 1: an unaligned USC base is refused");
    c.usc_exec_base = UINT64_C(0x10000000000) + 0x4000;
    check(agxw_profile_context_private_validate(j, &c, sizeof(c)) != 0,
          "VA1: a USC base off 4 GiB alignment is refused (QueueUscWindow::validate)");
    c.usc_exec_base = UINT64_C(0x100000000);
    check(agxw_profile_context_private_validate(j, &c, sizeof(c)) != 0 &&
              agxw_profile_user_range(j, c.usc_exec_base, UINT64_C(1) << 32),
          "VA1: a USC window at 4 GiB is user VA but below DRIVER_BASE: refused, as Linux");
    c.usc_exec_base = UINT64_C(0x1800000000);
    check(agxw_profile_context_private_validate(j, &c, sizeof(c)) == 0,
          "VA1: the first 4 GiB-aligned USC window above the driver range is admitted");
    c.usc_exec_base = UINT64_C(0x10000000000);
    c.priority = AGXW_PRIORITY_REALTIME + 1;
    check(agxw_profile_context_private_validate(j, &c, sizeof(c)) != 0,
          "client 1: a priority above REALTIME is refused");
    c.priority = AGXW_PRIORITY_MEDIUM;
    c.version = 2;
    check(agxw_profile_context_private_validate(j, &c, sizeof(c)) != 0 &&
              agxw_profile_context_private_validate(j, &c, sizeof(c) - 1) != 0,
          "client 1: a wrong version or a short blob is refused");
}

static uint8_t blob[8192];
static void test_submit_private(void)
{
    const struct agxw_hardware_profile *j = agxw_profile_lookup(AGXW_PROFILE_J813);
    struct agxw_submit_private v1;
    struct agxw_submit_private_v5 v5;
    struct agxw_submit_read_range r[17];
    uint32_t bytes;

    memset(&v1, 0, sizeof(v1));
    v1.version = AGXW_SUBMIT_PRIVATE_VERSION_V1;
    v1.struct_size = sizeof(v1);
    check(agxw_profile_submit_private_validate(j, &v1, sizeof(v1)) == 0,
          "client 2: v1 private data with no syncs passes");
    v1.out_sync_count = 1;
    check(agxw_profile_submit_private_validate(j, &v1, sizeof(v1)) != 0,
          "client 2: an out sync is refused (the G17 path signals only the fence)");
    v1.out_sync_count = 0;
    v1.result_allocation = 7;
    check(agxw_profile_submit_private_validate(j, &v1, sizeof(v1)) != 0,
          "client 2: a result allocation is refused");
    v1.result_allocation = 0;
    v1.flags = AGXW_SUBMIT_READ_SET_COMPLETE;
    check(agxw_profile_submit_private_validate(j, &v1, sizeof(v1)) != 0,
          "client 2: flags on v1 are refused");

    /* The triangle's shape: one run at 0x10_0001_8000 and 16 in the USC window. */
    r[0].gpu_va = UINT64_C(0x1000018000), r[0].length = 0x10000;
    for (int i = 1; i < 17; i++)
        r[i].gpu_va = UINT64_C(0x10000000000) + (uint64_t)i * 0x100000, r[i].length = 0x8000;
    memset(&v5, 0, sizeof(v5));
    v5.base.version = AGXW_SUBMIT_PRIVATE_VERSION_V5;
    v5.base.struct_size = sizeof(v5);
    v5.base.flags = AGXW_SUBMIT_READ_SET_COMPLETE | AGXW_SUBMIT_CLEAN_SET_COMPLETE |
                    AGXW_SUBMIT_HOST_WRITES_RELEASED;
    v5.read_range_count = 17;
    v5.clean_range_count = 17;
    memcpy(blob, &v5, sizeof(v5));
    memcpy(blob + sizeof(v5), r, sizeof(r));
    memcpy(blob + sizeof(v5) + sizeof(r), r, sizeof(r));
    bytes = (uint32_t)(sizeof(v5) + 2 * sizeof(r));
    check(agxw_submit_private_validate((const struct agxw_submit_private *)blob, bytes) != 0,
          "client 2: the G14 validator refuses the 17 USC-window ranges");
    check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                               bytes) == 0,
          "client 2: the J813 profile admits the same v5 private data");
    check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                               bytes - 1) != 0,
          "client 2: a truncated range vector is refused");
    r[5].gpu_va = r[4].gpu_va + 0x4000; /* overlaps r[4] */
    memcpy(blob + sizeof(v5), r, sizeof(r));
    check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                               bytes) != 0,
          "client 2: overlapping read ranges are refused");
    r[5].gpu_va = UINT64_C(0x10000000000) + 5 * 0x100000;
    r[3].gpu_va = UINT64_C(0x1000400000); /* driver range, unsorted too */
    memcpy(blob + sizeof(v5), r, sizeof(r));
    check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                               bytes) != 0,
          "client 2: a range in the driver range is refused");
    r[3].gpu_va = UINT64_C(0x10000000000) + 3 * 0x100000;
    memcpy(blob + sizeof(v5), r, sizeof(r));
    r[16].length = 0x10000; /* clean larger than read */
    memcpy(blob + sizeof(v5) + sizeof(r), r, sizeof(r));
    check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                               bytes) != 0,
          "client 2: a clean range outside the read set is refused");
    ((struct agxw_submit_private *)blob)->version = AGXW_SUBMIT_PRIVATE_VERSION_V4;
    check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                               bytes) != 0,
          "client 2: v4 (fence dependencies) is refused on G17");

    /* U10: the D3DKMT winsys's v3 record (Mesa 6688bd96dc5 d3dkmt_submit):
     * base + read ranges, READ_SET_COMPLETE, optionally WRITE_SET_COMPLETE. */
    {
        struct agxw_submit_private_v3 v3;
        struct agxw_submit_private_v3 *b = (struct agxw_submit_private_v3 *)blob;
        uint32_t v3_bytes;

        for (int i = 1; i < 17; i++)
            r[i].gpu_va = UINT64_C(0x10000000000) + (uint64_t)i * 0x100000, r[i].length = 0x8000;
        r[0].gpu_va = UINT64_C(0x1000018000), r[0].length = 0x10000;
        memset(&v3, 0, sizeof(v3));
        v3.base.version = AGXW_SUBMIT_PRIVATE_VERSION_V3;
        v3.base.struct_size = sizeof(v3);
        v3.base.flags = AGXW_SUBMIT_READ_SET_COMPLETE | AGXW_SUBMIT_WRITE_SET_COMPLETE;
        v3.read_range_count = 17;
        memset(blob, 0, sizeof(blob));
        memcpy(blob, &v3, sizeof(v3));
        memcpy(blob + sizeof(v3), r, sizeof(r));
        v3_bytes = (uint32_t)(sizeof(v3) + sizeof(r));
        check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                                   v3_bytes) == 0,
              "U10: the winsys's v3 record (17 ranges, USC window) is admitted on G17");
        check(agxw_submit_private_validate((const struct agxw_submit_private *)blob, v3_bytes) != 0,
              "U10: the G14 validator refuses the same v3 record (USC window above 39 bits)");
        check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                                   v3_bytes - 1) != 0,
              "U10: a truncated v3 range vector is refused");
        b->reserved = 1;
        check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                                   v3_bytes) != 0,
              "U10: a nonzero v3 reserved word is refused");
        b->reserved = 0;
        b->base.flags = AGXW_SUBMIT_WRITE_SET_COMPLETE;
        check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                                   v3_bytes) != 0,
              "U10: v3 without READ_SET_COMPLETE is refused");
        b->base.flags = AGXW_SUBMIT_READ_SET_COMPLETE | AGXW_SUBMIT_CLEAN_SET_COMPLETE;
        check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                                   v3_bytes) != 0,
              "U10: v3 claiming a clean set is refused");
        b->base.flags = AGXW_SUBMIT_READ_SET_COMPLETE | AGXW_SUBMIT_HOST_WRITES_RELEASED;
        check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                                   v3_bytes) != 0,
              "U10: the v5-only HOST_WRITES_RELEASED flag is refused on v3");
        b->base.flags = AGXW_SUBMIT_READ_SET_COMPLETE;
        b->base.struct_size = sizeof(struct agxw_submit_private);
        check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                                   v3_bytes) != 0,
              "U10: a v3 tag with the base struct size is refused");
        b->base.struct_size = sizeof(v3);
        b->base.out_sync_count = 1;
        check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                                   v3_bytes + 16u) != 0,
              "U10: a v3 out sync is refused");
        b->base.out_sync_count = 0;
        r[7].gpu_va = UINT64_C(0x1000400000); /* driver range, unsorted too */
        memcpy(blob + sizeof(v3), r, sizeof(r));
        check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                                   v3_bytes) != 0,
              "U10: a v3 range in the driver range is refused");
        r[7].gpu_va = UINT64_C(0x10000000000) + 7 * 0x100000;
        r[8].gpu_va = r[7].gpu_va + 0x4000; /* overlaps r[7] */
        memcpy(blob + sizeof(v3), r, sizeof(r));
        check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                                   v3_bytes) != 0,
              "U10: overlapping v3 ranges are refused");
        b->read_range_count = AGXW_MAX_READ_RANGES_PER_SUBMIT + 1u;
        check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                                   sizeof(blob)) != 0,
              "U10: more than 256 v3 ranges are refused");
        b->read_range_count = 0;
        check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                                   sizeof(v3)) == 0,
              "U10: a v3 record with no ranges is admitted");
        ((struct agxw_submit_private *)blob)->version = AGXW_SUBMIT_PRIVATE_VERSION_V2;
        check(agxw_profile_submit_private_validate(j, (const struct agxw_submit_private *)blob,
                                                   sizeof(v3)) != 0,
              "U10: v2 stays refused on G17");
    }
}

static void test_pick_context(void)
{
    uint64_t busy = 0;

    check(agxw_vm_g17_pick_context(0) == 5, "P1: the first VM gets TTBAT slot 5");
    check(agxw_vm_g17_pick_context(UINT64_C(0x1f)) == 5,
          "P1: slots 0..4 are never handed out, busy or not");
    busy = (UINT64_C(1) << 5) | (UINT64_C(1) << 6);
    check(agxw_vm_g17_pick_context(busy) == 7, "P1: a retained slot 5/6 is skipped");
    for (uint32_t c = 5; c <= 62; c++)
        busy |= UINT64_C(1) << c;
    check(agxw_vm_g17_pick_context(busy) == 0,
          "P1: with 5..62 busy there is no slot (CreateDevice refused), 63 is never used");
    busy &= ~(UINT64_C(1) << 62);
    check(agxw_vm_g17_pick_context(busy) == 62, "P1: slot 62 is the last one");
}

static void test_plan(void)
{
    struct agxw_alloc_private a;
    struct agxw_allocation_plan plan, before;

    /* The client's allocation private data: v1, flags 0, align_log2 16, 64 KiB multiple. */
    memset(&a, 0, sizeof(a));
    a.version = AGXW_ALLOC_PRIVATE_VERSION;
    a.struct_size = sizeof(a);
    a.size = 0x30000;
    a.align_log2 = 16;
    check(agxw_create_allocation_plan(NULL, 0, 0, 1, &a, sizeof(a), &plan) == AGXW_MEMORY_OK &&
              plan.preferred_segment == AGXW_SEGMENT_APERTURE && plan.sparse_shadow == 0,
          "client 5: the client's allocation plans as an eager aperture BO on G14");
    check(agxw_allocation_plan_restrict_aperture(&plan) == AGXW_MEMORY_OK &&
              plan.preferred_segment == AGXW_SEGMENT_APERTURE &&
              plan.supported_segment_set == AGXW_APERTURE_SEGMENT_SET && plan.native_local == 0 &&
              plan.sparse_shadow == 1 && plan.allocation_size == 0x30000,
          "M2: G17 restricts it to the aperture with lazily leased records");
    a.flags = AGXW_ALLOC_VM_PRIVATE;
    check(agxw_create_allocation_plan(NULL, 0, 0, 1, &a, sizeof(a), &plan) == AGXW_MEMORY_OK &&
              plan.native_local == 1 && plan.preferred_segment == AGXW_SEGMENT_LOCAL,
          "G14: a VM-private WC BO still prefers the local segment");
    check(agxw_allocation_plan_restrict_aperture(&plan) == AGXW_MEMORY_OK &&
              plan.native_local == 0 && plan.supported_segment_set == AGXW_APERTURE_SEGMENT_SET,
          "M2: G17 removes the local segment from it");
    a.flags = AGXW_ALLOC_SHAREABLE;
    check(agxw_create_allocation_plan(NULL, 0, 0, 1, &a, sizeof(a), &plan) != AGXW_MEMORY_OK,
          "a shareable BO outside a resource is refused before the G17 step");
    memset(&plan, 0, sizeof(plan));
    plan.primary = 1;
    plan.preferred_segment = AGXW_SEGMENT_LOCAL;
    before = plan;
    check(agxw_allocation_plan_restrict_aperture(&plan) == AGXW_MEMORY_UNSUPPORTED &&
              !memcmp(&plan, &before, sizeof(plan)),
          "S6: a primary is refused on the render-only adapter, plan untouched");
    plan.primary = 0, plan.shareable = 1;
    check(agxw_allocation_plan_restrict_aperture(&plan) == AGXW_MEMORY_OK &&
              plan.require_direct_aperture == 1 && plan.native_local == 0 &&
              plan.supported_segment_set == AGXW_APERTURE_SEGMENT_SET,
          "0.19.24 shared non-primary uses direct-only aperture policy");
    plan.vm_private = 1, before = plan;
    check(agxw_allocation_plan_restrict_aperture(&plan) == AGXW_MEMORY_UNSUPPORTED &&
              !memcmp(&plan, &before, sizeof(plan)),
          "S6: a VM-private shared allocation is refused, plan untouched");
    check(agxw_allocation_plan_restrict_aperture(NULL) == AGXW_MEMORY_INVALID,
          "a NULL plan is invalid");
}

static void test_ttbat(void)
{
    uint64_t slot[2];
    const uint64_t root = UINT64_C(0x8000cc000), empty = UINT64_C(0x8000d0000);
    const uint64_t root2 = UINT64_C(0x8000d4000);

    boot_reset();
    check(agxw_g17_boot_publish_context(&boot, 5, ttb(root, 5), ttb(empty, 5)) == 0 &&
              ld(ttbs, 5 * 16) == ttb(root, 5) && ld(ttbs, 5 * 16 + 8) == ttb(empty, 5) &&
              tlbis == 1,
          "P4: the first publication writes TTBAT[5] and invalidates");
    check(agxw_g17_boot_read_context(&boot, 5, slot) == 0 && slot[0] == ttb(root, 5) &&
              slot[1] == ttb(empty, 5),
          "P4: the read-back the SET_ROOT journal entry uses sees the published pair");
    check(handoff[0x10] == 0 && ld(handoff, 0x14) == 1,
          "P3: the handoff lock is released (AP flag clear, turn handed to the firmware)");
    check(agxw_g17_boot_publish_context(&boot, 5, ttb(root2, 5), ttb(empty, 5)) ==
                  AGXW_G17_BOOT_ERR_BUSY &&
              ld(ttbs, 5 * 16) == ttb(root, 5) && tlbis == 1,
          "P2: a second publication to the same slot is refused, nothing written");
    check(agxw_g17_boot_replace_context(&boot, 5, ttb(root2, 5), ttb(empty, 5)) == 0 &&
              ld(ttbs, 5 * 16) == ttb(root2, 5) && tlbis == 2,
          "P5: this VM's root move replaces the slot and invalidates");
    check(agxw_g17_boot_replace_context(&boot, 5, ttb(root2, 6), ttb(empty, 5)) ==
                  AGXW_G17_BOOT_ERR_ARGUMENT &&
              agxw_g17_boot_replace_context(&boot, 5, root2, ttb(empty, 5)) ==
                  AGXW_G17_BOOT_ERR_ARGUMENT &&
              agxw_g17_boot_replace_context(&boot, 5, ttb(root2, 5), 0) ==
                  AGXW_G17_BOOT_ERR_ARGUMENT &&
              ld(ttbs, 5 * 16) == ttb(root2, 5) && tlbis == 2,
          "P4: a wrong context tag, a missing valid bit or a half-clear is refused untouched");
    check(agxw_g17_boot_replace_context(&boot, 4, 0, 0) == AGXW_G17_BOOT_ERR_ARGUMENT &&
              agxw_g17_boot_replace_context(&boot, 63, 0, 0) == AGXW_G17_BOOT_ERR_ARGUMENT,
          "P1: slots 4 and 63 are refused");
    boot.job_contexts = UINT64_C(1) << 5;
    check(agxw_g17_boot_replace_context(&boot, 5, 0, 0) == AGXW_G17_BOOT_ERR_BUSY &&
              ld(ttbs, 5 * 16) == ttb(root2, 5),
          "M7: a slot owned by a job session is never cleared");
    check(agxw_g17_boot_replace_context(&boot, 5, ttb(root, 5), ttb(empty, 5)) == 0 &&
              ld(ttbs, 5 * 16) == ttb(root, 5),
          "P5: a job-owned slot still follows VidMm's root (the job goes stale in km)");
    boot.job_contexts = 0;
    check(agxw_g17_boot_replace_context(&boot, 5, 0, 0) == 0 && ld(ttbs, 5 * 16) == 0 &&
              ld(ttbs, 5 * 16 + 8) == 0,
          "P2: DestroyDevice clears a slot no job owns");
    check(agxw_g17_boot_publish_context(&boot, 5, ttb(root, 5), ttb(empty, 5)) == 0,
          "P2: a cleared slot can be published again by the next device");
    /* P3: the firmware holds the lock and never yields. */
    handoff[0x11] = 1;
    {
        unsigned before = tlbis;
        int r = agxw_g17_boot_replace_context(&boot, 5, ttb(root2, 5), ttb(empty, 5));
        check(r == AGXW_G17_BOOT_ERR_UAT && ld(ttbs, 5 * 16) == ttb(root, 5) && tlbis == before &&
                  handoff[0x10] == 0 &&
                  (boot.trace.detail == 0x10CCu || boot.trace.detail == 0x10CDu),
              "P3: a handoff-lock timeout writes nothing, leaves no AP claim, records 0x10CC/D");
        check(boot.trace.waits.timeouts[AGXW_G17_WAIT_HANDOFF] == 1 &&
                  boot.trace.waits.backstops[AGXW_G17_WAIT_HANDOFF] == 0 &&
                  boot.trace.waits.timeout_us[AGXW_G17_WAIT_HANDOFF] >= 20000u &&
                  boot.trace.waits.timeout_us[AGXW_G17_WAIT_HANDOFF] <= 20001u,
              "P3: the held lock expires at 20 ms of counter time, recorded once (stage B 1j)");
    }
    handoff[0x11] = 0;
    boot.faulted = 1;
    check(agxw_g17_boot_replace_context(&boot, 5, 0, 0) == AGXW_G17_BOOT_ERR_ARGUMENT &&
              agxw_g17_boot_publish_context(&boot, 6, ttb(root, 6), ttb(empty, 6)) ==
                  AGXW_G17_BOOT_ERR_ARGUMENT,
          "C3: a faulted session refuses every TTBAT change");
    check(agxw_g17_boot_read_context(&boot, 5, slot) == 0 && slot[0] == ttb(root, 5) &&
              agxw_g17_boot_read_context(&boot, 64, slot) == AGXW_G17_BOOT_ERR_ARGUMENT,
          "the read-back still works after a fault; slot 64 does not exist");
}


/* ---- Security fixes (FAILURE-MODEL.md F1-F4) ------------------------------------- */

static void test_f1a_reservation(void)
{
    const struct agxw_hardware_profile *g14 = agxw_profile_lookup(AGXW_PROFILE_G14);
    const struct agxw_hardware_profile *j = agxw_profile_lookup(AGXW_PROFILE_J813);
    const uint64_t leaf = UINT64_C(1) << 25; /* VidMm leaf: 2^13 logical 4 KiB entries */
    uint64_t base = 1, size = 1;

    check(agxw_profile_driver_reservation(j, leaf, &base, &size) == 0 &&
              base == UINT64_C(0x1002000000) && size == UINT64_C(0x1800000000) - base,
          "F1a: the reservable driver range is [0x10_0200_0000, 0x18_0000_0000)");
    check(base >= j->private_start && base + size <= j->private_end && (base % leaf) == 0 &&
              (size % leaf) == 0,
          "F1a: it lies inside the driver range on leaf-coverage boundaries");
    check(!agxw_profile_user_range(j, base, size) &&
              agxw_profile_user_range(j, UINT64_C(0x1000018000), 0x4000),
          "F1a: the reservation covers no client address; the VDM page stays client VA");
    check(agxw_profile_driver_reservation(g14, leaf, &base, &size) != 0 && base == 0 &&
              size == 0,
          "F1a: G14 reserves nothing (its carve-out is the driver's own validator)");
    check(agxw_profile_driver_reservation(j, leaf + 1, &base, &size) != 0 &&
              agxw_profile_driver_reservation(j, 0, &base, &size) != 0 &&
              agxw_profile_driver_reservation(j, UINT64_C(1) << 40, &base, &size) != 0,
          "F1a: a non-power-of-two, zero or oversized coverage is refused");
}

static void test_f1b_leaf_guard(void)
{
    const uint64_t lo = UINT64_C(0x1000400000), hi = UINT64_C(0x1800000000);
    const uint64_t k4 = 0x1000, k64 = 0x10000;
    uint32_t first = 99, count = 99;

    check(agxw_leaf_update_driver_span(UINT64_C(0x1000018000), 24, k4, 6, 1, lo, hi, &first,
                                       &count) == 0 && count == 0,
          "F1b: the client's VDM page write in the shared leaf is untouched");
    check(agxw_leaf_update_driver_span(UINT64_C(0x1000001000), 1, k4, 0, 2048, lo, hi, &first,
                                       &count) == 0 && first == 256 && count == 1792,
          "F1b: a re-initialisation of the shared leaf skips exactly entries 256..2047");
    check(agxw_leaf_update_driver_span(UINT64_C(0x1004000000), 0, k4, 0, 4, lo, hi, &first,
                                       &count) == 0 && first == 0 && count == 4,
          "F1b: a write wholly inside the driver range is skipped");
    check(agxw_leaf_update_driver_span(UINT64_C(0x10003f0000), 63, k64, 252, 8, lo, hi, &first,
                                       &count) == 0 && first == 4 && count == 4,
          "F1b: a 64 KiB update straddling 0x10_0040_0000 skips only its upper half");
    check(agxw_leaf_update_driver_span(UINT64_C(0x17ffffc000), 2047 * 4, k4, 2047, 1, lo, hi,
                                       &first, &count) == 0 && first == 0 && count == 1,
          "F1b: the last native page below 0x18_0000_0000 is skipped");
    check(agxw_leaf_update_driver_span(UINT64_C(0x1004000000), 0, k4, 0, 4, lo,
                                       UINT64_C(0x1004002000), &first, &count) == 0 &&
              first == 0 && count == 1 &&
              agxw_leaf_update_driver_span(UINT64_C(0x1004000000), 0, k4, 0, 4,
                                           UINT64_C(0x1004006000), hi, &first, &count) == 0 &&
              first == 1 && count == 3,
          "F1b: a native page that only partly overlaps the range is still skipped");
    check(agxw_leaf_update_driver_span(UINT64_C(0x1800000000), 0, k4, 0, 4, lo, hi, &first,
                                       &count) == 0 && count == 0 &&
              agxw_leaf_update_driver_span(UINT64_C(0x10000000000), 0, k4, 0, 2048, lo, hi,
                                           &first, &count) == 0 && count == 0,
          "F1b: above the range and the USC window are untouched");
    check(agxw_leaf_update_driver_span(UINT64_C(0x100000000), 0, k4, 0, 8, lo, hi, &first,
                                       &count) == 0 && count == 0 &&
              agxw_leaf_update_va_validate_bits(UINT64_C(0x100000000), 32, k4, 0, 42) == 0,
          "VA1: the zero/scratch pages' leaf write at 4 GiB reaches the hardware twin");
    check(agxw_leaf_update_driver_span(0x4000, 8, k4, 2, 1, lo, hi, &first, &count) != 0 &&
              agxw_leaf_update_driver_span(UINT64_C(0x1000014000), 1, k4, 0, 1, lo, hi, &first,
                                           &count) != 0 &&
              agxw_leaf_update_driver_span(UINT64_C(0x1000000000), 0, k4, 2048, 1, lo, hi,
                                           &first, &count) != 0,
          "F1b: an unplaceable update (VA underflow, misaligned table, past the table) is -1");
    check(agxw_leaf_update_va_validate(UINT64_C(0x10000000000), 4, k4, 0) != 0 &&
              agxw_leaf_update_va_validate_bits(UINT64_C(0x10000000000), 4, k4, 0, 42) == 0 &&
              agxw_leaf_update_va_validate_bits((UINT64_C(1) << 42) - 0x4000, 4, k4, 0, 42) ==
                  0 &&
              agxw_leaf_update_va_validate_bits(UINT64_C(1) << 42, 4, k4, 0, 42) != 0 &&
              agxw_leaf_update_va_validate_bits(0x4000, 4, k4, 0, 38) != 0,
          "F1b: J813 leaf updates reach 2^42 (USC window); G14 stays 39-bit");
}

/* A host model of VidMm's tables and the device-VM mapper (fake physical
 * pages; VidMm's are resolved as borrowed, the mapper's are its own). */
#define POOL_PAGES 64
static uint8_t *pool;
static unsigned pool_used, tlbi_count;
static const uint64_t POOL_PA = UINT64_C(0x800000000);
static uint64_t pa_of(unsigned i)
{
    return POOL_PA + (uint64_t)i * 0x4000;
}
static uint64_t *page_cpu(uint64_t pa)
{
    return (uint64_t *)(pool + (pa - POOL_PA));
}
static unsigned take_page(void)
{
    memset(pool + (size_t)pool_used * 0x4000, 0, 0x4000);
    return pool_used++;
}
static int32_t m_alloc(void *c, uint32_t level, struct agxw_kernel_uat_page *out)
{
    unsigned i;
    (void)c;
    (void)level;
    if (pool_used >= POOL_PAGES)
        return -1;
    i = take_page();
    out->physical_address = pa_of(i);
    out->cpu_cookie = (uint64_t)(uintptr_t)page_cpu(pa_of(i));
    out->platform_cookie = pa_of(i);
    return 0;
}
static void m_free(void *c, const struct agxw_kernel_uat_page *p)
{
    (void)c;
    (void)p; /* never freed, as in the driver */
}
static int32_t m_read(void *c, const struct agxw_kernel_uat_page *p, uint32_t off, uint64_t *v)
{
    (void)c;
    memcpy(v, (uint8_t *)(uintptr_t)p->cpu_cookie + off, 8);
    return 0;
}
static int32_t m_write(void *c, const struct agxw_kernel_uat_page *p, uint32_t off, uint64_t v)
{
    (void)c;
    memcpy((uint8_t *)(uintptr_t)p->cpu_cookie + off, &v, 8);
    return 0;
}
static void m_tlbi(void *c)
{
    (void)c;
    tlbi_count++;
}
static int32_t m_resolve(void *c, uint64_t pa, struct agxw_kernel_uat_page *out)
{
    (void)c;
    if (pa < POOL_PA || pa >= pa_of(pool_used) || (pa & 0x3fff) != 0)
        return -1;
    out->physical_address = pa;
    out->cpu_cookie = (uint64_t)(uintptr_t)page_cpu(pa);
    out->platform_cookie = pa;
    return 0;
}
static struct agxw_kernel_uat_mapper mapper;
static uint64_t scratch_pages[256];
static struct ntasi_agx_uat_path_snapshot scratch_journal[256];
static const struct ntasi_agx_uat_prot rw = {1, 2, 1, 0, 2, 0, 1}, ro = {1, 2, 0, 0, 2, 0, 1};
static uint64_t leaf_pte(uint64_t pa, const struct ntasi_agx_uat_prot *prot)
{
    static const struct ntasi_agx_uat_params g = {42, 42};
    uint64_t pte = 0;
    (void)ntasi_agx_uat_pte_encode(&g, pa, prot, &pte);
    return pte;
}
static uint64_t *slot_of(uint64_t table_pa, uint64_t va, int level)
{
    /* 42/42: root bits 41..36, L1 35..25, leaf 24..14 */
    unsigned idx = level == 0 ? (unsigned)((va >> 36) & 63) :
                   level == 1 ? (unsigned)((va >> 25) & 2047) : (unsigned)((va >> 14) & 2047);
    return page_cpu(table_pa) + idx;
}

static void test_f1cd_objects(void)
{
    struct agxw_kernel_uat_ops ops = {&tlbi_count, m_alloc, m_free, m_read, m_write, m_tlbi, m_resolve};
    static const struct ntasi_agx_uat_params g = {42, 42};
    struct agxw_kernel_uat_page root, empty;
    struct agxw_g17_vm_object obj[3];
    struct agxw_g17_vm_check c;
    unsigned r, e, l1, vl, l1b, vdm, a, b, cc;
    uint64_t pages[3];
    const uint64_t vdm_va = UINT64_C(0x1000018000);
    int status;

    pool = aligned_alloc(0x4000, (size_t)POOL_PAGES * 0x4000);
    pool_used = 0;
    /* VidMm: root -> L1 -> the shared leaf holding the client's VDM page. */
    r = take_page(), e = take_page(), l1 = take_page(), vl = take_page(), vdm = take_page();
    *slot_of(pa_of(r), vdm_va, 0) = pa_of(l1) | 3;
    *slot_of(pa_of(l1), vdm_va, 1) = pa_of(vl) | 3;
    *slot_of(pa_of(vl), vdm_va, 2) = leaf_pte(pa_of(vdm), &rw);
    a = take_page(), take_page();
    b = take_page(), take_page(), take_page();
    cc = take_page();
    obj[0] = (struct agxw_g17_vm_object){UINT64_C(0x1000400000), pa_of(a), 2, 0};
    obj[1] = (struct agxw_g17_vm_object){UINT64_C(0x1004000000), pa_of(b), 3, 0};
    obj[2] = (struct agxw_g17_vm_object){UINT64_C(0x1008000000), pa_of(cc), 1, 0};
    root = (struct agxw_kernel_uat_page){pa_of(r), (uint64_t)(uintptr_t)page_cpu(pa_of(r)),
                                         pa_of(r)};
    empty = (struct agxw_kernel_uat_page){pa_of(e), (uint64_t)(uintptr_t)page_cpu(pa_of(e)),
                                          pa_of(e)};
    agxw_kernel_uat_init(&mapper, &ops);
    status = agxw_kernel_uat_configure_geometry(&mapper, &root, &empty, 0x4000,
                                                (UINT64_C(1) << 42) - 0x8000, &g);
    for (int i = 0; i < 3 && status == 0; i++)
    {
        for (uint32_t n = 0; n < obj[i].pages; n++)
            pages[n] = obj[i].physical + (uint64_t)n * 0x4000;
        status = agxw_kernel_uat_map_pages(&mapper, obj[i].va, pages, obj[i].pages, &rw,
                                           scratch_journal, 256);
    }
    check(status == 0, "F1: the job's three objects are mapped over VidMm's tree (one shares the VDM leaf) [%d]", status);
    check(agxw_g17_vm_objects_check(&mapper, obj, 3, &rw, scratch_pages, scratch_journal, 256, 0,
                                    &c) == 0 &&
              c.objects == 3 && c.pages_checked == 6 && c.mismatched == 0 && c.reasserted == 0,
          "F1d: every page of every object verifies (PA and permission)");

    /* VidMm re-initialises the shared leaf (its own entry survives). */
    memset(page_cpu(pa_of(vl)), 0, 0x4000);
    *slot_of(pa_of(vl), vdm_va, 2) = leaf_pte(pa_of(vdm), &rw);
    check(agxw_g17_vm_objects_check(&mapper, obj, 3, &rw, scratch_pages, scratch_journal, 256, 0,
                                    &c) == 1 &&
              c.mismatched == 2 && c.first_bad_va == obj[0].va,
          "F1d: a cleared shared leaf is caught on both of object A's pages, not on one probe");
    check(agxw_g17_vm_objects_check(&mapper, obj, 3, &rw, scratch_pages, scratch_journal, 256,
                                    AGXW_G17_VM_CHECK_REASSERT_ON_MISMATCH, &c) == 0 &&
              c.reasserted == 1 && c.reassert_status == 0 &&
              *slot_of(pa_of(vl), vdm_va, 2) == leaf_pte(pa_of(vdm), &rw),
          "F1d: re-asserted once into VidMm's leaf; the client's VDM entry is untouched");

    /* VidMm replaces the root's PDE with a new L1 that knows only its leaf. */
    l1b = take_page();
    *slot_of(pa_of(l1b), vdm_va, 1) = pa_of(vl) | 3;
    *slot_of(pa_of(r), vdm_va, 0) = pa_of(l1b) | 3;
    tlbi_count = 0;
    check(agxw_g17_vm_objects_check(&mapper, obj, 3, &rw, scratch_pages, scratch_journal, 256,
                                    AGXW_G17_VM_CHECK_REASSERT_ON_MISMATCH, &c) == 0 &&
              c.reasserted == 2 && (*slot_of(pa_of(l1b), obj[1].va, 1) & 3) == 3 &&
              (*slot_of(pa_of(l1b), obj[2].va, 1) & 3) == 3 && tlbi_count != 0,
          "F1c: after a PDE replacement B and C are rebuilt under the new L1, then invalidated");
    check(agxw_g17_vm_objects_check(&mapper, obj, 3, &rw, scratch_pages, scratch_journal, 256,
                                    AGXW_G17_VM_CHECK_REASSERT_ALWAYS, &c) == 0 &&
              c.reasserted == 3 && c.mismatched == 0,
          "F1c: REASSERT_ALWAYS re-asserts every object and they all verify");

    /* A live leaf with the right PA but the wrong permission. */
    {
        uint64_t *pte = slot_of(pa_of(vl), obj[0].va + 0x4000, 2);
        uint64_t good = *pte;
        *pte = leaf_pte(obj[0].physical + 0x4000, &ro);
        check(agxw_g17_vm_objects_check(&mapper, obj, 3, &rw, scratch_pages, scratch_journal,
                                        256, AGXW_G17_VM_CHECK_REASSERT_ON_MISMATCH, &c) == 1 &&
                  c.reassert_status == AGXW_KERNEL_UAT_ERR_CONFLICT &&
                  c.first_bad_va == obj[0].va + 0x4000,
              "F1d: a read-only leaf over a driver page is refused (re-assert conflicts)");
        *pte = good;
    }
    /* A live leaf pointing at the wrong physical page. */
    {
        uint64_t *pte;
        uint64_t va = obj[2].va, l1e = *slot_of(pa_of(l1b), va, 1);
        uint64_t leaf_pa = l1e & UINT64_C(0x000003ffffffc000);
        uint64_t good;
        pte = slot_of(leaf_pa, va, 2);
        good = *pte;
        *pte = leaf_pte(obj[0].physical, &rw);
        check(agxw_g17_vm_objects_check(&mapper, obj, 3, &rw, scratch_pages, scratch_journal,
                                        256, 0, &c) == 1 &&
                  c.mismatched == 1 && c.first_bad_va == va,
              "F1d: a driver VA redirected to another page is caught");
        *pte = good;
    }
    check(agxw_g17_vm_objects_check(&mapper, obj, 3, &rw, scratch_pages, scratch_journal, 256, 0,
                                    &c) == 0,
          "F1d: restored, every object verifies again");
    obj[1].pages = 300;
    check(agxw_g17_vm_objects_check(&mapper, obj, 3, &rw, scratch_pages, scratch_journal, 256, 0,
                                    &c) == AGXW_KERNEL_UAT_ERR_ARGUMENT,
          "F1d: an object larger than the scratch is refused, not truncated");
    free(pool);
    pool = NULL;
}

static void test_f2_fences(void)
{
    static struct agxw_vm_g17_fence_ring ring;
    struct agxw_vm_g17_fence *f;
    uint32_t popped = 0, spins = 0;

    memset(&ring, 0, sizeof(ring));
    check(agxw_vm_g17_fence_push(&ring, 10, 1, AGXW_VM_G17_FENCE_PUBLISHED) == 0 &&
              agxw_vm_g17_fence_push(&ring, 11, 1, AGXW_VM_G17_FENCE_QUEUED) == 0 &&
              agxw_vm_g17_fence_push(&ring, 12, 2, AGXW_VM_G17_FENCE_PUBLISHED) == 0 &&
              agxw_vm_g17_fence_live(&ring, 1) == 2 && agxw_vm_g17_fence_live(&ring, 2) == 1,
          "F2: VM 1 has a generation in flight and one queued; VM 2 one in flight");
    check(agxw_vm_g17_fence_push(&ring, 13, 1, AGXW_VM_G17_FENCE_RETIRED) != 0 &&
              agxw_vm_g17_fence_push(&ring, 13, 300, AGXW_VM_G17_FENCE_QUEUED) != 0,
          "F2: only QUEUED/PUBLISHED entries for a valid slot are accepted");
    /* DestroyDevice of VM 1: its job and fences move to retained slot 64. */
    check(agxw_vm_g17_fence_relocate(&ring, 1, 64) == 2 && agxw_vm_g17_fence_live(&ring, 1) == 0 &&
              agxw_vm_g17_fence_live(&ring, 64) == 2,
          "F2: the destroyed VM's live fences now belong to the retained slot");
    /* The poll services every slot that still has a job: 64 and 2. */
    while (ring.count != 0 && spins++ < 16)
    {
        if ((f = agxw_vm_g17_fence_find(&ring, 10, 64)) != NULL)
            f->state = AGXW_VM_G17_FENCE_RETIRED;
        else if ((f = agxw_vm_g17_fence_find(&ring, 11, 64)) != NULL)
            f->state = f->state == AGXW_VM_G17_FENCE_QUEUED ? AGXW_VM_G17_FENCE_PUBLISHED
                                                            : AGXW_VM_G17_FENCE_RETIRED;
        if ((f = agxw_vm_g17_fence_find(&ring, 12, 2)) != NULL)
            f->state = AGXW_VM_G17_FENCE_RETIRED;
        while (ring.count != 0 &&
               agxw_vm_g17_fence_pop(&ring, ring.entries[ring.head].fence) == 0)
            popped++;
    }
    check(ring.count == 0 && popped == 3,
          "F2: no fence starves behind a destroyed device: 10, 11, 12 all retire in order");
    memset(&ring, 0, sizeof(ring));
    (void)agxw_vm_g17_fence_push(&ring, 20, 3, AGXW_VM_G17_FENCE_PUBLISHED);
    (void)agxw_vm_g17_fence_push(&ring, 21, 4, AGXW_VM_G17_FENCE_QUEUED);
    check(agxw_vm_g17_fence_pop(&ring, 20) != 0 && agxw_vm_g17_fence_pop(&ring, 99) != 0,
          "F2: a head that has not retired is never popped");
    f = agxw_vm_g17_fence_find(&ring, 20, 3);
    f->state = AGXW_VM_G17_FENCE_FAULTED;
    check(agxw_vm_g17_fence_drop(&ring, AGXW_VM_G17_ALL_SLOTS) == 1 &&
              ring.entries[ring.head].state == AGXW_VM_G17_FENCE_FAULTED &&
              agxw_vm_g17_fence_pop(&ring, 20) == 0 &&
              ring.entries[ring.head].state == AGXW_VM_G17_FENCE_DROPPED &&
              agxw_vm_g17_fence_pop(&ring, 0) == 0 && ring.count == 0,
          "F2: on a loss the faulted fence is still reported; the rest drop and pop silently");
    memset(&ring, 0, sizeof(ring));
    for (uint32_t i = 0; i < AGXW_VM_G17_FENCES; i++)
        (void)agxw_vm_g17_fence_push(&ring, i, 1, AGXW_VM_G17_FENCE_QUEUED);
    check(agxw_vm_g17_fence_push(&ring, 99, 1, AGXW_VM_G17_FENCE_QUEUED) != 0 &&
              agxw_vm_g17_fence_drop(&ring, 1) == AGXW_VM_G17_FENCES,
          "F2: a full ring refuses (QUEUE_FULL) and a per-slot drop clears it");
}

static void test_f3_destroy(void)
{
    const uint64_t root = UINT64_C(0x8000cc000), empty = UINT64_C(0x8000d0000);

    check(agxw_vm_g17_destroy_action(0, 0, 1) == 0,
          "F3: an idle, never-published VM needs nothing");
    check(agxw_vm_g17_destroy_action(1, 0, 1) == AGXW_VM_G17_DESTROY_CLEAR,
          "F3: an idle published VM without a job clears its slot");
    check(agxw_vm_g17_destroy_action(1, 1, 1) ==
              (AGXW_VM_G17_DESTROY_REDIRECT | AGXW_VM_G17_DESTROY_RETAIN),
          "F3: a job-owned slot is redirected to the empty root, the job retained");
    check(agxw_vm_g17_destroy_action(1, 1, 0) ==
              (AGXW_VM_G17_DESTROY_REDIRECT | AGXW_VM_G17_DESTROY_RETAIN |
               AGXW_VM_G17_DESTROY_LOSE),
          "F3: work that did not go idle: redirect, retain, adapter lost");
    check(agxw_vm_g17_destroy_action(1, 0, 0) ==
              (AGXW_VM_G17_DESTROY_REDIRECT | AGXW_VM_G17_DESTROY_RETAIN |
               AGXW_VM_G17_DESTROY_LOSE),
          "F3: busy without a job is never just cleared");
    for (int pub = 0; pub < 2; pub++)
        for (int job = 0; job < 2; job++)
            for (int idle = 0; idle < 2; idle++)
            {
                uint32_t a = agxw_vm_g17_destroy_action(pub, job, idle);
                if (pub && !((a & AGXW_VM_G17_DESTROY_CLEAR) || (a & AGXW_VM_G17_DESTROY_REDIRECT)))
                    failures++, printf("FAIL F3: published slot left as is (%d%d%d)\n", pub, job, idle);
                if ((a & AGXW_VM_G17_DESTROY_CLEAR) && (job || !idle))
                    failures++, printf("FAIL F3: clear of a live slot (%d%d%d)\n", pub, job, idle);
            }
    checks++;
    printf("ok   F3: every published slot is cleared or redirected; never cleared under a job\n");

    boot_reset();
    boot.attempted = 1;
    boot.job_contexts = UINT64_C(1) << 5;
    check(agxw_g17_boot_publish_context(&boot, 5, ttb(root, 5), ttb(empty, 5)) == 0 &&
              agxw_g17_boot_redirect_context(&boot, 5, 0, 0) == AGXW_G17_BOOT_ERR_BUSY &&
              agxw_g17_boot_redirect_context(&boot, 5, ttb(empty, 5), ttb(empty, 5)) == 0 &&
              ld(ttbs, 5 * 16) == ttb(empty, 5) && ld(ttbs, 5 * 16 + 8) == ttb(empty, 5),
          "F3: a running session redirects a job slot to the empty root under the lock");
    (void)agxw_g17_boot_publish_context(&boot, 6, ttb(root, 6), ttb(empty, 6));
    boot.faulted = 1;
    boot.trace.retained = 1;
    handoff[0x11] = 1; /* the stopped firmware still holds the lock */
    tlbis = 0;
    check(agxw_g17_boot_replace_context(&boot, 6, 0, 0) == AGXW_G17_BOOT_ERR_ARGUMENT &&
              agxw_g17_boot_redirect_context(&boot, 6, ttb(empty, 6), ttb(empty, 6)) == 0 &&
              ld(ttbs, 6 * 16) == ttb(empty, 6) && tlbis == 1,
          "F3: after a fault the slot is still redirected (no lock) and invalidated");
    check(agxw_g17_boot_redirect_context(&boot, 5, 0, 0) == AGXW_G17_BOOT_ERR_BUSY &&
              agxw_g17_boot_redirect_context(&boot, 6, 0, 0) == 0 && ld(ttbs, 6 * 16) == 0 &&
              agxw_g17_boot_redirect_context(&boot, 6, ttb(empty, 7), ttb(empty, 6)) ==
                  AGXW_G17_BOOT_ERR_ARGUMENT,
          "F3: a faulted session still refuses clearing a job slot and a mis-tagged root");
    handoff[0x11] = 0;
    boot_reset();
    check(agxw_g17_boot_redirect_context(&boot, 5, ttb(empty, 5), ttb(empty, 5)) == 0 &&
              (boot.running = 0, boot.attempted = 0,
               agxw_g17_boot_redirect_context(&boot, 5, 0, 0) == AGXW_G17_BOOT_ERR_STATE),
          "F3: a session that never ran refuses the unlocked path");
}

static void test_f4_detail(void)
{
    const size_t full = sizeof(struct agxw_context_private);
    const size_t field = offsetof(struct agxw_context_private, usc_exec_base);
    struct agxw_context_private *c = malloc(full);
    uint8_t *shortblob = malloc(field); /* the bytes before usc_exec_base only */

    memset(c, 0, full);
    c->usc_exec_base = UINT64_C(0xff00010000000000);
    memset(shortblob, 0xaa, field);
    check(agxw_profile_context_private_detail(c, (uint32_t)full) ==
              ((UINT64_C(1) << 56) | UINT64_C(0x10000000000)),
          "F4: a full blob journals its USC base (tag 1, 56 bits)");
    check(agxw_profile_context_private_detail((const struct agxw_context_private *)shortblob,
                                              (uint32_t)field) ==
              ((UINT64_C(2) << 56) | field),
          "F4: a blob that stops before usc_exec_base journals its size, read stays in bounds");
    check(agxw_profile_context_private_detail((const struct agxw_context_private *)shortblob,
                                              (uint32_t)field + 7) ==
              ((UINT64_C(2) << 56) | (field + 7)),
          "F4: a blob one byte short of the field journals its size");
    check(agxw_profile_context_private_detail(NULL, 64) == (UINT64_C(2) << 56 | 64),
          "F4: no blob journals the declared size");
    check(agxw_profile_context_private_validate(agxw_profile_lookup(AGXW_PROFILE_J813),
                                                (const struct agxw_context_private *)shortblob,
                                                (uint32_t)field) != 0,
          "F4: the validator refuses the short blob before reading it");
    free(shortblob);
    free(c);
}

static struct agxw_g17_ddi_journal journal;
static void test_journal(const char *dir)
{
    char path[1024];
    FILE *f;

    agxw_g17_ddi_journal_init(&journal);
    check(journal.magic == AGXW_G17_DDI_JOURNAL_MAGIC && journal.size == sizeof(journal) &&
              journal.size == 80 + 64 * 24 && journal.capacity == 64 &&
              journal.sync_first == AGXW_G17_DDI_STATUS_NONE,
          "D1: the journal header is fixed-size, little-endian, pointer-free (1616 bytes)");
    agxw_g17_ddi_journal_record(&journal, AGXW_G17_DDI_START, AGXW_G17_REASON_OK, 0, 0,
                                6u | (16u << 16) | ((uint64_t)1000 << 32));
    agxw_g17_ddi_journal_record(&journal, AGXW_G17_DDI_QUERY_SEGMENT, AGXW_G17_REASON_OK, 0, 0,
                                1u | ((uint64_t)0x40000000 << 8));
    agxw_g17_ddi_journal_record(&journal, AGXW_G17_DDI_CREATE_DEVICE, AGXW_G17_REASON_OK, 0,
                                1u | (5u << 8), 0);
    agxw_g17_ddi_journal_record(&journal, AGXW_G17_DDI_SET_ROOT, AGXW_G17_REASON_OK, 0,
                                1u | (5u << 8), UINT64_C(0x50008000cc001));
    agxw_g17_ddi_journal_record(&journal, AGXW_G17_DDI_SUBMIT, AGXW_G17_REASON_SHADOW_PRESENT,
                                (int32_t)0xC00000BBu, 1u | (5u << 8) | (1u << 16), 2);
    check(journal.total == 5 && journal.entries[4].seq == 4 &&
              journal.entries[4].reason == AGXW_G17_REASON_SHADOW_PRESENT &&
              journal.entries[4].where == (1u | (5u << 8) | (1u << 16)),
          "D1: entries keep ddi, reason, status, where and detail in order");
    for (uint32_t i = 0; i < 70; i++)
        agxw_g17_ddi_journal_record(&journal, AGXW_G17_DDI_NOTIFY, AGXW_G17_REASON_OK, 0, 1,
                                    0x100u + i);
    check(journal.total == 75 && journal.entries[75 % 64].seq != 75 &&
              journal.entries[74 % 64].seq == 74 && journal.entries[74 % 64].detail == 0x100u + 69 &&
              journal.entries[11 % 64].seq == 75 - 64,
          "D2: the ring keeps the last 64 of 75 entries; total counts all of them");
    /* A representative header for the decoder. */
    journal.lost = 1;
    journal.sync_first = 0;
    journal.sync_last = (int32_t)0xC0000184u;
    journal.sync_ok = 3;
    journal.sync_fail = 1;
    journal.dpc_true = 3;
    journal.notified = 3;
    journal.root_bits = 6;
    journal.persisted = 9;
    /* A7/A8 entries through the km's encoders, decoded by run.py: a prewarm
     * pass, a JOB_OPEN served from it, a stale report and a repeated submit
     * that were refused. */
    check(agxw_g17_ddi_prewarm_detail(1, 41, UINT64_C(0x2e58000), 812345) ==
                  ((UINT64_C(1) << 56) | (UINT64_C(41) << 48) | (UINT64_C(0xb96) << 32) | 812345u) &&
              agxw_g17_ddi_prewarm_detail(300, 300, UINT64_C(1) << 31, UINT64_C(1) << 40) ==
                  UINT64_C(0xffffffffffffffff) &&
              agxw_g17_ddi_pool_detail(41, 0, 0) == (UINT64_C(41) << 56) &&
              agxw_g17_ddi_pool_detail(1000, 1000, UINT64_C(1) << 50) == UINT64_C(0xffffffffffffffff),
          "A7: pool and prewarm details pack their fields and saturate instead of wrapping");
    agxw_g17_ddi_journal_record(&journal, AGXW_G17_DDI_START, AGXW_G17_REASON_JOB_POOL, 0, 0,
                                agxw_g17_ddi_prewarm_detail(1, 41, UINT64_C(0x2e58000), 812345));
    agxw_g17_ddi_journal_record(&journal, AGXW_G17_DDI_JOB_OPEN, AGXW_G17_REASON_JOB_POOL, 0,
                                1u | (5u << 8) | (1u << 16), agxw_g17_ddi_pool_detail(39, 2, 1234));
    agxw_g17_ddi_journal_record(&journal, AGXW_G17_DDI_NOTIFY, AGXW_G17_REASON_FENCE_REFUSED,
                                AGXW_G17_FENCE_STALE, 1, ((uint64_t)5 << 32) | 4);
    agxw_g17_ddi_journal_record(&journal, AGXW_G17_DDI_SUBMIT, AGXW_G17_REASON_FENCE_REFUSED,
                                AGXW_G17_FENCE_REPEATED, 1u | (5u << 8) | (1u << 16),
                                ((uint64_t)2 << 32) | 2);
    /* The security-fix entries (F1b, F1c, F3), decoded by run.py. */
    agxw_g17_ddi_journal_record(&journal, AGXW_G17_DDI_BUILD_PAGING,
                                AGXW_G17_REASON_DRIVER_RANGE_SKIP, 0, 0,
                                UINT64_C(0x1000400000) | ((uint64_t)1792 << 42));
    agxw_g17_ddi_journal_record(&journal, AGXW_G17_DDI_BUILD_PAGING, AGXW_G17_REASON_REASSERTED,
                                0, 1u | (5u << 8), ((uint64_t)2 << 32) | 6);
    agxw_g17_ddi_journal_record(&journal, AGXW_G17_DDI_DESTROY_DEVICE,
                                AGXW_G17_REASON_REDIRECTED, 0, 1u | (5u << 8),
                                UINT64_C(0x50008000d0001));
    agxw_g17_ddi_journal_record(&journal, AGXW_G17_DDI_SERVICE, AGXW_G17_REASON_JOB_FAULTED, -9,
                                1u | (5u << 8), ((uint64_t)18 << 32) | 0x77u);
    snprintf(path, sizeof(path), "%s/journal.bin", dir);
    f = fopen(path, "wb");
    check(f != NULL && fwrite(&journal, sizeof(journal), 1, f) == 1, "journal.bin written");
    if (f)
        fclose(f);
    agxw_g17_ddi_journal_record(NULL, 1, 0, 0, 0, 0);
    journal.magic = 0;
    agxw_g17_ddi_journal_record(&journal, 1, 0, 0, 0, 0);
    check(journal.total == 83, "D1: recording into a NULL or uninitialised journal does nothing");
}

/* A8 (boot 93, 0x119/1 on fence 2): the G17 path may report only the oldest
 * outstanding G17 fence, only once, and only when it is newer than every
 * fence dxgkrnl was told completed; and a CPU-completed fence never overtakes
 * an outstanding G17 fence. */
static void test_a8_fences(void)
{
    static struct agxw_vm_g17_fence_ring ring;
    struct agxw_vm_g17_fence head, *f;
    uint32_t completed = 1; /* the paging fence before the triangle */
    uint64_t snap;

    memset(&ring, 0, sizeof(ring));
    check(agxw_vm_g17_fence_push(&ring, 2, 1, AGXW_VM_G17_FENCE_PUBLISHED) == 0 &&
              agxw_vm_g17_fence_report(&ring, completed, &head) == AGXW_VM_G17_REPORT_WAIT,
          "A8: fence 2 published; nothing is reported while it runs");
    snap = agxw_vm_g17_fence_snapshot(&ring);
    check(snap == ((UINT64_C(1) << 32) | 2) && agxw_vm_g17_fence_holds(snap, 3) &&
              !agxw_vm_g17_fence_holds(snap, 1) && !agxw_vm_g17_fence_holds(0, 3),
          "A8: a paging fence 3 waits behind running fence 2; an older one does not; none when idle");
    check(agxw_vm_g17_fence_admissible(&ring, 2) != 0 &&
              agxw_vm_g17_fence_push(&ring, 2, 1, AGXW_VM_G17_FENCE_QUEUED) == -2 &&
              agxw_vm_g17_fence_push(&ring, 1, 1, AGXW_VM_G17_FENCE_QUEUED) == -2 &&
              ring.count == 1 && agxw_vm_g17_fence_live(&ring, 1) == 1,
          "A8: a resubmitted fence 2, or an older fence, is refused and the ring is unchanged");
    f = agxw_vm_g17_fence_find(&ring, 2, 1);
    f->state = AGXW_VM_G17_FENCE_RETIRED;
    check(agxw_vm_g17_fence_report(&ring, completed, &head) == AGXW_VM_G17_REPORT_SEND &&
              head.fence == 2 && agxw_vm_g17_fence_pop(&ring, 2) == 0 &&
              agxw_vm_g17_fence_report(&ring, 2, &head) == AGXW_VM_G17_REPORT_WAIT &&
              !agxw_vm_g17_fence_holds(agxw_vm_g17_fence_snapshot(&ring), 3),
          "A8: retired fence 2 is reported once, then popped; paging fence 3 may go");
    completed = 3;
    check(agxw_vm_g17_fence_admissible(&ring, 2) != 0 &&
              agxw_vm_g17_fence_push(&ring, 4, 1, AGXW_VM_G17_FENCE_PUBLISHED) == 0 &&
              agxw_vm_g17_fence_push(&ring, 5, 1, AGXW_VM_G17_FENCE_QUEUED) == 0,
          "A8: fence 2 stays refused after it was reported; 4 and 5 are accepted");
    agxw_vm_g17_fence_find(&ring, 4, 1)->state = AGXW_VM_G17_FENCE_RETIRED;
    check(agxw_vm_g17_fence_report(&ring, 6, &head) == AGXW_VM_G17_REPORT_STALE && head.fence == 4 &&
              agxw_vm_g17_fence_report(&ring, 4, &head) == AGXW_VM_G17_REPORT_STALE &&
              agxw_vm_g17_fence_report(&ring, completed, &head) == AGXW_VM_G17_REPORT_SEND,
          "A8: a retired fence at or below the last completed one is STALE, never sent");
    ring.entries[ring.head].state = AGXW_VM_G17_FENCE_FAULTED; /* fence 4, retired above */
    check(agxw_vm_g17_fence_report(&ring, 4, &head) == AGXW_VM_G17_REPORT_STALE &&
              agxw_vm_g17_fence_pop(&ring, 4) == 0 &&
              agxw_vm_g17_fence_drop(&ring, AGXW_VM_G17_ALL_SLOTS) == 1 &&
              agxw_vm_g17_fence_report(&ring, 4, &head) == AGXW_VM_G17_REPORT_DROP &&
              head.fence == 5,
          "A8: a stale fault is not sent either; a dropped head is popped, never reported");
    memset(&ring, 0, sizeof(ring));
    check(agxw_vm_g17_fence_push(&ring, UINT32_C(0xffffffff), 1, AGXW_VM_G17_FENCE_QUEUED) == 0 &&
              agxw_vm_g17_fence_push(&ring, 0, 1, AGXW_VM_G17_FENCE_QUEUED) == 0 &&
              agxw_vm_g17_fence_push(&ring, UINT32_C(0xfffffffe), 1, AGXW_VM_G17_FENCE_QUEUED) == -2 &&
              agxw_vm_g17_fence_holds(agxw_vm_g17_fence_snapshot(&ring), 1) &&
              !agxw_vm_g17_fence_holds(agxw_vm_g17_fence_snapshot(&ring), UINT32_C(0xfffffff0)),
          "A8: fence order is modular: 0 follows 0xffffffff, 0xfffffffe is refused after them");
}

/* A9 (boot 95: JOB_SUBMIT fence 2, then a TDR with nothing journaled): a
 * host replay of the km service pass's timing. As AgxwG17rSyncOutstanding,
 * the probe follows the fence ring's head after every push and pop; as
 * AgxwG17rServiceSlotLocked, each pass hands it the job's service result;
 * as AgxwG17rStallLocked, it journals the first pass after the job's
 * journaled JOB_SUBMIT and a STALL at each threshold. Times are 100 ns
 * ticks; the poll runs every 2 ms. journal-a9.bin goes to the decoder. */
#define A9_MS UINT64_C(10000)
/* agxw_g17_job_service results (agxw_agx3_job.h) */
#define A9_PENDING 1
#define A9_RETIRED 2
#define A9_WHERE(fence) (1u | (5u << 8) | (((fence) & 0xffffu) << 16))
static struct agxw_g17_ddi_journal a9_journal;
static struct agxw_vm_g17_fence_ring a9_ring;
static struct agxw_g17_stall_probe a9_probe;
static int a9_first_pass_due;
static unsigned a9_stalls;

static void a9_sync(uint64_t now)
{
    const struct agxw_vm_g17_fence *h = a9_ring.count ? &a9_ring.entries[a9_ring.head] : NULL;
    agxw_g17_stall_follow(&a9_probe, h != NULL, h ? h->fence : 0u, h ? h->slot : 0u, now);
}

/* One service pass at `now`; `serviced_fence` 0 when the job was not
 * serviced (nothing in flight). Returns the thresholds crossed. */
static uint32_t a9_pass(uint64_t now, uint32_t serviced_fence, int32_t result,
                        const struct agxw_g17_stall_progress *progress)
{
    uint32_t elapsed = 0, crossed;

    if (serviced_fence != 0u)
        agxw_g17_stall_serviced(&a9_probe, 1, serviced_fence, result);
    if (!a9_probe.armed)
        return 0;
    crossed = agxw_g17_stall_pass(&a9_probe, now, &elapsed);
    if (a9_first_pass_due && a9_probe.fence == 2u)
    {
        a9_first_pass_due = 0;
        agxw_g17_ddi_journal_record(&a9_journal, AGXW_G17_DDI_SERVICE, AGXW_G17_REASON_OK,
                                    agxw_g17_ddi_stall_status(&a9_probe, elapsed),
                                    A9_WHERE(a9_probe.fence), agxw_g17_ddi_stall_detail(progress));
    }
    if (crossed != 0u)
    {
        a9_stalls++;
        agxw_g17_ddi_journal_record(&a9_journal, AGXW_G17_DDI_SERVICE, AGXW_G17_REASON_STALL,
                                    agxw_g17_ddi_stall_status(&a9_probe, elapsed),
                                    A9_WHERE(a9_probe.fence), agxw_g17_ddi_stall_detail(progress));
    }
    return crossed;
}

static void test_a9_stall(const char *dir)
{
    /* TA consumed and stamped, the fragment not: the shape of a draw stuck
     * in its fragment pass. And a retired generation whose notify never ran. */
    static const struct agxw_g17_stall_progress stuck = {
        .stage = 18 /* DRAW_POLL */, .phase = 2, .generation = 1, .polls = 350,
        .outer = {3, 3, 4}, .outer_head = 4, .inner = {4, 4, 4, 1, 1, 4}, .inner_head = 4,
        .ta_stamp = 0x100, .fragment_stamp = 0, .expected_stamp = 0x100, .submitted = 2,
        .completed = 1, .linked = 1, .ta_end = 0x123456789, .signalled = 0x400};
    static const struct agxw_g17_stall_progress done = {
        .stage = 21 /* DONE */, .phase = 0, .generation = 1, .polls = 9,
        .outer = {4, 4, 4}, .outer_head = 4, .inner = {4, 4, 4, 4, 4, 4}, .inner_head = 4,
        .ta_stamp = 0x100, .fragment_stamp = 0x100, .expected_stamp = 0x100, .submitted = 2,
        .completed = 2, .linked = 0, .ta_end = 0x123456789, .signalled = 0xc00};
    const uint64_t t0 = 1000u * A9_MS;
    uint32_t at[8] = {0}, passes_at[8] = {0}, crossed, elapsed = 0, n = 0;
    int32_t result_at[8] = {0};
    char path[1024];
    FILE *f;

    check(agxw_g17_ddi_stall_detail(&stuck) == UINT64_C(0x03030444411494ad) &&
              agxw_g17_ddi_stall_detail(&done) == UINT64_C(0x040404444444a8f3) &&
              agxw_g17_ddi_stall_detail(NULL) == 0,
          "A9: the stall detail packs outer bytes, inner nibbles, stage, phase, stamps, TA end, "
          "scheduler and signalled bits");
    memset(&a9_probe, 0, sizeof(a9_probe));
    a9_probe.armed = 1, a9_probe.last_result = AGXW_G17_STALL_UNSERVICED;
    a9_probe.passes = 5000;
    check(agxw_g17_ddi_stall_status(&a9_probe, 70000) == (int32_t)UINT32_C(0xffffffff) &&
              agxw_g17_stall_pass(NULL, 0, &elapsed) == 0 && elapsed == 0,
          "A9: status saturates elapsed_ms, passes, and an unserviced result reads 0xf");

    agxw_g17_ddi_journal_init(&a9_journal);
    memset(&a9_ring, 0, sizeof(a9_ring));
    memset(&a9_probe, 0, sizeof(a9_probe));
    a9_first_pass_due = 1, a9_stalls = 0;
    /* Boot 95: fence 2 published at t0; the 2 ms poll runs. A submit of fence
     * 3 queues behind it at +1000 ms; the job never retires before +2000 ms. */
    agxw_vm_g17_fence_push(&a9_ring, 2, 1, AGXW_VM_G17_FENCE_PUBLISHED);
    a9_sync(t0);
    for (uint32_t ms = 2; ms < 2000u; ms += 2u)
    {
        if (ms == 1000u)
        {
            agxw_vm_g17_fence_push(&a9_ring, 3, 1, AGXW_VM_G17_FENCE_QUEUED);
            a9_sync(t0 + 1000u * A9_MS + 1u);
        }
        if (ms == 1200u)
            agxw_g17_stall_serviced(&a9_probe, 1, 99, A9_RETIRED);
        crossed = a9_pass(t0 + ms * A9_MS, 2, A9_PENDING, &stuck);
        if (crossed != 0u && n < 8u)
            at[n] = ms, passes_at[n] = a9_probe.passes, result_at[n++] = a9_probe.last_result;
    }
    check(n == 2 && at[0] == 700u && passes_at[0] == 350u && at[1] == 1500u &&
              passes_at[1] == 750u && result_at[0] == A9_PENDING && result_at[1] == A9_PENDING &&
              a9_probe.marks == (AGXW_G17_STALL_FIRST | AGXW_G17_STALL_SECOND) &&
              a9_probe.serviced == 999u,
          "A9: fence 2 stuck: STALL once at 700 ms (pass 350) and once at 1500 ms (pass 750), "
          "PENDING, never again; a fence queued behind it or another fence's result changes "
          "nothing (got %u: %u ms, %u ms)", n, at[0], at[1]);
    /* +2100: the job retires; its notify pops fence 2. Fence 3 becomes the
     * head; the poll stalls 1.6 s before its next pass. */
    a9_pass(t0 + 2100u * A9_MS, 2, A9_RETIRED, &done);
    agxw_vm_g17_fence_find(&a9_ring, 2, 1)->state = AGXW_VM_G17_FENCE_RETIRED;
    agxw_vm_g17_fence_pop(&a9_ring, 2);
    a9_sync(t0 + 2100u * A9_MS);
    check(a9_probe.armed && a9_probe.fence == 3u && a9_probe.marks == 0u &&
              a9_probe.passes == 0u && a9_probe.last_result == AGXW_G17_STALL_UNSERVICED,
          "A9: the next head re-arms the probe from the pop");
    crossed = a9_pass(t0 + 3700u * A9_MS, 0, 0, &stuck);
    check(crossed == (AGXW_G17_STALL_FIRST | AGXW_G17_STALL_SECOND) && a9_stalls == 3u &&
              a9_pass(t0 + 3702u * A9_MS, 0, 0, &stuck) == 0u && a9_stalls == 3u,
          "A9: a pass 1.6 s late reports both thresholds in one STALL record, then nothing");
    agxw_vm_g17_fence_find(&a9_ring, 3, 1)->state = AGXW_VM_G17_FENCE_RETIRED;
    agxw_vm_g17_fence_pop(&a9_ring, 3);
    a9_sync(t0 + 3710u * A9_MS);
    check(!a9_probe.armed && a9_pass(t0 + 3712u * A9_MS, 0, 0, &stuck) == 0u &&
              a9_probe.passes == 0u && a9_stalls == 3u,
          "A9: an empty ring disarms the probe: passes are not counted, nothing is journaled");
    /* Fence 4 retires on the first pass but its notify never runs. */
    agxw_vm_g17_fence_push(&a9_ring, 4, 1, AGXW_VM_G17_FENCE_PUBLISHED);
    a9_sync(t0 + 4000u * A9_MS);
    n = 0;
    for (uint32_t ms = 4002; ms <= 4800u; ms += 2u)
    {
        crossed = a9_pass(t0 + ms * A9_MS, ms == 4002u ? 4u : 0u, A9_RETIRED, &done);
        if (crossed != 0u && n < 8u)
            at[n] = ms, passes_at[n] = a9_probe.passes, result_at[n++] = a9_probe.last_result;
    }
    check(n == 1 && at[0] == 4700u && passes_at[0] == 350u &&
              result_at[0] == A9_RETIRED && a9_probe.serviced == 1u,
          "A9: a retired head whose notify never runs still stalls at 700 ms, last service RETIRED");
    /* A relocated head (DestroyDevice moved its job to a retained slot)
     * keeps its clock and marks. */
    agxw_g17_stall_follow(&a9_probe, 1, 4, 64, t0 + 4900u * A9_MS);
    check(a9_probe.armed && a9_probe.slot == 64u && a9_probe.marks == AGXW_G17_STALL_FIRST &&
              a9_probe.since == t0 + 4000u * A9_MS,
          "A9: the same head on another slot keeps its time and marks");
    snprintf(path, sizeof(path), "%s/journal-a9.bin", dir);
    f = fopen(path, "wb");
    check(f != NULL && fwrite(&a9_journal, sizeof(a9_journal), 1, f) == 1 && a9_journal.total == 5,
          "journal-a9.bin written: one first-pass record and four STALL records");
    if (f)
        fclose(f);
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    test_root_bits();
    test_profile();
    test_context_private();
    test_submit_private();
    test_pick_context();
    test_plan();
    test_ttbat();
    test_journal(argv[1]);
    test_f1a_reservation();
    test_f1b_leaf_guard();
    test_f1cd_objects();
    test_f2_fences();
    test_a8_fences();
    test_a9_stall(argv[1]);
    test_f3_destroy();
    test_f4_detail();
    printf("RESULT %s %d\n", failures ? "FAIL" : "PASS", checks);
    return failures ? 1 : 0;
}
