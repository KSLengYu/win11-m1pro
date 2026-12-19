/* SPDX-License-Identifier: MIT */
/* The DCP behind the scanout interface of the present-recopy workflow.
 * The AppleDisplay session test harness is included as it is (its main()
 * renamed), the way integration/j813-primary-ownership/scanout-model.c does:
 * the actual J813 session core, scanout core (v3 map, A406/A408 swap, exact
 * D590, retirement, unmap) and the simulated DCP's per-page byte validation
 * of every scanned external surface. New here: surfaces are registered by
 * their page list (up to two), and each present names the byte pattern the
 * DCP must find, so a stale slot is a DCP-side violation. */
#define main apple_display_session_tests_main
#include "tests/AppleDisplayDirectSessionCoreTests.c"
#undef main
#include "dcp-model.h"

static struct asi_direct_gate dm_gate;
static struct asi_direct_owner dm_owner;
static struct asi_direct_external dm_b;
static uint64_t dm_tokens[2];
static unsigned dm_map_calls, dm_unmap_calls;

int dm_start(void)
{
    static const struct scenario sc = {0x80, 1, 1, 1, -1, 1, 0, 0, 0};
    start_for_5d(&sc);
    serve(100000);
    memset(&dm_gate, 0, sizeof(dm_gate));
    memset(ext_expected, 0, sizeof(ext_expected));
    memset(dm_tokens, 0, sizeof(dm_tokens));
    dm_map_calls = dm_unmap_calls = 0;
    dm_gate.arm = ASI_DIRECT_GATE_ARM_H;
    if (asi_direct_owner_init(&dm_owner, &session, &dm_gate, &boot_scanout) != 0)
        return -1;
    asi_direct_external_init(&dm_b);
    if (asi_direct_owner_attach_surface(&dm_owner, &session, &dm_gate, SHADOW_PA, FB_W, FB_H, FB_STRIDE) != 0)
        return -2;
    return asi_direct_external_acquire(&dm_b, &session, &dm_owner);
}

void dm_dims(uint32_t *width, uint32_t *height, uint32_t *stride, uint32_t *pages, uint32_t *page_bytes)
{
    *width = FB_W;
    *height = FB_H;
    *stride = FB_STRIDE;
    *pages = (uint32_t)EXT_PAGES;
    *page_bytes = PAGE;
}

void dm_fill(uint8_t *bytes, uint32_t pages, uint32_t seed)
{
    for (uint32_t n = 0; n < pages; n++) {
        uint32_t *w = (uint32_t *)(void *)(bytes + (size_t)n * PAGE);
        for (uint32_t i = 0; i < PAGE / 4u; i++)
            w[i] = ext_word(seed, n, i);
    }
}

static int dm_slot_of_token(uint64_t token)
{
    for (int k = 0; k < 2; k++)
        if (dm_tokens[k] == token && token != 0)
            return k;
    return -1;
}

int dm_map(const uint64_t *pages, uint8_t *const *hosts, uint32_t count, uint64_t *token, uint64_t *dva)
{
    int slot = -1;
    if (count != EXT_PAGES)
        return -1;
    /* The same page list maps into the same model slot; otherwise a free one. */
    for (int k = 0; k < 2 && slot < 0; k++)
        if (ext_expected[k].pages[0] == pages[0])
            slot = k;
    for (int k = 0; k < 2 && slot < 0; k++)
        if (ext_expected[k].pages[0] == 0)
            slot = k;
    if (slot < 0)
        return -2; /* the model holds two surfaces: a third map is a finding */
    for (uint32_t n = 0; n < EXT_PAGES; n++) {
        if (ext_expected[slot].pages[n] != 0)
            unmap_page(ext_expected[slot].pages[n]);
        ext_expected[slot].pages[n] = pages[n];
        map_page(pages[n], hosts[n]);
    }
    ext_expected[slot].bytes = NULL;
    dm_map_calls++;
    int st = asi_direct_external_map(&dm_b, ext_expected[slot].pages, EXT_PAGES, FB_W, FB_H, FB_STRIDE,
                                   APPLE_DISPLAY_FMT_BGRA8888, token, dva);
    if (st == 0) {
        ext_expected[slot].dva = *dva;
        dm_tokens[slot] = *token;
    }
    return st;
}

int dm_present(uint64_t token, uint32_t delay_us, uint32_t expected_seed, uint32_t *swap_id)
{
    int slot = dm_slot_of_token(token);
    if (slot < 0)
        return -1;
    ext_expected[slot].seed = expected_seed; /* the DCP must find this frame's bytes */
    sim.sc.vblank_us = delay_us;
    return external_submit(&dm_b, token, dm_owner.saved_nits, swap_id);
}

void dm_serve(uint32_t us) { serve(us); }

int dm_event(uint32_t *swap_id, uint32_t *status)
{
    struct apple_display_present_completion e;
    if (!asi_direct_external_event(&dm_b, &e))
        return 0;
    *swap_id = e.swap_id;
    *status = (uint32_t)e.status;
    return 1;
}

uint64_t dm_current(void) { return dm_b.current; }
int dm_pending(void) { return dm_b.pending; }
int dm_retired(uint64_t token, uint32_t *retired) { return asi_direct_external_retired(&dm_b, token, retired); }

int dm_unmap(uint64_t token)
{
    int slot = dm_slot_of_token(token);
    int st = asi_direct_external_unmap(&dm_b, token);
    dm_unmap_calls++;
    if (st == 0 && slot >= 0) {
        for (uint32_t n = 0; n < EXT_PAGES; n++)
            if (ext_expected[slot].pages[n] != 0)
                unmap_page(ext_expected[slot].pages[n]);
        memset(&ext_expected[slot], 0, sizeof(ext_expected[slot]));
        dm_tokens[slot] = 0;
    }
    return st;
}

/* The display core's own scanout quiesce (what AppleDisplayLibraryBeginScanoutQuiesce runs). */
int dm_quiesce(void)
{
    return asi_direct_external_quiesce(&dm_b, &session, &dm_owner);
}

void dm_counts(unsigned *maps, unsigned *unmaps, unsigned *range_invalidates, unsigned *violations)
{
    *maps = dm_map_calls;
    *unmaps = dm_unmap_calls;
    *range_invalidates = session.range_invalidates;
    *violations = sim.violations + (session.whole_sid0 != 0 ? 1000u : 0u);
}

unsigned dm_finish(void)
{
    check_iboot_untouched();
    return sim.violations + (session.whole_sid0 != 0 ? 1000u : 0u);
}
