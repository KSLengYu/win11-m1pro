/* SPDX-License-Identifier: MIT */
/*
 * AppleDpAudio.c -- KMDF + ACX driver entry point and control IOCTLs.
 */
#include "AppleDpAudio.h"

static VOID DpaEvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode)
{
    WDFDEVICE Device = WdfIoQueueGetDevice(Queue);
    PDPA_DEVICE_CONTEXT Ctx = DpaGetContext(Device);
    NTSTATUS St = STATUS_SUCCESS;
    size_t Bytes = 0u;

    switch (IoControlCode) {
    case IOCTL_APPLE_DPAUDIO_GET_STATUS: {
        APPLE_DPAUDIO_STATUS *Out = NULL;
        if (OutputBufferLength < sizeof(APPLE_DPAUDIO_STATUS)) {
            St = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        St = WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_DPAUDIO_STATUS), (PVOID *)&Out, NULL);
        if (!NT_SUCCESS(St)) break;
        DpaSioFillStatus(Ctx, Out);
        Bytes = sizeof(APPLE_DPAUDIO_STATUS);
        break;
    }

    case IOCTL_APPLE_DPAUDIO_TONE_TEST: {
        APPLE_DPAUDIO_TONE_REQ *Req = NULL;
        APPLE_DPAUDIO_TONE_RESP *Resp = NULL;
        if (InputBufferLength < sizeof(APPLE_DPAUDIO_TONE_REQ) ||
            OutputBufferLength < sizeof(APPLE_DPAUDIO_TONE_RESP)) {
            St = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        St = WdfRequestRetrieveInputBuffer(Request, sizeof(APPLE_DPAUDIO_TONE_REQ), (PVOID *)&Req, NULL);
        if (!NT_SUCCESS(St)) break;
        St = WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_DPAUDIO_TONE_RESP), (PVOID *)&Resp, NULL);
        if (!NT_SUCCESS(St)) break;
        St = DpaSioRunToneTest(Ctx, Req, Resp);
        Bytes = sizeof(APPLE_DPAUDIO_TONE_RESP);
        break;
    }

    default:
        St = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }
    WdfRequestCompleteWithInformation(Request, St, Bytes);
}

static NTSTATUS DpaEvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated)
{
    PDPA_DEVICE_CONTEXT Ctx = DpaGetContext(Device);
    NTSTATUS St;
    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    St = DpaSioBringUp(Ctx);
    if (!NT_SUCCESS(St)) {
        /* Keep device started in diagnostic mode so dpaudio_ctl.exe status can read telemetry. */
        return STATUS_SUCCESS;
    }
    (VOID)DpaAcxCreateCircuit(Ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS DpaEvtReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated)
{
    PDPA_DEVICE_CONTEXT Ctx = DpaGetContext(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    DpaSioTearDown(Ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS DpaEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS Pnp;
    WDF_OBJECT_ATTRIBUTES Attr;
    WDF_IO_QUEUE_CONFIG Qcfg;
    WDFDEVICE Device = NULL;
    WDFQUEUE Queue = NULL;
    PDPA_DEVICE_CONTEXT Ctx;
    DECLARE_CONST_UNICODE_STRING(NtName, APPLE_DPAUDIO_NT_DEVICE_NAME);
    DECLARE_CONST_UNICODE_STRING(DosName, APPLE_DPAUDIO_DOS_DEVICE_NAME);
    NTSTATUS St;

    UNREFERENCED_PARAMETER(Driver);

    St = DpaAcxPrepareDeviceInit(DeviceInit);
    if (!NT_SUCCESS(St)) return St;

    St = WdfDeviceInitAssignName(DeviceInit, &NtName);
    if (!NT_SUCCESS(St)) return St;

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&Pnp);
    Pnp.EvtDevicePrepareHardware = DpaEvtPrepareHardware;
    Pnp.EvtDeviceReleaseHardware = DpaEvtReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &Pnp);
    WdfDeviceInitSetIoType(DeviceInit, WdfDeviceIoBuffered);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attr, DPA_DEVICE_CONTEXT);
    St = WdfDeviceCreate(&DeviceInit, &Attr, &Device);
    if (!NT_SUCCESS(St)) return St;

    Ctx = DpaGetContext(Device);
    RtlZeroMemory(Ctx, sizeof(*Ctx));
    Ctx->Device = Device;
    Ctx->VolumeHalfDb[0] = 0;
    Ctx->VolumeHalfDb[1] = 0;
    Ctx->Muted = FALSE;

    WDF_OBJECT_ATTRIBUTES_INIT(&Attr);
    Attr.ParentObject = Device;
    St = WdfSpinLockCreate(&Attr, &Ctx->StreamLock);
    if (!NT_SUCCESS(St)) return St;

    KeInitializeMutex(&Ctx->SioMutex, 0u);
    KeInitializeEvent(&Ctx->StopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&Ctx->WakeEvent, SynchronizationEvent, FALSE);

    St = DpaAcxInitializeDevice(Ctx);
    if (!NT_SUCCESS(St)) return St;

    St = WdfDeviceCreateSymbolicLink(Device, &DosName);
    if (!NT_SUCCESS(St)) return St;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&Qcfg, WdfIoQueueDispatchSequential);
    Qcfg.EvtIoDeviceControl = DpaEvtIoDeviceControl;
    St = WdfIoQueueCreate(Device, &Qcfg, WDF_NO_OBJECT_ATTRIBUTES, &Queue);
    return St;
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG Cfg;
    ACX_DRIVER_CONFIG AcxCfg;
    WDFDRIVER Driver = NULL;
    NTSTATUS St;

    WDF_DRIVER_CONFIG_INIT(&Cfg, DpaEvtDeviceAdd);
    St = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &Cfg, &Driver);
    if (!NT_SUCCESS(St)) return St;

    ACX_DRIVER_CONFIG_INIT(&AcxCfg);
    return AcxDriverInitialize(Driver, &AcxCfg);
}
