/* SPDX-License-Identifier: MIT */
#ifndef J813_UNIFIED_SHIM_H
#define J813_UNIFIED_SHIM_H
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>
#include "agxw_unified_resources.h"
#include "agxw_profile.h"
#include "agxw_agx3_boot.h"
#define __forceinline inline
#define AGXW_START_MODE_G17_RENDER 9
#define STATIC static
#define IN
#define OUT
#define CONST const
#define VOID void
#define TRUE true
#define FALSE false
/* Firmware log lines are recorded (level and format only) so cases can count
 * the selection warning the merged Mu tree prints (7ad68eb..1fdd86d). */
#define DEBUG_INIT 0x00000001u
#define DEBUG_WARN 0x00000002u
#define DEBUG_INFO 0x00000040u
#define DEBUG_ERROR 0x80000000u
void aura_debug(unsigned level,const char*fmt,...);
#define DEBUG(x) aura_debug x
#define EFI_ERROR(x) ((x)!=0)
#define SIGNATURE_32(a,b,c,d) ((uint32_t)(a)|((uint32_t)(b)<<8)|((uint32_t)(c)<<16)|((uint32_t)(d)<<24))
typedef bool BOOLEAN; typedef BOOLEAN *PBOOLEAN;
typedef uint8_t UINT8; typedef uint32_t UINT32,ULONG; typedef uint64_t UINT64;
typedef size_t UINTN,SIZE_T; typedef char CHAR8; typedef int EFI_STATUS,NTSTATUS,LONG;
typedef uint16_t WCHAR,USHORT; typedef void *PDEVICE_OBJECT,*HANDLE;
typedef struct __attribute__((packed)) {uint32_t Signature,Length;uint8_t Revision,Checksum;char OemId[6];uint64_t OemTableId;uint32_t OemRevision,CreatorId,CreatorRevision;} EFI_ACPI_DESCRIPTION_HEADER;
typedef struct {uint64_t BaseAddress,Length;int GcdMemoryType;} EFI_GCD_MEMORY_SPACE_DESCRIPTOR;
enum {EfiGcdMemoryTypeSystemMemory=1,EfiGcdMemoryTypeMoreReliable,EfiGcdMemoryTypePersistent};
typedef struct {EFI_STATUS(*GetMemorySpaceMap)(UINTN*,EFI_GCD_MEMORY_SPACE_DESCRIPTOR**);} EFI_DXE_SERVICES;
extern EFI_DXE_SERVICES *gDS;
extern bool PcdAppleG17GpuProbe,PcdAppleJ813DisplayDevice,PcdAppleJ813UnifiedDisplay;
#define FixedPcdGetBool(x) (x)
#define CopyMem memcpy
#define CompareMem memcmp
#define FreePool free
const void *dt_get_prop(const char*,const char*,size_t*);
/* Merged tree: the unified device is chosen by the host's /chosen marker
 * aura,windows-unified-display-v1 (AuraJ813UnifiedDisplay.c); the PCD only
 * allows it. */
