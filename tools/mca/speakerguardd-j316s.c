/* SPDX-License-Identifier: MIT */
/*
 * speakerguardd-j316s: Windows ARM64 speaker protection lease daemon for
 * MacBook Pro 16" M1 Pro (J316s / T6000, 6x TAS2764/SN012776).
 *
 * Keeps AppleMcaAudio's in-kernel 2-way crossover + thermal supervisor
 * interlock armed with a 250 ms monotonic lease (renewed every 100 ms).
 * If this process exits, crashes, hangs, or fails any safety check, the
 * kernel immediately snaps hardware attenuation back to <= -20.0 dB.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "AppleMcaIoctl.h"

#define SGV2_SERVICE_NAME        L"SpeakerGuardJ316s"
#define SGV2_DEFAULT_CEILING_CDB (-600)  /* -6.0 dB */
#define SGV2_MIN_CEILING_CDB     (-2000) /* -20.0 dB */
#define SGV2_MAX_CEILING_CDB     (-300)  /* -3.0 dB hard cap */
#define SGV2_LEASE_MS            250u
#define SGV2_RENEW_INTERVAL_MS   100u
#define SGV2_PROFILE_CRC_J316S   0x4A333136u /* "J316" */

static const GUID kGuidMcaDevInterface = {
    0x6c1f37e0, 0x2c9a, 0x4b3e, {0x9d, 0x1a, 0x51, 0xa4, 0xe0, 0xc6, 0xa5, 0x01}
};

static volatile LONG gStopRequested = 0;
static LONG gTargetCeilingCdb = SGV2_DEFAULT_CEILING_CDB;
static int gServiceMode = 0;
static SERVICE_STATUS_HANDLE gSvcHandle = NULL;
static SERVICE_STATUS gSvcStatus;

static void log_msg(const char *msg)
{
    if (!gServiceMode) {
        fprintf(stdout, "[speakerguardd-j316s] %s\n", msg);
        fflush(stdout);
    }
}

static BOOL WINAPI console_ctrl_handler(DWORD type)
{
    (void)type;
    InterlockedExchange(&gStopRequested, 1);
    return TRUE;
}

static void report_svc_state(DWORD state, DWORD exit_code, DWORD wait_hint)
{
    if (gSvcHandle == NULL) {
        return;
    }
    gSvcStatus.dwCurrentState = state;
    gSvcStatus.dwWin32ExitCode = exit_code;
    gSvcStatus.dwWaitHint = wait_hint;
    gSvcStatus.dwControlsAccepted = (state == SERVICE_RUNNING)
                                        ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN)
                                        : 0;
    SetServiceStatus(gSvcHandle, &gSvcStatus);
}

static void WINAPI svc_ctrl_handler(DWORD ctrl)
{
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
        report_svc_state(SERVICE_STOP_PENDING, NO_ERROR, 2000);
        InterlockedExchange(&gStopRequested, 1);
    }
}

static HANDLE open_mca_rw(void)
{
    HDEVINFO set = SetupDiGetClassDevsW(&kGuidMcaDevInterface, NULL, NULL,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) {
        return INVALID_HANDLE_VALUE;
    }
    SP_DEVICE_INTERFACE_DATA ifdata;
    ifdata.cbSize = sizeof(ifdata);
    if (!SetupDiEnumDeviceInterfaces(set, NULL, &kGuidMcaDevInterface, 0, &ifdata)) {
        SetupDiDestroyDeviceInfoList(set);
        return INVALID_HANDLE_VALUE;
    }
    BYTE buf[1024];
    PSP_DEVICE_INTERFACE_DETAIL_DATA_W detail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)buf;
    detail->cbSize = sizeof(*detail);
    DWORD req = 0;
    if (!SetupDiGetDeviceInterfaceDetailW(set, &ifdata, detail, sizeof(buf), &req, NULL)) {
        SetupDiDestroyDeviceInfoList(set);
        return INVALID_HANDLE_VALUE;
    }
    HANDLE h = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    SetupDiDestroyDeviceInfoList(set);
    return h;
}

