/** @file
  Lightweight header-only UEFI NVRAM reader and validator for AURORA_BIOS_CONFIG.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef AURORA_BIOS_CONFIG_READ_H_
#define AURORA_BIOS_CONFIG_READ_H_

#include <Uefi.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include "../Application/AuroraBios/AuroraBiosConfig.h"

STATIC
UINT32
AuroraBiosConfigReadCrc32 (
  IN CONST VOID  *Data,
  IN UINTN       Length
  )
{
  CONST UINT8  *Bytes = (CONST UINT8 *)Data;
  UINT32       Crc    = 0xFFFFFFFFu;
  UINTN        I;
  UINTN        Bit;

  for (I = 0; I < Length; I++) {
    Crc ^= (UINT32)Bytes[I];
    for (Bit = 0; Bit < 8u; Bit++) {
      if ((Crc & 1u) != 0u) {
        Crc = (Crc >> 1) ^ 0xEDB88320u;
      } else {
        Crc >>= 1;
      }
    }
  }

  return ~Crc;
}

STATIC
BOOLEAN
AuroraBiosConfigValidateStruct (
  IN CONST AURORA_BIOS_CONFIG  *Cfg
  )
{
  UINT32  Expected;

  if (Cfg == NULL) {
    return FALSE;
  }

  if ((Cfg->Magic != AURORA_BIOS_CONFIG_MAGIC) ||
      (Cfg->Version != AURORA_BIOS_CONFIG_VERSION))
  {
    return FALSE;
  }

  Expected = AuroraBiosConfigReadCrc32 (Cfg, OFFSET_OF (AURORA_BIOS_CONFIG, Crc32));
  if (Expected != Cfg->Crc32) {
    return FALSE;
  }

  if ((Cfg->PerformanceProfile > AURORA_PROFILE_QUIET) ||
      (Cfg->BootTimeoutSec > 10u) ||
      (Cfg->FastBoot > 1u) ||
      (Cfg->BootSplashLogo > 1u) ||
      (Cfg->DefaultBootTarget > AURORA_BOOT_TARGET_CSM) ||
      (Cfg->GpuLocalPoolEnable > 1u) ||
      (Cfg->ConsoleScaleMode < 1u) || (Cfg->ConsoleScaleMode > 2u) ||
      (Cfg->MouseSpeed < 1u) || (Cfg->MouseSpeed > 10u) ||
      (Cfg->SerialDebugLevel > AURORA_DEBUG_VERBOSE) ||
      (Cfg->UsbHidAutoConnect > 1u) ||
      (Cfg->ExternalUsbBoot > 1u) ||
      (Cfg->EnterBiosOnce > 1u) ||
      (Cfg->KbdBacklightLevel > 4u) ||
      (Cfg->DirectScanout > 1u) ||
      (Cfg->VirtualizationEnable > 1u) ||
      (Cfg->CsmEnable > 1u) ||
      (Cfg->CsmBootMode > AURORA_CSM_MODE_UEFI_IA32) ||
      (Cfg->CsmTsoEnable > 1u) ||
      (Cfg->CsmHwMmuEnable > 1u) ||
      ((Cfg->CsmVcpuCount != 0u) && (Cfg->CsmVcpuCount != 1u) && (Cfg->CsmVcpuCount != 2u) && (Cfg->CsmVcpuCount != 4u)) ||
      (Cfg->CsmRamMiB < 256u) || (Cfg->CsmRamMiB > 4096u) ||
      (Cfg->CsmBootDeviceOrder > AURORA_CSM_BOOT_PXE) ||
      (Cfg->CsmNicEnable > 1u) ||
      (Cfg->CsmPxeEnable > 1u) ||
      (Cfg->CsmAudioEnable > 1u) ||
      (Cfg->CsmUsbEnable > 1u) ||
      (Cfg->ArmBootDeviceOrder > AURORA_ARM_BOOT_PXE) ||
      (Cfg->UiTheme >= AURORA_THEME_COUNT) ||
      (Cfg->PcieResizableBar > 1u) ||
      (Cfg->TbtIommuMode >= AURORA_TBT_IOMMU_COUNT) ||
      (Cfg->CsmFullHeightScale > 1u))
  {
    return FALSE;
  }

  return TRUE;
}

STATIC
BOOLEAN
AuroraReadBiosConfigFromNvram (
  OUT AURORA_BIOS_CONFIG  *OutCfg
  )
{
  STATIC EFI_GUID     ConfigGuid = AURORA_BIOS_CONFIG_GUID_INIT;
  AURORA_BIOS_CONFIG  Tmp;
  UINTN               VarSize;
  EFI_STATUS          Status;

  if ((OutCfg == NULL) || (gRT == NULL) || (gRT->GetVariable == NULL)) {
    return FALSE;
  }

  VarSize = sizeof (Tmp);
  Status  = gRT->GetVariable (
                   AURORA_BIOS_CONFIG_VAR_NAME,
                   &ConfigGuid,
                   NULL,
                   &VarSize,
                   &Tmp
                   );
  if (EFI_ERROR (Status) ||
      ((VarSize != sizeof (Tmp)) && !AuroraBiosConfigMigrateV8InPlace (&Tmp, VarSize, AuroraBiosConfigReadCrc32)) ||
      !AuroraBiosConfigValidateStruct (&Tmp)) {
    return FALSE;
  }

  *OutCfg = Tmp;
  return TRUE;
}

#endif  // AURORA_BIOS_CONFIG_READ_H_
