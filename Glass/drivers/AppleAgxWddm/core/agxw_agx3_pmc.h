/* SPDX-License-Identifier: MIT */
#ifndef AGXW_G17_PMC_H
#define AGXW_G17_PMC_H
/*
 * T8142 PMC voter interface, CLPC-style GPU input (integration/agx-wddm-g17-pmc).
 *
 * On T8142 the PMP's vote leaves the DRAM controller (DCS) and the fabric at
 * state 0; Linux's CLPC (agent 1) holds them at DCS 7 / fabric 4 while M5 work
 * is in flight (drivers/soc/apple/clpc.c). This module captures the four
 * agent floors, honoured states and rail enables, raises only the CLPC
 * agent's DCS and SOC floor (enabling that agent on those two rails if
 * needed), and restores exactly the bits it changed. Every write is read back.
 * WDK-free; the platform supplies two MMIO regions.
 */
#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

#define AGXW_G17_PMC_VOTERS_PA UINT64_C(0x382700000)
#define AGXW_G17_PMC_VOTERS_SIZE 0x10000u
#define AGXW_G17_PMC_RAILS_PA UINT64_C(0x382806000)
#define AGXW_G17_PMC_RAILS_SIZE 0x3000u
#define AGXW_G17_PMC_AGENTS 4u
#define AGXW_G17_PMC_RAILS 3u
#define AGXW_G17_PMC_AGENT_STRIDE 0x4000u
#define AGXW_G17_PMC_RAIL_ENABLE 0x2000u
#define AGXW_G17_PMC_CLPC 1u
#define AGXW_G17_PMC_DCS 0u
#define AGXW_G17_PMC_SOC 1u
#define AGXW_G17_PMC_DCS_TOP 7u
#define AGXW_G17_PMC_SOC_TOP 4u

enum agxw_g17_pmc_region {
    AGXW_G17_PMC_REGION_VOTERS = 0,
    AGXW_G17_PMC_REGION_RAILS = 1
};

struct agxw_g17_pmc_ops {
    void *context;
    uint32_t (*read32)(void *context, uint32_t region, uint32_t offset);
    void (*write32)(void *context, uint32_t region, uint32_t offset, uint32_t value);
};

struct agxw_g17_pmc_snapshot {
    uint32_t floor[AGXW_G17_PMC_AGENTS];
    uint32_t state[AGXW_G17_PMC_AGENTS];
    uint32_t enable[AGXW_G17_PMC_RAILS];
    uint32_t valid;
};

enum agxw_g17_pmc_result {
    AGXW_G17_PMC_OK = 0,
    AGXW_G17_PMC_ERR_ARGUMENT = -1,
    AGXW_G17_PMC_ERR_STATE = -2,
    AGXW_G17_PMC_ERR_STUCK = -3 /* a write did not read back */
};

/* Persisted as one blob ('G17V'). */
struct agxw_g17_pmc {
    uint32_t magic;   /* 'G17V' */
    uint32_t version; /* 1 */
    uint32_t size;
    int32_t status;   /* first failure, agxw_g17_pmc_result */
    uint32_t raised;  /* 1 while the CLPC floor is ours */
    uint32_t floor_bits_changed;  /* bits of the CLPC floor word the raise wrote */
    uint32_t floor_bits_previous; /* their previous values */
    uint32_t enable_bits_set[AGXW_G17_PMC_RAILS]; /* enable bits the raise set */
    struct agxw_g17_pmc_snapshot before, raised_state, after;
    struct agxw_g17_pmc_ops ops; /* not meaningful once persisted */
};
#define AGXW_G17_PMC_BLOB_MAGIC UINT32_C(0x56373147) /* 'G17V' */
#define AGXW_G17_PMC_VERSION 1u

/* Zero `pmc`, record the ops. */
void agxw_g17_pmc_init(struct agxw_g17_pmc *pmc, const struct agxw_g17_pmc_ops *ops);
/* Item 1: read-only snapshot. */
void agxw_g17_pmc_capture(struct agxw_g17_pmc *pmc, struct agxw_g17_pmc_snapshot *out);
/* Items 2-5: CLPC agent on DCS/SOC at the table top. On a failure every
 * change is undone and the result says why; the work may run without it. */
int agxw_g17_pmc_raise(struct agxw_g17_pmc *pmc);
/* Items 6-7: put back exactly the changed bits; no-op unless raised. */
int agxw_g17_pmc_restore(struct agxw_g17_pmc *pmc);

#if defined(__cplusplus)
}
#endif
#endif
