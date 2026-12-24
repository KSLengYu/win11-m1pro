/* SPDX-License-Identifier: MIT */
/*
 * mic-dsp-ctl.exe - Control, live telemetry, and WASAPI capture probe for AppleAopMicApo.dll.
 */

#include "AppleMicApoInterfaces.h"
#include "AppleMicDspCore.h"

#include <audioclient.h>
#include <sddl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *ModeName(uint32_t m)
{
    switch (m) {
    case NTASI_MIC_DSP_MODE_OFF:           return "off";
    case NTASI_MIC_DSP_MODE_BALANCED:      return "balanced";
    case NTASI_MIC_DSP_MODE_STRONG:        return "strong";
    case NTASI_MIC_DSP_MODE_BEAMFORM_ONLY: return "beamform";
    default:                               return "?";
    }
}

static HANDLE OpenShm(bool createIfMissing, APPLE_MIC_APO_SHM **outView)
{
    *outView = nullptr;
    HANDLE h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, APPLE_MIC_APO_SHM_NAME);
    if (!h) {
        h = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, APPLE_MIC_APO_SHM_LOCAL);
    }
    if (!h && createIfMissing) {
        SECURITY_ATTRIBUTES sa{};
        PSECURITY_DESCRIPTOR pSd = nullptr;
        sa.nLength = sizeof(sa);
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;LS)(A;;GRGW;;;IU)",
                SDDL_REVISION_1, &pSd, nullptr)) {
            sa.lpSecurityDescriptor = pSd;
        }
        h = CreateFileMappingW(INVALID_HANDLE_VALUE, pSd ? &sa : nullptr,
                               PAGE_READWRITE, 0, sizeof(APPLE_MIC_APO_SHM),
                               APPLE_MIC_APO_SHM_NAME);
        if (pSd) LocalFree(pSd);
    }
    if (!h) return nullptr;
    APPLE_MIC_APO_SHM *v = (APPLE_MIC_APO_SHM *)MapViewOfFile(
        h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(APPLE_MIC_APO_SHM));
    if (!v) {
        CloseHandle(h);
        return nullptr;
    }
    if (v->Magic != APPLE_MIC_APO_SHM_MAGIC || v->Version != APPLE_MIC_APO_SHM_VER) {
        memset(v, 0, sizeof(*v));
        v->Magic                   = APPLE_MIC_APO_SHM_MAGIC;
        v->Version                 = APPLE_MIC_APO_SHM_VER;
        v->ControlSeq              = 1;
        v->Mode                    = NTASI_MIC_DSP_MODE_BALANCED;
        v->BeamformingEnabled      = 1u;
        v->NoiseSuppressionEnabled = 1u;
        v->AgcEnabled              = 1u;
        v->HpfEnabled              = 1u;
        v->InputRmsDb[0]           = -120.0f;
        v->InputRmsDb[1]           = -120.0f;
        v->InputRmsDb[2]           = -120.0f;
        v->OutputRmsDb             = -120.0f;
        v->NoiseFloorDb            = -120.0f;
    }
    *outView = v;
    return h;
}

static bool WriteRegDword(const wchar_t *name, DWORD val)
{
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, APPLE_MIC_APO_REG_KEY, 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    LSTATUS st = RegSetValueExW(hKey, name, 0, REG_DWORD, (const BYTE *)&val, sizeof(val));
    RegCloseKey(hKey);
    return st == ERROR_SUCCESS;
}

