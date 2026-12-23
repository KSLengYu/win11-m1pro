/* SPDX-License-Identifier: MIT */
/*
 * --get-params core: the Honeykrisp D3DKMT winsys's pre-device reads and
 * checks, the decode and the receipt. No libc beyond mem*; see
 * g17tc_params.h and FAILURE-MODEL.md section 22.
 */
#include "g17tc_params.h"

#include <string.h>

#include "agxw_profile.h"
#include "g17tc_sha256.h"

#define FIELD(name, hex, measured)                                                                   \
    {#name, (uint32_t)offsetof(struct agxw_g17_params_global, name),                                \
     (uint32_t)sizeof(((struct agxw_g17_params_global *)0)->name), hex, measured}

/* hex: receipt string "0x.."; measured: read from the SGX identity registers by
 * the G17 boot (agxw_g17_params_build: gpu_revision = ID_VERSION[15:8], the
 * counts from ID_COUNTS_1, the masks from CORE_MASKS_G14X). */
static const struct g17tc_gp_field_info k_fields[G17TC_GPF_COUNT] = {
    FIELD(features, 1, 0),
    FIELD(gpu_generation, 0, 0),
    FIELD(gpu_variant, 1, 0),
    FIELD(gpu_revision, 1, 1),
    FIELD(chip_id, 1, 0),
    FIELD(num_dies, 0, 1),
    FIELD(num_clusters_total, 0, 1),
    FIELD(num_cores_per_cluster, 0, 1),
    FIELD(max_frequency_khz, 0, 0),
    FIELD(core_masks, 1, 1),
    FIELD(vm_start, 1, 0),
    FIELD(vm_end, 1, 0),
    FIELD(vm_kernel_min_size, 1, 0),
    FIELD(max_commands_per_submission, 0, 0),
    FIELD(max_attachments, 0, 0),
    FIELD(command_timestamp_frequency_hz, 0, 0),
    FIELD(usc_generation, 0, 0),
    FIELD(gpu_hal_generation, 0, 0),
    FIELD(memory_limit, 1, 0),
    FIELD(client_memory_limit, 1, 0),
};

const struct g17tc_gp_field_info *g17tc_gp_field(uint32_t index)
{
    return index < G17TC_GPF_COUNT ? &k_fields[index] : NULL;
}

static const char *const k_check_names[G17TC_GP_CHECKS] = {
    "identity_query",
    "identity_magic",
    "identity_version",
    "identity_struct_size",
    "identity_contract_version",
    "identity_params_blob_size",
    "get_params_escape_call",
    "get_params_reply_status",
    "params_chip_id_matches_identity",
    "params_gpu_generation_matches_identity",
    "params_gpu_variant_matches_identity",
    "params_gpu_revision_matches_identity",
    "params_vm_layout_well_formed",
};

const char *g17tc_gp_check_name(uint32_t check)
{
    return check < G17TC_GP_CHECKS ? k_check_names[check] : "unknown";
}

/* Little-endian read of a field from the raw reply, independent of the
 * struct (the host test decodes the file a third way, in Python). */
static uint64_t le(const uint8_t *b, uint32_t offset, uint32_t width)
{
    uint64_t v = 0;
    uint32_t i;
    for (i = 0; i < width && i < 8u; i++)
        v |= (uint64_t)b[offset + i] << (8u * i);
    return v;
}

static uint64_t field_value(const uint8_t *params, uint32_t index)
{
    return le(params, k_fields[index].offset, k_fields[index].width);
}

static uint64_t core_mask(const uint8_t *params, uint32_t cluster)
{
    return le(params, k_fields[G17TC_GPF_CORE_MASKS].offset + 8u * cluster, 8u);
}

static void verdict(struct g17tc_gp *gp, uint32_t check, int ok, uint64_t expected, uint64_t actual)
{
    gp->check[check] = ok ? G17TC_GP_PASS : G17TC_GP_FAIL;
    gp->expected[check] = expected;
    gp->actual[check] = actual;
}

static int finish(struct g17tc_gp *gp, int code, const char *why)
{
    gp->exit_code = code;
    gp->failure = why;
    return code;
}

