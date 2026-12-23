/* SPDX-License-Identifier: MIT */
/*
 * Replay of core/agxw_agx3_pmc.c against an independent T8142 PMC model
 * (Linux pmc.c layout). The model refuses any write outside the CLPC floor's
 * DCS/SOC bits and the CLPC enable bit, and can make writes not stick.
 * Items refer to FAILURE-MODEL.md.
 */
#include "agxw_agx3_pmc.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static int checks, failures;
static void check(int ok, const char *fmt, ...)
{
    va_list ap;
    checks++;
    failures += !ok;
    printf("%s ", ok ? "PASS" : "FAIL");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

static struct
{
    uint32_t floor[4], enable[3];
    int enable_stuck, floor_stuck, violations, writes, reads;
} m;

static uint32_t honoured(uint32_t agent)
{
    static const uint32_t top[3] = {7, 4, 15};
    uint32_t v = 0;
    for (uint32_t r = 0; r < 3; r++)
        if (m.enable[r] & (1u << agent))
        {
            uint32_t s = (m.floor[agent] >> (4 * r)) & 0xf;
            v |= (s > top[r] ? top[r] : s) << (4 * r);
        }
    return v;
}

static uint32_t mread(void *c, uint32_t region, uint32_t off)
{
    (void)c;
    m.reads++;
    if (region == AGXW_G17_PMC_REGION_VOTERS && off % 0x4000 == 0 && off / 0x4000 < 4)
        return m.floor[off / 0x4000];
    if (region == AGXW_G17_PMC_REGION_RAILS && off < 16 && off % 4 == 0)
        return honoured(off / 4);
    if (region == AGXW_G17_PMC_REGION_RAILS && off >= 0x2000 && off < 0x200c && off % 4 == 0)
        return m.enable[(off - 0x2000) / 4];
    m.violations++;
    printf("VIOLATION read %u:%x\n", region, off);
    return 0;
}

static void mwrite(void *c, uint32_t region, uint32_t off, uint32_t v)
{
    (void)c;
    m.writes++;
    if (region == AGXW_G17_PMC_REGION_VOTERS && off == 0x4000)
    {
        /* Item 2: only DCS/SOC bits of the CLPC word may change. */
        if ((v ^ m.floor[1]) & ~0xffu)
        {
            m.violations++;
            printf("VIOLATION CLPC floor bits outside DCS/SOC %x -> %x\n", m.floor[1], v);
        }
        if (!m.floor_stuck)
            m.floor[1] = v;
        return;
    }
    if (region == AGXW_G17_PMC_REGION_RAILS && off >= 0x2000 && off < 0x2008 && off % 4 == 0)
    {
        uint32_t r = (off - 0x2000) / 4;
        /* Item 3: only bit 1 (CLPC) of the DCS/SOC enable words may change. */
        if ((v ^ m.enable[r]) & ~2u)
        {
            m.violations++;
            printf("VIOLATION enable %u bits outside CLPC %x -> %x\n", r, m.enable[r], v);
        }
        if (!m.enable_stuck)
            m.enable[r] = v;
        return;
    }
    m.violations++;
    printf("VIOLATION write %u:%x = %x\n", region, off, v);
}

static const struct agxw_g17_pmc_ops ops = {&m, mread, mwrite};

/* iBoot-like start: PMP and AP enabled on every rail, PMP voting 0, AP DCS 2. */
static void reset(void)
{
    memset(&m, 0, sizeof(m));
    m.floor[0] = 0x000;
    m.floor[1] = 0x300; /* DISP bits owned by someone else; must survive */
    m.floor[2] = 0x011;
    m.floor[3] = 0x002;
    m.enable[0] = m.enable[1] = m.enable[2] = 0x9;
}

static int same_as_reset(void)
{
    return m.floor[0] == 0 && m.floor[1] == 0x300 && m.floor[2] == 0x011 && m.floor[3] == 0x002 &&
           m.enable[0] == 9 && m.enable[1] == 9 && m.enable[2] == 9;
}

int main(void)
{
    struct agxw_g17_pmc p;
    int s;

    /* Happy path: capture, raise, restore (items 1-3, 6). */
    reset();
    agxw_g17_pmc_init(&p, &ops);
    s = agxw_g17_pmc_raise(&p);
    check(s == 0 && p.raised && m.violations == 0, "raise: CLPC agent voted without violation");
    check((m.floor[1] & 0xff) == 0x47 && (m.floor[1] & ~0xffu) == 0x300 && m.enable[0] == 0xb &&
              m.enable[1] == 0xb && m.enable[2] == 9,
          "raise: CLPC floor DCS 7 / SOC 4, DISP bits kept, CLPC enabled on DCS and SOC only (items 2, 3)");
    check(p.before.valid && p.before.floor[1] == 0x300 && p.before.enable[0] == 9 &&
              p.raised_state.state[1] == 0x47,
          "raise: before captured, the PMC honours DCS 7 / SOC 4 for CLPC (item 1)");
    check(m.floor[0] == 0 && m.floor[2] == 0x011 && m.floor[3] == 0x002,
          "raise: PMP, dynamic and AP floors untouched (item 2)");
    s = agxw_g17_pmc_raise(&p);
    check(s == AGXW_G17_PMC_ERR_STATE && (m.floor[1] & 0xff) == 0x47, "second raise refused (item 5)");
    p.status = 0;
    s = agxw_g17_pmc_restore(&p);
    check(s == 0 && !p.raised && same_as_reset() && m.violations == 0 && p.after.valid &&
              p.after.floor[1] == 0x300,
          "restore: every changed bit back, verified by read-back (item 6)");
    {
        int w = m.writes;
        s = agxw_g17_pmc_restore(&p);
        check(s == 0 && m.writes == w, "restore without a raise writes nothing (item 5)");
    }

    /* CLPC already enabled: no enable writes, and restore keeps them. */
    reset();
    m.enable[0] = m.enable[1] = 0xb;
    agxw_g17_pmc_init(&p, &ops);
    s = agxw_g17_pmc_raise(&p);
    check(s == 0 && p.enable_bits_set[0] == 0 && p.enable_bits_set[1] == 0,
          "CLPC already enabled: no enable change recorded");
    s = agxw_g17_pmc_restore(&p);
    check(s == 0 && m.enable[0] == 0xb && m.enable[1] == 0xb && m.floor[1] == 0x300,
          "CLPC already enabled: restore leaves the enables as found");

    /* Item 7: someone changes other CLPC bits meanwhile; restore keeps them. */
    reset();
    agxw_g17_pmc_init(&p, &ops);
    s = agxw_g17_pmc_raise(&p);
    m.floor[1] |= 0x200; /* another writer's DISP bit, outside the raise */
    m.floor[1] = (m.floor[1] & ~0xfffu) | 0x347 | 0x200;
    s = agxw_g17_pmc_restore(&p);
    check(s == 0 && (m.floor[1] & 0xff) == 0 && (m.floor[1] & 0x300) == 0x300,
          "restore puts back only the bits the raise changed (item 7)");

    /* Item 4: an enable that does not stick. */
    reset();
    m.enable_stuck = 1;
    agxw_g17_pmc_init(&p, &ops);
    s = agxw_g17_pmc_raise(&p);
    check(s == AGXW_G17_PMC_ERR_STUCK && !p.raised && same_as_reset() && m.violations == 0,
          "enable does not stick: refused, nothing left changed (item 4)");

    /* Item 4: a floor that does not stick (enables restored). */
    reset();
    m.floor_stuck = 1;
    agxw_g17_pmc_init(&p, &ops);
    s = agxw_g17_pmc_raise(&p);
    check(s == AGXW_G17_PMC_ERR_STUCK && !p.raised && m.enable[0] == 9 && m.enable[1] == 9 &&
              m.floor[1] == 0x300 && m.violations == 0,
          "floor does not stick: refused, enables put back (item 4)");

    /* Item 1: capture is read-only. */
    reset();
    agxw_g17_pmc_init(&p, &ops);
    {
        struct agxw_g17_pmc_snapshot snap;
        int w = m.writes;
        agxw_g17_pmc_capture(&p, &snap);
        check(m.writes == w && snap.valid && snap.floor[3] == 0x002 && snap.state[3] == 0x002 &&
                  snap.enable[2] == 9 && m.reads == 11,
              "capture: 4 floors, 4 states, 3 enables, no write (item 1)");
    }
    check(p.magic == AGXW_G17_PMC_BLOB_MAGIC && p.size == sizeof(p), "persisted blob header");

    printf("RESULT %s %d\n", failures ? "FAIL" : "PASS", checks);
    return failures != 0;
}
