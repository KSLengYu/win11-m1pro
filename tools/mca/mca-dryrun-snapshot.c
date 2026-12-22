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
    if (h == INVALID_HANDLE_VALUE) {
        printf("CreateFileW failed: %lu\n", GetLastError());
    }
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
        printf("Active render endpoints: %u\n", count);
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
            wprintf(L"  [%u] %s\n", i, name);
            if (selected == NULL && (wcsstr(name, L"Apple") != NULL || wcsstr(name, L"MCA") != NULL)) {
                selected = dev;
                IMMDevice_AddRef(selected);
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
        IPropertyStore *store = NULL;
        if (SUCCEEDED(IMMDevice_OpenPropertyStore(selected, STGM_READ, &store)) && store != NULL) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(IPropertyStore_GetValue(store, &kPkeyFriendlyName, &pv)) &&
                pv.vt == VT_LPWSTR && pv.pwszVal != NULL) {
                wprintf(L"Fallback default endpoint: %s\n", pv.pwszVal);
            }
            PropVariantClear(&pv);
            IPropertyStore_Release(store);
        }
    }
    return selected;
}

typedef enum {
    STIM_SILENCE = 0,
    STIM_LEFT    = 1,
    STIM_RIGHT   = 2
} stim_mode_t;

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

static void fill_stimulus(BYTE *buf, UINT32 frames, const WAVEFORMATEX *wfx,
                          stim_mode_t mode, uint64_t *frame_cursor)
{
    UINT16 ch = wfx->nChannels;
    UINT16 bits = wfx->wBitsPerSample;
    UINT32 rate = wfx->nSamplesPerSec;
    int is_flt = format_is_float(wfx);
    UINT32 bytes_total = frames * wfx->nBlockAlign;

    if (mode == STIM_SILENCE) {
        memset(buf, 0, bytes_total);
        *frame_cursor += frames;
        return;
    }

    for (UINT32 f = 0; f < frames; f++) {
        double phase = 2.0 * M_PI * 1000.0 * (double)(*frame_cursor) / (double)rate;
        double s = 0.5 * sin(phase); /* -6 dBFS 1 kHz */
        (*frame_cursor)++;

        for (UINT16 c = 0; c < ch; c++) {
            int active = (mode == STIM_LEFT && c == 0) || (mode == STIM_RIGHT && c == 1);
            if (is_flt && bits == 32) {
                float v = active ? (float)s : 0.0f;
                memcpy(buf + (f * ch + c) * 4, &v, 4);
            } else if (!is_flt && bits == 32) {
                int32_t v = active ? (int32_t)llround(s * 8388607.0) << 8 : 0;
                memcpy(buf + (f * ch + c) * 4, &v, 4);
            } else if (!is_flt && bits == 16) {
                int16_t v = active ? (int16_t)llround(s * 32767.0) : 0;
                memcpy(buf + (f * ch + c) * 2, &v, 2);
            } else {
                memset(buf + (f * ch + c) * (bits / 8), 0, bits / 8);
            }
        }
    }
}

