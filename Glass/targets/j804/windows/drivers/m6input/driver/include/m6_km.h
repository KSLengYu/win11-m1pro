/* SPDX-License-Identifier: MIT */
/*
 * m6_km.h: the WDM declarations m6input.sys uses, ARM64 (LLP64) only.
 *
 * Written by hand from the public Windows driver
 * documentation (learn.microsoft.com reference pages for each structure and
 * routine named here). It is NOT the WDK's wdm.h and declares only what this
 * driver needs. Structures the driver only passes to the kernel (KDPC,
 * KTIMER) are opaque, over-sized storage. Every structure whose fields the
 * driver touches carries _Static_assert checks on its documented 64-bit
 * offsets and size.
 *
 * With the WDK installed, build with
 * -DM6_USE_WDK: m6_platform.h then includes the real <wdm.h>/<hidport.h>
 * instead of this file and m6_hid.h, and the driver source is unchanged.
 */
#ifndef M6_KM_H
#define M6_KM_H

#include <stddef.h>
#include <stdint.h>

_Static_assert(sizeof(void *) == 8, "64-bit only");
_Static_assert(sizeof(long) == 4, "LLP64 (Windows) target only");

typedef long NTSTATUS;
typedef unsigned char UCHAR, BOOLEAN, KIRQL, *PUCHAR, *PKIRQL;
typedef char CHAR, CCHAR;
typedef short SHORT, CSHORT;
typedef unsigned short USHORT, WCHAR, *PWCH;
typedef long LONG;
typedef unsigned long ULONG, *PULONG, ACCESS_MASK;
typedef long long LONGLONG;
typedef unsigned long long ULONGLONG, ULONG_PTR, SIZE_T, KAFFINITY, KSPIN_LOCK, *PKSPIN_LOCK;
typedef void VOID, *PVOID, *HANDLE, **PHANDLE;

#define TRUE 1
#define FALSE 0
#ifndef NULL
#define NULL ((void *)0)
#endif

#define NTAPI
#define NTKERNELAPI __declspec(dllimport)
#define NT_SUCCESS(s) (((NTSTATUS)(s)) >= 0)

#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#define STATUS_PENDING ((NTSTATUS)0x00000103L)
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001L)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_INVALID_DEVICE_REQUEST ((NTSTATUS)0xC0000010L)
#define STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023L)
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034L)
#define STATUS_REVISION_MISMATCH ((NTSTATUS)0xC0000059L)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL)
#define STATUS_DEVICE_NOT_CONNECTED ((NTSTATUS)0xC000009DL)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3L)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)
#define STATUS_CANCELLED ((NTSTATUS)0xC0000120L)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)0xC0000182L)
#define STATUS_INVALID_BUFFER_SIZE ((NTSTATUS)0xC0000206L)

#define DPFLTR_IHVDRIVER_ID 77
#define DPFLTR_ERROR_LEVEL 0
#define DPFLTR_WARNING_LEVEL 1
#define DPFLTR_INFO_LEVEL 3

#define PASSIVE_LEVEL 0
#define DISPATCH_LEVEL 2
#define IO_NO_INCREMENT 0
#define KernelMode 0

typedef union _LARGE_INTEGER {
	struct {
		ULONG LowPart;
		LONG HighPart;
	} u;
	LONGLONG QuadPart;
} LARGE_INTEGER, PHYSICAL_ADDRESS, *PLARGE_INTEGER;

typedef struct _LIST_ENTRY {
	struct _LIST_ENTRY *Flink;
	struct _LIST_ENTRY *Blink;
} LIST_ENTRY, *PLIST_ENTRY;

typedef struct _UNICODE_STRING {
	USHORT Length;
	USHORT MaximumLength;
	WCHAR *Buffer;
} UNICODE_STRING, *PUNICODE_STRING;
_Static_assert(sizeof(UNICODE_STRING) == 16, "UNICODE_STRING");

#define M6_CONST_USTR(s) { (USHORT)(sizeof(s) - sizeof(WCHAR)), (USHORT)sizeof(s), (WCHAR *)(s) }

typedef struct _IO_STATUS_BLOCK {
	union {
		NTSTATUS Status;
		PVOID Pointer;
	};
	ULONG_PTR Information;
} IO_STATUS_BLOCK, *PIO_STATUS_BLOCK;