static void PrintStatus()
{
    APPLE_MIC_APO_SHM *shm = nullptr;
    HANDLE h = OpenShm(false, &shm);
    if (!shm) {
        printf("AppleAopMicApo shm not active yet (no running audiodg instance).\n");
    } else {
        printf("AppleAopMicApo: active_instances=%ld frames=%llu (%uch -> %uch @ %u Hz)\n",
               shm->ActiveInstances,
               (unsigned long long)shm->FramesProcessed,
               shm->InputChannels, shm->OutputChannels, shm->SampleRate);
        printf("  Config   : mode=%s (active=%s) bf=%u ns=%u agc=%u hpf=%u seq=%ld\n",
               ModeName(shm->Mode), ModeName(shm->ActiveMode),
               shm->BeamformingEnabled, shm->NoiseSuppressionEnabled,
               shm->AgcEnabled, shm->HpfEnabled, shm->ControlSeq);
        printf("  Levels   : mic0=%.1f mic1=%.1f mic2=%.1f dBFS | out=%.1f dBFS | noise=%.1f dBFS\n",
               shm->InputRmsDb[0], shm->InputRmsDb[1], shm->InputRmsDb[2],
               shm->OutputRmsDb, shm->NoiseFloorDb);
        printf("  DSP      : gr=%.1f dB | coh=%.2f | agc=%.1f dB | vad=%u | tick=%u\n",
               shm->AvgGainReductionDb, shm->SpatialCoherence,
               shm->AgcGainDb, shm->VoiceActive, shm->LastProcessTickMs);
        UnmapViewOfFile(shm);
        CloseHandle(h);
    }

    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, APPLE_MIC_APO_REG_KEY, 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        DWORD mode = 1, bf = 1, ns = 1, agc = 1, hpf = 1, sz = 4, type = 0;
        RegQueryValueExW(hKey, L"Mode", nullptr, &type, (LPBYTE)&mode, &sz); sz = 4;
        RegQueryValueExW(hKey, L"BeamformingEnabled", nullptr, &type, (LPBYTE)&bf, &sz); sz = 4;
        RegQueryValueExW(hKey, L"NoiseSuppressionEnabled", nullptr, &type, (LPBYTE)&ns, &sz); sz = 4;
        RegQueryValueExW(hKey, L"AgcEnabled", nullptr, &type, (LPBYTE)&agc, &sz); sz = 4;
        RegQueryValueExW(hKey, L"HpfEnabled", nullptr, &type, (LPBYTE)&hpf, &sz);
        RegCloseKey(hKey);
        printf("  Registry : mode=%s bf=%lu ns=%lu agc=%lu hpf=%lu\n",
               ModeName(mode), bf, ns, agc, hpf);
    }
}

static bool Find3ChCaptureEndpoint(IMMDeviceEnumerator *enumerator, IMMDevice **outDevice)
{
    *outDevice = nullptr;
    IMMDeviceCollection *coll = nullptr;
    if (FAILED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &coll)) || !coll) {
        return false;
    }
    UINT count = 0u;
    if (FAILED(coll->GetCount(&count))) {
        coll->Release();
        return false;
    }
    bool found = false;
    for (UINT i = 0u; i < count && !found; i++) {
        IMMDevice *cand = nullptr;
        if (FAILED(coll->Item(i, &cand)) || !cand) continue;
        IAudioClient *tmpClient = nullptr;
        if (SUCCEEDED(cand->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&tmpClient)) && tmpClient) {
            WAVEFORMATEX *tmpFmt = nullptr;
            if (SUCCEEDED(tmpClient->GetMixFormat(&tmpFmt)) && tmpFmt) {
                if (tmpFmt->nChannels == 3u) {
                    cand->AddRef();
                    *outDevice = cand;
                    found = true;
                }
                CoTaskMemFree(tmpFmt);
            }
            tmpClient->Release();
        }
        cand->Release();
    }
    coll->Release();
    return found;
}