static int acquire_and_provision(HANDLE hMca)
{
    NTASI_MCA_SGV2_INFO info;
    NTASI_MCA_SGV2_PROFILE_PROVISION prov;
    NTASI_MCA_SGV2_CROSSOVER_REQ xreq;
    DWORD got = 0;
    char msg[256];

    memset(&info, 0, sizeof(info));
    if (!DeviceIoControl(hMca, IOCTL_NTASI_MCA_SGV2_GET_INFO, NULL, 0,
                         &info, sizeof(info), &got, NULL)) {
        return -1;
    }
    if (!info.BoardValid || strncmp((const char *)info.Board, "j316s", 5) != 0) {
        snprintf(msg, sizeof(msg), "Refusing non-j316s board: '%.8s'",
                 (const char *)info.Board);
        log_msg(msg);
        return -2;
    }
    if (info.AmpCount != 6u || info.AmpProbeMask != 0x3Fu || info.HardFaultLatched) {
        snprintf(msg, sizeof(msg),
                 "Hardware not healthy: amps=%lu mask=0x%lX fault=%lu",
                 info.AmpCount, info.AmpProbeMask, info.HardFaultLatched);
        log_msg(msg);
        return -3;
    }

    if (!DeviceIoControl(hMca, IOCTL_NTASI_MCA_SGV2_ACQUIRE, NULL, 0,
                         NULL, 0, &got, NULL)) {
        snprintf(msg, sizeof(msg), "SGV2_ACQUIRE failed: %lu", GetLastError());
        log_msg(msg);
        return -4;
    }

    memset(&prov, 0, sizeof(prov));
    prov.Version = NTASI_MCA_SGV2_VERSION;
    prov.Size = sizeof(prov);
    memcpy(prov.Board, "j316s\0\0\0", NTASI_MCA_SGV2_BOARD_LEN);
    prov.ParamsCrc = SGV2_PROFILE_CRC_J316S;
    prov.UnitKind = NTASI_MCA_SGV2_UNIT_SPP3;
    prov.Channels = 6u;
    prov.SampleRate = 48000u;
    if (!DeviceIoControl(hMca, IOCTL_NTASI_MCA_SGV2_PROVISION_PROFILE,
                         &prov, sizeof(prov), NULL, 0, &got, NULL)) {
        snprintf(msg, sizeof(msg), "SGV2_PROVISION_PROFILE failed: %lu", GetLastError());
        log_msg(msg);
        return -5;
    }

    memset(&xreq, 0, sizeof(xreq));
    xreq.Version = NTASI_MCA_SGV2_VERSION;
    xreq.Size = sizeof(xreq);
    xreq.Declared = 1u;
    if (!DeviceIoControl(hMca, IOCTL_NTASI_MCA_SGV2_SET_CROSSOVER,
                         &xreq, sizeof(xreq), NULL, 0, &got, NULL)) {
        snprintf(msg, sizeof(msg), "SGV2_SET_CROSSOVER failed: %lu", GetLastError());
        log_msg(msg);
        return -6;
    }

    snprintf(msg, sizeof(msg),
             "Acquired j316s interlock; target ceiling=%ld cdB (%.1f dB)",
             gTargetCeilingCdb, (double)gTargetCeilingCdb / 100.0);
    log_msg(msg);
    return 0;
}