/* Identity words agxw_g17_params_build would turn into this reply, from its
 * measured fields: ID_VERSION family 0xb (the m5/mod.rs probe gate it
 * enforces) with ID_VERSION[15:8] = revision; ID_COUNTS_1 = dies << 16 |
 * clusters-per-die << 8 | cores; the per-cluster masks packed into the three
 * CORE_MASKS registers the way its split_core_masks unpacks them. */
static const char *derive_words(const uint8_t *params, struct agxw_g17_params_identity *w)
{
    /* NULL: derived; otherwise why no identity words fit the reply. */
    uint64_t revision = field_value(params, G17TC_GPF_GPU_REVISION);
    uint64_t dies = field_value(params, G17TC_GPF_NUM_DIES);
    uint64_t clusters = field_value(params, G17TC_GPF_NUM_CLUSTERS_TOTAL);
    uint64_t cores = field_value(params, G17TC_GPF_NUM_CORES_PER_CLUSTER);
    uint32_t c, b;

    memset(w, 0, sizeof(*w));
    if (revision > 0xffu)
        return "gpu_revision wider than ID_VERSION[15:8]";
    if (dies == 0 || dies > 0xfu)
        return "num_dies outside 1..15 (ID_COUNTS_1[19:16])";
    if (clusters % dies != 0 || clusters / dies > 0xffu)
        return "num_clusters_total is not num_dies x a byte";
    if (cores == 0 || cores > 32u)
        return "num_cores_per_cluster outside 1..32";
    if (clusters > AGXW_G17_PARAMS_MAX_CLUSTERS || clusters * cores > 96u)
        return "core masks do not fit the three CORE_MASKS registers";
    w->id_version = (0xbu << 24) | ((uint32_t)revision << 8);
    w->id_counts_1 = ((uint32_t)dies << 16) | ((uint32_t)(clusters / dies) << 8) | (uint32_t)cores;
    for (c = 0; c < (uint32_t)clusters; c++) {
        uint64_t m = core_mask(params, c);
        for (b = 0; b < (uint32_t)cores; b++) {
            uint32_t pos = c * (uint32_t)cores + b;
            if ((m >> b) & 1u)
                w->core_masks[pos / 32u] |= 1u << (pos % 32u);
        }
    }
    return NULL;
}

static void rebuild(struct g17tc_gp *gp)
{
    struct g17tc_gp_rebuild *r = &gp->rebuild;
    struct agxw_g17_params_global built;
    const uint8_t *a, *bytes = gp->params_bytes;
    uint32_t i;

    r->attempted = 1;
    r->derivation = derive_words(bytes, &r->words);
    if (r->derivation != NULL)
        return;
    r->derivation = "ok";
    r->derived = 1;
    r->result = agxw_g17_params_build(&r->words, agxw_profile_lookup(AGXW_PROFILE_J813), &built);
    a = (const uint8_t *)&built;
    g17tc_sha256(a, sizeof(built), r->sha256);
    for (i = 0; i < G17TC_GPF_COUNT; i++) {
        const struct g17tc_gp_field_info *f = &k_fields[i];
        r->differs[i] = (uint8_t)(memcmp(a + f->offset, bytes + f->offset, f->width) != 0);
        r->differing += r->differs[i];
    }
    r->matches = r->result == 0 && memcmp(a, bytes, sizeof(built)) == 0;
}

