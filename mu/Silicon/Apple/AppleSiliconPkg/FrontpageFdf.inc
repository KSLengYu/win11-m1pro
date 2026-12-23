# Continuation of [FV.FvMain]
  INF AppleSiliconPkg/Override/PcBdsPkg/MsBootPolicy/MsBootPolicy.inf
  INF MdeModulePkg/Universal/BootManagerPolicyDxe/BootManagerPolicyDxe.inf

  INF AppleSiliconPkg/Application/AuroraBios/AuroraBios.inf
  INF AppleSiliconPkg/Application/AuroraCsm/AuroraCsm.inf

  # Native ARM64 UEFI USB-Ethernet + IPv4 Real PXE Stack
  INF MdeModulePkg/Bus/Usb/UsbNetwork/NetworkCommon/NetworkCommon.inf
  INF MdeModulePkg/Bus/Usb/UsbNetwork/UsbCdcEcm/UsbCdcEcm.inf
  INF MdeModulePkg/Bus/Usb/UsbNetwork/UsbCdcNcm/UsbCdcNcm.inf
  INF MdeModulePkg/Bus/Usb/UsbNetwork/UsbRndis/UsbRndis.inf
  INF NetworkPkg/DpcDxe/DpcDxe.inf
  INF NetworkPkg/SnpDxe/SnpDxe.inf
  INF NetworkPkg/MnpDxe/MnpDxe.inf
  INF NetworkPkg/ArpDxe/ArpDxe.inf
  INF NetworkPkg/Ip4Dxe/Ip4Dxe.inf
  INF NetworkPkg/Udp4Dxe/Udp4Dxe.inf
  INF NetworkPkg/Dhcp4Dxe/Dhcp4Dxe.inf
  INF NetworkPkg/Mtftp4Dxe/Mtftp4Dxe.inf
  INF NetworkPkg/UefiPxeBcDxe/UefiPxeBcDxe.inf

  FILE FREEFORM = PCD(gOemPkgTokenSpaceGuid.PcdLogoFile) {
    SECTION RAW = AppleSiliconPkg/Include/Resources/BootLogo.bmp
    SECTION UI = "Logo"
  }
