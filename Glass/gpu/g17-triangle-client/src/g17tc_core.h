/* SPDX-License-Identifier: MIT */
#ifndef G17TC_CORE_H
#define G17TC_CORE_H
/*
 * Everything the J813 G17 triangle client does that does not need Windows:
 * the bundle -> allocation plan, the exact submit bytes, the private-data
 * blobs, output classification and a small JSON writer. No libc beyond
 * memcpy/memset/memcmp, so the same objects link into the CRT-free Windows
 * client and into the host test.
 */
#include <stddef.h>
#include <stdint.h>

#include "agxw_contract.h"
#include "agxw_agx3_bundle.h"
#include "agxw_agx3_uapi.h"
#include "kmd_uapi.h"

#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "the submit encoding is little-endian, like both AGX and Windows/arm64"
#endif

/* ---- fixed facts (cited) ---- */

/* queue usc_exec_base: agxw_agx3_job.c USC_EXEC_BASE, m5-drm-render.c USC_BASE */
#define G17TC_USC_BASE UINT64_C(0x10000000000)
#define G17TC_USC_WINDOW (UINT64_C(1) << 32)
/* Default DMA (command) buffer VA: the J813 profile's data_start
 * (agxw_profile.c), outside the driver-private range and both bundle windows. */
#define G17TC_DEFAULT_DMA_VA UINT64_C(0x4000000000)
/* D3DDDI_RESERVEGPUVIRTUALADDRESS granularity and the 64 KiB VidMm page the
 * KMD asks for (patches 0036/0043; AppleAgxWddmMemory.c Alignment). */
#define G17TC_WDDM_GRANULE UINT64_C(0x10000)
#define G17TC_WDDM_4K UINT64_C(0x1000)
#define G17TC_PAGE UINT64_C(0x4000)
#define G17TC_ALLOC_ALIGN_LOG2 16u
/* replay.c / agxw_agx3_job.c: a run is at most 64 contiguous same-flag pages. */
#define G17TC_RUN_MAX_PAGES 64u
#define G17TC_MAX_SEGMENTS AGXW_G17_BUNDLE_MAX_PAGES
#define G17TC_OUTPUT_PAGES (AGXW_G17_TRIANGLE_BYTES / AGXW_G17_BUNDLE_PAGE)

#define G17TC_CMDBUF_BYTES \
    (sizeof(struct ntasi_kmd_uapi_cmd_header) + sizeof(struct agxw_g17_uapi_cmd_render))
#define G17TC_DMA_BYTES (sizeof(struct agxw_dma_header) + G17TC_CMDBUF_BYTES)

enum g17tc_map_mode {
    G17TC_MAP_EXACT = 0,  /* one allocation per run, mapped at the run's VA */
    G17TC_MAP_BLOCK64 = 1 /* one allocation per merged 64 KiB envelope */
};

enum g17tc_plan_result {
    G17TC_PLAN_OK = 0,
    G17TC_PLAN_ERR_ARGUMENT = -1,
    G17TC_PLAN_ERR_BUNDLE = -2,
    G17TC_PLAN_ERR_MIXED = -3,      /* a 64 KiB block holds RO and RW pages */
    G17TC_PLAN_ERR_USC_SPLIT = -4,  /* a segment straddles the USC window edge */
    G17TC_PLAN_ERR_OUTPUT = -5,     /* an output page is not in any segment */
    G17TC_PLAN_ERR_DMA = -6,        /* DMA VA misaligned or overlapping */
    G17TC_PLAN_ERR_CAPACITY = -7
};

struct g17tc_segment {
    uint64_t va;          /* GPU VA the allocation is mapped at */
    uint64_t map_bytes;   /* bytes mapped (16 KiB multiple) */
    uint64_t alloc_bytes; /* allocation size (64 KiB multiple) */
    uint32_t flags;       /* AGXW_G17_BUNDLE_RO / _RW */
    uint32_t first_page;  /* bundle page index */
    uint32_t page_count;  /* bundle pages inside this segment */
    uint32_t exec;        /* inside [usc_base, usc_base + 4 GiB) */
    uint32_t reservation; /* index into plan->reservation */
    uint32_t pad;
};

