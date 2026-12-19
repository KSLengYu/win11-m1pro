/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * Shared UEFI -> Windows AppleMtpHid preboot handoff contract.
 *
 * When UEFI firmware (AuroraBios.efi) drives the prebooted Apple MTP
 * DockChannel before launching Windows, it consumes the one-shot 0xF0 INIT
 * packets from the DockChannel RX FIFO.  Before handing off to the OS, UEFI
 * writes this CRC32-verified record at offset 0xF8000 inside the shared 1 MiB
 * FirmwareStaging window (28 KiB below the 0xFF000 telemetry page and > 910 KiB
 * above the ~80 KiB trackpad firmware payload).
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#define APPLE_MTP_PREBOOT_HANDOFF_OFFSET         UINT32_C(0x000F8000)
#define APPLE_MTP_PREBOOT_HANDOFF_MAGIC          UINT32_C(0x4850544D) /* 'MTPH' */
#define APPLE_MTP_PREBOOT_HANDOFF_VERSION        UINT32_C(1)
#define APPLE_MTP_PREBOOT_HANDOFF_MAX_INIT       4096U

#define APPLE_MTP_PREBOOT_FLAG_STM_READY         UINT32_C(1U << 0)
#define APPLE_MTP_PREBOOT_FLAG_KB_READY          UINT32_C(1U << 1)
#define APPLE_MTP_PREBOOT_FLAG_MT_READY          UINT32_C(1U << 2)

typedef struct _APPLE_MTP_PREBOOT_HANDOFF {
    uint32_t Magic;
    uint32_t Version;
    uint32_t Flags;
    uint32_t InitStreamLen;
    uint8_t TxSeq[16];
    uint32_t Crc32;
    uint32_t Reserved;
    uint8_t InitStream[APPLE_MTP_PREBOOT_HANDOFF_MAX_INIT];
} APPLE_MTP_PREBOOT_HANDOFF;

static inline uint32_t
AppleMtpPrebootCrc32Update(
    uint32_t Crc,
    const uint8_t *Data,
    size_t Length
    )
{
    size_t i;
    unsigned int bit;

    for (i = 0U; i < Length; i++) {
        Crc ^= (uint32_t)Data[i];
        for (bit = 0U; bit < 8U; bit++) {
            if ((Crc & 1U) != 0U)
                Crc = (Crc >> 1) ^ UINT32_C(0xEDB88320);
            else
                Crc >>= 1;
        }
    }
    return Crc;
}

static inline uint32_t
AppleMtpPrebootHandoffComputeCrc32(
    const APPLE_MTP_PREBOOT_HANDOFF *Handoff
    )
{
    uint32_t crc = UINT32_C(0xFFFFFFFF);

    crc = AppleMtpPrebootCrc32Update(
        crc, (const uint8_t *)Handoff, offsetof(APPLE_MTP_PREBOOT_HANDOFF, Crc32));
    crc = AppleMtpPrebootCrc32Update(
        crc, Handoff->InitStream, (size_t)Handoff->InitStreamLen);
    return ~crc;
}

static inline int
AppleMtpPrebootHandoffValidate(
    const APPLE_MTP_PREBOOT_HANDOFF *Handoff
    )
{
    if (Handoff == NULL)
        return 0;
    if (Handoff->Magic != APPLE_MTP_PREBOOT_HANDOFF_MAGIC ||
        Handoff->Version != APPLE_MTP_PREBOOT_HANDOFF_VERSION)
        return 0;
    if (Handoff->InitStreamLen == 0U ||
        Handoff->InitStreamLen > APPLE_MTP_PREBOOT_HANDOFF_MAX_INIT)
        return 0;
    return Handoff->Crc32 == AppleMtpPrebootHandoffComputeCrc32(Handoff);
}
