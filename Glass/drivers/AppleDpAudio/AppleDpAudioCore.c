/* SPDX-License-Identifier: MIT */
/*
 * Portable SIO RTKit message codec, firmware-data layout builder, and
 * DisplayPort PCM format/gain conversion helpers.
 *
 * Derived from dual-licensed (GPL-2.0-only OR MIT) Asahi Linux
 * drivers/dma/apple-sio.c and MIT-licensed aura/src/sio.c.
 */
#include "AppleDpAudioCore.h"

#include <string.h>

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(struct ntasi_sio_coproc_desc) == 48u,
               "sio_coproc_desc must be 48 bytes");
_Static_assert(sizeof(struct ntasi_sio_shmem_chan_config) == 20u,
               "sio_shmem_chan_config must be 20 bytes");
#elif defined(_MSC_VER)
typedef char _dpa_check_desc[sizeof(struct ntasi_sio_coproc_desc) == 48u ? 1 : -1];
typedef char _dpa_check_cfg[sizeof(struct ntasi_sio_shmem_chan_config) == 20u ? 1 : -1];
#endif

static uint32_t rd_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void wr_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

struct dpa_copy_rule {
    const char *prop;
    uint32_t fw_param;
    bool keyed;
    bool irq;
    uint32_t blobsize;
    uint32_t nkeys;
    const uint32_t *keys;
};

static const uint32_t k_keys_map_range[4] = {
    NTASI_SIO_KEY_SPACER,
    NTASI_SIO_KEY_SPACER,
    NTASI_SIO_KEY_SPACER,
    0x4D495343u, /* "MISC" */
};

static const uint32_t k_keys_dmashim_v9[5] = {
    0x53535049u, /* "SSPI" */
    0x53554152u, /* "SUAR" */
    0x53415544u, /* "SAUD" */
    0x41444D41u, /* "ADMA" */
    0x41415544u, /* "AAUD" */
};

static const uint32_t k_keys_dmashim_v10[6] = {
    0x53535049u, /* "SSPI" */
    0x53554152u, /* "SUAR" */
    0x53415544u, /* "SAUD" */
    0x41444D41u, /* "ADMA" */
    0x41415544u, /* "AAUD" */
    NTASI_SIO_KEY_SPACER,
};

static const uint32_t k_keys_devtype_v9[8] = {
    0x64535049u, /* "dSPI" */
    0x64554152u, /* "dUAR" */
    0x644D4341u, /* "dMCA" */
    0x64445041u, /* "dDPA" */
    0x6450444Du, /* "dPDM" */
    0x64414C45u, /* "dALE" */
    0x64414D43u, /* "dAMC" */
    0x64415044u, /* "dAPD" */
};

static const uint32_t k_keys_devtype_v10[9] = {
    0x64535049u, /* "dSPI" */
    0x64554152u, /* "dUAR" */
    0x644D4341u, /* "dMCA" */
    0x64445041u, /* "dDPA" */
    0x6450444Du, /* "dPDM" */
    0x64414C45u, /* "dALE" */
    0x64414D43u, /* "dAMC" */
    0x64415044u, /* "dAPD" */
    NTASI_SIO_KEY_SPACER,
};

static const struct dpa_copy_rule k_rules_v9[7] = {
    { "asio-ascwrap-tunables", NTASI_SIO_PARAM_TUNABLES,     false, false, 0u,       0u, NULL },
    { NULL,                    NTASI_SIO_PARAM_UNK_000B,     false, false, 0x1B80u,  0u, NULL },
    { NULL,                    NTASI_SIO_PARAM_PANIC_BUFFER, false, false, 0x1E000u, 0u, NULL },
    { NULL,                    NTASI_SIO_PARAM_UNK_030D,     false, false, 0x4000u,  0u, NULL },
    { "map-range",             NTASI_SIO_PARAM_MAP_RANGE,    true,  false, 16u,      4u, k_keys_map_range },
    { "dmashim",               NTASI_SIO_PARAM_DMASHIM_DATA, true,  false, 32u,      5u, k_keys_dmashim_v9 },
    { "device-type",           NTASI_SIO_PARAM_DEVICE_TYPE,  true,  false, 8u,       8u, k_keys_devtype_v9 },
};