struct g17tc_range {
    uint64_t base;
    uint64_t size;
};

struct g17tc_output_page {
    uint32_t segment;
    uint32_t pad;
    uint64_t offset;
};

struct g17tc_plan {
    uint32_t mode;
    uint32_t run_count;
    uint32_t segment_count;
    uint32_t reservation_count;
    uint64_t usc_base;
    uint64_t gap_bytes;  /* mapped bytes not backed by bundle pages */
    uint64_t data_bytes; /* bundle bytes */
    uint64_t dma_va;     /* DMA buffer allocation, mapped G17TC_WDDM_GRANULE */
    struct g17tc_segment segment[G17TC_MAX_SEGMENTS];
    struct g17tc_range reservation[G17TC_MAX_SEGMENTS];
    struct g17tc_output_page output[G17TC_OUTPUT_PAGES];
};

/* Build the plan. `dma_va` must be 64 KiB aligned and clear of every bundle
 * reservation. Pure; validates everything it relies on. */
int g17tc_plan_build(const struct agxw_g17_bundle *bundle, uint32_t mode, uint64_t usc_base,
                     uint64_t dma_va, struct g17tc_plan *plan);
const char *g17tc_plan_result_name(int result);

/* ---- submit bytes ---- */

/* The M5 triangle render command, field for field as
 * integration/agx-wddm-g17-job/replay.c triangle_uapi(). */
void g17tc_triangle_uapi(struct agxw_g17_uapi_cmd_render *c);

/* ADM1 header + ntasi_kmd_uapi_cmd_header(RENDER, 448, NONE, NONE) + payload,
 * encoded through the structs the KMD compiles. Returns G17TC_DMA_BYTES. */
size_t g17tc_encode_dma(uint8_t *out, size_t capacity);

/* Submit private data. version 1: the 24-byte header. version 5: header,
 * read ranges (every mapped bundle segment, adjacent ones coalesced, sorted),
 * the same ranges again as clean ranges, flags READ|CLEAN|HOST_WRITES_RELEASED.
 * Returns bytes written, or 0 on refusal. */
size_t g17tc_encode_private(const struct g17tc_plan *plan, uint32_t version, uint8_t *out,
                            size_t capacity, uint32_t *range_count);

void g17tc_alloc_private(uint64_t alloc_bytes, struct agxw_alloc_private *out);
void g17tc_context_private(uint64_t usc_base, struct agxw_context_private *out);

/* WDDM mapping request for a segment (Protection / DriverProtection). */
void g17tc_segment_protection(const struct g17tc_segment *s, int ro_as_rw, int no_exec,
                              uint64_t *protection, uint64_t *driver_protection);

/* ---- upload digest: sha256 over (va LE64, flags LE32, 16 KiB data) per
 * bundle page in bundle order. ---- */
struct g17tc_sha256;
void g17tc_digest_page(struct g17tc_sha256 *s, uint64_t va, uint32_t flags, const uint8_t *page);

/* ---- output ---- */
struct g17tc_output_class {
    uint32_t bytes_a5;  /* bytes still 0xa5 */
    uint32_t pixels_a5; /* pixels still a5a5a5a5 */
    const char *name;   /* "untouched" | "partial" | "written" */
};
void g17tc_classify_output(const uint8_t *rgba, struct g17tc_output_class *out);

/* ---- exit codes (README "Exit codes"; shared with the host test) ---- */
enum g17tc_exit {
    G17TC_EXIT_PASS = 0,
    G17TC_EXIT_USAGE = 1,
    G17TC_EXIT_INPUT = 2,
    G17TC_EXIT_ADAPTER = 3,
    G17TC_EXIT_SETUP = 4,
    G17TC_EXIT_MEMORY = 5,
    G17TC_EXIT_SUBMIT = 6,
    G17TC_EXIT_TIMEOUT = 7,
    G17TC_EXIT_WAIT = 8,
    G17TC_EXIT_OUTPUT = 9,
    G17TC_EXIT_WRITE = 10,
    G17TC_EXIT_SELFTEST = 11,
    G17TC_EXIT_NOT_BIT_EXACT = 12,
    /* --get-params only (g17tc_params.h) */
    G17TC_EXIT_GP_IDENTITY = 13, /* identity query failed or refused by the winsys's checks */
    G17TC_EXIT_GP_ESCAPE = 14,   /* GET_PARAMS escape call or reply status failed */
    G17TC_EXIT_GP_MISMATCH = 15, /* GET_PARAMS does not describe the identity's adapter */
    G17TC_EXIT_GP_VM_LAYOUT = 16 /* GET_PARAMS VM window is not a well-formed layout */
};

