/* SPDX-License-Identifier: MIT */
/*
 * AppleNvram.c - Phase 3B Apple SPI1 NOR NVRAM KMDF 1.33 driver.
 *
 * - Binds to ROOT\AURORA_NVRAM (zero Mu/ACPI/Stage-2 changes, zero reboot).
 * - Discovers /arm-io/spi1 MMIO, PMGR power states, and /arm-io/spi1/spinor/anvram
 *   from live Aura EL2 ADT (0x5300000000 on 40/42/48-bit PA SoCs).
 * - Enables shared PMGR domains only if currently off; NEVER powers them down.
 * - Exposes SYSTEM/Administrators-only IOCTLs on \\.\AppleNvram:
 *     IOCTL_APPLE_NVRAM_GET_INFO
 *     IOCTL_APPLE_NVRAM_READ
 *     IOCTL_APPLE_NVRAM_WRITE_BANK (strict inactive-bank only + readback verify)
 */

#include <ntddk.h>
#include <wdmsec.h>
#include <wdf.h>
#include <initguid.h>

#include "../../common/adt/AppleAdtCore.h"
#include "AppleNvramIoctl.h"
#include "AppleNvramAdtCore.h"
#include "AppleNvramSpiNor.h"
#include "AppleNvramFormat.h"

#define APPLE_NVRAM_POOL_TAG     'rVNp'

#define APPLE_NVRAM_REF_CLK_HZ   200000000u
#define APPLE_NVRAM_MAX_BUS_HZ   10000000u
#define APPLE_NVRAM_PMGR_TO_US   100000ULL

/* System device class GUID {4D36E97D-E325-11CE-BFC1-08002BE10318} */
static const GUID g_AppleNvramSystemClassGuid = {
    0x4D36E97Du, 0xE325u, 0x11CEu,
    { 0xBFu, 0xC1u, 0x08u, 0x00u, 0x2Bu, 0xE1u, 0x03u, 0x18u }
};