int g17tc_get_params(const struct g17tc_gp_ops *ops, struct g17tc_gp *gp)
{
    /* static: 640 bytes, and the CRT-free client has no stack probe */
    static uint8_t blob[G17TC_GP_ESCAPE_BYTES];
    const struct agxw_adapter_identity *id = &gp->identity;
    struct kmt_queryadapterinfo q;
    struct kmt_escape e;
    uint32_t required = 0, i;
    int identity_ok = 1;

    memset(gp, 0, sizeof(*gp));
    gp->rebuild.derivation = "not attempted: no GET_PARAMS reply";
    gp->failure = "";

    /* query_identity: D3DKMTQueryAdapterInfo into a zeroed 48-byte blob. */
    memset(&q, 0, sizeof(q));
    q.hAdapter = ops->adapter;
    q.Type = KMT_QAITYPE_UMDRIVERPRIVATE;
    q.pPrivateDriverData = gp->identity_bytes;
    q.PrivateDriverDataSize = G17TC_GP_IDENTITY_BYTES;
    gp->identity_queried = 1;
    gp->identity_ntstatus = ops->query_adapter_info(ops->ctx, &q);
    verdict(gp, G17TC_GP_IDENTITY_QUERY, gp->identity_ntstatus >= 0, 0, (uint32_t)gp->identity_ntstatus);
    if (gp->identity_ntstatus < 0) {
        memset(gp->identity_bytes, 0, sizeof(gp->identity_bytes));
        return finish(gp, G17TC_EXIT_GP_IDENTITY, "D3DKMTQueryAdapterInfo(UMDRIVERPRIVATE) failed");
    }
    gp->identity_valid = 1;
    memcpy(&gp->identity, gp->identity_bytes, sizeof(gp->identity));
    g17tc_sha256(gp->identity_bytes, sizeof(gp->identity_bytes), gp->identity_sha256);

    /* agx_d3dkmt_parse_identity, every check evaluated so the receipt names
     * each one; the winsys stops at the first. */
    verdict(gp, G17TC_GP_IDENTITY_MAGIC, id->magic == AGXW_ADAPTER_IDENTITY_MAGIC,
            AGXW_ADAPTER_IDENTITY_MAGIC, id->magic);
    verdict(gp, G17TC_GP_IDENTITY_VERSION, id->version == AGXW_ADAPTER_IDENTITY_VERSION,
            AGXW_ADAPTER_IDENTITY_VERSION, id->version);
    verdict(gp, G17TC_GP_IDENTITY_STRUCT_SIZE, id->struct_size == G17TC_GP_IDENTITY_BYTES,
            G17TC_GP_IDENTITY_BYTES, id->struct_size);
    verdict(gp, G17TC_GP_IDENTITY_CONTRACT, id->contract_version == AGXW_CONTRACT_VERSION,
            AGXW_CONTRACT_VERSION, id->contract_version);
    verdict(gp, G17TC_GP_IDENTITY_PARAMS_SIZE, id->params_blob_size == G17TC_GP_PARAMS_BYTES,
            G17TC_GP_PARAMS_BYTES, id->params_blob_size);
    for (i = G17TC_GP_IDENTITY_MAGIC; i <= G17TC_GP_IDENTITY_PARAMS_SIZE; i++)
        identity_ok &= gp->check[i] == G17TC_GP_PASS;
    if (!identity_ok)
        return finish(gp, G17TC_EXIT_GP_IDENTITY,
                      "adapter identity refused by the winsys's checks; GET_PARAMS not issued");

    /* d3dkmt_escape(ws, AGXW_ESC_GET_PARAMS, params, identity.params_blob_size):
     * header + zeroed payload, on the adapter, no device. */
    memset(blob, 0, sizeof(blob));
    gp->request.magic = AGXW_ESCAPE_MAGIC;
    gp->request.version = AGXW_ESCAPE_VERSION;
    gp->request.op = AGXW_ESC_GET_PARAMS;
    gp->request.payload_size = id->params_blob_size;
    memcpy(blob, &gp->request, sizeof(gp->request));
    gp->request_admitted = agxw_escape_validate(&gp->request, G17TC_GP_ESCAPE_BYTES, &required) == 0 &&
                           required == G17TC_GP_PARAMS_BYTES;
    memset(&e, 0, sizeof(e)); /* hDevice, Flags, hContext 0 */
    e.hAdapter = ops->adapter;
    e.Type = KMT_ESCAPE_DRIVERPRIVATE;
    e.pPrivateDriverData = blob;
    e.PrivateDriverDataSize = G17TC_GP_ESCAPE_BYTES;
    gp->params_requested = 1;
    gp->escape_ntstatus = ops->escape(ops->ctx, &e);
    verdict(gp, G17TC_GP_ESCAPE_CALL, gp->escape_ntstatus >= 0, 0, (uint32_t)gp->escape_ntstatus);
    if (gp->escape_ntstatus < 0)
        return finish(gp, G17TC_EXIT_GP_ESCAPE, "D3DKMTEscape(GET_PARAMS) failed");
    gp->reply_valid = 1;
    memcpy(&gp->reply, blob, sizeof(gp->reply));
    verdict(gp, G17TC_GP_ESCAPE_STATUS, gp->reply.status == 0, 0, (uint32_t)gp->reply.status);
    if (gp->reply.status != 0)
        return finish(gp, G17TC_EXIT_GP_ESCAPE, "GET_PARAMS reply status is an error (errno = -status)");
    gp->params_valid = 1;
    memcpy(gp->params_bytes, blob + sizeof(struct agxw_escape_header), sizeof(gp->params_bytes));
    g17tc_sha256(gp->params_bytes, sizeof(gp->params_bytes), gp->params_sha256);
    rebuild(gp);

    /* agx_d3dkmt_params_match_identity. */
    verdict(gp, G17TC_GP_MATCH_CHIP, field_value(gp->params_bytes, G17TC_GPF_CHIP_ID) == id->chip_id,
            id->chip_id, field_value(gp->params_bytes, G17TC_GPF_CHIP_ID));
    verdict(gp, G17TC_GP_MATCH_GENERATION,
            field_value(gp->params_bytes, G17TC_GPF_GPU_GENERATION) == id->gpu_generation, id->gpu_generation,
            field_value(gp->params_bytes, G17TC_GPF_GPU_GENERATION));
    verdict(gp, G17TC_GP_MATCH_VARIANT, field_value(gp->params_bytes, G17TC_GPF_GPU_VARIANT) == id->gpu_variant,
            id->gpu_variant, field_value(gp->params_bytes, G17TC_GPF_GPU_VARIANT));
    verdict(gp, G17TC_GP_MATCH_REVISION,
            field_value(gp->params_bytes, G17TC_GPF_GPU_REVISION) == id->gpu_revision, id->gpu_revision,
            field_value(gp->params_bytes, G17TC_GPF_GPU_REVISION));
    for (i = G17TC_GP_MATCH_CHIP; i <= G17TC_GP_MATCH_REVISION; i++)
        if (gp->check[i] != G17TC_GP_PASS)
            return finish(gp, G17TC_EXIT_GP_MISMATCH,
                          "GET_PARAMS does not describe the adapter the identity names");

    /* The user VA the winsys then checks every bind and record against. */
    {
        int r = agxw_va_layout_from_params((uint32_t)field_value(gp->params_bytes, G17TC_GPF_GPU_GENERATION),
                                           field_value(gp->params_bytes, G17TC_GPF_VM_START),
                                           field_value(gp->params_bytes, G17TC_GPF_VM_END),
                                           field_value(gp->params_bytes, G17TC_GPF_VM_KERNEL_MIN_SIZE),
                                           &gp->layout);
        verdict(gp, G17TC_GP_VM_LAYOUT, r == 0, 0, (uint64_t)(int64_t)r);
        if (r != 0)
            return finish(gp, G17TC_EXIT_GP_VM_LAYOUT,
                          "GET_PARAMS VM window is not a well-formed layout (agxw_va_layout_from_params)");
    }
    return finish(gp, G17TC_EXIT_PASS, NULL);
}

