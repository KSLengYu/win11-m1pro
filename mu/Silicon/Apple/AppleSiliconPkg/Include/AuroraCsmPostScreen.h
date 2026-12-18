/** @file
  Aurora Modular CSM BIOS - Retro Award-Style POST Screen Renderer.

  Shared, freestanding GOP framebuffer renderer used in both:
  - DeviceBootManagerLib (early UEFI boot hotkey window when CSM is enabled)
  - AuroraCsmUefiHost (active x86/x64 CSM launch / hardware & ISO detection)
  - Host test & preview renderer

  Adapts cleanly across all Mac displays (MacBook Air 2560x1664, MacBook Pro
  3024x1964 / 3456x2234, external 4K / 1080p / 720p), clears the top camera
  notch safe zone, and strictly anchors boot hotkeys to the bottom-left corner.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef AURORA_CSM_POST_SCREEN_H_
#define AURORA_CSM_POST_SCREEN_H_

#include "AuroraCsmPostAssets.h"

#define AURORA_POST_COL_BLACK        0x00000000u
#define AURORA_POST_COL_LIGHT_GRAY   0x00B8B8B8u
#define AURORA_POST_COL_DIM_GRAY     0x008A8E96u
#define AURORA_POST_COL_WHITE        0x00FFFFFFu
#define AURORA_POST_COL_YELLOW       0x00FFFF55u
#define AURORA_POST_COL_GREEN        0x0055FF55u

typedef struct {
  char          BoardLine[64];       /* e.g. "J813-M5-AIR V5.0 2026" */
  char          CpuLine[64];         /* e.g. "APPLE M5 SILICON x86-64 JIT (4 vCPU)" */
  char          HostBusLine[40];     /* e.g. ", Host Bus HW-TSO/EL1" */
  unsigned int  RamKiB;              /* e.g. 4194304 (4096 MiB) */
  char          PrimaryMaster[48];   /* e.g. "Apple ANS2 NVMe" */
  char          PrimarySlave[48];    /* e.g. "Auto (BIOS/UEFI)" */
  char          SecondaryMaster[48]; /* e.g. "win7.iso" */
  char          SecondarySlave[48];  /* e.g. "HW-TSO + EL1 4K/2M MMU" */
  char          StatusLine1[80];     /* e.g. "Aurora EL2 Hypervisor : Active (TSO + SMP Ready)" */
  char          StatusLine2[80];     /* e.g. "CSM Configuration     : Persistent ESP/NVRAM Loaded" */
  char          BiosIdLine[80];      /* e.g. "12/08/2026-AppleM5-i440FX-AURORA-CSM5-00" */
  unsigned int  PromptMode;          /* 0 = BDS Hotkey Window, 1 = Active CSM Booting */
} AURORA_CSM_POST_INFO;

static void
AuroraPostPutPixel (
  unsigned int  *Buf,
  unsigned int  BufW,
  unsigned int  BufH,
  unsigned int  Stride,
  unsigned int  X,
  unsigned int  Y,
  unsigned int  Rgb
  )
{
  if (X < BufW && Y < BufH) {
    Buf[Y * Stride + X] = Rgb;
  }
}

static unsigned int
AuroraPostDrawText (
  unsigned int  *Buf,
  unsigned int  BufW,
  unsigned int  BufH,
  unsigned int  Stride,
  unsigned int  X0,
  unsigned int  Y0,
  unsigned int  Scale,
  unsigned int  Color,
  const char    *Text
  )
{
  unsigned int  CharStep = 9u * Scale;
  unsigned int  X        = X0;

  if (Text == 0) {
    return X;
  }

  while (*Text != '\0') {
    unsigned char  Ch = (unsigned char)(*Text++);
    if (Ch >= 0x20u && Ch <= 0x7Eu) {
      const unsigned char  *Glyph = mAuroraVgaFont8x16[Ch - 0x20u];
      unsigned int         Row;
      unsigned int         Col;
      for (Row = 0u; Row < 16u; Row++) {
        unsigned char  Bits = Glyph[Row];
        if (Bits == 0u) {
          continue;
        }
        for (Col = 0u; Col < 8u; Col++) {
          if ((Bits & (unsigned char)(0x80u >> Col)) != 0u) {
            unsigned int  Sy;
            unsigned int  Sx;
            for (Sy = 0u; Sy < Scale; Sy++) {
              unsigned int  Dy = Y0 + Row * Scale + Sy;
              if (Dy >= BufH) {
                continue;
              }
              for (Sx = 0u; Sx < Scale; Sx++) {
                unsigned int  Dx = X + Col * Scale + Sx;
                if (Dx < BufW) {
                  Buf[Dy * Stride + Dx] = Color;
                }
              }
            }
          }
        }
      }
    }
    X += CharStep;
  }

  return X;
}

