/* SPDX-License-Identifier: MIT */
/* Stage E: per-blocker admission of the J813 unified FULL start with no GPU
 * producer. See agxw_unified_admission.h and FULL-NO-PRODUCER-FAILURES.md. */
#include "agxw_unified_admission.h"
#include "agxw_unified_noprod.h"
#include <string.h>

/* The display core's SessionArms[] (AppleDisplayDirectPlatform.c), by value:
 * 'D13B' 'D13C' 'D13D' 'D13G' 'D13H' 'D13I' 'D13L'. full-start-run.py checks
 * these values against the display core's list. */
static const uint32_t dcp_session_arms[] = {
    UINT32_C(0x44313342), UINT32_C(0x44313343), UINT32_C(0x44313344), UINT32_C(0x44313347),
    UINT32_C(0x44313348), UINT32_C(0x44313349), UINT32_C(0x4431334c)};

int agxw_unified_dcp_session_arm_accepted(uint32_t value)
{
    for (size_t i = 0; i < sizeof(dcp_session_arms) / sizeof(dcp_session_arms[0]); i++)
        if (value == dcp_session_arms[i])
            return 1;
    return 0;
}

/* Blocker 1 (primary). Admitted only for the full-no-producer mode, and there
 * only on the standard CPU-visible primary path: WARP/GDI write the shared
 * primary, Present copies it into one of two immutable snapshots, the DCP
 * scans the snapshot and retires it on its exact D590. Evidence: the
 * standard-primary workflows (run-standard.py; run-standard-scanout.py,
 * Present -> snapshot -> v3 map/flip -> D590 -> reuse with a late D590). */
uint32_t agxw_unified_admit_primary(uint32_t mode, uint32_t *reason)
{
    if (mode != AGXW_UNIFIED_MODE_FULL_NO_PRODUCER)
    {
        *reason = AGXW_UNIFIED_REASON_NOT_IN_MODE;
        return 0;
    }
    *reason = AGXW_UNIFIED_REASON_PRIMARY_STANDARD_CPU;
    return 1;
}

/* Blocker 2 (GPU lease). Admitted only as "no GPU producer for the boot": the
 * caller fixes that state before the start and the submit gate refuses every
 * render submit and GPU-write declaration (FP14-FP17). Fail-closed by
 * construction: the decision calls the gate's own export from
 * core/agxw_unified_noprod.c, so a build without the gate does not link, and
 * admits only that gate's expected version, which it records (V2
 * gpu_gate_version). */
uint32_t agxw_unified_admit_gpu_lease(uint32_t mode, uint32_t *reason, uint32_t *gate_version)
{
    *gate_version = 0;
    if (mode != AGXW_UNIFIED_MODE_FULL_NO_PRODUCER)
    {
        *reason = AGXW_UNIFIED_REASON_NOT_IN_MODE;
        return 0;
    }
    *gate_version = agxw_unified_np_gate_version();
    if (*gate_version != AGXW_UNIFIED_NP_GATE_VERSION)
    {
        *reason = AGXW_UNIFIED_REASON_GPU_GATE_MISSING;
        return 0;
    }
    *reason = AGXW_UNIFIED_REASON_GPU_NO_PRODUCER;
    return 1;
}

/* Blocker 4 (cadence). Not closed: admitted as a stated limit, the nominal
 * timer cadence (not physical vsync), with the flip start's interval check
 * (FP20-FP22). */
uint32_t agxw_unified_admit_cadence(uint32_t mode, uint32_t *reason)
{
    if (mode != AGXW_UNIFIED_MODE_FULL_NO_PRODUCER)
    {
        *reason = AGXW_UNIFIED_REASON_NOT_IN_MODE;
        return 0;
    }
    *reason = AGXW_UNIFIED_REASON_CADENCE_NOMINAL_LIMIT;
    return 1;
}

uint32_t agxw_unified_admit(const struct agxw_unified_arms *in, struct agxw_unified_admission *out)
{
    uint32_t candidate = AGXW_UNIFIED_MODE_NONE;

    memset(out, 0, sizeof(*out));
    out->blocked_before = AGXW_UNIFIED_BLOCKS_ALL;
    if (in->unified_arm == 0u)
        out->refusal = AGXW_UNIFIED_REFUSE_NOT_ARMED;
    else if (in->unified_arm != AGXW_UNIFIED_ARM)
        out->refusal = AGXW_UNIFIED_REFUSE_UNKNOWN_MODE;
    else if (!agxw_unified_dcp_session_arm_accepted(in->dcp_session_arm))
        out->refusal = AGXW_UNIFIED_REFUSE_DCP_ARM;
    else
        candidate = AGXW_UNIFIED_MODE_FULL_NO_PRODUCER;
    out->blocked_after = 0;
    if (!agxw_unified_admit_primary(candidate, &out->reason[0]))
        out->blocked_after |= AGXW_UNIFIED_BLOCK_PRIMARY;
    if (!agxw_unified_admit_gpu_lease(candidate, &out->reason[1], &out->gpu_gate_version))
        out->blocked_after |= AGXW_UNIFIED_BLOCK_GPU_LEASE;
    if (!agxw_unified_admit_cadence(candidate, &out->reason[2]))
        out->blocked_after |= AGXW_UNIFIED_BLOCK_CADENCE;
    if (candidate != AGXW_UNIFIED_MODE_NONE && out->blocked_after != 0u)
        out->refusal = AGXW_UNIFIED_REFUSE_BLOCKER;
    out->mode = candidate != AGXW_UNIFIED_MODE_NONE && out->blocked_after == 0u ? candidate
                                                                             : AGXW_UNIFIED_MODE_NONE;
    return out->mode;
}

void agxw_unified_admission_v2_fill(const struct agxw_unified_admission *a, int32_t status,
                                 uint32_t resource_count, const struct agxw_unified_arms *in,
                                 struct agxw_unified_admission_v2 *out)
{
    memset(out, 0, sizeof(*out));
    out->magic = AGXW_UNIFIED_ADMISSION_V2_MAGIC;
    out->version = AGXW_UNIFIED_ADMISSION_V2_VERSION;
    out->bytes = (uint32_t)sizeof(*out);
    out->status = status;
    out->resource_count = resource_count;
    if (a != NULL)
    {
        out->mode = a->mode;
        out->blocked_before = a->blocked_before;
        out->blocked_after = a->blocked_after;
        out->refusal = a->refusal;
        memcpy(out->reason, a->reason, sizeof(out->reason));
        out->gpu_gate_version = a->gpu_gate_version;
    }
    else
    {
        out->blocked_before = out->blocked_after = AGXW_UNIFIED_BLOCKS_ALL;
        out->refusal = AGXW_UNIFIED_REFUSE_RESOURCES;
    }
    if (in != NULL)
    {
        out->unified_arm_seen = in->unified_arm;
        out->dcp_session_arm_seen = in->dcp_session_arm;
    }
}