typedef struct _APPLE_NVRAM_DEVICE_CONTEXT {
    WDFDEVICE Device;
    WDFWAITLOCK Lock;
    volatile LONG Stopping;

    APPLE_NVRAM_ADT_TOPOLOGY Topo;
    PUCHAR SpiRegs;
    ULONG SpiMappedSize;
    PUCHAR Gpio0Regs;
    BOOLEAN UseGpioCs;
    ULONG GpioCsPin;

    LARGE_INTEGER QpcFreq;
    APPLE_NVRAM_SPI_IO SpiIo;

    uint8_t TxScratch[APPLE_NVRAM_NOR_SCRATCH_SIZE];
    uint8_t RxScratch[APPLE_NVRAM_NOR_SCRATCH_SIZE];

    APPLE_NVRAM_INFO Info;
} APPLE_NVRAM_DEVICE_CONTEXT, *PAPPLE_NVRAM_DEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(APPLE_NVRAM_DEVICE_CONTEXT, AppleNvramGetContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD AppleNvramEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE AppleNvramEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE AppleNvramEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY AppleNvramEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT AppleNvramEvtD0Exit;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL AppleNvramEvtIoDeviceControl;

/* -------------------------------------------------------------------------- */
/* SPI MMIO & timing callbacks                                                */
/* -------------------------------------------------------------------------- */

static uint32_t
AppleNvramMmioRead32(void *Context, uint32_t Offset)
{
    PAPPLE_NVRAM_DEVICE_CONTEXT ctx = (PAPPLE_NVRAM_DEVICE_CONTEXT)Context;
    return READ_REGISTER_ULONG((PULONG)(ctx->SpiRegs + Offset));
}

static void
AppleNvramMmioWrite32(void *Context, uint32_t Offset, uint32_t Value)
{
    PAPPLE_NVRAM_DEVICE_CONTEXT ctx = (PAPPLE_NVRAM_DEVICE_CONTEXT)Context;
    WRITE_REGISTER_ULONG((PULONG)(ctx->SpiRegs + Offset), Value);
}

static uint64_t
AppleNvramGetTimeUs(void *Context)
{
    PAPPLE_NVRAM_DEVICE_CONTEXT ctx = (PAPPLE_NVRAM_DEVICE_CONTEXT)Context;
    LARGE_INTEGER freq;
    LARGE_INTEGER now = KeQueryPerformanceCounter(&freq);
    uint64_t f = (ctx->QpcFreq.QuadPart > 0) ? (uint64_t)ctx->QpcFreq.QuadPart : (uint64_t)freq.QuadPart;
    if (f == 0ULL)
        return 0ULL;
    /* Avoid overflow: split integer + fractional seconds. */
    uint64_t c = (uint64_t)now.QuadPart;
    uint64_t sec = c / f;
    uint64_t rem = c % f;
    return (sec * 1000000ULL) + ((rem * 1000000ULL) / f);
}

static void
AppleNvramStallUs(void *Context, uint32_t Microseconds)
{
    UNREFERENCED_PARAMETER(Context);
    if (Microseconds == 0u)
        return;
    if (Microseconds >= 1000u && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        LARGE_INTEGER interval;
        interval.QuadPart = -(LONGLONG)Microseconds * 10LL;
        (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
        return;
    }
    KeStallExecutionProcessor(Microseconds);
}

static void
AppleNvramGpioSetCs(void *Context, int Active)
{
    PAPPLE_NVRAM_DEVICE_CONTEXT ctx = (PAPPLE_NVRAM_DEVICE_CONTEXT)Context;
    if (!ctx->UseGpioCs || ctx->Gpio0Regs == NULL)
        return;
    /* Strictly touch only pin 33 data bit 0 (offset 33 * 4 = 0x84). */
    PULONG reg = (PULONG)(ctx->Gpio0Regs + ctx->GpioCsPin * 4u);
    uint32_t val = READ_REGISTER_ULONG(reg);
    if (Active)
        val &= ~1u;
    else
        val |= 1u;
    WRITE_REGISTER_ULONG(reg, val);
}

/* -------------------------------------------------------------------------- */
/* PMGR power-state helper (enable-only, NEVER powers down shared domains)    */
/* -------------------------------------------------------------------------- */

static NTSTATUS
AppleNvramEnablePmgrDomains(PAPPLE_NVRAM_DEVICE_CONTEXT Ctx)
{
    uint32_t count = Ctx->Topo.PmgrPowerCount;
    Ctx->Info.PmgrCount = (count > APPLE_NVRAM_MAX_PMGR_SLOTS) ? APPLE_NVRAM_MAX_PMGR_SLOTS : count;

    for (uint32_t i = 0u; i < count; ++i) {
        uint64_t addr = Ctx->Topo.PmgrPowerAddrs[i];
        uint64_t pagePa = addr & ~0xfffULL;
        uint32_t off = (uint32_t)(addr & 0xfffu);
        PHYSICAL_ADDRESS pa;
        PUCHAR page;
        uint32_t before, after;

        pa.QuadPart = (LONGLONG)pagePa;
        page = (PUCHAR)MmMapIoSpace(pa, 0x1000u, MmNonCached);
        if (page == NULL)
            return STATUS_INSUFFICIENT_RESOURCES;

        before = READ_REGISTER_ULONG((PULONG)(page + off));
        if (i < APPLE_NVRAM_MAX_PMGR_SLOTS)
            Ctx->Info.PmgrStatesBefore[i] = before;

        after = before;
        if ((before & 0xf0u) != 0xf0u) {
            uint32_t target = (before & ~((1u << 28) | (1u << 9) | (1u << 8) | 0xfu)) | 0xfu;
            uint64_t startUs = AppleNvramGetTimeUs(Ctx);
            WRITE_REGISTER_ULONG((PULONG)(page + off), target);
            for (;;) {
                after = READ_REGISTER_ULONG((PULONG)(page + off));
                if ((after & 0xf0u) == 0xf0u)
                    break;
                if ((AppleNvramGetTimeUs(Ctx) - startUs) >= APPLE_NVRAM_PMGR_TO_US) {
                    if (i < APPLE_NVRAM_MAX_PMGR_SLOTS)
                        Ctx->Info.PmgrStatesAfter[i] = after;
                    MmUnmapIoSpace(page, 0x1000u);
                    return STATUS_IO_TIMEOUT;
                }
                KeStallExecutionProcessor(1u);
            }
        }

        if (i < APPLE_NVRAM_MAX_PMGR_SLOTS)
            Ctx->Info.PmgrStatesAfter[i] = after;
        MmUnmapIoSpace(page, 0x1000u);
    }

    return STATUS_SUCCESS;
}

static NTSTATUS
AppleNvramDiscoverFromAdt(PAPPLE_NVRAM_DEVICE_CONTEXT Ctx)
{
    uint64_t adtPa;
    PHYSICAL_ADDRESS pa;
    PVOID probeVa;
    uint32_t chipId;
    uint32_t mapBytes;
    PVOID fullVa;
    int ok;

#if defined(_M_ARM64)
    adtPa = AppleAdtAuraEl2PaFromMmfr0((uint64_t)_ReadStatusReg(ARM64_SYSREG(3, 0, 0, 7, 0)));
#else
    adtPa = APPLE_ADT_AURA_EL2_PA_42BIT;
#endif

    pa.QuadPart = (LONGLONG)adtPa;
    probeVa = MmMapIoSpaceEx(pa, APPLE_ADT_PROBE_BYTES, PAGE_READONLY);
    if (probeVa == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    chipId = AppleAdtDetectChipId((const uint8_t *)probeVa, APPLE_ADT_PROBE_BYTES);
    MmUnmapIoSpace(probeVa, APPLE_ADT_PROBE_BYTES);

    mapBytes = AppleAdtMapBytesForChip(chipId);
    fullVa = MmMapIoSpaceEx(pa, mapBytes, PAGE_READONLY);
    if (fullVa == NULL) {
        mapBytes = APPLE_ADT_MAP_BYTES_DEFAULT;
        fullVa = MmMapIoSpaceEx(pa, mapBytes, PAGE_READONLY);
    }
    if (fullVa == NULL)
        return STATUS_INSUFFICIENT_RESOURCES;

    ok = AppleNvramAdtQuery((const uint8_t *)fullVa, mapBytes, &Ctx->Topo);
    MmUnmapIoSpace(fullVa, mapBytes);

    if (!ok) {
        Ctx->Info.ChipId = chipId;
        return STATUS_NOT_FOUND;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
AppleNvramMapStatus(APPLE_NVRAM_SPI_STATUS St)
{
    switch (St) {
    case AppleNvramSpiOk:              return STATUS_SUCCESS;
    case AppleNvramSpiInvalidArg:      return STATUS_INVALID_PARAMETER;
    case AppleNvramSpiClockOutOfRange: return STATUS_INVALID_PARAMETER;
    case AppleNvramSpiTimeout:         return STATUS_IO_TIMEOUT;
    case AppleNvramSpiFifoError:       return STATUS_IO_DEVICE_ERROR;
    case AppleNvramSpiIncomplete:      return STATUS_DATA_ERROR;
    case AppleNvramSpiBadJedecId:       return STATUS_NO_SUCH_DEVICE;
    case AppleNvramSpiOutOfBounds:      return STATUS_ACCESS_VIOLATION;
    case AppleNvramSpiWriteEnableFailed:return STATUS_MEDIA_WRITE_PROTECTED;
    case AppleNvramSpiVerifyMismatch:   return STATUS_DATA_ERROR;
    default:                            return STATUS_UNSUCCESSFUL;
    }
}

/* -------------------------------------------------------------------------- */
/* KMDF Entry & Callbacks                                                     */
/* -------------------------------------------------------------------------- */

NTSTATUS
DriverEntry(
    PDRIVER_OBJECT DriverObject,
    PUNICODE_STRING RegistryPath
    )
{
    WDF_DRIVER_CONFIG config;

    ExInitializeDriverRuntime(DrvRtPoolNxOptIn);
    WDF_DRIVER_CONFIG_INIT(&config, AppleNvramEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES,
                           &config, WDF_NO_HANDLE);
}

NTSTATUS
AppleNvramEvtDeviceAdd(
    WDFDRIVER Driver,
    PWDFDEVICE_INIT DeviceInit
    )
{
    WDF_OBJECT_ATTRIBUTES deviceAttr;
    WDF_OBJECT_ATTRIBUTES lockAttr;
    WDF_OBJECT_ATTRIBUTES queueAttr;
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_IO_QUEUE_CONFIG queueCfg;
    PAPPLE_NVRAM_DEVICE_CONTEXT ctx;
    WDFDEVICE device;
    NTSTATUS status;
    DECLARE_CONST_UNICODE_STRING(devName, APPLE_NVRAM_NT_DEVICE_NAME);
    DECLARE_CONST_UNICODE_STRING(dosName, APPLE_NVRAM_DOS_DEVICE_NAME);

    UNREFERENCED_PARAMETER(Driver);

    /* Device name + class + FILE_DEVICE_SECURE_OPEN MUST precede SDDL assignment. */
    status = WdfDeviceInitAssignName(DeviceInit, &devName);
    if (!NT_SUCCESS(status))
        return status;
    WdfDeviceInitSetDeviceClass(DeviceInit, &g_AppleNvramSystemClassGuid);
    WdfDeviceInitSetCharacteristics(DeviceInit, FILE_DEVICE_SECURE_OPEN, TRUE);
    status = WdfDeviceInitAssignSDDLString(DeviceInit, &SDDL_DEVOBJ_SYS_ALL_ADM_ALL);
    if (!NT_SUCCESS(status))
        return status;

    WdfDeviceInitSetIoType(DeviceInit, WdfDeviceIoBuffered);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = AppleNvramEvtPrepareHardware;
    pnp.EvtDeviceReleaseHardware = AppleNvramEvtReleaseHardware;
    pnp.EvtDeviceD0Entry = AppleNvramEvtD0Entry;
    pnp.EvtDeviceD0Exit = AppleNvramEvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&deviceAttr, APPLE_NVRAM_DEVICE_CONTEXT);
    deviceAttr.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfDeviceCreate(&DeviceInit, &deviceAttr, &device);
    if (!NT_SUCCESS(status))
        return status;

    ctx = AppleNvramGetContext(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    ctx->Stopping = 1;
    (void)KeQueryPerformanceCounter(&ctx->QpcFreq);

    ctx->Info.StructSize = sizeof(APPLE_NVRAM_INFO);
    ctx->Info.Version = APPLE_NVRAM_INFO_VERSION;
    ctx->Info.ReadOnly = 0u;

    WDF_OBJECT_ATTRIBUTES_INIT(&lockAttr);
    lockAttr.ParentObject = device;
    status = WdfWaitLockCreate(&lockAttr, &ctx->Lock);
    if (!NT_SUCCESS(status))
        return status;

    status = WdfDeviceCreateSymbolicLink(device, &dosName);
    if (!NT_SUCCESS(status))
        return status;

    status = WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_APPLE_NVRAM, NULL);
    if (!NT_SUCCESS(status))
        return status;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueCfg, WdfIoQueueDispatchSequential);
    queueCfg.PowerManaged = WdfFalse;
    queueCfg.EvtIoDeviceControl = AppleNvramEvtIoDeviceControl;

    WDF_OBJECT_ATTRIBUTES_INIT(&queueAttr);
    queueAttr.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfIoQueueCreate(device, &queueCfg, &queueAttr, WDF_NO_HANDLE);
    return status;
}

NTSTATUS
AppleNvramEvtPrepareHardware(
    WDFDEVICE Device,
    WDFCMRESLIST ResourcesRaw,
    WDFCMRESLIST ResourcesTranslated
    )
{
    PAPPLE_NVRAM_DEVICE_CONTEXT ctx = AppleNvramGetContext(Device);
    PHYSICAL_ADDRESS pa;
    NTSTATUS st;
    APPLE_NVRAM_SPI_STATUS spiSt;
    APPLE_NVRAM_SPI_PREINIT_REGS preInit;
    uint32_t shiftAfter = 0u, clkDiv = 0u;
    uint8_t jedec[3] = { 0u, 0u, 0u };
    uint32_t cap = 0u;
    uint8_t sr1 = 0u;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    RtlZeroMemory(&preInit, sizeof(preInit));
    RtlZeroMemory(&ctx->Info, sizeof(ctx->Info));
    ctx->Info.StructSize = sizeof(APPLE_NVRAM_INFO);
    ctx->Info.Version = APPLE_NVRAM_INFO_VERSION;
    ctx->Info.ReadOnly = 0u;
    ctx->Info.Ready = 0u;

    /* Step 1: ADT discovery (strictly SPI1 + anvram >= 0x700000). */
    st = AppleNvramDiscoverFromAdt(ctx);
    if (!NT_SUCCESS(st)) {
        ctx->Info.FailStep = 1u;
        ctx->Info.NtStatus = (uint32_t)st;
        return STATUS_SUCCESS; /* Keep device alive so `aurora-bless info` reports diagnostics. */
    }

    ctx->Info.ChipId = ctx->Topo.ChipId;
    ctx->Info.SpiPa = ctx->Topo.SpiPa;
    ctx->Info.SpiSize = ctx->Topo.SpiSize;
    ctx->Info.Gpio0Pa = ctx->Topo.Gpio0Pa;
    ctx->Info.NvramOffset = ctx->Topo.NvramOffset;
    ctx->Info.NvramSize = ctx->Topo.NvramSize;
    ctx->Info.AnvramBankSize = ctx->Topo.AnvramBankSize;
    ctx->Info.AnvramBankCount = ctx->Topo.AnvramBankCount;

    /* Snapshot T6000 pinctrl_ap spi1_pins (10, 11, 32, 33); keep mapping if pin 33 is GPIO output CS#. */
    if (ctx->Topo.ChipId == 0x6000u && ctx->Topo.Gpio0Pa != 0ULL) {
        PHYSICAL_ADDRESS gpa;
        gpa.QuadPart = (LONGLONG)ctx->Topo.Gpio0Pa;
        ctx->Gpio0Regs = (PUCHAR)MmMapIoSpace(gpa, 0x1000u, MmNonCached);
        if (ctx->Gpio0Regs != NULL) {
            ctx->Info.Spi1PinRegs[0] = READ_REGISTER_ULONG((PULONG)(ctx->Gpio0Regs + 10u * 4u));
            ctx->Info.Spi1PinRegs[1] = READ_REGISTER_ULONG((PULONG)(ctx->Gpio0Regs + 11u * 4u));
            ctx->Info.Spi1PinRegs[2] = READ_REGISTER_ULONG((PULONG)(ctx->Gpio0Regs + 32u * 4u));
            ctx->Info.Spi1PinRegs[3] = READ_REGISTER_ULONG((PULONG)(ctx->Gpio0Regs + 33u * 4u));
            /* PERIPH[6:5]==0 (GPIO) && MODE[3:1]==1 (OUTPUT) -> 0x02 */
            if ((ctx->Info.Spi1PinRegs[3] & 0x6eu) == 0x02u) {
                ctx->UseGpioCs = TRUE;
                ctx->GpioCsPin = 33u;
                AppleNvramGpioSetCs(ctx, 0); /* ensure CS# HIGH idle */
            } else {
                MmUnmapIoSpace(ctx->Gpio0Regs, 0x1000u);
                ctx->Gpio0Regs = NULL;
            }
        }
    }

    /* Step 2: Enable PMGR domains if off (never disable them on exit). */
    st = AppleNvramEnablePmgrDomains(ctx);
    if (!NT_SUCCESS(st)) {
        ctx->Info.FailStep = 2u;
        ctx->Info.NtStatus = (uint32_t)st;
        return STATUS_SUCCESS;
    }

    /* Step 3: Map SPI1 MMIO registers. */
    pa.QuadPart = (LONGLONG)ctx->Topo.SpiPa;
    ctx->SpiMappedSize = (ULONG)ctx->Topo.SpiSize;
    ctx->SpiRegs = (PUCHAR)MmMapIoSpace(pa, (SIZE_T)ctx->SpiMappedSize, MmNonCached);
    if (ctx->SpiRegs == NULL) {
        ctx->Info.FailStep = 3u;
        ctx->Info.NtStatus = (uint32_t)STATUS_INSUFFICIENT_RESOURCES;
        return STATUS_SUCCESS;
    }

    ctx->SpiIo.Context = ctx;
    ctx->SpiIo.Read32 = AppleNvramMmioRead32;
    ctx->SpiIo.Write32 = AppleNvramMmioWrite32;
    ctx->SpiIo.GetTimeUs = AppleNvramGetTimeUs;
    ctx->SpiIo.StallUs = AppleNvramStallUs;
    ctx->SpiIo.SetExternalCs = ctx->UseGpioCs ? AppleNvramGpioSetCs : NULL;

    /* Step 4: Initialize SPI controller & capture pre-init registers. */
    spiSt = AppleNvramSpiInit(&ctx->SpiIo, APPLE_NVRAM_REF_CLK_HZ, APPLE_NVRAM_MAX_BUS_HZ,
                              &preInit, &shiftAfter, &clkDiv);
    ctx->Info.CfgBefore       = preInit.Cfg;
    ctx->Info.PinBefore       = preInit.Pin;
    ctx->Info.PinCfgBefore    = preInit.PinCfg;
    ctx->Info.ClkDivBefore    = preInit.ClkDiv;
    ctx->Info.ShiftCfgBefore  = preInit.ShiftCfg;
    ctx->Info.SckCfgBefore    = preInit.SckCfg;
    ctx->Info.SckPhasesBefore = preInit.SckPhases;
    ctx->Info.UnkPhaseBefore  = preInit.UnkPhase;
    ctx->Info.ShiftCfgAfter   = shiftAfter;
    ctx->Info.ClkDiv          = clkDiv;
    if (spiSt != AppleNvramSpiOk) {
        ctx->Info.FailStep = 4u;
        ctx->Info.NtStatus = (uint32_t)AppleNvramMapStatus(spiSt);
        return STATUS_SUCCESS;
    }

    /* Step 5: Probe JEDEC ID (0x9F) full-duplex; if bad ID, try read-only 0xAB DPD wake once. */
    spiSt = AppleNvramNorReadId(&ctx->SpiIo, jedec, &cap, ctx->Info.RawRdIdPreWake);
    if (spiSt == AppleNvramSpiBadJedecId) {
        if (AppleNvramNorWakeFromDpd(&ctx->SpiIo) == AppleNvramSpiOk) {
            spiSt = AppleNvramNorReadId(&ctx->SpiIo, jedec, &cap, ctx->Info.RawRdIdPostWake);
            if (spiSt == AppleNvramSpiOk)
                ctx->Info.WokeFromDpd = 1u;
        }
    }
    ctx->Info.JedecId[0] = jedec[0];
    ctx->Info.JedecId[1] = jedec[1];
    ctx->Info.JedecId[2] = jedec[2];
    ctx->Info.FlashCapacityBytes = cap;
    if (spiSt != AppleNvramSpiOk) {
        ctx->Info.FailStep = 5u;
        ctx->Info.NtStatus = (uint32_t)AppleNvramMapStatus(spiSt);
        return STATUS_SUCCESS;
    }

    /* Step 6: Read Status Register 1 (0x05). */
    spiSt = AppleNvramNorReadStatus(&ctx->SpiIo, &sr1);
    ctx->Info.StatusReg1 = sr1;
    if (spiSt != AppleNvramSpiOk) {
        ctx->Info.FailStep = 6u;
        ctx->Info.NtStatus = (uint32_t)AppleNvramMapStatus(spiSt);
        return STATUS_SUCCESS;
    }

    /* Step 7: Confirm flash capacity covers [NvramOffset, NvramOffset + NvramSize]. */
    if ((uint64_t)cap < ctx->Topo.NvramOffset + ctx->Topo.NvramSize) {
        ctx->Info.FailStep = 7u;
        ctx->Info.NtStatus = (uint32_t)STATUS_DEVICE_CONFIGURATION_ERROR;
        return STATUS_SUCCESS;
    }

    ctx->Info.Ready = 1u;
    ctx->Info.NtStatus = (uint32_t)STATUS_SUCCESS;
    return STATUS_SUCCESS;
}

NTSTATUS
AppleNvramEvtReleaseHardware(
    WDFDEVICE Device,
    WDFCMRESLIST ResourcesTranslated
    )
{
    PAPPLE_NVRAM_DEVICE_CONTEXT ctx = AppleNvramGetContext(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    InterlockedExchange(&ctx->Stopping, 1);
    WdfWaitLockAcquire(ctx->Lock, NULL);
    if (ctx->SpiRegs != NULL) {
        AppleNvramSpiShutdown(&ctx->SpiIo);
        MmUnmapIoSpace(ctx->SpiRegs, (SIZE_T)ctx->SpiMappedSize);
        ctx->SpiRegs = NULL;
        ctx->SpiMappedSize = 0u;
    }
    if (ctx->Gpio0Regs != NULL) {
        if (ctx->UseGpioCs)
            AppleNvramGpioSetCs(ctx, 0); /* ensure CS# HIGH idle */
        MmUnmapIoSpace(ctx->Gpio0Regs, 0x1000u);
        ctx->Gpio0Regs = NULL;
        ctx->UseGpioCs = FALSE;
    }
    ctx->SpiIo.SetExternalCs = NULL;
    ctx->Info.Ready = 0u;
    WdfWaitLockRelease(ctx->Lock);
    return STATUS_SUCCESS;
}

NTSTATUS
AppleNvramEvtD0Entry(
    WDFDEVICE Device,
    WDF_POWER_DEVICE_STATE PreviousState
    )
{
    PAPPLE_NVRAM_DEVICE_CONTEXT ctx = AppleNvramGetContext(Device);
    UNREFERENCED_PARAMETER(PreviousState);
    InterlockedExchange(&ctx->Stopping, 0);
    return STATUS_SUCCESS;
}

NTSTATUS
AppleNvramEvtD0Exit(
    WDFDEVICE Device,
    WDF_POWER_DEVICE_STATE TargetState
    )
{
    PAPPLE_NVRAM_DEVICE_CONTEXT ctx = AppleNvramGetContext(Device);
    UNREFERENCED_PARAMETER(TargetState);
    InterlockedExchange(&ctx->Stopping, 1);
    return STATUS_SUCCESS;
}

VOID
AppleNvramEvtIoDeviceControl(
    WDFQUEUE Queue,
    WDFREQUEST Request,
    size_t OutputBufferLength,
    size_t InputBufferLength,
    ULONG IoControlCode
    )
{
    PAPPLE_NVRAM_DEVICE_CONTEXT ctx = AppleNvramGetContext(WdfIoQueueGetDevice(Queue));
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    size_t bytesReturned = 0u;

    if (InterlockedCompareExchange(&ctx->Stopping, 0, 0) != 0) {
        WdfRequestCompleteWithInformation(Request, STATUS_DEVICE_POWERED_OFF, 0u);
        return;
    }

    switch (IoControlCode) {
    case IOCTL_APPLE_NVRAM_GET_INFO: {
        PVOID outBuf = NULL;
        if (OutputBufferLength < sizeof(APPLE_NVRAM_INFO)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_NVRAM_INFO), &outBuf, NULL);
        if (!NT_SUCCESS(status))
            break;
        WdfWaitLockAcquire(ctx->Lock, NULL);
        RtlCopyMemory(outBuf, &ctx->Info, sizeof(APPLE_NVRAM_INFO));
        WdfWaitLockRelease(ctx->Lock);
        bytesReturned = sizeof(APPLE_NVRAM_INFO);
        status = STATUS_SUCCESS;
        break;
    }

    case IOCTL_APPLE_NVRAM_READ: {
        APPLE_NVRAM_READ_REQ *inReq = NULL;
        APPLE_NVRAM_READ_REQ reqCopy;
        PVOID outBuf = NULL;
        APPLE_NVRAM_SPI_STATUS spiSt;

        if (InputBufferLength < sizeof(APPLE_NVRAM_READ_REQ)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(APPLE_NVRAM_READ_REQ),
                                               (PVOID *)&inReq, NULL);
        if (!NT_SUCCESS(status))
            break;
        /* Copy input BEFORE touching METHOD_BUFFERED shared output buffer. */
        reqCopy = *inReq;

        if (reqCopy.Length == 0u || reqCopy.Length > APPLE_NVRAM_MAX_READ_CHUNK) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        if (OutputBufferLength < reqCopy.Length) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        status = WdfRequestRetrieveOutputBuffer(Request, reqCopy.Length, &outBuf, NULL);
        if (!NT_SUCCESS(status))
            break;

        WdfWaitLockAcquire(ctx->Lock, NULL);
        if (!ctx->Info.Ready || ctx->SpiRegs == NULL) {
            status = STATUS_DEVICE_NOT_READY;
        } else if ((uint64_t)reqCopy.Offset > ctx->Topo.NvramSize ||
                   (uint64_t)reqCopy.Length > (ctx->Topo.NvramSize - (uint64_t)reqCopy.Offset)) {
            status = STATUS_INVALID_PARAMETER;
        } else {
            spiSt = AppleNvramNorReadRange(
                &ctx->SpiIo,
                ctx->Topo.NvramOffset,
                ctx->Topo.NvramOffset + ctx->Topo.NvramSize,
                ctx->Topo.NvramOffset + (uint64_t)reqCopy.Offset,
                (uint8_t *)outBuf,
                reqCopy.Length,
                ctx->TxScratch,
                ctx->RxScratch,
                sizeof(ctx->TxScratch));
            status = AppleNvramMapStatus(spiSt);
            if (NT_SUCCESS(status))
                bytesReturned = reqCopy.Length;
        }
        WdfWaitLockRelease(ctx->Lock);
        break;
    }

    case IOCTL_APPLE_NVRAM_WRITE_BANK: {
        APPLE_NVRAM_WRITE_BANK_REQ *inReq = NULL;
        APPLE_NVRAM_WRITE_BANK_RESP *outResp = NULL;
        uint32_t bankIndex;
        uint32_t expectedActiveBank;
        uint32_t expectedActiveGen;
        uint32_t newGen;
        uint32_t dataCrc32;
        uint32_t reserved;
        uint8_t *bankCopy = NULL;
        uint8_t *verifyBuf = NULL;
        uint8_t *fullBuf = NULL;
        APPLE_NVRAM_PARSED *liveParsed = NULL;
        uint32_t sectorsErased = 0u;
        uint32_t pagesProgrammed = 0u;
        APPLE_NVRAM_SPI_STATUS spiSt;
        BOOLEAN lockHeld = FALSE;

        if (InputBufferLength < sizeof(APPLE_NVRAM_WRITE_BANK_REQ) ||
            OutputBufferLength < sizeof(APPLE_NVRAM_WRITE_BANK_RESP)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(APPLE_NVRAM_WRITE_BANK_REQ),
                                               (PVOID *)&inReq, NULL);
        if (!NT_SUCCESS(status))
            break;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(APPLE_NVRAM_WRITE_BANK_RESP),
                                                (PVOID *)&outResp, NULL);
        if (!NT_SUCCESS(status))
            break;

        bankCopy = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                              APPLE_NVRAM_BANK_BYTES,
                                              APPLE_NVRAM_POOL_TAG);
        verifyBuf = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                               APPLE_NVRAM_BANK_BYTES,
                                               APPLE_NVRAM_POOL_TAG);
        liveParsed = (APPLE_NVRAM_PARSED *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                                           sizeof(APPLE_NVRAM_PARSED),
                                                           APPLE_NVRAM_POOL_TAG);
        if (bankCopy == NULL || verifyBuf == NULL || liveParsed == NULL) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            goto WriteCleanup;
        }

        /* Copy input BEFORE touching METHOD_BUFFERED shared output buffer. */
        bankIndex = inReq->BankIndex;
        expectedActiveBank = inReq->ExpectedActiveBank;
        expectedActiveGen = inReq->ExpectedActiveGen;
        newGen = inReq->NewGen;
        dataCrc32 = inReq->DataCrc32;
        reserved = inReq->Reserved;
        RtlCopyMemory(bankCopy, inReq->Data, APPLE_NVRAM_BANK_BYTES);

        if (reserved != 0u ||
            dataCrc32 != AppleNvramCrc32(bankCopy, APPLE_NVRAM_BANK_BYTES)) {
            status = STATUS_INVALID_PARAMETER;
            goto WriteCleanup;
        }

        WdfWaitLockAcquire(ctx->Lock, NULL);
        lockHeld = TRUE;

        if (!ctx->Info.Ready || ctx->SpiRegs == NULL) {
            status = STATUS_DEVICE_NOT_READY;
            goto WriteCleanup;
        }
        if (ctx->Topo.NvramSize == 0ULL ||
            ctx->Topo.NvramSize > 0x100000ULL ||
            (ctx->Topo.NvramSize % APPLE_NVRAM_BANK_BYTES) != 0ULL) {
            status = STATUS_DEVICE_CONFIGURATION_ERROR;
            goto WriteCleanup;
        }

        {
            uint32_t bankCount = (uint32_t)(ctx->Topo.NvramSize / APPLE_NVRAM_BANK_BYTES);
            if (bankCount < 2u || bankCount > APPLE_NVRAM_MAX_BANKS || bankIndex >= bankCount) {
                status = STATUS_INVALID_PARAMETER;
                goto WriteCleanup;
            }
        }

        fullBuf = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                             (SIZE_T)ctx->Topo.NvramSize,
                                             APPLE_NVRAM_POOL_TAG);
        if (fullBuf == NULL) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            goto WriteCleanup;
        }

        spiSt = AppleNvramNorReadRange(
            &ctx->SpiIo,
            ctx->Topo.NvramOffset,
            ctx->Topo.NvramOffset + ctx->Topo.NvramSize,
            ctx->Topo.NvramOffset,
            fullBuf,
            (size_t)ctx->Topo.NvramSize,
            ctx->TxScratch,
            ctx->RxScratch,
            sizeof(ctx->TxScratch));
        if (spiSt != AppleNvramSpiOk) {
            status = AppleNvramMapStatus(spiSt);
            goto WriteCleanup;
        }

        if (!AppleNvramParse(fullBuf, (size_t)ctx->Topo.NvramSize, liveParsed) ||
            liveParsed->BankCount < 2u) {
            status = STATUS_DEVICE_DATA_ERROR;
            goto WriteCleanup;
        }

        /* Strictly forbid stale writes or overwriting the active bank. */
        if (liveParsed->ActiveBankIndex != expectedActiveBank ||
            liveParsed->ActiveGeneration != expectedActiveGen ||
            expectedActiveGen == 0xffffffffu ||
            newGen != expectedActiveGen + 1u) {
            status = STATUS_CONFLICTING_ADDRESSES;
            goto WriteCleanup;
        }
        {
            uint32_t expectedTargetBank =
                (liveParsed->ActiveBankIndex + 1u) % liveParsed->BankCount;
            if (bankIndex != expectedTargetBank || bankIndex == liveParsed->ActiveBankIndex) {
                status = STATUS_CONFLICTING_ADDRESSES;
                goto WriteCleanup;
            }
        }

        /* Strictly validate new bank image + boot-volume presence BEFORE erasing. */
        if (!AppleNvramValidateSingleBank(liveParsed->Format,
                                          bankCopy,
                                          APPLE_NVRAM_BANK_BYTES,
                                          newGen,
                                          1)) {
            status = STATUS_INVALID_PARAMETER;
            goto WriteCleanup;
        }

        spiSt = AppleNvramNorEraseProgramBank(
            &ctx->SpiIo,
            ctx->Topo.NvramOffset,
            ctx->Topo.NvramOffset + ctx->Topo.NvramSize,
            ctx->Topo.NvramOffset + (uint64_t)bankIndex * APPLE_NVRAM_BANK_BYTES,
            bankCopy,
            verifyBuf,
            ctx->TxScratch,
            ctx->RxScratch,
            sizeof(ctx->TxScratch),
            &sectorsErased,
            &pagesProgrammed);
        status = AppleNvramMapStatus(spiSt);
        if (NT_SUCCESS(status)) {
            outResp->BankIndex = bankIndex;
            outResp->WrittenGen = newGen;
            outResp->SectorsErased = sectorsErased;
            outResp->PagesProgrammed = pagesProgrammed;
            outResp->ReadbackCrc32 = AppleNvramCrc32(verifyBuf, APPLE_NVRAM_BANK_BYTES);
            outResp->Verified = 1u;
            bytesReturned = sizeof(APPLE_NVRAM_WRITE_BANK_RESP);
        }

WriteCleanup:
        if (lockHeld)
            WdfWaitLockRelease(ctx->Lock);
        if (fullBuf != NULL)
            ExFreePoolWithTag(fullBuf, APPLE_NVRAM_POOL_TAG);
        if (liveParsed != NULL)
            ExFreePoolWithTag(liveParsed, APPLE_NVRAM_POOL_TAG);
        if (verifyBuf != NULL)
            ExFreePoolWithTag(verifyBuf, APPLE_NVRAM_POOL_TAG);
        if (bankCopy != NULL)
            ExFreePoolWithTag(bankCopy, APPLE_NVRAM_POOL_TAG);
        break;
    }

    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    WdfRequestCompleteWithInformation(Request, status, bytesReturned);
}