static const struct dpa_copy_rule k_rules_v10[7] = {
    { "asio-ascwrap-tunables", NTASI_SIO_PARAM_TUNABLES,     false, false, 0u,       0u, NULL },
    { NULL,                    NTASI_SIO_PARAM_UNK_000B,     false, false, 0x1B80u,  0u, NULL },
    { NULL,                    NTASI_SIO_PARAM_PANIC_BUFFER, false, false, 0x1E000u, 0u, NULL },
    { NULL,                    NTASI_SIO_PARAM_UNK_030D,     false, false, 0x4000u,  0u, NULL },
    { "map-range",             NTASI_SIO_PARAM_MAP_RANGE,    true,  false, 16u,      4u, k_keys_map_range },
    { "dmashim",               NTASI_SIO_PARAM_DMASHIM_DATA, true,  true,  32u,      6u, k_keys_dmashim_v10 },
    { "device-type",           NTASI_SIO_PARAM_DEVICE_TYPE,  true,  false, 8u,       9u, k_keys_devtype_v10 },
};

static void select_blob(const struct ntasi_sio_adt_blobs *blobs,
                        const char *prop,
                        const uint8_t **out_ptr,
                        uint32_t *out_len)
{
    if (strcmp(prop, "asio-ascwrap-tunables") == 0) {
        *out_ptr = blobs->tunables;
        *out_len = blobs->tunables_len;
    } else if (strcmp(prop, "map-range") == 0) {
        *out_ptr = blobs->map_range;
        *out_len = blobs->map_range_len;
    } else if (strcmp(prop, "dmashim") == 0) {
        *out_ptr = blobs->dmashim;
        *out_len = blobs->dmashim_len;
    } else if (strcmp(prop, "device-type") == 0) {
        *out_ptr = blobs->device_type;
        *out_len = blobs->device_type_len;
    } else {
        *out_ptr = NULL;
        *out_len = 0u;
    }
}

int ntasi_sio_build_fwdata_arena(const struct ntasi_sio_adt_blobs *blobs,
                                 bool protocol_v10,
                                 uint64_t iova_base,
                                 uint8_t *arena,
                                 size_t arena_size,
                                 struct ntasi_sio_fwdata_build *out)
{
    const struct dpa_copy_rule *rules = protocol_v10 ? k_rules_v10 : k_rules_v9;
    size_t i;

    if (blobs == NULL || arena == NULL || out == NULL) {
        return NTASI_SIO_ERR_ARGUMENT;
    }
    memset(out, 0, sizeof(*out));
    memset(arena, 0, arena_size);

