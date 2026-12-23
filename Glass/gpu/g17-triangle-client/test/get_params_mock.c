/* SPDX-License-Identifier: MIT */
/*
 * Host harness for --get-params: runs the client's g17tc_get_params and
 * g17tc_gp_receipt (the code the ARM64 exe runs after OpenAdapterFromLuid)
 * against a mock KMD, and writes what the client writes -- identity.bin,
 * params.bin, receipt.json -- plus mock.json, the calls the mock saw.
 * Driven by get_params_e2e.py.
 *
 *   get_params_mock --case CASE --words ID_VERSION,ID_COUNTS_1,M0,M1,M2 --out DIR
 *
 * The mock KMD is the KMD's code, not the client's:
 * - adapter identity initialised as AppleAgxWddm.c (AgxwAddDevice) does, then
 *   the G17 publish of AppleAgxWddmUnifiedGpu.c (AgxwG17PublishParams):
 *   agxw_g17_params_build(words, J813 profile) and
 *   agxw_g17_params_identity_fill;
 * - D3DKMTQueryAdapterInfo(UMDRIVERPRIVATE) returns that identity;
 * - D3DKMTEscape is answered by a copy of AppleAgxWddmEscape.c AgxwEscape's
 *   GET_PARAMS dispatch, through a kernel-side copy written back only on
 *   success (as dxgkrnl marshals private data).
 * Any call the winsys would not make (another QAI type or size, another
 * escape op, a device handle, flags, a second escape) is recorded as
 * unexpected and fails the run (exit 101).
 *
 * Cases (one fault each, applied to the mock KMD's state; one per winsys check):
 *   ok                  as published
 *   identity_query      UMDRIVERPRIVATE refused (STATUS_NOT_SUPPORTED)
 *   identity_magic      identity.magic = 0 (not an AGXW blob)
 *   identity_version    identity.version = AGXW_ADAPTER_IDENTITY_VERSION + 1
 *   identity_size       identity.struct_size != 48
 *   contract_version    identity.contract_version = AGXW_CONTRACT_VERSION - 1
 *   params_size         identity.params_blob_size = AGXW_PARAMS_GLOBAL_SIZE (592)
 *   escape_refused      no params published (G17ParamsValid FALSE)
 *   reply_status        a successful escape whose header carries -EIO
 *   chip_mismatch       the params' chip_id is not the identity's (T6020)
 *   generation_mismatch the params' gpu_generation is 14
 *   variant_mismatch    the params' gpu_variant is 'S'
 *   revision_mismatch   the params' gpu_revision is the identity's + 1
 *   vm_layout           the params' vm_end is past the 42-bit J813 VA limit
 *   decode_pattern      all 616 bytes non-zero (every field's top byte used),
 *                       identity filled from them: a decoder check
 *
 * Exit: the client's exit code; 100 usage/IO, 101 unexpected call, 102 the
 * KMD's params code refused the words.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agxw_profile.h"
#include "g17tc_params.h"
#include "g17tc_sha256.h"
#include "uapi_e50ba38.h"

#define NT_SUCCESS_ 0x00000000
#define NT_INVALID_PARAMETER ((kmt_status)0xC000000Du)
#define NT_BUFFER_TOO_SMALL ((kmt_status)0xC0000023u)
#define NT_DEVICE_NOT_READY ((kmt_status)0xC00000A3u)
#define NT_NOT_SUPPORTED ((kmt_status)0xC00000BBu)
/* AppleAgxWddmEscape.c */
#define AGXW_ESCAPE_ERR_IO (-5)
#define AGXW_ESCAPE_ERR_NODEV (-19)
#define AGXW_ESCAPE_ERR_INVAL (-22)

#define MOCK_HADAPTER 0x40000240u

static struct {
    struct agxw_adapter_identity identity;  /* Adapter->Identity */
    struct agxw_g17_params_global params;   /* Adapter->G17Params */
    int params_valid;                       /* Adapter->G17ParamsValid */
    int params_status;                      /* Adapter->G17ParamsStatus */
    kmt_status qai_status;                  /* fault: QueryAdapterInfo refused */
    int32_t reply_status;                   /* fault: status in a successful reply */
    char calls[8192];
    size_t calls_len;
    unsigned qai_calls, escape_calls, unexpected;
    char unexpected_why[1024];
} M;

static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    M.calls_len += (size_t)vsnprintf(M.calls + M.calls_len, sizeof(M.calls) - M.calls_len, fmt, ap);
    va_end(ap);
    if (M.calls_len >= sizeof(M.calls))
        M.calls_len = sizeof(M.calls) - 1;
}

static void unexpected(const char *why)
{
    size_t n = strlen(M.unexpected_why);
    M.unexpected++;
    snprintf(M.unexpected_why + n, sizeof(M.unexpected_why) - n, "%s%s", n ? "; " : "", why);
}

