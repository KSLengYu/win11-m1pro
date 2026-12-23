/*
 * Copyright (c) 2026 Aurora Silicon
 */

/* SimpleFbDxe: Simple FrameBuffer */
#include <PiDxe.h>
#include <Uefi.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/CpuLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/AppleDTLib.h>

#include <Protocol/GraphicsOutput.h>
#include <Protocol/EdidActive.h>
#include <Protocol/EdidDiscovered.h>
#include <Protocol/Timer.h>

/// Defines
/*
 * Convert enum video_log2_bpp to bytes and bits. Note we omit the outer
 * brackets to allow multiplication by fractional pixels.
 */
#define VNBYTES(bpix) (1 << (bpix)) / 8
#define VNBITS(bpix) (1 << (bpix))

#define POS_TO_FB(posX, posY)                                                  \
  ((UINT8                                                                      \
        *)((UINTN)This->Mode->FrameBufferBase + (posY)*This->Mode->Info->PixelsPerScanLine * FB_BYTES_PER_PIXEL + (posX)*FB_BYTES_PER_PIXEL))

#define FB_BITS_PER_PIXEL (32)
#define FB_BYTES_PER_PIXEL (FB_BITS_PER_PIXEL / 8)
#define DISPLAYDXE_PHYSICALADDRESS32(_x_) (UINTN)((_x_)&0xFFFFFFFF)

#define APPLE_FRAMEBUFFER_DEPTH_MASK  0xFF

#define X2R10G10B10_RED_MASK       0x3FF00000
#define X2R10G10B10_GREEN_MASK     0x000FFC00
#define X2R10G10B10_BLUE_MASK      0x000003FF
#define X2R10G10B10_RESERVED_MASK  0xC0000000

/*
 * Bits per pixel selector. Each value n is such that the bits-per-pixel is
 * 2 ^ n
 */
enum video_log2_bpp {
  VIDEO_BPP1 = 0,
  VIDEO_BPP2,
  VIDEO_BPP4,
  VIDEO_BPP8,
  VIDEO_BPP16,
  VIDEO_BPP32,
};

typedef struct {
  VENDOR_DEVICE_PATH DisplayDevicePath;
  EFI_DEVICE_PATH    EndDevicePath;
} DISPLAY_DEVICE_PATH;

DISPLAY_DEVICE_PATH mDisplayDevicePath = {
    {{HARDWARE_DEVICE_PATH,
      HW_VENDOR_DP,
      {
          (UINT8)(sizeof(VENDOR_DEVICE_PATH)),
          (UINT8)((sizeof(VENDOR_DEVICE_PATH)) >> 8),
      }},
     EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID},
    {END_DEVICE_PATH_TYPE,
     END_ENTIRE_DEVICE_PATH_SUBTYPE,
     {sizeof(EFI_DEVICE_PATH_PROTOCOL), 0}}};

/// Declares

/*
 * Native 1:1 GOP framebuffer.
 *
 * SimpleFbDxe always publishes the real hardware scanout as Mode 0 with honest
 * native HorizontalResolution, VerticalResolution, PixelsPerScanLine,
 * FrameBufferBase, FrameBufferSize, and EDID. Direct linear-framebuffer
 * consumers (bootmgfw.efi, Windows BasicDisplay, AuroraBios, AuroraCsm, BGRT)
 * therefore always receive a coherent scanout regardless of boot path.
 *
 * HiDPI UEFI text console scaling (PcdConsoleScaleDivisor) is handled inside
 * the GraphicsConsoleDxe override via GOP Blt() rather than by dividing GOP
 * geometry here.
 */
#define SIMPLEFB_MAX_MODES 1

STATIC UINT32               mModeScale[SIMPLEFB_MAX_MODES];
STATIC UINT32               mModeCount;
STATIC UINT32               mNativeWidth;
STATIC UINT32               mNativeHeight;
STATIC UINT32               mNativeStridePixels;
STATIC UINT32               mNativeDepth;
STATIC EFI_PHYSICAL_ADDRESS mNativeFrameBufferBase;

