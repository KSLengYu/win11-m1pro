/* SPDX-License-Identifier: MIT */
#define INITGUID
#include <windows.h>
#include <setupapi.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "AppleMcaIoctl.h"

DEFINE_GUID(GUID_DEVINTERFACE_APPLE_MCA_AUDIO, 0x6c1f37e0, 0x2c9a, 0x4b3e, 0x9d, 0x1a,
            0x51, 0xa4, 0xe0, 0xc6, 0xa5, 0x01);

int main(void)
{
    HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_APPLE_MCA_AUDIO, NULL, NULL,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) {
        printf("SetupDiGetClassDevs failed: %lu\n", GetLastError());
        return 1;
    }

    SP_DEVICE_INTERFACE_DATA ifdata;
    ifdata.cbSize = sizeof(ifdata);
    if (!SetupDiEnumDeviceInterfaces(set, NULL, &GUID_DEVINTERFACE_APPLE_MCA_AUDIO, 0,
                                     &ifdata)) {
        printf("No AppleMcaAudio interface found (err=%lu). Is NTAS0080 started?\n",
               GetLastError());
        SetupDiDestroyDeviceInfoList(set);
        return 1;
    }

    BYTE buf[1024];
    PSP_DEVICE_INTERFACE_DETAIL_DATA_W detail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)buf;
    detail->cbSize = sizeof(*detail);
    DWORD req = 0;
    if (!SetupDiGetDeviceInterfaceDetailW(set, &ifdata, detail, sizeof(buf), &req, NULL)) {
        printf("SetupDiGetDeviceInterfaceDetailW failed: %lu\n", GetLastError());
        SetupDiDestroyDeviceInfoList(set);
        return 1;
    }

    wprintf(L"Opened: %s\n", detail->DevicePath);
    HANDLE h = CreateFileW(detail->DevicePath, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0,
                           NULL);
    SetupDiDestroyDeviceInfoList(set);
    if (h == INVALID_HANDLE_VALUE) {
        printf("CreateFileW failed: %lu\n", GetLastError());
        return 1;
    }

    NTASI_MCA_TELEMETRY_REPORT tel;
    NTASI_MCA_SAFETY_POSTURE pos;
    NTASI_MCA_SAFETY_IOCTL_REPORT srep;
    NTASI_MCA_CAPTURE_REPORT cap;
    NTASI_MCA_SGV2_INFO sgv2;
    DWORD got = 0;
    int rc = 0;

    memset(&tel, 0, sizeof(tel));
    if (DeviceIoControl(h, IOCTL_NTASI_MCA_REFRESH_AMP_STATE, NULL, 0, &tel, sizeof(tel),
                        &got, NULL)) {
        printf("\n=== TELEMETRY (REFRESH_AMP_STATE, got=%lu) ===\n", got);
        printf("Version=%lu Size=%lu HardwareReady=%u AmpsInitialised=%u ClkMux=%u RenderPermitted=%u LastError=0x%08lX\n",
               tel.Version, tel.Size, tel.HardwareReady, tel.AmpsInitialised,
               tel.ClkMuxWindowPresent, tel.RenderPermitted, (unsigned long)tel.LastError);
        printf("ClusterCount=%lu AdmacImprint=0x%08lX TxSram=0x%lX RxSram=0x%lX PmgrFailedOffset=0x%lX\n",
               tel.ClusterCount, tel.AdmacImprint, tel.AdmacTxSramSize,
               tel.AdmacRxSramSize, tel.PmgrFailedOffset);
        printf("AmpProbeMask=0x%lX\n", tel.AmpProbeMask);
        for (int i = 0; i < (int)NTASI_MCA_AMP_COUNT; i++) {
            printf("  Amp[%d]: DVC=0x%02X(%u) Gain=0x%02X TempRaw=%u Fault=0x%02X\n",
                   i, tel.AmpDvcReadback[i], tel.AmpDvcReadback[i],
                   tel.AmpGainReadback[i], tel.AmpTemp[i], tel.AmpLatchedFault[i]);
        }
    } else {
        printf("REFRESH_AMP_STATE failed: %lu\n", GetLastError());
        rc = 2;
    }

    memset(&pos, 0, sizeof(pos));
    if (DeviceIoControl(h, IOCTL_NTASI_MCA_GET_SAFETY_POSTURE, NULL, 0, &pos, sizeof(pos),
                        &got, NULL)) {
        printf("\n=== SAFETY POSTURE (got=%lu) ===\n", got);
        printf("DvcFloor=%lu DvcResting=%lu DvcChipMax=%lu AmpGainCeiling=%lu AmpGainChipMax=%lu\n",
               pos.DvcFloor, pos.DvcResting, pos.DvcChipMax,
               pos.AmpGainCeiling, pos.AmpGainChipMax);
        printf("AcpiOptIn=%u RegOptIn=%u RenderPermitted=%u ThermalProtectionPresent=%u\n",
               pos.AcpiRenderOptIn, pos.RegistryRenderOptIn,
               pos.RenderPermitted, pos.ThermalProtectionPresent);
    } else {
        printf("GET_SAFETY_POSTURE failed: %lu\n", GetLastError());
        rc = 3;
    }

    memset(&srep, 0, sizeof(srep));
    if (DeviceIoControl(h, IOCTL_NTASI_MCA_GET_SAFETY_REPORT, NULL, 0, &srep, sizeof(srep),
                        &got, NULL)) {
        printf("\n=== SAFETY REPORT (got=%lu) ===\n", got);
        printf("Verdict=%lu BaseDvc=%lu Armed=%u Tripped=%u TripMask=0x%08lX TripSpeaker=%lu OutputActive=%u SenseProven=%u SenseEverLiveMask=0x%lX BlocksSeen=%llu\n",
               srep.Verdict, srep.BaseDvc, srep.Armed, srep.Tripped,
               srep.TripMask, srep.TripSpeaker, srep.OutputActive,
               srep.SenseProven, srep.SenseEverLiveMask,
               (unsigned long long)srep.BlocksSeen);
        for (int i = 0; i < (int)NTASI_MCA_AMP_COUNT; i++) {
            printf("  Spk[%d]: Dvc=%u(0x%02X) Coil=%ldmC Mag=%ldmC Gain=%ldmdB Pwr=%ldmW I=%ldmA V=%ldmV Quiet=%lu\n",
                   i, srep.Dvc[i], srep.Dvc[i],
                   srep.CoilMilliDegC[i], srep.MagnetMilliDegC[i],
                   srep.GainMilliDb[i], srep.PowerMilliW[i],
                   srep.MeanAbsCurrentMa[i], srep.MeanAbsVoltageMv[i],
                   srep.QuietBlocks[i]);
        }
    } else {
        printf("GET_SAFETY_REPORT failed: %lu\n", GetLastError());
        rc = 6;
    }

    memset(&cap, 0, sizeof(cap));
    if (DeviceIoControl(h, IOCTL_NTASI_MCA_GET_CAPTURE_STATE, NULL, 0, &cap, sizeof(cap),
                        &got, NULL)) {
        printf("\n=== CAPTURE / DART / DMA (got=%lu) ===\n", got);
        printf("CaptureRes=%u DartInstalled=%u DartStatus=0x%08lX DmaStatus=0x%08lX\n",
               cap.CaptureResourcesPresent, cap.DartInstalled,
               (unsigned long)cap.DartStatus, (unsigned long)cap.DmaStatus);
        printf("SenseRunning=%u SensePeriodsDone=%llu SenseBlocksSubmitted=%lu SenseStatus=0x%08lX SafetyArmed=%u AcxCircuitCreated=%u\n",
               cap.SenseRunning, (unsigned long long)cap.SensePeriodsDone,
               cap.SenseBlocksSubmitted, (unsigned long)cap.SenseStatus,
               cap.SafetyArmed, cap.AcxCircuitCreated);
        printf("JackStatus=0x%08lX JackDeviceId=0x%lX JackRev=0x%02X JackPlugStatus=0x%02X JackHeadsetType=%u\n",
               (unsigned long)cap.JackStatus, cap.JackDeviceId,
               cap.JackRevision, cap.JackPlugStatus, cap.JackHeadsetType);
    } else {
        printf("GET_CAPTURE_STATE failed: %lu\n", GetLastError());
        rc = 4;
    }

    memset(&sgv2, 0, sizeof(sgv2));
    if (DeviceIoControl(h, IOCTL_NTASI_MCA_SGV2_GET_INFO, NULL, 0, &sgv2, sizeof(sgv2),
                        &got, NULL)) {
        char board[NTASI_MCA_SGV2_BOARD_LEN + 1];
        memcpy(board, sgv2.Board, NTASI_MCA_SGV2_BOARD_LEN);
        board[NTASI_MCA_SGV2_BOARD_LEN] = '\0';
        printf("\n=== SGV2 INFO (got=%lu) ===\n", got);
        printf("BoardValid=%lu Board='%s' UnitIdValid=%lu SpeakerIdValid=%lu SpeakerId=0x%lX\n",
               sgv2.BoardValid, board, sgv2.UnitIdValid, sgv2.SpeakerIdValid, sgv2.SpeakerId);
        printf("HardwareReady=%lu AmpsInitialised=%lu AmpsOutputActive=%lu RenderPortConnected=%lu RenderPermitted=%lu SpeakerAudibleOptIn=%lu HardFault=%lu\n",
               sgv2.HardwareReady, sgv2.AmpsInitialised, sgv2.AmpsOutputActive,
               sgv2.RenderPortConnected, sgv2.RenderPermitted, sgv2.SpeakerAudibleOptIn,
               sgv2.HardFaultLatched);
        printf("DvcFloorRaw=%lu DvcLockedRaw=%lu AmpGainCeilingRaw=%lu FramesWritten=%llu AuthDenied=%lu Underruns=%lu\n",
               sgv2.DvcFloorRaw, sgv2.DvcLockedRaw, sgv2.AmpGainCeilingRaw,
               (unsigned long long)sgv2.RenderFramesWritten, sgv2.RenderAuthDenied,
               sgv2.RenderUnderruns);
    } else {
        printf("SGV2_GET_INFO failed: %lu\n", GetLastError());
        rc = 5;
    }

    CloseHandle(h);
    return rc;
}