    for (i = 0u; i < 7u; i++) {
        const struct dpa_copy_rule *r = &rules[i];
        const uint8_t *src = NULL;
        uint32_t src_len = 0u;
        uint32_t dest_size;
        uint32_t stride;
        struct ntasi_sio_place_result place;
        uint64_t off;
        int rc;

        if (!ntasi_sio_fwparams_has_room(out->num_fwparams)) {
            out->bad_prop = r->prop;
            return NTASI_SIO_ERR_CAPACITY;
        }

        if (r->prop != NULL) {
            select_blob(blobs, r->prop, &src, &src_len);
            if (src == NULL && src_len > 0u) {
                out->bad_prop = r->prop;
                return NTASI_SIO_ERR_ARGUMENT;
            }
            if (!r->keyed) {
                if (src == NULL || src_len == 0u) {
                    continue;
                }
                dest_size = src_len;
            } else {
                if (src == NULL || !ntasi_sio_keyed_len_valid(src_len, r->blobsize)) {
                    out->bad_prop = r->prop;
                    return NTASI_SIO_ERR_LENGTH;
                }
                stride = r->blobsize + (r->irq ? 4u : 0u);
                dest_size = r->nkeys * stride;
            }
        } else {
            dest_size = r->blobsize;
        }

        rc = ntasi_sio_place_fwdata(out->mappings, &out->num_mappings,
                                    iova_base, dest_size, &place);
        if (rc != NTASI_SIO_OK) {
            out->bad_prop = r->prop;
            return rc;
        }
        if (place.blob_iova < iova_base ||
            (place.blob_iova - iova_base) > arena_size ||
            dest_size > arena_size - (size_t)(place.blob_iova - iova_base)) {
            out->bad_prop = r->prop;
            return NTASI_SIO_ERR_CAPACITY;
        }
        off = place.blob_iova - iova_base;

        rc = ntasi_sio_fwparam_encode(r->fw_param, place.blob_iova, dest_size,
                                      &out->fwparams[out->num_fwparams]);
        if (rc != NTASI_SIO_OK) {
            out->bad_prop = r->prop;
            return rc;
        }
        out->num_fwparams += 2;

        if (r->prop == NULL) {
            continue;
        }
        if (!r->keyed) {
            memcpy(arena + off, src, src_len);
        } else {
            uint32_t k;
            uint32_t pos;

            stride = r->blobsize + (r->irq ? 4u : 0u);
            if (r->irq) {
                for (k = 0u; k < r->nkeys; k++) {
                    wr_u32le(arena + off + (size_t)k * stride + r->blobsize,
                             0xFFFFFFFFu);
                }
            }
            for (pos = 0u; pos + r->blobsize + 4u <= src_len;
                 pos += r->blobsize + 4u) {
                /* aura/src/sio.c:356 reads the raw 4-byte ADT key as LE u32 */
                uint32_t key = rd_u32le(src + pos);
                uint32_t idx = 0u;

                if (!ntasi_sio_key_lookup(r->keys, r->nkeys, key, &idx)) {
                    out->bad_key = key;
                    out->bad_prop = r->prop;
                    return NTASI_SIO_ERR_UNKNOWN_KEY;
                }
                memcpy(arena + off + (size_t)idx * stride,
                       src + pos + 4u, r->blobsize);
            }
        }
    }

    ntasi_sio_mapping_fixup(out->mappings, out->num_mappings);
    return NTASI_SIO_OK;
}

bool ntasi_dpa_slot_to_hw(uint32_t slot_index, struct ntasi_dpa_slot_hw *out)
{
    if (out == NULL) {
        return false;
    }
    switch (slot_index) {
    case 0u:
        out->sio_channel = 0x66u;
        out->pmgr_offset = NTASI_DPA_T6000_PS_DPA1;
        return true;
    case 1u:
        out->sio_channel = 0x68u;
        out->pmgr_offset = NTASI_DPA_T6000_PS_DPA2;
        return true;
    default:
        return false;
    }
}

/*
 * Q15 linear gain table for 0.0 dB down to -64.0 dB in 0.5 dB steps.
 * Index 0 = -64.0 dB (half_db = -128), index 128 = 0.0 dB (half_db = 0).
 * Generated as round(32768 * 10^(half_db / 40)).
 */
static const int32_t k_db_half_q15[129] = {
    21,    22,    23,    25,    26,    28,    29,    31,
    33,    35,    37,    39,    41,    44,    46,    49,
    52,    55,    58,    62,    65,    69,    73,    78,
    82,    87,    92,    98,   104,   110,   116,   123,
   130,   138,   146,   155,   164,   174,   184,   195,
   207,   219,   232,   246,   260,   276,   292,   309,
   328,   347,   368,   390,   413,   437,   463,   490,
   519,   550,   583,   617,   654,   693,   734,   777,
   823,   872,   924,   978,  1036,  1098,  1163,  1232,
  1305,  1382,  1464,  1551,  1642,  1740,  1843,  1952,
  2068,  2190,  2320,  2457,  2603,  2757,  2920,  3093,
  3277,  3471,  3677,  3894,  4125,  4369,  4628,  4902,
  5193,  5500,  5826,  6171,  6536,  6924,  7334,  7768,
  8229,  8716,  9232,  9779, 10358, 10972, 11622, 12310,
 13039, 13811, 14629, 15496, 16414, 17386, 18415, 19506,
 20661, 21884, 23180, 24553, 26006, 27546, 29177, 30905,
 32768
};

int32_t ntasi_dpaud_db_half_to_q15(int32_t half_db)
{
    if (half_db <= -128) {
        return 0;
    }
    if (half_db >= 0) {
        return 32768;
    }
    return k_db_half_q15[half_db + 128];
}

