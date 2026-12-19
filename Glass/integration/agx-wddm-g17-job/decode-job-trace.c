/* SPDX-License-Identifier: MIT */
/* Decode AgxwJobTrace (struct agxw_g17_job_trace) as JSON.
 * usage: decode-job-trace <trace.bin>
 * Fixed-width fields only, so the Windows ARM64 layout equals the host
 * layout; magic, version and size are checked. */
#include "agxw_agx3_job.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const char *stage_name(uint32_t s)
{
    static const char *names[] = {"NONE",         "ADMIT",          "BUNDLE",
                                  "USER_VM",      "USER_PAGES",     "TRANSLATE",
                                  "CONTEXT",      "USC",            "PARAMETER_BUFFER",
                                  "TARGET",       "COMPUTE_STORAGE", "VALIDATE",
                                  "JOB_GRAPH",    "QUEUES",         "ATTACH",
                                  "INSTALL",      "INSTALL_POLL",   "PUBLISH",
                                  "DRAW_POLL",    "READBACK",       "ORACLE",
                                  "DONE"};
    return s < sizeof(names) / sizeof(names[0]) ? names[s] : "?";
}

static const char *result_name(int32_t r)
{
    static const char *names[] = {"OK",        "ARGUMENT", "STATE",    "BUNDLE", "ALLOCATION",
                                  "MAPPING",   "TRANSLATE", "ENCODE",  "BUSY",   "TIMEOUT",
                                  "FIRMWARE",  "ORACLE",   "OUTPUT_HASH"};
    return r <= 0 && -r < (int32_t)(sizeof(names) / sizeof(names[0])) ? names[-r] : "?";
}

static void hex(const char *name, const uint8_t *p, size_t n, const char *tail)
{
    printf("  \"%s\": \"", name);
    for (size_t i = 0; i < n; i++)
        printf("%02x", p[i]);
    printf("\"%s\n", tail);
}

static void u32s(const char *name, const uint32_t *v, size_t rows, size_t cols)
{
    printf("  \"%s\": [", name);
    for (size_t r = 0; r < rows; r++)
    {
        printf("%s[", r ? ", " : "");
        for (size_t c = 0; c < cols; c++)
            printf("%s%" PRIu32, c ? ", " : "", v[r * cols + c]);
        printf("]");
    }
    printf("],\n");
}

static void x64s(const char *name, const uint64_t *v, size_t rows, size_t cols)
{
    printf("  \"%s\": [", name);
    for (size_t r = 0; r < rows; r++)
    {
        printf("%s%s", r ? ", " : "", cols > 1 ? "[" : "");
        for (size_t c = 0; c < cols; c++)
            printf("%s\"0x%" PRIx64 "\"", c ? ", " : "", v[r * cols + c]);
        printf("%s", cols > 1 ? "]" : "");
    }
    printf("],\n");
}

#define U32(f) printf("  \"%s\": %" PRIu32 ",\n", #f, t.f)
#define X64(f) printf("  \"%s\": \"0x%" PRIx64 "\",\n", #f, t.f)

int main(int argc, char **argv)
{
    struct agxw_g17_job_trace t;
    FILE *f;
    size_t n;

    if (argc != 2 || (f = fopen(argv[1], "rb")) == NULL)
    {
        fprintf(stderr, "usage: decode-job-trace <trace.bin>\n");
        return 2;
    }
    memset(&t, 0, sizeof(t));
    n = fread(&t, 1, sizeof(t), f);
    fclose(f);
    if (n != sizeof(t) || t.magic != AGXW_G17_JOB_TRACE_MAGIC ||
        t.version != AGXW_G17_JOB_TRACE_VERSION || t.size != sizeof(t))
    {
        fprintf(stderr, "not a job trace: %zu bytes, magic 0x%08" PRIx32 ", size %" PRIu32
                        " (expected %zu)\n", n, t.magic, t.size, sizeof(t));
        return 1;
    }
    printf("{\n");
    printf("  \"stage\": \"%s\",\n", stage_name(t.stage));
    printf("  \"failed_stage\": \"%s\",\n", t.failed_stage ? stage_name(t.failed_stage) : "");
    printf("  \"status\": \"%s\",\n", result_name(t.status));
    X64(detail);
    U32(published);
    U32(faulted);
    U32(retained);
    U32(quarantined);
    U32(context_id);
    U32(bundle_pages);
    U32(bundle_runs);
    U32(user_mappings);
    U32(kernel_mappings);
    U32(doorbells);
    U32(install_polls);
    U32(draw_polls);
    U32(outer_head);
    U32(unsolicited);
    U32(oracle_passed);
    U32(output_matches);
    u32s("oracle", t.oracle, 1, 4);
    U32(allocations);
    u32s("outer", &t.outer[0][0], AGXW_G17_JOB_SNAPSHOTS, 3);
    u32s("inner", &t.inner[0][0], AGXW_G17_JOB_SNAPSHOTS, 6);
    u32s("progress", &t.progress[0][0], AGXW_G17_JOB_SNAPSHOTS, 5);
    u32s("scheduler", t.scheduler, 1, 2);
    u32s("pb_descriptor", t.pb_descriptor, 1, 4);
    x64s("ttbat", t.ttbat, 1, 2);
    X64(user_root);
    X64(empty_root);
    X64(allocated_bytes);
    x64s("placements", t.placements, AGXW_G17_JOB_PLACEMENTS, 1);
    x64s("kernel_physical", t.kernel_physical, AGXW_G17_JOB_KERNEL_OBJECTS, 1);
    x64s("registration", &t.registration[0][0][0], AGXW_G17_JOB_SNAPSHOTS, 10);
    x64s("scheduler_pointer", &t.scheduler_pointer[0][0], AGXW_G17_JOB_SNAPSHOTS, 2);
    x64s("control", &t.control[0][0], AGXW_G17_JOB_SNAPSHOTS, 2);
    x64s("uma_descriptor", t.uma_descriptor, 1, 4);
    x64s("job_list", t.job_list, 1, 2);
    x64s("signalled", t.signalled, 1, 2);
    X64(unsolicited_message);
    U32(split_delay_us);
    U32(split_polls);
    X64(split_ta_end);
    x64s("split_counters", t.split_counters, 1, 2);
    hex("bundle_sha256", t.bundle_sha256, sizeof(t.bundle_sha256), ",");
    hex("output_sha256", t.output_sha256, sizeof(t.output_sha256), "");
    printf("}\n");
    return 0;
}
