/** @file
  Shared Aura L0 FEAT_NV2 Virtual EL2 control HVC ABI definitions.

  Must match Aura src/hv/windows/hv.h (HV_NV2_CTL_*).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef AURORA_NV2_CTL_H_
#define AURORA_NV2_CTL_H_

#define AURORA_NV2_CTL_MAGIC          0x415552414E563243ULL  // "AURANV2C"
#define AURORA_NV2_CTL_ACK            0x415552414E563241ULL  // "AURANV2A"
#define AURORA_NV2_CTL_OP_QUERY       0ULL
#define AURORA_NV2_CTL_OP_DISARM      1ULL
#define AURORA_NV2_CTL_CAP_SUPPORTED  (1ULL << 0)
#define AURORA_NV2_CTL_CAP_ARMED      (1ULL << 1)

#endif
