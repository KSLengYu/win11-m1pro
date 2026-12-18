# Copyright (c) 2026 Aurora Silicon

[PcdsFixedAtBuild.common]
  gAppleSiliconPkgTokenSpaceGuid.PcdConsoleScaleDivisor|0
  gAppleSiliconPkgTokenSpaceGuid.PcdSmbiosSystemFamily|"Mac Pro"
  #will be changed later on, default values
  gAppleSiliconPkgTokenSpaceGuid.PcdFrameBufferWidth|1920
  gAppleSiliconPkgTokenSpaceGuid.PcdFrameBufferHeight|1080
  gAppleSiliconPkgTokenSpaceGuid.PcdFrameBufferPixelBpp|30


[PcdsPatchableInModule.common]



[PcdsDynamicDefault.common]
  #screen resolution settings
  gEfiMdeModulePkgTokenSpaceGuid.PcdVideoHorizontalResolution|0
gEfiMdeModulePkgTokenSpaceGuid.PcdVideoVerticalResolution|0
gEfiMdeModulePkgTokenSpaceGuid.PcdSetupVideoHorizontalResolution|0
gEfiMdeModulePkgTokenSpaceGuid.PcdSetupVideoVerticalResolution|0
gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutRow|0
gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutColumn|0
gEfiMdeModulePkgTokenSpaceGuid.PcdConOutRow|0
gEfiMdeModulePkgTokenSpaceGuid.PcdConOutColumn|0
[Components.common]
  MacProFamilyPkg/AcpiTables/DeviceFamilyAcpiTables.inf