static int RunCaptureTest(int seconds)
{
    if (seconds < 1) seconds = 1;
    if (seconds > 30) seconds = 30;

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        printf("CoInitializeEx failed: 0x%08lx\n", (unsigned long)hr);
        return 1;
    }

    IMMDeviceEnumerator *enumerator = nullptr;
    IMMDevice *device = nullptr;
    IAudioClient *client = nullptr;
    IAudioCaptureClient *cap = nullptr;
    WAVEFORMATEX *pwfx = nullptr;

    const char *step = "CoCreateInstance";
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                          __uuidof(IMMDeviceEnumerator), (void **)&enumerator);
    if (FAILED(hr)) goto done;
    step = "Find3ChOrDefaultEndpoint";
    if (!Find3ChCaptureEndpoint(enumerator, &device)) {
        hr = enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &device);
        if (FAILED(hr)) goto done;
    }
    {
        LPWSTR id = nullptr;
        step = "GetId";
        hr = device->GetId(&id);
        if (SUCCEEDED(hr) && id) {
            printf("WASAPI endpoint: %ls\n", id);
            CoTaskMemFree(id);
        }
    }
    step = "Activate";
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&client);
    if (FAILED(hr)) goto done;
    step = "GetMixFormat";
    hr = client->GetMixFormat(&pwfx);
    if (FAILED(hr)) goto done;

    printf("WASAPI mix format: %u ch @ %lu Hz, %u-bit, tag=0x%04x\n",
           pwfx->nChannels, (unsigned long)pwfx->nSamplesPerSec, pwfx->wBitsPerSample, pwfx->wFormatTag);

    step = "Initialize";
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, (REFERENCE_TIME)10000000, 0, pwfx, nullptr);
    if (FAILED(hr)) goto done;
    step = "GetService";
    hr = client->GetService(__uuidof(IAudioCaptureClient), (void **)&cap);
    if (FAILED(hr)) goto done;
    step = "Start";
    hr = client->Start();
    if (FAILED(hr)) goto done;

    {
        DWORD startMs = GetTickCount();
        DWORD endMs = startMs + (DWORD)seconds * 1000u;
        uint64_t totalFrames = 0u;
        double sumSq = 0.0;
        double peak = 0.0;
        uint32_t ch = pwfx->nChannels;
        bool isFloat = (pwfx->wBitsPerSample == 32u);

        while ((LONG)(GetTickCount() - endMs) < 0) {
            Sleep(10);
            UINT32 pktFrames = 0u;
            while (SUCCEEDED(cap->GetNextPacketSize(&pktFrames)) && pktFrames > 0u) {
                BYTE *data = nullptr;
                UINT32 frames = 0u;
                DWORD flags = 0u;
                if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
                if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && data && isFloat) {
                    const float *f = (const float *)data;
                    for (uint32_t i = 0u; i < frames * ch; i++) {
                        double s = (double)f[i];
                        sumSq += s * s;
                        double a = fabs(s);
                        if (a > peak) peak = a;
                    }
                }
                totalFrames += frames;
                cap->ReleaseBuffer(frames);
            }
        }
        double rms = (totalFrames > 0u && ch > 0u)
                         ? sqrt(sumSq / ((double)totalFrames * (double)ch))
                         : 0.0;
        double rmsDb = (rms > 1e-6) ? 20.0 * log10(rms) : -120.0;
        double peakDb = (peak > 1e-6) ? 20.0 * log10(peak) : -120.0;
        printf("Captured %llu frames in %ds: rms=%.1f dBFS, peak=%.1f dBFS\n",
               (unsigned long long)totalFrames, seconds, rmsDb, peakDb);
        PrintStatus();
    }

    client->Stop();

done:
    if (pwfx) CoTaskMemFree(pwfx);
    if (cap) cap->Release();
    if (client) client->Release();
    if (device) device->Release();
    if (enumerator) enumerator->Release();
    CoUninitialize();
    if (FAILED(hr)) {
        printf("WASAPI capture-test failed at %s: 0x%08lx\n", step, (unsigned long)hr);
        return 1;
    }
    return 0;
}

static void WriteLe16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void WriteLe32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void WriteWavHeader(FILE *fp, uint32_t sampleRate, uint16_t channels, uint32_t dataBytes)
{
    uint8_t hdr[44];
    memset(hdr, 0, sizeof(hdr));
    uint32_t byteRate = sampleRate * (uint32_t)channels * 4u;
    uint16_t blockAlign = (uint16_t)(channels * 4u);

    memcpy(hdr + 0, "RIFF", 4);
    WriteLe32(hdr + 4, 36u + dataBytes);
    memcpy(hdr + 8, "WAVE", 4);
    memcpy(hdr + 12, "fmt ", 4);
    WriteLe32(hdr + 16, 16u);
    WriteLe16(hdr + 20, 3u); /* WAVE_FORMAT_IEEE_FLOAT */
    WriteLe16(hdr + 22, channels);
    WriteLe32(hdr + 24, sampleRate);
    WriteLe32(hdr + 28, byteRate);
    WriteLe16(hdr + 32, blockAlign);
    WriteLe16(hdr + 34, 32u);
    memcpy(hdr + 36, "data", 4);
    WriteLe32(hdr + 40, dataBytes);
    fwrite(hdr, 1, sizeof(hdr), fp);
}