/* ---- command-line numbers, UTF-16 as CommandLineToArgvW returns them:
 * decimal or 0x-hex, no sign, no overflow. 0 or -1. ---- */
int g17tc_parse_u64_w(const uint16_t *s, uint64_t *out);

/* ---- --repeat N: N generations of the same job on one device ---- */
#define G17TC_REPEAT_MIN 1u
#define G17TC_REPEAT_MAX 64u
int g17tc_parse_repeat(const uint16_t *s, uint32_t *out); /* 1..64, else -1 */

enum g17tc_wait_result {
    G17TC_WAIT_NOT_REACHED = 0,
    G17TC_WAIT_SIGNALLED = 1,
    G17TC_WAIT_TIMEOUT = 2,
    G17TC_WAIT_ERROR = 3 /* the wait call or the event wait failed */
};

/* First failing condition wins, in this order (g17tc_gen_judge). */
enum g17tc_gen_verdict {
    G17TC_GEN_PASS = 0,
    G17TC_GEN_REFILL,        /* output pages not all 0xa5 after the refill: not submitted */
    G17TC_GEN_FENCE_REUSED,  /* fence already >= this generation's value: not submitted */
    G17TC_GEN_SUBMIT,        /* SubmitCommand or the GPU signal refused */
    G17TC_GEN_DEVICE_ERROR,  /* fence reads all ones (device removed / reset) */
    G17TC_GEN_TIMEOUT,
    G17TC_GEN_WAIT_ERROR,
    G17TC_GEN_FENCE_LOW,     /* event fired, fence below this generation's value */
    G17TC_GEN_FENCE_AHEAD,   /* fence above any value this client has signalled */
    G17TC_GEN_NO_IMAGE,
    G17TC_GEN_UNTOUCHED,
    G17TC_GEN_PARTIAL,
    G17TC_GEN_ORACLE,
    G17TC_GEN_NOT_BIT_EXACT,
    G17TC_GEN_VERDICTS
};

struct g17tc_gen {
    /* filled by the client */
    uint32_t gen;             /* 1-based */
    uint32_t refill_bytes_a5; /* 0xa5 bytes read back after the refill, before submit */
    uint64_t signal_value;    /* == gen: the fence starts at 0, +1 per generation */
    uint64_t fence_before;    /* CPU-visible fence value just before the submit */
    uint64_t fence_after;     /* CPU-visible fence value after the wait */
    uint64_t wait_ms;
    uint32_t fence_visible;   /* the monitored fence has a CPU-visible value */
    uint32_t submitted;       /* SubmitCommand and the GPU signal both succeeded */
    uint32_t wait;            /* enum g17tc_wait_result */
    uint32_t have_image;
    uint32_t matches_linux;
    uint32_t verdict;         /* set by g17tc_repeat_commit */
    struct g17tc_output_class output;
    struct agxw_g17_triangle_check oracle;
    uint8_t sha256[32];
};

struct g17tc_repeat {
    uint32_t requested;
    uint32_t completed;    /* generations judged, a failing one included */
    uint32_t passed;
    uint32_t first_failed; /* 1-based generation; 0 = none */
    struct g17tc_gen gen[G17TC_REPEAT_MAX];
};

