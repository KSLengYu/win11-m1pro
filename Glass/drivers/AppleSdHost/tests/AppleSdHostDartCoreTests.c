/* SPDX-License-Identifier: MIT */
#include "../AppleSdHostDartCore.h"

#include <stdio.h>
#include <string.h>

#define REG_WORDS (0x1800u / 4u)

struct fixture {
    uint32_t registers[REG_WORDS];
    uint32_t writes;
    uint32_t enable_writes;
    uint32_t disable_writes;
    uint32_t tlb_busy_reads;
    int tlb_command_written;
    int corrupt_tcr_readback;
};

static int failures;

static void check(int condition, const char *message)
{
    if (!condition) {
        fprintf(stderr, "AppleSdHostDartCore: FAIL: %s\n", message);
        ++failures;
    }
}

static int read32(void *context, uint32_t offset, uint32_t *value)
{
    struct fixture *fixture = context;

    if (value == NULL || (offset & 3u) != 0u || offset / 4u >= REG_WORDS)
        return -1;
    if (offset == NTASI_SD_DART_TLB_COMMAND && fixture->tlb_command_written &&
        fixture->tlb_busy_reads != 0u) {
        --fixture->tlb_busy_reads;
        *value = NTASI_SD_DART_TLB_BUSY;
        return 0;
    }
    *value = fixture->registers[offset / 4u];
    if (fixture->corrupt_tcr_readback &&
        offset == NTASI_SD_DART_TCR_BASE + 4u &&
        *value == NTASI_SD_DART_TCR_FULL_BYPASS)
        *value = NTASI_SD_DART_TCR_TRANSLATE;
    return 0;
}

static int write32(void *context, uint32_t offset, uint32_t value)
{
    struct fixture *fixture = context;

    if ((offset & 3u) != 0u || offset / 4u >= REG_WORDS)
        return -1;
    ++fixture->writes;
    if (offset == NTASI_SD_DART_ENABLE_STREAMS)
        ++fixture->enable_writes;
    if (offset == NTASI_SD_DART_DISABLE_STREAMS)
        ++fixture->disable_writes;
    if (offset == NTASI_SD_DART_TLB_COMMAND)
        fixture->tlb_command_written = 1;
    fixture->registers[offset / 4u] = value;
    return 0;
}

static int barrier(void *context)
{
    (void)context;
    return 0;
}

static void init_fixture(struct fixture *fixture,
                         struct ntasi_sd_dart_io *io)
{
    memset(fixture, 0, sizeof(*fixture));
    fixture->registers[NTASI_SD_DART_PARAMS0 / 4u] =
        NTASI_SD_DART_PAGE_SHIFT <<
        NTASI_SD_DART_PARAMS0_PAGE_SHIFT_SHIFT;
    fixture->registers[NTASI_SD_DART_PARAMS4 / 4u] =
        NTASI_SD_DART_PARAMS4_FULL_BYPASS;
    fixture->registers[NTASI_SD_DART_PARAMS8 / 4u] =
        42u << NTASI_SD_DART_PARAMS8_PA_WIDTH_SHIFT;
    fixture->registers[NTASI_SD_DART_PARAMSC / 4u] = 256u;
    io->context = fixture;
    io->read32 = read32;
    io->write32 = write32;
    io->barrier = barrier;
}

static void test_read_only_probe(void)
{
    struct fixture fixture;
    struct ntasi_sd_dart_io io;
    struct ntasi_sd_dart_snapshot snapshot;

    init_fixture(&fixture, &io);
    check(ntasi_sd_dart_probe(&snapshot, &io, 1u) == NTASI_SD_DART_OK,
          "valid T8110 probe succeeds");
    check(snapshot.valid && snapshot.sid_count == 256u &&
              snapshot.page_shift == 14u && snapshot.pa_width == 42u,
          "probe decodes the measured geometry");
    check(fixture.writes == 0u, "probe performs no writes");

    fixture.registers[NTASI_SD_DART_PARAMS4 / 4u] = 0u;
    check(ntasi_sd_dart_probe(&snapshot, &io, 1u) ==
              NTASI_SD_DART_ERR_UNSUPPORTED,
          "full bypass support is mandatory");
    check(fixture.writes == 0u, "unsupported probe remains read-only");
}

