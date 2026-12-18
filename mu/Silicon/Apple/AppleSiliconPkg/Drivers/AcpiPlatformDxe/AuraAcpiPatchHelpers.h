/* SPDX-License-Identifier: MIT */
/*
 * Shared header-only helpers for dynamic ACPI SSDT QWordMemory descriptor
 * patching and ADT/GCD carveout validation (used by GPU/Display device
 * admission modules and host E2E harnesses).
 */
#ifndef AURA_ACPI_PATCH_HELPERS_H_
#define AURA_ACPI_PATCH_HELPERS_H_

#include <Uefi.h>
#include <IndustryStandard/Acpi.h>
#include <Library/AppleDTLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>

#define AURA_GPU_UNIFIED_MAXIMUM  0x1000000ULL
#define AURA_GPU_PAGE_SIZE        0x4000ULL
#define AURA_GPU_PHYS_LIMIT       (1ULL << 42)
#define AURA_GPU_DRAM_BASE        0x10000000000ULL

#define AURA_QWORD_TAG            0x8A
#define AURA_QWORD_LENGTH         0x2B
#define AURA_QWORD_MIN_OFFSET     14
#define AURA_QWORD_MAX_OFFSET     22
#define AURA_QWORD_LEN_OFFSET     38

static inline BOOLEAN
AuraDtReadU32 (
  IN  CONST CHAR8  *Node,
  IN  CONST CHAR8  *Name,
  OUT UINT32       *Value
  )
{
  CONST VOID  *Property;
  UINTN      Length;

  Property = dt_get_prop (Node, Name, &Length);
  if ((Property == NULL) || (Length != sizeof (*Value))) {
    return FALSE;
  }

  CopyMem (Value, Property, sizeof (*Value));
  return TRUE;
}

static inline BOOLEAN
AuraDtReadU64 (
  IN  CONST CHAR8  *Node,
  IN  CONST CHAR8  *Name,
  OUT UINT64       *Value
  )
{
  CONST VOID  *Property;
  UINTN      Length;

  Property = dt_get_prop (Node, Name, &Length);
  if ((Property == NULL) || (Length != sizeof (*Value))) {
    return FALSE;
  }

  CopyMem (Value, Property, sizeof (*Value));
  return TRUE;
}

static inline BOOLEAN
AuraAcpiOverlapsSystemMemory (
  IN UINT64  Base,
  IN UINT64  Size
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  *Map;
  UINTN                            Count;
  UINTN                            Index;
  BOOLEAN                          Overlap = FALSE;

  if (EFI_ERROR (gDS->GetMemorySpaceMap (&Count, &Map))) {
    return TRUE;
  }

  for (Index = 0; Index < Count; Index++) {
    if ((Map[Index].GcdMemoryType != EfiGcdMemoryTypeSystemMemory) &&
        (Map[Index].GcdMemoryType != EfiGcdMemoryTypeMoreReliable) &&
        (Map[Index].GcdMemoryType != EfiGcdMemoryTypePersistent))
    {
      continue;
    }

    if ((Base < Map[Index].BaseAddress + Map[Index].Length) &&
        (Map[Index].BaseAddress < Base + Size))
    {
      Overlap = TRUE;
      break;
    }
  }

  FreePool (Map);
  return Overlap;
}

/* Replace the single QWordMemory descriptor whose minimum matches Placeholder. */
static inline BOOLEAN
AuraAcpiPatchQwordDescriptor (
  IN OUT UINT8   *Bytes,
  IN     UINTN   Size,
  IN     UINT64  Placeholder,
  IN     UINT64  Base,
  IN     UINT64  Length
  )
{
  UINT64  Value;
  UINT64  Max;
  UINTN   Offset;
  UINTN   Found      = 0;
  UINTN   Descriptor = 0;

  for (Offset = sizeof (EFI_ACPI_DESCRIPTION_HEADER) + AURA_QWORD_MIN_OFFSET;
       Offset + sizeof (UINT64) <= Size; Offset++)
  {
    CopyMem (&Value, Bytes + Offset, sizeof (Value));
    if (Value == Placeholder) {
      Found++;
      Descriptor = Offset - AURA_QWORD_MIN_OFFSET;
    }
  }

  if ((Found != 1) || (Descriptor + 3 + AURA_QWORD_LENGTH > Size) ||
      (Bytes[Descriptor] != AURA_QWORD_TAG) ||
      (Bytes[Descriptor + 1] != AURA_QWORD_LENGTH) ||
      (Bytes[Descriptor + 2] != 0) || (Bytes[Descriptor + 3] != 0))
  {
    return FALSE;
  }

  Max = Base + Length - 1;
  CopyMem (Bytes + Descriptor + AURA_QWORD_MIN_OFFSET, &Base, sizeof (Base));
  CopyMem (Bytes + Descriptor + AURA_QWORD_MAX_OFFSET, &Max, sizeof (Max));
  CopyMem (Bytes + Descriptor + AURA_QWORD_LEN_OFFSET, &Length, sizeof (Length));
  return TRUE;
}

#endif /* AURA_ACPI_PATCH_HELPERS_H_ */
