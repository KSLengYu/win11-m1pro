/** @file
  Aurora CSM - Post-Boot Audio & USB Peripherals:
    1. Intel ICH6 High Definition Audio (PCI 00:04.0, 8086:2668) + ALC269 Codec
    2. Legacy Sound Blaster 16 (ISA 0x220-0x22F, IRQ 5) + AdLib OPL2/3 (0x388-0x38B)
    3. QEMU-compatible xHCI USB 3.0 Host Controller (PCI 00:05.0, 1B36:000D)
       with USB HID Absolute Tablet (Port 1) + USB HID Boot Keyboard (Port 2)
    4. Intel PIIX3 UHCI USB 1.1 Host Controller (PCI 00:01.2, 8086:7020)

  Freestanding dual-compiled module (UEFI CLANGPDB & AURORA_CSM_HOST).
  Zero libc dependencies when !AURORA_CSM_HOST; fixed-size embeddable structs.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef AURORA_CSM_AUDIO_USB_H_
#define AURORA_CSM_AUDIO_USB_H_

#include "AuroraCsmTypes.h"

// ---------------------------------------------------------------------------
// PCI / MMIO / PIO / IRQ Constants
// ---------------------------------------------------------------------------

// Intel ICH6 HDA (PCI 00:04.0)
#define CSM_PCI_DEV_HDA            0x04u
#define CSM_PCI_FN_HDA             0x00u
#define CSM_PCI_VEN_INTEL_AU       0x8086u
#define CSM_PCI_DID_ICH6_HDA       0x2668u
#define CSM_GPA_HDA_MMIO_BASE      0xFEBA0000ULL  // 16 KiB MMIO BAR0 (0xFEBA0000..0xFEBA3FFF)
#define CSM_GPA_HDA_MMIO_SIZE      0x00004000ULL
#define CSM_IRQ_HDA                10u            // INTA# -> LNKC / GSI 10

// Legacy Sound Blaster 16 + AdLib OPL2/3
#define CSM_PIO_SB16_BASE          0x0220u        // 0x220..0x22F
#define CSM_PIO_SB16_SIZE          0x0010u
#define CSM_PIO_OPL_BASE           0x0388u        // 0x388..0x38B
#define CSM_PIO_OPL_SIZE           0x0004u
#define CSM_IRQ_SB16               5u

// xHCI USB 3.0 Host Controller (PCI 00:05.0, QEMU xHCI 1B36:000D)
#define CSM_PCI_DEV_XHCI           0x05u
#define CSM_PCI_FN_XHCI            0x00u
#define CSM_PCI_VEN_QEMU_XHCI      0x1B36u
#define CSM_PCI_DID_QEMU_XHCI      0x000Du
#define CSM_GPA_XHCI_MMIO_BASE     0xFEBA4000ULL  // 16 KiB MMIO BAR0 (0xFEBA4000..0xFEBA7FFF)
#define CSM_GPA_XHCI_MMIO_SIZE     0x00004000ULL
#define CSM_IRQ_XHCI               11u            // INTA# -> LNKD / GSI 11

// Intel PIIX3 UHCI USB 1.1 Host Controller (PCI 00:01.2)
#define CSM_PCI_DEV_UHCI           0x01u
#define CSM_PCI_FN_UHCI            0x02u
#define CSM_PCI_DID_PIIX3_UHCI     0x7020u
#define CSM_PIO_UHCI_BASE          0xC040u        // 32B I/O BAR4 (0xC040..0xC05F)
#define CSM_PIO_UHCI_SIZE          0x0020u
#define CSM_IRQ_UHCI               11u            // INTD# -> LNKD / GSI 11

// ---------------------------------------------------------------------------
// Bus DMA/IRQ & Optional Host Audio Output Callbacks
// ---------------------------------------------------------------------------
typedef struct {
  void     *Ctx;
  CSM_BOOL (*DmaRead)(void *Ctx, CSM_U64 PhysAddr, CSM_U32 Size, void *Out);
  CSM_BOOL (*DmaWrite)(void *Ctx, CSM_U64 PhysAddr, CSM_U32 Size, const void *In);
  void     (*SetIrq)(void *Ctx, CSM_U8 Irq, CSM_BOOL Level);
} CSM_AU_BUS_OPS;

typedef struct {
  void *Ctx;
  void (*AudioOutPcm)(void *Ctx, const CSM_S16 *Samples, CSM_U32 FrameCount,
                      CSM_U32 SampleRateHz, CSM_U32 Channels);
} CSM_AUDIO_HOST_OPS;

// ---------------------------------------------------------------------------
// 1. Intel ICH6 High Definition Audio State (Fixed-Size, Embeddable)
// ---------------------------------------------------------------------------
#define CSM_HDA_NUM_ISS        4u
#define CSM_HDA_NUM_OSS        4u
#define CSM_HDA_NUM_STREAMS    (CSM_HDA_NUM_ISS + CSM_HDA_NUM_OSS)  // 8 streams (0..3 ISS, 4..7 OSS)

typedef struct {
  CSM_U32  Ctl;        // 24-bit SDnCTL (bit0=SRST, bit1=RUN, bit2=IOCE, bit3=FEIE, bit4=DEIE, [23:20]=STRM)
  CSM_U8   Sts;        // 8-bit SDnSTS (bit2=BCIS, bit3=FIFOE, bit4=DESE, bit5=FIFORDY)
  CSM_U32  Lpib;       // Link Position in Buffer
  CSM_U32  Cbl;        // Cyclic Buffer Length
  CSM_U16  Lvi;        // Last Valid Index (0..255)
  CSM_U16  Fmt;        // Stream Format
  CSM_U32  Bdpl;       // BDL Pointer Lower
  CSM_U32  Bdpu;       // BDL Pointer Upper
  // Internal DMA progress across BDL entries
  CSM_U32  BdlIdx;
  CSM_U32  BdlOff;
  CSM_U64  FracNs;
} CSM_HDA_STREAM;

typedef struct {
  CSM_U8          Irq;
  CSM_BOOL        IrqAsserted;

  // Global registers
  CSM_U32         Gctl;
  CSM_U16         WakeEn;
  CSM_U16         StateSts;
  CSM_U16         Gsts;
  CSM_U32         IntCtl;
  CSM_U32         WalClk;
  CSM_U32         Ssync;
  CSM_U32         DplBase;
  CSM_U32         DpuBase;
  CSM_U64         WalClkFracNs;

  // CORB (Command Output Ring Buffer)
  CSM_U32         CorbLBase;
  CSM_U32         CorbUBase;
  CSM_U16         CorbWp;
  CSM_U16         CorbRp;
  CSM_U8          CorbCtl;
  CSM_U8          CorbSts;
  CSM_U8          CorbSize;

  // RIRB (Response Input Ring Buffer)
  CSM_U32         RirbLBase;
  CSM_U32         RirbUBase;
  CSM_U16         RirbWp;
  CSM_U16         RintCnt;
  CSM_U8          RirbCtl;
  CSM_U8          RirbSts;
  CSM_U8          RirbSize;
  CSM_U32         RirbRespSinceIrq;

  // Immediate Command Interface
  CSM_U32         Icw;
  CSM_U32         Irr;
  CSM_U16         Ics;

  // Stream Descriptors (0..3 = Input, 4..7 = Output)
  CSM_HDA_STREAM  Streams[CSM_HDA_NUM_STREAMS];

  // Codec 0 (Realtek ALC269-compatible widget graph: Node 0=Root, 1=AFG, 2=DAC, 3=Line-Out Pin)
  CSM_U32         CodecPowerState[4];
  CSM_U16         CodecDacFmt;
  CSM_U8          CodecDacStreamChan;
  CSM_U8          CodecDacAmpGain[2];    // Left/Right amp gain + mute bit 7
  CSM_U8          CodecPinCtrl;          // Default 0x40 (OUT_EN)
  CSM_U8          CodecPinUnsol;
  CSM_U32         CodecPinConfigDefault; // Default 0x01014010 (Rear Line-Out Green)
  CSM_U32         CodecSubsysId;         // Default 0x1AF41100
  CSM_U64         TotalPcmFramesOut;
} CSM_HDA_STATE;

// ---------------------------------------------------------------------------
// 2. Legacy Sound Blaster 16 (ISA 0x220..0x22F, IRQ 5) + AdLib OPL2/3 (0x388..0x38B)
// ---------------------------------------------------------------------------
#define CSM_SB16_FIFO_SIZE     16u

typedef struct {
  CSM_U8   Irq;
  CSM_BOOL IrqAsserted;

  // DSP state
  CSM_U8   ResetState;
  CSM_BOOL SpeakerOn;
  CSM_U8   TestReg;
  CSM_U8   CurCmd;
  CSM_U8   CmdArgsExpected;
  CSM_U8   CmdArgsGot;
  CSM_U8   CmdArgs[4];
  CSM_U32  SampleRateHz;
  CSM_U16  DmaBlockSize;
  CSM_BOOL DmaActive;
  CSM_BOOL Dma16Bit;
  CSM_BOOL DmaAutoInit;
  CSM_BOOL DmaPaused;
  CSM_U32  DmaRemainingBytes;
  CSM_U64  DmaFracNs;

  // DSP read FIFO (0x22A / 0x22E)
  CSM_U8   ReadFifo[CSM_SB16_FIFO_SIZE];
  CSM_U32  ReadHead;
  CSM_U32  ReadTail;
  CSM_U32  ReadCount;
  CSM_U8   LastReadByte;

  // Mixer (0x224 / 0x225)
  CSM_U8   MixerAddr;
  CSM_U8   Mixer[256];

  // AdLib OPL2/3 FM Synth (0x388..0x38B and SB16 0x220..0x223 / 0x228..0x229)
  CSM_U8   OplRegSel;
  CSM_U8   OplRegs[256];
  CSM_U8   OplStatus;
  CSM_U8   OplTimer1Reload;
  CSM_U8   OplTimer2Reload;
  CSM_U8   OplTimerCtrl;
  CSM_U32  OplTimer1Ticks;
  CSM_U32  OplTimer2Ticks;
} CSM_SB16_STATE;

// ---------------------------------------------------------------------------
// 3. xHCI USB 3.0 Host Controller (PCI 00:05.0, 1B36:000D) + HID Tablet & Kbd
// ---------------------------------------------------------------------------
#define CSM_XHCI_MAX_SLOTS     16u
#define CSM_XHCI_NUM_PORTS     4u
#define CSM_XHCI_MAX_EPS       32u   // DCI 0..31 (1=EP0, 3=EP1 IN, etc.)
#define CSM_XHCI_HID_QSIZE     16u

typedef struct {
  CSM_BOOL Enabled;
  CSM_U8   State;        // 0=Disabled, 1=Running, 2=Halted, 3=Stopped
  CSM_U64  DeqPtr;       // TR Dequeue Pointer (64-bit guest phys)
  CSM_U8   Cycle;        // Consumer Cycle State (0 or 1)
  CSM_U16  MaxPacket;
} CSM_XHCI_EP;

typedef struct {
  CSM_BOOL     Enabled;
  CSM_U8       SlotState;     // 0=Disabled, 1=Default, 2=Addressed, 3=Configured
  CSM_U8       RootPort;      // 1-based root hub port (1=Tablet, 2=Keyboard)
  CSM_U8       UsbAddr;
  CSM_U8       Configuration;
  CSM_U8       HidProtocol;   // 0=Boot, 1=Report
  CSM_U8       HidIdle;
  CSM_U64      OutDevCtxGpa;  // Output Device Context GPA from DCBAAP[SlotId]
  CSM_XHCI_EP  Ep[CSM_XHCI_MAX_EPS];

  // EP0 Control transfer staging buffer
  CSM_U8       SetupPkt[8];
  CSM_BOOL     SetupValid;
  CSM_U8       CtrlBuf[256];
  CSM_U32      CtrlLen;
  CSM_U32      CtrlPos;
} CSM_XHCI_SLOT;

typedef struct {
  CSM_U32  PortSc;
  CSM_U32  PortPmsc;
  CSM_U32  PortLi;
  CSM_U32  PortHlpmc;
  CSM_U8   DevKind;      // 0=None, 1=USB HID Absolute Tablet, 2=USB HID Boot Keyboard
} CSM_XHCI_PORT;

typedef struct {
  CSM_U8         Irq;
  CSM_BOOL       IrqAsserted;

  // Operational registers
  CSM_U32        UsbCmd;
  CSM_U32        UsbSts;
  CSM_U32        DnCtrl;
  CSM_U64        Crcr;
  CSM_U64        CmdRingPtr;
  CSM_U8         CmdRingCycle;
  CSM_BOOL       CmdRingRunning;
  CSM_U64        Dcbaap;
  CSM_U32        Config;

  // Runtime & Interrupter 0 registers
  CSM_U32        MfIndex;
  CSM_U64        MfFracNs;
  CSM_U32        Iman;
  CSM_U32        Imod;
  CSM_U32        ErstSz;
  CSM_U64        ErstBa;
  CSM_U64        Erdp;
  CSM_U64        EvtSegBase;
  CSM_U32        EvtSegSize;
  CSM_U32        EvtRingIdx;
  CSM_U8         EvtRingCycle;

  // Root hub ports (0=Port1 Tablet, 1=Port2 Keyboard, 2..3=USB 3.0 empty)
  CSM_XHCI_PORT  Ports[CSM_XHCI_NUM_PORTS];

  // Device slots (1..CSM_XHCI_MAX_SLOTS; slot 0 unused)
  CSM_XHCI_SLOT  Slots[CSM_XHCI_MAX_SLOTS + 1u];

  // Queued USB HID Absolute Tablet reports (6 bytes: Buttons, Xlo, Xhi, Ylo, Yhi, Wheel)
  CSM_U8         TabletQ[CSM_XHCI_HID_QSIZE][6];
  CSM_U32        TabletQHead;
  CSM_U32        TabletQTail;
  CSM_U32        TabletQCount;
  CSM_U8         LastTabletReport[6];

  // Queued USB HID Boot Keyboard reports (8 bytes: Modifiers, 0, K0..K5)
  CSM_U8         KbdQ[CSM_XHCI_HID_QSIZE][8];
  CSM_U32        KbdQHead;
  CSM_U32        KbdQTail;
  CSM_U32        KbdQCount;
  CSM_U8         LastKbdReport[8];
} CSM_XHCI_STATE;

// ---------------------------------------------------------------------------
// 4. Intel PIIX3 UHCI USB 1.1 Host Controller (PCI 00:01.2, 8086:7020)
// ---------------------------------------------------------------------------
typedef struct {
  CSM_U8   Irq;
  CSM_BOOL IrqAsserted;
  CSM_U16  UsbCmd;
  CSM_U16  UsbSts;
  CSM_U16  UsbIntr;
  CSM_U16  FrNum;
  CSM_U32  FrBaseAdd;
  CSM_U8   SofMod;
  CSM_U16  PortSc[2];
  CSM_U64  FrFracNs;
} CSM_UHCI_STATE;

// ---------------------------------------------------------------------------
// Public API: Intel ICH6 HDA
// ---------------------------------------------------------------------------
void     CsmHdaInit(CSM_HDA_STATE *S, CSM_U8 Irq);
void     CsmHdaReset(CSM_HDA_STATE *S, const CSM_AU_BUS_OPS *Bus);
CSM_U32  CsmHdaMmioRead(CSM_HDA_STATE *S, const CSM_AU_BUS_OPS *Bus, CSM_U32 Off, CSM_U32 Size);
void     CsmHdaMmioWrite(CSM_HDA_STATE *S, const CSM_AU_BUS_OPS *Bus, CSM_U32 Off, CSM_U32 Size, CSM_U32 Val);
void     CsmHdaTick(CSM_HDA_STATE *S, const CSM_AU_BUS_OPS *Bus,
                    const CSM_AUDIO_HOST_OPS *Audio, CSM_U64 DeltaNs);

// ---------------------------------------------------------------------------
// Public API: Legacy Sound Blaster 16 + AdLib OPL2/3
// ---------------------------------------------------------------------------
void     CsmSb16Init(CSM_SB16_STATE *S, CSM_U8 Irq);
CSM_U8   CsmSb16IoRead(CSM_SB16_STATE *S, const CSM_AU_BUS_OPS *Bus, CSM_U16 Port);
void     CsmSb16IoWrite(CSM_SB16_STATE *S, const CSM_AU_BUS_OPS *Bus, CSM_U16 Port, CSM_U8 Val);
void     CsmSb16Tick(CSM_SB16_STATE *S, const CSM_AU_BUS_OPS *Bus, CSM_U64 DeltaNs);

// ---------------------------------------------------------------------------
// Public API: xHCI USB 3.0 Host Controller + USB HID Tablet & Keyboard
// ---------------------------------------------------------------------------
void     CsmXhciInit(CSM_XHCI_STATE *S, CSM_U8 Irq);
void     CsmXhciReset(CSM_XHCI_STATE *S, const CSM_AU_BUS_OPS *Bus);
CSM_U64  CsmXhciMmioRead(CSM_XHCI_STATE *S, const CSM_AU_BUS_OPS *Bus, CSM_U32 Off, CSM_U32 Size);
void     CsmXhciMmioWrite(CSM_XHCI_STATE *S, const CSM_AU_BUS_OPS *Bus, CSM_U32 Off, CSM_U32 Size, CSM_U64 Val);
void     CsmXhciTick(CSM_XHCI_STATE *S, const CSM_AU_BUS_OPS *Bus, CSM_U64 DeltaNs);

// Live HID input feeders (deliver immediately if EP1 IN TRB is queued, else buffer)
void     CsmXhciFeedTablet(CSM_XHCI_STATE *S, const CSM_AU_BUS_OPS *Bus,
                           CSM_U16 AbsX, CSM_U16 AbsY, CSM_U8 Buttons, CSM_S8 Wheel);
void     CsmXhciFeedKeyboard(CSM_XHCI_STATE *S, const CSM_AU_BUS_OPS *Bus,
                             CSM_U8 Modifiers, const CSM_U8 Keys[6]);

// ---------------------------------------------------------------------------
// Public API: Intel PIIX3 UHCI USB 1.1 Host Controller
// ---------------------------------------------------------------------------
void     CsmUhciInit(CSM_UHCI_STATE *S, CSM_U8 Irq);
CSM_U32  CsmUhciIoRead(CSM_UHCI_STATE *S, CSM_U16 Off, CSM_U32 Size);
void     CsmUhciIoWrite(CSM_UHCI_STATE *S, const CSM_AU_BUS_OPS *Bus, CSM_U16 Off, CSM_U32 Size, CSM_U32 Val);
void     CsmUhciTick(CSM_UHCI_STATE *S, const CSM_AU_BUS_OPS *Bus, CSM_U64 DeltaNs);

#endif  // AURORA_CSM_AUDIO_USB_H_
