/* SPDX-License-Identifier: MIT */
/*
 * aurora-auto-light.c - Auto-brightness & keyboard backlight daemon/service
 * for MacBookPro18,1 (J316s) Windows 11 ARM64.
 *
 * Reads Redbird ALS lux & hinge angle from AppleAopSensors, adjusts internal
 * screen brightness via \\.\LCD (IOCTL_VIDEO_QUERY/SET_DISPLAY_BRIGHTNESS),
 * and adjusts keyboard backlight via AppleKbdBacklight IOCTLs.
 *
 * Subcommands:
 *   status
 *   once [--dry-run] [--no-screen] [--no-kbd]
 *   run [--interval-ms N] [--no-screen] [--no-kbd]
 *   night-on
 *   night-off
 *   set-screen <0..100>
 *   set-kbd <0..255>
 *   reset-bias
 *   --service
 *   install-service
 *   uninstall-service
 */

#define INITGUID
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aurora-auto-light-core.h"
#include "AppleAopSensorsIoctl.h"
#include "AppleKbdBacklightIoctl.h"

#ifndef IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS
#define IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS \
    CTL_CODE(FILE_DEVICE_VIDEO, 0x126, METHOD_BUFFERED, FILE_ANY_ACCESS)
#endif

#ifndef IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS
#define IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS \
    CTL_CODE(FILE_DEVICE_VIDEO, 0x127, METHOD_BUFFERED, FILE_ANY_ACCESS)
#endif

typedef struct _AURORA_DISPLAY_BRIGHTNESS {
    UCHAR ucDisplayPolicy;
    UCHAR ucACBrightness;
    UCHAR ucDCBrightness;
} AURORA_DISPLAY_BRIGHTNESS;

#define SERVICE_NAMEW L"AuroraAutoLight"
#define REG_CONFIG_PATHW L"SOFTWARE\\Aurora\\AutoLight"

static SERVICE_STATUS g_SvcStatus;
static SERVICE_STATUS_HANDLE g_SvcStatusHandle = NULL;
static HANDLE g_StopEvent = NULL;

static HANDLE OpenDeviceByInterface(const GUID *ifaceGuid, DWORD access)
{
    HDEVINFO devs = SetupDiGetClassDevsW(
        ifaceGuid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devs == INVALID_HANDLE_VALUE)
        return INVALID_HANDLE_VALUE;

    SP_DEVICE_INTERFACE_DATA ifData;
    memset(&ifData, 0, sizeof(ifData));
    ifData.cbSize = sizeof(ifData);
    if (!SetupDiEnumDeviceInterfaces(devs, NULL, ifaceGuid, 0u, &ifData)) {
        SetupDiDestroyDeviceInfoList(devs);
        return INVALID_HANDLE_VALUE;
    }

    DWORD needed = 0u;
    SetupDiGetDeviceInterfaceDetailW(devs, &ifData, NULL, 0u, &needed, NULL);
    if (needed < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) {
        SetupDiDestroyDeviceInfoList(devs);
        return INVALID_HANDLE_VALUE;
    }

    SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail =
        (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)calloc(1u, needed);
    if (!detail) {
        SetupDiDestroyDeviceInfoList(devs);
        return INVALID_HANDLE_VALUE;
    }
    detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

    HANDLE h = INVALID_HANDLE_VALUE;
    if (SetupDiGetDeviceInterfaceDetailW(devs, &ifData, detail, needed, NULL, NULL)) {
        h = CreateFileW(detail->DevicePath, access,
                        FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, OPEN_EXISTING, 0u, NULL);
    }

    free(detail);
    SetupDiDestroyDeviceInfoList(devs);
    return h;
}

