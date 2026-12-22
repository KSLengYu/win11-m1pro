/* SPDX-License-Identifier: MIT */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <propsys.h>
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "AppleMcaIoctl.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const GUID kGuidMcaDevInterface = {
    0x6c1f37e0, 0x2c9a, 0x4b3e, {0x9d, 0x1a, 0x51, 0xa4, 0xe0, 0xc6, 0xa5, 0x01}
};
static const CLSID kClsidMMDeviceEnumerator = {
    0xbcde0395, 0xe52f, 0x467c, {0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e}
};
static const IID kIidIMMDeviceEnumerator = {
    0xa95664d2, 0x9614, 0x4f35, {0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6}
};
static const IID kIidIAudioClient = {
    0x1cb9ad4c, 0xdbfa, 0x4c32, {0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2}
};
static const IID kIidIAudioRenderClient = {
    0xf294acfc, 0x3146, 0x4483, {0xa7, 0xbf, 0xad, 0xdc, 0xa7, 0xc2, 0x60, 0xe2}
};
static const IID kIidIAudioEndpointVolume = {
    0x5cdf2c82, 0x841e, 0x4546, {0x97, 0x22, 0x0c, 0xf7, 0x40, 0x78, 0x22, 0x9a}
};
static const GUID kSubtypePcm = {
    0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}
};
static const GUID kSubtypeFloat = {
    0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}
};
static const PROPERTYKEY kPkeyFriendlyName = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}},
    14
};

static int guid_eq(const GUID *a, const GUID *b)
{
    return memcmp(a, b, sizeof(GUID)) == 0;
}

static int format_is_float(const WAVEFORMATEX *wfx)
{
    if (wfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT)
        return 1;
    if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wfx->cbSize >= 22) {
        const WAVEFORMATEXTENSIBLE *ext = (const WAVEFORMATEXTENSIBLE *)wfx;
        if (guid_eq(&ext->SubFormat, &kSubtypeFloat))
            return 1;
    }
    return 0;
}

static HANDLE open_mca_device(void)
{
    HDEVINFO set = SetupDiGetClassDevsW(&kGuidMcaDevInterface, NULL, NULL,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) {
        printf("SetupDiGetClassDevsW failed: %lu\n", GetLastError());
        return INVALID_HANDLE_VALUE;
    }
    SP_DEVICE_INTERFACE_DATA ifdata;
    ifdata.cbSize = sizeof(ifdata);
    if (!SetupDiEnumDeviceInterfaces(set, NULL, &kGuidMcaDevInterface, 0, &ifdata)) {
        printf("No AppleMcaAudio interface found: %lu\n", GetLastError());
        SetupDiDestroyDeviceInfoList(set);
        return INVALID_HANDLE_VALUE;
    }
    BYTE buf[1024];
    PSP_DEVICE_INTERFACE_DETAIL_DATA_W detail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)buf;
    detail->cbSize = sizeof(*detail);
    DWORD req = 0;
    if (!SetupDiGetDeviceInterfaceDetailW(set, &ifdata, detail, sizeof(buf), &req, NULL)) {
        printf("SetupDiGetDeviceInterfaceDetailW failed: %lu\n", GetLastError());
        SetupDiDestroyDeviceInfoList(set);
        return INVALID_HANDLE_VALUE;
    }
    wprintf(L"MCA device: %s\n", detail->DevicePath);
    HANDLE h = CreateFileW(detail->DevicePath, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    SetupDiDestroyDeviceInfoList(set);
    return h;
}

