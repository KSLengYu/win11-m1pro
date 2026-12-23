/* SPDX-License-Identifier: MIT */
#ifndef G17TC_PARAMS_H
#define G17TC_PARAMS_H
/*
 * --get-params: the two device-property reads the Honeykrisp D3DKMT winsys
 * issues before it creates a device, with the checks it applies to them
 * (mesa-wt/j813-g17-windows src/asahi/lib/agx_device_d3dkmt.c at ab5e5ac02dc,
 * agx_d3dkmt_open_device: query_identity -> agx_d3dkmt_parse_identity,
 * d3dkmt_escape(AGXW_ESC_GET_PARAMS) on the adapter,
 * agx_d3dkmt_params_match_identity, then agxw_va_layout_from_params on the
 * reply's VM window), the decode and the receipt fields.
 *
 * Windows-free like g17tc_core.c: the client binds the two calls to
 * D3DKMTQueryAdapterInfo / D3DKMTEscape, the host test to a mock KMD built
 * from the KMD's own code. See FAILURE-MODEL.md section 22.
 */
#include <stddef.h>
#include <stdint.h>

#include "agxw_contract.h"
#include "agxw_agx3_params.h"
#include "g17tc_core.h"
#include "g17tc_kmt.h"

/* agx_d3dkmt_parse_identity: blob_size >= sizeof, struct_size == sizeof. */
#define G17TC_GP_IDENTITY_BYTES ((uint32_t)sizeof(struct agxw_adapter_identity))
/* AGX_D3DKMT_PARAMS_GLOBAL_SIZE (agx_d3dkmt_core.h): the only layout the
 * winsys accepts; the KMD's G17 record (agxw_agx3_params.h) is that size. */
#define G17TC_GP_PARAMS_BYTES AGXW_PARAMS_GLOBAL_G17_SIZE
#define G17TC_GP_ESCAPE_BYTES ((uint32_t)sizeof(struct agxw_escape_header) + G17TC_GP_PARAMS_BYTES)

_Static_assert(sizeof(struct agxw_adapter_identity) == 48, "identity blob");
_Static_assert(sizeof(struct agxw_g17_params_global) == 616, "drm_asahi_params_global");

/* The winsys's checks, in the order it applies them. */
enum g17tc_gp_check {
    G17TC_GP_IDENTITY_QUERY = 0,       /* D3DKMTQueryAdapterInfo(UMDRIVERPRIVATE) succeeded */
    G17TC_GP_IDENTITY_MAGIC,           /* AGXW_ADAPTER_IDENTITY_MAGIC ('AGXW') */
    G17TC_GP_IDENTITY_VERSION,         /* AGXW_ADAPTER_IDENTITY_VERSION */
    G17TC_GP_IDENTITY_STRUCT_SIZE,     /* sizeof(struct agxw_adapter_identity) */
    G17TC_GP_IDENTITY_CONTRACT,        /* AGXW_CONTRACT_VERSION */
    G17TC_GP_IDENTITY_PARAMS_SIZE,     /* AGX_D3DKMT_PARAMS_GLOBAL_SIZE (616) */
    G17TC_GP_ESCAPE_CALL,              /* D3DKMTEscape succeeded */
    G17TC_GP_ESCAPE_STATUS,            /* reply header status == 0 */
    G17TC_GP_MATCH_CHIP,               /* params.chip_id == identity.chip_id */
    G17TC_GP_MATCH_GENERATION,
    G17TC_GP_MATCH_VARIANT,
    G17TC_GP_MATCH_REVISION,
    G17TC_GP_VM_LAYOUT,                /* agxw_va_layout_from_params accepts the VM window */
    G17TC_GP_CHECKS
};

enum { G17TC_GP_NOT_REACHED = 0, G17TC_GP_PASS = 1, G17TC_GP_FAIL = 2 };

/* The two thunks, called with arguments the core fills completely (the
 * client forwards them to gdi32, the host test's mock KMD checks every field):
 * D3DKMTQueryAdapterInfo {adapter, KMTQAITYPE_UMDRIVERPRIVATE, 48-byte blob}
 * and D3DKMTEscape {adapter, hDevice 0, D3DKMT_ESCAPE_DRIVERPRIVATE, Flags 0,
 * header + payload read and written in place, hContext 0}. */
struct g17tc_gp_ops {
    void *ctx;
    kmt_handle adapter;
    kmt_status (*query_adapter_info)(void *ctx, struct kmt_queryadapterinfo *q);
    kmt_status (*escape)(void *ctx, const struct kmt_escape *e);
};

/* drm_asahi_params_global fields, Mesa cd05d39 order. core_masks is one
 * 512-byte field here; the receipt lists the per-cluster masks. */