/* ---------------------------------------------------------------- receipt */

static void json_field(struct g17tc_json *R, const uint8_t *params, uint32_t i)
{
    const struct g17tc_gp_field_info *f = &k_fields[i];
    if (f->hex)
        g17tc_json_hex(R, f->name, field_value(params, i));
    else
        g17tc_json_u64(R, f->name, field_value(params, i));
}

static void json_params(struct g17tc_json *R, const uint8_t *params)
{
    uint64_t clusters = field_value(params, G17TC_GPF_NUM_CLUSTERS_TOTAL);
    uint64_t variant = field_value(params, G17TC_GPF_GPU_VARIANT);
    uint32_t i, beyond = 0, listed = clusters > AGXW_G17_PARAMS_MAX_CLUSTERS
                                            ? AGXW_G17_PARAMS_MAX_CLUSTERS
                                            : (uint32_t)clusters;
    char vchar[2] = {0, 0};

    g17tc_json_obj_begin(R, "params");
    for (i = 0; i < G17TC_GPF_COUNT; i++) {
        if (i == G17TC_GPF_CORE_MASKS) {
            g17tc_json_arr_begin(R, "core_masks");
            for (uint32_t c = 0; c < listed; c++)
                g17tc_json_hex(R, NULL, core_mask(params, c));
            g17tc_json_arr_end(R);
            for (uint32_t c = listed; c < AGXW_G17_PARAMS_MAX_CLUSTERS; c++)
                beyond += core_mask(params, c) != 0;
            g17tc_json_u64(R, "core_masks_nonzero_beyond_clusters", beyond);
            continue;
        }
        json_field(R, params, i);
        if (i == G17TC_GPF_GPU_VARIANT) {
            vchar[0] = variant >= 0x21 && variant < 0x7f ? (char)variant : 0;
            if (vchar[0])
                g17tc_json_str(R, "gpu_variant_char", vchar);
            else
                g17tc_json_null(R, "gpu_variant_char");
        }
    }
    g17tc_json_obj_end(R);
}

