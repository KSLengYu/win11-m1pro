/** @file
  Shared Aura L0 CSM & Hardware TSO control HVC ABI definitions.

  Must match Aura src/hv/windows/hv.h (HV_CSM_CTL_*) and hv_xfer.h.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef AURORA_CSM_CTL_H_
#define AURORA_CSM_CTL_H_

#define AURORA_CSM_CTL_MAGIC          0x4155524143534D43ULL  // "AURACSMC"
#define AURORA_CSM_CTL_ACK            0x4155524143534D41ULL  // "AURACSMA"
#define AURORA_CSM_CTL_OP_QUERY       0ULL
#define AURORA_CSM_CTL_OP_SET_TSO     1ULL
#define AURORA_CSM_CTL_OP_PREPARE     2ULL
#define AURORA_CSM_CTL_OP_ENUM_CPUS   3ULL

#define AURORA_CSM_CPU_META_PCORE     (1ULL << 24)
#define AURORA_CSM_CPU_META_ALIVE     (1ULL << 25)

#define AURORA_CSM_CTL_CAP_TSO_SUP    (1ULL << 0)
#define AURORA_CSM_CTL_CAP_TSO_ACTIVE (1ULL << 1)
#define AURORA_CSM_CTL_CAP_NV2_ARMED  (1ULL << 2)
#define AURORA_CSM_CTL_CAP_XFER_READY (1ULL << 3)

#define AURORA_CSM_CTL_PREP_WANT_TSO    (1ULL << 0)
#define AURORA_CSM_CTL_PREP_DISARM_NV2  (1ULL << 1)

// Aura HvXfer doorbell register offsets (matches src/hv/windows/hv_xfer.h)
#define AURORA_XFER_REG_ID        0x000u
#define AURORA_XFER_REG_VERSION   0x004u
#define AURORA_XFER_REG_FEATURES  0x008u
#define AURORA_XFER_REG_PAGESIZE  0x00Cu
#define AURORA_XFER_REG_WIN_LO    0x010u
#define AURORA_XFER_REG_WIN_HI    0x014u
#define AURORA_XFER_REG_WIN_SIZE  0x018u
#define AURORA_XFER_REG_MAX_XFER  0x01Cu
#define AURORA_XFER_REG_CMD       0x020u
#define AURORA_XFER_REG_OFF       0x024u
#define AURORA_XFER_REG_LEN       0x028u
#define AURORA_XFER_REG_TAG       0x02Cu
#define AURORA_XFER_REG_STATUS    0x030u
#define AURORA_XFER_REG_RESULT    0x034u
#define AURORA_XFER_REG_FOFF_LO   0x050u
#define AURORA_XFER_REG_FOFF_HI   0x054u
#define AURORA_XFER_REG_SIZE_LO   0x058u
#define AURORA_XFER_REG_SIZE_HI   0x05Cu
#define AURORA_XFER_REG_NAME      0x080u

#define AURORA_XFER_ID            0x46585648u  // 'HVXF'
#define AURORA_XFER_FEAT_PREAD    (1u << 2)
#define AURORA_XFER_CMD_PING      1u
#define AURORA_XFER_CMD_CLOSE     5u
#define AURORA_XFER_CMD_OPEN_BLK  8u
#define AURORA_XFER_CMD_PREAD     9u

#endif  // AURORA_CSM_CTL_H_
