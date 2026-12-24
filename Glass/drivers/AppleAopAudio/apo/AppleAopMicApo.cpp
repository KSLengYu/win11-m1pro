/* SPDX-License-Identifier: MIT */
/*
 * AppleAopMicApo.dll - Windows 11 ARM64 Capture MFX APO for AppleAopAudio.
 *
 * Implements:
 *   - 3-mic adaptive MVDR beamforming (AUDIO_EFFECT_TYPE_BEAMFORMING)
 *   - Coherence-gated Ephraim-Malah MMSE-LSA noise suppression
 *     (AUDIO_EFFECT_TYPE_NOISE_SUPPRESSION)
 *   - 80 Hz high-pass filter, speech-gated AGC, soft-knee peak limiter
 *   - Channel conversion: 3ch/2ch/1ch 48 kHz float32 -> 1ch/2ch/3ch 48 kHz float32
 *   - Lock-free shared memory control/telemetry (Global\AppleAopMicApoShm)
 */

#include "AppleMicApoInterfaces.h"
#include "AppleMicDspCore.h"

#include <sddl.h>
#include <math.h>
#include <string.h>
#include <wchar.h>

static HMODULE       g_hModule = nullptr;
static volatile LONG g_objCount = 0;
static volatile LONG g_lockCount = 0;

static void ShmBuildDefaultConfig(APPLE_MIC_APO_SHM *shm)
{
    shm->Magic                   = APPLE_MIC_APO_SHM_MAGIC;
    shm->Version                 = APPLE_MIC_APO_SHM_VER;
    shm->ControlSeq              = 1;
    shm->Mode                    = NTASI_MIC_DSP_MODE_BALANCED;
    shm->BeamformingEnabled      = 1u;
    shm->NoiseSuppressionEnabled = 1u;
    shm->AgcEnabled              = 1u;
    shm->HpfEnabled              = 1u;
    shm->NoiseFloorDbOverride    = 0.0f;
    shm->InputRmsDb[0]           = -120.0f;
    shm->InputRmsDb[1]           = -120.0f;
    shm->InputRmsDb[2]           = -120.0f;
    shm->OutputRmsDb             = -120.0f;
    shm->NoiseFloorDb            = -120.0f;
}

static void LoadConfigFromRegistry(APPLE_MIC_APO_SHM *cfg)
{
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, APPLE_MIC_APO_REG_KEY, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return;
    }
    DWORD val = 0, sz = sizeof(val), type = 0;
    if (RegQueryValueExW(hKey, L"Mode", nullptr, &type, (LPBYTE)&val, &sz) == ERROR_SUCCESS && type == REG_DWORD) {
        if (val <= NTASI_MIC_DSP_MODE_BEAMFORM_ONLY) cfg->Mode = val;
    }
    sz = sizeof(val);
    if (RegQueryValueExW(hKey, L"BeamformingEnabled", nullptr, &type, (LPBYTE)&val, &sz) == ERROR_SUCCESS && type == REG_DWORD) {
        cfg->BeamformingEnabled = val ? 1u : 0u;
    }
    sz = sizeof(val);
    if (RegQueryValueExW(hKey, L"NoiseSuppressionEnabled", nullptr, &type, (LPBYTE)&val, &sz) == ERROR_SUCCESS && type == REG_DWORD) {
        cfg->NoiseSuppressionEnabled = val ? 1u : 0u;
    }
    sz = sizeof(val);
    if (RegQueryValueExW(hKey, L"AgcEnabled", nullptr, &type, (LPBYTE)&val, &sz) == ERROR_SUCCESS && type == REG_DWORD) {
        cfg->AgcEnabled = val ? 1u : 0u;
    }
    sz = sizeof(val);
    if (RegQueryValueExW(hKey, L"HpfEnabled", nullptr, &type, (LPBYTE)&val, &sz) == ERROR_SUCCESS && type == REG_DWORD) {
        cfg->HpfEnabled = val ? 1u : 0u;
    }
    RegCloseKey(hKey);
}

static HANDLE OpenOrCreateShm(APPLE_MIC_APO_SHM **outView)
{
    *outView = nullptr;

    /* Permissive DACL so audiodg.exe (LOCAL SERVICE) and user/admin CLI share telemetry. */
    SECURITY_ATTRIBUTES sa{};
    PSECURITY_DESCRIPTOR pSd = nullptr;
    sa.nLength = sizeof(sa);
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;GA;;;SY)(A;;GA;;;BA)(A;;GA;;;LS)(A;;GRGW;;;IU)",
            SDDL_REVISION_1, &pSd, nullptr)) {
        sa.lpSecurityDescriptor = pSd;
    }

    HANDLE hMap = CreateFileMappingW(INVALID_HANDLE_VALUE, pSd ? &sa : nullptr,
                                     PAGE_READWRITE, 0, sizeof(APPLE_MIC_APO_SHM),
                                     APPLE_MIC_APO_SHM_NAME);
    bool existed = (GetLastError() == ERROR_ALREADY_EXISTS);
    if (!hMap) {
        hMap = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr,
                                  PAGE_READWRITE, 0, sizeof(APPLE_MIC_APO_SHM),
                                  APPLE_MIC_APO_SHM_LOCAL);
        existed = (GetLastError() == ERROR_ALREADY_EXISTS);
    }
    if (pSd) {
        LocalFree(pSd);
    }
    if (!hMap) {
        return nullptr;
    }

    APPLE_MIC_APO_SHM *view = (APPLE_MIC_APO_SHM *)MapViewOfFile(
        hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(APPLE_MIC_APO_SHM));
    if (!view) {
        CloseHandle(hMap);
        return nullptr;
    }

    if (!existed || view->Magic != APPLE_MIC_APO_SHM_MAGIC || view->Version != APPLE_MIC_APO_SHM_VER) {
        memset(view, 0, sizeof(*view));
        ShmBuildDefaultConfig(view);
        LoadConfigFromRegistry(view);
    }
    *outView = view;
    return hMap;
}

