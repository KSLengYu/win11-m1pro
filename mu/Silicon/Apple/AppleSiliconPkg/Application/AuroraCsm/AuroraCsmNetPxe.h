/** @file
  Aurora CSM - Intel 82540EM (e1000) Gigabit Ethernet NIC & Real Wire-Level
  RFC-Compliant PXE Network Boot Stack (DHCP -> ARP -> TFTP + Option ROM/UNDI).

  Freestanding dual-compiled module (UEFI CLANGPDB & AURORA_CSM_HOST).
  Zero libc dependencies when !AURORA_CSM_HOST; fixed-size embeddable structs.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef AURORA_CSM_NET_PXE_H_
#define AURORA_CSM_NET_PXE_H_

#include "AuroraCsmTypes.h"

// ---------------------------------------------------------------------------
// PCI / MMIO / PIO / Option ROM Constants (Intel 82540EM + Legacy PXE ROM)
// ---------------------------------------------------------------------------
#define CSM_PCI_DEV_E1000          0x03u
#define CSM_PCI_FN_E1000           0x00u
#define CSM_PCI_VEN_INTEL          0x8086u
#define CSM_PCI_DID_E1000_82540    0x100Eu
#define CSM_PCI_SUBVEN_E1000       0x8086u
#define CSM_PCI_SUBDID_E1000       0x001Eu  // Intel PRO/1000 MT Desktop

#define CSM_GPA_E1000_MMIO_BASE    0xFEB80000ULL  // 128 KiB MMIO BAR0 (0xFEB80000..0xFEB9FFFF)
#define CSM_GPA_E1000_MMIO_SIZE    0x00020000ULL
#define CSM_PIO_E1000_BASE         0xC080u        // 64B I/O BAR1 (avoids IDE 0xC000 & UHCI 0xC040)
#define CSM_PIO_E1000_SIZE         0x0040u
#define CSM_IRQ_E1000              11u            // INTA# -> LNKB / GSI 11

#define CSM_GPA_PXEROM_BASE        0x000C8000ULL  // 16 KiB Legacy BIOS PXE Option ROM
#define CSM_GPA_PXEROM_SIZE        0x00004000ULL
#define CSM_PIO_PXE_TRAP           0x0518u        // Real-mode PXENV+ / !PXE hypercall trap port

#define CSM_E1000_MAX_FRAME_SIZE   2048u
#define CSM_E1000_RXQ_SLOTS        16u
#define CSM_E1000_EEPROM_WORDS     64u
#define CSM_E1000_EEPROM_CHECKSUM  0xBABAu

// ---------------------------------------------------------------------------
// Host Network Transport & Guest Bus DMA/IRQ Callbacks
// ---------------------------------------------------------------------------
typedef struct {
  void     *Ctx;
  CSM_BOOL (*NetTx)(void *Ctx, const CSM_U8 *Frame, CSM_U32 Len);
  CSM_U32  (*NetRx)(void *Ctx, CSM_U8 *OutFrame, CSM_U32 MaxLen);
  CSM_BOOL (*NetLinkUp)(void *Ctx);
  void     (*NetGetMac)(void *Ctx, CSM_U8 OutMac[6]);
  CSM_U64  (*GetTicksNs)(void *Ctx);  // Optional monotonic clock; NULL falls back to poll count
} CSM_NET_HOST_OPS;

typedef struct {
  void     *Ctx;
  CSM_BOOL (*DmaRead)(void *Ctx, CSM_U64 PhysAddr, CSM_U32 Size, void *Out);
  CSM_BOOL (*DmaWrite)(void *Ctx, CSM_U64 PhysAddr, CSM_U32 Size, const void *In);
  void     (*SetIrq)(void *Ctx, CSM_U8 Irq, CSM_BOOL Level);
} CSM_NET_BUS_OPS;

// ---------------------------------------------------------------------------
// Intel 82540EM Gigabit Ethernet Controller State (Fixed-Size, Embeddable)
// ---------------------------------------------------------------------------
typedef struct {
  CSM_U8   Mac[6];
  CSM_U8   Irq;
  CSM_BOOL IrqAsserted;

  // Core control/status/interrupt registers
  CSM_U32  Ctrl;
  CSM_U32  CtrlExt;
  CSM_U32  Status;
  CSM_U32  Eecd;
  CSM_U32  Eerd;
  CSM_U32  Mdic;
  CSM_U32  Fcal;
  CSM_U32  Fcah;
  CSM_U32  Fct;
  CSM_U32  Fcttv;
  CSM_U32  Vet;
  CSM_U32  LedCtl;
  CSM_U32  Pba;
  CSM_U32  Swsm;
  CSM_U32  Manc;
  CSM_U32  IoAddr;       // BAR1 indirect MMIO register selector

  // Interrupt management
  CSM_U32  Icr;
  CSM_U32  Itr;
  CSM_U32  Ims;

  // Receive engine registers
  CSM_U32  Rctl;
  CSM_U32  Rdbal;
  CSM_U32  Rdbah;
  CSM_U32  Rdlen;
  CSM_U32  Rdh;
  CSM_U32  Rdt;
  CSM_U32  Rdtr;
  CSM_U32  Radv;
  CSM_U32  Rxdctl;
  CSM_U32  Rxcsum;

  // Transmit engine registers
  CSM_U32  Tctl;
  CSM_U32  Tipg;
  CSM_U32  Tdbal;
  CSM_U32  Tdbah;
  CSM_U32  Tdlen;
  CSM_U32  Tdh;
  CSM_U32  Tdt;
  CSM_U32  Tidv;
  CSM_U32  Tadv;
  CSM_U32  Txdctl;

  // Receive address, multicast, and VLAN filter tables
  CSM_U32  Ral[16];
  CSM_U32  Rah[16];
  CSM_U32  Mta[128];
  CSM_U32  Vfta[128];

  // 64-word Intel 82540EM EEPROM (valid checksum 0xBABA at word 0x3F)
  CSM_U16  Eeprom[CSM_E1000_EEPROM_WORDS];

  // Microwire 93C46 bit-bang state machine for EECD access
  CSM_U8   EePrevSk;
  CSM_U8   EePrevCs;
  CSM_U8   EeState;      // 0=idle, 1=recv_cmd, 2=send_data
  CSM_U8   EeBitCount;
  CSM_U16  EeShiftIn;
  CSM_U16  EeShiftOut;

  // Marvell M88E1011 PHY registers (32 x 16-bit)
  CSM_U16  PhyRegs[32];

  // TX Context descriptor state & multi-descriptor frame accumulator
  CSM_U8   TxIpCss;
  CSM_U8   TxIpCso;
  CSM_U16  TxIpCse;
  CSM_U8   TxTuCss;
  CSM_U8   TxTuCso;
  CSM_U16  TxTuCse;
  CSM_BOOL TxCtxTcp;
  CSM_BOOL TxCtxIp;
  CSM_U8   TxAccum[CSM_E1000_MAX_FRAME_SIZE];
  CSM_U32  TxAccumLen;

  // Internal RX frame FIFO (loopback & pre-buffered host frames)
  CSM_U8   RxQData[CSM_E1000_RXQ_SLOTS][CSM_E1000_MAX_FRAME_SIZE];
  CSM_U16  RxQLen[CSM_E1000_RXQ_SLOTS];
  CSM_U32  RxQHead;
  CSM_U32  RxQTail;
  CSM_U32  RxQCount;

  // Statistics counters (read-clear per Intel 82540EM SDM)
  CSM_U32  StatGprc;
  CSM_U32  StatBprc;
  CSM_U32  StatMprc;
  CSM_U32  StatGptc;
  CSM_U64  StatGor;
  CSM_U64  StatGot;
  CSM_U32  StatTpr;
  CSM_U32  StatTpt;
  CSM_U64  StatTor;
  CSM_U64  StatTot;
} CSM_E1000_STATE;

// ---------------------------------------------------------------------------
// Real Wire-Level PXE Boot Stack & Legacy Option ROM / UNDI State
// ---------------------------------------------------------------------------
#define CSM_PXE_ARCH_BIOS_X86      0x0000u
#define CSM_PXE_ARCH_UEFI_IA32     0x0006u
#define CSM_PXE_ARCH_UEFI_X64      0x0007u

#define CSM_PXE_BOOTP_CACHE_MAX    576u

typedef struct {
  CSM_BOOL Valid;
  CSM_U16  ClientArch;
  CSM_U8   ClientMac[6];
  CSM_U8   ServerMac[6];
  CSM_U32  ClientIp;       // Host-order IPv4 (e.g. 0x0A00020F = 10.0.2.15)
  CSM_U32  ServerIp;       // TFTP/PXE server IPv4 (host-order)
  CSM_U32  GatewayIp;      // Router IPv4 (host-order)
  CSM_U32  SubnetMask;     // Subnet mask (host-order)
  CSM_U32  DnsIp;
  CSM_U32  DhcpServerId;
  CSM_U32  LastXid;
  CSM_U16  NegotiatedBlkSize;
  CSM_U32  DownloadedBytes;
  CSM_U16  LastTftpError;
  char     BootFile[128];
  char     LastErrorMsg[64];

  // Cached raw DHCP packets for PXENV_GET_CACHED_INFO
  CSM_U8   CachedDiscover[CSM_PXE_BOOTP_CACHE_MAX];
  CSM_U32  CachedDiscoverLen;
  CSM_U8   CachedAck[CSM_PXE_BOOTP_CACHE_MAX];
  CSM_U32  CachedAckLen;

  // Legacy Option ROM layout metadata
  CSM_U16  RomSeg;
  CSM_U16  PxenvPlusOff;
  CSM_U16  BangPxeOff;
  CSM_U16  CachedDiscoverRomOff;
  CSM_U16  CachedAckRomOff;
  CSM_BOOL UndiOpen;
  CSM_BOOL UdpOpen;
  CSM_U16  UdpLocalPort;
  CSM_U32  UdpLocalIp;

  // Incremental TFTP session state (for PXENV_TFTP_OPEN / READ / CLOSE)
  CSM_BOOL TftpOpen;
  CSM_U32  TftpServerIp;
  CSM_U16  TftpServerTid;
  CSM_U16  TftpClientPort;
  CSM_U16  TftpBlkSize;
  CSM_U16  TftpNextBlock;
  CSM_BOOL TftpEof;
  CSM_U8   TftpBlockBuf[1500];
  CSM_U32  TftpBlockLen;
  CSM_U32  TftpBlockOff;
} CSM_PXE_STATE;

// ---------------------------------------------------------------------------
// In-Process RFC-Compliant Wire-Level DHCP + ARP + TFTP Test Server
// (Zero dynamic allocation; exposes genuine CSM_NET_HOST_OPS over raw L2 frames)
// ---------------------------------------------------------------------------
#define CSM_PXE_SRV_QSLOTS  16u

typedef struct {
  CSM_U8        ServerMac[6];
  CSM_U32       ServerIp;        // Host-order IPv4 (e.g. 0x0A000202 = 10.0.2.2)
  CSM_U32       ClientOfferIp;   // Host-order IPv4 (e.g. 0x0A00020F = 10.0.2.15)
  CSM_U32       SubnetMask;      // Host-order IPv4 (e.g. 0xFFFFFF00 = 255.255.255.0)
  CSM_U32       GatewayIp;       // Host-order IPv4 (e.g. 0x0A000202 = 10.0.2.2)
  CSM_U8        ClientMac[6];    // Returned by NetGetMac
  char          BootFileName[128];
  const CSM_U8  *BootFileData;
  CSM_U32       BootFileLen;
  CSM_BOOL      LinkUp;
  CSM_BOOL      DisableOack;     // Set TRUE to test strict RFC 1350 512-byte fallback

  // Active TFTP session state
  CSM_BOOL      TftpActive;
  CSM_U32       TftpClientIp;
  CSM_U8        TftpClientMac[6];
  CSM_U16       TftpClientPort;
  CSM_U16       TftpServerTid;
  CSM_U16       TftpBlkSize;
  CSM_U16       TftpCurBlock;
  CSM_U32       TftpOffset;
  CSM_BOOL      TftpSentFinal;

  // Counters for E2E verification
  CSM_U32       RxFrames;
  CSM_U32       TxFrames;
  CSM_U32       DhcpDiscoverCount;
  CSM_U32       DhcpRequestCount;
  CSM_U32       ArpRequestCount;
  CSM_U32       TftpRrqCount;
  CSM_U32       TftpAckCount;

  // Outbound Server -> Client Ethernet II frame queue
  CSM_U8        OutQ[CSM_PXE_SRV_QSLOTS][CSM_E1000_MAX_FRAME_SIZE];
  CSM_U16       OutQLen[CSM_PXE_SRV_QSLOTS];
  CSM_U32       OutHead;
  CSM_U32       OutTail;
  CSM_U32       OutCount;
} CSM_PXE_TEST_SERVER;

// ---------------------------------------------------------------------------
// Public API: Intel 82540EM e1000 NIC
// ---------------------------------------------------------------------------
void     CsmE1000Init(CSM_E1000_STATE *S, const CSM_NET_HOST_OPS *Net, CSM_U8 Irq);
void     CsmE1000Reset(CSM_E1000_STATE *S, const CSM_NET_HOST_OPS *Net, const CSM_NET_BUS_OPS *Bus);

CSM_U32  CsmE1000MmioRead(CSM_E1000_STATE *S, const CSM_NET_HOST_OPS *Net,
                          const CSM_NET_BUS_OPS *Bus, CSM_U32 Off, CSM_U32 Size);
void     CsmE1000MmioWrite(CSM_E1000_STATE *S, const CSM_NET_HOST_OPS *Net,
                           const CSM_NET_BUS_OPS *Bus, CSM_U32 Off, CSM_U32 Size, CSM_U32 Val);

CSM_U32  CsmE1000IoRead(CSM_E1000_STATE *S, const CSM_NET_HOST_OPS *Net,
                        const CSM_NET_BUS_OPS *Bus, CSM_U16 Off, CSM_U32 Size);
void     CsmE1000IoWrite(CSM_E1000_STATE *S, const CSM_NET_HOST_OPS *Net,
                         const CSM_NET_BUS_OPS *Bus, CSM_U16 Off, CSM_U32 Size, CSM_U32 Val);

// Polls Net->NetRx and internal RX FIFO into guest e1000 RX descriptor ring.
// Returns number of frames delivered to guest RAM.
CSM_U32  CsmE1000PollRx(CSM_E1000_STATE *S, const CSM_NET_HOST_OPS *Net,
                        const CSM_NET_BUS_OPS *Bus);

// Directly injects a raw Ethernet II frame into the e1000 RX queue (loopback/test/bridge).
CSM_BOOL CsmE1000InjectRx(CSM_E1000_STATE *S, const CSM_U8 *Frame, CSM_U32 Len);

// Verifies that the 64-word EEPROM 16-bit sum equals 0xBABA.
CSM_U16  CsmE1000ComputeEepromSum(const CSM_E1000_STATE *S);

// ---------------------------------------------------------------------------
// Public API: Real Wire-Level PXE Boot Stack & Option ROM / UNDI Trap
// ---------------------------------------------------------------------------
void     CsmPxeInit(CSM_PXE_STATE *Pxe, const CSM_NET_HOST_OPS *Net, CSM_U16 ClientArch);

// Executes full wire-level DHCP (DISCOVER->OFFER->REQUEST->ACK) -> ARP -> TFTP RRQ/DATA/ACK
// directly over Net->NetTx / Net->NetRx and writes the downloaded NBP into OutBuf.
CSM_BOOL CsmPxeBoot(CSM_PXE_STATE *Pxe, const CSM_NET_HOST_OPS *Net,
                    CSM_U8 *OutBuf, CSM_U32 OutCap, CSM_U32 *OutLen);

// Downloads a specific TFTP file using an already-configured PXE lease (or ServerIp).
CSM_BOOL CsmPxeTftpDownload(CSM_PXE_STATE *Pxe, const CSM_NET_HOST_OPS *Net,
                            CSM_U32 ServerIp, const char *FileName,
                            CSM_U8 *OutBuf, CSM_U32 OutCap, CSM_U32 *OutLen);

// Builds a real-mode BIOS PXE Option ROM image (0x55 0xAA, PCIR, $PnP, PXENV+, !PXE,
// entry stubs trapping to port 0x0518, plus embedded cached DHCP packets).
// Returns total ROM size in bytes (always a multiple of 512, 0 on error).
CSM_U32  CsmPxeBuildOptionRom(CSM_PXE_STATE *Pxe, CSM_U8 *RomBuf, CSM_U32 RomCap,
                              CSM_U16 RomSeg);

// Handles real-mode I/O write to port 0x0518 (EntryKind: 1 = PXENV+, 2 = !PXE).
// Updates *Ax with PXENV_EXIT_SUCCESS (0x0000) or PXENV_EXIT_FAILURE (0x0001).
void     CsmPxeHandleTrap(CSM_PXE_STATE *Pxe, const CSM_NET_HOST_OPS *Net,
                          const CSM_NET_BUS_OPS *Bus, CSM_U8 EntryKind,
                          CSM_U16 *Ax, CSM_U16 Bx, CSM_U16 Es, CSM_U16 Di,
                          CSM_U16 Ss, CSM_U16 Sp);

// ---------------------------------------------------------------------------
// Public API: In-Process RFC-Compliant Wire-Level DHCP + ARP + TFTP Test Server
// ---------------------------------------------------------------------------
void     CsmPxeTestServerInit(CSM_PXE_TEST_SERVER *Srv,
                              const char *BootFileName,
                              const CSM_U8 *BootFileData,
                              CSM_U32 BootFileLen);

void     CsmPxeTestServerGetOps(CSM_PXE_TEST_SERVER *Srv, CSM_NET_HOST_OPS *OutOps);

#endif  // AURORA_CSM_NET_PXE_H_
