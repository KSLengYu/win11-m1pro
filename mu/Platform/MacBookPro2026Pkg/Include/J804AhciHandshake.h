/** @file
  J804 windows profile, D1: parse the launcher's /chosen AHCI handshake
  property (J804_AHCI_ADT_PROPERTY, layout in J804Windows.h) for the J804
  platform drivers that need the carrier store range (J804GpuAcpiDxe,
  J804XhciAcpiDxe).

  The parser and the board table are shared with CarrierAhciDxe
  (AppleSiliconPkg CarrierAhciHandshake.h); this checks against the J804
  contract in J804Windows.h, and the host test
  (Tools/HostTests/CarrierAhciHandshake) proves the shared J804 row equals it.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef J804_AHCI_HANDSHAKE_H_
#define J804_AHCI_HANDSHAKE_H_

#include <J804Windows.h>
#include <CarrierAhciHandshake.h>

typedef CARRIER_AHCI_HANDSHAKE         J804_AHCI_HANDSHAKE;
typedef CARRIER_AHCI_HANDSHAKE_STATUS  J804_AHCI_HANDSHAKE_STATUS;

#define J804AhciHandshakeOk  CarrierAhciHandshakeOk

STATIC inline
J804_AHCI_HANDSHAKE_STATUS
J804AhciParseHandshake (
  IN  CONST VOID           *Value,
  IN  UINTN                Length,
  OUT J804_AHCI_HANDSHAKE  *Out
  )
{
  CONST CARRIER_AHCI_BOARD  Board = {
    "J804", J804_AHCI_BASE, J804_AHCI_SIZE, J804_GSIV_AHCI, 0
  };

  return CarrierAhciParseHandshake (Value, Length, &Board, Out);
}

#endif
