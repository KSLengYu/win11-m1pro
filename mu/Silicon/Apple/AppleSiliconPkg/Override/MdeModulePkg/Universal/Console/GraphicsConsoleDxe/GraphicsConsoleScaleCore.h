/** @file
  Portable HiDPI glyph scaling and cursor XOR core for GraphicsConsoleDxe.

  Dual-compiled for AArch64 UEFI and standalone host tests (ASan/UBSan).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef GRAPHICS_CONSOLE_SCALE_CORE_H_
#define GRAPHICS_CONSOLE_SCALE_CORE_H_

#ifdef GRAPHICS_CONSOLE_SCALE_HOST_TEST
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

#define GC_SCALE_GLYPH_WIDTH     8u
#define GC_SCALE_GLYPH_HEIGHT    19u
#define GC_SCALE_MIN_COLUMNS     80u
#define GC_SCALE_MIN_ROWS        25u
#define GC_SCALE_MAX_FACTOR      4u
#define GC_SCALE_AUTO_MIN_WIDTH  2000u
#define GC_SCALE_AUTO_MIN_HEIGHT 1200u

//
// Compute a safe integer glyph scale factor (>= 1) for a native GOP panel:
//   - RequestedScale == 0: auto-select 2 on Retina/HiDPI panels
//     (>= 2000 x 1200), else 1.
//   - RequestedScale > 0: clamp to [1..GC_SCALE_MAX_FACTOR].
//   - Always step down until the scaled grid fits at least 80x25 cells so
//     UEFI SimpleTextOutput mode invariants never assert on smaller displays.
//
uint32_t
GraphicsConsoleComputeScale (
  uint32_t  HorizontalResolution,
  uint32_t  VerticalResolution,
  uint32_t  RequestedScale
  );

//
// Integer nearest-neighbor scale of a 32-bit BLT pixel bitmap (uint32_t per
// pixel, matching sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL) == 4) from
// SrcWidth x SrcHeight to (SrcWidth * Scale) x (SrcHeight * Scale).
//
bool
GraphicsConsoleScalePixels (
  const uint32_t  *SrcPixels,
  uint32_t        SrcWidth,
  uint32_t        SrcHeight,
  uint32_t        SrcStridePixels,
  uint32_t        Scale,
  uint32_t        *DstPixels,
  size_t          DstPixelCapacity
  );

//
// Apply the monochrome 8x19 cursor glyph XOR over a (8*Scale) x (19*Scale)
// destination pixel block. Applying twice restores the original pixels.
//
bool
GraphicsConsoleXorScaledCursor (
  uint32_t       *BlockPixels,
  uint32_t       Scale,
  const uint8_t  GlyphCol1[GC_SCALE_GLYPH_HEIGHT],
  uint32_t       ForegroundRaw
  );

#ifdef __cplusplus
}
#endif

#endif // GRAPHICS_CONSOLE_SCALE_CORE_H_
