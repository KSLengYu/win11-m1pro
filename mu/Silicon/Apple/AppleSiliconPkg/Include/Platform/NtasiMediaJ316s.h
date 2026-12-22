/** @file
  J316s (MacBook Pro 16-inch, M1 Pro, T6000) media device tables: MCA0 audio.

  Addresses match the T6000 (J316s) hardware contract and exclude shared PMGR
  and GPIO pages claimed by KBL0 and SPI3.

  Copyright (c) Aurora Silicon.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef NTASI_MEDIA_J316S_H_
#define NTASI_MEDIA_J316S_H_

#if (NTASI_ENABLE_AOP_PUBLICATION || NTASI_ENABLE_ISP_PUBLICATION)
#error "NtasiMediaJ316s.h defines MCA0 only; AOP and ISP publication are not yet defined for T6000"
#endif

#if NTASI_ENABLE_MCA_PUBLICATION
STATIC_ASSERT (
  FixedPcdGet32 (PcdAppleSocIdentifier) == 0x6000,
  "media publication carries J316s (T6000) addresses; see Include/Platform/NtasiMediaJ316s.h"
  );

//
// MCA0 -- NTAS0080, speakers (6x TAS2764 on i2c1/i2c3) and headset jack
// (CS42L84 on i2c2). Nine exclusive MMIO windows only: PMGR (0x28E580000),
// pinctrl_ap (0x39B028000), and pinctrl_nub (0x2921F0000) are omitted from
// _CRS to avoid Code 12 conflicts with KBL0 and SPI3. Zero interrupts are
// published, so no CSRT ALI2 changes are required.
//
STATIC CONST NTASI_MEDIA_WINDOW  mNtasiMcaWindows[] = {
  { 0x39B600000ULL, 0x10000ULL },   // 0: mca clusters (mca0..3)
  { 0x39B500000ULL, 0x20000ULL },   // 1: mca-switch / DMA glue
  { 0x39B400000ULL, 0x34000ULL },   // 2: admac-sio
  { 0x28E03C000ULL, 0x14000ULL },   // 3: nco (1068000000 Hz)
  { 0x39B044000ULL, 0x4000ULL  },   // 4: i2c1 (left 3x TAS2764 @ 0x38..0x3A)
  { 0x39B04C000ULL, 0x4000ULL  },   // 5: i2c3 (right 3x TAS2764 @ 0x3B..0x3D)
  { 0x28E038098ULL, 0x18ULL    },   // 6: mca-switch clock mux (6 words)
  { 0x39B048000ULL, 0x4000ULL  },   // 7: i2c2 (CS42L84 jack codec @ 0x4B)
  { 0x39B004000ULL, 0x8000ULL  },   // 8: 2-bank T6000 dart-sio (0x4000 stride, ADMAC SID 2)
};

STATIC CONST NTASI_MEDIA_PROPERTY  mNtasiMcaProperties[] = {
  { "ntasp,mca-soc",                        0x6000     },
  { "ntasp,mca-cluster-count",              4          },
  { "ntasp,mca-speaker-cluster-left",       0          },
  { "ntasp,mca-speaker-cluster-right",      1          },
  { "ntasp,mca-jack-cluster",               2          },
  { "ntasp,nco-ref-hz",                     1068000000 },
  { "ntasp,mca-slot-width",                 32         },
  { "ntasp,mca-bclk-ratio-speakers",        256        },
  { "ntasp,mca-bclk-ratio-jack",            64         },
  { "ntasp,admac-irq-output-index",         1          },
  { "ntasp,speaker-amp-count",              6          },
  { "ntasp,speaker-sdz-gpio",               178        },
  { "ntasp,jack-reset-nub-gpio",            4          },
  { "ntasp,speaker-safe-dvc-floor",         40         },
  { "ntasp,speaker-resting-dvc",            200        },
  { "ntasp,speaker-amp-gain-ceiling",       15         },
  { "ntasp,preboot-handoff-required",       0          },
  { "ntasp,clk-mux-window-published",       1          },
  { "ntasp,clk-mux-register-count",         6          },
  { "ntasp,mca-interrupts-published",       0          },
  { "ntasp,mca-csrt-ali2-required",         0          },
  { "ntasp,mca-capture-windows-published",  1          },
  { "ntasp,mca-clusters-instantiated",      3          },
  { "ntasp,adt-speaker-cluster",            0          },
  { "ntasp,adt-loopback-cluster",           1          },
  { "ntasp,admac-channel-jack-capture",     11         },
  { "ntasp,admac-channel-speaker-play",     0          },
  { "ntasp,pmgr-window-offset",             0          },
  //
  // Phase 1 DRY_RUN only: AllowSpeakerRender defaults to 0 in AppleMcaAudio.inx,
  // NTASI_MCA_RENDER_PHASE == NTASI_MCA_RENDER_PHASE_DRY_RUN, and
  // NTASI_SPKSAFE_OUTPUT_AUTHORISED == 0, so no audible speaker output is possible.
  //
  { "ntasp,mca-allow-render",               1          },
};

#endif // NTASI_ENABLE_MCA_PUBLICATION

#endif // NTASI_MEDIA_J316S_H_
