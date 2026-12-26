/* SPDX-License-Identifier: MIT */
#ifndef ASI_APPLE_DISPLAY_EXT_KERNEL_INTERFACE_H
#define ASI_APPLE_DISPLAY_EXT_KERNEL_INTERFACE_H

/*
 * Direct in-kernel scanout and hotplug interface exposed by
 * \Device\AppleDisplayExt (AppleDisplayExt.sys) to AppleDisplay /
 * AppleAgxWddm via KMDF EvtIoInternalDeviceControl.
 *
 * Allows AppleAgxWddm to drive external DisplayPort (dcpext) natively as
 * VidPN Source 1 / Child 1 with zero-copy 16-KiB physical-page DART mapping
 * and EP 0x37 IOMFB D589 hardware VSync page-flipping.
 */

#include <stdint.h>
#include "AppleDisplayExtIoctl.h"

#ifdef _KERNEL_MODE
#include <ntddk.h>

#define IOCTL_APPLE_DISPEXT_GET_KERNEL_INTERFACE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x820, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define APPLE_DISPEXT_KERNEL_INTERFACE_VERSION_1 1u

#define APPLE_DISPEXT_FMT_BGRA8888    1u
#define APPLE_DISPEXT_FMT_X2R10G10B10 2u

#define APPLE_DISPEXT_MAX_EDID_BYTES  512u

typedef struct _APPLE_DISPEXT_KERNEL_SNAPSHOT {
    BOOLEAN Connected;
    BOOLEAN IomfbActive;
    BOOLEAN HdrSupported;
    BOOLEAN HdrActive;
    uint32_t ModeGeneration;
    uint32_t EdidLength;
    uint8_t  Edid[APPLE_DISPEXT_MAX_EDID_BYTES];
    uint32_t ActiveWidth;
    uint32_t ActiveHeight;
    uint32_t ActiveFpsInt;
    uint32_t ActiveFpsFrac;
    uint32_t ActiveStride;
    uint32_t ModeCount;
    APPLE_DISPEXT_TIMING_MODE Modes[APPLE_DISPEXT_MAX_MODES];
    BOOLEAN  VrrSupported;
    uint32_t VrrMinHz;
    uint32_t VrrMaxHz;
} APPLE_DISPEXT_KERNEL_SNAPSHOT, *PAPPLE_DISPEXT_KERNEL_SNAPSHOT;

/*
 * Invoked at PASSIVE_LEVEL outside AppleDisplayExt's Ctx->Lock whenever the
 * external display connects or disconnects (or is torn down).
 * RegisterClient(cb) guarantees that upon unregistering with cb == NULL, no
 * callback is running or will run afterward.
 */
typedef VOID (*PAPPLE_DISPEXT_HOTPLUG_CALLBACK)(
    _In_opt_ PVOID Context,
    _In_ BOOLEAN Connected);

typedef struct _APPLE_DISPEXT_KERNEL_INTERFACE_V1 {
    uint32_t Size;
    uint32_t Version;
    PVOID Context;
    VOID (*Reference)(_In_ PVOID Context);
    VOID (*Dereference)(_In_ PVOID Context);
    NTSTATUS (*RegisterClient)(
        _In_ PVOID Context,
        _In_opt_ PAPPLE_DISPEXT_HOTPLUG_CALLBACK Callback,
        _In_opt_ PVOID CallbackContext,
        _Out_opt_ BOOLEAN *OutConnected);
    NTSTATUS (*QuerySnapshot)(
        _In_ PVOID Context,
        _Out_ PAPPLE_DISPEXT_KERNEL_SNAPSHOT OutSnapshot);
    NTSTATUS (*SetMode)(
        _In_ PVOID Context,
        _In_ uint32_t Width,
        _In_ uint32_t Height,
        _In_ uint32_t FpsInt,
        _In_ uint16_t FpsFrac,
        _In_ BOOLEAN EnableHdr);
    NTSTATUS (*MapSurface)(
        _In_ PVOID Context,
        _In_reads_(PageCount) const uint64_t *PhysPages16K,
        _In_ uint32_t PageCount,
        _In_ uint32_t Width,
        _In_ uint32_t Height,
        _In_ uint32_t Stride,
        _In_ uint32_t Format,
        _Out_ PVOID *OutHandle,
        _Out_ uint64_t *OutIova);
    NTSTATUS (*PresentSurface)(
        _In_ PVOID Context,
        _In_ PVOID SurfaceHandle,
        _In_ uint32_t Width,
        _In_ uint32_t Height,
        _In_ uint32_t Stride,
        _In_ uint32_t Format,
        _In_ BOOLEAN HdrActive,
        _Out_opt_ uint64_t *OutFlipQpc,
        _Out_opt_ uint32_t *OutSwapId);
    NTSTATUS (*UnmapSurface)(
        _In_ PVOID Context,
        _In_ PVOID SurfaceHandle);
    NTSTATUS (*SetBlank)(
        _In_ PVOID Context,
        _In_ BOOLEAN Blank);
} APPLE_DISPEXT_KERNEL_INTERFACE_V1, *PAPPLE_DISPEXT_KERNEL_INTERFACE_V1;

#endif /* _KERNEL_MODE */
#endif /* ASI_APPLE_DISPLAY_EXT_KERNEL_INTERFACE_H */