#define AURA_J813_UNIFIED_DISPLAY_MARKER "aura,windows-unified-display-v1" /* run.py checks the Mu header */
typedef struct aura_dt_node dt_node_t;
dt_node_t *dt_get(const char*);
void *dt_prop(dt_node_t*,const char*,size_t*);
BOOLEAN AppleJ813UnifiedDisplaySelected(VOID);
int AsciiSPrint(char*,size_t,const char*,...);
BOOLEAN AppleG17GpuTableAdmitted(EFI_ACPI_DESCRIPTION_HEADER*,UINTN);
BOOLEAN AppleJ813DisplayTableAdmitted(const EFI_ACPI_DESCRIPTION_HEADER*,UINTN);
#define PASSIVE_LEVEL 0
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER -1
#define STATUS_DEVICE_CONFIGURATION_ERROR -2
#define STATUS_INVALID_DEVICE_STATE -3
#define STATUS_DEVICE_BUSY -4
#define STATUS_NOT_SUPPORTED -5
#define STATUS_DEVICE_NOT_READY -6
#define STATUS_REVISION_MISMATCH -7
#define NT_SUCCESS(s) ((s)>=0)
#define AGXW_START_MODE_FULL 2
#define APPLE_DISPLAY_DIRECT_SESSION 1
#define DevicePropertyHardwareID 7
#define RTL_SIZEOF_THROUGH_FIELD(t,f) (offsetof(t,f)+sizeof(((t*)0)->f))
#define RtlZeroMemory(p,n) memset(p,0,n)
#define RtlCopyMemory memcpy
#define KeMemoryBarrier() atomic_thread_fence(memory_order_seq_cst)
#define InterlockedCompareExchange(p,v,c) __sync_val_compare_and_swap(p,c,v)
#define PLUGPLAY_REGKEY_DRIVER 1
#define KEY_WRITE 2
#define REG_BINARY 3
#define UNREFERENCED_PARAMETER(x) ((void)(x))
typedef union {int64_t QuadPart;} PHYSICAL_ADDRESS;
typedef struct {PHYSICAL_ADDRESS BaseAddress,NumberOfBytes;} PHYSICAL_MEMORY_RANGE,*PPHYSICAL_MEMORY_RANGE;
typedef struct {USHORT Length,MaximumLength;WCHAR *Buffer;} UNICODE_STRING;
/* The WDK's values and its packed layout (4-byte packing): a 20-byte partial
 * descriptor after a 20-byte list header, as Windows keeps the list and as the
 * boot 158 fixtures (fixtures/boot158) hold it. 72 descriptors of room. */
enum {CmResourceTypeNull=0,CmResourceTypePort=1,CmResourceTypeInterrupt=2,CmResourceTypeMemory=3,
      CmResourceTypeMemoryLarge=7,CmResourceTypeDevicePrivate=129};
#pragma pack(push,4)
typedef struct {uint8_t Type,ShareDisposition;uint16_t Flags;union {struct {PHYSICAL_ADDRESS Start;uint32_t Length;} Memory;
 struct {uint32_t Data[3];} DevicePrivate;struct {uint32_t Level,Vector;uint64_t Affinity;} Interrupt;}u;} CM_PARTIAL_RESOURCE_DESCRIPTOR,*PCM_PARTIAL_RESOURCE_DESCRIPTOR;
typedef struct {uint16_t Version,Revision;ULONG Count;CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[72];} CM_PARTIAL_RESOURCE_LIST,*PCM_PARTIAL_RESOURCE_LIST;
typedef struct {int InterfaceType;ULONG BusNumber;CM_PARTIAL_RESOURCE_LIST PartialResourceList;} CM_FULL_RESOURCE_DESCRIPTOR;
typedef struct {ULONG Count;CM_FULL_RESOURCE_DESCRIPTOR List[1];} CM_RESOURCE_LIST,*PCM_RESOURCE_LIST;
#pragma pack(pop)
#define FIELD_OFFSET(t,f) offsetof(t,f)
_Static_assert(sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR)==20&&offsetof(CM_RESOURCE_LIST,List[0].PartialResourceList.PartialDescriptors)==20,
               "shim CM layout is the WDK's");
