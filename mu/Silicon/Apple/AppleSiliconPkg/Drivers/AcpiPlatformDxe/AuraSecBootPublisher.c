/* SPDX-License-Identifier: MIT */
/*
 * Universal Aurora Windows Secure Boot & SEP Attestation ACPI publisher.
 *
 * Reads /chosen/aura,windows-secboot-v1 from the live Apple Device Tree,
 * copies the validated 'SEC1' handoff blob into a 64 KiB-aligned
 * EfiReservedMemoryType buffer, populates initial UEFI Secure Boot policy
 * metadata, recomputes the CRC32, and emits SSDT \_SB.SEC0 (_HID "AURASEC0")
 * with empty _CRS and integer methods SECB / SECH / SECL (+ _DSD).
 *
 * Also records the reserved handoff physical address in the volatile
 * BootServices-only variable AuroraSecBootAcpiPa so AppleSecBootMeasureDxe
 * refreshes uefi_secboot_mode / uefi_policy_sha384 / locked SEP CSR digest
 * and recomputes CRC32 right after OP_LOCK before ExitBootServices.
 *
 * Non-fatal when /chosen/aura,windows-secboot-v1 is absent.
 */
#include <PiDxe.h>
#include <Guid/GlobalVariable.h>
#include <Guid/ImageAuthentication.h>
#include <IndustryStandard/Acpi.h>
#include <IndustryStandard/AuraSecBootHandoff.h>
#include <Library/AmlLib/AmlLib.h>
#include <Library/AppleDTLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#include "AcpiPlatformInternal.h"
#include "AuraSecBootPublisher.h"

#define AURORA_SECBOOT_ACPI_PA_VAR_NAME  L"AuroraSecBootAcpiPa"

STATIC
VOID
PopulateInitialUefiSecBootFields (
  IN OUT AURA_WINDOWS_SECBOOT_HANDOFF  *Hdr
  )
{
  UINT8                      SbVal      = 0;
  UINT8                      SetupVal   = 1;
  UINTN                      Size;
  AURORA_SECBOOT_POLICY_VAR  Policy;
  BOOLEAN                    HavePolicy = FALSE;

  if (gRT == NULL) {
    return;
  }

  Size = sizeof (SbVal);
  if (EFI_ERROR (gRT->GetVariable (EFI_SECURE_BOOT_MODE_NAME, &gEfiGlobalVariableGuid, NULL, &Size, &SbVal))) {
    SbVal = 0;
  }

  Size = sizeof (SetupVal);
  if (EFI_ERROR (gRT->GetVariable (EFI_SETUP_MODE_NAME, &gEfiGlobalVariableGuid, NULL, &Size, &SetupVal))) {
    SetupVal = 1;
  }

  ZeroMem (&Policy, sizeof (Policy));
  Size = sizeof (Policy);
  if (!EFI_ERROR (gRT->GetVariable (AURORA_SECBOOT_POLICY_VAR_NAME, &gAuroraSecBootStateGuid, NULL, &Size, &Policy)) &&
      (Size == sizeof (Policy)) &&
      (Policy.Magic == AURORA_SECBOOT_POLICY_MAGIC) &&
      (Policy.Version == AURORA_SECBOOT_POLICY_VERSION) &&
      (Policy.Crc32 == AuraSecBootCrc32 ((CONST UINT8 *)&Policy, (UINT32)OFFSET_OF (AURORA_SECBOOT_POLICY_VAR, Crc32))))
  {
    HavePolicy = TRUE;
  }

  Hdr->UefiSetupMode = (SetupVal != 0u) ? 1u : 0u;
  if (SbVal == SECURE_BOOT_MODE_ENABLE) {
    Hdr->UefiSecbootMode = AURA_UEFI_SECBOOT_ENFORCE;
    Hdr->Flags          |= AURA_SECBOOT_FLAG_ENFORCING;
  } else if (HavePolicy && (Policy.Mode == AURA_UEFI_SECBOOT_AUDIT)) {
    Hdr->UefiSecbootMode = AURA_UEFI_SECBOOT_AUDIT;
  } else {
    Hdr->UefiSecbootMode = AURA_UEFI_SECBOOT_DISABLED;
  }

  if (HavePolicy && (Policy.KeyProfile <= AURA_UEFI_KEY_PROFILE_CUSTOM)) {
    Hdr->UefiKeyProfile = Policy.KeyProfile;
  } else {
    UINTN  DbLen = 0;
    if (gRT->GetVariable (EFI_IMAGE_SECURITY_DATABASE, &gEfiImageSecurityDatabaseGuid, NULL, &DbLen, NULL) == EFI_BUFFER_TOO_SMALL) {
      Hdr->UefiKeyProfile = AURA_UEFI_KEY_PROFILE_CUSTOM;
    } else {
      Hdr->UefiKeyProfile = AURA_UEFI_KEY_PROFILE_NONE;
    }
  }
}

