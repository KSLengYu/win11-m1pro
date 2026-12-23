/** @file
  Comprehensive host unit tests (ASan/UBSan) for Aurora Silicon UEFI Setup:
  - Config CRC32 & validation
  - Gigabyte Easy Mode & Advanced Mode layout, mouse/keyboard interaction, live KBL action
  - DockChannel framing, MTP ACK padding quirk, HIDF firmware patching
  - Apple HID Keyboard usage translation + repeat + MultiTouch 0x75 delta & tap-to-click
  - FPWM keyboard backlight cycle calculation
  - Read-only NTFS reader over 4096-byte NVMe sectors (USA fixups, INDX, non-resident runs)
  - Optional PPM screenshot export for visual verification

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "../AuroraBiosConfig.h"
#include "../AuroraMtpInput.h"
#include "../AuroraNtfsReader.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void
WrLe16 (UINT8 *P, UINT16 V)
{
  P[0] = (UINT8)V;
  P[1] = (UINT8)(V >> 8);
}

static void
WrLe32 (UINT8 *P, UINT32 V)
{
  P[0] = (UINT8)V;
  P[1] = (UINT8)(V >> 8);
  P[2] = (UINT8)(V >> 16);
  P[3] = (UINT8)(V >> 24);
}

static void
WrLe64 (UINT8 *P, UINT64 V)
{
  WrLe32 (P, (UINT32)V);
  WrLe32 (P + 4, (UINT32)(V >> 32));
}

static void
SavePpm (
  const char    *PreviewDir,
  const char    *Name,
  const UINT32  *Fb,
  INT32         W,
  INT32         H
  )
{
  char  Path[512];
  FILE  *F;
  int   I;

  if (PreviewDir == NULL) {
    return;
  }
  snprintf (Path, sizeof (Path), "%s/%s", PreviewDir, Name);
  F = fopen (Path, "wb");
  if (F == NULL) {
    return;
  }
  fprintf (F, "P6\n%d %d\n255\n", W, H);
  for (I = 0; I < W * H; I++) {
    UINT8  Rgb[3] = {
      (UINT8)((Fb[I] >> 16) & 0xFFu),
      (UINT8)((Fb[I] >> 8) & 0xFFu),
      (UINT8)(Fb[I] & 0xFFu)
    };
    fwrite (Rgb, 1, 3, F);
  }
  fclose (F);
}

static void
AssertNoControlOverlap (
  const AURORA_BIOS_STATE  *S
  )
{
  INT32  I;
  INT32  J;

  for (I = 0; I < S->ControlCount; I++) {
    const AURORA_UI_RECT  *A = &S->Controls[I];
    assert (A->W > 0 && A->H > 0);
    assert (A->X >= 0 && A->Y >= 0);
    assert (A->X + A->W <= S->Width && A->Y + A->H <= S->Height);
    for (J = I + 1; J < S->ControlCount; J++) {
      const AURORA_UI_RECT  *B = &S->Controls[J];
      BOOLEAN               OverlapX = (A->X < B->X + B->W) && (B->X < A->X + A->W);
      BOOLEAN               OverlapY = (A->Y < B->Y + B->H) && (B->Y < A->Y + A->H);
      assert (!(OverlapX && OverlapY));
    }
  }
}

static void
TestConfigAndUi (
  const char  *PreviewDir
  )
{
  AURORA_BIOS_STATE  S;
  UINT32             *Fb;
  AURORA_BIOS_CONFIG Cfg;

  AuroraBiosConfigSetDefaults (&Cfg);
  assert (Cfg.Version == AURORA_BIOS_CONFIG_VERSION);
  assert (AuroraBiosConfigValidate (&Cfg));
  assert (Cfg.CsmFullHeightScale == 1u);
  // Verify v8 -> v9 in-place migration defaults CsmFullHeightScale=1 (ON)
  {
    AURORA_BIOS_CONFIG  V8 = Cfg;
    UINT32              V8Crc;
    UINT8               *Raw;
    V8.Version            = AURORA_BIOS_CONFIG_V8_VERSION;
    V8.CsmFullHeightScale = 0u;
    V8Crc                 = AuroraBiosCrc32 (&V8, AURORA_BIOS_CONFIG_V8_CRC_OFFSET);
    Raw                   = (UINT8 *)&V8 + AURORA_BIOS_CONFIG_V8_CRC_OFFSET;
    Raw[0] = (UINT8)(V8Crc & 0xFFu);
    Raw[1] = (UINT8)((V8Crc >> 8) & 0xFFu);
    Raw[2] = (UINT8)((V8Crc >> 16) & 0xFFu);
    Raw[3] = (UINT8)((V8Crc >> 24) & 0xFFu);
    assert (AuroraBiosConfigMigrateV8InPlace (&V8, AURORA_BIOS_CONFIG_V8_SIZE, AuroraBiosCrc32));
    assert (V8.Version == AURORA_BIOS_CONFIG_VERSION);
    assert (V8.CsmFullHeightScale == 1u);
    assert (AuroraBiosConfigValidate (&V8));
  }
  assert (Cfg.UiTheme == AURORA_THEME_AURORA);
  assert (Cfg.PcieResizableBar == 1u);
  assert (Cfg.TbtIommuMode == AURORA_TBT_IOMMU_IDENTITY);
  assert (Cfg.KbdBacklightLevel == 3u);
  assert (Cfg.VirtualizationEnable == 1u);
  assert (Cfg.CsmEnable == 0u);
  assert (Cfg.CsmBootDeviceOrder == AURORA_CSM_BOOT_AUTO);
  assert (Cfg.CsmNicEnable == 1u);
  assert (Cfg.CsmPxeEnable == 1u);
  assert (Cfg.CsmAudioEnable == 1u);
  assert (Cfg.CsmUsbEnable == 1u);
  assert (Cfg.ArmBootDeviceOrder == AURORA_ARM_BOOT_UEFI_ORDER);
  assert (Cfg.ArmPreferredBootPath[0] == '\0');
  assert (Cfg.ArmPreferredBootLabel[0] == '\0');
  assert (AuroraBiosKblLevelToPwm (Cfg.KbdBacklightLevel) == 192u);

  // CRC32 tamper detection across v6 fields
  Cfg.FastBoot ^= 1u;
  assert (!AuroraBiosConfigValidate (&Cfg));
  AuroraBiosConfigFinalize (&Cfg);
  assert (AuroraBiosConfigValidate (&Cfg));
  Cfg.VirtualizationEnable = 0u;
  assert (!AuroraBiosConfigValidate (&Cfg));
  AuroraBiosConfigFinalize (&Cfg);
  assert (AuroraBiosConfigValidate (&Cfg));

  Cfg.ArmBootDeviceOrder = AURORA_ARM_BOOT_USB_FIRST;
  assert (!AuroraBiosConfigValidate (&Cfg));
  AuroraBiosConfigFinalize (&Cfg);
  assert (AuroraBiosConfigValidate (&Cfg));

  strcpy (Cfg.ArmPreferredBootPath, "\\EFI\\ubuntu\\grubaa64.efi");
  strcpy (Cfg.ArmPreferredBootLabel, "Ubuntu Linux (ARM64)");
  assert (!AuroraBiosConfigValidate (&Cfg));
  AuroraBiosConfigFinalize (&Cfg);
  assert (AuroraBiosConfigValidate (&Cfg));

  Cfg.CsmBootDeviceOrder = AURORA_CSM_BOOT_PXE;
  Cfg.CsmNicEnable       = 0u;
  Cfg.CsmPxeEnable       = 0u;
  Cfg.CsmAudioEnable     = 0u;
  Cfg.CsmUsbEnable       = 0u;
  assert (!AuroraBiosConfigValidate (&Cfg));
  AuroraBiosConfigFinalize (&Cfg);
  assert (AuroraBiosConfigValidate (&Cfg));

  // Out-of-range v6 enum rejection even after CRC32 finalize
  Cfg.ArmBootDeviceOrder = 4u;
  AuroraBiosConfigFinalize (&Cfg);
  assert (!AuroraBiosConfigValidate (&Cfg));
  Cfg.ArmBootDeviceOrder = AURORA_ARM_BOOT_UEFI_ORDER;
  Cfg.CsmBootDeviceOrder = 5u;
  AuroraBiosConfigFinalize (&Cfg);
  assert (!AuroraBiosConfigValidate (&Cfg));
  Cfg.CsmBootDeviceOrder = AURORA_CSM_BOOT_AUTO;
  Cfg.CsmPxeEnable = 2u;
  AuroraBiosConfigFinalize (&Cfg);
  assert (!AuroraBiosConfigValidate (&Cfg));
  Cfg.CsmPxeEnable = 1u;
  Cfg.UiTheme = AURORA_THEME_ORANGE;
  assert (!AuroraBiosConfigValidate (&Cfg));
  AuroraBiosConfigFinalize (&Cfg);
  assert (AuroraBiosConfigValidate (&Cfg));
  Cfg.UiTheme = AURORA_THEME_COUNT;
  AuroraBiosConfigFinalize (&Cfg);
  assert (!AuroraBiosConfigValidate (&Cfg));
  Cfg.UiTheme = AURORA_THEME_AURORA;
  Cfg.PcieResizableBar = 0u;
  assert (!AuroraBiosConfigValidate (&Cfg));
  AuroraBiosConfigFinalize (&Cfg);
  assert (AuroraBiosConfigValidate (&Cfg));
  Cfg.PcieResizableBar = 2u;
  AuroraBiosConfigFinalize (&Cfg);
  assert (!AuroraBiosConfigValidate (&Cfg));
  Cfg.PcieResizableBar = 1u;
  Cfg.TbtIommuMode = AURORA_TBT_IOMMU_STRICT;
  assert (!AuroraBiosConfigValidate (&Cfg));
  AuroraBiosConfigFinalize (&Cfg);
  assert (AuroraBiosConfigValidate (&Cfg));
  Cfg.TbtIommuMode = AURORA_TBT_IOMMU_COUNT;
  AuroraBiosConfigFinalize (&Cfg);
  assert (!AuroraBiosConfigValidate (&Cfg));
  Cfg.TbtIommuMode = AURORA_TBT_IOMMU_IDENTITY;
  AuroraBiosConfigFinalize (&Cfg);
  assert (AuroraBiosConfigValidate (&Cfg));

  AuroraBiosStateInit (&S, 2560, 1664);
  assert (S.Width == 1280 && S.Height == 800 && S.UiScale == 2 && S.TopInsetPx == 64);
  assert (S.Mode == AURORA_MODE_EASY);

  S.Info.CpuCores       = 10u;
  S.Info.TotalRamMiB    = 16384ULL;
  S.Info.GpuPoolActive  = TRUE;
  S.Info.PrimaryDiskGiB = 512ULL;
  S.Info.EspWritable    = TRUE;
  S.Info.MtpActive      = TRUE;
  S.Info.MtpKbReady     = TRUE;
  S.Info.MtpTpReady     = TRUE;
  S.Info.MtpFwLoaded    = TRUE;
  S.Info.KblActive      = TRUE;
  S.Info.VirtSupported     = TRUE;
  S.Info.VirtArmed         = TRUE;
  S.Info.CsmTsoSupported   = TRUE;
  S.Info.CsmTsoActive      = TRUE;
  S.Info.CsmHwMmuSupported = TRUE;
  S.Info.CsmMaxVcpus       = 4u;
  S.Info.TbtPortCount      = 2u;
  S.Info.TbtMmio64MiB      = 8192ULL;
  S.Info.MtpPacketsRx      = 184u;
  S.Info.MtpKbReports      = 12u;
  S.Info.MtpTpReports      = 148u;
  S.Info.UptimeSec         = 42u;
  strcpy (S.Info.MtpFwSource, "NTFS");

  S.CsmIsoCount = 3u;
  strcpy (S.CsmIsoList[0], "win7.iso");
  strcpy (S.CsmIsoList[1], "winxp-x64.iso");
  strcpy (S.CsmIsoList[2], "USB-Drive");

  S.BootEntryCount = 5u;
  strcpy (S.BootEntries[0].Description, "Windows Boot Manager (ARM64)");
  strcpy (S.BootEntries[0].LoaderPath, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
  S.BootEntries[0].OptionNumber = 1u;
  S.BootEntries[0].MediaKind    = AURORA_MEDIA_NVME;
  S.BootEntries[0].IsRemovable  = FALSE;
  S.BootEntries[0].HostSlot     = 0u;

  strcpy (S.BootEntries[1].Description, "Ubuntu Linux USB (ARM64)");
  strcpy (S.BootEntries[1].LoaderPath, "\\EFI\\ubuntu\\grubaa64.efi");
  S.BootEntries[1].OptionNumber = AURORA_BOOT_OPT_DYNAMIC;
  S.BootEntries[1].MediaKind    = AURORA_MEDIA_USB;
  S.BootEntries[1].IsRemovable  = TRUE;
  S.BootEntries[1].HostSlot     = 1u;

  strcpy (S.BootEntries[2].Description, "ARM64 Network Boot (PXE)");
  S.BootEntries[2].OptionNumber = AURORA_BOOT_OPT_DYNAMIC;
  S.BootEntries[2].MediaKind    = AURORA_MEDIA_PXE;
  S.BootEntries[2].IsRemovable  = FALSE;
  S.BootEntries[2].HostSlot     = 2u;

  strcpy (S.BootEntries[3].Description, "UEFI Internal Shell");
  S.BootEntries[3].OptionNumber = 2u;
  S.BootEntries[3].MediaKind    = AURORA_MEDIA_SHELL;
  S.BootEntries[3].IsShell      = TRUE;
  S.BootEntries[3].HostSlot     = 3u;

  strcpy (S.BootEntries[4].Description, "Fedora Linux (ARM64)");
  strcpy (S.BootEntries[4].LoaderPath, "\\EFI\\fedora\\grubaa64.efi");
  S.BootEntries[4].OptionNumber = AURORA_BOOT_OPT_DYNAMIC;
  S.BootEntries[4].MediaKind    = AURORA_MEDIA_NVME;
  S.BootEntries[4].IsRemovable  = FALSE;
  S.BootEntries[4].HostSlot     = 4u;

  AuroraBiosBuildLayout (&S);
  assert (S.ControlCount >= 18);
  AssertNoControlOverlap (&S);

  Fb = (UINT32 *)calloc ((size_t)S.Width * (size_t)S.Height, sizeof (UINT32));
  assert (Fb != NULL);

  // Render Easy Mode in default Aurora theme + verify live toggle to Classic Orange
  assert (S.Config.UiTheme == AURORA_THEME_AURORA);
  assert (AuroraBiosGetThemeAccentHi (&S) == 0x008AA4FFu);
  AuroraBiosRender (&S, Fb);
  assert (Fb[100 * S.Width + 500] == 0x0003050Bu);  // Aurora midnight canvas
  assert (Fb[51 * S.Width + (S.Width * 3) / 4] != 0x00FF8E3Cu);  // Cobalt-side streak, not orange
  AuroraBiosDrawCursorThemed (Fb, S.Width, S.Height, 620, 410, AuroraBiosGetThemeAccentHi (&S));
  SavePpm (PreviewDir, "easy_mode_aurora.ppm", Fb, S.Width, S.Height);

  // Toggle BIOS Theme in Easy Mode (6th left-column dropdown: index 8 + 5 = 13) -> Classic Orange
  S.FocusedCtrlIdx = 13;
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.UiTheme == AURORA_THEME_ORANGE);
  assert (AuroraBiosGetThemeAccentHi (&S) == 0x00FF8533u);
  assert (AuroraBiosCountModified (&S) == 1u);
  AuroraBiosRender (&S, Fb);
  assert (Fb[100 * S.Width + 500] == 0x00000000u);  // Classic pure black canvas
  assert (Fb[51 * S.Width + (S.Width * 3) / 4] == 0x00FF8E3Cu);  // Classic molten orange streak
  AuroraBiosDrawCursorThemed (Fb, S.Width, S.Height, 620, 410, AuroraBiosGetThemeAccentHi (&S));
  SavePpm (PreviewDir, "easy_mode_orange.ppm", Fb, S.Width, S.Height);

  // Switch back to Aurora theme via Left key
  AuroraBiosHandleKey (&S, AURORA_KEY_LEFT);
  assert (S.Config.UiTheme == AURORA_THEME_AURORA);
  assert (AuroraBiosCountModified (&S) == 0u);

  // Verify zero control overlap at compact 1280x720 (1x scale) across Easy, Settings, Security & SysInfo tabs
  {
    AURORA_BIOS_STATE  S720;
    AuroraBiosStateInit (&S720, 1280, 720);
    S720.BootEntryCount = 4u;
    AuroraBiosBuildLayout (&S720);
    AssertNoControlOverlap (&S720);
    S720.Mode      = AURORA_MODE_ADVANCED;
    S720.ActiveTab = AURORA_TAB_SETTINGS;
    AuroraBiosBuildLayout (&S720);
    AssertNoControlOverlap (&S720);
    S720.ActiveTab = AURORA_TAB_SECURITY;
    AuroraBiosBuildLayout (&S720);
    AssertNoControlOverlap (&S720);
    S720.ActiveTab = AURORA_TAB_SYSINFO;
    AuroraBiosBuildLayout (&S720);
    AssertNoControlOverlap (&S720);
  }

  // Test switching to Advanced Mode via F2 key
  AuroraBiosHandleKey (&S, AURORA_KEY_F2);
  assert (S.Mode == AURORA_MODE_ADVANCED);
  assert (S.ActiveTab == AURORA_TAB_TWEAKER);
  AssertNoControlOverlap (&S);

  // Navigate to Keyboard Backlight row (4th setting in Tweaker: index 14 + 3 = 17) and press Right
  S.FocusedCtrlIdx = 17;
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.KbdBacklightLevel == 4u);
  assert (S.PendingAction == AURORA_ACTION_SET_KBD_BACKLIGHT);
  assert (S.PendingActionArg == 255u);
  S.PendingAction = AURORA_ACTION_NONE;

  // Toggle CPU Virtualization row (8th setting in Tweaker: index 14 + 7 = 21)
  S.FocusedCtrlIdx = 21;
  assert (S.Config.VirtualizationEnable == 1u);
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.VirtualizationEnable == 0u);
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.VirtualizationEnable == 1u);

  // Toggle BIOS Theme row in Advanced -> Tweaker (9th setting: index 14 + 8 = 22)
  S.FocusedCtrlIdx = 22;
  assert (S.Config.UiTheme == AURORA_THEME_AURORA);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.UiTheme == AURORA_THEME_ORANGE);
  AuroraBiosRender (&S, Fb);
  SavePpm (PreviewDir, "advanced_mode_orange.ppm", Fb, S.Width, S.Height);
  AuroraBiosHandleKey (&S, AURORA_KEY_LEFT);
  assert (S.Config.UiTheme == AURORA_THEME_AURORA);

  // Exercise Advanced -> Settings tab (Thunderbolt IOMMU, PCIe ReBAR, CSM Guest Peripherals)
  S.ActiveTab = AURORA_TAB_SETTINGS;
  AuroraBiosBuildLayout (&S);
  AssertNoControlOverlap (&S);
  // Rows 5..6 = Thunderbolt IOMMU (19), PCIe Resizable BAR (20)
  assert (S.Config.TbtIommuMode == AURORA_TBT_IOMMU_IDENTITY);
  S.FocusedCtrlIdx = 19;
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.TbtIommuMode == AURORA_TBT_IOMMU_STRICT);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.TbtIommuMode == AURORA_TBT_IOMMU_BYPASS);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.TbtIommuMode == AURORA_TBT_IOMMU_DISABLED);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.TbtIommuMode == AURORA_TBT_IOMMU_IDENTITY);
  assert (S.Config.PcieResizableBar == 1u);
  S.FocusedCtrlIdx = 20;
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.PcieResizableBar == 0u);
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.PcieResizableBar == 1u);
  // Rows 7..10 = Intel e1000 NIC (21), CSM PXE (22), Audio (23), USB (24)
  S.FocusedCtrlIdx = 21; AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmNicEnable == 0u);
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmNicEnable == 1u);
  S.FocusedCtrlIdx = 22; AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmPxeEnable == 0u);
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmPxeEnable == 1u);
  S.FocusedCtrlIdx = 23; AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmAudioEnable == 0u);
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmAudioEnable == 1u);
  S.FocusedCtrlIdx = 24; AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmUsbEnable == 0u);
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmUsbEnable == 1u);
  // Row 11 = CSM Full-Height Scale (index 14 + 11 = 25), default ON (1) and toggleable OFF/ON
  assert (S.Config.CsmFullHeightScale == 1u);
  S.FocusedCtrlIdx = 25;
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmFullHeightScale == 0u);
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmFullHeightScale == 1u);
  S.FocusedCtrlIdx = 19;
  AuroraBiosRender (&S, Fb);
  SavePpm (PreviewDir, "settings_tab.ppm", Fb, S.Width, S.Height);

  // Exercise Advanced -> Security tab (UEFI Secure Boot + Apple SEP Measured Boot)
  S.ActiveTab              = AURORA_TAB_SECURITY;
  S.Info.AuraSecBootPresent = TRUE;
  S.Info.AuraPolicy         = 1u;
  S.Info.AuraState          = 1u;
  S.Info.AuraFlavour        = 2u;
  S.Info.SepCsrPresent      = TRUE;
  S.Info.SepCsrLocked       = FALSE;
  S.Info.SepEventCount      = 7u;
  S.Info.PkCount            = 0u;
  S.Info.KekCount           = 2u;
  S.Info.DbCount            = 5u;
  S.Info.DbxCount           = 0u;
  strcpy (S.Info.SepDigestPrefix, "A1B2C3D4E5F60718");
  AuroraBiosBuildLayout (&S);
  AssertNoControlOverlap (&S);
  // Row 0 = Secure Boot Mode (index 14): Disabled -> Audit -> Enforce -> Disabled
  S.FocusedCtrlIdx = 14;
  assert (S.Info.SecureBootMode == AURORA_SECBOOT_MODE_DISABLED);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Info.SecureBootMode == AURORA_SECBOOT_MODE_AUDIT);
  assert (S.PendingAction == AURORA_ACTION_SECBOOT_SET_MODE);
  assert (S.PendingActionArg == AURORA_SECBOOT_MODE_AUDIT);
  S.PendingAction = AURORA_ACTION_NONE;
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Info.SecureBootMode == AURORA_SECBOOT_MODE_ENFORCE);
  assert (S.PendingAction == AURORA_ACTION_SECBOOT_SET_MODE);
  assert (S.PendingActionArg == AURORA_SECBOOT_MODE_ENFORCE);
  S.PendingAction = AURORA_ACTION_NONE;
  AuroraBiosHandleKey (&S, AURORA_KEY_LEFT);
  assert (S.Info.SecureBootMode == AURORA_SECBOOT_MODE_AUDIT);
  S.PendingAction = AURORA_ACTION_NONE;
  // Row 1 = Key Store Profile (index 15): MS + 3rd Party <-> MS Only
  S.FocusedCtrlIdx = 15;
  assert (S.Info.KeyProfile == AURORA_SECBOOT_PROFILE_MS_AND_3P);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Info.KeyProfile == AURORA_SECBOOT_PROFILE_MS_ONLY);
  assert (S.PendingAction == AURORA_ACTION_SECBOOT_SET_PROFILE);
  assert (S.PendingActionArg == AURORA_SECBOOT_PROFILE_MS_ONLY);
  S.PendingAction = AURORA_ACTION_NONE;
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Info.KeyProfile == AURORA_SECBOOT_PROFILE_MS_AND_3P);
  S.PendingAction = AURORA_ACTION_NONE;
  // Buttons: Enroll Defaults (16) and Clear All Keys (17)
  S.FocusedCtrlIdx = 16;
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.PendingAction == AURORA_ACTION_SECBOOT_ENROLL_DEFAULTS);
  S.PendingAction = AURORA_ACTION_NONE;
  S.FocusedCtrlIdx = 17;
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.PendingAction == AURORA_ACTION_SECBOOT_CLEAR_ALL_KEYS);
  S.PendingAction = AURORA_ACTION_NONE;
  S.FocusedCtrlIdx = 14;
  AuroraBiosRender (&S, Fb);
  SavePpm (PreviewDir, "security_tab.ppm", Fb, S.Width, S.Height);

  // Exercise Advanced -> Boot tab v6 controls (ARM64 Boot Order, CSM Boot Order, HW MMU, vCPUs, RAM, ISO/USB)
  S.ActiveTab = AURORA_TAB_BOOT;
  AuroraBiosBuildLayout (&S);
  AssertNoControlOverlap (&S);
  assert (S.Config.CsmHwMmuEnable == 1u);
  assert (S.Config.CsmVcpuCount == 0u);
  assert (S.Config.ArmBootDeviceOrder == AURORA_ARM_BOOT_UEFI_ORDER);
  assert (S.Config.CsmBootDeviceOrder == AURORA_CSM_BOOT_AUTO);
  // Row 1 = ARM64 Boot Order (index 14 + 1 = 15)
  S.FocusedCtrlIdx = 15; AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.ArmBootDeviceOrder == AURORA_ARM_BOOT_NVME_FIRST);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.ArmBootDeviceOrder == AURORA_ARM_BOOT_USB_FIRST);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.ArmBootDeviceOrder == AURORA_ARM_BOOT_PXE);
  AuroraBiosHandleKey (&S, AURORA_KEY_LEFT);
  assert (S.Config.ArmBootDeviceOrder == AURORA_ARM_BOOT_USB_FIRST);
  // Row 4 = CSM Boot Order (index 14 + 4 = 18)
  S.FocusedCtrlIdx = 18; AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.CsmBootDeviceOrder == AURORA_CSM_BOOT_ISO_FIRST);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.CsmBootDeviceOrder == AURORA_CSM_BOOT_USB_FIRST);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.CsmBootDeviceOrder == AURORA_CSM_BOOT_HDD_FIRST);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.CsmBootDeviceOrder == AURORA_CSM_BOOT_PXE);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.CsmBootDeviceOrder == AURORA_CSM_BOOT_AUTO);
  // Row 7 = CSM HW MMU (21), Row 8 = vCPUs (22), Row 9 = RAM (23), Row 10 = ISO/Media (24)
  S.FocusedCtrlIdx = 21; AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmHwMmuEnable == 0u);
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmHwMmuEnable == 1u);
  S.FocusedCtrlIdx = 22; AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.CsmVcpuCount == 1u);
  S.FocusedCtrlIdx = 23; AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.CsmRamMiB == 3072u);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.CsmRamMiB == 4096u);
  S.FocusedCtrlIdx = 24; AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (strcmp (S.Config.CsmIsoName, "win7.iso") == 0);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (strcmp (S.Config.CsmIsoName, "winxp-x64.iso") == 0);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (strcmp (S.Config.CsmIsoName, "USB-Drive") == 0);
  AuroraBiosHandleKey (&S, AURORA_KEY_LEFT);
  AuroraBiosHandleKey (&S, AURORA_KEY_LEFT);
  assert (strcmp (S.Config.CsmIsoName, "win7.iso") == 0);

  // Test moving [USB] Ubuntu Linux USB (ARM64) up to Boot #1 -> updates ArmPreferredBootPath/Label!
  S.SelectedBootIdx = 1u;
  // Find Move Up button (CTRL_BTN_BOOT_UP = index 14 + 11 + 5 = 30)
  assert (S.Controls[30].Kind == AURORA_CTRL_BUTTON);
  S.FocusedCtrlIdx = 30;
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.SelectedBootIdx == 0u);
  assert (S.BootOrderDirty == TRUE);
  assert (S.BootEntries[0].MediaKind == AURORA_MEDIA_USB);
  assert (S.BootEntries[0].HostSlot == 1u);
  assert (strcmp (S.Config.ArmPreferredBootPath, "\\EFI\\ubuntu\\grubaa64.efi") == 0);
  assert (strcmp (S.Config.ArmPreferredBootLabel, "Ubuntu Linux USB (ARM64)") == 0);
  assert (AuroraBiosCountModified (&S) > 0u);
  S.PendingAction = AURORA_ACTION_NONE;

  // Test Boot Selected Entry button (index 32) works for dynamically discovered ARM64 USB entry!
  S.FocusedCtrlIdx = 32;
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.PendingAction == AURORA_ACTION_BOOT_OPTION);
  assert (S.PendingActionArg == 0u);
  S.PendingAction = AURORA_ACTION_NONE;

  // Test Secure Boot Enforce <-> CSM mutual exclusion (standard UEFI Class-2/3 policy)
  // 1. In Audit Mode (SecureBootEnabled == FALSE), CSM can be enabled, selected, and launched.
  assert (S.Info.SecureBootMode == AURORA_SECBOOT_MODE_AUDIT);
  assert (S.Info.SecureBootEnabled == FALSE);
  S.FocusedCtrlIdx = 17; // Row 3 = CTRL_SET_CSM_ENABLE
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmEnable == 1u);
  S.FocusedCtrlIdx = 14; // Row 0 = CTRL_SET_DEFAULT_TARGET (OS -> Shell -> BIOS -> CSM)
  AuroraBiosHandleKey (&S, AURORA_KEY_LEFT);
  assert (S.Config.DefaultBootTarget == AURORA_BOOT_TARGET_CSM);
  S.FocusedCtrlIdx = 33; // CTRL_BTN_LAUNCH_CSM
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.PendingAction == AURORA_ACTION_LAUNCH_CSM);
  S.PendingAction = AURORA_ACTION_NONE;

  // 2. Switching Secure Boot to Enforce auto-disables CsmEnable and clears DefaultBootTarget=CSM.
  S.ActiveTab = AURORA_TAB_SECURITY;
  AuroraBiosBuildLayout (&S);
  S.FocusedCtrlIdx = 14; // CTRL_SET_SECBOOT_MODE (Audit -> Enforce)
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Info.SecureBootMode == AURORA_SECBOOT_MODE_ENFORCE);
  assert (S.Config.CsmEnable == 0u);
  assert (S.Config.DefaultBootTarget == AURORA_BOOT_TARGET_OS);
  S.PendingAction = AURORA_ACTION_NONE;
  S.Info.SecureBootEnabled = TRUE;

  // 3. While Secure Boot is Enforced, CSM enable, CSM default target, and Launch CSM are blocked.
  S.ActiveTab = AURORA_TAB_BOOT;
  AuroraBiosBuildLayout (&S);
  S.FocusedCtrlIdx = 17; // CTRL_SET_CSM_ENABLE
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmEnable == 0u);
  S.FocusedCtrlIdx = 14; // CTRL_SET_DEFAULT_TARGET must skip AURORA_BOOT_TARGET_CSM both ways
  AuroraBiosHandleKey (&S, AURORA_KEY_LEFT);
  assert (S.Config.DefaultBootTarget == AURORA_BOOT_TARGET_BIOS);
  AuroraBiosHandleKey (&S, AURORA_KEY_RIGHT);
  assert (S.Config.DefaultBootTarget == AURORA_BOOT_TARGET_OS);
  S.FocusedCtrlIdx = 33; // CTRL_BTN_LAUNCH_CSM must be blocked
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.PendingAction == AURORA_ACTION_NONE);

  // 4. Returning Secure Boot to Audit unlocks CSM again.
  S.ActiveTab = AURORA_TAB_SECURITY;
  AuroraBiosBuildLayout (&S);
  S.FocusedCtrlIdx = 14;
  AuroraBiosHandleKey (&S, AURORA_KEY_LEFT);
  assert (S.Info.SecureBootMode == AURORA_SECBOOT_MODE_AUDIT);
  S.Info.SecureBootEnabled = FALSE;
  S.PendingAction = AURORA_ACTION_NONE;
  S.ActiveTab = AURORA_TAB_BOOT;
  AuroraBiosBuildLayout (&S);
  S.FocusedCtrlIdx = 17;
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmEnable == 1u);
  AuroraBiosHandleKey (&S, AURORA_KEY_ENTER);
  assert (S.Config.CsmEnable == 0u);

  AuroraBiosConfigFinalize (&S.Config);
  assert (AuroraBiosConfigValidate (&S.Config));

  AuroraBiosRender (&S, Fb);
  SavePpm (PreviewDir, "boot_tab.ppm", Fb, S.Width, S.Height);

  S.ActiveTab = AURORA_TAB_SYSINFO;
  AuroraBiosBuildLayout (&S);
  AssertNoControlOverlap (&S);
  AuroraBiosRender (&S, Fb);
  SavePpm (PreviewDir, "sysinfo_tab.ppm", Fb, S.Width, S.Height);

  S.ActiveTab = AURORA_TAB_TWEAKER;
  AuroraBiosBuildLayout (&S);
  AssertNoControlOverlap (&S);

  // Render Advanced Mode
  AuroraBiosRender (&S, Fb);
  AuroraBiosDrawCursor (Fb, S.Width, S.Height, 520, 310);
  SavePpm (PreviewDir, "advanced_mode.ppm", Fb, S.Width, S.Height);

  // Test surgical dynamic-only rendering in Advanced + Easy Mode and hover SceneDirty
  {
    AURORA_DIRTY_RECT  DynRects[3];
    UINT32             DynCount;

    S.Info.UptimeSec = 75u;
    DynCount = AuroraBiosRenderDynamicOnly (&S, Fb, DynRects);
    assert (DynCount == 2u);
    assert (DynRects[0].Valid && DynRects[1].Valid);

    // Click back to Easy Mode tab
    AuroraBiosHandleMouseMove (&S, S.Controls[0].X + 40, S.Controls[0].Y + 15, TRUE);
    AuroraBiosHandleMouseMove (&S, S.Controls[0].X + 40, S.Controls[0].Y + 15, FALSE);
    assert (S.Mode == AURORA_MODE_EASY);

    // Verify hover sets SceneDirty so hovered buttons highlight immediately
    S.SceneDirty = FALSE;
    AuroraBiosHandleMouseMove (&S, S.Controls[1].X + 40, S.Controls[1].Y + 15, FALSE);
    assert (S.HoveredCtrlIdx == 1 && S.SceneDirty);

    // Verify Easy Mode dynamic-only update returns all 3 lightweight dirty rects
    DynCount = AuroraBiosRenderDynamicOnly (&S, Fb, DynRects);
    assert (DynCount == 3u);
    assert (DynRects[0].Valid && DynRects[1].Valid && DynRects[2].Valid);
  }

  free (Fb);
  printf ("  [PASS] Config CRC32, Easy Mode, Advanced Mode, live KBL action\n");
}

static void
TestMtpProtocolAndDecoders (
  void
  )
{
  // 1. Captured real Apple MTP ENABLE_INTERFACE ACK (non-zero alignment pad byte 0x02!)
  static const UINT8  CapturedAck[] = {
    0x08u, 0x11u, 0x0Cu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x80u, 0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0xB4u, 0x02u, 0x00u, 0x00u,
    0xC3u, 0xEBu, 0xF2u, 0xFFu
  };
  AURORA_MTP_STREAM        Stream;
  AURORA_MTP_PACKET        Pkt;
  BOOLEAN                  Ready = FALSE;
  size_t                   I;
  UINT8                    OutBuf[64];
  UINTN                    OutLen = 0;
  UINT8                    EnableCmd[2] = { AURORA_MTP_CMD_ENABLE, 2u };

  memset (&Stream, 0, sizeof (Stream));
  for (I = 0; I < sizeof (CapturedAck); I++) {
    assert (AuroraMtpStreamPushByte (&Stream, CapturedAck[I], &Pkt, &Ready));
    assert (Ready == (I + 1u == sizeof (CapturedAck)));
  }
  assert (Pkt.Channel == AURORA_DC_CHANNEL_CMD);
  assert (Pkt.PayloadLength == 1u && Pkt.Payload[0] == AURORA_MTP_CMD_ENABLE);
  assert (Pkt.ReturnCode == 0u);
  AuroraMtpStreamConsume (&Stream);

  // 2. Roundtrip command packet builder -> stream parser
  assert (AuroraMtpBuildCommandPacket (5u, 0u, 2u, 0u, EnableCmd, sizeof (EnableCmd), OutBuf, sizeof (OutBuf), &OutLen));
  assert (OutLen == 24u);
  for (I = 0; I < OutLen; I++) {
    assert (AuroraMtpStreamPushByte (&Stream, OutBuf[I], &Pkt, &Ready));
  }
  assert (Ready && Pkt.Sequence == 5u && Pkt.Payload[0] == AURORA_MTP_CMD_ENABLE && Pkt.Payload[1] == 2u);
  AuroraMtpStreamConsume (&Stream);

  // 3. HIDF Firmware container validation & interface-index patch
  {
    UINT8  Container[64];
    UINT8  Staging[64];
    UINTN  PayLen = 0;
    memset (Container, 0, sizeof (Container));
    WrLe32 (Container + 0, AURORA_MTP_FW_MAGIC);
    WrLe32 (Container + 4, AURORA_MTP_FW_VERSION);
    WrLe32 (Container + 8, 20u);
    WrLe32 (Container + 12, 16u);
    WrLe32 (Container + 16, 7u);
    Container[20 + 7] = 0xAAu;
    assert (AuroraMtpPrepareFirmware (Container, 36u, 3u, Staging, sizeof (Staging), &PayLen));
    assert (PayLen == 16u && Staging[7] == 3u);
  }

  // 4. Apple HID Keyboard report decode (Report ID 0x01 + Arrows + F2 + Repeat)
  {
    AURORA_MTP_KB_STATE      Kb;
    AURORA_MTP_INPUT_EVENTS  Ev;
    UINT8                    RptDown[9] = { 0x01u, 0x00u, 0x00u, 0x51u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
    UINT8                    RptUp[9]   = { 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };
    memset (&Kb, 0, sizeof (Kb));
    memset (&Ev, 0, sizeof (Ev));
    AuroraMtpDecodeKeyboardReport (&Kb, RptDown, sizeof (RptDown), TRUE, 100u, &Ev);
    assert (Ev.KeyCount == 1u && Ev.Keys[0] == AURORA_KEY_DOWN);

    // Repeat after 400 ms
    memset (&Ev, 0, sizeof (Ev));
    AuroraMtpTickKeyboardRepeat (&Kb, 500u, &Ev);
    assert (Ev.KeyCount == 1u && Ev.Keys[0] == AURORA_KEY_DOWN);

    // Release stops repeat
    memset (&Ev, 0, sizeof (Ev));
    AuroraMtpDecodeKeyboardReport (&Kb, RptUp, sizeof (RptUp), TRUE, 520u, &Ev);
    AuroraMtpTickKeyboardRepeat (&Kb, 1000u, &Ev);
    assert (Ev.KeyCount == 0u);
  }

  // 5. Apple MTP MultiTouch 0x75 Trackpad finger delta + inverted Y + tap-to-click
  {
    AURORA_MTP_TP_STATE      Tp;
    AURORA_MTP_INPUT_EVENTS  Ev;
    UINT8                    F1[1 + 38 + 30];
    UINT8                    F2[1 + 38 + 30];
    UINT8                    F3[1 + 38];
    memset (&Tp, 0, sizeof (Tp));
    memset (F1, 0, sizeof (F1));
    memset (F2, 0, sizeof (F2));
    memset (F3, 0, sizeof (F3));
    F1[0] = 0x75u; F1[1 + 22] = 1u; F1[1 + 23] = 0u;
    WrLe16 (F1 + 1 + 38 + 4, (UINT16)(INT16)100);
    WrLe16 (F1 + 1 + 38 + 6, (UINT16)(INT16)200);
    WrLe16 (F1 + 1 + 38 + 18, 400u);

    F2[0] = 0x75u; F2[1 + 22] = 1u; F2[1 + 23] = 0u;
    WrLe16 (F2 + 1 + 38 + 4, (UINT16)(INT16)160); // +60 / 4 -> +15 px
    WrLe16 (F2 + 1 + 38 + 6, (UINT16)(INT16)230); // +30 raw Y / 4 -> -7 px screen Y
    WrLe16 (F2 + 1 + 38 + 18, 400u);

    F3[0] = 0x75u; F3[1 + 22] = 0u; F3[1 + 23] = 0u;

    memset (&Ev, 0, sizeof (Ev));
    assert (AuroraMtpDecodeTrackpadReport (&Tp, F1, sizeof (F1), 1000u, &Ev));
    assert (Ev.DeltaX == 0 && Ev.DeltaY == 0);

    memset (&Ev, 0, sizeof (Ev));
    assert (AuroraMtpDecodeTrackpadReport (&Tp, F2, sizeof (F2), 1050u, &Ev));
    assert (Ev.DeltaX == 15 && Ev.DeltaY == -7 && !Ev.LeftDown);

    // Quick lift (< 220 ms, dist < 260) triggers tap-to-click pulse!
    memset (&Ev, 0, sizeof (Ev));
    assert (AuroraMtpDecodeTrackpadReport (&Tp, F3, sizeof (F3), 1090u, &Ev));
    assert (Ev.TapPulse);
  }

  // 6. FPWM Keyboard Backlight math
  {
    UINT32  On, Off;
    AuroraKblComputeCycles (192u, &On, &Off);
    assert (On + Off == 960u && On > 700u && On < 750u);
    AuroraKblComputeCycles (255u, &On, &Off);
    assert (On == 960u && Off == 0u);
  }

  // 7. UEFI -> Windows MTP Preboot Handoff record build/validate/tamper check
  {
    AURORA_MTP_CONTEXT          Ctx;
    AURORA_MTP_PREBOOT_HANDOFF  Handoff;
    memset (&Ctx, 0, sizeof (Ctx));
    Ctx.Stm.Ready        = TRUE;
    Ctx.Keyboard.Ready   = TRUE;
    Ctx.MultiTouch.Ready = TRUE;
    Ctx.TxSeq[0]         = 7u;
    Ctx.TxSeq[1]         = 3u;
    Ctx.CapturedInitLen  = sizeof (CapturedAck);
    memcpy (Ctx.CapturedInit, CapturedAck, sizeof (CapturedAck));
    assert (AuroraMtpBuildPrebootHandoff (&Ctx, &Handoff));
    assert (Handoff.Magic == AURORA_MTP_HANDOFF_MAGIC);
    assert (Handoff.Flags == (AURORA_MTP_HANDOFF_FLAG_STM_READY |
                              AURORA_MTP_HANDOFF_FLAG_KB_READY |
                              AURORA_MTP_HANDOFF_FLAG_MT_READY));
    assert (Handoff.TxSeq[0] == 7u && Handoff.TxSeq[1] == 3u);
    assert (AuroraMtpValidatePrebootHandoff (&Handoff));
    Handoff.InitStream[0] ^= 0xFFu;
    assert (!AuroraMtpValidatePrebootHandoff (&Handoff));
  }

  printf ("  [PASS] MTP DockChannel protocol, HIDF, Keyboard, Trackpad, FPWM KBL, OS Handoff\n");
}

// ---------------------------------------------------------------------------
// Synthetic 4096-Byte-Sector NTFS Disk Image Test for AuroraNtfsReadFile
// ---------------------------------------------------------------------------
typedef struct {
  UINT8   *Image;
  size_t  Size;
} MEM_DISK;

static BOOLEAN
MemDiskRead (
  VOID    *Ctx,
  UINT64  Off,
  UINTN   Len,
  VOID    *Out
  )
{
  MEM_DISK  *D = (MEM_DISK *)Ctx;
  if (Off + Len > D->Size) return FALSE;
  memcpy (Out, D->Image + Off, Len);
  return TRUE;
}

static void
InstallUsaFixup (
  UINT8   *Rec,
  UINT32  RecSize,
  UINT16  UsaOff,
  UINT16  Usn
  )
{
  UINT16  Count = (UINT16)(1u + RecSize / 512u);
  UINT16  I;
  WrLe16 (Rec + 4, UsaOff);
  WrLe16 (Rec + 6, Count);
  WrLe16 (Rec + UsaOff, Usn);
  for (I = 1; I < Count; I++) {
    UINT32  EndOff = (UINT32)I * 512u - 2u;
    Rec[UsaOff + I * 2u]      = Rec[EndOff];
    Rec[UsaOff + I * 2u + 1u] = Rec[EndOff + 1u];
    WrLe16 (Rec + EndOff, Usn);
  }
}

static void
AddIndexEntry (
  UINT8       *Dst,
  UINT32      *Pos,
  UINT64      MftIdx,
  const char  *Name
  )
{
  size_t  NLen = strlen (Name);
  UINT16  StreamLen = (UINT16)(66u + NLen * 2u);
  UINT16  EntryLen  = (UINT16)((16u + StreamLen + 7u) & ~7u);
  size_t  I;
  UINT8   *E = Dst + *Pos;

  memset (E, 0, EntryLen);
  WrLe64 (E + 0, MftIdx);
  WrLe16 (E + 8, EntryLen);
  WrLe16 (E + 10, StreamLen);
  WrLe16 (E + 12, 0u);
  E[16 + 64] = (UINT8)NLen;
  for (I = 0; I < NLen; I++) {
    WrLe16 (E + 16 + 66 + I * 2u, (UINT16)(UINT8)Name[I]);
  }
  *Pos += EntryLen;
}

static void
AddLastIndexEntry (
  UINT8   *Dst,
  UINT32  *Pos
  )
{
  UINT8  *E = Dst + *Pos;
  memset (E, 0, 16u);
  WrLe16 (E + 8, 16u);
  WrLe16 (E + 12, 0x0002u);  // Last entry flag
  *Pos += 16u;
}

static void
TestNtfsReader (
  void
  )
{
  // Create a 256 KiB synthetic NTFS partition (64 clusters x 4096 bytes)
  // Cluster 4..7: $MFT (16 records x 1024 bytes)
  // Cluster 10: INDX block for "Windows" -> "System32" -> "drivers" -> "tpmtfw.bin"
  // Cluster 20..21 + Cluster 25: non-resident 2-extent HIDF file (6000 bytes)
  const size_t  DiskSz = 64u * 4096u;
  UINT8         *Img   = (UINT8 *)calloc (DiskSz, 1u);
  MEM_DISK      Disk   = { Img, DiskSz };
  UINT8         *Mft   = Img + 4u * 4096u;
  UINT8         Expected[6000];
  UINT8         ReadBack[8192];
  UINTN         ReadLen = 0;
  size_t        I;

  assert (Img != NULL);

  // BPB at sector 0 (4096-byte sectors, 1 sector/cluster = 4096-byte clusters!)
  memcpy (Img + 3, "NTFS    ", 8);
  WrLe16 (Img + 0x0B, 4096u);
  Img[0x0D] = 1u;
  WrLe64 (Img + 0x30, 4ULL);  // MFT starts at LCN 4
  Img[0x40] = (UINT8)(INT8)(-10);  // 1024-byte MFT records
  Img[0x44] = 1u;                  // 4096-byte INDX blocks

  // MFT Record 0 ($MFT): non-resident $DATA spanning 4 clusters at LCN 4
  {
    UINT8  *R = Mft + 0 * 1024u;
    UINT8  *A = R + 56u;
    memcpy (R, "FILE", 4);
    WrLe16 (R + 20, 56u);
    WrLe32 (A + 0, 0x80u);
    WrLe32 (A + 4, 72u);
    A[8] = 1u;
    WrLe16 (A + 32, 64u);
    WrLe64 (A + 48, 16u * 1024u);
    A[64] = 0x11u; A[65] = 4u; A[66] = 4u; A[67] = 0u;
    WrLe32 (A + 72, 0xFFFFFFFFu);
    InstallUsaFixup (R, 1024u, 48u, 0x1234u);
  }

  // MFT Record 5 (Root "\"): resident $INDEX_ROOT containing "Windows" -> MFT 6
  {
    UINT8   *R   = Mft + 5u * 1024u;
    UINT8   *A   = R + 56u;
    UINT8   *Pay = A + 24u;
    UINT32  Pos  = 32u;
    memcpy (R, "FILE", 4);
    WrLe16 (R + 20, 56u);
    AddIndexEntry (Pay, &Pos, 6ULL, "Windows");
    AddLastIndexEntry (Pay, &Pos);
    WrLe32 (Pay + 16, 16u);          // entries offset from node header
    WrLe32 (Pay + 20, Pos - 16u);    // total length of index node
    WrLe32 (A + 0, 0x90u);
    WrLe32 (A + 4, (UINT32)((24u + Pos + 7u) & ~7u));
    A[8] = 0u;
    WrLe32 (A + 16, Pos);
    WrLe16 (A + 20, 24u);
    WrLe32 (A + ((24u + Pos + 7u) & ~7u), 0xFFFFFFFFu);
    InstallUsaFixup (R, 1024u, 48u, 0x2222u);
  }

  // MFT Record 6 ("Windows"): non-resident $INDEX_ALLOCATION at LCN 10 containing "System32" -> MFT 7
  {
    UINT8   *R   = Mft + 6u * 1024u;
    UINT8   *A   = R + 56u;
    UINT8   *Idx = Img + 10u * 4096u;
    UINT32  Pos  = 64u;  // 24 (INDX hdr) + 16 (node hdr) + 18 (USA 9*2) + 6 pad
    memcpy (R, "FILE", 4);
    WrLe16 (R + 20, 56u);
    WrLe32 (A + 0, 0xA0u);
    WrLe32 (A + 4, 72u);
    A[8] = 1u;
    WrLe16 (A + 32, 64u);
    WrLe64 (A + 48, 4096u);
    A[64] = 0x11u; A[65] = 1u; A[66] = 10u; A[67] = 0u;
    WrLe32 (A + 72, 0xFFFFFFFFu);
    InstallUsaFixup (R, 1024u, 48u, 0x3333u);

    memcpy (Idx, "INDX", 4);
    AddIndexEntry (Idx, &Pos, 7ULL, "System32");
    AddLastIndexEntry (Idx, &Pos);
    WrLe32 (Idx + 24, 40u);
    WrLe32 (Idx + 28, Pos - 24u);
    InstallUsaFixup (Idx, 4096u, 40u, 0x4444u);
  }

  // MFT Record 7 ("System32"): resident $INDEX_ROOT containing "drivers" -> MFT 8
  {
    UINT8   *R   = Mft + 7u * 1024u;
    UINT8   *A   = R + 56u;
    UINT8   *Pay = A + 24u;
    UINT32  Pos  = 32u;
    memcpy (R, "FILE", 4);
    WrLe16 (R + 20, 56u);
    AddIndexEntry (Pay, &Pos, 8ULL, "drivers");
    AddLastIndexEntry (Pay, &Pos);
    WrLe32 (Pay + 16, 16u);
    WrLe32 (Pay + 20, Pos - 16u);
    WrLe32 (A + 0, 0x90u);
    WrLe32 (A + 4, (UINT32)((24u + Pos + 7u) & ~7u));
    A[8] = 0u;
    WrLe32 (A + 16, Pos);
    WrLe16 (A + 20, 24u);
    WrLe32 (A + ((24u + Pos + 7u) & ~7u), 0xFFFFFFFFu);
    InstallUsaFixup (R, 1024u, 48u, 0x5555u);
  }

  // MFT Record 8 ("drivers"): resident $INDEX_ROOT containing "tpmtfw.bin" -> MFT 9
  {
    UINT8   *R   = Mft + 8u * 1024u;
    UINT8   *A   = R + 56u;
    UINT8   *Pay = A + 24u;
    UINT32  Pos  = 32u;
    memcpy (R, "FILE", 4);
    WrLe16 (R + 20, 56u);
    AddIndexEntry (Pay, &Pos, 9ULL, "tpmtfw.bin");
    AddLastIndexEntry (Pay, &Pos);
    WrLe32 (Pay + 16, 16u);
    WrLe32 (Pay + 20, Pos - 16u);
    WrLe32 (A + 0, 0x90u);
    WrLe32 (A + 4, (UINT32)((24u + Pos + 7u) & ~7u));
    A[8] = 0u;
    WrLe32 (A + 16, Pos);
    WrLe16 (A + 20, 24u);
    WrLe32 (A + ((24u + Pos + 7u) & ~7u), 0xFFFFFFFFu);
    InstallUsaFixup (R, 1024u, 48u, 0x6666u);
  }

  // Build expected 6000-byte payload split across LCN 20 (1 cluster = 4096 B) + LCN 25 (1 cluster, delta +5)
  for (I = 0; I < sizeof (Expected); I++) {
    Expected[I] = (UINT8)((I * 37u + 13u) & 0xFFu);
  }
  WrLe32 (Expected, AURORA_MTP_FW_MAGIC);
  memcpy (Img + 20u * 4096u, Expected, 4096u);
  memcpy (Img + 25u * 4096u, Expected + 4096u, sizeof (Expected) - 4096u);

  // MFT Record 9 ("tpmtfw.bin"): non-resident 2-run $DATA (LCN 20 len 1, then +5 = LCN 25 len 1)
  {
    UINT8  *R = Mft + 9u * 1024u;
    UINT8  *A = R + 56u;
    memcpy (R, "FILE", 4);
    WrLe16 (R + 20, 56u);
    WrLe32 (A + 0, 0x80u);
    WrLe32 (A + 4, 80u);
    A[8] = 1u;
    WrLe16 (A + 32, 64u);
    WrLe64 (A + 48, sizeof (Expected));
    A[64] = 0x11u; A[65] = 1u; A[66] = 20u;
    A[67] = 0x11u; A[68] = 1u; A[69] = 5u;  // delta +5 -> LCN 25
    A[70] = 0x00u;
    WrLe32 (A + 80, 0xFFFFFFFFu);
    InstallUsaFixup (R, 1024u, 48u, 0x7777u);
  }

  // Test case-insensitive nested lookup & multi-extent readback!
  assert (AuroraNtfsReadFile (
            MemDiskRead, &Disk, DiskSz,
            "windows\\SYSTEM32\\Drivers\\TPMTFW.BIN",
            ReadBack, sizeof (ReadBack), &ReadLen));
  assert (ReadLen == sizeof (Expected));
  assert (memcmp (ReadBack, Expected, sizeof (Expected)) == 0);

  free (Img);
  printf ("  [PASS] Read-only NTFS reader (4096B sectors, USA fixups, INDX, multi-run)\n");
}

static void
TestJ804PanelAndM6In (
  const char  *PreviewDir
  )
{
  AURORA_BIOS_STATE        S;
  UINT32                   *Fb;
  AURORA_DIRTY_RECT        Dyn[3];
  UINT32                   DynCount;
  AURORA_MTP_KB_STATE      Kb;
  UINT8                    PrevBitmap[AURORA_M6IN_KBD_BITMAP_LEN];
  AURORA_MTP_INPUT_EVENTS  Ev;
  UINT8                    KbdRpt[AURORA_M6IN_LEN_KEYBOARD];
  UINT8                    AbsRpt[AURORA_M6IN_LEN_POINTER];
  UINT8                    RelRpt[AURORA_M6IN_LEN_POINTER];
  INT32                    Ax = 0, Ay = 0;
  BOOLEAN                  Down = FALSE;

  // 1. J804 MacBook Pro 14-inch M6 panel: 3024x1964 with 74px camera notch
  AuroraBiosStateInit (&S, 3024, 1964);
  assert (S.TopInsetPx == 74);
  assert (S.UiScale == 2);
  assert (S.Width == 1512);
  assert (S.Height == 945);
  assert (S.Mode == AURORA_MODE_EASY);

  S.Info.CpuCores       = 12u;
  S.Info.TotalRamMiB    = 24576ULL;
  S.Info.GpuPoolActive  = TRUE;
  S.Info.GpuPoolMiB     = 1024u;
  S.Info.PrimaryDiskGiB = 128ULL;
  S.Info.MtpActive      = TRUE;
  S.Info.MtpKbReady     = TRUE;
  S.Info.MtpTpReady     = TRUE;
  S.Info.KblActive      = FALSE;
  S.Info.CsmTsoSupported   = TRUE;
  S.Info.CsmHwMmuSupported = TRUE;
  S.Info.CsmMaxVcpus       = 4u;
  strcpy (S.Info.MtpFwSource, "M6IN-MTP");

  S.BootEntryCount = 6u;
  strcpy (S.BootEntries[0].Description, "Windows Boot Manager (ARM64)");
  strcpy (S.BootEntries[0].LoaderPath, "\\EFI\\Microsoft\\Boot\\bootmgfw.efi");
  S.BootEntries[0].MediaKind = AURORA_MEDIA_NVME;
  strcpy (S.BootEntries[1].Description, "Ubuntu Linux (ARM64)");
  strcpy (S.BootEntries[1].LoaderPath, "\\EFI\\ubuntu\\grubaa64.efi");
  S.BootEntries[1].MediaKind = AURORA_MEDIA_NVME;
  strcpy (S.BootEntries[2].Description, "Removable USB UEFI OS (ARM64)");
  strcpy (S.BootEntries[2].LoaderPath, "\\EFI\\BOOT\\BOOTAA64.EFI");
  S.BootEntries[2].MediaKind = AURORA_MEDIA_USB;
  S.BootEntries[2].IsRemovable = TRUE;
  strcpy (S.BootEntries[3].Description, "ARM64 Network Boot (PXE)");
  S.BootEntries[3].MediaKind = AURORA_MEDIA_PXE;
  strcpy (S.BootEntries[4].Description, "UEFI Internal Shell");
  S.BootEntries[4].MediaKind = AURORA_MEDIA_SHELL;
  S.BootEntries[4].IsShell = TRUE;
  strcpy (S.BootEntries[5].Description, "Debian Linux (ARM64)");
  strcpy (S.BootEntries[5].LoaderPath, "\\EFI\\debian\\grubaa64.efi");
  S.BootEntries[5].MediaKind = AURORA_MEDIA_NVME;

  AuroraBiosBuildLayout (&S);
  assert (S.ControlCount >= 18);
  AssertNoControlOverlap (&S);

  Fb = (UINT32 *)calloc ((size_t)S.Width * (size_t)S.Height, sizeof (UINT32));
  assert (Fb != NULL);

  // Full render + dynamic-only render in Easy Mode at 1512x945
  AuroraBiosRender (&S, Fb);
  DynCount = AuroraBiosRenderDynamicOnly (&S, Fb, Dyn);
  assert (DynCount == 3u);

  // Switch to Advanced Mode (Boot, Settings, SysInfo tabs) and verify zero overlap at 1512x945
  AuroraBiosHandleKey (&S, AURORA_KEY_F2);
  assert (S.Mode == AURORA_MODE_ADVANCED);
  S.ActiveTab = AURORA_TAB_BOOT;
  AuroraBiosBuildLayout (&S);
  AssertNoControlOverlap (&S);
  AuroraBiosRender (&S, Fb);
  SavePpm (PreviewDir, "j804_boot_tab.ppm", Fb, S.Width, S.Height);

  S.ActiveTab = AURORA_TAB_SETTINGS;
  AuroraBiosBuildLayout (&S);
  AssertNoControlOverlap (&S);
  AuroraBiosRender (&S, Fb);
  SavePpm (PreviewDir, "j804_settings_tab.ppm", Fb, S.Width, S.Height);

  S.ActiveTab = AURORA_TAB_SYSINFO;
  AuroraBiosBuildLayout (&S);
  AssertNoControlOverlap (&S);
  AuroraBiosRender (&S, Fb);
  DynCount = AuroraBiosRenderDynamicOnly (&S, Fb, Dyn);
  assert (DynCount == 2u);
  free (Fb);

  // 2. J804 Carrier I0 Input Mailbox ("M6IN") HID report decoders
  memset (&Kb, 0, sizeof (Kb));
  memset (PrevBitmap, 0, sizeof (PrevBitmap));
  memset (&Ev, 0, sizeof (Ev));
  memset (KbdRpt, 0, sizeof (KbdRpt));
  KbdRpt[0] = AURORA_M6IN_RID_KEYBOARD;
  KbdRpt[1] = 0x02u;  // Left Shift
  // Set HID usage 0x2B (Tab -> Shift+Tab) and 0x51 (Down Arrow)
  KbdRpt[2u + (0x2Bu >> 3)] |= (UINT8)(1u << (0x2Bu & 7u));
  KbdRpt[2u + (0x51u >> 3)] |= (UINT8)(1u << (0x51u & 7u));
  AuroraM6InDecodeKeyboardReport (&Kb, PrevBitmap, KbdRpt, sizeof (KbdRpt), 100u, &Ev);
  assert (Ev.KeyCount == 2u);
  assert (Ev.Keys[0] == AURORA_KEY_SHIFT_TAB);
  assert (Ev.Keys[1] == AURORA_KEY_DOWN);

  // Same bitmap held -> no duplicate edge, only key repeat after 360ms
  memset (&Ev, 0, sizeof (Ev));
  AuroraM6InDecodeKeyboardReport (&Kb, PrevBitmap, KbdRpt, sizeof (KbdRpt), 200u, &Ev);
  assert (Ev.KeyCount == 0u);
  AuroraMtpTickKeyboardRepeat (&Kb, 500u, &Ev);
  assert (Ev.KeyCount == 1u && Ev.Keys[0] == AURORA_KEY_DOWN);

  // Absolute pointer (ID 2): center of 1512x945 with left button down
  memset (AbsRpt, 0, sizeof (AbsRpt));
  AbsRpt[0] = AURORA_M6IN_RID_ABSOLUTE;
  AbsRpt[1] = 0x01u;
  WrLe16 (AbsRpt + 2u, 16384u);
  WrLe16 (AbsRpt + 4u, 16384u);
  assert (AuroraM6InDecodeAbsPointerReport (AbsRpt, sizeof (AbsRpt), 1512, 945, &Ax, &Ay, &Down));
  assert (Ax >= 755 && Ax <= 756);
  assert (Ay >= 471 && Ay <= 473);
  assert (Down == TRUE);

  // Relative pointer / M6 trackpad (ID 3)
  memset (&Ev, 0, sizeof (Ev));
  memset (RelRpt, 0, sizeof (RelRpt));
  RelRpt[0] = AURORA_M6IN_RID_RELATIVE;
  RelRpt[1] = 0x01u;
  WrLe16 (RelRpt + 2u, (UINT16)(INT16)-14);
  WrLe16 (RelRpt + 4u, (UINT16)(INT16)27);
  assert (AuroraM6InDecodeRelPointerReport (RelRpt, sizeof (RelRpt), &Ev));
  assert (Ev.HasPointerEvent && Ev.DeltaX == -14 && Ev.DeltaY == 27 && Ev.LeftDown == TRUE);

  printf ("  [PASS] J804 3024x1964 (74px notch, 1512x945) UI + M6IN I0 mailbox decoders\n");
}

int
main (
  int   argc,
  char  **argv
  )
{
  const char  *PreviewDir = (argc > 1) ? argv[1] : NULL;
  printf ("Running AuroraBios host test suite...\n");
  TestConfigAndUi (PreviewDir);
  TestMtpProtocolAndDecoders ();
  TestNtfsReader ();
  TestJ804PanelAndM6In (PreviewDir);
  printf ("ALL AURORA BIOS HOST TESTS PASSED!\n");
  return 0;
}
