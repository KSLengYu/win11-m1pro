/* SPDX-License-Identifier: MIT */
#include "../../AppleSmc/AppleSmcSessionCore.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(bool condition, const char *label)
{
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", label);
        exit(1);
    }
}

#define SRAM_BASE UINT64_C(0x30de00000)
#define SRAM_SIZE UINT64_C(0x120000)
#define SHMEM_ADDR UINT64_C(0x30de70000)

struct scripted_msg {
    uint64_t payload;
    uint32_t endpoint;
};

struct fake_smc_bus {
    bool postoffice;
    uint32_t cpu_ctrl;
    struct scripted_msg rx[32];
    size_t rx_head;
    size_t rx_tail;
    struct scripted_msg tx[32];
    size_t tx_count;
    unsigned service_calls;
    unsigned empty_polls_before_ap_ack;
    bool ap_power_requested;
    bool ap_power_acked;
    bool started_ep20_before_ap_ack;
    uint8_t sram[0x2000];
};

static void enqueue_rx(struct fake_smc_bus *bus, uint32_t ep, uint64_t payload)
{
    check(bus->rx_tail < 32, "rx queue space");
    bus->rx[bus->rx_tail].endpoint = ep;
    bus->rx[bus->rx_tail].payload = payload;
    bus->rx_tail++;
}

static uint32_t bus_cpu_read32(void *opaque, uint32_t offset)
{
    struct fake_smc_bus *bus = opaque;
    return offset == NTASI_ASC_CPU_CONTROL ? bus->cpu_ctrl : 0;
}

static void bus_cpu_write32(void *opaque, uint32_t offset, uint32_t value)
{
    struct fake_smc_bus *bus = opaque;
    if (offset == NTASI_ASC_CPU_CONTROL)
        bus->cpu_ctrl = value;
}

static uint32_t bus_mbox_read32(void *opaque, uint32_t offset)
{
    struct fake_smc_bus *bus = opaque;
    bool has_rx = bus->rx_head < bus->rx_tail;

    if (bus->postoffice) {
        check(offset == 0x20u, "v8 status offset");
        return 0x100u | (has_rx ? 1u : 0u);
    }
    if (offset == NTASI_ASC_MBOX_A2I_CONTROL)
        return 0u;
    if (offset == NTASI_ASC_MBOX_I2A_CONTROL)
        return has_rx ? 0u : NTASI_ASC_MBOX_CONTROL_EMPTY;
    return 0u;
}

