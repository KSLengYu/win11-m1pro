/* SPDX-License-Identifier: MIT */
/* Link the production fault/cleanup path into the scan replay. Existing radio
 * transport/time helpers keep their names; common-code internals use a prefix
 * so its real CenFaultAt/CenStop/CenRelease execute without replacing transport. */
#include <ntddk.h>
ULONGLONG ReplayInterruptTime(void);
ULONG ReplayRegisterRead(volatile ULONG *Register);
VOID ReplayUnmapIoSpace(PVOID Base, SIZE_T Length);
#undef KeQueryInterruptTime
#define KeQueryInterruptTime ReplayInterruptTime
#define READ_REGISTER_ULONG ReplayRegisterRead
#define MmUnmapIoSpace ReplayUnmapIoSpace
#define CenGet16 CommonCenGet16
#define CenGet32 CommonCenGet32
#define CenPut16 CommonCenPut16
#define CenPut32 CommonCenPut32
#define CenPut64 CommonCenPut64
#define CenNow CommonCenNow
#define CenDelay CommonCenDelay
#define CenHealthy CommonCenHealthy
#define CenRaw CommonCenRaw
#define CenRawIndex CommonCenRawIndex
#define CenIndex CommonCenIndex
#define CenPublish CommonCenPublish
#define CenDoorbell CommonCenDoorbell
#define CenMessage CommonCenMessage
#define CenFifoClear CommonCenFifoClear
#define CenFifoPush CommonCenFifoPush
#define CenFifoPeek CommonCenFifoPeek
#define CenFifoPop CommonCenFifoPop
#include "../../../drivers/AppleCentauriCommon/Centauri.c"
