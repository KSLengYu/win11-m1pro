/** @file
  Shared Apple Silicon FPWM0 + PMGR Keyboard Backlight Hardware Library.

  Pure FPWM0 + PMGR PS register MMIO with zero DockChannel/MTP/NTFS coupling.
  Safe no-op on J804 carrier where stage-2 denylists /arm-io/pmgr and fpwm0.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <AuroraCarrier.h>
#include <Library/AppleDTLib.h>
#include <Library/AuroraKblHwLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/PcdLib.h>
#include <Library/TimerLib.h>

#define PMGR_AUTO_ENABLE   (1u << 28)
#define PMGR_PARENT_OFF    (1u << 11)
#define PMGR_DEV_DISABLE   (1u << 10)
#define PMGR_WAS_CLKGATED  (1u << 9)
#define PMGR_WAS_PWRGATED  (1u << 8)
#define PMGR_PS_ACTUAL(x)  (((x) >> 4) & 0xFu)
#define PMGR_PS_TARGET(x)  ((x) & 0xFu)
#define PMGR_PS_ACTIVE     0xFu

STATIC
UINT16
KblRdLe16 (
  IN CONST UINT8  *P
  )
{
  return (UINT16)((UINT16)P[0] | ((UINT16)P[1] << 8));
}

STATIC
UINT32
KblRdLe32 (
  IN CONST UINT8  *P
  )
{
  return (UINT32)P[0] |
         ((UINT32)P[1] << 8) |
         ((UINT32)P[2] << 16) |
         ((UINT32)P[3] << 24);
}

VOID
EFIAPI
AuroraKblComputeCycles (
  IN  UINT32  Brightness,
  OUT UINT32  *OnCyclesOut,
  OUT UINT32  *OffCyclesOut
  )
{
  UINT64  DutyNs;
  UINT64  On;

  if (Brightness > 255u) {
    Brightness = 255u;
  }

  DutyNs = ((UINT64)AURORA_KBL_PERIOD_NS * (UINT64)Brightness) / 255ULL;
  On     = (AURORA_KBL_CLOCK_HZ * DutyNs) / 1000000000ULL;
  if (On > AURORA_KBL_TOTAL_CYCLES) {
    On = AURORA_KBL_TOTAL_CYCLES;
  }

  if (OnCyclesOut != NULL) {
    *OnCyclesOut = (UINT32)On;
  }

  if (OffCyclesOut != NULL) {
    *OffCyclesOut = (UINT32)(AURORA_KBL_TOTAL_CYCLES - On);
  }
}

STATIC
BOOLEAN
PmgrEnablePsReg (
  IN UINT64  PsAddr
  )
{
  UINT32  Val;
  UINT32  Iter;

  if (PsAddr == 0ULL) {
    return FALSE;
  }

  Val = MmioRead32 ((UINTN)PsAddr);
  if ((Val & PMGR_DEV_DISABLE) != 0u) {
    return FALSE;
  }

  if ((PMGR_PS_ACTUAL (Val) == PMGR_PS_ACTIVE) && (PMGR_PS_TARGET (Val) == PMGR_PS_ACTIVE)) {
    return TRUE;
  }

  Val &= ~(PMGR_AUTO_ENABLE | PMGR_WAS_CLKGATED | PMGR_WAS_PWRGATED | 0xFu);
  Val |= PMGR_PS_ACTIVE;
  MmioWrite32 ((UINTN)PsAddr, Val);

  for (Iter = 0; Iter < 2000u; Iter++) {
    Val = MmioRead32 ((UINTN)PsAddr);
    if (PMGR_PS_ACTUAL (Val) == PMGR_PS_ACTIVE) {
      return TRUE;
    }

    if ((Val & PMGR_PARENT_OFF) != 0u) {
      return FALSE;
    }

    MicroSecondDelay (10);
  }

  return FALSE;
}

STATIC
BOOLEAN
ResolvePmgrPsRegFromAdt (
  IN  UINT16   DevId,
  OUT UINT64   *PsAddrOut,
  OUT UINT16   *ParentIdOut,
  OUT BOOLEAN  *IsVirtualOut
  )
{
  dt_node_t    *PmgrNode;
  CONST UINT8  *Devs;
  UINTN        DevsLen = 0;
  CONST UINT8  *Groups;
  UINTN        GroupsLen = 0;
  BOOLEAN      UseGroups = FALSE;
  UINTN        Off;

  *PsAddrOut    = 0ULL;
  *ParentIdOut  = 0u;
  *IsVirtualOut = FALSE;

  PmgrNode = dt_get ("/arm-io/pmgr");
  if (PmgrNode == NULL) {
    return FALSE;
  }

  Devs = dt_node_prop (PmgrNode, "devices", &DevsLen);
  if ((Devs == NULL) || (DevsLen < 48u)) {
    return FALSE;
  }

  Groups = dt_node_prop (PmgrNode, "ps-groups", &GroupsLen);
  if ((Groups != NULL) && (GroupsLen >= 12u)) {
    UseGroups = TRUE;
  } else {
    Groups = dt_node_prop (PmgrNode, "ps-regs", &GroupsLen);
    if ((Groups == NULL) || (GroupsLen < 12u)) {
      return FALSE;
    }
  }

  for (Off = 0; Off + 48u <= DevsLen; Off += 48u) {
    CONST UINT8  *Ent = Devs + Off;
    UINT16       Id2  = KblRdLe16 (Ent + 26u);
    UINT32       GrpIdx;
    UINT32       RegOff;
    UINT32       BaseRegIdx;
    UINT32       BaseRegOff;
    UINT64       PmgrBase = 0;

    if (Id2 != DevId) {
      continue;
    }

    *IsVirtualOut = ((Ent[0] & 0x10u) != 0u);
    *ParentIdOut  = KblRdLe16 (Ent + 4u);

    if (UseGroups) {
      UINT32  Go = KblRdLe32 (Ent + 16u);
      RegOff = Go & 0x00FFFFFFu;
      GrpIdx = (Go >> 24) & 0xFFu;
    } else {
      RegOff = ((UINT32)Ent[10]) << 3;
      GrpIdx = Ent[11];
    }

    if (((UINTN)GrpIdx + 1u) * 12u > GroupsLen) {
      return FALSE;
    }

    BaseRegIdx = KblRdLe32 (Groups + (UINTN)GrpIdx * 12u);
    BaseRegOff = KblRdLe32 (Groups + (UINTN)GrpIdx * 12u + 4u);
    if (dt_node_reg (PmgrNode, BaseRegIdx, &PmgrBase, NULL) != 0) {
      return FALSE;
    }

    *PsAddrOut = PmgrBase + (UINT64)BaseRegOff + (UINT64)RegOff;
    return TRUE;
  }

  return FALSE;
}

BOOLEAN
EFIAPI
AuroraKblHwInit (
  OUT AURORA_KBL_CONTEXT  *Kbl,
  IN  UINT32              InitialBrightness
  )
{
  dt_node_t    *PwmNode;
  CONST UINT8  *Gates;
  UINTN        GatesLen = 0;
  UINT64       PwmBase  = 0;
  UINT64       PwmSize  = 0;
  UINT16       GateId;
  UINT64       LeafPs   = 0;
  UINT16       ParentId = 0;
  BOOLEAN      LeafVirt = FALSE;

  if (Kbl == NULL) {
    return FALSE;
  }

  ZeroMem (Kbl, sizeof (*Kbl));

  //
  // On J804 (T8152) under the Windows carrier (EL1 or FEAT_NV2 Virtual EL2),
  // stage-2 is a strict allowlist that denies /arm-io/pmgr and does not admit
  // /arm-io/fpwm0. Return FALSE gracefully so backlight controls remain a safe no-op.
  //
  if ((FixedPcdGet32 (PcdAppleSocIdentifier) == 0x8152u) && AuroraIsCarrierHosted (NULL)) {
    DEBUG ((DEBUG_INFO, "[AURORA KBL] J804 carrier stage-2 allowlist: FPWM0 backlight skipped (safe no-op)\r\n"));
    return FALSE;
  }

  PwmNode = dt_get ("/arm-io/fpwm0");
  if (PwmNode == NULL) {
    PwmNode = dt_get ("/arm-io/pwm0");
  }

  if (PwmNode == NULL) {
    DEBUG ((DEBUG_INFO, "[AURORA KBL] No /arm-io/fpwm0 node in ADT\r\n"));
    return FALSE;
  }

  if ((dt_node_reg (PwmNode, 0, &PwmBase, &PwmSize) != 0) || (PwmBase == 0ULL) || (PwmSize < 0x20u)) {
    DEBUG ((DEBUG_INFO, "[AURORA KBL] /arm-io/fpwm0 reg[0] invalid\r\n"));
    return FALSE;
  }

  Gates = dt_node_prop (PwmNode, "clock-gates", &GatesLen);
  if ((Gates != NULL) && (GatesLen >= 4u)) {
    GateId = (UINT16)KblRdLe32 (Gates);
    if (ResolvePmgrPsRegFromAdt (GateId, &LeafPs, &ParentId, &LeafVirt)) {
      if (ParentId != 0u) {
        UINT64   ParentPs   = 0;
        UINT16   GrandId    = 0;
        BOOLEAN  ParentVirt = FALSE;
        if (ResolvePmgrPsRegFromAdt (ParentId, &ParentPs, &GrandId, &ParentVirt) &&
            !ParentVirt && (ParentPs != 0ULL))
        {
          Kbl->ParentPsAddr = ParentPs;
          (VOID)PmgrEnablePsReg (ParentPs);
        }
      }

      Kbl->LeafPsAddr = LeafPs;
      if (!LeafVirt && !PmgrEnablePsReg (LeafPs)) {
        DEBUG ((DEBUG_INFO, "[AURORA KBL] PMGR PS 0x%Lx enable failed\r\n", LeafPs));
        return FALSE;
      }
    }
  }

  Kbl->PwmBase   = PwmBase;
  Kbl->Available = TRUE;
  AuroraKblHwSetBrightness (Kbl, InitialBrightness);
  DEBUG ((
    DEBUG_INFO,
    "[AURORA KBL] Keyboard Backlight LIVE at fpwm=0x%Lx ps=0x%Lx brightness=%u/255\r\n",
    Kbl->PwmBase,
    Kbl->LeafPsAddr,
    Kbl->CurrentBrightness
    ));
  return TRUE;
}

VOID
EFIAPI
AuroraKblHwSetBrightness (
  IN OUT AURORA_KBL_CONTEXT  *Kbl,
  IN     UINT32              Brightness
  )
{
  UINT32  OnCycles  = 0;
  UINT32  OffCycles = 0;

  if ((Kbl == NULL) || !Kbl->Available || (Kbl->PwmBase == 0ULL)) {
    return;
  }

  if (Brightness > 255u) {
    Brightness = 255u;
  }

  if (Brightness == 0u) {
    MmioWrite32 ((UINTN)(Kbl->PwmBase + AURORA_KBL_FPWM_CTRL), AURORA_KBL_FPWM_CTRL_STOP);
  } else {
    AuroraKblComputeCycles (Brightness, &OnCycles, &OffCycles);
    MmioWrite32 ((UINTN)(Kbl->PwmBase + AURORA_KBL_FPWM_ON_CYCLES), OnCycles);
    MmioWrite32 ((UINTN)(Kbl->PwmBase + AURORA_KBL_FPWM_OFF_CYCLES), OffCycles);
    MmioWrite32 ((UINTN)(Kbl->PwmBase + AURORA_KBL_FPWM_CTRL), AURORA_KBL_FPWM_CTRL_RUN);
  }

  Kbl->CurrentBrightness = Brightness;
}