static int ReadAopSensors(APPLE_AOP_SENSORS_STATE *out)
{
    HANDLE h = OpenDeviceByInterface(&GUID_DEVINTERFACE_APPLE_AOP_SENSORS, GENERIC_READ);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    memset(out, 0, sizeof(*out));
    DWORD bytes = 0u;
    BOOL ok = DeviceIoControl(h, IOCTL_APPLE_AOP_SENSORS_GET_STATE,
                              NULL, 0u, out, sizeof(*out), &bytes, NULL);
    CloseHandle(h);
    return (ok && bytes >= sizeof(*out)) ? 1 : 0;
}

static int ReadScreenBrightness(int *pctOut, UCHAR *policyOut)
{
    HANDLE h = CreateFileW(L"\\\\.\\LCD", GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, 0u, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    AURORA_DISPLAY_BRIGHTNESS db;
    memset(&db, 0, sizeof(db));
    DWORD bytes = 0u;
    BOOL ok = DeviceIoControl(h, IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS,
                              NULL, 0u, &db, sizeof(db), &bytes, NULL);
    CloseHandle(h);
    if (!ok || bytes < sizeof(db))
        return 0;
    if (policyOut)
        *policyOut = db.ucDisplayPolicy;
    /* Prefer active policy byte; fall back to AC/DC average. */
    if (db.ucDisplayPolicy == 1u)
        *pctOut = (int)db.ucACBrightness;
    else if (db.ucDisplayPolicy == 2u)
        *pctOut = (int)db.ucDCBrightness;
    else
        *pctOut = (int)db.ucACBrightness;
    return 1;
}

static int WriteScreenBrightness(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    HANDLE h = CreateFileW(L"\\\\.\\LCD", GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, 0u, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    AURORA_DISPLAY_BRIGHTNESS db;
    db.ucDisplayPolicy = 3u; /* apply to both AC and DC */
    db.ucACBrightness = (UCHAR)pct;
    db.ucDCBrightness = (UCHAR)pct;
    DWORD bytes = 0u;
    BOOL ok = DeviceIoControl(h, IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS,
                              &db, sizeof(db), NULL, 0u, &bytes, NULL);
    CloseHandle(h);
    return ok ? 1 : 0;
}

static int ReadKbdBacklight(int *levelOut, uint32_t *maxOut)
{
    HANDLE h = OpenDeviceByInterface(&GUID_DEVINTERFACE_APPLE_KBD_BACKLIGHT, GENERIC_READ);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    APPLE_KBL_BRIGHTNESS kb;
    memset(&kb, 0, sizeof(kb));
    DWORD bytes = 0u;
    BOOL ok = DeviceIoControl(h, IOCTL_APPLE_KBL_GET_BRIGHTNESS,
                              NULL, 0u, &kb, sizeof(kb), &bytes, NULL);
    CloseHandle(h);
    if (!ok || bytes < sizeof(kb))
        return 0;
    *levelOut = (int)kb.Brightness;
    if (maxOut)
        *maxOut = kb.MaxBrightness;
    return 1;
}

static int WriteKbdBacklight(int level, uint32_t maxLevel)
{
    if (level < 0) level = 0;
    if (maxLevel > 0u && (uint32_t)level > maxLevel) level = (int)maxLevel;
    HANDLE h = OpenDeviceByInterface(&GUID_DEVINTERFACE_APPLE_KBD_BACKLIGHT, GENERIC_WRITE);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    APPLE_KBL_BRIGHTNESS kb;
    kb.Brightness = (UINT32)level;
    kb.MaxBrightness = maxLevel;
    DWORD bytes = 0u;
    BOOL ok = DeviceIoControl(h, IOCTL_APPLE_KBL_SET_BRIGHTNESS,
                              &kb, sizeof(kb), NULL, 0u, &bytes, NULL);
    CloseHandle(h);
    return ok ? 1 : 0;
}

typedef struct _AURORA_AL_MANUAL_CFG {
    int manualMode;
    int manualScreenPct;
    int manualKbdLevel;
} AURORA_AL_MANUAL_CFG;

static void LoadConfigFromRegistry(int *manualBiasOut, int *dcOffsetOut, AURORA_AL_MANUAL_CFG *manualOut)
{
    int bias = 0;
    int dcOffset = AURORA_AL_DC_OFFSET_DEFAULT;
    AURORA_AL_MANUAL_CFG manual = { 0, 0, 0 };
    HKEY hKey = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, REG_CONFIG_PATHW, 0u, KEY_READ, &hKey) == ERROR_SUCCESS) {
        DWORD val = 0u, size = sizeof(val), type = 0u;
        if (RegQueryValueExW(hKey, L"ManualBias", NULL, &type, (LPBYTE)&val, &size) == ERROR_SUCCESS &&
            type == REG_DWORD && size == sizeof(val)) {
            bias = aurora_al_clamp_int((int)(int32_t)val, AURORA_AL_BIAS_MIN, AURORA_AL_BIAS_MAX);
        }
        val = 0u; size = sizeof(val); type = 0u;
        if (RegQueryValueExW(hKey, L"DcOffsetPct", NULL, &type, (LPBYTE)&val, &size) == ERROR_SUCCESS &&
            type == REG_DWORD && size == sizeof(val)) {
            dcOffset = aurora_al_clamp_int((int)(int32_t)val, AURORA_AL_DC_OFFSET_MIN, AURORA_AL_DC_OFFSET_MAX);
        }
        val = 0u; size = sizeof(val); type = 0u;
        if (RegQueryValueExW(hKey, L"ManualMode", NULL, &type, (LPBYTE)&val, &size) == ERROR_SUCCESS &&
            type == REG_DWORD && size == sizeof(val)) {
            manual.manualMode = (val != 0u) ? 1 : 0;
        }
        val = 0u; size = sizeof(val); type = 0u;
        if (RegQueryValueExW(hKey, L"ManualScreenPct", NULL, &type, (LPBYTE)&val, &size) == ERROR_SUCCESS &&
            type == REG_DWORD && size == sizeof(val)) {
            manual.manualScreenPct = aurora_al_clamp_int((int)(int32_t)val, 0, AURORA_AL_SCREEN_MAX_PCT);
        }
        val = 0u; size = sizeof(val); type = 0u;
        if (RegQueryValueExW(hKey, L"ManualKbdLevel", NULL, &type, (LPBYTE)&val, &size) == ERROR_SUCCESS &&
            type == REG_DWORD && size == sizeof(val)) {
            manual.manualKbdLevel = aurora_al_clamp_int((int)(int32_t)val, 0, 255);
        }
        RegCloseKey(hKey);
    }
    if (manualBiasOut)
        *manualBiasOut = bias;
    if (dcOffsetOut)
        *dcOffsetOut = dcOffset;
    if (manualOut)
        *manualOut = manual;
}