/* Opaque kernel objects: storage only, initialised by the kernel. */
typedef struct _KDPC { ULONGLONG Opaque[16]; } KDPC, *PKDPC, *PRKDPC;        /* 0x40 documented-size class; 0x80 reserved */
typedef struct _KTIMER { ULONGLONG Opaque[16]; } KTIMER, *PKTIMER;          /* 0x40; 0x80 reserved */
typedef struct _KINTERRUPT *PKINTERRUPT;
typedef struct _IO_WORKITEM *PIO_WORKITEM;
typedef struct _MDL *PMDL;
typedef struct _FILE_OBJECT *PFILE_OBJECT;
typedef struct _ETHREAD *PETHREAD;

struct _DEVICE_OBJECT;
struct _DRIVER_OBJECT;
struct _IRP;
typedef struct _IRP IRP, *PIRP;

typedef NTSTATUS DRIVER_DISPATCH(struct _DEVICE_OBJECT *DeviceObject, PIRP Irp);
typedef NTSTATUS DRIVER_ADD_DEVICE(struct _DRIVER_OBJECT *DriverObject,
				   struct _DEVICE_OBJECT *PhysicalDeviceObject);
typedef VOID DRIVER_UNLOAD(struct _DRIVER_OBJECT *DriverObject);
typedef VOID DRIVER_CANCEL(struct _DEVICE_OBJECT *DeviceObject, PIRP Irp);
typedef NTSTATUS IO_COMPLETION_ROUTINE(struct _DEVICE_OBJECT *DeviceObject, PIRP Irp, PVOID Context);

#define IRP_MJ_CREATE 0x00
#define IRP_MJ_CLOSE 0x02
#define IRP_MJ_DEVICE_CONTROL 0x0e
#define IRP_MJ_INTERNAL_DEVICE_CONTROL 0x0f
#define IRP_MJ_POWER 0x16
#define IRP_MJ_SYSTEM_CONTROL 0x17
#define IRP_MJ_PNP 0x1b
#define IRP_MJ_MAXIMUM_FUNCTION 0x1b

#define IRP_MN_START_DEVICE 0x00
#define IRP_MN_QUERY_REMOVE_DEVICE 0x01
#define IRP_MN_REMOVE_DEVICE 0x02
#define IRP_MN_CANCEL_REMOVE_DEVICE 0x03
#define IRP_MN_STOP_DEVICE 0x04
#define IRP_MN_QUERY_STOP_DEVICE 0x05
#define IRP_MN_CANCEL_STOP_DEVICE 0x06
#define IRP_MN_SURPRISE_REMOVAL 0x17

#define DO_DEVICE_INITIALIZING 0x00000080

typedef struct _DRIVER_EXTENSION {
	struct _DRIVER_OBJECT *DriverObject;
	DRIVER_ADD_DEVICE *AddDevice;
	ULONG Count;
	UNICODE_STRING ServiceKeyName;
} DRIVER_EXTENSION, *PDRIVER_EXTENSION;
_Static_assert(offsetof(DRIVER_EXTENSION, AddDevice) == 0x08, "DRIVER_EXTENSION.AddDevice");

typedef struct _DRIVER_OBJECT {
	CSHORT Type;
	CSHORT Size;
	struct _DEVICE_OBJECT *DeviceObject;
	ULONG Flags;
	PVOID DriverStart;
	ULONG DriverSize;
	PVOID DriverSection;
	PDRIVER_EXTENSION DriverExtension;
	UNICODE_STRING DriverName;
	PUNICODE_STRING HardwareDatabase;
	PVOID FastIoDispatch;
	PVOID DriverInit;
	PVOID DriverStartIo;
	DRIVER_UNLOAD *DriverUnload;
	DRIVER_DISPATCH *MajorFunction[IRP_MJ_MAXIMUM_FUNCTION + 1];
} DRIVER_OBJECT, *PDRIVER_OBJECT;
_Static_assert(offsetof(DRIVER_OBJECT, DriverExtension) == 0x30, "DRIVER_OBJECT.DriverExtension");
_Static_assert(offsetof(DRIVER_OBJECT, DriverName) == 0x38, "DRIVER_OBJECT.DriverName");
_Static_assert(offsetof(DRIVER_OBJECT, DriverUnload) == 0x68, "DRIVER_OBJECT.DriverUnload");
_Static_assert(offsetof(DRIVER_OBJECT, MajorFunction) == 0x70, "DRIVER_OBJECT.MajorFunction");
_Static_assert(sizeof(DRIVER_OBJECT) == 0x150, "DRIVER_OBJECT size");

