/* SPDX-License-Identifier: MIT */
/*
 * 0.19.18.0: evidence of a refused G17 render command
 * (drivers/AppleAgxWddm/FAILURE-MODES-refusal-evidence.md). WDK-free and pure:
 * the miniport calls these under DeviceLock and persists the record later,
 * at PASSIVE with no lock held; the offline E2E and the replay tool
 * (integration/agx-wddm-g17-refusal) call the same functions.
 *
 *   agxw_g17_refusal_account: one command-check refusal of the boot. Fills the
 *     ledger's record for the first one only, counts every one, and returns
 *     the REFUSAL journal line (agxw_agx3_boot.h AGXW_G17_REASON_REFUSAL).
 *   agxw_g17_refusal_record_fill: the persisted record (AgxwRefusalRecord)
 *     from the command bytes the KMD received, the job's evidence and where
 *     it came from.
 */
#ifndef AGXW_G17_REFUSAL_H
#define AGXW_G17_REFUSAL_H

#include <stddef.h>
#include <stdint.h>

#include "agxw_agx3_job.h"

#if defined(__cplusplus)
extern "C" {
#endif

#define AGXW_G17_REFUSAL_MAGIC UINT32_C(0x46373147) /* 'G17F' */
#define AGXW_G17_REFUSAL_VERSION 2u /* 2: process ordinal, opt-in payload (0.19.18.0) */
/* The command bytes kept: an 8-byte drm_asahi cmd_header plus the payload. */
#define AGXW_G17_REFUSAL_BYTES 4096u
#define AGXW_G17_REFUSAL_HEADER_BYTES 8u
#define AGXW_G17_REFUSAL_NO_FIELD UINT32_C(0xffffffff)
/* REFUSAL lines journaled per boot before only powers of two of the count are. */
#define AGXW_G17_REFUSAL_JOURNAL_FIRST 8u

enum agxw_g17_refusal_site {
    AGXW_G17_REFUSAL_SITE_SUBMIT = 1, /* agxw_g17_job_submit: translate + compare */
    AGXW_G17_REFUSAL_SITE_OPEN = 2    /* agxw_g17_job_open's first command: translate */
};
#define AGXW_G17_REFUSAL_TRUNCATED 0x1u /* flags: payload kept, command_bytes > AGXW_G17_REFUSAL_BYTES */
#define AGXW_G17_REFUSAL_PAYLOAD 0x2u   /* flags: bytes[] holds the command (opt-in) */
/* The driver-key REG_DWORD that opts in to keeping the command bytes
 * (FAILURE-MODES-refusal-evidence.md L2); absent or 0: status, detail,
 * mismatch, sizes and SHA-256 only. */
#define AGXW_G17_REFUSAL_PAYLOAD_VALUE_NAME L"AgxwPersistRefusedPayload"

/* The REFUSAL line's where (FAILURE-MODES-refusal-evidence.md, "What is added" 3). */
#define AGXW_G17_REFUSAL_WHERE_JOB_CHECK (1u << 12)
#define AGXW_G17_REFUSAL_WHERE_RANGE (1u << 13)
#define AGXW_G17_REFUSAL_WHERE_PERSISTED (1u << 14)
#define AGXW_G17_REFUSAL_WHERE_TRUNCATED (1u << 15)
#define AGXW_G17_REFUSAL_WHERE_NO_FIELD 0xfffu

/* Where the refused command came from (filled by the miniport). */
struct agxw_g17_refusal_origin {
    uint32_t site;             /* enum agxw_g17_refusal_site */
    uint32_t generation;       /* the job's last retired generation (0 at open) */
    uint32_t fence;            /* SubmissionFenceId */
    uint32_t vm_slot;          /* the render adapter's VM slot (VmId) */
    uint32_t ttbat_context;    /* TTBAT slot 5..62 */
    uint32_t context_id;       /* the WDDM context's id */
    uint32_t ordinal;          /* A12: the device's ordinal on the boot's job */
    uint32_t first_generation; /* A12: the job's generation when this device bound */
    uint32_t handoff;          /* 1: this device took a retained job over (A11) */
    uint32_t keep_payload;     /* 1: keep the command bytes (AgxwPersistRefusedPayload) */
    uint64_t process_ordinal;  /* the process's per-boot CreateProcess ordinal (never its handle) */
    uint64_t owner_pid;        /* its owner process id */
    uint64_t interrupt_time;   /* KeQueryInterruptTime at the refusal (100 ns since boot) */
};

/* AgxwRefusalRecord (REG_BINARY), little-endian, no pointers. */
struct agxw_g17_refusal_record {
    uint32_t magic;
    uint32_t version;
    uint32_t size;
    uint32_t site;
    uint32_t command_bytes;    /* received: header + payload */
    uint32_t captured_bytes;   /* kept in bytes[]: 0 without the opt-in, else min(command_bytes, 4096) */
    uint32_t flags;            /* AGXW_G17_REFUSAL_PAYLOAD, AGXW_G17_REFUSAL_TRUNCATED */
    uint32_t persist_attempts; /* registry writes tried before the one that stored this */
    uint8_t sha256[32];        /* SHA-256 of all command_bytes */
    /* struct agxw_g17_job_refusal, flattened */
    int32_t job_status;
    int32_t translate_status;
    uint32_t step;             /* enum agxw_g17_translate_step */
    uint32_t job_check;        /* AGXW_G17_JOB_CHECK_USC, else 0 */
    uint32_t field;            /* payload byte offset of the refused field, or NO_FIELD */
    uint32_t covers_calls;
    uint32_t range_refused;
    uint32_t range_access;
    uint64_t value;            /* that field's value */
    uint64_t range_address;
    uint64_t range_size;
    uint32_t mismatch;         /* enum agxw_g17_job_mismatch */
    uint32_t mismatch_mask;
    uint64_t retained[AGXW_G17_JOB_COMPARED]; /* width, height, layers, utile_config, tib_blocks */
    uint64_t command[AGXW_G17_JOB_COMPARED];  /* the command's (compared == 1) */
    /* struct agxw_g17_refusal_origin */
    uint32_t generation;
    uint32_t fence;
    uint32_t vm_slot;
    uint32_t ttbat_context;
    uint32_t context_id;
    uint32_t ordinal;
    uint32_t first_generation;
    uint32_t handoff;
    uint64_t process_ordinal;
    uint64_t owner_pid;
    uint64_t interrupt_time;
    uint32_t compared;         /* the five comparisons ran */
    uint32_t reserved;
    uint8_t bytes[AGXW_G17_REFUSAL_BYTES];
};

/* The boot's refusals. Caller-serialized (DeviceLock in the miniport). */
struct agxw_g17_refusal_ledger {
    uint32_t count;    /* command-check refusals this boot (saturating) */
    uint32_t captured; /* 1: record holds the first */
    struct agxw_g17_refusal_record record;
};

/* What agxw_g17_refusal_account asks the caller to do. */
struct agxw_g17_refusal_note {
    uint32_t journal;  /* 1: record the REFUSAL line below */
    uint32_t captured; /* 1: this refusal filled ledger->record; persist it (flushed) */
    uint32_t count;    /* the boot's refusals, this one included */
    int32_t status;    /* the line: translate_status */
    uint32_t where;
    uint32_t reserved;
    uint64_t detail;
};

void agxw_g17_refusal_ledger_init(struct agxw_g17_refusal_ledger *ledger);

/* `command` is the whole command the KMD received (8-byte header + payload). */
void agxw_g17_refusal_record_fill(struct agxw_g17_refusal_record *record, const uint8_t *command,
                                  size_t command_bytes, const struct agxw_g17_job_refusal *evidence,
                                  const struct agxw_g17_refusal_origin *origin);

/* Account one refusal whose evidence->status != 0. */
void agxw_g17_refusal_account(struct agxw_g17_refusal_ledger *ledger, const uint8_t *command,
                              size_t command_bytes, const struct agxw_g17_job_refusal *evidence,
                              const struct agxw_g17_refusal_origin *origin,
                              struct agxw_g17_refusal_note *note);

/* The REFUSAL line for a filled record (as agxw_g17_refusal_account made it
 * for the refusal it holds, with `count` and `persisted`). */
void agxw_g17_refusal_line(const struct agxw_g17_refusal_record *record, uint32_t count,
                           int persisted, int32_t *status, uint32_t *where, uint64_t *detail);

#if defined(__cplusplus)
}
#endif
#endif
