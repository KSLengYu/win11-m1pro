/** @file
  Aurora CSM - Post-Boot Audio & USB Peripherals:
    1. Intel ICH6 High Definition Audio (PCI 00:04.0, 8086:2668) + ALC269 Codec
    2. Legacy Sound Blaster 16 (ISA 0x220-0x22F, IRQ 5) + AdLib OPL2/3 (0x388-0x38B)
    3. QEMU-compatible xHCI USB 3.0 Host Controller (PCI 00:05.0, 1B36:000D)
       with USB HID Absolute Tablet (Port 1) + USB HID Boot Keyboard (Port 2)
    4. Intel PIIX3 UHCI USB 1.1 Host Controller (PCI 00:01.2, 8086:7020)

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AuroraCsmAudioUsb.h"

// ===========================================================================
// 1. Intel ICH6 High Definition Audio (PCI 00:04.0, 8086:2668) + ALC269 Codec
// ===========================================================================

#define HDA_GCAP_VAL        0x4401u  // 4 ISS, 4 OSS, 0 BSS, 64-bit OK
#define HDA_VMIN_VAL        0x00u
#define HDA_VMAJ_VAL        0x01u
#define HDA_OUTPAY_VAL      0x003Cu
#define HDA_INPAY_VAL       0x001Du

// GCTL bits
#define HDA_GCTL_CRST       (1u << 0)
#define HDA_GCTL_FCNTRL     (1u << 1)
#define HDA_GCTL_UNSOL      (1u << 8)

// INTCTL / INTSTS bits
#define HDA_INT_GIS         (1u << 31)
#define HDA_INT_CIS         (1u << 30)

// Stream Descriptor CTL / STS bits
#define HDA_SD_CTL_SRST     (1u << 0)
#define HDA_SD_CTL_RUN      (1u << 1)
#define HDA_SD_CTL_IOCE     (1u << 2)
#define HDA_SD_CTL_FEIE     (1u << 3)
#define HDA_SD_CTL_DEIE     (1u << 4)
#define HDA_SD_STS_BCIS     (1u << 2)
#define HDA_SD_STS_FIFOE    (1u << 3)
#define HDA_SD_STS_DESE     (1u << 4)
#define HDA_SD_STS_FIFORDY  (1u << 5)

static CSM_U32
HdaComputeIntSts (
  const CSM_HDA_STATE  *S
  )
{
  CSM_U32  Sts = 0;
  CSM_U32  I;

  for (I = 0; I < CSM_HDA_NUM_STREAMS; I++) {
    CSM_U8  En  = (CSM_U8)(S->Streams[I].Ctl & 0x1Cu);
    CSM_U8  Flg = (CSM_U8)(S->Streams[I].Sts & 0x1Cu);
    if ((En & Flg) != 0) {
      Sts |= (1u << I);
    }
  }
  if ((S->RirbSts & 0x05u) != 0 || ((S->StateSts & S->WakeEn) != 0)) {
    Sts |= HDA_INT_CIS;
  }
  if (Sts != 0) {
    Sts |= HDA_INT_GIS;
  }
  return Sts;
}

static void
HdaUpdateIrq (
  CSM_HDA_STATE         *S,
  const CSM_AU_BUS_OPS  *Bus
  )
{
  CSM_U32   IntSts = HdaComputeIntSts (S);
  CSM_BOOL  Want   = CSM_FALSE;

  if ((S->IntCtl & HDA_INT_GIS) != 0) {
    if (((S->IntCtl & HDA_INT_CIS) != 0 && (IntSts & HDA_INT_CIS) != 0) ||
        (((S->IntCtl & 0xFFu) & (IntSts & 0xFFu)) != 0))
    {
      Want = CSM_TRUE;
    }
  }
  if (Bus && Bus->SetIrq) {
    if (Want != S->IrqAsserted || Want) {
      S->IrqAsserted = Want;
      Bus->SetIrq (Bus->Ctx, S->Irq, Want);
    }
  } else {
    S->IrqAsserted = Want;
  }
}

static void
HdaCodecReset (
  CSM_HDA_STATE  *S
  )
{
  S->CodecPowerState[0]    = 0x00u;
  S->CodecPowerState[1]    = 0x00u;  // D0
  S->CodecPowerState[2]    = 0x00u;  // D0
  S->CodecPowerState[3]    = 0x00u;  // D0
  S->CodecDacFmt           = 0x0011u;  // 48 kHz, 16-bit, stereo
  S->CodecDacStreamChan    = 0x00u;
  S->CodecDacAmpGain[0]    = 0x40u;  // 0 dB unmuted
  S->CodecDacAmpGain[1]    = 0x40u;
  S->CodecPinCtrl          = 0x40u;  // OUT_EN
  S->CodecPinUnsol         = 0x00u;
  S->CodecPinConfigDefault = 0x01014010u;  // Rear Line-Out Green 1/8" Jack
  S->CodecSubsysId         = 0x1AF41100u;
}

static CSM_BOOL
HdaCodecExecVerb (
  CSM_HDA_STATE  *S,
  CSM_U32        Verb,
  CSM_U32        *RespOut
  )
{
  CSM_U32  Cad = (Verb >> 28) & 0x0Fu;
  CSM_U32  Nid = (Verb >> 20) & 0x7Fu;
  CSM_U32  Cmd;
  CSM_U32  Param;
  CSM_U32  Resp = 0;

  if (Cad != 0u) {
    return CSM_FALSE;  // Only Codec 0 is present
  }

  if ((Verb & 0x00070000u) == 0x00070000u) {
    // 12-bit verb (0x7xx Set / 0xFxx Get) + 8-bit payload per HDA 1.0a Sec 7.3.3
    Cmd   = (Verb >> 8) & 0xFFFu;
    Param = Verb & 0xFFu;
  } else {
    // 4-bit verb (0x2/0x3/0xA/0xB) + 16-bit payload
    Cmd   = (Verb >> 16) & 0x0Fu;
    Param = Verb & 0xFFFFu;
  }

  switch (Cmd) {
    case 0xF00u:  // GET_PARAMETER
      if (Nid == 0u) {
        switch (Param) {
          case 0x00u: Resp = 0x10EC0269u; break;  // Realtek ALC269 Vendor/Device ID
          case 0x02u: Resp = 0x00100100u; break;  // Revision ID
          case 0x04u: Resp = 0x00010001u; break;  // Subnodes: start=1, count=1 (AFG)
          default:    Resp = 0;           break;
        }
      } else if (Nid == 1u) {
        // Node 1: Audio Function Group
        switch (Param) {
          case 0x04u: Resp = 0x00020002u; break;  // Subnodes: start=2, count=2 (DAC + Pin)
          case 0x05u: Resp = 0x00000001u; break;  // Function Group Type = Audio (0x01)
          case 0x08u: Resp = 0x00010001u; break;  // AFG Caps (Output Delay 1)
          case 0x0Au: Resp = 0x000E07E0u; break;  // Supported PCM sizes (16/20/24) & rates (44.1/48/96/192)
          case 0x0Bu: Resp = 0x00000001u; break;  // Supported Stream Formats: PCM
          case 0x0Du: Resp = 0x00000000u; break;  // Input Amp Caps
          case 0x0Fu: Resp = 0x00000009u; break;  // Supported Power States (D0 | D3)
          case 0x11u: Resp = 0x00000000u; break;  // GPIO count = 0
          case 0x12u: Resp = 0x80034040u; break;  // Default Output Amp Caps
          default:    Resp = 0;           break;
        }
      } else if (Nid == 2u) {
        // Node 2: Audio Output DAC
        switch (Param) {
          case 0x09u: Resp = 0x00000405u; break;  // Audio Widget Caps: AudioOut, FormatOvr, OutAmp, Stereo
          case 0x0Au: Resp = 0x000E07E0u; break;  // Supported PCM
          case 0x0Bu: Resp = 0x00000001u; break;  // PCM Stream
          case 0x0Fu: Resp = 0x00000009u; break;  // D0 | D3
          case 0x12u: Resp = 0x80034040u; break;  // Output Amp Caps (Mute + 64 steps)
          default:    Resp = 0;           break;
        }
      } else if (Nid == 3u) {
        // Node 3: Line-Out Pin Complex
        switch (Param) {
          case 0x09u: Resp = 0x00400181u; break;  // Pin Complex, ConnList, UnsolCapable, Stereo
          case 0x0Cu: Resp = 0x00000014u; break;  // Pin Caps: Output (bit4) | Presence Detect (bit2)
          case 0x0Eu: Resp = 0x00000001u; break;  // Connection List Length = 1
          case 0x0Fu: Resp = 0x00000009u; break;  // D0 | D3
          case 0x12u: Resp = 0x80000000u; break;  // Mute capable
          default:    Resp = 0;           break;
        }
      }
      break;

    case 0xF01u:  // GET_CONNECT_SEL
      Resp = 0u;
      break;

    case 0xF02u:  // GET_CONNECT_LIST
      if (Nid == 3u && Param == 0u) {
        Resp = 0x00000002u;  // Connected to Node 2 (Audio Output DAC)
      }
      break;

    case 0xF05u:  // GET_POWER_STATE
      if (Nid < 4u) {
        CSM_U32  Ps = S->CodecPowerState[Nid] & 0x0Fu;
        Resp = (Ps << 4) | Ps;  // PS-Act == PS-Set
      }
      break;
    case 0x705u:  // SET_POWER_STATE
      if (Nid < 4u) {
        S->CodecPowerState[Nid] = Param & 0x0Fu;
      }
      break;

    case 0xF06u:  // GET_CHANNEL_STREAMID
      Resp = (Nid == 2u) ? S->CodecDacStreamChan : 0u;
      break;
    case 0x706u:  // SET_CHANNEL_STREAMID
      if (Nid == 2u) {
        S->CodecDacStreamChan = (CSM_U8)Param;
      }
      break;

    case 0xF07u:  // GET_PIN_WIDGET_CONTROL
      Resp = (Nid == 3u) ? S->CodecPinCtrl : 0u;
      break;
    case 0x707u:  // SET_PIN_WIDGET_CONTROL
      if (Nid == 3u) {
        S->CodecPinCtrl = (CSM_U8)Param;
      }
      break;

    case 0xF08u:  // GET_UNSOLICITED_ENABLE
      Resp = (Nid == 3u) ? S->CodecPinUnsol : 0u;
      break;
    case 0x708u:  // SET_UNSOLICITED_ENABLE
      if (Nid == 3u) {
        S->CodecPinUnsol = (CSM_U8)Param;
      }
      break;

    case 0xF09u:  // GET_PIN_SENSE
      Resp = (Nid == 3u) ? 0x80000000u : 0u;  // Bit 31: Jack plugged in!
      break;

    case 0xF1Cu:  // GET_CONFIG_DEFAULT
      Resp = (Nid == 3u) ? S->CodecPinConfigDefault : 0u;
      break;
    case 0x71Cu:
      if (Nid == 3u) { S->CodecPinConfigDefault = (S->CodecPinConfigDefault & 0xFFFFFF00u) | (Param & 0xFFu); }
      break;
    case 0x71Du:
      if (Nid == 3u) { S->CodecPinConfigDefault = (S->CodecPinConfigDefault & 0xFFFF00FFu) | ((Param & 0xFFu) << 8); }
      break;
    case 0x71Eu:
      if (Nid == 3u) { S->CodecPinConfigDefault = (S->CodecPinConfigDefault & 0xFF00FFFFu) | ((Param & 0xFFu) << 16); }
      break;
    case 0x71Fu:
      if (Nid == 3u) { S->CodecPinConfigDefault = (S->CodecPinConfigDefault & 0x00FFFFFFu) | ((Param & 0xFFu) << 24); }
      break;

    case 0xF20u:  // GET_SUBSYSTEM_ID
      Resp = S->CodecSubsysId;
      break;
    case 0x720u: S->CodecSubsysId = (S->CodecSubsysId & 0xFFFFFF00u) | (Param & 0xFFu); break;
    case 0x721u: S->CodecSubsysId = (S->CodecSubsysId & 0xFFFF00FFu) | ((Param & 0xFFu) << 8); break;
    case 0x722u: S->CodecSubsysId = (S->CodecSubsysId & 0xFF00FFFFu) | ((Param & 0xFFu) << 16); break;
    case 0x723u: S->CodecSubsysId = (S->CodecSubsysId & 0x00FFFFFFu) | ((Param & 0xFFu) << 24); break;

    case 0x7FFu:  // FUNCTION_RESET
      HdaCodecReset (S);
      break;

    // 4-bit verbs
    case 0xAu:    // GET_CONVERTER_FORMAT
      Resp = (Nid == 2u) ? S->CodecDacFmt : 0u;
      break;
    case 0x2u:    // SET_CONVERTER_FORMAT
      if (Nid == 2u) {
        S->CodecDacFmt = (CSM_U16)Param;
      }
      break;
    case 0xBu:    // GET_AMP_GAIN_MUTE
      if (Nid == 2u) {
        CSM_U32  Ch = (Param & (1u << 13)) ? 0u : 1u;  // Bit13: Left(1) / Right(0)
        Resp = S->CodecDacAmpGain[Ch];
      }
      break;
    case 0x3u:    // SET_AMP_GAIN_MUTE
      if (Nid == 2u && (Param & (1u << 15)) != 0) {
        CSM_U8  Val = (CSM_U8)(Param & 0xFFu);
        if (Param & (1u << 13)) { S->CodecDacAmpGain[0] = Val; }
        if (Param & (1u << 12)) { S->CodecDacAmpGain[1] = Val; }
      }
      break;

    default:
      Resp = 0;
      break;
  }

  *RespOut = Resp;
  return CSM_TRUE;
}

static CSM_U32
HdaRingEntries (
  CSM_U8  SizeReg
  )
{
  switch (SizeReg & 0x03u) {
    case 0u: return 2u;
    case 1u: return 16u;
    default: return 256u;
  }
}

static void
HdaProcessCorb (
  CSM_HDA_STATE         *S,
  const CSM_AU_BUS_OPS  *Bus
  )
{
  CSM_U32  CorbN;
  CSM_U32  RirbN;
  CSM_U64  CorbBase;
  CSM_U64  RirbBase;
  CSM_U32  Steps = 0;

  if ((S->CorbCtl & 0x02u) == 0 || !Bus || !Bus->DmaRead) {
    return;
  }

  CorbN    = HdaRingEntries (S->CorbSize);
  RirbN    = HdaRingEntries (S->RirbSize);
  CorbBase = ((CSM_U64)S->CorbUBase << 32) | (CSM_U64)(S->CorbLBase & ~0x7Fu);
  RirbBase = ((CSM_U64)S->RirbUBase << 32) | (CSM_U64)(S->RirbLBase & ~0x7Fu);

  while ((S->CorbRp & 0xFFu) != (S->CorbWp & 0xFFu) && Steps < 256u) {
    CSM_U32  NextRp = ((S->CorbRp & 0xFFu) + 1u) % CorbN;
    CSM_U8   VerbBytes[4];
    CSM_U32  Verb;
    CSM_U32  Resp = 0;

    if (!Bus->DmaRead (Bus->Ctx, CorbBase + (CSM_U64)NextRp * 4ULL, 4u, VerbBytes)) {
      break;
    }
    S->CorbRp = (CSM_U16)NextRp;
    Verb      = CsmReadLe32 (VerbBytes);

    if (HdaCodecExecVerb (S, Verb, &Resp) && (S->RirbCtl & 0x02u) != 0 && Bus->DmaWrite) {
      CSM_U32  NextWp = ((S->RirbWp & 0xFFu) + 1u) % RirbN;
      CSM_U8   RirbEntry[8];
      CsmWriteLe32 (RirbEntry + 0, Resp);
      CsmWriteLe32 (RirbEntry + 4, 0u);  // Codec address 0, solicited
      Bus->DmaWrite (Bus->Ctx, RirbBase + (CSM_U64)NextWp * 8ULL, 8u, RirbEntry);
      S->RirbWp = (CSM_U16)NextWp;
      S->RirbRespSinceIrq++;
      if ((S->RirbCtl & 0x01u) != 0) {
        CSM_U32  Thresh = (S->RintCnt & 0xFFu);
        if (Thresh == 0u) {
          Thresh = 256u;
        }
        if (S->RirbRespSinceIrq >= Thresh) {
          S->RirbSts          |= 0x01u;  // RINTFL
          S->RirbRespSinceIrq  = 0;
        }
      }
    }
    Steps++;
  }

  HdaUpdateIrq (S, Bus);
}

void
CsmHdaReset (
  CSM_HDA_STATE         *S,
  const CSM_AU_BUS_OPS  *Bus
  )
{
  CSM_U8  SavedIrq;

  if (!S) {
    return;
  }
  SavedIrq = S->Irq;
  CsmZeroMem (S, sizeof (*S));
  S->Irq      = SavedIrq;
  S->CorbSize = 0x42u;  // 256 entries supported & selected
  S->RirbSize = 0x42u;
  S->RintCnt  = 0x0001u;
  HdaCodecReset (S);
  HdaUpdateIrq (S, Bus);
}

void
CsmHdaInit (
  CSM_HDA_STATE  *S,
  CSM_U8         Irq
  )
{
  if (!S) {
    return;
  }
  CsmZeroMem (S, sizeof (*S));
  S->Irq = (Irq != 0) ? Irq : CSM_IRQ_HDA;
  CsmHdaReset (S, (const CSM_AU_BUS_OPS *)0);
  // Start out of reset with Codec 0 detected so immediate probing also sees STATESTS=1
  S->Gctl     = HDA_GCTL_CRST;
  S->StateSts = 0x0001u;
}

static CSM_U8
HdaReadByte (
  const CSM_HDA_STATE  *S,
  CSM_U32              Off
  )
{
  // Map 0x2030 WALCLK alias and 0x2084 + i*0x20 SDnLPIB aliases
  if (Off >= 0x2000u && Off < 0x2200u) {
    Off -= 0x2000u;
  }

  if (Off >= 0x80u && Off < 0x80u + CSM_HDA_NUM_STREAMS * 0x20u) {
    CSM_U32               Idx = (Off - 0x80u) / 0x20u;
    CSM_U32               Sub = (Off - 0x80u) % 0x20u;
    const CSM_HDA_STREAM  *St = &S->Streams[Idx];
    switch (Sub) {
      case 0x00u: return (CSM_U8)(St->Ctl & 0xFFu);
      case 0x01u: return (CSM_U8)((St->Ctl >> 8) & 0xFFu);
      case 0x02u: return (CSM_U8)((St->Ctl >> 16) & 0xFFu);
      case 0x03u: return (CSM_U8)(St->Sts | ((St->Ctl & HDA_SD_CTL_RUN) ? HDA_SD_STS_FIFORDY : 0u));
      case 0x04u: case 0x05u: case 0x06u: case 0x07u:
        return (CSM_U8)((St->Lpib >> ((Sub - 0x04u) * 8u)) & 0xFFu);
      case 0x08u: case 0x09u: case 0x0Au: case 0x0Bu:
        return (CSM_U8)((St->Cbl >> ((Sub - 0x08u) * 8u)) & 0xFFu);
      case 0x0Cu: return (CSM_U8)(St->Lvi & 0xFFu);
      case 0x0Du: return (CSM_U8)((St->Lvi >> 8) & 0xFFu);
      case 0x0Eu: return 0x04u;  // FIFOW
      case 0x0Fu: return 0x00u;
      case 0x10u: return 0x00u;  // FIFOS = 0x0100 (256 bytes)
      case 0x11u: return 0x01u;
      case 0x12u: return (CSM_U8)(St->Fmt & 0xFFu);
      case 0x13u: return (CSM_U8)((St->Fmt >> 8) & 0xFFu);
      case 0x18u: case 0x19u: case 0x1Au: case 0x1Bu:
        return (CSM_U8)((St->Bdpl >> ((Sub - 0x18u) * 8u)) & 0xFFu);
      case 0x1Cu: case 0x1Du: case 0x1Eu: case 0x1Fu:
        return (CSM_U8)((St->Bdpu >> ((Sub - 0x1Cu) * 8u)) & 0xFFu);
      default:
        return 0;
    }
  }

  switch (Off) {
    case 0x00u: return (CSM_U8)(HDA_GCAP_VAL & 0xFFu);
    case 0x01u: return (CSM_U8)((HDA_GCAP_VAL >> 8) & 0xFFu);
    case 0x02u: return HDA_VMIN_VAL;
    case 0x03u: return HDA_VMAJ_VAL;
    case 0x04u: return (CSM_U8)(HDA_OUTPAY_VAL & 0xFFu);
    case 0x05u: return (CSM_U8)((HDA_OUTPAY_VAL >> 8) & 0xFFu);
    case 0x06u: return (CSM_U8)(HDA_INPAY_VAL & 0xFFu);
    case 0x07u: return (CSM_U8)((HDA_INPAY_VAL >> 8) & 0xFFu);
    case 0x08u: case 0x09u: case 0x0Au: case 0x0Bu:
      return (CSM_U8)((S->Gctl >> ((Off - 0x08u) * 8u)) & 0xFFu);
    case 0x0Cu: return (CSM_U8)(S->WakeEn & 0xFFu);
    case 0x0Du: return (CSM_U8)((S->WakeEn >> 8) & 0xFFu);
    case 0x0Eu: return (CSM_U8)(S->StateSts & 0xFFu);
    case 0x0Fu: return (CSM_U8)((S->StateSts >> 8) & 0xFFu);
    case 0x10u: return (CSM_U8)(S->Gsts & 0xFFu);
    case 0x11u: return (CSM_U8)((S->Gsts >> 8) & 0xFFu);
    case 0x20u: case 0x21u: case 0x22u: case 0x23u:
      return (CSM_U8)((S->IntCtl >> ((Off - 0x20u) * 8u)) & 0xFFu);
    case 0x24u: case 0x25u: case 0x26u: case 0x27u:
      return (CSM_U8)((HdaComputeIntSts (S) >> ((Off - 0x24u) * 8u)) & 0xFFu);
    case 0x30u: case 0x31u: case 0x32u: case 0x33u:
      return (CSM_U8)((S->WalClk >> ((Off - 0x30u) * 8u)) & 0xFFu);
    case 0x34u: case 0x35u: case 0x36u: case 0x37u:
      return (CSM_U8)((S->Ssync >> ((Off - 0x34u) * 8u)) & 0xFFu);
    case 0x40u: case 0x41u: case 0x42u: case 0x43u:
      return (CSM_U8)((S->CorbLBase >> ((Off - 0x40u) * 8u)) & 0xFFu);
    case 0x44u: case 0x45u: case 0x46u: case 0x47u:
      return (CSM_U8)((S->CorbUBase >> ((Off - 0x44u) * 8u)) & 0xFFu);
    case 0x48u: return (CSM_U8)(S->CorbWp & 0xFFu);
    case 0x49u: return (CSM_U8)((S->CorbWp >> 8) & 0xFFu);
    case 0x4Au: return (CSM_U8)(S->CorbRp & 0xFFu);
    case 0x4Bu: return (CSM_U8)((S->CorbRp >> 8) & 0xFFu);
    case 0x4Cu: return S->CorbCtl;
    case 0x4Du: return S->CorbSts;
    case 0x4Eu: return S->CorbSize;
    case 0x50u: case 0x51u: case 0x52u: case 0x53u:
      return (CSM_U8)((S->RirbLBase >> ((Off - 0x50u) * 8u)) & 0xFFu);
    case 0x54u: case 0x55u: case 0x56u: case 0x57u:
      return (CSM_U8)((S->RirbUBase >> ((Off - 0x54u) * 8u)) & 0xFFu);
    case 0x58u: return (CSM_U8)(S->RirbWp & 0xFFu);
    case 0x59u: return (CSM_U8)((S->RirbWp >> 8) & 0xFFu);
    case 0x5Au: return (CSM_U8)(S->RintCnt & 0xFFu);
    case 0x5Bu: return (CSM_U8)((S->RintCnt >> 8) & 0xFFu);
    case 0x5Cu: return S->RirbCtl;
    case 0x5Du: return S->RirbSts;
    case 0x5Eu: return S->RirbSize;
    case 0x60u: case 0x61u: case 0x62u: case 0x63u:
      return (CSM_U8)((S->Icw >> ((Off - 0x60u) * 8u)) & 0xFFu);
    case 0x64u: case 0x65u: case 0x66u: case 0x67u:
      return (CSM_U8)((S->Irr >> ((Off - 0x64u) * 8u)) & 0xFFu);
    case 0x68u: return (CSM_U8)(S->Ics & 0xFFu);
    case 0x69u: return (CSM_U8)((S->Ics >> 8) & 0xFFu);
    case 0x70u: case 0x71u: case 0x72u: case 0x73u:
      return (CSM_U8)((S->DplBase >> ((Off - 0x70u) * 8u)) & 0xFFu);
    case 0x74u: case 0x75u: case 0x76u: case 0x77u:
      return (CSM_U8)((S->DpuBase >> ((Off - 0x74u) * 8u)) & 0xFFu);
    default:
      return 0;
  }
}

CSM_U32
CsmHdaMmioRead (
  CSM_HDA_STATE         *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U32               Off,
  CSM_U32               Size
  )
{
  CSM_U32  Val = 0;
  CSM_U32  I;

  (void)Bus;
  if (!S) {
    return 0xFFFFFFFFu;
  }
  if (Size > 4u) {
    Size = 4u;
  }
  for (I = 0; I < Size; I++) {
    Val |= ((CSM_U32)HdaReadByte (S, Off + I) << (I * 8u));
  }
  return Val;
}

static void
HdaWriteByte (
  CSM_HDA_STATE         *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U32               Off,
  CSM_U8                Val,
  CSM_BOOL              *RunCorb,
  CSM_BOOL              *UpdIrq
  )
{
  if (Off >= 0x80u && Off < 0x80u + CSM_HDA_NUM_STREAMS * 0x20u) {
    CSM_U32         Idx = (Off - 0x80u) / 0x20u;
    CSM_U32         Sub = (Off - 0x80u) % 0x20u;
    CSM_HDA_STREAM  *St = &S->Streams[Idx];
    switch (Sub) {
      case 0x00u:
      {
        CSM_BOOL  WasRun = (St->Ctl & HDA_SD_CTL_RUN) != 0;
        St->Ctl = (St->Ctl & 0xFFFF00u) | Val;
        if (Val & HDA_SD_CTL_SRST) {
          St->Lpib   = 0;
          St->Sts    = 0;
          St->BdlIdx = 0;
          St->BdlOff = 0;
          St->FracNs = 0;
          St->Ctl   &= ~HDA_SD_CTL_RUN;
        } else if (!WasRun && (Val & HDA_SD_CTL_RUN) != 0) {
          St->BdlIdx = 0;
          St->BdlOff = 0;
        }
        *UpdIrq = CSM_TRUE;
        return;
      }
      case 0x01u: St->Ctl = (St->Ctl & 0xFF00FFu) | ((CSM_U32)Val << 8); return;
      case 0x02u: St->Ctl = (St->Ctl & 0x00FFFFu) | ((CSM_U32)Val << 16); return;
      case 0x03u:
        St->Sts &= (CSM_U8)(~(Val & 0x1Cu));  // W1C: BCIS | FIFOE | DESE
        *UpdIrq  = CSM_TRUE;
        return;
      case 0x08u: case 0x09u: case 0x0Au: case 0x0Bu:
      {
        CSM_U32  Sh = (Sub - 0x08u) * 8u;
        St->Cbl = (St->Cbl & ~(0xFFu << Sh)) | ((CSM_U32)Val << Sh);
        return;
      }
      case 0x0Cu: St->Lvi = (CSM_U16)((St->Lvi & 0xFF00u) | Val); return;
      case 0x0Du: St->Lvi = (CSM_U16)((St->Lvi & 0x00FFu) | ((CSM_U16)Val << 8)); return;
      case 0x12u: St->Fmt = (CSM_U16)((St->Fmt & 0xFF00u) | Val); return;
      case 0x13u: St->Fmt = (CSM_U16)((St->Fmt & 0x00FFu) | ((CSM_U16)Val << 8)); return;
      case 0x18u: case 0x19u: case 0x1Au: case 0x1Bu:
      {
        CSM_U32  Sh = (Sub - 0x18u) * 8u;
        St->Bdpl = (St->Bdpl & ~(0xFFu << Sh)) | ((CSM_U32)Val << Sh);
        return;
      }
      case 0x1Cu: case 0x1Du: case 0x1Eu: case 0x1Fu:
      {
        CSM_U32  Sh = (Sub - 0x1Cu) * 8u;
        St->Bdpu = (St->Bdpu & ~(0xFFu << Sh)) | ((CSM_U32)Val << Sh);
        return;
      }
      default:
        return;
    }
  }

  switch (Off) {
    case 0x08u:
    {
      CSM_BOOL  WasReset = (S->Gctl & HDA_GCTL_CRST) == 0;
      if ((Val & HDA_GCTL_CRST) == 0) {
        CsmHdaReset (S, Bus);
        return;
      }
      S->Gctl = (S->Gctl & ~0xFFu) | (Val & ~HDA_GCTL_FCNTRL);
      if (WasReset && (Val & HDA_GCTL_CRST) != 0) {
        S->StateSts = 0x0001u;  // Codec 0 detected on SDI0
      }
      if (Val & HDA_GCTL_FCNTRL) {
        S->Gsts |= 0x0002u;  // FSTS
      }
      *UpdIrq = CSM_TRUE;
      break;
    }
    case 0x09u: S->Gctl = (S->Gctl & ~0xFF00u) | ((CSM_U32)Val << 8); break;
    case 0x0Cu: S->WakeEn = (CSM_U16)((S->WakeEn & 0xFF00u) | Val); *UpdIrq = CSM_TRUE; break;
    case 0x0Du: S->WakeEn = (CSM_U16)((S->WakeEn & 0x00FFu) | ((CSM_U16)Val << 8)); *UpdIrq = CSM_TRUE; break;
    case 0x0Eu: S->StateSts &= (CSM_U16)(~Val); *UpdIrq = CSM_TRUE; break;
    case 0x0Fu: S->StateSts &= (CSM_U16)(~((CSM_U16)Val << 8)); *UpdIrq = CSM_TRUE; break;
    case 0x10u: S->Gsts &= (CSM_U16)(~Val); break;
    case 0x11u: S->Gsts &= (CSM_U16)(~((CSM_U16)Val << 8)); break;
    case 0x20u: case 0x21u: case 0x22u: case 0x23u:
    {
      CSM_U32  Sh = (Off - 0x20u) * 8u;
      S->IntCtl = (S->IntCtl & ~(0xFFu << Sh)) | ((CSM_U32)Val << Sh);
      *UpdIrq   = CSM_TRUE;
      break;
    }
    case 0x34u: case 0x35u: case 0x36u: case 0x37u:
    {
      CSM_U32  Sh = (Off - 0x34u) * 8u;
      S->Ssync = (S->Ssync & ~(0xFFu << Sh)) | ((CSM_U32)Val << Sh);
      break;
    }
    case 0x40u: case 0x41u: case 0x42u: case 0x43u:
    {
      CSM_U32  Sh = (Off - 0x40u) * 8u;
      S->CorbLBase = (S->CorbLBase & ~(0xFFu << Sh)) | ((CSM_U32)Val << Sh);
      break;
    }
    case 0x44u: case 0x45u: case 0x46u: case 0x47u:
    {
      CSM_U32  Sh = (Off - 0x44u) * 8u;
      S->CorbUBase = (S->CorbUBase & ~(0xFFu << Sh)) | ((CSM_U32)Val << Sh);
      break;
    }
    case 0x48u:
      S->CorbWp = Val;
      *RunCorb  = CSM_TRUE;
      break;
    case 0x4Bu:
      if (Val & 0x80u) {
        S->CorbRp = 0x8000u;  // CORBRPRST = 1 resets RP to 0 and reads back bit 15 = 1
      } else {
        S->CorbRp &= 0x00FFu;
      }
      break;
    case 0x4Cu:
      S->CorbCtl = Val & 0x03u;
      if (Val & 0x02u) {
        *RunCorb = CSM_TRUE;
      }
      break;
    case 0x4Du: S->CorbSts &= (CSM_U8)(~Val); break;
    case 0x4Eu: S->CorbSize = (CSM_U8)(0x40u | (Val & 0x03u)); break;

    case 0x50u: case 0x51u: case 0x52u: case 0x53u:
    {
      CSM_U32  Sh = (Off - 0x50u) * 8u;
      S->RirbLBase = (S->RirbLBase & ~(0xFFu << Sh)) | ((CSM_U32)Val << Sh);
      break;
    }
    case 0x54u: case 0x55u: case 0x56u: case 0x57u:
    {
      CSM_U32  Sh = (Off - 0x54u) * 8u;
      S->RirbUBase = (S->RirbUBase & ~(0xFFu << Sh)) | ((CSM_U32)Val << Sh);
      break;
    }
    case 0x59u:
      if (Val & 0x80u) {
        S->RirbWp = 0;  // RIRBWPRST resets RIRBWP to 0
      }
      break;
    case 0x5Au: S->RintCnt = Val; break;
    case 0x5Cu: S->RirbCtl = Val & 0x07u; *UpdIrq = CSM_TRUE; break;
    case 0x5Du: S->RirbSts &= (CSM_U8)(~(Val & 0x05u)); *UpdIrq = CSM_TRUE; break;
    case 0x5Eu: S->RirbSize = (CSM_U8)(0x40u | (Val & 0x03u)); break;

    case 0x60u: case 0x61u: case 0x62u: case 0x63u:
    {
      CSM_U32  Sh = (Off - 0x60u) * 8u;
      S->Icw = (S->Icw & ~(0xFFu << Sh)) | ((CSM_U32)Val << Sh);
      break;
    }
    case 0x68u:
      if (Val & 0x02u) {
        S->Ics &= ~0x0002u;  // W1C IRV
      }
      if (Val & 0x01u) {
        CSM_U32  Resp = 0;
        if (HdaCodecExecVerb (S, S->Icw, &Resp)) {
          S->Irr  = Resp;
          S->Ics |= 0x0002u;  // IRV = 1, ICB = 0
        }
      }
      break;

    case 0x70u: case 0x71u: case 0x72u: case 0x73u:
    {
      CSM_U32  Sh = (Off - 0x70u) * 8u;
      S->DplBase = (S->DplBase & ~(0xFFu << Sh)) | ((CSM_U32)Val << Sh);
      break;
    }
    case 0x74u: case 0x75u: case 0x76u: case 0x77u:
    {
      CSM_U32  Sh = (Off - 0x74u) * 8u;
      S->DpuBase = (S->DpuBase & ~(0xFFu << Sh)) | ((CSM_U32)Val << Sh);
      break;
    }
    default:
      break;
  }
}

void
CsmHdaMmioWrite (
  CSM_HDA_STATE         *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U32               Off,
  CSM_U32               Size,
  CSM_U32               Val
  )
{
  CSM_BOOL  RunCorb = CSM_FALSE;
  CSM_BOOL  UpdIrq  = CSM_FALSE;
  CSM_U32   I;

  if (!S) {
    return;
  }
  if (Size > 4u) {
    Size = 4u;
  }
  for (I = 0; I < Size; I++) {
    HdaWriteByte (S, Bus, Off + I, (CSM_U8)((Val >> (I * 8u)) & 0xFFu), &RunCorb, &UpdIrq);
  }
  if (RunCorb) {
    HdaProcessCorb (S, Bus);
  }
  if (UpdIrq) {
    HdaUpdateIrq (S, Bus);
  }
}

void
CsmHdaTick (
  CSM_HDA_STATE             *S,
  const CSM_AU_BUS_OPS      *Bus,
  const CSM_AUDIO_HOST_OPS  *Audio,
  CSM_U64                   DeltaNs
  )
{
  CSM_U32  I;
  CSM_BOOL IrqDirty = CSM_FALSE;

  if (!S || (S->Gctl & HDA_GCTL_CRST) == 0 || DeltaNs == 0) {
    return;
  }

  // Advance 24 MHz Wall Clock (24 ticks per microsecond)
  {
    CSM_U64  TotalNs = S->WalClkFracNs + DeltaNs;
    CSM_U64  Ticks   = (TotalNs * 24ULL) / 1000ULL;
    S->WalClk       += (CSM_U32)Ticks;
    S->WalClkFracNs  = TotalNs - (Ticks * 1000ULL) / 24ULL;
  }

  // Advance running Output Streams (Streams 4..7)
  for (I = CSM_HDA_NUM_ISS; I < CSM_HDA_NUM_STREAMS; I++) {
    CSM_HDA_STREAM  *St = &S->Streams[I];
    CSM_U32         BaseRate;
    CSM_U32         Mult;
    CSM_U32         Div;
    CSM_U32         RateHz;
    CSM_U32         Chans;
    CSM_U32         Bps;
    CSM_U32         FrameBytes;
    CSM_U64         TotalNs;
    CSM_U64         FramesToRead;
    CSM_U32         BytesLeft;
    CSM_U64         BdlBase;
    CSM_U32         BdlCount;
    CSM_U32         Guard = 0;

    if ((St->Ctl & HDA_SD_CTL_RUN) == 0 || St->Cbl == 0 || !Bus || !Bus->DmaRead) {
      continue;
    }

    BaseRate   = (St->Fmt & (1u << 14)) ? 44100u : 48000u;
    Mult       = ((St->Fmt >> 11) & 0x07u) + 1u;
    Div        = ((St->Fmt >> 8) & 0x07u) + 1u;
    RateHz     = (BaseRate * Mult) / Div;
    if (RateHz < 8000u) {
      RateHz = 48000u;
    }
    Chans      = (St->Fmt & 0x0Fu) + 1u;
    if (Chans > 8u) {
      Chans = 2u;
    }
    switch ((St->Fmt >> 4) & 0x07u) {
      case 0u: Bps = 1u; break;
      case 1u: Bps = 2u; break;
      default: Bps = 4u; break;
    }
    FrameBytes = Chans * Bps;

    TotalNs      = St->FracNs + DeltaNs;
    FramesToRead = (TotalNs * (CSM_U64)RateHz) / 1000000000ULL;
    if (FramesToRead == 0) {
      St->FracNs = TotalNs;
      continue;
    }
    St->FracNs = TotalNs - (FramesToRead * 1000000000ULL) / (CSM_U64)RateHz;
    if (FramesToRead > 4096ULL) {
      FramesToRead = 4096ULL;
    }
    BytesLeft = (CSM_U32)(FramesToRead * FrameBytes);
    BdlBase   = ((CSM_U64)St->Bdpu << 32) | (CSM_U64)(St->Bdpl & ~0x7Fu);
    BdlCount  = (CSM_U32)(St->Lvi & 0xFFu) + 1u;

    while (BytesLeft > 0 && Guard < 64u) {
      CSM_U8   Ent[16];
      CSM_U64  BufAddr;
      CSM_U32  BufLen;
      CSM_U32  Ioc;
      CSM_U32  Step;

      if (!Bus->DmaRead (Bus->Ctx, BdlBase + (CSM_U64)(St->BdlIdx % BdlCount) * 16ULL, 16u, Ent)) {
        break;
      }
      BufAddr = CsmReadLe64 (Ent + 0);
      BufLen  = CsmReadLe32 (Ent + 8);
      Ioc     = CsmReadLe32 (Ent + 12);
      if (BufLen == 0) {
        St->BdlIdx = (St->BdlIdx + 1u) % BdlCount;
        St->BdlOff = 0;
        Guard++;
        continue;
      }

      Step = CSM_MIN (BytesLeft, BufLen - St->BdlOff);
      if (Step > 1024u) {
        Step = 1024u;
      }
      {
        CSM_U8  PcmBytes[1024];
        if (Bus->DmaRead (Bus->Ctx, BufAddr + (CSM_U64)St->BdlOff, Step, PcmBytes)) {
          CSM_U32  ChunkFrames = Step / FrameBytes;
          S->TotalPcmFramesOut += ChunkFrames;
          if (Audio && Audio->AudioOutPcm && ChunkFrames > 0 && Bps == 2u) {
            CSM_S16  Samples[512];
            CSM_U32  TotalSamp = CSM_MIN (ChunkFrames * Chans, 512u);
            CSM_U32  K;
            for (K = 0; K < TotalSamp; K++) {
              Samples[K] = (CSM_S16)CsmReadLe16 (PcmBytes + K * 2u);
            }
            Audio->AudioOutPcm (Audio->Ctx, Samples, TotalSamp / Chans, RateHz, Chans);
          }
        }
      }

      St->BdlOff += Step;
      St->Lpib   += Step;
      if (St->Lpib >= St->Cbl) {
        St->Lpib %= St->Cbl;
      }
      BytesLeft -= Step;

      if (St->BdlOff >= BufLen) {
        if (Ioc & 1u) {
          St->Sts |= HDA_SD_STS_BCIS;
          IrqDirty = CSM_TRUE;
        }
        St->BdlIdx = (St->BdlIdx + 1u) % BdlCount;
        St->BdlOff = 0;
      }
      Guard++;
    }

    // Update DMA Position Buffer if enabled (DPLBASE bit 0 == 1)
    if ((S->DplBase & 1u) != 0 && Bus->DmaWrite) {
      CSM_U64  PosBase = ((CSM_U64)S->DpuBase << 32) | (CSM_U64)(S->DplBase & ~0x7Fu);
      CSM_U8   LpibBytes[4];
      CsmWriteLe32 (LpibBytes, St->Lpib);
      Bus->DmaWrite (Bus->Ctx, PosBase + (CSM_U64)I * 8ULL, 4u, LpibBytes);
    }
  }

  if (IrqDirty) {
    HdaUpdateIrq (S, Bus);
  }
}

// ===========================================================================
// 2. Legacy Sound Blaster 16 (ISA 0x220..0x22F, IRQ 5) + AdLib OPL2/3
// ===========================================================================

static void
Sb16UpdateIrq (
  CSM_SB16_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus
  )
{
  CSM_BOOL  Want = (S->Mixer[0x82] & 0x03u) != 0;

  if (Bus && Bus->SetIrq) {
    if (Want != S->IrqAsserted || Want) {
      S->IrqAsserted = Want;
      Bus->SetIrq (Bus->Ctx, S->Irq, Want);
    }
  } else {
    S->IrqAsserted = Want;
  }
}

static void
Sb16PushRead (
  CSM_SB16_STATE  *S,
  CSM_U8          Val
  )
{
  if (S->ReadCount >= CSM_SB16_FIFO_SIZE) {
    return;
  }
  S->ReadFifo[S->ReadTail] = Val;
  S->ReadTail              = (S->ReadTail + 1u) % CSM_SB16_FIFO_SIZE;
  S->ReadCount++;
}

static void
Sb16ResetMixer (
  CSM_SB16_STATE  *S
  )
{
  CsmZeroMem (S->Mixer, sizeof (S->Mixer));
  S->Mixer[0x04] = 0xCCu;  // Voice volume
  S->Mixer[0x22] = 0xCCu;  // Master volume
  S->Mixer[0x26] = 0xCCu;  // FM volume
  S->Mixer[0x30] = 0xC0u;  // Master L
  S->Mixer[0x31] = 0xC0u;  // Master R
  S->Mixer[0x80] = 0x02u;  // IRQ 5 (bit 1)
  S->Mixer[0x81] = 0x22u;  // DMA 1 (bit 1) | DMA 5 (bit 5)
  S->Mixer[0x82] = 0x00u;  // IRQ Status
}

static void
Sb16ResetDsp (
  CSM_SB16_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus
  )
{
  S->SpeakerOn         = CSM_FALSE;
  S->CurCmd            = 0;
  S->CmdArgsExpected   = 0;
  S->CmdArgsGot        = 0;
  S->SampleRateHz      = 22050u;
  S->DmaBlockSize      = 0;
  S->DmaActive         = CSM_FALSE;
  S->Dma16Bit          = CSM_FALSE;
  S->DmaAutoInit       = CSM_FALSE;
  S->DmaPaused         = CSM_FALSE;
  S->DmaRemainingBytes = 0;
  S->DmaFracNs         = 0;
  S->ReadHead          = 0;
  S->ReadTail          = 0;
  S->ReadCount         = 0;
  S->Mixer[0x82]      &= (CSM_U8)(~0x03u);
  Sb16PushRead (S, 0xAAu);  // Standard SB16 reset ready signature
  Sb16UpdateIrq (S, Bus);
}

void
CsmSb16Init (
  CSM_SB16_STATE  *S,
  CSM_U8          Irq
  )
{
  if (!S) {
    return;
  }
  CsmZeroMem (S, sizeof (*S));
  S->Irq          = (Irq != 0) ? Irq : CSM_IRQ_SB16;
  S->SampleRateHz = 22050u;
  Sb16ResetMixer (S);
}

static void
Sb16ExecDspCmd (
  CSM_SB16_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U8                Cmd,
  const CSM_U8          *Args
  )
{
  switch (Cmd) {
    case 0x14u:  // 8-bit Single-Cycle DMA Output (Lo, Hi)
      S->DmaBlockSize      = (CSM_U16)((CSM_U16)Args[0] | ((CSM_U16)Args[1] << 8));
      S->DmaRemainingBytes = (CSM_U32)S->DmaBlockSize + 1u;
      S->Dma16Bit          = CSM_FALSE;
      S->DmaAutoInit       = CSM_FALSE;
      S->DmaPaused         = CSM_FALSE;
      S->DmaActive         = CSM_TRUE;
      break;

    case 0x1Cu:  // 8-bit Auto-Init DMA Output
      S->DmaRemainingBytes = (CSM_U32)S->DmaBlockSize + 1u;
      S->Dma16Bit          = CSM_FALSE;
      S->DmaAutoInit       = CSM_TRUE;
      S->DmaPaused         = CSM_FALSE;
      S->DmaActive         = CSM_TRUE;
      break;

    case 0x40u:  // Set Time Constant
    {
      CSM_U32  Denom = 256u - (CSM_U32)Args[0];
      S->SampleRateHz = (Denom > 0) ? (1000000u / Denom) : 44100u;
      break;
    }

    case 0x41u:  // Set Output Sample Rate (BE)
    case 0x42u:  // Set Input Sample Rate (BE)
      S->SampleRateHz = ((CSM_U32)Args[0] << 8) | (CSM_U32)Args[1];
      if (S->SampleRateHz < 4000u) {
        S->SampleRateHz = 22050u;
      }
      break;

    case 0x48u:  // Set DMA Block Size (LE)
      S->DmaBlockSize = (CSM_U16)((CSM_U16)Args[0] | ((CSM_U16)Args[1] << 8));
      break;

    case 0xD0u:  // Halt 8-bit DMA
    case 0xD5u:  // Halt 16-bit DMA
      S->DmaPaused = CSM_TRUE;
      break;

    case 0xD1u:  // Speaker On
      S->SpeakerOn = CSM_TRUE;
      break;

    case 0xD3u:  // Speaker Off
      S->SpeakerOn = CSM_FALSE;
      break;

    case 0xD4u:  // Continue 8-bit DMA
    case 0xD6u:  // Continue 16-bit DMA
      S->DmaPaused = CSM_FALSE;
      break;

    case 0xD8u:  // Get Speaker Status
      Sb16PushRead (S, S->SpeakerOn ? 0xFFu : 0x00u);
      break;

    case 0xD9u:  // Exit 16-bit Auto-Init
    case 0xDAu:  // Exit 8-bit Auto-Init
      S->DmaAutoInit = CSM_FALSE;
      break;

    case 0xE0u:  // DSP Identification
      Sb16PushRead (S, (CSM_U8)(~Args[0]));
      break;

    case 0xE1u:  // Get DSP Version (SB16 v4.05)
      Sb16PushRead (S, 0x04u);
      Sb16PushRead (S, 0x05u);
      break;

    case 0xE4u:  // Write Test Register
      S->TestReg = Args[0];
      break;

    case 0xE8u:  // Read Test Register
      Sb16PushRead (S, S->TestReg);
      break;

    case 0xF2u:  // Trigger 8-bit IRQ
      S->Mixer[0x82] |= 0x01u;
      Sb16UpdateIrq (S, Bus);
      break;

    case 0xF3u:  // Trigger 16-bit IRQ
      S->Mixer[0x82] |= 0x02u;
      Sb16UpdateIrq (S, Bus);
      break;

    default:
      if (Cmd >= 0xB0u && Cmd <= 0xCFu) {
        // SB16 16-bit (0xB0..0xBF) or 8-bit (0xC0..0xCF) DMA command: Mode, LenLo, LenHi
        CSM_U32  Samples = ((CSM_U32)Args[1] | ((CSM_U32)Args[2] << 8)) + 1u;
        S->Dma16Bit          = (Cmd < 0xC0u);
        S->DmaAutoInit       = (Cmd & 0x04u) != 0;
        S->DmaBlockSize      = (CSM_U16)(Samples - 1u);
        S->DmaRemainingBytes = S->Dma16Bit ? (Samples * 2u) : Samples;
        S->DmaPaused         = CSM_FALSE;
        S->DmaActive         = CSM_TRUE;
      }
      break;
  }
}

static void
Sb16WriteOplData (
  CSM_SB16_STATE  *S,
  CSM_U8          Val
  )
{
  S->OplRegs[S->OplRegSel] = Val;
  if (S->OplRegSel == 0x02u) {
    S->OplTimer1Reload = Val;
  } else if (S->OplRegSel == 0x03u) {
    S->OplTimer2Reload = Val;
  } else if (S->OplRegSel == 0x04u) {
    if (Val & 0x80u) {
      // IRQ Reset clears all OPL timer status bits
      S->OplStatus = 0x00u;
    } else {
      S->OplTimerCtrl = Val;
      if ((Val & 0x01u) != 0 && (Val & 0x40u) == 0) {
        S->OplStatus |= 0xC0u;  // IRQ | Timer 1 expired
      }
      if ((Val & 0x02u) != 0 && (Val & 0x20u) == 0) {
        S->OplStatus |= 0xA0u;  // IRQ | Timer 2 expired
      }
    }
  }
}

CSM_U8
CsmSb16IoRead (
  CSM_SB16_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U16               Port
  )
{
  if (!S) {
    return 0xFFu;
  }

  // AdLib OPL2/3 ports (0x388..0x38B) and SB16 FM ports (0x220..0x223, 0x228..0x229)
  if ((Port >= CSM_PIO_OPL_BASE && Port < CSM_PIO_OPL_BASE + CSM_PIO_OPL_SIZE) ||
      Port == CSM_PIO_SB16_BASE + 0x00u || Port == CSM_PIO_SB16_BASE + 0x02u ||
      Port == CSM_PIO_SB16_BASE + 0x08u)
  {
    if ((Port & 1u) == 0) {
      return S->OplStatus;
    }
    return 0x00u;
  }

  if (Port >= CSM_PIO_SB16_BASE && Port < CSM_PIO_SB16_BASE + CSM_PIO_SB16_SIZE) {
    switch (Port - CSM_PIO_SB16_BASE) {
      case 0x04u:
        return S->MixerAddr;
      case 0x05u:
        return S->Mixer[S->MixerAddr];
      case 0x0Au:  // DSP Read Data
        if (S->ReadCount > 0) {
          S->LastReadByte = S->ReadFifo[S->ReadHead];
          S->ReadHead     = (S->ReadHead + 1u) % CSM_SB16_FIFO_SIZE;
          S->ReadCount--;
        }
        return S->LastReadByte;
      case 0x0Cu:  // DSP Write Buffer Status (bit 7 = 0 -> ready)
        return 0x00u;
      case 0x0Eu:  // DSP Read Buffer Status + 8-bit IRQ Ack
        if (S->Mixer[0x82] & 0x01u) {
          S->Mixer[0x82] &= (CSM_U8)(~0x01u);
          Sb16UpdateIrq (S, Bus);
        }
        return (S->ReadCount > 0) ? 0x80u : 0x00u;
      case 0x0Fu:  // 16-bit IRQ Ack
        if (S->Mixer[0x82] & 0x02u) {
          S->Mixer[0x82] &= (CSM_U8)(~0x02u);
          Sb16UpdateIrq (S, Bus);
        }
        return 0xFFu;
      default:
        return 0xFFu;
    }
  }
  return 0xFFu;
}

void
CsmSb16IoWrite (
  CSM_SB16_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U16               Port,
  CSM_U8                Val
  )
{
  if (!S) {
    return;
  }

  // AdLib OPL2/3 (0x388..0x38B) & SB16 FM (0x220..0x223, 0x228..0x229)
  if ((Port >= CSM_PIO_OPL_BASE && Port < CSM_PIO_OPL_BASE + CSM_PIO_OPL_SIZE) ||
      (Port >= CSM_PIO_SB16_BASE && Port <= CSM_PIO_SB16_BASE + 0x03u) ||
      Port == CSM_PIO_SB16_BASE + 0x08u || Port == CSM_PIO_SB16_BASE + 0x09u)
  {
    if ((Port & 1u) == 0) {
      S->OplRegSel = Val;
    } else {
      Sb16WriteOplData (S, Val);
    }
    return;
  }

  if (Port < CSM_PIO_SB16_BASE || Port >= CSM_PIO_SB16_BASE + CSM_PIO_SB16_SIZE) {
    return;
  }

  switch (Port - CSM_PIO_SB16_BASE) {
    case 0x04u:  // Mixer Address
      S->MixerAddr = Val;
      break;

    case 0x05u:  // Mixer Data
      if (S->MixerAddr == 0x00u) {
        Sb16ResetMixer (S);
      } else if (S->MixerAddr != 0x82u) {
        S->Mixer[S->MixerAddr] = Val;
      }
      break;

    case 0x06u:  // DSP Reset (write 1 then 0 -> pushes 0xAA)
      if (Val & 0x01u) {
        S->ResetState = 1u;
      } else if (S->ResetState != 0) {
        S->ResetState = 0u;
        Sb16ResetDsp (S, Bus);
      }
      break;

    case 0x0Cu:  // DSP Command / Data Write
      if (S->CmdArgsExpected > 0) {
        S->CmdArgs[S->CmdArgsGot++] = Val;
        if (S->CmdArgsGot >= S->CmdArgsExpected) {
          CSM_U8  Cmd = S->CurCmd;
          S->CmdArgsExpected = 0;
          S->CmdArgsGot      = 0;
          Sb16ExecDspCmd (S, Bus, Cmd, S->CmdArgs);
        }
      } else {
        S->CurCmd     = Val;
        S->CmdArgsGot = 0;
        if (Val == 0x40u || Val == 0xE0u || Val == 0xE4u) {
          S->CmdArgsExpected = 1u;
        } else if (Val == 0x14u || Val == 0x41u || Val == 0x42u || Val == 0x48u) {
          S->CmdArgsExpected = 2u;
        } else if (Val >= 0xB0u && Val <= 0xCFu) {
          S->CmdArgsExpected = 3u;
        } else {
          S->CmdArgsExpected = 0u;
          Sb16ExecDspCmd (S, Bus, Val, S->CmdArgs);
        }
      }
      break;

    default:
      break;
  }
}

void
CsmSb16Tick (
  CSM_SB16_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U64               DeltaNs
  )
{
  CSM_U64  TotalNs;
  CSM_U32  BytesPerSec;
  CSM_U64  Adv;

  if (!S || !S->DmaActive || S->DmaPaused || DeltaNs == 0) {
    return;
  }

  BytesPerSec = S->SampleRateHz * (S->Dma16Bit ? 2u : 1u);
  if (BytesPerSec == 0) {
    BytesPerSec = 22050u;
  }
  TotalNs = S->DmaFracNs + DeltaNs;
  Adv     = (TotalNs * (CSM_U64)BytesPerSec) / 1000000000ULL;
  if (Adv == 0) {
    S->DmaFracNs = TotalNs;
    return;
  }
  S->DmaFracNs = TotalNs - (Adv * 1000000000ULL) / (CSM_U64)BytesPerSec;

  if (Adv >= S->DmaRemainingBytes) {
    S->Mixer[0x82] |= S->Dma16Bit ? 0x02u : 0x01u;
    Sb16UpdateIrq (S, Bus);
    if (S->DmaAutoInit) {
      CSM_U32  BlkBytes = ((CSM_U32)S->DmaBlockSize + 1u) * (S->Dma16Bit ? 2u : 1u);
      S->DmaRemainingBytes = (BlkBytes > 0) ? BlkBytes : 512u;
    } else {
      S->DmaRemainingBytes = 0;
      S->DmaActive         = CSM_FALSE;
    }
  } else {
    S->DmaRemainingBytes -= (CSM_U32)Adv;
  }
}

// ===========================================================================
// 3. xHCI USB 3.0 Host Controller (PCI 00:05.0, 1B36:000D) + USB HID Devices
// ===========================================================================

#define XHCI_CAPLENGTH         0x40u
#define XHCI_HCIVERSION        0x0100u
#define XHCI_RTSOFF            0x1000u
#define XHCI_DBOFF             0x2000u
#define XHCI_XECP_OFF          0x0500u  // 0x500 / 4 = 0x140 in HCCPARAMS1[31:16]

// USBCMD / USBSTS bits
#define XHCI_CMD_RS            (1u << 0)
#define XHCI_CMD_HCRST         (1u << 1)
#define XHCI_CMD_INTE          (1u << 2)
#define XHCI_STS_HCH           (1u << 0)
#define XHCI_STS_EINT          (1u << 3)
#define XHCI_STS_PCD           (1u << 4)

// PORTSC bits
#define XHCI_PORTSC_CCS        (1u << 0)
#define XHCI_PORTSC_PED        (1u << 1)
#define XHCI_PORTSC_PR         (1u << 4)
#define XHCI_PORTSC_PLS_MASK   (0x0Fu << 5)
#define XHCI_PORTSC_PP         (1u << 9)
#define XHCI_PORTSC_SPD_FS     (1u << 10)  // Full-Speed (12 Mbps)
#define XHCI_PORTSC_CSC        (1u << 17)
#define XHCI_PORTSC_PRC        (1u << 21)
#define XHCI_PORTSC_W1C_MASK   0x00FE0000u

// TRB Types
#define XHCI_TRB_NORMAL        1u
#define XHCI_TRB_SETUP         2u
#define XHCI_TRB_DATA          3u
#define XHCI_TRB_STATUS        4u
#define XHCI_TRB_LINK          6u
#define XHCI_TRB_NOOP          8u
#define XHCI_TRB_ENABLE_SLOT   9u
#define XHCI_TRB_DISABLE_SLOT  10u
#define XHCI_TRB_ADDR_DEV      11u
#define XHCI_TRB_CFG_EP        12u
#define XHCI_TRB_EVAL_CTX      13u
#define XHCI_TRB_RESET_EP      14u
#define XHCI_TRB_STOP_EP       15u
#define XHCI_TRB_SET_TR_DEQ    16u
#define XHCI_TRB_RESET_DEV     17u
#define XHCI_TRB_NOOP_CMD      23u
#define XHCI_TRB_XFER_EVT      32u
#define XHCI_TRB_CMD_COMP      33u
#define XHCI_TRB_PORT_CHG      34u

// TRB Completion Codes
#define XHCI_CC_SUCCESS        1u
#define XHCI_CC_SHORT_PKT      13u
#define XHCI_CC_NO_SLOTS       9u
#define XHCI_CC_SLOT_NOT_EN    11u
#define XHCI_CC_CMD_STOPPED    24u

// Device kinds on root hub ports
#define XHCI_DEV_NONE          0u
#define XHCI_DEV_HID_TABLET    1u
#define XHCI_DEV_HID_KEYBOARD  2u

// --- USB HID Absolute Tablet Descriptors (Port 1) ---
static const CSM_U8 sHidTabletReportDesc[74] = {
  0x05, 0x01,        // Usage Page (Generic Desktop)
  0x09, 0x02,        // Usage (Mouse)
  0xA1, 0x01,        // Collection (Application)
  0x09, 0x01,        //   Usage (Pointer)
  0xA1, 0x00,        //   Collection (Physical)
  0x05, 0x09,        //     Usage Page (Button)
  0x19, 0x01,        //     Usage Minimum (Button 1)
  0x29, 0x03,        //     Usage Maximum (Button 3)
  0x15, 0x00,        //     Logical Minimum (0)
  0x25, 0x01,        //     Logical Maximum (1)
  0x95, 0x03,        //     Report Count (3)
  0x75, 0x01,        //     Report Size (1)
  0x81, 0x02,        //     Input (Data,Var,Abs)
  0x95, 0x01,        //     Report Count (1)
  0x75, 0x05,        //     Report Size (5)
  0x81, 0x03,        //     Input (Const,Var,Abs) - 5-bit padding
  0x05, 0x01,        //     Usage Page (Generic Desktop)
  0x09, 0x30,        //     Usage (X)
  0x09, 0x31,        //     Usage (Y)
  0x15, 0x00,        //     Logical Minimum (0)
  0x26, 0xFF, 0x7F,  //     Logical Maximum (32767)
  0x35, 0x00,        //     Physical Minimum (0)
  0x46, 0xFF, 0x7F,  //     Physical Maximum (32767)
  0x75, 0x10,        //     Report Size (16)
  0x95, 0x02,        //     Report Count (2)
  0x81, 0x02,        //     Input (Data,Var,Abs)
  0x05, 0x01,        //     Usage Page (Generic Desktop)
  0x09, 0x38,        //     Usage (Wheel)
  0x15, 0x81,        //     Logical Minimum (-127)
  0x25, 0x7F,        //     Logical Maximum (127)
  0x75, 0x08,        //     Report Size (8)
  0x95, 0x01,        //     Report Count (1)
  0x81, 0x06,        //     Input (Data,Var,Rel)
  0xC0,              //   End Collection
  0xC0               // End Collection
};

static const CSM_U8 sHidTabletDevDesc[18] = {
  18, 0x01,          // bLength, bDescriptorType (Device)
  0x00, 0x02,        // bcdUSB = 2.00
  0x00, 0x00, 0x00,  // Class/SubClass/Proto (in Interface)
  64,                // bMaxPacketSize0 = 64
  0x27, 0x06,        // idVendor  = 0x0627 (QEMU/Aurora)
  0x01, 0x00,        // idProduct = 0x0001 (USB Tablet)
  0x00, 0x01,        // bcdDevice = 1.00
  1, 2, 3,           // iManufacturer, iProduct, iSerialNumber
  1                  // bNumConfigurations
};

static const CSM_U8 sHidTabletCfgDesc[34] = {
  // Configuration Descriptor (9 bytes)
  9, 0x02, 34, 0, 1, 1, 0, 0xA0, 50,
  // Interface Descriptor (9 bytes): Class=3 (HID), SubClass=0, Proto=2 (Mouse)
  9, 0x04, 0, 0, 1, 0x03, 0x00, 0x02, 0,
  // HID Descriptor (9 bytes)
  9, 0x21, 0x11, 0x01, 0x00, 1, 0x22, sizeof (sHidTabletReportDesc), 0,
  // Endpoint Descriptor (7 bytes): EP1 IN (0x81), Interrupt, MaxPacket=8, Interval=10ms
  7, 0x05, 0x81, 0x03, 8, 0, 10
};

// --- USB HID Boot Keyboard Descriptors (Port 2) ---
static const CSM_U8 sHidKbdReportDesc[63] = {
  0x05, 0x01,  // Usage Page (Generic Desktop)
  0x09, 0x06,  // Usage (Keyboard)
  0xA1, 0x01,  // Collection (Application)
  0x05, 0x07,  //   Usage Page (Keyboard/Keypad)
  0x19, 0xE0,  //   Usage Minimum (224 - Left Control)
  0x29, 0xE7,  //   Usage Maximum (231 - Right GUI)
  0x15, 0x00,  //   Logical Minimum (0)
  0x25, 0x01,  //   Logical Maximum (1)
  0x75, 0x01,  //   Report Size (1)
  0x95, 0x08,  //   Report Count (8)
  0x81, 0x02,  //   Input (Data,Var,Abs) - Modifier byte
  0x95, 0x01,  //   Report Count (1)
  0x75, 0x08,  //   Report Size (8)
  0x81, 0x01,  //   Input (Const) - Reserved byte
  0x95, 0x05,  //   Report Count (5)
  0x75, 0x01,  //   Report Size (1)
  0x05, 0x08,  //   Usage Page (LEDs)
  0x19, 0x01,  //   Usage Minimum (Num Lock)
  0x29, 0x05,  //   Usage Maximum (Kana)
  0x91, 0x02,  //   Output (Data,Var,Abs)
  0x95, 0x01,  //   Report Count (1)
  0x75, 0x03,  //   Report Size (3)
  0x91, 0x01,  //   Output (Const)
  0x95, 0x06,  //   Report Count (6)
  0x75, 0x08,  //   Report Size (8)
  0x15, 0x00,  //   Logical Minimum (0)
  0x25, 0x65,  //   Logical Maximum (101)
  0x05, 0x07,  //   Usage Page (Keyboard/Keypad)
  0x19, 0x00,  //   Usage Minimum (0)
  0x29, 0x65,  //   Usage Maximum (101)
  0x81, 0x00,  //   Input (Data,Ary,Abs)
  0xC0         // End Collection
};

static const CSM_U8 sHidKbdDevDesc[18] = {
  18, 0x01,
  0x00, 0x02,
  0x00, 0x00, 0x00,
  64,
  0x27, 0x06,
  0x02, 0x00,        // idProduct = 0x0002 (USB Boot Keyboard)
  0x00, 0x01,
  1, 2, 3,
  1
};

static const CSM_U8 sHidKbdCfgDesc[34] = {
  9, 0x02, 34, 0, 1, 1, 0, 0xA0, 50,
  9, 0x04, 0, 0, 1, 0x03, 0x01, 0x01, 0,  // HID Boot Keyboard
  9, 0x21, 0x11, 0x01, 0x00, 1, 0x22, sizeof (sHidKbdReportDesc), 0,
  7, 0x05, 0x81, 0x03, 8, 0, 10
};

static void
XhciUpdateIrq (
  CSM_XHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus
  )
{
  CSM_BOOL  Want = ((S->UsbCmd & XHCI_CMD_INTE) != 0) &&
                   ((S->Iman & 0x03u) == 0x03u);  // IE | IP

  if (Bus && Bus->SetIrq) {
    if (Want != S->IrqAsserted || Want) {
      S->IrqAsserted = Want;
      Bus->SetIrq (Bus->Ctx, S->Irq, Want);
    }
  } else {
    S->IrqAsserted = Want;
  }
}

static void
XhciReloadErst (
  CSM_XHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus
  )
{
  CSM_U8  Entry[16];

  if (!Bus || !Bus->DmaRead || S->ErstSz == 0 || (S->ErstBa & ~0x3FULL) == 0) {
    return;
  }
  if (Bus->DmaRead (Bus->Ctx, S->ErstBa & ~0x3FULL, 16u, Entry)) {
    S->EvtSegBase   = CsmReadLe64 (Entry + 0) & ~0x3FULL;
    S->EvtSegSize   = CsmReadLe16 (Entry + 8);
    S->EvtRingIdx   = 0;
    S->EvtRingCycle = 1u;
  }
}

static void
XhciPostEvent (
  CSM_XHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U64               Param,
  CSM_U32               Status,
  CSM_U32               Ctrl
  )
{
  CSM_U8  Trb[16];

  if (!Bus || !Bus->DmaWrite) {
    return;
  }
  if (S->EvtSegSize == 0 && S->ErstSz > 0 && S->ErstBa != 0) {
    XhciReloadErst (S, Bus);
  }
  if (S->EvtSegSize == 0 || S->EvtSegBase == 0) {
    return;
  }

  CsmWriteLe64 (Trb + 0, Param);
  CsmWriteLe32 (Trb + 8, Status);
  CsmWriteLe32 (Trb + 12, (Ctrl & ~1u) | (CSM_U32)(S->EvtRingCycle & 1u));

  Bus->DmaWrite (Bus->Ctx, S->EvtSegBase + (CSM_U64)S->EvtRingIdx * 16ULL, 16u, Trb);

  S->EvtRingIdx++;
  if (S->EvtRingIdx >= S->EvtSegSize) {
    S->EvtRingIdx    = 0;
    S->EvtRingCycle ^= 1u;
  }

  S->Iman   |= 0x01u;           // IP
  S->UsbSts |= XHCI_STS_EINT;   // EINT
  XhciUpdateIrq (S, Bus);
}

static CSM_U32
XhciBuildStringDesc (
  const char  *Ascii,
  CSM_U8      *Out,
  CSM_U32     Cap
  )
{
  CSM_SIZE  Len = CsmStrLen (Ascii);
  CSM_U32   DescLen;
  CSM_SIZE  I;

  if (Len > 60u) {
    Len = 60u;
  }
  DescLen = (CSM_U32)(2u + Len * 2u);
  if (DescLen > Cap) {
    return 0;
  }
  Out[0] = (CSM_U8)DescLen;
  Out[1] = 0x03u;  // String Descriptor
  for (I = 0; I < Len; I++) {
    Out[2u + I * 2u]      = (CSM_U8)Ascii[I];
    Out[2u + I * 2u + 1u] = 0x00u;
  }
  return DescLen;
}

static void
XhciPrepareUsbControl (
  CSM_XHCI_STATE  *S,
  CSM_XHCI_SLOT   *Slot
  )
{
  CSM_U8   BmReqType = Slot->SetupPkt[0];
  CSM_U8   BReq      = Slot->SetupPkt[1];
  CSM_U16  WVal      = CsmReadLe16 (Slot->SetupPkt + 2);
  CSM_U16  WLen      = CsmReadLe16 (Slot->SetupPkt + 6);
  CSM_U8   DevKind   = (Slot->RootPort >= 1u && Slot->RootPort <= CSM_XHCI_NUM_PORTS)
                       ? S->Ports[Slot->RootPort - 1u].DevKind
                       : XHCI_DEV_NONE;

  Slot->CtrlLen = 0;
  Slot->CtrlPos = 0;

  if ((BmReqType & 0x60u) == 0x00u) {
    // Standard USB Device/Interface/Endpoint Requests
    switch (BReq) {
      case 0x00u:  // GET_STATUS
        Slot->CtrlBuf[0] = 0x00u;
        Slot->CtrlBuf[1] = 0x00u;
        Slot->CtrlLen    = 2u;
        break;

      case 0x06u:  // GET_DESCRIPTOR
      {
        CSM_U8  DescType = (CSM_U8)((WVal >> 8) & 0xFFu);
        CSM_U8  DescIdx  = (CSM_U8)(WVal & 0xFFu);

        if (DescType == 0x01u) {
          const CSM_U8  *Src = (DevKind == XHCI_DEV_HID_KEYBOARD) ? sHidKbdDevDesc : sHidTabletDevDesc;
          CsmCopyMem (Slot->CtrlBuf, Src, 18u);
          Slot->CtrlLen = 18u;
        } else if (DescType == 0x02u) {
          const CSM_U8  *Src = (DevKind == XHCI_DEV_HID_KEYBOARD) ? sHidKbdCfgDesc : sHidTabletCfgDesc;
          CsmCopyMem (Slot->CtrlBuf, Src, 34u);
          Slot->CtrlLen = 34u;
        } else if (DescType == 0x03u) {
          if (DescIdx == 0u) {
            Slot->CtrlBuf[0] = 4u;
            Slot->CtrlBuf[1] = 0x03u;
            Slot->CtrlBuf[2] = 0x09u;  // en-US 0x0409
            Slot->CtrlBuf[3] = 0x04u;
            Slot->CtrlLen    = 4u;
          } else if (DescIdx == 1u) {
            Slot->CtrlLen = XhciBuildStringDesc ("Aurora Silicon", Slot->CtrlBuf, sizeof (Slot->CtrlBuf));
          } else if (DescIdx == 2u) {
            const char  *Prod = (DevKind == XHCI_DEV_HID_KEYBOARD)
                                ? "Aurora USB HID Keyboard"
                                : "Aurora USB HID Tablet";
            Slot->CtrlLen = XhciBuildStringDesc (Prod, Slot->CtrlBuf, sizeof (Slot->CtrlBuf));
          } else {
            const char  *Ser = (DevKind == XHCI_DEV_HID_KEYBOARD) ? "0002" : "0001";
            Slot->CtrlLen = XhciBuildStringDesc (Ser, Slot->CtrlBuf, sizeof (Slot->CtrlBuf));
          }
        } else if (DescType == 0x21u) {
          // HID Descriptor (embedded at offset 18 inside CfgDesc)
          const CSM_U8  *Src = (DevKind == XHCI_DEV_HID_KEYBOARD) ? (sHidKbdCfgDesc + 18) : (sHidTabletCfgDesc + 18);
          CsmCopyMem (Slot->CtrlBuf, Src, 9u);
          Slot->CtrlLen = 9u;
        } else if (DescType == 0x22u) {
          // HID Report Descriptor
          if (DevKind == XHCI_DEV_HID_KEYBOARD) {
            CsmCopyMem (Slot->CtrlBuf, sHidKbdReportDesc, sizeof (sHidKbdReportDesc));
            Slot->CtrlLen = (CSM_U32)sizeof (sHidKbdReportDesc);
          } else {
            CsmCopyMem (Slot->CtrlBuf, sHidTabletReportDesc, sizeof (sHidTabletReportDesc));
            Slot->CtrlLen = (CSM_U32)sizeof (sHidTabletReportDesc);
          }
        }
        break;
      }

      case 0x08u:  // GET_CONFIGURATION
        Slot->CtrlBuf[0] = Slot->Configuration;
        Slot->CtrlLen    = 1u;
        break;

      case 0x09u:  // SET_CONFIGURATION
        Slot->Configuration = (CSM_U8)(WVal & 0xFFu);
        break;

      case 0x0Au:  // GET_INTERFACE
        Slot->CtrlBuf[0] = 0u;
        Slot->CtrlLen    = 1u;
        break;

      default:
        break;
    }
  } else if ((BmReqType & 0x60u) == 0x20u) {
    // USB HID Class Requests
    switch (BReq) {
      case 0x01u:  // GET_REPORT
        if (DevKind == XHCI_DEV_HID_KEYBOARD) {
          CsmCopyMem (Slot->CtrlBuf, S->LastKbdReport, 8u);
          Slot->CtrlLen = 8u;
        } else {
          CsmCopyMem (Slot->CtrlBuf, S->LastTabletReport, 6u);
          Slot->CtrlLen = 6u;
        }
        break;
      case 0x02u:  // GET_IDLE
        Slot->CtrlBuf[0] = Slot->HidIdle;
        Slot->CtrlLen    = 1u;
        break;
      case 0x03u:  // GET_PROTOCOL
        Slot->CtrlBuf[0] = Slot->HidProtocol;
        Slot->CtrlLen    = 1u;
        break;
      case 0x0Au:  // SET_IDLE
        Slot->HidIdle = (CSM_U8)((WVal >> 8) & 0xFFu);
        break;
      case 0x0Bu:  // SET_PROTOCOL
        Slot->HidProtocol = (CSM_U8)(WVal & 0xFFu);
        break;
      default:
        break;
    }
  }

  if (Slot->CtrlLen > WLen) {
    Slot->CtrlLen = WLen;
  }
}

static void
XhciProcessEp0Ring (
  CSM_XHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U32               SlotId
  )
{
  CSM_XHCI_SLOT  *Slot;
  CSM_XHCI_EP    *Ep;
  CSM_U32        Steps = 0;

  if (SlotId == 0 || SlotId > CSM_XHCI_MAX_SLOTS || !Bus || !Bus->DmaRead) {
    return;
  }
  Slot = &S->Slots[SlotId];
  Ep   = &Slot->Ep[1];
  if (!Slot->Enabled || !Ep->Enabled || Ep->DeqPtr == 0) {
    return;
  }

  while (Steps < 64u) {
    CSM_U8   Trb[16];
    CSM_U64  TrbAddr = Ep->DeqPtr;
    CSM_U64  Param;
    CSM_U32  Status;
    CSM_U32  Ctrl;
    CSM_U32  Type;

    if (!Bus->DmaRead (Bus->Ctx, TrbAddr, 16u, Trb)) {
      break;
    }
    Param  = CsmReadLe64 (Trb + 0);
    Status = CsmReadLe32 (Trb + 8);
    Ctrl   = CsmReadLe32 (Trb + 12);

    if ((Ctrl & 1u) != (CSM_U32)(Ep->Cycle & 1u)) {
      break;  // Ring empty (cycle mismatch)
    }

    Type = (Ctrl >> 10) & 0x3Fu;
    if (Type == XHCI_TRB_LINK) {
      Ep->DeqPtr = Param & ~0xFULL;
      if (Ctrl & (1u << 1)) {  // Toggle Cycle
        Ep->Cycle ^= 1u;
      }
      Steps++;
      continue;
    }

    Ep->DeqPtr += 16ULL;

    if (Type == XHCI_TRB_SETUP) {
      CsmWriteLe64 (Slot->SetupPkt, Param);
      Slot->SetupValid = CSM_TRUE;
      XhciPrepareUsbControl (S, Slot);
    } else if (Type == XHCI_TRB_DATA) {
      CSM_U32   TrbLen = Status & 0x1FFFFu;
      CSM_BOOL  IsIn   = (Ctrl & (1u << 16)) != 0;
      CSM_U32   Rem    = 0;

      if (IsIn && Bus->DmaWrite) {
        CSM_U32  Avail = (Slot->CtrlLen > Slot->CtrlPos) ? (Slot->CtrlLen - Slot->CtrlPos) : 0u;
        CSM_U32  Copy  = CSM_MIN (TrbLen, Avail);
        if (Copy > 0) {
          Bus->DmaWrite (Bus->Ctx, Param, Copy, Slot->CtrlBuf + Slot->CtrlPos);
          Slot->CtrlPos += Copy;
        }
        Rem = TrbLen - Copy;
      }
      if ((Ctrl & (1u << 5)) != 0 || (Rem > 0 && (Ctrl & (1u << 2)) != 0)) {
        // IOC or ISP on short packet
        CSM_U32  Cc = (Rem > 0) ? XHCI_CC_SHORT_PKT : XHCI_CC_SUCCESS;
        XhciPostEvent (S, Bus, TrbAddr, (Cc << 24) | Rem,
                       (SlotId << 24) | (1u << 16) | (XHCI_TRB_XFER_EVT << 10));
      }
    } else if (Type == XHCI_TRB_STATUS || Type == XHCI_TRB_NORMAL || Type == XHCI_TRB_NOOP) {
      if (Ctrl & (1u << 5)) {  // IOC
        XhciPostEvent (S, Bus, TrbAddr, (XHCI_CC_SUCCESS << 24),
                       (SlotId << 24) | (1u << 16) | (XHCI_TRB_XFER_EVT << 10));
      }
    }
    Steps++;
  }
}

static void
XhciProcessEp1InRing (
  CSM_XHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U32               SlotId
  )
{
  CSM_XHCI_SLOT  *Slot;
  CSM_XHCI_EP    *Ep;
  CSM_U8         DevKind;
  CSM_U32        Steps = 0;

  if (SlotId == 0 || SlotId > CSM_XHCI_MAX_SLOTS || !Bus || !Bus->DmaRead || !Bus->DmaWrite) {
    return;
  }
  Slot = &S->Slots[SlotId];
  Ep   = &Slot->Ep[3];  // DCI 3 = EP1 IN
  if (!Slot->Enabled || !Ep->Enabled || Ep->DeqPtr == 0) {
    return;
  }
  if (Slot->RootPort < 1u || Slot->RootPort > CSM_XHCI_NUM_PORTS) {
    return;
  }
  DevKind = S->Ports[Slot->RootPort - 1u].DevKind;

  while (Steps < 16u) {
    CSM_U8        Trb[16];
    CSM_U64       TrbAddr = Ep->DeqPtr;
    CSM_U64       Param;
    CSM_U32       Status;
    CSM_U32       Ctrl;
    CSM_U32       Type;
    const CSM_U8  *RepData = (const CSM_U8 *)0;
    CSM_U32       RepLen   = 0;

    if (!Bus->DmaRead (Bus->Ctx, TrbAddr, 16u, Trb)) {
      break;
    }
    Param  = CsmReadLe64 (Trb + 0);
    Status = CsmReadLe32 (Trb + 8);
    Ctrl   = CsmReadLe32 (Trb + 12);

    if ((Ctrl & 1u) != (CSM_U32)(Ep->Cycle & 1u)) {
      break;
    }

    Type = (Ctrl >> 10) & 0x3Fu;
    if (Type == XHCI_TRB_LINK) {
      Ep->DeqPtr = Param & ~0xFULL;
      if (Ctrl & (1u << 1)) {
        Ep->Cycle ^= 1u;
      }
      Steps++;
      continue;
    }

    if (DevKind == XHCI_DEV_HID_TABLET) {
      if (S->TabletQCount == 0) {
        break;  // Wait for pointer movement
      }
      RepData = S->TabletQ[S->TabletQHead];
      RepLen  = 6u;
    } else if (DevKind == XHCI_DEV_HID_KEYBOARD) {
      if (S->KbdQCount == 0) {
        break;  // Wait for key event
      }
      RepData = S->KbdQ[S->KbdQHead];
      RepLen  = 8u;
    } else {
      break;
    }

    {
      CSM_U32  TrbLen = Status & 0x1FFFFu;
      CSM_U32  Copy   = CSM_MIN (TrbLen, RepLen);
      CSM_U32  Rem    = TrbLen - Copy;
      CSM_U32  Cc     = (Rem > 0) ? XHCI_CC_SHORT_PKT : XHCI_CC_SUCCESS;

      if (Copy > 0) {
        Bus->DmaWrite (Bus->Ctx, Param, Copy, RepData);
      }
      if (DevKind == XHCI_DEV_HID_TABLET) {
        S->TabletQHead = (S->TabletQHead + 1u) % CSM_XHCI_HID_QSIZE;
        S->TabletQCount--;
      } else {
        S->KbdQHead = (S->KbdQHead + 1u) % CSM_XHCI_HID_QSIZE;
        S->KbdQCount--;
      }
      Ep->DeqPtr += 16ULL;

      if ((Ctrl & (1u << 5)) != 0 || (Rem > 0 && (Ctrl & (1u << 2)) != 0)) {
        XhciPostEvent (S, Bus, TrbAddr, (Cc << 24) | Rem,
                       (SlotId << 24) | (3u << 16) | (XHCI_TRB_XFER_EVT << 10));
      }
    }
    Steps++;
  }
}

static void
XhciProcessCommandRing (
  CSM_XHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus
  )
{
  CSM_U32  Steps = 0;

  if (!Bus || !Bus->DmaRead || S->CmdRingPtr == 0) {
    return;
  }
  S->CmdRingRunning = CSM_TRUE;

  while (Steps < 64u) {
    CSM_U8   Trb[16];
    CSM_U64  TrbAddr = S->CmdRingPtr;
    CSM_U64  Param;
    CSM_U32  Ctrl;
    CSM_U32  Type;
    CSM_U32  SlotId;
    CSM_U32  Cc = XHCI_CC_SUCCESS;

    if (!Bus->DmaRead (Bus->Ctx, TrbAddr, 16u, Trb)) {
      break;
    }
    Param = CsmReadLe64 (Trb + 0);
    Ctrl  = CsmReadLe32 (Trb + 12);

    if ((Ctrl & 1u) != (CSM_U32)(S->CmdRingCycle & 1u)) {
      break;
    }

    Type   = (Ctrl >> 10) & 0x3Fu;
    SlotId = (Ctrl >> 24) & 0xFFu;

    if (Type == XHCI_TRB_LINK) {
      S->CmdRingPtr = Param & ~0xFULL;
      if (Ctrl & (1u << 1)) {
        S->CmdRingCycle ^= 1u;
      }
      Steps++;
      continue;
    }

    S->CmdRingPtr += 16ULL;

    switch (Type) {
      case XHCI_TRB_NOOP_CMD:
        Cc = XHCI_CC_SUCCESS;
        break;

      case XHCI_TRB_ENABLE_SLOT:
      {
        CSM_U32  MaxEn = (S->Config & 0xFFu);
        CSM_U32  Found = 0;
        CSM_U32  Idx;
        if (MaxEn == 0 || MaxEn > CSM_XHCI_MAX_SLOTS) {
          MaxEn = CSM_XHCI_MAX_SLOTS;
        }
        for (Idx = 1u; Idx <= MaxEn; Idx++) {
          if (!S->Slots[Idx].Enabled) {
            CsmZeroMem (&S->Slots[Idx], sizeof (S->Slots[Idx]));
            S->Slots[Idx].Enabled     = CSM_TRUE;
            S->Slots[Idx].SlotState   = 1u;  // Default
            S->Slots[Idx].HidProtocol = 1u;  // Report protocol
            Found                     = Idx;
            break;
          }
        }
        if (Found != 0) {
          SlotId = Found;
          Cc     = XHCI_CC_SUCCESS;
        } else {
          SlotId = 0;
          Cc     = XHCI_CC_NO_SLOTS;
        }
        break;
      }

      case XHCI_TRB_DISABLE_SLOT:
        if (SlotId >= 1u && SlotId <= CSM_XHCI_MAX_SLOTS && S->Slots[SlotId].Enabled) {
          CsmZeroMem (&S->Slots[SlotId], sizeof (S->Slots[SlotId]));
          Cc = XHCI_CC_SUCCESS;
        } else {
          Cc = XHCI_CC_SLOT_NOT_EN;
        }
        break;

      case XHCI_TRB_ADDR_DEV:
      {
        CSM_U8  InSlotCtx[32];
        CSM_U8  InEp0Ctx[32];
        CSM_U8  DcbaaEnt[8];
        if (SlotId < 1u || SlotId > CSM_XHCI_MAX_SLOTS || !S->Slots[SlotId].Enabled) {
          Cc = XHCI_CC_SLOT_NOT_EN;
          break;
        }
        if (Bus->DmaRead (Bus->Ctx, Param + 0x20ULL, 32u, InSlotCtx) &&
            Bus->DmaRead (Bus->Ctx, Param + 0x40ULL, 32u, InEp0Ctx))
        {
          CSM_XHCI_SLOT  *Sl = &S->Slots[SlotId];
          CSM_U32        Dw1 = CsmReadLe32 (InSlotCtx + 4);
          CSM_U64        Deq = CsmReadLe64 (InEp0Ctx + 8);
          CSM_U32        Bsr = (Ctrl >> 9) & 1u;

          Sl->RootPort        = (CSM_U8)((Dw1 >> 16) & 0xFFu);
          Sl->UsbAddr         = Bsr ? 0u : (CSM_U8)SlotId;
          Sl->SlotState       = Bsr ? 1u : 2u;  // Default or Addressed
          Sl->Ep[1].Enabled   = CSM_TRUE;
          Sl->Ep[1].State     = 1u;             // Running
          Sl->Ep[1].DeqPtr    = Deq & ~0xFULL;
          Sl->Ep[1].Cycle     = (CSM_U8)(Deq & 1u);
          Sl->Ep[1].MaxPacket = CsmReadLe16 (InEp0Ctx + 6);

          // Mirror updated Slot & EP0 contexts into Output Device Context via DCBAAP[SlotId]
          if (S->Dcbaap != 0 &&
              Bus->DmaRead (Bus->Ctx, (S->Dcbaap & ~0x3FULL) + (CSM_U64)SlotId * 8ULL, 8u, DcbaaEnt))
          {
            Sl->OutDevCtxGpa = CsmReadLe64 (DcbaaEnt) & ~0x3FULL;
            if (Sl->OutDevCtxGpa != 0 && Bus->DmaWrite) {
              CSM_U32  SlotDw3 = ((CSM_U32)Sl->SlotState << 27) | (CSM_U32)Sl->UsbAddr;
              CSM_U32  EpDw0   = (CsmReadLe32 (InEp0Ctx + 0) & ~0x07u) | 1u;
              CsmWriteLe32 (InSlotCtx + 12, SlotDw3);
              CsmWriteLe32 (InEp0Ctx + 0, EpDw0);
              Bus->DmaWrite (Bus->Ctx, Sl->OutDevCtxGpa + 0x00ULL, 32u, InSlotCtx);
              Bus->DmaWrite (Bus->Ctx, Sl->OutDevCtxGpa + 0x20ULL, 32u, InEp0Ctx);
            }
          }
          Cc = XHCI_CC_SUCCESS;
        }
        break;
      }

      case XHCI_TRB_CFG_EP:
      {
        CSM_U8  InCtrl[32];
        CSM_U8  InSlot[32];
        if (SlotId < 1u || SlotId > CSM_XHCI_MAX_SLOTS || !S->Slots[SlotId].Enabled) {
          Cc = XHCI_CC_SLOT_NOT_EN;
          break;
        }
        if (Bus->DmaRead (Bus->Ctx, Param, 32u, InCtrl) &&
            Bus->DmaRead (Bus->Ctx, Param + 0x20ULL, 32u, InSlot))
        {
          CSM_XHCI_SLOT  *Sl       = &S->Slots[SlotId];
          CSM_U32        DropFlags = CsmReadLe32 (InCtrl + 0);
          CSM_U32        AddFlags  = CsmReadLe32 (InCtrl + 4);
          CSM_U32        Dci;

          for (Dci = 2u; Dci < CSM_XHCI_MAX_EPS; Dci++) {
            if (DropFlags & (1u << Dci)) {
              Sl->Ep[Dci].Enabled = CSM_FALSE;
              Sl->Ep[Dci].State   = 0u;
            }
            if (AddFlags & (1u << Dci)) {
              CSM_U8  EpCtx[32];
              if (Bus->DmaRead (Bus->Ctx, Param + 0x20ULL + (CSM_U64)Dci * 0x20ULL, 32u, EpCtx)) {
                CSM_U64  Deq = CsmReadLe64 (EpCtx + 8);
                Sl->Ep[Dci].Enabled   = CSM_TRUE;
                Sl->Ep[Dci].State     = 1u;  // Running
                Sl->Ep[Dci].DeqPtr    = Deq & ~0xFULL;
                Sl->Ep[Dci].Cycle     = (CSM_U8)(Deq & 1u);
                Sl->Ep[Dci].MaxPacket = CsmReadLe16 (EpCtx + 6);
                if (Sl->OutDevCtxGpa != 0 && Bus->DmaWrite) {
                  CsmWriteLe32 (EpCtx + 0, (CsmReadLe32 (EpCtx + 0) & ~0x07u) | 1u);
                  Bus->DmaWrite (Bus->Ctx, Sl->OutDevCtxGpa + (CSM_U64)Dci * 0x20ULL, 32u, EpCtx);
                }
              }
            }
          }

          Sl->SlotState = 3u;  // Configured
          if (Sl->OutDevCtxGpa != 0 && Bus->DmaWrite) {
            CSM_U32  SlotDw3 = ((CSM_U32)Sl->SlotState << 27) | (CSM_U32)Sl->UsbAddr;
            CsmWriteLe32 (InSlot + 12, SlotDw3);
            Bus->DmaWrite (Bus->Ctx, Sl->OutDevCtxGpa + 0x00ULL, 32u, InSlot);
          }
          Cc = XHCI_CC_SUCCESS;
        }
        break;
      }

      case XHCI_TRB_EVAL_CTX:
      {
        CSM_U8  InSlot[32];
        CSM_U8  InEp0[32];
        if (SlotId >= 1u && SlotId <= CSM_XHCI_MAX_SLOTS && S->Slots[SlotId].Enabled) {
          CSM_XHCI_SLOT  *Sl = &S->Slots[SlotId];
          if (Sl->OutDevCtxGpa != 0 && Bus->DmaWrite) {
            if (Bus->DmaRead (Bus->Ctx, Param + 0x20ULL, 32u, InSlot)) {
              CsmWriteLe32 (InSlot + 12, ((CSM_U32)Sl->SlotState << 27) | (CSM_U32)Sl->UsbAddr);
              Bus->DmaWrite (Bus->Ctx, Sl->OutDevCtxGpa, 32u, InSlot);
            }
            if (Bus->DmaRead (Bus->Ctx, Param + 0x40ULL, 32u, InEp0)) {
              Sl->Ep[1].MaxPacket = CsmReadLe16 (InEp0 + 6);
              CsmWriteLe32 (InEp0 + 0, (CsmReadLe32 (InEp0 + 0) & ~0x07u) | 1u);
              Bus->DmaWrite (Bus->Ctx, Sl->OutDevCtxGpa + 0x20ULL, 32u, InEp0);
            }
          }
          Cc = XHCI_CC_SUCCESS;
        } else {
          Cc = XHCI_CC_SLOT_NOT_EN;
        }
        break;
      }

      case XHCI_TRB_RESET_EP:
      case XHCI_TRB_STOP_EP:
      {
        CSM_U32  Dci = (Ctrl >> 16) & 0x1Fu;
        if (SlotId >= 1u && SlotId <= CSM_XHCI_MAX_SLOTS && S->Slots[SlotId].Enabled && Dci < CSM_XHCI_MAX_EPS) {
          S->Slots[SlotId].Ep[Dci].State = (Type == XHCI_TRB_RESET_EP) ? 1u : 3u;
          Cc = XHCI_CC_SUCCESS;
        } else {
          Cc = XHCI_CC_SLOT_NOT_EN;
        }
        break;
      }

      case XHCI_TRB_SET_TR_DEQ:
      {
        CSM_U32  Dci = (Ctrl >> 16) & 0x1Fu;
        if (SlotId >= 1u && SlotId <= CSM_XHCI_MAX_SLOTS && S->Slots[SlotId].Enabled && Dci < CSM_XHCI_MAX_EPS) {
          S->Slots[SlotId].Ep[Dci].DeqPtr = Param & ~0xFULL;
          S->Slots[SlotId].Ep[Dci].Cycle  = (CSM_U8)(Param & 1u);
          S->Slots[SlotId].Ep[Dci].State  = 1u;
          Cc = XHCI_CC_SUCCESS;
        } else {
          Cc = XHCI_CC_SLOT_NOT_EN;
        }
        break;
      }

      case XHCI_TRB_RESET_DEV:
        if (SlotId >= 1u && SlotId <= CSM_XHCI_MAX_SLOTS && S->Slots[SlotId].Enabled) {
          S->Slots[SlotId].SlotState = 1u;
          S->Slots[SlotId].UsbAddr   = 0u;
          Cc = XHCI_CC_SUCCESS;
        } else {
          Cc = XHCI_CC_SLOT_NOT_EN;
        }
        break;

      default:
        Cc = XHCI_CC_SUCCESS;
        break;
    }

    XhciPostEvent (S, Bus, TrbAddr, (Cc << 24),
                   (SlotId << 24) | (XHCI_TRB_CMD_COMP << 10));
    Steps++;
  }
}

void
CsmXhciReset (
  CSM_XHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus
  )
{
  CSM_U8  SavedIrq;

  if (!S) {
    return;
  }
  SavedIrq = S->Irq;
  CsmZeroMem (S, sizeof (*S));
  S->Irq          = SavedIrq;
  S->UsbSts       = XHCI_STS_HCH;  // Halted after reset, CNR=0 (ready)
  S->EvtRingCycle = 1u;
  S->CmdRingCycle = 1u;

  // Port 1 (USB 2.0): Aurora USB HID Absolute Tablet attached (Full-Speed)
  S->Ports[0].DevKind = XHCI_DEV_HID_TABLET;
  S->Ports[0].PortSc  = XHCI_PORTSC_CCS | XHCI_PORTSC_PP | XHCI_PORTSC_SPD_FS |
                        (7u << 5) | XHCI_PORTSC_CSC;

  // Port 2 (USB 2.0): Aurora USB HID Boot Keyboard attached (Full-Speed)
  S->Ports[1].DevKind = XHCI_DEV_HID_KEYBOARD;
  S->Ports[1].PortSc  = XHCI_PORTSC_CCS | XHCI_PORTSC_PP | XHCI_PORTSC_SPD_FS |
                        (7u << 5) | XHCI_PORTSC_CSC;

  // Ports 3 & 4 (USB 3.0): Empty, powered, RxDetect (PLS=5)
  S->Ports[2].DevKind = XHCI_DEV_NONE;
  S->Ports[2].PortSc  = XHCI_PORTSC_PP | (5u << 5);
  S->Ports[3].DevKind = XHCI_DEV_NONE;
  S->Ports[3].PortSc  = XHCI_PORTSC_PP | (5u << 5);

  XhciUpdateIrq (S, Bus);
}

void
CsmXhciInit (
  CSM_XHCI_STATE  *S,
  CSM_U8          Irq
  )
{
  if (!S) {
    return;
  }
  CsmZeroMem (S, sizeof (*S));
  S->Irq = (Irq != 0) ? Irq : CSM_IRQ_XHCI;
  CsmXhciReset (S, (const CSM_AU_BUS_OPS *)0);
}

static CSM_U32
XhciReadReg32 (
  const CSM_XHCI_STATE  *S,
  CSM_U32               Off
  )
{
  // Capability Registers (0x0000..0x001F)
  if (Off < 0x20u) {
    switch (Off) {
      case 0x00u: return ((CSM_U32)XHCI_HCIVERSION << 16) | XHCI_CAPLENGTH;
      case 0x04u: return ((CSM_U32)CSM_XHCI_NUM_PORTS << 24) | (1u << 8) | CSM_XHCI_MAX_SLOTS;  // HCSPARAMS1
      case 0x08u: return 0x00000011u;  // HCSPARAMS2 (IST=1, ERSTMax=1)
      case 0x0Cu: return 0x00000000u;  // HCSPARAMS3
      case 0x10u: return (((XHCI_XECP_OFF >> 2) << 16) | 0x00000001u);  // HCCPARAMS1 (AC64=1, CSZ=0, xECP=0x500)
      case 0x14u: return XHCI_DBOFF;
      case 0x18u: return XHCI_RTSOFF;
      case 0x1Cu: return 0x00000000u;  // HCCPARAMS2
      default:    return 0;
    }
  }

  // Operational Registers (0x0040..0x007F)
  if (Off >= XHCI_CAPLENGTH && Off < XHCI_CAPLENGTH + 0x40u) {
    switch (Off - XHCI_CAPLENGTH) {
      case 0x00u: return S->UsbCmd;
      case 0x04u: return S->UsbSts;
      case 0x08u: return 0x00000001u;  // PAGESIZE = 4 KiB
      case 0x14u: return S->DnCtrl;
      case 0x18u: return (S->CmdRingRunning ? (1u << 3) : 0u);  // CRCR lo (ptr reads 0 per xHCI spec, CRR visible)
      case 0x1Cu: return 0u;
      case 0x30u: return (CSM_U32)(S->Dcbaap & 0xFFFFFFFFULL);
      case 0x34u: return (CSM_U32)(S->Dcbaap >> 32);
      case 0x38u: return S->Config;
      default:    return 0;
    }
  }

  // Port Register Set (0x0440..0x047F for 4 ports)
  if (Off >= XHCI_CAPLENGTH + 0x400u && Off < XHCI_CAPLENGTH + 0x400u + CSM_XHCI_NUM_PORTS * 0x10u) {
    CSM_U32  PIdx = (Off - (XHCI_CAPLENGTH + 0x400u)) / 0x10u;
    CSM_U32  Sub  = (Off - (XHCI_CAPLENGTH + 0x400u)) % 0x10u;
    switch (Sub) {
      case 0x00u: return S->Ports[PIdx].PortSc;
      case 0x04u: return S->Ports[PIdx].PortPmsc;
      case 0x08u: return S->Ports[PIdx].PortLi;
      case 0x0Cu: return S->Ports[PIdx].PortHlpmc;
      default:    return 0;
    }
  }

  // xECP Supported Protocol Extended Capabilities (0x0500..0x051F)
  if (Off >= XHCI_XECP_OFF && Off < XHCI_XECP_OFF + 0x20u) {
    switch (Off - XHCI_XECP_OFF) {
      // Cap 1: USB 2.0 (Ports 1..2), Next = +4 dwords (0x0510)
      case 0x00u: return 0x02000402u;  // RevMajor=2, RevMinor=0, Next=4, CapID=2
      case 0x04u: return 0x20425355u;  // "USB "
      case 0x08u: return 0x00000201u;  // PortCount=2, PortOffset=1
      case 0x0Cu: return 0x00000000u;
      // Cap 2: USB 3.0 (Ports 3..4), Next = 0
      case 0x10u: return 0x03000002u;  // RevMajor=3, RevMinor=0, Next=0, CapID=2
      case 0x14u: return 0x20425355u;  // "USB "
      case 0x18u: return 0x00000203u;  // PortCount=2, PortOffset=3
      case 0x1Cu: return 0x00000000u;
      default:    return 0;
    }
  }

  // Runtime Registers (0x1000..0x103F)
  if (Off == XHCI_RTSOFF) {
    return S->MfIndex & 0x3FFFu;
  }
  if (Off >= XHCI_RTSOFF + 0x20u && Off < XHCI_RTSOFF + 0x40u) {
    switch (Off - (XHCI_RTSOFF + 0x20u)) {
      case 0x00u: return S->Iman;
      case 0x04u: return S->Imod;
      case 0x08u: return S->ErstSz;
      case 0x10u: return (CSM_U32)(S->ErstBa & 0xFFFFFFFFULL);
      case 0x14u: return (CSM_U32)(S->ErstBa >> 32);
      case 0x18u: return (CSM_U32)(S->Erdp & 0xFFFFFFFFULL);
      case 0x1Cu: return (CSM_U32)(S->Erdp >> 32);
      default:    return 0;
    }
  }

  return 0;
}

CSM_U64
CsmXhciMmioRead (
  CSM_XHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U32               Off,
  CSM_U32               Size
  )
{
  (void)Bus;
  if (!S) {
    return 0xFFFFFFFFFFFFFFFFULL;
  }
  if (Size == 8u && (Off & 7u) == 0) {
    CSM_U64  Lo = XhciReadReg32 (S, Off);
    CSM_U64  Hi = XhciReadReg32 (S, Off + 4u);
    return Lo | (Hi << 32);
  }
  {
    CSM_U32  Val   = XhciReadReg32 (S, Off & ~3u);
    CSM_U32  Shift = (Off & 3u) * 8u;
    if (Size == 1u) {
      return (Val >> Shift) & 0xFFu;
    }
    if (Size == 2u) {
      return (Val >> Shift) & 0xFFFFu;
    }
    return Val;
  }
}

static void
XhciWriteReg32 (
  CSM_XHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U32               Off,
  CSM_U32               Val
  )
{
  // Operational Registers
  if (Off >= XHCI_CAPLENGTH && Off < XHCI_CAPLENGTH + 0x40u) {
    switch (Off - XHCI_CAPLENGTH) {
      case 0x00u:  // USBCMD
        if (Val & XHCI_CMD_HCRST) {
          CsmXhciReset (S, Bus);
          return;
        }
        S->UsbCmd = Val & ~XHCI_CMD_HCRST;
        if (Val & XHCI_CMD_RS) {
          S->UsbSts &= ~XHCI_STS_HCH;
        } else {
          S->UsbSts        |= XHCI_STS_HCH;
          S->CmdRingRunning = CSM_FALSE;
        }
        XhciUpdateIrq (S, Bus);
        return;

      case 0x04u:  // USBSTS (RW1C on EINT/PCD/HSE)
        S->UsbSts &= ~(Val & (XHCI_STS_EINT | XHCI_STS_PCD | (1u << 2)));
        XhciUpdateIrq (S, Bus);
        return;

      case 0x14u: S->DnCtrl = Val; return;

      case 0x18u:  // CRCR Lo
        if (Val & 0x06u) {
          // Command Stop (CS) or Command Abort (CA)
          S->CmdRingRunning = CSM_FALSE;
          XhciPostEvent (S, Bus, S->CmdRingPtr, (XHCI_CC_CMD_STOPPED << 24),
                         (XHCI_TRB_CMD_COMP << 10));
        } else {
          S->Crcr         = (S->Crcr & 0xFFFFFFFF00000000ULL) | (CSM_U64)Val;
          S->CmdRingPtr   = S->Crcr & ~0x3FULL;
          S->CmdRingCycle = (CSM_U8)(Val & 1u);
        }
        return;

      case 0x1Cu:  // CRCR Hi
        S->Crcr       = (S->Crcr & 0x00000000FFFFFFFFULL) | ((CSM_U64)Val << 32);
        S->CmdRingPtr = S->Crcr & ~0x3FULL;
        return;

      case 0x30u: S->Dcbaap = (S->Dcbaap & 0xFFFFFFFF00000000ULL) | (CSM_U64)(Val & ~0x3Fu); return;
      case 0x34u: S->Dcbaap = (S->Dcbaap & 0x00000000FFFFFFFFULL) | ((CSM_U64)Val << 32); return;
      case 0x38u: S->Config = Val & 0xFFu; return;
      default:    return;
    }
  }

  // Port Register Set (0x0440..0x047F)
  if (Off >= XHCI_CAPLENGTH + 0x400u && Off < XHCI_CAPLENGTH + 0x400u + CSM_XHCI_NUM_PORTS * 0x10u) {
    CSM_U32  PIdx = (Off - (XHCI_CAPLENGTH + 0x400u)) / 0x10u;
    CSM_U32  Sub  = (Off - (XHCI_CAPLENGTH + 0x400u)) % 0x10u;
    if (Sub == 0x00u) {
      CSM_XHCI_PORT  *P = &S->Ports[PIdx];
      // W1C status change bits
      P->PortSc &= ~(Val & XHCI_PORTSC_W1C_MASK);
      // PED is RW1CS (writing 1 disables port)
      if (Val & XHCI_PORTSC_PED) {
        P->PortSc &= ~XHCI_PORTSC_PED;
      }
      // Port Power
      if (Val & XHCI_PORTSC_PP) {
        P->PortSc |= XHCI_PORTSC_PP;
      } else {
        P->PortSc &= ~XHCI_PORTSC_PP;
      }
      // Port Reset (PR): completes immediately for attached virtual USB HID devices!
      if ((Val & XHCI_PORTSC_PR) != 0 && P->DevKind != XHCI_DEV_NONE) {
        P->PortSc &= ~(XHCI_PORTSC_PR | XHCI_PORTSC_PLS_MASK);
        P->PortSc |= XHCI_PORTSC_PED | XHCI_PORTSC_PRC;  // Enabled, PLS=U0(0), Reset Change
        S->UsbSts |= XHCI_STS_PCD;
        if ((S->UsbCmd & XHCI_CMD_RS) != 0) {
          XhciPostEvent (S, Bus, ((CSM_U64)(PIdx + 1u) << 24),
                         (XHCI_CC_SUCCESS << 24), (XHCI_TRB_PORT_CHG << 10));
        }
      }
    } else if (Sub == 0x04u) {
      S->Ports[PIdx].PortPmsc = Val;
    } else if (Sub == 0x0Cu) {
      S->Ports[PIdx].PortHlpmc = Val;
    }
    return;
  }

  // Runtime Interrupter 0 (0x1020..0x103F)
  if (Off >= XHCI_RTSOFF + 0x20u && Off < XHCI_RTSOFF + 0x40u) {
    switch (Off - (XHCI_RTSOFF + 0x20u)) {
      case 0x00u:  // IMAN (bit 0 IP is RW1C, bit 1 IE is RW)
        if (Val & 0x01u) {
          S->Iman &= ~0x01u;
        }
        S->Iman = (S->Iman & ~0x02u) | (Val & 0x02u);
        XhciUpdateIrq (S, Bus);
        return;
      case 0x04u: S->Imod   = Val; return;
      case 0x08u: S->ErstSz = Val & 0xFFFFu; return;
      case 0x10u:
        S->ErstBa = (S->ErstBa & 0xFFFFFFFF00000000ULL) | (CSM_U64)(Val & ~0x3Fu);
        XhciReloadErst (S, Bus);
        return;
      case 0x14u:
        S->ErstBa = (S->ErstBa & 0x00000000FFFFFFFFULL) | ((CSM_U64)Val << 32);
        XhciReloadErst (S, Bus);
        return;
      case 0x18u:
        S->Erdp = (S->Erdp & 0xFFFFFFFF00000000ULL) | (CSM_U64)(Val & ~0x08u);
        if (Val & 0x08u) {
          S->Erdp &= ~0x08ULL;  // W1C EHB
        }
        return;
      case 0x1Cu:
        S->Erdp = (S->Erdp & 0x00000000FFFFFFFFULL) | ((CSM_U64)Val << 32);
        return;
      default:
        return;
    }
  }

  // Doorbell Array (0x2000..0x20FF)
  if (Off >= XHCI_DBOFF && Off < XHCI_DBOFF + (CSM_XHCI_MAX_SLOTS + 1u) * 4u) {
    CSM_U32  DbIdx  = (Off - XHCI_DBOFF) >> 2;
    CSM_U32  Target = Val & 0xFFu;
    if (DbIdx == 0u) {
      XhciProcessCommandRing (S, Bus);
    } else if (DbIdx <= CSM_XHCI_MAX_SLOTS) {
      if (Target == 1u) {
        XhciProcessEp0Ring (S, Bus, DbIdx);
      } else if (Target == 3u) {
        XhciProcessEp1InRing (S, Bus, DbIdx);
      }
    }
  }
}

void
CsmXhciMmioWrite (
  CSM_XHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U32               Off,
  CSM_U32               Size,
  CSM_U64               Val
  )
{
  if (!S) {
    return;
  }
  if (Size == 8u && (Off & 7u) == 0) {
    XhciWriteReg32 (S, Bus, Off, (CSM_U32)(Val & 0xFFFFFFFFULL));
    XhciWriteReg32 (S, Bus, Off + 4u, (CSM_U32)(Val >> 32));
    return;
  }
  XhciWriteReg32 (S, Bus, Off & ~3u, (CSM_U32)(Val & 0xFFFFFFFFULL));
}

void
CsmXhciTick (
  CSM_XHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U64               DeltaNs
  )
{
  CSM_U32  SlotId;

  if (!S || (S->UsbCmd & XHCI_CMD_RS) == 0 || DeltaNs == 0) {
    return;
  }

  // MFINDEX increments every 125 us (8 kHz microframe)
  {
    CSM_U64  TotalNs = S->MfFracNs + DeltaNs;
    CSM_U64  Steps   = TotalNs / 125000ULL;
    S->MfIndex       = (S->MfIndex + (CSM_U32)Steps) & 0x3FFFu;
    S->MfFracNs      = TotalNs % 125000ULL;
  }

  // Drain any queued HID reports if EP1 IN TRBs are waiting
  if (S->TabletQCount > 0 || S->KbdQCount > 0) {
    for (SlotId = 1u; SlotId <= CSM_XHCI_MAX_SLOTS; SlotId++) {
      if (S->Slots[SlotId].Enabled && S->Slots[SlotId].Ep[3].Enabled) {
        XhciProcessEp1InRing (S, Bus, SlotId);
      }
    }
  }
}

void
CsmXhciFeedTablet (
  CSM_XHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U16               AbsX,
  CSM_U16               AbsY,
  CSM_U8                Buttons,
  CSM_S8                Wheel
  )
{
  CSM_U8   Rep[6];
  CSM_U32  SlotId;

  if (!S) {
    return;
  }
  if (AbsX > 32767u) { AbsX = 32767u; }
  if (AbsY > 32767u) { AbsY = 32767u; }

  Rep[0] = (CSM_U8)(Buttons & 0x07u);
  CsmWriteLe16 (Rep + 1, AbsX);
  CsmWriteLe16 (Rep + 3, AbsY);
  Rep[5] = (CSM_U8)Wheel;
  CsmCopyMem (S->LastTabletReport, Rep, 6u);

  if (S->TabletQCount >= CSM_XHCI_HID_QSIZE) {
    // Drop oldest report to keep pointer responsive
    S->TabletQHead = (S->TabletQHead + 1u) % CSM_XHCI_HID_QSIZE;
    S->TabletQCount--;
  }
  CsmCopyMem (S->TabletQ[S->TabletQTail], Rep, 6u);
  S->TabletQTail = (S->TabletQTail + 1u) % CSM_XHCI_HID_QSIZE;
  S->TabletQCount++;

  if (Bus) {
    for (SlotId = 1u; SlotId <= CSM_XHCI_MAX_SLOTS; SlotId++) {
      if (S->Slots[SlotId].Enabled && S->Slots[SlotId].RootPort == 1u &&
          S->Slots[SlotId].Ep[3].Enabled)
      {
        XhciProcessEp1InRing (S, Bus, SlotId);
      }
    }
  }
}

void
CsmXhciFeedKeyboard (
  CSM_XHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U8                Modifiers,
  const CSM_U8          Keys[6]
  )
{
  CSM_U8   Rep[8];
  CSM_U32  SlotId;

  if (!S) {
    return;
  }
  Rep[0] = Modifiers;
  Rep[1] = 0u;
  if (Keys) {
    CsmCopyMem (Rep + 2, Keys, 6u);
  } else {
    CsmZeroMem (Rep + 2, 6u);
  }
  CsmCopyMem (S->LastKbdReport, Rep, 8u);

  if (S->KbdQCount >= CSM_XHCI_HID_QSIZE) {
    S->KbdQHead = (S->KbdQHead + 1u) % CSM_XHCI_HID_QSIZE;
    S->KbdQCount--;
  }
  CsmCopyMem (S->KbdQ[S->KbdQTail], Rep, 8u);
  S->KbdQTail = (S->KbdQTail + 1u) % CSM_XHCI_HID_QSIZE;
  S->KbdQCount++;

  if (Bus) {
    for (SlotId = 1u; SlotId <= CSM_XHCI_MAX_SLOTS; SlotId++) {
      if (S->Slots[SlotId].Enabled && S->Slots[SlotId].RootPort == 2u &&
          S->Slots[SlotId].Ep[3].Enabled)
      {
        XhciProcessEp1InRing (S, Bus, SlotId);
      }
    }
  }
}

// ===========================================================================
// 4. Intel PIIX3 UHCI USB 1.1 Host Controller (PCI 00:01.2, 8086:7020)
// ===========================================================================

static void
UhciUpdateIrq (
  CSM_UHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus
  )
{
  CSM_BOOL  Want = ((S->UsbSts & 0x001Fu) != 0) && ((S->UsbIntr & 0x000Fu) != 0);

  if (Bus && Bus->SetIrq) {
    if (Want != S->IrqAsserted || Want) {
      S->IrqAsserted = Want;
      Bus->SetIrq (Bus->Ctx, S->Irq, Want);
    }
  } else {
    S->IrqAsserted = Want;
  }
}

static void
UhciReset (
  CSM_UHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus
  )
{
  CSM_U8  SavedIrq = S->Irq;

  CsmZeroMem (S, sizeof (*S));
  S->Irq       = SavedIrq;
  S->UsbSts    = 0x0020u;  // HCH (Halted)
  S->SofMod    = 0x40u;
  S->PortSc[0] = 0x0080u;  // Bit 7 always 1 per UHCI spec
  S->PortSc[1] = 0x0080u;
  UhciUpdateIrq (S, Bus);
}

void
CsmUhciInit (
  CSM_UHCI_STATE  *S,
  CSM_U8          Irq
  )
{
  if (!S) {
    return;
  }
  CsmZeroMem (S, sizeof (*S));
  S->Irq = (Irq != 0) ? Irq : CSM_IRQ_UHCI;
  UhciReset (S, (const CSM_AU_BUS_OPS *)0);
}

CSM_U32
CsmUhciIoRead (
  CSM_UHCI_STATE  *S,
  CSM_U16         Off,
  CSM_U32         Size
  )
{
  CSM_U32  Val = 0;

  if (!S) {
    return 0xFFFFFFFFu;
  }
  switch (Off & 0x1Eu) {
    case 0x00u: Val = S->UsbCmd;    break;
    case 0x02u: Val = S->UsbSts;    break;
    case 0x04u: Val = S->UsbIntr;   break;
    case 0x06u: Val = S->FrNum & 0x07FFu; break;
    case 0x08u: Val = (Size == 4u) ? S->FrBaseAdd : (S->FrBaseAdd & 0xFFFFu); break;
    case 0x0Au: Val = (S->FrBaseAdd >> 16) & 0xFFFFu; break;
    case 0x0Cu: Val = S->SofMod;    break;
    case 0x10u: Val = S->PortSc[0] | 0x0080u; break;
    case 0x12u: Val = S->PortSc[1] | 0x0080u; break;
    default:    Val = 0xFFFFu;      break;
  }
  if (Size == 1u) {
    return (Val >> ((Off & 1u) * 8u)) & 0xFFu;
  }
  if (Size == 2u) {
    return Val & 0xFFFFu;
  }
  return Val;
}

void
CsmUhciIoWrite (
  CSM_UHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U16               Off,
  CSM_U32               Size,
  CSM_U32               Val
  )
{
  if (!S) {
    return;
  }
  switch (Off & 0x1Eu) {
    case 0x00u:  // USBCMD
      if (Val & 0x0002u) {  // HCRESET
        UhciReset (S, Bus);
        return;
      }
      if (Val & 0x0004u) {  // GRESET
        S->PortSc[0] = 0x0080u;
        S->PortSc[1] = 0x0080u;
      }
      S->UsbCmd = (CSM_U16)(Val & 0x00FDu);
      if (S->UsbCmd & 0x0001u) {
        S->UsbSts &= (CSM_U16)(~0x0020u);  // Clear HCH when RS=1
      } else {
        S->UsbSts |= 0x0020u;              // Set HCH when RS=0
      }
      break;

    case 0x02u:  // USBSTS (W1C bits 4:0)
      S->UsbSts &= (CSM_U16)(~(Val & 0x001Fu));
      UhciUpdateIrq (S, Bus);
      break;

    case 0x04u:  // USBINTR
      S->UsbIntr = (CSM_U16)(Val & 0x000Fu);
      UhciUpdateIrq (S, Bus);
      break;

    case 0x06u:  // FRNUM
      S->FrNum = (CSM_U16)(Val & 0x07FFu);
      break;

    case 0x08u:  // FRBASEADD
      if (Size == 4u) {
        S->FrBaseAdd = Val & 0xFFFFF000u;
      } else {
        S->FrBaseAdd = (S->FrBaseAdd & 0xFFFF0000u) | (Val & 0xF000u);
      }
      break;

    case 0x0Au:
      S->FrBaseAdd = (S->FrBaseAdd & 0x0000FFFFu) | ((Val & 0xFFFFu) << 16);
      break;

    case 0x0Cu:  // SOFMOD
      S->SofMod = (CSM_U8)(Val & 0x7Fu);
      break;

    case 0x10u:  // PORTSC1
    case 0x12u:  // PORTSC2
    {
      CSM_U32  PIdx = ((Off & 0x1Eu) == 0x12u) ? 1u : 0u;
      CSM_U16  Cur  = S->PortSc[PIdx];
      Cur &= (CSM_U16)(~(Val & 0x000Au));              // W1C bits 1 (CSC) & 3 (PEDC)
      Cur  = (CSM_U16)((Cur & ~0x1244u) | (Val & 0x1244u) | 0x0080u);
      S->PortSc[PIdx] = Cur;
      break;
    }

    default:
      break;
  }
}

void
CsmUhciTick (
  CSM_UHCI_STATE        *S,
  const CSM_AU_BUS_OPS  *Bus,
  CSM_U64               DeltaNs
  )
{
  (void)Bus;
  if (!S || (S->UsbCmd & 0x0001u) == 0 || DeltaNs == 0) {
    return;
  }
  {
    CSM_U64  TotalNs = S->FrFracNs + DeltaNs;
    CSM_U64  Ms      = TotalNs / 1000000ULL;
    S->FrNum         = (CSM_U16)((S->FrNum + (CSM_U32)Ms) & 0x07FFu);
    S->FrFracNs      = TotalNs % 1000000ULL;
  }
}