/*
 * DEVICE_OBJECT: only the documented prefix this driver reads or writes
 * (Flags, DeviceExtension). The driver never allocates or copies one, so the
 * truncated declaration is never used for sizeof.
 */
typedef struct _DEVICE_OBJECT {
	CSHORT Type;
	USHORT Size;
	LONG ReferenceCount;
	struct _DRIVER_OBJECT *DriverObject;
	struct _DEVICE_OBJECT *NextDevice;
	struct _DEVICE_OBJECT *AttachedDevice;
	PIRP CurrentIrp;
	PVOID Timer;
	ULONG Flags;
	ULONG Characteristics;
	PVOID Vpb;
	PVOID DeviceExtension;
	ULONG DeviceType;
	CCHAR StackSize;
} DEVICE_OBJECT_PREFIX, DEVICE_OBJECT, *PDEVICE_OBJECT;
_Static_assert(offsetof(DEVICE_OBJECT, Flags) == 0x30, "DEVICE_OBJECT.Flags");
_Static_assert(offsetof(DEVICE_OBJECT, DeviceExtension) == 0x40, "DEVICE_OBJECT.DeviceExtension");
_Static_assert(offsetof(DEVICE_OBJECT, StackSize) == 0x4c, "DEVICE_OBJECT.StackSize");

/* IO_STACK_LOCATION: the Parameters members this driver uses. */
typedef struct _CM_RESOURCE_LIST CM_RESOURCE_LIST, *PCM_RESOURCE_LIST;

typedef struct _IO_STACK_LOCATION {
	UCHAR MajorFunction;
	UCHAR MinorFunction;
	UCHAR Flags;
	UCHAR Control;
	union {
		struct {
			ULONG OutputBufferLength;
			ULONG __attribute__((aligned(8))) InputBufferLength;
			ULONG __attribute__((aligned(8))) IoControlCode;
			PVOID Type3InputBuffer;
		} DeviceIoControl;
		struct {
			PCM_RESOURCE_LIST AllocatedResources;
			PCM_RESOURCE_LIST AllocatedResourcesTranslated;
		} StartDevice;
		struct {
			PVOID Argument1;
			PVOID Argument2;
			PVOID Argument3;
			PVOID Argument4;
		} Others;
	} Parameters;
	struct _DEVICE_OBJECT *DeviceObject;
	PFILE_OBJECT FileObject;
	IO_COMPLETION_ROUTINE *CompletionRoutine;
	PVOID Context;
} IO_STACK_LOCATION, *PIO_STACK_LOCATION;
_Static_assert(offsetof(IO_STACK_LOCATION, Parameters) == 0x08, "IO_STACK_LOCATION.Parameters");
_Static_assert(offsetof(IO_STACK_LOCATION, Parameters.DeviceIoControl.InputBufferLength) == 0x10, "DeviceIoControl.InputBufferLength");
_Static_assert(offsetof(IO_STACK_LOCATION, Parameters.DeviceIoControl.IoControlCode) == 0x18, "DeviceIoControl.IoControlCode");
_Static_assert(offsetof(IO_STACK_LOCATION, Parameters.DeviceIoControl.Type3InputBuffer) == 0x20, "DeviceIoControl.Type3InputBuffer");
_Static_assert(offsetof(IO_STACK_LOCATION, Parameters.StartDevice.AllocatedResourcesTranslated) == 0x10, "StartDevice");
_Static_assert(offsetof(IO_STACK_LOCATION, DeviceObject) == 0x28, "IO_STACK_LOCATION.DeviceObject");
_Static_assert(offsetof(IO_STACK_LOCATION, CompletionRoutine) == 0x38, "IO_STACK_LOCATION.CompletionRoutine");
_Static_assert(sizeof(IO_STACK_LOCATION) == 0x48, "IO_STACK_LOCATION size");