static void handle_tx(struct fake_smc_bus *bus, uint32_t ep, uint64_t payload)
{
    check(bus->tx_count < 32, "tx log space");
    bus->tx[bus->tx_count].endpoint = ep;
    bus->tx[bus->tx_count].payload = payload;
    bus->tx_count++;

    if (ep == NTASI_RTKIT_EP_MGMT) {
        uint8_t type = ntasi_rtkit_mgmt_type(payload);
        if (type == 6u) {
            /* IOP power INIT -> HELLO v12..12 */
            uint64_t hello = ntasi_rtkit_with_mgmt_type(0, NTASI_RTKIT_MGMT_HELLO) |
                             (UINT64_C(12) << 0) | (UINT64_C(12) << 16);
            enqueue_rx(bus, NTASI_RTKIT_EP_MGMT, hello);
        } else if (type == NTASI_RTKIT_MGMT_HELLO_ACK) {
            /* EPMAP base 0: system ep 1 + 2, then base 1: ep 0x20 (bit 0) + DONE */
            uint64_t epmap0 = ntasi_rtkit_with_mgmt_type(0, NTASI_RTKIT_MGMT_EPMAP) |
                              (UINT64_C(0) << NTASI_RTKIT_EPMAP_BASE_SHIFT) |
                              (UINT64_C(1) << 1);
            enqueue_rx(bus, NTASI_RTKIT_EP_MGMT, epmap0);
        } else if (type == NTASI_RTKIT_MGMT_EPMAP) {
            uint8_t base = (uint8_t)((payload >> NTASI_RTKIT_EPMAP_BASE_SHIFT) & 0x7u);
            if (base == 0) {
                uint64_t epmap1 = ntasi_rtkit_with_mgmt_type(0, NTASI_RTKIT_MGMT_EPMAP) |
                                  NTASI_RTKIT_EPMAP_DONE |
                                  (UINT64_C(1) << NTASI_RTKIT_EPMAP_BASE_SHIFT) |
                                  UINT64_C(1); /* ep 0x20 */
                enqueue_rx(bus, NTASI_RTKIT_EP_MGMT, epmap1);
            }
        } else if (type == 5u) {
            uint8_t target = (uint8_t)((payload >> 32) & 0xffu);
            if (target == NTASI_RTKIT_EP_CRASHLOG) {
                /* Grant crashlog in SRAM + IOP power ON ACK */
                uint64_t iop_on = ntasi_rtkit_with_mgmt_type(0, 7u) | 0x20u;
                enqueue_rx(bus, NTASI_RTKIT_EP_MGMT, iop_on);
            } else if (target == NTASI_SMC_ENDPOINT) {
                if (!bus->ap_power_acked)
                    bus->started_ep20_before_ap_ack = true;
            }
        } else if (type == 0x0bu) {
            /* AP power ON -> schedule AP power ACK after optional idle polls */
            bus->ap_power_requested = true;
            if (bus->empty_polls_before_ap_ack == 0) {
                bus->ap_power_acked = true;
                enqueue_rx(bus, NTASI_RTKIT_EP_MGMT,
                           ntasi_rtkit_with_mgmt_type(0, 0x0bu) | 0x20u);
            }
        }
    } else if (ep == NTASI_SMC_ENDPOINT) {
        uint8_t mtype = ntasi_smc_msg_type(payload);
        if (mtype == NTASI_SMC_INITIALIZE) {
            enqueue_rx(bus, NTASI_SMC_ENDPOINT, SHMEM_ADDR);
        } else if (mtype == NTASI_SMC_READ_KEY) {
            uint8_t id = ntasi_smc_msg_id(payload);
            enqueue_rx(bus, NTASI_SMC_ENDPOINT,
                       ntasi_smc_build_result(0, id, 1, 0x42u));
        }
    }
}

static uint64_t bus_mbox_read64(void *opaque, uint32_t offset)
{
    struct fake_smc_bus *bus = opaque;
    struct scripted_msg *m = &bus->rx[bus->rx_head];
    if (offset == NTASI_ASC_MBOX_I2A_RECV0)
        return m->payload;
    if (offset == NTASI_ASC_MBOX_I2A_RECV1) {
        uint32_t ep = m->endpoint;
        bus->rx_head++;
        return ep;
    }
    return 0;
}

static uint64_t g_pending_tx_lo;

static void bus_mbox_write64(void *opaque, uint32_t offset, uint64_t value)
{
    struct fake_smc_bus *bus = opaque;
    if (offset == NTASI_ASC_MBOX_A2I_SEND0)
        g_pending_tx_lo = value;
    else if (offset == NTASI_ASC_MBOX_A2I_SEND1)
        handle_tx(bus, (uint32_t)value, g_pending_tx_lo);
}

static void bus_mbox_read_pair(void *opaque, uint32_t offset,
                               uint64_t *lo, uint64_t *hi)
{
    struct fake_smc_bus *bus = opaque;
    check(offset == 0u, "v8 read_pair offset 0");
    check(bus->rx_head < bus->rx_tail, "rx non-empty");
    *lo = bus->rx[bus->rx_head].payload;
    *hi = bus->rx[bus->rx_head].endpoint;
    bus->rx_head++;
}