static int SaveRegDword(PCWSTR name, DWORD val)
{
    HKEY hKey = NULL;
    LONG rc = RegCreateKeyExW(HKEY_LOCAL_MACHINE, REG_CONFIG_PATHW, 0u, NULL,
                              REG_OPTION_NON_VOLATILE, KEY_WRITE, NULL, &hKey, NULL);
    if (rc != ERROR_SUCCESS)
        return 0;
    rc = RegSetValueExW(hKey, name, 0u, REG_DWORD, (const BYTE *)&val, sizeof(val));
    RegCloseKey(hKey);
    return (rc == ERROR_SUCCESS) ? 1 : 0;
}

static int SaveManualBiasToRegistry(int manualBias)
{
    int clamped = aurora_al_clamp_int(manualBias, AURORA_AL_BIAS_MIN, AURORA_AL_BIAS_MAX);
    return SaveRegDword(L"ManualBias", (DWORD)(int32_t)clamped);
}

static void ReadPowerStatus(int *onBatteryOut, int *battPctOut)
{
    SYSTEM_POWER_STATUS sps;
    memset(&sps, 0, sizeof(sps));
    int onBatt = 0;
    int battPct = -1;
    if (GetSystemPowerStatus(&sps)) {
        onBatt = (sps.ACLineStatus == 0u) ? 1 : 0;
        battPct = (sps.BatteryLifePercent <= 100u) ? (int)sps.BatteryLifePercent : -1;
    }
    if (onBatteryOut)
        *onBatteryOut = onBatt;
    if (battPctOut)
        *battPctOut = battPct;
}

