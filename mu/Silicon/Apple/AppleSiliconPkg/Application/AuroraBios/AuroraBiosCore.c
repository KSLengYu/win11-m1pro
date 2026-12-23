/** @file
  Aurora Silicon UEFI Setup - Core UI State, Gigabyte-Style Easy/Advanced
  Layout, Dirty-Rect Anti-Aliased Software Renderer & Input Controller.

  Pure C99 freestanding implementation (dual-compiled for AArch64 UEFI and
  host unit tests with ASan/UBSan).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AuroraBiosConfig.h"
#include "AuroraBiosFont.h"

#ifdef AURORA_BIOS_HOST_TEST
#include <stdio.h>
#include <string.h>
#else
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/PrintLib.h>
#endif

// ---------------------------------------------------------------------------
// Aurora UEFI Setup Theme Engine (0x00RRGGBB Palettes)
// ---------------------------------------------------------------------------
typedef struct {
  const char  *Name;
  UINT8       UseLogoGradientBar;   // 1 = Aurora warm-gold->periwinkle->cobalt streak + 4-pane emblem
  UINT32      BgCanvas;
  UINT32      BgCard;
  UINT32      BgRowAlt;
  UINT32      BgRowHov;
  UINT32      BgRowFoc;
  UINT32      Border;
  UINT32      BorderHi;
  UINT32      Divider;
  UINT32      CardTitle;
  UINT32      HeaderTop;
  UINT32      ClockTop;
  UINT32      ClockBot;
  UINT32      Accent;
  UINT32      AccentHi;
  UINT32      AccentDeep;
  UINT32      AccentDark;
  UINT32      WarmAccent;           // Sunrise gold from Aurora logo (Accent in Classic Orange)
  UINT32      WarmHi;               // Bright sunrise gold highlight (AccentHi in Classic Orange)
  UINT32      BarLeftCore;
  UINT32      BarLeftGlow;
  UINT32      BarMidCore;
  UINT32      BarMidGlow;
  UINT32      BarRightCore;
  UINT32      BarRightGlow;
  UINT32      ModeActA;
  UINT32      ModeActB;
  UINT32      ModeActText;
  UINT32      ModeHovTop;
  UINT32      ModeHovBot;
  UINT32      ModeIdleTop;
  UINT32      ModeIdleBot;
  UINT32      ModeIdleEdge;
  UINT32      ModeIdleText;
  UINT32      BtnHovTop;
  UINT32      BtnHovBot;
  UINT32      BtnFocTop;
  UINT32      BtnFocBot;
  UINT32      BtnIdleTop;
  UINT32      BtnIdleBot;
  UINT32      BtnIdleBorder;
  UINT32      BtnIdleSheen;
  UINT32      ToggleBezelBg;
  UINT32      ToggleBezelBorder;
  UINT32      ToggleOnTop;
  UINT32      ToggleOnBot;
  UINT32      ToggleOffTrack;
  UINT32      ToggleThumbTop;
  UINT32      ToggleThumbBot;
  UINT32      ToggleThumbBorder;
  UINT32      DropActTop;
  UINT32      DropActBot;
  UINT32      DropIdleTop;
  UINT32      DropIdleBot;
  UINT32      DropIdleBorder;
  UINT32      DropSep;
  UINT32      DropChevronIdle;
  UINT32      DropChevronAct;
  UINT32      PerfTop;
  UINT32      PerfBot;
  UINT32      PerfDivider;
  UINT32      PerfTitle;
  UINT32      SubTabActTop;
  UINT32      SubTabActBot;
  UINT32      SubTabHovBg;
  UINT32      SubTabIdleText;
  UINT32      ModalBg;
  UINT32      ModalHdrTop;
  UINT32      ModalHdrBot;
  UINT32      White;
  UINT32      TextPri;
  UINT32      TextSec;
  UINT32      TextMuted;
  UINT32      Green;
  UINT32      Amber;
  UINT32      Red;
} AURORA_BIOS_THEME_PALETTE;

static const AURORA_BIOS_THEME_PALETTE  mAuroraThemes[AURORA_THEME_COUNT] = {
  // [AURORA_THEME_AURORA] - Sampled directly from the Aurora boot splash logo:
  // luminous cobalt sapphire (#4764D1 / #7182CE / #9BA4DB) + sunrise gold (#F5AF72 / #FECB91)
  // over deep midnight obsidian (#03050B / #070B16).
  {
    "Aurora",
    1u,
    0x0003050Bu,  // BgCanvas
    0x00070B16u,  // BgCard
    0x000B1120u,  // BgRowAlt
    0x00132040u,  // BgRowHov
    0x001A2D5Au,  // BgRowFoc
    0x0024355Au,  // Border
    0x003E5894u,  // BorderHi
    0x0017233Eu,  // Divider
    0x00B8C6E4u,  // CardTitle
    0x000E1832u,  // HeaderTop
    0x000C142Au,  // ClockTop
    0x00060A15u,  // ClockBot
    0x004764D1u,  // Accent (Aurora logo cobalt)
    0x008AA4FFu,  // AccentHi (luminous periwinkle-sapphire)
    0x001D337Au,  // AccentDeep
    0x000E1B44u,  // AccentDark
    0x00F5AF72u,  // WarmAccent (Aurora logo sunrise amber)
    0x00FECB91u,  // WarmHi (Aurora logo sunrise gold)
    0x00FECB91u,  // BarLeftCore
    0x00DE8F50u,  // BarLeftGlow
    0x009BA4DBu,  // BarMidCore
    0x007182CEu,  // BarMidGlow
    0x008AA4FFu,  // BarRightCore
    0x004764D1u,  // BarRightGlow
    0x000B1530u,  // ModeActA
    0x00223C84u,  // ModeActB
    0x00B8CCFFu,  // ModeActText
    0x001F2E52u,  // ModeHovTop
    0x00111A30u,  // ModeHovBot
    0x0019233Au,  // ModeIdleTop
    0x000D1322u,  // ModeIdleBot
    0x0030446Eu,  // ModeIdleEdge
    0x008698BAu,  // ModeIdleText
    0x0028407Cu,  // BtnHovTop
    0x00132046u,  // BtnHovBot
    0x0022376Bu,  // BtnFocTop
    0x00101B3Cu,  // BtnFocBot
    0x001C2742u,  // BtnIdleTop
    0x000C1222u,  // BtnIdleBot
    0x002B3D66u,  // BtnIdleBorder
    0x003E5588u,  // BtnIdleSheen
    0x000A1020u,  // ToggleBezelBg
    0x002C3F68u,  // ToggleBezelBorder
    0x008AA4FFu,  // ToggleOnTop
    0x00324EB8u,  // ToggleOnBot
    0x00141D32u,  // ToggleOffTrack
    0x00DCE4F4u,  // ToggleThumbTop
    0x007E8CA8u,  // ToggleThumbBot
    0x00ECF2FFu,  // ToggleThumbBorder
    0x0028407Au,  // DropActTop
    0x0015244Au,  // DropActBot
    0x001B2640u,  // DropIdleTop
    0x0010172Au,  // DropIdleBot
    0x00324670u,  // DropIdleBorder
    0x003D5382u,  // DropSep
    0x009BB0D8u,  // DropChevronIdle
    0x00FECB91u,  // DropChevronAct
    0x00182958u,  // PerfTop
    0x000A1228u,  // PerfBot
    0x002E4788u,  // PerfDivider
    0x00FECB91u,  // PerfTitle
    0x00182A5Au,  // SubTabActTop
    0x000B142Cu,  // SubTabActBot
    0x00141E36u,  // SubTabHovBg
    0x007E90B6u,  // SubTabIdleText
    0x00080D1Au,  // ModalBg
    0x00192B5Cu,  // ModalHdrTop
    0x000C152Eu,  // ModalHdrBot
    0x00FFFFFFu,  // White
    0x00EAF0FCu,  // TextPri
    0x00A6B4D0u,  // TextSec
    0x006C7DA0u,  // TextMuted
    0x0022C55Eu,  // Green
    0x00F5AF72u,  // Amber
    0x00EF4444u   // Red
  },
  // [AURORA_THEME_ORANGE] - Original Gigabyte-inspired molten orange / obsidian palette
  {
    "Classic Orange",
    0u,
    0x00000000u,  // BgCanvas
    0x00050505u,  // BgCard
    0x000A0A0Au,  // BgRowAlt
    0x001D1008u,  // BgRowHov
    0x00261409u,  // BgRowFoc
    0x002C2C2Cu,  // Border
    0x00464646u,  // BorderHi
    0x001E1E1Eu,  // Divider
    0x00BDBDBDu,  // CardTitle
    0x0016100Cu,  // HeaderTop
    0x00110C09u,  // ClockTop
    0x00070504u,  // ClockBot
    0x00F26522u,  // Accent
    0x00FF8533u,  // AccentHi
    0x007A2906u,  // AccentDeep
    0x00240C02u,  // AccentDark
    0x00F26522u,  // WarmAccent
    0x00FF8533u,  // WarmHi
    0x00FF8E3Cu,  // BarLeftCore
    0x00F26522u,  // BarLeftGlow
    0x00FF8E3Cu,  // BarMidCore
    0x00F26522u,  // BarMidGlow
    0x00FF8E3Cu,  // BarRightCore
    0x00F26522u,  // BarRightGlow
    0x000D0603u,  // ModeActA
    0x00331405u,  // ModeActB
    0x00FF8533u,  // ModeActText
    0x002C2C2Cu,  // ModeHovTop
    0x001A1A1Au,  // ModeHovBot
    0x002A2A2Au,  // ModeIdleTop
    0x00161616u,  // ModeIdleBot
    0x00404040u,  // ModeIdleEdge
    0x00929292u,  // ModeIdleText
    0x00422412u,  // BtnHovTop
    0x001D0E06u,  // BtnHovBot
    0x003B2110u,  // BtnFocTop
    0x00180C05u,  // BtnFocBot
    0x00343434u,  // BtnIdleTop
    0x000F0F0Fu,  // BtnIdleBot
    0x00383838u,  // BtnIdleBorder
    0x00525252u,  // BtnIdleSheen
    0x00141414u,  // ToggleBezelBg
    0x00383838u,  // ToggleBezelBorder
    0x00FF8533u,  // ToggleOnTop
    0x00B83D08u,  // ToggleOnBot
    0x00202020u,  // ToggleOffTrack
    0x00D8D8D8u,  // ToggleThumbTop
    0x007C7C7Cu,  // ToggleThumbBot
    0x00E8E8E8u,  // ToggleThumbBorder
    0x00462A18u,  // DropActTop
    0x0026140Au,  // DropActBot
    0x003A3A3Au,  // DropIdleTop
    0x00242424u,  // DropIdleBot
    0x00484848u,  // DropIdleBorder
    0x004E4E4Eu,  // DropSep
    0x009C9C9Cu,  // DropChevronIdle
    0x00FF8533u,  // DropChevronAct
    0x003D1806u,  // PerfTop
    0x00140702u,  // PerfBot
    0x005C250Au,  // PerfDivider
    0x00FF8533u,  // PerfTitle
    0x00241005u,  // SubTabActTop
    0x00100702u,  // SubTabActBot
    0x00181818u,  // SubTabHovBg
    0x008A8A8Au,  // SubTabIdleText
    0x000A0A0Au,  // ModalBg
    0x003D1806u,  // ModalHdrTop
    0x00160702u,  // ModalHdrBot
    0x00FFFFFFu,  // White
    0x00E6E6E6u,  // TextPri
    0x00A6A6A6u,  // TextSec
    0x006E6E6Eu,  // TextMuted
    0x0022C55Eu,  // Green
    0x00F59E0Bu,  // Amber
    0x00EF4444u   // Red
  }
};

static const AURORA_BIOS_THEME_PALETTE *
GetTheme (
  const AURORA_BIOS_STATE  *State
  )
{
  UINT8  Idx = (State != NULL && State->Config.UiTheme < AURORA_THEME_COUNT)
                 ? State->Config.UiTheme
                 : AURORA_THEME_AURORA;

  return &mAuroraThemes[Idx];
}

UINT32
AuroraBiosGetThemeAccentHi (
  const AURORA_BIOS_STATE  *State
  )
{
  return GetTheme (State)->AccentHi;
}

// Logical Control IDs
enum {
  CTRL_MODE_EASY = 10,
  CTRL_MODE_ADVANCED,

  CTRL_UTIL_HELP = 20,
  CTRL_UTIL_INPUT,
  CTRL_UTIL_DEFAULTS,
  CTRL_UTIL_SAVE_EXIT,
  CTRL_UTIL_SHELL,
  CTRL_UTIL_BOOT_OS,

  CTRL_ADV_TAB_BASE = 40, // +0..(AURORA_TAB_COUNT-1)

  // Easy Mode Quick-Link & Action Buttons
  CTRL_EASY_POWER_BTN = 60,
  CTRL_EASY_QA_SHELL,
  CTRL_EASY_QA_SYSINFO,
  CTRL_EASY_QA_BOOT,

  // Settings Controls (shared IDs across Easy & Advanced Mode!)
  CTRL_SET_PERF_PROFILE = 100,
  CTRL_SET_DIRECT_SCANOUT,
  CTRL_SET_GPU_POOL,
  CTRL_SET_KBD_BACKLIGHT,
  CTRL_SET_SCALE_MODE,
  CTRL_SET_MOUSE_SPEED,
  CTRL_SET_FAST_BOOT,
  CTRL_SET_SPLASH_LOGO,
  CTRL_SET_DEFAULT_TARGET,
  CTRL_SET_BOOT_TIMEOUT,
  CTRL_SET_SERIAL_DEBUG,
  CTRL_SET_USB_AUTO,
  CTRL_SET_EXT_USB_BOOT,
  CTRL_SET_ENTER_ONCE,
  CTRL_SET_VIRTUALIZATION,
  CTRL_SET_CSM_ENABLE,
  CTRL_SET_CSM_BOOT_MODE,
  CTRL_SET_CSM_TSO,
  CTRL_SET_CSM_HW_MMU,
  CTRL_SET_CSM_VCPUS,
  CTRL_SET_CSM_RAM,
  CTRL_SET_CSM_ISO,
  CTRL_SET_ARM_BOOT_ORDER,
  CTRL_SET_CSM_BOOT_ORDER,
  CTRL_SET_CSM_NIC,
  CTRL_SET_CSM_PXE,
  CTRL_SET_CSM_AUDIO,
  CTRL_SET_CSM_USB,
  CTRL_SET_CSM_FULL_HEIGHT_SCALE,
  CTRL_SET_UI_THEME,
  CTRL_SET_TBT_IOMMU,
  CTRL_SET_PCIE_REBAR,
  CTRL_SET_SECBOOT_MODE,
  CTRL_SET_SECBOOT_PROFILE,

  // Action Buttons
  CTRL_BTN_BOOT_UP = 200,
  CTRL_BTN_BOOT_DOWN,
  CTRL_BTN_BOOT_NOW,
  CTRL_BTN_LAUNCH_SHELL,
  CTRL_BTN_LAUNCH_CSM,
  CTRL_BTN_SCAN_USB,
  CTRL_BTN_SAVE_EXIT,
  CTRL_BTN_SAVE_ONLY,
  CTRL_BTN_DISCARD_EXIT,
  CTRL_BTN_LOAD_DEFAULTS,
  CTRL_BTN_SAVE_REBOOT,
  CTRL_BTN_POWER_OFF,
  CTRL_BTN_SECBOOT_ENROLL,
  CTRL_BTN_SECBOOT_CLEAR,

  CTRL_BOOT_ROW_BASE = 300
};

// ---------------------------------------------------------------------------
// Portable String / Memory Helpers
// ---------------------------------------------------------------------------
static VOID
BiosZero (
  VOID   *Ptr,
  UINTN  Size
  )
{
#ifdef AURORA_BIOS_HOST_TEST
  memset (Ptr, 0, Size);
#else
  ZeroMem (Ptr, Size);
#endif
}

static VOID
BiosCopy (
  VOID        *Dst,
  const VOID  *Src,
  UINTN       Size
  )
{
#ifdef AURORA_BIOS_HOST_TEST
  memcpy (Dst, Src, Size);
#else
  CopyMem (Dst, Src, Size);
#endif
}

static VOID
BiosStrCpy (
  char        *Dst,
  UINTN       DstSize,
  const char  *Src
  )
{
  UINTN  I = 0;

  if (Dst == NULL || DstSize == 0) {
    return;
  }
  if (Src != NULL) {
    while (I + 1 < DstSize && Src[I] != '\0') {
      Dst[I] = Src[I];
      I++;
    }
  }
  Dst[I] = '\0';
}

static VOID
BiosFmtU32 (
  char    *Dst,
  UINTN   DstSize,
  UINT32  Val
  )
{
  char   Tmp[16];
  UINTN  N = 0;
  UINTN  I = 0;

  if (DstSize == 0) {
    return;
  }
  if (Val == 0) {
    Tmp[N++] = '0';
  } else {
    while (Val > 0 && N < sizeof (Tmp)) {
      Tmp[N++] = (char)('0' + (Val % 10u));
      Val /= 10u;
    }
  }
  while (N > 0 && I + 1 < DstSize) {
    Dst[I++] = Tmp[--N];
  }
  Dst[I] = '\0';
}

static VOID
BiosFmtI32 (
  char   *Dst,
  UINTN  DstSize,
  INT32  Val
  )
{
  if (DstSize < 2) {
    if (DstSize == 1) Dst[0] = '\0';
    return;
  }
  if (Val < 0) {
    Dst[0] = '-';
    BiosFmtU32 (Dst + 1, DstSize - 1, (UINT32)(-(INT64)Val));
  } else {
    BiosFmtU32 (Dst, DstSize, (UINT32)Val);
  }
}

static VOID
BiosStrCat (
  char        *Dst,
  UINTN       DstSize,
  const char  *Src
  )
{
  UINTN  Len = 0;
  UINTN  I   = 0;

  if (Dst == NULL || Src == NULL || DstSize == 0) {
    return;
  }
  while (Len < DstSize && Dst[Len] != '\0') {
    Len++;
  }
  while (Len + 1 < DstSize && Src[I] != '\0') {
    Dst[Len++] = Src[I++];
  }
  if (Len < DstSize) {
    Dst[Len] = '\0';
  }
}

static BOOLEAN
BiosStrDiff (
  const char  *A,
  const char  *B,
  UINTN       MaxLen
  )
{
  UINTN  K;

  for (K = 0; K < MaxLen; K++) {
    if (A[K] != B[K]) {
      return TRUE;
    }
    if (A[K] == '\0') {
      return FALSE;
    }
  }
  return FALSE;
}

static VOID
BiosFmt2D (
  char    *Dst,
  UINT32  V
  )
{
  Dst[0] = (char)('0' + ((V / 10u) % 10u));
  Dst[1] = (char)('0' + (V % 10u));
  Dst[2] = '\0';
}

// ---------------------------------------------------------------------------
// Configuration CRC32
// ---------------------------------------------------------------------------
UINT32
AuroraBiosCrc32 (
  const VOID  *Data,
  UINTN       Length
  )
{
  const UINT8  *Bytes = (const UINT8 *)Data;
  UINT32       Crc    = 0xFFFFFFFFu;
  UINTN        I;
  UINT32       Bit;

  for (I = 0; I < Length; I++) {
    Crc ^= (UINT32)Bytes[I];
    for (Bit = 0; Bit < 8u; Bit++) {
      if ((Crc & 1u) != 0u) {
        Crc = (Crc >> 1) ^ 0xEDB88320u;
      } else {
        Crc >>= 1;
      }
    }
  }
  return ~Crc;
}

VOID
AuroraBiosConfigSetDefaults (
  AURORA_BIOS_CONFIG  *Cfg
  )
{
  BiosZero (Cfg, sizeof (*Cfg));
  Cfg->Magic              = AURORA_BIOS_CONFIG_MAGIC;
  Cfg->Version            = AURORA_BIOS_CONFIG_VERSION;
  Cfg->PerformanceProfile = AURORA_PROFILE_BALANCED;
  Cfg->BootTimeoutSec     = 4u;
  Cfg->FastBoot           = 0u;
  Cfg->BootSplashLogo     = 1u;
  Cfg->DefaultBootTarget  = AURORA_BOOT_TARGET_OS;
  Cfg->GpuLocalPoolEnable = 1u;
  Cfg->ConsoleScaleMode   = 2u;
  Cfg->MouseSpeed         = 5u;
  Cfg->SerialDebugLevel   = AURORA_DEBUG_INFO;
  Cfg->UsbHidAutoConnect  = 0u;
  Cfg->ExternalUsbBoot    = 0u;
  Cfg->EnterBiosOnce      = 0u;
  Cfg->KbdBacklightLevel  = 3u;  // 75% crisp keyboard glow by default
  Cfg->DirectScanout      = 1u;
  Cfg->VirtualizationEnable = 1u;
  Cfg->CsmEnable          = 0u;    // Disabled by default (opt-in via Aurora UEFI Setup)
  Cfg->CsmBootMode        = AURORA_CSM_MODE_AUTO;
  Cfg->CsmTsoEnable       = 1u;
  Cfg->CsmHwMmuEnable     = 1u;
  Cfg->CsmVcpuCount       = 0u;    // Auto (all discovered P-cores up to 4)
  Cfg->CsmRamMiB          = 2048u;
  Cfg->CsmIsoName[0]      = '\0';
  Cfg->CsmBootDeviceOrder = AURORA_CSM_BOOT_AUTO;
  Cfg->CsmNicEnable       = 1u;
  Cfg->CsmPxeEnable       = 1u;
  Cfg->CsmAudioEnable     = 1u;
  Cfg->CsmUsbEnable       = 1u;
  Cfg->ArmBootDeviceOrder = AURORA_ARM_BOOT_UEFI_ORDER;
  Cfg->ArmPreferredBootPath[0]  = '\0';
  Cfg->ArmPreferredBootLabel[0] = '\0';
  Cfg->UiTheme                  = AURORA_THEME_AURORA;
  Cfg->PcieResizableBar         = 1u;
  Cfg->TbtIommuMode             = AURORA_TBT_IOMMU_IDENTITY;
  Cfg->CsmFullHeightScale       = 1u;
  AuroraBiosConfigFinalize (Cfg);
}

VOID
AuroraBiosConfigFinalize (
  AURORA_BIOS_CONFIG  *Cfg
  )
{
  Cfg->Magic   = AURORA_BIOS_CONFIG_MAGIC;
  Cfg->Version = AURORA_BIOS_CONFIG_VERSION;
  Cfg->Crc32   = 0u;
  Cfg->Crc32   = AuroraBiosCrc32 (Cfg, AURORA_OFFSET_OF (AURORA_BIOS_CONFIG, Crc32));
}

BOOLEAN
AuroraBiosConfigValidate (
  const AURORA_BIOS_CONFIG  *Cfg
  )
{
  UINT32  Expected;

  if (Cfg == NULL) {
    return FALSE;
  }
  if (Cfg->Magic != AURORA_BIOS_CONFIG_MAGIC || Cfg->Version != AURORA_BIOS_CONFIG_VERSION) {
    return FALSE;
  }
  Expected = AuroraBiosCrc32 (Cfg, AURORA_OFFSET_OF (AURORA_BIOS_CONFIG, Crc32));
  if (Expected != Cfg->Crc32) {
    return FALSE;
  }
  if (Cfg->PerformanceProfile > AURORA_PROFILE_QUIET ||
      Cfg->BootTimeoutSec > 10u ||
      Cfg->FastBoot > 1u ||
      Cfg->BootSplashLogo > 1u ||
      Cfg->DefaultBootTarget > AURORA_BOOT_TARGET_CSM ||
      Cfg->GpuLocalPoolEnable > 1u ||
      Cfg->ConsoleScaleMode < 1u || Cfg->ConsoleScaleMode > 2u ||
      Cfg->MouseSpeed < 1u || Cfg->MouseSpeed > 10u ||
      Cfg->SerialDebugLevel > AURORA_DEBUG_VERBOSE ||
      Cfg->UsbHidAutoConnect > 1u ||
      Cfg->ExternalUsbBoot > 1u ||
      Cfg->EnterBiosOnce > 1u ||
      Cfg->KbdBacklightLevel > 4u ||
      Cfg->DirectScanout > 1u ||
      Cfg->VirtualizationEnable > 1u ||
      Cfg->CsmEnable > 1u ||
      Cfg->CsmBootMode > AURORA_CSM_MODE_UEFI_IA32 ||
      Cfg->CsmTsoEnable > 1u ||
      Cfg->CsmHwMmuEnable > 1u ||
      (Cfg->CsmVcpuCount != 0u && Cfg->CsmVcpuCount != 1u && Cfg->CsmVcpuCount != 2u && Cfg->CsmVcpuCount != 4u) ||
      Cfg->CsmRamMiB < 256u || Cfg->CsmRamMiB > 4096u ||
      Cfg->CsmBootDeviceOrder > AURORA_CSM_BOOT_PXE ||
      Cfg->CsmNicEnable > 1u ||
      Cfg->CsmPxeEnable > 1u ||
      Cfg->CsmAudioEnable > 1u ||
      Cfg->CsmUsbEnable > 1u ||
      Cfg->ArmBootDeviceOrder > AURORA_ARM_BOOT_PXE ||
      Cfg->UiTheme >= AURORA_THEME_COUNT ||
      Cfg->PcieResizableBar > 1u ||
      Cfg->TbtIommuMode >= AURORA_TBT_IOMMU_COUNT ||
      Cfg->CsmFullHeightScale > 1u) {
    return FALSE;
  }
  return TRUE;
}

UINT32
AuroraBiosCountModified (
  const AURORA_BIOS_STATE  *State
  )
{
  UINT32                     Count = 0;
  const AURORA_BIOS_CONFIG   *A    = &State->Config;
  const AURORA_BIOS_CONFIG   *B    = &State->SavedConfig;

  if (A->PerformanceProfile != B->PerformanceProfile) Count++;
  if (A->BootTimeoutSec != B->BootTimeoutSec)         Count++;
  if (A->FastBoot != B->FastBoot)                     Count++;
  if (A->BootSplashLogo != B->BootSplashLogo)         Count++;
  if (A->DefaultBootTarget != B->DefaultBootTarget)   Count++;
  if (A->GpuLocalPoolEnable != B->GpuLocalPoolEnable) Count++;
  if (A->ConsoleScaleMode != B->ConsoleScaleMode)     Count++;
  if (A->MouseSpeed != B->MouseSpeed)                 Count++;
  if (A->SerialDebugLevel != B->SerialDebugLevel)     Count++;
  if (A->UsbHidAutoConnect != B->UsbHidAutoConnect)   Count++;
  if (A->ExternalUsbBoot != B->ExternalUsbBoot)       Count++;
  if (A->EnterBiosOnce != B->EnterBiosOnce)           Count++;
  if (A->KbdBacklightLevel != B->KbdBacklightLevel)   Count++;
  if (A->DirectScanout != B->DirectScanout)           Count++;
  if (A->VirtualizationEnable != B->VirtualizationEnable) Count++;
  if (A->CsmEnable != B->CsmEnable)                       Count++;
  if (A->CsmBootMode != B->CsmBootMode)                   Count++;
  if (A->CsmTsoEnable != B->CsmTsoEnable)                 Count++;
  if (A->CsmHwMmuEnable != B->CsmHwMmuEnable)             Count++;
  if (A->CsmVcpuCount != B->CsmVcpuCount)                 Count++;
  if (A->CsmRamMiB != B->CsmRamMiB)                       Count++;
  if (BiosStrDiff (A->CsmIsoName, B->CsmIsoName, sizeof (A->CsmIsoName))) Count++;
  if (A->CsmBootDeviceOrder != B->CsmBootDeviceOrder)     Count++;
  if (A->CsmNicEnable != B->CsmNicEnable)                 Count++;
  if (A->CsmPxeEnable != B->CsmPxeEnable)                 Count++;
  if (A->CsmAudioEnable != B->CsmAudioEnable)             Count++;
  if (A->CsmUsbEnable != B->CsmUsbEnable)                 Count++;
  if (A->ArmBootDeviceOrder != B->ArmBootDeviceOrder)     Count++;
  if (BiosStrDiff (A->ArmPreferredBootPath, B->ArmPreferredBootPath, sizeof (A->ArmPreferredBootPath))) Count++;
  if (BiosStrDiff (A->ArmPreferredBootLabel, B->ArmPreferredBootLabel, sizeof (A->ArmPreferredBootLabel))) Count++;
  if (A->UiTheme != B->UiTheme)                           Count++;
  if (A->PcieResizableBar != B->PcieResizableBar)         Count++;
  if (A->TbtIommuMode != B->TbtIommuMode)                 Count++;
  if (A->CsmFullHeightScale != B->CsmFullHeightScale)     Count++;
  if (State->BootOrderDirty)                          Count++;
  return Count;
}

VOID
AuroraBiosSyncPreferredArmBoot (
  AURORA_BIOS_STATE  *State
  )
{
  const AURORA_BOOT_ENTRY  *Top;

  if (State == NULL || State->BootEntryCount == 0u) {
    return;
  }

  Top = &State->BootEntries[0];
  if (Top->LoaderPath[0] != '\0') {
    BiosStrCpy (State->Config.ArmPreferredBootPath, sizeof (State->Config.ArmPreferredBootPath), Top->LoaderPath);
    BiosStrCpy (State->Config.ArmPreferredBootLabel, sizeof (State->Config.ArmPreferredBootLabel), Top->Description);
  } else if (Top->MediaKind == AURORA_MEDIA_PXE) {
    State->Config.ArmPreferredBootPath[0] = '\0';
    BiosStrCpy (State->Config.ArmPreferredBootLabel, sizeof (State->Config.ArmPreferredBootLabel), Top->Description);
    if (State->BootOrderDirty) {
      State->Config.ArmBootDeviceOrder = AURORA_ARM_BOOT_PXE;
    }
  } else if (!Top->IsShell && Top->MediaKind != AURORA_MEDIA_SHELL && Top->MediaKind != AURORA_MEDIA_CSM) {
    State->Config.ArmPreferredBootPath[0] = '\0';
    BiosStrCpy (State->Config.ArmPreferredBootLabel, sizeof (State->Config.ArmPreferredBootLabel), Top->Description);
  }
}

// ---------------------------------------------------------------------------
// Dirty Rect & State Management
// ---------------------------------------------------------------------------
static VOID
MarkDirtyRect (
  AURORA_BIOS_STATE  *State,
  INT32              X0,
  INT32              Y0,
  INT32              X1,
  INT32              Y1
  )
{
  if (X0 < 0) X0 = 0;
  if (Y0 < 0) Y0 = 0;
  if (X1 > State->Width)  X1 = State->Width;
  if (Y1 > State->Height) Y1 = State->Height;
  if (X0 >= X1 || Y0 >= Y1) {
    return;
  }
  if (!State->Dirty.Valid) {
    State->Dirty.Valid = TRUE;
    State->Dirty.MinX  = X0;
    State->Dirty.MinY  = Y0;
    State->Dirty.MaxX  = X1;
    State->Dirty.MaxY  = Y1;
  } else {
    if (X0 < State->Dirty.MinX) State->Dirty.MinX = X0;
    if (Y0 < State->Dirty.MinY) State->Dirty.MinY = Y0;
    if (X1 > State->Dirty.MaxX) State->Dirty.MaxX = X1;
    if (Y1 > State->Dirty.MaxY) State->Dirty.MaxY = Y1;
  }
}

static VOID
MarkFullDirty (
  AURORA_BIOS_STATE  *State
  )
{
  State->FullRedrawNeeded = TRUE;
  MarkDirtyRect (State, 0, 0, State->Width, State->Height);
}

VOID
AuroraBiosSetStatus (
  AURORA_BIOS_STATE  *State,
  const char         *Message,
  UINT32             ColorRgb
  )
{
  BiosStrCpy (State->StatusMsg, sizeof (State->StatusMsg), Message);
  State->StatusColor = ColorRgb;
  MarkFullDirty (State);
}

VOID
AuroraBiosStateInit (
  AURORA_BIOS_STATE  *State,
  INT32              GopWidth,
  INT32              GopHeight
  )
{
  BiosZero (State, sizeof (*State));

  // On Apple Silicon notched Retina panels (e.g. 2560x1664 = 64px notch + 2560x1600,
  // 2880x1864 = 64px notch + 2880x1800, 3024x1964 = 74px notch + 3024x1890,
  // 3456x2234 = 74px notch + 3456x2160), keep the notch strip pure black so the
  // entire BIOS header sits cleanly below the notch!
  State->TopInsetPx = 0;
  if ((GopWidth == 2560 && GopHeight == 1664) ||
      (GopWidth == 2880 && GopHeight == 1864)) {
    State->TopInsetPx = 64;
  } else if ((GopWidth == 3024 && GopHeight == 1964) ||
             (GopWidth == 3456 && GopHeight == 2234)) {
    State->TopInsetPx = 74;
  } else if (GopHeight > 1600 && (GopHeight % 100) != 0 && (GopHeight % 64) == 0) {
    State->TopInsetPx = 64;
  }

  {
    INT32  UsableH = GopHeight - State->TopInsetPx;
    if (GopWidth >= 2000 && UsableH >= 1200) {
      State->UiScale = 2;
      State->Width   = GopWidth / 2;
      State->Height  = UsableH / 2;
    } else {
      State->UiScale = 1;
      State->Width   = (GopWidth >= 640) ? GopWidth : 1280;
      State->Height  = (UsableH >= 480) ? UsableH : 800;
    }
  }

  AuroraBiosConfigSetDefaults (&State->Config);
  BiosCopy (&State->SavedConfig, &State->Config, sizeof (State->Config));

  State->Info.GopWidth  = (UINT32)GopWidth;
  State->Info.GopHeight = (UINT32)GopHeight;
  State->Info.GopBpp    = 32u;
  BiosStrCpy (State->Info.PlatformName, sizeof (State->Info.PlatformName), "Apple Silicon Mac");
  BiosStrCpy (State->Info.SocName, sizeof (State->Info.SocName), "Apple Silicon");
  BiosStrCpy (State->Info.SocShortName, sizeof (State->Info.SocShortName), "Apple Silicon");
  BiosStrCpy (State->Info.GpuName, sizeof (State->Info.GpuName), "Apple Silicon GPU");
  BiosStrCpy (State->Info.StorageName, sizeof (State->Info.StorageName), "Apple ANS2");
  BiosStrCpy (State->Info.InputBusName, sizeof (State->Info.InputBusName), "DockChannel CH1");
  BiosStrCpy (State->Info.DisplayPanelName, sizeof (State->Info.DisplayPanelName), "DCP Retina");
  BiosStrCpy (State->Info.FirmwareVersion, sizeof (State->Info.FirmwareVersion), "Aurora Mu 2026");
  BiosStrCpy (State->Info.MtpFwSource, sizeof (State->Info.MtpFwSource), "NONE");
  BiosStrCpy (State->Info.ExternalGpuName, sizeof (State->Info.ExternalGpuName), "None Connected");
  State->Info.SetupMode      = TRUE;
  State->Info.SecureBootMode = AURORA_SECBOOT_MODE_DISABLED;
  State->Info.KeyProfile     = AURORA_SECBOOT_PROFILE_MS_AND_3P;
  BiosStrCpy (State->Info.SepDigestPrefix, sizeof (State->Info.SepDigestPrefix), "N/A");

  State->Mode           = AURORA_MODE_EASY;
  State->ActiveTab      = AURORA_TAB_TWEAKER;
  State->FocusedCtrlIdx = -1;
  State->HoveredCtrlIdx = -1;
  State->MouseX         = State->Width / 2;
  State->MouseY         = State->Height / 2;
  State->PrevMouseX     = State->MouseX;
  State->PrevMouseY     = State->MouseY;
  State->MouseVisible   = TRUE;

  AuroraBiosSetStatus (
    State,
    "Ready  |  Use Trackpad / Mouse or Keyboard (F2: Easy/Advanced Mode, F10: Save & Exit)",
    GetTheme (State)->TextSec
    );
  AuroraBiosBuildLayout (State);
  MarkFullDirty (State);
}

// First body control index in Advanced Mode: 2 mode tabs + 6 utility buttons + AURORA_TAB_COUNT sub-tabs
#define AURORA_ADV_FIRST_BODY_CTRL  (8 + (INT32)AURORA_TAB_COUNT)

// ---------------------------------------------------------------------------
// Layout Builder (Gigabyte 1:1 Easy Mode & Advanced Mode Geometry)
// ---------------------------------------------------------------------------
static VOID
AddCtrl (
  AURORA_BIOS_STATE  *State,
  INT32              X,
  INT32              Y,
  INT32              W,
  INT32              H,
  AURORA_CTRL_KIND   Kind,
  UINT32             Id,
  UINT32             Param
  )
{
  if (State->ControlCount >= AURORA_BIOS_MAX_CONTROLS) {
    return;
  }
  AURORA_UI_RECT  *R = &State->Controls[State->ControlCount++];
  R->X     = X;
  R->Y     = Y;
  R->W     = W;
  R->H     = H;
  R->Kind  = Kind;
  R->Id    = Id;
  R->Param = Param;
}

VOID
AuroraBiosBuildLayout (
  AURORA_BIOS_STATE  *State
  )
{
  INT32  W = State->Width;
  INT32  H = State->Height;
  INT32  U;

  State->ControlCount = 0;

  // 1. Top slanted Mode Tabs: EASY MODE / ADVANCED MODE (1:1 Gigabyte header)
  {
    INT32  TabW   = 226;
    INT32  TabH   = 38;
    INT32  StartX = (W / 2) - 48;
    AddCtrl (State, StartX, 5, TabW, TabH, AURORA_CTRL_MODE_TAB, CTRL_MODE_EASY, AURORA_MODE_EASY);
    AddCtrl (State, StartX + TabW + 12, 5, TabW, TabH, AURORA_CTRL_MODE_TAB, CTRL_MODE_ADVANCED, AURORA_MODE_ADVANCED);
  }

  // 2. Utility Action Strip (6 metallic beveled buttons across full width)
  {
    static const UINT32  UtilIds[6] = {
      CTRL_UTIL_HELP, CTRL_UTIL_INPUT, CTRL_UTIL_DEFAULTS,
      CTRL_UTIL_SAVE_EXIT, CTRL_UTIL_SHELL, CTRL_UTIL_BOOT_OS
    };
    INT32  Gap  = 12;
    INT32  BtnW = (W - 48 - 5 * Gap) / 6;
    for (U = 0; U < 6; U++) {
      AddCtrl (State, 24 + U * (BtnW + Gap), 66, BtnW, 28, AURORA_CTRL_UTIL_BTN, UtilIds[U], (UINT32)U);
    }
  }

  if (State->Mode == AURORA_MODE_EASY) {
    // Left Column: Memory & Display dropdown controls (bottom half of left col)
    INT32  LeftW   = 316;
    INT32  RowH    = (H >= 780) ? 30 : 27;
    INT32  DropH   = (H >= 780) ? 24 : 22;
    INT32  DropY   = (H >= 780) ? (H - 238) : (H - 216);
    AddCtrl (State, 34, DropY + 0 * RowH, LeftW - 20, DropH, AURORA_CTRL_CHOICE, CTRL_SET_PERF_PROFILE, 0);
    AddCtrl (State, 34, DropY + 1 * RowH, LeftW - 20, DropH, AURORA_CTRL_CHOICE, CTRL_SET_KBD_BACKLIGHT, 0);
    AddCtrl (State, 34, DropY + 2 * RowH, LeftW - 20, DropH, AURORA_CTRL_CHOICE, CTRL_SET_GPU_POOL, 0);
    AddCtrl (State, 34, DropY + 3 * RowH, LeftW - 20, DropH, AURORA_CTRL_CHOICE, CTRL_SET_SCALE_MODE, 0);
    AddCtrl (State, 34, DropY + 4 * RowH, LeftW - 20, DropH, AURORA_CTRL_CHOICE, CTRL_SET_MOUSE_SPEED, 0);
    AddCtrl (State, 34, DropY + 5 * RowH, LeftW - 20, DropH, AURORA_CTRL_CHOICE, CTRL_SET_UI_THEME, 0);

    // Top-Right Card: Aurora PerfDrive (5 Gigabyte orange toggle switches)
    {
      INT32  PdX = W - 324;
      INT32  PdW = 300;
      INT32  PdY = 152;
      AddCtrl (State, PdX + 10, PdY + 0 * 29, PdW - 20, 24, AURORA_CTRL_TOGGLE, CTRL_SET_VIRTUALIZATION, 0);
      AddCtrl (State, PdX + 10, PdY + 1 * 29, PdW - 20, 24, AURORA_CTRL_TOGGLE, CTRL_SET_DIRECT_SCANOUT, 0);
      AddCtrl (State, PdX + 10, PdY + 2 * 29, PdW - 20, 24, AURORA_CTRL_TOGGLE, CTRL_SET_FAST_BOOT, 0);
      AddCtrl (State, PdX + 10, PdY + 3 * 29, PdW - 20, 24, AURORA_CTRL_TOGGLE, CTRL_SET_SPLASH_LOGO, 0);
      AddCtrl (State, PdX + 10, PdY + 4 * 29, PdW - 20, 24, AURORA_CTRL_TOGGLE, CTRL_SET_EXT_USB_BOOT, 0);
    }

    // Middle Row: Power & Thermal button + Boot Sequence rows
    {
      INT32  MidX  = 360;
      INT32  MidY  = 338;
      INT32  MidH  = 196;
      INT32  Col1W = 300;
      INT32  BootX = W - 324;
      INT32  BootW = 300;
      UINT32 MaxVis = (State->BootEntryCount < 4u) ? State->BootEntryCount : 4u;
      UINT32 B;

      AddCtrl (State, MidX + 16, MidY + MidH - 58, Col1W - 32, 40, AURORA_CTRL_BUTTON, CTRL_EASY_POWER_BTN, 0);
      for (B = 0; B < MaxVis; B++) {
        AddCtrl (State, BootX + 10, MidY + 72 + (INT32)B * 28, BootW - 20, 24, AURORA_CTRL_BOOT_ROW, CTRL_BOOT_ROW_BASE + B, B);
      }
    }

    // Bottom Wide Card: Quick Access (3 header buttons + 2x3 quick controls)
    {
      INT32  QaX   = 360;
      INT32  QaW   = W - QaX - 24;
      INT32  QaY   = 568;
      INT32  ColW  = (QaW - 40) / 3;
      INT32  BtnY  = QaY + 14;
      INT32  Row1Y = QaY + 66;
      INT32  Row2Y = QaY + 114;

      AddCtrl (State, QaX + 12 + 0 * (ColW + 8), BtnY, ColW, 28, AURORA_CTRL_BUTTON, CTRL_EASY_QA_SHELL, 0);
      AddCtrl (State, QaX + 12 + 1 * (ColW + 8), BtnY, ColW, 28, AURORA_CTRL_BUTTON, CTRL_EASY_QA_SYSINFO, 0);
      AddCtrl (State, QaX + 12 + 2 * (ColW + 8), BtnY, ColW, 28, AURORA_CTRL_BUTTON, CTRL_EASY_QA_BOOT, 0);

      // Row 1 controls
      AddCtrl (State, QaX + 12 + 0 * (ColW + 8), Row1Y, ColW, 28, AURORA_CTRL_TOGGLE, CTRL_SET_ENTER_ONCE, 0);
      AddCtrl (State, QaX + 12 + 1 * (ColW + 8), Row1Y, ColW, 28, AURORA_CTRL_CHOICE, CTRL_SET_DEFAULT_TARGET, 0);
      AddCtrl (State, QaX + 12 + 2 * (ColW + 8), Row1Y, ColW, 28, AURORA_CTRL_CHOICE, CTRL_SET_SERIAL_DEBUG, 0);

      // Row 2 controls
      AddCtrl (State, QaX + 12 + 0 * (ColW + 8), Row2Y, ColW, 28, AURORA_CTRL_TOGGLE, CTRL_SET_USB_AUTO, 0);
      AddCtrl (State, QaX + 12 + 1 * (ColW + 8), Row2Y, ColW, 28, AURORA_CTRL_CHOICE, CTRL_SET_BOOT_TIMEOUT, 0);
      AddCtrl (State, QaX + 12 + 2 * (ColW + 8), Row2Y, ColW, 28, AURORA_CTRL_TOGGLE, CTRL_SET_CSM_ENABLE, 0);
    }
  } else {
    // ADVANCED MODE: 6 horizontal Gigabyte sub-tabs (Tweaker | Settings | Security | System Info. | Boot | Save & Exit)
    INT32  SubY   = 106;
    INT32  SubW   = 142;
    INT32  PaneX  = 24;
    INT32  PaneW  = W - 384;
    INT32  RowY   = 166;
    INT32  RowH   = 42;

    for (U = 0; U < (INT32)AURORA_TAB_COUNT; U++) {
      AddCtrl (State, 24 + U * (SubW + 8), SubY, SubW, 30, AURORA_CTRL_TAB, CTRL_ADV_TAB_BASE + (UINT32)U, (UINT32)U);
    }

    switch (State->ActiveTab) {
      case AURORA_TAB_TWEAKER:
        AddCtrl (State, PaneX + 12, RowY + 0 * RowH, PaneW - 24, 34, AURORA_CTRL_CHOICE, CTRL_SET_PERF_PROFILE, 0);
        AddCtrl (State, PaneX + 12, RowY + 1 * RowH, PaneW - 24, 34, AURORA_CTRL_TOGGLE, CTRL_SET_DIRECT_SCANOUT, 0);
        AddCtrl (State, PaneX + 12, RowY + 2 * RowH, PaneW - 24, 34, AURORA_CTRL_TOGGLE, CTRL_SET_GPU_POOL, 0);
        AddCtrl (State, PaneX + 12, RowY + 3 * RowH, PaneW - 24, 34, AURORA_CTRL_CHOICE, CTRL_SET_KBD_BACKLIGHT, 0);
        AddCtrl (State, PaneX + 12, RowY + 4 * RowH, PaneW - 24, 34, AURORA_CTRL_CHOICE, CTRL_SET_SCALE_MODE, 0);
        AddCtrl (State, PaneX + 12, RowY + 5 * RowH, PaneW - 24, 34, AURORA_CTRL_CHOICE, CTRL_SET_MOUSE_SPEED, 0);
        AddCtrl (State, PaneX + 12, RowY + 6 * RowH, PaneW - 24, 34, AURORA_CTRL_TOGGLE, CTRL_SET_SPLASH_LOGO, 0);
        AddCtrl (State, PaneX + 12, RowY + 7 * RowH, PaneW - 24, 34, AURORA_CTRL_TOGGLE, CTRL_SET_VIRTUALIZATION, 0);
        AddCtrl (State, PaneX + 12, RowY + 8 * RowH, PaneW - 24, 34, AURORA_CTRL_CHOICE, CTRL_SET_UI_THEME, 0);
        break;

      case AURORA_TAB_SETTINGS: {
        INT32  SetRowY = 158;
        INT32  SetStep = 33;
        INT32  SetRowH = 28;
        INT32  TbtGrpY = SetRowY + 5 * SetStep + 33;  // 356: divider + "Thunderbolt / PCIe eGPU (IOMMU & ReBAR)"
        INT32  CsmGrpY = TbtGrpY + 2 * SetStep + 33;  // 455: divider + "CSM Guest Peripherals & Networking"
        INT32  BtnY    = H - 102;
        AddCtrl (State, PaneX + 12, SetRowY + 0 * SetStep, PaneW - 24, SetRowH, AURORA_CTRL_CHOICE, CTRL_SET_SERIAL_DEBUG, 0);
        AddCtrl (State, PaneX + 12, SetRowY + 1 * SetStep, PaneW - 24, SetRowH, AURORA_CTRL_TOGGLE, CTRL_SET_USB_AUTO, 0);
        AddCtrl (State, PaneX + 12, SetRowY + 2 * SetStep, PaneW - 24, SetRowH, AURORA_CTRL_TOGGLE, CTRL_SET_EXT_USB_BOOT, 0);
        AddCtrl (State, PaneX + 12, SetRowY + 3 * SetStep, PaneW - 24, SetRowH, AURORA_CTRL_TOGGLE, CTRL_SET_FAST_BOOT, 0);
        AddCtrl (State, PaneX + 12, SetRowY + 4 * SetStep, PaneW - 24, SetRowH, AURORA_CTRL_TOGGLE, CTRL_SET_ENTER_ONCE, 0);
        AddCtrl (State, PaneX + 12, TbtGrpY + 0 * SetStep, PaneW - 24, SetRowH, AURORA_CTRL_CHOICE, CTRL_SET_TBT_IOMMU, 0);
        AddCtrl (State, PaneX + 12, TbtGrpY + 1 * SetStep, PaneW - 24, SetRowH, AURORA_CTRL_TOGGLE, CTRL_SET_PCIE_REBAR, 0);
        AddCtrl (State, PaneX + 12, CsmGrpY + 0 * SetStep, PaneW - 24, SetRowH, AURORA_CTRL_TOGGLE, CTRL_SET_CSM_NIC, 0);
        AddCtrl (State, PaneX + 12, CsmGrpY + 1 * SetStep, PaneW - 24, SetRowH, AURORA_CTRL_TOGGLE, CTRL_SET_CSM_PXE, 0);
        AddCtrl (State, PaneX + 12, CsmGrpY + 2 * SetStep, PaneW - 24, SetRowH, AURORA_CTRL_TOGGLE, CTRL_SET_CSM_AUDIO, 0);
        AddCtrl (State, PaneX + 12, CsmGrpY + 3 * SetStep, PaneW - 24, SetRowH, AURORA_CTRL_TOGGLE, CTRL_SET_CSM_USB, 0);
        AddCtrl (State, PaneX + 12, CsmGrpY + 4 * SetStep, PaneW - 24, SetRowH, AURORA_CTRL_TOGGLE, CTRL_SET_CSM_FULL_HEIGHT_SCALE, 0);
        AddCtrl (State, PaneX + 12, BtnY, 280, 34, AURORA_CTRL_BUTTON, CTRL_BTN_SCAN_USB, 0);
        AddCtrl (State, PaneX + 308, BtnY, 280, 34, AURORA_CTRL_BUTTON, CTRL_BTN_LOAD_DEFAULTS, 0);
        break;
      }

      case AURORA_TAB_SECURITY: {
        INT32  SecCtrlY = 456;
        INT32  SecStep  = 40;
        INT32  SecBtnY  = H - 102;
        AddCtrl (State, PaneX + 12, SecCtrlY + 0 * SecStep, PaneW - 24, 34, AURORA_CTRL_CHOICE, CTRL_SET_SECBOOT_MODE, 0);
        AddCtrl (State, PaneX + 12, SecCtrlY + 1 * SecStep, PaneW - 24, 34, AURORA_CTRL_CHOICE, CTRL_SET_SECBOOT_PROFILE, 0);
        AddCtrl (State, PaneX + 12,  SecBtnY, 380, 36, AURORA_CTRL_BUTTON, CTRL_BTN_SECBOOT_ENROLL, 0);
        AddCtrl (State, PaneX + 408, SecBtnY, 404, 36, AURORA_CTRL_BUTTON, CTRL_BTN_SECBOOT_CLEAR, 0);
        break;
      }

      case AURORA_TAB_SYSINFO:
        AddCtrl (State, PaneX + 12, H - 102, 240, 34, AURORA_CTRL_BUTTON, CTRL_BTN_SCAN_USB, 0);
        AddCtrl (State, PaneX + 268, H - 102, 240, 34, AURORA_CTRL_BUTTON, CTRL_BTN_LAUNCH_SHELL, 0);
        break;

      case AURORA_TAB_BOOT: {
        INT32   BootRowY = 156;
        INT32   BootStep = 30;
        INT32   BootRowH = 26;
        INT32   ListY    = BootRowY + 11 * BootStep + 34;  // 520
        INT32   ListStep = 30;
        INT32   BtnY     = H - 96;
        INT32   AvailH   = BtnY - 8 - ListY;
        UINT32  CapVis   = (AvailH >= ListStep) ? (UINT32)(AvailH / ListStep) : 1u;
        UINT32  MaxVis;
        UINT32  BaseIdx  = 0u;
        UINT32  B;
        if (CapVis > 8u) {
          CapVis = 8u;
        }
        MaxVis = (State->BootEntryCount < CapVis) ? State->BootEntryCount : CapVis;
        if (State->BootEntryCount > CapVis && State->SelectedBootIdx >= CapVis) {
          BaseIdx = State->SelectedBootIdx - CapVis + 1u;
          if (BaseIdx + MaxVis > State->BootEntryCount) {
            BaseIdx = State->BootEntryCount - MaxVis;
          }
        }
        AddCtrl (State, PaneX + 12, BootRowY +  0 * BootStep, PaneW - 24, BootRowH, AURORA_CTRL_CHOICE, CTRL_SET_DEFAULT_TARGET, 0);
        AddCtrl (State, PaneX + 12, BootRowY +  1 * BootStep, PaneW - 24, BootRowH, AURORA_CTRL_CHOICE, CTRL_SET_ARM_BOOT_ORDER, 0);
        AddCtrl (State, PaneX + 12, BootRowY +  2 * BootStep, PaneW - 24, BootRowH, AURORA_CTRL_CHOICE, CTRL_SET_BOOT_TIMEOUT, 0);
        AddCtrl (State, PaneX + 12, BootRowY +  3 * BootStep, PaneW - 24, BootRowH, AURORA_CTRL_TOGGLE, CTRL_SET_CSM_ENABLE, 0);
        AddCtrl (State, PaneX + 12, BootRowY +  4 * BootStep, PaneW - 24, BootRowH, AURORA_CTRL_CHOICE, CTRL_SET_CSM_BOOT_ORDER, 0);
        AddCtrl (State, PaneX + 12, BootRowY +  5 * BootStep, PaneW - 24, BootRowH, AURORA_CTRL_CHOICE, CTRL_SET_CSM_BOOT_MODE, 0);
        AddCtrl (State, PaneX + 12, BootRowY +  6 * BootStep, PaneW - 24, BootRowH, AURORA_CTRL_TOGGLE, CTRL_SET_CSM_TSO, 0);
        AddCtrl (State, PaneX + 12, BootRowY +  7 * BootStep, PaneW - 24, BootRowH, AURORA_CTRL_TOGGLE, CTRL_SET_CSM_HW_MMU, 0);
        AddCtrl (State, PaneX + 12, BootRowY +  8 * BootStep, PaneW - 24, BootRowH, AURORA_CTRL_CHOICE, CTRL_SET_CSM_VCPUS, 0);
        AddCtrl (State, PaneX + 12, BootRowY +  9 * BootStep, PaneW - 24, BootRowH, AURORA_CTRL_CHOICE, CTRL_SET_CSM_RAM, 0);
        AddCtrl (State, PaneX + 12, BootRowY + 10 * BootStep, PaneW - 24, BootRowH, AURORA_CTRL_CHOICE, CTRL_SET_CSM_ISO, 0);
        for (B = 0; B < MaxVis; B++) {
          AddCtrl (State, PaneX + 12, ListY + (INT32)B * ListStep, PaneW - 24, 26, AURORA_CTRL_BOOT_ROW, CTRL_BOOT_ROW_BASE + B, BaseIdx + B);
        }
        AddCtrl (State, PaneX + 12,  BtnY, 136, 32, AURORA_CTRL_BUTTON, CTRL_BTN_BOOT_UP, 0);
        AddCtrl (State, PaneX + 158, BtnY, 136, 32, AURORA_CTRL_BUTTON, CTRL_BTN_BOOT_DOWN, 0);
        AddCtrl (State, PaneX + 304, BtnY, 186, 32, AURORA_CTRL_BUTTON, CTRL_BTN_BOOT_NOW, 0);
        AddCtrl (State, PaneX + 500, BtnY, 174, 32, AURORA_CTRL_BUTTON, CTRL_BTN_LAUNCH_CSM, 0);
        AddCtrl (State, PaneX + 684, BtnY, 174, 32, AURORA_CTRL_BUTTON, CTRL_BTN_LAUNCH_SHELL, 0);
        break;
      }

      case AURORA_TAB_EXIT:
        AddCtrl (State, PaneX + 12, RowY + 0 * 48, PaneW - 24, 38, AURORA_CTRL_BUTTON, CTRL_BTN_SAVE_EXIT, 0);
        AddCtrl (State, PaneX + 12, RowY + 1 * 48, PaneW - 24, 38, AURORA_CTRL_BUTTON, CTRL_BTN_SAVE_ONLY, 0);
        AddCtrl (State, PaneX + 12, RowY + 2 * 48, PaneW - 24, 38, AURORA_CTRL_BUTTON, CTRL_BTN_DISCARD_EXIT, 0);
        AddCtrl (State, PaneX + 12, RowY + 3 * 48, PaneW - 24, 38, AURORA_CTRL_BUTTON, CTRL_BTN_LOAD_DEFAULTS, 0);
        AddCtrl (State, PaneX + 12, RowY + 4 * 48, PaneW - 24, 38, AURORA_CTRL_BUTTON, CTRL_BTN_SAVE_REBOOT, 0);
        AddCtrl (State, PaneX + 12, RowY + 5 * 48, PaneW - 24, 38, AURORA_CTRL_BUTTON, CTRL_BTN_POWER_OFF, 0);
        break;

      default:
        break;
    }
  }

  if (State->FocusedCtrlIdx >= State->ControlCount) {
    State->FocusedCtrlIdx = (State->ControlCount > 8) ? 8 : (State->ControlCount - 1);
  }
}

// ---------------------------------------------------------------------------
// Control Activation & Adjustment
// ---------------------------------------------------------------------------
static VOID
SwapBootEntries (
  AURORA_BIOS_STATE  *State,
  UINT32             A,
  UINT32             B
  )
{
  AURORA_BOOT_ENTRY  Tmp;

  if (A >= State->BootEntryCount || B >= State->BootEntryCount || A == B) {
    return;
  }
  BiosCopy (&Tmp, &State->BootEntries[A], sizeof (Tmp));
  BiosCopy (&State->BootEntries[A], &State->BootEntries[B], sizeof (Tmp));
  BiosCopy (&State->BootEntries[B], &Tmp, sizeof (Tmp));
  State->SelectedBootIdx = B;
  State->BootOrderDirty  = TRUE;
  AuroraBiosSyncPreferredArmBoot (State);
  State->PendingAction   = AURORA_ACTION_REORDER_BOOT;
  AuroraBiosBuildLayout (State);
  AuroraBiosSetStatus (State, "Boot sequence updated (Press F10 to Save & Exit)", GetTheme (State)->AccentHi);
}

static BOOLEAN
IsSecureBootEnforced (
  const AURORA_BIOS_STATE  *State
  )
{
  return (State->Info.SecureBootEnabled || State->Info.SecureBootMode == AURORA_SECBOOT_MODE_ENFORCE);
}

static VOID
ActivateControl (
  AURORA_BIOS_STATE  *State,
  INT32              CtrlIdx,
  INT32              Dir
  )
{
  const AURORA_BIOS_THEME_PALETTE  *T;

  if (CtrlIdx < 0 || CtrlIdx >= State->ControlCount) {
    return;
  }
  T = GetTheme (State);
  AURORA_UI_RECT  *R = &State->Controls[CtrlIdx];

  switch (R->Id) {
    case CTRL_MODE_EASY:
      if (State->Mode != AURORA_MODE_EASY) {
        State->Mode           = AURORA_MODE_EASY;
        State->FocusedCtrlIdx = 8;
        State->HoveredCtrlIdx = -1;
        AuroraBiosBuildLayout (State);
        MarkFullDirty (State);
      }
      return;

    case CTRL_MODE_ADVANCED:
      if (State->Mode != AURORA_MODE_ADVANCED) {
        State->Mode           = AURORA_MODE_ADVANCED;
        State->FocusedCtrlIdx = AURORA_ADV_FIRST_BODY_CTRL;
        State->HoveredCtrlIdx = -1;
        AuroraBiosBuildLayout (State);
        MarkFullDirty (State);
      }
      return;

    case CTRL_UTIL_HELP:
      State->ShowHelpModal = !State->ShowHelpModal;
      MarkFullDirty (State);
      return;

    case CTRL_UTIL_INPUT:
      State->Mode      = AURORA_MODE_ADVANCED;
      State->ActiveTab = AURORA_TAB_SYSINFO;
      AuroraBiosBuildLayout (State);
      AuroraBiosSetStatus (State, "Viewing live Hardware, MTP Input & Backlight status", T->AccentHi);
      return;

    case CTRL_UTIL_DEFAULTS:
    case CTRL_BTN_LOAD_DEFAULTS:
      AuroraBiosConfigSetDefaults (&State->Config);
      State->PendingAction    = AURORA_ACTION_SET_KBD_BACKLIGHT;
      State->PendingActionArg = AuroraBiosKblLevelToPwm (State->Config.KbdBacklightLevel);
      AuroraBiosSetStatus (State, "Loaded Optimized Defaults (F10 to Save & Exit)", GetTheme (State)->Amber);
      return;

    case CTRL_UTIL_SAVE_EXIT:
    case CTRL_BTN_SAVE_EXIT:
      AuroraBiosConfigFinalize (&State->Config);
      State->PendingAction = AURORA_ACTION_SAVE_AND_BOOT;
      AuroraBiosSetStatus (State, "Saving settings and booting OS...", T->Green);
      return;

    case CTRL_UTIL_SHELL:
    case CTRL_EASY_QA_SHELL:
    case CTRL_BTN_LAUNCH_SHELL:
      State->PendingAction = AURORA_ACTION_LAUNCH_SHELL;
      AuroraBiosSetStatus (State, "Launching UEFI Shell...", T->AccentHi);
      return;

    case CTRL_UTIL_BOOT_OS:
    case CTRL_BTN_DISCARD_EXIT:
      State->PendingAction = AURORA_ACTION_DISCARD_AND_BOOT;
      AuroraBiosSetStatus (State, "Exiting setup and booting OS...", T->TextPri);
      return;

    case CTRL_EASY_POWER_BTN:
      State->Mode      = AURORA_MODE_ADVANCED;
      State->ActiveTab = AURORA_TAB_TWEAKER;
      AuroraBiosBuildLayout (State);
      MarkFullDirty (State);
      return;

    case CTRL_EASY_QA_SYSINFO:
      State->Mode      = AURORA_MODE_ADVANCED;
      State->ActiveTab = AURORA_TAB_SYSINFO;
      AuroraBiosBuildLayout (State);
      MarkFullDirty (State);
      return;

    case CTRL_EASY_QA_BOOT:
      State->Mode      = AURORA_MODE_ADVANCED;
      State->ActiveTab = AURORA_TAB_BOOT;
      AuroraBiosBuildLayout (State);
      MarkFullDirty (State);
      return;

    case CTRL_SET_PERF_PROFILE:
      State->Config.PerformanceProfile = (State->Config.PerformanceProfile + (Dir < 0 ? 2u : 1u)) % 3u;
      AuroraBiosSetStatus (State, "Performance Mode updated", T->AccentHi);
      return;

    case CTRL_SET_DIRECT_SCANOUT:
      State->Config.DirectScanout = (State->Config.DirectScanout == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (State, "Direct Scanout preference updated", T->AccentHi);
      return;

    case CTRL_SET_GPU_POOL:
      State->Config.GpuLocalPoolEnable = (State->Config.GpuLocalPoolEnable == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (State, "GPU Local Pool preference updated", T->AccentHi);
      return;

    case CTRL_SET_KBD_BACKLIGHT: {
      INT32  Lvl = (INT32)State->Config.KbdBacklightLevel + (Dir < 0 ? -1 : 1);
      if (Lvl < 0) Lvl = 4;
      if (Lvl > 4) Lvl = 0;
      State->Config.KbdBacklightLevel = (UINT8)Lvl;
      State->PendingAction            = AURORA_ACTION_SET_KBD_BACKLIGHT;
      State->PendingActionArg         = AuroraBiosKblLevelToPwm (State->Config.KbdBacklightLevel);
      AuroraBiosSetStatus (State, "Keyboard Backlight brightness applied live", T->AccentHi);
      return;
    }

    case CTRL_SET_SCALE_MODE:
      State->Config.ConsoleScaleMode = (State->Config.ConsoleScaleMode == 2u) ? 1u : 2u;
      AuroraBiosSetStatus (State, "HiDPI Display Scale updated", T->AccentHi);
      return;

    case CTRL_SET_MOUSE_SPEED: {
      INT32  Spd = (INT32)State->Config.MouseSpeed + (Dir < 0 ? -1 : 1);
      if (Spd < 1)  Spd = 10;
      if (Spd > 10) Spd = 1;
      State->Config.MouseSpeed = (UINT8)Spd;
      AuroraBiosSetStatus (State, "Pointer sensitivity updated", T->AccentHi);
      return;
    }

    case CTRL_SET_FAST_BOOT:
      State->Config.FastBoot = (State->Config.FastBoot == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (State, "Fast Boot updated", T->AccentHi);
      return;

    case CTRL_SET_SPLASH_LOGO:
      State->Config.BootSplashLogo = (State->Config.BootSplashLogo == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (State, "Boot Splash Logo updated", T->AccentHi);
      return;

    case CTRL_SET_DEFAULT_TARGET: {
      UINT32  Next = (State->Config.DefaultBootTarget + (Dir < 0 ? 3u : 1u)) % 4u;
      if (Next == AURORA_BOOT_TARGET_CSM && IsSecureBootEnforced (State)) {
        Next = (Next + (Dir < 0 ? 3u : 1u)) % 4u;
        AuroraBiosSetStatus (State, "CSM boot target unavailable while Secure Boot is Enforced", T->Amber);
      } else {
        AuroraBiosSetStatus (State, "Default Boot Target updated", T->AccentHi);
      }
      State->Config.DefaultBootTarget = (UINT8)Next;
      return;
    }

    case CTRL_SET_BOOT_TIMEOUT: {
      INT32  V = (INT32)State->Config.BootTimeoutSec + (Dir < 0 ? -1 : 1);
      if (V < 0)  V = 10;
      if (V > 10) V = 0;
      State->Config.BootTimeoutSec = (UINT32)V;
      AuroraBiosSetStatus (State, "Boot Timeout updated", T->AccentHi);
      return;
    }

    case CTRL_SET_SERIAL_DEBUG:
      State->Config.SerialDebugLevel = (UINT8)((State->Config.SerialDebugLevel + (Dir < 0 ? 2u : 1u)) % 3u);
      AuroraBiosSetStatus (State, "Serial Debug verbosity updated", T->AccentHi);
      return;

    case CTRL_SET_USB_AUTO:
      State->Config.UsbHidAutoConnect = (State->Config.UsbHidAutoConnect == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (State, "USB HID Auto-Scan preference updated", T->AccentHi);
      return;

    case CTRL_SET_EXT_USB_BOOT:
      State->Config.ExternalUsbBoot = (State->Config.ExternalUsbBoot == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (State, "External USB Boot preference updated", T->AccentHi);
      return;

    case CTRL_SET_ENTER_ONCE:
      State->Config.EnterBiosOnce = (State->Config.EnterBiosOnce == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (State, "One-Shot Enter Setup on next boot toggled", T->AccentHi);
      return;

    case CTRL_SET_VIRTUALIZATION:
      State->Config.VirtualizationEnable = (State->Config.VirtualizationEnable == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (
        State,
        State->Config.VirtualizationEnable
          ? "CPU Virtualization (EL2 / Hyper-V / WSL2) enabled"
          : "CPU Virtualization disabled (OS will boot natively at EL1)",
        T->AccentHi
        );
      return;

    case CTRL_SET_CSM_ENABLE:
      if (State->Config.CsmEnable == 0u && IsSecureBootEnforced (State)) {
        AuroraBiosSetStatus (
          State,
          "CSM Support locked while Secure Boot is Enforced (switch Secure Boot to Audit/Disabled first)",
          T->Red
          );
        return;
      }
      State->Config.CsmEnable = (State->Config.CsmEnable == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (
        State,
        State->Config.CsmEnable
          ? "CSM Support enabled (x86/x86_64 Legacy BIOS + UEFI x64 ISO boot)"
          : "CSM Support disabled (Native AArch64 UEFI boot only)",
        T->AccentHi
        );
      return;

    case CTRL_SET_CSM_BOOT_MODE:
      State->Config.CsmBootMode = (UINT8)((State->Config.CsmBootMode + (Dir < 0 ? 3u : 1u)) % 4u);
      AuroraBiosSetStatus (State, "CSM x86/x64 boot mode updated", T->AccentHi);
      return;

    case CTRL_SET_CSM_TSO:
      State->Config.CsmTsoEnable = (State->Config.CsmTsoEnable == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (
        State,
        State->Config.CsmTsoEnable
          ? "CSM Apple Silicon Hardware TSO acceleration enabled"
          : "CSM Software memory-ordering fallback selected",
        T->AccentHi
        );
      return;

    case CTRL_SET_CSM_HW_MMU:
      State->Config.CsmHwMmuEnable = (State->Config.CsmHwMmuEnable == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (
        State,
        State->Config.CsmHwMmuEnable
          ? "CSM Bare-Metal EL1 4KiB/2MiB Hardware Shadow MMU enabled"
          : "CSM Portable Software TLB fallback selected",
        T->AccentHi
        );
      return;

    case CTRL_SET_CSM_VCPUS: {
      static const UINT8  Counts[4] = { 0u, 1u, 2u, 4u };
      INT32  Idx = 0;
      for (INT32 K = 0; K < 4; K++) {
        if (Counts[K] == State->Config.CsmVcpuCount) { Idx = K; break; }
      }
      Idx = (Idx + (Dir < 0 ? 3 : 1)) % 4;
      State->Config.CsmVcpuCount = Counts[Idx];
      AuroraBiosSetStatus (State, "CSM SMP vCPU allocation updated", T->AccentHi);
      return;
    }

    case CTRL_SET_CSM_RAM: {
      static const UINT16  Sizes[5] = { 512u, 1024u, 2048u, 3072u, 4096u };
      INT32  Idx = 2;
      for (INT32 K = 0; K < 5; K++) {
        if (Sizes[K] == State->Config.CsmRamMiB) { Idx = K; break; }
      }
      Idx = (Idx + (Dir < 0 ? 4 : 1)) % 5;
      State->Config.CsmRamMiB = Sizes[Idx];
      AuroraBiosSetStatus (State, "CSM Guest Memory allocation updated", T->AccentHi);
      return;
    }

    case CTRL_SET_CSM_ISO: {
      UINT32  Total = 1u + State->CsmIsoCount;  // 0 = Auto-Detect, 1..N = discovered ISOs / USB-Drive
      UINT32  Cur   = 0u;
      if (State->Config.CsmIsoName[0] != '\0') {
        for (UINT32 K = 0; K < State->CsmIsoCount; K++) {
          UINTN  J = 0;
          BOOLEAN Match = TRUE;
          while (J < 64u) {
            if (State->Config.CsmIsoName[J] != State->CsmIsoList[K][J]) { Match = FALSE; break; }
            if (State->Config.CsmIsoName[J] == '\0') break;
            J++;
          }
          if (Match) { Cur = 1u + K; break; }
        }
      }
      if (Total > 1u) {
        Cur = (Cur + (Dir < 0 ? (Total - 1u) : 1u)) % Total;
      } else {
        Cur = 0u;
      }
      if (Cur == 0u) {
        State->Config.CsmIsoName[0] = '\0';
        AuroraBiosSetStatus (State, "CSM Boot Media set to Auto-Detect", T->AccentHi);
      } else {
        BiosStrCpy (State->Config.CsmIsoName, sizeof (State->Config.CsmIsoName), State->CsmIsoList[Cur - 1u]);
        AuroraBiosSetStatus (State, "CSM Boot Media image selected", T->AccentHi);
      }
      return;
    }

    case CTRL_SET_ARM_BOOT_ORDER:
      State->Config.ArmBootDeviceOrder = (UINT8)((State->Config.ArmBootDeviceOrder + (Dir < 0 ? 3u : 1u)) % 4u);
      AuroraBiosSetStatus (State, "Native ARM64 UEFI boot device priority updated", T->AccentHi);
      return;

    case CTRL_SET_CSM_BOOT_ORDER:
      State->Config.CsmBootDeviceOrder = (UINT8)((State->Config.CsmBootDeviceOrder + (Dir < 0 ? 4u : 1u)) % 5u);
      AuroraBiosSetStatus (State, "CSM x86/x64 boot device priority updated", T->AccentHi);
      return;

    case CTRL_SET_CSM_NIC:
      State->Config.CsmNicEnable = (State->Config.CsmNicEnable == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (
        State,
        State->Config.CsmNicEnable
          ? "CSM Intel e1000 Gigabit Ethernet NIC enabled"
          : "CSM Intel e1000 NIC disabled",
        T->AccentHi
        );
      return;

    case CTRL_SET_CSM_PXE:
      State->Config.CsmPxeEnable = (State->Config.CsmPxeEnable == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (
        State,
        State->Config.CsmPxeEnable
          ? "CSM Real PXE Network Boot ROM enabled"
          : "CSM PXE Network Boot ROM disabled",
        T->AccentHi
        );
      return;

    case CTRL_SET_CSM_AUDIO:
      State->Config.CsmAudioEnable = (State->Config.CsmAudioEnable == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (
        State,
        State->Config.CsmAudioEnable
          ? "CSM Intel HDA + Sound Blaster 16 audio enabled"
          : "CSM guest audio disabled",
        T->AccentHi
        );
      return;

    case CTRL_SET_CSM_USB:
      State->Config.CsmUsbEnable = (State->Config.CsmUsbEnable == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (
        State,
        State->Config.CsmUsbEnable
          ? "CSM xHCI + UHCI USB controllers enabled"
          : "CSM guest USB controllers disabled",
        T->AccentHi
        );
      return;

    case CTRL_SET_CSM_FULL_HEIGHT_SCALE:
      State->Config.CsmFullHeightScale = (State->Config.CsmFullHeightScale == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (
        State,
        State->Config.CsmFullHeightScale
          ? "CSM Aspect-Preserving Full-Height display scaling enabled"
          : "CSM Centered Integer (1x/2x) display scaling selected",
        T->AccentHi
        );
      return;

    case CTRL_SET_UI_THEME: {
      UINT32  Step = (Dir < 0) ? (AURORA_THEME_COUNT - 1u) : 1u;
      State->Config.UiTheme = (UINT8)((State->Config.UiTheme + Step) % AURORA_THEME_COUNT);
      T = GetTheme (State);
      AuroraBiosSetStatus (
        State,
        (State->Config.UiTheme == AURORA_THEME_ORANGE)
          ? "BIOS Theme switched to Classic Orange (F10 to Save)"
          : "BIOS Theme switched to Aurora (F10 to Save)",
        T->AccentHi
        );
      return;
    }

    case CTRL_SET_TBT_IOMMU: {
      UINT32  Step = (Dir < 0) ? (AURORA_TBT_IOMMU_COUNT - 1u) : 1u;
      State->Config.TbtIommuMode = (UINT8)((State->Config.TbtIommuMode + Step) % AURORA_TBT_IOMMU_COUNT);
      AuroraBiosSetStatus (
        State,
        (State->Config.TbtIommuMode == AURORA_TBT_IOMMU_IDENTITY) ? "Thunderbolt IOMMU: 4-level DART Identity Map (eGPU ready)" :
        (State->Config.TbtIommuMode == AURORA_TBT_IOMMU_STRICT)   ? "Thunderbolt IOMMU: Strict DART page tables + fault trap" :
        (State->Config.TbtIommuMode == AURORA_TBT_IOMMU_BYPASS)   ? "Thunderbolt IOMMU: Hardware Bypass (Identity fallback on M5)" :
                                                                    "Thunderbolt IOMMU: Disabled (PCIe DMA blocked)",
        T->AccentHi
        );
      return;
    }

    case CTRL_SET_PCIE_REBAR:
      State->Config.PcieResizableBar = (State->Config.PcieResizableBar == 0u) ? 1u : 0u;
      AuroraBiosSetStatus (
        State,
        State->Config.PcieResizableBar
          ? "PCIe Resizable BAR enabled (up to 8 GiB aperture per Thunderbolt port)"
          : "PCIe Resizable BAR disabled (standard 256 MiB GPU BAR)",
        T->AccentHi
        );
      return;

    case CTRL_SET_SECBOOT_MODE: {
      UINT32   Cur       = (State->Info.SecureBootMode < AURORA_SECBOOT_MODE_COUNT) ? State->Info.SecureBootMode : AURORA_SECBOOT_MODE_DISABLED;
      UINT32   Next      = (Cur + (Dir < 0 ? (AURORA_SECBOOT_MODE_COUNT - 1u) : 1u)) % AURORA_SECBOOT_MODE_COUNT;
      BOOLEAN  ClearedCsm = FALSE;
      State->Info.SecureBootMode = (UINT8)Next;
      State->PendingAction       = AURORA_ACTION_SECBOOT_SET_MODE;
      State->PendingActionArg    = Next;
      if (Next == AURORA_SECBOOT_MODE_ENFORCE) {
        if (State->Config.CsmEnable != 0u) {
          State->Config.CsmEnable = 0u;
          ClearedCsm = TRUE;
        }
        if (State->Config.DefaultBootTarget == AURORA_BOOT_TARGET_CSM) {
          State->Config.DefaultBootTarget = AURORA_BOOT_TARGET_OS;
          ClearedCsm = TRUE;
        }
      }
      AuroraBiosSetStatus (
        State,
        (Next == AURORA_SECBOOT_MODE_ENFORCE)
          ? (ClearedCsm
               ? "Applying UEFI Secure Boot: Enabled (Enforce) - CSM disabled..."
               : "Applying UEFI Secure Boot: Enabled (Enforce)...")
          : ((Next == AURORA_SECBOOT_MODE_AUDIT)
              ? "Applying UEFI Secure Boot: Audit (Verify & Log)..."
              : "Applying UEFI Secure Boot: Disabled (Setup Mode)..."),
        (Next == AURORA_SECBOOT_MODE_ENFORCE) ? T->Green : ((Next == AURORA_SECBOOT_MODE_AUDIT) ? T->Amber : T->AccentHi)
        );
      return;
    }

    case CTRL_SET_SECBOOT_PROFILE: {
      UINT32  Next = (State->Info.KeyProfile == AURORA_SECBOOT_PROFILE_MS_ONLY)
                       ? AURORA_SECBOOT_PROFILE_MS_AND_3P
                       : AURORA_SECBOOT_PROFILE_MS_ONLY;
      State->Info.KeyProfile  = (UINT8)Next;
      State->PendingAction    = AURORA_ACTION_SECBOOT_SET_PROFILE;
      State->PendingActionArg = Next;
      AuroraBiosSetStatus (
        State,
        (Next == AURORA_SECBOOT_PROFILE_MS_ONLY)
          ? "Selecting Secure Boot Key Profile: Microsoft Only..."
          : "Selecting Secure Boot Key Profile: Microsoft + 3rd Party...",
        T->AccentHi
        );
      return;
    }

    case CTRL_BTN_SECBOOT_ENROLL:
      State->PendingAction = AURORA_ACTION_SECBOOT_ENROLL_DEFAULTS;
      AuroraBiosSetStatus (State, "Enrolling default Secure Boot keys and flushing ESP NVRAM...", T->WarmHi);
      return;

    case CTRL_BTN_SECBOOT_CLEAR:
      State->PendingAction = AURORA_ACTION_SECBOOT_CLEAR_ALL_KEYS;
      AuroraBiosSetStatus (State, "Clearing all Secure Boot keys (entering Setup Mode)...", T->Amber);
      return;

    case CTRL_BTN_LAUNCH_CSM:
      if (IsSecureBootEnforced (State)) {
        AuroraBiosSetStatus (
          State,
          "Cannot launch Aurora CSM while Secure Boot is Enforced (switch to Audit/Disabled first)",
          T->Red
          );
        return;
      }
      AuroraBiosConfigFinalize (&State->Config);
      State->PendingAction = AURORA_ACTION_LAUNCH_CSM;
      AuroraBiosSetStatus (State, "Launching Aurora CSM (x86/x64 TSO Mode)...", T->Green);
      return;

    case CTRL_BTN_BOOT_UP:
      if (State->SelectedBootIdx > 0u) {
        SwapBootEntries (State, State->SelectedBootIdx, State->SelectedBootIdx - 1u);
      }
      return;

    case CTRL_BTN_BOOT_DOWN:
      if (State->SelectedBootIdx + 1u < State->BootEntryCount) {
        SwapBootEntries (State, State->SelectedBootIdx, State->SelectedBootIdx + 1u);
      }
      return;

    case CTRL_BTN_BOOT_NOW:
      if (State->SelectedBootIdx < State->BootEntryCount) {
        State->PendingAction    = AURORA_ACTION_BOOT_OPTION;
        State->PendingActionArg = State->SelectedBootIdx;
        AuroraBiosSetStatus (State, "Booting selected UEFI entry...", T->Green);
      }
      return;

    case CTRL_BTN_SCAN_USB:
      State->PendingAction = AURORA_ACTION_SCAN_USB_HID;
      AuroraBiosSetStatus (State, "Scanning input protocols...", T->AccentHi);
      return;

    case CTRL_BTN_SAVE_ONLY:
      AuroraBiosConfigFinalize (&State->Config);
      State->PendingAction = AURORA_ACTION_SAVE_CONFIG;
      return;

    case CTRL_BTN_SAVE_REBOOT:
      AuroraBiosConfigFinalize (&State->Config);
      State->PendingAction = AURORA_ACTION_SAVE_AND_REBOOT;
      AuroraBiosSetStatus (State, "Saving settings and rebooting...", T->Amber);
      return;

    case CTRL_BTN_POWER_OFF:
      State->PendingAction = AURORA_ACTION_POWER_OFF;
      AuroraBiosSetStatus (State, "Powering off system...", T->Red);
      return;

    default:
      if (R->Kind == AURORA_CTRL_TAB) {
        State->ActiveTab      = (AURORA_BIOS_TAB)(R->Param % AURORA_TAB_COUNT);
        State->FocusedCtrlIdx = AURORA_ADV_FIRST_BODY_CTRL;
        State->HoveredCtrlIdx = -1;
        AuroraBiosBuildLayout (State);
        MarkFullDirty (State);
      } else if (R->Kind == AURORA_CTRL_BOOT_ROW) {
        UINT32  Idx = R->Param;
        if (Idx < State->BootEntryCount) {
          if (State->SelectedBootIdx == Idx &&
              State->LastClickBootIdx == Idx &&
              (State->TickCount - State->LastClickTick) <= 45u) {
            State->PendingAction    = AURORA_ACTION_BOOT_OPTION;
            State->PendingActionArg = Idx;
            AuroraBiosSetStatus (State, "Booting selected entry...", T->Green);
          } else {
            State->SelectedBootIdx  = Idx;
            State->LastClickBootIdx = Idx;
            State->LastClickTick    = State->TickCount;
            MarkFullDirty (State);
          }
        }
      }
      return;
  }
}

static INT32
HitTestControl (
  const AURORA_BIOS_STATE  *State,
  INT32                    X,
  INT32                    Y
  )
{
  INT32  I;
  for (I = 0; I < State->ControlCount; I++) {
    const AURORA_UI_RECT  *R = &State->Controls[I];
    if (X >= R->X && X < R->X + R->W && Y >= R->Y && Y < R->Y + R->H) {
      return I;
    }
  }
  return -1;
}

VOID
AuroraBiosHandleKey (
  AURORA_BIOS_STATE  *State,
  AURORA_BIOS_KEY    Key
  )
{
  if (Key == AURORA_KEY_NONE) {
    return;
  }
  State->Info.KeyPresses++;
  State->Info.LastKeyCode = (UINT32)Key;

  if (State->ShowHelpModal) {
    State->ShowHelpModal = FALSE;
    MarkFullDirty (State);
    return;
  }

  switch (Key) {
    case AURORA_KEY_F1:
      State->ShowHelpModal = TRUE;
      MarkFullDirty (State);
      return;

    case AURORA_KEY_F2:
      State->Mode           = (State->Mode == AURORA_MODE_EASY) ? AURORA_MODE_ADVANCED : AURORA_MODE_EASY;
      State->FocusedCtrlIdx = (State->Mode == AURORA_MODE_EASY) ? 8 : AURORA_ADV_FIRST_BODY_CTRL;
      State->HoveredCtrlIdx = -1;
      AuroraBiosBuildLayout (State);
      MarkFullDirty (State);
      return;

    case AURORA_KEY_F3:
    case AURORA_KEY_F4:
    case AURORA_KEY_F5:
      State->Mode      = AURORA_MODE_ADVANCED;
      State->ActiveTab = (AURORA_BIOS_TAB)((Key - AURORA_KEY_F3 + 2) % AURORA_TAB_COUNT);
      State->FocusedCtrlIdx = AURORA_ADV_FIRST_BODY_CTRL;
      AuroraBiosBuildLayout (State);
      MarkFullDirty (State);
      return;

    case AURORA_KEY_F7:
    case AURORA_KEY_F9:
      AuroraBiosConfigSetDefaults (&State->Config);
      State->PendingAction    = AURORA_ACTION_SET_KBD_BACKLIGHT;
      State->PendingActionArg = AuroraBiosKblLevelToPwm (State->Config.KbdBacklightLevel);
      AuroraBiosSetStatus (State, "Loaded Optimized Defaults (Press F10 to Save & Exit)", GetTheme (State)->Amber);
      return;

    case AURORA_KEY_F10:
      AuroraBiosConfigFinalize (&State->Config);
      State->PendingAction = AURORA_ACTION_SAVE_AND_BOOT;
      AuroraBiosSetStatus (State, "Saving settings and booting OS...", GetTheme (State)->Green);
      return;

    case AURORA_KEY_F11:
      State->PendingAction = AURORA_ACTION_LAUNCH_SHELL;
      AuroraBiosSetStatus (State, "Launching UEFI Shell...", GetTheme (State)->AccentHi);
      return;

    case AURORA_KEY_ESC:
      if (State->Mode == AURORA_MODE_ADVANCED && State->ActiveTab != AURORA_TAB_EXIT) {
        State->ActiveTab      = AURORA_TAB_EXIT;
        State->FocusedCtrlIdx = AURORA_ADV_FIRST_BODY_CTRL;
        AuroraBiosBuildLayout (State);
        MarkFullDirty (State);
      } else {
        State->PendingAction = AURORA_ACTION_DISCARD_AND_BOOT;
        AuroraBiosSetStatus (State, "Exiting setup...", GetTheme (State)->TextPri);
      }
      return;

    case AURORA_KEY_TAB:
    case AURORA_KEY_DOWN: {
      INT32  Start = (State->Mode == AURORA_MODE_EASY) ? 8 : AURORA_ADV_FIRST_BODY_CTRL;
      if (State->ControlCount <= Start) Start = 0;
      if (State->FocusedCtrlIdx < Start || State->FocusedCtrlIdx + 1 >= State->ControlCount) {
        State->FocusedCtrlIdx = Start;
      } else {
        State->FocusedCtrlIdx++;
      }
      MarkFullDirty (State);
      return;
    }

    case AURORA_KEY_SHIFT_TAB:
    case AURORA_KEY_UP: {
      INT32  Start = (State->Mode == AURORA_MODE_EASY) ? 8 : AURORA_ADV_FIRST_BODY_CTRL;
      if (State->ControlCount <= Start) Start = 0;
      if (State->FocusedCtrlIdx <= Start) {
        State->FocusedCtrlIdx = State->ControlCount - 1;
      } else {
        State->FocusedCtrlIdx--;
      }
      MarkFullDirty (State);
      return;
    }

    case AURORA_KEY_LEFT:
      if (State->Mode == AURORA_MODE_ADVANCED &&
          (State->FocusedCtrlIdx < AURORA_ADV_FIRST_BODY_CTRL || State->FocusedCtrlIdx >= State->ControlCount ||
           State->Controls[State->FocusedCtrlIdx].Kind == AURORA_CTRL_TAB)) {
        State->ActiveTab = (AURORA_BIOS_TAB)((State->ActiveTab + AURORA_TAB_COUNT - 1) % AURORA_TAB_COUNT);
        AuroraBiosBuildLayout (State);
        MarkFullDirty (State);
      } else if (State->FocusedCtrlIdx >= 0 && State->FocusedCtrlIdx < State->ControlCount) {
        AURORA_CTRL_KIND  K = State->Controls[State->FocusedCtrlIdx].Kind;
        if (K == AURORA_CTRL_CHOICE || K == AURORA_CTRL_TOGGLE) {
          ActivateControl (State, State->FocusedCtrlIdx, -1);
        } else if (State->Mode == AURORA_MODE_ADVANCED) {
          State->ActiveTab = (AURORA_BIOS_TAB)((State->ActiveTab + AURORA_TAB_COUNT - 1) % AURORA_TAB_COUNT);
          AuroraBiosBuildLayout (State);
          MarkFullDirty (State);
        }
      }
      return;

    case AURORA_KEY_RIGHT:
      if (State->Mode == AURORA_MODE_ADVANCED &&
          (State->FocusedCtrlIdx < AURORA_ADV_FIRST_BODY_CTRL || State->FocusedCtrlIdx >= State->ControlCount ||
           State->Controls[State->FocusedCtrlIdx].Kind == AURORA_CTRL_TAB)) {
        State->ActiveTab = (AURORA_BIOS_TAB)((State->ActiveTab + 1) % AURORA_TAB_COUNT);
        AuroraBiosBuildLayout (State);
        MarkFullDirty (State);
      } else if (State->FocusedCtrlIdx >= 0 && State->FocusedCtrlIdx < State->ControlCount) {
        AURORA_CTRL_KIND  K = State->Controls[State->FocusedCtrlIdx].Kind;
        if (K == AURORA_CTRL_CHOICE || K == AURORA_CTRL_TOGGLE) {
          ActivateControl (State, State->FocusedCtrlIdx, +1);
        } else if (State->Mode == AURORA_MODE_ADVANCED) {
          State->ActiveTab = (AURORA_BIOS_TAB)((State->ActiveTab + 1) % AURORA_TAB_COUNT);
          AuroraBiosBuildLayout (State);
          MarkFullDirty (State);
        }
      }
      return;

    case AURORA_KEY_PLUS:
      ActivateControl (State, State->FocusedCtrlIdx, +1);
      return;

    case AURORA_KEY_MINUS:
      ActivateControl (State, State->FocusedCtrlIdx, -1);
      return;

    case AURORA_KEY_ENTER:
    case AURORA_KEY_SPACE:
      if (State->FocusedCtrlIdx >= 0) {
        ActivateControl (State, State->FocusedCtrlIdx, +1);
      }
      return;

    default:
      return;
  }
}

VOID
AuroraBiosHandleMouseMove (
  AURORA_BIOS_STATE  *State,
  INT32              NewX,
  INT32              NewY,
  BOOLEAN            LeftDown
  )
{
  INT32    Hit;
  BOOLEAN  Clicked;

  if (NewX < 0) NewX = 0;
  if (NewY < 0) NewY = 0;
  if (NewX >= State->Width)  NewX = State->Width - 1;
  if (NewY >= State->Height) NewY = State->Height - 1;

  if (NewX != State->MouseX || NewY != State->MouseY) {
    // Cursor erase/stamp is handled directly by the host blitter as two tiny
    // independent 20x24 patches (avoiding giant bounding-box merges on fast swipes!).
    State->PrevMouseX = State->MouseX;
    State->PrevMouseY = State->MouseY;
    State->MouseX     = NewX;
    State->MouseY     = NewY;
  }

  State->MouseVisible      = TRUE;
  Clicked                  = (LeftDown && !State->MouseLeftDown);
  State->MousePrevLeftDown = State->MouseLeftDown;
  State->MouseLeftDown     = LeftDown;

  if (State->ShowHelpModal) {
    if (Clicked) {
      State->ShowHelpModal = FALSE;
      MarkFullDirty (State);
    }
    return;
  }

  Hit = HitTestControl (State, NewX, NewY);
  if (Hit != State->HoveredCtrlIdx) {
    if (State->HoveredCtrlIdx >= 0 && State->HoveredCtrlIdx < State->ControlCount) {
      AURORA_UI_RECT  *Old = &State->Controls[State->HoveredCtrlIdx];
      MarkDirtyRect (State, Old->X - 6, Old->Y - 4, Old->X + Old->W + 6, Old->Y + Old->H + 4);
    }
    if (Hit >= 0 && Hit < State->ControlCount) {
      AURORA_UI_RECT  *Cur = &State->Controls[Hit];
      MarkDirtyRect (State, Cur->X - 6, Cur->Y - 4, Cur->X + Cur->W + 6, Cur->Y + Cur->H + 4);
    }
    State->HoveredCtrlIdx = Hit;
    State->SceneDirty     = TRUE;
    if (State->Mode == AURORA_MODE_ADVANCED) {
      MarkDirtyRect (State, State->Width - 360, 470, State->Width - 20, State->Height - 50);
    }
  }

  if (Clicked) {
    State->Info.MouseClicks++;
    if (Hit >= 0) {
      State->FocusedCtrlIdx = Hit;
      ActivateControl (State, Hit, +1);
    }
  }
}

VOID
AuroraBiosHandleMouseDelta (
  AURORA_BIOS_STATE  *State,
  INT32              DeltaX,
  INT32              DeltaY,
  BOOLEAN            LeftDown
  )
{
  INT32  Mult = (INT32)State->Config.MouseSpeed;
  INT32  Sx;
  INT32  Sy;

  if (Mult < 1)  Mult = 1;
  if (Mult > 10) Mult = 10;

  State->Info.LastRawDx = DeltaX;
  State->Info.LastRawDy = DeltaY;

  Sx = (DeltaX * (3 + Mult)) / 8;
  Sy = (DeltaY * (3 + Mult)) / 8;
  if (DeltaX != 0 && Sx == 0) Sx = (DeltaX > 0) ? 1 : -1;
  if (DeltaY != 0 && Sy == 0) Sy = (DeltaY > 0) ? 1 : -1;

  AuroraBiosHandleMouseMove (State, State->MouseX + Sx, State->MouseY + Sy, LeftDown);
}

// ===========================================================================
// High-Craft Gigabyte-Style Software Renderer (Anti-Aliased Fonts & Gradients)
// ===========================================================================
static UINT32
BlendRgb (
  UINT32  Bg,
  UINT32  Fg,
  UINT32  Alpha255
  )
{
  UINT32  Inv = 255u - Alpha255;
  UINT32  R   = (((Bg >> 16) & 0xFFu) * Inv + ((Fg >> 16) & 0xFFu) * Alpha255) / 255u;
  UINT32  G   = (((Bg >> 8) & 0xFFu) * Inv + ((Fg >> 8) & 0xFFu) * Alpha255) / 255u;
  UINT32  B   = ((Bg & 0xFFu) * Inv + (Fg & 0xFFu) * Alpha255) / 255u;
  return (R << 16) | (G << 8) | B;
}

static VOID
PutPx (
  UINT32  *Buf,
  INT32   W,
  INT32   H,
  INT32   X,
  INT32   Y,
  UINT32  Col
  )
{
  if (X >= 0 && X < W && Y >= 0 && Y < H) {
    Buf[Y * W + X] = Col;
  }
}

static VOID
FillRect (
  UINT32  *Buf,
  INT32   W,
  INT32   H,
  INT32   X,
  INT32   Y,
  INT32   RW,
  INT32   RH,
  UINT32  Col
  )
{
  INT32  X0 = (X < 0) ? 0 : X;
  INT32  Y0 = (Y < 0) ? 0 : Y;
  INT32  X1 = (X + RW > W) ? W : (X + RW);
  INT32  Y1 = (Y + RH > H) ? H : (Y + RH);
  INT32  Py;
  INT32  Px;

  for (Py = Y0; Py < Y1; Py++) {
    UINT32  *Row = Buf + Py * W;
    for (Px = X0; Px < X1; Px++) {
      Row[Px] = Col;
    }
  }
}

static VOID
FillGradV (
  UINT32  *Buf,
  INT32   W,
  INT32   H,
  INT32   X,
  INT32   Y,
  INT32   RW,
  INT32   RH,
  UINT32  TopCol,
  UINT32  BotCol
  )
{
  INT32  Py;
  if (RH <= 0 || RW <= 0) return;
  for (Py = 0; Py < RH; Py++) {
    UINT32  A   = (RH > 1) ? ((UINT32)Py * 255u) / (UINT32)(RH - 1) : 0u;
    UINT32  Col = BlendRgb (TopCol, BotCol, A);
    FillRect (Buf, W, H, X, Y + Py, RW, 1, Col);
  }
}

static VOID
FillGradH (
  UINT32  *Buf,
  INT32   W,
  INT32   H,
  INT32   X,
  INT32   Y,
  INT32   RW,
  INT32   RH,
  UINT32  LeftCol,
  UINT32  RightCol
  )
{
  INT32  Px;
  if (RH <= 0 || RW <= 0) return;
  for (Px = 0; Px < RW; Px++) {
    UINT32  A   = (RW > 1) ? ((UINT32)Px * 255u) / (UINT32)(RW - 1) : 0u;
    UINT32  Col = BlendRgb (LeftCol, RightCol, A);
    FillRect (Buf, W, H, X + Px, Y, 1, RH, Col);
  }
}

static VOID
DrawRectBorder (
  UINT32  *Buf,
  INT32   W,
  INT32   H,
  INT32   X,
  INT32   Y,
  INT32   RW,
  INT32   RH,
  UINT32  Col
  )
{
  FillRect (Buf, W, H, X, Y, RW, 1, Col);
  FillRect (Buf, W, H, X, Y + RH - 1, RW, 1, Col);
  FillRect (Buf, W, H, X, Y, 1, RH, Col);
  FillRect (Buf, W, H, X + RW - 1, Y, 1, RH, Col);
}

// Theme Signature Horizontal Light Streak
// (Aurora: sunrise gold -> ice periwinkle -> cobalt sapphire; Classic Orange: molten orange)
static VOID
DrawThemeLightBar (
  UINT32                           *Buf,
  INT32                            W,
  INT32                            H,
  INT32                            CenterY,
  INT32                            HalfThickness,
  const AURORA_BIOS_THEME_PALETTE  *T
  )
{
  INT32  Dy;
  INT32  Px;

  for (Dy = -HalfThickness; Dy <= HalfThickness; Dy++) {
    INT32   Y    = CenterY + Dy;
    INT32   Dist = (Dy < 0) ? -Dy : Dy;
    UINT32  VertStrength;
    if (Y < 0 || Y >= H) continue;
    // Sharp bright core at Dist==0, smooth luminous falloff
    if (Dist == 0) {
      VertStrength = 255u;
    } else if (Dist == 1) {
      VertStrength = 175u;
    } else if (Dist == 2) {
      VertStrength = 105u;
    } else {
      INT32  Rem = HalfThickness - Dist + 1;
      VertStrength = (Rem > 0) ? (UINT32)((Rem * 70) / HalfThickness) : 0u;
    }

    for (Px = 0; Px < W; Px++) {
      // Subtle edge fade at extreme left/right 10%
      UINT32  HScale = 255u;
      UINT32  Tint;
      if (Px < W / 10) {
        HScale = 70u + (UINT32)(Px * 185) / (UINT32)(W / 10);
      } else if (Px > W - W / 10) {
        HScale = 70u + (UINT32)((W - 1 - Px) * 185) / (UINT32)(W / 10);
      }
      if (T->UseLogoGradientBar != 0u && W > 1) {
        UINT32  Pos = ((UINT32)Px * 255u) / (UINT32)(W - 1);
        UINT32  C0  = (Dist == 0) ? T->BarLeftCore  : T->BarLeftGlow;
        UINT32  C1  = (Dist == 0) ? T->BarMidCore   : T->BarMidGlow;
        UINT32  C2  = (Dist == 0) ? T->BarRightCore : T->BarRightGlow;
        if (Pos <= 96u) {
          Tint = BlendRgb (C0, C1, (Pos * 255u) / 96u);
        } else {
          Tint = BlendRgb (C1, C2, ((Pos - 96u) * 255u) / 159u);
        }
      } else {
        Tint = (Dist == 0) ? T->BarLeftCore : T->BarLeftGlow;
      }
      UINT32  Alpha = (VertStrength * HScale) / 255u;
      Buf[Y * W + Px] = BlendRgb (Buf[Y * W + Px], Tint, Alpha);
    }
  }
}

// Anti-Aliased 4-Bit Proportional Text Measurement & Drawing
static INT32
MeasureText (
  const AURORA_FONT_FACE  *Face,
  const char              *Str
  )
{
  INT32  W = 0;
  if (Str == NULL || Face == NULL) return 0;
  while (*Str != '\0') {
    UINT8  C = (UINT8)*Str++;
    if (C < Face->FirstChar || C > Face->LastChar) C = ' ';
    W += Face->Glyphs[C - Face->FirstChar].Advance;
  }
  return W;
}

static VOID
DrawTextFace (
  UINT32                  *Buf,
  INT32                   W,
  INT32                   H,
  const AURORA_FONT_FACE  *Face,
  INT32                   X,
  INT32                   Y,
  UINT32                  Col,
  const char              *Str
  )
{
  INT32  CurX = X;
  if (Str == NULL || Face == NULL) return;

  while (*Str != '\0') {
    UINT8                    C = (UINT8)*Str++;
    const AURORA_GLYPH_META  *G;
    INT32                    Gy;
    INT32                    Gx;
    UINT32                   RowBytes;

    if (C < Face->FirstChar || C > Face->LastChar) {
      C = ' ';
    }
    G = &Face->Glyphs[C - Face->FirstChar];
    if (G->Width > 0u && G->Height > 0u) {
      RowBytes = ((UINT32)G->Width + 1u) / 2u;
      for (Gy = 0; Gy < (INT32)G->Height; Gy++) {
        INT32        Py  = Y + (INT32)G->BearingY + Gy;
        const UINT8  *Rp = Face->Bitmap + G->BitmapOffset + (UINT32)Gy * RowBytes;
        if (Py < 0 || Py >= H) continue;
        for (Gx = 0; Gx < (INT32)G->Width; Gx++) {
          UINT8   Byte  = Rp[Gx >> 1];
          UINT32  Nib   = ((Gx & 1) == 0) ? (UINT32)(Byte >> 4) : (UINT32)(Byte & 0x0Fu);
          INT32   Px    = CurX + (INT32)G->BearingX + Gx;
          if (Nib != 0u && Px >= 0 && Px < W) {
            if (Nib == 15u) {
              Buf[Py * W + Px] = Col;
            } else {
              Buf[Py * W + Px] = BlendRgb (Buf[Py * W + Px], Col, Nib * 17u);
            }
          }
        }
      }
    }
    CurX += (INT32)G->Advance;
  }
}

static VOID
DrawTextClipped (
  UINT32                  *Buf,
  INT32                   W,
  INT32                   H,
  const AURORA_FONT_FACE  *Face,
  INT32                   X,
  INT32                   Y,
  INT32                   MaxW,
  UINT32                  Col,
  const char              *Str
  )
{
  char   Clipped[128];
  INT32  CurW = 0;
  UINTN  I    = 0;
  INT32  EllW;

  if (Str == NULL || Face == NULL || MaxW <= 0) {
    return;
  }
  if (MeasureText (Face, Str) <= MaxW) {
    DrawTextFace (Buf, W, H, Face, X, Y, Col, Str);
    return;
  }
  EllW = MeasureText (Face, "..");
  while (Str[I] != '\0' && I + 3u < sizeof (Clipped)) {
    UINT8  C   = (UINT8)Str[I];
    INT32  Adv;
    if (C < Face->FirstChar || C > Face->LastChar) C = ' ';
    Adv = (INT32)Face->Glyphs[C - Face->FirstChar].Advance;
    if (CurW + Adv + EllW > MaxW) {
      break;
    }
    Clipped[I] = Str[I];
    I++;
    CurW += Adv;
  }
  Clipped[I++] = '.';
  Clipped[I++] = '.';
  Clipped[I]   = '\0';
  DrawTextFace (Buf, W, H, Face, X, Y, Col, Clipped);
}

static VOID
GetMediaBadge (
  const AURORA_BIOS_THEME_PALETTE  *T,
  const AURORA_BOOT_ENTRY          *Entry,
  const char                       **OutTag,
  UINT32                           *OutFg,
  UINT32                           *OutBg
  )
{
  UINT8  Kind = (Entry != NULL) ? Entry->MediaKind : AURORA_MEDIA_OTHER;

  if (Entry != NULL && Entry->IsShell) {
    Kind = AURORA_MEDIA_SHELL;
  }
  switch (Kind) {
    case AURORA_MEDIA_NVME:
      *OutTag = "[NVMe]";
      *OutFg  = 0x0038BDF8u;
      *OutBg  = 0x000A2230u;
      return;
    case AURORA_MEDIA_USB:
      *OutTag = "[USB]";
      *OutFg  = T->Green;
      *OutBg  = 0x00092615u;
      return;
    case AURORA_MEDIA_PXE:
      *OutTag = "[PXE]";
      *OutFg  = T->Amber;
      *OutBg  = 0x002A1D06u;
      return;
    case AURORA_MEDIA_CSM:
      *OutTag = "[CSM]";
      *OutFg  = T->WarmHi;
      *OutBg  = T->AccentDark;
      return;
    case AURORA_MEDIA_SHELL:
      *OutTag = "[SHELL]";
      *OutFg  = 0x00C084FCu;
      *OutBg  = 0x00211030u;
      return;
    default:
      *OutTag = "[UEFI]";
      *OutFg  = T->TextSec;
      *OutBg  = T->BgRowAlt;
      return;
  }
}

static VOID
DrawTextCentered (
  UINT32                  *Buf,
  INT32                   W,
  INT32                   H,
  const AURORA_FONT_FACE  *Face,
  INT32                   Rx,
  INT32                   Ry,
  INT32                   Rw,
  INT32                   Rh,
  UINT32                  Col,
  const char              *Str
  )
{
  INT32  Tw = MeasureText (Face, Str);
  INT32  Tx = Rx + (Rw - Tw) / 2;
  INT32  Ty = Ry + (Rh - (INT32)Face->LineHeight) / 2;
  DrawTextFace (Buf, W, H, Face, Tx, Ty, Col, Str);
}

// ---------------------------------------------------------------------------
// Slanted Trapezoid Mode Tab (EASY MODE / ADVANCED MODE)
// ---------------------------------------------------------------------------
static VOID
DrawSlantedModeTab (
  UINT32                           *Buf,
  INT32                            W,
  INT32                            H,
  INT32                            X,
  INT32                            Y,
  INT32                            TW,
  INT32                            TH,
  BOOLEAN                          Active,
  BOOLEAN                          Hovered,
  const char                       *Label,
  const AURORA_BIOS_THEME_PALETTE  *T
  )
{
  INT32  Row;
  INT32  Slant = 18;

  for (Row = 0; Row < TH; Row++) {
    // Slant bottom-left to top-right (EXACT Gigabyte angled slash tabs!)
    INT32   Shift = ((TH - 1 - Row) * Slant) / (TH > 1 ? TH - 1 : 1);
    INT32   Lx    = X + Shift;
    INT32   Rx    = X + TW - Slant + Shift;
    UINT32  FillCol;
    UINT32  EdgeCol;

    if (Active) {
      UINT32  G = (Row < TH / 2) ? (UINT32)((TH / 2 - Row) * 255 / (TH / 2)) : (UINT32)((Row - TH / 2) * 255 / (TH / 2));
      FillCol = BlendRgb (T->ModeActA, T->ModeActB, G);
      EdgeCol = T->AccentHi;
    } else if (Hovered) {
      FillCol = BlendRgb (T->ModeHovTop, T->ModeHovBot, (UINT32)(Row * 255 / TH));
      EdgeCol = T->Accent;
    } else {
      FillCol = BlendRgb (T->ModeIdleTop, T->ModeIdleBot, (UINT32)(Row * 255 / TH));
      EdgeCol = T->ModeIdleEdge;
    }

    FillRect (Buf, W, H, Lx, Y + Row, Rx - Lx, 1, FillCol);
    if (Row == 0 || Row == TH - 1) {
      FillRect (Buf, W, H, Lx, Y + Row, Rx - Lx, 1, EdgeCol);
    } else {
      PutPx (Buf, W, H, Lx, Y + Row, EdgeCol);
      PutPx (Buf, W, H, Lx + 1, Y + Row, BlendRgb (FillCol, EdgeCol, 120u));
      PutPx (Buf, W, H, Rx - 1, Y + Row, EdgeCol);
      PutPx (Buf, W, H, Rx - 2, Y + Row, BlendRgb (FillCol, EdgeCol, 120u));
    }
  }

  DrawTextCentered (
    Buf, W, H, &mAuroraFontBold, X, Y, TW, TH,
    Active ? T->ModeActText : (Hovered ? T->White : T->ModeIdleText),
    Label
    );
}

// ---------------------------------------------------------------------------
// Bold Geometric White Brand Wordmark (+ 4-Pane Aurora Glass Emblem in Aurora Theme)
// ---------------------------------------------------------------------------
static VOID
DrawAuroraEmblem (
  UINT32  *Buf,
  INT32   W,
  INT32   H,
  INT32   X,
  INT32   Y
  )
{
  // Crisp 20x20 4-pane luminous glass emblem inspired by the Aurora boot splash logo:
  // Top-left sunrise gold -> top-right ice periwinkle -> bottom-left sapphire -> bottom-right deep cobalt
  FillGradV (Buf, W, H, X + 0,  Y + 0,  9, 9, 0x00FECB91u, 0x00DE8F50u);
  PutPx (Buf, W, H, X + 1, Y + 1, 0x00FFF1DEu);
  FillGradV (Buf, W, H, X + 11, Y + 0,  9, 9, 0x00A6B2ECu, 0x006A7FD0u);
  FillGradV (Buf, W, H, X + 0,  Y + 11, 9, 9, 0x007E96E8u, 0x004764D1u);
  FillGradV (Buf, W, H, X + 11, Y + 11, 9, 9, 0x004764D1u, 0x001E389Cu);
}

static VOID
DrawAuroraLogo (
  UINT32                           *Buf,
  INT32                            W,
  INT32                            H,
  INT32                            X,
  INT32                            Y,
  const AURORA_BIOS_THEME_PALETTE  *T
  )
{
  // Crisp geometric 20px-tall modern block letters for "AURORA"
  // A: [0..18], U: [24..42], R: [48..66], O: [72..92], R: [98..116], A: [122..140]
  INT32   S  = 4;  // Stroke thickness
  INT32   LH = 20;
  UINT32  C  = T->White;

  if (T->UseLogoGradientBar != 0u) {
    DrawAuroraEmblem (Buf, W, H, X - 4, Y);
    X += 26;
  }

  // 'A'
  FillRect (Buf, W, H, X + 2, Y, 14, S, C);
  FillRect (Buf, W, H, X, Y + 2, S, LH - 2, C);
  FillRect (Buf, W, H, X + 14, Y + 2, S, LH - 2, C);
  FillRect (Buf, W, H, X + S, Y + 10, 10, 3, C);

  // 'U'
  {
    INT32  Ux = X + 24;
    FillRect (Buf, W, H, Ux, Y, S, LH - 2, C);
    FillRect (Buf, W, H, Ux + 14, Y, S, LH - 2, C);
    FillRect (Buf, W, H, Ux + 2, Y + LH - S, 14, S, C);
  }

  // 'R'
  {
    INT32  Rx = X + 48;
    FillRect (Buf, W, H, Rx, Y, S, LH, C);
    FillRect (Buf, W, H, Rx, Y, 15, S, C);
    FillRect (Buf, W, H, Rx + 14, Y + 2, S, 7, C);
    FillRect (Buf, W, H, Rx, Y + 9, 15, 3, C);
    FillRect (Buf, W, H, Rx + 11, Y + 12, 4, 4, C);
    FillRect (Buf, W, H, Rx + 14, Y + 15, 4, 5, C);
  }

  // 'O'
  {
    INT32  Ox = X + 72;
    FillRect (Buf, W, H, Ox + 2, Y, 16, S, C);
    FillRect (Buf, W, H, Ox + 2, Y + LH - S, 16, S, C);
    FillRect (Buf, W, H, Ox, Y + 2, S, LH - 4, C);
    FillRect (Buf, W, H, Ox + 16, Y + 2, S, LH - 4, C);
  }

  // 'R'
  {
    INT32  Rx = X + 98;
    FillRect (Buf, W, H, Rx, Y, S, LH, C);
    FillRect (Buf, W, H, Rx, Y, 15, S, C);
    FillRect (Buf, W, H, Rx + 14, Y + 2, S, 7, C);
    FillRect (Buf, W, H, Rx, Y + 9, 15, 3, C);
    FillRect (Buf, W, H, Rx + 11, Y + 12, 4, 4, C);
    FillRect (Buf, W, H, Rx + 14, Y + 15, 4, 5, C);
  }

  // 'A'
  {
    INT32  Ax = X + 122;
    FillRect (Buf, W, H, Ax + 2, Y, 14, S, C);
    FillRect (Buf, W, H, Ax, Y + 2, S, LH - 2, C);
    FillRect (Buf, W, H, Ax + 14, Y + 2, S, LH - 2, C);
    FillRect (Buf, W, H, Ax + S, Y + 10, 10, 3, C);
  }
}

// ---------------------------------------------------------------------------
// Widgets: Metallic Button, Theme Toggle Switch, Dropdown Box, Icons
// ---------------------------------------------------------------------------
static VOID
DrawMetallicButton (
  UINT32                           *Buf,
  INT32                            W,
  INT32                            H,
  INT32                            X,
  INT32                            Y,
  INT32                            BW,
  INT32                            BH,
  BOOLEAN                          Hovered,
  BOOLEAN                          Focused,
  UINT32                           TextCol,
  const char                       *Label,
  const AURORA_BIOS_THEME_PALETTE  *T
  )
{
  UINT32  TopC = Hovered ? T->BtnHovTop : (Focused ? T->BtnFocTop : T->BtnIdleTop);
  UINT32  BotC = Hovered ? T->BtnHovBot : (Focused ? T->BtnFocBot : T->BtnIdleBot);
  UINT32  BdrC = (Hovered || Focused) ? T->Accent : T->BtnIdleBorder;

  FillGradV (Buf, W, H, X + 1, Y + 1, BW - 2, BH - 2, TopC, BotC);
  DrawRectBorder (Buf, W, H, X, Y, BW, BH, BdrC);
  // Crisp metallic top highlight
  FillRect (Buf, W, H, X + 1, Y + 1, BW - 2, 1, (Hovered || Focused) ? T->AccentHi : T->BtnIdleSheen);
  DrawTextCentered (Buf, W, H, &mAuroraFontBody, X, Y, BW, BH, TextCol, Label);
}

// Metallic Toggle Switch (Theme accent left track when ON, brushed silver thumb)
static VOID
DrawGigabyteToggle (
  UINT32                           *Buf,
  INT32                            W,
  INT32                            H,
  INT32                            X,
  INT32                            Y,
  BOOLEAN                          On,
  const AURORA_BIOS_THEME_PALETTE  *T
  )
{
  INT32  TW = 46;
  INT32  TH = 18;
  INT32  ThumbW = 22;
  INT32  ThumbX = On ? (X + TW - ThumbW - 1) : (X + 1);

  // Outer recessed bezel
  FillRect (Buf, W, H, X, Y, TW, TH, T->ToggleBezelBg);
  DrawRectBorder (Buf, W, H, X, Y, TW, TH, T->ToggleBezelBorder);

  if (On) {
    // Glowing themed active track behind thumb
    FillGradV (Buf, W, H, X + 1, Y + 1, TW - ThumbW - 2, TH - 2, T->ToggleOnTop, T->ToggleOnBot);
  } else {
    FillRect (Buf, W, H, X + ThumbW + 1, Y + 1, TW - ThumbW - 2, TH - 2, T->ToggleOffTrack);
  }

  // Brushed silver-metallic sliding thumb
  FillGradV (Buf, W, H, ThumbX, Y + 1, ThumbW, TH - 2, T->ToggleThumbTop, T->ToggleThumbBot);
  DrawRectBorder (Buf, W, H, ThumbX, Y + 1, ThumbW, TH - 2, T->ToggleThumbBorder);
}

// Metallic Dropdown Selector Box with Right Chevron Button
static VOID
DrawGigabyteDropdown (
  UINT32                           *Buf,
  INT32                            W,
  INT32                            H,
  INT32                            X,
  INT32                            Y,
  INT32                            DW,
  INT32                            DH,
  BOOLEAN                          Hovered,
  BOOLEAN                          Focused,
  const char                       *Value,
  const AURORA_BIOS_THEME_PALETTE  *T
  )
{
  INT32   ArrW = 20;
  UINT32  TopC = (Hovered || Focused) ? T->DropActTop : T->DropIdleTop;
  UINT32  BotC = (Hovered || Focused) ? T->DropActBot : T->DropIdleBot;
  UINT32  BdrC = (Hovered || Focused) ? T->Accent : T->DropIdleBorder;

  FillGradV (Buf, W, H, X + 1, Y + 1, DW - 2, DH - 2, TopC, BotC);
  DrawRectBorder (Buf, W, H, X, Y, DW, DH, BdrC);
  // Right chevron compartment
  FillRect (Buf, W, H, X + DW - ArrW, Y + 1, 1, DH - 2, T->DropSep);
  // Draw crisp down-pointing triangle chevron
  {
    INT32  Cx = X + DW - ArrW / 2;
    INT32  Cy = Y + DH / 2 - 2;
    INT32  Row;
    for (Row = 0; Row < 5; Row++) {
      FillRect (Buf, W, H, Cx - (4 - Row), Cy + Row, (4 - Row) * 2 + 1, 1, (Hovered || Focused) ? T->DropChevronAct : T->DropChevronIdle);
    }
  }
  DrawTextClipped (Buf, W, H, &mAuroraFontSmall, X + 8, Y + (DH - (INT32)mAuroraFontSmall.LineHeight) / 2, DW - ArrW - 10, T->White, Value);
}

// Crisp Fan/Turbine Icon (mirrors Gigabyte Smart Fan 6 icon)
static VOID
DrawFanIcon (
  UINT32                           *Buf,
  INT32                            W,
  INT32                            H,
  INT32                            Cx,
  INT32                            Cy,
  INT32                            R,
  UINT32                           Col,
  const AURORA_BIOS_THEME_PALETTE  *T
  )
{
  INT32  Y;
  INT32  X;
  for (Y = -R; Y <= R; Y++) {
    for (X = -R; X <= R; X++) {
      INT32  D2 = X * X + Y * Y;
      if (D2 >= (R - 2) * (R - 2) && D2 <= R * R) {
        PutPx (Buf, W, H, Cx + X, Cy + Y, Col);
      } else if (D2 <= 5) {
        PutPx (Buf, W, H, Cx + X, Cy + Y, Col);
      } else if (D2 < (R - 2) * (R - 2)) {
        // 4 curved blades
        BOOLEAN  Blade = ((X > 0 && Y >= -2 && Y <= 2) ||
                          (X < 0 && Y >= -2 && Y <= 2) ||
                          (Y > 0 && X >= -2 && X <= 2) ||
                          (Y < 0 && X >= -2 && X <= 2));
        if (Blade) {
          PutPx (Buf, W, H, Cx + X, Cy + Y, BlendRgb (T->BgCard, Col, 210u));
        }
      }
    }
  }
}

// Crisp Storage Drive Icon (1:1 mirror of Gigabyte Boot Sequence HDD/SSD icon)
static VOID
DrawDriveIcon (
  UINT32                           *Buf,
  INT32                            W,
  INT32                            H,
  INT32                            X,
  INT32                            Y,
  const AURORA_BIOS_THEME_PALETTE  *T
  )
{
  // Crisp light 26x32 drive chassis with dark circular platter & diagonal arm
  FillRect (Buf, W, H, X + 1, Y, 24, 32, T->TextPri);
  FillRect (Buf, W, H, X, Y + 1, 26, 30, T->TextPri);
  // Corner screw dots
  PutPx (Buf, W, H, X + 3, Y + 3, T->BgCanvas);
  PutPx (Buf, W, H, X + 22, Y + 3, T->BgCanvas);
  PutPx (Buf, W, H, X + 3, Y + 28, T->BgCanvas);
  PutPx (Buf, W, H, X + 22, Y + 28, T->BgCanvas);
  // Dark circular platter centered at (X+13, Y+13), R=8
  {
    INT32  Dy;
    INT32  Dx;
    for (Dy = -8; Dy <= 8; Dy++) {
      for (Dx = -8; Dx <= 8; Dx++) {
        INT32  D2 = Dx * Dx + Dy * Dy;
        if (D2 <= 64 && D2 >= 9) {
          PutPx (Buf, W, H, X + 13 + Dx, Y + 13 + Dy, T->ToggleOffTrack);
        }
      }
    }
  }
  // Actuator arm
  FillRect (Buf, W, H, X + 5, Y + 23, 12, 3, T->ToggleOffTrack);
  FillRect (Buf, W, H, X + 11, Y + 18, 4, 6, T->ToggleOffTrack);
}

// Card Frame with Floating Title Above Top Border
static VOID
DrawGigabyteCard (
  UINT32                           *Buf,
  INT32                            W,
  INT32                            H,
  INT32                            X,
  INT32                            Y,
  INT32                            CW,
  INT32                            CH,
  const char                       *Title,
  const AURORA_BIOS_THEME_PALETTE  *T
  )
{
  if (Title != NULL && Title[0] != '\0') {
    DrawTextFace (Buf, W, H, &mAuroraFontBody, X + 2, Y - 22, T->CardTitle, Title);
  }
  FillRect (Buf, W, H, X, Y, CW, CH, T->BgCard);
  DrawRectBorder (Buf, W, H, X, Y, CW, CH, T->Border);
}

// ---------------------------------------------------------------------------
// Setting Label & Value Formatters
// ---------------------------------------------------------------------------
static const char *
GetControlLabel (
  UINT32  Id
  )
{
  switch (Id) {
    case CTRL_SET_PERF_PROFILE:   return "Performance Mode";
    case CTRL_SET_DIRECT_SCANOUT: return "Direct Scanout";
    case CTRL_SET_GPU_POOL:       return "GPU Local Pool";
    case CTRL_SET_KBD_BACKLIGHT:  return "Keyboard Backlight";
    case CTRL_SET_SCALE_MODE:     return "Display HiDPI Scale";
    case CTRL_SET_MOUSE_SPEED:    return "Pointer Sensitivity";
    case CTRL_SET_FAST_BOOT:      return "Fast Boot";
    case CTRL_SET_SPLASH_LOGO:    return "Boot Splash Logo";
    case CTRL_SET_DEFAULT_TARGET: return "Default Boot Target";
    case CTRL_SET_BOOT_TIMEOUT:   return "Boot Timeout";
    case CTRL_SET_SERIAL_DEBUG:   return "Serial Debug Level";
    case CTRL_SET_USB_AUTO:       return "USB HID Auto-Scan";
    case CTRL_SET_EXT_USB_BOOT:   return "External USB Boot";
    case CTRL_SET_ENTER_ONCE:     return "One-Shot Setup";
    case CTRL_SET_VIRTUALIZATION: return "CPU Virtualization";
    case CTRL_SET_CSM_ENABLE:     return "CSM Support (x86/x64)";
    case CTRL_SET_CSM_BOOT_MODE:  return "CSM Boot Firmware";
    case CTRL_SET_CSM_TSO:        return "CSM Hardware TSO";
    case CTRL_SET_CSM_HW_MMU:     return "CSM EL1 Hardware MMU";
    case CTRL_SET_CSM_VCPUS:      return "CSM vCPU Cores";
    case CTRL_SET_CSM_RAM:        return "CSM Guest Memory";
    case CTRL_SET_CSM_ISO:        return "CSM Boot ISO / Media";
    case CTRL_SET_ARM_BOOT_ORDER: return "ARM64 Boot Order";
    case CTRL_SET_CSM_BOOT_ORDER: return "CSM Boot Order";
    case CTRL_SET_CSM_NIC:        return "Intel e1000 NIC";
    case CTRL_SET_CSM_PXE:        return "CSM PXE Network Boot";
    case CTRL_SET_CSM_AUDIO:      return "Audio (HDA + SB16)";
    case CTRL_SET_CSM_USB:        return "USB (xHCI + UHCI)";
    case CTRL_SET_CSM_FULL_HEIGHT_SCALE: return "CSM Full-Height Scale";
    case CTRL_SET_UI_THEME:       return "BIOS Theme";
    case CTRL_SET_TBT_IOMMU:      return "Thunderbolt IOMMU";
    case CTRL_SET_PCIE_REBAR:     return "PCIe Resizable BAR";
    case CTRL_SET_SECBOOT_MODE:   return "Secure Boot Mode";
    case CTRL_SET_SECBOOT_PROFILE:return "Key Store Profile";
    default:                      return "";
  }
}

static VOID
GetControlValueStr (
  const AURORA_BIOS_STATE  *State,
  UINT32                   Id,
  char                     *Out,
  UINTN                    OutSize
  )
{
  const AURORA_BIOS_CONFIG  *C = &State->Config;

  switch (Id) {
    case CTRL_SET_PERF_PROFILE:
      BiosStrCpy (Out, OutSize,
        C->PerformanceProfile == AURORA_PROFILE_PERFORMANCE ? "Performance" :
        (C->PerformanceProfile == AURORA_PROFILE_QUIET ? "Quiet" : "Balanced"));
      return;
    case CTRL_SET_DIRECT_SCANOUT:
      BiosStrCpy (Out, OutSize, C->DirectScanout ? "Enabled" : "Disabled");
      return;
    case CTRL_SET_GPU_POOL:
      BiosStrCpy (Out, OutSize, C->GpuLocalPoolEnable ? "Enabled" : "Disabled");
      return;
    case CTRL_SET_KBD_BACKLIGHT: {
      static const char  *Lvls[5] = { "Off (0%)", "Low (25%)", "Med (50%)", "High (75%)", "Max (100%)" };
      BiosStrCpy (Out, OutSize, Lvls[C->KbdBacklightLevel < 5u ? C->KbdBacklightLevel : 3u]);
      return;
    }
    case CTRL_SET_SCALE_MODE:
      BiosStrCpy (Out, OutSize, C->ConsoleScaleMode == 2u ? "2x Native" : "1x Raw");
      return;
    case CTRL_SET_MOUSE_SPEED: {
      char  Num[8];
      BiosFmtU32 (Num, sizeof (Num), C->MouseSpeed);
      BiosStrCpy (Out, OutSize, "Level ");
      BiosStrCat (Out, OutSize, Num);
      return;
    }
    case CTRL_SET_FAST_BOOT:
      BiosStrCpy (Out, OutSize, C->FastBoot ? "Enabled" : "Disabled");
      return;
    case CTRL_SET_SPLASH_LOGO:
      BiosStrCpy (Out, OutSize, C->BootSplashLogo ? "Enabled" : "Disabled");
      return;
    case CTRL_SET_DEFAULT_TARGET:
      BiosStrCpy (Out, OutSize,
        C->DefaultBootTarget == AURORA_BOOT_TARGET_SHELL ? "UEFI Shell" :
        (C->DefaultBootTarget == AURORA_BOOT_TARGET_BIOS ? "UEFI Setup" :
        (C->DefaultBootTarget == AURORA_BOOT_TARGET_CSM ? "CSM x86/x64" : "Windows OS")));
      return;
    case CTRL_SET_BOOT_TIMEOUT: {
      char  Num[8];
      BiosFmtU32 (Num, sizeof (Num), C->BootTimeoutSec);
      BiosStrCpy (Out, OutSize, Num);
      BiosStrCat (Out, OutSize, " sec");
      return;
    }
    case CTRL_SET_SERIAL_DEBUG:
      BiosStrCpy (Out, OutSize,
        C->SerialDebugLevel == AURORA_DEBUG_VERBOSE ? "Verbose" :
        (C->SerialDebugLevel == AURORA_DEBUG_ERRORS ? "Errors Only" : "Standard"));
      return;
    case CTRL_SET_USB_AUTO:
      BiosStrCpy (Out, OutSize, C->UsbHidAutoConnect ? "Auto" : "On-Demand");
      return;
    case CTRL_SET_EXT_USB_BOOT:
      BiosStrCpy (Out, OutSize, C->ExternalUsbBoot ? "Enabled" : "Disabled");
      return;
    case CTRL_SET_ENTER_ONCE:
      BiosStrCpy (Out, OutSize, C->EnterBiosOnce ? "Armed" : "Off");
      return;
    case CTRL_SET_VIRTUALIZATION:
      BiosStrCpy (Out, OutSize, C->VirtualizationEnable ? "Enabled" : "Disabled");
      return;
    case CTRL_SET_CSM_ENABLE:
      BiosStrCpy (Out, OutSize, IsSecureBootEnforced (State) ? "Locked (SecBoot)" : (C->CsmEnable ? "Enabled" : "Disabled"));
      return;
    case CTRL_SET_CSM_BOOT_MODE: {
      static const char  *Modes[4] = { "Auto (BIOS/UEFI)", "Legacy BIOS CSM", "UEFI x64 + CSM", "UEFI IA32 + CSM" };
      BiosStrCpy (Out, OutSize, Modes[C->CsmBootMode < 4u ? C->CsmBootMode : 0u]);
      return;
    }
    case CTRL_SET_CSM_TSO:
      BiosStrCpy (Out, OutSize, C->CsmTsoEnable ? "HW TSO (Fast)" : "Software");
      return;
    case CTRL_SET_CSM_HW_MMU:
      BiosStrCpy (Out, OutSize, C->CsmHwMmuEnable ? "EL1 4K/2M MMU" : "SoftTLB");
      return;
    case CTRL_SET_CSM_VCPUS:
      if (C->CsmVcpuCount == 0u) {
        BiosStrCpy (Out, OutSize, "Auto (P-Cores)");
      } else if (C->CsmVcpuCount == 1u) {
        BiosStrCpy (Out, OutSize, "1 vCPU (Single)");
      } else if (C->CsmVcpuCount == 2u) {
        BiosStrCpy (Out, OutSize, "2 vCPUs (SMP)");
      } else {
        BiosStrCpy (Out, OutSize, "4 vCPUs (SMP)");
      }
      return;
    case CTRL_SET_CSM_RAM: {
      char  Num[12];
      BiosFmtU32 (Num, sizeof (Num), C->CsmRamMiB);
      BiosStrCpy (Out, OutSize, Num);
      BiosStrCat (Out, OutSize, " MiB");
      return;
    }
    case CTRL_SET_CSM_ISO:
      if (C->CsmIsoName[0] == '\0') {
        BiosStrCpy (Out, OutSize, "Auto-Detect");
      } else {
        BiosStrCpy (Out, OutSize, C->CsmIsoName);
      }
      return;
    case CTRL_SET_ARM_BOOT_ORDER: {
      static const char  *ArmOrders[4] = { "UEFI Order", "NVMe First", "USB First", "PXE Network" };
      BiosStrCpy (Out, OutSize, ArmOrders[C->ArmBootDeviceOrder < 4u ? C->ArmBootDeviceOrder : 0u]);
      return;
    }
    case CTRL_SET_CSM_BOOT_ORDER: {
      static const char  *CsmOrders[5] = {
        "Auto (ISO/USB/HDD)", "Optical ISO First", "USB Drive First", "SATA HDD First", "PXE Network Boot"
      };
      BiosStrCpy (Out, OutSize, CsmOrders[C->CsmBootDeviceOrder < 5u ? C->CsmBootDeviceOrder : 0u]);
      return;
    }
    case CTRL_SET_CSM_NIC:
      BiosStrCpy (Out, OutSize, C->CsmNicEnable ? "Enabled" : "Disabled");
      return;
    case CTRL_SET_CSM_PXE:
      BiosStrCpy (Out, OutSize, C->CsmPxeEnable ? "Enabled" : "Disabled");
      return;
    case CTRL_SET_CSM_AUDIO:
      BiosStrCpy (Out, OutSize, C->CsmAudioEnable ? "Enabled" : "Disabled");
      return;
    case CTRL_SET_CSM_USB:
      BiosStrCpy (Out, OutSize, C->CsmUsbEnable ? "Enabled" : "Disabled");
      return;
    case CTRL_SET_CSM_FULL_HEIGHT_SCALE:
      BiosStrCpy (Out, OutSize, C->CsmFullHeightScale ? "Aspect-Fit Full" : "Centered (1x/2x)");
      return;
    case CTRL_SET_UI_THEME:
      BiosStrCpy (Out, OutSize, mAuroraThemes[(C->UiTheme < AURORA_THEME_COUNT) ? C->UiTheme : AURORA_THEME_AURORA].Name);
      return;
    case CTRL_SET_TBT_IOMMU: {
      static const char  *Modes[AURORA_TBT_IOMMU_COUNT] = {
        "DART Identity", "Strict (Fault)", "Bypass (Legacy)", "Disabled"
      };
      BiosStrCpy (Out, OutSize, Modes[(C->TbtIommuMode < AURORA_TBT_IOMMU_COUNT) ? C->TbtIommuMode : 0u]);
      return;
    }
    case CTRL_SET_PCIE_REBAR:
      BiosStrCpy (Out, OutSize, C->PcieResizableBar ? "Enabled" : "Disabled");
      return;
    case CTRL_SET_SECBOOT_MODE:
      BiosStrCpy (Out, OutSize,
        State->Info.SecureBootMode == AURORA_SECBOOT_MODE_ENFORCE ? "Enabled (Enforce)" :
        (State->Info.SecureBootMode == AURORA_SECBOOT_MODE_AUDIT ? "Audit (Verify & Log)" : "Disabled"));
      return;
    case CTRL_SET_SECBOOT_PROFILE:
      BiosStrCpy (Out, OutSize,
        State->Info.KeyProfile == AURORA_SECBOOT_PROFILE_MS_ONLY ? "Microsoft Only" :
        (State->Info.KeyProfile == AURORA_SECBOOT_PROFILE_MS_AND_3P ? "Microsoft + 3rd Party" :
        (State->Info.KeyProfile == AURORA_SECBOOT_PROFILE_CUSTOM ? "Custom" : "None (Empty)")));
      return;
    default:
      Out[0] = '\0';
      return;
  }
}

static BOOLEAN
GetControlToggleBool (
  const AURORA_BIOS_STATE  *State,
  UINT32                   Id
  )
{
  switch (Id) {
    case CTRL_SET_DIRECT_SCANOUT: return State->Config.DirectScanout != 0u;
    case CTRL_SET_GPU_POOL:       return State->Config.GpuLocalPoolEnable != 0u;
    case CTRL_SET_FAST_BOOT:      return State->Config.FastBoot != 0u;
    case CTRL_SET_SPLASH_LOGO:    return State->Config.BootSplashLogo != 0u;
    case CTRL_SET_USB_AUTO:       return State->Config.UsbHidAutoConnect != 0u;
    case CTRL_SET_EXT_USB_BOOT:   return State->Config.ExternalUsbBoot != 0u;
    case CTRL_SET_ENTER_ONCE:     return State->Config.EnterBiosOnce != 0u;
    case CTRL_SET_VIRTUALIZATION: return State->Config.VirtualizationEnable != 0u;
    case CTRL_SET_CSM_ENABLE:     return (!IsSecureBootEnforced (State) && State->Config.CsmEnable != 0u);
    case CTRL_SET_CSM_TSO:        return State->Config.CsmTsoEnable != 0u;
    case CTRL_SET_CSM_HW_MMU:     return State->Config.CsmHwMmuEnable != 0u;
    case CTRL_SET_CSM_NIC:        return State->Config.CsmNicEnable != 0u;
    case CTRL_SET_CSM_PXE:        return State->Config.CsmPxeEnable != 0u;
    case CTRL_SET_CSM_AUDIO:      return State->Config.CsmAudioEnable != 0u;
    case CTRL_SET_CSM_USB:        return State->Config.CsmUsbEnable != 0u;
    case CTRL_SET_CSM_FULL_HEIGHT_SCALE: return State->Config.CsmFullHeightScale != 0u;
    case CTRL_SET_PCIE_REBAR:     return State->Config.PcieResizableBar != 0u;
    default:                      return FALSE;
  }
}

static const char *
GetItemHelpText (
  UINT32  Id
  )
{
  switch (Id) {
    case CTRL_SET_PERF_PROFILE:
      return "Select Apple Silicon power and thermal policy (Balanced, Performance, or Quiet).";
    case CTRL_SET_DIRECT_SCANOUT:
      return "Enable zero-copy direct scanout for DWM primary surfaces on DCP display.";
    case CTRL_SET_GPU_POOL:
      return "Reserve contiguous unified memory pool for native AGX WDDM driver.";
    case CTRL_SET_KBD_BACKLIGHT:
      return "Adjust built-in MacBook keyboard white LED backlight via FPWM0 when wired.";
    case CTRL_SET_SCALE_MODE:
      return "Choose 2x HiDPI scaling (crisp on Apple Retina panel) or raw 1x framebuffer mode.";
    case CTRL_SET_MOUSE_SPEED:
      return "Adjust Trackpad and USB Mouse pointer speed (Level 1 = slow, Level 10 = fast).";
    case CTRL_SET_FAST_BOOT:
      return "Skip non-essential boot delays and proceed directly to primary OS loader.";
    case CTRL_SET_SPLASH_LOGO:
      return "Display Aurora Silicon firmware splash banner during UEFI initialization.";
    case CTRL_SET_DEFAULT_TARGET:
      return "Choose whether normal startup boots Windows OS, UEFI Shell, UEFI Setup, or Aurora CSM x86/x64.";
    case CTRL_SET_BOOT_TIMEOUT:
      return "Seconds to wait for setup hotkey before booting default OS loader.";
    case CTRL_SET_SERIAL_DEBUG:
      return "Control serial debug logging verbosity during UEFI boot and driver init.";
    case CTRL_SET_USB_AUTO:
      return "Automatically scan USB Type-C HID controllers on UEFI Setup entry.";
    case CTRL_SET_EXT_USB_BOOT:
      return "Allow booting UEFI loaders from external USB storage devices.";
    case CTRL_SET_ENTER_ONCE:
      return "One-shot flag: enter Aurora UEFI Setup automatically on the next restart.";
    case CTRL_SET_VIRTUALIZATION:
      return "Expose ARMv8.4 FEAT_NV2 Virtual EL2 for Hyper-V, VBS, and WSL2. Disable to drop to native EL1 for max bare-metal speed.";
    case CTRL_SET_CSM_ENABLE:
      return "Enable Aurora CSM Mode to boot x86/x86_64 Legacy BIOS and Class-2 UEFI ISOs (mutually exclusive with Secure Boot Enforce).";
    case CTRL_SET_CSM_BOOT_MODE:
      return "Select Auto, Legacy BIOS CSM (El Torito), Class-2 UEFI x64 (with VBE INT 10h), or UEFI IA32 boot firmware.";
    case CTRL_SET_CSM_TSO:
      return "Use Apple Silicon hardware TSO (ACTLR_EL1.EnTSO) for barrier-free x86 memory ordering in the AArch64 DBT/JIT.";
    case CTRL_SET_CSM_HW_MMU:
      return "Map guest x86/x64 pages natively into TTBR1_EL1 (4 KiB + 2 MiB ARM64 superpages). Disable to use portable SoftTLB.";
    case CTRL_SET_CSM_VCPUS:
      return "Select x86/x64 guest vCPU count via PSCI SMP (Auto uses up to 4 P-cores; use 1 vCPU for legacy 16-bit DOS/Win95).";
    case CTRL_SET_CSM_RAM:
      return "Guest RAM for Aurora CSM (512-4096 MiB; 2048 MiB recommended for Win7/Win10 x64).";
    case CTRL_SET_CSM_ISO:
      return "Pick a discovered x86/x64 boot ISO (NVMe C:\\ISOs, USB/ESP, HvXfer), USB-Drive, or Auto-Detect.";
    case CTRL_SET_ARM_BOOT_ORDER:
      return "Native ARM64 UEFI boot priority persisted to ESP bios.cfg: UEFI Order, Internal NVMe First, External USB First, or PXE Network.";
    case CTRL_SET_CSM_BOOT_ORDER:
      return "CSM x86/x64 boot media order: Auto (ISO->USB->HDD->PXE), Optical ISO First, USB Drive First, SATA HDD First, or PXE Network Boot.";
    case CTRL_SET_CSM_NIC:
      return "Expose Intel 82540EM (e1000) Gigabit Ethernet PCI NIC to x86/x64 CSM guests (Windows, Linux, DOS).";
    case CTRL_SET_CSM_PXE:
      return "Enable real PXE Network Boot Option ROM over Intel e1000 (DHCP + TFTP NBP) for x86/x64 CSM guests.";
    case CTRL_SET_CSM_AUDIO:
      return "Enable Intel HD Audio (ICH6 HDA) + Sound Blaster 16 ISA audio devices for x86/x64 CSM guests.";
    case CTRL_SET_CSM_USB:
      return "Enable xHCI (USB 3.0) + UHCI (USB 1.1) host controllers for x86/x64 CSM guests.";
    case CTRL_SET_CSM_FULL_HEIGHT_SCALE:
      return "Scale x86/x64 CSM guest display to full native panel height while preserving aspect ratio (default ON). Disable for centered integer 1x/2x scaling.";
    case CTRL_SET_UI_THEME:
      return "Switch Aurora UEFI Setup color theme immediately: Aurora (logo cobalt sapphire & sunrise gold) or Classic Orange.";
    case CTRL_SET_TBT_IOMMU:
      return "Configure Apple DART IOMMU for Thunderbolt/USB4 PCIe (apciec): DART Identity (4-level 1:1 DRAM map for stock eGPU drivers), Strict (fault-trapped translation), Bypass (legacy hardware bypass with identity fallback), or Disabled (block PCIe DMA).";
    case CTRL_SET_PCIE_REBAR:
      return "Enable PCIe Resizable BAR (Cap 0x0015) for UEFI PciBusDxe and Thunderbolt/USB4 eGPUs (negotiates up to the full 8 GiB 64-bit BAR window per port on Apple Silicon).";
    case CTRL_SET_SECBOOT_MODE:
      return "UEFI Secure Boot policy: Disabled (Setup Mode), Audit (verify PE/COFF signatures & log to SEP without blocking), or Enabled (Enforce via DxeImageVerificationLib). WARNING: Enabled (Enforce) causes Windows ci.dll to reject testsigning on drivers unless production-signed; Audit is recommended for test-signed Windows dev boots.";
    case CTRL_SET_SECBOOT_PROFILE:
      return "Select official Microsoft 2011+2023 UEFI key bundle: Microsoft + 3rd Party (Windows PCA/UEFI + 3rd-Party UEFI CA & Option ROM) or Microsoft Only (Windows PCA 2011 + Windows UEFI CA 2023).";
    case CTRL_BTN_SECBOOT_ENROLL:
      return "Re-enroll KEK and db from the selected Key Store Profile (plus Aurora PK when Enabled/Enforce) and persist the authenticated variable store to ESP.";
    case CTRL_BTN_SECBOOT_CLEAR:
      return "Delete PK, KEK, db, and dbx, return firmware to UEFI Setup Mode (Secure Boot Disabled), and flush the cleared store to ESP.";
    case CTRL_BTN_LAUNCH_CSM:
      return "Save settings and immediately launch Aurora CSM to boot the selected x86/x64 media (ISO, USB, HDD, or PXE).";
    case CTRL_BTN_SAVE_EXIT:
      return "Write modified settings to UEFI NVRAM + ESP:\\EFI\\Aurora\\bios.cfg and boot OS.";
    case CTRL_BTN_DISCARD_EXIT:
      return "Discard unsaved changes and continue booting the configured OS.";
    default:
      return "Use Trackpad/Mouse to click controls, or Arrow keys + Enter. Press F2 to switch Easy / Advanced Mode.";
  }
}

// ---------------------------------------------------------------------------
// Easy Mode Renderer (1:1 Gigabyte Reference Layout)
// ---------------------------------------------------------------------------
static VOID
RenderEasyMode (
  const AURORA_BIOS_STATE  *State,
  UINT32                   *Buf
  )
{
  const AURORA_BIOS_THEME_PALETTE  *T = GetTheme (State);
  INT32                            W  = State->Width;
  INT32                            H  = State->Height;
  INT32                            I;
  char                             Tmp[64];
  char                             Num[24];

  // =========================================================================
  // LEFT COLUMN: Card 1 "Information" + Card 2 "Memory & Display"
  // =========================================================================
  {
    INT32  Lx = 24;
    INT32  Lw = 316;

    // Card 1: Information (Y = 128..354)
    DrawGigabyteCard (Buf, W, H, Lx, 128, Lw, 226, "Information", T);
    {
      INT32  Ky = 144;
      INT32  Vy = 28;
      INT32  Vx = Lx + 96;

      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Lx + 12, Ky + 0 * Vy, T->TextMuted, "Model:");
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx,      Ky + 0 * Vy, T->TextPri, State->Info.PlatformName);

      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Lx + 12, Ky + 1 * Vy, T->TextMuted, "BIOS Ver.:");
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx,      Ky + 1 * Vy, T->TextPri, State->Info.FirmwareVersion);

      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Lx + 12, Ky + 2 * Vy, T->TextMuted, "CPU:");
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx,      Ky + 2 * Vy, T->TextPri, State->Info.SocName);

      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Lx + 12, Ky + 3 * Vy, T->TextMuted, "Memory:");
      BiosFmtU32 (Num, sizeof (Num), (UINT32)((State->Info.TotalRamMiB + 512ULL) / 1024ULL));
      BiosStrCpy (Tmp, sizeof (Tmp), Num);
      BiosStrCat (Tmp, sizeof (Tmp), " GB Unified LPDDR5X");
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx,      Ky + 3 * Vy, T->TextPri, Tmp);

      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Lx + 12, Ky + 4 * Vy, T->TextMuted, "GPU:");
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx,      Ky + 4 * Vy, T->TextPri, State->Info.GpuName);

      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Lx + 12, Ky + 5 * Vy, T->TextMuted, "Input:");
      if (State->Info.MtpKbReady && State->Info.MtpTpReady) {
        DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Ky + 5 * Vy, T->Green, "KB + Trackpad LIVE");
      } else if (State->Info.MtpKbReady) {
        DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Ky + 5 * Vy, T->AccentHi, "Keyboard LIVE");
      } else {
        DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Ky + 5 * Vy, T->TextSec, "UEFI ConIn / Pointer");
      }

      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Lx + 12, Ky + 6 * Vy, T->TextMuted, "Kbd LED:");
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Ky + 6 * Vy,
        State->Info.KblActive ? T->Green : T->TextMuted,
        State->Info.KblActive ? "FPWM0 Active" : "Unavailable");
    }

    // Card 2: Memory & Display (mirrors Gigabyte DRAM Status card, Y = 390..H-52)
    DrawGigabyteCard (Buf, W, H, Lx, 390, Lw, H - 52 - 390, "Memory & Display", T);
    {
      INT32  Sy   = 402;
      INT32  Step = 22;
      INT32  Vx   = Lx + 106;
      INT32  DivY = (H >= 780) ? (H - 248) : (H - 226);

      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Lx + 12, Sy + 0 * Step, T->TextMuted, "UNIFIED_0");
      BiosFmtU32 (Num, sizeof (Num), (UINT32)State->Info.TotalRamMiB);
      BiosStrCpy (Tmp, sizeof (Tmp), Num);
      BiosStrCat (Tmp, sizeof (Tmp), " MB Active");
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Sy + 0 * Step, T->TextPri, Tmp);

      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Lx + 12, Sy + 1 * Step, T->TextMuted, "GPU_POOL");
      if (State->Config.GpuLocalPoolEnable == 0u) {
        DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Sy + 1 * Step, T->TextMuted, "Disabled");
      } else if (State->Info.GpuPoolActive) {
        UINT32  PoolMb = (State->Info.GpuPoolMiB > 0u) ? State->Info.GpuPoolMiB : 1024u;
        BiosFmtU32 (Num, sizeof (Num), PoolMb);
        BiosStrCpy (Tmp, sizeof (Tmp), Num);
        BiosStrCat (Tmp, sizeof (Tmp), " MB Reserved");
        DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Sy + 1 * Step, T->WarmHi, Tmp);
      } else if (State->Info.GpuPoolMiB > 0u) {
        BiosFmtU32 (Num, sizeof (Num), State->Info.GpuPoolMiB);
        BiosStrCpy (Tmp, sizeof (Tmp), Num);
        BiosStrCat (Tmp, sizeof (Tmp), " MB @ OS Boot");
        DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Sy + 1 * Step, T->WarmHi, Tmp);
      } else {
        DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Sy + 1 * Step, T->TextMuted, "No GPU Handoff");
      }

      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Lx + 12, Sy + 2 * Step, T->TextMuted, "DISPLAY");
      BiosFmtU32 (Tmp, sizeof (Tmp), State->Info.GopWidth);
      BiosStrCat (Tmp, sizeof (Tmp), "x");
      BiosFmtU32 (Num, sizeof (Num), State->Info.GopHeight);
      BiosStrCat (Tmp, sizeof (Tmp), Num);
      BiosStrCat (Tmp, sizeof (Tmp), (State->Info.GopBpp == 30u) ? " 30bpp" : " 32bpp");
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Sy + 2 * Step, T->TextPri, Tmp);

      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Lx + 12, Sy + 3 * Step, T->TextMuted, "INPUT_BUS");
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Sy + 3 * Step,
        State->Info.MtpActive ? T->Green : T->TextMuted,
        State->Info.MtpActive ? State->Info.InputBusName : "Inactive");

      FillRect (Buf, W, H, Lx + 10, DivY, Lw - 20, 1, T->Divider);
    }
  }

  // =========================================================================
  // CENTER-TOP: Floating Hero Telemetry (No Border - 1:1 Gigabyte!)
  // =========================================================================
  {
    INT32  C1 = 384;
    INT32  C2 = 592;
    INT32  C3 = 790;
    INT32  R1 = 128;
    INT32  R2 = 224;

    // Row 1 Col 1: CPU Cores
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, C1, R1, T->TextSec, "CPU Cores");
    BiosFmtU32 (Num, sizeof (Num), State->Info.CpuCores > 0u ? State->Info.CpuCores : 10u);
    DrawTextFace (Buf, W, H, &mAuroraFontHero, C1, R1 + 18, T->White, Num);
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, C1 + MeasureText (&mAuroraFontHero, Num) + 6, R1 + 32, T->TextSec, "ARMv9");
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, C1, R1 + 52, T->TextMuted, State->Info.SocShortName);

    // Row 1 Col 2: Display Resolution
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, C2, R1, T->TextSec, "Display");
    BiosFmtU32 (Tmp, sizeof (Tmp), State->Info.GopWidth);
    BiosStrCat (Tmp, sizeof (Tmp), "x");
    BiosFmtU32 (Num, sizeof (Num), State->Info.GopHeight);
    BiosStrCat (Tmp, sizeof (Tmp), Num);
    DrawTextFace (Buf, W, H, &mAuroraFontHero, C2, R1 + 18, T->White, Tmp);
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, C2, R1 + 52, T->TextMuted, State->Info.DisplayPanelName);

    // Row 1 Col 3: Unified RAM
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, C3, R1, T->TextSec, "Memory");
    BiosFmtU32 (Num, sizeof (Num), (UINT32)((State->Info.TotalRamMiB + 512ULL) / 1024ULL));
    BiosStrCat (Num, sizeof (Num), ".0");
    DrawTextFace (Buf, W, H, &mAuroraFontHero, C3, R1 + 18, T->White, Num);
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, C3 + MeasureText (&mAuroraFontHero, Num) + 6, R1 + 32, T->TextSec, "GB");
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, C3, R1 + 52, T->TextMuted, "LPDDR5X Unified");

    // Row 2 Col 1: GPU Local Pool
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, C1, R2, T->TextSec, "GPU Local Pool");
    {
      UINT32  PoolMb = 0u;
      if (State->Config.GpuLocalPoolEnable != 0u) {
        if (State->Info.GpuPoolActive) {
          PoolMb = (State->Info.GpuPoolMiB > 0u) ? State->Info.GpuPoolMiB : 1024u;
        } else if (State->Info.GpuPoolMiB > 0u) {
          PoolMb = State->Info.GpuPoolMiB;
        }
      }
      BiosFmtU32 (Num, sizeof (Num), PoolMb);
      BiosStrCat (Num, sizeof (Num), ".0");
      DrawTextFace (Buf, W, H, &mAuroraFontHero, C1, R2 + 18, T->White, Num);
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, C1 + MeasureText (&mAuroraFontHero, Num) + 6, R2 + 32, T->TextSec, "MB");
    }

    // Row 2 Col 2: Input Rate
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, C2, R2, T->TextSec, "Input Poll Rate");
    DrawTextFace (Buf, W, H, &mAuroraFontHero, C2, R2 + 18, T->White, "1000");
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, C2 + MeasureText (&mAuroraFontHero, "1000") + 6, R2 + 32, T->TextSec, "Hz");

    // Row 2 Col 3: Live Uptime (ticks visibly every second!)
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, C3, R2, T->TextSec, "Setup Uptime");
    {
      char  Mm[4];
      char  Ss[4];
      BiosFmt2D (Mm, (State->Info.UptimeSec / 60u) % 100u);
      BiosFmt2D (Ss, State->Info.UptimeSec % 60u);
      BiosStrCpy (Tmp, sizeof (Tmp), Mm);
      BiosStrCat (Tmp, sizeof (Tmp), ":");
      BiosStrCat (Tmp, sizeof (Tmp), Ss);
      DrawTextFace (Buf, W, H, &mAuroraFontHero, C3, R2 + 18, T->White, Tmp);
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, C3 + MeasureText (&mAuroraFontHero, Tmp) + 6, R2 + 32, T->WarmHi, "LIVE");
    }
  }

  // =========================================================================
  // TOP-RIGHT CARD: "Aurora PerfDrive" (1:1 Mirror of GIGABYTE PerfDrive!)
  // =========================================================================
  {
    INT32  Px = W - 324;
    INT32  Py = 114;
    INT32  Pw = 300;
    INT32  Ph = 188;

    FillRect (Buf, W, H, Px, Py, Pw, Ph, T->BgCard);
    DrawRectBorder (Buf, W, H, Px, Py, Pw, Ph, T->Border);
    // Signature glowing theme header strip
    FillGradV (Buf, W, H, Px + 1, Py + 1, Pw - 2, 30, T->PerfTop, T->PerfBot);
    if (T->UseLogoGradientBar != 0u) {
      FillGradH (Buf, W, H, Px, Py, Pw, 2, T->WarmAccent, T->Accent);
    } else {
      FillRect (Buf, W, H, Px, Py, Pw, 2, T->Accent);
    }
    FillRect (Buf, W, H, Px + 1, Py + 31, Pw - 2, 1, T->PerfDivider);
    DrawTextCentered (Buf, W, H, &mAuroraFontBold, Px, Py + 1, Pw, 30, T->PerfTitle, "Aurora PerfDrive");
  }

  // =========================================================================
  // MIDDLE ROW: 3 Side-by-Side Cards (Power & Thermal | Peripherals | Boot Sequence)
  // =========================================================================
  {
    INT32  MidY  = 338;
    INT32  MidH  = 196;
    INT32  Col1X = 360;
    INT32  Col1W = 300;
    INT32  Col2X = 674;
    INT32  Col2W = W - 324 - 14 - Col2X;
    INT32  Col3X = W - 324;
    INT32  Col3W = 300;

    // Card A: Power & Thermal (mirrors Smart Fan 6)
    DrawGigabyteCard (Buf, W, H, Col1X, MidY, Col1W, MidH, "Power & Thermal", T);
    DrawFanIcon (Buf, W, H, Col1X + 34, MidY + 34, 11, T->TextPri, T);
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col1X + 54, MidY + 20, T->TextMuted, "PROFILE");
    GetControlValueStr (State, CTRL_SET_PERF_PROFILE, Tmp, sizeof (Tmp));
    DrawTextFace (Buf, W, H, &mAuroraFontBody,  Col1X + 54, MidY + 38, T->White, Tmp);

    DrawFanIcon (Buf, W, H, Col1X + 178, MidY + 34, 11, State->Info.KblActive ? T->WarmHi : T->TextMuted, T);
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col1X + 198, MidY + 20, T->TextMuted, "KBD LED");
    GetControlValueStr (State, CTRL_SET_KBD_BACKLIGHT, Tmp, sizeof (Tmp));
    DrawTextFace (Buf, W, H, &mAuroraFontBody,  Col1X + 198, MidY + 38, T->White, Tmp);

    // Compact Secure Boot + SEP Measured Boot status badge inside Easy Mode middle card
    FillRect (Buf, W, H, Col1X + 12, MidY + 68, Col1W - 24, 1, T->Divider);
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col1X + 16, MidY + 78, T->TextMuted, "Secure Boot:");
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col1X + 114, MidY + 78,
      (State->Info.SecureBootMode == AURORA_SECBOOT_MODE_ENFORCE) ? T->Green :
      ((State->Info.SecureBootMode == AURORA_SECBOOT_MODE_AUDIT) ? T->Amber : T->TextSec),
      (State->Info.SecureBootMode == AURORA_SECBOOT_MODE_ENFORCE) ? "Enforce" :
      ((State->Info.SecureBootMode == AURORA_SECBOOT_MODE_AUDIT) ? "Audit" : "Disabled"));
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col1X + 16, MidY + 102, T->TextMuted, "SEP Measured:");
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col1X + 114, MidY + 102,
      State->Info.SepCsrLocked ? T->Green : (State->Info.SepCsrPresent ? T->WarmHi : T->TextMuted),
      State->Info.SepCsrLocked ? "Locked" : (State->Info.SepCsrPresent ? "Active" : "N/A"));

    // Card B: Peripherals (mirrors Peripherals)
    DrawGigabyteCard (Buf, W, H, Col2X, MidY, Col2W, MidH, "Peripherals", T);
    {
      INT32  Py = MidY + 18;
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col2X + 14, Py + 0 * 28, T->TextMuted, "DISK:");
      BiosFmtU32 (Num, sizeof (Num), (UINT32)State->Info.PrimaryDiskGiB);
      BiosStrCpy (Tmp, sizeof (Tmp), State->Info.StorageName);
      BiosStrCat (Tmp, sizeof (Tmp), " (");
      BiosStrCat (Tmp, sizeof (Tmp), Num);
      BiosStrCat (Tmp, sizeof (Tmp), " GB)");
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col2X + 64, Py + 0 * 28, T->TextPri, Tmp);

      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col2X + 14, Py + 1 * 28, T->TextMuted, "GPU:");
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col2X + 64, Py + 1 * 28, T->TextPri, State->Info.GpuName);

      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col2X + 14, Py + 2 * 28, T->TextMuted, "KBD:");
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col2X + 64, Py + 2 * 28,
        State->Info.MtpKbReady ? T->Green : T->TextSec,
        State->Info.MtpKbReady ? "Built-in / I0 LIVE" : "UEFI ConIn");

      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col2X + 14, Py + 3 * 28, T->TextMuted, "TPAD:");
      if (State->Info.MtpTpReady) {
        BiosStrCpy (Tmp, sizeof (Tmp), "Trackpad LIVE (");
        BiosStrCat (Tmp, sizeof (Tmp), State->Info.MtpFwSource);
        BiosStrCat (Tmp, sizeof (Tmp), ")");
        DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col2X + 64, Py + 3 * 28, T->Green, Tmp);
      } else {
        DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col2X + 64, Py + 3 * 28, T->Amber, "Inactive");
      }

      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col2X + 14, Py + 4 * 28, T->TextMuted, "RX:");
      BiosFmtU32 (Tmp, sizeof (Tmp), State->Info.MtpPacketsRx);
      BiosStrCat (Tmp, sizeof (Tmp), " pkts (");
      BiosFmtU32 (Num, sizeof (Num), State->Info.MtpKbReports);
      BiosStrCat (Tmp, sizeof (Tmp), Num);
      BiosStrCat (Tmp, sizeof (Tmp), "K / ");
      BiosFmtU32 (Num, sizeof (Num), State->Info.MtpTpReports);
      BiosStrCat (Tmp, sizeof (Tmp), Num);
      BiosStrCat (Tmp, sizeof (Tmp), "T)");
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col2X + 64, Py + 4 * 28, T->TextSec, Tmp);
    }

    // Card C: Boot Sequence (mirrors Boot Sequence with drive icon)
    DrawGigabyteCard (Buf, W, H, Col3X, MidY, Col3W, MidH, "Boot Sequence", T);
    DrawDriveIcon (Buf, W, H, Col3X + 18, MidY + 18, T);
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, Col3X + 56, MidY + 20, T->TextMuted, "Primary Boot Device");
    {
      const char  *PrimaryLabel = NULL;
      if (State->Config.DefaultBootTarget == AURORA_BOOT_TARGET_SHELL) {
        PrimaryLabel = "UEFI Internal Shell";
      } else if (State->Config.DefaultBootTarget == AURORA_BOOT_TARGET_BIOS) {
        PrimaryLabel = "Aurora UEFI Setup";
      } else if (State->Config.DefaultBootTarget == AURORA_BOOT_TARGET_CSM && State->Config.CsmEnable != 0u) {
        PrimaryLabel = "Aurora CSM (x86/x64)";
      } else if (State->Config.ArmPreferredBootLabel[0] != '\0') {
        PrimaryLabel = State->Config.ArmPreferredBootLabel;
      } else {
        UINT32  Bi;
        for (Bi = 0u; Bi < State->BootEntryCount; Bi++) {
          if (!State->BootEntries[Bi].IsShell) {
            PrimaryLabel = State->BootEntries[Bi].Description;
            break;
          }
        }
        if (PrimaryLabel == NULL && State->BootEntryCount > 0u) {
          PrimaryLabel = State->BootEntries[0].Description;
        }
      }
      if (PrimaryLabel != NULL) {
        DrawTextClipped (Buf, W, H, &mAuroraFontBody, Col3X + 56, MidY + 38, Col3W - 68, T->White, PrimaryLabel);
      } else {
        DrawTextFace (Buf, W, H, &mAuroraFontBody, Col3X + 56, MidY + 38, T->TextMuted, "No UEFI Entries");
      }
    }
    FillRect (Buf, W, H, Col3X + 10, MidY + 62, Col3W - 20, 1, T->Divider);
  }

  // =========================================================================
  // BOTTOM WIDE CARD: "Quick Access" (1:1 Mirror of Gigabyte Quick Access!)
  // =========================================================================
  {
    INT32  QaX = 360;
    INT32  QaW = W - QaX - 24;
    INT32  QaY = 568;
    INT32  QaH = H - 52 - QaY;
    DrawGigabyteCard (Buf, W, H, QaX, QaY, QaW, QaH, "Quick Access", T);
  }

  // =========================================================================
  // Render Interactive Controls Registered for Easy Mode
  // =========================================================================
  for (I = 0; I < State->ControlCount; I++) {
    const AURORA_UI_RECT  *R = &State->Controls[I];
    BOOLEAN               Hov = (I == State->HoveredCtrlIdx);
    BOOLEAN               Foc = (I == State->FocusedCtrlIdx);

    if (R->Kind == AURORA_CTRL_MODE_TAB || R->Kind == AURORA_CTRL_UTIL_BTN) {
      continue;  // Drawn in shared header
    }

    if (R->Kind == AURORA_CTRL_TOGGLE) {
      BOOLEAN  On = GetControlToggleBool (State, R->Id);
      if (Hov || Foc) {
        FillRect (Buf, W, H, R->X - 4, R->Y - 1, R->W + 8, R->H + 2, Foc ? T->BgRowFoc : T->BgRowHov);
        FillRect (Buf, W, H, R->X - 4, R->Y - 1, 2, R->H + 2, T->Accent);
      }
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, R->X + 2, R->Y + (R->H - (INT32)mAuroraFontSmall.LineHeight) / 2,
        (Hov || Foc) ? T->White : (On ? T->TextPri : T->TextSec),
        GetControlLabel (R->Id));
      DrawGigabyteToggle (Buf, W, H, R->X + R->W - 46, R->Y + (R->H - 18) / 2, On, T);
    } else if (R->Kind == AURORA_CTRL_CHOICE) {
      INT32  DropW = (R->W > 260) ? 132 : 108;
      if (Hov || Foc) {
        FillRect (Buf, W, H, R->X - 4, R->Y - 1, R->W + 8, R->H + 2, Foc ? T->BgRowFoc : T->BgRowHov);
      }
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, R->X + 2, R->Y + (R->H - (INT32)mAuroraFontSmall.LineHeight) / 2,
        (Hov || Foc) ? T->White : T->TextPri,
        GetControlLabel (R->Id));
      GetControlValueStr (State, R->Id, Tmp, sizeof (Tmp));
      DrawGigabyteDropdown (Buf, W, H, R->X + R->W - DropW, R->Y + 1, DropW, R->H - 2, Hov, Foc, Tmp, T);
    } else if (R->Kind == AURORA_CTRL_BUTTON) {
      const char  *Lbl = "Action";
      UINT32      TCol = (Hov || Foc) ? T->White : T->TextPri;
      if (R->Id == CTRL_EASY_POWER_BTN) {
        Lbl  = "Power & Thermal Setup";
        TCol = T->WarmHi;
      } else if (R->Id == CTRL_EASY_QA_SHELL) {
        Lbl = "UEFI Shell";
      } else if (R->Id == CTRL_EASY_QA_SYSINFO) {
        Lbl = "System & Input Info";
      } else if (R->Id == CTRL_EASY_QA_BOOT) {
        Lbl = "Boot Priority Setup";
      }
      DrawMetallicButton (Buf, W, H, R->X, R->Y, R->W, R->H, Hov, Foc, TCol, Lbl, T);
    } else if (R->Kind == AURORA_CTRL_BOOT_ROW) {
      UINT32   Idx = R->Param;
      BOOLEAN  Sel = (Idx == State->SelectedBootIdx);
      if (Sel || Hov || Foc) {
        FillRect (Buf, W, H, R->X, R->Y, R->W, R->H, Sel ? T->BgRowFoc : T->BgRowHov);
        FillRect (Buf, W, H, R->X, R->Y, 3, R->H, Sel ? T->AccentHi : T->Accent);
      }
      if (Idx < State->BootEntryCount) {
        const char  *Tag;
        UINT32      TagFg;
        UINT32      TagBg;
        INT32       TextX;
        GetMediaBadge (T, &State->BootEntries[Idx], &Tag, &TagFg, &TagBg);
        BiosFmtU32 (Num, sizeof (Num), Idx + 1u);
        BiosStrCpy (Tmp, sizeof (Tmp), Num);
        BiosStrCat (Tmp, sizeof (Tmp), ".");
        DrawTextFace (Buf, W, H, &mAuroraFontSmall, R->X + 6, R->Y + 4, T->TextMuted, Tmp);
        DrawTextFace (Buf, W, H, &mAuroraFontSmall, R->X + 24, R->Y + 4, TagFg, Tag);
        TextX = R->X + 28 + MeasureText (&mAuroraFontSmall, Tag);
        DrawTextClipped (
          Buf, W, H, &mAuroraFontSmall, TextX, R->Y + 4,
          (R->X + R->W - 6) - TextX,
          Sel ? T->White : T->TextSec,
          State->BootEntries[Idx].Description
          );
      }
    }
  }
}

// ---------------------------------------------------------------------------
// Advanced Mode Renderer (Authentic Gigabyte Advanced Mode 1:1)
// ---------------------------------------------------------------------------
static VOID
RenderAdvancedMode (
  const AURORA_BIOS_STATE  *State,
  UINT32                   *Buf
  )
{
  static const char  *SubTabNames[AURORA_TAB_COUNT] = {
    "Tweaker", "Settings", "Security", "System Info.", "Boot", "Save & Exit"
  };
  const AURORA_BIOS_THEME_PALETTE  *T    = GetTheme (State);
  INT32                            W     = State->Width;
  INT32                            H     = State->Height;
  INT32                            PaneX = 24;
  INT32                            PaneY = 148;
  INT32                            PaneW = W - 384;
  INT32                            PaneH = H - 52 - PaneY;
  INT32                            SideX = PaneX + PaneW + 16;
  INT32                            SideW = W - SideX - 24;
  INT32                            I;
  char                             Tmp[128];
  char                             Num[24];

  // Sub-tab bar underline
  FillRect (Buf, W, H, 24, 136, W - 48, 1, T->Border);

  // Main Left Settings Container
  FillRect (Buf, W, H, PaneX, PaneY, PaneW, PaneH, T->BgCard);
  DrawRectBorder (Buf, W, H, PaneX, PaneY, PaneW, PaneH, T->Border);

  // Right Sidebar: Hardware Monitor + Item Help
  DrawGigabyteCard (Buf, W, H, SideX, PaneY + 22, SideW, 286, "Hardware Monitor", T);
  {
    INT32  Hy = PaneY + 36;
    INT32  Vx = SideX + 132;

    DrawTextFace (Buf, W, H, &mAuroraFontSmall, SideX + 14, Hy + 0 * 28, T->TextMuted, "Platform");
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx,         Hy + 0 * 28, T->TextPri, State->Info.PlatformName);

    DrawTextFace (Buf, W, H, &mAuroraFontSmall, SideX + 14, Hy + 1 * 28, T->TextMuted, "Processor");
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx,         Hy + 1 * 28, T->TextPri, State->Info.SocShortName);

    DrawTextFace (Buf, W, H, &mAuroraFontSmall, SideX + 14, Hy + 2 * 28, T->TextMuted, "Unified Memory");
    BiosFmtU32 (Num, sizeof (Num), (UINT32)((State->Info.TotalRamMiB + 512ULL) / 1024ULL));
    BiosStrCpy (Tmp, sizeof (Tmp), Num);
    BiosStrCat (Tmp, sizeof (Tmp), " GB");
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx,         Hy + 2 * 28, T->TextPri, Tmp);

    DrawTextFace (Buf, W, H, &mAuroraFontSmall, SideX + 14, Hy + 3 * 28, T->TextMuted, "GPU Local Pool");
    if (State->Config.GpuLocalPoolEnable == 0u) {
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Hy + 3 * 28, T->TextMuted, "Off");
    } else if (State->Info.GpuPoolActive) {
      UINT32  PoolMb = (State->Info.GpuPoolMiB > 0u) ? State->Info.GpuPoolMiB : 1024u;
      BiosFmtU32 (Num, sizeof (Num), PoolMb);
      BiosStrCpy (Tmp, sizeof (Tmp), Num);
      BiosStrCat (Tmp, sizeof (Tmp), " MB Active");
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Hy + 3 * 28, T->WarmHi, Tmp);
    } else if (State->Info.GpuPoolMiB > 0u) {
      BiosFmtU32 (Num, sizeof (Num), State->Info.GpuPoolMiB);
      BiosStrCpy (Tmp, sizeof (Tmp), Num);
      BiosStrCat (Tmp, sizeof (Tmp), " MB @ Boot");
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Hy + 3 * 28, T->WarmHi, Tmp);
    } else {
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Hy + 3 * 28, T->TextMuted, "Unavailable");
    }

    DrawTextFace (Buf, W, H, &mAuroraFontSmall, SideX + 14, Hy + 4 * 28, T->TextMuted, "MTP Keyboard");
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx,         Hy + 4 * 28,
      State->Info.MtpKbReady ? T->Green : T->TextSec,
      State->Info.MtpKbReady ? "LIVE" : "Fallback");

    DrawTextFace (Buf, W, H, &mAuroraFontSmall, SideX + 14, Hy + 5 * 28, T->TextMuted, "MTP Trackpad");
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx,         Hy + 5 * 28,
      State->Info.MtpTpReady ? T->Green : T->Amber,
      State->Info.MtpTpReady ? "LIVE" : "Inactive");

    DrawTextFace (Buf, W, H, &mAuroraFontSmall, SideX + 14, Hy + 6 * 28, T->TextMuted, "Kbd Backlight");
    GetControlValueStr (State, CTRL_SET_KBD_BACKLIGHT, Tmp, sizeof (Tmp));
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx,         Hy + 6 * 28,
      State->Info.KblActive ? T->WarmHi : T->TextMuted, Tmp);

    DrawTextFace (Buf, W, H, &mAuroraFontSmall, SideX + 14, Hy + 7 * 28, T->TextMuted, "Unsaved Edits");
    BiosFmtU32 (Num, sizeof (Num), AuroraBiosCountModified (State));
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx,         Hy + 7 * 28,
      AuroraBiosCountModified (State) > 0u ? T->Amber : T->Green, Num);

    DrawTextFace (Buf, W, H, &mAuroraFontSmall, SideX + 14, Hy + 8 * 28, T->TextMuted, "Setup Uptime");
    {
      char  Mm[4];
      char  Ss[4];
      BiosFmt2D (Mm, (State->Info.UptimeSec / 60u) % 100u);
      BiosFmt2D (Ss, State->Info.UptimeSec % 60u);
      BiosStrCpy (Tmp, sizeof (Tmp), Mm);
      BiosStrCat (Tmp, sizeof (Tmp), ":");
      BiosStrCat (Tmp, sizeof (Tmp), Ss);
      DrawTextFace (Buf, W, H, &mAuroraFontSmall, Vx, Hy + 8 * 28, T->White, Tmp);
    }
  }

  // Right Bottom Sidebar: Contextual Item Help
  {
    INT32   HelpY  = PaneY + 340;
    INT32   HelpH  = H - 52 - HelpY;
    UINT32  HelpId = 0;

    if (State->HoveredCtrlIdx >= 0 && State->HoveredCtrlIdx < State->ControlCount) {
      HelpId = State->Controls[State->HoveredCtrlIdx].Id;
    } else if (State->FocusedCtrlIdx >= 0 && State->FocusedCtrlIdx < State->ControlCount) {
      HelpId = State->Controls[State->FocusedCtrlIdx].Id;
    }
    DrawGigabyteCard (Buf, W, H, SideX, HelpY, SideW, HelpH, "Item Help", T);
    if (T->UseLogoGradientBar != 0u) {
      FillGradH (Buf, W, H, SideX + 1, HelpY + 1, SideW - 2, 2, T->WarmAccent, T->Accent);
    } else {
      FillRect (Buf, W, H, SideX + 1, HelpY + 1, SideW - 2, 2, T->Accent);
    }

    // Simple word-wrap for contextual help inside sidebar
    {
      const char  *Msg = GetItemHelpText (HelpId);
      char        Line[48];
      INT32       Ly   = HelpY + 18;
      UINTN       Pos  = 0;

      while (Msg[Pos] != '\0' && Ly + 20 < HelpY + HelpH - 54) {
        UINTN  Len = 0;
        UINTN  LastSpace = 0;
        while (Msg[Pos + Len] != '\0' && Len < 40u) {
          if (Msg[Pos + Len] == ' ') LastSpace = Len;
          Len++;
        }
        if (Msg[Pos + Len] != '\0' && LastSpace > 0u) {
          Len = LastSpace;
        }
        BiosCopy (Line, Msg + Pos, Len);
        Line[Len] = '\0';
        DrawTextFace (Buf, W, H, &mAuroraFontSmall, SideX + 14, Ly, T->TextPri, Line);
        Ly += 20;
        Pos += Len;
        while (Msg[Pos] == ' ') Pos++;
      }
    }

    FillRect (Buf, W, H, SideX + 12, HelpY + HelpH - 52, SideW - 24, 1, T->Divider);
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, SideX + 14, HelpY + HelpH - 42, T->TextMuted, "Arrows / Mouse: Select & Change");
    DrawTextFace (Buf, W, H, &mAuroraFontSmall, SideX + 14, HelpY + HelpH - 24, T->TextMuted, "F2: Easy Mode   |   F10: Save & Exit");
  }

  // If Security tab is open, render live UEFI Secure Boot + Apple SEP Measured Boot telemetry
  if (State->ActiveTab == AURORA_TAB_SECURITY) {
    INT32       Sy = PaneY + 18;
    INT32       Step = 28;
    INT32       Vx = PaneX + 240;
    const char  *SbModeStr;
    UINT32      SbModeCol;
    const char  *ProfStr;
    const char  *PolicyStr;
    const char  *StateStr;
    const char  *FlavStr;

    DrawTextFace (Buf, W, H, &mAuroraFontBold, PaneX + 18, Sy, T->WarmHi, "UEFI Secure Boot & Apple SEP Measured Boot");
    Sy += 30;

    if (State->Info.SecureBootEnabled || State->Info.SecureBootMode == AURORA_SECBOOT_MODE_ENFORCE) {
      SbModeStr = "Enabled (Enforce)";
      SbModeCol = T->Green;
    } else if (State->Info.SecureBootMode == AURORA_SECBOOT_MODE_AUDIT) {
      SbModeStr = "Audit (Verify & Log)";
      SbModeCol = T->Amber;
    } else {
      SbModeStr = "Disabled";
      SbModeCol = T->TextSec;
    }

    BiosStrCpy (Tmp, sizeof (Tmp), SbModeStr);
    BiosStrCat (Tmp, sizeof (Tmp), State->Info.SetupMode ? "  |  SetupMode: 1 (Setup)" : "  |  SetupMode: 0 (User)");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 0 * Step, T->TextSec, "UEFI Secure Boot");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx,         Sy + 0 * Step, SbModeCol, Tmp);

    ProfStr = (State->Info.KeyProfile == AURORA_SECBOOT_PROFILE_MS_ONLY)   ? "Microsoft Only" :
              (State->Info.KeyProfile == AURORA_SECBOOT_PROFILE_MS_AND_3P) ? "Microsoft + 3rd Party" :
              (State->Info.KeyProfile == AURORA_SECBOOT_PROFILE_CUSTOM)    ? "Custom" : "None (Empty)";
    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 1 * Step, T->TextSec, "Active Key Profile");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx,         Sy + 1 * Step, T->White, ProfStr);

    BiosStrCpy (Tmp, sizeof (Tmp), "PK: ");
    BiosFmtU32 (Num, sizeof (Num), State->Info.PkCount);
    BiosStrCat (Tmp, sizeof (Tmp), Num);
    BiosStrCat (Tmp, sizeof (Tmp), "   |   KEK: ");
    BiosFmtU32 (Num, sizeof (Num), State->Info.KekCount);
    BiosStrCat (Tmp, sizeof (Tmp), Num);
    BiosStrCat (Tmp, sizeof (Tmp), "   |   db: ");
    BiosFmtU32 (Num, sizeof (Num), State->Info.DbCount);
    BiosStrCat (Tmp, sizeof (Tmp), Num);
    BiosStrCat (Tmp, sizeof (Tmp), "   |   dbx: ");
    BiosFmtU32 (Num, sizeof (Num), State->Info.DbxCount);
    BiosStrCat (Tmp, sizeof (Tmp), Num);
    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 2 * Step, T->TextSec, "Enrolled Key Store");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx,         Sy + 2 * Step, T->TextPri, Tmp);

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 3 * Step, T->TextSec, "Aura Stage 1/2 Chain");
    if (!State->Info.AuraSecBootPresent) {
      DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx, Sy + 3 * Step, T->TextMuted, "Not Present (Direct Boot)");
    } else {
      PolicyStr = (State->Info.AuraPolicy == 2u) ? "Enforce" : ((State->Info.AuraPolicy == 1u) ? "Audit" : "Off");
      StateStr  = (State->Info.AuraState == 2u)  ? "Verified" :
                  ((State->Info.AuraState == 1u) ? "Partial" : "Unverified");
      FlavStr   = (State->Info.AuraFlavour == 1u) ? "Secure" : "Dev";
      BiosStrCpy (Tmp, sizeof (Tmp), "Policy: ");
      BiosStrCat (Tmp, sizeof (Tmp), PolicyStr);
      BiosStrCat (Tmp, sizeof (Tmp), "  |  State: ");
      BiosStrCat (Tmp, sizeof (Tmp), StateStr);
      BiosStrCat (Tmp, sizeof (Tmp), "  |  ");
      BiosStrCat (Tmp, sizeof (Tmp), FlavStr);
      DrawTextClipped (Buf, W, H, &mAuroraFontBody, Vx, Sy + 3 * Step, (PaneX + PaneW - 14) - Vx,
        (State->Info.AuraState == 2u) ? T->Green : T->Amber, Tmp);
    }

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 4 * Step, T->TextSec, "SEP Measured Boot");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx,         Sy + 4 * Step,
      State->Info.SepCsrLocked ? T->Green : (State->Info.SepCsrPresent ? T->WarmHi : T->TextMuted),
      State->Info.SepCsrLocked ? "Locked (Hardware CSR Ratcheted)" :
      (State->Info.SepCsrPresent ? "Active (Hardware SEP SKS CSR)" : "N/A (No SEP CSR Handoff)"));

    BiosFmtU32 (Tmp, sizeof (Tmp), State->Info.SepEventCount);
    BiosStrCat (Tmp, sizeof (Tmp), " measured boot events");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 5 * Step, T->TextSec, "SEP Event Log");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx,         Sy + 5 * Step, T->TextPri, Tmp);

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 6 * Step, T->TextSec, "SEP CSR Digest");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx,         Sy + 6 * Step, T->AccentHi,
      (State->Info.SepDigestPrefix[0] != '\0') ? State->Info.SepDigestPrefix : "N/A");

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 7 * Step, T->TextSec, "Windows CI Notice");
    DrawTextClipped (Buf, W, H, &mAuroraFontSmall, Vx, Sy + 7 * Step + 2, (PaneX + PaneW - 14) - Vx, T->Amber,
      "Enforce blocks Windows testsigning on drivers; use Audit for dev boots");

    FillRect (Buf, W, H, PaneX + 12, 424, PaneW - 24, 1, T->Divider);
    DrawTextFace (Buf, W, H, &mAuroraFontBold, PaneX + 16, 432, T->WarmHi, "UEFI Secure Boot Policy & Key Provisioning");
  } else if (State->ActiveTab == AURORA_TAB_SYSINFO) {
    INT32  Sy = PaneY + 18;
    INT32  Step = 27;
    INT32  Vx = PaneX + 260;

    DrawTextFace (Buf, W, H, &mAuroraFontBold, PaneX + 18, Sy, T->WarmHi, "System & Native Input Diagnostics");
    Sy += 30;

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 0 * Step, T->TextSec, "Platform / Board");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx,         Sy + 0 * Step, T->White, State->Info.PlatformName);

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 1 * Step, T->TextSec, "Processor / SoC");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx,         Sy + 1 * Step, T->White, State->Info.SocName);

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 2 * Step, T->TextSec, "UEFI Firmware Build");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx,         Sy + 2 * Step, T->White, State->Info.FirmwareVersion);

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 3 * Step, T->TextSec, "Graphics Output (GOP)");
    BiosFmtU32 (Tmp, sizeof (Tmp), State->Info.GopWidth);
    BiosStrCat (Tmp, sizeof (Tmp), " x ");
    BiosFmtU32 (Num, sizeof (Num), State->Info.GopHeight);
    BiosStrCat (Tmp, sizeof (Tmp), Num);
    BiosStrCat (Tmp, sizeof (Tmp), "  (32 bpp, 2x HiDPI)");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx,         Sy + 3 * Step, T->White, Tmp);

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 4 * Step, T->TextSec, "Storage / ESP");
    BiosFmtU32 (Num, sizeof (Num), (UINT32)State->Info.PrimaryDiskGiB);
    BiosStrCpy (Tmp, sizeof (Tmp), Num);
    BiosStrCat (Tmp, sizeof (Tmp), " GB ");
    BiosStrCat (Tmp, sizeof (Tmp), State->Info.StorageName);
    BiosStrCat (Tmp, sizeof (Tmp), "  |  ESP: ");
    BiosStrCat (Tmp, sizeof (Tmp), State->Info.EspWritable ? "Writable" : "Read-Only");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx,         Sy + 4 * Step, T->White, Tmp);

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 5 * Step, T->TextSec, "Apple MTP Keyboard");
    BiosStrCpy (Tmp, sizeof (Tmp), State->Info.MtpKbReady ? "ACTIVE  (" : "INACTIVE  (");
    BiosFmtU32 (Num, sizeof (Num), State->Info.MtpKbReports);
    BiosStrCat (Tmp, sizeof (Tmp), Num);
    BiosStrCat (Tmp, sizeof (Tmp), " reports, ");
    BiosFmtU32 (Num, sizeof (Num), State->Info.KeyPresses);
    BiosStrCat (Tmp, sizeof (Tmp), Num);
    BiosStrCat (Tmp, sizeof (Tmp), " key events)");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx,         Sy + 5 * Step, State->Info.MtpKbReady ? T->Green : T->Amber, Tmp);

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 6 * Step, T->TextSec, "Apple MTP Trackpad");
    BiosStrCpy (Tmp, sizeof (Tmp), State->Info.MtpTpReady ? "ACTIVE  (FW: " : "INACTIVE  (FW: ");
    BiosStrCat (Tmp, sizeof (Tmp), State->Info.MtpFwSource);
    BiosStrCat (Tmp, sizeof (Tmp), ", ");
    BiosFmtU32 (Num, sizeof (Num), State->Info.MtpTpReports);
    BiosStrCat (Tmp, sizeof (Tmp), Num);
    BiosStrCat (Tmp, sizeof (Tmp), " reports)");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx,         Sy + 6 * Step, State->Info.MtpTpReady ? T->Green : T->Amber, Tmp);

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 7 * Step, T->TextSec, "Keyboard Backlight (FPWM0)");
    GetControlValueStr (State, CTRL_SET_KBD_BACKLIGHT, Tmp, sizeof (Tmp));
    BiosStrCat (Tmp, sizeof (Tmp), State->Info.KblActive ? "  (Hardware Active)" : "  (Unavailable)");
    DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx,         Sy + 7 * Step, State->Info.KblActive ? T->WarmHi : T->TextMuted, Tmp);

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 8 * Step, T->TextSec, "Live Pointer Telemetry");
    BiosStrCpy (Tmp, sizeof (Tmp), "Pos (");
    BiosFmtI32 (Num, sizeof (Num), State->MouseX);
    BiosStrCat (Tmp, sizeof (Tmp), Num);
    BiosStrCat (Tmp, sizeof (Tmp), ", ");
    BiosFmtI32 (Num, sizeof (Num), State->MouseY);
    BiosStrCat (Tmp, sizeof (Tmp), Num);
    BiosStrCat (Tmp, sizeof (Tmp), ")  |  Delta (");
    BiosFmtI32 (Num, sizeof (Num), State->Info.LastRawDx);
    BiosStrCat (Tmp, sizeof (Tmp), Num);
    BiosStrCat (Tmp, sizeof (Tmp), ", ");
    BiosFmtI32 (Num, sizeof (Num), State->Info.LastRawDy);
    BiosStrCat (Tmp, sizeof (Tmp), Num);
    BiosStrCat (Tmp, sizeof (Tmp), ")  |  Clicks: ");
    BiosFmtU32 (Num, sizeof (Num), State->Info.MouseClicks);
    BiosStrCat (Tmp, sizeof (Tmp), Num);
    DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx,         Sy + 8 * Step, T->TextPri, Tmp);

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 9 * Step, T->TextSec, "CPU Virtualization (EL2)");
    if (!State->Info.VirtSupported) {
      DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx, Sy + 9 * Step, T->TextMuted, "Unavailable (EL1 Boot Profile)");
    } else if (State->Config.VirtualizationEnable != 0u) {
      DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx, Sy + 9 * Step, T->Green, "FEAT_NV2 Armed  (Hyper-V / WSL2 Ready)");
    } else {
      DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx, Sy + 9 * Step, T->Amber, "FEAT_NV2 Armed  (Disarms to EL1 on OS Boot)");
    }

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 10 * Step, T->TextSec, "Aurora CSM Engine (x86/x64)");
    if (State->Config.CsmEnable == 0u) {
      DrawTextFace (Buf, W, H, &mAuroraFontBody, Vx, Sy + 10 * Step, T->TextMuted, "Disabled  (Native ARM64 UEFI Only)");
    } else {
      BiosStrCpy (Tmp, sizeof (Tmp), (State->Info.CsmTsoSupported && State->Config.CsmTsoEnable) ? "HW TSO" : "SW Order");
      BiosStrCat (Tmp, sizeof (Tmp), (State->Info.CsmHwMmuSupported && State->Config.CsmHwMmuEnable) ? " + EL1 MMU" : " + SoftTLB");
      BiosStrCat (Tmp, sizeof (Tmp), " + ");
      BiosFmtU32 (Num, sizeof (Num), State->Config.CsmVcpuCount > 0u ? (UINT32)State->Config.CsmVcpuCount : (State->Info.CsmMaxVcpus > 0u ? State->Info.CsmMaxVcpus : 4u));
      BiosStrCat (Tmp, sizeof (Tmp), Num);
      BiosStrCat (Tmp, sizeof (Tmp), "vCPU");
      if (State->Config.CsmNicEnable && State->Config.CsmPxeEnable) {
        BiosStrCat (Tmp, sizeof (Tmp), " + e1000/PXE");
      } else if (State->Config.CsmNicEnable) {
        BiosStrCat (Tmp, sizeof (Tmp), " + e1000");
      } else if (State->Config.CsmPxeEnable) {
        BiosStrCat (Tmp, sizeof (Tmp), " + PXE");
      }
      if (State->Config.CsmAudioEnable) {
        BiosStrCat (Tmp, sizeof (Tmp), " + HDA");
      }
      if (State->Config.CsmUsbEnable) {
        BiosStrCat (Tmp, sizeof (Tmp), " + xHCI");
      }
      DrawTextClipped (Buf, W, H, &mAuroraFontBody, Vx, Sy + 10 * Step, (PaneX + PaneW - 14) - Vx, T->Green, Tmp);
    }

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 11 * Step, T->TextSec, "Boot Priority Policy");
    {
      char  ArmStr[32];
      char  CsmStr[32];
      GetControlValueStr (State, CTRL_SET_ARM_BOOT_ORDER, ArmStr, sizeof (ArmStr));
      GetControlValueStr (State, CTRL_SET_CSM_BOOT_ORDER, CsmStr, sizeof (CsmStr));
      BiosStrCpy (Tmp, sizeof (Tmp), "ARM64: ");
      BiosStrCat (Tmp, sizeof (Tmp), ArmStr);
      if (State->Config.ArmPreferredBootLabel[0] != '\0') {
        BiosStrCat (Tmp, sizeof (Tmp), " (");
        BiosStrCat (Tmp, sizeof (Tmp), State->Config.ArmPreferredBootLabel);
        BiosStrCat (Tmp, sizeof (Tmp), ")");
      }
      BiosStrCat (Tmp, sizeof (Tmp), "  |  CSM: ");
      BiosStrCat (Tmp, sizeof (Tmp), CsmStr);
      DrawTextClipped (Buf, W, H, &mAuroraFontBody, Vx, Sy + 11 * Step, (PaneX + PaneW - 14) - Vx, T->TextPri, Tmp);
    }

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 12 * Step, T->TextSec, "Thunderbolt / eGPU");
    {
      char  IommuStr[32];
      GetControlValueStr (State, CTRL_SET_TBT_IOMMU, IommuStr, sizeof (IommuStr));
      BiosFmtU32 (Num, sizeof (Num), State->Info.TbtPortCount);
      BiosStrCpy (Tmp, sizeof (Tmp), Num);
      BiosStrCat (Tmp, sizeof (Tmp), " TBT (");
      BiosFmtU32 (Num, sizeof (Num), (UINT32)(State->Info.TbtMmio64MiB / 1024ULL));
      BiosStrCat (Tmp, sizeof (Tmp), Num);
      BiosStrCat (Tmp, sizeof (Tmp), "G BAR) | ");
      BiosStrCat (Tmp, sizeof (Tmp), IommuStr);
      BiosStrCat (Tmp, sizeof (Tmp), State->Config.PcieResizableBar ? " | ReBAR ON | " : " | ReBAR OFF | ");
      BiosStrCat (Tmp, sizeof (Tmp), State->Info.ExternalGpuName);
      DrawTextClipped (
        Buf, W, H, &mAuroraFontBody, Vx, Sy + 12 * Step, (PaneX + PaneW - 14) - Vx,
        State->Info.ExternalGpuFound ? T->Green : T->TextPri, Tmp
        );
    }

    DrawTextFace (Buf, W, H, &mAuroraFontBody, PaneX + 18, Sy + 13 * Step, T->TextSec, "Secure Boot / SEP");
    {
      BiosStrCpy (Tmp, sizeof (Tmp), "Secure Boot: ");
      BiosStrCat (Tmp, sizeof (Tmp),
        (State->Info.SecureBootMode == AURORA_SECBOOT_MODE_ENFORCE) ? "Enforce" :
        ((State->Info.SecureBootMode == AURORA_SECBOOT_MODE_AUDIT) ? "Audit" : "Disabled"));
      BiosStrCat (Tmp, sizeof (Tmp), "  |  SEP Measured Boot: ");
      BiosStrCat (Tmp, sizeof (Tmp),
        State->Info.SepCsrLocked ? "Locked" : (State->Info.SepCsrPresent ? "Active" : "N/A"));
      DrawTextClipped (
        Buf, W, H, &mAuroraFontBody, Vx, Sy + 13 * Step, (PaneX + PaneW - 14) - Vx,
        (State->Info.SecureBootMode == AURORA_SECBOOT_MODE_ENFORCE) ? T->Green :
        ((State->Info.SecureBootMode == AURORA_SECBOOT_MODE_AUDIT) ? T->Amber : T->TextPri),
        Tmp
        );
    }
  } else if (State->ActiveTab == AURORA_TAB_SETTINGS) {
    FillRect (Buf, W, H, PaneX + 12, 326, PaneW - 24, 1, T->Divider);
    DrawTextFace (Buf, W, H, &mAuroraFontBold, PaneX + 16, 333, T->WarmHi, "Thunderbolt / PCIe eGPU (IOMMU & ReBAR)");
    FillRect (Buf, W, H, PaneX + 12, 425, PaneW - 24, 1, T->Divider);
    DrawTextFace (Buf, W, H, &mAuroraFontBold, PaneX + 16, 432, T->WarmHi, "CSM Guest Peripherals & Networking");
  } else if (State->ActiveTab == AURORA_TAB_BOOT) {
    FillRect (Buf, W, H, PaneX + 12, 488, PaneW - 24, 1, T->Divider);
    DrawTextFace (Buf, W, H, &mAuroraFontBold, PaneX + 16, 495, T->WarmHi, "UEFI Boot Option Priorities (Double-Click to Boot)");
  }

  // Render all registered Advanced Mode controls
  for (I = 0; I < State->ControlCount; I++) {
    const AURORA_UI_RECT  *R = &State->Controls[I];
    BOOLEAN               Hov = (I == State->HoveredCtrlIdx);
    BOOLEAN               Foc = (I == State->FocusedCtrlIdx);

    if (R->Kind == AURORA_CTRL_MODE_TAB || R->Kind == AURORA_CTRL_UTIL_BTN) {
      continue;
    }

    if (R->Kind == AURORA_CTRL_TAB) {
      BOOLEAN  Act = ((AURORA_BIOS_TAB)R->Param == State->ActiveTab);
      if (Act) {
        FillGradV (Buf, W, H, R->X, R->Y, R->W, R->H, T->SubTabActTop, T->SubTabActBot);
        if (T->UseLogoGradientBar != 0u) {
          FillGradH (Buf, W, H, R->X, R->Y + R->H - 2, R->W, 2, T->WarmAccent, T->AccentHi);
        } else {
          FillRect (Buf, W, H, R->X, R->Y + R->H - 2, R->W, 2, T->AccentHi);
        }
      } else if (Hov) {
        FillRect (Buf, W, H, R->X, R->Y, R->W, R->H, T->SubTabHovBg);
      }
      DrawTextCentered (Buf, W, H, &mAuroraFontBold, R->X, R->Y, R->W, R->H,
        Act ? T->ModeActText : (Hov ? T->White : T->SubTabIdleText),
        SubTabNames[R->Param % AURORA_TAB_COUNT]);
    } else if (R->Kind == AURORA_CTRL_TOGGLE) {
      BOOLEAN  On = GetControlToggleBool (State, R->Id);
      FillRect (Buf, W, H, R->X, R->Y, R->W, R->H, (Foc || Hov) ? (Foc ? T->BgRowFoc : T->BgRowHov) : T->BgRowAlt);
      if (Foc || Hov) {
        FillRect (Buf, W, H, R->X, R->Y, 3, R->H, T->AccentHi);
      }
      DrawTextFace (Buf, W, H, &mAuroraFontBody, R->X + 16, R->Y + (R->H - (INT32)mAuroraFontBody.LineHeight) / 2,
        (Foc || Hov) ? T->White : T->TextPri, GetControlLabel (R->Id));
      DrawGigabyteToggle (Buf, W, H, R->X + R->W - 60, R->Y + (R->H - 18) / 2, On, T);
    } else if (R->Kind == AURORA_CTRL_CHOICE) {
      INT32  DropPad = (R->H >= 30) ? 3 : 2;
      FillRect (Buf, W, H, R->X, R->Y, R->W, R->H, (Foc || Hov) ? (Foc ? T->BgRowFoc : T->BgRowHov) : T->BgRowAlt);
      if (Foc || Hov) {
        FillRect (Buf, W, H, R->X, R->Y, 3, R->H, T->AccentHi);
      }
      DrawTextFace (Buf, W, H, &mAuroraFontBody, R->X + 16, R->Y + (R->H - (INT32)mAuroraFontBody.LineHeight) / 2,
        (Foc || Hov) ? T->White : T->TextPri, GetControlLabel (R->Id));
      GetControlValueStr (State, R->Id, Tmp, sizeof (Tmp));
      DrawGigabyteDropdown (Buf, W, H, R->X + R->W - 216, R->Y + DropPad, 202, R->H - 2 * DropPad, Hov, Foc, Tmp, T);
    } else if (R->Kind == AURORA_CTRL_BOOT_ROW) {
      UINT32   Idx = R->Param;
      BOOLEAN  Sel = (Idx == State->SelectedBootIdx);
      FillRect (Buf, W, H, R->X, R->Y, R->W, R->H, (Sel || Foc || Hov) ? (Sel ? T->BgRowFoc : T->BgRowHov) : T->BgRowAlt);
      if (Sel || Foc) {
        FillRect (Buf, W, H, R->X, R->Y, 3, R->H, T->AccentHi);
      }
      if (Idx < State->BootEntryCount) {
        const AURORA_BOOT_ENTRY  *Ent = &State->BootEntries[Idx];
        const char               *Tag;
        UINT32                   TagFg;
        UINT32                   TagBg;
        INT32                    BadgeX = R->X + 44;
        INT32                    BadgeW = 64;
        INT32                    BadgeY = R->Y + (R->H - 18) / 2;
        INT32                    DescX  = BadgeX + BadgeW + 10;
        INT32                    DescMaxW = (R->X + R->W - 12) - DescX;
        INT32                    DescW;
        GetMediaBadge (T, Ent, &Tag, &TagFg, &TagBg);
        BiosFmtU32 (Num, sizeof (Num), Idx + 1u);
        BiosStrCpy (Tmp, sizeof (Tmp), "#");
        BiosStrCat (Tmp, sizeof (Tmp), Num);
        DrawTextFace (Buf, W, H, &mAuroraFontSmall, R->X + 12, R->Y + (R->H - (INT32)mAuroraFontSmall.LineHeight) / 2, T->TextMuted, Tmp);
        FillRect (Buf, W, H, BadgeX, BadgeY, BadgeW, 18, TagBg);
        DrawRectBorder (Buf, W, H, BadgeX, BadgeY, BadgeW, 18, TagFg);
        DrawTextCentered (Buf, W, H, &mAuroraFontSmall, BadgeX, BadgeY, BadgeW, 18, TagFg, Tag);
        if (Ent->LoaderPath[0] != '\0') {
          INT32  HintW = MeasureText (&mAuroraFontSmall, Ent->LoaderPath);
          INT32  HintX = R->X + R->W - HintW - 12;
          DescW = MeasureText (&mAuroraFontBody, Ent->Description);
          if (HintX > DescX + DescW + 16) {
            DrawTextFace (
              Buf, W, H, &mAuroraFontSmall, HintX,
              R->Y + (R->H - (INT32)mAuroraFontSmall.LineHeight) / 2,
              T->TextMuted, Ent->LoaderPath
              );
            DescMaxW = HintX - DescX - 12;
          }
        }
        DrawTextClipped (
          Buf, W, H, &mAuroraFontBody, DescX,
          R->Y + (R->H - (INT32)mAuroraFontBody.LineHeight) / 2,
          DescMaxW, Sel ? T->White : T->TextPri, Ent->Description
          );
      }
    } else if (R->Kind == AURORA_CTRL_BUTTON) {
      const char  *Lbl  = "Action";
      UINT32      TCol  = (Hov || Foc) ? T->White : T->TextPri;
      switch (R->Id) {
        case CTRL_BTN_BOOT_UP:      Lbl = "Move Up"; break;
        case CTRL_BTN_BOOT_DOWN:    Lbl = "Move Down"; break;
        case CTRL_BTN_BOOT_NOW:     Lbl = "Boot Selected Entry"; TCol = T->WarmHi; break;
        case CTRL_BTN_LAUNCH_CSM:
          if (IsSecureBootEnforced (State)) {
            Lbl  = "CSM Locked (SB)";
            TCol = T->TextMuted;
          } else {
            Lbl  = (State->Config.CsmBootDeviceOrder == AURORA_CSM_BOOT_PXE) ? "Boot CSM PXE" : "Boot CSM x86/x64";
            TCol = T->Green;
          }
          break;
        case CTRL_BTN_LAUNCH_SHELL: Lbl = "Launch UEFI Shell"; break;
        case CTRL_BTN_SCAN_USB:     Lbl = "Re-Scan Input Devices"; break;
        case CTRL_BTN_LOAD_DEFAULTS:Lbl = "Load Optimized Defaults (F7)"; TCol = T->Amber; break;
        case CTRL_BTN_SAVE_EXIT:    Lbl = "Save & Exit Setup (F10)"; TCol = T->WarmHi; break;
        case CTRL_BTN_SAVE_ONLY:    Lbl = "Save Configuration to NVRAM + ESP"; break;
        case CTRL_BTN_DISCARD_EXIT: Lbl = "Discard Changes & Exit Setup"; break;
        case CTRL_BTN_SAVE_REBOOT:  Lbl = "Save Changes & Cold Reboot"; break;
        case CTRL_BTN_POWER_OFF:    Lbl = "Power Off System"; TCol = T->Red; break;
        case CTRL_BTN_SECBOOT_ENROLL: Lbl = "Enroll / Reset Default Keys"; TCol = T->WarmHi; break;
        case CTRL_BTN_SECBOOT_CLEAR:  Lbl = "Clear All Secure Boot Keys (Setup Mode)"; TCol = T->Amber; break;
        default: break;
      }
      DrawMetallicButton (Buf, W, H, R->X, R->Y, R->W, R->H, Hov, Foc, TCol, Lbl, T);
    }
  }
}

// ---------------------------------------------------------------------------
// Help Modal Overlay (F1)
// ---------------------------------------------------------------------------
static VOID
RenderHelpModal (
  const AURORA_BIOS_STATE  *State,
  UINT32                   *Buf
  )
{
  const AURORA_BIOS_THEME_PALETTE  *T = GetTheme (State);
  INT32                            W  = State->Width;
  INT32                            H  = State->Height;
  INT32                            MW = 560;
  INT32                            MH = 340;
  INT32                            MX = (W - MW) / 2;
  INT32                            MY = (H - MH) / 2;
  INT32                            Y  = MY + 56;

  // Dim backdrop
  {
    INT32  Py;
    INT32  Px;
    for (Py = 0; Py < H; Py++) {
      UINT32  *Row = Buf + Py * W;
      for (Px = 0; Px < W; Px++) {
        Row[Px] = ((Row[Px] >> 1) & 0x007F7F7Fu);
      }
    }
  }

  FillRect (Buf, W, H, MX, MY, MW, MH, T->ModalBg);
  DrawRectBorder (Buf, W, H, MX, MY, MW, MH, T->Accent);
  FillGradV (Buf, W, H, MX + 1, MY + 1, MW - 2, 36, T->ModalHdrTop, T->ModalHdrBot);
  if (T->UseLogoGradientBar != 0u) {
    FillGradH (Buf, W, H, MX, MY, MW, 2, T->WarmAccent, T->Accent);
  }
  DrawTextCentered (Buf, W, H, &mAuroraFontBold, MX, MY + 1, MW, 36, T->PerfTitle, "Aurora UEFI Setup - Controls & Shortcuts");

  DrawTextFace (Buf, W, H, &mAuroraFontBody, MX + 28, Y + 0 * 30, T->White, "Trackpad / Mouse : Move cursor, click or tap-to-click any control");
  DrawTextFace (Buf, W, H, &mAuroraFontBody, MX + 28, Y + 1 * 30, T->White, "F2               : Switch between Easy Mode and Advanced Mode");
  DrawTextFace (Buf, W, H, &mAuroraFontBody, MX + 28, Y + 2 * 30, T->White, "Up / Down / Tab  : Select setting or button");
  DrawTextFace (Buf, W, H, &mAuroraFontBody, MX + 28, Y + 3 * 30, T->White, "Left / Right / Enter : Toggle or cycle setting value");
  DrawTextFace (Buf, W, H, &mAuroraFontBody, MX + 28, Y + 4 * 30, T->White, "F7               : Load Optimized Defaults");
  DrawTextFace (Buf, W, H, &mAuroraFontBody, MX + 28, Y + 5 * 30, T->White, "F10              : Save Settings & Boot OS");
  DrawTextFace (Buf, W, H, &mAuroraFontBody, MX + 28, Y + 6 * 30, T->White, "F11              : Launch UEFI Shell");
  DrawTextFace (Buf, W, H, &mAuroraFontBody, MX + 28, Y + 7 * 30, T->White, "ESC              : Discard & Exit Setup");

  DrawTextCentered (Buf, W, H, &mAuroraFontSmall, MX, MY + MH - 36, MW, 24, T->AccentHi, "Press any key or click anywhere to close");
}

// ---------------------------------------------------------------------------
// Complete Frame Renderer
// ---------------------------------------------------------------------------
VOID
AuroraBiosRender (
  AURORA_BIOS_STATE  *State,
  UINT32             *BackBuffer
  )
{
  static const char  *UtilLabels[6] = {
    "Help (F1)", "Input Info", "Load Defaults (F7)",
    "Save & Exit (F10)", "UEFI Shell (F11)", "Boot OS (ESC)"
  };
  const AURORA_BIOS_THEME_PALETTE  *T = GetTheme (State);
  INT32                            W  = State->Width;
  INT32                            H  = State->Height;
  INT32                            I;

  // 1. Deep obsidian canvas background
  FillRect (BackBuffer, W, H, 0, 0, W, H, T->BgCanvas);

  // Subtle metallic header gradient above signature streak
  FillGradV (BackBuffer, W, H, 0, 0, W, 50, T->HeaderTop, T->BgCanvas);

  // 2. Top-left bold white AURORA wordmark (+ 4-pane Aurora emblem in Aurora theme)
  DrawAuroraLogo (BackBuffer, W, H, 28, 13, T);

  // 3. Signature top horizontal light bar
  DrawThemeLightBar (BackBuffer, W, H, 51, 6, T);

  // 4. Slanted EASY MODE / ADVANCED MODE tabs (Controls[0..1])
  for (I = 0; I < State->ControlCount; I++) {
    const AURORA_UI_RECT  *R = &State->Controls[I];
    if (R->Kind == AURORA_CTRL_MODE_TAB) {
      BOOLEAN  Act = ((AURORA_BIOS_MODE)R->Param == State->Mode);
      BOOLEAN  Hov = (I == State->HoveredCtrlIdx);
      DrawSlantedModeTab (
        BackBuffer, W, H, R->X, R->Y, R->W, R->H, Act, Hov,
        (R->Param == AURORA_MODE_EASY) ? "EASY MODE" : "ADVANCED MODE",
        T
        );
    } else if (R->Kind == AURORA_CTRL_UTIL_BTN) {
      BOOLEAN  Hov = (I == State->HoveredCtrlIdx);
      BOOLEAN  Foc = (I == State->FocusedCtrlIdx);
      const char  *Lbl = UtilLabels[R->Param % 6u];
      if (R->Param == 1u && State->Info.MtpKbReady) {
        Lbl = State->Info.MtpTpReady ? "MTP: KB+TP LIVE" : "MTP: KB LIVE";
      }
      DrawMetallicButton (
        BackBuffer, W, H, R->X, R->Y, R->W, R->H, Hov, Foc,
        (R->Param == 1u && State->Info.MtpKbReady) ? T->Green : ((Hov || Foc) ? T->White : T->TextPri),
        Lbl,
        T
        );
    }
  }

  // Top-right clock & live status indicator
  {
    char  Clk[16];
    char  Hh[4];
    char  Mm[4];
    char  Ss[4];
    if (State->Info.ClockHour != 0u || State->Info.ClockMin != 0u || State->Info.ClockSec != 0u) {
      BiosFmt2D (Hh, State->Info.ClockHour);
      BiosFmt2D (Mm, State->Info.ClockMin);
      BiosFmt2D (Ss, State->Info.ClockSec);
    } else {
      BiosFmt2D (Hh, (State->Info.UptimeSec / 3600u) % 24u);
      BiosFmt2D (Mm, (State->Info.UptimeSec / 60u) % 60u);
      BiosFmt2D (Ss, State->Info.UptimeSec % 60u);
    }
    BiosStrCpy (Clk, sizeof (Clk), Hh);
    BiosStrCat (Clk, sizeof (Clk), ":");
    BiosStrCat (Clk, sizeof (Clk), Mm);
    BiosStrCat (Clk, sizeof (Clk), ":");
    BiosStrCat (Clk, sizeof (Clk), Ss);
    // Live blinking heartbeat dot every second
    FillRect (BackBuffer, W, H, W - 102, 20, 6, 6, (State->Info.UptimeSec & 1u) ? T->WarmHi : T->AccentDeep);
    DrawTextFace (BackBuffer, W, H, &mAuroraFontSmall, W - 90, 16, T->TextSec, Clk);
  }

  // 5. Render Active Mode Content
  if (State->Mode == AURORA_MODE_EASY) {
    RenderEasyMode (State, BackBuffer);
  } else {
    RenderAdvancedMode (State, BackBuffer);
  }

  // 6. Bottom Status Bar + Signature Theme Bottom Edge Streak
  DrawTextFace (BackBuffer, W, H, &mAuroraFontSmall, 24, H - 36, State->StatusColor, State->StatusMsg);
  DrawTextFace (BackBuffer, W, H, &mAuroraFontSmall, W - 404, H - 36, T->TextMuted, "F1: Help   F2: Easy/Advanced   F7: Defaults   F10: Save & Exit");
  DrawThemeLightBar (BackBuffer, W, H, H - 6, 6, T);

  // 7. Optional Help Modal Overlay
  if (State->ShowHelpModal) {
    RenderHelpModal (State, BackBuffer);
  }
}

// ---------------------------------------------------------------------------
// Fast Surgical 1-Second Dynamic Stats Redraw (Zero Full-Screen Redraw Lag!)
// ---------------------------------------------------------------------------
UINT32
AuroraBiosRenderDynamicOnly (
  const AURORA_BIOS_STATE  *State,
  UINT32                   *BackBuffer,
  AURORA_DIRTY_RECT        OutRects[3]
  )
{
  const AURORA_BIOS_THEME_PALETTE  *T    = GetTheme (State);
  INT32                            W     = State->Width;
  INT32                            H     = State->Height;
  UINT32                           Count = 0;
  char                             Tmp[64];
  char                             Num[24];
  char                             Hh[4];
  char                             Mm[4];
  char                             Ss[4];

  if (State->ShowHelpModal) {
    return 0;
  }

  // 1. Top-right clock & blinking heartbeat dot
  {
    INT32  Cx = W - 110;
    INT32  Cy = 10;
    INT32  Cw = 104;
    INT32  Ch = 26;

    FillGradV (BackBuffer, W, H, Cx, Cy, Cw, Ch, T->ClockTop, T->ClockBot);
    if (State->Info.ClockHour != 0u || State->Info.ClockMin != 0u || State->Info.ClockSec != 0u) {
      BiosFmt2D (Hh, State->Info.ClockHour);
      BiosFmt2D (Mm, State->Info.ClockMin);
      BiosFmt2D (Ss, State->Info.ClockSec);
    } else {
      BiosFmt2D (Hh, (State->Info.UptimeSec / 3600u) % 24u);
      BiosFmt2D (Mm, (State->Info.UptimeSec / 60u) % 60u);
      BiosFmt2D (Ss, State->Info.UptimeSec % 60u);
    }
    BiosStrCpy (Tmp, sizeof (Tmp), Hh);
    BiosStrCat (Tmp, sizeof (Tmp), ":");
    BiosStrCat (Tmp, sizeof (Tmp), Mm);
    BiosStrCat (Tmp, sizeof (Tmp), ":");
    BiosStrCat (Tmp, sizeof (Tmp), Ss);
    FillRect (BackBuffer, W, H, W - 102, 20, 6, 6, (State->Info.UptimeSec & 1u) ? T->WarmHi : T->AccentDeep);
    DrawTextFace (BackBuffer, W, H, &mAuroraFontSmall, W - 90, 16, T->TextSec, Tmp);

    OutRects[Count].Valid = TRUE;
    OutRects[Count].MinX  = Cx;
    OutRects[Count].MinY  = Cy;
    OutRects[Count].MaxX  = Cx + Cw;
    OutRects[Count].MaxY  = Cy + Ch;
    Count++;
  }

  if (State->Mode == AURORA_MODE_EASY) {
    // 2. Easy Mode: Setup Uptime hero readout (canvas background!)
    INT32  Ux = 786;
    INT32  Uy = 240;
    INT32  Uw = 156;
    INT32  Uh = 42;
    FillRect (BackBuffer, W, H, Ux, Uy, Uw, Uh, T->BgCanvas);
    BiosFmt2D (Mm, (State->Info.UptimeSec / 60u) % 100u);
    BiosFmt2D (Ss, State->Info.UptimeSec % 60u);
    BiosStrCpy (Tmp, sizeof (Tmp), Mm);
    BiosStrCat (Tmp, sizeof (Tmp), ":");
    BiosStrCat (Tmp, sizeof (Tmp), Ss);
    DrawTextFace (BackBuffer, W, H, &mAuroraFontHero, 790, 242, T->White, Tmp);
    DrawTextFace (BackBuffer, W, H, &mAuroraFontSmall, 790 + MeasureText (&mAuroraFontHero, Tmp) + 6, 256, T->WarmHi, "LIVE");

    OutRects[Count].Valid = TRUE;
    OutRects[Count].MinX  = Ux;
    OutRects[Count].MinY  = Uy;
    OutRects[Count].MaxX  = Ux + Uw;
    OutRects[Count].MaxY  = Uy + Uh;
    Count++;

    // 3. Easy Mode: Peripherals live RX packet counter
    {
      INT32  Rx = 674 + 62;
      INT32  Ry = 338 + 18 + 4 * 28 - 2;
      INT32  Rw = (W - 324 - 14 - 674) - 66;
      INT32  Rh = 22;
      if (Rw > 40) {
        FillRect (BackBuffer, W, H, Rx, Ry, Rw, Rh, T->BgCard);
        BiosFmtU32 (Tmp, sizeof (Tmp), State->Info.MtpPacketsRx);
        BiosStrCat (Tmp, sizeof (Tmp), " pkts (");
        BiosFmtU32 (Num, sizeof (Num), State->Info.MtpKbReports);
        BiosStrCat (Tmp, sizeof (Tmp), Num);
        BiosStrCat (Tmp, sizeof (Tmp), "K / ");
        BiosFmtU32 (Num, sizeof (Num), State->Info.MtpTpReports);
        BiosStrCat (Tmp, sizeof (Tmp), Num);
        BiosStrCat (Tmp, sizeof (Tmp), "T)");
        DrawTextFace (BackBuffer, W, H, &mAuroraFontSmall, 674 + 64, 338 + 18 + 4 * 28, T->TextSec, Tmp);

        OutRects[Count].Valid = TRUE;
        OutRects[Count].MinX  = Rx;
        OutRects[Count].MinY  = Ry;
        OutRects[Count].MaxX  = Rx + Rw;
        OutRects[Count].MaxY  = Ry + Rh;
        Count++;
      }
    }
  } else {
    // 2. Advanced Mode: Hardware Monitor Uptime row
    INT32  SideX = 24 + (W - 384) + 16;
    INT32  Vx    = SideX + 132;
    INT32  Uy    = 148 + 36 + 8 * 28 - 2;
    INT32  Uw    = 96;
    INT32  Uh    = 22;
    FillRect (BackBuffer, W, H, Vx - 2, Uy, Uw, Uh, T->BgCard);
    BiosFmt2D (Mm, (State->Info.UptimeSec / 60u) % 100u);
    BiosFmt2D (Ss, State->Info.UptimeSec % 60u);
    BiosStrCpy (Tmp, sizeof (Tmp), Mm);
    BiosStrCat (Tmp, sizeof (Tmp), ":");
    BiosStrCat (Tmp, sizeof (Tmp), Ss);
    DrawTextFace (BackBuffer, W, H, &mAuroraFontSmall, Vx, 148 + 36 + 8 * 28, T->White, Tmp);

    OutRects[Count].Valid = TRUE;
    OutRects[Count].MinX  = Vx - 2;
    OutRects[Count].MinY  = Uy;
    OutRects[Count].MaxX  = Vx - 2 + Uw;
    OutRects[Count].MaxY  = Uy + Uh;
    Count++;
  }

  return Count;
}

// ---------------------------------------------------------------------------
// Crisp Pointer Arrow Sprite (High-Visibility 18x22 White + Black + Theme Accent)
// ---------------------------------------------------------------------------
VOID
AuroraBiosDrawCursorThemed (
  UINT32  *BackBuffer,
  INT32   Width,
  INT32   Height,
  INT32   MouseX,
  INT32   MouseY,
  UINT32  AccentHi
  )
{
  static const char  *Sprite[18] = {
    "X...............",
    "XX..............",
    "XWX.............",
    "XWWX............",
    "XWWWX...........",
    "XWWWWX..........",
    "XWWWWWX.........",
    "XWWWWWWX........",
    "XWWWWWWWX.......",
    "XWWWWWWWWX......",
    "XWWWWWWWWWX.....",
    "XWWWWWWXXXXX....",
    "XWWXOWWX........",
    "XWX.XWWX........",
    "XX...XWWX.......",
    "X....XWWX.......",
    "......XX........",
    "................"
  };
  INT32  Sy;
  INT32  Sx;

  for (Sy = 0; Sy < 18; Sy++) {
    for (Sx = 0; Sx < 16; Sx++) {
      char  C = Sprite[Sy][Sx];
      if (C == 'X') {
        PutPx (BackBuffer, Width, Height, MouseX + Sx, MouseY + Sy, 0x00000000u);
      } else if (C == 'W') {
        PutPx (BackBuffer, Width, Height, MouseX + Sx, MouseY + Sy, 0x00FFFFFFu);
      } else if (C == 'O') {
        PutPx (BackBuffer, Width, Height, MouseX + Sx, MouseY + Sy, AccentHi);
      }
    }
  }
}

VOID
AuroraBiosDrawCursor (
  UINT32  *BackBuffer,
  INT32   Width,
  INT32   Height,
  INT32   MouseX,
  INT32   MouseY
  )
{
  AuroraBiosDrawCursorThemed (BackBuffer, Width, Height, MouseX, MouseY, mAuroraThemes[AURORA_THEME_AURORA].AccentHi);
}
