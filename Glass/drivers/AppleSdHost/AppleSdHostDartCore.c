/* SPDX-License-Identifier: MIT */
#include "AppleSdHostDartCore.h"

#include <string.h>

static uint32_t sid_register(uint32_t base, uint32_t sid)
{
    return base + sid * 4u;
}

static uint32_t sid_group_register(uint32_t base, uint32_t sid)
{
    return base + (sid >> 5) * 4u;
}

static uint32_t sid_group_mask(uint32_t sid)
{
    return UINT32_C(1) << (sid & 31u);
}

static int read32(const struct ntasi_sd_dart_io *io, uint32_t offset,
                  uint32_t *value)
{
    return io->read32(io->context, offset, value) == 0
               ? NTASI_SD_DART_OK
               : NTASI_SD_DART_ERR_IO;
}

static int write32(const struct ntasi_sd_dart_io *io, uint32_t offset,
                   uint32_t value)
{
    return io->write32(io->context, offset, value) == 0
               ? NTASI_SD_DART_OK
               : NTASI_SD_DART_ERR_IO;
}

static int flush_sid(const struct ntasi_sd_dart_io *io, uint32_t sid,
                     uint32_t poll_attempts, uint32_t *poll_reads)
{
    uint32_t command;
    uint32_t poll;

    if (io->barrier(io->context) != 0)
        return NTASI_SD_DART_ERR_IO;
    if (write32(io, NTASI_SD_DART_TLB_COMMAND,
                NTASI_SD_DART_TLB_FLUSH_SID | sid) != NTASI_SD_DART_OK)
        return NTASI_SD_DART_ERR_IO;
    for (poll = 0; poll < poll_attempts; ++poll) {
        if (read32(io, NTASI_SD_DART_TLB_COMMAND, &command) !=
            NTASI_SD_DART_OK)
            return NTASI_SD_DART_ERR_IO;
        *poll_reads += 1u;
        if ((command & NTASI_SD_DART_TLB_BUSY) == 0u)
            return NTASI_SD_DART_OK;
    }
    return NTASI_SD_DART_ERR_TIMEOUT;
}

static int readback_blocked(const struct ntasi_sd_dart_io *io, uint32_t sid)
{
    uint32_t tcr;
    uint32_t ttbr;

    if (read32(io, sid_register(NTASI_SD_DART_TCR_BASE, sid), &tcr) !=
            NTASI_SD_DART_OK ||
        read32(io, sid_register(NTASI_SD_DART_TTBR_BASE, sid), &ttbr) !=
            NTASI_SD_DART_OK)
        return NTASI_SD_DART_ERR_IO;
    return tcr == 0u && ttbr == 0u ? NTASI_SD_DART_OK
                                   : NTASI_SD_DART_ERR_READBACK;
}

static int block_stream(const struct ntasi_sd_dart_io *io, uint32_t sid,
                        uint32_t poll_attempts, uint32_t *poll_reads)
{
    int clean = 1;

    if (write32(io, sid_group_register(NTASI_SD_DART_DISABLE_STREAMS, sid),
                sid_group_mask(sid)) != NTASI_SD_DART_OK)
        clean = 0;
    if (write32(io, sid_register(NTASI_SD_DART_TCR_BASE, sid), 0u) !=
        NTASI_SD_DART_OK)
        clean = 0;
    if (write32(io, sid_register(NTASI_SD_DART_TTBR_BASE, sid), 0u) !=
        NTASI_SD_DART_OK)
        clean = 0;
    if (flush_sid(io, sid, poll_attempts, poll_reads) != NTASI_SD_DART_OK)
        clean = 0;
    if (readback_blocked(io, sid) != NTASI_SD_DART_OK)
        clean = 0;
    return clean ? NTASI_SD_DART_OK : NTASI_SD_DART_ERR_ROLLBACK;
}

