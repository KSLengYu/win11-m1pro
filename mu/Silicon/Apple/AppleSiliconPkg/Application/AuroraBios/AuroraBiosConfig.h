/** @file
  Aurora Silicon UEFI Setup - Shared Configuration & Core UI API.

  Dual-compiled for both AArch64 UEFI (CLANGPDB) and host desk unit tests
  (AURORA_BIOS_HOST_TEST) so layout, hit-testing, navigation, config CRC32
  persistence, MTP protocol/HID decoding, NTFS reading, and rendering are
  verified before flashing.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef AURORA_BIOS_CONFIG_H_
#define AURORA_BIOS_CONFIG_H_

#ifdef AURORA_BIOS_HOST_TEST
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef uint8_t   UINT8;
typedef uint16_t  UINT16;
typedef uint32_t  UINT32;
typedef uint64_t  UINT64;
typedef int8_t    INT8;
typedef int16_t   INT16;
typedef int32_t   INT32;
typedef int64_t   INT64;
typedef size_t    UINTN;
typedef bool      BOOLEAN;
#define VOID      void
#define AURORA_OFFSET_OF(T, F)  offsetof (T, F)
#ifndef TRUE
#define TRUE  true
#endif
#ifndef FALSE
#define FALSE false
#endif
#else
#include <Uefi.h>
#define AURORA_OFFSET_OF(T, F)  OFFSET_OF (T, F)
#endif

// {A05A8B10-6C4E-4F29-B317-9E2C4D8A5F01}
#define AURORA_BIOS_CONFIG_GUID_INIT \
  { 0xA05A8B10, 0x6C4E, 0x4F29, { 0xB3, 0x17, 0x9E, 0x2C, 0x4D, 0x8A, 0x5F, 0x01 } }

#define AURORA_BIOS_CONFIG_VAR_NAME  L"AuroraBiosConfig"
#define AURORA_BIOS_CONFIG_ESP_PATH  L"\\EFI\\Aurora\\bios.cfg"
#define AURORA_BIOS_CONFIG_MAGIC     0x41555242u  // 'AURB'
#define AURORA_BIOS_CONFIG_VERSION   9u
#define AURORA_BIOS_CONFIG_V8_VERSION 8u

// Aurora CSM UEFI Application FILE_GUID {9B4D7E21-5C3A-4F8B-A2D6-1E9F8C4A02C5}
#define AURORA_CSM_FILE_GUID_INIT \
  { 0x9B4D7E21, 0x5C3A, 0x4F8B, { 0xA2, 0xD6, 0x1E, 0x9F, 0x8C, 0x4A, 0x02, 0xC5 } }

// Aura L0 FEAT_NV2 Virtual EL2 control HVC ABI (matches Aura src/hv/windows/hv.h)
#ifndef AURORA_BIOS_HOST_TEST
#include <AuroraNv2Ctl.h>
#else
#define AURORA_NV2_CTL_MAGIC         0x415552414E563243ULL  // "AURANV2C"
#define AURORA_NV2_CTL_ACK           0x415552414E563241ULL  // "AURANV2A"
#define AURORA_NV2_CTL_OP_QUERY      0ULL
#define AURORA_NV2_CTL_OP_DISARM     1ULL
#define AURORA_NV2_CTL_CAP_SUPPORTED (1ULL << 0)
#define AURORA_NV2_CTL_CAP_ARMED     (1ULL << 1)
#endif

#define AURORA_BIOS_MAX_BOOT_ENTRIES 16
#define AURORA_BIOS_MAX_CSM_ISOS     8
#define AURORA_BIOS_MAX_TEXT         64
#define AURORA_BIOS_MAX_CONTROLS     48

// Performance Profiles
#define AURORA_PROFILE_BALANCED      0u
#define AURORA_PROFILE_PERFORMANCE   1u
#define AURORA_PROFILE_QUIET         2u

// Default Boot Targets
#define AURORA_BOOT_TARGET_OS        0u
#define AURORA_BOOT_TARGET_SHELL     1u
#define AURORA_BOOT_TARGET_BIOS      2u
#define AURORA_BOOT_TARGET_CSM       3u

// CSM Boot Modes
#define AURORA_CSM_MODE_AUTO         0u
#define AURORA_CSM_MODE_LEGACY_BIOS  1u
#define AURORA_CSM_MODE_UEFI_X64     2u
#define AURORA_CSM_MODE_UEFI_IA32    3u

// CSM Boot Device Order
#define AURORA_CSM_BOOT_AUTO         0u  // Auto (ISO->USB->HDD->PXE)
#define AURORA_CSM_BOOT_ISO_FIRST    1u  // Optical ISO First
#define AURORA_CSM_BOOT_USB_FIRST    2u  // USB Drive First
#define AURORA_CSM_BOOT_HDD_FIRST    3u  // SATA HDD First
#define AURORA_CSM_BOOT_PXE          4u  // PXE Network Boot

// Native ARM64 UEFI Boot Device Order
#define AURORA_ARM_BOOT_UEFI_ORDER   0u  // UEFI Boot Order
#define AURORA_ARM_BOOT_NVME_FIRST   1u  // Internal NVMe First
#define AURORA_ARM_BOOT_USB_FIRST    2u  // External USB First
#define AURORA_ARM_BOOT_PXE          3u  // PXE Network Boot

// Boot Entry Media Kind
#define AURORA_MEDIA_NVME            0u
#define AURORA_MEDIA_USB             1u
#define AURORA_MEDIA_PXE             2u
#define AURORA_MEDIA_CSM             3u
#define AURORA_MEDIA_SHELL           4u
#define AURORA_MEDIA_OTHER           5u

// Sentinel OptionNumber for dynamically discovered non-NVRAM boot entries
#define AURORA_BOOT_OPT_DYNAMIC      0xFFFFu

// Serial Debug Verbosity
#define AURORA_DEBUG_ERRORS          0u
#define AURORA_DEBUG_INFO            1u
#define AURORA_DEBUG_VERBOSE         2u

// Aurora UEFI Setup UI Themes
#define AURORA_THEME_AURORA          0u  // Aurora Logo (Cobalt Sapphire + Sunrise Gold)
#define AURORA_THEME_ORANGE          1u  // Classic Orange (Original Gigabyte-style)
#define AURORA_THEME_COUNT           2u

// Thunderbolt / USB4 PCIe IOMMU (dart-apciec) Modes
#define AURORA_TBT_IOMMU_IDENTITY    0u  // 4-Level 1:1 Identity Map (eGPU Compatible)
#define AURORA_TBT_IOMMU_STRICT      1u  // Strict Page-Table Translation + Fault Trap
#define AURORA_TBT_IOMMU_BYPASS      2u  // Hardware Bypass (Falls Back to Identity on M5)
#define AURORA_TBT_IOMMU_DISABLED    3u  // Disabled (Block Thunderbolt PCIe DMA)
#define AURORA_TBT_IOMMU_COUNT       4u

// UEFI Secure Boot Modes & Key Store Profiles (mirrors AuraSecBootHandoff.h)
#define AURORA_SECBOOT_MODE_DISABLED     0u
#define AURORA_SECBOOT_MODE_AUDIT        1u
#define AURORA_SECBOOT_MODE_ENFORCE      2u
#define AURORA_SECBOOT_MODE_COUNT        3u

#define AURORA_SECBOOT_PROFILE_NONE      0u
#define AURORA_SECBOOT_PROFILE_MS_ONLY   1u
#define AURORA_SECBOOT_PROFILE_MS_AND_3P 2u
#define AURORA_SECBOOT_PROFILE_CUSTOM    3u

// Map AURORA_BIOS_CONFIG.SerialDebugLevel (0..2) to EDK2 DEBUG_* bitmask.
static inline UINT32
AuroraBiosDebugLevelToMask (
  UINT8  SerialDebugLevel
  )
{
  switch (SerialDebugLevel) {
    case AURORA_DEBUG_ERRORS:
      return 0x80000000u;  // DEBUG_ERROR
    case AURORA_DEBUG_VERBOSE:
      return 0x804000FFu;  // ERROR|INFO|WARN|INIT|LOAD|FS|BLKIO|VARIABLE|DISPATCH
    case AURORA_DEBUG_INFO:
    default:
      return 0x80000043u;  // DEBUG_ERROR | DEBUG_INFO | DEBUG_WARN | DEBUG_INIT
  }
}

// Top-Level Modes (Gigabyte 1:1 Easy Mode / Advanced Mode)
typedef enum {
  AURORA_MODE_EASY     = 0,
  AURORA_MODE_ADVANCED = 1
} AURORA_BIOS_MODE;

// Advanced Mode Sub-Tabs (Tweaker | Settings | Security | System Info. | Boot | Save & Exit)
typedef enum {
  AURORA_TAB_TWEAKER   = 0,
  AURORA_TAB_SETTINGS  = 1,
  AURORA_TAB_SECURITY  = 2,
  AURORA_TAB_SYSINFO   = 3,
  AURORA_TAB_BOOT      = 4,
  AURORA_TAB_EXIT      = 5,
  AURORA_TAB_COUNT     = 6
} AURORA_BIOS_TAB;

// Actions requested by the core UI back to the UEFI host loop
typedef enum {
  AURORA_ACTION_NONE = 0,
  AURORA_ACTION_SAVE_CONFIG,
  AURORA_ACTION_SAVE_AND_BOOT,
  AURORA_ACTION_SAVE_AND_REBOOT,
  AURORA_ACTION_DISCARD_AND_BOOT,
  AURORA_ACTION_BOOT_OPTION,      // Boot Entry Index = ActionArg (NVRAM, ARM64 SimpleFS/USB, or PXE)
  AURORA_ACTION_LAUNCH_SHELL,
  AURORA_ACTION_LAUNCH_CSM,
  AURORA_ACTION_SCAN_USB_HID,
  AURORA_ACTION_POWER_OFF,
  AURORA_ACTION_REORDER_BOOT,     // Reorder occurred in BootEntries[]
  AURORA_ACTION_SET_KBD_BACKLIGHT,// ActionArg = brightness 0..255
  AURORA_ACTION_SECBOOT_SET_MODE, // ActionArg = 0=Disabled, 1=Audit, 2=Enforce
  AURORA_ACTION_SECBOOT_SET_PROFILE, // ActionArg = 1=MS Only, 2=MS + 3rd Party
  AURORA_ACTION_SECBOOT_ENROLL_DEFAULTS,
  AURORA_ACTION_SECBOOT_CLEAR_ALL_KEYS
} AURORA_BIOS_ACTION;

// Normalized keyboard input abstraction (MTP DockChannel + UEFI ConInEx + serial)
typedef enum {
  AURORA_KEY_NONE = 0,
  AURORA_KEY_UP,
  AURORA_KEY_DOWN,
  AURORA_KEY_LEFT,
  AURORA_KEY_RIGHT,
  AURORA_KEY_TAB,
  AURORA_KEY_SHIFT_TAB,
  AURORA_KEY_ENTER,
  AURORA_KEY_SPACE,
  AURORA_KEY_ESC,
  AURORA_KEY_F1,
  AURORA_KEY_F2,
  AURORA_KEY_F3,
  AURORA_KEY_F4,
  AURORA_KEY_F5,
  AURORA_KEY_F7,
  AURORA_KEY_F9,
  AURORA_KEY_F10,
  AURORA_KEY_F11,
  AURORA_KEY_PLUS,
  AURORA_KEY_MINUS
} AURORA_BIOS_KEY;

// Persistent Configuration (stored in UEFI NVRAM + ESP \EFI\Aurora\bios.cfg)
#pragma pack(push, 1)
typedef struct {
  UINT32  Magic;
  UINT32  Version;
  UINT32  PerformanceProfile;   // 0=Balanced, 1=Performance, 2=Quiet
  UINT32  BootTimeoutSec;       // 0..10s
  UINT8   FastBoot;             // 0/1
  UINT8   BootSplashLogo;       // 0/1
  UINT8   DefaultBootTarget;    // 0=OS, 1=UEFI Shell, 2=BIOS
  UINT8   GpuLocalPoolEnable;   // 0/1
  UINT8   ConsoleScaleMode;     // 1=1x Native, 2=2x HiDPI
  UINT8   MouseSpeed;           // 1..10
  UINT8   SerialDebugLevel;     // 0=Errors, 1=Info, 2=Verbose
  UINT8   UsbHidAutoConnect;    // 0=On-Demand Safe, 1=Auto
  UINT8   ExternalUsbBoot;      // 0/1
  UINT8   EnterBiosOnce;        // One-shot flag consumed on boot
  UINT8   KbdBacklightLevel;    // 0..4 (0=Off, 1=25%, 2=50%, 3=75%, 4=100%)
  UINT8   DirectScanout;        // 0/1 (display direct scanout preference)
  UINT8   VirtualizationEnable; // 0=Disabled (native EL1), 1=Enabled (FEAT_NV2 EL2 / Hyper-V / WSL2)
  // CSM (x86/x86_64 Legacy BIOS + Class-2 UEFI x64/IA32) settings
  UINT8   CsmEnable;            // 0=Disabled, 1=Enabled
  UINT8   CsmBootMode;          // 0=Auto, 1=Legacy BIOS, 2=UEFI x64, 3=UEFI IA32
  UINT8   CsmTsoEnable;         // 0=Software, 1=Apple Hardware TSO
  UINT8   CsmHwMmuEnable;       // 0=Portable SoftTLB, 1=Bare-Metal EL1 4KiB/2MiB HW MMU
  UINT8   CsmVcpuCount;         // 0=Auto (up to 4 P-cores), 1, 2, or 4 vCPUs
  UINT16  CsmRamMiB;            // 512 / 1024 / 2048 / 3072 / 4096
  char    CsmIsoName[64];       // Selected ISO filename or "" for auto-discover
  // CSM boot priority & guest peripherals (v6)
  UINT8   CsmBootDeviceOrder;   // 0=Auto (ISO->USB->HDD->PXE), 1=ISO, 2=USB, 3=HDD, 4=PXE
  UINT8   CsmNicEnable;         // 0=Disabled, 1=Enabled (Intel e1000 NIC)
  UINT8   CsmPxeEnable;         // 0=Disabled, 1=Enabled (Real PXE Network Boot)
  UINT8   CsmAudioEnable;       // 0=Disabled, 1=Enabled (Intel HDA + SB16 Audio)
  UINT8   CsmUsbEnable;         // 0=Disabled, 1=Enabled (xHCI + UHCI USB)
  // Native ARM64 UEFI boot-device persistence (survives reboot via ESP bios.cfg)
  UINT8   ArmBootDeviceOrder;   // 0=UEFI Order, 1=NVMe First, 2=USB First, 3=PXE Network
  char    ArmPreferredBootPath[96];  // e.g. \EFI\Microsoft\Boot\bootmgfw.efi
  char    ArmPreferredBootLabel[48]; // e.g. Windows Boot Manager (ARM64)
  // UI Theme preference (v7): 0=Aurora (Logo Cobalt/Gold), 1=Classic Orange
  UINT8   UiTheme;
  // Thunderbolt / PCIe eGPU policies (v8)
  UINT8   PcieResizableBar;     // 0=Disabled (256 MiB BAR), 1=Enabled (Up to 8+ GiB ReBAR)
  UINT8   TbtIommuMode;         // 0=DART Identity, 1=Strict, 2=Bypass, 3=Disabled
  // CSM Display Scaling preference (v9): 1=Aspect-Preserving Full-Height (default), 0=Centered 1x/2x
  UINT8   CsmFullHeightScale;
  UINT32  Crc32;
} AURORA_BIOS_CONFIG;
#pragma pack(pop)

#define AURORA_BIOS_CONFIG_V8_CRC_OFFSET  AURORA_OFFSET_OF (AURORA_BIOS_CONFIG, CsmFullHeightScale)
#define AURORA_BIOS_CONFIG_V8_SIZE        (AURORA_BIOS_CONFIG_V8_CRC_OFFSET + sizeof (UINT32))

static inline BOOLEAN
AuroraBiosConfigMigrateV8InPlace (
  AURORA_BIOS_CONFIG  *Cfg,
  UINTN               ReadSize,
  UINT32              (*CrcFn)(const VOID *, UINTN)
  )
{
  const UINT8  *Raw;
  UINT32       StoredCrc;

  if ((Cfg == NULL) || (CrcFn == NULL) || (ReadSize != AURORA_BIOS_CONFIG_V8_SIZE)) {
    return FALSE;
  }
  if ((Cfg->Magic != AURORA_BIOS_CONFIG_MAGIC) || (Cfg->Version != AURORA_BIOS_CONFIG_V8_VERSION)) {
    return FALSE;
  }

  Raw       = (const UINT8 *)Cfg + AURORA_BIOS_CONFIG_V8_CRC_OFFSET;
  StoredCrc = ((UINT32)Raw[0]) |
              ((UINT32)Raw[1] << 8) |
              ((UINT32)Raw[2] << 16) |
              ((UINT32)Raw[3] << 24);
  if (StoredCrc != CrcFn (Cfg, AURORA_BIOS_CONFIG_V8_CRC_OFFSET)) {
    return FALSE;
  }

  Cfg->CsmFullHeightScale = 1u;  // Default ON for aspect-preserving full-height CSM display scaling
  Cfg->Version            = AURORA_BIOS_CONFIG_VERSION;
  Cfg->Crc32              = 0u;
  Cfg->Crc32              = CrcFn (Cfg, AURORA_OFFSET_OF (AURORA_BIOS_CONFIG, Crc32));
  return TRUE;
}

// Live Boot Option entry populated from EfiBootManagerGetLoadOptions + SimpleFS/USB/PXE discovery
typedef struct {
  UINT16  OptionNumber;         // Boot#### option number, or AURORA_BOOT_OPT_DYNAMIC (0xFFFF)
  BOOLEAN IsActive;
  BOOLEAN IsShell;
  UINT8   MediaKind;            // 0=NVMe, 1=USB, 2=PXE, 3=CSM, 4=Shell, 5=Other
  BOOLEAN IsRemovable;
  UINT32  HostSlot;             // Stable index into UEFI host handle/DevicePath table across reorders
  char    Description[AURORA_BIOS_MAX_TEXT];
  char    DeviceHint[AURORA_BIOS_MAX_TEXT];
  char    LoaderPath[96];       // Discovered/parsed EFI loader path (e.g. \EFI\ubuntu\grubaa64.efi)
} AURORA_BOOT_ENTRY;

// Live Hardware Telemetry populated at UEFI startup & updated dynamically
typedef struct {
  char    PlatformName[48];     // e.g. "Apple Mac18,1 (J804)" or "Apple Mac17,3 (J813)"
  char    SocName[48];          // e.g. "Apple M6 (T8152) 12-Core"
  char    SocShortName[32];     // e.g. "Apple M6 T8152"
  char    GpuName[36];          // e.g. "Apple G18G (M6)"
  char    StorageName[32];      // e.g. "Carrier AHCI" or "Apple ANS2"
  char    InputBusName[32];     // e.g. "Carrier I0 Mailbox" or "DockChannel CH1"
  char    DisplayPanelName[32]; // e.g. "DCP Retina 120Hz" or "DCP Retina 60Hz"
  char    FirmwareVersion[48];  // e.g. "Aurora Mu 2026"
  UINT32  CpuCores;
  UINT64  TotalRamMiB;
  UINT32  GopWidth;
  UINT32  GopHeight;
  UINT32  GopBpp;
  BOOLEAN GpuPoolActive;
  UINT32  GpuPoolMiB;
  UINT32  StorageDeviceCount;
  UINT64  PrimaryDiskGiB;
  BOOLEAN EspConfigFound;
  BOOLEAN EspWritable;
  UINT32  SimplePointerCount;
  UINT32  AbsPointerCount;
  UINT32  KeyboardCount;
  // Native Apple MTP DockChannel + FPWM Backlight live telemetry
  BOOLEAN MtpActive;
  BOOLEAN MtpKbReady;
  BOOLEAN MtpTpReady;
  BOOLEAN MtpFwLoaded;
  BOOLEAN KblActive;
  char    MtpFwSource[24];      // "ESP", "NTFS", "NONE"
  UINT32  MtpPacketsRx;
  UINT32  MtpKbReports;
  UINT32  MtpTpReports;
  UINT32  ClockHour;
  UINT32  ClockMin;
  UINT32  ClockSec;
  UINT32  UptimeSec;
  INT32   LastRawDx;
  INT32   LastRawDy;
  UINT32  LastKeyCode;
  UINT32  MouseClicks;
  UINT32  KeyPresses;
  // Aura L0 FEAT_NV2 virtualization status
  BOOLEAN VirtSupported;
  BOOLEAN VirtArmed;
  // Aura CSM / Hardware TSO / EL1 HW MMU / SMP status
  BOOLEAN CsmTsoSupported;
  BOOLEAN CsmTsoActive;
  BOOLEAN CsmHwMmuSupported;
  UINT32  CsmMaxVcpus;
  // Thunderbolt / PCIe eGPU & Resizable BAR telemetry
  UINT32  TbtPortCount;
  UINT64  TbtMmio64MiB;
  BOOLEAN ExternalGpuFound;
  BOOLEAN ExternalGpuRebarSupported;
  BOOLEAN ExternalGpuRebarActive;
  UINT32  ExternalGpuRebarMiB;
  char    ExternalGpuName[48];  // e.g. "AMD Radeon (1002:744C)" or "None Connected"
  // UEFI Secure Boot & Apple SEP Measured Boot live telemetry
  BOOLEAN SecureBootEnabled;
  BOOLEAN SetupMode;
  UINT8   SecureBootMode;       // 0=Disabled, 1=Audit, 2=Enforce
  UINT8   KeyProfile;           // 0=None, 1=MS Only, 2=MS + 3rd Party, 3=Custom
  UINT32  PkCount;
  UINT32  KekCount;
  UINT32  DbCount;
  UINT32  DbxCount;
  BOOLEAN AuraSecBootPresent;
  UINT8   AuraPolicy;           // 0=Permissive, 1=Audit, 2=Enforce
  UINT8   AuraState;            // 0=Unverified, 1=Verified, 2=Degraded, 3=Locked
  UINT8   AuraFlavour;          // 0=Unknown, 1=Debug, 2=Dev, 3=Prod
  BOOLEAN SepCsrPresent;
  BOOLEAN SepCsrLocked;
  UINT32  SepEventCount;
  char    SepDigestPrefix[17];  // First 8 bytes of SEP CSR digest as 16 hex chars + NUL
} AURORA_BIOS_TELEMETRY;

// Interactive hit-testable UI control rectangle (in logical canvas coordinates)
typedef enum {
  AURORA_CTRL_NONE = 0,
  AURORA_CTRL_MODE_TAB,
  AURORA_CTRL_TAB,
  AURORA_CTRL_UTIL_BTN,
  AURORA_CTRL_BUTTON,
  AURORA_CTRL_TOGGLE,
  AURORA_CTRL_CHOICE,
  AURORA_CTRL_BOOT_ROW
} AURORA_CTRL_KIND;

typedef struct {
  INT32            X;
  INT32            Y;
  INT32            W;
  INT32            H;
  AURORA_CTRL_KIND Kind;
  UINT32           Id;
  UINT32           Param;
} AURORA_UI_RECT;

// Dirty rectangle in logical canvas pixels (inclusive-exclusive)
typedef struct {
  BOOLEAN Valid;
  INT32   MinX;
  INT32   MinY;
  INT32   MaxX;
  INT32   MaxY;
} AURORA_DIRTY_RECT;

// Complete UEFI Setup UI State
typedef struct {
  // Logical canvas geometry (e.g. 1280x800 below 64px MacBook Air notch on 2560x1664)
  INT32                 Width;
  INT32                 Height;
  INT32                 UiScale;
  INT32                 TopInsetPx;  // Physical pixels kept pure black at top for camera notch

  AURORA_BIOS_CONFIG    Config;
  AURORA_BIOS_CONFIG    SavedConfig;
  AURORA_BIOS_TELEMETRY Info;

  AURORA_BOOT_ENTRY     BootEntries[AURORA_BIOS_MAX_BOOT_ENTRIES];
  UINT32                BootEntryCount;
  UINT32                SelectedBootIdx;
  BOOLEAN               BootOrderDirty;

  // Discovered bootable CSM ISO filenames (populated by UEFI host; "" = Auto-Detect)
  char                  CsmIsoList[AURORA_BIOS_MAX_CSM_ISOS][64];
  UINT32                CsmIsoCount;

  AURORA_BIOS_MODE      Mode;
  AURORA_BIOS_TAB       ActiveTab;
  BOOLEAN               ShowHelpModal;
  INT32                 FocusedCtrlIdx;
  INT32                 HoveredCtrlIdx;

  // Mouse / Trackpad state in logical canvas coordinates
  INT32                 MouseX;
  INT32                 MouseY;
  INT32                 PrevMouseX;
  INT32                 PrevMouseY;
  BOOLEAN               MouseLeftDown;
  BOOLEAN               MousePrevLeftDown;
  BOOLEAN               MouseVisible;
  UINT32                LastClickTick;
  UINT32                LastClickBootIdx;

  // Status / toast message bar
  char                  StatusMsg[96];
  UINT32                StatusColor;
  UINT32                TickCount;

  // Layout controls computed each frame for active mode/tab
  AURORA_UI_RECT        Controls[AURORA_BIOS_MAX_CONTROLS];
  INT32                 ControlCount;

  // Pending action for UEFI host
  AURORA_BIOS_ACTION    PendingAction;
  UINT32                PendingActionArg;

  // Dirty-rect tracking for lag-free partial direct-VRAM compositing
  BOOLEAN               FullRedrawNeeded;
  BOOLEAN               SceneDirty;       // Re-render SceneBuf before blitting Dirty rect
  AURORA_DIRTY_RECT     Dirty;
} AURORA_BIOS_STATE;

// Map KbdBacklightLevel (0..4) -> PWM brightness (0..255)
static inline UINT32
AuroraBiosKblLevelToPwm (
  UINT8  Level
  )
{
  static const UINT32  Table[5] = { 0u, 64u, 128u, 192u, 255u };

  return (Level < 5u) ? Table[Level] : 192u;
}

// Config helpers
UINT32
AuroraBiosCrc32 (
  const VOID  *Data,
  UINTN       Length
  );

VOID
AuroraBiosConfigSetDefaults (
  AURORA_BIOS_CONFIG  *Cfg
  );

VOID
AuroraBiosConfigFinalize (
  AURORA_BIOS_CONFIG  *Cfg
  );

BOOLEAN
AuroraBiosConfigValidate (
  const AURORA_BIOS_CONFIG  *Cfg
  );

UINT32
AuroraBiosCountModified (
  const AURORA_BIOS_STATE  *State
  );

VOID
AuroraBiosSyncPreferredArmBoot (
  AURORA_BIOS_STATE  *State
  );

// UI Lifecycle & Input
VOID
AuroraBiosStateInit (
  AURORA_BIOS_STATE  *State,
  INT32              GopWidth,
  INT32              GopHeight
  );

VOID
AuroraBiosBuildLayout (
  AURORA_BIOS_STATE  *State
  );

VOID
AuroraBiosSetStatus (
  AURORA_BIOS_STATE  *State,
  const char         *Message,
  UINT32             ColorRgb
  );

VOID
AuroraBiosHandleKey (
  AURORA_BIOS_STATE  *State,
  AURORA_BIOS_KEY    Key
  );

VOID
AuroraBiosHandleMouseMove (
  AURORA_BIOS_STATE  *State,
  INT32              NewX,
  INT32              NewY,
  BOOLEAN            LeftDown
  );

VOID
AuroraBiosHandleMouseDelta (
  AURORA_BIOS_STATE  *State,
  INT32              DeltaX,
  INT32              DeltaY,
  BOOLEAN            LeftDown
  );

// Software Backbuffer Renderer (0x00RRGGBB pixels, Width * Height UINT32s)
VOID
AuroraBiosRender (
  AURORA_BIOS_STATE  *State,
  UINT32             *BackBuffer
  );

// Fast surgical 1-second partial redraw (clock, uptime, live MTP packet count)
// Returns up to 3 tiny logical dirty rects without redrawing the whole screen!
UINT32
AuroraBiosRenderDynamicOnly (
  const AURORA_BIOS_STATE  *State,
  UINT32                   *BackBuffer,
  AURORA_DIRTY_RECT        OutRects[3]
  );

// Active theme helpers for host blitter & status colors
UINT32
AuroraBiosGetThemeAccentHi (
  const AURORA_BIOS_STATE  *State
  );

// Draw crisp pointer sprite on top of BackBuffer (or single scanline overlay)
VOID
AuroraBiosDrawCursorThemed (
  UINT32  *BackBuffer,
  INT32   Width,
  INT32   Height,
  INT32   MouseX,
  INT32   MouseY,
  UINT32  AccentHi
  );

VOID
AuroraBiosDrawCursor (
  UINT32  *BackBuffer,
  INT32   Width,
  INT32   Height,
  INT32   MouseX,
  INT32   MouseY
  );

#endif  // AURORA_BIOS_CONFIG_H_