static void GatherInput(AURORA_AUTO_LIGHT_INPUT *in,
                        APPLE_AOP_SENSORS_STATE *sens,
                        UCHAR *policyOut,
                        int enableScreen,
                        int enableKbd,
                        uint32_t dtMs,
                        int snap,
                        int dcOffsetPct)
{
    int onBatt = 0;
    int battPct = -1;
    memset(in, 0, sizeof(*in));
    in->dtMs = dtMs;
    in->enableScreen = enableScreen;
    in->enableKbd = enableKbd;
    in->snap = snap;
    ReadPowerStatus(&onBatt, &battPct);
    in->onBattery = onBatt;
    in->dcOffsetPct = dcOffsetPct;

    if (ReadAopSensors(sens)) {
        if ((sens->ServicesValid & AOP_SVC_BIT_ALS) != 0u && sens->AlsSamples > 0u) {
            in->alsValid = 1;
            in->lux = (float)sens->AlsLux_1e2 / 100.0f;
        }
        if ((sens->ServicesValid & AOP_SVC_BIT_LAS) != 0u && sens->LasSamples > 0u) {
            in->hingeValid = 1;
            in->hingeCentiDeg = sens->HingeAngleCentiDeg;
        }
    }
    in->screenValid = ReadScreenBrightness(&in->currentScreenPct, policyOut);
    in->kbdValid = ReadKbdBacklight(&in->currentKbd, &in->kbdMax);
}

static int CmdStatus(void)
{
    APPLE_AOP_SENSORS_STATE sens;
    AURORA_AUTO_LIGHT_INPUT in;
    UCHAR policy = 0u;
    int bias = 0;
    int dcOffset = AURORA_AL_DC_OFFSET_DEFAULT;
    AURORA_AL_MANUAL_CFG manual = { 0, 0, 0 };
    int onBatt = 0;
    int battPct = -1;
    LoadConfigFromRegistry(&bias, &dcOffset, &manual);
    ReadPowerStatus(&onBatt, &battPct);
    memset(&sens, 0, sizeof(sens));
    GatherInput(&in, &sens, &policy, 1, 1, 0u, 0, dcOffset);

    int suggested = -1;
    if (in.alsValid) {
        int basePct = aurora_auto_light_lux_to_screen_pct(in.lux);
        int powerOffset = in.onBattery ? dcOffset : 0;
        suggested = aurora_al_clamp_int(basePct + powerOffset + bias,
                                        AURORA_AL_SCREEN_MIN_PCT, AURORA_AL_SCREEN_MAX_PCT);
    }

    if (manual.manualMode) {
        printf("Mode   : NIGHT/MANUAL (screen=%d%%, kbd=%d/255)\n",
               manual.manualScreenPct, manual.manualKbdLevel);
    } else {
        printf("Mode   : AUTO\n");
    }
    printf("Power  : %s (battery=%d%%) bias=%+d%% dcOffset=%+d%%\n",
           onBatt ? "DC" : "AC", battPct, bias, dcOffset);
    printf("ALS    : valid=%d model=%s lux=%.2f cct=%.2f K temp=%.2f C cal=0x%x samples=%u\n",
           in.alsValid, sens.AlsModel[0] ? sens.AlsModel : "?",
           (double)in.lux, (double)sens.AlsCct_1e2K / 100.0,
           (double)sens.AlsTemp_1e2C / 100.0, sens.AdtCalLoaded, sens.AlsSamples);
    printf("Hinge  : valid=%d angle=%.2f deg\n",
           in.hingeValid, (double)in.hingeCentiDeg / 100.0);
    printf("Screen : valid=%d current=%d%% policy=%u suggested=%d%%\n",
           in.screenValid, in.currentScreenPct, (unsigned)policy, suggested);
    printf("KbdBL  : valid=%d current=%d/%u suggested=%d\n",
           in.kbdValid, in.currentKbd, in.kbdMax,
           in.alsValid ? aurora_auto_light_lux_to_kbd(in.lux, in.currentKbd > 0 ? 1 : 0) : -1);
    return (in.alsValid && in.screenValid && in.kbdValid) ? 0 : 1;
}

