/* SPDX-License-Identifier: MIT */
#ifndef ASI_APPLE_DISPLAY_LIBRARY_H
#define ASI_APPLE_DISPLAY_LIBRARY_H

/*
 * Reusable display half of AppleDisplay.
 *
 * The standalone AppleDisplay.sys KMDOD and the full AppleAgxWddm miniport
 * must not grow independent copies of the J414s panel/DCP/VidPN state
 * machine.  AppleDisplay.c remains the one implementation; when it is built
 * with APPLE_DISPLAY_EMBEDDED_LIBRARY it omits DriverEntry and exports this
 * narrow wrapper surface.  The caller owns APPLE_DISPLAY_DEVICE storage and
 * passes that storage -- never the enclosing adapter -- to every callback.
 */

#include "AppleDisplay.h"
#include "AppleDisplayCursorCore.h"
#include "AppleDisplayDirectCore.h"

NTSTATUS AppleDisplayLibraryInitializeEmbedded(
    _Out_ PAPPLE_DISPLAY_DEVICE Device,
    _In_ SIZE_T DeviceSize,
    _In_ SIZE_T StartedOffset,
    _In_ SIZE_T InventoryReadyOffset,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject);
NTSTATUS AppleDisplayLibraryRemoveEmbedded(
    _Inout_ PAPPLE_DISPLAY_DEVICE Device);
NTSTATUS AppleDisplayLibrarySetResourceInventory(
    _Inout_ PAPPLE_DISPLAY_DEVICE Device,
    _In_ const struct asi_disp_dcp_resource_inventory *Inventory);
/* Exclusive, normalized J813 resource owner; no duplicate DXGK query. */
NTSTATUS AppleDisplayLibrarySetDirectResourceInventory(
    PAPPLE_DISPLAY_DEVICE Device, const struct asi_direct_range *Memory, SIZE_T Count);

/* Phase-one stop: blocks Map/Present and obtains the panel-off + RTKit
 * retirement barrier without releasing paired DART mappings.  The owner then
 * UnmapScanout's every handle and calls AppleDisplayLibraryStopDevice. */
NTSTATUS AppleDisplayLibraryBeginScanoutQuiesce(
    _Inout_ PAPPLE_DISPLAY_DEVICE Device);

/* Software only: cancel the child-connect timer and run down its DPC (the
 * only caller of DxgkCbIndicateChildStatus). No DCP or panel access. PASSIVE. */
VOID AppleDisplayLibraryQuiesceChildConnect(
    _Inout_ PAPPLE_DISPLAY_DEVICE Device);

DXGKDDI_START_DEVICE AppleDisplayLibraryStartDevice;
DXGKDDI_STOP_DEVICE AppleDisplayLibraryStopDevice;
DXGKDDI_INTERRUPT_ROUTINE AppleDisplayLibraryInterruptRoutine;
DXGKDDI_DPC_ROUTINE AppleDisplayLibraryDpcRoutine;
DXGKDDI_QUERY_CHILD_RELATIONS AppleDisplayLibraryQueryChildRelations;
DXGKDDI_QUERY_CHILD_STATUS AppleDisplayLibraryQueryChildStatus;
DXGKDDI_QUERY_DEVICE_DESCRIPTOR AppleDisplayLibraryQueryDeviceDescriptor;
DXGKDDI_SET_POWER_STATE AppleDisplayLibrarySetPowerState;
DXGKDDI_NOTIFY_ACPI_EVENT AppleDisplayLibraryNotifyAcpiEvent;
DXGKDDI_RESET_DEVICE AppleDisplayLibraryResetDevice;
DXGKDDI_QUERY_INTERFACE AppleDisplayLibraryQueryInterface;
DXGKDDI_SETPOINTERPOSITION AppleDisplayLibrarySetPointerPosition;
DXGKDDI_SETPOINTERSHAPE AppleDisplayLibrarySetPointerShape;
DXGKDDI_ISSUPPORTEDVIDPN AppleDisplayLibraryIsSupportedVidPn;
DXGKDDI_RECOMMENDFUNCTIONALVIDPN AppleDisplayLibraryRecommendFunctionalVidPn;
DXGKDDI_ENUMVIDPNCOFUNCMODALITY AppleDisplayLibraryEnumVidPnCofuncModality;
DXGKDDI_SETVIDPNSOURCEVISIBILITY
    AppleDisplayLibrarySetVidPnSourceVisibility;
DXGKDDI_COMMITVIDPN AppleDisplayLibraryCommitVidPn;
DXGKDDI_UPDATEACTIVEVIDPNPRESENTPATH
    AppleDisplayLibraryUpdateActiveVidPnPresentPath;
DXGKDDI_RECOMMENDMONITORMODES AppleDisplayLibraryRecommendMonitorModes;
DXGKDDI_QUERYVIDPNHWCAPABILITY AppleDisplayLibraryQueryVidPnHWCapability;
DXGKDDI_STOP_DEVICE_AND_RELEASE_POST_DISPLAY_OWNERSHIP
    AppleDisplayLibraryStopDeviceAndReleasePostDisplayOwnership;
