/** @file
  Shared Apple Silicon FPWM0 + PMGR Keyboard Backlight Hardware Library.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef AURORA_KBL_HW_LIB_H_
#define AURORA_KBL_HW_LIB_H_

#include <Uefi.h>

#ifndef AURORA_KBL_CONTEXT_DEFINED
#define AURORA_KBL_CONTEXT_DEFINED

#define AURORA_KBL_FPWM_CTRL        0x00u
#define AURORA_KBL_FPWM_OFF_CYCLES  0x18u
#define AURORA_KBL_FPWM_ON_CYCLES   0x1Cu
#define AURORA_KBL_FPWM_CTRL_RUN    ((1u << 0) | (1u << 5) | (1u << 14))
#define AURORA_KBL_FPWM_CTRL_STOP   0u
#define AURORA_KBL_CLOCK_HZ         24000000ULL
#define AURORA_KBL_PERIOD_NS        40000u
#define AURORA_KBL_TOTAL_CYCLES     960u

typedef struct {
  BOOLEAN  Available;
  UINT64   PwmBase;
  UINT64   LeafPsAddr;
  UINT64   ParentPsAddr;
  UINT32   CurrentBrightness;  // 0..255
} AURORA_KBL_CONTEXT;

#endif  // AURORA_KBL_CONTEXT_DEFINED

VOID
EFIAPI
AuroraKblComputeCycles (
  IN  UINT32  Brightness,
  OUT UINT32  *OnCyclesOut,
  OUT UINT32  *OffCyclesOut
  );

BOOLEAN
EFIAPI
AuroraKblHwInit (
  OUT AURORA_KBL_CONTEXT  *Kbl,
  IN  UINT32              InitialBrightness
  );

VOID
EFIAPI
AuroraKblHwSetBrightness (
  IN OUT AURORA_KBL_CONTEXT  *Kbl,
  IN     UINT32              Brightness
  );

#endif  // AURORA_KBL_HW_LIB_H_