int ntasi_sd_dart_probe(struct ntasi_sd_dart_snapshot *snapshot,
                        const struct ntasi_sd_dart_io *io, uint32_t sid)
{
    uint32_t sid_count;
    uint32_t stream_mask;

    if (snapshot == NULL || io == NULL || io->read32 == NULL ||
        sid > NTASI_SD_DART_MAX_SID)
        return NTASI_SD_DART_ERR_ARGUMENT;
    memset(snapshot, 0, sizeof(*snapshot));
    if (read32(io, NTASI_SD_DART_PARAMS0, &snapshot->params0) != 0 ||
        read32(io, NTASI_SD_DART_PARAMS4, &snapshot->params4) != 0 ||
        read32(io, NTASI_SD_DART_PARAMS8, &snapshot->params8) != 0 ||
        read32(io, NTASI_SD_DART_PARAMSC, &snapshot->paramsc) != 0 ||
        read32(io, NTASI_SD_DART_PROTECT, &snapshot->protect) != 0 ||
        read32(io, sid_register(NTASI_SD_DART_TCR_BASE, sid),
               &snapshot->tcr) != 0 ||
        read32(io, sid_register(NTASI_SD_DART_TTBR_BASE, sid),
               &snapshot->ttbr) != 0 ||
        read32(io, NTASI_SD_DART_TLB_COMMAND,
               &snapshot->tlb_command) != 0 ||
        read32(io, sid_group_register(NTASI_SD_DART_ENABLE_STREAMS, sid),
               &snapshot->enabled_streams) != 0 ||
        read32(io, NTASI_SD_DART_ERROR, &snapshot->error) != 0 ||
        read32(io, NTASI_SD_DART_ERROR_STREAMS,
               &snapshot->error_streams) != 0)
        return NTASI_SD_DART_ERR_IO;

    snapshot->page_shift = (uint8_t)(
        (snapshot->params0 & NTASI_SD_DART_PARAMS0_PAGE_SHIFT_MASK) >>
        NTASI_SD_DART_PARAMS0_PAGE_SHIFT_SHIFT);
    snapshot->pa_width = (uint8_t)(
        (snapshot->params8 & NTASI_SD_DART_PARAMS8_PA_WIDTH_MASK) >>
        NTASI_SD_DART_PARAMS8_PA_WIDTH_SHIFT);
    sid_count = snapshot->paramsc & NTASI_SD_DART_PARAMSC_SID_COUNT_MASK;
    if (snapshot->page_shift != NTASI_SD_DART_PAGE_SHIFT ||
        snapshot->pa_width < NTASI_SD_DART_PAGE_SHIFT ||
        snapshot->pa_width > 63u || sid_count <= sid || sid_count > 256u)
        return NTASI_SD_DART_ERR_PARAMS;
    if ((snapshot->params4 & NTASI_SD_DART_PARAMS4_FULL_BYPASS) == 0u)
        return NTASI_SD_DART_ERR_UNSUPPORTED;
    if ((snapshot->protect & NTASI_SD_DART_PROTECT_TCR_TTBR) != 0u)
        return NTASI_SD_DART_ERR_PROTECTED;
    if ((snapshot->tlb_command & NTASI_SD_DART_TLB_BUSY) != 0u)
        return NTASI_SD_DART_ERR_BUSY;

    stream_mask = sid_group_mask(sid);
    snapshot->stream_enabled =
        (snapshot->enabled_streams & stream_mask) != 0u ? 1u : 0u;
    snapshot->preexisting_bypass =
        snapshot->tcr == NTASI_SD_DART_TCR_FULL_BYPASS &&
                snapshot->ttbr == 0u
            ? 1u
            : 0u;
    if ((snapshot->error & NTASI_SD_DART_ERROR_FLAG) != 0u ||
        snapshot->error_streams != 0u)
        return NTASI_SD_DART_ERR_FAULT;
    if ((snapshot->ttbr & NTASI_SD_DART_TTBR_VALID) != 0u ||
        (snapshot->tcr != 0u &&
         snapshot->tcr != NTASI_SD_DART_TCR_TRANSLATE &&
         snapshot->tcr != NTASI_SD_DART_TCR_FULL_BYPASS) ||
        (snapshot->stream_enabled != 0u &&
         snapshot->preexisting_bypass == 0u))
        return NTASI_SD_DART_ERR_LIVE;

    snapshot->sid_count = (uint16_t)sid_count;
    snapshot->sid = (uint8_t)sid;
    snapshot->valid = 1u;
    return NTASI_SD_DART_OK;
}