static void test_probe_rejects_live_or_faulted_state(void)
{
    struct fixture fixture;
    struct ntasi_sd_dart_io io;
    struct ntasi_sd_dart_snapshot snapshot;

    init_fixture(&fixture, &io);
    fixture.registers[(NTASI_SD_DART_TTBR_BASE + 4u) / 4u] =
        NTASI_SD_DART_TTBR_VALID;
    check(ntasi_sd_dart_probe(&snapshot, &io, 1u) ==
              NTASI_SD_DART_ERR_LIVE,
          "valid inherited translation root is rejected");

    init_fixture(&fixture, &io);
    fixture.registers[NTASI_SD_DART_ENABLE_STREAMS / 4u] = 1u << 1;
    fixture.registers[(NTASI_SD_DART_TCR_BASE + 4u) / 4u] =
        NTASI_SD_DART_TCR_TRANSLATE;
    check(ntasi_sd_dart_probe(&snapshot, &io, 1u) ==
              NTASI_SD_DART_ERR_LIVE,
          "enabled translating stream is rejected");

    init_fixture(&fixture, &io);
    fixture.registers[NTASI_SD_DART_ERROR / 4u] =
        NTASI_SD_DART_ERROR_FLAG;
    check(ntasi_sd_dart_probe(&snapshot, &io, 1u) ==
              NTASI_SD_DART_ERR_FAULT,
          "latched DART fault is rejected");
    check(fixture.writes == 0u, "unsafe probes perform no writes");
}

static void test_probe_accepts_existing_full_bypass(void)
{
    struct fixture fixture;
    struct ntasi_sd_dart_io io;
    struct ntasi_sd_dart_snapshot snapshot;

    init_fixture(&fixture, &io);
    fixture.registers[NTASI_SD_DART_ENABLE_STREAMS / 4u] = 1u << 1;
    fixture.registers[(NTASI_SD_DART_TCR_BASE + 4u) / 4u] =
        NTASI_SD_DART_TCR_FULL_BYPASS;
    check(ntasi_sd_dart_probe(&snapshot, &io, 1u) == NTASI_SD_DART_OK &&
              snapshot.preexisting_bypass == 1u &&
              snapshot.stream_enabled == 1u,
          "dedicated stream's existing full-bypass state is adoptable");
}

static void test_enable_and_disable(void)
{
    struct fixture fixture;
    struct ntasi_sd_dart_io io;
    struct ntasi_sd_dart_domain domain;

    init_fixture(&fixture, &io);
    fixture.tlb_busy_reads = 2u;
    check(ntasi_sd_dart_enable_bypass(&domain, &io, 1, 1u, 32u) ==
              NTASI_SD_DART_OK,
          "bypass transition succeeds");
    check(domain.bypass_enabled == 1 && fixture.enable_writes == 1u &&
              fixture.disable_writes == 1u,
          "stream is enabled only after one fail-closed transition");
    check(fixture.registers[(NTASI_SD_DART_TCR_BASE + 4u) / 4u] ==
              NTASI_SD_DART_TCR_FULL_BYPASS &&
              fixture.registers[(NTASI_SD_DART_TTBR_BASE + 4u) / 4u] == 0u,
          "bypass has no translation root");
    check(ntasi_sd_dart_disable(&domain, &io, 1, 1u, 32u) ==
              NTASI_SD_DART_OK,
          "teardown blocks the stream");
    check(domain.bypass_enabled == 0 &&
              fixture.registers[(NTASI_SD_DART_TCR_BASE + 4u) / 4u] == 0u,
          "teardown leaves TCR blocked");
}

static void test_fail_closed_gates(void)
{
    struct fixture fixture;
    struct ntasi_sd_dart_io io;
    struct ntasi_sd_dart_domain domain;

    init_fixture(&fixture, &io);
    check(ntasi_sd_dart_enable_bypass(&domain, &io, 0, 1u, 32u) ==
              NTASI_SD_DART_ERR_BUS_MASTER_ACTIVE,
          "active PCI bus mastering rejects the transition");
    check(fixture.writes == 0u, "bus-master rejection performs no writes");

    fixture.registers[NTASI_SD_DART_PROTECT / 4u] =
        NTASI_SD_DART_PROTECT_TCR_TTBR;
    check(ntasi_sd_dart_enable_bypass(&domain, &io, 1, 1u, 32u) ==
              NTASI_SD_DART_ERR_PROTECTED,
          "protected TCR/TTBR reject the transition");
    check(fixture.writes == 0u, "protected rejection performs no writes");
}

