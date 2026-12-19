/* SPDX-License-Identifier: MIT */
/* Original C. Layout and policy follow public Linux e50ba38
 * drivers/pmdomain/apple/pmc.c (T8142) and drivers/soc/apple/clpc.c. */
#include "agxw_agx3_pmc.h"
#include <string.h>

#define RAIL_MASK(rail) (0xfu << (4u * (rail)))

static uint32_t rd(struct agxw_g17_pmc *p, uint32_t region, uint32_t offset)
{
    return p->ops.read32(p->ops.context, region, offset);
}
static void wr(struct agxw_g17_pmc *p, uint32_t region, uint32_t offset, uint32_t value)
{
    p->ops.write32(p->ops.context, region, offset, value);
}
static uint32_t floor_offset(uint32_t agent)
{
    return agent * AGXW_G17_PMC_AGENT_STRIDE;
}
static uint32_t enable_offset(uint32_t rail)
{
    return AGXW_G17_PMC_RAIL_ENABLE + rail * 4u;
}

void agxw_g17_pmc_init(struct agxw_g17_pmc *p, const struct agxw_g17_pmc_ops *ops)
{
    if (p == NULL)
        return;
    memset(p, 0, sizeof(*p));
    p->magic = AGXW_G17_PMC_BLOB_MAGIC;
    p->version = AGXW_G17_PMC_VERSION;
    p->size = (uint32_t)sizeof(*p);
    if (ops != NULL)
        p->ops = *ops;
}

void agxw_g17_pmc_capture(struct agxw_g17_pmc *p, struct agxw_g17_pmc_snapshot *out)
{
    if (p == NULL || out == NULL)
        return;
    memset(out, 0, sizeof(*out));
    if (p->ops.read32 == NULL)
        return;
    for (uint32_t a = 0; a < AGXW_G17_PMC_AGENTS; a++)
    {
        out->floor[a] = rd(p, AGXW_G17_PMC_REGION_VOTERS, floor_offset(a));
        out->state[a] = rd(p, AGXW_G17_PMC_REGION_RAILS, a * 4u);
    }
    for (uint32_t r = 0; r < AGXW_G17_PMC_RAILS; r++)
        out->enable[r] = rd(p, AGXW_G17_PMC_REGION_RAILS, enable_offset(r));
    out->valid = 1;
}

static int fail(struct agxw_g17_pmc *p, int status)
{
    if (p->status == 0)
        p->status = status;
    return status;
}

/* Item 7: put back only `bits` of a word to `previous`, read back. */
static int put_bits(struct agxw_g17_pmc *p, uint32_t region, uint32_t offset, uint32_t bits,
                    uint32_t previous)
{
    uint32_t now, val;
    if (bits == 0u)
        return 0;
    now = rd(p, region, offset);
    val = (now & ~bits) | (previous & bits);
    if (val != now)
        wr(p, region, offset, val);
    return (rd(p, region, offset) & bits) == (previous & bits) ? 0 : AGXW_G17_PMC_ERR_STUCK;
}

int agxw_g17_pmc_restore(struct agxw_g17_pmc *p)
{
    int status = 0, s;
    if (p == NULL || p->ops.read32 == NULL || p->ops.write32 == NULL)
        return AGXW_G17_PMC_ERR_ARGUMENT;
    if (!p->raised)
        return 0; /* item 5 */
    /* Floor first, then enables: the agent stops voting before it is
     * disabled, the reverse of the raise. */
    s = put_bits(p, AGXW_G17_PMC_REGION_VOTERS, floor_offset(AGXW_G17_PMC_CLPC),
                 p->floor_bits_changed, p->floor_bits_previous);
    if (s)
        status = fail(p, s);
    for (uint32_t r = 0; r < AGXW_G17_PMC_RAILS; r++)
    {
        s = put_bits(p, AGXW_G17_PMC_REGION_RAILS, enable_offset(r), p->enable_bits_set[r], 0u);
        if (s)
            status = fail(p, s);
    }
    p->raised = 0;
    agxw_g17_pmc_capture(p, &p->after);
    return status;
}

int agxw_g17_pmc_raise(struct agxw_g17_pmc *p)
{
    const uint32_t clpc = 1u << AGXW_G17_PMC_CLPC;
    const uint32_t mask = RAIL_MASK(AGXW_G17_PMC_DCS) | RAIL_MASK(AGXW_G17_PMC_SOC);
    const uint32_t want = (AGXW_G17_PMC_DCS_TOP << (4u * AGXW_G17_PMC_DCS)) |
                          (AGXW_G17_PMC_SOC_TOP << (4u * AGXW_G17_PMC_SOC));
    static const uint32_t rails[2] = {AGXW_G17_PMC_DCS, AGXW_G17_PMC_SOC};
    uint32_t old, val;

    if (p == NULL || p->ops.read32 == NULL || p->ops.write32 == NULL)
        return AGXW_G17_PMC_ERR_ARGUMENT;
    if (p->raised)
        return fail(p, AGXW_G17_PMC_ERR_STATE); /* item 5 */
    agxw_g17_pmc_capture(p, &p->before);
    /* From here the raise owns what it changes, so restore can undo it. */
    p->raised = 1;
    /* Item 3: the floor counts only where the agent is enabled. */
    for (unsigned i = 0; i < 2u; i++)
    {
        uint32_t r = rails[i], en = rd(p, AGXW_G17_PMC_REGION_RAILS, enable_offset(r));
        if (en & clpc)
            continue;
        wr(p, AGXW_G17_PMC_REGION_RAILS, enable_offset(r), en | clpc);
        p->enable_bits_set[r] = clpc;
        if (!(rd(p, AGXW_G17_PMC_REGION_RAILS, enable_offset(r)) & clpc))
        {
            fail(p, AGXW_G17_PMC_ERR_STUCK);
            (void)agxw_g17_pmc_restore(p);
            return p->status;
        }
    }
    /* Items 2-4: CLPC DCS and SOC to the table top; nothing else. */
    old = rd(p, AGXW_G17_PMC_REGION_VOTERS, floor_offset(AGXW_G17_PMC_CLPC));
    val = (old & ~mask) | want;
    p->floor_bits_changed = (old ^ val) & mask;
    p->floor_bits_previous = old & mask;
    if (val != old)
        wr(p, AGXW_G17_PMC_REGION_VOTERS, floor_offset(AGXW_G17_PMC_CLPC), val);
    if ((rd(p, AGXW_G17_PMC_REGION_VOTERS, floor_offset(AGXW_G17_PMC_CLPC)) & mask) != want)
    {
        fail(p, AGXW_G17_PMC_ERR_STUCK);
        (void)agxw_g17_pmc_restore(p);
        return p->status;
    }
    agxw_g17_pmc_capture(p, &p->raised_state);
    return 0;
}