struct _IRP {
	CSHORT Type;
	USHORT Size;
	USHORT AllocationProcessorNumber;
	USHORT Reserved;
	PMDL MdlAddress;
	ULONG Flags;
	union {
		struct _IRP *MasterIrp;
		LONG IrpCount;
		PVOID SystemBuffer;
	} AssociatedIrp;
	LIST_ENTRY ThreadListEntry;
	IO_STATUS_BLOCK IoStatus;
	CCHAR RequestorMode;
	BOOLEAN PendingReturned;
	CHAR StackCount;
	CHAR CurrentLocation;
	BOOLEAN Cancel;
	KIRQL CancelIrql;
	CCHAR ApcEnvironment;
	UCHAR AllocationFlags;
	PIO_STATUS_BLOCK UserIosb;
	PVOID UserEvent;
	union {
		struct {
			PVOID UserApcRoutine;
			PVOID UserApcContext;
		} AsynchronousParameters;
		LARGE_INTEGER AllocationSize;
	} Overlay;
	DRIVER_CANCEL *volatile CancelRoutine;
	PVOID UserBuffer;
	union {
		struct {
			union {
				struct {
					LIST_ENTRY DeviceQueueEntry;
					ULONG SortKey;
					BOOLEAN Inserted;
				} DeviceQueueEntry;
				PVOID DriverContext[4];
			};
			PETHREAD Thread;
			CHAR *AuxiliaryBuffer;
			struct {
				LIST_ENTRY ListEntry;
				union {
					PIO_STACK_LOCATION CurrentStackLocation;
					ULONG PacketType;
				};
			};
			PFILE_OBJECT OriginalFileObject;
		} Overlay;
		UCHAR Apc[0x58];
		PVOID CompletionKey;
	} Tail;
};
_Static_assert(offsetof(IRP, IoStatus) == 0x30, "IRP.IoStatus");
_Static_assert(offsetof(IRP, CurrentLocation) == 0x43, "IRP.CurrentLocation");
_Static_assert(offsetof(IRP, Cancel) == 0x44, "IRP.Cancel");
_Static_assert(offsetof(IRP, CancelRoutine) == 0x68, "IRP.CancelRoutine");
_Static_assert(offsetof(IRP, UserBuffer) == 0x70, "IRP.UserBuffer");
_Static_assert(offsetof(IRP, Tail.Overlay.DriverContext) == 0x78, "IRP.Tail.Overlay.DriverContext");
_Static_assert(offsetof(IRP, Tail.Overlay.ListEntry) == 0xa8, "IRP.Tail.Overlay.ListEntry");
_Static_assert(offsetof(IRP, Tail.Overlay.CurrentStackLocation) == 0xb8, "IRP.Tail.Overlay.CurrentStackLocation");
_Static_assert(sizeof(IRP) == 0xd0, "IRP size");

/* CM resource lists (pack(4) as documented). */
#define CmResourceTypeInterrupt 2
#define CmResourceTypeMemory 3
#define CmResourceTypeMemoryLarge 7
#define CM_RESOURCE_MEMORY_LARGE_40 0x0200
#define CM_RESOURCE_MEMORY_LARGE_48 0x0400
#define CM_RESOURCE_MEMORY_LARGE_64 0x0800

#pragma pack(push, 4)
typedef struct _CM_PARTIAL_RESOURCE_DESCRIPTOR {
	UCHAR Type;
	UCHAR ShareDisposition;
	USHORT Flags;
	union {
		struct {
			PHYSICAL_ADDRESS Start;
			ULONG Length;
		} Memory;
		struct {
			USHORT Level;
			USHORT Group;
			ULONG Vector;
			KAFFINITY Affinity;
		} Interrupt;
		struct {
			PHYSICAL_ADDRESS Start;
			ULONG Length40;
		} Memory40;
		struct {
			PHYSICAL_ADDRESS Start;
			ULONG Length48;
		} Memory48;
		struct {
			PHYSICAL_ADDRESS Start;
			ULONG Length64;
		} Memory64;
		struct {
			ULONG Data[3];
		} DeviceSpecificData;
		UCHAR Raw[16];
	} u;
} CM_PARTIAL_RESOURCE_DESCRIPTOR, *PCM_PARTIAL_RESOURCE_DESCRIPTOR;

typedef struct _CM_PARTIAL_RESOURCE_LIST {
	USHORT Version;
	USHORT Revision;
	ULONG Count;
	CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[1];
} CM_PARTIAL_RESOURCE_LIST;

typedef struct _CM_FULL_RESOURCE_DESCRIPTOR {
	LONG InterfaceType;
	ULONG BusNumber;
	CM_PARTIAL_RESOURCE_LIST PartialResourceList;
} CM_FULL_RESOURCE_DESCRIPTOR, *PCM_FULL_RESOURCE_DESCRIPTOR;