STATIC VOID SimpleFbBuildModeList(VOID)
{
  mModeScale[0] = 1;
  mModeCount    = 1;
}

/*
 * Apple scans out X2R10G10B10 on this panel, so the 8-bit channels of a BLT
 * pixel have to be widened to 10 bits. Replicating the top two bits keeps full
 * white at full white instead of losing a hair of range.
 */
STATIC UINT32 SimpleFbEncodePixel(IN CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL *Pixel)
{
  if (mNativeDepth == 30) {
    UINT32 Red   = ((UINT32)Pixel->Red << 2) | (UINT32)(Pixel->Red >> 6);
    UINT32 Green = ((UINT32)Pixel->Green << 2) | (UINT32)(Pixel->Green >> 6);
    UINT32 Blue  = ((UINT32)Pixel->Blue << 2) | (UINT32)(Pixel->Blue >> 6);

    return (Red << 20) | (Green << 10) | Blue;
  }

  return ((UINT32)Pixel->Red << 16) | ((UINT32)Pixel->Green << 8) |
         (UINT32)Pixel->Blue;
}

STATIC VOID SimpleFbDecodePixel(
    IN UINT32 Raw, OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL *Pixel)
{
  if (mNativeDepth == 30) {
    Pixel->Red   = (UINT8)((Raw >> 22) & 0xFF);
    Pixel->Green = (UINT8)((Raw >> 12) & 0xFF);
    Pixel->Blue  = (UINT8)((Raw >> 2) & 0xFF);
  } else {
    Pixel->Red   = (UINT8)((Raw >> 16) & 0xFF);
    Pixel->Green = (UINT8)((Raw >> 8) & 0xFF);
    Pixel->Blue  = (UINT8)(Raw & 0xFF);
  }

  Pixel->Reserved = 0;
}

STATIC UINT32 *SimpleFbRow(IN UINTN LogicalY, IN UINT32 Scale, IN UINTN SubY)
{
  return (UINT32 *)(UINTN)mNativeFrameBufferBase +
         (LogicalY * Scale + SubY) * mNativeStridePixels;
}

/*
 * Cached RAM scanline staging buffer for fast burst writes to the Normal-NC
 * framebuffer. Staging a full row in L1-cached RAM and copying with CopyMem /
 * 64-bit stores allows ARM64 write-combining to emit 64-byte bursts instead of
 * stalling on per-pixel 32-bit stores (and avoids FrameBufferBltLib's slow
 * generic bitmask shift path on Apple's 30-bit X2R10G10B10 panel).
 */
#define SIMPLEFB_MAX_LINE_PIXELS 8192
STATIC UINT32 mLineBuf[SIMPLEFB_MAX_LINE_PIXELS];

STATIC VOID SimpleFbFillRowFast(OUT UINT32 *Dst, IN UINTN Pixels, IN UINT32 Raw)
{
  UINT64 Pair = ((UINT64)Raw << 32) | (UINT64)Raw;

  if (Pixels == 0)
    return;

  if (((UINTN)Dst & 7) != 0) {
    *Dst++ = Raw;
    Pixels--;
  }

  if (Pixels >= 2) {
    UINTN Pairs = Pixels >> 1;
    SetMem64(Dst, Pairs * sizeof(UINT64), Pair);
    Dst += Pairs << 1;
    Pixels &= 1;
  }

  if (Pixels != 0)
    *Dst = Raw;
}

/*
 * Fast burst software blt for both native (Scale == 1) and integer-scaled
 * modes. Coordinates and extents arrive in logical pixels.
 */
