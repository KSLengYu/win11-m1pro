/** @file
  Helper to determine whether UEFI is running under the Aura EL2 carrier,
  either at EL1 or at Virtual EL2 (FEAT_NV2) with L0 armed.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef AURORA_CARRIER_H_
#define AURORA_CARRIER_H_

#include <AuroraNv2Ctl.h>
#include <Library/ArmHvcLib.h>

/**
  Return TRUE when running at EL1 (standard carrier guest) or at Virtual EL2
  under Aura L0 FEAT_NV2 (confirmed via AURORA_NV2_CTL_OP_QUERY HVC).

  Safe against bare-metal native EL2 J804 M1 builds (J804_M1 without
  J804_WINDOWS), where HVC #0 at physical EL2 would trap locally.
**/
STATIC
inline
BOOLEAN
AuroraIsCarrierHosted (
  OUT UINT64  *CurrentElOut OPTIONAL
  )
{
  UINT64        CurrentEl;
  UINT64        El;
  ARM_HVC_ARGS  Call;

  __asm__ __volatile__ ("mrs %0, CurrentEL" : "=r" (CurrentEl));
  if (CurrentElOut != NULL) {
    *CurrentElOut = CurrentEl;
  }

  El = (CurrentEl >> 2) & 3ULL;
  if (El == 1ULL) {
    return TRUE;
  }

  if (El != 2ULL) {
    return FALSE;
  }

#if defined (J804_M1) && !defined (J804_WINDOWS)
  // Native bare-metal EL2 M1 image has no L0 hypervisor; never issue HVC #0.
  return FALSE;
#else
  Call.Arg0 = AURORA_NV2_CTL_MAGIC;
  Call.Arg1 = AURORA_NV2_CTL_OP_QUERY;
  Call.Arg2 = 0;
  Call.Arg3 = 0;
  Call.Arg4 = 0;
  Call.Arg5 = 0;
  Call.Arg6 = 0;
  Call.Arg7 = 0;
  ArmCallHvc (&Call);

  return (Call.Arg0 == AURORA_NV2_CTL_ACK) &&
         ((Call.Arg1 & AURORA_NV2_CTL_CAP_ARMED) != 0ULL);
#endif
}

#endif