struct _CM_RESOURCE_LIST {
	ULONG Count;
	CM_FULL_RESOURCE_DESCRIPTOR List[1];
};
#pragma pack(pop)
_Static_assert(sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR) == 0x14, "CM_PARTIAL_RESOURCE_DESCRIPTOR size");
_Static_assert(offsetof(CM_PARTIAL_RESOURCE_DESCRIPTOR, u.Memory.Length) == 0x0c, "u.Memory.Length");
_Static_assert(offsetof(CM_PARTIAL_RESOURCE_DESCRIPTOR, u.Interrupt.Affinity) == 0x0c, "u.Interrupt.Affinity");
_Static_assert(offsetof(CM_FULL_RESOURCE_DESCRIPTOR, PartialResourceList.PartialDescriptors) == 0x10, "CM_FULL_RESOURCE_DESCRIPTOR");
_Static_assert(offsetof(CM_RESOURCE_LIST, List) == 0x04, "CM_RESOURCE_LIST.List");

/* IoConnectInterruptEx, line-based version (the system takes the PDO's interrupt resource). */
typedef BOOLEAN KSERVICE_ROUTINE(PKINTERRUPT Interrupt, PVOID ServiceContext);
typedef BOOLEAN KSYNCHRONIZE_ROUTINE(PVOID SynchronizeContext);
typedef VOID KDEFERRED_ROUTINE(PKDPC Dpc, PVOID DeferredContext, PVOID SystemArgument1, PVOID SystemArgument2);

#define CONNECT_LINE_BASED 0x2

typedef struct _IO_CONNECT_INTERRUPT_PARAMETERS {
	ULONG Version;
	union {
		struct {
			PDEVICE_OBJECT PhysicalDeviceObject;
			PKINTERRUPT *InterruptObject;
			KSERVICE_ROUTINE *ServiceRoutine;
			PVOID ServiceContext;
			PKSPIN_LOCK SpinLock;
			KIRQL SynchronizeIrql;
			BOOLEAN FloatingSave;
		} LineBased;
		ULONGLONG Reserve[12]; /* larger than every documented union member */
	};
} IO_CONNECT_INTERRUPT_PARAMETERS, *PIO_CONNECT_INTERRUPT_PARAMETERS;
_Static_assert(offsetof(IO_CONNECT_INTERRUPT_PARAMETERS, LineBased.PhysicalDeviceObject) == 0x08, "LineBased.PDO");
_Static_assert(offsetof(IO_CONNECT_INTERRUPT_PARAMETERS, LineBased.SynchronizeIrql) == 0x30, "LineBased.SynchronizeIrql");

typedef struct _IO_DISCONNECT_INTERRUPT_PARAMETERS {
	ULONG Version;
	union {
		PVOID Generic;
		PKINTERRUPT InterruptObject;
	} ConnectionContext;
} IO_DISCONNECT_INTERRUPT_PARAMETERS, *PIO_DISCONNECT_INTERRUPT_PARAMETERS;
_Static_assert(offsetof(IO_DISCONNECT_INTERRUPT_PARAMETERS, ConnectionContext) == 0x08, "IO_DISCONNECT_INTERRUPT_PARAMETERS");

/* Cancel-safe IRP queue. */
struct _IO_CSQ;
typedef VOID IO_CSQ_INSERT_IRP(struct _IO_CSQ *Csq, PIRP Irp);
typedef VOID IO_CSQ_REMOVE_IRP(struct _IO_CSQ *Csq, PIRP Irp);
typedef PIRP IO_CSQ_PEEK_NEXT_IRP(struct _IO_CSQ *Csq, PIRP Irp, PVOID PeekContext);
typedef VOID IO_CSQ_ACQUIRE_LOCK(struct _IO_CSQ *Csq, PKIRQL Irql);
typedef VOID IO_CSQ_RELEASE_LOCK(struct _IO_CSQ *Csq, KIRQL Irql);
typedef VOID IO_CSQ_COMPLETE_CANCELED_IRP(struct _IO_CSQ *Csq, PIRP Irp);
typedef struct _IO_CSQ {
	ULONG Type;
	IO_CSQ_INSERT_IRP *CsqInsertIrp;
	IO_CSQ_REMOVE_IRP *CsqRemoveIrp;
	IO_CSQ_PEEK_NEXT_IRP *CsqPeekNextIrp;
	IO_CSQ_ACQUIRE_LOCK *CsqAcquireLock;
	IO_CSQ_RELEASE_LOCK *CsqReleaseLock;
	IO_CSQ_COMPLETE_CANCELED_IRP *CsqCompleteCanceledIrp;
	PVOID ReservePointer;
} IO_CSQ, *PIO_CSQ;
_Static_assert(sizeof(IO_CSQ) == 0x40, "IO_CSQ size");