static int run_loop(void)
{
    HANDLE hMca = INVALID_HANDLE_VALUE;
    LONG current_cdb = SGV2_MIN_CEILING_CDB;
    int ramp_logged = 0;

    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

    while (!InterlockedCompareExchange(&gStopRequested, 0, 0)) {
        if (hMca == INVALID_HANDLE_VALUE) {
            hMca = open_mca_rw();
            if (hMca == INVALID_HANDLE_VALUE) {
                Sleep(500);
                continue;
            }
            if (acquire_and_provision(hMca) != 0) {
                CloseHandle(hMca);
                hMca = INVALID_HANDLE_VALUE;
                Sleep(1000);
                continue;
            }
            current_cdb = SGV2_MIN_CEILING_CDB;
            ramp_logged = 0;
        }

        NTASI_MCA_SAFETY_IOCTL_REPORT srep;
        DWORD got = 0;
        memset(&srep, 0, sizeof(srep));
        if (!DeviceIoControl(hMca, IOCTL_NTASI_MCA_GET_SAFETY_REPORT, NULL, 0,
                             &srep, sizeof(srep), &got, NULL)) {
            DWORD err = GetLastError();
            if (err == ERROR_DEVICE_NOT_CONNECTED || err == ERROR_FILE_NOT_FOUND ||
                err == ERROR_INVALID_HANDLE) {
                CloseHandle(hMca);
                hMca = INVALID_HANDLE_VALUE;
                Sleep(500);
                continue;
            }
            current_cdb = SGV2_MIN_CEILING_CDB;
            Sleep(SGV2_RENEW_INTERVAL_MS);
            continue;
        }

        if (!srep.Armed || srep.Tripped || srep.TripMask != 0u) {
            DWORD ignored = 0;
            DeviceIoControl(hMca, IOCTL_NTASI_MCA_SGV2_RELEASE_LEASE,
                            NULL, 0, NULL, 0, &ignored, NULL);
            current_cdb = SGV2_MIN_CEILING_CDB;
            Sleep(250);
            continue;
        }

        if (!srep.SenseProven) {
            current_cdb = SGV2_MIN_CEILING_CDB;
            ramp_logged = 0;
        } else {
            LONG next = current_cdb + 500; /* ramp 5 dB per 100 ms tick */
            if (next > gTargetCeilingCdb) {
                next = gTargetCeilingCdb;
            }
            current_cdb = next;
        }

        NTASI_MCA_SGV2_LEASE_REQ lreq;
        NTASI_MCA_SGV2_LEASE_RESP lresp;
        memset(&lreq, 0, sizeof(lreq));
        memset(&lresp, 0, sizeof(lresp));
        lreq.Version = NTASI_MCA_SGV2_VERSION;
        lreq.Size = sizeof(lreq);
        lreq.LeaseMs = SGV2_LEASE_MS;
        lreq.Flags = NTASI_MCA_SGV2_LEASE_FLAG_AUDIBLE;
        lreq.ParamsCrc = SGV2_PROFILE_CRC_J316S;
        lreq.CeilingCentiDb = current_cdb;

        if (!DeviceIoControl(hMca, IOCTL_NTASI_MCA_SGV2_RENEW_LEASE,
                             &lreq, sizeof(lreq), &lresp, sizeof(lresp), &got, NULL)) {
            DWORD err = GetLastError();
            current_cdb = SGV2_MIN_CEILING_CDB;
            ramp_logged = 0;
            if (err == ERROR_SEM_TIMEOUT || err == ERROR_TIMEOUT) {
                /* Expected first-renew failure after lapse/resume; re-acquire cleanly. */
                Sleep(SGV2_RENEW_INTERVAL_MS);
                continue;
            }
            CloseHandle(hMca);
            hMca = INVALID_HANDLE_VALUE;
            Sleep(500);
            continue;
        }

        if (srep.SenseProven && current_cdb == gTargetCeilingCdb && !ramp_logged) {
            char msg[160];
            snprintf(msg, sizeof(msg),
                     "Lease active: SenseProven=1 requested=%ld cdB active=%ld cdB rem=%lums",
                     current_cdb, lresp.ActiveCeilingCentiDb, lresp.LeaseRemainingMs);
            log_msg(msg);
            ramp_logged = 1;
        }

        Sleep(SGV2_RENEW_INTERVAL_MS);
    }

    if (hMca != INVALID_HANDLE_VALUE) {
        DWORD got = 0;
        DeviceIoControl(hMca, IOCTL_NTASI_MCA_SGV2_RELEASE_LEASE,
                        NULL, 0, NULL, 0, &got, NULL);
        CloseHandle(hMca);
        log_msg("Released lease and closed handle cleanly.");
    }
    return 0;
}

static void WINAPI svc_main(DWORD argc, LPWSTR *argv)
{
    (void)argc;
    (void)argv;
    gSvcHandle = RegisterServiceCtrlHandlerW(SGV2_SERVICE_NAME, svc_ctrl_handler);
    if (gSvcHandle == NULL) {
        return;
    }
    memset(&gSvcStatus, 0, sizeof(gSvcStatus));
    gSvcStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    report_svc_state(SERVICE_RUNNING, NO_ERROR, 0);
    run_loop();
    report_svc_state(SERVICE_STOPPED, NO_ERROR, 0);
}

static void parse_args(int argc, wchar_t **argv)
{
    for (int i = 1; i < argc; i++) {
        if (wcscmp(argv[i], L"--service") == 0) {
            gServiceMode = 1;
        } else if (wcscmp(argv[i], L"--console") == 0) {
            gServiceMode = 0;
        } else if (wcscmp(argv[i], L"--ceiling-cdb") == 0 && i + 1 < argc) {
            LONG val = _wtol(argv[++i]);
            if (val < SGV2_MIN_CEILING_CDB) val = SGV2_MIN_CEILING_CDB;
            if (val > SGV2_MAX_CEILING_CDB) val = SGV2_MAX_CEILING_CDB;
            gTargetCeilingCdb = val;
        }
    }
}

int wmain(int argc, wchar_t **argv)
{
    parse_args(argc, argv);
    if (gServiceMode) {
        SERVICE_TABLE_ENTRYW table[] = {
            { (LPWSTR)SGV2_SERVICE_NAME, svc_main },
            { NULL, NULL }
        };
        if (!StartServiceCtrlDispatcherW(table)) {
            return 1;
        }
        return 0;
    }
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);
    return run_loop();
}
