# Apple Broadcom wireless protocol baseline

This directory records the hardware-facing ABI used by Apple's BCM4387 and
BCM4388-class PCIe devices. It intentionally contains no Apple firmware.

BCM4387 uses Wi-Fi `14e4:4433` and Bluetooth `14e4:5f71`. BCM4388 uses Wi-Fi
`14e4:4434` and Bluetooth `14e4:5f72`. The Asahi J414s device tree explicitly
selects `4434`/`5f72`, so those are the primary M2 Pro hardware-validation IDs.
Wi-Fi firmware uses the Broadcom PCIe msgbuf protocol; Bluetooth uses
Broadcom's converged-IPC context and HCI/ACL/SCO rings.

Protocol facts were independently expressed from Asahi Linux commit
`d30d4d31a58b1b8bffbfe343d434445127cd5216` (`bits/080-wifi`):

- `drivers/net/wireless/broadcom/brcm80211/brcmfmac/{pcie,msgbuf,commonring}.*`
  (ISC)
- `drivers/bluetooth/hci_bcm4377.c` (MIT or GPL-2.0-only)
- `arch/arm64/boot/dts/apple/t6020-j414s.dts` and included platform DTS files

`AppleBcm*Core` code is portable C with no Linux or Windows dependency. Host
tests are the executable protocol contract used by both the Windows drivers
and the QEMU device model. Hardware packages must accept user-extracted
firmware, NVRAM, CLM, PTB, and calibration blobs and record their hashes; this
repository does not redistribute those proprietary blobs.