typedef struct {CM_RESOURCE_LIST *TranslatedResourceList;} DXGK_DEVICE_INFO;
typedef struct {ULONG Size;void *DeviceHandle;NTSTATUS(*DxgkCbGetDeviceInformation)(void*,DXGK_DEVICE_INFO*);} DXGKRNL_INTERFACE;
typedef struct {BOOLEAN Started,EmbeddedResourceInventoryReady;void *PhysicalDeviceObject;} APPLE_DISPLAY_DEVICE,*PAPPLE_DISPLAY_DEVICE;
/* Stage E no-producer gate (AppleAgxWddmUnified.c): compiled here, not run. */
#include "agxw_unified_admission.h"
#include "agxw_unified_noprod.h"
typedef uint32_t UINT; typedef uint64_t ULONGLONG;
struct agxw_submit_private;
static inline LONG InterlockedIncrement(volatile LONG *p) { return ++*p; }
typedef struct {
 void *PhysicalDeviceObject; APPLE_DISPLAY_DEVICE Display;
 BOOLEAN J813NoGpuProducer; volatile LONG J813NoProducerRefused[AGXW_UNIFIED_NP_KINDS];
 BOOLEAN Started, HardwarePrepared, FirmwareBooted, J813UnifiedResourcesReady;
 void *G17Session; int StartMode; const struct agxw_hardware_profile *HardwareProfile;
 struct agxw_unified_inventory J813UnifiedResources;
} AGXW_ADAPTER,*PAGXW_ADAPTER;
int KeGetCurrentIrql(void); int AppleDisplayDirectOwnerActive(void);
void RtlInitUnicodeString(UNICODE_STRING*,const WCHAR*);
int RtlEqualUnicodeString(const UNICODE_STRING*,const UNICODE_STRING*,BOOLEAN);
NTSTATUS IoGetDeviceProperty(void*,int,ULONG,void*,ULONG*);
NTSTATUS IoOpenDeviceRegistryKey(void*,int,int,HANDLE*);
NTSTATUS ZwSetValueKey(HANDLE,UNICODE_STRING*,int,int,void*,ULONG);
NTSTATUS ZwFlushKey(HANDLE);void ZwClose(HANDLE);
/* Stage E admission (AppleAgxWddmUnified.c): the arms are read from the driver
 * key and its Parameters subkey; the DCP arms are deleted only by the start. */
#include "agxw_unified_admission.h"
typedef const WCHAR *PCWSTR; typedef uint8_t UCHAR;
#define UNALIGNED
#define RTL_NUMBER_OF(a) (sizeof(a)/sizeof((a)[0]))
#define REG_DWORD 4
#define KEY_READ 0x20019
#define KEY_QUERY_VALUE 1
#define KEY_SET_VALUE 2
#define OBJ_CASE_INSENSITIVE 0x40
#define OBJ_KERNEL_HANDLE 0x200
#define STATUS_OBJECT_NAME_NOT_FOUND -8
typedef struct {ULONG TitleIndex,Type,DataLength;UCHAR Data[1];} KEY_VALUE_PARTIAL_INFORMATION,*PKEY_VALUE_PARTIAL_INFORMATION;
enum {KeyValuePartialInformation=2};
typedef struct {ULONG Length;HANDLE RootDirectory;UNICODE_STRING *ObjectName;ULONG Attributes;void *SecurityDescriptor,*SecurityQualityOfService;} OBJECT_ATTRIBUTES;
#define InitializeObjectAttributes(p,n,a,r,s) do{(p)->Length=sizeof(OBJECT_ATTRIBUTES);(p)->RootDirectory=(r);(p)->ObjectName=(n);(p)->Attributes=(a);(p)->SecurityDescriptor=(s);(p)->SecurityQualityOfService=NULL;}while(0)
NTSTATUS ZwOpenKey(HANDLE*,ULONG,OBJECT_ATTRIBUTES*);
NTSTATUS ZwQueryValueKey(HANDLE,UNICODE_STRING*,int,void*,ULONG,ULONG*);
NTSTATUS ZwDeleteValueKey(HANDLE,UNICODE_STRING*);
BOOLEAN AgxwReadDriverKeyDword(void*,PCWSTR,ULONG*);
PPHYSICAL_MEMORY_RANGE MmGetPhysicalMemoryRanges(void);void ExFreePool(void*);
int AgxwReadStartMode(void*);
NTSTATUS AppleDisplayLibrarySetDirectResourceInventory(PAPPLE_DISPLAY_DEVICE,const struct asi_direct_range*,SIZE_T);
NTSTATUS AgxwUnifiedPreflight(PAGXW_ADAPTER,const DXGKRNL_INTERFACE*,PBOOLEAN);
static inline void AgxwG17RenderJournal(PAGXW_ADAPTER a,USHORT d,USHORT r,LONG s,ULONG w,ULONGLONG x){(void)a;(void)d;(void)r;(void)s;(void)w;(void)x;}
#endif
