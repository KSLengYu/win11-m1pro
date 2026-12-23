/* SPDX-License-Identifier: MIT */
/* Decode AgxwBootTrace (struct agxw_g17_boot_trace) as JSON.
 * usage: decode-trace <trace.bin>
 * The structure uses fixed-width fields only, so the Windows ARM64 layout
 * equals the host layout; the size field is checked. */
#include "agxw_agx3_boot.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const char *stage_name(uint32_t s)
{
    static const char *names[] = {"NONE", "ADMIT", "POWER", "IDENTITY", "UAT_PREPARE",
                                  "PMGR_BOOT_CONTROL", "CPU_START_GFX1", "RTKIT_GFX1",
                                  "CPU_START_GFX", "RTKIT_GFX", "ADOPT_ROOTS", "GRAPH_BUILD",
                                  "GRAPH_BIND", "CONFIRM_ROOTS", "MIRROR_ROOT", "GATING",
                                  "INITDATA_GFX1", "INITDATA_GFX", "OPENINGS", "IDLE_POLICY",
                                  "RUNNING"};
    return s < sizeof(names) / sizeof(names[0]) ? names[s] : "?";
}

#define X32(f) printf("  \"%s\": \"0x%08" PRIx32 "\",\n", #f, t.f)
#define X64(f) printf("  \"%s\": \"0x%016" PRIx64 "\",\n", #f, t.f)
#define U32(f) printf("  \"%s\": %" PRIu32 ",\n", #f, t.f)

int main(int argc, char **argv)
{
    struct agxw_g17_boot_trace t;
    FILE *f;
    size_t n;
    if (argc != 2 || !(f = fopen(argv[1], "rb")))
        return 2;
    memset(&t, 0, sizeof(t));
    n = fread(&t, 1, sizeof(t), f);
    fclose(f);
    if (n != sizeof(t) || t.magic != AGXW_G17_TRACE_MAGIC || t.size != sizeof(t))
    {
        fprintf(stderr, "bad trace: %zu bytes, magic %08x, size %u (expected %zu)\n", n, t.magic,
                t.size, sizeof(t));
        return 1;
    }
    printf("{\n  \"stage\": \"%s\",\n  \"failed_stage\": \"%s\",\n  \"status\": %d,\n",
           stage_name(t.stage), stage_name(t.failed_stage), t.status);
    X64(detail);
    U32(cpu_started_mask);
    U32(cpu_stop_requested_mask);
    U32(retained);
    X32(power_before[0]);
    X32(power_before[1]);
    X32(power_after[0]);
    X32(power_after[1]);
    X32(id_version);
    X32(id_counts_1);
    X32(core_masks[0]);
    X32(core_masks[1]);
    X32(core_masks[2]);
    U32(total_cores);
    X32(boot_control_before);
    X32(boot_control_after);
    X32(gating_before);
    X32(gating_after);
    for (int i = 0; i < 3; i++)
        printf("  \"root[%d]\": {\"before_start\": \"0x%016" PRIx64 "\", \"adopted\": \"0x%016" PRIx64
               "\", \"secondary_before_mirror\": \"0x%016" PRIx64 "\"},\n",
               i, t.root_before_start[i], t.root_adopted[i], t.secondary_before_mirror[i]);
    U32(secondary_mirrored);
    X64(lower_root);
    X64(upper_root);
    X64(crash_view_va[0]);
    X64(crash_view_va[1]);
    X64(timestamp);
    printf("  \"counters\": {\"before_openings\": [%u,%u,%u,%u,%u,%u], \"after_openings\": "
           "[%u,%u,%u,%u,%u,%u], \"after_idle\": [%u,%u,%u,%u,%u,%u]},\n",
           t.counters_before_openings[0], t.counters_before_openings[1],
           t.counters_before_openings[2], t.counters_before_openings[3],
           t.counters_before_openings[4], t.counters_before_openings[5],
           t.counters_after_openings[0], t.counters_after_openings[1],
           t.counters_after_openings[2], t.counters_after_openings[3],
           t.counters_after_openings[4], t.counters_after_openings[5], t.counters_after_idle[0],
           t.counters_after_idle[1], t.counters_after_idle[2], t.counters_after_idle[3],
           t.counters_after_idle[4], t.counters_after_idle[5]);
    U32(reports_drained);
    U32(trace_records);
    U32(recovery_events);
    U32(graph_state);
    printf("  \"graph_error\": %d,\n  \"uat_status\": %d,\n", t.graph_error, t.uat_status);
    printf("  \"roles\": [\n");
    for (int r = 0; r < 2; r++)
    {
        const struct agxw_g17_role_trace *x = &t.role[r];
        printf("   {\"role\": \"%s\", \"hello\": \"0x%016" PRIx64 "\", \"version\": %u, "
               "\"endpoints0\": \"0x%08x\", \"endpoints1\": \"0x%08x\", \"epmap_messages\": %u, "
               "\"started_system_endpoints\": \"0x%08x\", \"iop_power\": \"0x%x\", \"ap_power\": \"0x%x\", "
               "\"crashlog_request\": \"0x%016" PRIx64 "\", \"crashlog_matches_view\": %u, "
               "\"crashed\": %u, \"initdata_acked\": %u, \"ack_polls\": %u, \"received\": %u, "
               "\"sent\": %u, \"dma_requests\": %u, \"last_dma_request\": \"0x%016" PRIx64 "\", "
               "\"last_dma_physical\": \"0x%016" PRIx64 "\", \"refused_requests\": %u, "
               "\"unexpected\": %u, \"last_unexpected\": \"0x%016" PRIx64 "\", "
               "\"last_unexpected_endpoint\": \"0x%x\", \"syslog_logs\": %u, \"oslog_logs\": %u, "
               "\"app_count\": %u, \"app\": [",
               r ? "GFX1" : "GFX", x->hello, x->version, x->endpoint_bitmap[0], x->endpoint_bitmap[1],
               x->epmap_messages, x->started_system_endpoints, x->iop_power, x->ap_power,
               x->crashlog_request, x->crashlog_matches_view, x->crashed, x->initdata_acked,
               x->ack_polls, x->received, x->sent, x->dma_requests, x->last_dma_request,
               x->last_dma_physical, x->refused_requests, x->unexpected, x->last_unexpected,
               x->last_unexpected_endpoint, x->syslog_logs, x->oslog_logs, x->app_count);
        for (uint32_t i = 0; i < x->app_count && i < AGXW_G17_TRACE_APP_MESSAGES; i++)
            printf("%s{\"ep\": \"0x%02x\", \"msg\": \"0x%016" PRIx64 "\"}", i ? ", " : "",
                   x->app_endpoint[i], x->app[i]);
        printf("]}%s\n", r ? "" : ",");
    }
    printf("  ]\n}\n");
    return 0;
}
