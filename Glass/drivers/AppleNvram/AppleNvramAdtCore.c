/* SPDX-License-Identifier: MIT */
/*
 * AppleNvramAdtCore.c - Portable zero-allocation ADT discovery for SPI1 NOR NVRAM.
 */

#include "AppleNvramAdtCore.h"
#include "../../common/adt/AppleAdtCore.h"

#define NVRAM_ADT_MAX_PMGR_REGS    16u
#define NVRAM_ADT_MAX_CLOCK_GATES  16u
#define NVRAM_ADT_PMGR_DEV_SIZE    48u
#define NVRAM_ADT_PMGR_FLAG_VIRT   0x10u
#define NVRAM_ADT_PMGR_DIE_OFFSET  0x2000000000ULL

typedef struct _NVRAM_ADT_SCAN {
    APPLE_NVRAM_ADT_TOPOLOGY *Out;
    uint32_t RangeCount;
    APPLE_ADT_ARMIO_RANGE Ranges[APPLE_ADT_MAX_ARMIO_RANGES];

    uint64_t SpiBus;
    uint64_t Gpio0Bus;
    uint32_t Gpio0RegValid;
    uint32_t DieCount;
    uint64_t DieStride;

    uint32_t PmgrRegCount;
    uint64_t PmgrRegBus[NVRAM_ADT_MAX_PMGR_REGS];
    uint64_t PmgrRegSize[NVRAM_ADT_MAX_PMGR_REGS];

    const uint8_t *PmgrPsRegs;
    uint32_t PmgrPsRegsLen;
    uint32_t PmgrUseGroupAndOffset;
    const uint8_t *PmgrDevices;
    uint32_t PmgrDevicesLen;

    uint32_t GateCount;
    uint32_t Gates[NVRAM_ADT_MAX_CLOCK_GATES];

    uint32_t SpinorAddrCells;
    uint32_t SpinorSizeCells;
    const uint8_t *AnvramReg;
    uint32_t AnvramRegLen;
    uint32_t AnvramTotalSize;
} NVRAM_ADT_SCAN;

static void
NvramAdtZero(void *Ptr, size_t Len)
{
    uint8_t *b = (uint8_t *)Ptr;
    for (size_t i = 0; i < Len; ++i)
        b[i] = 0u;
}

static uint64_t
NvramAdtReadCells(const uint8_t *Ptr, uint32_t Cells)
{
    if (Cells == 1u)
        return (uint64_t)AppleAdtRd32(Ptr);
    if (Cells == 2u)
        return AppleAdtRd64(Ptr);
    return 0ULL;
}

static uint16_t
NvramAdtPmgrDevId(const uint8_t *Dev, uint32_t U8Id)
{
    return U8Id ? (uint16_t)Dev[3u] : AppleAdtRd16(Dev + 0x1au);
}

static const uint8_t *
NvramAdtPmgrFindDev(const NVRAM_ADT_SCAN *S, uint32_t U8Id, uint16_t Id)
{
    for (uint32_t i = 0u; i < S->PmgrDevicesLen; ++i) {
        const uint8_t *dev = S->PmgrDevices + (size_t)i * NVRAM_ADT_PMGR_DEV_SIZE;
        if (NvramAdtPmgrDevId(dev, U8Id) == Id)
            return dev;
    }
    return NULL;
}

static uint64_t
NvramAdtPmgrDevAddr(const NVRAM_ADT_SCAN *S, uint8_t Die, const uint8_t *Dev)
{
    uint32_t psIdx;
    uint32_t regOff;
    uint32_t regIdx;
    uint32_t entryOff;
    uint64_t base;

    if (Die >= S->DieCount || S->PmgrPsRegs == NULL)
        return 0ULL;
    if (S->PmgrUseGroupAndOffset) {
        uint32_t go = AppleAdtRd32(Dev + 0x10u);
        psIdx = go >> 24;
        entryOff = go & 0x00ffffffu;
    } else {
        psIdx = (uint32_t)Dev[0x0bu];
        entryOff = ((uint32_t)Dev[0x0au]) << 3;
    }
    if ((psIdx + 1u) * 12u > S->PmgrPsRegsLen)
        return 0ULL;
    regIdx = AppleAdtRd32(S->PmgrPsRegs + (size_t)psIdx * 12u);
    regOff = AppleAdtRd32(S->PmgrPsRegs + (size_t)psIdx * 12u + 4u);
    if (regIdx >= S->PmgrRegCount)
        return 0ULL;
    base = AppleAdtTranslateArmIoAddr(
        S->Ranges, S->RangeCount, S->PmgrRegBus[regIdx], S->PmgrRegSize[regIdx]);
    if (base == 0ULL)
        return 0ULL;
    return base + (uint64_t)regOff + S->DieStride * (uint64_t)Die + (uint64_t)entryOff;
}