static void json_identity(struct g17tc_json *R, const struct g17tc_gp *gp)
{
    const struct agxw_adapter_identity *id = &gp->identity;
    if (!gp->identity_valid) {
        g17tc_json_null(R, "identity");
        return;
    }
    g17tc_json_obj_begin(R, "identity");
    g17tc_json_str(R, "file", "identity.bin");
    g17tc_json_u64(R, "bytes", sizeof(gp->identity_bytes));
    g17tc_json_digest(R, "sha256", gp->identity_sha256);
    g17tc_json_hex32(R, "magic", id->magic);
    g17tc_json_u64(R, "version", id->version);
    g17tc_json_u64(R, "struct_size", id->struct_size);
    g17tc_json_hex(R, "chip_id", id->chip_id);
    g17tc_json_u64(R, "gpu_generation", id->gpu_generation);
    g17tc_json_hex(R, "gpu_variant", id->gpu_variant);
    g17tc_json_hex(R, "gpu_revision", id->gpu_revision);
    g17tc_json_u64(R, "contract_version", id->contract_version);
    g17tc_json_hex(R, "features", id->features);
    g17tc_json_u64(R, "params_blob_size", id->params_blob_size);
    g17tc_json_u64(R, "submit_private_max_version", id->submit_private_max_version);
    g17tc_json_obj_end(R);
}

static void json_header(struct g17tc_json *R, const char *key, const struct agxw_escape_header *h)
{
    g17tc_json_obj_begin(R, key);
    g17tc_json_hex32(R, "magic", h->magic);
    g17tc_json_u64(R, "version", h->version);
    g17tc_json_u64(R, "op", h->op);
    g17tc_json_u64(R, "payload_size", h->payload_size);
    g17tc_json_i64(R, "status", h->status);
    g17tc_json_u64(R, "reserved", h->reserved);
    g17tc_json_obj_end(R);
}

static void json_get_params(struct g17tc_json *R, const struct g17tc_gp *gp)
{
    g17tc_json_obj_begin(R, "get_params");
    g17tc_json_bool(R, "requested", (int)gp->params_requested);
    if (gp->params_requested) {
        json_header(R, "request", &gp->request);
        g17tc_json_u64(R, "escape_bytes", G17TC_GP_ESCAPE_BYTES);
        g17tc_json_bool(R, "request_admitted_by_shared_validator", (int)gp->request_admitted);
        g17tc_json_hex32(R, "ntstatus", (uint32_t)gp->escape_ntstatus);
        if (gp->reply_valid) {
            json_header(R, "reply", &gp->reply);
            g17tc_json_i64(R, "errno", -(int64_t)gp->reply.status);
        } else {
            g17tc_json_null(R, "reply");
        }
    }
    if (gp->params_valid) {
        g17tc_json_str(R, "file", "params.bin");
        g17tc_json_u64(R, "bytes", sizeof(gp->params_bytes));
        g17tc_json_digest(R, "sha256", gp->params_sha256);
    } else {
        g17tc_json_null(R, "file");
        g17tc_json_null(R, "sha256");
    }
    g17tc_json_obj_end(R);
}