static int CmdOnce(int dryRun, int enableScreen, int enableKbd)
{
    AURORA_AUTO_LIGHT_STATE st;
    AURORA_AUTO_LIGHT_INPUT in;
    AURORA_AUTO_LIGHT_OUTPUT out;
    APPLE_AOP_SENSORS_STATE sens;
    UCHAR policy = 0u;
    int bias = 0;
    int dcOffset = AURORA_AL_DC_OFFSET_DEFAULT;
    AURORA_AL_MANUAL_CFG manual = { 0, 0, 0 };

    LoadConfigFromRegistry(&bias, &dcOffset, &manual);
    memset(&st, 0, sizeof(st));
    st.screenBiasPct = bias;
    memset(&sens, 0, sizeof(sens));
    GatherInput(&in, &sens, &policy, enableScreen, enableKbd, 500u, 1, dcOffset);
    in.manualMode = manual.manualMode;
    in.manualScreenPct = manual.manualScreenPct;
    in.manualKbdLevel = manual.manualKbdLevel;
    if (!in.manualMode && !in.alsValid && !in.hingeValid) {
        fprintf(stderr, "ERR: AppleAopSensors ALS/hinge unavailable\n");
        return 1;
    }

    aurora_auto_light_step(&st, &in, &out);
    printf("lux=%.2f power=%s bias=%+d%% lidClosed=%d screen=%d%%->%d%%(chg=%d) kbd=%d->%d(chg=%d) dryRun=%d\n",
           (double)out.smoothLux, in.onBattery ? "DC" : "AC", st.screenBiasPct, out.lidClosed,
           in.currentScreenPct, out.screenTargetPct, out.screenChanged,
           in.currentKbd, out.kbdTarget, out.kbdChanged, dryRun);

    if (!dryRun) {
        if (out.screenChanged && !WriteScreenBrightness(out.screenTargetPct)) {
            fprintf(stderr, "ERR: WriteScreenBrightness(%d) failed (err=%lu)\n",
                    out.screenTargetPct, (unsigned long)GetLastError());
            return 2;
        }
        if (out.kbdChanged && !WriteKbdBacklight(out.kbdTarget, in.kbdMax)) {
            fprintf(stderr, "ERR: WriteKbdBacklight(%d) failed (err=%lu)\n",
                    out.kbdTarget, (unsigned long)GetLastError());
            return 3;
        }
    }
    return 0;
}

static int CmdResetBias(void)
{
    if (!SaveManualBiasToRegistry(0)) {
        fprintf(stderr, "ERR: failed to reset HKLM\\%ls\\ManualBias (%lu)\n",
                REG_CONFIG_PATHW, (unsigned long)GetLastError());
        return 1;
    }
    printf("Manual brightness bias reset to 0%%.\n");
    return 0;
}

static int CmdNightOn(void)
{
    int okReg = SaveRegDword(L"ManualMode", 1u) &
                SaveRegDword(L"ManualScreenPct", 0u) &
                SaveRegDword(L"ManualKbdLevel", 0u);
    int okScr = WriteScreenBrightness(0);
    int curKbd = 0;
    uint32_t maxKbd = 255u;
    (void)ReadKbdBacklight(&curKbd, &maxKbd);
    int okKbd = WriteKbdBacklight(0, maxKbd);
    printf("night-on: reg=%d screen0=%d kbd0=%d\n", okReg, okScr, okKbd);
    return (okReg && okScr && okKbd) ? 0 : 1;
}