/* AppleAgxWddm.c AgxwAddDevice: the identity before StartDevice. The J414s
 * chip fields there are replaced by the G17 publish below. */
static void kmd_add_device(void)
{
    memset(&M.identity, 0, sizeof(M.identity));
    M.identity.magic = AGXW_ADAPTER_IDENTITY_MAGIC;
    M.identity.version = AGXW_ADAPTER_IDENTITY_VERSION;
    M.identity.struct_size = sizeof(struct agxw_adapter_identity);
    M.identity.contract_version = AGXW_CONTRACT_VERSION;
    M.identity.params_blob_size = AGXW_PARAMS_GLOBAL_SIZE;
    M.identity.submit_private_max_version = AGXW_SUBMIT_PRIVATE_VERSION_V5;
}

/* AppleAgxWddmUnifiedGpu.c AgxwG17PublishParams. */
static void kmd_publish(const struct agxw_g17_params_identity *words)
{
    M.params_valid = 0;
    M.params_status = agxw_g17_params_build(words, agxw_profile_lookup(AGXW_PROFILE_J813), &M.params);
    if (M.params_status != AGXW_G17_PARAMS_OK)
        return;
    agxw_g17_params_identity_fill(&M.params, &M.identity);
    M.params_valid = 1;
}

/* DxgkDdiQueryAdapterInfo(DXGKQAITYPE_UMDRIVERPRIVATE), 48-byte path. */
static kmt_status mock_qai(void *ctx, struct kmt_queryadapterinfo *q)
{
    (void)ctx;
    M.qai_calls++;
    note("%s{\"call\":\"D3DKMTQueryAdapterInfo\",\"hAdapter\":\"0x%08x\",\"type\":%d,\"bytes\":%u}",
         M.calls_len > 1 ? "," : "", q->hAdapter, q->Type, q->PrivateDriverDataSize);
    if (q->hAdapter != MOCK_HADAPTER)
        unexpected("QueryAdapterInfo on another adapter handle");
    if (q->Type != KMT_QAITYPE_UMDRIVERPRIVATE)
        unexpected("QueryAdapterInfo type other than UMDRIVERPRIVATE");
    if (q->PrivateDriverDataSize != sizeof(M.identity) || q->pPrivateDriverData == NULL) {
        unexpected("QueryAdapterInfo size other than the 48-byte identity");
        return NT_INVALID_PARAMETER;
    }
    if (M.qai_calls > 1)
        unexpected("second identity query");
    if (M.qai_status < 0)
        return M.qai_status;
    memcpy(q->pPrivateDriverData, &M.identity, sizeof(M.identity));
    return NT_SUCCESS_;
}

/* AppleAgxWddmEscape.c AgxwEscape, the GET_PARAMS path, on the kernel copy. */
static kmt_status kmd_escape(void *data, uint32_t size)
{
    struct agxw_escape_header *header = data, local;
    uint32_t required = 0;
    void *payload;

    if (size < sizeof(struct agxw_escape_header))
        return NT_BUFFER_TOO_SMALL;
    memcpy(&local, header, sizeof(local));
    if (agxw_escape_validate(&local, size, &required) != 0)
        return NT_INVALID_PARAMETER;
    payload = header + 1;
    if (local.op != AGXW_ESC_GET_PARAMS) {
        unexpected("escape op other than GET_PARAMS");
        return NT_INVALID_PARAMETER;
    }
    if (required != M.identity.params_blob_size) {
        header->status = AGXW_ESCAPE_ERR_INVAL;
        return NT_INVALID_PARAMETER;
    }
    /* AgxwIsG17Render(Adapter) */
    if (!M.params_valid || required != (uint32_t)sizeof(M.params)) {
        header->status = AGXW_ESCAPE_ERR_NODEV;
        return NT_DEVICE_NOT_READY;
    }
    memcpy(payload, &M.params, sizeof(M.params));
    header->status = M.reply_status; /* 0 except in the reply_status case */
    return NT_SUCCESS_;
}