static int fail_after_write(struct ntasi_sd_dart_domain *domain,
                            const struct ntasi_sd_dart_io *io, uint32_t sid,
                            uint32_t poll_attempts, int failure_status)
{
    domain->failure_status = failure_status;
    domain->bypass_enabled = 0;
    domain->rollback_status = block_stream(io, sid, poll_attempts,
                                           &domain->poll_reads);
    return domain->rollback_status == NTASI_SD_DART_OK
               ? failure_status
               : NTASI_SD_DART_ERR_ROLLBACK;
}

int ntasi_sd_dart_enable_bypass(struct ntasi_sd_dart_domain *domain,
                                const struct ntasi_sd_dart_io *io,
                                int bus_master_clear, uint32_t sid,
                                uint32_t poll_attempts)
{
    uint32_t tcr;
    uint32_t ttbr;
    int status;

    if (domain == NULL || io == NULL || io->read32 == NULL ||
        io->write32 == NULL || io->barrier == NULL ||
        (bus_master_clear != 0 && bus_master_clear != 1) ||
        sid > NTASI_SD_DART_MAX_SID || poll_attempts == 0u ||
        poll_attempts > NTASI_SD_DART_MAX_POLLS)
        return NTASI_SD_DART_ERR_ARGUMENT;
    if (bus_master_clear == 0)
        return NTASI_SD_DART_ERR_BUS_MASTER_ACTIVE;

    memset(domain, 0, sizeof(*domain));
    status = ntasi_sd_dart_probe(&domain->initial, io, sid);
    if (status != NTASI_SD_DART_OK) {
        domain->failure_status = status;
        return status;
    }

    domain->writes_started = 1;
    status = block_stream(io, sid, poll_attempts, &domain->poll_reads);
    if (status != NTASI_SD_DART_OK)
        return fail_after_write(domain, io, sid, poll_attempts, status);
    if (write32(io, sid_register(NTASI_SD_DART_TCR_BASE, sid),
                NTASI_SD_DART_TCR_FULL_BYPASS) != NTASI_SD_DART_OK)
        return fail_after_write(domain, io, sid, poll_attempts,
                                NTASI_SD_DART_ERR_IO);
    if (io->barrier(io->context) != 0)
        return fail_after_write(domain, io, sid, poll_attempts,
                                NTASI_SD_DART_ERR_IO);
    if (read32(io, sid_register(NTASI_SD_DART_TCR_BASE, sid), &tcr) != 0 ||
        read32(io, sid_register(NTASI_SD_DART_TTBR_BASE, sid), &ttbr) != 0 ||
        tcr != NTASI_SD_DART_TCR_FULL_BYPASS || ttbr != 0u)
        return fail_after_write(domain, io, sid, poll_attempts,
                                NTASI_SD_DART_ERR_READBACK);
    status = flush_sid(io, sid, poll_attempts, &domain->poll_reads);
    if (status != NTASI_SD_DART_OK)
        return fail_after_write(domain, io, sid, poll_attempts, status);
    if (write32(io, sid_group_register(NTASI_SD_DART_ENABLE_STREAMS, sid),
                sid_group_mask(sid)) != NTASI_SD_DART_OK)
        return fail_after_write(domain, io, sid, poll_attempts,
                                NTASI_SD_DART_ERR_IO);

    domain->failure_status = NTASI_SD_DART_OK;
    domain->rollback_status = NTASI_SD_DART_OK;
    domain->bypass_enabled = 1;
    return NTASI_SD_DART_OK;
}

int ntasi_sd_dart_disable(struct ntasi_sd_dart_domain *domain,
                          const struct ntasi_sd_dart_io *io,
                          int bus_master_clear, uint32_t sid,
                          uint32_t poll_attempts)
{
    int status;

    if (domain == NULL || io == NULL || io->read32 == NULL ||
        io->write32 == NULL || io->barrier == NULL ||
        (bus_master_clear != 0 && bus_master_clear != 1) ||
        sid > NTASI_SD_DART_MAX_SID || poll_attempts == 0u ||
        poll_attempts > NTASI_SD_DART_MAX_POLLS)
        return NTASI_SD_DART_ERR_ARGUMENT;
    if (bus_master_clear == 0)
        return NTASI_SD_DART_ERR_BUS_MASTER_ACTIVE;

    status = block_stream(io, sid, poll_attempts, &domain->poll_reads);
    domain->bypass_enabled = 0;
    domain->rollback_status = status;
    return status;
}

