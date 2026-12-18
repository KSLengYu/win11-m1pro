/** @file
  Wireless DART handoff v2 reservation derivation.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef NTASI_WIRELESS_RESERVATION_LIB_H_
#define NTASI_WIRELESS_RESERVATION_LIB_H_

#include <Uefi/UefiBaseType.h>

/**
  Derive the wireless DART handoff v2 reservation: the 16 KiB-aligned
  NTASI_WIRELESS_HANDOFF_V2_RESERVATION_SIZE bytes just below the top of
  physical memory (boot_args mem_size_actual above the 4 GiB-aligned DRAM
  base), and only if that lies at least 16 KiB above SystemMemoryTop.

  @param[in]  SystemMemoryBase  Base of the firmware's system memory.
  @param[in]  SystemMemoryTop   Top of the guest's system memory.
  @param[out] ReservationBase   Base of the reservation, 0 on failure.
  @param[out] ReservationSize   Size of the reservation, 0 on failure.

  @retval TRUE   The reservation was derived.
  @retval FALSE  boot_args were missing or unusable, or the reservation would
                 not fit; wireless is withheld (logged).
**/
BOOLEAN
EFIAPI
NtasiDeriveWirelessReservation (
  IN  EFI_PHYSICAL_ADDRESS  SystemMemoryBase,
  IN  EFI_PHYSICAL_ADDRESS  SystemMemoryTop,
  OUT EFI_PHYSICAL_ADDRESS  *ReservationBase,
  OUT UINT32                *ReservationSize
  );

#endif