/* Registry. */
#define KEY_QUERY_VALUE 0x0001
#define KEY_SET_VALUE 0x0002
#define KEY_READ 0x20019
#define KEY_WRITE 0x20006
#define REG_DWORD 4
#define OBJ_CASE_INSENSITIVE 0x00000040L
#define OBJ_KERNEL_HANDLE 0x00000200L
#define PLUGPLAY_REGKEY_DEVICE 1
#define KeyValuePartialInformation 2

typedef struct _OBJECT_ATTRIBUTES {
	ULONG Length;
	HANDLE RootDirectory;
	PUNICODE_STRING ObjectName;
	ULONG Attributes;
	PVOID SecurityDescriptor;
	PVOID SecurityQualityOfService;
} OBJECT_ATTRIBUTES, *POBJECT_ATTRIBUTES;
_Static_assert(sizeof(OBJECT_ATTRIBUTES) == 0x30, "OBJECT_ATTRIBUTES size");

typedef struct _KEY_VALUE_PARTIAL_INFORMATION {
	ULONG TitleIndex;
	ULONG Type;
	ULONG DataLength;
	UCHAR Data[1];
} KEY_VALUE_PARTIAL_INFORMATION;
_Static_assert(offsetof(KEY_VALUE_PARTIAL_INFORMATION, Data) == 12, "KEY_VALUE_PARTIAL_INFORMATION");

/* Memory mapping. */
#define PAGE_READWRITE 0x04
#define PAGE_NOCACHE 0x200

/* Work items. */
typedef VOID IO_WORKITEM_ROUTINE(PDEVICE_OBJECT DeviceObject, PVOID Context);
#define DelayedWorkQueue 1

/* Imports from ntoskrnl.exe: every name is in def/ntoskrnl.def and was
 * checked against the ARM64 26100 ntoskrnl export table (docs/TOOLCHAIN.md). */
NTKERNELAPI ULONG __cdecl DbgPrintEx(ULONG ComponentId, ULONG Level, const char *Format, ...);
NTKERNELAPI NTSTATUS IofCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp);
NTKERNELAPI VOID IofCompleteRequest(PIRP Irp, CCHAR PriorityBoost);
NTKERNELAPI BOOLEAN IoForwardIrpSynchronously(PDEVICE_OBJECT DeviceObject, PIRP Irp);
NTKERNELAPI NTSTATUS PoCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp);
NTKERNELAPI VOID PoStartNextPowerIrp(PIRP Irp);
NTKERNELAPI PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS PhysicalAddress, SIZE_T NumberOfBytes, ULONG Protect);
NTKERNELAPI VOID MmUnmapIoSpace(PVOID BaseAddress, SIZE_T NumberOfBytes);
NTKERNELAPI NTSTATUS IoConnectInterruptEx(PIO_CONNECT_INTERRUPT_PARAMETERS Parameters);
NTKERNELAPI VOID IoDisconnectInterruptEx(PIO_DISCONNECT_INTERRUPT_PARAMETERS Parameters);
NTKERNELAPI BOOLEAN KeSynchronizeExecution(PKINTERRUPT Interrupt, KSYNCHRONIZE_ROUTINE *Routine, PVOID Context);
NTKERNELAPI VOID KeInitializeDpc(PRKDPC Dpc, KDEFERRED_ROUTINE *DeferredRoutine, PVOID DeferredContext);
NTKERNELAPI BOOLEAN KeInsertQueueDpc(PRKDPC Dpc, PVOID SystemArgument1, PVOID SystemArgument2);
NTKERNELAPI VOID KeFlushQueuedDpcs(VOID);
NTKERNELAPI VOID KeInitializeTimer(PKTIMER Timer);
NTKERNELAPI BOOLEAN KeSetTimerEx(PKTIMER Timer, LARGE_INTEGER DueTime, LONG Period, PKDPC Dpc);
NTKERNELAPI BOOLEAN KeCancelTimer(PKTIMER Timer);
NTKERNELAPI NTSTATUS KeDelayExecutionThread(CCHAR WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Interval);
NTKERNELAPI KIRQL KeAcquireSpinLockRaiseToDpc(PKSPIN_LOCK SpinLock);
NTKERNELAPI VOID KeReleaseSpinLock(PKSPIN_LOCK SpinLock, KIRQL NewIrql);
NTKERNELAPI VOID KeAcquireSpinLockAtDpcLevel(PKSPIN_LOCK SpinLock);
NTKERNELAPI VOID KeReleaseSpinLockFromDpcLevel(PKSPIN_LOCK SpinLock);
NTKERNELAPI NTSTATUS IoCsqInitialize(PIO_CSQ Csq, IO_CSQ_INSERT_IRP *InsertIrp, IO_CSQ_REMOVE_IRP *RemoveIrp,
				     IO_CSQ_PEEK_NEXT_IRP *PeekNextIrp, IO_CSQ_ACQUIRE_LOCK *AcquireLock,
				     IO_CSQ_RELEASE_LOCK *ReleaseLock,
				     IO_CSQ_COMPLETE_CANCELED_IRP *CompleteCanceledIrp);