/* ---- T6000 (dart,t6000 / t8020-family) dynamic 2-level page tables ---- */

static uint32_t t6000_ttbr_offset(uint32_t sid, uint32_t index)
{
    return NTASI_SD_DART_T6000_TTBR_BASE +
           sid * NTASI_SD_DART_T6000_TTBR_STRIDE + index * 4u;
}

uint64_t ntasi_sd_dart_t6000_pte(uint64_t pa)
{
    return (UINT64_C(0xfff) << 40) |
           (((pa >> NTASI_SD_DART_T6000_PAGE_SHIFT) & UINT64_C(0x3fffffff))
            << 10) |
           UINT64_C(1);
}

static int t6000_flush_sid(const struct ntasi_sd_dart_io *io, uint32_t sid,
                           uint32_t poll_attempts, uint32_t *poll_reads)
{
    uint32_t cmd = 0u;
    uint32_t poll;

    if (io->barrier(io->context) != 0)
        return NTASI_SD_DART_ERR_IO;
    if (write32(io, NTASI_SD_DART_T6000_STREAM_SELECT, UINT32_C(1) << sid) !=
        NTASI_SD_DART_OK)
        return NTASI_SD_DART_ERR_IO;
    if (write32(io, NTASI_SD_DART_T6000_TLB_CMD,
                NTASI_SD_DART_T6000_TLB_FLUSH_SID) != NTASI_SD_DART_OK)
        return NTASI_SD_DART_ERR_IO;
    for (poll = 0u; poll < poll_attempts; ++poll) {
        if (read32(io, NTASI_SD_DART_T6000_TLB_CMD, &cmd) != NTASI_SD_DART_OK)
            return NTASI_SD_DART_ERR_IO;
        *poll_reads += 1u;
        if ((cmd & NTASI_SD_DART_T6000_TLB_BUSY) == 0u)
            return NTASI_SD_DART_OK;
    }
    return NTASI_SD_DART_ERR_TIMEOUT;
}

static int t6000_clear_error(const struct ntasi_sd_dart_io *io,
                             struct ntasi_sd_dart_t6000_domain *dom)
{
    uint32_t err = 0u;
    uint32_t lo = 0u;
    uint32_t hi = 0u;

    if (read32(io, NTASI_SD_DART_T6000_ERROR, &err) != NTASI_SD_DART_OK)
        return NTASI_SD_DART_ERR_IO;
    if ((err & NTASI_SD_DART_ERROR_FLAG) != 0u) {
        (void)read32(io, NTASI_SD_DART_T6000_ERROR_ADDR_LO, &lo);
        (void)read32(io, NTASI_SD_DART_T6000_ERROR_ADDR_HI, &hi);
        if (dom != NULL) {
            dom->error_count += 1u;
            dom->last_error = err;
            dom->last_fault_addr = ((uint64_t)hi << 32) | (uint64_t)lo;
        }
        (void)write32(io, NTASI_SD_DART_T6000_ERROR, err);
    }
    return NTASI_SD_DART_OK;
}

static int t6000_restore_saved(struct ntasi_sd_dart_t6000_domain *dom,
                               const struct ntasi_sd_dart_io *io,
                               uint32_t poll_attempts)
{
    uint32_t sid = dom->sid;
    int clean = 1;

    if (write32(io, NTASI_SD_DART_T6000_STREAMS_ENABLE,
                dom->saved_streams_enable & ~(UINT32_C(1) << sid)) !=
        NTASI_SD_DART_OK)
        clean = 0;
    if (write32(io, t6000_ttbr_offset(sid, 0u), dom->saved_ttbr0) !=
        NTASI_SD_DART_OK)
        clean = 0;
    if (write32(io, t6000_ttbr_offset(sid, 1u), 0u) != NTASI_SD_DART_OK ||
        write32(io, t6000_ttbr_offset(sid, 2u), 0u) != NTASI_SD_DART_OK ||
        write32(io, t6000_ttbr_offset(sid, 3u), 0u) != NTASI_SD_DART_OK)
        clean = 0;
    if (write32(io, sid_register(NTASI_SD_DART_T6000_TCR_BASE, sid),
                dom->saved_tcr) != NTASI_SD_DART_OK)
        clean = 0;
    if (write32(io, NTASI_SD_DART_T6000_STREAMS_ENABLE,
                dom->saved_streams_enable) != NTASI_SD_DART_OK)
        clean = 0;
    if (t6000_flush_sid(io, sid, poll_attempts, &dom->poll_reads) !=
        NTASI_SD_DART_OK)
        clean = 0;
    return clean ? NTASI_SD_DART_OK : NTASI_SD_DART_ERR_ROLLBACK;
}