static void json_checks(struct g17tc_json *R, const struct g17tc_gp *gp)
{
    uint32_t i;
    g17tc_json_arr_begin(R, "checks");
    for (i = 0; i < G17TC_GP_CHECKS; i++) {
        g17tc_json_obj_begin(R, NULL);
        g17tc_json_str(R, "name", k_check_names[i]);
        g17tc_json_str(R, "result", gp->check[i] == G17TC_GP_PASS   ? "pass"
                                    : gp->check[i] == G17TC_GP_FAIL ? "fail"
                                                                    : "not_reached");
        if (gp->check[i] != G17TC_GP_NOT_REACHED) {
            if (i == G17TC_GP_IDENTITY_QUERY || i == G17TC_GP_ESCAPE_CALL) {
                g17tc_json_str(R, "expected", "NT_SUCCESS");
                g17tc_json_hex32(R, "actual", (uint32_t)gp->actual[i]);
            } else if (i == G17TC_GP_ESCAPE_STATUS || i == G17TC_GP_VM_LAYOUT) {
                g17tc_json_i64(R, "expected", 0);
                g17tc_json_i64(R, "actual", (int32_t)(uint32_t)gp->actual[i]);
            } else {
                g17tc_json_hex(R, "expected", gp->expected[i]);
                g17tc_json_hex(R, "actual", gp->actual[i]);
            }
        }
        g17tc_json_obj_end(R);
    }
    g17tc_json_arr_end(R);
}

static void json_hardware_dependent(struct g17tc_json *R)
{
    uint32_t i;
    g17tc_json_obj_begin(R, "hardware_dependent");
    g17tc_json_str(R, "note",
                   "measured by the G17 boot (ID_VERSION[15:8], ID_COUNTS_1, CORE_MASKS_G14X); every other "
                   "byte is fixed by the KMD code and the J813 profile");
    g17tc_json_arr_begin(R, "fields");
    for (i = 0; i < G17TC_GPF_COUNT; i++) {
        if (!k_fields[i].measured)
            continue;
        g17tc_json_obj_begin(R, NULL);
        g17tc_json_str(R, "name", k_fields[i].name);
        g17tc_json_u64(R, "offset", k_fields[i].offset);
        g17tc_json_u64(R, "bytes", k_fields[i].width);
        g17tc_json_obj_end(R);
    }
    g17tc_json_arr_end(R);
    g17tc_json_obj_end(R);
}

static void json_rebuild(struct g17tc_json *R, const struct g17tc_gp *gp)
{
    const struct g17tc_gp_rebuild *r = &gp->rebuild;
    uint32_t i;
    g17tc_json_obj_begin(R, "kmd_params_rebuild");
    g17tc_json_str(R, "note",
                   "advisory: agxw_g17_params_build as compiled into this client, run on identity words "
                   "reconstructed from the reply's measured fields; never changes the exit code");
    g17tc_json_bool(R, "attempted", (int)r->attempted);
    g17tc_json_str(R, "derivation", r->derivation);
    if (r->derived) {
        g17tc_json_obj_begin(R, "identity_words");
        g17tc_json_hex32(R, "id_version", r->words.id_version);
        g17tc_json_hex32(R, "id_counts_1", r->words.id_counts_1);
        g17tc_json_arr_begin(R, "core_masks");
        for (i = 0; i < 3; i++)
            g17tc_json_hex32(R, NULL, r->words.core_masks[i]);
        g17tc_json_arr_end(R);
        g17tc_json_obj_end(R);
        g17tc_json_i64(R, "result", r->result);
        g17tc_json_digest(R, "sha256", r->sha256);
        g17tc_json_bool(R, "matches", (int)r->matches);
        g17tc_json_arr_begin(R, "differing_fields");
        for (i = 0; i < G17TC_GPF_COUNT; i++)
            if (r->differs[i])
                g17tc_json_str(R, NULL, k_fields[i].name);
        g17tc_json_arr_end(R);
    }
    g17tc_json_obj_end(R);
}