static int run_capture_mode(HANDLE hMca, IMMDevice *endpoint, const wchar_t *out_dir,
                            const char *mode_name, stim_mode_t mode)
{
    IAudioClient *client = NULL;
    IAudioRenderClient *render = NULL;
    WAVEFORMATEX *mix = NULL;
    WAVEFORMATEXTENSIBLE excl_fmt;
    const WAVEFORMATEX *active_fmt = NULL;
    HANDLE hEvent = NULL;
    int exclusive = 0;
    UINT32 buffer_frames = 0;
    HRESULT hr;

    printf("\n--- Capture mode: %s ---\n", mode_name);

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

    hEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    REFERENCE_TIME hns = 200000; /* 20 ms */
    hr = IAudioClient_IsFormatSupported(client, AUDCLNT_SHAREMODE_EXCLUSIVE,
                                        &excl_fmt.Format, NULL);
    if (SUCCEEDED(hr) && hEvent != NULL) {
        hr = IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_EXCLUSIVE,
                                     AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                     hns, hns, &excl_fmt.Format, NULL);
        if (hr == (HRESULT)0x88890019L /* AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED */) {
            UINT32 aligned_frames = 0;
            if (SUCCEEDED(IAudioClient_GetBufferSize(client, &aligned_frames)) && aligned_frames > 0) {
                hns = (REFERENCE_TIME)((10000000.0 * aligned_frames / 48000.0) + 0.5);
                IAudioClient_Release(client);
                client = NULL;
                hr = IMMDevice_Activate(endpoint, &kIidIAudioClient, CLSCTX_ALL, NULL, (void **)&client);
                if (SUCCEEDED(hr) && client != NULL) {
                    hr = IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_EXCLUSIVE,
                                                 AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                                 hns, hns, &excl_fmt.Format, NULL);
                }
            }
        }
        if (SUCCEEDED(hr)) {
            hr = IAudioClient_SetEventHandle(client, hEvent);
            if (SUCCEEDED(hr)) {
                exclusive = 1;
                active_fmt = &excl_fmt.Format;
                printf("Mode: EXCLUSIVE (event-driven, 2ch 48kHz 24-in-32 PCM, hns=%lld)\n",
                       (long long)hns);
            } else {
                printf("EXCLUSIVE SetEventHandle failed: 0x%08lX\n", (unsigned long)hr);
            }
        } else {
            printf("EXCLUSIVE Initialize failed: 0x%08lX (falling back to SHARED)\n",
                   (unsigned long)hr);
        }
    } else {
        printf("EXCLUSIVE IsFormatSupported failed: 0x%08lX (falling back to SHARED)\n",
               (unsigned long)hr);
    }

    if (!exclusive) {
        if (client != NULL) {
            IAudioClient_Release(client);
            client = NULL;
        }
        hr = IMMDevice_Activate(endpoint, &kIidIAudioClient, CLSCTX_ALL, NULL, (void **)&client);
        if (FAILED(hr) || client == NULL) {
            printf("SHARED Activate failed: 0x%08lX\n", (unsigned long)hr);
            if (hEvent) CloseHandle(hEvent);
            return 1;
        }
        hr = IAudioClient_GetMixFormat(client, &mix);
        if (FAILED(hr) || mix == NULL) {
            printf("GetMixFormat failed: 0x%08lX\n", (unsigned long)hr);
            IAudioClient_Release(client);
            if (hEvent) CloseHandle(hEvent);
            return 1;
        }
        hr = IAudioClient_Initialize(client, AUDCLNT_SHAREMODE_SHARED, 0,
                                     1000000 /* 100 ms */, 0, mix, NULL);
        if (FAILED(hr)) {
            printf("SHARED Initialize failed: 0x%08lX\n", (unsigned long)hr);
            CoTaskMemFree(mix);
            IAudioClient_Release(client);
            if (hEvent) CloseHandle(hEvent);
            return 1;
        }
        active_fmt = mix;
        printf("Mode: SHARED (%u ch, %lu Hz, %u bits, float=%d)\n",
               mix->nChannels, (unsigned long)mix->nSamplesPerSec,
               mix->wBitsPerSample, format_is_float(mix));
    }

    hr = IAudioClient_GetBufferSize(client, &buffer_frames);
    if (FAILED(hr) || buffer_frames == 0) {
        printf("GetBufferSize failed: 0x%08lX\n", (unsigned long)hr);
        if (mix) CoTaskMemFree(mix);
        IAudioClient_Release(client);
        if (hEvent) CloseHandle(hEvent);
        return 1;
    }

    hr = IAudioClient_GetService(client, &kIidIAudioRenderClient, (void **)&render);
    if (FAILED(hr) || render == NULL) {
        printf("GetService(IAudioRenderClient) failed: 0x%08lX\n", (unsigned long)hr);
        if (mix) CoTaskMemFree(mix);
        IAudioClient_Release(client);
        if (hEvent) CloseHandle(hEvent);
        return 1;
    }

    uint64_t frame_cursor = 0;
    BYTE *data = NULL;
    hr = IAudioRenderClient_GetBuffer(render, buffer_frames, &data);
    if (FAILED(hr)) {
        printf("Initial GetBuffer failed: 0x%08lX\n", (unsigned long)hr);
        IAudioRenderClient_Release(render);
        if (mix) CoTaskMemFree(mix);
        IAudioClient_Release(client);
        if (hEvent) CloseHandle(hEvent);
        return 1;
    }
    fill_stimulus(data, buffer_frames, active_fmt, mode, &frame_cursor);
    IAudioRenderClient_ReleaseBuffer(render, buffer_frames, 0);

    hr = IAudioClient_Start(client);
    if (FAILED(hr)) {
        printf("IAudioClient_Start failed: 0x%08lX\n", (unsigned long)hr);
        IAudioRenderClient_Release(render);
        if (mix) CoTaskMemFree(mix);
        IAudioClient_Release(client);
        if (hEvent) CloseHandle(hEvent);
        return 1;
    }

    static NTASI_MCA_RENDER_SNAPSHOT snap;
    DWORD got = 0;
    ULONGLONG t0 = GetTickCount64();
    int armed = 0;
    int captured = 0;
    ULONGLONG arm_time = 0;

    while (1) {
        if (exclusive) {
            WaitForSingleObject(hEvent, 15);
            UINT32 avail = buffer_frames;
            if (SUCCEEDED(IAudioRenderClient_GetBuffer(render, avail, &data))) {
                fill_stimulus(data, avail, active_fmt, mode, &frame_cursor);
                IAudioRenderClient_ReleaseBuffer(render, avail, 0);
            }
        } else {
            Sleep(5);
            UINT32 pad = 0;
            if (SUCCEEDED(IAudioClient_GetCurrentPadding(client, &pad)) && pad < buffer_frames) {
                UINT32 avail = buffer_frames - pad;
                if (SUCCEEDED(IAudioRenderClient_GetBuffer(render, avail, &data))) {
                    fill_stimulus(data, avail, active_fmt, mode, &frame_cursor);
                    IAudioRenderClient_ReleaseBuffer(render, avail, 0);
                }
            }
        }

        ULONGLONG now = GetTickCount64();
        if (!armed && (now - t0) >= 180) {
            memset(&snap, 0, sizeof(snap));
            if (!DeviceIoControl(hMca, IOCTL_NTASI_MCA_ARM_RENDER_SNAPSHOT,
                                 NULL, 0, &snap, sizeof(snap), &got, NULL)) {
                printf("ARM_RENDER_SNAPSHOT failed: %lu\n", GetLastError());
                break;
            }
            armed = 1;
            arm_time = now;
        } else if (armed && (now - arm_time) >= 10) {
            memset(&snap, 0, sizeof(snap));
            if (!DeviceIoControl(hMca, IOCTL_NTASI_MCA_GET_RENDER_SNAPSHOT,
                                 NULL, 0, &snap, sizeof(snap), &got, NULL)) {
                printf("GET_RENDER_SNAPSHOT failed: %lu\n", GetLastError());
                break;
            }
            if (snap.Valid == 1) {
                captured = 1;
                break;
            }
            if ((now - arm_time) >= 600) {
                printf("Timed out waiting for Valid=1 after arming\n");
                break;
            }
        }
        if (!armed && (now - t0) >= 1000) {
            printf("Timed out before arming\n");
            break;
        }
    }

    IAudioClient_Stop(client);
    IAudioRenderClient_Release(render);
    if (mix) CoTaskMemFree(mix);
    IAudioClient_Release(client);
    if (hEvent) CloseHandle(hEvent);

    if (!captured) {
        return 1;
    }

    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%s\\snapshot-%S.bin", out_dir, mode_name);
    path[MAX_PATH - 1] = L'\0';
    FILE *fp = _wfopen(path, L"wb");
    if (fp == NULL) {
        wprintf(L"Failed to write %s\n", path);
        return 1;
    }
    size_t nw = fwrite(&snap, 1, sizeof(snap), fp);
    fclose(fp);
    if (nw != sizeof(snap)) {
        printf("Short write: %zu / %zu\n", nw, sizeof(snap));
        return 1;
    }

    printf("Captured %s (%zu bytes): Valid=%lu Phase=%lu PortConnected=%lu AmpsOutputActive=%lu Seq=%llu FramesWritten=%llu Underruns=%lu AuthDenied=%lu\n",
           mode_name, sizeof(snap),
           (unsigned long)snap.Valid, (unsigned long)snap.Phase,
           (unsigned long)snap.PortConnected, (unsigned long)snap.AmpsOutputActive,
           (unsigned long long)snap.SequenceNumber, (unsigned long long)snap.FramesWritten,
           (unsigned long)snap.Underruns, (unsigned long)snap.AuthDenied);
    printf("  ChannelPeak:");
    for (int i = 0; i < (int)NTASI_MCA_RENDER_SNAPSHOT_CHANNELS; i++) {
        printf(" [%d]=%lu", i, (unsigned long)snap.ChannelPeak[i]);
    }
    printf("\n");
    Sleep(120);
    return 0;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc < 2) {
        printf("Usage: mca-dryrun-snapshot.exe <out_dir>\n");
        return 1;
    }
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
        printf("CoCreateInstance(IMMDeviceEnumerator) failed: 0x%08lX\n", (unsigned long)hr);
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
        IAudioEndpointVolume_SetMasterVolumeLevelScalar(vol, 0.5f, NULL);
        IAudioEndpointVolume_Release(vol);
        printf("Endpoint volume set to 0.5, unmuted (driver stays hardware-muted at DVC=0xC8)\n");
    }

    int rc = 0;
    rc |= run_capture_mode(hMca, endpoint, argv[1], "silence", STIM_SILENCE);
    rc |= run_capture_mode(hMca, endpoint, argv[1], "left", STIM_LEFT);
    rc |= run_capture_mode(hMca, endpoint, argv[1], "right", STIM_RIGHT);

    IMMDevice_Release(endpoint);
    IMMDeviceEnumerator_Release(enumerator);
    CloseHandle(hMca);
    CoUninitialize();
    printf("\nALL_DONE rc=%d\n", rc);
    return rc;
}
