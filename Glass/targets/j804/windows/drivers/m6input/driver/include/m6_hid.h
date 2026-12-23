/* SPDX-License-Identifier: MIT */
/*
 * m6_hid.h: the HID minidriver interface (hidport.h / hidclass.h subset).
 *
 * Written by hand from the public documentation of
 * HidRegisterMinidriver, HID_MINIDRIVER_REGISTRATION, HID_DEVICE_EXTENSION,
 * HID_DESCRIPTOR, HID_DEVICE_ATTRIBUTES, HID_XFER_PACKET and the
 * IOCTL_HID_* internal requests, plus the HID 1.11 specification. Not the
 * WDK's header; replaced by <hidport.h> under -DM6_USE_WDK.
 */
#ifndef M6_HID_H
#define M6_HID_H

#include "m6_km.h"

#define HID_REVISION 0x00000001

typedef struct _HID_MINIDRIVER_REGISTRATION {
	ULONG Revision;
	PDRIVER_OBJECT DriverObject;
	PUNICODE_STRING RegistryPath;
	ULONG DeviceExtensionSize;
	BOOLEAN DevicesArePolled;
	UCHAR Reserved[3];
} HID_MINIDRIVER_REGISTRATION, *PHID_MINIDRIVER_REGISTRATION;
_Static_assert(offsetof(HID_MINIDRIVER_REGISTRATION, DeviceExtensionSize) == 0x18, "HID_MINIDRIVER_REGISTRATION");
_Static_assert(sizeof(HID_MINIDRIVER_REGISTRATION) == 0x20, "HID_MINIDRIVER_REGISTRATION size");

typedef struct _HID_DEVICE_EXTENSION {
	PDEVICE_OBJECT PhysicalDeviceObject;
	PDEVICE_OBJECT NextDeviceObject;
	PVOID MiniDeviceExtension;
} HID_DEVICE_EXTENSION, *PHID_DEVICE_EXTENSION;
_Static_assert(sizeof(HID_DEVICE_EXTENSION) == 0x18, "HID_DEVICE_EXTENSION size");

#pragma pack(push, 1)
typedef struct _HID_DESCRIPTOR {
	UCHAR bLength;
	UCHAR bDescriptorType;
	USHORT bcdHID;
	UCHAR bCountry;
	UCHAR bNumDescriptors;
	struct {
		UCHAR bReportType;
		USHORT wReportLength;
	} DescriptorList[1];
} HID_DESCRIPTOR, *PHID_DESCRIPTOR;
#pragma pack(pop)
_Static_assert(sizeof(HID_DESCRIPTOR) == 9, "HID_DESCRIPTOR size");

typedef struct _HID_DEVICE_ATTRIBUTES {
	ULONG Size;
	USHORT VendorID;
	USHORT ProductID;
	USHORT VersionNumber;
	USHORT Reserved[11];
} HID_DEVICE_ATTRIBUTES, *PHID_DEVICE_ATTRIBUTES;
_Static_assert(sizeof(HID_DEVICE_ATTRIBUTES) == 0x20, "HID_DEVICE_ATTRIBUTES size");

typedef struct _HID_XFER_PACKET {
	PUCHAR reportBuffer;
	ULONG reportBufferLen;
	UCHAR reportId;
} HID_XFER_PACKET, *PHID_XFER_PACKET;
_Static_assert(sizeof(HID_XFER_PACKET) == 0x10, "HID_XFER_PACKET size");

#define HID_HID_DESCRIPTOR_TYPE 0x21
#define HID_REPORT_DESCRIPTOR_TYPE 0x22

#define HID_STRING_ID_IMANUFACTURER 14
#define HID_STRING_ID_IPRODUCT 15
#define HID_STRING_ID_ISERIALNUMBER 16

/* CTL_CODE(FILE_DEVICE_KEYBOARD = 0x0b, function, method, FILE_ANY_ACCESS) */
#define M6_HID_CTL(fn, method) ((0x0bUL << 16) | ((ULONG)(fn) << 2) | (method))
#define IOCTL_HID_GET_DEVICE_DESCRIPTOR M6_HID_CTL(0, 3)
#define IOCTL_HID_GET_REPORT_DESCRIPTOR M6_HID_CTL(1, 3)
#define IOCTL_HID_READ_REPORT M6_HID_CTL(2, 3)
#define IOCTL_HID_WRITE_REPORT M6_HID_CTL(3, 3)
#define IOCTL_HID_GET_STRING M6_HID_CTL(4, 3)
#define IOCTL_HID_ACTIVATE_DEVICE M6_HID_CTL(7, 3)
#define IOCTL_HID_DEACTIVATE_DEVICE M6_HID_CTL(8, 3)
#define IOCTL_HID_GET_DEVICE_ATTRIBUTES M6_HID_CTL(9, 3)
#define IOCTL_HID_SEND_IDLE_NOTIFICATION_REQUEST M6_HID_CTL(10, 3)
#define IOCTL_HID_SET_FEATURE M6_HID_CTL(100, 1)
#define IOCTL_HID_GET_FEATURE M6_HID_CTL(100, 2)
#define IOCTL_HID_SET_OUTPUT_REPORT M6_HID_CTL(101, 1)
#define IOCTL_HID_GET_INPUT_REPORT M6_HID_CTL(104, 2)
#define IOCTL_HID_GET_INDEXED_STRING M6_HID_CTL(120, 2)
_Static_assert(IOCTL_HID_GET_DEVICE_DESCRIPTOR == 0x000B0003UL, "IOCTL_HID_GET_DEVICE_DESCRIPTOR");
_Static_assert(IOCTL_HID_READ_REPORT == 0x000B000BUL, "IOCTL_HID_READ_REPORT");
_Static_assert(IOCTL_HID_GET_FEATURE == 0x000B0192UL, "IOCTL_HID_GET_FEATURE");

/* Exported by hidclass.sys (checked against the ARM64 26100 export table). */
__declspec(dllimport) NTSTATUS HidRegisterMinidriver(PHID_MINIDRIVER_REGISTRATION MinidriverRegistration);

#endif /* M6_HID_H */
