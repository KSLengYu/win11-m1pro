/** @file
  J514s (MacBook Pro 14-inch, M3 Pro, T6030) media device tables: MCA0 audio.

  Addresses and IRQs verified against the J514s ADT and DeviceTree/t6030.dtsi.

  Copyright (c) Aurora Silicon.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef NTASI_MEDIA_J514S_H_
#define NTASI_MEDIA_J514S_H_

#if (NTASI_ENABLE_AOP_PUBLICATION || NTASI_ENABLE_ISP_PUBLICATION)
#error "NtasiMediaJ514s.h defines MCA0 only; AOP and ISP publication are not yet defined for T6030"
#endif

#if NTASI_ENABLE_MCA_PUBLICATION
STATIC_ASSERT (
  FixedPcdGet32 (PcdAppleSocIdentifier) == 0x6030,
  "media publication carries J514s (T6030) addresses; see Include/Platform/NtasiMediaJ514s.h"
  );
#endif

#if NTASI_ENABLE_MCA_PUBLICATION
//
// MCA0 -- NTAS0080, speakers (6x TAS2764 on i2c1/i2c3) and headset jack
// (CS42L84 on i2c2). All 12 windows (NTASI_MCA_RES_CAPTURE_SET) published so
// Phase 1 DRY_RUN can arm SIO DART (SID 2) + ADMAC I/V sense capture.
//
// PMGR_EAST is sliced to [0x3507001F8, 0x35070039F] (length 0x1A8), covering
// I2C1 (+0x1F8) through MCA3 (+0x398) without overlapping KBL0 (ps_sio @
// +0x1B8, ps_fpwm0 @ +0x1D8), ISP0 (ps_isp_sys @ +0x3C8), or PMGR_ATC_COMMON
// (@ +0x4E0).  ps_sio is already permanently active via KBL0/UART/iBoot.
//
STATIC CONST NTASI_MEDIA_WINDOW  mNtasiMcaWindows[] = {
  { 0x28B400000ULL, 0x10000ULL },   // 0: mca clusters (mca0..3)
  { 0x28B300000ULL, 0x20000ULL },   // 1: mca-switch / DMA glue
  { 0x28B200000ULL, 0x34000ULL },   // 2: admac-sio
  { 0x350044000ULL, 0x14000ULL },   // 3: nco
  { 0x3507001F8ULL, 0x1A8ULL   },   // 4: pmgr PS slice (disjoint from KBL0 + ISP0 + ATC)
  { 0x289014000ULL, 0x4000ULL  },   // 5: i2c1 (left 3x TAS2764 @ 0x38..0x3A)
  { 0x28901C000ULL, 0x4000ULL  },   // 6: i2c3 (right 3x TAS2764 @ 0x3B..0x3D)
  { 0x347100000ULL, 0x4000ULL  },   // 7: pinctrl_ap (gpio0; speaker SDZ = pin 171)
  { 0x3500400C0ULL, 0x10ULL    },   // 8: mca-switch clock mux
  { 0x289018000ULL, 0x4000ULL  },   // 9: i2c2 (CS42L84 jack codec @ 0x4B)
  { 0x3641F0000ULL, 0x4000ULL  },   // 10: pinctrl_nub (nub-gpio; jack reset = pin 21)
  { 0x289004000ULL, 0x4000ULL  },   // 11: dart-sio (T8110, ADMAC SID 2)
};

//
// T6030 AIC lines are all below 1019 and identity-map without CSRT ALI2:
//   888 (0x378) admac-sio   881 (0x371) mca0   883 (0x373) mca2
//   891 (0x37b) i2c2        901 (0x385) dart-sio
//
STATIC CONST UINT32  mNtasiMcaInterrupts[] = { 888, 881, 883, 891, 901 };

STATIC CONST NTASI_MEDIA_PROPERTY  mNtasiMcaProperties[] = {
  { "ntasp,mca-cluster-count",              4          },
  { "ntasp,mca-speaker-cluster-left",       0          },
  { "ntasp,mca-speaker-cluster-right",      1          },
  { "ntasp,mca-jack-cluster",               2          },
  { "ntasp,nco-ref-hz",                     900000000  },
  { "ntasp,mca-slot-width",                 32         },
  { "ntasp,mca-bclk-ratio-speakers",        256        },
  { "ntasp,mca-bclk-ratio-jack",            64         },
  { "ntasp,admac-irq-output-index",         1          },
  { "ntasp,speaker-amp-count",              6          },
  { "ntasp,speaker-sdz-gpio",               171        },
  { "ntasp,speaker-irq-gpio",               195        },
  { "ntasp,jack-irq-gpio",                  196        },
  { "ntasp,jack-reset-nub-gpio",            21         },
  { "ntasp,speaker-safe-dvc-floor",         40         },
  { "ntasp,speaker-resting-dvc",            200        },
  { "ntasp,speaker-amp-gain-ceiling",       15         },
  { "ntasp,preboot-handoff-required",       0          },
  { "ntasp,clk-mux-window-published",       1          },
  { "ntasp,clk-mux-register-count",         4          },
  { "ntasp,mca-interrupts-published",       5          },
  { "ntasp,mca-csrt-ali2-required",         0          },
  { "ntasp,mca-capture-windows-published",  1          },
  { "ntasp,mca-clusters-instantiated",      3          },
  { "ntasp,adt-speaker-cluster",            0          },
  { "ntasp,adt-loopback-cluster",           1          },
  { "ntasp,admac-channel-jack-capture",     11         },
  { "ntasp,admac-channel-speaker-play",     0          },
  { "ntasp,pmgr-window-offset",             0x1F8      },
  //
  // Phase 1 DRY_RUN opt-in: lets AppleMcaAudio publish the speaker endpoint,
  // arm I/V sense + thermal supervisor, and stream into TX SERDES while
  // PORT_ENABLES_TX_DATA stays 0 and amps stay muted (NTASI_MCA_RENDER_PHASE
  // == DRY_RUN and NTASI_SPKSAFE_OUTPUT_AUTHORISED == 0).
  //
  { "ntasp,mca-allow-render",               1          },
};

#endif // NTASI_ENABLE_MCA_PUBLICATION

#endif // NTASI_MEDIA_J514S_H_
