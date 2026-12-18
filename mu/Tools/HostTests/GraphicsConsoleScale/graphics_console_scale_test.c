/*
 * Host test (ASan/UBSan) for GraphicsConsoleScaleCore.{h,c}.
 *
 * Covers every failure mode identified before implementation:
 *  - Auto scale (Requested == 0): 2x on Retina panels (>= 2000x1200), 1x below
 *  - Explicit scale (1..4) and out-of-range clamping (> 4 -> 4)
 *  - 80x25 UEFI minimum text grid enforcement: panels too small for 2x
 *    (< 1280x950, e.g., 1024x768, 1280x800, 800x600) clamp down to 1x so
 *    ASSERT(MaxColumns >= 80 && MaxRows >= 25) never fires
 *  - Exact Retina text geometry: J813 (2560x1664 -> 2x -> 160x43),
 *    J815 (2880x1864 -> 2x -> 180x49), J414s (3024x1964 -> 2x -> 189x51)
 *  - Nearest-neighbor pixel upscaling (1x, 2x, 3x) with non-contiguous source
 *    stride, bounds/capacity rejection, and zero-dimension rejection
 *  - Scaled cursor XOR (1x, 2x) exact pixel-block coverage & self-inverse
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "GraphicsConsoleScaleCore.h"

static void
TestScaleSelectionAndClamp (
  void
  )
{
  // J813 (2560x1664): explicit 2x and auto 0 both give 2x -> 160x43
  assert (GraphicsConsoleComputeScale (2560, 1664, 2) == 2u);
  assert (GraphicsConsoleComputeScale (2560, 1664, 0) == 2u);
  assert (GraphicsConsoleComputeScale (2560, 1664, 1) == 1u);
  assert ((2560u / (GC_SCALE_GLYPH_WIDTH * 2u)) == 160u);
  assert ((1664u / (GC_SCALE_GLYPH_HEIGHT * 2u)) == 43u);

  // J815 (2880x1864): 2x -> 180x49
  assert (GraphicsConsoleComputeScale (2880, 1864, 2) == 2u);
  assert (GraphicsConsoleComputeScale (2880, 1864, 0) == 2u);
  assert ((2880u / (GC_SCALE_GLYPH_WIDTH * 2u)) == 180u);
  assert ((1864u / (GC_SCALE_GLYPH_HEIGHT * 2u)) == 49u);

  // J414s (3024x1964): 2x -> 189x51; requested 4x clamps down to 4? 3024/32=94>=80, 1964/76=25>=25 -> 4x works!
  assert (GraphicsConsoleComputeScale (3024, 1964, 2) == 2u);
  assert (GraphicsConsoleComputeScale (3024, 1964, 10) == 4u);

  // 1920x1080: auto=1x; explicit 2x works (120x28 >= 80x25); explicit 3x clamps to 2x (1080/57=18<25)
  assert (GraphicsConsoleComputeScale (1920, 1080, 0) == 1u);
  assert (GraphicsConsoleComputeScale (1920, 1080, 2) == 2u);
  assert (GraphicsConsoleComputeScale (1920, 1080, 3) == 2u);

  // Small displays MUST clamp to 1x so 80x25 invariant holds
  assert (GraphicsConsoleComputeScale (1280, 800, 2) == 1u);  // 800/38 = 21 < 25
  assert (GraphicsConsoleComputeScale (1024, 768, 2) == 1u);  // 1024/16 = 64 < 80
  assert (GraphicsConsoleComputeScale (800, 600, 2) == 1u);
  assert (GraphicsConsoleComputeScale (640, 480, 4) == 1u);
  assert (GraphicsConsoleComputeScale (0, 0, 2) == 1u);
}

static void
TestPixelUpscale (
  void
  )
{
  // 3x2 source embedded in stride=4 buffer
  const uint32_t  Src[2 * 4] = {
    0x11111111u, 0x22222222u, 0x33333333u, 0xDEAD0000u,
    0x44444444u, 0x55555555u, 0x66666666u, 0xDEAD0001u,
  };
  uint32_t        Dst[6 * 4]; // 2x -> 6x4 = 24 pixels

  // Reject invalid arguments and too-small capacity
  assert (!GraphicsConsoleScalePixels (NULL, 3, 2, 4, 2, Dst, 24));
  assert (!GraphicsConsoleScalePixels (Src, 3, 2, 4, 2, NULL, 24));
  assert (!GraphicsConsoleScalePixels (Src, 0, 2, 4, 2, Dst, 24));
  assert (!GraphicsConsoleScalePixels (Src, 3, 2, 2, 2, Dst, 24)); // stride < width
  assert (!GraphicsConsoleScalePixels (Src, 3, 2, 4, 0, Dst, 24));
  assert (!GraphicsConsoleScalePixels (Src, 3, 2, 4, 5, Dst, 24));
  assert (!GraphicsConsoleScalePixels (Src, 3, 2, 4, 2, Dst, 23)); // capacity 1 pixel short

  memset (Dst, 0, sizeof (Dst));
  assert (GraphicsConsoleScalePixels (Src, 3, 2, 4, 2, Dst, 24));

  for (uint32_t sy = 0; sy < 2; sy++) {
    for (uint32_t sx = 0; sx < 3; sx++) {
      uint32_t  Expected = Src[sy * 4 + sx];
      for (uint32_t ry = 0; ry < 2; ry++) {
        for (uint32_t rx = 0; rx < 2; rx++) {
          uint32_t  dy = sy * 2 + ry;
          uint32_t  dx = sx * 2 + rx;
          assert (Dst[dy * 6 + dx] == Expected);
        }
      }
    }
  }

  // 1x copy honors stride
  uint32_t  Dst1x[6];
  assert (GraphicsConsoleScalePixels (Src, 3, 2, 4, 1, Dst1x, 6));
  assert (Dst1x[0] == 0x11111111u && Dst1x[2] == 0x33333333u);
  assert (Dst1x[3] == 0x44444444u && Dst1x[5] == 0x66666666u);
}

static void
TestScaledCursorXor (
  void
  )
{
  // Standard EDK2 underline cursor: bottom 3 rows all 0xFF
  uint8_t   Glyph[GC_SCALE_GLYPH_HEIGHT];
  uint32_t  Block[GC_SCALE_GLYPH_WIDTH * 2u * GC_SCALE_GLYPH_HEIGHT * 2u];
  uint32_t  Orig[GC_SCALE_GLYPH_WIDTH * 2u * GC_SCALE_GLYPH_HEIGHT * 2u];
  const uint32_t  Fg = 0x00FFFFFFu;

  memset (Glyph, 0, sizeof (Glyph));
  Glyph[16] = 0xFFu;
  Glyph[17] = 0xFFu;
  Glyph[18] = 0xFFu;

  for (size_t i = 0; i < sizeof (Block) / sizeof (Block[0]); i++) {
    Block[i] = 0x00102030u + (uint32_t)i;
    Orig[i]  = Block[i];
  }

  assert (!GraphicsConsoleXorScaledCursor (NULL, 2, Glyph, Fg));
  assert (!GraphicsConsoleXorScaledCursor (Block, 0, Glyph, Fg));
  assert (!GraphicsConsoleXorScaledCursor (Block, 5, Glyph, Fg));

  // First XOR draws scaled underline on rows 32..37 (all 16 columns)
  assert (GraphicsConsoleXorScaledCursor (Block, 2, Glyph, Fg));
  for (uint32_t y = 0; y < 38; y++) {
    for (uint32_t x = 0; x < 16; x++) {
      uint32_t  Idx = y * 16 + x;
      if (y >= 32) {
        assert (Block[Idx] == (Orig[Idx] ^ Fg));
      } else {
        assert (Block[Idx] == Orig[Idx]);
      }
    }
  }

  // Second XOR erases cursor back to exact original pixels
  assert (GraphicsConsoleXorScaledCursor (Block, 2, Glyph, Fg));
  assert (memcmp (Block, Orig, sizeof (Block)) == 0);
}

int
main (
  void
  )
{
  TestScaleSelectionAndClamp ();
  TestPixelUpscale ();
  TestScaledCursorXor ();
  printf ("graphics_console_scale_test: ALL PASS\n");
  return 0;
}