EFI_STATUS
AuraInstallSecBootTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  )
{
  dt_node_t                     *Chosen;
  CONST VOID                    *Prop;
  UINTN                         PropLen;
  AURA_WINDOWS_SECBOOT_HANDOFF  Parsed;
  VOID                          *RawPages;
  UINT64                        AlignedPhys;
  AURA_WINDOWS_SECBOOT_HANDOFF  *Hdr;
  AML_ROOT_NODE_HANDLE          Root   = NULL;
  AML_OBJECT_NODE_HANDLE        Scope  = NULL;
  AML_OBJECT_NODE_HANDLE        Dev    = NULL;
  AML_OBJECT_NODE_HANDLE        Dsd    = NULL;
  AML_OBJECT_NODE_HANDLE        DsdPkg = NULL;
  EFI_ACPI_DESCRIPTION_HEADER   *Table = NULL;
  UINTN                         TableHandle = 0;
  EFI_STATUS                    Status;

  if (AcpiTable == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Chosen = dt_get ("/chosen");
  if (Chosen == NULL) {
    return EFI_NOT_FOUND;
  }

  PropLen = 0;
  Prop    = dt_prop (Chosen, AURA_WIN_SECBOOT_ADT_PROP, &PropLen);
  if ((Prop == NULL) || (PropLen < sizeof (AURA_WINDOWS_SECBOOT_HANDOFF))) {
    PropLen = 0;
    Prop    = dt_prop (Chosen, AURA_WIN_SECBOOT_ADT_PROP_LEGACY, &PropLen);
  }

  if ((Prop == NULL) || (PropLen < sizeof (AURA_WINDOWS_SECBOOT_HANDOFF))) {
    return EFI_NOT_FOUND;
  }

  ZeroMem (&Parsed, sizeof (Parsed));
  CopyMem (&Parsed, Prop, sizeof (Parsed));
  if (!AuraSecBootValidateHandoff (&Parsed, (UINT32)PropLen)) {
    DEBUG ((
      DEBUG_WARN,
      "Aura SecBoot ACPI: /chosen secboot handoff invalid (len=%lu magic=0x%x ver=%u); SEC0 withheld\n",
      (UINT64)PropLen,
      Parsed.Magic,
      Parsed.Version
      ));
    return EFI_NOT_FOUND;
  }

  /*
   * Allocate plain EfiReservedMemoryType pages with +64 KiB slack and align
   * up manually to 64 KiB (NEVER AllocateAlignedReservedPages on AArch64).
   */
  RawPages = AllocateReservedPages (EFI_SIZE_TO_PAGES (AURA_SECBOOT_HANDOFF_ALLOC_BYTES + 0x10000u));
  if (RawPages == NULL) {
    DEBUG ((DEBUG_ERROR, "Aura SecBoot ACPI: AllocateReservedPages failed\n"));
    return EFI_OUT_OF_RESOURCES;
  }

  ZeroMem (RawPages, AURA_SECBOOT_HANDOFF_ALLOC_BYTES + 0x10000u);
  AlignedPhys = (((UINT64)(UINTN)RawPages) + 0xFFFFULL) & ~0xFFFFULL;
  Hdr         = (AURA_WINDOWS_SECBOOT_HANDOFF *)(UINTN)AlignedPhys;

  CopyMem (Hdr, &Parsed, sizeof (AURA_WINDOWS_SECBOOT_HANDOFF));
  Hdr->TotalSize = sizeof (AURA_WINDOWS_SECBOOT_HANDOFF);
  PopulateInitialUefiSecBootFields (Hdr);
  Hdr->Crc32 = AuraSecBootCrc32 ((CONST UINT8 *)Hdr + 16u, Hdr->TotalSize - 16u);

  WriteBackDataCacheRange (Hdr, AURA_SECBOOT_HANDOFF_ALLOC_BYTES);

  // Share the reserved handoff PA with AppleSecBootMeasureDxe (BootServices-only volatile var).
  if (gRT != NULL) {
    (VOID)gRT->SetVariable (
                 AURORA_SECBOOT_ACPI_PA_VAR_NAME,
                 &gAuroraSecBootStateGuid,
                 EFI_VARIABLE_BOOTSERVICE_ACCESS,
                 sizeof (AlignedPhys),
                 &AlignedPhys
                 );
  }

  /* Emit SSDT \_SB.SEC0 (_HID "AURASEC0", empty _CRS, SECB/SECH/SECL + _DSD) */
  Status = AmlCodeGenDefinitionBlock ("SSDT", "AURORA", "AURASEC0", 1, &Root);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlCodeGenScope ("\\_SB_", Root, &Scope);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlCodeGenDevice ("SEC0", Scope, &Dev);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlCodeGenNameString ("_HID", "AURASEC0", Dev, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlCodeGenNameInteger ("_UID", 0, Dev, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlCodeGenNameInteger ("_CCA", 1, Dev, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlCodeGenNameInteger ("_STA", 0x0F, Dev, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlCodeGenNameResourceTemplate ("_CRS", Dev, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlCodeGenMethodRetInteger ("SECB", AlignedPhys & 0xFFFFFFFFULL, 0, FALSE, 0, Dev, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlCodeGenMethodRetInteger ("SECH", AlignedPhys >> 32, 0, FALSE, 0, Dev, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlCodeGenMethodRetInteger ("SECL", (UINT64)Hdr->TotalSize, 0, FALSE, 0, Dev, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlCodeGenNamePackage ("_DSD", Dev, &Dsd);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlAddDeviceDataDescriptorPackage (&gAppleAnsDsdPropertiesGuid, Dsd, &DsdPkg);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlAddNameIntegerPackage ("aura,secboot-handoff-phys", AlignedPhys, DsdPkg);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlAddNameIntegerPackage ("aura,secboot-handoff-size", Hdr->TotalSize, DsdPkg);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AmlSerializeDefinitionBlock (Root, &Table);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = AcpiTable->InstallAcpiTable (AcpiTable, Table, Table->Length, &TableHandle);
  if (!EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INIT | DEBUG_INFO,
      "Aura SecBoot ACPI: AURASEC0 published (pa=0x%lx size=%u flags=0x%x mode=%u setup=%u profile=%u)\n",
      AlignedPhys,
      Hdr->TotalSize,
      Hdr->Flags,
      Hdr->UefiSecbootMode,
      Hdr->UefiSetupMode,
      Hdr->UefiKeyProfile
      ));
  }

Done:
  if (Table != NULL) {
    FreePool (Table);
  }

  if (Root != NULL) {
    AmlDeleteTree (Root);
  }

  /* Never FreePages(RawPages) on AArch64; reserved pages stay harmless. */
  return Status;
}
