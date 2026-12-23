/* SPDX-License-Identifier: MIT
 *
 * The fourth program of the paging model: the GPU off, the coordinator's
 * forced path for a class A user past its bound (FAILURE-MODES C59-C66), as
 * the REAL code of core/agxw_agx3_boot.c (compiled unchanged with its real
 * dependencies) does it against a stand-in register file: the two firmware
 * roles' CPU_CONTROL and CPU_STATUS, the GPX and GFX power-state registers,
 * the mailbox, and the TLB invalidate. Once a case has seen the GPU off
 * confirmed, the stand-in traps every access: one that reaches it fails the
 * case (an access to an unpowered block is its own system stop).
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "agxw_agx3_boot.h"

#ifndef AGXW_G17_GPU_OFF_STEP_FW_STOP
/* A tree without the GPU off: its result's shape, and an answer that it
 * could not be done, so every case reports FAIL. */
#define AGXW_G17_GPU_OFF_STEP_FW_STOP 2u
#define AGXW_G17_GPU_OFF_STEP_POWER 3u
struct agxw_g17_gpu_off_result {
    uint32_t step, domain;
    uint32_t control[AGXW_G17_ROLES], status[AGXW_G17_ROLES];
    uint32_t power_gfx, power_gpx;
};
static int agxw_g17_boot_gpu_off(struct agxw_g17_boot *b, struct agxw_g17_gpu_off_result *out)
{
    (void)b;
    memset(out, 0, sizeof(*out));
    return -1;
}
#endif

#define PMGR_GPX 0xe80000u
#define PMGR_GFX 0xe80110u
#define CPU_CONTROL 0x44u
#define CPU_STATUS 0x48u
#define CPU_RUN (1u << 4)

static const char *case_now;
static unsigned fails;

#define GCHECK(cond, ...)                                                                                    \
    do {                                                                                                     \
        printf("%s C %s: ", (cond) ? "PASS" : "FAIL", case_now);                                             \
        printf(__VA_ARGS__);                                                                                 \
        printf("\n");                                                                                        \
        if (!(cond)) fails++;                                                                                \
    } while (0)

/* The stand-in: time in microseconds (one tick each); the registers. */
static struct {
    uint64_t now;
    uint32_t control[3], status[3];   /* by window (GFX 1, GFX1 2) */
    uint32_t gpx, gfx;                /* the PS words: TARGET bits 0-3, ACTUAL bits 4-7 */
    int fw_stuck;                     /* the firmware never reports stopped */
    int gfx_stuck, gpx_stuck;         /* the domain's ACTUAL never follows OFF */
    uint32_t pmgr_log[8];             /* the PS registers written, in order */
    unsigned pmgr_writes;
    int off_seen;                     /* the GPU off was confirmed: every access is a trap */
    unsigned after_off;               /* accesses that reached the stand-in after it */
    unsigned tlbi;
} hw;

static void trap(void) { if (hw.off_seen) hw.after_off++; }

static uint32_t *ps_word(uint32_t offset) { return offset == PMGR_GPX ? &hw.gpx : offset == PMGR_GFX ? &hw.gfx : NULL; }

static uint32_t r32(void *c, uint32_t window, uint32_t offset)
{
    (void)c;
    trap();
    if (window == AGXW_G17_WINDOW_SGX) {
        uint32_t *w = ps_word(offset);
        if (w == NULL) return 0u;
        /* ACTUAL follows TARGET at the next read, unless the domain is stuck. */
        if (!((w == &hw.gfx && hw.gfx_stuck) || (w == &hw.gpx && hw.gpx_stuck)))
            *w = (*w & ~0xf0u) | ((*w & 0xfu) << 4);
        return *w;
    }
    if (window == AGXW_G17_WINDOW_GFX || window == AGXW_G17_WINDOW_GFX1) {
        if (offset == CPU_CONTROL) return hw.control[window];
        if (offset == CPU_STATUS)
            return (hw.control[window] & 0x30u) == 0u && !hw.fw_stuck ? 0x22u : 0x21u;
        return 1u << 17;          /* I2A_CONTROL: empty; A2I_CONTROL: not full */
    }
    return 0u;
}