static int
NvramAdtScanCallback(
    const char *const *Path,
    const uint32_t *PathLen,
    uint32_t Depth,
    const char *PropName,
    const uint8_t *PropVal,
    uint32_t PropSize,
    uint32_t PropRawSize,
    void *UserCtx)
{
    NVRAM_ADT_SCAN *s = (NVRAM_ADT_SCAN *)UserCtx;
    APPLE_NVRAM_ADT_TOPOLOGY *o = s->Out;
    (void)PropRawSize;

    if (Depth == 1u) {
        if (AppleAdtStrEq(Path[1], PathLen[1], "chosen")) {
            if (AppleAdtStrEq(PropName, 32u, "chip-id") && PropSize >= 4u) {
                uint32_t c = AppleAdtRd32(PropVal);
                if (c >= 0x6000u && c <= 0xFFFFu)
                    o->ChipId = c;
            }
        } else if (AppleAdtStrEq(Path[1], PathLen[1], "arm-io")) {
            if (AppleAdtStrEq(PropName, 32u, "compatible")) {
                o->CompatChipId = AppleAdtChipIdFromCompatible(PropVal, PropSize);
            } else if (AppleAdtStrEq(PropName, 32u, "ranges") && PropSize >= 24u) {
                s->RangeCount = AppleAdtParseArmIoRanges(
                    PropVal, PropSize, s->Ranges, APPLE_ADT_MAX_ARMIO_RANGES);
            } else if (AppleAdtStrEq(PropName, 32u, "die-count") && PropSize >= 4u) {
                uint32_t dc = AppleAdtRd32(PropVal);
                if (dc >= 1u && dc <= 16u)
                    s->DieCount = dc;
            }
        }
        return 1;
    }

    if (Depth < 2u || !AppleAdtStrEq(Path[1], PathLen[1], "arm-io"))
        return 1;

    if (Depth == 2u) {
        if (AppleAdtStrEq(Path[2], PathLen[2], "spi1")) {
            if (AppleAdtStrEq(PropName, 32u, "reg") && PropSize >= 16u && !o->SpiRegValid) {
                s->SpiBus = AppleAdtRd64(PropVal + 0u);
                o->SpiSize = AppleAdtRd64(PropVal + 8u);
                o->SpiRegValid = (o->SpiSize != 0ULL) ? 1u : 0u;
            } else if (AppleAdtStrEq(PropName, 32u, "clock-gates") && (PropSize & 3u) == 0u) {
                uint32_t n = PropSize / 4u;
                for (uint32_t i = 0u; i < n && s->GateCount < NVRAM_ADT_MAX_CLOCK_GATES; ++i)
                    s->Gates[s->GateCount++] = AppleAdtRd32(PropVal + (size_t)i * 4u);
            }
        } else if (AppleAdtStrEq(Path[2], PathLen[2], "gpio0") ||
                   AppleAdtStrEq(Path[2], PathLen[2], "gpio")) {
            if (AppleAdtStrEq(PropName, 32u, "reg") && PropSize >= 16u && !s->Gpio0RegValid) {
                s->Gpio0Bus = AppleAdtRd64(PropVal + 0u);
                o->Gpio0Size = AppleAdtRd64(PropVal + 8u);
                s->Gpio0RegValid = (o->Gpio0Size != 0ULL) ? 1u : 0u;
            }
        } else if (AppleAdtStrEq(Path[2], PathLen[2], "pmgr")) {
            if (AppleAdtStrEq(PropName, 32u, "reg") && PropSize >= 16u && s->PmgrRegCount == 0u) {
                uint32_t n = PropSize / 16u;
                if (n > NVRAM_ADT_MAX_PMGR_REGS)
                    n = NVRAM_ADT_MAX_PMGR_REGS;
                for (uint32_t i = 0u; i < n; ++i) {
                    s->PmgrRegBus[i] = AppleAdtRd64(PropVal + (size_t)i * 16u);
                    s->PmgrRegSize[i] = AppleAdtRd64(PropVal + (size_t)i * 16u + 8u);
                }
                s->PmgrRegCount = n;
            } else if (AppleAdtStrEq(PropName, 32u, "ps-regs") && PropSize >= 12u) {
                s->PmgrPsRegs = PropVal;
                s->PmgrPsRegsLen = PropSize;
                s->PmgrUseGroupAndOffset = 0u;
            } else if (AppleAdtStrEq(PropName, 32u, "ps-groups") && PropSize >= 12u &&
                       s->PmgrPsRegs == NULL) {
                s->PmgrPsRegs = PropVal;
                s->PmgrPsRegsLen = PropSize;
                s->PmgrUseGroupAndOffset = 1u;
            } else if (AppleAdtStrEq(PropName, 32u, "devices") &&
                       PropSize >= NVRAM_ADT_PMGR_DEV_SIZE &&
                       (PropSize % NVRAM_ADT_PMGR_DEV_SIZE) == 0u) {
                s->PmgrDevices = PropVal;
                s->PmgrDevicesLen = PropSize / NVRAM_ADT_PMGR_DEV_SIZE;
            } else if (AppleAdtStrEq(PropName, 32u, "die-stride") && PropSize >= 8u) {
                uint64_t ds = AppleAdtRd64(PropVal);
                if (ds != 0ULL)
                    s->DieStride = ds;
            }
        }
        return 1;
    }

    if (!AppleAdtStrEq(Path[2], PathLen[2], "spi1"))
        return 1;

    if (Depth == 3u && AppleAdtStrEq(Path[3], PathLen[3], "spinor")) {
        if (AppleAdtStrEq(PropName, 32u, "#address-cells") && PropSize >= 4u) {
            uint32_t v = AppleAdtRd32(PropVal);
            if (v == 1u || v == 2u)
                s->SpinorAddrCells = v;
        } else if (AppleAdtStrEq(PropName, 32u, "#size-cells") && PropSize >= 4u) {
            uint32_t v = AppleAdtRd32(PropVal);
            if (v == 1u || v == 2u)
                s->SpinorSizeCells = v;
        }
        return 1;
    }

    if (Depth == 4u &&
        AppleAdtStrEq(Path[3], PathLen[3], "spinor") &&
        AppleAdtStrEq(Path[4], PathLen[4], "anvram")) {
        if (AppleAdtStrEq(PropName, 32u, "reg") && PropSize >= 8u && s->AnvramReg == NULL) {
            s->AnvramReg = PropVal;
            s->AnvramRegLen = PropSize;
        } else if (AppleAdtStrEq(PropName, 32u, "nvram-bank-size") && PropSize >= 4u) {
            o->AnvramBankSize = AppleAdtRd32(PropVal);
        } else if (AppleAdtStrEq(PropName, 32u, "nvram-bank-count") && PropSize >= 4u) {
            o->AnvramBankCount = AppleAdtRd32(PropVal);
        } else if (AppleAdtStrEq(PropName, 32u, "nvram-total-size") && PropSize >= 4u) {
            s->AnvramTotalSize = AppleAdtRd32(PropVal);
        }
    }
    return 1;
}