int ntasi_sd_dart_t6000_probe(struct ntasi_sd_dart_t6000_snapshot *snap,
                              const struct ntasi_sd_dart_io *io, uint32_t sid)
{
    if (snap == NULL || io == NULL || io->read32 == NULL || sid >= 32u)
        return NTASI_SD_DART_ERR_ARGUMENT;
    memset(snap, 0, sizeof(*snap));
    if (read32(io, NTASI_SD_DART_T6000_CONFIG, &snap->config) != 0 ||
        read32(io, sid_register(NTASI_SD_DART_T6000_TCR_BASE, sid),
               &snap->tcr) != 0 ||
        read32(io, t6000_ttbr_offset(sid, 0u), &snap->ttbr0) != 0 ||
        read32(io, NTASI_SD_DART_T6000_STREAMS_ENABLE,
               &snap->streams_enable) != 0 ||
        read32(io, NTASI_SD_DART_T6000_ERROR, &snap->error) != 0 ||
        read32(io, NTASI_SD_DART_T6000_ERROR_ADDR_LO,
               &snap->error_addr_lo) != 0 ||
        read32(io, NTASI_SD_DART_T6000_ERROR_ADDR_HI,
               &snap->error_addr_hi) != 0)
        return NTASI_SD_DART_ERR_IO;
    if ((snap->config & NTASI_SD_DART_T6000_CONFIG_LOCK) != 0u)
        return NTASI_SD_DART_ERR_PROTECTED;
    snap->valid = 1u;
    return NTASI_SD_DART_OK;
}