int g17tc_gp_receipt(struct g17tc_json *R, char *buf, size_t cap, const struct g17tc_gp *gp,
                     const struct g17tc_gp_env *env)
{
    g17tc_json_init(R, buf, cap);
    g17tc_json_obj_begin(R, NULL);
    g17tc_json_str(R, "tool", "g17-triangle-client");
    g17tc_json_str(R, "tool_version", env->tool_version);
    g17tc_json_str(R, "mode", "get_params");
    g17tc_json_str(R, "run_id", env->run_id);
    g17tc_json_str(R, "result", env->exit_code == G17TC_EXIT_PASS ? "pass" : "fail");
    g17tc_json_u64(R, "exit_code", (uint64_t)env->exit_code);
    g17tc_json_str(R, "failure", env->failure);

    g17tc_json_obj_begin(R, "options");
    g17tc_json_str(R, "pnp_instance", env->pnp_instance);
    g17tc_json_str(R, "description_match", env->description_match);
    g17tc_json_obj_end(R);

    g17tc_json_obj_begin(R, "adapter");
    g17tc_json_bool(R, "selected", (int)env->adapter_selected);
    g17tc_json_hex32(R, "luid_high", (uint32_t)env->luid_high);
    g17tc_json_hex32(R, "luid_low", env->luid_low);
    g17tc_json_str(R, "description", env->adapter_description);
    g17tc_json_bool(R, "pnp_match", (int)env->pnp_matched);
    g17tc_json_bool(R, "description_match", (int)env->description_matched);
    g17tc_json_hex32(R, "hAdapter", env->hadapter);
    g17tc_json_obj_end(R);

    /* The calls this mode makes after opening the adapter (the winsys's). */
    g17tc_json_arr_begin(R, "calls");
    if (gp->identity_queried) {
        g17tc_json_obj_begin(R, NULL);
        g17tc_json_str(R, "call", "D3DKMTQueryAdapterInfo");
        g17tc_json_str(R, "type", "KMTQAITYPE_UMDRIVERPRIVATE");
        g17tc_json_u64(R, "bytes", G17TC_GP_IDENTITY_BYTES);
        g17tc_json_hex32(R, "ntstatus", (uint32_t)gp->identity_ntstatus);
        g17tc_json_obj_end(R);
    }
    if (gp->params_requested) {
        g17tc_json_obj_begin(R, NULL);
        g17tc_json_str(R, "call", "D3DKMTEscape");
        g17tc_json_str(R, "type", "D3DKMT_ESCAPE_DRIVERPRIVATE");
        g17tc_json_str(R, "op", "AGXW_ESC_GET_PARAMS");
        g17tc_json_hex32(R, "hDevice", 0);
        g17tc_json_u64(R, "bytes", G17TC_GP_ESCAPE_BYTES);
        g17tc_json_hex32(R, "ntstatus", (uint32_t)gp->escape_ntstatus);
        g17tc_json_obj_end(R);
    }
    g17tc_json_arr_end(R);

    json_identity(R, gp);
    json_get_params(R, gp);
    if (gp->params_valid)
        json_params(R, gp->params_bytes);
    else
        g17tc_json_null(R, "params");
    json_checks(R, gp);
    if (gp->check[G17TC_GP_VM_LAYOUT] == G17TC_GP_PASS) {
        g17tc_json_obj_begin(R, "vm_layout");
        g17tc_json_hex(R, "user_start", gp->layout.user_start);
        g17tc_json_hex(R, "user_end", gp->layout.user_end);
        g17tc_json_hex(R, "internal_start", gp->layout.internal_start);
        g17tc_json_hex(R, "internal_end", gp->layout.internal_end);
        g17tc_json_obj_end(R);
    } else {
        g17tc_json_null(R, "vm_layout");
    }
    json_hardware_dependent(R);
    json_rebuild(R, gp);

    g17tc_json_obj_begin(R, "files");
    g17tc_json_bool(R, "identity.bin", (int)env->identity_written);
    g17tc_json_bool(R, "params.bin", (int)env->params_written);
    g17tc_json_obj_end(R);
    g17tc_json_bool(R, "adapter_closed", (int)env->closed);
    if (env->closed)
        g17tc_json_hex32(R, "close_adapter_ntstatus", (uint32_t)env->close_ntstatus);

    if (env->steps != NULL) {
        g17tc_json_raw(R, "steps", env->steps, env->steps_len);
        /* The steps buffer is an open array; close it in the receipt copy. */
        if (R->len + 2 <= R->cap) {
            R->buf[R->len] = ']';
            R->len += 1;
        } else {
            R->overflow = 1;
        }
    }
    g17tc_json_obj_end(R);
    return g17tc_json_finish(R);
}