static int CmdNightOff(void)
{
    if (!SaveRegDword(L"ManualMode", 0u)) {
        fprintf(stderr, "ERR: failed to clear ManualMode\n");
        return 1;
    }
    return CmdOnce(0, 1, 1);
}

static int CmdSetScreen(int pct)
{
    int clamped = aurora_al_clamp_int(pct, 0, AURORA_AL_SCREEN_MAX_PCT);
    int curKbd = 0;
    uint32_t maxKbd = 255u;
    AURORA_AL_MANUAL_CFG manual = { 0, 0, 0 };
    LoadConfigFromRegistry(NULL, NULL, &manual);
    if (!manual.manualMode && ReadKbdBacklight(&curKbd, &maxKbd))
        (void)SaveRegDword(L"ManualKbdLevel", (DWORD)curKbd);
    int okReg = SaveRegDword(L"ManualScreenPct", (DWORD)clamped) &
                SaveRegDword(L"ManualMode", 1u);
    int okScr = WriteScreenBrightness(clamped);
    printf("set-screen: pct=%d reg=%d applied=%d\n", clamped, okReg, okScr);
    return (okReg && okScr) ? 0 : 1;
}

static int CmdSetKbd(int level)
{
    int curScr = 0;
    UCHAR policy = 0u;
    uint32_t maxKbd = 255u;
    int curKbd = 0;
    AURORA_AL_MANUAL_CFG manual = { 0, 0, 0 };
    (void)ReadKbdBacklight(&curKbd, &maxKbd);
    int clamped = aurora_al_clamp_int(level, 0, maxKbd > 0u ? (int)maxKbd : 255);
    LoadConfigFromRegistry(NULL, NULL, &manual);
    if (!manual.manualMode && ReadScreenBrightness(&curScr, &policy))
        (void)SaveRegDword(L"ManualScreenPct", (DWORD)curScr);
    int okReg = SaveRegDword(L"ManualKbdLevel", (DWORD)clamped) &
                SaveRegDword(L"ManualMode", 1u);
    int okKbd = WriteKbdBacklight(clamped, maxKbd);
    printf("set-kbd: level=%d/%u reg=%d applied=%d\n", clamped, maxKbd, okReg, okKbd);
    return (okReg && okKbd) ? 0 : 1;
}

static void RunLoop(uint32_t intervalMs, int enableScreen, int enableKbd, int isService)
{
    AURORA_AUTO_LIGHT_STATE st;
    int bias = 0;
    int dcOffset = AURORA_AL_DC_OFFSET_DEFAULT;
    AURORA_AL_MANUAL_CFG manual = { 0, 0, 0 };
    LoadConfigFromRegistry(&bias, &dcOffset, &manual);
    memset(&st, 0, sizeof(st));
    st.screenBiasPct = bias;
    if (intervalMs < 100u)
        intervalMs = 100u;

    for (;;) {
        AURORA_AUTO_LIGHT_INPUT in;
        AURORA_AUTO_LIGHT_OUTPUT out;
        APPLE_AOP_SENSORS_STATE sens;
        UCHAR policy = 0u;
        memset(&sens, 0, sizeof(sens));

        LoadConfigFromRegistry(NULL, &dcOffset, &manual);
        GatherInput(&in, &sens, &policy, enableScreen, enableKbd, intervalMs, 0, dcOffset);
        in.manualMode = manual.manualMode;
        in.manualScreenPct = manual.manualScreenPct;
        in.manualKbdLevel = manual.manualKbdLevel;
        aurora_auto_light_step(&st, &in, &out);
        if (out.biasChanged)
            (void)SaveManualBiasToRegistry(st.screenBiasPct);
        if (out.screenChanged)
            (void)WriteScreenBrightness(out.screenTargetPct);
        if (out.kbdChanged)
            (void)WriteKbdBacklight(out.kbdTarget, in.kbdMax);

        if (!isService) {
            printf("lux=%.2f smooth=%.2f power=%s lid=%d screen=%d%%->%d%%(bias=%+d%%) kbd=%d->%d\n",
                   (double)in.lux, (double)out.smoothLux, in.onBattery ? "DC" : "AC", out.lidClosed,
                   in.currentScreenPct, out.screenTargetPct, st.screenBiasPct,
                   in.currentKbd, out.kbdTarget);
            fflush(stdout);
        }

        if (isService && g_StopEvent != NULL) {
            if (WaitForSingleObject(g_StopEvent, intervalMs) == WAIT_OBJECT_0)
                break;
        } else {
            Sleep(intervalMs);
        }
    }
}

