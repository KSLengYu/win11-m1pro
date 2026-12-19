/* SPDX-License-Identifier: MIT */
/* Production AppleCentauriCommon/Centauri.c. As in centauri-scan's
 * common-runtime.c, the transport primitives the firmware model owns keep the
 * model's names and the common copies are renamed, so the real CenFaultAt,
 * CenStop, CenRelease, CenRequestRecovery and (unlike the scan rig) the real
 * CenFifo* queues run. */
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
#include "Centauri.c"
