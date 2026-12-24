/* SPDX-License-Identifier: MIT */
/*
 * aop-sensors-ctl.c - Status probe and ROOT\AURA8156 installer for AppleAopSensors.sys.
 */

#define INITGUID
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <newdev.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "AppleAopSensorsIoctl.h"

static int DoStatus(void)
{
    HDEVINFO devs = SetupDiGetClassDevsW(
        &GUID_DEVINTERFACE_APPLE_AOP_SENSORS,
        NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devs == INVALID_HANDLE_VALUE) {
        printf("SetupDiGetClassDevsW failed: %lu\n", (unsigned long)GetLastError());
        return 1;
    }

    SP_DEVICE_INTERFACE_DATA ifData;
    memset(&ifData, 0, sizeof(ifData));
    ifData.cbSize = sizeof(ifData);
    if (!SetupDiEnumDeviceInterfaces(devs, NULL, &GUID_DEVINTERFACE_APPLE_AOP_SENSORS, 0u, &ifData)) {
        printf("AppleAopSensors interface not found (err=%lu)\n", (unsigned long)GetLastError());
        SetupDiDestroyDeviceInfoList(devs);
        return 1;
    }

    DWORD needed = 0u;
    SetupDiGetDeviceInterfaceDetailW(devs, &ifData, NULL, 0u, &needed, NULL);
    if (needed < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) {
        printf("Invalid detail size: %lu\n", (unsigned long)needed);
        SetupDiDestroyDeviceInfoList(devs);
        return 1;
    }

    SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail =
        (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)calloc(1u, needed);
    if (!detail) {
        SetupDiDestroyDeviceInfoList(devs);
        return 1;
    }
    detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

    if (!SetupDiGetDeviceInterfaceDetailW(devs, &ifData, detail, needed, NULL, NULL)) {
        printf("SetupDiGetDeviceInterfaceDetailW failed: %lu\n", (unsigned long)GetLastError());
        free(detail);
        SetupDiDestroyDeviceInfoList(devs);
        return 1;
    }

    HANDLE h = CreateFileW(detail->DevicePath, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, 0u, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("Open %ls failed: %lu\n", detail->DevicePath, (unsigned long)GetLastError());
        free(detail);
        SetupDiDestroyDeviceInfoList(devs);
        return 1;
    }

    APPLE_AOP_SENSORS_STATE st;
    memset(&st, 0, sizeof(st));
    DWORD bytes = 0u;
    BOOL ok = DeviceIoControl(h, IOCTL_APPLE_AOP_SENSORS_GET_STATE,
                              NULL, 0u, &st, sizeof(st), &bytes, NULL);
    DWORD err = GetLastError();
    CloseHandle(h);
    free(detail);
    SetupDiDestroyDeviceInfoList(devs);

    if (!ok || bytes < sizeof(st)) {
        printf("IOCTL_APPLE_AOP_SENSORS_GET_STATE failed: ok=%d bytes=%lu err=%lu\n",
               ok ? 1 : 0, (unsigned long)bytes, (unsigned long)err);
        return 1;
    }

    printf("AppleAopSensors: stage=%u err=0x%08x services=%u found=0x%02x valid=0x%02x cal=0x%x\n",
           st.BootStage, st.LastError, st.TotalServices,
           st.ServicesFound, st.ServicesValid, st.AdtCalLoaded);
    printf("  ALS    : model=%s (id=%u) lux=%.2f cct=%.2f K temp=%.2f C (n=%u/%u)\n",
           st.AlsModel[0] ? st.AlsModel : "?", st.AlsModelId,
           (double)st.AlsLux_1e2 / 100.0,
           (double)st.AlsCct_1e2K / 100.0,
           (double)st.AlsTemp_1e2C / 100.0,
           st.AlsSamples, st.AlsTempSamples);
    printf("  Hinge  : %.2f deg (n=%u)\n",
           (double)st.HingeAngleCentiDeg / 100.0, st.LasSamples);
    printf("  Accel  : (%.4f, %.4f, %.4f) G (n=%u)\n",
           (double)st.AccelX_1e4G / 10000.0,
           (double)st.AccelY_1e4G / 10000.0,
           (double)st.AccelZ_1e4G / 10000.0,
           st.AccelSamples);
    printf("  Gyro   : (%.2f, %.2f, %.2f) dps (n=%u)\n",
           (double)st.GyroX_1e2Dps / 100.0,
           (double)st.GyroY_1e2Dps / 100.0,
           (double)st.GyroZ_1e2Dps / 100.0,
           st.GyroSamples);
    printf("  Fusion : q=(%.4f, %.4f, %.4f, %.4f) (n=%u)\n",
           (double)st.QuatX_1e4 / 10000.0,
           (double)st.QuatY_1e4 / 10000.0,
           (double)st.QuatZ_1e4 / 10000.0,
           (double)st.QuatW_1e4 / 10000.0,
           st.DevMotionSamples);
    return 0;
}