int ntasi_sd_dart_t6000_enable(struct ntasi_sd_dart_t6000_domain *dom,
                               const struct ntasi_sd_dart_io *io,
                               int bus_master_clear, uint32_t sid,
                               uint64_t *l1_va, uint64_t l1_pa,
                               uint64_t *msi_l2_va, uint64_t msi_l2_pa,
                               uint64_t *dma_l2_va, uint64_t dma_l2_pa,
                               uint32_t poll_attempts)
{
    struct ntasi_sd_dart_t6000_snapshot snap;
    uint32_t ttbr0_val;
    uint32_t rb_ttbr0 = 0u;
    uint32_t rb_tcr = 0u;
    uint32_t rb_en = 0u;
    uint32_t en_target;
    int status;

    if (dom == NULL || io == NULL || io->read32 == NULL ||
        io->write32 == NULL || io->barrier == NULL ||
        (bus_master_clear != 0 && bus_master_clear != 1) ||
        sid >= 32u || l1_va == NULL || msi_l2_va == NULL || dma_l2_va == NULL ||
        poll_attempts == 0u || poll_attempts > NTASI_SD_DART_MAX_POLLS)
        return NTASI_SD_DART_ERR_ARGUMENT;
    if (bus_master_clear == 0)
        return NTASI_SD_DART_ERR_BUS_MASTER_ACTIVE;
    if ((l1_pa & NTASI_SD_DART_T6000_PAGE_MASK) != 0u ||
        (msi_l2_pa & NTASI_SD_DART_T6000_PAGE_MASK) != 0u ||
        (dma_l2_pa & NTASI_SD_DART_T6000_PAGE_MASK) != 0u ||
        l1_pa >= NTASI_SD_DART_T6000_PA_LIMIT ||
        msi_l2_pa >= NTASI_SD_DART_T6000_PA_LIMIT ||
        dma_l2_pa >= NTASI_SD_DART_T6000_PA_LIMIT ||
        (l1_pa >> 12) > UINT64_C(0x7fffffff))
        return NTASI_SD_DART_ERR_PARAMS;

    status = ntasi_sd_dart_t6000_probe(&snap, io, sid);
    if (status != NTASI_SD_DART_OK)
        return status;

    memset(dom, 0, sizeof(*dom));
    dom->l1 = l1_va;
    dom->msi_l2 = msi_l2_va;
    dom->dma_l2 = dma_l2_va;
    dom->l1_pa = l1_pa;
    dom->msi_l2_pa = msi_l2_pa;
    dom->dma_l2_pa = dma_l2_pa;
    dom->saved_ttbr0 = snap.ttbr0;
    dom->saved_tcr = snap.tcr;
    dom->saved_streams_enable = snap.streams_enable;
    dom->sid = sid;

    memset(l1_va, 0, NTASI_SD_DART_T6000_PAGE_SIZE);
    memset(msi_l2_va, 0, NTASI_SD_DART_T6000_PAGE_SIZE);
    memset(dma_l2_va, 0, NTASI_SD_DART_T6000_PAGE_SIZE);
    l1_va[NTASI_SD_DART_T6000_DMA_L1_INDEX] =
        ntasi_sd_dart_t6000_pte(dma_l2_pa);
    l1_va[NTASI_SD_DART_T6000_MSI_L1_INDEX] =
        ntasi_sd_dart_t6000_pte(msi_l2_pa);
    msi_l2_va[NTASI_SD_DART_T6000_MSI_L2_INDEX] =
        ntasi_sd_dart_t6000_pte(NTASI_SD_DART_T6000_MSI_DOORBELL_PA);
    if (io->barrier(io->context) != 0)
        return NTASI_SD_DART_ERR_IO;

    ttbr0_val = NTASI_SD_DART_T6000_TTBR_VALID | (uint32_t)(l1_pa >> 12);
    en_target = snap.streams_enable | (UINT32_C(1) << sid);

    if (write32(io, NTASI_SD_DART_T6000_STREAMS_ENABLE,
                snap.streams_enable & ~(UINT32_C(1) << sid)) !=
        NTASI_SD_DART_OK) {
        (void)t6000_restore_saved(dom, io, poll_attempts);
        return NTASI_SD_DART_ERR_IO;
    }
    (void)t6000_clear_error(io, NULL);
    (void)t6000_flush_sid(io, sid, poll_attempts, &dom->poll_reads);

    if (write32(io, t6000_ttbr_offset(sid, 0u), ttbr0_val) != NTASI_SD_DART_OK ||
        write32(io, t6000_ttbr_offset(sid, 1u), 0u) != NTASI_SD_DART_OK ||
        write32(io, t6000_ttbr_offset(sid, 2u), 0u) != NTASI_SD_DART_OK ||
        write32(io, t6000_ttbr_offset(sid, 3u), 0u) != NTASI_SD_DART_OK ||
        write32(io, sid_register(NTASI_SD_DART_T6000_TCR_BASE, sid),
                NTASI_SD_DART_T6000_TCR_TRANSLATE) != NTASI_SD_DART_OK ||
        write32(io, NTASI_SD_DART_T6000_STREAMS_ENABLE, en_target) !=
            NTASI_SD_DART_OK) {
        (void)t6000_restore_saved(dom, io, poll_attempts);
        return NTASI_SD_DART_ERR_IO;
    }
    if (read32(io, t6000_ttbr_offset(sid, 0u), &rb_ttbr0) != NTASI_SD_DART_OK ||
        read32(io, sid_register(NTASI_SD_DART_T6000_TCR_BASE, sid), &rb_tcr) !=
            NTASI_SD_DART_OK ||
        read32(io, NTASI_SD_DART_T6000_STREAMS_ENABLE, &rb_en) !=
            NTASI_SD_DART_OK ||
        rb_ttbr0 != ttbr0_val || rb_tcr != NTASI_SD_DART_T6000_TCR_TRANSLATE ||
        (rb_en & (UINT32_C(1) << sid)) == 0u) {
        (void)t6000_restore_saved(dom, io, poll_attempts);
        return NTASI_SD_DART_ERR_READBACK;
    }
    status = t6000_flush_sid(io, sid, poll_attempts, &dom->poll_reads);
    if (status != NTASI_SD_DART_OK) {
        (void)t6000_restore_saved(dom, io, poll_attempts);
        return status;
    }
    dom->enabled = 1u;
    return NTASI_SD_DART_OK;
}