/* dxgkrnl: private data copied in, the DDI runs on the copy, copied back on success. */
static kmt_status mock_escape(void *ctx, const struct kmt_escape *e)
{
    struct agxw_escape_header h;
    uint8_t *copy;
    kmt_status st;
    (void)ctx;

    M.escape_calls++;
    memset(&h, 0, sizeof(h));
    if (e->pPrivateDriverData != NULL && e->PrivateDriverDataSize >= sizeof(h))
        memcpy(&h, e->pPrivateDriverData, sizeof(h));
    if (e->hAdapter != MOCK_HADAPTER)
        unexpected("escape on another adapter handle");
    if (e->hDevice != 0)
        unexpected("escape with a device handle (the winsys escapes on the adapter)");
    if (e->Type != KMT_ESCAPE_DRIVERPRIVATE)
        unexpected("escape type other than DRIVERPRIVATE");
    if (e->Flags != 0)
        unexpected("escape flags set");
    if (e->hContext != 0)
        unexpected("escape with a context handle");
    if (M.escape_calls > 1)
        unexpected("second escape");
    if (M.qai_calls == 0)
        unexpected("escape before the identity query");
    if (e->pPrivateDriverData == NULL || e->PrivateDriverDataSize == 0) {
        unexpected("escape without private data");
        return NT_INVALID_PARAMETER;
    }
    copy = malloc(e->PrivateDriverDataSize);
    if (copy == NULL)
        exit(100);
    memcpy(copy, e->pPrivateDriverData, e->PrivateDriverDataSize);
    st = kmd_escape(copy, e->PrivateDriverDataSize);
    if (st >= 0)
        memcpy(e->pPrivateDriverData, copy, e->PrivateDriverDataSize);
    free(copy);
    note("%s{\"call\":\"D3DKMTEscape\",\"hAdapter\":\"0x%08x\",\"hDevice\":\"0x%08x\",\"type\":%d,"
         "\"flags\":%u,\"hContext\":\"0x%08x\",\"bytes\":%u,\"magic\":\"0x%08x\",\"version\":%u,\"op\":%u,"
         "\"payload_size\":%u,\"reserved\":%u,\"ntstatus\":\"0x%08x\"}",
         M.calls_len > 1 ? "," : "", e->hAdapter, e->hDevice, e->Type, e->Flags, e->hContext,
         e->PrivateDriverDataSize, h.magic, h.version, h.op, h.payload_size, h.reserved, (uint32_t)st);
    return st;
}

static int write_file(const char *dir, const char *name, const void *data, size_t size)
{
    char path[4096];
    FILE *f;
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    f = fopen(path, "wb");
    if (f == NULL || fwrite(data, 1, size, f) != size || fclose(f) != 0) {
        fprintf(stderr, "cannot write %s\n", path);
        return -1;
    }
    return 0;
}

static void remove_file(const char *dir, const char *name)
{
    char path[4096];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    remove(path);
}

static int parse_words(const char *s, struct agxw_g17_params_identity *w)
{
    uint32_t v[5];
    char *end;
    for (int i = 0; i < 5; i++) {
        unsigned long long x = strtoull(s, &end, 0);
        if (end == s || x > 0xffffffffull || (i < 4 ? *end != ',' : *end != 0))
            return -1;
        v[i] = (uint32_t)x;
        s = end + 1;
    }
    w->id_version = v[0];
    w->id_counts_1 = v[1];
    w->core_masks[0] = v[2];
    w->core_masks[1] = v[3];
    w->core_masks[2] = v[4];
    return 0;
}

static void hex(const uint8_t d[32], char out[65])
{
    g17tc_hex_digest(d, out);
}