static int DoInstallRoot(const char *infPathA)
{
    WCHAR infPath[MAX_PATH];
    WCHAR className[64];
    GUID classGuid;
    HDEVINFO devs;
    SP_DEVINFO_DATA devInfo;
    BOOL reboot = FALSE;
    static const WCHAR hwId[] = L"ROOT\\AURA8156\0";

    if (MultiByteToWideChar(CP_ACP, 0u, infPathA, -1, infPath, MAX_PATH) == 0) {
        printf("Invalid INF path\n");
        return 1;
    }
    if (!SetupDiGetINFClassW(infPath, &classGuid, className, 64u, NULL)) {
        printf("SetupDiGetINFClassW failed: %lu\n", (unsigned long)GetLastError());
        return 1;
    }
    devs = SetupDiCreateDeviceInfoList(&classGuid, NULL);
    if (devs == INVALID_HANDLE_VALUE) {
        printf("SetupDiCreateDeviceInfoList failed: %lu\n", (unsigned long)GetLastError());
        return 1;
    }
    memset(&devInfo, 0, sizeof(devInfo));
    devInfo.cbSize = sizeof(devInfo);
    if (!SetupDiCreateDeviceInfoW(devs, className, &classGuid, NULL, NULL,
                                  DICD_GENERATE_ID, &devInfo)) {
        printf("SetupDiCreateDeviceInfoW failed: %lu\n", (unsigned long)GetLastError());
        SetupDiDestroyDeviceInfoList(devs);
        return 1;
    }
    if (!SetupDiSetDeviceRegistryPropertyW(devs, &devInfo, SPDRP_HARDWAREID,
                                           (const BYTE *)hwId, (DWORD)sizeof(hwId))) {
        printf("SetupDiSetDeviceRegistryPropertyW failed: %lu\n", (unsigned long)GetLastError());
        SetupDiDestroyDeviceInfoList(devs);
        return 1;
    }
    if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, devs, &devInfo)) {
        printf("SetupDiCallClassInstaller failed: %lu\n", (unsigned long)GetLastError());
        SetupDiDestroyDeviceInfoList(devs);
        return 1;
    }
    SetupDiDestroyDeviceInfoList(devs);

    HMODULE newdev = LoadLibraryW(L"newdev.dll");
    typedef BOOL (WINAPI *PFN_UpdateDriver)(HWND, LPCWSTR, LPCWSTR, DWORD, PBOOL);
    PFN_UpdateDriver pUpdate = NULL;
    if (newdev) {
        pUpdate = (PFN_UpdateDriver)(void *)GetProcAddress(
            newdev, "UpdateDriverForPlugAndPlayDevicesW");
    }
    if (!pUpdate) {
        printf("Failed to resolve UpdateDriverForPlugAndPlayDevicesW (err=%lu)\n",
               (unsigned long)GetLastError());
        if (newdev) FreeLibrary(newdev);
        return 1;
    }

    if (!pUpdate(NULL, L"ROOT\\AURA8156", infPath, INSTALLFLAG_FORCE, &reboot)) {
        printf("UpdateDriverForPlugAndPlayDevicesW failed: %lu\n", (unsigned long)GetLastError());
        FreeLibrary(newdev);
        return 1;
    }
    FreeLibrary(newdev);
    printf("Installed ROOT\\AURA8156 (reboot_required=%d)\n", reboot ? 1 : 0);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc <= 1 || strcmp(argv[1], "status") == 0) {
        return DoStatus();
    }
    if (strcmp(argv[1], "install-root") == 0 && argc >= 3) {
        return DoInstallRoot(argv[2]);
    }
    printf("Usage: aop-sensors-ctl [status | install-root <AppleAopSensors.inf>]\n");
    return 2;
}
