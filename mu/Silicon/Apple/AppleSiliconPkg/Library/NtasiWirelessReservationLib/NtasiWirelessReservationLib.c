/** @file
  Where the wireless DART handoff v2 reservation goes: derived each boot from
  the live boot_args, never hardcoded. Shared by the T6030 and T6031
  MemoryInitPeiLib copies so the derivation has one definition.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Base.h>

#include <Library/AppleDTLib.h>
#include <Library/DebugLib.h>
#include <Library/NtasiWirelessReservationLib.h>
#include <Library/PcdLib.h>

#include <IndustryStandard/WirelessHandoff.h>

BOOLEAN
EFIAPI
NtasiDeriveWirelessReservation (
  IN  EFI_PHYSICAL_ADDRESS  SystemMemoryBase,
  IN  EFI_PHYSICAL_ADDRESS  SystemMemoryTop,
  OUT EFI_PHYSICAL_ADDRESS  *ReservationBase,
  OUT UINT32                *ReservationSize
  )
{
  CONST struct boot_args  *BootArgs;
  UINT64                   MemSizeActual;
  UINT64                   PhysTop;
  UINT64                   GuestTopWithMargin;
  UINT64                   CandidateBase;

  *ReservationBase = 0;
  *ReservationSize = 0;

  BootArgs = (CONST struct boot_args *)(UINTN)FixedPcdGet64 (PcdBootArgsPointer);
  if (BootArgs == NULL) {
    DEBUG ((DEBUG_ERROR, "MemoryInitPeiLib: wireless: no boot_args at PcdBootArgsPointer; wireless withheld\n"));
    return FALSE;
  }

  MemSizeActual = 0;
  switch (BootArgs->revision) {
    case 1:
      MemSizeActual = BootArgs->rv1.mem_size_actual;
      break;
    case 2:
      MemSizeActual = BootArgs->rv2.mem_size_actual;
      break;
    case 3:
      MemSizeActual = BootArgs->rv3.mem_size_actual;
      break;
    default:
      DEBUG ((DEBUG_ERROR, "MemoryInitPeiLib: wireless: unknown boot_args revision %u; wireless withheld\n", BootArgs->revision));
      return FALSE;
  }

  if ((MemSizeActual == 0) || (MemSizeActual > (1ULL << 40))) {
    DEBUG ((DEBUG_ERROR, "MemoryInitPeiLib: wireless: boot_args mem_size_actual unusable (0x%lx); wireless withheld\n", MemSizeActual));
    return FALSE;
  }

  PhysTop = (SystemMemoryBase & ~(SIZE_4GB - 1)) + MemSizeActual;
  if (PhysTop <= NTASI_WIRELESS_HANDOFF_V2_RESERVATION_SIZE) {
    DEBUG ((DEBUG_ERROR, "MemoryInitPeiLib: wireless: computed PhysTop 0x%lx too small; wireless withheld\n", PhysTop));
    return FALSE;
  }

  CandidateBase = (PhysTop - NTASI_WIRELESS_HANDOFF_V2_RESERVATION_SIZE) &
                  ~(NTASI_WIRELESS_HANDOFF_V2_PAGE_SIZE - 1);
  GuestTopWithMargin = SystemMemoryTop + SIZE_16KB;

  if (CandidateBase < GuestTopWithMargin) {
    DEBUG ((
      DEBUG_ERROR,
      "MemoryInitPeiLib: wireless: derived base 0x%lx is below guest_top+16KiB 0x%lx; wireless withheld\n",
      CandidateBase,
      GuestTopWithMargin
      ));
    return FALSE;
  }

  if ((CandidateBase & (NTASI_WIRELESS_HANDOFF_V2_PAGE_SIZE - 1)) != 0) {
    DEBUG ((DEBUG_ERROR, "MemoryInitPeiLib: wireless: derived base 0x%lx is not 16KiB-aligned; wireless withheld\n", CandidateBase));
    return FALSE;
  }

  if (CandidateBase + NTASI_WIRELESS_HANDOFF_V2_RESERVATION_SIZE > PhysTop) {
    DEBUG ((DEBUG_ERROR, "MemoryInitPeiLib: wireless: derived reservation 0x%lx/+0x%lx exceeds PhysTop 0x%lx; wireless withheld\n", CandidateBase, NTASI_WIRELESS_HANDOFF_V2_RESERVATION_SIZE, PhysTop));
    return FALSE;
  }

  *ReservationBase = CandidateBase;
  *ReservationSize = (UINT32)NTASI_WIRELESS_HANDOFF_V2_RESERVATION_SIZE;
  DEBUG ((
    DEBUG_INFO,
    "MemoryInitPeiLib: wireless: derived reservation 0x%lx/+0x%x (guest_top=0x%lx, mem_size_actual=0x%lx, PhysTop=0x%lx)\n",
    *ReservationBase,
    *ReservationSize,
    SystemMemoryTop,
    MemSizeActual,
    PhysTop
    ));
  return TRUE;
}
