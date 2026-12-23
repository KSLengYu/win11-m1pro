/** @file
  Portable xHCI ExitBootServices quiesce core implementation.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AppleXhciQuiesceCore.h"

#define APPLE_XHCI_HALT_POLL_LIMIT   2000u // 2000 * 10 us = 20 ms
#define APPLE_XHCI_RESET_POLL_LIMIT  5000u // 5000 * 10 us = 50 ms
#define APPLE_XHCI_POLL_STALL_US     10u

APPLE_XHCI_QUIESCE_STATUS
AppleXhciQuiesceController (
  const APPLE_XHCI_MMIO_OPS  *Ops,
  void                       *Ctx,
  uint64_t                   RegSize
  )
{
  uint32_t  CapWord;
  uint32_t  CapLen;
  uint32_t  RtsOff;
  uint32_t  OpBase;
  uint32_t  ImanOff;
  uint32_t  UsbCmd;
  uint32_t  DcbaapLo;
  uint32_t  DcbaapHi;
  uint32_t  Iman;
  uint32_t  Iter;
  bool      ResetDone;

  if ((Ops == NULL) || (Ops->Read32 == NULL) || (Ops->Write32 == NULL)) {
    return APPLE_XHCI_QUIESCE_ERR_INVALID;
  }

  if (RegSize < 0x100u) {
    return APPLE_XHCI_QUIESCE_ERR_INVALID;
  }

  CapWord = Ops->Read32 (Ctx, APPLE_XHCI_CAP_CAPLENGTH_OFF);
  CapLen  = CapWord & 0xFFu;
  if ((CapWord == 0xFFFFFFFFu) ||
      ((CapLen & 3u) != 0u) ||
      (CapLen < APPLE_XHCI_MIN_CAPLENGTH) ||
      (CapLen > APPLE_XHCI_MAX_CAPLENGTH) ||
      (((uint64_t)CapLen + APPLE_XHCI_OP_DCBAAP_HI_OFF + 4u) > RegSize))
  {
    return APPLE_XHCI_QUIESCE_ERR_INVALID;
  }

  RtsOff = Ops->Read32 (Ctx, APPLE_XHCI_CAP_RTSOFF_OFF) & APPLE_XHCI_CAP_RTSOFF_MASK;
  if ((RtsOff < CapLen) || (((uint64_t)RtsOff + APPLE_XHCI_RT_IMAN0_OFF + 4u) > RegSize)) {
    return APPLE_XHCI_QUIESCE_ERR_INVALID;
  }

  OpBase  = CapLen;
  ImanOff = RtsOff + APPLE_XHCI_RT_IMAN0_OFF;

  UsbCmd   = Ops->Read32 (Ctx, OpBase + APPLE_XHCI_OP_USBCMD_OFF);
  DcbaapLo = Ops->Read32 (Ctx, OpBase + APPLE_XHCI_OP_DCBAAP_LO_OFF);
  DcbaapHi = Ops->Read32 (Ctx, OpBase + APPLE_XHCI_OP_DCBAAP_HI_OFF);
  Iman     = Ops->Read32 (Ctx, ImanOff);

  //
  // If XhciDxe never configured or started this controller, leave it untouched.
  //
  if (((UsbCmd & (APPLE_XHCI_USBCMD_RUN | APPLE_XHCI_USBCMD_INTE)) == 0u) &&
      (DcbaapLo == 0u) &&
      (DcbaapHi == 0u) &&
      ((Iman & APPLE_XHCI_IMAN_IE) == 0u))
  {
    return APPLE_XHCI_QUIESCE_NOOP;
  }

  //
  // Step 1: Stop controller execution and interrupter generation; wait for HCH.
  //
  Ops->Write32 (
    Ctx,
    OpBase + APPLE_XHCI_OP_USBCMD_OFF,
    UsbCmd & ~(APPLE_XHCI_USBCMD_RUN | APPLE_XHCI_USBCMD_INTE)
    );

  for (Iter = 0; Iter < APPLE_XHCI_HALT_POLL_LIMIT; Iter++) {
    if ((Ops->Read32 (Ctx, OpBase + APPLE_XHCI_OP_USBSTS_OFF) & APPLE_XHCI_USBSTS_HCH) != 0u) {
      break;
    }

    if (Ops->StallUs != NULL) {
      Ops->StallUs (Ctx, APPLE_XHCI_POLL_STALL_US);
    }
  }

  //
  // Step 2: Issue xHCI Host Controller Reset (HCRST). On Synopsys DWC3, HCRST
  // resets the xHCI sub-block (clearing DCBAAP/CRCR/ERSTBA/slots pointing into
  // reclaimed EfiBootServicesData) while preserving DWC3 core/PHY/PIPE setup.
  //
  Ops->Write32 (Ctx, OpBase + APPLE_XHCI_OP_USBCMD_OFF, APPLE_XHCI_USBCMD_HCRST);

  ResetDone = false;
  for (Iter = 0; Iter < APPLE_XHCI_RESET_POLL_LIMIT; Iter++) {
    uint32_t  Cmd = Ops->Read32 (Ctx, OpBase + APPLE_XHCI_OP_USBCMD_OFF);
    uint32_t  Sts = Ops->Read32 (Ctx, OpBase + APPLE_XHCI_OP_USBSTS_OFF);

    if (((Cmd & APPLE_XHCI_USBCMD_HCRST) == 0u) &&
        ((Sts & APPLE_XHCI_USBSTS_CNR) == 0u))
    {
      ResetDone = true;
      break;
    }

    if (Ops->StallUs != NULL) {
      Ops->StallUs (Ctx, APPLE_XHCI_POLL_STALL_US);
    }
  }

  //
  // Step 3: Disable Interrupter 0 and clear any pending RW1C status bits so no
  // stale level-triggered interrupt fires when Windows enables GIC SPIs.
  //
  Ops->Write32 (Ctx, ImanOff, APPLE_XHCI_IMAN_IP);
  Ops->Write32 (Ctx, OpBase + APPLE_XHCI_OP_USBSTS_OFF, APPLE_XHCI_USBSTS_RW1C_MASK);

  return ResetDone ? APPLE_XHCI_QUIESCE_OK : APPLE_XHCI_QUIESCE_ERR_TIMEOUT;
}
