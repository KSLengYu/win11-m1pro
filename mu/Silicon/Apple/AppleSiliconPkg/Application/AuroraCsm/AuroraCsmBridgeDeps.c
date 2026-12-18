/** @file
  Bridge compilation unit pulling shared AuroraBios MTP & NTFS helpers into
  AuroraCsm without duplicating code or relying on parent paths in INF [Sources].

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "../AuroraBios/AuroraBiosConfig.h"

// Stub hooks referenced by AuroraMtpHwPoll (AuroraCsm uses AuroraMtpHwPollRaw instead).
VOID AuroraBiosHandleKey (AURORA_BIOS_STATE *State, AURORA_BIOS_KEY Key) { (void)State; (void)Key; }
VOID AuroraBiosHandleMouseDelta (AURORA_BIOS_STATE *State, INT32 Dx, INT32 Dy, BOOLEAN LeftDown) { (void)State; (void)Dx; (void)Dy; (void)LeftDown; }
VOID AuroraBiosHandleMouseMove (AURORA_BIOS_STATE *State, INT32 NewX, INT32 NewY, BOOLEAN LeftDown) { (void)State; (void)NewX; (void)NewY; (void)LeftDown; }

#include "../AuroraBios/AuroraMtpInput.c"
#include "../AuroraBios/AuroraNtfsReader.c"