NTKERNELAPI VOID IoCsqInsertIrp(PIO_CSQ Csq, PIRP Irp, PVOID Context);
NTKERNELAPI PIRP IoCsqRemoveNextIrp(PIO_CSQ Csq, PVOID PeekContext);
NTKERNELAPI PIO_WORKITEM IoAllocateWorkItem(PDEVICE_OBJECT DeviceObject);
NTKERNELAPI VOID IoQueueWorkItem(PIO_WORKITEM IoWorkItem, IO_WORKITEM_ROUTINE *WorkerRoutine, LONG QueueType,
				 PVOID Context);
NTKERNELAPI VOID IoFreeWorkItem(PIO_WORKITEM IoWorkItem);
NTKERNELAPI NTSTATUS IoOpenDeviceRegistryKey(PDEVICE_OBJECT DeviceObject, ULONG DevInstKeyType,
					     ACCESS_MASK DesiredAccess, PHANDLE DeviceRegKey);
NTKERNELAPI NTSTATUS ZwOpenKey(PHANDLE KeyHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes);
NTKERNELAPI NTSTATUS ZwQueryValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName, LONG KeyValueInformationClass,
				     PVOID KeyValueInformation, ULONG Length, PULONG ResultLength);
NTKERNELAPI NTSTATUS ZwSetValueKey(HANDLE KeyHandle, PUNICODE_STRING ValueName, ULONG TitleIndex, ULONG Type,
				   PVOID Data, ULONG DataSize);
NTKERNELAPI NTSTATUS ZwFlushKey(HANDLE KeyHandle);
NTKERNELAPI NTSTATUS ZwClose(HANDLE Handle);

/* Documented inline helpers (wdm.h macros), re-expressed. */
static inline PIO_STACK_LOCATION IoGetCurrentIrpStackLocation(PIRP Irp)
{
	return Irp->Tail.Overlay.CurrentStackLocation;
}

static inline VOID IoSkipCurrentIrpStackLocation(PIRP Irp)
{
	Irp->CurrentLocation++;
	Irp->Tail.Overlay.CurrentStackLocation++;
}

static inline VOID IoCompleteRequest(PIRP Irp, CCHAR Boost)
{
	IofCompleteRequest(Irp, Boost);
}

static inline NTSTATUS IoCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
	return IofCallDriver(DeviceObject, Irp);
}

static inline VOID InitializeListHead(PLIST_ENTRY h)
{
	h->Flink = h->Blink = h;
}

static inline BOOLEAN IsListEmpty(const LIST_ENTRY *h)
{
	return h->Flink == h;
}

static inline VOID InsertTailList(PLIST_ENTRY h, PLIST_ENTRY e)
{
	PLIST_ENTRY b = h->Blink;
	e->Flink = h;
	e->Blink = b;
	b->Flink = e;
	h->Blink = e;
}

static inline VOID RemoveEntryList(PLIST_ENTRY e)
{
	PLIST_ENTRY f = e->Flink, b = e->Blink;
	b->Flink = f;
	f->Blink = b;
}

static inline VOID InitializeObjectAttributes(POBJECT_ATTRIBUTES p, PUNICODE_STRING n, ULONG a, HANDLE r)
{
	p->Length = sizeof(*p);
	p->RootDirectory = r;
	p->Attributes = a;
	p->ObjectName = n;
	p->SecurityDescriptor = NULL;
	p->SecurityQualityOfService = NULL;
}

#endif /* M6_KM_H */
