/* SPDX-License-Identifier: MIT */
#ifndef NTASI_APPLE_USB4_T6000_CORE_H
#define NTASI_APPLE_USB4_T6000_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NTASI_USB4_T6000_NUM_PORTS       3u

/* PMGR & CIO reset (Asahi t600x-dieX.dtsi / t600x-pmgr.dtsi) */
#define NTASI_USB4_T6000_PMGR_PA         0x28E080000ULL
#define NTASI_USB4_T6000_PMGR_LEN        0x1C000u
#define NTASI_USB4_T6000_PMGR_CIO_OFF    0x00328u
#define NTASI_USB4_T6000_PMGR_CIOSUB_OFF 0x00378u
#define NTASI_USB4_T6000_CIO_RESET_OFF   0x1A034u

/* AOP GPIO LSTX pins (acio{0,1,2}-pins in t600x-dieX.dtsi) */
#define NTASI_USB4_T6000_AOP_GPIO_PA     0x293820000ULL
#define NTASI_USB4_T6000_AOP_GPIO_LEN    0x4000u
#define NTASI_USB4_T6000_LSTX_PIN_0      39u
#define NTASI_USB4_T6000_LSTX_PIN_1      41u
#define NTASI_USB4_T6000_LSTX_PIN_2      43u

/* Apple M3 Mailbox v2 (drivers/soc/apple/mailbox.c) */
#define NTASI_M3_MBOX_IRQ_ENABLE         0x48u
#define NTASI_M3_MBOX_IRQ_ACK            0x4Cu
#define NTASI_M3_MBOX_A2I_CONTROL        0x50u
#define NTASI_M3_MBOX_A2I_SEND0          0x60u
#define NTASI_M3_MBOX_A2I_SEND1          0x68u
#define NTASI_M3_MBOX_I2A_CONTROL        0x80u
#define NTASI_M3_MBOX_I2A_RECV0          0xA0u
#define NTASI_M3_MBOX_I2A_RECV1          0xA8u
#define NTASI_M3_MBOX_CTRL_FULL          (1u << 16)
#define NTASI_M3_MBOX_CTRL_EMPTY         (1u << 17)

/* Apple dart,t6000 (aura/src/dart.c) */
#define NTASI_DART_T6000_STREAM_CMD      0x020u
#define NTASI_DART_T6000_CMD_BUSY        (1u << 2)
#define NTASI_DART_T6000_CMD_INVALIDATE  (1u << 20)
#define NTASI_DART_T6000_STREAM_SELECT   0x034u
#define NTASI_DART_T6000_ERROR           0x040u
#define NTASI_DART_T6000_ERROR_FLAG      (1u << 31)
#define NTASI_DART_T6000_CONFIG          0x060u
#define NTASI_DART_T6000_CONFIG_LOCK     (1u << 15)
#define NTASI_DART_T6000_REMAP           0x080u
#define NTASI_DART_T6000_ENABLED_STREAMS 0x0FCu
#define NTASI_DART_T6000_TCR(sid)        (0x100u + 4u * (sid))
#define NTASI_DART_T6000_TCR_TRANSLATE   (1u << 7)
#define NTASI_DART_T6000_TCR_BYPASS_DART (1u << 8)
#define NTASI_DART_T6000_TCR_BYPASS_DAPF (1u << 12)
#define NTASI_DART_T6000_TTBR(sid, idx)  (0x200u + 16u * (sid) + 4u * (idx))
#define NTASI_DART_T6000_TTBR_VALID      (1u << 31)
#define NTASI_DART_T6000_TTBR_SHIFT      12u

#define NTASI_DART_T6000_PTE_VALID       1ULL
#define NTASI_DART_T6000_PTE_OFFSET_MASK 0x000000FFFFFFFC00ULL /* bits 39:10 */
#define NTASI_DART_T6000_PTE_SP_END_ALL  (0xFFFULL << 40)      /* bits 51:40 */
#define NTASI_DART_T6000_PAGE_SIZE       0x4000u               /* 16 KiB */
#define NTASI_DART_T6000_PAGE_MASK       0x3FFFULL
#define NTASI_DART_T6000_MAX_SIDS        16u

/* T6000 ACIO/NHI/DART tunable targets */
#define NTASI_USB4_T6000_TUNE_RC         0u
#define NTASI_USB4_T6000_TUNE_NHI        1u
#define NTASI_USB4_T6000_TUNE_DART       2u

/* NHI ring DMA IOVA inside TTBR[0], L1[0], L2[4..] */
#define NTASI_USB4_T6000_DMA_IOVA_BASE   0x00010000ULL

bool ntasi_usb4_t6000_dart_l1_pte(uint64_t l2_pa, uint64_t *out_pte);
bool ntasi_usb4_t6000_dart_l2_pte(uint64_t page_pa, uint64_t *out_pte);
bool ntasi_usb4_t6000_dart_ttbr(uint64_t l1_pa, uint32_t *out_ttbr);
bool ntasi_usb4_t6000_dart_iova_indices(uint64_t iova, uint32_t *out_ttbr,
                                        uint32_t *out_l1, uint32_t *out_l2);
bool ntasi_usb4_t6000_decode_compact_tunable(const uint8_t raw[12], uint32_t span,
                                             uint32_t *out_off, uint32_t *out_mask,
                                             uint32_t *out_val);
bool ntasi_usb4_t6000_decode_acio_tunable(const uint8_t raw[24], uint32_t span,
                                          uint32_t *out_off, uint32_t *out_mask,
                                          uint32_t *out_val, bool *out_end);
bool ntasi_usb4_t6000_lookup_tunable(uint8_t adt_node_kind, const char *prop_name,
                                     uint8_t *out_target_kind, uint32_t *out_reg_offset,
                                     uint32_t *out_reg_span);

#endif /* NTASI_APPLE_USB4_T6000_CORE_H */
