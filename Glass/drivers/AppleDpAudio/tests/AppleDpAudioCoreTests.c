/* SPDX-License-Identifier: MIT */
#include "../AppleDpAudioCore.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(int cond, const char *msg)
{
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", msg);
        exit(1);
    }
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

int main(void)
{
    uint64_t msg = ntasi_sio_msg_pack(0x68u, 7u, NTASI_SIO_MSG_ISSUE, 0x05u, 0x12345678u);
    struct ntasi_sio_msg_fields f = ntasi_sio_msg_unpack(msg);
    check(f.ep == 0x68u, "msg ep");
    check(f.tag == 7u, "msg tag");
    check(f.type == NTASI_SIO_MSG_ISSUE, "msg type");
    check(f.param == 0x05u, "msg param");
    check(f.data == 0x12345678u, "msg data");
    check(ntasi_sio_desc_slot(5u) == 20u, "desc slot stride 4");

    /* Build synthetic ADT blobs with LE-encoded 4CC keys matching aura/src/sio.c:356 */
    uint8_t tunables[16];
    uint8_t map_range[20];
    uint8_t dmashim[36];
    uint8_t devtype[12];
    memset(tunables, 0xAA, sizeof(tunables));
    memset(map_range, 0x11, sizeof(map_range));
    put_le32(map_range, 0x4D495343u); /* "MISC" */
    memset(dmashim, 0x22, sizeof(dmashim));
    put_le32(dmashim, 0x41444D41u); /* "ADMA" -> slot 3 */
    memset(devtype, 0x33, sizeof(devtype));
    put_le32(devtype, 0x64445041u); /* "dDPA" -> slot 3 */

    struct ntasi_sio_adt_blobs blobs = {
        .tunables = tunables,
        .tunables_len = sizeof(tunables),
        .map_range = map_range,
        .map_range_len = sizeof(map_range),
        .dmashim = dmashim,
        .dmashim_len = sizeof(dmashim),
        .device_type = devtype,
        .device_type_len = sizeof(devtype),
    };

    uint8_t arena[NTASI_SIO_FWDATA_ARENA_SIZE];
    struct ntasi_sio_fwdata_build build;

    /* v9 */
    check(ntasi_sio_build_fwdata_arena(&blobs, false, NTASI_SIO_FWDATA_IOVA_BASE,
                                       arena, sizeof(arena), &build) == NTASI_SIO_OK,
          "build v9 fwdata");
    check(build.num_fwparams == 14, "v9 7 pairs = 14 fwparams");
    check(build.fwparams[10].key == NTASI_SIO_PARAM_DMASHIM_DATA, "v9 dmashim key");
    check(build.fwparams[11].value == 160u, "v9 dmashim size 5*32=160");
    check(build.fwparams[12].key == NTASI_SIO_PARAM_DEVICE_TYPE, "v9 devtype key");
    check(build.fwparams[13].value == 64u, "v9 devtype size 8*8=64");
    {
        uint64_t dmashim_iova = (uint64_t)build.fwparams[10].value << 12;
        uint64_t off = dmashim_iova - NTASI_SIO_FWDATA_IOVA_BASE;
        check(arena[off + 3u * 32u] == 0x22u, "v9 ADMA copied to slot 3");
    }

    /* v10 */
    check(ntasi_sio_build_fwdata_arena(&blobs, true, NTASI_SIO_FWDATA_IOVA_BASE,
                                       arena, sizeof(arena), &build) == NTASI_SIO_OK,
          "build v10 fwdata");
    check(build.num_fwparams == 14, "v10 7 pairs = 14 fwparams");
    check(build.fwparams[11].value == 216u, "v10 dmashim size 6*36=216");
    check(build.fwparams[13].value == 72u, "v10 devtype size 9*8=72");
    {
        uint64_t dmashim_iova = (uint64_t)build.fwparams[10].value << 12;
        uint64_t off = dmashim_iova - NTASI_SIO_FWDATA_IOVA_BASE;
        /* Trailing irq u32 on slot 0 and slot 3 must be 0xFFFFFFFF */
        check(arena[off + 32u] == 0xFFu && arena[off + 35u] == 0xFFu, "v10 irq none slot 0");
        check(arena[off + 3u * 36u] == 0x22u, "v10 ADMA copied to slot 3");
        check(arena[off + 3u * 36u + 32u] == 0xFFu, "v10 irq none slot 3");
    }

    /* Slot mapping */
    struct ntasi_dpa_slot_hw hw;
    check(ntasi_dpa_slot_to_hw(0u, &hw) && hw.sio_channel == 0x66u && hw.pmgr_offset == 0x2B0u, "slot 0");
    check(ntasi_dpa_slot_to_hw(1u, &hw) && hw.sio_channel == 0x68u && hw.pmgr_offset == 0x2B8u, "slot 1");
    check(!ntasi_dpa_slot_to_hw(2u, &hw), "slot 2 invalid");

    /* Gain & PCM conversion */
    check(ntasi_dpaud_db_half_to_q15(0) == 32768, "0 dB");
    check(ntasi_dpaud_db_half_to_q15(-12) == 16414, "-6 dB ~0.5");
    check(ntasi_dpaud_db_half_to_q15(-128) == 0, "-64 dB mute");

    int16_t s16_in[4] = { 10000, -10000, 32767, -32768 };
    int16_t s16_out[4] = { 0 };
    ntasi_dpaud_convert_s16(s16_out, s16_in, 2u, 16384, false);
    check(s16_out[0] == 5000 && s16_out[1] == -5000, "s16 -6dB scale");
    ntasi_dpaud_convert_s16(s16_out, s16_in, 2u, 32768, true);
    check(s16_out[0] == 0 && s16_out[3] == 0, "s16 mute");

    int32_t s24_in[2] = { 0x12345600, (int32_t)0xFEDCBA00u };
    int32_t s24_out[2] = { 0 };
    ntasi_dpaud_convert_s24in32_to_s24le(s24_out, s24_in, 1u, 32768, false);
    check(s24_out[0] == 0x00123456, "s24in32 pos shift");
    check(s24_out[1] == (int32_t)0xFFFEDCBAu, "s24in32 neg sign-extend");

    /* Tone generator */
    uint32_t phase = 0u;
    int16_t tone16[96];
    ntasi_dpaud_gen_tone_s16(tone16, 48u, 48000u, &phase);
    check(phase != 0u && tone16[0] == tone16[1] && tone16[10] != 0, "tone s16");

    printf("AppleDpAudioCoreTests: PASS\n");
    return 0;
}