static void w32(void *c, uint32_t window, uint32_t offset, uint32_t value)
{
    (void)c;
    trap();
    if (window == AGXW_G17_WINDOW_SGX) {
        uint32_t *w = ps_word(offset);
        if (w == NULL) return;
        *w = (*w & 0xf0u) | (value & ~0xf0u);
        if (hw.pmgr_writes < 8u) hw.pmgr_log[hw.pmgr_writes] = offset;
        hw.pmgr_writes++;
        return;
    }
    if (window == AGXW_G17_WINDOW_GFX || window == AGXW_G17_WINDOW_GFX1) {
        if (offset == CPU_CONTROL) hw.control[window] = value;
    }
}

static uint64_t r64(void *c, uint32_t window, uint32_t offset) { (void)c; (void)window; (void)offset; trap(); return 0u; }
static void w64(void *c, uint32_t window, uint32_t offset, uint64_t value)
{ (void)c; (void)window; (void)offset; (void)value; trap(); }
static void sleep_us(void *c, uint32_t us) { (void)c; hw.now += us; }
static void stall_us(void *c, uint32_t us) { (void)c; hw.now += us; }
static uint64_t counter(void *c) { (void)c; return ++hw.now; }
static void barrier(void *c) { (void)c; }
static void tlbi_all(void *c) { (void)c; trap(); hw.tlbi++; }
static int alloc_dma(void *c, uint32_t role, uint8_t endpoint, uint64_t size, uint64_t *physical)
{ (void)c; (void)role; (void)endpoint; (void)size; (void)physical; return -1; }

static struct agxw_g17_boot b;

/* A running session: both firmware roles started, GPX and GFX active. */
static void gbegin(const char *name)
{
    case_now = name;
    memset(&hw, 0, sizeof(hw));
    memset(&b, 0, sizeof(b));
    hw.gpx = hw.gfx = 0xffu;
    hw.control[AGXW_G17_WINDOW_GFX] = hw.control[AGXW_G17_WINDOW_GFX1] = CPU_RUN;
    b.ops.read32 = r32;
    b.ops.write32 = w32;
    b.ops.read64 = r64;
    b.ops.write64 = w64;
    b.ops.sleep_us = sleep_us;
    b.ops.stall_us = stall_us;
    b.ops.counter = counter;
    b.ops.barrier = barrier;
    b.ops.tlbi_all = tlbi_all;
    b.ops.alloc_dma = alloc_dma;
    b.ticks_per_us = 1u;
    b.attempted = 1u;
    b.running = 1u;
    b.roles[AGXW_G17_ROLE_GFX].window = AGXW_G17_WINDOW_GFX;
    b.roles[AGXW_G17_ROLE_GFX + 1u].window = AGXW_G17_WINDOW_GFX1;
    for (unsigned r = 0; r < AGXW_G17_ROLES; r++) b.roles[r].cpu_started = 1u;
}