DXGKDDI_SYSTEM_DISPLAY_ENABLE AppleDisplayLibrarySystemDisplayEnable;
DXGKDDI_SYSTEM_DISPLAY_WRITE AppleDisplayLibrarySystemDisplayWrite;

/* The EXACT rational this display publishes as its VidPN target-mode VSyncFreq.
 * DxgkDdiDescribeAllocation must report the same value: D3DKMTSetDisplayMode
 * (reached only on the exclusive-fullscreen path) compares a primary's
 * description against the committed mode, and a rounded 60/1 does not equal the
 * published 2892500/48209. Exported so the two can never drift apart again. */
VOID AppleDisplayLibraryGetVSyncFrequency(
    const PVOID Context, UINT *Numerator, UINT *Denominator);
BOOLEAN AppleDisplayLibraryHardwareCursorReady(_In_ const PVOID Context);
BOOLEAN AppleDisplayLibraryIsPanelPowered(_In_ const PVOID Context);
BOOLEAN AppleDisplayLibraryIsCommitted(_In_ const PVOID Context);
VOID AppleDisplayLibraryBlankForTopologyRelease(_In_ const PVOID Context);
VOID AppleDisplayLibraryGetActiveSourceMode(
    _In_ const VOID *Context, _Out_ UINT *Width, _Out_ UINT *Height);
BOOLEAN AppleDisplayLibraryScaledModesEnabled(
    _In_ const PAPPLE_DISPLAY_DEVICE Device);
NTSTATUS AppleDisplayLibraryReconfigureScanout(
    _Inout_ PAPPLE_DISPLAY_DEVICE Device,
    _In_ APPLE_DISPLAY_SCANOUT_HANDLE Handle,
    _In_ uint32_t Width, _In_ uint32_t Height, _In_ uint32_t Stride);

#if APPLE_DISPLAY_HAS_EXT_TARGET
typedef VOID (*PAPPLE_DISPLAY_EXT_STATE_CALLBACK)(
    _In_opt_ PVOID Context,
    _In_ BOOLEAN Connected,
    _In_ BOOLEAN Committed);

VOID AppleDisplayLibraryRegisterExtStateCallback(
    _Inout_ PAPPLE_DISPLAY_DEVICE Device,
    _In_opt_ PAPPLE_DISPLAY_EXT_STATE_CALLBACK Callback,
    _In_opt_ PVOID Context);
BOOLEAN AppleDisplayLibraryGetExtInterface(
    _Inout_ PAPPLE_DISPLAY_DEVICE Device,
    _Out_ PAPPLE_DISPEXT_KERNEL_INTERFACE_V1 OutIf);
VOID AppleDisplayLibraryGetExtActiveMode(
    _Inout_ PAPPLE_DISPLAY_DEVICE Device,
    _Out_ UINT *Width,
    _Out_ UINT *Height,
    _Out_opt_ UINT *VsyncPeriod100ns,
    _Out_opt_ BOOLEAN *HdrSupported,
    _Out_opt_ BOOLEAN *Connected,
    _Out_opt_ BOOLEAN *Committed);
VOID AppleDisplayLibraryGetExtVSyncFrequency(
    _Inout_ PAPPLE_DISPLAY_DEVICE Device,
    _Out_ UINT *Numerator,
    _Out_ UINT *Denominator);
VOID AppleDisplayLibraryGetExtVrr(
    _In_ PAPPLE_DISPLAY_DEVICE Device,
    _Out_opt_ BOOLEAN *OutVrrSupported,
    _Out_opt_ uint32_t *OutMinHz,
    _Out_opt_ uint32_t *OutMaxHz);
NTSTATUS AppleDisplayLibraryExtSetBlank(
    _Inout_ PAPPLE_DISPLAY_DEVICE Device,
    _In_ BOOLEAN Blank);
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_2) && APPLE_DISPLAY_USE_WDDM22_TIMINGS
NTSTATUS AppleDisplayLibrarySetTimingsFromVidPn(
    _Inout_ PAPPLE_DISPLAY_DEVICE Device,
    _Inout_ DXGKARG_SETTIMINGSFROMVIDPN *Args);
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_2) && APPLE_DISPLAY_USE_WDDM22_HPD
NTSTATUS AppleDisplayLibraryDisplayDetectControl(
    _Inout_ PAPPLE_DISPLAY_DEVICE Device,
    _In_ const DXGKARG_DISPLAYDETECTCONTROL *Args);
NTSTATUS AppleDisplayLibraryQueryConnectionChange(
    _Inout_ PAPPLE_DISPLAY_DEVICE Device,
    _Inout_ DXGKARG_QUERYCONNECTIONCHANGE *Args);
#endif
#endif

#endif /* ASI_APPLE_DISPLAY_LIBRARY_H */