static void test_readback_failure_rolls_back(void)
{
    struct fixture fixture;
    struct ntasi_sd_dart_io io;
    struct ntasi_sd_dart_domain domain;

    init_fixture(&fixture, &io);
    fixture.corrupt_tcr_readback = 1;
    check(ntasi_sd_dart_enable_bypass(&domain, &io, 1, 1u, 32u) ==
              NTASI_SD_DART_ERR_READBACK,
          "bad bypass readback returns the originating error");
    check(domain.rollback_status == NTASI_SD_DART_OK &&
              domain.bypass_enabled == 0,
          "bad readback rolls back successfully");
    check(fixture.registers[(NTASI_SD_DART_TCR_BASE + 4u) / 4u] == 0u &&
              fixture.registers[(NTASI_SD_DART_TTBR_BASE + 4u) / 4u] == 0u &&
              fixture.enable_writes == 0u,
          "rollback proves a blocked, never-enabled stream");
}

struct t6000_fixture {
    uint32_t registers[0x400u / 4u];
    uint32_t writes;
    uint32_t flush_writes;
    uint32_t busy_reads;
    int flush_written;
    int corrupt_ttbr_rb;
};

static int t6000_read32(void *context, uint32_t offset, uint32_t *value)
{
    struct t6000_fixture *f = context;

    if (value == NULL || (offset & 3u) != 0u || offset >= 0x400u)
        return -1;
    if (offset == NTASI_SD_DART_T6000_TLB_CMD && f->flush_written &&
        f->busy_reads != 0u) {
        --f->busy_reads;
        *value = NTASI_SD_DART_T6000_TLB_BUSY;
        return 0;
    }
    *value = f->registers[offset / 4u];
    if (f->corrupt_ttbr_rb && offset == NTASI_SD_DART_T6000_TTBR_BASE + 0x10u &&
        *value != UINT32_C(0x80012340))
        *value ^= 1u;
    return 0;
}

static int t6000_write32(void *context, uint32_t offset, uint32_t value)
{
    struct t6000_fixture *f = context;

    if ((offset & 3u) != 0u || offset >= 0x400u)
        return -1;
    ++f->writes;
    if (offset == NTASI_SD_DART_T6000_TLB_CMD &&
        (value & NTASI_SD_DART_T6000_TLB_FLUSH_SID) != 0u) {
        ++f->flush_writes;
        f->flush_written = 1;
    }
    f->registers[offset / 4u] = value;
    return 0;
}