static void bus_mbox_write_pair(void *opaque, uint32_t offset,
                                uint64_t lo, uint64_t hi)
{
    struct fake_smc_bus *bus = opaque;
    check(offset == 0x10u, "v8 write_pair offset 0x10");
    handle_tx(bus, (uint32_t)hi, lo);
}

static void bus_service(void *opaque)
{
    struct fake_smc_bus *bus = opaque;
    bus->service_calls++;
    if (bus->ap_power_requested && bus->empty_polls_before_ap_ack > 0 &&
        !bus->ap_power_acked) {
        bus->empty_polls_before_ap_ack--;
        if (bus->empty_polls_before_ap_ack == 0) {
            bus->ap_power_acked = true;
            enqueue_rx(bus, NTASI_RTKIT_EP_MGMT,
                       ntasi_rtkit_with_mgmt_type(0, 0x0bu) | 0x20u);
        }
    }
}

static void bus_shmem_write(void *opaque, uint64_t addr, uint32_t off,
                            const uint8_t *data, uint32_t len)
{
    struct fake_smc_bus *bus = opaque;
    check(addr == SHMEM_ADDR && off + len <= sizeof(bus->sram), "shmem write bounds");
    memcpy(bus->sram + off, data, len);
}

static void bus_shmem_read(void *opaque, uint64_t addr, uint32_t off,
                           uint8_t *out, uint32_t len)
{
    struct fake_smc_bus *bus = opaque;
    check(addr == SHMEM_ADDR && off + len <= sizeof(bus->sram), "shmem read bounds");
    memcpy(out, bus->sram + off, len);
}

static void run_boot_test(bool postoffice)
{
    struct fake_smc_bus bus;
    struct ntasi_asc_transport asc;
    struct ntasi_smc_session session;
    struct ntasi_asc_ops asc_ops = {
        .cpu_read32 = bus_cpu_read32,
        .cpu_write32 = bus_cpu_write32,
        .mailbox_read32 = bus_mbox_read32,
        .mailbox_read64 = bus_mbox_read64,
        .mailbox_write64 = bus_mbox_write64,
        .service = bus_service,
        .mailbox_read_pair = bus_mbox_read_pair,
        .mailbox_write_pair = bus_mbox_write_pair,
    };
    struct ntasi_smc_shmem_ops shmem_ops = {
        .write = bus_shmem_write,
        .read = bus_shmem_read,
    };
    uint8_t val = 0;

    memset(&bus, 0, sizeof(bus));
    bus.postoffice = postoffice;
    bus.empty_polls_before_ap_ack = postoffice ? 3u : 0u;

    check(ntasi_asc_init_variant(
              &asc, &asc_ops,
              postoffice ? &ntasi_asc_hw_v8 : &ntasi_asc_hw_v4,
              &bus, 64) == NTASI_ASC_OK,
          "asc init");
    check(ntasi_smc_session_init(&session, &asc, &shmem_ops, &bus, 64,
                                 SRAM_BASE, SRAM_SIZE) == NTASI_SMC_SESSION_OK,
          "session init");
    check(ntasi_smc_session_boot(&session) == NTASI_SMC_SESSION_OK,
          "session boot");
    check(session.booted && session.shmem_valid &&
              session.shmem_address == SHMEM_ADDR,
          "booted with validated shmem");
    if (postoffice) {
        check(session.ap_power == 0x20u, "v8 waited for AP power ON");
        check(!bus.started_ep20_before_ap_ack,
              "v8 started ep 0x20 only after AP power ACK");
    }
    check(ntasi_smc_session_read(&session, ntasi_smc_key_encode("FNum"),
                                 1, &val) == NTASI_SMC_SESSION_OK &&
              val == 0x42u,
          "inline key read works after boot");
}

int main(void)
{
    run_boot_test(false);
    run_boot_test(true);
    puts("apple-smc-gpio-session: v4 legacy + v8 T8152 postoffice boot passed");
    return 0;
}