int ntasi_sd_dart_t6000_map_transfer(
    struct ntasi_sd_dart_t6000_domain *dom,
    const struct ntasi_sd_dart_io *io,
    uint64_t adma_desc_pa, uint32_t adma_desc_bytes,
    const struct ntasi_sdhost_sg_element *in_sg, size_t sg_count,
    uint64_t *out_adma_iova, struct ntasi_sdhost_sg_element *out_sg,
    uint32_t poll_attempts)
{
    uint64_t desc_end;
    uint64_t desc_first_page;
    uint64_t desc_last_page;
    uint32_t desc_pages;
    uint32_t prev_end;
    uint32_t slot;
    uint32_t p;
    size_t i;
    int status;

    if (dom == NULL || !dom->enabled || dom->dma_l2 == NULL ||
        io == NULL || io->read32 == NULL || io->write32 == NULL ||
        io->barrier == NULL || in_sg == NULL || out_sg == NULL ||
        out_adma_iova == NULL || sg_count == 0u || adma_desc_bytes == 0u ||
        poll_attempts == 0u || poll_attempts > NTASI_SD_DART_MAX_POLLS)
        return NTASI_SD_DART_ERR_ARGUMENT;

    if (adma_desc_pa >= NTASI_SD_DART_T6000_PA_LIMIT ||
        adma_desc_bytes > NTASI_SD_DART_T6000_PA_LIMIT - adma_desc_pa)
        return NTASI_SD_DART_ERR_PARAMS;
    desc_end = adma_desc_pa + (uint64_t)adma_desc_bytes;
    desc_first_page = adma_desc_pa & ~(uint64_t)NTASI_SD_DART_T6000_PAGE_MASK;
    desc_last_page =
        (desc_end - 1u) & ~(uint64_t)NTASI_SD_DART_T6000_PAGE_MASK;
    desc_pages = (uint32_t)(((desc_last_page - desc_first_page) >>
                             NTASI_SD_DART_T6000_PAGE_SHIFT) +
                            1u);
    if (desc_pages > NTASI_SD_DART_T6000_DESC_L2_MAX_PAGES)
        return NTASI_SD_DART_ERR_PARAMS;

    prev_end = dom->mapped_end_slot;
    dom->dma_l2[0u] = 0u;
    for (p = 0u; p < NTASI_SD_DART_T6000_DESC_L2_MAX_PAGES; ++p) {
        if (p < desc_pages) {
            uint64_t page_pa =
                desc_first_page +
                ((uint64_t)p << NTASI_SD_DART_T6000_PAGE_SHIFT);
            dom->dma_l2[NTASI_SD_DART_T6000_DESC_L2_START + p] =
                ntasi_sd_dart_t6000_pte(page_pa);
        } else {
            dom->dma_l2[NTASI_SD_DART_T6000_DESC_L2_START + p] = 0u;
        }
    }
    dom->dma_l2[3u] = 0u;

    *out_adma_iova =
        ((uint64_t)NTASI_SD_DART_T6000_DESC_L2_START
         << NTASI_SD_DART_T6000_PAGE_SHIFT) |
        (adma_desc_pa & (uint64_t)NTASI_SD_DART_T6000_PAGE_MASK);

    slot = NTASI_SD_DART_T6000_PAYLOAD_L2_START;
    for (i = 0u; i < sg_count; ++i) {
        uint64_t pa = in_sg[i].address;
        uint32_t len = in_sg[i].length;
        uint64_t first_page;
        uint64_t last_page;
        uint64_t num_pages;
        uint32_t first_slot = slot;

        if (len == 0u || pa >= NTASI_SD_DART_T6000_PA_LIMIT ||
            (uint64_t)len > NTASI_SD_DART_T6000_PA_LIMIT - pa) {
            goto fail_clear;
        }
        first_page = pa & ~(uint64_t)NTASI_SD_DART_T6000_PAGE_MASK;
        last_page =
            (pa + (uint64_t)len - 1u) & ~(uint64_t)NTASI_SD_DART_T6000_PAGE_MASK;
        num_pages =
            ((last_page - first_page) >> NTASI_SD_DART_T6000_PAGE_SHIFT) + 1u;
        if (num_pages > (uint64_t)(NTASI_SD_DART_T6000_ENTRIES - slot)) {
            goto fail_clear;
        }
        for (p = 0u; p < (uint32_t)num_pages; ++p) {
            uint64_t page_pa =
                first_page + ((uint64_t)p << NTASI_SD_DART_T6000_PAGE_SHIFT);
            dom->dma_l2[slot + p] = ntasi_sd_dart_t6000_pte(page_pa);
        }
        out_sg[i].address =
            ((uint64_t)first_slot << NTASI_SD_DART_T6000_PAGE_SHIFT) |
            (pa & (uint64_t)NTASI_SD_DART_T6000_PAGE_MASK);
        out_sg[i].length = len;
        slot += (uint32_t)num_pages;
    }

    for (p = slot; p < prev_end && p < NTASI_SD_DART_T6000_ENTRIES; ++p)
        dom->dma_l2[p] = 0u;

    dom->mapped_end_slot = slot;
    status = t6000_flush_sid(io, dom->sid, poll_attempts, &dom->poll_reads);
    if (status != NTASI_SD_DART_OK) {
        uint32_t clear_end = slot > prev_end ? slot : prev_end;
        for (p = 1u; p < clear_end && p < NTASI_SD_DART_T6000_ENTRIES; ++p)
            dom->dma_l2[p] = 0u;
        dom->mapped_end_slot = 0u;
        return status;
    }
    dom->mapped_requests += 1u;
    if (slot > dom->max_mapped_pages)
        dom->max_mapped_pages = slot;
    return NTASI_SD_DART_OK;

fail_clear:
    {
        uint32_t clear_end = slot > prev_end ? slot : prev_end;
        for (p = 1u; p < clear_end && p < NTASI_SD_DART_T6000_ENTRIES; ++p)
            dom->dma_l2[p] = 0u;
        dom->mapped_end_slot = 0u;
        (void)t6000_flush_sid(io, dom->sid, poll_attempts, &dom->poll_reads);
        return NTASI_SD_DART_ERR_PARAMS;
    }
}