static VOID WINAPI SvcCtrlHandler(DWORD ctrl)
{
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
        g_SvcStatus.dwCurrentState = SERVICE_STOP_PENDING;
        SetServiceStatus(g_SvcStatusHandle, &g_SvcStatus);
        if (g_StopEvent != NULL)
            SetEvent(g_StopEvent);
    }
}

static VOID WINAPI SvcMain(DWORD argc, LPWSTR *argv)
{
    (void)argc;
    (void)argv;
    g_SvcStatusHandle = RegisterServiceCtrlHandlerW(SERVICE_NAMEW, SvcCtrlHandler);
    if (!g_SvcStatusHandle)
        return;

    g_StopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    memset(&g_SvcStatus, 0, sizeof(g_SvcStatus));
    g_SvcStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_SvcStatus.dwCurrentState = SERVICE_RUNNING;
    g_SvcStatus.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    SetServiceStatus(g_SvcStatusHandle, &g_SvcStatus);

    RunLoop(500u, 1, 1, 1);

    if (g_StopEvent != NULL) {
        CloseHandle(g_StopEvent);
        g_StopEvent = NULL;
    }
    g_SvcStatus.dwCurrentState = SERVICE_STOPPED;
    g_SvcStatus.dwControlsAccepted = 0u;
    SetServiceStatus(g_SvcStatusHandle, &g_SvcStatus);
}