enum g17tc_gp_field {
    G17TC_GPF_FEATURES = 0,
    G17TC_GPF_GPU_GENERATION,
    G17TC_GPF_GPU_VARIANT,
    G17TC_GPF_GPU_REVISION,
    G17TC_GPF_CHIP_ID,
    G17TC_GPF_NUM_DIES,
    G17TC_GPF_NUM_CLUSTERS_TOTAL,
    G17TC_GPF_NUM_CORES_PER_CLUSTER,
    G17TC_GPF_MAX_FREQUENCY_KHZ,
    G17TC_GPF_CORE_MASKS,
    G17TC_GPF_VM_START,
    G17TC_GPF_VM_END,
    G17TC_GPF_VM_KERNEL_MIN_SIZE,
    G17TC_GPF_MAX_COMMANDS_PER_SUBMISSION,
    G17TC_GPF_MAX_ATTACHMENTS,
    G17TC_GPF_COMMAND_TIMESTAMP_FREQUENCY_HZ,
    G17TC_GPF_USC_GENERATION,
    G17TC_GPF_GPU_HAL_GENERATION,
    G17TC_GPF_MEMORY_LIMIT,
    G17TC_GPF_CLIENT_MEMORY_LIMIT,
    G17TC_GPF_COUNT
};

struct g17tc_gp_field_info {
    const char *name;
    uint32_t offset;
    uint32_t width;
    uint32_t hex;      /* receipt encodes it as a "0x.." string */
    uint32_t measured; /* from the G17 boot's identity registers: hardware-dependent */
};
const struct g17tc_gp_field_info *g17tc_gp_field(uint32_t index);

/* Advisory: the KMD's agxw_g17_params_build (compiled into the client) run on
 * identity words reconstructed from the reply's measured fields. */
struct g17tc_gp_rebuild {
    uint32_t attempted;
    uint32_t derived;       /* identity words fit the reply; result/sha256/matches are set */
    const char *derivation; /* "ok" or why no identity words fit the reply */
    struct agxw_g17_params_identity words;
    int32_t result;         /* agxw_g17_params_build */
    uint32_t matches;       /* rebuilt bytes == reply bytes */
    uint32_t differing;     /* fields that differ */
    uint8_t differs[G17TC_GPF_COUNT];
    uint8_t sha256[32];
};

struct g17tc_gp {
    uint8_t check[G17TC_GP_CHECKS];
    uint64_t expected[G17TC_GP_CHECKS];
    uint64_t actual[G17TC_GP_CHECKS];
    int32_t identity_ntstatus;
    int32_t escape_ntstatus;
    uint32_t identity_queried;  /* the query was issued */
    uint32_t identity_valid;    /* it succeeded: identity_bytes is the reply */
    uint32_t params_requested;  /* the escape was issued */
    uint32_t params_valid;      /* call and reply status succeeded: params_bytes is the reply */
    uint32_t request_admitted;  /* agxw_escape_validate admits the request */
    uint32_t reply_valid;       /* the call succeeded: reply is the header as returned */
    struct agxw_escape_header request;
    struct agxw_escape_header reply;
    struct agxw_adapter_identity identity;
    uint8_t identity_bytes[sizeof(struct agxw_adapter_identity)];
    uint8_t params_bytes[sizeof(struct agxw_g17_params_global)];
    uint8_t identity_sha256[32];
    uint8_t params_sha256[32];
    struct agxw_va_layout layout; /* agxw_va_layout_from_params, once reached */
    struct g17tc_gp_rebuild rebuild;
    int exit_code;          /* G17TC_EXIT_PASS or G17TC_EXIT_GP_* */
    const char *failure;
};

/* Run the sequence. Every field of *gp is written. Returns gp->exit_code. */
int g17tc_get_params(const struct g17tc_gp_ops *ops, struct g17tc_gp *gp);

const char *g17tc_gp_check_name(uint32_t check);

/* Everything the receipt needs besides *gp, from the platform side. */
struct g17tc_gp_env {
    const char *tool_version;
    const char *run_id;
    const char *pnp_instance;      /* UTF-8 */
    const char *description_match;
    const char *adapter_description;
    uint32_t luid_low;
    int32_t luid_high;
    uint32_t adapter_selected;     /* discovery chose exactly one adapter */
    uint32_t pnp_matched, description_matched;
    uint32_t hadapter;
    int exit_code;                 /* final: gp's, or a setup/write failure */
    const char *failure;
    uint32_t identity_written, params_written;
    uint32_t closed;
    int32_t close_ntstatus;
    const char *steps;             /* an open JSON array ("[...", no "]"), or NULL */
    size_t steps_len;
};

/* The whole receipt.json object. Returns 0 unless the buffer overflowed. */
int g17tc_gp_receipt(struct g17tc_json *R, char *buf, size_t cap, const struct g17tc_gp *gp,
                     const struct g17tc_gp_env *env);

#endif
