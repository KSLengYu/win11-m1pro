/** @file
  Aurora CSM - Intel 82540EM (e1000) Gigabit Ethernet NIC & Real Wire-Level
  RFC-Compliant PXE Network Boot Stack (DHCP -> ARP -> TFTP + Option ROM/UNDI).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AuroraCsmNetPxe.h"

// ---------------------------------------------------------------------------
// Portable Byte-Order, Checksum & String Helpers (Zero libc dependencies)
// ---------------------------------------------------------------------------

static inline CSM_U16
NetReadBe16 (
  const void  *P
  )
{
  const CSM_U8  *B = (const CSM_U8 *)P;
  return (CSM_U16)(((CSM_U16)B[0] << 8) | (CSM_U16)B[1]);
}

static inline CSM_U32
NetReadBe32 (
  const void  *P
  )
{
  const CSM_U8  *B = (const CSM_U8 *)P;
  return ((CSM_U32)B[0] << 24) | ((CSM_U32)B[1] << 16) |
         ((CSM_U32)B[2] << 8) | (CSM_U32)B[3];
}

static inline void
NetWriteBe16 (
  void     *P,
  CSM_U16  V
  )
{
  CSM_U8  *B = (CSM_U8 *)P;
  B[0] = (CSM_U8)((V >> 8) & 0xFFu);
  B[1] = (CSM_U8)(V & 0xFFu);
}

static inline void
NetWriteBe32 (
  void     *P,
  CSM_U32  V
  )
{
  CSM_U8  *B = (CSM_U8 *)P;
  B[0] = (CSM_U8)((V >> 24) & 0xFFu);
  B[1] = (CSM_U8)((V >> 16) & 0xFFu);
  B[2] = (CSM_U8)((V >> 8) & 0xFFu);
  B[3] = (CSM_U8)(V & 0xFFu);
}

static CSM_U8
NetToLower (
  CSM_U8  C
  )
{
  if (C >= 'A' && C <= 'Z') {
    return (CSM_U8)(C + ('a' - 'A'));
  }
  return C;
}

static CSM_BOOL
NetStrEqCI (
  const char  *A,
  const char  *B
  )
{
  CSM_SIZE  I = 0;

  if (!A || !B) {
    return CSM_FALSE;
  }
  while (A[I] != '\0' && B[I] != '\0') {
    if (NetToLower ((CSM_U8)A[I]) != NetToLower ((CSM_U8)B[I])) {
      return CSM_FALSE;
    }
    I++;
  }
  return A[I] == B[I];
}

static CSM_U32
NetParseDecimal (
  const char  *S
  )
{
  CSM_U32  Val = 0;

  if (!S) {
    return 0;
  }
  while (*S >= '0' && *S <= '9') {
    Val = Val * 10u + (CSM_U32)(*S - '0');
    S++;
  }
  return Val;
}

static CSM_U32
NetFormatDecimal (
  char     *Out,
  CSM_U32  Cap,
  CSM_U32  Val
  )
{
  char     Tmp[16];
  CSM_U32  N = 0;
  CSM_U32  I;

  if (!Out || Cap < 2u) {
    return 0;
  }
  if (Val == 0) {
    Out[0] = '0';
    Out[1] = '\0';
    return 1u;
  }
  while (Val > 0 && N < sizeof (Tmp)) {
    Tmp[N++] = (char)('0' + (Val % 10u));
    Val     /= 10u;
  }
  if (N + 1u > Cap) {
    N = Cap - 1u;
  }
  for (I = 0; I < N; I++) {
    Out[I] = Tmp[N - 1u - I];
  }
  Out[N] = '\0';
  return N;
}

static CSM_BOOL
NetParseIpv4Str (
  const char  *S,
  CSM_U32     Len,
  CSM_U32     *IpOut
  )
{
  CSM_U32  Octet = 0;
  CSM_U32  Ip    = 0;
  CSM_U32  Parts = 0;
  CSM_U32  Digs  = 0;
  CSM_U32  I;

  if (!S || !IpOut || Len == 0) {
    return CSM_FALSE;
  }
  for (I = 0; I <= Len; I++) {
    char  C = (I < Len) ? S[I] : '\0';
    if (C >= '0' && C <= '9') {
      Octet = Octet * 10u + (CSM_U32)(C - '0');
      if (Octet > 255u) {
        return CSM_FALSE;
      }
      Digs++;
    } else if (C == '.' || C == '\0') {
      if (Digs == 0 || Parts >= 4u) {
        return CSM_FALSE;
      }
      Ip = (Ip << 8) | Octet;
      Parts++;
      Octet = 0;
      Digs  = 0;
      if (C == '\0') {
        break;
      }
    } else {
      return CSM_FALSE;
    }
  }
  if (Parts != 4u) {
    return CSM_FALSE;
  }
  *IpOut = Ip;
  return CSM_TRUE;
}

static CSM_U32
NetFormatIpv4Str (
  char     *Out,
  CSM_U32  Cap,
  CSM_U32  Ip
  )
{
  CSM_U32  Pos = 0;
  CSM_U32  I;

  for (I = 0; I < 4u; I++) {
    CSM_U32  Byte = (Ip >> (24u - I * 8u)) & 0xFFu;
    if (I > 0 && Pos + 1u < Cap) {
      Out[Pos++] = '.';
    }
    Pos += NetFormatDecimal (Out + Pos, (Cap > Pos) ? (Cap - Pos) : 0u, Byte);
  }
  return Pos;
}

// RFC 1071 16-bit one's complement Internet checksum accumulator
static CSM_U32
NetCsumPartial (
  const CSM_U8  *Buf,
  CSM_U32       Len,
  CSM_U32       Sum
  )
{
  CSM_U32  I = 0;

  while (I + 1u < Len) {
    Sum += ((CSM_U32)Buf[I] << 8) | (CSM_U32)Buf[I + 1u];
    I   += 2u;
  }
  if (I < Len) {
    Sum += ((CSM_U32)Buf[I] << 8);
  }
  return Sum;
}

static CSM_U16
NetCsumFinish (
  CSM_U32  Sum
  )
{
  while ((Sum >> 16) != 0) {
    Sum = (Sum & 0xFFFFu) + (Sum >> 16);
  }
  return (CSM_U16)(~Sum & 0xFFFFu);
}

static CSM_U16
NetIpv4Csum (
  const CSM_U8  *Hdr,
  CSM_U32       Len
  )
{
  return NetCsumFinish (NetCsumPartial (Hdr, Len, 0));
}

static CSM_U16
NetUdpIpv4Csum (
  CSM_U32       SrcIp,
  CSM_U32       DstIp,
  const CSM_U8  *UdpPkt,
  CSM_U32       UdpLen
  )
{
  CSM_U32  Sum = 0;
  CSM_U16  Csum;

  Sum += (SrcIp >> 16) & 0xFFFFu;
  Sum += SrcIp & 0xFFFFu;
  Sum += (DstIp >> 16) & 0xFFFFu;
  Sum += DstIp & 0xFFFFu;
  Sum += 17u;     // IPPROTO_UDP
  Sum += UdpLen;
  Sum  = NetCsumPartial (UdpPkt, UdpLen, Sum);
  Csum = NetCsumFinish (Sum);
  return (Csum == 0) ? 0xFFFFu : Csum;
}

// IEEE 802.3 Ethernet FCS CRC32 (little-endian output)
static CSM_U32
NetEthernetCrc32 (
  const CSM_U8  *Data,
  CSM_U32       Len
  )
{
  CSM_U32  Crc = 0xFFFFFFFFu;
  CSM_U32  I;
  CSM_U32  B;

  for (I = 0; I < Len; I++) {
    Crc ^= (CSM_U32)Data[I];
    for (B = 0; B < 8u; B++) {
      if ((Crc & 1u) != 0) {
        Crc = (Crc >> 1) ^ 0xEDB88320u;
      } else {
        Crc >>= 1;
      }
    }
  }
  return ~Crc;
}

// ---------------------------------------------------------------------------
// Intel 82540EM Gigabit Ethernet Controller (e1000) Register Offsets & Bits
// ---------------------------------------------------------------------------
#define E1000_REG_CTRL      0x0000u
#define E1000_REG_CTRL_DUP  0x0004u
#define E1000_REG_STATUS    0x0008u
#define E1000_REG_EECD      0x0010u
#define E1000_REG_EERD      0x0014u
#define E1000_REG_CTRL_EXT  0x0018u
#define E1000_REG_MDIC      0x0020u
#define E1000_REG_FCAL      0x0028u
#define E1000_REG_FCAH      0x002Cu
#define E1000_REG_FCT       0x0030u
#define E1000_REG_VET       0x0038u
#define E1000_REG_ICR       0x00C0u
#define E1000_REG_ITR       0x00C4u
#define E1000_REG_ICS       0x00C8u
#define E1000_REG_IMS       0x00D0u
#define E1000_REG_IMC       0x00D8u
#define E1000_REG_RCTL      0x0100u
#define E1000_REG_FCTTV     0x0170u
#define E1000_REG_TCTL      0x0400u
#define E1000_REG_TIPG      0x0410u
#define E1000_REG_LEDCTL    0x0E00u
#define E1000_REG_PBA       0x1000u
#define E1000_REG_RDBAL     0x2800u
#define E1000_REG_RDBAH     0x2804u
#define E1000_REG_RDLEN     0x2808u
#define E1000_REG_RDH       0x2810u
#define E1000_REG_RDT       0x2818u
#define E1000_REG_RDTR      0x2820u
#define E1000_REG_RXDCTL    0x2828u
#define E1000_REG_RADV      0x282Cu
#define E1000_REG_TDBAL     0x3800u
#define E1000_REG_TDBAH     0x3804u
#define E1000_REG_TDLEN     0x3808u
#define E1000_REG_TDH       0x3810u
#define E1000_REG_TDT       0x3818u
#define E1000_REG_TIDV      0x3820u
#define E1000_REG_TXDCTL    0x3828u
#define E1000_REG_TADV      0x382Cu
#define E1000_REG_RXCSUM    0x5000u
#define E1000_REG_MTA_BASE  0x5200u
#define E1000_REG_RA_BASE   0x5400u
#define E1000_REG_VFTA_BASE 0x5600u
#define E1000_REG_MANC      0x5820u
#define E1000_REG_SWSM      0x5B50u

// Legacy 82542/82540 ring register aliases
#define E1000_REG_RDBAL_OLD 0x0110u
#define E1000_REG_RDBAH_OLD 0x0114u
#define E1000_REG_RDLEN_OLD 0x0118u
#define E1000_REG_RDH_OLD   0x0120u
#define E1000_REG_RDT_OLD   0x0128u
#define E1000_REG_TDBAL_OLD 0x0420u
#define E1000_REG_TDBAH_OLD 0x0424u
#define E1000_REG_TDLEN_OLD 0x0428u
#define E1000_REG_TDH_OLD   0x0430u
#define E1000_REG_TDT_OLD   0x0438u

// Statistics registers
#define E1000_REG_GPRC      0x4074u
#define E1000_REG_BPRC      0x4078u
#define E1000_REG_MPRC      0x407Cu
#define E1000_REG_GPTC      0x4080u
#define E1000_REG_GORCL     0x4088u
#define E1000_REG_GORCH     0x408Cu
#define E1000_REG_GOTCL     0x4090u
#define E1000_REG_GOTCH     0x4094u
#define E1000_REG_TPR       0x40D0u
#define E1000_REG_TPT       0x40D4u
#define E1000_REG_TORL      0x40C0u
#define E1000_REG_TORH      0x40C4u
#define E1000_REG_TOTL      0x40C8u
#define E1000_REG_TOTH      0x40CCu

// CTRL bits
#define E1000_CTRL_FD       (1u << 0)
#define E1000_CTRL_ASDE     (1u << 5)
#define E1000_CTRL_SLU      (1u << 6)
#define E1000_CTRL_SPEED_1K (2u << 8)
#define E1000_CTRL_RST      (1u << 26)
#define E1000_CTRL_PHY_RST  (1u << 31)

// STATUS values
#define E1000_STATUS_LINK_UP   0x80080783u
#define E1000_STATUS_LINK_DOWN 0x80080781u

// EECD bits (93C46 Microwire)
#define E1000_EECD_SK       (1u << 0)
#define E1000_EECD_CS       (1u << 1)
#define E1000_EECD_DI       (1u << 2)
#define E1000_EECD_DO       (1u << 3)
#define E1000_EECD_REQ      (1u << 6)
#define E1000_EECD_GNT      (1u << 7)
#define E1000_EECD_PRES     (1u << 8)

// EERD bits (82540EM 8-bit address layout)
#define E1000_EERD_START    (1u << 0)
#define E1000_EERD_DONE     (1u << 4)

// MDIC bits
#define E1000_MDIC_OP_WRITE 1u
#define E1000_MDIC_OP_READ  2u
#define E1000_MDIC_READY    (1u << 28)
#define E1000_MDIC_INT      (1u << 29)
#define E1000_MDIC_ERROR    (1u << 30)

// ICR / IMS bits
#define E1000_ICR_TXDW      (1u << 0)
#define E1000_ICR_TXQE      (1u << 1)
#define E1000_ICR_LSC       (1u << 2)
#define E1000_ICR_RXDMT0    (1u << 4)
#define E1000_ICR_RXO       (1u << 6)
#define E1000_ICR_RXT0      (1u << 7)
#define E1000_ICR_MDAC      (1u << 9)

// RCTL bits
#define E1000_RCTL_EN       (1u << 1)
#define E1000_RCTL_UPE      (1u << 3)
#define E1000_RCTL_MPE      (1u << 4)
#define E1000_RCTL_LBM_MASK (3u << 6)
#define E1000_RCTL_BAM      (1u << 15)
#define E1000_RCTL_BSIZE_SH 16u
#define E1000_RCTL_BSEX     (1u << 25)
#define E1000_RCTL_SECRC    (1u << 26)

// TCTL bits
#define E1000_TCTL_EN       (1u << 1)
#define E1000_TCTL_PSP      (1u << 3)

static const CSM_U8 sDefaultMac[6] = { 0x52u, 0x54u, 0x00u, 0xA0u, 0x5Au, 0x01u };

static CSM_BOOL
E1000IsLinkUp (
  const CSM_NET_HOST_OPS  *Net
  )
{
  if (Net && Net->NetLinkUp) {
    return Net->NetLinkUp (Net->Ctx);
  }
  return CSM_TRUE;
}

static void
E1000UpdateIrq (
  CSM_E1000_STATE        *S,
  const CSM_NET_BUS_OPS  *Bus
  )
{
  CSM_BOOL  Want = ((S->Icr & S->Ims) != 0);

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
E1000RaiseCause (
  CSM_E1000_STATE        *S,
  const CSM_NET_BUS_OPS  *Bus,
  CSM_U32                Cause
  )
{
  S->Icr |= Cause;
  E1000UpdateIrq (S, Bus);
}

static void
E1000BuildEeprom (
  CSM_E1000_STATE  *S
  )
{
  CSM_U16  Sum = 0;
  CSM_U32  I;

  CsmZeroMem (S->Eeprom, sizeof (S->Eeprom));

  // Words 0..2: MAC address (little-endian byte pairs)
  S->Eeprom[0x00] = (CSM_U16)((CSM_U16)S->Mac[0] | ((CSM_U16)S->Mac[1] << 8));
  S->Eeprom[0x01] = (CSM_U16)((CSM_U16)S->Mac[2] | ((CSM_U16)S->Mac[3] << 8));
  S->Eeprom[0x02] = (CSM_U16)((CSM_U16)S->Mac[4] | ((CSM_U16)S->Mac[5] << 8));
  S->Eeprom[0x03] = 0x0000u;  // Compatibility
  S->Eeprom[0x04] = 0x0000u;
  S->Eeprom[0x05] = 0x0000u;
  S->Eeprom[0x06] = 0x0000u;
  S->Eeprom[0x07] = 0x0000u;
  S->Eeprom[0x08] = 0x0000u;  // PBA Lo
  S->Eeprom[0x09] = 0x0000u;  // PBA Hi
  S->Eeprom[0x0A] = 0x640Bu;  // Init Control Word 1 (Load DevID/Subsys, valid)
  S->Eeprom[0x0B] = CSM_PCI_SUBDID_E1000;
  S->Eeprom[0x0C] = CSM_PCI_SUBVEN_E1000;
  S->Eeprom[0x0D] = CSM_PCI_DID_E1000_82540;
  S->Eeprom[0x0E] = CSM_PCI_VEN_INTEL;
  S->Eeprom[0x0F] = 0x3040u;  // Init Control Word 2
  S->Eeprom[0x12] = 0x4000u;  // Signature bits [15:14] = 01 (valid EEPROM)
  S->Eeprom[0x20] = 0x0000u;
  S->Eeprom[0x2F] = 0x0000u;

  for (I = 0; I < CSM_E1000_EEPROM_WORDS - 1u; I++) {
    Sum = (CSM_U16)(Sum + S->Eeprom[I]);
  }
  S->Eeprom[CSM_E1000_EEPROM_WORDS - 1u] = (CSM_U16)(CSM_E1000_EEPROM_CHECKSUM - Sum);
}

static void
E1000ResetPhy (
  CSM_E1000_STATE         *S,
  const CSM_NET_HOST_OPS  *Net
  )
{
  CSM_BOOL  Link = E1000IsLinkUp (Net);

  CsmZeroMem (S->PhyRegs, sizeof (S->PhyRegs));
  S->PhyRegs[0x00] = 0x1140u;  // BMCR: Auto-Neg Enable | Full Duplex | 1000 Mbps
  S->PhyRegs[0x01] = Link ? 0x796Du : 0x7949u;  // BMSR: Link Up + Auto-Neg Complete
  S->PhyRegs[0x02] = 0x0141u;  // PHY_ID1: Marvell
  S->PhyRegs[0x03] = 0x0C20u;  // PHY_ID2: M88E1011
  S->PhyRegs[0x04] = 0x01E1u;  // ANAR
  S->PhyRegs[0x05] = Link ? 0x45E1u : 0x0000u;  // ANLPAR
  S->PhyRegs[0x06] = 0x0007u;  // ANER
  S->PhyRegs[0x09] = 0x0200u;  // 1000BASE-T Control (1000FD)
  S->PhyRegs[0x0A] = Link ? 0x3800u : 0x0000u;  // 1000BASE-T Status (LP 1000FD, Rx OK)
  S->PhyRegs[0x0F] = 0x3000u;  // Extended Status (1000FD/HD capable)
  S->PhyRegs[0x10] = 0x0068u;  // M88E1000 PHY Specific Control
  S->PhyRegs[0x11] = Link ? 0xAC08u : 0x0000u;  // M88E1000 PHY Specific Status (1000Mbps FD Link Up)
  S->PhyRegs[0x14] = 0x0D60u;  // M88E1000 Ext PHY Specific Control
}

CSM_U16
CsmE1000ComputeEepromSum (
  const CSM_E1000_STATE  *S
  )
{
  CSM_U16  Sum = 0;
  CSM_U32  I;

  if (!S) {
    return 0;
  }
  for (I = 0; I < CSM_E1000_EEPROM_WORDS; I++) {
    Sum = (CSM_U16)(Sum + S->Eeprom[I]);
  }
  return Sum;
}

void
CsmE1000Reset (
  CSM_E1000_STATE         *S,
  const CSM_NET_HOST_OPS  *Net,
  const CSM_NET_BUS_OPS   *Bus
  )
{
  CSM_BOOL  Link;

  if (!S) {
    return;
  }

  Link         = E1000IsLinkUp (Net);
  S->Ctrl      = E1000_CTRL_FD | E1000_CTRL_ASDE | E1000_CTRL_SLU | E1000_CTRL_SPEED_1K;
  S->CtrlExt   = 0x00000000u;
  S->Status    = Link ? E1000_STATUS_LINK_UP : E1000_STATUS_LINK_DOWN;
  S->Eecd      = E1000_EECD_PRES;
  S->Eerd      = E1000_EERD_DONE;
  S->Mdic      = E1000_MDIC_READY;
  S->Fcal      = 0x00C28001u;
  S->Fcah      = 0x00000100u;
  S->Fct       = 0x00008808u;
  S->Fcttv     = 0x00000000u;
  S->Vet       = 0x00008100u;
  S->LedCtl    = 0x07061302u;
  S->Pba       = 0x00000030u;
  S->Swsm      = 0x00000000u;
  S->Manc      = 0x00000000u;
  S->IoAddr    = 0x00000000u;

  S->Icr       = 0;
  S->Itr       = 0;
  S->Ims       = 0;

  S->Rctl      = 0;
  S->Rdbal     = 0;
  S->Rdbah     = 0;
  S->Rdlen     = 0;
  S->Rdh       = 0;
  S->Rdt       = 0;
  S->Rdtr      = 0;
  S->Radv      = 0;
  S->Rxdctl    = 0x01010000u;
  S->Rxcsum    = 0;

  S->Tctl      = 0;
  S->Tipg      = 0x0060200Au;
  S->Tdbal     = 0;
  S->Tdbah     = 0;
  S->Tdlen     = 0;
  S->Tdh       = 0;
  S->Tdt       = 0;
  S->Tidv      = 0;
  S->Tadv      = 0;
  S->Txdctl    = 0x01010000u;

  CsmZeroMem (S->Ral, sizeof (S->Ral));
  CsmZeroMem (S->Rah, sizeof (S->Rah));
  CsmZeroMem (S->Mta, sizeof (S->Mta));
  CsmZeroMem (S->Vfta, sizeof (S->Vfta));

  // Initialize RAL0/RAH0 from MAC with Address Valid (AV = bit 31) set
  S->Ral[0] = (CSM_U32)S->Mac[0] | ((CSM_U32)S->Mac[1] << 8) |
              ((CSM_U32)S->Mac[2] << 16) | ((CSM_U32)S->Mac[3] << 24);
  S->Rah[0] = (CSM_U32)S->Mac[4] | ((CSM_U32)S->Mac[5] << 8) | (1u << 31);

  S->EePrevSk   = 0;
  S->EePrevCs   = 0;
  S->EeState    = 0;
  S->EeBitCount = 0;
  S->EeShiftIn  = 0;
  S->EeShiftOut = 0;

  S->TxAccumLen = 0;
  S->RxQHead    = 0;
  S->RxQTail    = 0;
  S->RxQCount   = 0;

  E1000BuildEeprom (S);
  E1000ResetPhy (S, Net);
  E1000UpdateIrq (S, Bus);
}

void
CsmE1000Init (
  CSM_E1000_STATE         *S,
  const CSM_NET_HOST_OPS  *Net,
  CSM_U8                  Irq
  )
{
  if (!S) {
    return;
  }

  CsmZeroMem (S, sizeof (*S));
  S->Irq = (Irq != 0) ? Irq : CSM_IRQ_E1000;
  CsmCopyMem (S->Mac, sDefaultMac, 6u);
  if (Net && Net->NetGetMac) {
    CSM_U8  HostMac[6];
    CsmZeroMem (HostMac, sizeof (HostMac));
    Net->NetGetMac (Net->Ctx, HostMac);
    if ((HostMac[0] | HostMac[1] | HostMac[2] | HostMac[3] | HostMac[4] | HostMac[5]) != 0) {
      CsmCopyMem (S->Mac, HostMac, 6u);
    }
  }
  CsmE1000Reset (S, Net, (const CSM_NET_BUS_OPS *)0);
}

CSM_BOOL
CsmE1000InjectRx (
  CSM_E1000_STATE  *S,
  const CSM_U8     *Frame,
  CSM_U32          Len
  )
{
  if (!S || !Frame || Len < 14u || Len > CSM_E1000_MAX_FRAME_SIZE - 4u) {
    return CSM_FALSE;
  }
  if (S->RxQCount >= CSM_E1000_RXQ_SLOTS) {
    return CSM_FALSE;
  }
  CsmCopyMem (S->RxQData[S->RxQTail], Frame, Len);
  S->RxQLen[S->RxQTail] = (CSM_U16)Len;
  S->RxQTail            = (S->RxQTail + 1u) % CSM_E1000_RXQ_SLOTS;
  S->RxQCount++;
  return CSM_TRUE;
}

static void
E1000WriteEecd (
  CSM_E1000_STATE  *S,
  CSM_U32          Val
  )
{
  CSM_U8  Sk  = (Val & E1000_EECD_SK) ? 1u : 0u;
  CSM_U8  Cs  = (Val & E1000_EECD_CS) ? 1u : 0u;
  CSM_U8  Di  = (Val & E1000_EECD_DI) ? 1u : 0u;
  CSM_U32 Out = (Val & (E1000_EECD_SK | E1000_EECD_CS | E1000_EECD_DI | E1000_EECD_REQ)) |
                E1000_EECD_PRES;

  if (Val & E1000_EECD_REQ) {
    Out |= E1000_EECD_GNT;
  }

  if (!Cs) {
    S->EeState    = 0;
    S->EeBitCount = 0;
    S->EeShiftIn  = 0;
    S->EeShiftOut = 0;
  } else {
    if (!S->EePrevCs) {
      // CS rising edge: start new Microwire transaction
      S->EeState    = 1u;
      S->EeBitCount = 0;
      S->EeShiftIn  = 0;
    }
    if (Sk && !S->EePrevSk) {
      // SK rising edge
      if (S->EeState == 1u) {
        if (S->EeBitCount == 0 && Di == 0) {
          // Wait for start bit '1'
        } else {
          S->EeShiftIn = (CSM_U16)((S->EeShiftIn << 1) | Di);
          S->EeBitCount++;
          if (S->EeBitCount == 9u) {
            // 1 start bit + 2 opcode bits + 6 address bits (93C46)
            CSM_U8  Op   = (CSM_U8)((S->EeShiftIn >> 6) & 0x03u);
            CSM_U8  Addr = (CSM_U8)(S->EeShiftIn & 0x3Fu);
            if (Op == 0x02u) {
              // READ command
              S->EeShiftOut = S->Eeprom[Addr];
              S->EeState    = 2u;
              S->EeBitCount = 0;
            } else {
              S->EeState = 0;
            }
          }
        }
      } else if (S->EeState == 2u) {
        CSM_U8  Bit = (CSM_U8)((S->EeShiftOut >> (15u - S->EeBitCount)) & 1u);
        if (Bit) {
          Out |= E1000_EECD_DO;
        }
        S->EeBitCount++;
        if (S->EeBitCount >= 16u) {
          S->EeState = 0;
        }
      }
    } else if (S->EeState == 2u && (S->Eecd & E1000_EECD_DO) != 0) {
      Out |= E1000_EECD_DO;
    }
  }

  S->EePrevSk = Sk;
  S->EePrevCs = Cs;
  S->Eecd     = Out;
}

static void
E1000WriteMdic (
  CSM_E1000_STATE         *S,
  const CSM_NET_HOST_OPS  *Net,
  const CSM_NET_BUS_OPS   *Bus,
  CSM_U32                 Val
  )
{
  CSM_U32  Data = Val & 0xFFFFu;
  CSM_U32  Reg  = (Val >> 16) & 0x1Fu;
  CSM_U32  Phy  = (Val >> 21) & 0x1Fu;
  CSM_U32  Op   = (Val >> 26) & 0x03u;
  CSM_U32  Res  = (Val & ~(0xFFFFu | E1000_MDIC_ERROR)) | E1000_MDIC_READY;

  if (Phy != 1u) {
    Res |= E1000_MDIC_ERROR;
  } else if (Op == E1000_MDIC_OP_READ) {
    CSM_BOOL  Link = E1000IsLinkUp (Net);
    if (Reg == 0x01u) {
      S->PhyRegs[0x01] = Link ? 0x796Du : 0x7949u;
    } else if (Reg == 0x11u) {
      S->PhyRegs[0x11] = Link ? 0xAC08u : 0x0000u;
    }
    Res |= S->PhyRegs[Reg];
  } else if (Op == E1000_MDIC_OP_WRITE) {
    if (Reg == 0x00u) {
      if (Data & 0x8000u) {
        E1000ResetPhy (S, Net);
      } else {
        S->PhyRegs[0x00] = (CSM_U16)(Data & ~0x8200u);  // Clear RST & Restart AN
      }
    } else if (Reg != 0x01u && Reg != 0x02u && Reg != 0x03u && Reg != 0x0Fu && Reg != 0x11u) {
      S->PhyRegs[Reg] = (CSM_U16)Data;
    }
    Res |= Data;
  } else {
    Res |= E1000_MDIC_ERROR;
  }

  S->Mdic = Res;
  if (Val & E1000_MDIC_INT) {
    E1000RaiseCause (S, Bus, E1000_ICR_MDAC);
  }
}

static void
E1000ApplyTxChecksum (
  CSM_U8   *Frame,
  CSM_U32  Len,
  CSM_U32  Css,
  CSM_U32  Cse,
  CSM_U32  Cso,
  CSM_BOOL IsPseudo
  )
{
  CSM_U32  End = (Cse == 0 || Cse >= Len) ? Len : (Cse + 1u);
  CSM_U32  Sum;
  CSM_U16  Csum;

  if (Css >= Len || Cso + 2u > Len || End <= Css) {
    return;
  }
  if (!IsPseudo) {
    Frame[Cso]      = 0;
    Frame[Cso + 1u] = 0;
  }
  Sum  = NetCsumPartial (Frame + Css, End - Css, 0);
  Csum = NetCsumFinish (Sum);
  NetWriteBe16 (Frame + Cso, Csum);
}

static void
E1000TransmitFrame (
  CSM_E1000_STATE         *S,
  const CSM_NET_HOST_OPS  *Net,
  CSM_U32                 Len
  )
{
  if (Len == 0 || Len > CSM_E1000_MAX_FRAME_SIZE) {
    return;
  }
  if ((S->Tctl & E1000_TCTL_PSP) != 0 && Len < 60u) {
    CsmZeroMem (S->TxAccum + Len, 60u - Len);
    Len = 60u;
  }

  S->StatGptc++;
  S->StatTpt++;
  S->StatGot += Len;
  S->StatTot += Len;

  if ((S->Rctl & E1000_RCTL_LBM_MASK) != 0) {
    // Internal MAC loopback mode
    CsmE1000InjectRx (S, S->TxAccum, Len);
  } else if (Net && Net->NetTx) {
    Net->NetTx (Net->Ctx, S->TxAccum, Len);
  }
}

static void
E1000ProcessTx (
  CSM_E1000_STATE         *S,
  const CSM_NET_HOST_OPS  *Net,
  const CSM_NET_BUS_OPS   *Bus
  )
{
  CSM_U64  Base;
  CSM_U32  NumDesc;
  CSM_U32  Processed = 0;
  CSM_U32  Cause     = 0;

  if ((S->Tctl & E1000_TCTL_EN) == 0 || !Bus || !Bus->DmaRead) {
    return;
  }
  NumDesc = (S->Tdlen & 0xFFFF8u) / 16u;
  if (NumDesc == 0) {
    return;
  }
  Base = ((CSM_U64)S->Tdbah << 32) | (CSM_U64)(S->Tdbal & ~0xFu);

  while (S->Tdh != S->Tdt && Processed < NumDesc && Processed < 256u) {
    CSM_U8   Desc[16];
    CSM_U64  DescAddr = Base + (CSM_U64)(S->Tdh % NumDesc) * 16ULL;
    CSM_U8   Cmd;

    if (!Bus->DmaRead (Bus->Ctx, DescAddr, 16u, Desc)) {
      break;
    }

    Cmd = Desc[11];
    if ((Cmd & 0x20u) == 0) {
      // Legacy Transmit Descriptor (DEXT == 0)
      CSM_U64  BufAddr = CsmReadLe64 (Desc + 0);
      CSM_U16  BufLen  = CsmReadLe16 (Desc + 8);
      CSM_U8   Cso     = Desc[10];
      CSM_U8   Css     = Desc[13];

      if (BufLen > 0 && S->TxAccumLen + BufLen <= CSM_E1000_MAX_FRAME_SIZE) {
        if (Bus->DmaRead (Bus->Ctx, BufAddr, BufLen, S->TxAccum + S->TxAccumLen)) {
          S->TxAccumLen += BufLen;
        }
      }
      if (Cmd & 0x01u) {
        // EOP
        if ((Cmd & 0x04u) != 0 && S->TxAccumLen >= 14u) {
          E1000ApplyTxChecksum (S->TxAccum, S->TxAccumLen, Css, 0, Cso, CSM_FALSE);
        }
        E1000TransmitFrame (S, Net, S->TxAccumLen);
        S->TxAccumLen = 0;
      }
      if (Cmd & 0x08u) {
        // RS -> set DD
        Desc[12] |= 0x01u;
        if (Bus->DmaWrite) {
          Bus->DmaWrite (Bus->Ctx, DescAddr + 12ULL, 1u, &Desc[12]);
        }
        Cause |= E1000_ICR_TXDW;
      }
    } else {
      // Extended Transmit Descriptor (DEXT == 1)
      CSM_U8  Dtyp = (CSM_U8)((Desc[10] >> 4) & 0x0Fu);
      if (Dtyp == 0u) {
        // TCP/IP Context Descriptor
        S->TxIpCss  = Desc[0];
        S->TxIpCso  = Desc[1];
        S->TxIpCse  = CsmReadLe16 (Desc + 2);
        S->TxTuCss  = Desc[4];
        S->TxTuCso  = Desc[5];
        S->TxTuCse  = CsmReadLe16 (Desc + 6);
        S->TxCtxTcp = (Desc[10] & 0x01u) != 0;
        S->TxCtxIp  = (Desc[10] & 0x02u) != 0;
        if (Cmd & 0x08u) {
          Desc[12] |= 0x01u;
          if (Bus->DmaWrite) {
            Bus->DmaWrite (Bus->Ctx, DescAddr + 12ULL, 1u, &Desc[12]);
          }
          Cause |= E1000_ICR_TXDW;
        }
      } else if (Dtyp == 1u) {
        // TCP/IP Data Descriptor
        CSM_U64  BufAddr = CsmReadLe64 (Desc + 0);
        CSM_U32  BufLen  = CsmReadLe32 (Desc + 8) & 0xFFFFFu;
        CSM_U8   Popts   = Desc[13];

        if (BufLen > 0 && S->TxAccumLen + BufLen <= CSM_E1000_MAX_FRAME_SIZE) {
          if (Bus->DmaRead (Bus->Ctx, BufAddr, BufLen, S->TxAccum + S->TxAccumLen)) {
            S->TxAccumLen += BufLen;
          }
        }
        if (Cmd & 0x01u) {
          // EOP
          if ((Popts & 0x01u) != 0 && S->TxAccumLen >= 34u) {
            E1000ApplyTxChecksum (S->TxAccum, S->TxAccumLen,
                                  S->TxIpCss, S->TxIpCse, S->TxIpCso, CSM_FALSE);
          }
          if ((Popts & 0x02u) != 0 && S->TxAccumLen >= 34u) {
            E1000ApplyTxChecksum (S->TxAccum, S->TxAccumLen,
                                  S->TxTuCss, S->TxTuCse, S->TxTuCso, CSM_TRUE);
          }
          E1000TransmitFrame (S, Net, S->TxAccumLen);
          S->TxAccumLen = 0;
        }
        if (Cmd & 0x08u) {
          Desc[12] |= 0x01u;
          if (Bus->DmaWrite) {
            Bus->DmaWrite (Bus->Ctx, DescAddr + 12ULL, 1u, &Desc[12]);
          }
          Cause |= E1000_ICR_TXDW;
        }
      }
    }

    S->Tdh = (S->Tdh + 1u) % NumDesc;
    Processed++;
  }

  if (Processed > 0 && S->Tdh == S->Tdt) {
    Cause |= E1000_ICR_TXQE;
  }
  if (Cause != 0) {
    E1000RaiseCause (S, Bus, Cause);
  }
}

static CSM_BOOL
E1000AcceptRxFrame (
  const CSM_E1000_STATE  *S,
  const CSM_U8           *Frame,
  CSM_U32                Len
  )
{
  CSM_BOOL  IsBcast;
  CSM_BOOL  IsMcast;
  CSM_U32   I;

  if (Len < 14u) {
    return CSM_FALSE;
  }
  if (S->Rctl & E1000_RCTL_UPE) {
    return CSM_TRUE;
  }

  IsBcast = (Frame[0] == 0xFFu && Frame[1] == 0xFFu && Frame[2] == 0xFFu &&
             Frame[3] == 0xFFu && Frame[4] == 0xFFu && Frame[5] == 0xFFu);
  if (IsBcast) {
    return (S->Rctl & E1000_RCTL_BAM) != 0;
  }

  IsMcast = (Frame[0] & 0x01u) != 0;
  if (IsMcast) {
    if (S->Rctl & E1000_RCTL_MPE) {
      return CSM_TRUE;
    }
    // MTA 12-bit hash (MO bits 13:12 -> default [47:36])
    CSM_U32  Mo   = (S->Rctl >> 12) & 0x03u;
    CSM_U32  Hash = 0;
    if (Mo == 0u) {
      Hash = (((CSM_U32)Frame[4] >> 4) & 0x0Fu) | ((CSM_U32)Frame[5] << 4);
    } else if (Mo == 1u) {
      Hash = (((CSM_U32)Frame[4] >> 3) & 0x1Fu) | (((CSM_U32)Frame[5] & 0x7Fu) << 5);
    } else if (Mo == 2u) {
      Hash = (((CSM_U32)Frame[4] >> 2) & 0x3Fu) | (((CSM_U32)Frame[5] & 0x3Fu) << 6);
    } else {
      Hash = (((CSM_U32)Frame[4] >> 0) & 0xFFu) | (((CSM_U32)Frame[5] & 0x0Fu) << 8);
    }
    return ((S->Mta[(Hash >> 5) & 0x7Fu] >> (Hash & 0x1Fu)) & 1u) != 0;
  }

  for (I = 0; I < 16u; I++) {
    if ((S->Rah[I] & (1u << 31)) == 0) {
      continue;
    }
    CSM_U32  Lo = (CSM_U32)Frame[0] | ((CSM_U32)Frame[1] << 8) |
                  ((CSM_U32)Frame[2] << 16) | ((CSM_U32)Frame[3] << 24);
    CSM_U32  Hi = (CSM_U32)Frame[4] | ((CSM_U32)Frame[5] << 8);
    if (S->Ral[I] == Lo && (S->Rah[I] & 0xFFFFu) == Hi) {
      return CSM_TRUE;
    }
  }
  return CSM_FALSE;
}

static CSM_U32
E1000RxBufSize (
  const CSM_E1000_STATE  *S
  )
{
  static const CSM_U32  Sizes[4] = { 2048u, 1024u, 512u, 256u };
  CSM_U32               Idx      = (S->Rctl >> E1000_RCTL_BSIZE_SH) & 0x03u;
  CSM_U32               Sz       = Sizes[Idx];

  if (S->Rctl & E1000_RCTL_BSEX) {
    if (Idx == 0u) {
      return 2048u;
    }
    Sz *= 16u;
  }
  return Sz;
}

static CSM_BOOL
E1000DeliverOneRx (
  CSM_E1000_STATE        *S,
  const CSM_NET_BUS_OPS  *Bus,
  const CSM_U8           *Frame,
  CSM_U32                Len
  )
{
  CSM_U64  Base;
  CSM_U32  NumDesc;
  CSM_U32  BufSz;
  CSM_U32  TotalLen;
  CSM_U32  Avail;
  CSM_U32  Needed;
  CSM_U32  Off;
  CSM_U8   FrameWithFcs[CSM_E1000_MAX_FRAME_SIZE];

  if ((S->Rctl & E1000_RCTL_EN) == 0 || !Bus || !Bus->DmaRead || !Bus->DmaWrite) {
    return CSM_FALSE;
  }
  NumDesc = (S->Rdlen & 0xFFFF8u) / 16u;
  if (NumDesc == 0 || S->Rdh == S->Rdt) {
    return CSM_FALSE;
  }
  if (!E1000AcceptRxFrame (S, Frame, Len)) {
    return CSM_TRUE;  // Filtered out cleanly
  }

  if (Len > CSM_E1000_MAX_FRAME_SIZE - 4u) {
    Len = CSM_E1000_MAX_FRAME_SIZE - 4u;
  }
  CsmCopyMem (FrameWithFcs, Frame, Len);
  TotalLen = Len;
  if ((S->Rctl & E1000_RCTL_SECRC) == 0) {
    CSM_U32  Fcs = NetEthernetCrc32 (FrameWithFcs, TotalLen);
    CsmWriteLe32 (FrameWithFcs + TotalLen, Fcs);
    TotalLen += 4u;
  }

  BufSz  = E1000RxBufSize (S);
  Avail  = (S->Rdt >= S->Rdh) ? (S->Rdt - S->Rdh) : (NumDesc - S->Rdh + S->Rdt);
  Needed = (TotalLen + BufSz - 1u) / BufSz;
  if (Needed == 0 || Needed > Avail) {
    E1000RaiseCause (S, Bus, E1000_ICR_RXO);
    return CSM_FALSE;
  }

  Base = ((CSM_U64)S->Rdbah << 32) | (CSM_U64)(S->Rdbal & ~0xFu);
  Off  = 0;
  while (Off < TotalLen) {
    CSM_U8   Desc[16];
    CSM_U64  DescAddr = Base + (CSM_U64)(S->Rdh % NumDesc) * 16ULL;
    CSM_U64  BufAddr;
    CSM_U32  Chunk    = CSM_MIN (TotalLen - Off, BufSz);
    CSM_BOOL IsLast   = (Off + Chunk >= TotalLen);

    if (!Bus->DmaRead (Bus->Ctx, DescAddr, 16u, Desc)) {
      return CSM_FALSE;
    }
    BufAddr = CsmReadLe64 (Desc + 0);
    if (!Bus->DmaWrite (Bus->Ctx, BufAddr, Chunk, FrameWithFcs + Off)) {
      return CSM_FALSE;
    }

    CsmWriteLe16 (Desc + 8, (CSM_U16)Chunk);
    CsmWriteLe16 (Desc + 10, 0u);
    Desc[12] = (CSM_U8)(0x01u | (IsLast ? 0x02u : 0x00u));  // DD | EOP
    Desc[13] = 0u;  // Errors
    CsmWriteLe16 (Desc + 14, 0u);
    Bus->DmaWrite (Bus->Ctx, DescAddr + 8ULL, 8u, Desc + 8);

    S->Rdh = (S->Rdh + 1u) % NumDesc;
    Off   += Chunk;
  }

  S->StatGprc++;
  S->StatTpr++;
  S->StatGor += TotalLen;
  S->StatTor += TotalLen;
  if (Frame[0] == 0xFFu && Frame[1] == 0xFFu && Frame[2] == 0xFFu &&
      Frame[3] == 0xFFu && Frame[4] == 0xFFu && Frame[5] == 0xFFu)
  {
    S->StatBprc++;
  } else if ((Frame[0] & 0x01u) != 0) {
    S->StatMprc++;
  }

  {
    CSM_U32  Cause  = E1000_ICR_RXT0;
    CSM_U32  Rem    = (S->Rdt >= S->Rdh) ? (S->Rdt - S->Rdh) : (NumDesc - S->Rdh + S->Rdt);
    CSM_U32  Thresh = NumDesc >> (((S->Rctl >> 8) & 0x03u) + 1u);
    if (Rem <= Thresh) {
      Cause |= E1000_ICR_RXDMT0;
    }
    E1000RaiseCause (S, Bus, Cause);
  }
  return CSM_TRUE;
}

CSM_U32
CsmE1000PollRx (
  CSM_E1000_STATE         *S,
  const CSM_NET_HOST_OPS  *Net,
  const CSM_NET_BUS_OPS   *Bus
  )
{
  CSM_U32  Delivered = 0;
  CSM_U8   Tmp[CSM_E1000_MAX_FRAME_SIZE];

  if (!S || (S->Rctl & E1000_RCTL_EN) == 0 || !Bus || !Bus->DmaRead || !Bus->DmaWrite) {
    return 0;
  }

  // First pull any available host frames into our bounded RX FIFO
  if (Net && Net->NetRx) {
    while (S->RxQCount < CSM_E1000_RXQ_SLOTS) {
      CSM_U32  Len = Net->NetRx (Net->Ctx, Tmp, CSM_E1000_MAX_FRAME_SIZE - 4u);
      if (Len == 0) {
        break;
      }
      if (!CsmE1000InjectRx (S, Tmp, Len)) {
        break;
      }
    }
  }

  // Deliver buffered frames to guest RX ring
  while (S->RxQCount > 0 && Delivered < 32u) {
    if (!E1000DeliverOneRx (S, Bus, S->RxQData[S->RxQHead], S->RxQLen[S->RxQHead])) {
      break;  // RX ring full; preserve frame in FIFO
    }
    S->RxQHead = (S->RxQHead + 1u) % CSM_E1000_RXQ_SLOTS;
    S->RxQCount--;
    Delivered++;
  }

  return Delivered;
}

static CSM_U32
E1000ReadReg32 (
  CSM_E1000_STATE         *S,
  const CSM_NET_HOST_OPS  *Net,
  const CSM_NET_BUS_OPS   *Bus,
  CSM_U32                 Reg
  )
{
  CSM_U32  Val;

  if (Reg >= E1000_REG_MTA_BASE && Reg < E1000_REG_MTA_BASE + 128u * 4u) {
    return S->Mta[(Reg - E1000_REG_MTA_BASE) >> 2];
  }
  if (Reg >= E1000_REG_RA_BASE && Reg < E1000_REG_RA_BASE + 16u * 8u) {
    CSM_U32  Idx = (Reg - E1000_REG_RA_BASE) >> 3;
    return ((Reg & 4u) == 0) ? S->Ral[Idx] : S->Rah[Idx];
  }
  if (Reg >= E1000_REG_VFTA_BASE && Reg < E1000_REG_VFTA_BASE + 128u * 4u) {
    return S->Vfta[(Reg - E1000_REG_VFTA_BASE) >> 2];
  }

  switch (Reg) {
    case E1000_REG_CTRL:
    case E1000_REG_CTRL_DUP:
      return S->Ctrl;
    case E1000_REG_STATUS:
      S->Status = E1000IsLinkUp (Net) ? E1000_STATUS_LINK_UP : E1000_STATUS_LINK_DOWN;
      return S->Status;
    case E1000_REG_EECD:      return S->Eecd;
    case E1000_REG_EERD:      return S->Eerd;
    case E1000_REG_CTRL_EXT:  return S->CtrlExt;
    case E1000_REG_MDIC:      return S->Mdic;
    case E1000_REG_FCAL:      return S->Fcal;
    case E1000_REG_FCAH:      return S->Fcah;
    case E1000_REG_FCT:       return S->Fct;
    case E1000_REG_FCTTV:     return S->Fcttv;
    case E1000_REG_VET:       return S->Vet;
    case E1000_REG_LEDCTL:    return S->LedCtl;
    case E1000_REG_PBA:       return S->Pba;
    case E1000_REG_MANC:      return S->Manc;
    case E1000_REG_SWSM:
      Val     = S->Swsm;
      S->Swsm |= 0x00000001u;  // SMBI auto-set on read per Intel SDM
      return Val;

    case E1000_REG_ICR:
      Val    = S->Icr;
      S->Icr = 0;  // Read-clears ICR!
      E1000UpdateIrq (S, Bus);
      return Val;
    case E1000_REG_ITR:       return S->Itr;
    case E1000_REG_IMS:       return S->Ims;

    case E1000_REG_RCTL:      return S->Rctl;
    case E1000_REG_RDBAL:
    case E1000_REG_RDBAL_OLD: return S->Rdbal;
    case E1000_REG_RDBAH:
    case E1000_REG_RDBAH_OLD: return S->Rdbah;
    case E1000_REG_RDLEN:
    case E1000_REG_RDLEN_OLD: return S->Rdlen;
    case E1000_REG_RDH:
    case E1000_REG_RDH_OLD:   return S->Rdh;
    case E1000_REG_RDT:
    case E1000_REG_RDT_OLD:   return S->Rdt;
    case E1000_REG_RDTR:      return S->Rdtr;
    case E1000_REG_RXDCTL:    return S->Rxdctl;
    case E1000_REG_RADV:      return S->Radv;
    case E1000_REG_RXCSUM:    return S->Rxcsum;

    case E1000_REG_TCTL:      return S->Tctl;
    case E1000_REG_TIPG:      return S->Tipg;
    case E1000_REG_TDBAL:
    case E1000_REG_TDBAL_OLD: return S->Tdbal;
    case E1000_REG_TDBAH:
    case E1000_REG_TDBAH_OLD: return S->Tdbah;
    case E1000_REG_TDLEN:
    case E1000_REG_TDLEN_OLD: return S->Tdlen;
    case E1000_REG_TDH:
    case E1000_REG_TDH_OLD:   return S->Tdh;
    case E1000_REG_TDT:
    case E1000_REG_TDT_OLD:   return S->Tdt;
    case E1000_REG_TIDV:      return S->Tidv;
    case E1000_REG_TXDCTL:    return S->Txdctl;
    case E1000_REG_TADV:      return S->Tadv;

    // Read-clear statistics registers
    case E1000_REG_GPRC:  Val = S->StatGprc; S->StatGprc = 0; return Val;
    case E1000_REG_BPRC:  Val = S->StatBprc; S->StatBprc = 0; return Val;
    case E1000_REG_MPRC:  Val = S->StatMprc; S->StatMprc = 0; return Val;
    case E1000_REG_GPTC:  Val = S->StatGptc; S->StatGptc = 0; return Val;
    case E1000_REG_GORCL: return (CSM_U32)(S->StatGor & 0xFFFFFFFFULL);
    case E1000_REG_GORCH: Val = (CSM_U32)(S->StatGor >> 32); S->StatGor = 0; return Val;
    case E1000_REG_GOTCL: return (CSM_U32)(S->StatGot & 0xFFFFFFFFULL);
    case E1000_REG_GOTCH: Val = (CSM_U32)(S->StatGot >> 32); S->StatGot = 0; return Val;
    case E1000_REG_TPR:   Val = S->StatTpr; S->StatTpr = 0; return Val;
    case E1000_REG_TPT:   Val = S->StatTpt; S->StatTpt = 0; return Val;
    case E1000_REG_TORL:  return (CSM_U32)(S->StatTor & 0xFFFFFFFFULL);
    case E1000_REG_TORH:  Val = (CSM_U32)(S->StatTor >> 32); S->StatTor = 0; return Val;
    case E1000_REG_TOTL:  return (CSM_U32)(S->StatTot & 0xFFFFFFFFULL);
    case E1000_REG_TOTH:  Val = (CSM_U32)(S->StatTot >> 32); S->StatTot = 0; return Val;

    default:
      return 0;
  }
}

static void
E1000WriteReg32 (
  CSM_E1000_STATE         *S,
  const CSM_NET_HOST_OPS  *Net,
  const CSM_NET_BUS_OPS   *Bus,
  CSM_U32                 Reg,
  CSM_U32                 Val
  )
{
  if (Reg >= E1000_REG_MTA_BASE && Reg < E1000_REG_MTA_BASE + 128u * 4u) {
    S->Mta[(Reg - E1000_REG_MTA_BASE) >> 2] = Val;
    return;
  }
  if (Reg >= E1000_REG_RA_BASE && Reg < E1000_REG_RA_BASE + 16u * 8u) {
    CSM_U32  Idx = (Reg - E1000_REG_RA_BASE) >> 3;
    if ((Reg & 4u) == 0) {
      S->Ral[Idx] = Val;
    } else {
      S->Rah[Idx] = Val;
    }
    return;
  }
  if (Reg >= E1000_REG_VFTA_BASE && Reg < E1000_REG_VFTA_BASE + 128u * 4u) {
    S->Vfta[(Reg - E1000_REG_VFTA_BASE) >> 2] = Val;
    return;
  }

  switch (Reg) {
    case E1000_REG_CTRL:
    case E1000_REG_CTRL_DUP:
      if (Val & E1000_CTRL_RST) {
        CsmE1000Reset (S, Net, Bus);
        return;
      }
      if (Val & E1000_CTRL_PHY_RST) {
        E1000ResetPhy (S, Net);
        Val &= ~E1000_CTRL_PHY_RST;
      }
      S->Ctrl = Val;
      if (Val & E1000_CTRL_SLU) {
        S->Status = E1000IsLinkUp (Net) ? E1000_STATUS_LINK_UP : E1000_STATUS_LINK_DOWN;
      }
      break;

    case E1000_REG_EECD:
      E1000WriteEecd (S, Val);
      break;

    case E1000_REG_EERD:
      if (Val & E1000_EERD_START) {
        CSM_U32  Addr = (Val >> 8) & 0xFFu;
        CSM_U16  Data = (Addr < CSM_E1000_EEPROM_WORDS) ? S->Eeprom[Addr] : 0xFFFFu;
        S->Eerd = ((CSM_U32)Data << 16) | (Addr << 8) | E1000_EERD_DONE;
      } else {
        S->Eerd = Val;
      }
      break;

    case E1000_REG_CTRL_EXT: S->CtrlExt = Val; break;
    case E1000_REG_MDIC:     E1000WriteMdic (S, Net, Bus, Val); break;
    case E1000_REG_FCAL:     S->Fcal    = Val; break;
    case E1000_REG_FCAH:     S->Fcah    = Val; break;
    case E1000_REG_FCT:      S->Fct     = Val; break;
    case E1000_REG_FCTTV:    S->Fcttv   = Val; break;
    case E1000_REG_VET:      S->Vet     = Val; break;
    case E1000_REG_LEDCTL:   S->LedCtl  = Val; break;
    case E1000_REG_PBA:      S->Pba     = Val; break;
    case E1000_REG_MANC:     S->Manc    = Val; break;
    case E1000_REG_SWSM:     S->Swsm    = Val; break;

    case E1000_REG_ICR:
      S->Icr &= ~Val;
      E1000UpdateIrq (S, Bus);
      break;
    case E1000_REG_ITR:
      S->Itr = Val;
      break;
    case E1000_REG_ICS:
      S->Icr |= Val;
      E1000UpdateIrq (S, Bus);
      break;
    case E1000_REG_IMS:
      S->Ims |= Val;
      E1000UpdateIrq (S, Bus);
      break;
    case E1000_REG_IMC:
      S->Ims &= ~Val;
      E1000UpdateIrq (S, Bus);
      break;

    case E1000_REG_RCTL:
      S->Rctl = Val;
      if (Val & E1000_RCTL_EN) {
        CsmE1000PollRx (S, Net, Bus);
      }
      break;
    case E1000_REG_RDBAL:
    case E1000_REG_RDBAL_OLD: S->Rdbal  = Val & ~0xFu; break;
    case E1000_REG_RDBAH:
    case E1000_REG_RDBAH_OLD: S->Rdbah  = Val; break;
    case E1000_REG_RDLEN:
    case E1000_REG_RDLEN_OLD: S->Rdlen  = Val & 0x000FFF80u; break;
    case E1000_REG_RDH:
    case E1000_REG_RDH_OLD:   S->Rdh    = Val & 0xFFFFu; break;
    case E1000_REG_RDT:
    case E1000_REG_RDT_OLD:
      S->Rdt = Val & 0xFFFFu;
      if (S->Rctl & E1000_RCTL_EN) {
        CsmE1000PollRx (S, Net, Bus);
      }
      break;
    case E1000_REG_RDTR:   S->Rdtr   = Val; break;
    case E1000_REG_RXDCTL: S->Rxdctl = Val; break;
    case E1000_REG_RADV:   S->Radv   = Val; break;
    case E1000_REG_RXCSUM: S->Rxcsum = Val; break;

    case E1000_REG_TCTL:
      S->Tctl = Val;
      if (Val & E1000_TCTL_EN) {
        E1000ProcessTx (S, Net, Bus);
      }
      break;
    case E1000_REG_TIPG:      S->Tipg   = Val; break;
    case E1000_REG_TDBAL:
    case E1000_REG_TDBAL_OLD: S->Tdbal  = Val & ~0xFu; break;
    case E1000_REG_TDBAH:
    case E1000_REG_TDBAH_OLD: S->Tdbah  = Val; break;
    case E1000_REG_TDLEN:
    case E1000_REG_TDLEN_OLD: S->Tdlen  = Val & 0x000FFF80u; break;
    case E1000_REG_TDH:
    case E1000_REG_TDH_OLD:   S->Tdh    = Val & 0xFFFFu; break;
    case E1000_REG_TDT:
    case E1000_REG_TDT_OLD:
      S->Tdt = Val & 0xFFFFu;
      E1000ProcessTx (S, Net, Bus);
      break;
    case E1000_REG_TIDV:   S->Tidv   = Val; break;
    case E1000_REG_TXDCTL: S->Txdctl = Val; break;
    case E1000_REG_TADV:   S->Tadv   = Val; break;

    default:
      break;
  }
}

CSM_U32
CsmE1000MmioRead (
  CSM_E1000_STATE         *S,
  const CSM_NET_HOST_OPS  *Net,
  const CSM_NET_BUS_OPS   *Bus,
  CSM_U32                 Off,
  CSM_U32                 Size
  )
{
  CSM_U32  Val;
  CSM_U32  Shift;

  if (!S) {
    return 0xFFFFFFFFu;
  }
  Val   = E1000ReadReg32 (S, Net, Bus, Off & 0x1FFFCu);
  Shift = (Off & 3u) * 8u;
  if (Size == 1u) {
    return (Val >> Shift) & 0xFFu;
  }
  if (Size == 2u) {
    return (Val >> Shift) & 0xFFFFu;
  }
  return Val;
}

void
CsmE1000MmioWrite (
  CSM_E1000_STATE         *S,
  const CSM_NET_HOST_OPS  *Net,
  const CSM_NET_BUS_OPS   *Bus,
  CSM_U32                 Off,
  CSM_U32                 Size,
  CSM_U32                 Val
  )
{
  CSM_U32  Reg;

  if (!S) {
    return;
  }
  Reg = Off & 0x1FFFCu;
  if (Size == 4u && (Off & 3u) == 0) {
    E1000WriteReg32 (S, Net, Bus, Reg, Val);
    return;
  }
  {
    CSM_U32  Shift = (Off & 3u) * 8u;
    CSM_U32  Mask  = (Size == 1u) ? (0xFFu << Shift) : ((Size == 2u) ? (0xFFFFu << Shift) : 0xFFFFFFFFu);
    CSM_U32  Cur   = (Reg == E1000_REG_ICR) ? 0u : E1000ReadReg32 (S, Net, Bus, Reg);
    E1000WriteReg32 (S, Net, Bus, Reg, (Cur & ~Mask) | ((Val << Shift) & Mask));
  }
}

CSM_U32
CsmE1000IoRead (
  CSM_E1000_STATE         *S,
  const CSM_NET_HOST_OPS  *Net,
  const CSM_NET_BUS_OPS   *Bus,
  CSM_U16                 Off,
  CSM_U32                 Size
  )
{
  if (!S) {
    return 0xFFFFFFFFu;
  }
  if ((Off & 0x3Fu) == 0x00u) {
    return S->IoAddr;
  }
  if ((Off & 0x3Fu) == 0x04u) {
    return CsmE1000MmioRead (S, Net, Bus, S->IoAddr & 0x1FFFCu, Size);
  }
  return 0;
}

void
CsmE1000IoWrite (
  CSM_E1000_STATE         *S,
  const CSM_NET_HOST_OPS  *Net,
  const CSM_NET_BUS_OPS   *Bus,
  CSM_U16                 Off,
  CSM_U32                 Size,
  CSM_U32                 Val
  )
{
  if (!S) {
    return;
  }
  if ((Off & 0x3Fu) == 0x00u) {
    S->IoAddr = Val & 0x1FFFCu;
  } else if ((Off & 0x3Fu) == 0x04u) {
    CsmE1000MmioWrite (S, Net, Bus, S->IoAddr & 0x1FFFCu, Size, Val);
  }
}

// ---------------------------------------------------------------------------
// Real Wire-Level Ethernet II / ARP / IPv4 / UDP / DHCP / TFTP PXE Engine
// ---------------------------------------------------------------------------

#define ETH_HDR_LEN     14u
#define ETH_TYPE_IPV4   0x0800u
#define ETH_TYPE_ARP    0x0806u
#define ARP_PKT_LEN     28u
#define IPV4_HDR_LEN    20u
#define UDP_HDR_LEN     8u
#define IP_PROTO_UDP    17u
#define DHCP_SRV_PORT   67u
#define DHCP_CLI_PORT   68u
#define TFTP_SRV_PORT   69u

#define DHCP_MSG_DISCOVER 1u
#define DHCP_MSG_OFFER    2u
#define DHCP_MSG_REQUEST  3u
#define DHCP_MSG_ACK      5u

#define TFTP_OP_RRQ     1u
#define TFTP_OP_DATA    3u
#define TFTP_OP_ACK     4u
#define TFTP_OP_ERROR   5u
#define TFTP_OP_OACK    6u

static const CSM_U8 sBcastMac[6] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu };
static const CSM_U8 sDhcpCookie[4] = { 99u, 130u, 83u, 99u };
static const CSM_U8 sAuroraUuid[16] = {
  0x41u, 0x55u, 0x52u, 0x4Fu, 0x52u, 0x41u, 0x43u, 0x53u,
  0x4Du, 0x00u, 0x20u, 0x26u, 0x00u, 0x00u, 0x00u, 0x01u
};

static CSM_BOOL
PxeSendUdpIpv4 (
  const CSM_NET_HOST_OPS  *Net,
  const CSM_U8            SrcMac[6],
  const CSM_U8            DstMac[6],
  CSM_U32                 SrcIp,
  CSM_U32                 DstIp,
  CSM_U16                 SrcPort,
  CSM_U16                 DstPort,
  CSM_U16                 IpId,
  const CSM_U8            *Payload,
  CSM_U32                 PayloadLen
  )
{
  CSM_U8   Frame[CSM_E1000_MAX_FRAME_SIZE];
  CSM_U32  UdpLen   = UDP_HDR_LEN + PayloadLen;
  CSM_U32  IpLen    = IPV4_HDR_LEN + UdpLen;
  CSM_U32  FrameLen = ETH_HDR_LEN + IpLen;
  CSM_U8   *Ip;
  CSM_U8   *Udp;

  if (!Net || !Net->NetTx || FrameLen > sizeof (Frame)) {
    return CSM_FALSE;
  }

  // Ethernet II header
  CsmCopyMem (Frame + 0, DstMac, 6u);
  CsmCopyMem (Frame + 6, SrcMac, 6u);
  NetWriteBe16 (Frame + 12, ETH_TYPE_IPV4);

  // IPv4 header
  Ip = Frame + ETH_HDR_LEN;
  CsmZeroMem (Ip, IPV4_HDR_LEN);
  Ip[0] = 0x45u;
  Ip[1] = 0x00u;
  NetWriteBe16 (Ip + 2, (CSM_U16)IpLen);
  NetWriteBe16 (Ip + 4, IpId);
  NetWriteBe16 (Ip + 6, 0x0000u);
  Ip[8] = 64u;
  Ip[9] = IP_PROTO_UDP;
  NetWriteBe32 (Ip + 12, SrcIp);
  NetWriteBe32 (Ip + 16, DstIp);
  NetWriteBe16 (Ip + 10, NetIpv4Csum (Ip, IPV4_HDR_LEN));

  // UDP header + payload
  Udp = Ip + IPV4_HDR_LEN;
  NetWriteBe16 (Udp + 0, SrcPort);
  NetWriteBe16 (Udp + 2, DstPort);
  NetWriteBe16 (Udp + 4, (CSM_U16)UdpLen);
  NetWriteBe16 (Udp + 6, 0u);
  if (Payload && PayloadLen > 0) {
    CsmCopyMem (Udp + UDP_HDR_LEN, Payload, PayloadLen);
  }
  NetWriteBe16 (Udp + 6, NetUdpIpv4Csum (SrcIp, DstIp, Udp, UdpLen));

  if (FrameLen < 60u) {
    CsmZeroMem (Frame + FrameLen, 60u - FrameLen);
    FrameLen = 60u;
  }
  return Net->NetTx (Net->Ctx, Frame, FrameLen);
}

static CSM_BOOL
PxeSendArp (
  const CSM_NET_HOST_OPS  *Net,
  const CSM_U8            SrcMac[6],
  const CSM_U8            DstMac[6],
  CSM_U16                 Oper,
  CSM_U32                 SrcIp,
  const CSM_U8            TargetMac[6],
  CSM_U32                 TargetIp
  )
{
  CSM_U8  Frame[60];
  CSM_U8  *Arp = Frame + ETH_HDR_LEN;

  if (!Net || !Net->NetTx) {
    return CSM_FALSE;
  }
  CsmZeroMem (Frame, sizeof (Frame));
  CsmCopyMem (Frame + 0, DstMac, 6u);
  CsmCopyMem (Frame + 6, SrcMac, 6u);
  NetWriteBe16 (Frame + 12, ETH_TYPE_ARP);

  NetWriteBe16 (Arp + 0, 1u);             // HTYPE = Ethernet
  NetWriteBe16 (Arp + 2, ETH_TYPE_IPV4);  // PTYPE = IPv4
  Arp[4] = 6u;                            // HLEN
  Arp[5] = 4u;                            // PLEN
  NetWriteBe16 (Arp + 6, Oper);           // 1=Request, 2=Reply
  CsmCopyMem (Arp + 8, SrcMac, 6u);
  NetWriteBe32 (Arp + 14, SrcIp);
  CsmCopyMem (Arp + 18, TargetMac, 6u);
  NetWriteBe32 (Arp + 24, TargetIp);

  return Net->NetTx (Net->Ctx, Frame, sizeof (Frame));
}

// Answers incoming ARP Request targeting our IP so peer servers can reach us
static void
PxeHandleIncomingArpRequest (
  const CSM_PXE_STATE     *Pxe,
  const CSM_NET_HOST_OPS  *Net,
  const CSM_U8            *Frame,
  CSM_U32                 Len
  )
{
  const CSM_U8  *Arp;

  if (Pxe->ClientIp == 0 || Len < ETH_HDR_LEN + ARP_PKT_LEN) {
    return;
  }
  if (NetReadBe16 (Frame + 12) != ETH_TYPE_ARP) {
    return;
  }
  Arp = Frame + ETH_HDR_LEN;
  if (NetReadBe16 (Arp + 0) != 1u || NetReadBe16 (Arp + 2) != ETH_TYPE_IPV4 ||
      Arp[4] != 6u || Arp[5] != 4u || NetReadBe16 (Arp + 6) != 1u)
  {
    return;
  }
  if (NetReadBe32 (Arp + 24) == Pxe->ClientIp) {
    PxeSendArp (Net, Pxe->ClientMac, Arp + 8, 2u, Pxe->ClientIp, Arp + 8, NetReadBe32 (Arp + 14));
  }
}

static CSM_BOOL
PxeParseUdpIpv4 (
  const CSM_U8  *Frame,
  CSM_U32       Len,
  CSM_U32       *SrcIpOut,
  CSM_U32       *DstIpOut,
  CSM_U16       *SrcPortOut,
  CSM_U16       *DstPortOut,
  const CSM_U8  **PayloadOut,
  CSM_U32       *PayloadLenOut
  )
{
  const CSM_U8  *Ip;
  const CSM_U8  *Udp;
  CSM_U32       Ihl;
  CSM_U32       IpTot;
  CSM_U32       UdpLen;

  if (Len < ETH_HDR_LEN + IPV4_HDR_LEN + UDP_HDR_LEN) {
    return CSM_FALSE;
  }
  if (NetReadBe16 (Frame + 12) != ETH_TYPE_IPV4) {
    return CSM_FALSE;
  }
  Ip = Frame + ETH_HDR_LEN;
  if ((Ip[0] >> 4) != 4u) {
    return CSM_FALSE;
  }
  Ihl = (CSM_U32)(Ip[0] & 0x0Fu) * 4u;
  if (Ihl < IPV4_HDR_LEN || ETH_HDR_LEN + Ihl + UDP_HDR_LEN > Len) {
    return CSM_FALSE;
  }
  IpTot = NetReadBe16 (Ip + 2);
  if (IpTot < Ihl + UDP_HDR_LEN || ETH_HDR_LEN + IpTot > Len) {
    return CSM_FALSE;
  }
  if (Ip[9] != IP_PROTO_UDP) {
    return CSM_FALSE;
  }
  Udp    = Ip + Ihl;
  UdpLen = NetReadBe16 (Udp + 4);
  if (UdpLen < UDP_HDR_LEN || Ihl + UdpLen > IpTot) {
    return CSM_FALSE;
  }

  *SrcIpOut      = NetReadBe32 (Ip + 12);
  *DstIpOut      = NetReadBe32 (Ip + 16);
  *SrcPortOut    = NetReadBe16 (Udp + 0);
  *DstPortOut    = NetReadBe16 (Udp + 2);
  *PayloadOut    = Udp + UDP_HDR_LEN;
  *PayloadLenOut = UdpLen - UDP_HDR_LEN;
  return CSM_TRUE;
}

static CSM_U32
PxeBuildDhcpPacket (
  const CSM_PXE_STATE  *Pxe,
  CSM_U8               MsgType,
  CSM_U32              Xid,
  CSM_U32              RequestedIp,
  CSM_U32              ServerId,
  CSM_U8               *Out,
  CSM_U32              Cap
  )
{
  CSM_U32     Pos;
  const char  *VendorClass;
  CSM_U32     VcLen;
  static const CSM_U8  Prl[9] = { 1u, 3u, 6u, 12u, 15u, 43u, 60u, 66u, 67u };

  if (Cap < 360u) {
    return 0;
  }
  CsmZeroMem (Out, 300u);

  Out[0] = 1u;   // BOOTREQUEST
  Out[1] = 1u;   // HTYPE = Ethernet
  Out[2] = 6u;   // HLEN = 6
  Out[3] = 0u;   // HOPS
  NetWriteBe32 (Out + 4, Xid);
  NetWriteBe16 (Out + 8, 0u);
  NetWriteBe16 (Out + 10, 0x8000u);  // Broadcast flag
  CsmCopyMem (Out + 28, Pxe->ClientMac, 6u);

  // Magic cookie at offset 236
  CsmCopyMem (Out + 236, sDhcpCookie, 4u);
  Pos = 240u;

  // Option 53: DHCP Message Type
  Out[Pos++] = 53u;
  Out[Pos++] = 1u;
  Out[Pos++] = MsgType;

  // Option 57: Max DHCP Message Size = 1472
  Out[Pos++] = 57u;
  Out[Pos++] = 2u;
  NetWriteBe16 (Out + Pos, 1472u);
  Pos += 2u;

  // Option 55: Parameter Request List
  Out[Pos++] = 55u;
  Out[Pos++] = (CSM_U8)sizeof (Prl);
  CsmCopyMem (Out + Pos, Prl, sizeof (Prl));
  Pos += (CSM_U32)sizeof (Prl);

  // Option 60: Vendor Class Identifier (RFC 4578 / PXE 2.1)
  if (Pxe->ClientArch == CSM_PXE_ARCH_UEFI_X64) {
    VendorClass = "PXEClient:Arch:00007:UNDI:003016";
  } else if (Pxe->ClientArch == CSM_PXE_ARCH_UEFI_IA32) {
    VendorClass = "PXEClient:Arch:00006:UNDI:003016";
  } else {
    VendorClass = "PXEClient:Arch:00000:UNDI:002001";
  }
  VcLen      = (CSM_U32)CsmStrLen (VendorClass);
  Out[Pos++] = 60u;
  Out[Pos++] = (CSM_U8)VcLen;
  CsmCopyMem (Out + Pos, VendorClass, VcLen);
  Pos += VcLen;

  // Option 93: Client System Architecture Type
  Out[Pos++] = 93u;
  Out[Pos++] = 2u;
  NetWriteBe16 (Out + Pos, Pxe->ClientArch);
  Pos += 2u;

  // Option 94: Client Network Interface Identifier
  Out[Pos++] = 94u;
  Out[Pos++] = 3u;
  Out[Pos++] = 1u;  // UNDI
  if (Pxe->ClientArch == CSM_PXE_ARCH_BIOS_X86) {
    Out[Pos++] = 2u;
    Out[Pos++] = 1u;
  } else {
    Out[Pos++] = 3u;
    Out[Pos++] = 16u;
  }

  // Option 97: Client Machine Identifier (Type 0 = UUID)
  Out[Pos++] = 97u;
  Out[Pos++] = 17u;
  Out[Pos++] = 0u;
  CsmCopyMem (Out + Pos, sAuroraUuid, 16u);
  Pos += 16u;

  if (MsgType == DHCP_MSG_REQUEST) {
    // Option 50: Requested IP Address
    Out[Pos++] = 50u;
    Out[Pos++] = 4u;
    NetWriteBe32 (Out + Pos, RequestedIp);
    Pos += 4u;

    // Option 54: Server Identifier
    if (ServerId != 0) {
      Out[Pos++] = 54u;
      Out[Pos++] = 4u;
      NetWriteBe32 (Out + Pos, ServerId);
      Pos += 4u;
    }
  }

  // Option 255: End
  Out[Pos++] = 255u;
  while (Pos < 300u) {
    Out[Pos++] = 0u;
  }
  return Pos;
}

typedef struct {
  CSM_U8   MsgType;
  CSM_U32  Yiaddr;
  CSM_U32  Siaddr;
  CSM_U32  ServerId;
  CSM_U32  SubnetMask;
  CSM_U32  GatewayIp;
  CSM_U32  DnsIp;
  CSM_U32  TftpOptIp;
  char     BootFile[128];
} PXE_DHCP_PARSED;

static CSM_BOOL
PxeParseDhcpReply (
  const CSM_U8     *Pkt,
  CSM_U32          Len,
  CSM_U32          ExpectedXid,
  const CSM_U8     ExpectedMac[6],
  PXE_DHCP_PARSED  *Out
  )
{
  CSM_U32  Pos;

  if (Len < 241u || Pkt[0] != 2u) {  // BOOTREPLY
    return CSM_FALSE;
  }
  if (NetReadBe32 (Pkt + 4) != ExpectedXid) {
    return CSM_FALSE;
  }
  if (CsmCmpMem (Pkt + 28, ExpectedMac, 6u) != 0) {
    return CSM_FALSE;
  }
  if (CsmCmpMem (Pkt + 236, sDhcpCookie, 4u) != 0) {
    return CSM_FALSE;
  }

  CsmZeroMem (Out, sizeof (*Out));
  Out->Yiaddr = NetReadBe32 (Pkt + 16);
  Out->Siaddr = NetReadBe32 (Pkt + 20);
  if (Pkt[108] != 0) {
    CSM_U32  CopyLen = 0;
    while (CopyLen < 127u && Pkt[108u + CopyLen] != 0) {
      Out->BootFile[CopyLen] = (char)Pkt[108u + CopyLen];
      CopyLen++;
    }
    Out->BootFile[CopyLen] = '\0';
  }

  Pos = 240u;
  while (Pos < Len) {
    CSM_U8  Opt = Pkt[Pos++];
    CSM_U8  OptLen;
    if (Opt == 0u) {
      continue;
    }
    if (Opt == 255u) {
      break;
    }
    if (Pos >= Len) {
      break;
    }
    OptLen = Pkt[Pos++];
    if (Pos + OptLen > Len) {
      break;
    }

    if (Opt == 53u && OptLen >= 1u) {
      Out->MsgType = Pkt[Pos];
    } else if (Opt == 54u && OptLen >= 4u) {
      Out->ServerId = NetReadBe32 (Pkt + Pos);
    } else if (Opt == 1u && OptLen >= 4u) {
      Out->SubnetMask = NetReadBe32 (Pkt + Pos);
    } else if (Opt == 3u && OptLen >= 4u) {
      Out->GatewayIp = NetReadBe32 (Pkt + Pos);
    } else if (Opt == 6u && OptLen >= 4u) {
      Out->DnsIp = NetReadBe32 (Pkt + Pos);
    } else if (Opt == 66u && OptLen > 0) {
      CSM_U32  ParsedIp = 0;
      if (NetParseIpv4Str ((const char *)(Pkt + Pos), OptLen, &ParsedIp)) {
        Out->TftpOptIp = ParsedIp;
      }
    } else if (Opt == 67u && OptLen > 0) {
      CSM_U32  CopyLen = CSM_MIN ((CSM_U32)OptLen, 127u);
      CsmCopyMem (Out->BootFile, Pkt + Pos, CopyLen);
      Out->BootFile[CopyLen] = '\0';
    }
    Pos += OptLen;
  }

  return Out->MsgType != 0;
}

static CSM_BOOL
PxeResolveArp (
  CSM_PXE_STATE           *Pxe,
  const CSM_NET_HOST_OPS  *Net,
  CSM_U32                 TargetIp,
  CSM_U8                  MacOut[6]
  )
{
  CSM_U8   ZeroMac[6] = { 0, 0, 0, 0, 0, 0 };
  CSM_U8   RxFrame[CSM_E1000_MAX_FRAME_SIZE];
  CSM_U32  Attempt;
  CSM_U32  Poll;

  for (Attempt = 0; Attempt < 4u; Attempt++) {
    if (!PxeSendArp (Net, Pxe->ClientMac, sBcastMac, 1u, Pxe->ClientIp, ZeroMac, TargetIp)) {
      return CSM_FALSE;
    }
    for (Poll = 0; Poll < 64u; Poll++) {
      CSM_U32  Len = Net->NetRx (Net->Ctx, RxFrame, sizeof (RxFrame));
      if (Len == 0) {
        continue;
      }
      if (Len >= ETH_HDR_LEN + ARP_PKT_LEN && NetReadBe16 (RxFrame + 12) == ETH_TYPE_ARP) {
        const CSM_U8  *Arp = RxFrame + ETH_HDR_LEN;
        CSM_U16       Oper = NetReadBe16 (Arp + 6);
        if (Oper == 2u && NetReadBe32 (Arp + 14) == TargetIp) {
          CsmCopyMem (MacOut, Arp + 8, 6u);
          return CSM_TRUE;
        }
        PxeHandleIncomingArpRequest (Pxe, Net, RxFrame, Len);
      }
    }
  }
  return CSM_FALSE;
}

static CSM_U32
PxeBuildTftpRrq (
  const char  *FileName,
  CSM_U16     ReqBlkSize,
  CSM_U8      *Out,
  CSM_U32     Cap
  )
{
  CSM_U32  Pos = 0;
  CSM_U32  FnLen;

  FnLen = (CSM_U32)CsmStrLen (FileName);
  if (FnLen == 0 || FnLen + 48u > Cap) {
    return 0;
  }

  NetWriteBe16 (Out + Pos, TFTP_OP_RRQ);
  Pos += 2u;

  CsmCopyMem (Out + Pos, FileName, FnLen);
  Pos       += FnLen;
  Out[Pos++] = '\0';

  CsmCopyMem (Out + Pos, "octet", 6u);
  Pos += 6u;

  if (ReqBlkSize > 512u) {
    char     NumStr[16];
    CSM_U32  NumLen;
    CsmCopyMem (Out + Pos, "blksize", 8u);
    Pos    += 8u;
    NumLen  = NetFormatDecimal (NumStr, sizeof (NumStr), ReqBlkSize);
    CsmCopyMem (Out + Pos, NumStr, NumLen + 1u);
    Pos += NumLen + 1u;

    CsmCopyMem (Out + Pos, "tsize", 6u);
    Pos += 6u;
    CsmCopyMem (Out + Pos, "0", 2u);
    Pos += 2u;
  }
  return Pos;
}

void
CsmPxeInit (
  CSM_PXE_STATE           *Pxe,
  const CSM_NET_HOST_OPS  *Net,
  CSM_U16                 ClientArch
  )
{
  if (!Pxe) {
    return;
  }
  CsmZeroMem (Pxe, sizeof (*Pxe));
  Pxe->ClientArch = ClientArch;
  CsmCopyMem (Pxe->ClientMac, sDefaultMac, 6u);
  if (Net && Net->NetGetMac) {
    CSM_U8  HostMac[6];
    CsmZeroMem (HostMac, sizeof (HostMac));
    Net->NetGetMac (Net->Ctx, HostMac);
    if ((HostMac[0] | HostMac[1] | HostMac[2] | HostMac[3] | HostMac[4] | HostMac[5]) != 0) {
      CsmCopyMem (Pxe->ClientMac, HostMac, 6u);
    }
  }
  Pxe->LastXid = 0x50584501u ^
                 ((CSM_U32)Pxe->ClientMac[3] << 16) ^
                 ((CSM_U32)Pxe->ClientMac[4] << 8) ^
                 (CSM_U32)Pxe->ClientMac[5];
}

CSM_BOOL
CsmPxeTftpDownload (
  CSM_PXE_STATE           *Pxe,
  const CSM_NET_HOST_OPS  *Net,
  CSM_U32                 ServerIp,
  const char              *FileName,
  CSM_U8                  *OutBuf,
  CSM_U32                 OutCap,
  CSM_U32                 *OutLen
  )
{
  CSM_U8   RrqPkt[256];
  CSM_U32  RrqLen;
  CSM_U8   AckPkt[4];
  CSM_U8   RxFrame[CSM_E1000_MAX_FRAME_SIZE];
  CSM_U8   DstMac[6];
  CSM_U32  NextHopIp;
  CSM_U16  ClientPort;
  CSM_U16  ServerTid = 0;
  CSM_U16  BlkSize   = 512u;
  CSM_U16  ExpBlock  = 1u;
  CSM_U32  Received  = 0;
  CSM_U16  IpId      = 100u;
  CSM_BOOL GotFirst  = CSM_FALSE;
  CSM_U32  Retries;

  if (!Pxe || !Net || !Net->NetTx || !Net->NetRx || !FileName || !OutBuf || !OutLen) {
    return CSM_FALSE;
  }
  *OutLen            = 0;
  Pxe->LastTftpError = 0;

  if (ServerIp == 0) {
    ServerIp = Pxe->ServerIp;
  }
  if (ServerIp == 0) {
    return CSM_FALSE;
  }

  // Resolve NextHopIp via ARP if needed
  NextHopIp = ServerIp;
  if (Pxe->SubnetMask != 0 && Pxe->GatewayIp != 0 &&
      (ServerIp & Pxe->SubnetMask) != (Pxe->ClientIp & Pxe->SubnetMask))
  {
    NextHopIp = Pxe->GatewayIp;
  }
  if (ServerIp == Pxe->ServerIp &&
      (Pxe->ServerMac[0] | Pxe->ServerMac[1] | Pxe->ServerMac[2] |
       Pxe->ServerMac[3] | Pxe->ServerMac[4] | Pxe->ServerMac[5]) != 0)
  {
    CsmCopyMem (DstMac, Pxe->ServerMac, 6u);
  } else {
    if (!PxeResolveArp (Pxe, Net, NextHopIp, DstMac)) {
      CsmStrCopy (Pxe->LastErrorMsg, sizeof (Pxe->LastErrorMsg), "ARP resolution failed");
      return CSM_FALSE;
    }
    if (ServerIp == Pxe->ServerIp) {
      CsmCopyMem (Pxe->ServerMac, DstMac, 6u);
    }
  }

  ClientPort = (CSM_U16)(49152u + ((Pxe->LastXid++) & 0x3FFFu));
  RrqLen     = PxeBuildTftpRrq (FileName, 1432u, RrqPkt, sizeof (RrqPkt));
  if (RrqLen == 0) {
    return CSM_FALSE;
  }

  // Send RRQ and handle either RFC 2347 OACK or direct RFC 1350 DATA #1
  for (Retries = 0; Retries < 5u && !GotFirst; Retries++) {
    CSM_U32  Poll;
    if (!PxeSendUdpIpv4 (Net, Pxe->ClientMac, DstMac, Pxe->ClientIp, ServerIp,
                         ClientPort, TFTP_SRV_PORT, IpId++, RrqPkt, RrqLen))
    {
      return CSM_FALSE;
    }

    for (Poll = 0; Poll < 128u; Poll++) {
      CSM_U32       Len = Net->NetRx (Net->Ctx, RxFrame, sizeof (RxFrame));
      CSM_U32       SrcIp, DstIp, UdpLen;
      CSM_U16       SrcPort, DstPort, Op;
      const CSM_U8  *Udp;

      if (Len == 0) {
        continue;
      }
      if (Len >= ETH_HDR_LEN + ARP_PKT_LEN && NetReadBe16 (RxFrame + 12) == ETH_TYPE_ARP) {
        PxeHandleIncomingArpRequest (Pxe, Net, RxFrame, Len);
        continue;
      }
      if (!PxeParseUdpIpv4 (RxFrame, Len, &SrcIp, &DstIp, &SrcPort, &DstPort, &Udp, &UdpLen)) {
        continue;
      }
      if (SrcIp != ServerIp || DstPort != ClientPort || UdpLen < 2u) {
        continue;
      }

      Op = NetReadBe16 (Udp);
      if (Op == TFTP_OP_OACK) {
        // Parse RFC 2347 OACK option pairs
        CSM_U32  Pos = 2u;
        ServerTid = SrcPort;
        while (Pos < UdpLen) {
          const char  *OptName = (const char *)(Udp + Pos);
          CSM_U32     NameEnd  = Pos;
          CSM_U32     ValStart;
          CSM_U32     ValEnd;
          while (NameEnd < UdpLen && Udp[NameEnd] != '\0') {
            NameEnd++;
          }
          if (NameEnd >= UdpLen) {
            break;
          }
          ValStart = NameEnd + 1u;
          ValEnd   = ValStart;
          while (ValEnd < UdpLen && Udp[ValEnd] != '\0') {
            ValEnd++;
          }
          if (ValEnd >= UdpLen) {
            break;
          }
          if (NetStrEqCI (OptName, "blksize")) {
            CSM_U32  Neg = NetParseDecimal ((const char *)(Udp + ValStart));
            if (Neg >= 8u && Neg <= 1468u) {
              BlkSize = (CSM_U16)Neg;
            }
          }
          Pos = ValEnd + 1u;
        }
        // ACK block 0 to confirm OACK and trigger DATA #1
        NetWriteBe16 (AckPkt + 0, TFTP_OP_ACK);
        NetWriteBe16 (AckPkt + 2, 0u);
        PxeSendUdpIpv4 (Net, Pxe->ClientMac, DstMac, Pxe->ClientIp, ServerIp,
                        ClientPort, ServerTid, IpId++, AckPkt, 4u);
        GotFirst = CSM_TRUE;
        break;
      } else if (Op == TFTP_OP_DATA && UdpLen >= 4u) {
        CSM_U16  Blk = NetReadBe16 (Udp + 2);
        if (Blk == 1u) {
          CSM_U32  DataLen = UdpLen - 4u;
          ServerTid = SrcPort;
          BlkSize   = 512u;
          if (DataLen > OutCap) {
            CsmStrCopy (Pxe->LastErrorMsg, sizeof (Pxe->LastErrorMsg), "TFTP image exceeds buffer");
            return CSM_FALSE;
          }
          if (DataLen > 0) {
            CsmCopyMem (OutBuf, Udp + 4, DataLen);
            Received = DataLen;
          }
          NetWriteBe16 (AckPkt + 0, TFTP_OP_ACK);
          NetWriteBe16 (AckPkt + 2, 1u);
          PxeSendUdpIpv4 (Net, Pxe->ClientMac, DstMac, Pxe->ClientIp, ServerIp,
                          ClientPort, ServerTid, IpId++, AckPkt, 4u);
          ExpBlock               = 2u;
          GotFirst               = CSM_TRUE;
          Pxe->NegotiatedBlkSize = BlkSize;
          if (DataLen < BlkSize) {
            *OutLen              = Received;
            Pxe->DownloadedBytes = Received;
            return CSM_TRUE;
          }
          break;
        }
      } else if (Op == TFTP_OP_ERROR && UdpLen >= 4u) {
        Pxe->LastTftpError = NetReadBe16 (Udp + 2);
        CsmStrCopy (Pxe->LastErrorMsg, sizeof (Pxe->LastErrorMsg),
                    (UdpLen > 4u) ? (const char *)(Udp + 4) : "TFTP ERROR");
        return CSM_FALSE;
      }
    }
  }

  if (!GotFirst) {
    CsmStrCopy (Pxe->LastErrorMsg, sizeof (Pxe->LastErrorMsg), "TFTP RRQ timeout");
    return CSM_FALSE;
  }
  Pxe->NegotiatedBlkSize = BlkSize;

  // Receive sequential DATA blocks until short block (< BlkSize)
  for (;;) {
    CSM_BOOL  GotBlock = CSM_FALSE;
    for (Retries = 0; Retries < 5u && !GotBlock; Retries++) {
      CSM_U32  Poll;
      if (Retries > 0) {
        // Re-send ACK for previous block on timeout
        NetWriteBe16 (AckPkt + 0, TFTP_OP_ACK);
        NetWriteBe16 (AckPkt + 2, (CSM_U16)(ExpBlock - 1u));
        PxeSendUdpIpv4 (Net, Pxe->ClientMac, DstMac, Pxe->ClientIp, ServerIp,
                        ClientPort, ServerTid, IpId++, AckPkt, 4u);
      }

      for (Poll = 0; Poll < 128u; Poll++) {
        CSM_U32       Len = Net->NetRx (Net->Ctx, RxFrame, sizeof (RxFrame));
        CSM_U32       SrcIp, DstIp, UdpLen;
        CSM_U16       SrcPort, DstPort, Op;
        const CSM_U8  *Udp;

        if (Len == 0) {
          continue;
        }
        if (Len >= ETH_HDR_LEN + ARP_PKT_LEN && NetReadBe16 (RxFrame + 12) == ETH_TYPE_ARP) {
          PxeHandleIncomingArpRequest (Pxe, Net, RxFrame, Len);
          continue;
        }
        if (!PxeParseUdpIpv4 (RxFrame, Len, &SrcIp, &DstIp, &SrcPort, &DstPort, &Udp, &UdpLen)) {
          continue;
        }
        if (SrcIp != ServerIp || SrcPort != ServerTid || DstPort != ClientPort || UdpLen < 4u) {
          continue;
        }

        Op = NetReadBe16 (Udp);
        if (Op == TFTP_OP_ERROR) {
          Pxe->LastTftpError = NetReadBe16 (Udp + 2);
          CsmStrCopy (Pxe->LastErrorMsg, sizeof (Pxe->LastErrorMsg),
                      (UdpLen > 4u) ? (const char *)(Udp + 4) : "TFTP ERROR");
          return CSM_FALSE;
        }
        if (Op != TFTP_OP_DATA) {
          continue;
        }

        {
          CSM_U16  Blk     = NetReadBe16 (Udp + 2);
          CSM_U32  DataLen = UdpLen - 4u;

          if (Blk == (CSM_U16)(ExpBlock - 1u)) {
            // Duplicate of previous block -> re-ACK
            NetWriteBe16 (AckPkt + 0, TFTP_OP_ACK);
            NetWriteBe16 (AckPkt + 2, Blk);
            PxeSendUdpIpv4 (Net, Pxe->ClientMac, DstMac, Pxe->ClientIp, ServerIp,
                            ClientPort, ServerTid, IpId++, AckPkt, 4u);
            continue;
          }
          if (Blk != ExpBlock) {
            continue;
          }
          if (Received + DataLen > OutCap) {
            CsmStrCopy (Pxe->LastErrorMsg, sizeof (Pxe->LastErrorMsg), "TFTP image exceeds buffer");
            return CSM_FALSE;
          }
          if (DataLen > 0) {
            CsmCopyMem (OutBuf + Received, Udp + 4, DataLen);
            Received += DataLen;
          }

          NetWriteBe16 (AckPkt + 0, TFTP_OP_ACK);
          NetWriteBe16 (AckPkt + 2, Blk);
          PxeSendUdpIpv4 (Net, Pxe->ClientMac, DstMac, Pxe->ClientIp, ServerIp,
                          ClientPort, ServerTid, IpId++, AckPkt, 4u);

          ExpBlock = (CSM_U16)(ExpBlock + 1u);
          GotBlock = CSM_TRUE;
          if (DataLen < BlkSize) {
            *OutLen              = Received;
            Pxe->DownloadedBytes = Received;
            return CSM_TRUE;
          }
          break;
        }
      }
    }
    if (!GotBlock) {
      CsmStrCopy (Pxe->LastErrorMsg, sizeof (Pxe->LastErrorMsg), "TFTP DATA timeout");
      return CSM_FALSE;
    }
  }
}

CSM_BOOL
CsmPxeBoot (
  CSM_PXE_STATE           *Pxe,
  const CSM_NET_HOST_OPS  *Net,
  CSM_U8                  *OutBuf,
  CSM_U32                 OutCap,
  CSM_U32                 *OutLen
  )
{
  CSM_U8           DhcpBuf[576];
  CSM_U32          DhcpLen;
  CSM_U8           RxFrame[CSM_E1000_MAX_FRAME_SIZE];
  PXE_DHCP_PARSED  Offer;
  PXE_DHCP_PARSED  Ack;
  CSM_U32          Xid;
  CSM_U16          IpId     = 1u;
  CSM_BOOL         GotOffer = CSM_FALSE;
  CSM_BOOL         GotAck   = CSM_FALSE;
  CSM_U32          Attempt;
  CSM_U32          Poll;
  CSM_U32          NextHopIp;

  if (!Pxe || !Net || !Net->NetTx || !Net->NetRx || !OutBuf || !OutLen) {
    return CSM_FALSE;
  }
  *OutLen = 0;

  if (Net->NetLinkUp && !Net->NetLinkUp (Net->Ctx)) {
    CsmStrCopy (Pxe->LastErrorMsg, sizeof (Pxe->LastErrorMsg), "Network link down");
    return CSM_FALSE;
  }

  Xid = ++Pxe->LastXid;

  // --- Step 1A: DHCPDISCOVER -> DHCPOFFER ---
  DhcpLen = PxeBuildDhcpPacket (Pxe, DHCP_MSG_DISCOVER, Xid, 0u, 0u, DhcpBuf, sizeof (DhcpBuf));
  if (DhcpLen == 0) {
    return CSM_FALSE;
  }
  Pxe->CachedDiscoverLen = CSM_MIN (DhcpLen, CSM_PXE_BOOTP_CACHE_MAX);
  CsmCopyMem (Pxe->CachedDiscover, DhcpBuf, Pxe->CachedDiscoverLen);

  CsmZeroMem (&Offer, sizeof (Offer));
  for (Attempt = 0; Attempt < 4u && !GotOffer; Attempt++) {
    if (!PxeSendUdpIpv4 (Net, Pxe->ClientMac, sBcastMac, 0x00000000u, 0xFFFFFFFFu,
                         DHCP_CLI_PORT, DHCP_SRV_PORT, IpId++, DhcpBuf, DhcpLen))
    {
      return CSM_FALSE;
    }
    for (Poll = 0; Poll < 128u; Poll++) {
      CSM_U32       Len = Net->NetRx (Net->Ctx, RxFrame, sizeof (RxFrame));
      CSM_U32       SrcIp, DstIp, UdpLen;
      CSM_U16       SrcPort, DstPort;
      const CSM_U8  *Udp;

      if (Len == 0) {
        continue;
      }
      if (!PxeParseUdpIpv4 (RxFrame, Len, &SrcIp, &DstIp, &SrcPort, &DstPort, &Udp, &UdpLen)) {
        continue;
      }
      if (SrcPort != DHCP_SRV_PORT || DstPort != DHCP_CLI_PORT) {
        continue;
      }
      if (PxeParseDhcpReply (Udp, UdpLen, Xid, Pxe->ClientMac, &Offer) &&
          Offer.MsgType == DHCP_MSG_OFFER && Offer.Yiaddr != 0)
      {
        if (Offer.ServerId == 0) {
          Offer.ServerId = SrcIp;
        }
        GotOffer = CSM_TRUE;
        break;
      }
    }
  }
  if (!GotOffer) {
    CsmStrCopy (Pxe->LastErrorMsg, sizeof (Pxe->LastErrorMsg), "DHCPDISCOVER timeout (no OFFER)");
    return CSM_FALSE;
  }

  // --- Step 1B: DHCPREQUEST -> DHCPACK ---
  DhcpLen = PxeBuildDhcpPacket (Pxe, DHCP_MSG_REQUEST, Xid, Offer.Yiaddr, Offer.ServerId,
                                DhcpBuf, sizeof (DhcpBuf));
  if (DhcpLen == 0) {
    return CSM_FALSE;
  }

  CsmZeroMem (&Ack, sizeof (Ack));
  for (Attempt = 0; Attempt < 4u && !GotAck; Attempt++) {
    if (!PxeSendUdpIpv4 (Net, Pxe->ClientMac, sBcastMac, 0x00000000u, 0xFFFFFFFFu,
                         DHCP_CLI_PORT, DHCP_SRV_PORT, IpId++, DhcpBuf, DhcpLen))
    {
      return CSM_FALSE;
    }
    for (Poll = 0; Poll < 128u; Poll++) {
      CSM_U32       Len = Net->NetRx (Net->Ctx, RxFrame, sizeof (RxFrame));
      CSM_U32       SrcIp, DstIp, UdpLen;
      CSM_U16       SrcPort, DstPort;
      const CSM_U8  *Udp;

      if (Len == 0) {
        continue;
      }
      if (!PxeParseUdpIpv4 (RxFrame, Len, &SrcIp, &DstIp, &SrcPort, &DstPort, &Udp, &UdpLen)) {
        continue;
      }
      if (SrcPort != DHCP_SRV_PORT || DstPort != DHCP_CLI_PORT) {
        continue;
      }
      if (PxeParseDhcpReply (Udp, UdpLen, Xid, Pxe->ClientMac, &Ack) &&
          Ack.MsgType == DHCP_MSG_ACK && Ack.Yiaddr != 0)
      {
        Pxe->CachedAckLen = CSM_MIN (UdpLen, CSM_PXE_BOOTP_CACHE_MAX);
        CsmCopyMem (Pxe->CachedAck, Udp, Pxe->CachedAckLen);
        GotAck = CSM_TRUE;
        break;
      }
    }
  }
  if (!GotAck) {
    CsmStrCopy (Pxe->LastErrorMsg, sizeof (Pxe->LastErrorMsg), "DHCPREQUEST timeout (no ACK)");
    return CSM_FALSE;
  }

  Pxe->ClientIp     = Ack.Yiaddr;
  Pxe->DhcpServerId = (Ack.ServerId != 0) ? Ack.ServerId : Offer.ServerId;
  Pxe->ServerIp     = (Ack.Siaddr != 0) ? Ack.Siaddr :
                      ((Ack.TftpOptIp != 0) ? Ack.TftpOptIp :
                       ((Offer.Siaddr != 0) ? Offer.Siaddr : Pxe->DhcpServerId));
  Pxe->SubnetMask   = (Ack.SubnetMask != 0) ? Ack.SubnetMask : Offer.SubnetMask;
  Pxe->GatewayIp    = (Ack.GatewayIp != 0) ? Ack.GatewayIp : Offer.GatewayIp;
  Pxe->DnsIp        = (Ack.DnsIp != 0) ? Ack.DnsIp : Offer.DnsIp;
  if (Ack.BootFile[0] != '\0') {
    CsmStrCopy (Pxe->BootFile, sizeof (Pxe->BootFile), Ack.BootFile);
  } else {
    CsmStrCopy (Pxe->BootFile, sizeof (Pxe->BootFile), Offer.BootFile);
  }
  if (Pxe->BootFile[0] == '\0') {
    CsmStrCopy (Pxe->LastErrorMsg, sizeof (Pxe->LastErrorMsg), "DHCP ACK missing bootfile");
    return CSM_FALSE;
  }

  // --- Step 2: ARP resolution for NextHopIp ---
  NextHopIp = Pxe->ServerIp;
  if (Pxe->SubnetMask != 0 && Pxe->GatewayIp != 0 &&
      (Pxe->ServerIp & Pxe->SubnetMask) != (Pxe->ClientIp & Pxe->SubnetMask))
  {
    NextHopIp = Pxe->GatewayIp;
  }
  if (!PxeResolveArp (Pxe, Net, NextHopIp, Pxe->ServerMac)) {
    CsmStrCopy (Pxe->LastErrorMsg, sizeof (Pxe->LastErrorMsg), "ARP resolution failed");
    return CSM_FALSE;
  }

  // --- Step 3: TFTP RRQ / OACK / DATA / ACK ---
  if (!CsmPxeTftpDownload (Pxe, Net, Pxe->ServerIp, Pxe->BootFile, OutBuf, OutCap, OutLen)) {
    return CSM_FALSE;
  }

  Pxe->Valid = CSM_TRUE;
  return CSM_TRUE;
}

// ---------------------------------------------------------------------------
// Legacy BIOS PXE Option ROM Builder (0xC8000) & Real-Mode UNDI/PXE Trap (0x0518)
// ---------------------------------------------------------------------------

static CSM_U8
PxeChecksum8 (
  const CSM_U8  *Buf,
  CSM_U32       Len
  )
{
  CSM_U8   Sum = 0;
  CSM_U32  I;

  for (I = 0; I < Len; I++) {
    Sum = (CSM_U8)(Sum + Buf[I]);
  }
  return (CSM_U8)(0u - Sum);
}

CSM_U32
CsmPxeBuildOptionRom (
  CSM_PXE_STATE  *Pxe,
  CSM_U8         *RomBuf,
  CSM_U32        RomCap,
  CSM_U16        RomSeg
  )
{
  const CSM_U32  RomSize        = 0x2000u;  // 8 KiB (16 x 512B blocks)
  const CSM_U16  PcirOff        = 0x0040u;
  const CSM_U16  PnpOff         = 0x0060u;
  const CSM_U16  VendorStrOff   = 0x0090u;
  const CSM_U16  ProdStrOff     = 0x00B0u;
  const CSM_U16  InitEntryOff   = 0x0100u;
  const CSM_U16  BevEntryOff    = 0x0110u;
  const CSM_U16  PxenvStubOff   = 0x0120u;
  const CSM_U16  BangPxeStubOff = 0x0130u;
  const CSM_U16  PxenvPlusOff   = 0x0200u;  // 44 bytes (16-byte aligned)
  const CSM_U16  BangPxeOff     = 0x0240u;  // 88 bytes (16-byte aligned)
  const CSM_U16  DiscCacheOff   = 0x0400u;  // 576 bytes cached DHCPDISCOVER
  const CSM_U16  AckCacheOff    = 0x0680u;  // 576 bytes cached DHCPACK

  if (!Pxe || !RomBuf || RomCap < RomSize) {
    return 0;
  }

  CsmZeroMem (RomBuf, RomSize);
  if (RomSeg == 0) {
    RomSeg = (CSM_U16)(CSM_GPA_PXEROM_BASE >> 4);
  }

  // Option ROM Header
  RomBuf[0x00] = 0x55u;
  RomBuf[0x01] = 0xAAu;
  RomBuf[0x02] = (CSM_U8)(RomSize / 512u);
  // 0x03: JMP near InitEntryOff (E9 rel16, rel16 = InitEntryOff - 6)
  RomBuf[0x03] = 0xE9u;
  CsmWriteLe16 (RomBuf + 0x04, (CSM_U16)(InitEntryOff - 6u));
  CsmWriteLe16 (RomBuf + 0x18, PcirOff);
  CsmWriteLe16 (RomBuf + 0x1A, PnpOff);

  // PCI Data Structure ("PCIR", 24 bytes)
  CsmCopyMem (RomBuf + PcirOff + 0x00, "PCIR", 4u);
  CsmWriteLe16 (RomBuf + PcirOff + 0x04, CSM_PCI_VEN_INTEL);
  CsmWriteLe16 (RomBuf + PcirOff + 0x06, CSM_PCI_DID_E1000_82540);
  CsmWriteLe16 (RomBuf + PcirOff + 0x0A, 24u);  // Struct length
  RomBuf[PcirOff + 0x0C] = 0x00u;               // Struct rev
  RomBuf[PcirOff + 0x0D] = 0x00u;               // ProgIf
  RomBuf[PcirOff + 0x0E] = 0x00u;               // SubClass (Ethernet)
  RomBuf[PcirOff + 0x0F] = 0x02u;               // BaseClass (Network)
  CsmWriteLe16 (RomBuf + PcirOff + 0x10, (CSM_U16)(RomSize / 512u));
  CsmWriteLe16 (RomBuf + PcirOff + 0x12, 0x0201u);  // Rev 2.1
  RomBuf[PcirOff + 0x14] = 0x00u;                   // Code type = x86
  RomBuf[PcirOff + 0x15] = 0x80u;                   // Last image indicator

  // PnP Expansion Header ("$PnP", 32 bytes)
  CsmCopyMem (RomBuf + PnpOff + 0x00, "$PnP", 4u);
  RomBuf[PnpOff + 0x04] = 0x01u;
  RomBuf[PnpOff + 0x05] = 0x02u;  // 32 bytes (2 * 16)
  CsmWriteLe16 (RomBuf + PnpOff + 0x06, 0x0000u);
  CsmWriteLe16 (RomBuf + PnpOff + 0x0E, VendorStrOff);
  CsmWriteLe16 (RomBuf + PnpOff + 0x10, ProdStrOff);
  RomBuf[PnpOff + 0x12] = 0x02u;  // Network
  RomBuf[PnpOff + 0x13] = 0x00u;  // Ethernet
  RomBuf[PnpOff + 0x14] = 0x00u;
  RomBuf[PnpOff + 0x15] = 0x64u;  // Device Indicators (IPL/Bootable)
  CsmWriteLe16 (RomBuf + PnpOff + 0x1A, BevEntryOff);
  RomBuf[PnpOff + 0x09] = PxeChecksum8 (RomBuf + PnpOff, 32u);

  CsmStrCopy ((char *)(RomBuf + VendorStrOff), 32u, "Aurora Silicon");
  CsmStrCopy ((char *)(RomBuf + ProdStrOff), 48u, "Aurora PXE-2.1 UNDI (e1000)");

  // Real-mode Init Entry (0x0100): MOV AX, 0x0020; RETF (BBS PnP compliant)
  RomBuf[InitEntryOff + 0] = 0xB8u;
  RomBuf[InitEntryOff + 1] = 0x20u;
  RomBuf[InitEntryOff + 2] = 0x00u;
  RomBuf[InitEntryOff + 3] = 0xCBu;

  // Real-mode BEV Entry (0x0110): PUSH DX; MOV DX, 0x0518; MOV AL, 0x03; OUT DX, AL; POP DX; RETF
  RomBuf[BevEntryOff + 0] = 0x52u;
  RomBuf[BevEntryOff + 1] = 0xBAu;
  CsmWriteLe16 (RomBuf + BevEntryOff + 2, CSM_PIO_PXE_TRAP);
  RomBuf[BevEntryOff + 4] = 0xB0u;
  RomBuf[BevEntryOff + 5] = 0x03u;
  RomBuf[BevEntryOff + 6] = 0xEEu;
  RomBuf[BevEntryOff + 7] = 0x5Au;
  RomBuf[BevEntryOff + 8] = 0xCBu;

  // Real-mode PXENV+ Entry Stub (0x0120):
  //   PUSH DX; MOV DX, 0x0518; MOV AL, 0x01; OUT DX, AL; POP DX; RETF
  RomBuf[PxenvStubOff + 0] = 0x52u;
  RomBuf[PxenvStubOff + 1] = 0xBAu;
  CsmWriteLe16 (RomBuf + PxenvStubOff + 2, CSM_PIO_PXE_TRAP);
  RomBuf[PxenvStubOff + 4] = 0xB0u;
  RomBuf[PxenvStubOff + 5] = 0x01u;
  RomBuf[PxenvStubOff + 6] = 0xEEu;
  RomBuf[PxenvStubOff + 7] = 0x5Au;
  RomBuf[PxenvStubOff + 8] = 0xCBu;

  // Real-mode !PXE Entry Stub (0x0130):
  //   PUSH DX; MOV DX, 0x0518; MOV AL, 0x02; OUT DX, AL; POP DX; RETF
  RomBuf[BangPxeStubOff + 0] = 0x52u;
  RomBuf[BangPxeStubOff + 1] = 0xBAu;
  CsmWriteLe16 (RomBuf + BangPxeStubOff + 2, CSM_PIO_PXE_TRAP);
  RomBuf[BangPxeStubOff + 4] = 0xB0u;
  RomBuf[BangPxeStubOff + 5] = 0x02u;
  RomBuf[BangPxeStubOff + 6] = 0xEEu;
  RomBuf[BangPxeStubOff + 7] = 0x5Au;
  RomBuf[BangPxeStubOff + 8] = 0xCBu;

  // PXENV+ Structure (44 bytes, PXE 2.1 spec section 4.4.4):
  //   0x00(6) Sig, 0x06(2) Ver, 0x08(1) Len=44, 0x09(1) Csum, 0x0A(4) RMEntry,
  //   0x0E(4) PMOffset, 0x12(2) PMSelector, 0x14(2) StackSeg, 0x16(2) StackSize,
  //   0x18(2) BC_CodeSeg, 0x1A(2) BC_CodeSize, 0x1C(2) BC_DataSeg, 0x1E(2) BC_DataSize,
  //   0x20(2) UNDIDataSeg, 0x22(2) UNDIDataSize, 0x24(2) UNDICodeSeg, 0x26(2) UNDICodeSize,
  //   0x28(4) PXEPtr (Off16, Seg16)
  CsmCopyMem (RomBuf + PxenvPlusOff + 0x00, "PXENV+", 6u);
  CsmWriteLe16 (RomBuf + PxenvPlusOff + 0x06, 0x0201u);  // Version 2.1
  RomBuf[PxenvPlusOff + 0x08] = 44u;                     // Length
  CsmWriteLe16 (RomBuf + PxenvPlusOff + 0x0A, PxenvStubOff);
  CsmWriteLe16 (RomBuf + PxenvPlusOff + 0x0C, RomSeg);   // RMEntry = RomSeg:PxenvStubOff
  CsmWriteLe32 (RomBuf + PxenvPlusOff + 0x0E, ((CSM_U32)RomSeg << 4) + PxenvStubOff);
  CsmWriteLe16 (RomBuf + PxenvPlusOff + 0x14, RomSeg);   // StackSeg
  CsmWriteLe16 (RomBuf + PxenvPlusOff + 0x16, 0x1000u);  // StackSize
  CsmWriteLe16 (RomBuf + PxenvPlusOff + 0x18, RomSeg);   // BC_CodeSeg
  CsmWriteLe16 (RomBuf + PxenvPlusOff + 0x1A, 0x1000u);  // BC_CodeSize
  CsmWriteLe16 (RomBuf + PxenvPlusOff + 0x1C, RomSeg);   // BC_DataSeg
  CsmWriteLe16 (RomBuf + PxenvPlusOff + 0x1E, 0x1000u);  // BC_DataSize
  CsmWriteLe16 (RomBuf + PxenvPlusOff + 0x20, RomSeg);   // UNDIDataSeg
  CsmWriteLe16 (RomBuf + PxenvPlusOff + 0x22, 0x1000u);  // UNDIDataSize
  CsmWriteLe16 (RomBuf + PxenvPlusOff + 0x24, RomSeg);   // UNDICodeSeg
  CsmWriteLe16 (RomBuf + PxenvPlusOff + 0x26, 0x1000u);  // UNDICodeSize
  CsmWriteLe16 (RomBuf + PxenvPlusOff + 0x28, BangPxeOff);
  CsmWriteLe16 (RomBuf + PxenvPlusOff + 0x2A, RomSeg);
  RomBuf[PxenvPlusOff + 0x09] = PxeChecksum8 (RomBuf + PxenvPlusOff, 44u);

  // !PXE Structure (88 bytes, PXE 2.1 spec section 4.4.5)
  CsmCopyMem (RomBuf + BangPxeOff + 0x00, "!PXE", 4u);
  RomBuf[BangPxeOff + 0x04] = 88u;    // StructLength
  RomBuf[BangPxeOff + 0x06] = 0x00u;  // StructRev
  CsmWriteLe16 (RomBuf + BangPxeOff + 0x10, BangPxeStubOff);
  CsmWriteLe16 (RomBuf + BangPxeOff + 0x12, RomSeg);  // EntryPointSP
  CsmWriteLe16 (RomBuf + BangPxeOff + 0x14, BangPxeStubOff);
  CsmWriteLe16 (RomBuf + BangPxeOff + 0x16, RomSeg);  // EntryPointESP
  RomBuf[BangPxeOff + 0x1E] = 7u;     // SegDescCnt (Stack, UNDIData, UNDICode, UNDICodeW, BCData, BCCode, BCCodeW)
  {
    CSM_U32  SIdx;
    for (SIdx = 0; SIdx < 7u; SIdx++) {
      CSM_U32  DescOff = BangPxeOff + 0x20u + SIdx * 8u;
      CsmWriteLe16 (RomBuf + DescOff + 0, RomSeg);
      CsmWriteLe32 (RomBuf + DescOff + 2, (CSM_U32)RomSeg << 4);
      CsmWriteLe16 (RomBuf + DescOff + 6, (CSM_U16)RomSize);
    }
  }
  RomBuf[BangPxeOff + 0x05] = PxeChecksum8 (RomBuf + BangPxeOff, 88u);

  // Copy cached DHCP packets into Option ROM so PXENV_GET_CACHED_INFO can hand out Seg:Off
  if (Pxe->CachedDiscoverLen > 0) {
    CsmCopyMem (RomBuf + DiscCacheOff, Pxe->CachedDiscover, Pxe->CachedDiscoverLen);
  }
  if (Pxe->CachedAckLen > 0) {
    CsmCopyMem (RomBuf + AckCacheOff, Pxe->CachedAck, Pxe->CachedAckLen);
  }

  // Final byte = Option ROM checksum so sum(RomBuf[0..RomSize-1]) == 0 mod 256
  RomBuf[RomSize - 1u] = PxeChecksum8 (RomBuf, RomSize - 1u);

  Pxe->RomSeg               = RomSeg;
  Pxe->PxenvPlusOff         = PxenvPlusOff;
  Pxe->BangPxeOff           = BangPxeOff;
  Pxe->CachedDiscoverRomOff = DiscCacheOff;
  Pxe->CachedAckRomOff      = AckCacheOff;
  return RomSize;
}

static CSM_U64
PxeSegOffToPhys (
  CSM_U16  Seg,
  CSM_U16  Off
  )
{
  return ((CSM_U64)Seg << 4) + (CSM_U64)Off;
}

void
CsmPxeHandleTrap (
  CSM_PXE_STATE           *Pxe,
  const CSM_NET_HOST_OPS  *Net,
  const CSM_NET_BUS_OPS   *Bus,
  CSM_U8                  EntryKind,
  CSM_U16                 *Ax,
  CSM_U16                 Bx,
  CSM_U16                 Es,
  CSM_U16                 Di,
  CSM_U16                 Ss,
  CSM_U16                 Sp
  )
{
  CSM_U16  Opcode   = 0;
  CSM_U16  ParamSeg = 0;
  CSM_U16  ParamOff = 0;
  CSM_U64  ParamGpa;
  CSM_U16  Status   = 0x0000u;  // PXENV_STATUS_SUCCESS
  CSM_U8   Buf[256];

  if (!Pxe || !Bus || !Bus->DmaRead || !Bus->DmaWrite || !Ax) {
    return;
  }

  if (EntryKind == 1u) {
    // PXENV+ register calling convention: BX = opcode, ES:DI = parameter struct
    Opcode   = Bx;
    ParamSeg = Es;
    ParamOff = Di;
  } else if (EntryKind == 2u) {
    // !PXE stack calling convention: stub pushed DX (2B), FAR CALL pushed IP(2B), CS(2B),
    // then caller pushed ParamSeg, ParamOff, Opcode -> [SP+6]=Opcode, [SP+8]=Off, [SP+10]=Seg
    CSM_U8   Args[6];
    CSM_U64  StkGpa = PxeSegOffToPhys (Ss, (CSM_U16)(Sp + 6u));
    if (!Bus->DmaRead (Bus->Ctx, StkGpa, 6u, Args)) {
      *Ax = 0x0001u;
      return;
    }
    Opcode   = CsmReadLe16 (Args + 0);
    ParamOff = CsmReadLe16 (Args + 2);
    ParamSeg = CsmReadLe16 (Args + 4);
  } else {
    *Ax = 0x0000u;
    return;
  }

  ParamGpa = PxeSegOffToPhys (ParamSeg, ParamOff);

  switch (Opcode) {
    case 0x0071u:  // PXENV_GET_CACHED_INFO
    {
      // Struct: u16 Status, u16 PacketType (1=DISCOVER, 2=ACK, 3=CACHED_REPLY),
      //         u16 BufferSize, u16 BufferOff, u16 BufferSeg, u16 BufferLimit
      CSM_U16       PktType;
      CSM_U16       BufSize;
      CSM_U16       DstOff;
      CSM_U16       DstSeg;
      const CSM_U8  *Src    = (const CSM_U8 *)0;
      CSM_U32       SrcLen  = 0;
      CSM_U16       RomOff  = 0;

      if (!Bus->DmaRead (Bus->Ctx, ParamGpa, 12u, Buf)) {
        Status = 0x0001u;
        break;
      }
      PktType = CsmReadLe16 (Buf + 2);
      BufSize = CsmReadLe16 (Buf + 4);
      DstOff  = CsmReadLe16 (Buf + 6);
      DstSeg  = CsmReadLe16 (Buf + 8);

      if (PktType == 1u) {
        Src    = Pxe->CachedDiscover;
        SrcLen = Pxe->CachedDiscoverLen;
        RomOff = Pxe->CachedDiscoverRomOff;
      } else if (PktType == 2u || PktType == 3u) {
        Src    = Pxe->CachedAck;
        SrcLen = Pxe->CachedAckLen;
        RomOff = Pxe->CachedAckRomOff;
      }

      if (!Src || SrcLen == 0) {
        Status = 0x0001u;
        break;
      }

      if (BufSize == 0 && DstSeg == 0 && DstOff == 0) {
        // Return pointer to ROM-resident cached packet
        CsmWriteLe16 (Buf + 4, (CSM_U16)SrcLen);
        CsmWriteLe16 (Buf + 6, RomOff);
        CsmWriteLe16 (Buf + 8, Pxe->RomSeg);
        CsmWriteLe16 (Buf + 10, (CSM_U16)CSM_PXE_BOOTP_CACHE_MAX);
      } else {
        CSM_U32  CopyLen = CSM_MIN ((CSM_U32)BufSize, SrcLen);
        Bus->DmaWrite (Bus->Ctx, PxeSegOffToPhys (DstSeg, DstOff), CopyLen, Src);
        CsmWriteLe16 (Buf + 4, (CSM_U16)CopyLen);
        CsmWriteLe16 (Buf + 10, (CSM_U16)SrcLen);
      }
      CsmWriteLe16 (Buf + 0, 0x0000u);
      Bus->DmaWrite (Bus->Ctx, ParamGpa, 12u, Buf);
      break;
    }

    case 0x0001u:  // PXENV_UNDI_STARTUP
    case 0x0002u:  // PXENV_UNDI_CLEANUP
    case 0x0003u:  // PXENV_UNDI_INITIALIZE
    case 0x0004u:  // PXENV_UNDI_RESET_ADAPTER
    case 0x0005u:  // PXENV_UNDI_SHUTDOWN
      CsmWriteLe16 (Buf, 0x0000u);
      Bus->DmaWrite (Bus->Ctx, ParamGpa, 2u, Buf);
      break;

    case 0x0006u:  // PXENV_UNDI_OPEN
      Pxe->UndiOpen = CSM_TRUE;
      CsmWriteLe16 (Buf, 0x0000u);
      Bus->DmaWrite (Bus->Ctx, ParamGpa, 2u, Buf);
      break;

    case 0x0007u:  // PXENV_UNDI_CLOSE
      Pxe->UndiOpen = CSM_FALSE;
      CsmWriteLe16 (Buf, 0x0000u);
      Bus->DmaWrite (Bus->Ctx, ParamGpa, 2u, Buf);
      break;

    case 0x0008u:  // PXENV_UNDI_TRANSMIT
    {
      // Struct: u16 Status, u8 Protocol, u8 XmitFlag, SEGOFF16 DestAddr, SEGOFF16 TBD
      // TBD: u16 ImmedLength, SEGOFF16 Xmit, u16 DataBlkCount, {u8 TDDataType, u8 TP, u16 Len, SEGOFF16 Ptr}[]
      CSM_U8   Tbd[32];
      CSM_U8   Frame[CSM_E1000_MAX_FRAME_SIZE];
      CSM_U32  FrameLen = 0;
      CSM_U8   Proto;
      CSM_U8   XmitFlag;
      CSM_U16  DestOff, DestSeg, TbdOff, TbdSeg;
      CSM_U16  ImmLen, XmitOff, XmitSeg, BlkCnt;
      CSM_U32  BIdx;

      if (!Bus->DmaRead (Bus->Ctx, ParamGpa, 12u, Buf)) {
        Status = 0x0001u;
        break;
      }
      Proto    = Buf[2];
      XmitFlag = Buf[3];
      DestOff  = CsmReadLe16 (Buf + 4);
      DestSeg  = CsmReadLe16 (Buf + 6);
      TbdOff   = CsmReadLe16 (Buf + 8);
      TbdSeg   = CsmReadLe16 (Buf + 10);

      if (!Bus->DmaRead (Bus->Ctx, PxeSegOffToPhys (TbdSeg, TbdOff), 8u, Tbd)) {
        Status = 0x0001u;
        break;
      }
      ImmLen  = CsmReadLe16 (Tbd + 0);
      XmitOff = CsmReadLe16 (Tbd + 2);
      XmitSeg = CsmReadLe16 (Tbd + 4);
      BlkCnt  = CsmReadLe16 (Tbd + 6);

      if (Proto != 0u) {
        // Prepend Ethernet II header when Protocol != P_UNKNOWN (0)
        CSM_U8   DstMac[6];
        CSM_U16  EthType = (Proto == 2u) ? ETH_TYPE_ARP : ETH_TYPE_IPV4;
        if (XmitFlag & 0x01u) {
          CsmCopyMem (DstMac, sBcastMac, 6u);
        } else if (!Bus->DmaRead (Bus->Ctx, PxeSegOffToPhys (DestSeg, DestOff), 6u, DstMac)) {
          CsmCopyMem (DstMac, sBcastMac, 6u);
        }
        CsmCopyMem (Frame + 0, DstMac, 6u);
        CsmCopyMem (Frame + 6, Pxe->ClientMac, 6u);
        NetWriteBe16 (Frame + 12, EthType);
        FrameLen = ETH_HDR_LEN;
      }

      if (ImmLen > 0 && FrameLen + ImmLen <= sizeof (Frame)) {
        if (Bus->DmaRead (Bus->Ctx, PxeSegOffToPhys (XmitSeg, XmitOff), ImmLen, Frame + FrameLen)) {
          FrameLen += ImmLen;
        }
      }
      for (BIdx = 0; BIdx < BlkCnt && BIdx < 8u; BIdx++) {
        CSM_U8   BlkDesc[8];
        CSM_U16  BLen, BOff, BSeg;
        if (!Bus->DmaRead (Bus->Ctx, PxeSegOffToPhys (TbdSeg, (CSM_U16)(TbdOff + 8u + BIdx * 8u)),
                           8u, BlkDesc))
        {
          break;
        }
        BLen = CsmReadLe16 (BlkDesc + 2);
        BOff = CsmReadLe16 (BlkDesc + 4);
        BSeg = CsmReadLe16 (BlkDesc + 6);
        if (BLen > 0 && FrameLen + BLen <= sizeof (Frame)) {
          if (Bus->DmaRead (Bus->Ctx, PxeSegOffToPhys (BSeg, BOff), BLen, Frame + FrameLen)) {
            FrameLen += BLen;
          }
        }
      }

      if (Net && Net->NetTx && FrameLen >= 14u) {
        Net->NetTx (Net->Ctx, Frame, FrameLen);
      }
      CsmWriteLe16 (Buf, 0x0000u);
      Bus->DmaWrite (Bus->Ctx, ParamGpa, 2u, Buf);
      break;
    }

    case 0x000Cu:  // PXENV_UNDI_GET_INFORMATION
      CsmZeroMem (Buf, 44u);
      CsmWriteLe16 (Buf + 0, 0x0000u);          // Status
      CsmWriteLe16 (Buf + 2, CSM_PIO_E1000_BASE);
      CsmWriteLe16 (Buf + 4, CSM_IRQ_E1000);
      CsmWriteLe16 (Buf + 6, 1500u);            // MaxTranUnit
      CsmWriteLe16 (Buf + 8, 1u);               // HwType = Ethernet
      CsmWriteLe16 (Buf + 10, 6u);              // HwAddrLen
      CsmCopyMem (Buf + 12, Pxe->ClientMac, 6u);
      CsmCopyMem (Buf + 28, Pxe->ClientMac, 6u);
      Bus->DmaWrite (Bus->Ctx, ParamGpa, 44u, Buf);
      break;

    case 0x000Du:  // PXENV_UNDI_GET_STATISTICS
      CsmZeroMem (Buf, 18u);
      CsmWriteLe16 (Buf + 0, 0x0000u);
      Bus->DmaWrite (Bus->Ctx, ParamGpa, 18u, Buf);
      break;

    case 0x0012u:  // PXENV_UNDI_GET_NIC_TYPE
      CsmZeroMem (Buf, 14u);
      CsmWriteLe16 (Buf + 0, 0x0000u);
      Buf[2] = 2u;  // PCI NIC
      CsmWriteLe16 (Buf + 3, CSM_PCI_VEN_INTEL);
      CsmWriteLe16 (Buf + 5, CSM_PCI_DID_E1000_82540);
      Buf[7] = 0x02u;  // BaseClass
      Buf[8] = 0x00u;  // SubClass
      Buf[9] = 0x00u;  // ProgIf
      CsmWriteLe16 (Buf + 10, (CSM_U16)((CSM_PCI_DEV_E1000 << 3) | CSM_PCI_FN_E1000));
      Bus->DmaWrite (Bus->Ctx, ParamGpa, 14u, Buf);
      break;

    case 0x0013u:  // PXENV_UNDI_GET_IFACE_INFO
      CsmZeroMem (Buf, 28u);
      CsmWriteLe16 (Buf + 0, 0x0000u);
      CsmStrCopy ((char *)(Buf + 2), 16u, "e1000");
      CsmWriteLe32 (Buf + 18, 1000000000u);  // 1 Gbps
      CsmWriteLe32 (Buf + 22, 0x0000000Fu);  // Broadcast/Multicast/Promisc
      Bus->DmaWrite (Bus->Ctx, ParamGpa, 28u, Buf);
      break;

    case 0x0014u:  // PXENV_UNDI_ISR
    {
      CSM_U16  FuncFlag;
      if (!Bus->DmaRead (Bus->Ctx, ParamGpa, 4u, Buf)) {
        Status = 0x0001u;
        break;
      }
      FuncFlag = CsmReadLe16 (Buf + 2);
      CsmZeroMem (Buf, 28u);
      CsmWriteLe16 (Buf + 0, 0x0000u);
      if (FuncFlag == 1u) {
        // PXENV_UNDI_ISR_IN_START -> report OURS if frame pending, else NOT_OURS
        CsmWriteLe16 (Buf + 2, 1u);  // NOT_OURS
      } else {
        // PXENV_UNDI_ISR_IN_PROCESS / GET_NEXT -> DONE (0)
        CsmWriteLe16 (Buf + 2, 0u);  // PXENV_UNDI_ISR_OUT_DONE
      }
      Bus->DmaWrite (Bus->Ctx, ParamGpa, 28u, Buf);
      break;
    }

    case 0x0020u:  // PXENV_TFTP_OPEN
    {
      // Struct: u16 Status, u32 ServerIP(BE), u32 GatewayIP(BE), u8 FileName[128],
      //         u16 TFTPPort(BE), u16 PacketSize
      CSM_U32  SrvIp;
      CSM_U16  ReqPktSz;
      CSM_U8   RrqPkt[256];
      CSM_U32  RrqLen;
      CSM_U8   RxFrame[CSM_E1000_MAX_FRAME_SIZE];
      CSM_U8   AckPkt[4];
      CSM_U32  Poll;
      CSM_BOOL Opened = CSM_FALSE;

      if (!Bus->DmaRead (Bus->Ctx, ParamGpa, 142u, Buf)) {
        Status = 0x0001u;
        break;
      }
      SrvIp    = NetReadBe32 (Buf + 2);
      Buf[137] = '\0';
      ReqPktSz = CsmReadLe16 (Buf + 140);
      if (SrvIp == 0) {
        SrvIp = Pxe->ServerIp;
      }
      if (ReqPktSz < 512u || ReqPktSz > 1432u) {
        ReqPktSz = 512u;
      }

      Pxe->TftpOpen       = CSM_FALSE;
      Pxe->TftpServerIp   = SrvIp;
      Pxe->TftpClientPort = (CSM_U16)(49152u + ((Pxe->LastXid++) & 0x3FFFu));
      Pxe->TftpBlkSize    = 512u;
      Pxe->TftpNextBlock  = 1u;
      Pxe->TftpEof        = CSM_FALSE;
      Pxe->TftpBlockLen   = 0;
      Pxe->TftpBlockOff   = 0;

      RrqLen = PxeBuildTftpRrq ((const char *)(Buf + 10), ReqPktSz, RrqPkt, sizeof (RrqPkt));
      if (Net && Net->NetTx && Net->NetRx && RrqLen > 0 &&
          PxeSendUdpIpv4 (Net, Pxe->ClientMac, Pxe->ServerMac, Pxe->ClientIp, SrvIp,
                          Pxe->TftpClientPort, TFTP_SRV_PORT, 300u, RrqPkt, RrqLen))
      {
        for (Poll = 0; Poll < 128u; Poll++) {
          CSM_U32       Len = Net->NetRx (Net->Ctx, RxFrame, sizeof (RxFrame));
          CSM_U32       RIp, DIp, ULen;
          CSM_U16       SPort, DPort, Op;
          const CSM_U8  *Udp;
          if (Len == 0 || !PxeParseUdpIpv4 (RxFrame, Len, &RIp, &DIp, &SPort, &DPort, &Udp, &ULen)) {
            continue;
          }
          if (RIp != SrvIp || DPort != Pxe->TftpClientPort || ULen < 2u) {
            continue;
          }
          Op = NetReadBe16 (Udp);
          if (Op == TFTP_OP_OACK) {
            Pxe->TftpServerTid = SPort;
            Pxe->TftpBlkSize   = ReqPktSz;
            NetWriteBe16 (AckPkt + 0, TFTP_OP_ACK);
            NetWriteBe16 (AckPkt + 2, 0u);
            PxeSendUdpIpv4 (Net, Pxe->ClientMac, Pxe->ServerMac, Pxe->ClientIp, SrvIp,
                            Pxe->TftpClientPort, SPort, 301u, AckPkt, 4u);
            Opened = CSM_TRUE;
            break;
          } else if (Op == TFTP_OP_DATA && ULen >= 4u && NetReadBe16 (Udp + 2) == 1u) {
            CSM_U32  DLen = ULen - 4u;
            Pxe->TftpServerTid = SPort;
            Pxe->TftpBlkSize   = 512u;
            Pxe->TftpBlockLen  = CSM_MIN (DLen, (CSM_U32)sizeof (Pxe->TftpBlockBuf));
            Pxe->TftpBlockOff  = 0;
            if (Pxe->TftpBlockLen > 0) {
              CsmCopyMem (Pxe->TftpBlockBuf, Udp + 4, Pxe->TftpBlockLen);
            }
            NetWriteBe16 (AckPkt + 0, TFTP_OP_ACK);
            NetWriteBe16 (AckPkt + 2, 1u);
            PxeSendUdpIpv4 (Net, Pxe->ClientMac, Pxe->ServerMac, Pxe->ClientIp, SrvIp,
                            Pxe->TftpClientPort, SPort, 301u, AckPkt, 4u);
            Pxe->TftpNextBlock = 2u;
            Pxe->TftpEof       = (DLen < Pxe->TftpBlkSize);
            Opened             = CSM_TRUE;
            break;
          } else if (Op == TFTP_OP_ERROR) {
            break;
          }
        }
      }

      if (Opened) {
        Pxe->TftpOpen = CSM_TRUE;
        CsmWriteLe16 (Buf + 0, 0x0000u);
        CsmWriteLe16 (Buf + 140, Pxe->TftpBlkSize);
        Bus->DmaWrite (Bus->Ctx, ParamGpa, 142u, Buf);
      } else {
        Status = 0x003Bu;
      }
      break;
    }

    case 0x0021u:  // PXENV_TFTP_CLOSE
      Pxe->TftpOpen = CSM_FALSE;
      CsmWriteLe16 (Buf, 0x0000u);
      Bus->DmaWrite (Bus->Ctx, ParamGpa, 2u, Buf);
      break;

    case 0x0022u:  // PXENV_TFTP_READ
    {
      // Struct: u16 Status, u16 PacketNumber, u16 BufferSize, SEGOFF16 Buffer
      CSM_U16  DstOff, DstSeg;
      CSM_U8   RxFrame[CSM_E1000_MAX_FRAME_SIZE];
      CSM_U8   AckPkt[4];
      CSM_U32  Poll;

      if (!Pxe->TftpOpen || !Bus->DmaRead (Bus->Ctx, ParamGpa, 10u, Buf)) {
        Status = 0x0001u;
        break;
      }
      DstOff = CsmReadLe16 (Buf + 6);
      DstSeg = CsmReadLe16 (Buf + 8);

      if (Pxe->TftpBlockLen > 0) {
        Bus->DmaWrite (Bus->Ctx, PxeSegOffToPhys (DstSeg, DstOff),
                       Pxe->TftpBlockLen, Pxe->TftpBlockBuf);
        CsmWriteLe16 (Buf + 0, 0x0000u);
        CsmWriteLe16 (Buf + 2, (CSM_U16)(Pxe->TftpNextBlock - 1u));
        CsmWriteLe16 (Buf + 4, (CSM_U16)Pxe->TftpBlockLen);
        Pxe->TftpBlockLen = 0;
        Bus->DmaWrite (Bus->Ctx, ParamGpa, 10u, Buf);
        break;
      }
      if (Pxe->TftpEof) {
        CsmWriteLe16 (Buf + 0, 0x0000u);
        CsmWriteLe16 (Buf + 2, Pxe->TftpNextBlock);
        CsmWriteLe16 (Buf + 4, 0u);
        Bus->DmaWrite (Bus->Ctx, ParamGpa, 10u, Buf);
        break;
      }

      Status = 0x003Cu;  // TFTP timeout if nothing received
      if (Net && Net->NetRx) {
        for (Poll = 0; Poll < 128u; Poll++) {
          CSM_U32       Len = Net->NetRx (Net->Ctx, RxFrame, sizeof (RxFrame));
          CSM_U32       RIp, DIp, ULen;
          CSM_U16       SPort, DPort;
          const CSM_U8  *Udp;
          if (Len == 0 || !PxeParseUdpIpv4 (RxFrame, Len, &RIp, &DIp, &SPort, &DPort, &Udp, &ULen)) {
            continue;
          }
          if (RIp != Pxe->TftpServerIp || SPort != Pxe->TftpServerTid ||
              DPort != Pxe->TftpClientPort || ULen < 4u)
          {
            continue;
          }
          if (NetReadBe16 (Udp) == TFTP_OP_DATA && NetReadBe16 (Udp + 2) == Pxe->TftpNextBlock) {
            CSM_U32  DLen = ULen - 4u;
            if (DLen > 0) {
              Bus->DmaWrite (Bus->Ctx, PxeSegOffToPhys (DstSeg, DstOff), DLen, Udp + 4);
            }
            NetWriteBe16 (AckPkt + 0, TFTP_OP_ACK);
            NetWriteBe16 (AckPkt + 2, Pxe->TftpNextBlock);
            PxeSendUdpIpv4 (Net, Pxe->ClientMac, Pxe->ServerMac, Pxe->ClientIp, Pxe->TftpServerIp,
                            Pxe->TftpClientPort, Pxe->TftpServerTid, 302u, AckPkt, 4u);
            CsmWriteLe16 (Buf + 0, 0x0000u);
            CsmWriteLe16 (Buf + 2, Pxe->TftpNextBlock);
            CsmWriteLe16 (Buf + 4, (CSM_U16)DLen);
            Bus->DmaWrite (Bus->Ctx, ParamGpa, 10u, Buf);
            Pxe->TftpNextBlock = (CSM_U16)(Pxe->TftpNextBlock + 1u);
            Pxe->TftpEof       = (DLen < Pxe->TftpBlkSize);
            Status             = 0x0000u;
            break;
          }
        }
      }
      break;
    }

    case 0x0023u:  // PXENV_TFTP_READ_FILE
    {
      // Struct: u16 Status, u8 FileName[128], u32 BufferSize, u32 Buffer (flat phys!),
      //         u32 ServerIP (BE), u32 GatewayIP (BE)
      CSM_U32  BufSize;
      CSM_U32  FlatBuf;
      CSM_U32  SrvIp;
      CSM_U8   Chunk[4096];
      CSM_U32  GotLen = 0;

      if (!Bus->DmaRead (Bus->Ctx, ParamGpa, 146u, Buf)) {
        Status = 0x0001u;
        break;
      }
      Buf[129] = '\0';
      BufSize  = CsmReadLe32 (Buf + 130);
      FlatBuf  = CsmReadLe32 (Buf + 134);
      SrvIp    = NetReadBe32 (Buf + 138);
      if (SrvIp == 0) {
        SrvIp = Pxe->ServerIp;
      }
      if (BufSize <= sizeof (Chunk) &&
          CsmPxeTftpDownload (Pxe, Net, SrvIp, (const char *)(Buf + 2),
                              Chunk, BufSize, &GotLen))
      {
        Bus->DmaWrite (Bus->Ctx, (CSM_U64)FlatBuf, GotLen, Chunk);
        CsmWriteLe32 (Buf + 130, GotLen);
        CsmWriteLe16 (Buf + 0, 0x0000u);
        Bus->DmaWrite (Bus->Ctx, ParamGpa, 134u, Buf);
      } else {
        Status = 0x003Bu;  // PXENV_STATUS_TFTP_FILE_NOT_FOUND
      }
      break;
    }

    case 0x0030u:  // PXENV_UDP_OPEN
      if (Bus->DmaRead (Bus->Ctx, ParamGpa, 6u, Buf)) {
        Pxe->UdpOpen    = CSM_TRUE;
        Pxe->UdpLocalIp = NetReadBe32 (Buf + 2);
        CsmWriteLe16 (Buf + 0, 0x0000u);
        Bus->DmaWrite (Bus->Ctx, ParamGpa, 2u, Buf);
      } else {
        Status = 0x0001u;
      }
      break;

    case 0x0031u:  // PXENV_UDP_CLOSE
      Pxe->UdpOpen = CSM_FALSE;
      CsmWriteLe16 (Buf + 0, 0x0000u);
      Bus->DmaWrite (Bus->Ctx, ParamGpa, 2u, Buf);
      break;

    case 0x0070u:  // PXENV_UNLOAD_STACK
    case 0x0073u:  // PXENV_STOP_UNDI
      CsmWriteLe16 (Buf + 0, 0x0000u);
      Bus->DmaWrite (Bus->Ctx, ParamGpa, 2u, Buf);
      break;

    case 0x0075u:  // PXENV_FILE_API_CHECK
      if (Bus->DmaRead (Bus->Ctx, ParamGpa, 12u, Buf)) {
        CsmWriteLe16 (Buf + 0, 0x0000u);
        CsmWriteLe32 (Buf + 4, 0xE9C17B20u);  // Magic reply
        CsmWriteLe32 (Buf + 8, 0x00000000u);
        Bus->DmaWrite (Bus->Ctx, ParamGpa, 12u, Buf);
      }
      break;

    default:
      Status = 0x0003u;  // PXENV_STATUS_UNSUPPORTED
      break;
  }

  if (Status != 0) {
    CsmWriteLe16 (Buf, Status);
    Bus->DmaWrite (Bus->Ctx, ParamGpa, 2u, Buf);
    *Ax = 0x0001u;  // PXENV_EXIT_FAILURE
  } else {
    *Ax = 0x0000u;  // PXENV_EXIT_SUCCESS
  }
}

// ---------------------------------------------------------------------------
// In-Process RFC-Compliant Wire-Level DHCP + ARP + TFTP Test Server
// ---------------------------------------------------------------------------

static void
PxeSrvEnqueueFrame (
  CSM_PXE_TEST_SERVER  *Srv,
  const CSM_U8         *Frame,
  CSM_U32              Len
  )
{
  if (!Srv || !Frame || Len == 0 || Len > CSM_E1000_MAX_FRAME_SIZE) {
    return;
  }
  if (Srv->OutCount >= CSM_PXE_SRV_QSLOTS) {
    return;
  }
  CsmCopyMem (Srv->OutQ[Srv->OutTail], Frame, Len);
  Srv->OutQLen[Srv->OutTail] = (CSM_U16)Len;
  Srv->OutTail               = (Srv->OutTail + 1u) % CSM_PXE_SRV_QSLOTS;
  Srv->OutCount++;
  Srv->TxFrames++;
}

static CSM_BOOL
PxeSrvSendUdp (
  CSM_PXE_TEST_SERVER  *Srv,
  const CSM_U8         DstMac[6],
  CSM_U32              DstIp,
  CSM_U16              SrcPort,
  CSM_U16              DstPort,
  const CSM_U8         *Payload,
  CSM_U32              PayloadLen
  )
{
  CSM_U8   Frame[CSM_E1000_MAX_FRAME_SIZE];
  CSM_U32  UdpLen   = UDP_HDR_LEN + PayloadLen;
  CSM_U32  IpLen    = IPV4_HDR_LEN + UdpLen;
  CSM_U32  FrameLen = ETH_HDR_LEN + IpLen;
  CSM_U8   *Ip      = Frame + ETH_HDR_LEN;
  CSM_U8   *Udp     = Ip + IPV4_HDR_LEN;

  if (FrameLen > sizeof (Frame)) {
    return CSM_FALSE;
  }

  CsmCopyMem (Frame + 0, DstMac, 6u);
  CsmCopyMem (Frame + 6, Srv->ServerMac, 6u);
  NetWriteBe16 (Frame + 12, ETH_TYPE_IPV4);

  CsmZeroMem (Ip, IPV4_HDR_LEN);
  Ip[0] = 0x45u;
  NetWriteBe16 (Ip + 2, (CSM_U16)IpLen);
  NetWriteBe16 (Ip + 4, (CSM_U16)(Srv->TxFrames + 1u));
  Ip[8] = 64u;
  Ip[9] = IP_PROTO_UDP;
  NetWriteBe32 (Ip + 12, Srv->ServerIp);
  NetWriteBe32 (Ip + 16, DstIp);
  NetWriteBe16 (Ip + 10, NetIpv4Csum (Ip, IPV4_HDR_LEN));

  NetWriteBe16 (Udp + 0, SrcPort);
  NetWriteBe16 (Udp + 2, DstPort);
  NetWriteBe16 (Udp + 4, (CSM_U16)UdpLen);
  NetWriteBe16 (Udp + 6, 0u);
  if (Payload && PayloadLen > 0) {
    CsmCopyMem (Udp + UDP_HDR_LEN, Payload, PayloadLen);
  }
  NetWriteBe16 (Udp + 6, NetUdpIpv4Csum (Srv->ServerIp, DstIp, Udp, UdpLen));

  if (FrameLen < 60u) {
    CsmZeroMem (Frame + FrameLen, 60u - FrameLen);
    FrameLen = 60u;
  }
  PxeSrvEnqueueFrame (Srv, Frame, FrameLen);
  return CSM_TRUE;
}

static void
PxeSrvSendTftpData (
  CSM_PXE_TEST_SERVER  *Srv
  )
{
  CSM_U8   Pkt[1500];
  CSM_U32  Rem;
  CSM_U32  Chunk;

  if (!Srv->TftpActive || Srv->TftpSentFinal) {
    return;
  }
  Rem   = (Srv->TftpOffset < Srv->BootFileLen) ? (Srv->BootFileLen - Srv->TftpOffset) : 0u;
  Chunk = CSM_MIN (Rem, (CSM_U32)Srv->TftpBlkSize);

  NetWriteBe16 (Pkt + 0, TFTP_OP_DATA);
  NetWriteBe16 (Pkt + 2, Srv->TftpCurBlock);
  if (Chunk > 0 && Srv->BootFileData) {
    CsmCopyMem (Pkt + 4, Srv->BootFileData + Srv->TftpOffset, Chunk);
  }

  PxeSrvSendUdp (Srv, Srv->TftpClientMac, Srv->TftpClientIp,
                 Srv->TftpServerTid, Srv->TftpClientPort, Pkt, 4u + Chunk);

  if (Chunk < Srv->TftpBlkSize) {
    Srv->TftpSentFinal = CSM_TRUE;
  }
}

static void
PxeSrvHandleDhcp (
  CSM_PXE_TEST_SERVER  *Srv,
  const CSM_U8         *Req,
  CSM_U32              ReqLen
  )
{
  CSM_U8   Reply[576];
  CSM_U8   MsgType = 0;
  CSM_U32  Pos;
  CSM_U32  FnLen;
  char     IpStr[20];
  CSM_U32  IpStrLen;

  if (ReqLen < 241u || Req[0] != 1u || CsmCmpMem (Req + 236, sDhcpCookie, 4u) != 0) {
    return;
  }

  Pos = 240u;
  while (Pos < ReqLen) {
    CSM_U8  Opt = Req[Pos++];
    CSM_U8  OptLen;
    if (Opt == 0u) {
      continue;
    }
    if (Opt == 255u) {
      break;
    }
    if (Pos >= ReqLen) {
      break;
    }
    OptLen = Req[Pos++];
    if (Pos + OptLen > ReqLen) {
      break;
    }
    if (Opt == 53u && OptLen >= 1u) {
      MsgType = Req[Pos];
    }
    Pos += OptLen;
  }

  if (MsgType == DHCP_MSG_DISCOVER) {
    Srv->DhcpDiscoverCount++;
  } else if (MsgType == DHCP_MSG_REQUEST) {
    Srv->DhcpRequestCount++;
  } else {
    return;
  }

  CsmZeroMem (Reply, sizeof (Reply));
  Reply[0] = 2u;  // BOOTREPLY
  Reply[1] = 1u;
  Reply[2] = 6u;
  CsmCopyMem (Reply + 4, Req + 4, 4u);    // XID
  CsmCopyMem (Reply + 10, Req + 10, 2u);  // Flags
  NetWriteBe32 (Reply + 16, Srv->ClientOfferIp);  // yiaddr
  NetWriteBe32 (Reply + 20, Srv->ServerIp);       // siaddr
  CsmCopyMem (Reply + 28, Req + 28, 16u);         // chaddr
  CsmStrCopy ((char *)(Reply + 108), 128u, Srv->BootFileName);
  CsmCopyMem (Reply + 236, sDhcpCookie, 4u);

  Pos          = 240u;
  Reply[Pos++] = 53u;
  Reply[Pos++] = 1u;
  Reply[Pos++] = (MsgType == DHCP_MSG_DISCOVER) ? DHCP_MSG_OFFER : DHCP_MSG_ACK;

  Reply[Pos++] = 54u;
  Reply[Pos++] = 4u;
  NetWriteBe32 (Reply + Pos, Srv->ServerIp);
  Pos += 4u;

  Reply[Pos++] = 51u;  // Lease time = 3600s
  Reply[Pos++] = 4u;
  NetWriteBe32 (Reply + Pos, 3600u);
  Pos += 4u;

  Reply[Pos++] = 1u;   // Subnet mask
  Reply[Pos++] = 4u;
  NetWriteBe32 (Reply + Pos, Srv->SubnetMask);
  Pos += 4u;

  Reply[Pos++] = 3u;   // Router / Gateway
  Reply[Pos++] = 4u;
  NetWriteBe32 (Reply + Pos, Srv->GatewayIp);
  Pos += 4u;

  Reply[Pos++] = 60u;  // Vendor Class Identifier
  Reply[Pos++] = 9u;
  CsmCopyMem (Reply + Pos, "PXEClient", 9u);
  Pos += 9u;

  IpStrLen     = NetFormatIpv4Str (IpStr, sizeof (IpStr), Srv->ServerIp);
  Reply[Pos++] = 66u;  // TFTP Server Name
  Reply[Pos++] = (CSM_U8)IpStrLen;
  CsmCopyMem (Reply + Pos, IpStr, IpStrLen);
  Pos += IpStrLen;

  FnLen        = (CSM_U32)CsmStrLen (Srv->BootFileName);
  Reply[Pos++] = 67u;  // Bootfile Name
  Reply[Pos++] = (CSM_U8)FnLen;
  CsmCopyMem (Reply + Pos, Srv->BootFileName, FnLen);
  Pos += FnLen;

  Reply[Pos++] = 255u;
  if (Pos < 300u) {
    Pos = 300u;
  }

  PxeSrvSendUdp (Srv, sBcastMac, 0xFFFFFFFFu, DHCP_SRV_PORT, DHCP_CLI_PORT, Reply, Pos);
}

static void
PxeSrvHandleTftp (
  CSM_PXE_TEST_SERVER  *Srv,
  const CSM_U8         SrcMac[6],
  CSM_U32              SrcIp,
  CSM_U16              SrcPort,
  CSM_U16              DstPort,
  const CSM_U8         *Pkt,
  CSM_U32              PktLen
  )
{
  CSM_U16  Op;

  if (PktLen < 4u) {
    return;
  }
  Op = NetReadBe16 (Pkt);

  if (Op == TFTP_OP_RRQ && DstPort == TFTP_SRV_PORT) {
    const char  *FileName = (const char *)(Pkt + 2);
    CSM_U32     Pos       = 2u;
    CSM_U16     ReqBlk    = 512u;
    CSM_BOOL    HasBlkOpt = CSM_FALSE;
    CSM_BOOL    HasTsize  = CSM_FALSE;

    Srv->TftpRrqCount++;
    while (Pos < PktLen && Pkt[Pos] != '\0') {
      Pos++;
    }
    if (Pos >= PktLen) {
      return;
    }
    Pos++;  // Skip NUL after filename

    // Skip mode string (e.g. "octet")
    while (Pos < PktLen && Pkt[Pos] != '\0') {
      Pos++;
    }
    if (Pos < PktLen) {
      Pos++;
    }

    if (!NetStrEqCI (FileName, Srv->BootFileName)) {
      CSM_U8  ErrPkt[32];
      NetWriteBe16 (ErrPkt + 0, TFTP_OP_ERROR);
      NetWriteBe16 (ErrPkt + 2, 1u);  // File not found
      CsmStrCopy ((char *)(ErrPkt + 4), 24u, "File not found");
      PxeSrvSendUdp (Srv, SrcMac, SrcIp, TFTP_SRV_PORT, SrcPort, ErrPkt, 19u);
      return;
    }

    // Parse RFC 2347 options (blksize, tsize)
    while (Pos < PktLen) {
      const char  *OptName = (const char *)(Pkt + Pos);
      CSM_U32     ValStart;
      while (Pos < PktLen && Pkt[Pos] != '\0') {
        Pos++;
      }
      if (Pos >= PktLen) {
        break;
      }
      ValStart = ++Pos;
      while (Pos < PktLen && Pkt[Pos] != '\0') {
        Pos++;
      }
      if (Pos >= PktLen) {
        break;
      }
      if (NetStrEqCI (OptName, "blksize")) {
        CSM_U32  V = NetParseDecimal ((const char *)(Pkt + ValStart));
        if (V >= 8u && V <= 1468u) {
          ReqBlk    = (CSM_U16)V;
          HasBlkOpt = CSM_TRUE;
        }
      } else if (NetStrEqCI (OptName, "tsize")) {
        HasTsize = CSM_TRUE;
      }
      Pos++;
    }

    Srv->TftpActive     = CSM_TRUE;
    Srv->TftpClientIp   = SrcIp;
    CsmCopyMem (Srv->TftpClientMac, SrcMac, 6u);
    Srv->TftpClientPort = SrcPort;
    Srv->TftpServerTid  = (CSM_U16)(50000u + (Srv->TftpRrqCount & 0x0FFFu));
    Srv->TftpBlkSize    = (!Srv->DisableOack && HasBlkOpt) ? ReqBlk : 512u;
    Srv->TftpCurBlock   = 1u;
    Srv->TftpOffset     = 0;
    Srv->TftpSentFinal  = CSM_FALSE;

    if (!Srv->DisableOack && (HasBlkOpt || HasTsize)) {
      CSM_U8   Oack[96];
      CSM_U32  OPos = 0;
      char     NumStr[16];
      CSM_U32  NLen;

      NetWriteBe16 (Oack + OPos, TFTP_OP_OACK);
      OPos += 2u;
      if (HasBlkOpt) {
        CsmCopyMem (Oack + OPos, "blksize", 8u);
        OPos += 8u;
        NLen  = NetFormatDecimal (NumStr, sizeof (NumStr), Srv->TftpBlkSize);
        CsmCopyMem (Oack + OPos, NumStr, NLen + 1u);
        OPos += NLen + 1u;
      }
      if (HasTsize) {
        CsmCopyMem (Oack + OPos, "tsize", 6u);
        OPos += 6u;
        NLen  = NetFormatDecimal (NumStr, sizeof (NumStr), Srv->BootFileLen);
        CsmCopyMem (Oack + OPos, NumStr, NLen + 1u);
        OPos += NLen + 1u;
      }
      PxeSrvSendUdp (Srv, SrcMac, SrcIp, Srv->TftpServerTid, SrcPort, Oack, OPos);
    } else {
      PxeSrvSendTftpData (Srv);
    }
  } else if (Op == TFTP_OP_ACK && Srv->TftpActive && DstPort == Srv->TftpServerTid) {
    CSM_U16  AckBlk = NetReadBe16 (Pkt + 2);
    Srv->TftpAckCount++;
    if (AckBlk == 0u && Srv->TftpCurBlock == 1u && Srv->TftpOffset == 0) {
      // ACK(0) confirming OACK -> send DATA #1
      PxeSrvSendTftpData (Srv);
    } else if (AckBlk == Srv->TftpCurBlock) {
      if (Srv->TftpSentFinal) {
        Srv->TftpActive = CSM_FALSE;
      } else {
        Srv->TftpOffset   += Srv->TftpBlkSize;
        Srv->TftpCurBlock  = (CSM_U16)(Srv->TftpCurBlock + 1u);
        PxeSrvSendTftpData (Srv);
      }
    }
  }
}

static CSM_BOOL
PxeSrvNetTx (
  void          *Ctx,
  const CSM_U8  *Frame,
  CSM_U32       Len
  )
{
  CSM_PXE_TEST_SERVER  *Srv = (CSM_PXE_TEST_SERVER *)Ctx;
  CSM_U16              EthType;

  if (!Srv || !Frame || Len < ETH_HDR_LEN) {
    return CSM_FALSE;
  }
  Srv->RxFrames++;
  EthType = NetReadBe16 (Frame + 12);

  if (EthType == ETH_TYPE_ARP && Len >= ETH_HDR_LEN + ARP_PKT_LEN) {
    const CSM_U8  *Arp = Frame + ETH_HDR_LEN;
    if (NetReadBe16 (Arp + 6) == 1u && NetReadBe32 (Arp + 24) == Srv->ServerIp) {
      CSM_U8  Rep[60];
      CSM_U8  *RArp = Rep + ETH_HDR_LEN;
      Srv->ArpRequestCount++;
      CsmZeroMem (Rep, sizeof (Rep));
      CsmCopyMem (Rep + 0, Arp + 8, 6u);
      CsmCopyMem (Rep + 6, Srv->ServerMac, 6u);
      NetWriteBe16 (Rep + 12, ETH_TYPE_ARP);
      NetWriteBe16 (RArp + 0, 1u);
      NetWriteBe16 (RArp + 2, ETH_TYPE_IPV4);
      RArp[4] = 6u;
      RArp[5] = 4u;
      NetWriteBe16 (RArp + 6, 2u);
      CsmCopyMem (RArp + 8, Srv->ServerMac, 6u);
      NetWriteBe32 (RArp + 14, Srv->ServerIp);
      CsmCopyMem (RArp + 18, Arp + 8, 6u);
      CsmCopyMem (RArp + 24, Arp + 14, 4u);
      PxeSrvEnqueueFrame (Srv, Rep, sizeof (Rep));
    }
    return CSM_TRUE;
  }

  if (EthType == ETH_TYPE_IPV4) {
    CSM_U32       SrcIp, DstIp, UdpLen;
    CSM_U16       SrcPort, DstPort;
    const CSM_U8  *Udp;
    if (PxeParseUdpIpv4 (Frame, Len, &SrcIp, &DstIp, &SrcPort, &DstPort, &Udp, &UdpLen)) {
      if (DstPort == DHCP_SRV_PORT) {
        PxeSrvHandleDhcp (Srv, Udp, UdpLen);
      } else if (DstPort == TFTP_SRV_PORT ||
                 (Srv->TftpActive && DstPort == Srv->TftpServerTid))
      {
        PxeSrvHandleTftp (Srv, Frame + 6, SrcIp, SrcPort, DstPort, Udp, UdpLen);
      }
    }
  }
  return CSM_TRUE;
}

static CSM_U32
PxeSrvNetRx (
  void     *Ctx,
  CSM_U8   *OutFrame,
  CSM_U32  MaxLen
  )
{
  CSM_PXE_TEST_SERVER  *Srv = (CSM_PXE_TEST_SERVER *)Ctx;
  CSM_U32              Len;

  if (!Srv || !OutFrame || Srv->OutCount == 0) {
    return 0;
  }
  Len = Srv->OutQLen[Srv->OutHead];
  if (Len > MaxLen) {
    Len = MaxLen;
  }
  CsmCopyMem (OutFrame, Srv->OutQ[Srv->OutHead], Len);
  Srv->OutHead = (Srv->OutHead + 1u) % CSM_PXE_SRV_QSLOTS;
  Srv->OutCount--;
  return Len;
}

static CSM_BOOL
PxeSrvNetLinkUp (
  void  *Ctx
  )
{
  const CSM_PXE_TEST_SERVER  *Srv = (const CSM_PXE_TEST_SERVER *)Ctx;
  return Srv ? Srv->LinkUp : CSM_FALSE;
}

static void
PxeSrvNetGetMac (
  void    *Ctx,
  CSM_U8  OutMac[6]
  )
{
  const CSM_PXE_TEST_SERVER  *Srv = (const CSM_PXE_TEST_SERVER *)Ctx;
  if (Srv && OutMac) {
    CsmCopyMem (OutMac, Srv->ClientMac, 6u);
  }
}

void
CsmPxeTestServerInit (
  CSM_PXE_TEST_SERVER  *Srv,
  const char           *BootFileName,
  const CSM_U8         *BootFileData,
  CSM_U32              BootFileLen
  )
{
  static const CSM_U8  sSrvMac[6] = { 0x52u, 0x54u, 0x00u, 0x12u, 0x34u, 0x02u };

  if (!Srv) {
    return;
  }
  CsmZeroMem (Srv, sizeof (*Srv));
  CsmCopyMem (Srv->ServerMac, sSrvMac, 6u);
  CsmCopyMem (Srv->ClientMac, sDefaultMac, 6u);
  Srv->ServerIp      = 0x0A000202u;  // 10.0.2.2
  Srv->ClientOfferIp = 0x0A00020Fu;  // 10.0.2.15
  Srv->SubnetMask    = 0xFFFFFF00u;  // 255.255.255.0
  Srv->GatewayIp     = 0x0A000202u;  // 10.0.2.2
  Srv->BootFileData  = BootFileData;
  Srv->BootFileLen   = BootFileLen;
  Srv->LinkUp        = CSM_TRUE;
  CsmStrCopy (Srv->BootFileName, sizeof (Srv->BootFileName),
              BootFileName ? BootFileName : "pxelinux.0");
}

void
CsmPxeTestServerGetOps (
  CSM_PXE_TEST_SERVER  *Srv,
  CSM_NET_HOST_OPS     *OutOps
  )
{
  if (!OutOps) {
    return;
  }
  CsmZeroMem (OutOps, sizeof (*OutOps));
  OutOps->Ctx       = Srv;
  OutOps->NetTx     = PxeSrvNetTx;
  OutOps->NetRx     = PxeSrvNetRx;
  OutOps->NetLinkUp = PxeSrvNetLinkUp;
  OutOps->NetGetMac = PxeSrvNetGetMac;
}