static IMMDevice *find_mca_render_endpoint(IMMDeviceEnumerator *enumerator)
{
    IMMDeviceCollection *coll = NULL;
    IMMDevice *selected = NULL;
    HRESULT hr = IMMDeviceEnumerator_EnumAudioEndpoints(enumerator, eRender,
                                                        DEVICE_STATE_ACTIVE, &coll);
    if (SUCCEEDED(hr) && coll != NULL) {
        UINT count = 0;
        IMMDeviceCollection_GetCount(coll, &count);
        for (UINT i = 0; i < count; i++) {
            IMMDevice *dev = NULL;
            if (FAILED(IMMDeviceCollection_Item(coll, i, &dev)) || dev == NULL)
                continue;
            IPropertyStore *store = NULL;
            wchar_t name[512] = L"(unknown)";
            if (SUCCEEDED(IMMDevice_OpenPropertyStore(dev, STGM_READ, &store)) && store != NULL) {
                PROPVARIANT pv;
                PropVariantInit(&pv);
                if (SUCCEEDED(IPropertyStore_GetValue(store, &kPkeyFriendlyName, &pv)) &&
                    pv.vt == VT_LPWSTR && pv.pwszVal != NULL) {
                    wcsncpy(name, pv.pwszVal, 511);
                    name[511] = L'\0';
                }
                PropVariantClear(&pv);
                IPropertyStore_Release(store);
            }
            if (selected == NULL && (wcsstr(name, L"Apple") != NULL || wcsstr(name, L"MCA") != NULL)) {
                selected = dev;
                IMMDevice_AddRef(selected);
                wprintf(L"Selected render endpoint: %s\n", name);
            }
            IMMDevice_Release(dev);
        }
        IMMDeviceCollection_Release(coll);
    }
    if (selected == NULL) {
        hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(enumerator, eRender, eConsole, &selected);
        if (FAILED(hr) || selected == NULL) {
            printf("GetDefaultAudioEndpoint failed: 0x%08lX\n", (unsigned long)hr);
            return NULL;
        }
    }
    return selected;
}

static double cosine_env(double t_ms, double start_ms, double end_ms, double fade_ms)
{
    if (t_ms < start_ms || t_ms >= end_ms)
        return 0.0;
    double dt_in = t_ms - start_ms;
    double dt_out = end_ms - t_ms;
    double env = 1.0;
    if (dt_in < fade_ms)
        env = 0.5 * (1.0 - cos(M_PI * dt_in / fade_ms));
    else if (dt_out < fade_ms)
        env = 0.5 * (1.0 - cos(M_PI * dt_out / fade_ms));
    return env;
}

static void fill_chime(BYTE *buf, UINT32 frames, const WAVEFORMATEX *wfx, uint64_t *cursor)
{
    UINT16 ch = wfx->nChannels;
    UINT16 bits = wfx->wBitsPerSample;
    UINT32 rate = wfx->nSamplesPerSec;
    int is_flt = format_is_float(wfx);
    const double amp = 0.707; /* -3 dBFS digital, hardware clamped <= -20 dB */

    for (UINT32 f = 0; f < frames; f++) {
        double t_sec = (double)(*cursor) / (double)rate;
        double t_ms = t_sec * 1000.0;
        (*cursor)++;

        double l = 0.0, r = 0.0;
        if (t_ms >= 0.0 && t_ms < 900.0) {
            l = amp * cosine_env(t_ms, 0.0, 900.0, 25.0) * sin(2.0 * M_PI * 880.0 * t_sec);
        } else if (t_ms >= 1050.0 && t_ms < 1950.0) {
            r = amp * cosine_env(t_ms, 1050.0, 1950.0, 25.0) * sin(2.0 * M_PI * 1174.66 * t_sec);
        } else if (t_ms >= 2100.0 && t_ms < 2850.0) {
            double v = amp * cosine_env(t_ms, 2100.0, 2850.0, 25.0) * sin(2.0 * M_PI * 1000.0 * t_sec);
            l = v;
            r = v;
        }

        for (UINT16 c = 0; c < ch; c++) {
            double s = (c == 0) ? l : ((c == 1) ? r : 0.0);
            if (is_flt && bits == 32) {
                float v = (float)s;
                memcpy(buf + (f * ch + c) * 4, &v, 4);
            } else if (!is_flt && bits == 32) {
                int32_t v = (s == 0.0) ? 0 : ((int32_t)llround(s * 8388607.0) << 8);
                memcpy(buf + (f * ch + c) * 4, &v, 4);
            } else if (!is_flt && bits == 16) {
                int16_t v = (s == 0.0) ? 0 : (int16_t)llround(s * 32767.0);
                memcpy(buf + (f * ch + c) * 2, &v, 2);
            } else {
                memset(buf + (f * ch + c) * (bits / 8), 0, bits / 8);
            }
        }
    }
}