static DWORD DefaultChannelMask(UINT32 ch)
{
    switch (ch) {
    case 1u:  return SPEAKER_FRONT_CENTER;
    case 2u:  return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    case 3u:  return SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER;
    default:  return 0u;
    }
}

/* Minimal self-contained IAudioMediaType for format suggestions. */
class CAudioMediaType final : public NtasiIAudioMediaType {
public:
    CAudioMediaType(UINT32 channels, UINT32 sampleRate)
        : m_ref(1)
    {
        memset(&m_wfx, 0, sizeof(m_wfx));
        DWORD blockAlign = channels * 4u;
        m_wfx.Format.wFormatTag      = WAVE_FORMAT_EXTENSIBLE;
        m_wfx.Format.nChannels       = (WORD)channels;
        m_wfx.Format.nSamplesPerSec  = sampleRate;
        m_wfx.Format.wBitsPerSample  = 32u;
        m_wfx.Format.nBlockAlign     = (WORD)blockAlign;
        m_wfx.Format.nAvgBytesPerSec = sampleRate * blockAlign;
        m_wfx.Format.cbSize          = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        m_wfx.Samples.wValidBitsPerSample = 32u;
        m_wfx.dwChannelMask          = DefaultChannelMask(channels);
        m_wfx.SubFormat              = NTASI_SUBTYPE_IEEE_FLOAT;

        m_uncomp.guidFormatType            = NTASI_SUBTYPE_IEEE_FLOAT;
        m_uncomp.dwSamplesPerFrame         = channels;
        m_uncomp.dwBytesPerSampleContainer = 4u;
        m_uncomp.dwValidBitsPerSample      = 32u;
        m_uncomp.fFramesPerSecond          = (FLOAT)sampleRate;
        m_uncomp.dwChannelMask             = m_wfx.dwChannelMask;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, NTASI_IID_IAudioMediaType)) {
            *ppv = static_cast<NtasiIAudioMediaType *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        ULONG r = (ULONG)InterlockedDecrement(&m_ref);
        if (r == 0u) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE IsCompressedFormat(BOOL *pfCompressed) override
    {
        if (!pfCompressed) return E_POINTER;
        *pfCompressed = FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE IsEqual(NtasiIAudioMediaType *pOther, DWORD *pdwFlags) override
    {
        if (!pOther || !pdwFlags) return E_POINTER;
        NTASI_UNCOMPRESSEDAUDIOFORMAT other{};
        HRESULT hr = pOther->GetUncompressedAudioFormat(&other);
        if (FAILED(hr)) return hr;
        DWORD flags = 0u;
        if (IsEqualGUID(other.guidFormatType, m_uncomp.guidFormatType)) flags |= 0x0001u;
        if (other.dwSamplesPerFrame == m_uncomp.dwSamplesPerFrame)      flags |= 0x0002u;
        if (other.dwBytesPerSampleContainer == m_uncomp.dwBytesPerSampleContainer &&
            other.dwValidBitsPerSample == m_uncomp.dwValidBitsPerSample) flags |= 0x0004u;
        if (fabsf(other.fFramesPerSecond - m_uncomp.fFramesPerSecond) < 1.0f) flags |= 0x0008u;
        *pdwFlags = flags;
        return (flags == 0x000Fu) ? S_OK : S_FALSE;
    }

    const WAVEFORMATEX *STDMETHODCALLTYPE GetAudioFormat() override
    {
        return &m_wfx.Format;
    }

    HRESULT STDMETHODCALLTYPE GetUncompressedAudioFormat(NTASI_UNCOMPRESSEDAUDIOFORMAT *pFmt) override
    {
        if (!pFmt) return E_POINTER;
        *pFmt = m_uncomp;
        return S_OK;
    }

private:
    volatile LONG                 m_ref;
    WAVEFORMATEXTENSIBLE          m_wfx;
    NTASI_UNCOMPRESSEDAUDIOFORMAT m_uncomp;
};

static bool IsFloat32At48k(const NTASI_UNCOMPRESSEDAUDIOFORMAT &fmt)
{
    if (!IsEqualGUID(fmt.guidFormatType, NTASI_SUBTYPE_IEEE_FLOAT)) {
        return false;
    }
    if (fmt.dwBytesPerSampleContainer != 4u || fmt.dwValidBitsPerSample != 32u) {
        return false;
    }
    if (fabsf(fmt.fFramesPerSecond - (float)NTASI_MIC_DSP_SAMPLE_RATE) > 1.0f) {
        return false;
    }
    return true;
}

class CAppleAopMicApo final
    : public NtasiIAudioProcessingObject
    , public NtasiIAudioProcessingObjectRT
    , public NtasiIAudioProcessingObjectConfiguration
    , public NtasiIAudioSystemEffects3 {
public:
    explicit CAppleAopMicApo(IUnknown *pUnkOuter)
        : m_inner(this)
        , m_pUnkOuter(pUnkOuter ? pUnkOuter : static_cast<IUnknown *>(&m_inner))
        , m_initialized(false)
        , m_locked(false)
        , m_inChannels(3u)
        , m_outChannels(2u)
        , m_sampleRate(NTASI_MIC_DSP_SAMPLE_RATE)
        , m_lastCtrlSeq(0)
        , m_processCount(0u)
        , m_bfEnabled(true)
        , m_nsEnabled(true)
        , m_hShm(nullptr)
        , m_shm(nullptr)
    {
        InterlockedIncrement(&g_objCount);
        ntasi_mic_dsp_init(&m_dsp, NTASI_MIC_DSP_SAMPLE_RATE, 3u);
    }

    ~CAppleAopMicApo()
    {
        if (m_shm) {
            InterlockedDecrement(&m_shm->ActiveInstances);
            UnmapViewOfFile(m_shm);
            m_shm = nullptr;
        }
        if (m_hShm) {
            CloseHandle(m_hShm);
            m_hShm = nullptr;
        }
        InterlockedDecrement(&g_objCount);
    }

    /* Non-delegating IUnknown for COM aggregation (audiodg.exe aggregates APOs) */
    HRESULT NonDelegatingQueryInterface(REFIID riid, void **ppv)
    {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown)) {
            *ppv = static_cast<IUnknown *>(&m_inner);
            m_inner.AddRef();
            return S_OK;
        }
        if (IsEqualIID(riid, NTASI_IID_IAudioProcessingObject)) {
            *ppv = static_cast<NtasiIAudioProcessingObject *>(this);
        } else if (IsEqualIID(riid, NTASI_IID_IAudioProcessingObjectRT)) {
            *ppv = static_cast<NtasiIAudioProcessingObjectRT *>(this);
        } else if (IsEqualIID(riid, NTASI_IID_IAudioProcessingObjectConfiguration)) {
            *ppv = static_cast<NtasiIAudioProcessingObjectConfiguration *>(this);
        } else if (IsEqualIID(riid, NTASI_IID_IAudioSystemEffects) ||
                   IsEqualIID(riid, NTASI_IID_IAudioSystemEffects2) ||
                   IsEqualIID(riid, NTASI_IID_IAudioSystemEffects3)) {
            *ppv = static_cast<NtasiIAudioSystemEffects3 *>(this);
        } else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    ULONG NonDelegatingRelease()
    {
        return m_inner.Release();
    }

    /* Delegating IUnknown */
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        return m_pUnkOuter->QueryInterface(riid, ppv);
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return m_pUnkOuter->AddRef(); }
    ULONG STDMETHODCALLTYPE Release() override { return m_pUnkOuter->Release(); }

    /* IAudioProcessingObject */
    HRESULT STDMETHODCALLTYPE Reset() override
    {
        ntasi_mic_dsp_reset(&m_dsp);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetLatency(NTASI_HNSTIME *pTime) override
    {
        if (!pTime) return E_POINTER;
        /* 256 frames / 48000 Hz = 5.3333 ms = 53333 * 100 ns */
        *pTime = 53333LL;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetRegistrationProperties(NTASI_APO_REG_PROPERTIES **ppRegProps) override
    {
        if (!ppRegProps) return E_POINTER;
        size_t allocSize = sizeof(NTASI_APO_REG_PROPERTIES) + sizeof(IID) * 5u; /* total 6 IIDs */
        NTASI_APO_REG_PROPERTIES *props = (NTASI_APO_REG_PROPERTIES *)CoTaskMemAlloc(allocSize);
        if (!props) return E_OUTOFMEMORY;
        memset(props, 0, allocSize);
        props->clsid = CLSID_AppleAopMicApo;
        props->Flags = NTASI_APO_FLAG_FRAMESPERSECOND_MUST_MATCH |
                       NTASI_APO_FLAG_BITSPERSAMPLE_MUST_MATCH;
        wcscpy(props->szFriendlyName, L"Apple 3-Mic Beamforming & Noise Suppression APO");
        wcscpy(props->szCopyrightInfo, L"Aurora Silicon");
        props->u32MajorVersion          = 1u;
        props->u32MinorVersion          = 0u;
        props->u32MinInputConnections   = 1u;
        props->u32MaxInputConnections   = 1u;
        props->u32MinOutputConnections  = 1u;
        props->u32MaxOutputConnections  = 1u;
        props->u32MaxInstances          = 0xFFFFFFFFu;
        props->u32NumAPOInterfaces      = 6u;
        props->iidAPOInterfaceList[0]   = NTASI_IID_IAudioProcessingObject;
        props->iidAPOInterfaceList[1]   = NTASI_IID_IAudioProcessingObjectRT;
        props->iidAPOInterfaceList[2]   = NTASI_IID_IAudioProcessingObjectConfiguration;
        props->iidAPOInterfaceList[3]   = NTASI_IID_IAudioSystemEffects;
        props->iidAPOInterfaceList[4]   = NTASI_IID_IAudioSystemEffects2;
        props->iidAPOInterfaceList[5]   = NTASI_IID_IAudioSystemEffects3;
        *ppRegProps = props;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Initialize(UINT32 cbDataSize, BYTE *pbyData) override
    {
        if (m_initialized) return NTASI_APOERR_ALREADY_INITIALIZED;
        if (!pbyData || cbDataSize < sizeof(NTASI_APOInitBaseStruct)) return E_INVALIDARG;
        const NTASI_APOInitBaseStruct *base = (const NTASI_APOInitBaseStruct *)pbyData;
        if (!IsEqualCLSID(base->clsid, CLSID_AppleAopMicApo)) {
            return NTASI_APOERR_INVALID_APO_CLSID;
        }

        m_hShm = OpenOrCreateShm(&m_shm);
        if (m_shm) {
            InterlockedIncrement(&m_shm->ActiveInstances);
            ApplyShmConfig();
        } else {
            APPLE_MIC_APO_SHM localCfg{};
            ShmBuildDefaultConfig(&localCfg);
            LoadConfigFromRegistry(&localCfg);
            struct ntasi_mic_dsp_config cfg{};
            cfg.mode                      = localCfg.Mode;
            cfg.beamforming_enabled       = localCfg.BeamformingEnabled != 0u;
            cfg.noise_suppression_enabled = localCfg.NoiseSuppressionEnabled != 0u;
            cfg.agc_enabled               = localCfg.AgcEnabled != 0u;
            cfg.hpf_enabled               = localCfg.HpfEnabled != 0u;
            cfg.ns_floor_db               = localCfg.NoiseFloorDbOverride;
            ntasi_mic_dsp_set_config(&m_dsp, &cfg);
        }
        m_initialized = true;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE IsInputFormatSupported(
        NtasiIAudioMediaType *pOppositeFormat,
        NtasiIAudioMediaType *pRequestedInputFormat,
        NtasiIAudioMediaType **ppSupportedInputFormat) override
    {
        (void)pOppositeFormat;
        if (!pRequestedInputFormat || !ppSupportedInputFormat) return E_POINTER;
        *ppSupportedInputFormat = nullptr;

        NTASI_UNCOMPRESSEDAUDIOFORMAT req{};
        if (FAILED(pRequestedInputFormat->GetUncompressedAudioFormat(&req))) {
            return NTASI_APOERR_FORMAT_NOT_SUPPORTED;
        }
        if (IsFloat32At48k(req) && req.dwSamplesPerFrame >= 1u && req.dwSamplesPerFrame <= 3u) {
            pRequestedInputFormat->AddRef();
            *ppSupportedInputFormat = pRequestedInputFormat;
            return S_OK;
        }

        UINT32 suggestCh = (req.dwSamplesPerFrame >= 1u && req.dwSamplesPerFrame <= 3u)
                               ? req.dwSamplesPerFrame
                               : 3u;
        *ppSupportedInputFormat = new CAudioMediaType(suggestCh, NTASI_MIC_DSP_SAMPLE_RATE);
        return S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE IsOutputFormatSupported(
        NtasiIAudioMediaType *pOppositeFormat,
        NtasiIAudioMediaType *pRequestedOutputFormat,
        NtasiIAudioMediaType **ppSupportedOutputFormat) override
    {
        (void)pOppositeFormat;
        if (!pRequestedOutputFormat || !ppSupportedOutputFormat) return E_POINTER;
        *ppSupportedOutputFormat = nullptr;

        NTASI_UNCOMPRESSEDAUDIOFORMAT req{};
        if (FAILED(pRequestedOutputFormat->GetUncompressedAudioFormat(&req))) {
            return NTASI_APOERR_FORMAT_NOT_SUPPORTED;
        }
        if (IsFloat32At48k(req) && req.dwSamplesPerFrame >= 1u && req.dwSamplesPerFrame <= 3u) {
            pRequestedOutputFormat->AddRef();
            *ppSupportedOutputFormat = pRequestedOutputFormat;
            return S_OK;
        }

        UINT32 suggestCh = (req.dwSamplesPerFrame >= 1u && req.dwSamplesPerFrame <= 3u)
                               ? req.dwSamplesPerFrame
                               : 2u;
        *ppSupportedOutputFormat = new CAudioMediaType(suggestCh, NTASI_MIC_DSP_SAMPLE_RATE);
        return S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE GetInputChannelCount(UINT32 *pu32ChannelCount) override
    {
        if (!pu32ChannelCount) return E_POINTER;
        *pu32ChannelCount = m_inChannels;
        return S_OK;
    }

    /* IAudioProcessingObjectConfiguration */
    HRESULT STDMETHODCALLTYPE LockForProcess(
        UINT32 u32NumInputConnections,
        NTASI_APO_CONNECTION_DESCRIPTOR **ppInputConnections,
        UINT32 u32NumOutputConnections,
        NTASI_APO_CONNECTION_DESCRIPTOR **ppOutputConnections) override
    {
        if (!m_initialized) return NTASI_APOERR_NOT_INITIALIZED;
        if (m_locked) return NTASI_APOERR_APO_LOCKED;
        if (u32NumInputConnections != 1u || u32NumOutputConnections != 1u ||
            !ppInputConnections || !ppOutputConnections ||
            !ppInputConnections[0] || !ppOutputConnections[0]) {
            return NTASI_APOERR_NUM_CONNECTIONS_INVALID;
        }
        if (!ppInputConnections[0]->pFormat || !ppOutputConnections[0]->pFormat) {
            return NTASI_APOERR_INVALID_CONNECTION_FMT;
        }

        NtasiIAudioMediaType *inType = nullptr;
        NtasiIAudioMediaType *outType = nullptr;
        HRESULT qiIn = ppInputConnections[0]->pFormat->QueryInterface(
            NTASI_IID_IAudioMediaType, (void **)&inType);
        HRESULT qiOut = ppOutputConnections[0]->pFormat->QueryInterface(
            NTASI_IID_IAudioMediaType, (void **)&outType);
        if (FAILED(qiIn) || FAILED(qiOut) || !inType || !outType) {
            if (inType) inType->Release();
            if (outType) outType->Release();
            return NTASI_APOERR_INVALID_CONNECTION_FMT;
        }
        NTASI_UNCOMPRESSEDAUDIOFORMAT inFmt{}, outFmt{};
        HRESULT fmtInHr = inType->GetUncompressedAudioFormat(&inFmt);
        HRESULT fmtOutHr = outType->GetUncompressedAudioFormat(&outFmt);
        inType->Release();
        outType->Release();
        if (FAILED(fmtInHr) || FAILED(fmtOutHr)) {
            return NTASI_APOERR_INVALID_CONNECTION_FMT;
        }
        if (!IsFloat32At48k(inFmt) || !IsFloat32At48k(outFmt) ||
            inFmt.dwSamplesPerFrame < 1u || inFmt.dwSamplesPerFrame > 3u ||
            outFmt.dwSamplesPerFrame < 1u || outFmt.dwSamplesPerFrame > 3u) {
            return NTASI_APOERR_FORMAT_NOT_SUPPORTED;
        }

        m_inChannels  = inFmt.dwSamplesPerFrame;
        m_outChannels = outFmt.dwSamplesPerFrame;
        m_sampleRate  = (UINT32)(inFmt.fFramesPerSecond + 0.5f);
        ntasi_mic_dsp_init(&m_dsp, m_sampleRate, m_inChannels);
        ApplyShmConfig();
        m_locked = true;

        if (m_shm) {
            m_shm->InputChannels  = m_inChannels;
            m_shm->OutputChannels = m_outChannels;
            m_shm->SampleRate     = m_sampleRate;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE UnlockForProcess() override
    {
        m_locked = false;
        return S_OK;
    }

    /* IAudioProcessingObjectRT (100% real-time safe: zero locks/allocs/syscalls) */
    void STDMETHODCALLTYPE APOProcess(
        UINT32 u32NumInputConnections,
        NTASI_APO_CONNECTION_PROPERTY **ppInputConnections,
        UINT32 u32NumOutputConnections,
        NTASI_APO_CONNECTION_PROPERTY **ppOutputConnections) override
    {
        if (u32NumInputConnections != 1u || u32NumOutputConnections != 1u ||
            !ppInputConnections || !ppOutputConnections ||
            !ppInputConnections[0] || !ppOutputConnections[0]) {
            return;
        }
        NTASI_APO_CONNECTION_PROPERTY *inConn  = ppInputConnections[0];
        NTASI_APO_CONNECTION_PROPERTY *outConn = ppOutputConnections[0];
        UINT32 frames = inConn->u32ValidFrameCount;
        outConn->u32ValidFrameCount = frames;

        if (frames == 0u || inConn->u32BufferFlags == NTASI_BUFFER_INVALID) {
            outConn->u32BufferFlags = NTASI_BUFFER_INVALID;
            return;
        }
        if (inConn->u32BufferFlags == NTASI_BUFFER_SILENT || !inConn->pBuffer || !outConn->pBuffer) {
            outConn->u32BufferFlags = NTASI_BUFFER_SILENT;
            return;
        }

        if (m_shm) {
            LONG seq = m_shm->ControlSeq;
            if (seq != m_lastCtrlSeq) {
                ApplyShmConfig();
            }
        }

        const float *inPtr = reinterpret_cast<const float *>(inConn->pBuffer);
        float *outPtr      = reinterpret_cast<float *>(outConn->pBuffer);
        ntasi_mic_dsp_process(&m_dsp, inPtr, m_inChannels, outPtr, m_outChannels, frames);
        outConn->u32BufferFlags = NTASI_BUFFER_VALID;

        m_processCount++;
        if (m_shm && (m_processCount & 1u) == 0u) {
            struct ntasi_mic_dsp_telemetry tel{};
            ntasi_mic_dsp_get_telemetry(&m_dsp, &tel);
            m_shm->FramesProcessed    = tel.frames_processed;
            m_shm->ActiveMode         = m_dsp.cfg.mode;
            m_shm->InputRmsDb[0]      = tel.input_rms_db[0];
            m_shm->InputRmsDb[1]      = tel.input_rms_db[1];
            m_shm->InputRmsDb[2]      = tel.input_rms_db[2];
            m_shm->OutputRmsDb        = tel.output_rms_db;
            m_shm->NoiseFloorDb       = tel.noise_floor_db;
            m_shm->AvgGainReductionDb = tel.avg_gain_reduction_db;
            m_shm->SpatialCoherence   = tel.spatial_coherence;
            m_shm->AgcGainDb          = tel.agc_gain_db;
            m_shm->VoiceActive        = tel.voice_active;
            m_shm->LastProcessTickMs  = GetTickCount();
        }
    }

    UINT32 STDMETHODCALLTYPE CalcInputFrames(UINT32 u32OutputFrameCount) override
    {
        return u32OutputFrameCount;
    }

    UINT32 STDMETHODCALLTYPE CalcOutputFrames(UINT32 u32InputFrameCount) override
    {
        return u32InputFrameCount;
    }

    /* IAudioSystemEffects2 / IAudioSystemEffects3 */
    HRESULT STDMETHODCALLTYPE GetEffectsList(LPGUID *ppEffectsIds, UINT *pcEffects, HANDLE Event) override
    {
        (void)Event;
        if (!ppEffectsIds || !pcEffects) return E_POINTER;
        GUID *ids = (GUID *)CoTaskMemAlloc(sizeof(GUID) * 2u);
        if (!ids) return E_OUTOFMEMORY;
        ids[0] = NTASI_AUDIO_EFFECT_TYPE_BEAMFORMING;
        ids[1] = NTASI_AUDIO_EFFECT_TYPE_NOISE_SUPPRESSION;
        *ppEffectsIds = ids;
        *pcEffects    = 2u;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetControllableSystemEffectsList(
        NTASI_AUDIO_SYSTEMEFFECT **effects, UINT *numEffects, HANDLE event) override
    {
        (void)event;
        if (!effects || !numEffects) return E_POINTER;
        NTASI_AUDIO_SYSTEMEFFECT *list =
            (NTASI_AUDIO_SYSTEMEFFECT *)CoTaskMemAlloc(sizeof(NTASI_AUDIO_SYSTEMEFFECT) * 2u);
        if (!list) return E_OUTOFMEMORY;
        list[0].id          = NTASI_AUDIO_EFFECT_TYPE_BEAMFORMING;
        list[0].canSetState = TRUE;
        list[0].state       = m_bfEnabled ? NTASI_AUDIO_SYSTEMEFFECT_STATE_ON
                                          : NTASI_AUDIO_SYSTEMEFFECT_STATE_OFF;
        list[1].id          = NTASI_AUDIO_EFFECT_TYPE_NOISE_SUPPRESSION;
        list[1].canSetState = TRUE;
        list[1].state       = m_nsEnabled ? NTASI_AUDIO_SYSTEMEFFECT_STATE_ON
                                          : NTASI_AUDIO_SYSTEMEFFECT_STATE_OFF;
        *effects    = list;
        *numEffects = 2u;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetAudioSystemEffectState(
        GUID effectId, NTASI_AUDIO_SYSTEMEFFECT_STATE state) override
    {
        bool on = (state == NTASI_AUDIO_SYSTEMEFFECT_STATE_ON);
        if (IsEqualGUID(effectId, NTASI_AUDIO_EFFECT_TYPE_BEAMFORMING)) {
            m_bfEnabled = on;
            if (m_shm) {
                m_shm->BeamformingEnabled = on ? 1u : 0u;
                InterlockedIncrement(&m_shm->ControlSeq);
            }
            ApplyShmConfig();
            return S_OK;
        }
        if (IsEqualGUID(effectId, NTASI_AUDIO_EFFECT_TYPE_NOISE_SUPPRESSION)) {
            m_nsEnabled = on;
            if (m_shm) {
                m_shm->NoiseSuppressionEnabled = on ? 1u : 0u;
                InterlockedIncrement(&m_shm->ControlSeq);
            }
            ApplyShmConfig();
            return S_OK;
        }
        return E_INVALIDARG;
    }

private:
    void ApplyShmConfig()
    {
        struct ntasi_mic_dsp_config cfg{};
        ntasi_mic_dsp_default_config(&cfg);
        if (m_shm) {
            m_lastCtrlSeq                 = m_shm->ControlSeq;
            cfg.mode                      = m_shm->Mode;
            cfg.beamforming_enabled       = m_shm->BeamformingEnabled != 0u;
            cfg.noise_suppression_enabled = m_shm->NoiseSuppressionEnabled != 0u;
            cfg.agc_enabled               = m_shm->AgcEnabled != 0u;
            cfg.hpf_enabled               = m_shm->HpfEnabled != 0u;
            cfg.ns_floor_db               = m_shm->NoiseFloorDbOverride;
            m_bfEnabled                   = cfg.beamforming_enabled;
            m_nsEnabled                   = cfg.noise_suppression_enabled;
        } else {
            cfg.beamforming_enabled       = m_bfEnabled;
            cfg.noise_suppression_enabled = m_nsEnabled;
        }
        ntasi_mic_dsp_set_config(&m_dsp, &cfg);
    }

    struct NonDelegatingUnknown final : public IUnknown {
        CAppleAopMicApo *owner;
        volatile LONG    ref;
        explicit NonDelegatingUnknown(CAppleAopMicApo *o) : owner(o), ref(1) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
        {
            return owner->NonDelegatingQueryInterface(riid, ppv);
        }
        ULONG STDMETHODCALLTYPE AddRef() override
        {
            return (ULONG)InterlockedIncrement(&ref);
        }
        ULONG STDMETHODCALLTYPE Release() override
        {
            ULONG r = (ULONG)InterlockedDecrement(&ref);
            if (r == 0u) delete owner;
            return r;
        }
    };

    NonDelegatingUnknown m_inner;
    IUnknown            *m_pUnkOuter;
    bool                 m_initialized;
    bool               m_locked;
    UINT32             m_inChannels;
    UINT32             m_outChannels;
    UINT32             m_sampleRate;
    LONG               m_lastCtrlSeq;
    uint32_t           m_processCount;
    bool               m_bfEnabled;
    bool               m_nsEnabled;
    HANDLE             m_hShm;
    APPLE_MIC_APO_SHM *m_shm;
    struct ntasi_mic_dsp m_dsp;
};

class CAppleAopMicApoFactory final : public IClassFactory {
public:
    CAppleAopMicApoFactory() : m_ref(1) { InterlockedIncrement(&g_objCount); }
    ~CAppleAopMicApoFactory() { InterlockedDecrement(&g_objCount); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) {
            *ppv = static_cast<IClassFactory *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        ULONG r = (ULONG)InterlockedDecrement(&m_ref);
        if (r == 0u) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown *pUnkOuter, REFIID riid, void **ppv) override
    {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (pUnkOuter && !IsEqualIID(riid, IID_IUnknown)) return CLASS_E_NOAGGREGATION;
        CAppleAopMicApo *apo = new CAppleAopMicApo(pUnkOuter);
        HRESULT hr = apo->NonDelegatingQueryInterface(riid, ppv);
        apo->NonDelegatingRelease();
        return hr;
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL fLock) override
    {
        if (fLock) InterlockedIncrement(&g_lockCount);
        else       InterlockedDecrement(&g_lockCount);
        return S_OK;
    }

private:
    volatile LONG m_ref;
};

static HRESULT SetRegStr(HKEY root, const wchar_t *subKey, const wchar_t *name, const wchar_t *val)
{
    HKEY hKey = nullptr;
    LSTATUS st = RegCreateKeyExW(root, subKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr);
    if (st != ERROR_SUCCESS) return HRESULT_FROM_WIN32(st);
    DWORD bytes = (DWORD)((wcslen(val) + 1u) * sizeof(wchar_t));
    st = RegSetValueExW(hKey, name, 0, REG_SZ, (const BYTE *)val, bytes);
    RegCloseKey(hKey);
    return HRESULT_FROM_WIN32(st);
}

static HRESULT SetRegDword(HKEY root, const wchar_t *subKey, const wchar_t *name, DWORD val)
{
    HKEY hKey = nullptr;
    LSTATUS st = RegCreateKeyExW(root, subKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr);
    if (st != ERROR_SUCCESS) return HRESULT_FROM_WIN32(st);
    st = RegSetValueExW(hKey, name, 0, REG_DWORD, (const BYTE *)&val, sizeof(val));
    RegCloseKey(hKey);
    return HRESULT_FROM_WIN32(st);
}

extern "C" BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        g_hModule = hInst;
        DisableThreadLibraryCalls(hInst);
    }
    return TRUE;
}

extern "C" HRESULT __stdcall DllCanUnloadNow(void)
{
    return (g_objCount == 0 && g_lockCount == 0) ? S_OK : S_FALSE;
}

extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID rclsid, REFIID riid, void **ppv)
{
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (!IsEqualCLSID(rclsid, CLSID_AppleAopMicApo)) return CLASS_E_CLASSNOTAVAILABLE;
    CAppleAopMicApoFactory *fac = new CAppleAopMicApoFactory();
    HRESULT hr = fac->QueryInterface(riid, ppv);
    fac->Release();
    return hr;
}

extern "C" HRESULT __stdcall DllRegisterServer(void)
{
    wchar_t path[MAX_PATH] = {};
    if (!GetModuleFileNameW(g_hModule, path, MAX_PATH)) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    const wchar_t *clsidKey = L"CLSID\\" APPLE_MIC_APO_CLSID_STR;
    const wchar_t *inprocKey = L"CLSID\\" APPLE_MIC_APO_CLSID_STR L"\\InprocServer32";
    const wchar_t *apoKey = L"AudioEngine\\AudioProcessingObjects\\" APPLE_MIC_APO_CLSID_STR;

    HRESULT hr = SetRegStr(HKEY_CLASSES_ROOT, clsidKey, nullptr,
                           L"Apple 3-Mic Beamforming & Noise Suppression APO");
    if (FAILED(hr)) return hr;
    hr = SetRegStr(HKEY_CLASSES_ROOT, inprocKey, nullptr, path);
    if (FAILED(hr)) return hr;
    hr = SetRegStr(HKEY_CLASSES_ROOT, inprocKey, L"ThreadingModel", L"Both");
    if (FAILED(hr)) return hr;

    hr = SetRegStr(HKEY_CLASSES_ROOT, apoKey, L"FriendlyName",
                   L"Apple 3-Mic Beamforming & Noise Suppression APO");
    if (FAILED(hr)) return hr;
    hr = SetRegStr(HKEY_CLASSES_ROOT, apoKey, L"Copyright", L"Aurora Silicon");
    if (FAILED(hr)) return hr;
    hr = SetRegDword(HKEY_CLASSES_ROOT, apoKey, L"MajorVersion", 1u);
    if (FAILED(hr)) return hr;
    hr = SetRegDword(HKEY_CLASSES_ROOT, apoKey, L"MinorVersion", 0u);
    if (FAILED(hr)) return hr;
    hr = SetRegDword(HKEY_CLASSES_ROOT, apoKey, L"Flags",
                     NTASI_APO_FLAG_FRAMESPERSECOND_MUST_MATCH |
                     NTASI_APO_FLAG_BITSPERSAMPLE_MUST_MATCH);
    if (FAILED(hr)) return hr;
    hr = SetRegDword(HKEY_CLASSES_ROOT, apoKey, L"MinInputConnections", 1u);
    if (FAILED(hr)) return hr;
    hr = SetRegDword(HKEY_CLASSES_ROOT, apoKey, L"MaxInputConnections", 1u);
    if (FAILED(hr)) return hr;
    hr = SetRegDword(HKEY_CLASSES_ROOT, apoKey, L"MinOutputConnections", 1u);
    if (FAILED(hr)) return hr;
    hr = SetRegDword(HKEY_CLASSES_ROOT, apoKey, L"MaxOutputConnections", 1u);
    if (FAILED(hr)) return hr;
    hr = SetRegDword(HKEY_CLASSES_ROOT, apoKey, L"MaxInstances", 0xFFFFFFFFu);
    if (FAILED(hr)) return hr;
    hr = SetRegDword(HKEY_CLASSES_ROOT, apoKey, L"NumAPOInterfaces", 6u);
    if (FAILED(hr)) return hr;
    hr = SetRegStr(HKEY_CLASSES_ROOT, apoKey, L"APOInterface0",
                   L"{FD7F2B29-24D0-4B5C-B177-592C39F9CA10}");
    if (FAILED(hr)) return hr;
    hr = SetRegStr(HKEY_CLASSES_ROOT, apoKey, L"APOInterface1",
                   L"{9E1D6A6D-DDBC-4E95-A4C7-AD64BA37846C}");
    if (FAILED(hr)) return hr;
    hr = SetRegStr(HKEY_CLASSES_ROOT, apoKey, L"APOInterface2",
                   L"{0E5ED805-ABA6-49C3-8F9A-2B8C889C4FA8}");
    if (FAILED(hr)) return hr;
    hr = SetRegStr(HKEY_CLASSES_ROOT, apoKey, L"APOInterface3",
                   L"{5FA00F27-ADD6-499A-8A9D-6B98521FA75B}");
    if (FAILED(hr)) return hr;
    hr = SetRegStr(HKEY_CLASSES_ROOT, apoKey, L"APOInterface4",
                   L"{BAFE99D2-7436-44CE-9E0E-4D89AFBFFF56}");
    if (FAILED(hr)) return hr;
    hr = SetRegStr(HKEY_CLASSES_ROOT, apoKey, L"APOInterface5",
                   L"{C58B31CD-FC6A-4255-BC1F-AD29BB0A4A17}");
    return hr;
}

extern "C" HRESULT __stdcall DllUnregisterServer(void)
{
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"AudioEngine\\AudioProcessingObjects\\" APPLE_MIC_APO_CLSID_STR);
    RegDeleteTreeW(HKEY_CLASSES_ROOT, L"CLSID\\" APPLE_MIC_APO_CLSID_STR);
    return S_OK;
}
