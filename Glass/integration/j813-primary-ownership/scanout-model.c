/* SPDX-License-Identifier: MIT */
/* Stage E (blocker 1): the DCP model for the standard-primary scanout E2E.
 * The AppleDisplay session test harness is included as it is (its main()
 * renamed), so the actual session core, scanout core (v3 map, A406/A408 swap,
 * exact D590, retirement, unmap), SID0 range invalidates and the simulated
 * DCP's page and byte validation of every external surface are the same code
 * the display workflows run. Only the caller below is new. */
#define main apple_display_session_tests_main
#include "tests/AppleDisplayDirectSessionCoreTests.c"
#undef main
#include "scanout-model.h"

static struct asi_direct_gate sm_gate;
static struct asi_direct_owner sm_owner;
static struct asi_direct_external sm_b;

int sm_start(void)
{
    static const struct scenario sc = {0x80, 1, 1, 1, -1, 1, 0, 0, 0};
    start_for_5d(&sc);
    serve(100000);
    memset(&sm_gate, 0, sizeof(sm_gate));
    memset(ext_expected, 0, sizeof(ext_expected));
    sm_gate.arm = ASI_DIRECT_GATE_ARM_H;
    if (asi_direct_owner_init(&sm_owner, &session, &sm_gate, &boot_scanout) != 0)
        return -1;
    asi_direct_external_init(&sm_b);
    if (asi_direct_owner_attach_surface(&sm_owner, &session, &sm_gate, SHADOW_PA, FB_W, FB_H,
                                      FB_STRIDE) != 0)
        return -2;
    return asi_direct_external_acquire(&sm_b, &session, &sm_owner);
}

uint32_t sm_pages_per_surface(void)
{
    return (uint32_t)EXT_PAGES;
}

int sm_register(int slot, const uint64_t *pages, uint8_t *const *hosts, uint32_t count, uint32_t seed)
{
    if (slot < 0 || slot > 1 || count != EXT_PAGES)
        return -1;
    for (uint32_t n = 0; n < EXT_PAGES; n++)
        if (ext_expected[slot].pages[n] != 0)
            unmap_page(ext_expected[slot].pages[n]);
    for (uint32_t n = 0; n < EXT_PAGES; n++)
    {
        ext_expected[slot].pages[n] = pages[n];
        map_page(pages[n], hosts[n]);
    }
    ext_expected[slot].seed = seed;
    ext_expected[slot].dva = 0;
    ext_expected[slot].bytes = NULL;
    return 0;
}

int sm_map(int slot, uint64_t *token)
{
    uint64_t dva = 0;
    int st;
    if (slot < 0 || slot > 1)
        return -1;
    st = asi_direct_external_map(&sm_b, ext_expected[slot].pages, EXT_PAGES, FB_W, FB_H, FB_STRIDE,
                               APPLE_DISPLAY_FMT_BGRA8888, token, &dva);
    if (st == 0)
        ext_expected[slot].dva = dva;
    return st;
}

int sm_present(uint64_t token, uint32_t delay_us, uint32_t *swap_id)
{
    sim.sc.vblank_us = delay_us;
    return external_submit(&sm_b, token, sm_owner.saved_nits, swap_id);
}

void sm_serve(uint32_t us)
{
    serve(us);
}

int sm_event(uint32_t *swap_id, uint32_t *status)
{
    struct apple_display_present_completion e;
    if (!asi_direct_external_event(&sm_b, &e))
        return 0;
    *swap_id = e.swap_id;
    *status = (uint32_t)e.status;
    return 1;
}

uint64_t sm_current(void)
{
    return sm_b.current;
}

int sm_pending(void)
{
    return sm_b.pending;
}

int sm_retired(uint64_t token, uint32_t *retired)
{
    return asi_direct_external_retired(&sm_b, token, retired);
}

int sm_unmap(uint64_t token)
{
    return asi_direct_external_unmap(&sm_b, token);
}

unsigned sm_finish(void)
{
    check_iboot_untouched();
    for (unsigned k = 0; k < 2u; k++)
        for (uint32_t n = 0; n < EXT_PAGES; n++)
            if (ext_expected[k].pages[n] != 0)
                unmap_page(ext_expected[k].pages[n]);
    memset(ext_expected, 0, sizeof(ext_expected));
    return sim.violations + (session.whole_sid0 != 0 ? 1000u : 0u);
}