static int sample_state(HANDLE hMca, const char *label, int verbose,
                        NTASI_MCA_SAFETY_IOCTL_REPORT *out_srep,
                        NTASI_MCA_TELEMETRY_REPORT *out_tel,
                        NTASI_MCA_SGV2_INFO *out_sgv2)
{
    DWORD got = 0;
    memset(out_srep, 0, sizeof(*out_srep));
    memset(out_tel, 0, sizeof(*out_tel));
    memset(out_sgv2, 0, sizeof(*out_sgv2));

    if (!DeviceIoControl(hMca, IOCTL_NTASI_MCA_GET_SAFETY_REPORT, NULL, 0,
                         out_srep, sizeof(*out_srep), &got, NULL)) {
        printf("[%s] GET_SAFETY_REPORT failed: %lu\n", label, GetLastError());
        return -1;
    }
    if (!DeviceIoControl(hMca, IOCTL_NTASI_MCA_REFRESH_AMP_STATE, NULL, 0,
                         out_tel, sizeof(*out_tel), &got, NULL)) {
        printf("[%s] REFRESH_AMP_STATE failed: %lu\n", label, GetLastError());
        return -1;
    }
    if (!DeviceIoControl(hMca, IOCTL_NTASI_MCA_SGV2_GET_INFO, NULL, 0,
                         out_sgv2, sizeof(*out_sgv2), &got, NULL)) {
        printf("[%s] SGV2_GET_INFO failed: %lu\n", label, GetLastError());
        return -1;
    }

    int abort_flag = 0;
    if (out_srep->Tripped || out_srep->TripMask != 0)
        abort_flag |= 1;
    for (int i = 0; i < (int)NTASI_MCA_AMP_COUNT; i++) {
        if ((out_tel->AmpLatchedFault[i] & 0xF7u) != 0)
            abort_flag |= 2;
        if (out_tel->AmpDvcReadback[i] < 40u)
            abort_flag |= 4;
    }

    if (verbose || abort_flag) {
        printf("\n[%s] Active=%lu PortConn=%lu Verdict=%lu BaseDvc=%lu Armed=%u Tripped=%u TripMask=0x%08lX SenseProven=%u LiveMask=0x%lX Blocks=%llu Frames=%llu Underruns=%lu AuthDenied=%lu\n",
               label, out_sgv2->AmpsOutputActive, out_sgv2->RenderPortConnected,
               out_srep->Verdict, out_srep->BaseDvc, out_srep->Armed,
               out_srep->Tripped, out_srep->TripMask, out_srep->SenseProven,
               out_srep->SenseEverLiveMask, (unsigned long long)out_srep->BlocksSeen,
               (unsigned long long)out_sgv2->RenderFramesWritten,
               out_sgv2->RenderUnderruns, out_sgv2->RenderAuthDenied);
        for (int i = 0; i < (int)NTASI_MCA_AMP_COUNT; i++) {
            printf("  Amp[%d]: HwDvc=%u SupDvc=%u Fault=0x%02X TempRaw=%u V=%ldmV I=%ldmA Pwr=%ldmW Coil=%ldmC Mag=%ldmC Gain=%ldmdB\n",
                   i, out_tel->AmpDvcReadback[i], out_srep->Dvc[i],
                   out_tel->AmpLatchedFault[i], out_tel->AmpTemp[i],
                   out_srep->MeanAbsVoltageMv[i], out_srep->MeanAbsCurrentMa[i],
                   out_srep->PowerMilliW[i], out_srep->CoilMilliDegC[i],
                   out_srep->MagnetMilliDegC[i], out_srep->GainMilliDb[i]);
        }
        NTASI_MCA_DIAG_REPORT diag;
        DWORD dgot = 0;
        if (DeviceIoControl(hMca, IOCTL_NTASI_MCA_GET_DIAG_REPORT, NULL, 0,
                            &diag, sizeof(diag), &dgot, NULL)) {
            printf("  DIAG: Mode=%lu SenseCl=%lu SenseSg=0x%lX SenseSel=0x%lX DartErr=0x%lX,0x%lX DartTcr=0x%lX,0x%lX DartStren=0x%lX,0x%lX\n",
                   diag.SenseUseRxb, diag.SenseCluster, diag.SenseSyncgenStatus, diag.SenseSyncgenMclkSel,
                   diag.DartError[0], diag.DartError[1],
                   diag.DartTcr[0], diag.DartTcr[1], diag.DartStren[0], diag.DartStren[1]);
            printf("  DIAG: AmpRegs Pwr=[%02X,%02X,%02X,%02X,%02X,%02X] Cfg4=[%02X,%02X,%02X,%02X,%02X,%02X] Cfg5=[%02X,%02X,%02X,%02X,%02X,%02X] Cfg6=[%02X,%02X,%02X,%02X,%02X,%02X]\n",
                   diag.AmpPwrCtrl[0], diag.AmpPwrCtrl[1], diag.AmpPwrCtrl[2],
                   diag.AmpPwrCtrl[3], diag.AmpPwrCtrl[4], diag.AmpPwrCtrl[5],
                   diag.AmpTdmCfg4[0], diag.AmpTdmCfg4[1], diag.AmpTdmCfg4[2],
                   diag.AmpTdmCfg4[3], diag.AmpTdmCfg4[4], diag.AmpTdmCfg4[5],
                   diag.AmpTdmCfg5[0], diag.AmpTdmCfg5[1], diag.AmpTdmCfg5[2],
                   diag.AmpTdmCfg5[3], diag.AmpTdmCfg5[4], diag.AmpTdmCfg5[5],
                   diag.AmpTdmCfg6[0], diag.AmpTdmCfg6[1], diag.AmpTdmCfg6[2],
                   diag.AmpTdmCfg6[3], diag.AmpTdmCfg6[4], diag.AmpTdmCfg6[5]);
            printf("  DIAG: Mca0(St=0x%lX Sg=0x%lX Sel=0x%lX PEn=0x%lX PClk=0x%lX PDat=0x%lX) Mca1(PEn=0x%lX PClk=0x%lX PDat=0x%lX)\n",
                   diag.Mca0Status, diag.Mca0SyncgenStatus, diag.Mca0SyncgenMclkSel,
                   diag.Mca0PortEnables, diag.Mca0PortClockSel, diag.Mca0PortDataSel,
                   diag.Mca1PortEnables, diag.Mca1PortClockSel, diag.Mca1PortDataSel);
            printf("  DIAG: TxS(St=0x%lX Cfg=0x%lX) RxS(Off=0x%lX St=0x%lX Port=0x%lX Cfg=0x%lX) SwAdap(A=0x%lX B=0x%lX)\n",
                   diag.TxSerdesStatus, diag.TxSerdesConf,
                   diag.RxSerdesOffset, diag.RxSerdesStatus, diag.RxSerdesPort, diag.RxSerdesConf,
                   diag.SwitchAdapterA0, diag.SwitchAdapterB0);
            printf("  DIAG: AdmacTx(ch=%lu D=0x%lX R=0x%lX I=0x%lX) AdmacRx(ch=%lu D=0x%lX R=0x%lX Res=0x%lX I=0x%lX)\n",
                   diag.AdmacTxChan, diag.AdmacTxDescRing, diag.AdmacTxReportRing, diag.AdmacTxIntStatus,
                   diag.AdmacRxChan, diag.AdmacRxDescRing, diag.AdmacRxReportRing, diag.AdmacRxResidue, diag.AdmacRxIntStatus);
            printf("  DIAG: SenseNZ=%lu SensePeak=%lu Preview=[%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld]\n",
                   diag.SenseNonZeroCount, diag.SensePeakAbs,
                   diag.SensePreview[0], diag.SensePreview[1], diag.SensePreview[2], diag.SensePreview[3],
                   diag.SensePreview[4], diag.SensePreview[5], diag.SensePreview[6], diag.SensePreview[7],
                   diag.SensePreview[8], diag.SensePreview[9], diag.SensePreview[10], diag.SensePreview[11]);
            if (strcmp(label, "POST-STOP+300ms") == 0) {
                printf("  ADT: mca0a=[0x%lX,0x%lX,0x%lX,0x%lX] mca0b=[0x%lX,0x%lX,0x%lX,0x%lX]\n",
                       diag.AdtMca0aDma[0], diag.AdtMca0aDma[1], diag.AdtMca0aDma[2], diag.AdtMca0aDma[3],
                       diag.AdtMca0bDma[0], diag.AdtMca0bDma[1], diag.AdtMca0bDma[2], diag.AdtMca0bDma[3]);
                printf("  GPIO_PERIPH!=0:");
                int shown = 0;
                for (int g = 0; g < (int)NTASI_MCA_DIAG_GPIO_COUNT; g++) {
                    ULONG v = diag.GpioApSnapshot[g];
                    if ((v & 0x60u) != 0u) {
                        printf(" %d=0x%lX", g, v);
                        shown++;
                    }
                }
                if (!shown) printf(" (none)");
                printf("\n");
            }
        } else {
            printf("  DIAG: GET_DIAG_REPORT failed: %lu\n", GetLastError());
        }
    }
    return abort_flag;
}