static int RunRecordWav(int seconds, const char *wavPath)
{
    if (seconds < 1) seconds = 1;
    if (seconds > 60) seconds = 60;

    FILE *fp = fopen(wavPath, "wb");
    if (!fp) {
        printf("Failed to open output WAV: %s\n", wavPath);
        return 1;
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        fclose(fp);
        printf("CoInitializeEx failed: 0x%08lx\n", (unsigned long)hr);
        return 1;
    }

    IMMDeviceEnumerator *enumerator = nullptr;
    IMMDevice *device = nullptr;
    IAudioClient *client = nullptr;
    IAudioCaptureClient *cap = nullptr;
    WAVEFORMATEX *pwfx = nullptr;
    float *zeroBuf = nullptr;
    uint32_t zeroBufSamples = 0u;
    uint32_t dataBytes = 0u;
    uint32_t sampleRate = 48000u;
    uint16_t ch = 2u;

    const char *step = "CoCreateInstance";
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                          __uuidof(IMMDeviceEnumerator), (void **)&enumerator);
    if (FAILED(hr)) goto done;
    step = "Find3ChOrDefaultEndpoint";
    if (!Find3ChCaptureEndpoint(enumerator, &device)) {
        hr = enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &device);
        if (FAILED(hr)) goto done;
    }
    {
        LPWSTR id = nullptr;
        step = "GetId";
        hr = device->GetId(&id);
        if (SUCCEEDED(hr) && id) {
            printf("WASAPI endpoint: %ls\n", id);
            CoTaskMemFree(id);
        }
    }
    step = "Activate";
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&client);
    if (FAILED(hr)) goto done;
    step = "GetMixFormat";
    hr = client->GetMixFormat(&pwfx);
    if (FAILED(hr)) goto done;

    ch = pwfx->nChannels;
    sampleRate = pwfx->nSamplesPerSec;
    printf("WASAPI mix format: %u ch @ %lu Hz, %u-bit, tag=0x%04x -> %s\n",
           ch, (unsigned long)sampleRate, pwfx->wBitsPerSample, pwfx->wFormatTag, wavPath);
    if (pwfx->wBitsPerSample != 32u) {
        printf("Unsupported capture bit depth for float WAV: %u\n", pwfx->wBitsPerSample);
        hr = E_NOTIMPL;
        step = "CheckFormat";
        goto done;
    }

    WriteWavHeader(fp, sampleRate, ch, 0u);

    step = "Initialize";
    hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, (REFERENCE_TIME)10000000, 0, pwfx, nullptr);
    if (FAILED(hr)) goto done;
    step = "GetService";
    hr = client->GetService(__uuidof(IAudioCaptureClient), (void **)&cap);
    if (FAILED(hr)) goto done;
    step = "Start";
    hr = client->Start();
    if (FAILED(hr)) goto done;

    {
        DWORD startMs = GetTickCount();
        DWORD endMs = startMs + (DWORD)seconds * 1000u;
        uint64_t totalFrames = 0u;
        double sumSq = 0.0;
        double peak = 0.0;

        while ((LONG)(GetTickCount() - endMs) < 0) {
            Sleep(10);
            UINT32 pktFrames = 0u;
            while (SUCCEEDED(cap->GetNextPacketSize(&pktFrames)) && pktFrames > 0u) {
                BYTE *data = nullptr;
                UINT32 frames = 0u;
                DWORD flags = 0u;
                if (FAILED(cap->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
                uint32_t samples = frames * (uint32_t)ch;
                if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && data && samples > 0u) {
                    const float *f = (const float *)data;
                    for (uint32_t i = 0u; i < samples; i++) {
                        double s = (double)f[i];
                        sumSq += s * s;
                        double a = fabs(s);
                        if (a > peak) peak = a;
                    }
                    fwrite(f, sizeof(float), samples, fp);
                    dataBytes += samples * (uint32_t)sizeof(float);
                } else if (samples > 0u) {
                    if (samples > zeroBufSamples) {
                        free(zeroBuf);
                        zeroBuf = (float *)calloc(samples, sizeof(float));
                        zeroBufSamples = zeroBuf ? samples : 0u;
                    }
                    if (zeroBuf) {
                        fwrite(zeroBuf, sizeof(float), samples, fp);
                        dataBytes += samples * (uint32_t)sizeof(float);
                    }
                }
                totalFrames += frames;
                cap->ReleaseBuffer(frames);
            }
        }
        client->Stop();

        fseek(fp, 0, SEEK_SET);
        WriteWavHeader(fp, sampleRate, ch, dataBytes);

        double rms = (totalFrames > 0u && ch > 0u)
                         ? sqrt(sumSq / ((double)totalFrames * (double)ch))
                         : 0.0;
        double rmsDb = (rms > 1e-6) ? 20.0 * log10(rms) : -120.0;
        double peakDb = (peak > 1e-6) ? 20.0 * log10(peak) : -120.0;
        printf("Recorded %llu frames in %ds: rms=%.1f dBFS, peak=%.1f dBFS, bytes=%u\n",
               (unsigned long long)totalFrames, seconds, rmsDb, peakDb, dataBytes);
        PrintStatus();
    }

done:
    free(zeroBuf);
    fclose(fp);
    if (pwfx) CoTaskMemFree(pwfx);
    if (cap) cap->Release();
    if (client) client->Release();
    if (device) device->Release();
    if (enumerator) enumerator->Release();
    CoUninitialize();
    if (FAILED(hr)) {
        printf("WASAPI record failed at %s: 0x%08lx\n", step, (unsigned long)hr);
        return 1;
    }
    return 0;
}

