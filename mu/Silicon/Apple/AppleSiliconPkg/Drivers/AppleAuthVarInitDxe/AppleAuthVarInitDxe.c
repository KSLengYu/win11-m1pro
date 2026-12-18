/** @file
  AppleAuthVarInitDxe - Pre-VariableRuntimeDxe authenticated NV store initializer.

  Dispatched in APRIORI DXE immediately before VariableRuntimeDxe:
    1. Allocates PcdVariableStoreSize (0x80000 = 512 KiB) of EfiRuntimeServicesData.
    2. Reads /chosen/aura,windows-secboot-v1 from the live Apple Device Tree.
    3. If AURA_SECBOOT_FLAG_NVSTORE_PRELOAD is set and the preloaded physical
       buffer holds a valid gEfiAuthenticatedVariableGuid VARIABLE_STORE_HEADER
       matching StoreSize, copies it into the RuntimeServicesData buffer.
       Otherwise fills the buffer with 0xFF so VariableRuntimeDxe formats a
       clean authenticated store.
    4. Publishes the buffer address via PcdEmuVariableNvStoreReserved so
       VariableRuntimeDxe adopts it in place and AppleEspNvramDxe can atomically
       snapshot it back to \EFI\Aurora\authvars_{a,b}.bin.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiDxe.h>
#include <Guid/VariableFormat.h>
#include <IndustryStandard/AuraSecBootHandoff.h>
#include <Library/AppleDTLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>

STATIC
CONST VOID *
ReadSecBootAdtProperty (
  OUT UINTN  *OutLen
  )
{
  dt_node_t   *Chosen;
  CONST VOID  *Prop;
  UINTN       Len;

  *OutLen = 0;
  Chosen  = dt_get ("/chosen");
  if (Chosen == NULL) {
    return NULL;
  }

  Len  = 0;
  Prop = dt_prop (Chosen, AURA_WIN_SECBOOT_ADT_PROP, &Len);
  if ((Prop == NULL) || (Len < sizeof (AURA_WINDOWS_SECBOOT_HANDOFF))) {
    Len  = 0;
    Prop = dt_prop (Chosen, AURA_WIN_SECBOOT_ADT_PROP_LEGACY, &Len);
  }

  if ((Prop == NULL) || (Len < sizeof (AURA_WINDOWS_SECBOOT_HANDOFF))) {
    return NULL;
  }

  *OutLen = Len;
  return Prop;
}

EFI_STATUS
EFIAPI
AppleAuthVarInitDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                    Status;
  UINT32                        StoreSize;
  EFI_PHYSICAL_ADDRESS          RuntimeBufAddr;
  VOID                          *RuntimeBuf;
  CONST VOID                    *Prop;
  UINTN                         PropLen;
  AURA_WINDOWS_SECBOOT_HANDOFF  Handoff;
  BOOLEAN                       Preloaded;

  (VOID)ImageHandle;
  (VOID)SystemTable;

  StoreSize = PcdGet32 (PcdVariableStoreSize);
  if (StoreSize < sizeof (VARIABLE_STORE_HEADER)) {
    DEBUG ((DEBUG_ERROR, "AppleAuthVarInitDxe: invalid PcdVariableStoreSize=0x%x\n", StoreSize));
    return EFI_INVALID_PARAMETER;
  }

  RuntimeBufAddr = 0;
  Status         = gBS->AllocatePages (
                          AllocateAnyPages,
                          EfiRuntimeServicesData,
                          EFI_SIZE_TO_PAGES (StoreSize),
                          &RuntimeBufAddr
                          );
  if (EFI_ERROR (Status) || (RuntimeBufAddr == 0)) {
    DEBUG ((DEBUG_ERROR, "AppleAuthVarInitDxe: AllocatePages(0x%x) failed: %r\n", StoreSize, Status));
    return EFI_ERROR (Status) ? Status : EFI_OUT_OF_RESOURCES;
  }

  RuntimeBuf = (VOID *)(UINTN)RuntimeBufAddr;
  SetMem (RuntimeBuf, StoreSize, 0xFF);
  Preloaded = FALSE;

  Prop = ReadSecBootAdtProperty (&PropLen);
  if (Prop != NULL) {
    ZeroMem (&Handoff, sizeof (Handoff));
    CopyMem (&Handoff, Prop, sizeof (Handoff));
    if (AuraSecBootValidateHandoff (&Handoff, (UINT32)PropLen)) {
      if (((Handoff.Flags & AURA_SECBOOT_FLAG_NVSTORE_PRELOAD) != 0u) &&
          (Handoff.NvstorePa != 0ULL) &&
          (Handoff.NvstoreSize == StoreSize))
      {
        CONST VARIABLE_STORE_HEADER  *PreloadHdr;

        InvalidateDataCacheRange ((VOID *)(UINTN)Handoff.NvstorePa, StoreSize);
        PreloadHdr = (CONST VARIABLE_STORE_HEADER *)(UINTN)Handoff.NvstorePa;
        if (CompareGuid (&PreloadHdr->Signature, &gEfiAuthenticatedVariableGuid) &&
            (PreloadHdr->Size == StoreSize) &&
            (PreloadHdr->Format == VARIABLE_STORE_FORMATTED) &&
            (PreloadHdr->State == VARIABLE_STORE_HEALTHY))
        {
          CopyMem (RuntimeBuf, PreloadHdr, StoreSize);
          Preloaded = TRUE;
          DEBUG ((
            DEBUG_INFO,
            "AppleAuthVarInitDxe: preloaded auth variable store gen=%u (%u bytes, PA 0x%lx -> 0x%lx)\n",
            Handoff.NvstoreGeneration,
            StoreSize,
            Handoff.NvstorePa,
            (UINT64)RuntimeBufAddr
            ));
        } else {
          DEBUG ((
            DEBUG_WARN,
            "AppleAuthVarInitDxe: preloaded NV store header invalid (sig=%g size=0x%x fmt=0x%x state=0x%x); starting clean\n",
            &PreloadHdr->Signature,
            PreloadHdr->Size,
            PreloadHdr->Format,
            PreloadHdr->State
            ));
        }
      }
    } else {
      DEBUG ((DEBUG_WARN, "AppleAuthVarInitDxe: /chosen secboot handoff failed CRC32/header check\n"));
    }
  }

  if (!Preloaded) {
    DEBUG ((
      DEBUG_INFO,
      "AppleAuthVarInitDxe: allocated clean %u-byte EfiRuntimeServicesData NV store at 0x%lx\n",
      StoreSize,
      (UINT64)RuntimeBufAddr
      ));
  }

  Status = PcdSet64S (PcdEmuVariableNvStoreReserved, (UINT64)RuntimeBufAddr);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "AppleAuthVarInitDxe: PcdSet64S(PcdEmuVariableNvStoreReserved) failed: %r\n", Status));
    return Status;
  }

  return EFI_SUCCESS;
}