int main(void)
{
    struct agxw_g17_gpu_off_result out;
    struct agxw_g17_stopped_regs regs;
    int rc;

    setvbuf(stdout, NULL, _IOLBF, 0);

    /* C59: stop, then GFX, then GPX, each confirmed. */
    gbegin("g1_gpu_off_confirmed");
    rc = agxw_g17_boot_gpu_off(&b, &out);
    GCHECK(rc == 0 && out.step == 0u && (hw.control[1] & CPU_RUN) == 0u && (hw.control[2] & CPU_RUN) == 0u &&
               hw.pmgr_writes == 2u && hw.pmgr_log[0] == PMGR_GFX && hw.pmgr_log[1] == PMGR_GPX &&
               (hw.gfx & 0xffu) == 0u && (hw.gpx & 0xffu) == 0u && ((out.power_gfx >> 4) & 0xfu) == 0u &&
               ((out.power_gpx >> 4) & 0xfu) == 0u && !b.running,
           "the GPU off: the firmware stopped on both roles and confirmed, then GFX, then GPX driven to OFF, each "
           "confirmed by PS_ACTUAL (rc %d, step %u, PS writes %u: 0x%x 0x%x, GFX 0x%x GPX 0x%x)", rc, out.step,
           hw.pmgr_writes, hw.pmgr_log[0], hw.pmgr_log[1], hw.gfx, hw.gpx);

    /* C63: every way the driver reaches the hardware, after the off. */
    gbegin("g4_access_after_off");
    rc = agxw_g17_boot_gpu_off(&b, &out);
    hw.off_seen = rc == 0;
    if (rc != 0) {
        /* No session memory is modelled: a live session is not polled. */
        GCHECK(0, "after the off nothing reaches a register, the mailbox or the TLB (no off confirmed: rc %d)", rc);
    } else {
        uint64_t ctx[2];
        int poll = agxw_g17_boot_poll(&b);
        int send = agxw_g17_boot_send_control(&b, AGXW_G17_ROLE_GFX, 1u);
        int stop = agxw_g17_boot_stop_retained(&b);
        int again = agxw_g17_boot_gpu_off(&b, &out);

        agxw_g17_boot_invalidate(&b);
        agxw_g17_boot_fault(&b, -1, 0u);
        memset(&regs, 0, sizeof(regs));
        agxw_g17_boot_read_stopped(&b, &regs);
        agxw_g17_boot_read_live(&b, &regs);
        (void)agxw_g17_boot_publish_context(&b, 1u, 0x4000u, 0x8000u);
        (void)agxw_g17_boot_replace_context(&b, 1u, 0x4000u, 0x8000u);
        (void)agxw_g17_boot_redirect_context(&b, 1u, 0x4000u, 0x8000u);
        (void)agxw_g17_boot_read_context(&b, 1u, ctx);
        GCHECK(rc == 0 && hw.after_off == 0u && poll != 0 && send != 0 && again == 0,
               "after the off nothing reaches a register, the mailbox or the TLB: the poll, a send, the stop, the "
               "invalidate, a fault, the stopped and live readers and the context calls are refused or do nothing "
               "(rc %d, accesses after the off %u, poll %d send %d stop %d again %d)", rc, hw.after_off, poll, send,
               stop, again);
    }

    /* C61: the firmware never reports stopped. */
    gbegin("g2_firmware_stop_unconfirmed");
    hw.fw_stuck = 1;
    rc = agxw_g17_boot_gpu_off(&b, &out);
    GCHECK(rc != 0 && out.step == AGXW_G17_GPU_OFF_STEP_FW_STOP && hw.pmgr_writes == 0u &&
               out.control[0] == hw.control[1] && out.status[0] == 0x21u && out.status[1] == 0x21u &&
               hw.now >= 2500000u && hw.now < 10000000u,
           "a firmware stop not confirmed within its bound: nothing powered off, the step and the last values "
           "read given back (rc %d, step %u, PS writes %u, control 0x%x 0x%x status 0x%x 0x%x, %llu us)", rc,
           out.step, hw.pmgr_writes, out.control[0], out.control[1], out.status[0], out.status[1],
           (unsigned long long)hw.now);

    /* C62: GFX never reaches OFF (GPX is then not touched); then GPX. */
    gbegin("g3_power_unconfirmed");
    hw.gfx_stuck = 1;
    rc = agxw_g17_boot_gpu_off(&b, &out);
    GCHECK(rc != 0 && out.step == AGXW_G17_GPU_OFF_STEP_POWER && out.domain == PMGR_GFX &&
               ((out.power_gfx >> 4) & 0xfu) != 0u && hw.pmgr_writes == 1u && hw.pmgr_log[0] == PMGR_GFX &&
               (hw.gpx & 0xffu) == 0xffu && b.running == 0u,
           "GFX not confirmed off within its bound: GPX is not touched, the domain and its last word given back "
           "(rc %d, step %u, domain 0x%x, GFX 0x%x, PS writes %u)", rc, out.step, out.domain, out.power_gfx,
           hw.pmgr_writes);
    gbegin("g3_power_unconfirmed");
    hw.gpx_stuck = 1;
    rc = agxw_g17_boot_gpu_off(&b, &out);
    GCHECK(rc != 0 && out.step == AGXW_G17_GPU_OFF_STEP_POWER && out.domain == PMGR_GPX &&
               ((out.power_gfx >> 4) & 0xfu) == 0u && ((out.power_gpx >> 4) & 0xfu) != 0u &&
               hw.pmgr_writes == 2u,
           "GPX not confirmed off after GFX was: the step, the domain and its last word given back (rc %d, step %u, "
           "domain 0x%x, GPX 0x%x)", rc, out.step, out.domain, out.power_gpx);

    /* C59: a session a TDR already faulted (its CPUs stopped then) is
     * confirmed by the same readback. */
    gbegin("g5_faulted_session");
    agxw_g17_boot_fault(&b, -1, 0u);
    rc = agxw_g17_boot_gpu_off(&b, &out);
    GCHECK(rc == 0 && out.step == 0u && hw.pmgr_writes == 2u,
           "a session faulted earlier (its firmware stop issued at the fault) is confirmed stopped by the readback "
           "and powered off (rc %d, step %u, PS writes %u)", rc, out.step, hw.pmgr_writes);

    printf("GPU-OFF END failures=%u\n", fails);
    return 0;
}
