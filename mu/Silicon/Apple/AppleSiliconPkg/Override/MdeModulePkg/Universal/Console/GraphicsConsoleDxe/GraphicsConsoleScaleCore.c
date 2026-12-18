/** @file
  Portable HiDPI glyph scaling and cursor XOR core implementation.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "GraphicsConsoleScaleCore.h"

uint32_t
GraphicsConsoleComputeScale (
  uint32_t  HorizontalResolution,
  uint32_t  VerticalResolution,
  uint32_t  RequestedScale
  )
{
  uint32_t  Scale;

  if (RequestedScale == 0u) {
    if ((HorizontalResolution >= GC_SCALE_AUTO_MIN_WIDTH) &&
        (VerticalResolution >= GC_SCALE_AUTO_MIN_HEIGHT))
    {
      Scale = 2u;
    } else {
      Scale = 1u;
    }
  } else if (RequestedScale > GC_SCALE_MAX_FACTOR) {
    Scale = GC_SCALE_MAX_FACTOR;
  } else {
    Scale = RequestedScale;
  }

  while (Scale > 1u) {
    uint32_t  CellW = GC_SCALE_GLYPH_WIDTH * Scale;
    uint32_t  CellH = GC_SCALE_GLYPH_HEIGHT * Scale;

    if (((HorizontalResolution / CellW) >= GC_SCALE_MIN_COLUMNS) &&
        ((VerticalResolution / CellH) >= GC_SCALE_MIN_ROWS))
    {
      break;
    }

    Scale--;
  }

  return Scale;
}

bool
GraphicsConsoleScalePixels (
  const uint32_t  *SrcPixels,
  uint32_t        SrcWidth,
  uint32_t        SrcHeight,
  uint32_t        SrcStridePixels,
  uint32_t        Scale,
  uint32_t        *DstPixels,
  size_t          DstPixelCapacity
  )
{
  uint64_t  DstWidth;
  uint64_t  DstHeight;
  uint64_t  TotalPixels;
  uint32_t  Sy;
  uint32_t  Sx;
  uint32_t  Ry;
  uint32_t  Rx;

  if ((SrcPixels == NULL) || (DstPixels == NULL)) {
    return false;
  }

  if ((SrcWidth == 0u) || (SrcHeight == 0u) ||
      (SrcStridePixels < SrcWidth) ||
      (Scale == 0u) || (Scale > GC_SCALE_MAX_FACTOR))
  {
    return false;
  }

  DstWidth    = (uint64_t)SrcWidth * (uint64_t)Scale;
  DstHeight   = (uint64_t)SrcHeight * (uint64_t)Scale;
  TotalPixels = DstWidth * DstHeight;
  if (TotalPixels > (uint64_t)DstPixelCapacity) {
    return false;
  }

  for (Sy = 0u; Sy < SrcHeight; Sy++) {
    const uint32_t  *SrcRow = SrcPixels + ((size_t)Sy * (size_t)SrcStridePixels);
    uint32_t        *FirstDstRow = DstPixels + ((size_t)Sy * (size_t)Scale * (size_t)DstWidth);

    for (Sx = 0u; Sx < SrcWidth; Sx++) {
      uint32_t  Px = SrcRow[Sx];
      uint32_t  *DstCell = FirstDstRow + ((size_t)Sx * (size_t)Scale);

      for (Rx = 0u; Rx < Scale; Rx++) {
        DstCell[Rx] = Px;
      }
    }

    for (Ry = 1u; Ry < Scale; Ry++) {
      uint32_t  *DupRow = FirstDstRow + ((size_t)Ry * (size_t)DstWidth);
      size_t    Col;

      for (Col = 0u; Col < (size_t)DstWidth; Col++) {
        DupRow[Col] = FirstDstRow[Col];
      }
    }
  }

  return true;
}

bool
GraphicsConsoleXorScaledCursor (
  uint32_t       *BlockPixels,
  uint32_t       Scale,
  const uint8_t  GlyphCol1[GC_SCALE_GLYPH_HEIGHT],
  uint32_t       ForegroundRaw
  )
{
  uint32_t  Row;
  uint32_t  Bit;
  uint32_t  Ry;
  uint32_t  Rx;
  uint32_t  BlockW;

  if ((BlockPixels == NULL) || (GlyphCol1 == NULL) ||
      (Scale == 0u) || (Scale > GC_SCALE_MAX_FACTOR))
  {
    return false;
  }

  BlockW = GC_SCALE_GLYPH_WIDTH * Scale;

  for (Row = 0u; Row < GC_SCALE_GLYPH_HEIGHT; Row++) {
    uint8_t  RowBits = GlyphCol1[Row];
    if (RowBits == 0u) {
      continue;
    }

    for (Bit = 0u; Bit < GC_SCALE_GLYPH_WIDTH; Bit++) {
      uint32_t  Col;

      if ((RowBits & (1u << Bit)) == 0u) {
        continue;
      }

      Col = GC_SCALE_GLYPH_WIDTH - Bit - 1u;
      for (Ry = 0u; Ry < Scale; Ry++) {
        uint32_t  *DstRow = BlockPixels + (((size_t)Row * (size_t)Scale + (size_t)Ry) * (size_t)BlockW);
        for (Rx = 0u; Rx < Scale; Rx++) {
          DstRow[(size_t)Col * (size_t)Scale + (size_t)Rx] ^= ForegroundRaw;
        }
      }
    }
  }

  return true;
}