static void
AuroraPostFormatUint (
  unsigned int  Val,
  char          *Out,
  unsigned int  OutSize
  )
{
  char          Rev[16];
  unsigned int  N = 0u;
  unsigned int  I = 0u;

  if (Out == 0 || OutSize < 2u) {
    return;
  }
  if (Val == 0u) {
    Out[0] = '0';
    Out[1] = '\0';
    return;
  }
  while (Val > 0u && N < 15u) {
    Rev[N++] = (char)('0' + (Val % 10u));
    Val /= 10u;
  }
  while (N > 0u && I + 1u < OutSize) {
    Out[I++] = Rev[--N];
  }
  Out[I] = '\0';
}

static void
AuroraPostDrawEpaLogo (
  unsigned int  *Buf,
  unsigned int  BufW,
  unsigned int  BufH,
  unsigned int  Stride,
  unsigned int  X0,
  unsigned int  Y0,
  unsigned int  Scale
  )
{
  unsigned int  Y;
  unsigned int  X;

  for (Y = 0u; Y < AURORA_EPA_LOGO_H; Y++) {
    for (X = 0u; X < AURORA_EPA_LOGO_W; X++) {
      unsigned int  PixIdx = Y * AURORA_EPA_LOGO_W + X;
      unsigned int  Byte   = mAuroraEpaLogo2bpp[PixIdx >> 2u];
      unsigned int  Shift  = (3u - (PixIdx & 3u)) * 2u;
      unsigned int  PalIdx = (Byte >> Shift) & 3u;
      unsigned int  Col;
      unsigned int  Sy;
      unsigned int  Sx;

      if (PalIdx == 0u) {
        continue;
      }
      Col = mAuroraEpaPalette[PalIdx];
      for (Sy = 0u; Sy < Scale; Sy++) {
        unsigned int  Dy = Y0 + Y * Scale + Sy;
        if (Dy >= BufH) {
          continue;
        }
        for (Sx = 0u; Sx < Scale; Sx++) {
          AuroraPostPutPixel (Buf, BufW, BufH, Stride, X0 + X * Scale + Sx, Dy, Col);
        }
      }
    }
  }
}

static void
AuroraPostDrawBadge (
  unsigned int  *Buf,
  unsigned int  BufW,
  unsigned int  BufH,
  unsigned int  Stride,
  unsigned int  X0,
  unsigned int  Y0,
  unsigned int  Scale
  )
{
  unsigned int  Y;
  unsigned int  X;

  for (Y = 0u; Y < AURORA_BADGE_H; Y++) {
    for (X = 0u; X < AURORA_BADGE_W; X++) {
      unsigned int  PalIdx = mAuroraBadgePixels[Y][X];
      unsigned int  Col;
      unsigned int  Sy;
      unsigned int  Sx;

      if (PalIdx == 0u) {
        continue;
      }
      Col = mAuroraBadgePalette[PalIdx];
      for (Sy = 0u; Sy < Scale; Sy++) {
        unsigned int  Dy = Y0 + Y * Scale + Sy;
        if (Dy >= BufH) {
          continue;
        }
        for (Sx = 0u; Sx < Scale; Sx++) {
          AuroraPostPutPixel (Buf, BufW, BufH, Stride, X0 + X * Scale + Sx, Dy, Col);
        }
      }
    }
  }
}