void ntasi_dpaud_convert_s16(int16_t *dst, const int16_t *src,
                             size_t frames, int32_t gain_q15, bool muted)
{
    size_t n = frames * 2u;
    size_t i;

    if (muted || gain_q15 <= 0) {
        memset(dst, 0, n * sizeof(int16_t));
        return;
    }
    if (gain_q15 >= 32768) {
        memcpy(dst, src, n * sizeof(int16_t));
        return;
    }
    for (i = 0u; i < n; i++) {
        int32_t v = ((int32_t)src[i] * gain_q15) >> 15;
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        dst[i] = (int16_t)v;
    }
}

void ntasi_dpaud_convert_s24in32_to_s24le(int32_t *dst, const int32_t *src,
                                          size_t frames, int32_t gain_q15,
                                          bool muted)
{
    size_t n = frames * 2u;
    size_t i;

    if (muted || gain_q15 <= 0) {
        memset(dst, 0, n * sizeof(int32_t));
        return;
    }
    for (i = 0u; i < n; i++) {
        int32_t s24 = src[i] >> 8; /* Windows 24-in-32 left-justified -> right-justified S24_LE */
        if (gain_q15 < 32768) {
            int64_t scaled = ((int64_t)s24 * (int64_t)gain_q15) >> 15;
            if (scaled > 8388607) scaled = 8388607;
            if (scaled < -8388608) scaled = -8388608;
            s24 = (int32_t)scaled;
        }
        dst[i] = s24;
    }
}

/* 64-entry full-period sine table scaled to -18 dBFS (peak = 4125 for S16) */
static const int16_t k_sine64_s16[64] = {
       0,   404,   805,  1197,  1579,  1945,  2292,  2617,
    2917,  3189,  3430,  3638,  3811,  3947,  4046,  4105,
    4125,  4105,  4046,  3947,  3811,  3638,  3430,  3189,
    2917,  2617,  2292,  1945,  1579,  1197,   805,   404,
       0,  -404,  -805, -1197, -1579, -1945, -2292, -2617,
   -2917, -3189, -3430, -3638, -3811, -3947, -4046, -4105,
   -4125, -4105, -4046, -3947, -3811, -3638, -3430, -3189,
   -2917, -2617, -2292, -1945, -1579, -1197,  -805,  -404
};

/*
 * Fixed-point phase accumulator (~440 Hz):
 * phase_step = (440 * 64 * 2^16) / sample_rate.
 * Caller maintains *phase_idx as 16.16 fixed-point index into k_sine64_s16.
 */
void ntasi_dpaud_gen_tone_s16(int16_t *dst, size_t frames,
                              uint32_t sample_rate, uint32_t *phase_idx)
{
    uint32_t rate = (sample_rate >= 8000u) ? sample_rate : 48000u;
    uint32_t step = (uint32_t)(((uint64_t)440u * 64u * 65536u) / rate);
    uint32_t ph = (phase_idx != NULL) ? *phase_idx : 0u;
    size_t i;

    for (i = 0u; i < frames; i++) {
        int16_t s = k_sine64_s16[(ph >> 16) & 63u];
        dst[i * 2u + 0u] = s;
        dst[i * 2u + 1u] = s;
        ph += step;
    }
    if (phase_idx != NULL) {
        *phase_idx = ph;
    }
}

void ntasi_dpaud_gen_tone_s24le(int32_t *dst, size_t frames,
                                uint32_t sample_rate, uint32_t *phase_idx)
{
    uint32_t rate = (sample_rate >= 8000u) ? sample_rate : 48000u;
    uint32_t step = (uint32_t)(((uint64_t)440u * 64u * 65536u) / rate);
    uint32_t ph = (phase_idx != NULL) ? *phase_idx : 0u;
    size_t i;

    for (i = 0u; i < frames; i++) {
        int32_t s = (int32_t)k_sine64_s16[(ph >> 16) & 63u] << 8;
        dst[i * 2u + 0u] = s;
        dst[i * 2u + 1u] = s;
        ph += step;
    }
    if (phase_idx != NULL) {
        *phase_idx = ph;
    }
}