static int CmdInstallService(void)
{
    WCHAR exePath[MAX_PATH];
    WCHAR cmdLine[MAX_PATH + 32];
    if (GetModuleFileNameW(NULL, exePath, MAX_PATH) == 0u) {
        fprintf(stderr, "ERR: GetModuleFileNameW failed\n");
        return 1;
    }
    _snwprintf(cmdLine, sizeof(cmdLine) / sizeof(cmdLine[0]), L"\"%s\" --service", exePath);

    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (!scm) {
        fprintf(stderr, "ERR: OpenSCManagerW failed (%lu)\n", (unsigned long)GetLastError());
        return 2;
    }

    SC_HANDLE svc = OpenServiceW(scm, SERVICE_NAMEW, SERVICE_ALL_ACCESS);
    if (!svc) {
        svc = CreateServiceW(
            scm, SERVICE_NAMEW, L"Apple Auto Brightness and Keyboard Backlight",
            SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
            SERVICE_ERROR_NORMAL, cmdLine, NULL, NULL, NULL, NULL, NULL);
        if (!svc) {
            fprintf(stderr, "ERR: CreateServiceW failed (%lu)\n", (unsigned long)GetLastError());
            CloseServiceHandle(scm);
            return 3;
        }
    } else {
        ChangeServiceConfigW(
            svc, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
            SERVICE_ERROR_NORMAL, cmdLine, NULL, NULL, NULL, NULL, NULL,
            L"Apple Auto Brightness and Keyboard Backlight");
    }

    if (!StartServiceW(svc, 0u, NULL)) {
        DWORD err = GetLastError();
        if (err != ERROR_SERVICE_ALREADY_RUNNING) {
            fprintf(stderr, "ERR: StartServiceW failed (%lu)\n", (unsigned long)err);
            CloseServiceHandle(svc);
            CloseServiceHandle(scm);
            return 4;
        }
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    printf("AuroraAutoLight service installed and running.\n");
    return 0;
}

static int CmdUninstallService(void)
{
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (!scm) {
        fprintf(stderr, "ERR: OpenSCManagerW failed (%lu)\n", (unsigned long)GetLastError());
        return 1;
    }
    SC_HANDLE svc = OpenServiceW(scm, SERVICE_NAMEW, SERVICE_ALL_ACCESS);
    if (!svc) {
        CloseServiceHandle(scm);
        printf("AuroraAutoLight service not installed.\n");
        return 0;
    }
    SERVICE_STATUS ss;
    (void)ControlService(svc, SERVICE_CONTROL_STOP, &ss);
    if (!DeleteService(svc)) {
        fprintf(stderr, "ERR: DeleteService failed (%lu)\n", (unsigned long)GetLastError());
        CloseServiceHandle(svc);
        CloseServiceHandle(scm);
        return 2;
    }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    printf("AuroraAutoLight service removed.\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "--service") == 0) {
        SERVICE_TABLE_ENTRYW table[2];
        table[0].lpServiceName = (LPWSTR)SERVICE_NAMEW;
        table[0].lpServiceProc = SvcMain;
        table[1].lpServiceName = NULL;
        table[1].lpServiceProc = NULL;
        return StartServiceCtrlDispatcherW(table) ? 0 : 1;
    }
    if (argc < 2 || strcmp(argv[1], "status") == 0)
        return CmdStatus();
    if (strcmp(argv[1], "once") == 0) {
        int dryRun = 0, enScr = 1, enKbd = 1;
        for (int i = 2; i < argc; ++i) {
            if (strcmp(argv[i], "--dry-run") == 0) dryRun = 1;
            else if (strcmp(argv[i], "--no-screen") == 0) enScr = 0;
            else if (strcmp(argv[i], "--no-kbd") == 0) enKbd = 0;
        }
        return CmdOnce(dryRun, enScr, enKbd);
    }
    if (strcmp(argv[1], "run") == 0) {
        uint32_t intervalMs = 500u;
        int enScr = 1, enKbd = 1;
        for (int i = 2; i < argc; ++i) {
            if (strcmp(argv[i], "--interval-ms") == 0 && i + 1 < argc)
                intervalMs = (uint32_t)strtoul(argv[++i], NULL, 10);
            else if (strcmp(argv[i], "--no-screen") == 0) enScr = 0;
            else if (strcmp(argv[i], "--no-kbd") == 0) enKbd = 0;
        }
        RunLoop(intervalMs, enScr, enKbd, 0);
        return 0;
    }
    if (strcmp(argv[1], "night-on") == 0)
        return CmdNightOn();
    if (strcmp(argv[1], "night-off") == 0)
        return CmdNightOff();
    if (strcmp(argv[1], "set-screen") == 0 && argc >= 3)
        return CmdSetScreen(atoi(argv[2]));
    if (strcmp(argv[1], "set-kbd") == 0 && argc >= 3)
        return CmdSetKbd(atoi(argv[2]));
    if (strcmp(argv[1], "reset-bias") == 0)
        return CmdResetBias();
    if (strcmp(argv[1], "install-service") == 0)
        return CmdInstallService();
    if (strcmp(argv[1], "uninstall-service") == 0)
        return CmdUninstallService();

    fprintf(stderr, "Usage: aurora-auto-light.exe status | once [--dry-run] [--no-screen] [--no-kbd] | run [--interval-ms N] | night-on | night-off | set-screen <0..100> | set-kbd <0..255> | reset-bias | install-service | uninstall-service\n");
    return 1;
}