/**
  Render the full Award-style Aurora Modular CSM POST screen into a 32bpp
  0x00RRGGBB (EFI_GRAPHICS_OUTPUT_BLT_PIXEL-compatible) framebuffer.
**/
static void
AuroraRenderCsmPostScreen (
  unsigned int                *Buf,
  unsigned int                BufW,
  unsigned int                BufH,
  unsigned int                Stride,
  const AURORA_CSM_POST_INFO  *Info
  )
{
  unsigned int  Scale;
  unsigned int  CharW;
  unsigned int  RowH;
  unsigned int  TopY;
  unsigned int  LeftX;
  unsigned int  RightMargin;
  unsigned int  BottomMargin;
  unsigned int  LogoW;
  unsigned int  LogoX;
  unsigned int  LogoY;
  unsigned int  HeaderX;
  unsigned int  X;
  unsigned int  Y;
  unsigned int  CpuEndX;
  unsigned int  HostBusX;
  unsigned int  BottomY1;
  unsigned int  BottomY2;
  char          RamStr[20];
  const char    *Board;
  const char    *Cpu;
  const char    *HostBus;
  const char    *PriMaster;
  const char    *PriSlave;
  const char    *SecMaster;
  const char    *SecSlave;
  const char    *Stat1;
  const char    *Stat2;
  const char    *BiosId;

  if (Buf == 0 || BufW < 640u || BufH < 400u || Stride < BufW) {
    return;
  }

  /* Clear entire framebuffer to pure CRT pitch black */
  for (Y = 0u; Y < BufH; Y++) {
    unsigned int  *RowPtr = Buf + Y * Stride;
    for (X = 0u; X < BufW; X++) {
      RowPtr[X] = AURORA_POST_COL_BLACK;
    }
  }

  /* Adaptive integer pixel scaling across all Mac displays:
     - Retina 2560x1664 / 3024x1964 / 4K -> 3x crisp CRT VGA scale
     - 1080p / 1440p                     -> 2x scale
     - 720p / 800x600 / 640x480          -> 1x scale */
  if (BufW >= 2400u && BufH >= 1450u) {
    Scale = 3u;
  } else if (BufW >= 1600u && BufH >= 960u) {
    Scale = 2u;
  } else {
    Scale = 1u;
  }

  CharW        = 9u * Scale;
  RowH         = 17u * Scale;
  LeftX        = 12u * Scale;
  RightMargin  = 14u * Scale;
  BottomMargin = 12u * Scale;

  /* Clear the MacBook camera notch safe area (64px MBA, 74px MBP) */
  if (BufH >= 1900u) {
    TopY = 84u;
  } else if (BufH >= 1550u) {
    TopY = 74u;
  } else {
    TopY = 12u * Scale;
  }

  Board     = (Info != 0 && Info->BoardLine[0] != '\0')       ? Info->BoardLine       : "AURORA-SILICON V5.0 2026";
  Cpu       = (Info != 0 && Info->CpuLine[0] != '\0')         ? Info->CpuLine         : "APPLE SILICON x86-64 JIT (4 vCPU)";
  HostBus   = (Info != 0 && Info->HostBusLine[0] != '\0')     ? Info->HostBusLine     : ", Host Bus HW-TSO/EL1";
  PriMaster = (Info != 0 && Info->PrimaryMaster[0] != '\0')   ? Info->PrimaryMaster   : "Apple ANS2 NVMe";
  PriSlave  = (Info != 0 && Info->PrimarySlave[0] != '\0')    ? Info->PrimarySlave    : "Auto (BIOS/UEFI)";
  SecMaster = (Info != 0 && Info->SecondaryMaster[0] != '\0') ? Info->SecondaryMaster : "Auto-Detect ISO";
  SecSlave  = (Info != 0 && Info->SecondarySlave[0] != '\0')  ? Info->SecondarySlave  : "HW-TSO + EL1 4K/2M MMU";
  Stat1     = (Info != 0 && Info->StatusLine1[0] != '\0')     ? Info->StatusLine1     : "Aurora EL2 Hypervisor : Active (HW-TSO Armed)";
  Stat2     = (Info != 0 && Info->StatusLine2[0] != '\0')     ? Info->StatusLine2     : "CSM Configuration     : ESP/NVRAM Loaded - OK";
  BiosId    = (Info != 0 && Info->BiosIdLine[0] != '\0')      ? Info->BiosIdLine      : "12/08/2026-AppleSilicon-i440FX-AURORA-CSM5-00";

  /* 1. Top-right Aurora Energy-Star-style EPA logo */
  LogoW = AURORA_EPA_LOGO_W * Scale;
  LogoX = (BufW > LogoW + RightMargin) ? (BufW - LogoW - RightMargin) : LeftX;
  LogoY = TopY;
  AuroraPostDrawEpaLogo (Buf, BufW, BufH, Stride, LogoX, LogoY, Scale);

  /* 2. Top-left classic 2-row retro Aurora emblem + Award-style header */
  AuroraPostDrawBadge (Buf, BufW, BufH, Stride, LeftX, TopY + 2u * Scale, Scale);
  HeaderX = LeftX + (AURORA_BADGE_W + 6u) * Scale;
  AuroraPostDrawText (Buf, BufW, BufH, Stride, HeaderX, TopY + 0u * RowH, Scale,
                      AURORA_POST_COL_LIGHT_GRAY,
                      "Aurora Modular CSM BIOS v5.0PG");
  AuroraPostDrawText (Buf, BufW, BufH, Stride, HeaderX, TopY + 1u * RowH, Scale,
                      AURORA_POST_COL_LIGHT_GRAY,
                      "Copyright (C) 2026, Aurora Silicon");

  /* 3. Board / Firmware build string (Row 3) */
  AuroraPostDrawText (Buf, BufW, BufH, Stride, LeftX, TopY + 3u * RowH, Scale,
                      AURORA_POST_COL_LIGHT_GRAY, Board);

  /* 4. CPU / JIT Engine + Host Bus line (Row 5) */
  CpuEndX  = AuroraPostDrawText (Buf, BufW, BufH, Stride, LeftX, TopY + 5u * RowH, Scale,
                                 AURORA_POST_COL_LIGHT_GRAY, Cpu);
  HostBusX = LeftX + 41u * CharW;
  if (HostBusX < CpuEndX + 2u * CharW) {
    HostBusX = CpuEndX + 2u * CharW;
  }
  if (HostBusX + 22u * CharW < LogoX) {
    AuroraPostDrawText (Buf, BufW, BufH, Stride, HostBusX, TopY + 5u * RowH, Scale,
                        AURORA_POST_COL_LIGHT_GRAY, HostBus);
  }

  /* 5. Memory Test line (Row 6) */
  AuroraPostFormatUint ((Info != 0 && Info->RamKiB > 0u) ? Info->RamKiB : 4194304u,
                        RamStr, sizeof (RamStr));
  X = AuroraPostDrawText (Buf, BufW, BufH, Stride, LeftX, TopY + 6u * RowH, Scale,
                          AURORA_POST_COL_LIGHT_GRAY, "Memory Test :  ");
  X = AuroraPostDrawText (Buf, BufW, BufH, Stride, X, TopY + 6u * RowH, Scale,
                          AURORA_POST_COL_LIGHT_GRAY, RamStr);
  AuroraPostDrawText (Buf, BufW, BufH, Stride, X, TopY + 6u * RowH, Scale,
                      AURORA_POST_COL_LIGHT_GRAY, "K OK");

  /* 6. Plug and Play CSM Extension & Device Detection table (Rows 8..13) */
  AuroraPostDrawText (Buf, BufW, BufH, Stride, LeftX, TopY + 8u * RowH, Scale,
                      AURORA_POST_COL_LIGHT_GRAY,
                      "Aurora Plug and Play CSM Extension v5.0A");
  AuroraPostDrawText (Buf, BufW, BufH, Stride, LeftX, TopY + 9u * RowH, Scale,
                      AURORA_POST_COL_LIGHT_GRAY,
                      "Copyright (C) 2026, Aurora Silicon");

  X = AuroraPostDrawText (Buf, BufW, BufH, Stride, LeftX, TopY + 10u * RowH, Scale,
                          AURORA_POST_COL_LIGHT_GRAY,
                          "  Detecting Primary Storage     ... ");
  AuroraPostDrawText (Buf, BufW, BufH, Stride, X, TopY + 10u * RowH, Scale,
                      AURORA_POST_COL_LIGHT_GRAY, PriMaster);

  X = AuroraPostDrawText (Buf, BufW, BufH, Stride, LeftX, TopY + 11u * RowH, Scale,
                          AURORA_POST_COL_LIGHT_GRAY,
                          "  Detecting CSM Boot Firmware   ... ");
  AuroraPostDrawText (Buf, BufW, BufH, Stride, X, TopY + 11u * RowH, Scale,
                      AURORA_POST_COL_LIGHT_GRAY, PriSlave);

  X = AuroraPostDrawText (Buf, BufW, BufH, Stride, LeftX, TopY + 12u * RowH, Scale,
                          AURORA_POST_COL_LIGHT_GRAY,
                          "  Detecting CSM Optical / ISO   ... ");
  AuroraPostDrawText (Buf, BufW, BufH, Stride, X, TopY + 12u * RowH, Scale,
                      AURORA_POST_COL_LIGHT_GRAY, SecMaster);

  X = AuroraPostDrawText (Buf, BufW, BufH, Stride, LeftX, TopY + 13u * RowH, Scale,
                          AURORA_POST_COL_LIGHT_GRAY,
                          "  Detecting Silicon Accel       ... ");
  AuroraPostDrawText (Buf, BufW, BufH, Stride, X, TopY + 13u * RowH, Scale,
                      AURORA_POST_COL_LIGHT_GRAY, SecSlave);

  /* 7. Live Hypervisor / Config status lines (Rows 15..16) */
  AuroraPostDrawText (Buf, BufW, BufH, Stride, LeftX, TopY + 15u * RowH, Scale,
                      AURORA_POST_COL_LIGHT_GRAY, Stat1);
  AuroraPostDrawText (Buf, BufW, BufH, Stride, LeftX, TopY + 16u * RowH, Scale,
                      AURORA_POST_COL_LIGHT_GRAY, Stat2);

  /* 8. Bottom-left strictly anchored hotkey prompt & Award-style BIOS ID string */
  BottomY2 = BufH - BottomMargin - RowH;
  BottomY1 = BottomY2 - RowH;
  if (BottomY1 < TopY + 18u * RowH) {
    BottomY1 = TopY + 18u * RowH;
    BottomY2 = BottomY1 + RowH;
  }

  if (Info != 0 && Info->PromptMode == 1u) {
    X = AuroraPostDrawText (Buf, BufW, BufH, Stride, LeftX, BottomY1, Scale,
                            AURORA_POST_COL_LIGHT_GRAY, "Press ");
    X = AuroraPostDrawText (Buf, BufW, BufH, Stride, X, BottomY1, Scale,
                            AURORA_POST_COL_WHITE, "ESC+ESC");
    AuroraPostDrawText (Buf, BufW, BufH, Stride, X, BottomY1, Scale,
                        AURORA_POST_COL_LIGHT_GRAY, " to exit CSM, Booting x86/x64 Guest...");
  } else {
    X = AuroraPostDrawText (Buf, BufW, BufH, Stride, LeftX, BottomY1, Scale,
                            AURORA_POST_COL_LIGHT_GRAY, "Press ");
    X = AuroraPostDrawText (Buf, BufW, BufH, Stride, X, BottomY1, Scale,
                            AURORA_POST_COL_WHITE, "C");
    X = AuroraPostDrawText (Buf, BufW, BufH, Stride, X, BottomY1, Scale,
                            AURORA_POST_COL_LIGHT_GRAY, " to boot CSM, ");
    X = AuroraPostDrawText (Buf, BufW, BufH, Stride, X, BottomY1, Scale,
                            AURORA_POST_COL_WHITE, "F2");
    X = AuroraPostDrawText (Buf, BufW, BufH, Stride, X, BottomY1, Scale,
                            AURORA_POST_COL_LIGHT_GRAY, "/");
    X = AuroraPostDrawText (Buf, BufW, BufH, Stride, X, BottomY1, Scale,
                            AURORA_POST_COL_WHITE, "F12");
    X = AuroraPostDrawText (Buf, BufW, BufH, Stride, X, BottomY1, Scale,
                            AURORA_POST_COL_LIGHT_GRAY, "/");
    X = AuroraPostDrawText (Buf, BufW, BufH, Stride, X, BottomY1, Scale,
                            AURORA_POST_COL_WHITE, "DEL");
    AuroraPostDrawText (Buf, BufW, BufH, Stride, X, BottomY1, Scale,
                        AURORA_POST_COL_LIGHT_GRAY, " to enter SETUP");
  }

  AuroraPostDrawText (Buf, BufW, BufH, Stride, LeftX, BottomY2, Scale,
                      AURORA_POST_COL_LIGHT_GRAY, BiosId);
}

#endif /* AURORA_CSM_POST_SCREEN_H_ */
