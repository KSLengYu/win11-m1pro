/* SPDX-License-Identifier: MIT */
/*
 * Portable SIO RTKit message codec, firmware-data layout builder, and
 * DisplayPort PCM format/gain conversion helpers.
 *
 * Derived from dual-licensed (GPL-2.0-only OR MIT) Asahi Linux
 * drivers/dma/apple-sio.c and MIT-licensed aura/src/sio.c.
 */
#ifndef NTASI_APPLE_DPAUDIO_CORE_H
#define NTASI_APPLE_DPAUDIO_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../AppleSio/AppleSioCore.h"

#ifdef __cplusplus
extern "C" {
#endif

/* SIO RTKit endpoint and message opcodes (apple-sio.c) */
#define NTASI_SIO_EP                0x20u

#define NTASI_SIO_MSG_START         0x02u
#define NTASI_SIO_MSG_SETUP         0x03u
#define NTASI_SIO_MSG_CONFIGURE     0x05u
#define NTASI_SIO_MSG_ISSUE         0x06u
#define NTASI_SIO_MSG_TERMINATE     0x08u
#define NTASI_SIO_MSG_ACK           0x65u
#define NTASI_SIO_MSG_NACK          0x66u
#define NTASI_SIO_MSG_STARTED       0x67u
#define NTASI_SIO_MSG_REPORT        0x68u

#define NTASI_SIO_SHMEM_SIZE        0x1000u
#define NTASI_SIO_SHMEM_DESC_OFFSET 56u
#define NTASI_SIO_DESC_SLOT_STRIDE  4u
#define NTASI_SIO_MAX_DESC_SLOTS    64u
#define NTASI_SIO_MAX_NINFLIGHT     4u
#define NTASI_SIO_NTAGS             16u

#define NTASI_SIO_FWDATA_IOVA_BASE  0x30000ull
#define NTASI_SIO_FWDATA_ARENA_SIZE 0x40000u /* 256 KiB covering [0x30000, 0x70000) */

#define NTASI_SIO_DPA_FIFO_DEFAULT  0x800u
#define NTASI_SIO_DPA_DATASHAPE_U32 2u

/* T6000 PMGR offsets from 0x28e580000 */
#define NTASI_DPA_T6000_PMGR_BASE   0x28E580000ull
#define NTASI_DPA_T6000_PS_SIO      0x180u
#define NTASI_DPA_T6000_PS_SIO_CPU  0x188u
#define NTASI_DPA_T6000_PS_SPI_P    0x1E8u
#define NTASI_DPA_T6000_PS_UART_P   0x230u
#define NTASI_DPA_T6000_PS_AUDIO_P  0x278u
#define NTASI_DPA_T6000_PS_DPA1     0x2B0u
#define NTASI_DPA_T6000_PS_DPA2     0x2B8u

#if defined(_MSC_VER)
#pragma pack(push, 1)
#define NTASI_DPA_PACKED
#else
#define NTASI_DPA_PACKED __attribute__((packed))
#endif

struct ntasi_sio_coproc_desc {
    uint32_t pad1;
    uint32_t flag;
    uint64_t unk;
    uint64_t iova;
    uint64_t size;
    uint64_t pad2;
    uint64_t pad3;
} NTASI_DPA_PACKED;

struct ntasi_sio_shmem_chan_config {
    uint32_t datashape;
    uint32_t timeout;
    uint32_t fifo;
    uint32_t threshold;
    uint32_t limit;
} NTASI_DPA_PACKED;

#if defined(_MSC_VER)
#pragma pack(pop)
#endif

#undef NTASI_DPA_PACKED

struct ntasi_sio_msg_fields {
    uint8_t ep;
    uint8_t tag;
    uint8_t type;
    uint8_t param;
    uint32_t data;
};

static inline uint64_t ntasi_sio_msg_pack(uint8_t ep, uint8_t tag,
                                          uint8_t type, uint8_t param,
                                          uint32_t data)
{
    return ((uint64_t)data << 32) |
           ((uint64_t)param << 24) |
           ((uint64_t)type << 16) |
           ((uint64_t)(tag & 0x3Fu) << 8) |
           (uint64_t)ep;
}

static inline struct ntasi_sio_msg_fields ntasi_sio_msg_unpack(uint64_t msg)
{
    struct ntasi_sio_msg_fields f;
    f.ep = (uint8_t)(msg & 0xFFu);
    f.tag = (uint8_t)((msg >> 8) & 0x3Fu);
    f.type = (uint8_t)((msg >> 16) & 0xFFu);
    f.param = (uint8_t)((msg >> 24) & 0xFFu);
    f.data = (uint32_t)(msg >> 32);
    return f;
}

static inline uint32_t ntasi_sio_desc_slot(uint32_t desc_index)
{
    return desc_index * NTASI_SIO_DESC_SLOT_STRIDE;
}

struct ntasi_sio_adt_blobs {
    const uint8_t *tunables;
    uint32_t tunables_len;
    const uint8_t *map_range;
    uint32_t map_range_len;
    const uint8_t *dmashim;
    uint32_t dmashim_len;
    const uint8_t *device_type;
    uint32_t device_type_len;
};

struct ntasi_sio_fwdata_build {
    struct ntasi_sio_mapping mappings[NTASI_SIO_MAX_FWDATA];
    int num_mappings;
    struct ntasi_sio_fwparam fwparams[NTASI_SIO_MAX_FWPARAMS];
    int num_fwparams;
    uint32_t bad_key;
    const char *bad_prop;
};

/*
 * Build SIO firmware-data arena contents and (key, value) parameter list for
 * either protocol < 10 (v9) or protocol >= 10 (T6030/27.x low-window v10).
 * Reads ADT keyed record keys as little-endian u32 matching aura/src/sio.c:356.
 */
int ntasi_sio_build_fwdata_arena(const struct ntasi_sio_adt_blobs *blobs,
                                 bool protocol_v10,
                                 uint64_t iova_base,
                                 uint8_t *arena,
                                 size_t arena_size,
                                 struct ntasi_sio_fwdata_build *out);

struct ntasi_dpa_slot_hw {
    uint8_t sio_channel;
    uint32_t pmgr_offset;
};

bool ntasi_dpa_slot_to_hw(uint32_t slot_index, struct ntasi_dpa_slot_hw *out);

/* Audio gain & PCM format conversion */
int32_t ntasi_dpaud_db_half_to_q15(int32_t half_db);

void ntasi_dpaud_convert_s16(int16_t *dst, const int16_t *src,
                             size_t frames, int32_t gain_q15, bool muted);

void ntasi_dpaud_convert_s24in32_to_s24le(int32_t *dst, const int32_t *src,
                                          size_t frames, int32_t gain_q15,
                                          bool muted);

/* Phase-continuous 440 Hz stereo sine generator (-18 dBFS) */
void ntasi_dpaud_gen_tone_s16(int16_t *dst, size_t frames,
                              uint32_t sample_rate, uint32_t *phase_idx);

void ntasi_dpaud_gen_tone_s24le(int32_t *dst, size_t frames,
                                uint32_t sample_rate, uint32_t *phase_idx);

#ifdef __cplusplus
}
#endif

#endif
