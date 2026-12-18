// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// J804 windows profile, D4 (J804_WINDOWS_USB builds only): usb-drd3, the
// right-side USB-C port, as a generic xHCI controller (\_SB.XHC2) for Windows'
// usbxhci (the carrier's D4 design).
//
// Installed by J804XhciAcpiDxe only when the launcher's /chosen/aura,windows-usb-v1
// handshake includes J804_USB_PORT_DRD3 (bit 3). Without it Windows sees no XHC2
// and never touches the usb-drd3 xHCI window.
//
#include <J804Windows.h>

DefinitionBlock ("", "SSDT", 2, "AURORA", "J804XHC3", 1)
{
    Scope (\_SB)
    {
        Device (XHC2)
        {
            Name (_HID, "PNP0D10")
            Name (_UID, 2)
            Name (_CCA, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate ()
            {
                QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed,
                    NonCacheable, ReadWrite, 0,
                    J804_XHC2_BASE, 0x412437FFF, 0, J804_XHC_SIZE)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) {J804_GSIV_XHC2}
            })
        }
    }
}
