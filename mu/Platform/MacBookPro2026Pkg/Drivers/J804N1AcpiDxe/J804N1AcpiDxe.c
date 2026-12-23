// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// J804 (MacBook Pro 14-inch, M6, T8152): publish \_SB.N1PC (ACPI\AURA8040)
// to Windows only when /chosen/aura,windows-n1-v1 and the guarded EL2 census
// readbacks (including N1CAPS bit 1 TLBI) all pass.
//
// N1PC lives in its own SSDT (J804N1Ssdt, FILE_GUID below), not in the DSDT,
// so that booting without N1 handoff cleanly skips installing it without
// issuing any HVC or MMIO access.
//
#include <PiDxe.h>
#include <Library/AcpiLib.h>
#include <Library/ArmHvcLib.h>
#include <Library/ArmLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/PcdLib.h>
#include <AuroraCarrier.h>
#include <J804M1.h>
#include <J804Windows.h>
#include <J804N1Handoff.h>

//
// MacBookPro2026Pkg/AcpiTables/J804N1Ssdt.inf FILE_GUID.
//
STATIC CONST EFI_GUID  mJ804N1Ssdt = {
  0xab60a31b, 0xa487, 0x40c9, { 0xb3, 0xab, 0xc1, 0x09, 0xfe, 0xb5, 0x98, 0x96 }
};

/**
  Guarded EL2 N1RD32 HVC census read (including the N1CAPS capability probe).
  Never falls back to direct guest MMIO.
**/
STATIC
INTN
J804N1HvcRead32 (
  IN  VOID    *Context,
  IN  UINT64  Address,
  OUT UINT32  *Value
  )
{
  ARM_HVC_ARGS  Call;

  (VOID)Context;
  if ((Value == NULL) ||
      ((Address != J804_N1_CAPS_ADDRESS) && ((Address & 3ULL) != 0)))
  {
    return -1;
  }

  ZeroMem (&Call, sizeof (Call));
  Call.Arg0 = J804_N1_READ_REQUEST;
  Call.Arg1 = Address;
  Call.Arg2 = 1;
  Call.Arg3 = 0;
  ArmCallHvc (&Call);
  if ((Call.Arg0 != J804_N1_READ_ACK) || (Call.Arg1 != 0) ||
      (Call.Arg2 > MAX_UINT32) || (Call.Arg3 != 1))
  {
    return -1;
  }

  *Value = (UINT32)Call.Arg2;
  return 0;
}

EFI_STATUS
EFIAPI
J804N1AcpiEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  J804_N1_READER  Reader;
  EFI_STATUS      Status;
  dt_node_t       *Chosen;
  CONST VOID      *Record;
  CONST VOID      *Property;
  size_t          Length;
  UINT32          Chip;
  UINT32          Board;
  UINT64          CurrentEl;
  UINT64          Mpidr;
  INTN            Result;

  Mpidr = ArmReadMpidr () & 0xff00ffffffULL;
  if (!AuroraIsCarrierHosted (&CurrentEl)) {
    DEBUG ((DEBUG_ERROR, "J804_WINDOWS_N1 refused: CurrentEL=0x%lx, N1PC exists only under the carrier\n", CurrentEl));
    return EFI_UNSUPPORTED;
  }

  if (Mpidr != J804_BOOT_CPU_MPIDR) {
    DEBUG ((DEBUG_ERROR, "J804_WINDOWS_N1 refused: running on MPIDR 0x%lx, not the boot cpu6\n", Mpidr));
    return EFI_UNSUPPORTED;
  }

  if (!J804M1AdtIsJ804 ()) {
    DEBUG ((DEBUG_ERROR, "J804_WINDOWS_N1 refused: the device tree is not a J804\n"));
    return EFI_UNSUPPORTED;
  }

  Chosen = dt_get ("/chosen");
  Length = 0;
  Record = (Chosen != NULL) ? dt_prop (Chosen, J804_N1_HANDOFF_PROPERTY, &Length) : NULL;
  if (Record == NULL) {
    DEBUG ((DEBUG_INFO, "J804_WINDOWS_N1: no /chosen/%a, N1PC not published this boot\n", J804_N1_HANDOFF_PROPERTY));
    return EFI_NOT_FOUND;
  }

  if (Length != J804_N1_HANDOFF_BYTES) {
    DEBUG ((
      DEBUG_ERROR,
      "J804_WINDOWS_N1 refused: /chosen/%a size %u != %u\n",
      J804_N1_HANDOFF_PROPERTY,
      (UINT32)Length,
      J804_N1_HANDOFF_BYTES
      ));
    return EFI_UNSUPPORTED;
  }

  Property = dt_prop (Chosen, "chip-id", &Length);
  if ((Property == NULL) || (Length != sizeof (Chip))) {
    DEBUG ((DEBUG_ERROR, "J804_WINDOWS_N1 refused: missing /chosen/chip-id\n"));
    return EFI_UNSUPPORTED;
  }

  CopyMem (&Chip, Property, sizeof (Chip));

  Property = dt_prop (Chosen, "board-id", &Length);
  if ((Property == NULL) || (Length != sizeof (Board))) {
    DEBUG ((DEBUG_ERROR, "J804_WINDOWS_N1 refused: missing /chosen/board-id\n"));
    return EFI_UNSUPPORTED;
  }

  CopyMem (&Board, Property, sizeof (Board));

  Reader.Context = NULL;
  Reader.Read32  = J804N1HvcRead32;
  Result         = J804N1Validate (Record, J804_N1_HANDOFF_BYTES, Chip, Board, &Reader);
  if (Result != 0) {
    DEBUG ((
      DEBUG_ERROR,
      "J804_WINDOWS_N1 refused: handoff/census rejected (%d); AURA8040 withheld\n",
      (INT32)Result
      ));
    return EFI_UNSUPPORTED;
  }

  Status = LocateAndInstallAcpiFromFv (&mJ804N1Ssdt);
  DEBUG ((
    DEBUG_INFO,
    "J804_WINDOWS_N1: N1PC published (AURA8040, chip 0x%x board 0x%x): %r\n",
    Chip,
    Board,
    Status
    ));
  return Status;
}