int wmain(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);

    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        printf("CoInitializeEx failed: 0x%08lX\n", (unsigned long)hr);
        return 1;
    }
    HANDLE hMca = open_mca_device();
    if (hMca == INVALID_HANDLE_VALUE) {
        CoUninitialize();
        return 1;
    }

    IMMDeviceEnumerator *enumerator = NULL;
    hr = CoCreateInstance(&kClsidMMDeviceEnumerator, NULL, CLSCTX_ALL,
                          &kIidIMMDeviceEnumerator, (void **)&enumerator);
    if (FAILED(hr) || enumerator == NULL) {
        printf("CoCreateInstance failed: 0x%08lX\n", (unsigned long)hr);
        CloseHandle(hMca);
        CoUninitialize();
        return 1;
    }
    IMMDevice *endpoint = find_mca_render_endpoint(enumerator);
    if (endpoint == NULL) {
        IMMDeviceEnumerator_Release(enumerator);
        CloseHandle(hMca);
        CoUninitialize();
        return 1;
    }

    IAudioEndpointVolume *vol = NULL;
    if (SUCCEEDED(IMMDevice_Activate(endpoint, &kIidIAudioEndpointVolume, CLSCTX_ALL,
                                     NULL, (void **)&vol)) && vol != NULL) {
        IAudioEndpointVolume_SetMute(vol, FALSE, NULL);
        IAudioEndpointVolume_SetMasterVolumeLevelScalar(vol, 0.75f, NULL);
        IAudioEndpointVolume_Release(vol);
        printf("Endpoint volume set to 0.75, unmuted (hardware clamped DVC>=40 / -20 dB)\n");
    }

    IAudioClient *client = NULL;
    IAudioRenderClient *render = NULL;
    WAVEFORMATEX *mix = NULL;
    WAVEFORMATEXTENSIBLE excl_fmt;
    const WAVEFORMATEX *active_fmt = NULL;
    HANDLE hEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    int exclusive = 0;

    memset(&excl_fmt, 0, sizeof(excl_fmt));
    excl_fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    excl_fmt.Format.nChannels = 2;
    excl_fmt.Format.nSamplesPerSec = 48000;
    excl_fmt.Format.wBitsPerSample = 32;
    excl_fmt.Format.nBlockAlign = 8;
    excl_fmt.Format.nAvgBytesPerSec = 48000 * 8;
    excl_fmt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    excl_fmt.Samples.wValidBitsPerSample = 24;
    excl_fmt.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    excl_fmt.SubFormat = kSubtypePcm;

    hr = IMMDevice_Activate(endpoint, &kIidIAudioClient, CLSCTX_ALL, NULL, (void **)&client);
    if (FAILED(hr) || client == NULL) {
        printf("Activate IAudioClient failed: 0x%08lX\n", (unsigned long)hr);
        return 1;
    }
    if (SUCCEEDED(IAudioClient_IsFormatSupported(client, AUDCLNT_SHAREMODE_EXCLUSIVE,
                                                 &excl_fmt.Format, NULL)) && hEvent != NULL) {
        REFERENCE_TIME hns = 200000;
        hr = IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_EXCLUSIVE,
                                     AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                     hns, hns, &excl_fmt.Format, NULL);
        if (SUCCEEDED(hr) && SUCCEEDED(IAudioClient_SetEventHandle(client, hEvent))) {
            exclusive = 1;
            active_fmt = &excl_fmt.Format;
            printf("Mode: EXCLUSIVE 2ch 48kHz 24-in-32 PCM\n");
        }
    }
    if (!exclusive) {
        IAudioClient_Release(client);
        client = NULL;
        hr = IMMDevice_Activate(endpoint, &kIidIAudioClient, CLSCTX_ALL, NULL, (void **)&client);
        if (FAILED(hr) || FAILED(IAudioClient_GetMixFormat(client, &mix)) ||
            FAILED(IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED, 0,
                                           1000000, 0, mix, NULL))) {
            printf("SHARED mode init failed: 0x%08lX\n", (unsigned long)hr);
            return 1;
        }
        active_fmt = mix;
        printf("Mode: SHARED %u ch %lu Hz %u bits float=%d\n",
               mix->nChannels, (unsigned long)mix->nSamplesPerSec,
               mix->wBitsPerSample, format_is_float(mix));
    }

    UINT32 buffer_frames = 0;
    IAudioClient_GetBufferSize(client, &buffer_frames);
    hr = IAudioClient_GetService(client, &kIidIAudioRenderClient, (void **)&render);
    if (FAILED(hr) || render == NULL) {
        printf("GetService(IAudioRenderClient) failed: 0x%08lX\n", (unsigned long)hr);
        return 1;
    }

    NTASI_MCA_SAFETY_IOCTL_REPORT srep;
    NTASI_MCA_TELEMETRY_REPORT tel;
    NTASI_MCA_SGV2_INFO sgv2;
    if (sample_state(hMca, "PRE", 1, &srep, &tel, &sgv2) != 0) {
        printf("ABORT: pre-flight safety check failed\n");
        return 10;
    }

    uint64_t cursor = 0;
    BYTE *data = NULL;
    if (SUCCEEDED(IAudioRenderClient_GetBuffer(render, buffer_frames, &data))) {
        fill_chime(data, buffer_frames, active_fmt, &cursor);
        IAudioRenderClient_ReleaseBuffer(render, buffer_frames, 0);
    }

    hr = IAudioClient_Start(client);
    if (FAILED(hr)) {
        printf("IAudioClient_Start failed: 0x%08lX\n", (unsigned long)hr);
        return 1;
    }

    ULONGLONG t0 = GetTickCount64();
    ULONGLONG last_poll = 0;
    int did_left = 0, did_right = 0, did_stereo = 0;
    int aborted = 0;
    ULONG seen_live_mask = 0;
    int seen_proven = 0;

    while (1) {
        if (exclusive) {
            WaitForSingleObject(hEvent, 15);
            if (SUCCEEDED(IAudioRenderClient_GetBuffer(render, buffer_frames, &data))) {
                fill_chime(data, buffer_frames, active_fmt, &cursor);
                IAudioRenderClient_ReleaseBuffer(render, buffer_frames, 0);
            }
        } else {
            Sleep(5);
            UINT32 pad = 0;
            if (SUCCEEDED(IAudioClient_GetCurrentPadding(client, &pad)) && pad < buffer_frames) {
                UINT32 avail = buffer_frames - pad;
                if (SUCCEEDED(IAudioRenderClient_GetBuffer(render, avail, &data))) {
                    fill_chime(data, avail, active_fmt, &cursor);
                    IAudioRenderClient_ReleaseBuffer(render, avail, 0);
                }
            }
        }

        ULONGLONG elapsed = GetTickCount64() - t0;
        const char *label = NULL;
        int verbose = 0;
        if (!did_left && elapsed >= 650) {
            did_left = 1; label = "LEFT-880Hz@650ms"; verbose = 1;
        } else if (!did_right && elapsed >= 1700) {
            did_right = 1; label = "RIGHT-1175Hz@1700ms"; verbose = 1;
        } else if (!did_stereo && elapsed >= 2650) {
            did_stereo = 1; label = "STEREO-1000Hz@2650ms"; verbose = 1;
        }

        if (verbose || (elapsed - last_poll) >= 15) {
            last_poll = elapsed;
            int rc = sample_state(hMca, label ? label : "ABORT-CHECK", verbose,
                                  &srep, &tel, &sgv2);
            seen_live_mask |= srep.SenseEverLiveMask;
            if (srep.SenseProven)
                seen_proven = 1;
            if (rc != 0) {
                printf("EMERGENCY ABORT rc=%d at t=%llums\n", rc, (unsigned long long)elapsed);
                aborted = 1;
                break;
            }
        }

        if (elapsed >= 2900)
            break;
    }

    IAudioClient_Stop(client);
    IAudioRenderClient_Release(render);
    if (mix) CoTaskMemFree(mix);
    IAudioClient_Release(client);
    if (hEvent) CloseHandle(hEvent);

    Sleep(300);
    int post_rc = sample_state(hMca, "POST-STOP+300ms", 1, &srep, &tel, &sgv2);
    seen_live_mask |= srep.SenseEverLiveMask;
    if (srep.SenseProven)
        seen_proven = 1;

    IMMDevice_Release(endpoint);
    IMMDeviceEnumerator_Release(enumerator);
    CloseHandle(hMca);
    CoUninitialize();

    if (aborted || post_rc != 0) {
        printf("\nRESULT: ABORTED (aborted=%d post_rc=%d)\n", aborted, post_rc);
        return 10;
    }
    if (sgv2.AmpsOutputActive != 0 || sgv2.RenderPortConnected != 0) {
        printf("\nRESULT: FAIL post-stop still active (Active=%lu PortConn=%lu)\n",
               sgv2.AmpsOutputActive, sgv2.RenderPortConnected);
        return 11;
    }
    for (int i = 0; i < (int)NTASI_MCA_AMP_COUNT; i++) {
        if (tel.AmpDvcReadback[i] < 0xC8u) {
            printf("\nRESULT: FAIL post-stop amp[%d] DVC=%u (<0xC8)\n",
                   i, tel.AmpDvcReadback[i]);
            return 12;
        }
    }
    printf("\nSUMMARY: SeenLiveMask=0x%lX SenseProven=%d\n", seen_live_mask, seen_proven);
    if (seen_live_mask != 0x3Fu || !seen_proven) {
        printf("RESULT: FAIL I/V sense not proven on all 6 amps (mask=0x%lX)\n",
               seen_live_mask);
        return 13;
    }
    printf("RESULT: PASS\n");
    return 0;
}
