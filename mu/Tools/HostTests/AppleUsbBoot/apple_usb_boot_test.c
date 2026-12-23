/*
 * Host test (ASan/UBSan) for AppleXhciQuiesceCore.{h,c}.
 *
 * Covers every failure mode identified before implementation:
 *  - Invalid ops / RegSize / CAPLENGTH / RTSOFF rejected without writing MMIO
 *  - Untouched xHCI controller (RUN=0, INTE=0, DCBAAP=0, IMAN.IE=0) returns NOOP
 *    with ZERO MMIO writes
 *  - Active xHCI controller (or halted controller with stale EfiBootServicesData
 *    DCBAAP and pending IMAN/USBSTS): clears RUN+INTE, waits for HCH, issues
 *    USBCMD.HCRST, waits for HCRST==0 && CNR==0, clears IMAN.IE + W1C IMAN.IP
 *    + W1C USBSTS(EINT|HSE|PCD), clears DCBAAP
 *  - Halt timeout still proceeds to USBCMD.HCRST (does not leave xHC live!)
 *  - HCRST/CNR timeout returns TIMEOUT while still masking IMAN & clearing USBSTS
 *  - Strictly zero writes to Synopsys DWC3 core registers (>= 0xC000) so
 *    Windows USBXHCI.sys & AuraTypeC preserve all DWC3/PHY/PIPE configuration
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "AppleXhciQuiesceCore.h"

typedef struct {
  uint32_t  CapLen;
  uint32_t  RtsOff;
  uint32_t  UsbCmd;
  uint32_t  UsbSts;
  uint32_t  DcbaapLo;
  uint32_t  DcbaapHi;
  uint32_t  Iman;

  uint32_t  HaltDelayPolls;
  uint32_t  ResetDelayPolls;
  bool      NeverHalt;
  bool      NeverFinishReset;

  uint32_t  WriteCount;
  uint32_t  StallCount;
  bool      SawHaltWrite;
  bool      SawHcrstWrite;
  bool      TouchedDwc3Core;
} MOCK_XHCI;

static uint32_t
MockRead32 (
  void      *Ctx,
  uint32_t  Offset
  )
{
  MOCK_XHCI  *M = (MOCK_XHCI *)Ctx;

  if (Offset >= 0xC000u) {
    M->TouchedDwc3Core = true;
    return 0u;
  }

  if (Offset == APPLE_XHCI_CAP_CAPLENGTH_OFF) {
    return M->CapLen | (0x0110u << 16);
  }

  if (Offset == APPLE_XHCI_CAP_RTSOFF_OFF) {
    return M->RtsOff;
  }

  if (Offset == (M->CapLen + APPLE_XHCI_OP_USBCMD_OFF)) {
    if ((M->UsbCmd & APPLE_XHCI_USBCMD_HCRST) != 0u) {
      if (!M->NeverFinishReset) {
        if (M->ResetDelayPolls > 0u) {
          M->ResetDelayPolls--;
        } else {
          M->UsbCmd   &= ~APPLE_XHCI_USBCMD_HCRST;
          M->UsbSts   &= ~APPLE_XHCI_USBSTS_CNR;
          M->DcbaapLo  = 0u;
          M->DcbaapHi  = 0u;
        }
      }
    }

    return M->UsbCmd;
  }

  if (Offset == (M->CapLen + APPLE_XHCI_OP_USBSTS_OFF)) {
    if (((M->UsbCmd & APPLE_XHCI_USBCMD_RUN) == 0u) &&
        ((M->UsbSts & APPLE_XHCI_USBSTS_HCH) == 0u))
    {
      if (!M->NeverHalt) {
        if (M->HaltDelayPolls > 0u) {
          M->HaltDelayPolls--;
        } else {
          M->UsbSts |= APPLE_XHCI_USBSTS_HCH;
        }
      }
    }

    return M->UsbSts;
  }

  if (Offset == (M->CapLen + APPLE_XHCI_OP_DCBAAP_LO_OFF)) {
    return M->DcbaapLo;
  }

  if (Offset == (M->CapLen + APPLE_XHCI_OP_DCBAAP_HI_OFF)) {
    return M->DcbaapHi;
  }

  if (Offset == (M->RtsOff + APPLE_XHCI_RT_IMAN0_OFF)) {
    return M->Iman;
  }

  assert (0 && "unexpected xHCI read offset");
  return 0u;
}

static void
MockWrite32 (
  void      *Ctx,
  uint32_t  Offset,
  uint32_t  Value
  )
{
  MOCK_XHCI  *M = (MOCK_XHCI *)Ctx;

  M->WriteCount++;
  if (Offset >= 0xC000u) {
    M->TouchedDwc3Core = true;
    return;
  }

  if (Offset == (M->CapLen + APPLE_XHCI_OP_USBCMD_OFF)) {
    if ((Value & APPLE_XHCI_USBCMD_HCRST) != 0u) {
      M->SawHcrstWrite = true;
      M->UsbCmd        = APPLE_XHCI_USBCMD_HCRST;
      M->UsbSts       |= APPLE_XHCI_USBSTS_CNR | APPLE_XHCI_USBSTS_HCH;
    } else {
      if ((Value & (APPLE_XHCI_USBCMD_RUN | APPLE_XHCI_USBCMD_INTE)) == 0u) {
        M->SawHaltWrite = true;
      }

      M->UsbCmd = Value;
    }

    return;
  }

  if (Offset == (M->CapLen + APPLE_XHCI_OP_USBSTS_OFF)) {
    // RW1C bits
    M->UsbSts &= ~(Value & APPLE_XHCI_USBSTS_RW1C_MASK);
    return;
  }

  if (Offset == (M->RtsOff + APPLE_XHCI_RT_IMAN0_OFF)) {
    // IP is RW1C, IE is RW
    if ((Value & APPLE_XHCI_IMAN_IP) != 0u) {
      M->Iman &= ~APPLE_XHCI_IMAN_IP;
    }

    if ((Value & APPLE_XHCI_IMAN_IE) != 0u) {
      M->Iman |= APPLE_XHCI_IMAN_IE;
    } else {
      M->Iman &= ~APPLE_XHCI_IMAN_IE;
    }

    return;
  }

  assert (0 && "unexpected xHCI write offset");
}

static void
MockStallUs (
  void      *Ctx,
  uint32_t  Us
  )
{
  MOCK_XHCI  *M = (MOCK_XHCI *)Ctx;

  (void)Us;
  M->StallCount++;
}

static const APPLE_XHCI_MMIO_OPS  kOps = {
  MockRead32,
  MockWrite32,
  MockStallUs
};

static void
TestValidationAndNoop (
  void
  )
{
  MOCK_XHCI  M;

  memset (&M, 0, sizeof (M));
  M.CapLen = 0x20u;
  M.RtsOff = 0x440u;

  assert (AppleXhciQuiesceController (NULL, &M, 0x11800u) == APPLE_XHCI_QUIESCE_ERR_INVALID);
  assert (AppleXhciQuiesceController (&kOps, &M, 0x80u) == APPLE_XHCI_QUIESCE_ERR_INVALID);

  // Bad CAPLENGTH (0x00 or 0xFF)
  M.CapLen = 0x00u;
  assert (AppleXhciQuiesceController (&kOps, &M, 0x11800u) == APPLE_XHCI_QUIESCE_ERR_INVALID);
  assert (M.WriteCount == 0u);

  M.CapLen = 0xFFu;
  assert (AppleXhciQuiesceController (&kOps, &M, 0x11800u) == APPLE_XHCI_QUIESCE_ERR_INVALID);
  assert (M.WriteCount == 0u);

  // Bad RTSOFF (beyond RegSize)
  M.CapLen = 0x20u;
  M.RtsOff = 0x20000u;
  assert (AppleXhciQuiesceController (&kOps, &M, 0x11800u) == APPLE_XHCI_QUIESCE_ERR_INVALID);
  assert (M.WriteCount == 0u);

  // Clean untouched xHC -> NOOP with zero MMIO writes
  M.CapLen = 0x20u;
  M.RtsOff = 0x440u;
  M.UsbSts = APPLE_XHCI_USBSTS_HCH;
  assert (AppleXhciQuiesceController (&kOps, &M, 0x11800u) == APPLE_XHCI_QUIESCE_NOOP);
  assert (M.WriteCount == 0u);
  assert (!M.TouchedDwc3Core);
}

static void
TestActiveAndStaleDcbaapQuiesce (
  void
  )
{
  MOCK_XHCI  M;

  // Case 1: Live running xHC (typical XhciDxe active state)
  memset (&M, 0, sizeof (M));
  M.CapLen          = 0x20u;
  M.RtsOff          = 0x440u;
  M.UsbCmd          = APPLE_XHCI_USBCMD_RUN | APPLE_XHCI_USBCMD_INTE;
  M.UsbSts          = APPLE_XHCI_USBSTS_EINT | APPLE_XHCI_USBSTS_PCD;
  M.DcbaapLo        = 0x789A0000u;
  M.DcbaapHi        = 0x00000101u;
  M.Iman            = APPLE_XHCI_IMAN_IE | APPLE_XHCI_IMAN_IP;
  M.HaltDelayPolls  = 5u;
  M.ResetDelayPolls = 7u;

  assert (AppleXhciQuiesceController (&kOps, &M, 0x11800u) == APPLE_XHCI_QUIESCE_OK);
  assert (M.SawHaltWrite && M.SawHcrstWrite);
  assert ((M.UsbCmd & (APPLE_XHCI_USBCMD_RUN | APPLE_XHCI_USBCMD_HCRST | APPLE_XHCI_USBCMD_INTE)) == 0u);
  assert ((M.UsbSts & (APPLE_XHCI_USBSTS_CNR | APPLE_XHCI_USBSTS_RW1C_MASK)) == 0u);
  assert ((M.UsbSts & APPLE_XHCI_USBSTS_HCH) != 0u);
  assert (M.DcbaapLo == 0u && M.DcbaapHi == 0u);
  assert (M.Iman == 0u);
  assert (!M.TouchedDwc3Core);

  // Case 2: Already halted by XhcExitBootService() but still holding stale
  // EfiBootServicesData DCBAAP + pending IMAN.IP -> MUST still issue HCRST!
  memset (&M, 0, sizeof (M));
  M.CapLen   = 0x20u;
  M.RtsOff   = 0x440u;
  M.UsbCmd   = 0u;
  M.UsbSts   = APPLE_XHCI_USBSTS_HCH | APPLE_XHCI_USBSTS_EINT;
  M.DcbaapLo = 0x12340000u;
  M.DcbaapHi = 0x00000100u;
  M.Iman     = APPLE_XHCI_IMAN_IP;

  assert (AppleXhciQuiesceController (&kOps, &M, 0x11800u) == APPLE_XHCI_QUIESCE_OK);
  assert (M.SawHcrstWrite);
  assert (M.DcbaapLo == 0u && M.DcbaapHi == 0u);
  assert ((M.UsbSts & APPLE_XHCI_USBSTS_EINT) == 0u);
  assert (M.Iman == 0u);
  assert (!M.TouchedDwc3Core);

  // Case 3: Halt timeout still escalates to HCRST and succeeds if HCRST completes
  memset (&M, 0, sizeof (M));
  M.CapLen    = 0x20u;
  M.RtsOff    = 0x440u;
  M.UsbCmd    = APPLE_XHCI_USBCMD_RUN;
  M.UsbSts    = APPLE_XHCI_USBSTS_HSE;
  M.DcbaapLo  = 0xABCD0000u;
  M.NeverHalt = true;

  assert (AppleXhciQuiesceController (&kOps, &M, 0x11800u) == APPLE_XHCI_QUIESCE_OK);
  assert (M.SawHcrstWrite);
  assert (M.DcbaapLo == 0u);
  assert ((M.UsbSts & APPLE_XHCI_USBSTS_HSE) == 0u);

  // Case 4: HCRST hangs -> returns TIMEOUT cleanly (bounded, never hangs!) and still masks IMAN
  memset (&M, 0, sizeof (M));
  M.CapLen           = 0x20u;
  M.RtsOff           = 0x440u;
  M.UsbCmd           = APPLE_XHCI_USBCMD_RUN;
  M.Iman             = APPLE_XHCI_IMAN_IE | APPLE_XHCI_IMAN_IP;
  M.NeverFinishReset = true;

  assert (AppleXhciQuiesceController (&kOps, &M, 0x11800u) == APPLE_XHCI_QUIESCE_ERR_TIMEOUT);
  assert (M.Iman == 0u);
  assert (!M.TouchedDwc3Core);
}

int
main (
  void
  )
{
  TestValidationAndNoop ();
  TestActiveAndStaleDcbaapQuiesce ();
  printf ("apple_usb_boot_test: ALL PASS\n");
  return 0;
}
