/** @file
  Dynamic Apple ANS NVMe (ANS0) ACPI Publisher.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
**/

#include <PiDxe.h>
#include <Protocol/AcpiTable.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/AppleDTLib.h>
#include <Library/AmlLib/AmlLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include <IndustryStandard/Acpi.h>
#include <IndustryStandard/Acpi63.h>
#include <Drivers/AppleAnsHardware.h>
#include <Drivers/AppleAnsPmgrDomain.h>

#include "AcpiPlatformInternal.h"

#define APPLE_ANS_ACPI_OEM_ID        "NTASP "
#define APPLE_ANS_ACPI_OEM_TABLE_ID  "APPLEANS"
#define APPLE_ANS_PMGR_RESET_SIZE    sizeof (UINT32)

STATIC CONST CHAR8  mAppleAnsAcpiTag[] = "AppleANS ACPI";

STATIC
BOOLEAN
AppleAnsBoundedContains (
  IN CONST CHAR8 *Haystack,
  IN UINTN       HaystackLength,
  IN CONST CHAR8 *Needle
  )
{
  UINTN  NeedleLength;
  UINTN  Offset;

  NeedleLength = AsciiStrLen (Needle);
  if ((NeedleLength == 0) || (NeedleLength > HaystackLength)) {
    return FALSE;
  }

  for (Offset = 0; Offset <= HaystackLength - NeedleLength; Offset++) {
    if (AsciiStrnCmp (Haystack + Offset, Needle, NeedleLength) == 0) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
BOOLEAN
AppleAnsPropertyContains (
  IN dt_node_t   *Node,
  IN CONST CHAR8 *Property,
  IN CONST CHAR8 *Needle
  )
{
  CHAR8  *Value;
  UINTN  Size;
  UINTN  Offset;

  Value = dt_node_prop (Node, Property, &Size);
  if (Value == NULL) {
    return FALSE;
  }

  for (Offset = 0; Offset < Size;) {
    UINTN Length = AsciiStrnLenS (Value + Offset, Size - Offset);

    if (AppleAnsBoundedContains (Value + Offset, Length, Needle)) {
      return TRUE;
    }

    Offset += Length + 1;
  }

  return FALSE;
}


/**
  Publish the native Apple ANS controller to Windows.  Addresses and the
  hardware build are derived from the live Apple Device Tree so one firmware
  binary does not bake in a board-specific MMIO map.

  The first three memory resources have a stable ABI with the Windows miniport:
    0: ASC CPU/mailbox aperture (mailbox registers are at +0x8000)
    1: ANS NVMe aperture (ADT reg[3])
    2: SART aperture

  ASC wrapper v6 systems with a split secure BAR append one resource:
    3: standard NVMe registers and secure queue window (ADT reg[9])

  CHANGED 2026-07-30: NTAS2003 used to append four more resources -- the exact
  4-byte ps_ans2 / ps_apcie_st / ps_apcie_st_sys / ps_apcie_st1_sys PMGR words
  -- as _CRS indices 3-6. Every one of them lands inside the 4 KiB page KBL0
  already claims (KBL.asl:75-87), so two _STA=0x0F devices were claiming the
  same memory exclusively. They are now published as _DSD integer properties
  instead; see the comment at the removal site for the full rationale. A
  future ANS driver must read them from _DSD, not from _CRS.
**/
EFI_STATUS
AcpiPlatformInstallAppleAnsTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable
  )
{
  EFI_STATUS                   Status;
  EFI_STATUS                   DeleteStatus;
  dt_node_t                    *AnsNode;
  dt_node_t                    *SartNode;
  AML_ROOT_NODE_HANDLE         RootNode;
  AML_OBJECT_NODE_HANDLE       ScopeNode;
  AML_OBJECT_NODE_HANDLE       DeviceNode;
  AML_OBJECT_NODE_HANDLE       CrsNode;
  EFI_ACPI_DESCRIPTION_HEADER  *Table;
  UINTN                        TableHandle;
  UINT64                       CpuBase;
  UINT64                       CpuSize;
  UINT64                       NvmeBase;
  UINT64                       NvmeSize;
  UINT64                       NvmeStandardBase;
  UINT64                       NvmeStandardSize;
  UINT64                       MboxV8Base;
  UINT64                       MboxV8Size;
  UINT64                       SartBase;
  UINT64                       SartSize;
  UINT64                       PmgrResetBase;
  UINT64                       PmgrApcieStBase;
  UINT64                       PmgrApcieStSysBase;
  UINT64                       PmgrApcieSt1SysBase;
  UINT64                       NvmeMinimumSize;
  UINT64                       SartMinimumSize;
  UINT32                       AcpiInterrupt;
  UINT32                       ExpectedPhysicalInterrupt;
  UINT32                       PhysicalInterrupt;
  UINT32                       SartVersion;
  UINT32                       *VersionProperty;
  UINT32                       NvmeInterruptIndex;
  UINT32                       *InterruptIndexProperty;
  UINT32                       *InterruptsProperty;
  UINTN                        PropertySize;
  UINTN                        InterruptsSize;
  BOOLEAN                      Legacy;
  BOOLEAN                      SecureNvmeBar;
  BOOLEAN                      HasMboxV8;
  CONST CHAR8                  *HardwareId;
  CONST CHAR8                  *InterruptContract;
  CONST CHAR8                  *PmgrControllerDomain;
  CONST CHAR8                  *PmgrTransitDomain;
  CONST CHAR8                  *PmgrSystemDomain;
  CONST CHAR8                  *PmgrFourthDomain;

  RootNode = NULL;
  Table    = NULL;
  PmgrResetBase = 0;
  PmgrApcieStBase = 0;
  PmgrApcieStSysBase = 0;
  PmgrApcieSt1SysBase = 0;
  PmgrControllerDomain = NULL;
  PmgrTransitDomain = NULL;
  PmgrSystemDomain = NULL;
  PmgrFourthDomain = NULL;
  NvmeStandardBase = 0;
  NvmeStandardSize = 0;
  MboxV8Base = 0;
  MboxV8Size = 0;
  HasMboxV8 = FALSE;

  //
  // Do not publish the ANS controller in a build whose FV has no
  // AppleNANDStorageDxe: an NTAS200x device would enumerate with no driver
  // behind it.  This was an unconditional return while ANS was quarantined out
  // of the input build, which silently survived re-enabling the DXE and left
  // the ANS build carrying a driver that nothing in ACPI ever pointed at.
  //
  if (!FixedPcdGetBool (PcdAppleAnsPublishAcpiDevice)) {
    return EFI_NOT_FOUND;
  }

  AnsNode  = dt_get ("/arm-io/ans");
  SartNode = dt_get ("/arm-io/sart-ans");
  if ((AnsNode == NULL) || (SartNode == NULL)) {
    DEBUG ((DEBUG_WARN, "AppleANS ACPI: ANS or SART node is absent\n"));
    return EFI_NOT_FOUND;
  }

  if ((dt_node_reg (AnsNode, 0, &CpuBase, &CpuSize) != 0) ||
      (dt_node_reg (AnsNode, 3, &NvmeBase, &NvmeSize) != 0) ||
      (dt_node_reg (SartNode, 0, &SartBase, &SartSize) != 0))
  {
    return EFI_DEVICE_ERROR;
  }

  // T6040/T6041 and T8142 put the standard NVMe register page and secure
  // queue-admission window in reg[9].  Presence of that complete aperture is
  // the runtime hardware contract; older ADTs simply have no usable reg[9],
  // either because the property is shorter or, as on T8122, because the entry
  // is there with a zero length.
  SecureNvmeBar =
    (dt_node_reg (AnsNode, 9, &NvmeStandardBase, &NvmeStandardSize) == 0) &&
    (NvmeStandardSize != 0);
  if (!SecureNvmeBar) {
    NvmeStandardBase = 0;
    NvmeStandardSize = 0;
  }
  if (SecureNvmeBar &&
      !AppleAnsMmioRangeValid (
         NvmeStandardBase,
         NvmeStandardSize,
         APPLE_ANS_NVME_SECURE_MIN_SIZE
         ))
  {
    DEBUG ((DEBUG_ERROR, "AppleANS ACPI: split NVMe reg[9] is truncated\n"));
    return EFI_DEVICE_ERROR;
  }

  //
  // Apple ADT keeps all ASC mailbox and NVMe interrupts in one UINT32 array.
  // nvme-interrupt-idx identifies the dedicated controller interrupt within
  // that array (currently index 4).  Derive it from the live ADT so the ACPI
  // GSIV remains correct across SoCs and dies.
  //
  InterruptIndexProperty = dt_node_prop (
                             AnsNode,
                             "nvme-interrupt-idx",
                             &PropertySize
                             );
  InterruptsProperty = dt_node_prop (
                         AnsNode,
                         "interrupts",
                         &InterruptsSize
                         );
  if ((InterruptIndexProperty == NULL) ||
      (PropertySize < sizeof (*InterruptIndexProperty)) ||
      (InterruptsProperty == NULL))
  {
    DEBUG ((DEBUG_ERROR, "AppleANS ACPI: interrupt metadata is absent\n"));
    return EFI_NOT_FOUND;
  }

  NvmeInterruptIndex = *InterruptIndexProperty;
  if ((NvmeInterruptIndex >= InterruptsSize / sizeof (*InterruptsProperty)) ||
      (NvmeInterruptIndex > MAX_UINT8))
  {
    DEBUG ((
      DEBUG_ERROR,
      "AppleANS ACPI: invalid NVMe interrupt index %u for %u bytes\n",
      NvmeInterruptIndex,
      (UINT32)InterruptsSize
      ));
    return EFI_DEVICE_ERROR;
  }

  PhysicalInterrupt = InterruptsProperty[NvmeInterruptIndex];

  //
  // Windows' architectural GIC interrupt arbiter refuses T6020's physical
  // AIC line 1832 because it falls in GIC's reserved 1024..4095 INTID gap.
  // A platform may therefore publish an arbiter-legal GSIV and describe the
  // one-to-one mapping in the AIC2 CSRT ALI2 tail.  Require both PCDs as a
  // pair and verify the physical line against the live ADT before publishing
  // the alias.  A zero/zero pair retains the legacy direct publication for
  // platforms that do not use this contract.
  //
  AcpiInterrupt            = FixedPcdGet32 (PcdAppleAnsPublishedInterrupt);
  ExpectedPhysicalInterrupt =
    FixedPcdGet32 (PcdAppleAnsExpectedPhysicalInterrupt);
  if ((AcpiInterrupt == 0) != (ExpectedPhysicalInterrupt == 0)) {
    DEBUG ((
      DEBUG_ERROR,
      "AppleANS ACPI: refusing alias published=%u expected-physical=%u live-physical=%u\n",
      AcpiInterrupt,
      ExpectedPhysicalInterrupt,
      PhysicalInterrupt
      ));
    return EFI_DEVICE_ERROR;
  }

  if (ExpectedPhysicalInterrupt != 0) {
    if (PhysicalInterrupt != ExpectedPhysicalInterrupt) {
      DEBUG ((
        DEBUG_ERROR,
        "AppleANS ACPI: refusing alias published=%u expected-physical=%u live-physical=%u\n",
        AcpiInterrupt,
        ExpectedPhysicalInterrupt,
        PhysicalInterrupt
        ));
      return EFI_DEVICE_ERROR;
    }

    InterruptContract = "published-gsiv-to-physical-aic";
  } else {
    AcpiInterrupt     = PhysicalInterrupt;
    InterruptContract = "physical-aic-line";
  }

  Legacy = AppleAnsPropertyContains (AnsNode, "compatible", "t8015");
  NvmeMinimumSize = Legacy ? APPLE_ANS_NVME_T8015_MIN_SIZE : APPLE_ANS_NVME_MIN_SIZE;
  VersionProperty = dt_node_prop (SartNode, "sart-version", &PropertySize);
  if ((VersionProperty != NULL) && (PropertySize >= sizeof (*VersionProperty))) {
    SartVersion = *VersionProperty;
  } else if (Legacy ||
             AppleAnsPropertyContains (SartNode, "compatible", "t8015"))
  {
    SartVersion = 0;
  } else {
    return EFI_UNSUPPORTED;
  }

  if (Legacy && (SartVersion == 0)) {
    HardwareId = "NTAS1000";
    SartMinimumSize = APPLE_ANS_SART_V0_MIN_SIZE;
  } else if (!Legacy && (SartVersion == 2)) {
    HardwareId = "NTAS2002";
    SartMinimumSize = APPLE_ANS_SART_V2_MIN_SIZE;
  } else if (!Legacy && ((SartVersion == 3) || (SartVersion == 4))) {
    HardwareId = (SartVersion == 4) ? "NTAS2004" : "NTAS2003";

    //
    // Resolve every PMGR domain live from the ADT, by exact uppercase name --
    // never from a hardcoded constant. See AppleAnsPmgrResolveDomain()
    // (Include/Drivers/AppleAnsPmgrDomain.h) for why: a hardcoded constant is
    // exactly what pointed these words at DCS_09/DCS_10 (DRAM controller power
    // domains) on 2026-07-30. Any domain failing to resolve uniquely withholds
    // NTAS2003 entirely (EFI_NOT_FOUND, handled by the caller as "no ANS device
    // today") rather than publishing good addresses alongside a wrong one.
    //
    // MULTIPLE EXACT NAMES PER ROLE, AND THREE DOMAINS NOT ALWAYS FOUR. T602x
    // calls the controller domain "ANS2" and the system-storage parent
    // "APCIE_ST_SYS";
    // T8142 calls the same two roles "ANS" and "APCIE_SYS_ST", and has no
    // "APCIE_ST1_SYS" at all. Measured on J813 from the live ADT: the storage
    // domains present are ANS (0x380700300), APCIE_ST (0x380700410) and
    // APCIE_SYS_ST (0x380700520) -- exactly the three addresses the DSC's
    // hardware-confirmed PCDs already record. T6040/T6041 call the transit and
    // parent roles APCIE_ST0/APCIE_SYS_ST0 and add APCIE_SYS_ST1. The selected
    // names remain exact live-ADT names; no address fallback is permitted.
    // PcdAppleAnsPmgrApcieSt1SysBase is deliberately zero to record the fourth
    // domain's absence.
    //
    // This mirrors AppleNANDStorageDxe, which has always selected by both
    // spellings; only this publication path still asked for the T602x names
    // unconditionally, so on T8142 it withheld NTAS2003 even once the
    // ps-groups layout was understood.
    //
    if (EFI_ERROR (AppleAnsPmgrSelectDomain (mAppleAnsAcpiTag, "ANS2", "ANS", &PmgrControllerDomain, &PmgrResetBase)) ||
        EFI_ERROR (
          AppleAnsPmgrSelectDomain (
            mAppleAnsAcpiTag,
            "APCIE_ST",
            "APCIE_ST0",
            &PmgrTransitDomain,
            &PmgrApcieStBase
            )
          )
#if !defined (SILICON_PLATFORM) || (SILICON_PLATFORM != 8122)
        // T8122 has no system-storage parent: in the live J613 ADT APCIE_ST's
        // parents are ANS and APCIE, so its word is published as 0 (absent).
        || EFI_ERROR (
             AppleAnsPmgrSelectDomain3 (
               mAppleAnsAcpiTag,
               "APCIE_ST_SYS",
               "APCIE_SYS_ST",
               "APCIE_SYS_ST0",
               &PmgrSystemDomain,
               &PmgrApcieStSysBase
               )
             )
#endif
        )
    {
      DEBUG ((
        DEBUG_ERROR,
        "AppleANS ACPI: could not resolve the ANS PMGR domains from the live ADT; NTAS2003 withheld\n"
        ));
      return EFI_NOT_FOUND;
    }

    //
    // T602x and T6040/T6041 have a fourth domain. A platform that has it
    // records its address in the PCD; a zero PCD means "this SoC does not have
    // it", which is a fact to honour, not a resolution failure to report.
    //
    PmgrApcieSt1SysBase = 0;
    if (FixedPcdGet64 (PcdAppleAnsPmgrApcieSt1SysBase) != 0) {
      if (EFI_ERROR (
            AppleAnsPmgrSelectDomain (
              mAppleAnsAcpiTag,
              "APCIE_ST1_SYS",
              "APCIE_SYS_ST1",
              &PmgrFourthDomain,
              &PmgrApcieSt1SysBase
              )
            ))
      {
        DEBUG ((
          DEBUG_ERROR,
          "AppleANS ACPI: fourth system-storage PMGR domain is expected by PCD but did not resolve; NTAS2003 withheld\n"
          ));
        return EFI_NOT_FOUND;
      }
    }

    //
    // Cross-check against the compiled-in PCDs. These are kept only as a
    // documented expectation and a build-time record of the last
    // hardware-confirmed values -- never as a fallback address -- so any
    // disagreement here means either the DSC constants or this
    // resolution logic has drifted from the live hardware and must be
    // investigated before trusting either one.
    //
    {
      UINT64  PcdResetBase       = FixedPcdGet64 (PcdAppleAnsPmgrResetBase);
      UINT64  PcdApcieStBase     = FixedPcdGet64 (PcdAppleAnsPmgrApcieStBase);
      UINT64  PcdApcieStSysBase  = FixedPcdGet64 (PcdAppleAnsPmgrApcieStSysBase);
      UINT64  PcdApcieSt1SysBase = FixedPcdGet64 (PcdAppleAnsPmgrApcieSt1SysBase);

      //
      // Zero means the board package pinned nothing, which is what
      // GenericBoardPkg sets for a machine whose board has not been measured.
      // There is no transcription to check the ADT against, so checking would
      // only produce a warning about the absence itself.
      //
      if ((PcdResetBase | PcdApcieStBase | PcdApcieStSysBase) == 0) {
        DEBUG ((
          DEBUG_INFO,
          "AppleANS ACPI: no pinned PMGR bases for this board; using the "
          "ADT-resolved domains without a cross-check\n"
          ));
      } else {

      if (PcdResetBase != PmgrResetBase) {
        DEBUG ((
          DEBUG_WARN,
          "AppleANS ACPI: PcdAppleAnsPmgrResetBase 0x%lx disagrees with the ADT-resolved "
          "controller domain %a 0x%lx\n",
          PcdResetBase,
          PmgrControllerDomain,
          PmgrResetBase
          ));
      }

      if (PcdApcieStBase != PmgrApcieStBase) {
        DEBUG ((
          DEBUG_WARN,
          "AppleANS ACPI: PcdAppleAnsPmgrApcieStBase 0x%lx disagrees with ADT-resolved %a 0x%lx\n",
          PcdApcieStBase,
          PmgrTransitDomain,
          PmgrApcieStBase
          ));
      }

      if (PcdApcieStSysBase != PmgrApcieStSysBase) {
        DEBUG ((
          DEBUG_WARN,
          "AppleANS ACPI: PcdAppleAnsPmgrApcieStSysBase 0x%lx disagrees with the ADT-resolved "
          "system-storage domain %a 0x%lx\n",
          PcdApcieStSysBase,
          PmgrSystemDomain,
          PmgrApcieStSysBase
          ));
      }

      if (PcdApcieSt1SysBase != PmgrApcieSt1SysBase) {
        DEBUG ((
          DEBUG_WARN,
          "AppleANS ACPI: PcdAppleAnsPmgrApcieSt1SysBase 0x%lx disagrees with ADT-resolved %a 0x%lx\n",
          PcdApcieSt1SysBase,
          PmgrFourthDomain,
          PmgrApcieSt1SysBase
          ));
      }

      }
    }

    //
    // Defense in depth on top of name-based resolution: every domain this SoC
    // actually has must still be a non-zero, aligned word, distinct from all
    // the others.
    //
    // Written over the resolved set rather than as a fixed four-way comparison
    // because the set is three words on T8142 and four on T602x. The old fixed
    // form treated the absent fourth domain's zero as a failure, which would
    // have rejected J813 even with every domain it does have resolved
    // correctly. Nothing is relaxed: the same non-zero, alignment and pairwise
    // distinctness rules apply to each member of the set.
    //
    {
      UINT64  PmgrWords[4];
      UINTN   PmgrWordCount;
      UINTN   WordIndex;
      UINTN   OtherIndex;
      BOOLEAN PmgrWordsValid;

      PmgrWordCount = 0;
      PmgrWords[PmgrWordCount++] = PmgrResetBase;
      PmgrWords[PmgrWordCount++] = PmgrApcieStBase;
#if !defined (SILICON_PLATFORM) || (SILICON_PLATFORM != 8122)
      PmgrWords[PmgrWordCount++] = PmgrApcieStSysBase;
#endif
      if (PmgrApcieSt1SysBase != 0) {
        PmgrWords[PmgrWordCount++] = PmgrApcieSt1SysBase;
      }

      PmgrWordsValid = TRUE;
      for (WordIndex = 0; WordIndex < PmgrWordCount; WordIndex++) {
        if ((PmgrWords[WordIndex] == 0) ||
            ((PmgrWords[WordIndex] & (APPLE_ANS_PMGR_RESET_SIZE - 1)) != 0))
        {
          PmgrWordsValid = FALSE;
          break;
        }

        for (OtherIndex = 0; OtherIndex < WordIndex; OtherIndex++) {
          if (PmgrWords[WordIndex] == PmgrWords[OtherIndex]) {
            PmgrWordsValid = FALSE;
            break;
          }
        }

        if (!PmgrWordsValid) {
          break;
        }
      }

      if (!PmgrWordsValid) {
        DEBUG ((
          DEBUG_ERROR,
          "AppleANS ACPI: NTAS2003 requires %u aligned distinct PMGR words "
          "(ans=0x%lx apcie-st=0x%lx st-sys=0x%lx st1-sys=0x%lx)\n",
          (UINT32)PmgrWordCount,
          PmgrResetBase,
          PmgrApcieStBase,
          PmgrApcieStSysBase,
          PmgrApcieSt1SysBase
          ));
        return EFI_UNSUPPORTED;
      }
    }
    SartMinimumSize = (SartVersion == 4) ? APPLE_ANS_SART_V4_MIN_SIZE : APPLE_ANS_SART_V3_MIN_SIZE;

    if (SartVersion == 4) {
      UINT64  PoBase = 0;
      UINT64  PoSize = 0;
      UINT32  *MboxNumProp;
      UINT32  MboxNum = 0;
      UINT64  MboxOff;

      if (dt_node_reg (AnsNode, 2, &PoBase, &PoSize) != 0) {
        DEBUG ((DEBUG_ERROR, "AppleANS ACPI: ASCWrap-v8 post-office reg[2] missing; NTAS2004 withheld\n"));
        return EFI_DEVICE_ERROR;
      }

      MboxNumProp = dt_node_prop (AnsNode, "msgbox-mailbox-num", &PropertySize);
      if ((MboxNumProp != NULL) && (PropertySize >= sizeof (*MboxNumProp))) {
        MboxNum = *MboxNumProp;
      }

      if (dt_node_prop (AnsNode, "msgbox-using-postoffice", &PropertySize) != NULL) {
        MboxOff = (dt_node_prop (AnsNode, "msgbox-using-alias", &PropertySize) != NULL)
                  ? 0x20000ULL : 0x10000ULL;
        MboxOff += (UINT64)MboxNum * 0x100ULL;
      } else {
        MboxOff = 0x10080ULL;
      }

      if ((PoSize < MboxOff + APPLE_ANS_MBOX_V8_MIN_SIZE) ||
          !AppleAnsMmioRangeValid (PoBase + MboxOff, APPLE_ANS_MBOX_V8_MIN_SIZE, APPLE_ANS_MBOX_V8_MIN_SIZE))
      {
        DEBUG ((DEBUG_ERROR, "AppleANS ACPI: ASCWrap-v8 mailbox out of range po=%Lx/%Lx off=%Lx\n", PoBase, PoSize, MboxOff));
        return EFI_DEVICE_ERROR;
      }

      MboxV8Base = PoBase + MboxOff;
      MboxV8Size = APPLE_ANS_MBOX_V8_MIN_SIZE;
      HasMboxV8  = TRUE;
    }
  } else {
    DEBUG ((
      DEBUG_ERROR,
      "AppleANS ACPI: unsupported legacy=%d SART v%d build\n",
      Legacy,
      SartVersion
      ));
    return EFI_UNSUPPORTED;
  }

  if (!AppleAnsMmioRangeValid (CpuBase, CpuSize, APPLE_ANS_CPU_MIN_SIZE) ||
      !AppleAnsMmioRangeValid (NvmeBase, NvmeSize, NvmeMinimumSize) ||
      (SecureNvmeBar &&
       !AppleAnsMmioRangeValid (
          NvmeStandardBase,
          NvmeStandardSize,
          APPLE_ANS_NVME_SECURE_MIN_SIZE
          )) ||
      !AppleAnsMmioRangeValid (SartBase, SartSize, SartMinimumSize))
  {
    DEBUG ((
      DEBUG_ERROR,
      "AppleANS ACPI: refusing MMIO cpu=%Lx/%Lx nvme=%Lx/%Lx sart=%Lx/%Lx minimum=%Lx/%Lx/%Lx\n",
      CpuBase,
      CpuSize,
      NvmeBase,
      NvmeSize,
      SartBase,
      SartSize,
      (UINT64)APPLE_ANS_CPU_MIN_SIZE,
      NvmeMinimumSize,
      SartMinimumSize
      ));
    return EFI_DEVICE_ERROR;
  }

  // Match the working AppleNANDStorageDxe selection. T8142's ANS reg[3]
  // aperture does not contain standard CC/CSTS/AQA/ASQ/ACQ registers; reg[9]
  // must be a separate fourth Windows resource. A zero-length ADT marker
  // cannot serve as a reliable value-pointer test for this required BAR.
  // Other SoCs keep the reg[9] presence test above; on T8142 the BAR is
  // required, page aligned and disjoint from resources 0..2.
#if defined (SILICON_PLATFORM) && (SILICON_PLATFORM == 8142)
  SecureNvmeBar = TRUE;
  {
    UINT64  OtherBase[3] = { CpuBase, NvmeBase, SartBase };
    UINT64  OtherSize[3] = { CpuSize, NvmeSize, SartSize };
    UINTN   Index;

    if ((SartVersion != 3) ||
        (dt_node_reg (AnsNode, 9, &NvmeStandardBase, &NvmeStandardSize) != 0) ||
        (NvmeStandardBase == 0) ||
        (((NvmeStandardBase | NvmeStandardSize) & 0xFFF) != 0) ||
        !AppleAnsMmioRangeValid (NvmeStandardBase, NvmeStandardSize, APPLE_ANS_NVME_SECURE_MIN_SIZE))
    {
      DEBUG ((DEBUG_ERROR, "AppleANS ACPI: invalid or missing T8142 secure NVMe reg[9]; ANS0 withheld\n"));
      return EFI_DEVICE_ERROR;
    }

    for (Index = 0; Index < 3; Index++) {
      if ((NvmeStandardBase <= OtherBase[Index] + OtherSize[Index] - 1) &&
          (OtherBase[Index] <= NvmeStandardBase + NvmeStandardSize - 1))
      {
        DEBUG ((DEBUG_ERROR, "AppleANS ACPI: secure NVMe reg[9] overlaps resource %u; ANS0 withheld\n", (UINT32)Index));
        return EFI_DEVICE_ERROR;
      }
    }
  }
#endif

  Status = AmlCodeGenDefinitionBlock (
             "SSDT",
             APPLE_ANS_ACPI_OEM_ID,
             APPLE_ANS_ACPI_OEM_TABLE_ID,
             1,
             &RootNode
             );
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenScope ("\\_SB_", RootNode, &ScopeNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenDevice ("ANS0", ScopeNode, &DeviceNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameString ("_HID", HardwareId, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameInteger ("_UID", 0, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameInteger ("_CCA", 1, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameInteger ("_STA", 0x0F, DeviceNode, NULL);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AmlCodeGenNameResourceTemplate ("_CRS", DeviceNode, &CrsNode);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AppleAnsAddMemoryResource (CrsNode, CpuBase, CpuSize);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AppleAnsAddMemoryResource (CrsNode, NvmeBase, NvmeSize);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  Status = AppleAnsAddMemoryResource (CrsNode, SartBase, SartSize);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  if (SecureNvmeBar) {
    Status = AppleAnsAddMemoryResource (
               CrsNode,
               NvmeStandardBase,
               NvmeStandardSize
               );
    if (EFI_ERROR (Status)) {
      goto Exit;
    }
  } else if (HasMboxV8) {
    Status = AppleAnsAddMemoryResource (
               CrsNode,
               MboxV8Base,
               MboxV8Size
               );
    if (EFI_ERROR (Status)) {
      goto Exit;
    }
  }

  //
  // THE FOUR PMGR WORDS ARE NO LONGER _CRS RESOURCES (fixed 2026-07-30).
  //
  // They used to be appended here as four exact 4-byte ResourceConsumer
  // QWordMemory descriptors at 0x2902801A8 (ps_ans2), 0x2902801A0
  // (ps_apcie_st), 0x290280408 (ps_apcie_st_sys) and 0x290280410
  // (ps_apcie_st1_sys). Every one of those is INSIDE the 4 KiB page
  // [0x290280000, 0x290280FFF] that KBL0 (NTAS0051, keyboard backlight)
  // already claims as its own ResourceConsumer memory (KBL.asl:75-87) to
  // reach ps_sio at +0x1c0 and ps_fpwm0 at +0x1e8.
  //
  // Two _STA=0x0F devices claiming the same physical memory exclusively is a
  // genuine ACPI resource conflict, and it is one this firmware created:
  // commit bef9067 (2026-07-30 01:29) moved these four words from the "pmgr"
  // block at 0x28E080xxx -- where they did not overlap anything -- to
  // "pmgr_east" at 0x290280xxx, which is correct for the hardware and
  // collided with KBL0.
  //
  // WHY THE FIX IS HERE AND NOT IN KBL.asl: PMGR power-state pages are
  // inherently shared on this silicon -- one page carries the power words of
  // many unrelated devices -- so ANY exclusive consumer claim over part of one
  // is wrong in principle. KBL0's whole-page claim is coarse, but its driver
  // is deployed and working and maps that descriptor to reach two fixed
  // offsets; narrowing it would break a live driver's ABI to fix a conflict
  // this device introduced. NTAS2003's claims are the newer and more clearly
  // mistaken ones: firmware only ever READS these words (see
  // AppleAnsPmgrReportDomain()), and no consumer needs the OS resource
  // arbiter to hand them out.
  //
  // The addresses are still published, as _DSD integer properties below.
  // _DSD carries data, not resource claims, so the arbiter never sees them --
  // which is the correct shape for "here is where this register lives" as
  // opposed to "grant this device exclusive ownership of these bytes".
  //
  // ABI NOTE: this changes NTAS2003's _CRS from seven memory resources to
  // three on older chips. T8142's fourth range above is the separate standard
  // NVMe register BAR, not one of the retired PMGR-word resource claims.
  //
  // UPDATED 2026-07-31: the "nothing consumes the old layout today" note that
  // used to sit here was true when written and stopped being true the moment
  // AppleNvmeSart3 was re-enabled. That driver hard-required 7 access ranges
  // and rejected the 3-range _CRS in HwFindAdapter, so ANS sat at Device
  // Manager problem 10 with STATUS_DEVICE_CONFIGURATION_ERROR (0xC0000182).
  //
  // FIXED ON THE DRIVER SIDE, and it must stay fixed there: AppleNvme now
  // treats the PMGR words as optional (see MapResources in AppleNvme.c). Do
  // NOT restore the four resources here to make an old driver bind -- that
  // trades ANS's code 10 for a code 12 on ANS0 or KBL0, and the bring-up they
  // enabled is a no-op on this silicon anyway (iBoot leaves all four domains
  // ACTIVE; ReportAnsPmgrDomains() in AppleNANDStorageDxe verifies and prints
  // that on every ANS boot).
  //

  Status = AmlCodeGenRdInterrupt (
             TRUE,                       // ResourceConsumer
             FALSE,                      // Level triggered
             FALSE,                      // Active high
             FALSE,                      // Exclusive
             &AcpiInterrupt,
             1,
             CrsNode,
             NULL
             );
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  //
  // The PMGR power-state register addresses, as data rather than as resource
  // claims. See the comment above the _CRS memory resources for why these are
  // not QWordMemory descriptors any more.
  //
  if ((SartVersion == 3) || (SartVersion == 4)) {
    AML_OBJECT_NODE_HANDLE  DsdNode;
    AML_OBJECT_NODE_HANDLE  DsdPackageNode;

    DsdNode        = NULL;
    DsdPackageNode = NULL;

    Status = AmlCodeGenNamePackage ("_DSD", DeviceNode, &DsdNode);
    if (EFI_ERROR (Status)) {
      goto Exit;
    }

    Status = AmlAddDeviceDataDescriptorPackage (
               &gAppleAnsDsdPropertiesGuid,
               DsdNode,
               &DsdPackageNode
               );
    if (EFI_ERROR (Status)) {
      goto Exit;
    }

    Status = AmlAddNameIntegerPackage ("ntasp,pmgr-ans2", PmgrResetBase, DsdPackageNode);
    if (EFI_ERROR (Status)) {
      goto Exit;
    }

    Status = AmlAddNameIntegerPackage ("ntasp,pmgr-apcie-st", PmgrApcieStBase, DsdPackageNode);
    if (EFI_ERROR (Status)) {
      goto Exit;
    }

    Status = AmlAddNameIntegerPackage ("ntasp,pmgr-apcie-st-sys", PmgrApcieStSysBase, DsdPackageNode);
    if (EFI_ERROR (Status)) {
      goto Exit;
    }

    Status = AmlAddNameIntegerPackage ("ntasp,pmgr-apcie-st1-sys", PmgrApcieSt1SysBase, DsdPackageNode);
    if (EFI_ERROR (Status)) {
      goto Exit;
    }

    Status = AmlAddNameIntegerPackage ("ntasp,pmgr-word-size", APPLE_ANS_PMGR_RESET_SIZE, DsdPackageNode);
    if (EFI_ERROR (Status)) {
      goto Exit;
    }
  }

  Status = AmlSerializeDefinitionBlock (RootNode, &Table);
  if (EFI_ERROR (Status)) {
    goto Exit;
  }

  TableHandle = 0;
  Status = AcpiTable->InstallAcpiTable (
                        AcpiTable,
                        Table,
                        Table->Length,
                        &TableHandle
                        );
  if (!EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_INFO,
      "AppleANS ACPI: %a cpu=%lx/%lx nvme=%lx/%lx standard=%lx/%lx secure=%d sart=%lx/%lx pmgr-ans2=%lx apcie-st=%lx st-sys=%lx st1-sys=%lx "
      "pmgr-word-size=%x (published via _DSD, NOT _CRS -- those addresses are inside KBL0's page) "
      "irq=%u physical=%u contract=%a\n",
      HardwareId,
      CpuBase,
      CpuSize,
      NvmeBase,
      NvmeSize,
      NvmeStandardBase,
      NvmeStandardSize,
      SecureNvmeBar,
      SartBase,
      SartSize,
      PmgrResetBase,
      PmgrApcieStBase,
      PmgrApcieStSysBase,
      PmgrApcieSt1SysBase,
      ((SartVersion == 3) || (SartVersion == 4)) ? (UINT32)APPLE_ANS_PMGR_RESET_SIZE : 0,
      AcpiInterrupt,
      PhysicalInterrupt,
      InterruptContract
      ));
  }

Exit:
  if (Table != NULL) {
    FreePool (Table);
  }

  if (RootNode != NULL) {
    DeleteStatus = AmlDeleteTree (RootNode);
    if (!EFI_ERROR (Status) && EFI_ERROR (DeleteStatus)) {
      Status = DeleteStatus;
    }
  }

  return Status;
}