static void test_t6000_dynamic_dart(void)
{
    static uint64_t l1[NTASI_SD_DART_T6000_ENTRIES];
    static uint64_t msi_l2[NTASI_SD_DART_T6000_ENTRIES];
    static uint64_t dma_l2[NTASI_SD_DART_T6000_ENTRIES];
    struct t6000_fixture f;
    struct ntasi_sd_dart_io io;
    struct ntasi_sd_dart_t6000_domain dom;
    struct ntasi_sdhost_sg_element in_sg[3];
    struct ntasi_sdhost_sg_element out_sg[3];
    uint64_t adma_iova = 0u;
    uint32_t orig_ttbr0 = UINT32_C(0x80012340);
    uint32_t orig_tcr = NTASI_SD_DART_T6000_TCR_TRANSLATE;
    uint32_t orig_en = UINT32_C(0x00000002);
    uint64_t l1_pa = UINT64_C(0x10010000000);
    uint64_t msi_pa = UINT64_C(0x10010004000);
    uint64_t dma_pa = UINT64_C(0x10010008000);

    memset(&f, 0, sizeof(f));
    f.registers[(NTASI_SD_DART_T6000_TTBR_BASE + 0x10u) / 4u] = orig_ttbr0;
    f.registers[(NTASI_SD_DART_T6000_TCR_BASE + 4u) / 4u] = orig_tcr;
    f.registers[NTASI_SD_DART_T6000_STREAMS_ENABLE / 4u] = orig_en;
    io.context = &f;
    io.read32 = t6000_read32;
    io.write32 = t6000_write32;
    io.barrier = barrier;

    /* 41-bit T6000 PA PTE encoding check */
    check(ntasi_sd_dart_t6000_pte(UINT64_C(0x10012344000)) ==
              ((UINT64_C(0xfff) << 40) |
               (((UINT64_C(0x10012344000) >> 14) & UINT64_C(0x3fffffff)) << 10) |
               UINT64_C(1)),
          "T6000 PTE encodes 41-bit physical page");

    /* Locked DART fails closed with zero writes */
    f.registers[NTASI_SD_DART_T6000_CONFIG / 4u] =
        NTASI_SD_DART_T6000_CONFIG_LOCK;
    check(ntasi_sd_dart_t6000_enable(&dom, &io, 1, 1u, l1, l1_pa,
                                     msi_l2, msi_pa, dma_l2, dma_pa, 32u) ==
              NTASI_SD_DART_ERR_PROTECTED &&
              f.writes == 0u,
          "locked T6000 DART rejects enable without writes");

    /* Readback corruption rolls back saved TTBR/TCR/STREAMS_ENABLE */
    f.registers[NTASI_SD_DART_T6000_CONFIG / 4u] = 0u;
    f.corrupt_ttbr_rb = 1;
    l1_pa = UINT64_C(0x00110000000);
    msi_pa = UINT64_C(0x00110004000);
    dma_pa = UINT64_C(0x00110008000);
    check(ntasi_sd_dart_t6000_enable(&dom, &io, 1, 1u, l1, l1_pa,
                                     msi_l2, msi_pa, dma_l2, dma_pa, 32u) ==
              NTASI_SD_DART_ERR_READBACK &&
              f.registers[(NTASI_SD_DART_T6000_TTBR_BASE + 0x10u) / 4u] ==
                  orig_ttbr0 &&
              f.registers[(NTASI_SD_DART_T6000_TCR_BASE + 4u) / 4u] ==
                  orig_tcr &&
              f.registers[NTASI_SD_DART_T6000_STREAMS_ENABLE / 4u] == orig_en,
          "T6000 enable readback mismatch restores original stream");

    /* Successful enable (with l1_pa within 31-bit >>12 TTBR field) */
    f.corrupt_ttbr_rb = 0;
    f.busy_reads = 1u;
    f.registers[(NTASI_SD_DART_T6000_TTBR_BASE + 0x10u) / 4u] = orig_ttbr0;
    /* Use a realistic <=43-bit PA whose >>12 fits TTBR[30:0] */
    l1_pa = UINT64_C(0x00110000000);
    msi_pa = UINT64_C(0x00110004000);
    dma_pa = UINT64_C(0x00110008000);
    check(ntasi_sd_dart_t6000_enable(&dom, &io, 1, 1u, l1, l1_pa,
                                     msi_l2, msi_pa, dma_l2, dma_pa, 32u) ==
              NTASI_SD_DART_OK && dom.enabled == 1u,
          "T6000 dynamic DART enables cleanly");
    check(l1[0u] == ntasi_sd_dart_t6000_pte(dma_pa) &&
              l1[127u] == ntasi_sd_dart_t6000_pte(msi_pa) &&
              msi_l2[2047u] == ntasi_sd_dart_t6000_pte(UINT64_C(0xffffc000)),
          "T6000 L1 preserves MSI doorbell alongside DMA L2");

    /* Map ADMA2 descriptor spanning 2 pages + 3 scattered 41-bit SG segments */
    in_sg[0].address = UINT64_C(0x10123451000);
    in_sg[0].length = 4096u;
    in_sg[1].address = UINT64_C(0x10123463000);
    in_sg[1].length = 8192u; /* crosses 16 KiB boundary */
    in_sg[2].address = UINT64_C(0x10199990000);
    in_sg[2].length = 16384u;
    check(ntasi_sd_dart_t6000_map_transfer(
              &dom, &io, UINT64_C(0x10055553000), 8192u,
              in_sg, 3u, &adma_iova, out_sg, 32u) == NTASI_SD_DART_OK,
          "T6000 maps cross-page descriptor and 41-bit SG list");
    check(dma_l2[0u] == 0u && dma_l2[3u] == 0u,
          "T6000 guard pages stay unmapped");
    check(adma_iova == ((UINT64_C(1) << 14) | UINT64_C(0x3000)) &&
              dma_l2[1u] == ntasi_sd_dart_t6000_pte(UINT64_C(0x10055550000)) &&
              dma_l2[2u] == ntasi_sd_dart_t6000_pte(UINT64_C(0x10055554000)),
          "T6000 descriptor spans L2[1..2] with preserved page offset");
    check(out_sg[0].address == ((UINT64_C(4) << 14) | UINT64_C(0x1000)) &&
              out_sg[1].address == ((UINT64_C(5) << 14) | UINT64_C(0x3000)) &&
              out_sg[2].address == (UINT64_C(7) << 14) &&
              dom.mapped_end_slot == 8u && dom.mapped_requests == 1u &&
              dom.max_mapped_pages == 8u,
          "T6000 SG IOVAs preserve offsets and contiguous slots");

    /* Non-fault ERROR status (FLAG bit 31 clear, e.g. 0x400) is ignored. */
    f.registers[NTASI_SD_DART_T6000_ERROR / 4u] = UINT32_C(0x00000400);
    f.registers[NTASI_SD_DART_T6000_ERROR_ADDR_LO / 4u] = UINT32_C(0x12345678);
    check(ntasi_sd_dart_t6000_unmap_transfer(&dom, &io, 32u) ==
              NTASI_SD_DART_OK &&
              dom.mapped_end_slot == 0u && dom.error_count == 0u &&
              dom.last_error == 0u &&
              dma_l2[1u] == 0u && dma_l2[4u] == 0u && dma_l2[7u] == 0u &&
              msi_l2[2047u] == ntasi_sd_dart_t6000_pte(UINT64_C(0xffffc000)),
          "T6000 unmap ignores FLAG=0 status, clears DMA L2, and keeps MSI L2");

    /* Real fault (FLAG bit 31 set) is captured, cleared, and counted. */
    check(ntasi_sd_dart_t6000_map_transfer(
              &dom, &io, UINT64_C(0x10055553000), 8192u,
              in_sg, 3u, &adma_iova, out_sg, 32u) == NTASI_SD_DART_OK,
          "T6000 re-maps transfer before fault test");
    f.registers[NTASI_SD_DART_T6000_ERROR / 4u] =
        NTASI_SD_DART_ERROR_FLAG | UINT32_C(0x00000004);
    f.registers[NTASI_SD_DART_T6000_ERROR_ADDR_LO / 4u] = UINT32_C(0xdead4000);
    f.registers[NTASI_SD_DART_T6000_ERROR_ADDR_HI / 4u] = UINT32_C(0x00000000);
    check(ntasi_sd_dart_t6000_unmap_transfer(&dom, &io, 32u) ==
              NTASI_SD_DART_OK &&
              dom.mapped_end_slot == 0u && dom.error_count == 1u &&
              dom.last_error ==
                  (NTASI_SD_DART_ERROR_FLAG | UINT32_C(0x00000004)) &&
              dom.last_fault_addr == UINT64_C(0xdead4000) &&
              dma_l2[1u] == 0u && dma_l2[4u] == 0u && dma_l2[7u] == 0u &&
              msi_l2[2047u] == ntasi_sd_dart_t6000_pte(UINT64_C(0xffffc000)),
          "T6000 unmap captures FLAG=1 fault, clears DMA L2, and keeps MSI L2");

    /* Disable restores aura's saved MSI-only TTBR/TCR/STREAMS_ENABLE */
    check(ntasi_sd_dart_t6000_disable(&dom, &io, 1, 32u) == NTASI_SD_DART_OK &&
              dom.enabled == 0u &&
              f.registers[(NTASI_SD_DART_T6000_TTBR_BASE + 0x10u) / 4u] ==
                  orig_ttbr0 &&
              f.registers[(NTASI_SD_DART_T6000_TCR_BASE + 4u) / 4u] ==
                  orig_tcr &&
              f.registers[NTASI_SD_DART_T6000_STREAMS_ENABLE / 4u] == orig_en,
          "T6000 disable restores saved aura MSI-only stream state");
}

int main(void)
{
    test_read_only_probe();
    test_probe_rejects_live_or_faulted_state();
    test_probe_accepts_existing_full_bypass();
    test_enable_and_disable();
    test_fail_closed_gates();
    test_readback_failure_rolls_back();
    test_t6000_dynamic_dart();
    if (failures != 0)
        return 1;
    puts("AppleSdHostDartCore: PASS");
    return 0;
}
