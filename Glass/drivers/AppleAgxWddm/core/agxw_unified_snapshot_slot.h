/* SPDX-License-Identifier: MIT */
#ifndef AGXW_UNIFIED_SNAPSHOT_SLOT_H
#define AGXW_UNIFIED_SNAPSHOT_SLOT_H
/*
 * 0.20.3.0 U1a: which memory the two standard snapshot slots took, and why.
 * Start parameter AgxwSnapshotSlotCache (REG_DWORD, device driver key),
 * read once at pool init: absent or 0 = mode 0, the released pool slots
 * (MmNonCached); 1 = mode 1, the slots in chunks of their own,
 * MmWriteCombined, taken at pool init; anything else = mode 0, recorded as
 * unknown. Registry value AgxwSnapshotSlotV1 (REG_BINARY, device driver
 * key), written at pool init and at the first reservation (when applied is
 * final; that write is followed by one key flush). Decoder:
 * integration/j813-unified-display/decode-snapshot-slot-v1.py. WDK-free.
 */
#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

#define AGXW_UNIFIED_SNAPSHOT_SLOT_MAGIC UINT32_C(0x5133314a) /* 'J13Q' */
#define AGXW_UNIFIED_SNAPSHOT_SLOT_VERSION 1u
#define AGXW_UNIFIED_SNAPSHOT_SLOT_ABSENT UINT32_C(0xFFFFFFFF) /* the parameter was not set */
#define AGXW_UNIFIED_SNAPSHOT_SLOT_RELEASED 0u /* mode 0: the released pool slots */
#define AGXW_UNIFIED_SNAPSHOT_SLOT_OWN_WC 1u   /* mode 1: own write-combined chunks */

struct agxw_unified_snapshot_slot_v1 {
    uint32_t magic;
    uint32_t version;
    uint32_t bytes;
    uint32_t requested;           /* the DWORD read; ABSENT when not set */
    uint32_t applied;             /* RELEASED or OWN_WC */
    int32_t status;               /* 0; else the mode-1 allocation's NTSTATUS, STATUS_BUFFER_TOO_SMALL
                                     (reservation over the own capacity) or STATUS_NOT_SUPPORTED (unknown) */
    uint32_t slot_pages;          /* 16 KiB pages reserved per slot; 0 until the first reservation */
    uint32_t own_capacity_pages;  /* per slot, when the own chunks exist; else 0 */
    uint32_t copy_loop_requested; /* U4's AgxwUnifiedSnapshotCopyLoop; ABSENT when not set */
    uint32_t copy_loop_applied;   /* 0 or 1 */
};

#if !defined(__cplusplus)
_Static_assert(sizeof(struct agxw_unified_snapshot_slot_v1) == 40, "AgxwSnapshotSlotV1 is 40 bytes");
#endif

#if defined(__cplusplus)
}
#endif

#endif
