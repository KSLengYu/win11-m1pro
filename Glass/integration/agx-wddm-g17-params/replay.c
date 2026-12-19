/* SPDX-License-Identifier: MIT */
/* C engine for the G17G GET_PARAMS differential (run.py).
 *
 *   replay cases.txt results.txt   one line per case: `<id> OK <616-byte hex>`
 *                                  or `<id> ERR:<errno> -`
 *   replay --checks checks.txt     layout, escape, identity and Mesa VA checks
 *
 * Builds against the production core (agxw_agx3_params.c, agxw_profile.c,
 * agxw_contract.c) and Mesa cd05d39's asahi_drm.h and agx_m5_va.h, which
 * run.py extracts from the pinned commit into the include path. */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agxw_contract.h"
#include "agxw_agx3_params.h"
#include "agxw_profile.h"

#include "asahi_drm.h" /* Mesa cd05d39 include/drm-uapi */
#include "agx_m5_va.h" /* Mesa cd05d39 src/asahi/lib */

/* FAILURE-MODEL 1: the KMD struct is Mesa's, field for field. */
#define SAME(field)                                                                            \
    _Static_assert(offsetof(struct agxw_g17_params_global, field) ==                           \
                       offsetof(struct drm_asahi_params_global, field),                        \
                   #field);                                                                    \
    _Static_assert(sizeof(((struct agxw_g17_params_global *)0)->field) ==                      \
                       sizeof(((struct drm_asahi_params_global *)0)->field),                   \
                   #field " width");
SAME(features)
SAME(gpu_generation)
SAME(gpu_variant)
SAME(gpu_revision)
SAME(chip_id)
SAME(num_dies)
SAME(num_clusters_total)
SAME(num_cores_per_cluster)
SAME(max_frequency_khz)
SAME(core_masks)
SAME(vm_start)
SAME(vm_end)
SAME(vm_kernel_min_size)
SAME(max_commands_per_submission)
SAME(max_attachments)
SAME(command_timestamp_frequency_hz)
SAME(usc_generation)
SAME(gpu_hal_generation)
SAME(memory_limit)
SAME(client_memory_limit)
_Static_assert(sizeof(struct agxw_g17_params_global) == sizeof(struct drm_asahi_params_global),
               "sizeof");
_Static_assert(AGXW_G17_FEATURE_SOFT_FAULTS == DRM_ASAHI_FEATURE_SOFT_FAULTS, "SOFT_FAULTS");
_Static_assert(AGXW_G17_FEATURE_VM_STATUS == DRM_ASAHI_FEATURE_VM_STATUS, "VM_STATUS");
_Static_assert(AGXW_G17_FEATURE_VM_STATUS_MIRROR == DRM_ASAHI_FEATURE_VM_STATUS_MIRROR,
               "VM_STATUS_MIRROR");

static unsigned failures, checks;
static FILE *report;

static void check(int ok, const char *fmt, ...)
{
    va_list ap;
    checks++;
    if (!ok)
        failures++;
    fprintf(report, "%s ", ok ? "ok" : "FAIL");
    va_start(ap, fmt);
    vfprintf(report, fmt, ap);
    va_end(ap);
    fputc('\n', report);
}

static int escape_ok(uint32_t op, uint32_t payload, uint32_t blob, uint32_t *required)
{
    struct agxw_escape_header h;
    memset(&h, 0, sizeof(h));
    h.magic = AGXW_ESCAPE_MAGIC;
    h.version = AGXW_ESCAPE_VERSION;
    h.op = op;
    h.payload_size = payload;
    *required = 0xdeadu;
    return agxw_escape_validate(&h, blob, required) == 0;
}

static int run_checks(const char *path)
{
    const struct agxw_hardware_profile *j813 = agxw_profile_lookup(AGXW_PROFILE_J813);
    const struct agxw_hardware_profile *g14 = agxw_profile_lookup(AGXW_PROFILE_G14);
    const struct agxw_g17_params_identity m5 = {0x0b011000u, 0x0001010au, {0x3ffu, 0u, 0u}};
    struct agxw_g17_params_global params, junk;
    struct agxw_adapter_identity id;
    struct agx_m5_va_layout layout;
    uint32_t required, h = (uint32_t)sizeof(struct agxw_escape_header);
    int built;

    report = fopen(path, "w");
    if (report == NULL)
        return 2;

    /* The profile values the documented VA differences must equal. */
    fprintf(report, "profile user_start=%llx user_end=%llx private_start=%llx private_end=%llx\n",
            (unsigned long long)j813->user_start, (unsigned long long)j813->user_end,
            (unsigned long long)j813->private_start, (unsigned long long)j813->private_end);

    built = agxw_g17_params_build(&m5, j813, &params) == 0;
    check(built, "a 1-die 1-cluster 10-core T8142 identity builds");

    /* FAILURE-MODEL 10: Mesa cd05d39 accepts the reported VA window. */
    check(agx_m5_va_layout(params.vm_start, params.vm_end, params.vm_kernel_min_size,
                           AGX_M5_SHADER_BASE, &layout),
          "agx_m5_va_layout(vm_start %llx, vm_end %llx, kernel_min %llx, shader %llx) accepts",
          (unsigned long long)params.vm_start, (unsigned long long)params.vm_end,
          (unsigned long long)params.vm_kernel_min_size, (unsigned long long)AGX_M5_SHADER_BASE);
    check(layout.driver_start <= j813->private_start && layout.driver_end >= j813->private_end,
          "Mesa's driver window [%llx, %llx) contains the KMD's driver range [%llx, %llx)",
          (unsigned long long)layout.driver_start, (unsigned long long)layout.driver_end,
          (unsigned long long)j813->private_start, (unsigned long long)j813->private_end);
    check(layout.driver_end <= AGX_M5_DATA_START && layout.data_start >= j813->private_end,
          "the driver window ends at or below the data window (%llx)",
          (unsigned long long)AGX_M5_DATA_START);
    check(params.vm_start <= UINT64_C(0x1000000000) && params.vm_end >= UINT64_C(0x10100000000),
          "vm_start <= 0x10_0000_0000 and vm_end >= 0x101_0000_0000");
    check(agxw_profile_user_range(j813, layout.shader_start, layout.shader_end - layout.shader_start) &&
              agxw_profile_user_range(j813, layout.data_start, layout.data_end - layout.data_start),
          "the KMD admits Mesa's USC [%llx, %llx) and data [%llx, %llx) windows",
          (unsigned long long)layout.shader_start, (unsigned long long)layout.shader_end,
          (unsigned long long)layout.data_start, (unsigned long long)layout.data_end);
    check(!agxw_profile_user_range(j813, j813->private_start, 0x4000u) &&
              !agxw_profile_user_range(j813, j813->private_end - 0x4000u, 0x4000u),
          "the KMD refuses both ends of the driver range to the client");
    check(params.command_timestamp_frequency_hz != 0u && params.max_commands_per_submission == 1u,
          "nonzero timestamp frequency, one command per submission");
    check(params.chip_id == 0x8142u && params.gpu_generation == 17u &&
              params.gpu_variant == 'G' && params.num_dies == 1u &&
              params.num_clusters_total == 1u && params.usc_generation == 3u &&
              params.gpu_hal_generation == DRM_ASAHI_GPU_HAL_300,
          "the M5 contract of agx_params_m5_supported (chip, G17G, 1 die, 1 cluster, USC 3, HAL 300)");

    /* FAILURE-MODEL 12: the identity is the params'. */
    memset(&id, 0xa5, sizeof(id));
    id.magic = AGXW_ADAPTER_IDENTITY_MAGIC;
    id.version = AGXW_ADAPTER_IDENTITY_VERSION;
    id.struct_size = (uint32_t)sizeof(id);
    id.contract_version = AGXW_CONTRACT_VERSION;
    id.submit_private_max_version = AGXW_SUBMIT_PRIVATE_VERSION_V5;
    agxw_g17_params_identity_fill(&params, &id);
    check(id.chip_id == params.chip_id && id.gpu_generation == params.gpu_generation &&
              id.gpu_variant == params.gpu_variant && id.gpu_revision == params.gpu_revision &&
              id.features == params.features,
          "identity chip/generation/variant/revision/features equal the params");
    check(id.params_blob_size == 616u && id.params_blob_size == AGXW_PARAMS_GLOBAL_G17_SIZE &&
              id.magic == AGXW_ADAPTER_IDENTITY_MAGIC && id.version == 1u &&
              id.struct_size == 48u && id.contract_version == 3u,
          "identity: 'AGXW', version 1, 48 bytes, contract 3, params_blob_size 616");

    /* FAILURE-MODEL 13: the shared escape validator. */
    check(escape_ok(AGXW_ESC_GET_PARAMS, 616u, h + 616u, &required) && required == 616u,
          "GET_PARAMS 616 accepted, required 616");
    check(escape_ok(AGXW_ESC_GET_PARAMS, 592u, h + 592u, &required) && required == 592u,
          "GET_PARAMS 592 accepted, required 592");
    check(!escape_ok(AGXW_ESC_GET_PARAMS, 616u, h + 615u, &required),
          "GET_PARAMS 616 in a blob one byte short refused");
    {
        static const uint32_t bad[] = {0u, 1u, 591u, 593u, 600u, 608u, 615u, 617u, 1024u};
        int all = 1;
        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
            all &= !escape_ok(AGXW_ESC_GET_PARAMS, bad[i], h + 2048u, &required);
        check(all, "GET_PARAMS of any other size refused");
    }
    check(!escape_ok(AGXW_ESC_GET_TIME, 616u, h + 616u, &required) &&
              !escape_ok(AGXW_ESC_GET_POOL, 616u, h + 616u, &required),
          "616 is a GET_PARAMS size only");

    /* FAILURE-MODEL 2/6: refusal zeroes the output; a G14 profile is refused. */
    memset(&junk, 0xa5, sizeof(junk));
    check(agxw_g17_params_build(&m5, g14, &junk) == AGXW_G17_PARAMS_ERR_ARGUMENT,
          "the G14 profile is refused");
    {
        const unsigned char *b = (const unsigned char *)&junk;
        int zero = 1;
        for (size_t i = 0; i < sizeof(junk); i++)
            zero &= b[i] == 0u;
        check(zero, "a refusal leaves all 616 bytes zero");
    }
    check(agxw_g17_params_build(NULL, j813, &junk) == AGXW_G17_PARAMS_ERR_ARGUMENT &&
              agxw_g17_params_build(&m5, NULL, &junk) == AGXW_G17_PARAMS_ERR_ARGUMENT &&
              agxw_g17_params_build(&m5, j813, NULL) == AGXW_G17_PARAMS_ERR_ARGUMENT,
          "NULL arguments are refused");

    fprintf(report, "RESULT %s %u/%u\n", failures ? "FAIL" : "PASS", checks - failures, checks);
    fclose(report);
    return failures ? 1 : 0;
}

static uint64_t field(const char *line, const char *key, int *ok)
{
    char pattern[32];
    const char *at;
    snprintf(pattern, sizeof(pattern), " %s=", key);
    at = strstr(line, pattern);
    if (at == NULL)
    {
        *ok = 0;
        return 0;
    }
    return strtoull(at + strlen(pattern), NULL, 16);
}

int main(int argc, char **argv)
{
    const struct agxw_hardware_profile *j813 = agxw_profile_lookup(AGXW_PROFILE_J813);
    char line[512];
    FILE *in, *out;

    if (argc == 3 && strcmp(argv[1], "--checks") == 0)
        return run_checks(argv[2]);
    if (argc != 3)
    {
        fprintf(stderr, "usage: %s cases.txt results.txt | --checks out.txt\n", argv[0]);
        return 2;
    }
    in = fopen(argv[1], "r");
    out = fopen(argv[2], "w");
    if (in == NULL || out == NULL)
        return 2;
    while (fgets(line, sizeof(line), in) != NULL)
    {
        struct agxw_g17_params_identity id;
        struct agxw_g17_params_global params;
        char name[128];
        int ok = 1, e;

        if (sscanf(line, "%127s", name) != 1)
            continue;
        id.id_version = (uint32_t)field(line, "version", &ok);
        id.id_counts_1 = (uint32_t)field(line, "counts", &ok);
        id.core_masks[0] = (uint32_t)field(line, "mask0", &ok);
        id.core_masks[1] = (uint32_t)field(line, "mask1", &ok);
        id.core_masks[2] = (uint32_t)field(line, "mask2", &ok);
        (void)field(line, "ram", &ok); /* the KMD has no RAM-derived field */
        if (!ok)
        {
            fprintf(out, "%s BADCASE -\n", name);
            continue;
        }
        memset(&params, 0x5a, sizeof(params));
        e = agxw_g17_params_build(&id, j813, &params);
        if (e != 0)
        {
            fprintf(out, "%s ERR:%d -\n", name, -e);
            continue;
        }
        fprintf(out, "%s OK ", name);
        for (size_t i = 0; i < sizeof(params); i++)
            fprintf(out, "%02x", ((const unsigned char *)&params)[i]);
        fputc('\n', out);
    }
    fclose(in);
    fclose(out);
    return 0;
}