STATIC EFI_STATUS SimpleFbScaledBlt(
    IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL *BltBuffer,
    IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION BltOperation, IN UINTN SourceX,
    IN UINTN SourceY, IN UINTN DestinationX, IN UINTN DestinationY,
    IN UINTN Width, IN UINTN Height, IN UINTN Delta, IN UINT32 Scale)
{
  UINTN DeltaPixels;
  UINTN X, Y, SubX, SubY;
  UINTN OutWidth;
  UINTN LogW, LogH;

  if (Width == 0 || Height == 0)
    return EFI_SUCCESS;

  LogW = mNativeWidth / Scale;
  LogH = mNativeHeight / Scale;

  if (DestinationX > LogW || Width > LogW - DestinationX ||
      DestinationY > LogH || Height > LogH - DestinationY)
    return EFI_INVALID_PARAMETER;

  if ((BltOperation == EfiBltVideoToVideo ||
       BltOperation == EfiBltVideoToBltBuffer) &&
      (SourceX > LogW || Width > LogW - SourceX ||
       SourceY > LogH || Height > LogH - SourceY))
    return EFI_INVALID_PARAMETER;

  DeltaPixels = (Delta == 0)
                    ? Width
                    : Delta / sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL);
  OutWidth = Width * Scale;

  switch (BltOperation) {
  case EfiBltVideoFill: {
    UINT32 Raw = SimpleFbEncodePixel(BltBuffer);

    if (Scale == 1 && DestinationX == 0 && Width == mNativeStridePixels) {
      SimpleFbFillRowFast(SimpleFbRow(DestinationY, 1, 0),
                          Width * Height, Raw);
      break;
    }

    for (Y = 0; Y < Height; Y++) {
      for (SubY = 0; SubY < Scale; SubY++) {
        UINT32 *Row = SimpleFbRow(DestinationY + Y, Scale, SubY) +
                      DestinationX * Scale;
        SimpleFbFillRowFast(Row, OutWidth, Raw);
      }
    }
    break;
  }

  case EfiBltBufferToVideo: {
    BOOLEAN UseStage = (OutWidth <= SIMPLEFB_MAX_LINE_PIXELS);
    UINTN   RowBytes = OutWidth * sizeof(UINT32);

    for (Y = 0; Y < Height; Y++) {
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL *Source =
          BltBuffer + (SourceY + Y) * DeltaPixels + SourceX;

      if (UseStage) {
        if (Scale == 1) {
          if (mNativeDepth == 30) {
            for (X = 0; X < Width; X++) {
              UINT32 R = ((UINT32)Source[X].Red << 2) | (UINT32)(Source[X].Red >> 6);
              UINT32 G = ((UINT32)Source[X].Green << 2) | (UINT32)(Source[X].Green >> 6);
              UINT32 B = ((UINT32)Source[X].Blue << 2) | (UINT32)(Source[X].Blue >> 6);
              mLineBuf[X] = (R << 20) | (G << 10) | B;
            }
          } else {
            for (X = 0; X < Width; X++) {
              mLineBuf[X] = ((UINT32)Source[X].Red << 16) |
                            ((UINT32)Source[X].Green << 8) |
                            (UINT32)Source[X].Blue;
            }
          }
        } else {
          UINT32 *Out = mLineBuf;
          for (X = 0; X < Width; X++) {
            UINT32 Raw = SimpleFbEncodePixel(&Source[X]);
            for (SubX = 0; SubX < Scale; SubX++)
              *Out++ = Raw;
          }
        }

        for (SubY = 0; SubY < Scale; SubY++) {
          UINT32 *Row = SimpleFbRow(DestinationY + Y, Scale, SubY) +
                        DestinationX * Scale;
          CopyMem(Row, mLineBuf, RowBytes);
        }
      } else {
        for (SubY = 0; SubY < Scale; SubY++) {
          UINT32 *Row = SimpleFbRow(DestinationY + Y, Scale, SubY) +
                        DestinationX * Scale;

          for (X = 0; X < Width; X++) {
            UINT32 Raw = SimpleFbEncodePixel(&Source[X]);
            for (SubX = 0; SubX < Scale; SubX++)
              Row[X * Scale + SubX] = Raw;
          }
        }
      }
    }
    break;
  }

  case EfiBltVideoToBltBuffer:
    for (Y = 0; Y < Height; Y++) {
      UINT32 *Row = SimpleFbRow(SourceY + Y, Scale, 0) + SourceX * Scale;
      EFI_GRAPHICS_OUTPUT_BLT_PIXEL *Destination =
          BltBuffer + (DestinationY + Y) * DeltaPixels + DestinationX;

      if (Scale == 1 && OutWidth <= SIMPLEFB_MAX_LINE_PIXELS) {
        CopyMem(mLineBuf, Row, OutWidth * sizeof(UINT32));
        for (X = 0; X < Width; X++)
          SimpleFbDecodePixel(mLineBuf[X], &Destination[X]);
      } else {
        /* Every block is uniform, so the top-left sample is the whole story. */
        for (X = 0; X < Width; X++)
          SimpleFbDecodePixel(Row[X * Scale], &Destination[X]);
      }
    }
    break;

  case EfiBltVideoToVideo: {
    UINTN RowBytes = OutWidth * sizeof(UINT32);
    /*
     * Console scrolling overlaps source and destination, so walk whichever
     * direction keeps the copy from eating its own input.
     */
    for (Y = 0; Y < Height; Y++) {
      UINTN Line = (DestinationY > SourceY) ? (Height - 1 - Y) : Y;

      for (SubY = 0; SubY < Scale; SubY++) {
        UINT32 *From = SimpleFbRow(SourceY + Line, Scale, SubY) +
                       SourceX * Scale;
        UINT32 *To = SimpleFbRow(DestinationY + Line, Scale, SubY) +
                     DestinationX * Scale;

        CopyMem(To, From, RowBytes);
      }
    }
    break;
  }

  default:
    return EFI_INVALID_PARAMETER;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
DisplayQueryMode(
    IN EFI_GRAPHICS_OUTPUT_PROTOCOL *This, IN UINT32 ModeNumber,
    OUT UINTN *SizeOfInfo, OUT EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **Info);

STATIC
EFI_STATUS
EFIAPI
DisplaySetMode(IN EFI_GRAPHICS_OUTPUT_PROTOCOL *This, IN UINT32 ModeNumber);

STATIC
EFI_STATUS
EFIAPI
DisplayBlt(
    IN EFI_GRAPHICS_OUTPUT_PROTOCOL *This,
    IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL *BltBuffer,
    OPTIONAL IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION BltOperation,
    IN UINTN SourceX, IN UINTN SourceY, IN UINTN DestinationX,
    IN UINTN DestinationY, IN UINTN Width, IN UINTN Height,
    IN UINTN Delta OPTIONAL);

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL mDisplay = {
    DisplayQueryMode, DisplaySetMode, DisplayBlt, NULL};

STATIC
EFI_STATUS
EFIAPI
DisplayQueryMode(
    IN EFI_GRAPHICS_OUTPUT_PROTOCOL *This, IN UINT32 ModeNumber,
    OUT UINTN *SizeOfInfo, OUT EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **Info)
{
  EFI_STATUS Status;
  Status = gBS->AllocatePool(
      EfiBootServicesData, sizeof(EFI_GRAPHICS_OUTPUT_MODE_INFORMATION),
      (VOID **)Info);

  ASSERT_EFI_ERROR(Status);
  if (EFI_ERROR(Status))
    return Status;

  ZeroMem(*Info, sizeof(EFI_GRAPHICS_OUTPUT_MODE_INFORMATION));
  *SizeOfInfo               = sizeof(EFI_GRAPHICS_OUTPUT_MODE_INFORMATION);
  (*Info)->Version          = This->Mode->Info->Version;
  (*Info)->PixelFormat      = This->Mode->Info->PixelFormat;
  (*Info)->PixelInformation = This->Mode->Info->PixelInformation;

  /*
   * Describe the mode that was asked about, not the one that happens to be
   * current. Returning the current mode for every query made the caller
   * believe MaxMode modes all had identical geometry, which is exactly the
   * bug that made mode selection meaningless.
   */
  if (ModeNumber >= mModeCount) {
    gBS->FreePool(*Info);
    *Info = NULL;
    return EFI_INVALID_PARAMETER;
  }

  (*Info)->HorizontalResolution = mNativeWidth / mModeScale[ModeNumber];
  (*Info)->VerticalResolution   = mNativeHeight / mModeScale[ModeNumber];
  (*Info)->PixelsPerScanLine    = (mModeScale[ModeNumber] == 1)
                                      ? mNativeStridePixels
                                      : (*Info)->HorizontalResolution;

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
DisplaySetMode(IN EFI_GRAPHICS_OUTPUT_PROTOCOL *This, IN UINT32 ModeNumber)
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Black;
  UINT32                        Scale;

  if (ModeNumber >= mModeCount)
    return EFI_UNSUPPORTED;

  Scale = mModeScale[ModeNumber];

  This->Mode->Mode                          = ModeNumber;
  This->Mode->Info->HorizontalResolution    = mNativeWidth / Scale;
  This->Mode->Info->VerticalResolution      = mNativeHeight / Scale;
  This->Mode->Info->PixelsPerScanLine       = (Scale == 1)
                                                  ? mNativeStridePixels
                                                  : This->Mode->Info->HorizontalResolution;

  /*
   * Leaving the previous mode's content on screen after a resolution change
   * shows it stretched or torn, because the logical grid moved underneath it.
   * Clear the whole panel -- in native pixels, so the parts of the scanout
   * that a scaled mode rounds off are cleared too.
   */
  ZeroMem(&Black, sizeof(Black));
  SimpleFbScaledBlt(
      &Black, EfiBltVideoFill, 0, 0, 0, 0, mNativeWidth, mNativeHeight, 0, 1);

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
DisplayBlt(
    IN EFI_GRAPHICS_OUTPUT_PROTOCOL *This,
    IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL *BltBuffer,
    OPTIONAL IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION BltOperation,
    IN UINTN SourceX, IN UINTN SourceY, IN UINTN DestinationX,
    IN UINTN DestinationY, IN UINTN Width, IN UINTN Height,
    IN UINTN Delta OPTIONAL)
{
  RETURN_STATUS Status;
  EFI_TPL       Tpl;
  //
  // We have to raise to TPL_NOTIFY, so we make an atomic write to the frame
  // buffer. We would not want a timer based event (Cursor, ...) to come in
  // while we are doing this operation.
  //
  if (BltOperation != EfiBltVideoToVideo && BltBuffer == NULL)
    return EFI_INVALID_PARAMETER;

  Tpl = gBS->RaiseTPL(TPL_NOTIFY);

  Status = SimpleFbScaledBlt(
      BltBuffer, BltOperation, SourceX, SourceY, DestinationX, DestinationY,
      Width, Height, Delta, mModeScale[This->Mode->Mode]);

  gBS->RestoreTPL(Tpl);

  // When running at EL1 under Aura's BGRA->X2R10G10B10 shadow converter, EL2
  // traps guest WFI (HCR_EL2.TWI) and converts 160 scanlines per WFI (saving
  // guest GPRs across the trap, safe on T8152/T8142/T6031). Flushing large
  // full-screen draws/clears with a brief WFI burst at TPL_APPLICATION makes
  // early Mu boot screens snap in instead of crawling at the 1 Hz tick floor.
  // Never execute bare WFI at EL2 (native J804 M1 safety).
  if (!EFI_ERROR(Status) &&
      Tpl == TPL_APPLICATION &&
      GetInterruptState() &&
      (Height * mModeScale[This->Mode->Mode]) >= 256) {
    STATIC BOOLEAN mTimerPresent = FALSE;
    UINT64         CurrentEl     = 0;

    __asm__ volatile ("mrs %0, CurrentEL" : "=r" (CurrentEl));
    if (((CurrentEl >> 2) & 3) == 1) {
      if (!mTimerPresent) {
        VOID *TimerProto = NULL;
        if (!EFI_ERROR(gBS->LocateProtocol(&gEfiTimerArchProtocolGuid, NULL, &TimerProto)) &&
            TimerProto != NULL) {
          mTimerPresent = TRUE;
        }
      }
      if (mTimerPresent) {
        UINTN Passes = (mNativeHeight + 159) / 160;
        UINTN Pass;
        if (Passes < 12)
          Passes = 12;
        if (Passes > 16)
          Passes = 16;
        for (Pass = 0; Pass < Passes; Pass++) {
          __asm__ volatile ("wfi" ::: "memory");
        }
      }
    }
  }

  return EFI_ERROR(Status) ? Status : EFI_SUCCESS;
}


/*
 * Windows has no other source of monitor geometry on this platform.  Without an
 * EDID, BasicDisplay's monitor has neither an aspect ratio nor a physical size,
 * so Windows composes the desktop at 4:3 and pillarboxes it into the real
 * framebuffer -- measured on J414s as 2618 px of content centred in 3024 px,
 * with 203 px black bars either side, because 1964 * 4/3 = 2618.67.  The same
 * gap pins DPI at 96, which is why nothing scales for a HiDPI panel.  Publish a
 * synthesized EDID describing the actual scanout and the panel's real size.
 */
#define EDID_BLOCK_SIZE 128

STATIC UINT8 mEdid[EDID_BLOCK_SIZE];
STATIC EFI_EDID_DISCOVERED_PROTOCOL mEdidDiscovered;
STATIC EFI_EDID_ACTIVE_PROTOCOL     mEdidActive;

STATIC VOID SimpleFbBuildEdid(
    IN UINT32 Width, IN UINT32 Height, IN UINT32 WidthMm, IN UINT32 HeightMm)
{
  //
  // Blanking is not read back from DCP; these are ordinary reduced-blanking
  // values.  Nothing here drives a mode set -- BasicDisplay never reprograms
  // the scanout -- so only the active geometry and the physical size matter.
  //
  UINT32 HBlank = 80;
  UINT32 VBlank = 24;
  UINT32 Clock10Khz = ((Width + HBlank) * (Height + VBlank) * 60) / 10000;
  UINT8  *Dtd;
  UINT32 Index;
  UINT8  Checksum = 0;

  SetMem(mEdid, sizeof(mEdid), 0);
  SetMem(mEdid + 1, 6, 0xFF);                 /* header 00 FF*6 00 */

  mEdid[8]  = 0x06;                           /* "APP" */
  mEdid[9]  = 0x10;
  mEdid[10] = 0x14;                           /* product code */
  mEdid[11] = 0x14;
  mEdid[16] = 0;                              /* week unspecified */
  mEdid[17] = 33;                             /* 2023 */
  mEdid[18] = 1;                              /* EDID 1.4 */
  mEdid[19] = 4;
  mEdid[20] = 0x95;                           /* digital, 8 bpc, DisplayPort */
  mEdid[21] = (UINT8)((WidthMm + 5) / 10);    /* cm */
  mEdid[22] = (UINT8)((HeightMm + 5) / 10);
  mEdid[23] = 120;                            /* gamma 2.2 */
  mEdid[24] = 0x02;                           /* preferred timing is native */

  /* sRGB chromaticity */
  mEdid[25] = 0xEE; mEdid[26] = 0x91; mEdid[27] = 0xA3; mEdid[28] = 0x54;
  mEdid[29] = 0x4C; mEdid[30] = 0x99; mEdid[31] = 0x26; mEdid[32] = 0x0F;
  mEdid[33] = 0x50; mEdid[34] = 0x54;

  /* No established or standard timings: the panel has exactly one mode. */
  for (Index = 38; Index < 54; Index += 2) {
    mEdid[Index]     = 0x01;
    mEdid[Index + 1] = 0x01;
  }

  Dtd = &mEdid[54];
  Dtd[0]  = (UINT8)(Clock10Khz & 0xFF);
  Dtd[1]  = (UINT8)(Clock10Khz >> 8);
  Dtd[2]  = (UINT8)(Width & 0xFF);
  Dtd[3]  = (UINT8)(HBlank & 0xFF);
  Dtd[4]  = (UINT8)(((Width >> 8) << 4) | ((HBlank >> 8) & 0xF));
  Dtd[5]  = (UINT8)(Height & 0xFF);
  Dtd[6]  = (UINT8)(VBlank & 0xFF);
  Dtd[7]  = (UINT8)(((Height >> 8) << 4) | ((VBlank >> 8) & 0xF));
  Dtd[8]  = 24;                               /* hsync front porch */
  Dtd[9]  = 32;                               /* hsync width */
  Dtd[10] = (3 << 4) | 6;                     /* vsync porch/width */
  Dtd[11] = 0;
  Dtd[12] = (UINT8)(WidthMm & 0xFF);
  Dtd[13] = (UINT8)(HeightMm & 0xFF);
  Dtd[14] = (UINT8)(((WidthMm >> 8) << 4) | ((HeightMm >> 8) & 0xF));
  Dtd[17] = 0x1E;                             /* digital separate, +h +v */

  /* Descriptor 2: monitor name.  The text field is exactly 13 bytes: a name
     shorter than that is terminated with 0x0A and padded with spaces. */
  mEdid[72 + 3] = 0xFC;
  SetMem(&mEdid[72 + 5], 13, 0x20);
  CopyMem(&mEdid[72 + 5], "Apple Panel\n", 12);

  /* Descriptors 3 and 4: unused. */
  mEdid[90 + 3]  = 0x10;
  mEdid[108 + 3] = 0x10;

  mEdid[126] = 0;                             /* no extension blocks */
  for (Index = 0; Index < EDID_BLOCK_SIZE - 1; Index++) {
    Checksum = (UINT8)(Checksum + mEdid[Index]);
  }
  mEdid[127] = (UINT8)(0x100 - Checksum);
}

EFI_STATUS
EFIAPI
SimpleFbDxeInitialize(
    IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
{

  EFI_STATUS Status             = EFI_SUCCESS;
  EFI_HANDLE hUEFIDisplayHandle = NULL;

  /* Retrieve simple frame buffer from pre-SEC bootloader */
  DEBUG(
      (EFI_D_INFO,
       "SimpleFbDxe: Getting framebuffer parameters from PCD and ADT\n"));

  
  
  struct boot_args *BootArgs = (struct boot_args *)FixedPcdGet64(PcdBootArgsPointer);
  UINT64 FramebufferAddr   = BootArgs->video.base;
  UINT32 FramebufferWidth  = BootArgs->video.width;
  UINT32 FramebufferHeight = BootArgs->video.height;
  UINT32 FramebufferStride = BootArgs->video.stride;
  UINT32 FramebufferDepth  = BootArgs->video.depth & APPLE_FRAMEBUFFER_DEPTH_MASK;

  DEBUG((EFI_D_INFO, "SimpleFbDxe: Framebuffer parameters, Base: 0x%llx, Width: %u, Height: %u, Stride: %u, Depth: %u\n", FramebufferAddr, FramebufferWidth, FramebufferHeight, FramebufferStride, FramebufferDepth));

  /* Sanity check */
  if (FramebufferAddr == 0 || FramebufferWidth == 0 ||
      FramebufferHeight == 0 || FramebufferStride < FramebufferWidth * FB_BYTES_PER_PIXEL ||
      (FramebufferStride % FB_BYTES_PER_PIXEL) != 0 ||
      (FramebufferDepth != 30 && FramebufferDepth != 32)) {
    DEBUG((EFI_D_ERROR, "SimpleFbDxe: Invalid framebuffer parameters\n"));
    return EFI_DEVICE_ERROR;
  }

  /* Prepare struct */
  if (mDisplay.Mode == NULL) {
    Status = gBS->AllocatePool(
        EfiBootServicesData, sizeof(EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE),
        (VOID **)&mDisplay.Mode);

    ASSERT_EFI_ERROR(Status);
    if (EFI_ERROR(Status))
      return Status;

    ZeroMem(mDisplay.Mode, sizeof(EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE));
  }

  if (mDisplay.Mode->Info == NULL) {
    Status = gBS->AllocatePool(
        EfiBootServicesData, sizeof(EFI_GRAPHICS_OUTPUT_MODE_INFORMATION),
        (VOID **)&mDisplay.Mode->Info);

    ASSERT_EFI_ERROR(Status);
    if (EFI_ERROR(Status))
      return Status;

    ZeroMem(mDisplay.Mode->Info, sizeof(EFI_GRAPHICS_OUTPUT_MODE_INFORMATION));
  }

  /* Remember the real scanout; every scaled mode is derived from it. */
  mNativeWidth           = FramebufferWidth;
  mNativeHeight          = FramebufferHeight;
  mNativeStridePixels    = FramebufferStride / FB_BYTES_PER_PIXEL;
  mNativeDepth           = FramebufferDepth;
  mNativeFrameBufferBase = FramebufferAddr;

  SimpleFbBuildModeList();

  /* Set information */
  mDisplay.Mode->MaxMode       = mModeCount;
  mDisplay.Mode->Mode          = 0;
  mDisplay.Mode->Info->Version = 0;

  mDisplay.Mode->Info->HorizontalResolution = FramebufferWidth;
  mDisplay.Mode->Info->VerticalResolution   = FramebufferHeight;

  /* Apple framebuffers use four bytes per pixel for both 8:8:8 and 10:10:10. */
  UINT32               LineLength = FramebufferStride;
  UINT32               FrameBufferSize    = LineLength * FramebufferHeight;
  EFI_PHYSICAL_ADDRESS FrameBufferAddress = FramebufferAddr;

  mDisplay.Mode->Info->PixelsPerScanLine = FramebufferStride / FB_BYTES_PER_PIXEL;
  if (FramebufferDepth == 30) {
    mDisplay.Mode->Info->PixelFormat = PixelBitMask;
    mDisplay.Mode->Info->PixelInformation.RedMask      = X2R10G10B10_RED_MASK;
    mDisplay.Mode->Info->PixelInformation.GreenMask    = X2R10G10B10_GREEN_MASK;
    mDisplay.Mode->Info->PixelInformation.BlueMask     = X2R10G10B10_BLUE_MASK;
    mDisplay.Mode->Info->PixelInformation.ReservedMask = X2R10G10B10_RESERVED_MASK;
  } else {
    mDisplay.Mode->Info->PixelFormat = PixelBlueGreenRedReserved8BitPerColor;
  }
  mDisplay.Mode->SizeOfInfo      = sizeof(EFI_GRAPHICS_OUTPUT_MODE_INFORMATION);
  mDisplay.Mode->FrameBufferBase = FrameBufferAddress;
  mDisplay.Mode->FrameBufferSize = FrameBufferSize;

  //
  // Publish the true native panel geometry and EDID so every linear-FB
  // consumer (bootmgfw.efi, Windows BasicDisplay, AuroraBios, AuroraCsm)
  // sees the exact hardware scanout and stride.
  //
  mDisplay.Mode->Info->HorizontalResolution = mNativeWidth;
  mDisplay.Mode->Info->VerticalResolution   = mNativeHeight;
  mDisplay.Mode->Info->PixelsPerScanLine    = mNativeStridePixels;

  SimpleFbBuildEdid(
      mDisplay.Mode->Info->HorizontalResolution,
      mDisplay.Mode->Info->VerticalResolution, 302, 196);
  mEdidDiscovered.SizeOfEdid = sizeof(mEdid);
  mEdidDiscovered.Edid       = mEdid;
  mEdidActive.SizeOfEdid     = sizeof(mEdid);
  mEdidActive.Edid           = mEdid;

  /* Register handle */
  Status = gBS->InstallMultipleProtocolInterfaces(
      &hUEFIDisplayHandle, &gEfiDevicePathProtocolGuid, &mDisplayDevicePath,
      &gEfiGraphicsOutputProtocolGuid, &mDisplay,
      &gEfiEdidDiscoveredProtocolGuid, &mEdidDiscovered,
      &gEfiEdidActiveProtocolGuid, &mEdidActive, NULL);

  ASSERT_EFI_ERROR(Status);

  return Status;
}