int
AppleNvramAdtQuery(
    const uint8_t *Buf,
    uint32_t Size,
    APPLE_NVRAM_ADT_TOPOLOGY *Out
    )
{
    NVRAM_ADT_SCAN scan;
    uint32_t u8id = 0u;

    if (!Buf || Size < 64u || !Out)
        return 0;

    NvramAdtZero(Out, sizeof(*Out));
    NvramAdtZero(&scan, sizeof(scan));
    scan.Out = Out;
    scan.DieCount = 1u;
    scan.DieStride = NVRAM_ADT_PMGR_DIE_OFFSET;

    if (!AppleAdtWalkProps(Buf, Size, NvramAdtScanCallback, &scan))
        return 0;

    if (Out->ChipId == 0u)
        Out->ChipId = Out->CompatChipId;

    if (Out->SpiRegValid) {
        Out->SpiPa = AppleAdtTranslateArmIoAddr(
            scan.Ranges, scan.RangeCount, scan.SpiBus, Out->SpiSize);
    }
    if (scan.Gpio0RegValid) {
        Out->Gpio0Pa = AppleAdtTranslateArmIoAddr(
            scan.Ranges, scan.RangeCount, scan.Gpio0Bus, Out->Gpio0Size);
    }

    if (scan.AnvramReg != NULL) {
        uint32_t aCells = scan.SpinorAddrCells;
        uint32_t sCells = scan.SpinorSizeCells;
        if (aCells == 0u || sCells == 0u) {
            if (scan.AnvramRegLen == 8u) {
                aCells = 1u;
                sCells = 1u;
            } else if (scan.AnvramRegLen >= 16u) {
                aCells = 2u;
                sCells = 2u;
            }
        }
        if (aCells != 0u && sCells != 0u) {
            uint32_t need = (aCells + sCells) * 4u;
            if (scan.AnvramRegLen >= need) {
                Out->NvramOffset = NvramAdtReadCells(scan.AnvramReg, aCells);
                Out->NvramSize = NvramAdtReadCells(scan.AnvramReg + aCells * 4u, sCells);
                Out->AnvramValid = 1u;
            }
        }
    }

    if (scan.PmgrDevices != NULL && scan.PmgrDevicesLen >= 2u &&
        scan.PmgrPsRegs != NULL && (scan.PmgrPsRegsLen % 12u) == 0u) {
        const uint8_t *d0 = scan.PmgrDevices;
        const uint8_t *d1 = scan.PmgrDevices + NVRAM_ADT_PMGR_DEV_SIZE;
        u8id = (d0[3u] != d1[3u]) ? 1u : 0u;

        /* Iterative post-order DFS over clock-gates + parents (max depth 16). */
        for (uint32_t g = 0u; g < scan.GateCount; ++g) {
            uint16_t stackId[APPLE_ADT_MAX_DEPTH];
            uint8_t stackState[APPLE_ADT_MAX_DEPTH];
            uint8_t die = (uint8_t)((scan.Gates[g] >> 28) & 0xfu);
            uint16_t rootId = (uint16_t)(scan.Gates[g] & 0xffffu);
            int sp = 0;

            if (rootId == 0u || die >= scan.DieCount)
                continue;
            stackId[sp] = rootId;
            stackState[sp] = 0u;
            sp++;

            while (sp > 0) {
                uint16_t curId = stackId[sp - 1];
                uint8_t st = stackState[sp - 1];
                const uint8_t *dev = NvramAdtPmgrFindDev(&scan, u8id, curId);

                if (dev == NULL) {
                    sp--;
                    continue;
                }
                if (st == 0u) {
                    uint16_t p0 = u8id ? (uint16_t)dev[4u] : AppleAdtRd16(dev + 4u);
                    uint16_t p1 = u8id ? (uint16_t)dev[5u] : AppleAdtRd16(dev + 6u);
                    stackState[sp - 1] = 1u;
                    if (p1 != 0u && sp < (int)APPLE_ADT_MAX_DEPTH) {
                        stackId[sp] = p1;
                        stackState[sp] = 0u;
                        sp++;
                    }
                    if (p0 != 0u && sp < (int)APPLE_ADT_MAX_DEPTH) {
                        stackId[sp] = p0;
                        stackState[sp] = 0u;
                        sp++;
                    }
                    continue;
                }
                sp--;
                if ((dev[0u] & NVRAM_ADT_PMGR_FLAG_VIRT) != 0u)
                    continue;
                uint64_t addr = NvramAdtPmgrDevAddr(&scan, die, dev);
                if (addr == 0ULL)
                    continue;
                int dup = 0;
                for (uint32_t k = 0u; k < Out->PmgrPowerCount; ++k) {
                    if (Out->PmgrPowerAddrs[k] == addr) {
                        dup = 1;
                        break;
                    }
                }
                if (!dup && Out->PmgrPowerCount < APPLE_NVRAM_ADT_MAX_PMGR_POWER)
                    Out->PmgrPowerAddrs[Out->PmgrPowerCount++] = addr;
            }
        }
    }

    /* Safety checks: require SPI1 + anvram at >= 0x700000, 128 KiB..1 MiB, 4 KiB aligned. */
    if (!Out->SpiRegValid || Out->SpiPa == 0ULL || Out->SpiSize < APPLE_NVRAM_ADT_MIN_SPI_SIZE)
        return 0;
    if (!Out->AnvramValid)
        return 0;
    if (Out->NvramOffset < APPLE_NVRAM_ADT_MIN_OFFSET)
        return 0;
    if (Out->NvramSize < APPLE_NVRAM_ADT_MIN_SIZE || Out->NvramSize > APPLE_NVRAM_ADT_MAX_SIZE)
        return 0;
    if ((Out->NvramOffset & 0xfffULL) != 0ULL || (Out->NvramSize & 0xfffULL) != 0ULL)
        return 0;
    if (Out->NvramOffset > UINT64_MAX - Out->NvramSize)
        return 0;
    if (scan.AnvramTotalSize != 0u && scan.AnvramTotalSize > Out->NvramSize)
        return 0;

    return 1;
}
