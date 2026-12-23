/** @file
  Portable xHCI ExitBootServices quiesce core for AppleUsbTypeCBringupDxe.

  When UEFI XhciDxe runs prior to ExitBootServices, its DCBAA, Command Ring,
  Event Ring, and Scratchpads live in EfiBootServicesData (reclaimed by the OS)
  and XhcExitBootService() halts without issuing USBCMD.HCRST or clearing
  pending interrupter/status bits.

  This core performs a clean, bounded xHCI halt + USBCMD.HCRST + IMAN/USBSTS
  clear before OS handoff while leaving Synopsys DWC3 global/link/CIO/PHY/PIPE
  registers (>= 0xC000) untouched for Windows USBXHCI.sys and AuraTypeC.

  Dual-compiled for AArch64 UEFI and standalone host tests (ASan/UBSan).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef APPLE_XHCI_QUIESCE_CORE_H_
#define APPLE_XHCI_QUIESCE_CORE_H_

#ifdef APPLE_USB_BOOT_HOST_TEST
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#else
#include <Base.h>
typedef UINT8   uint8_t;
typedef UINT16  uint16_t;
typedef UINT32  uint32_t;
typedef UINT64  uint64_t;
typedef UINTN   size_t;
typedef BOOLEAN bool;
#ifndef true
#define true  TRUE
#endif
#ifndef false
#define false FALSE
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Standard xHCI capability / operational / runtime register offsets & bits.
#define APPLE_XHCI_CAP_CAPLENGTH_OFF    0x00u
#define APPLE_XHCI_CAP_RTSOFF_OFF       0x18u
#define APPLE_XHCI_CAP_RTSOFF_MASK      0xFFFFFFE0u

#define APPLE_XHCI_OP_USBCMD_OFF        0x00u
#define APPLE_XHCI_OP_USBSTS_OFF        0x04u
#define APPLE_XHCI_OP_DCBAAP_LO_OFF     0x30u
#define APPLE_XHCI_OP_DCBAAP_HI_OFF     0x34u

#define APPLE_XHCI_USBCMD_RUN           (1u << 0)
#define APPLE_XHCI_USBCMD_HCRST         (1u << 1)
#define APPLE_XHCI_USBCMD_INTE          (1u << 2)

#define APPLE_XHCI_USBSTS_HCH           (1u << 0)
#define APPLE_XHCI_USBSTS_HSE           (1u << 2)
#define APPLE_XHCI_USBSTS_EINT          (1u << 3)
#define APPLE_XHCI_USBSTS_PCD           (1u << 4)
#define APPLE_XHCI_USBSTS_CNR           (1u << 11)
#define APPLE_XHCI_USBSTS_RW1C_MASK     (APPLE_XHCI_USBSTS_HSE | APPLE_XHCI_USBSTS_EINT | APPLE_XHCI_USBSTS_PCD)

#define APPLE_XHCI_RT_IMAN0_OFF         0x20u
#define APPLE_XHCI_IMAN_IP              (1u << 0)
#define APPLE_XHCI_IMAN_IE              (1u << 1)

#define APPLE_XHCI_MIN_CAPLENGTH        0x20u
#define APPLE_XHCI_MAX_CAPLENGTH        0x100u

typedef enum {
  APPLE_XHCI_QUIESCE_OK          = 0,
  APPLE_XHCI_QUIESCE_NOOP        = 1, // xHC was never started by UEFI
  APPLE_XHCI_QUIESCE_ERR_INVALID = -1,
  APPLE_XHCI_QUIESCE_ERR_TIMEOUT = -2
} APPLE_XHCI_QUIESCE_STATUS;

typedef struct {
  uint32_t (*Read32)(void *Ctx, uint32_t Offset);
  void     (*Write32)(void *Ctx, uint32_t Offset, uint32_t Value);
  void     (*StallUs)(void *Ctx, uint32_t Microseconds);
} APPLE_XHCI_MMIO_OPS;

APPLE_XHCI_QUIESCE_STATUS
AppleXhciQuiesceController (
  const APPLE_XHCI_MMIO_OPS  *Ops,
  void                       *Ctx,
  uint64_t                   RegSize
  );

#ifdef __cplusplus
}
#endif

#endif // APPLE_XHCI_QUIESCE_CORE_H_