int ntasi_sd_dart_t6000_unmap_transfer(struct ntasi_sd_dart_t6000_domain *dom,
                                       const struct ntasi_sd_dart_io *io,
                                       uint32_t poll_attempts)
{
    uint32_t p;

    if (dom == NULL || !dom->enabled || dom->dma_l2 == NULL ||
        io == NULL || io->read32 == NULL || io->write32 == NULL ||
        io->barrier == NULL || poll_attempts == 0u ||
        poll_attempts > NTASI_SD_DART_MAX_POLLS)
        return NTASI_SD_DART_ERR_ARGUMENT;

    (void)t6000_clear_error(io, dom);
    if (dom->mapped_end_slot == 0u)
        return NTASI_SD_DART_OK;
    for (p = 1u; p < dom->mapped_end_slot && p < NTASI_SD_DART_T6000_ENTRIES;
         ++p)
        dom->dma_l2[p] = 0u;
    dom->mapped_end_slot = 0u;
    return t6000_flush_sid(io, dom->sid, poll_attempts, &dom->poll_reads);
}

int ntasi_sd_dart_t6000_disable(struct ntasi_sd_dart_t6000_domain *dom,
                                const struct ntasi_sd_dart_io *io,
                                int bus_master_clear, uint32_t poll_attempts)
{
    int status;

    if (dom == NULL || io == NULL || io->read32 == NULL ||
        io->write32 == NULL || io->barrier == NULL ||
        (bus_master_clear != 0 && bus_master_clear != 1) ||
        poll_attempts == 0u || poll_attempts > NTASI_SD_DART_MAX_POLLS)
        return NTASI_SD_DART_ERR_ARGUMENT;
    if (bus_master_clear == 0)
        return NTASI_SD_DART_ERR_BUS_MASTER_ACTIVE;

    (void)t6000_clear_error(io, dom);
    if (dom->dma_l2 != NULL)
        memset(dom->dma_l2, 0, NTASI_SD_DART_T6000_PAGE_SIZE);
    dom->mapped_end_slot = 0u;
    status = t6000_restore_saved(dom, io, poll_attempts);
    dom->enabled = 0u;
    return status;
}