static int RunMonitor(int seconds)
{
    if (seconds < 1) seconds = 1;
    if (seconds > 60) seconds = 60;

    APPLE_MIC_APO_SHM *shm = nullptr;
    HANDLE h = OpenShm(false, &shm);
    if (!shm) {
        printf("AppleAopMicApo shm not active yet (no running audiodg instance).\n");
        return 1;
    }

    DWORD startMs = GetTickCount();
    DWORD endMs = startMs + (DWORD)seconds * 1000u;
    while ((LONG)(GetTickCount() - endMs) < 0) {
        double elapsed = (double)(GetTickCount() - startMs) / 1000.0;
        printf("t=%.1fs mode=%s mic=(%.1f,%.1f,%.1f) out=%.1f noise=%.1f gr=%.1f coh=%.2f agc=%.1f vad=%u\n",
               elapsed, ModeName(shm->ActiveMode),
               shm->InputRmsDb[0], shm->InputRmsDb[1], shm->InputRmsDb[2],
               shm->OutputRmsDb, shm->NoiseFloorDb,
               shm->AvgGainReductionDb, shm->SpatialCoherence,
               shm->AgcGainDb, shm->VoiceActive);
        fflush(stdout);
        Sleep(100);
    }

    UnmapViewOfFile(shm);
    CloseHandle(h);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc <= 1 || strcmp(argv[1], "status") == 0) {
        PrintStatus();
        return 0;
    }
    if (strcmp(argv[1], "set-mode") == 0 && argc >= 3) {
        uint32_t mode = 0u;
        if (strcmp(argv[2], "off") == 0)           mode = NTASI_MIC_DSP_MODE_OFF;
        else if (strcmp(argv[2], "balanced") == 0) mode = NTASI_MIC_DSP_MODE_BALANCED;
        else if (strcmp(argv[2], "strong") == 0)   mode = NTASI_MIC_DSP_MODE_STRONG;
        else if (strcmp(argv[2], "beamform") == 0) mode = NTASI_MIC_DSP_MODE_BEAMFORM_ONLY;
        else { printf("unknown mode: %s\n", argv[2]); return 2; }
        bool regOk = WriteRegDword(L"Mode", mode);
        APPLE_MIC_APO_SHM *shm = nullptr;
        HANDLE h = OpenShm(true, &shm);
        if (shm) {
            shm->Mode = mode;
            InterlockedIncrement(&shm->ControlSeq);
            UnmapViewOfFile(shm);
            CloseHandle(h);
        }
        printf("mode=%s (reg_ok=%d)\n", ModeName(mode), regOk ? 1 : 0);
        return 0;
    }
    if (strcmp(argv[1], "set-agc") == 0 && argc >= 3) {
        uint32_t on = (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "1") == 0) ? 1u : 0u;
        WriteRegDword(L"AgcEnabled", on);
        APPLE_MIC_APO_SHM *shm = nullptr;
        HANDLE h = OpenShm(true, &shm);
        if (shm) { shm->AgcEnabled = on; InterlockedIncrement(&shm->ControlSeq); UnmapViewOfFile(shm); CloseHandle(h); }
        printf("agc=%u\n", on);
        return 0;
    }
    if (strcmp(argv[1], "set-hpf") == 0 && argc >= 3) {
        uint32_t on = (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "1") == 0) ? 1u : 0u;
        WriteRegDword(L"HpfEnabled", on);
        APPLE_MIC_APO_SHM *shm = nullptr;
        HANDLE h = OpenShm(true, &shm);
        if (shm) { shm->HpfEnabled = on; InterlockedIncrement(&shm->ControlSeq); UnmapViewOfFile(shm); CloseHandle(h); }
        printf("hpf=%u\n", on);
        return 0;
    }
    if (strcmp(argv[1], "capture-test") == 0) {
        int secs = (argc >= 3) ? atoi(argv[2]) : 3;
        return RunCaptureTest(secs);
    }
    if (strcmp(argv[1], "record") == 0 && argc >= 4) {
        int secs = atoi(argv[2]);
        return RunRecordWav(secs, argv[3]);
    }
    if (strcmp(argv[1], "monitor") == 0) {
        int secs = (argc >= 3) ? atoi(argv[2]) : 5;
        return RunMonitor(secs);
    }
    printf("Usage: mic-dsp-ctl [status | set-mode <balanced|strong|beamform|off> | set-agc <on|off> | set-hpf <on|off> | capture-test [seconds] | record <seconds> <out.wav> | monitor [seconds]]\n");
    return 2;
}