int main(int argc, char **argv)
{
    static char receipt[1u << 20];
    static struct g17tc_gp gp;
    const char *kase = NULL, *words_arg = NULL, *out = NULL;
    struct agxw_g17_params_identity words;
    struct g17tc_gp_ops ops = {NULL, MOCK_HADAPTER, mock_qai, mock_escape};
    struct g17tc_gp_env env;
    struct g17tc_json R;
    uint8_t kmd_params_sha[32], kmd_identity_sha[32];
    char h1[65], h2[65], mock[16384];
    int code, n;

    for (int i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--case"))
            kase = argv[i + 1];
        else if (!strcmp(argv[i], "--words"))
            words_arg = argv[i + 1];
        else if (!strcmp(argv[i], "--out"))
            out = argv[i + 1];
    }
    if (kase == NULL || words_arg == NULL || out == NULL || parse_words(words_arg, &words) != 0) {
        fprintf(stderr, "usage: get_params_mock --case CASE --words V,C,M0,M1,M2 --out DIR\n");
        return 100;
    }

    /* The KMD's state: add device, publish params, then the case's fault. */
    kmd_add_device();
    kmd_publish(&words);
    if (M.params_status != AGXW_G17_PARAMS_OK) {
        fprintf(stderr, "agxw_g17_params_build refused the words: %d\n", M.params_status);
        return 102;
    }
    if (!strcmp(kase, "ok")) {
    } else if (!strcmp(kase, "identity_query")) {
        M.qai_status = NT_NOT_SUPPORTED;
    } else if (!strcmp(kase, "identity_magic")) {
        M.identity.magic = 0;
    } else if (!strcmp(kase, "identity_version")) {
        M.identity.version = AGXW_ADAPTER_IDENTITY_VERSION + 1u;
    } else if (!strcmp(kase, "identity_size")) {
        M.identity.struct_size = (uint32_t)sizeof(M.identity) - 8u;
    } else if (!strcmp(kase, "contract_version")) {
        M.identity.contract_version = AGXW_CONTRACT_VERSION - 1u;
    } else if (!strcmp(kase, "params_size")) {
        M.identity.params_blob_size = AGXW_PARAMS_GLOBAL_SIZE;
    } else if (!strcmp(kase, "escape_refused")) {
        M.params_valid = 0;
    } else if (!strcmp(kase, "reply_status")) {
        M.reply_status = AGXW_ESCAPE_ERR_IO;
    } else if (!strcmp(kase, "chip_mismatch")) {
        M.params.chip_id = 0x6020u; /* T6020, the J414s chip: params from other state */
    } else if (!strcmp(kase, "generation_mismatch")) {
        M.params.gpu_generation = 14u;
    } else if (!strcmp(kase, "variant_mismatch")) {
        M.params.gpu_variant = 0x53u; /* 'S' */
    } else if (!strcmp(kase, "revision_mismatch")) {
        M.params.gpu_revision = M.identity.gpu_revision + 1u;
    } else if (!strcmp(kase, "vm_layout")) {
        M.params.vm_end = AGXW_J813_VA_LIMIT + AGXW_PAGE_SIZE;
    } else if (!strcmp(kase, "decode_pattern")) {
        uint8_t *p = (uint8_t *)&M.params;
        for (size_t i = 0; i < sizeof(M.params); i++) {
            p[i] = (uint8_t)(i * 151u + 7u);
            if (p[i] == 0)
                p[i] = 0xa5;
        }
        agxw_g17_params_identity_fill(&M.params, &M.identity);
    } else {
        fprintf(stderr, "unknown case %s\n", kase);
        return 100;
    }
    g17tc_sha256(&M.params, sizeof(M.params), kmd_params_sha);
    g17tc_sha256(&M.identity, sizeof(M.identity), kmd_identity_sha);

    /* What the client does after OpenAdapterFromLuid. */
    remove_file(out, "identity.bin");
    remove_file(out, "params.bin");
    remove_file(out, "receipt.json");
    note("[");
    code = g17tc_get_params(&ops, &gp);
    note("]");

    memset(&env, 0, sizeof(env));
    env.tool_version = "1";
    env.run_id = "host-mock";
    env.pnp_instance = "ACPI\\AURA8170\\0";
    env.description_match = "Apple M5 GPU";
    env.adapter_description = "mock AppleAgxWddm (host test)";
    env.luid_low = 0x0001a2b3u;
    env.luid_high = 0;
    env.adapter_selected = 1;
    env.pnp_matched = 1;
    env.description_matched = 1;
    env.hadapter = MOCK_HADAPTER;
    env.exit_code = code;
    env.failure = gp.failure;
    if (gp.identity_valid)
        env.identity_written = write_file(out, "identity.bin", gp.identity_bytes, sizeof(gp.identity_bytes)) == 0;
    if (gp.params_valid)
        env.params_written = write_file(out, "params.bin", gp.params_bytes, sizeof(gp.params_bytes)) == 0;
    env.closed = 1;
    env.close_ntstatus = 0;
    if (g17tc_gp_receipt(&R, receipt, sizeof(receipt), &gp, &env) != 0 ||
        write_file(out, "receipt.json", receipt, R.len) != 0)
        return 100;

    hex(kmd_params_sha, h1);
    hex(kmd_identity_sha, h2);
    n = snprintf(mock, sizeof(mock),
                 "{\"case\":\"%s\",\"words\":{\"id_version\":\"0x%08x\",\"id_counts_1\":\"0x%08x\","
                 "\"core_masks\":[\"0x%08x\",\"0x%08x\",\"0x%08x\"]},\"kmd_params_status\":%d,"
                 "\"kmd_params_valid\":%s,\"kmd_params_sha256\":\"%s\",\"kmd_identity_sha256\":\"%s\","
                 "\"kmt_layout_checks\":%d,\"calls\":%s,\"unexpected\":%u,\"unexpected_why\":\"%s\","
                 "\"client_exit_code\":%d}\n",
                 kase, words.id_version, words.id_counts_1, words.core_masks[0], words.core_masks[1],
                 words.core_masks[2], M.params_status, M.params_valid ? "true" : "false", h1, h2,
                 g17tc_kmt_layout_checks(), M.calls, M.unexpected, M.unexpected_why, code);
    if (n < 0 || (size_t)n >= sizeof(mock) || write_file(out, "mock.json", mock, (size_t)n) != 0)
        return 100;
    return M.unexpected ? 101 : code;
}