const char *g17tc_wait_result_name(uint32_t wait);
const char *g17tc_gen_verdict_name(uint32_t verdict);
const char *g17tc_gen_reason(uint32_t verdict);
int g17tc_gen_exit_code(uint32_t verdict);
/* The checks that decide whether the generation may be submitted at all. */
uint32_t g17tc_gen_presubmit_verdict(const struct g17tc_gen *g);
uint32_t g17tc_gen_judge(const struct g17tc_gen *g);

/* requested outside 1..64 makes g17tc_repeat_next return NULL at once. */
void g17tc_repeat_init(struct g17tc_repeat *r, uint32_t requested);
/* The next generation's slot (gen and signal_value set), or NULL once every
 * requested generation ran or one failed: the loop stops at the first
 * failure. Idempotent until g17tc_repeat_commit. */
struct g17tc_gen *g17tc_repeat_next(struct g17tc_repeat *r);
/* Judge the slot g17tc_repeat_next returned, count it; returns the verdict. */
uint32_t g17tc_repeat_commit(struct g17tc_repeat *r);
/* 1 only if every requested generation ran and matched Linux. */
int g17tc_repeat_passed(const struct g17tc_repeat *r);

/* ---- advisory: what the in-tree KMD validators say today ---- */
struct g17tc_advisory {
    int context_private;          /* agxw_context_private_validate(.., 0, 0) */
    int submit_private;           /* agxw_submit_private_validate */
    uint32_t va_protection_fail;  /* segments agxw_va_protection_validate refuses */
    uint32_t segments_not_j813_user; /* agxw_profile_user_range(J813) refusals */
    uint32_t segments_not_g14_user;  /* agxw_va_range_is_user (39-bit) refusals */
    int dma_j813_user;            /* 1 if the DMA buffer is J813 user range */
};
void g17tc_advisory_eval(const struct g17tc_plan *plan, const uint8_t *private_data,
                         uint32_t private_size, int ro_as_rw, int no_exec,
                         struct g17tc_advisory *out);

/* ---- tiny JSON writer (no libc) ---- */
struct g17tc_json {
    char *buf;
    size_t cap;
    size_t len;
    int overflow;
    uint32_t depth;
    uint8_t first[24];
};
void g17tc_json_init(struct g17tc_json *j, char *buf, size_t cap);
void g17tc_json_obj_begin(struct g17tc_json *j, const char *key);
void g17tc_json_obj_end(struct g17tc_json *j);
void g17tc_json_arr_begin(struct g17tc_json *j, const char *key);
void g17tc_json_arr_end(struct g17tc_json *j);
void g17tc_json_str(struct g17tc_json *j, const char *key, const char *value);
void g17tc_json_strn(struct g17tc_json *j, const char *key, const char *value, size_t n);
void g17tc_json_u64(struct g17tc_json *j, const char *key, uint64_t value);
void g17tc_json_i64(struct g17tc_json *j, const char *key, int64_t value);
void g17tc_json_hex(struct g17tc_json *j, const char *key, uint64_t value);
void g17tc_json_hex32(struct g17tc_json *j, const char *key, uint32_t value);
void g17tc_json_bool(struct g17tc_json *j, const char *key, int value);
void g17tc_json_null(struct g17tc_json *j, const char *key);
void g17tc_json_digest(struct g17tc_json *j, const char *key, const uint8_t digest[32]);
/* Insert pre-formatted JSON text as a value. */
void g17tc_json_raw(struct g17tc_json *j, const char *key, const char *raw, size_t n);
/* Terminate with '\0' (not counted in len); returns 0 unless overflowed. */
int g17tc_json_finish(struct g17tc_json *j);

size_t g17tc_strlen(const char *s);
void g17tc_hex_digest(const uint8_t digest[32], char out[65]);

/* One generation's fields (no enclosing braces): the "repeat_gen" step and
 * each receipt repeat.generations[] entry. sha256 is the first 16 hex. */
void g17tc_gen_json(struct g17tc_json *j, const struct g17tc_gen *g);
/* {"requested","completed","passed","first_failed_gen","fail_image",
 *  "generations":[...]}; fail_image NULL encodes null. */
void g17tc_repeat_json(struct g17tc_json *j, const char *key, const struct g17tc_repeat *r,
                       const char *fail_image);

#endif
