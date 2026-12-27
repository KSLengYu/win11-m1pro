/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * AuroraVideoDecMft.cpp - Windows Media Foundation Hardware H.264 Decoder MFT
 * backed by AppleAvd.sys (Apple Silicon AVD hardware).
 */

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winioctl.h>
#include <initguid.h>
#include <cguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mferror.h>
#include <strmif.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <deque>
#include <new>
#include <vector>

#include "avd_h264_bitstream.h"
#include "avd_h264_session.h"
#include "avd_hevc_bitstream.h"
#include "avd_hevc_session.h"
#include "avd_vp9_bitstream.h"
#include "avd_vp9_session.h"

enum class AvdCodec { H264, Hevc, Vp9 };

/* CLSID_AuroraAvdH264Decoder: {A5D81420-4832-4634-8001-4155524F5241} */
DEFINE_GUID(CLSID_AuroraAvdH264Decoder,
    0xa5d81420, 0x4832, 0x4634, 0x80, 0x01, 0x41, 0x55, 0x52, 0x4f, 0x52, 0x41);

/* CLSID_AuroraAvdHevcDecoder: {A5D81420-4845-5643-8002-4155524F5241} */
DEFINE_GUID(CLSID_AuroraAvdHevcDecoder,
    0xa5d81420, 0x4845, 0x5643, 0x80, 0x02, 0x41, 0x55, 0x52, 0x4f, 0x52, 0x41);

/* CLSID_AuroraAvdVp9Decoder: {A5D81420-5650-3930-8003-4155524F5241} */
DEFINE_GUID(CLSID_AuroraAvdVp9Decoder,
    0xa5d81420, 0x5650, 0x3930, 0x80, 0x03, 0x41, 0x55, 0x52, 0x4f, 0x52, 0x41);

DEFINE_GUID(AURORA_MEDIASUBTYPE_AVC1,
    0x31435641, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

DEFINE_GUID(AURORA_MEDIASUBTYPE_HEVC,
    0x43564548, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

DEFINE_GUID(AURORA_MEDIASUBTYPE_HEVS,
    0x53564548, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

DEFINE_GUID(AURORA_MEDIASUBTYPE_HVC1,
    0x31637668, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

DEFINE_GUID(AURORA_MEDIASUBTYPE_HEV1,
    0x31766568, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

DEFINE_GUID(AURORA_MEDIASUBTYPE_P010,
    0x30313050, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

DEFINE_GUID(AURORA_MFSampleExtension_CleanPoint,
    0x9cdf01d8, 0xa0f0, 0x43ba, 0xb0, 0x77, 0xea, 0xa0, 0x6c, 0xbd, 0x72, 0x8a);

DEFINE_GUID(AURORA_MFT_SUPPORT_DYNAMIC_FORMAT_CHANGE,
    0x53476a11, 0x3f13, 0x49fb, 0xac, 0x42, 0xee, 0x27, 0x33, 0xc9, 0x67, 0x41);

DEFINE_GUID(AURORA_MF_SA_D3D11_AWARE,
    0x206b4fc8, 0xfcf9, 0x4c51, 0xaf, 0xe3, 0x97, 0x64, 0x36, 0x9e, 0x33, 0xa0);

static HMODULE g_hModule = nullptr;
static std::atomic<long> g_dllRefCount{0};

struct CritLock {
    CRITICAL_SECTION &cs;
    explicit CritLock(CRITICAL_SECTION &c) : cs(c) { EnterCriticalSection(&cs); }
    ~CritLock() { LeaveCriticalSection(&cs); }
    CritLock(const CritLock &) = delete;
    CritLock &operator=(const CritLock &) = delete;
};

static bool ProbeAppleAvdReady(AvdCodec codec)
{
    HANDLE h = CreateFileA(APPLE_AVD_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    AVD_CAPS_OUT caps{};
    DWORD br = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_AVD_GET_CAPS, nullptr, 0,
                              &caps, sizeof(caps), &br, nullptr);
    CloseHandle(h);
    uint32_t needCap = (codec == AvdCodec::Hevc) ? APPLE_AVD_CAP_HEVC
                     : (codec == AvdCodec::Vp9)  ? APPLE_AVD_CAP_VP9
                                                 : APPLE_AVD_CAP_H264;
    return ok && caps.Ready && caps.QfwActive &&
           ((caps.Capabilities & needCap) != 0u);
}

static bool IsHvccRecord(const uint8_t *blob, UINT32 len, bool hintHvcc)
{
    if (len < 23u)
        return false;
    if (blob[0] == 0u)
        return false;
    if (hintHvcc && blob[0] == 1u)
        return true;
    return blob[0] == 1u && ((blob[21] & 0xfcu) == 0xfcu);
}

static bool IsAvccRecord(const uint8_t *blob, UINT32 len, bool hintAvc1)
{
    if (len < 7u)
        return false;
    if (blob[0] == 0u)
        return false; /* starts with Annex-B 00 00 ... */
    if (hintAvc1 && blob[0] == 1u)
        return true;
    return blob[0] == 1u && ((blob[4] & 0xfcu) == 0xfcu) && ((blob[5] & 0xe0u) == 0xe0u);
}

struct QueuedFrame {
    std::vector<uint8_t> data; /* tight NV12 (8b) or P010LE (10b) */
    uint32_t w = 0;
    uint32_t h = 0;
    uint8_t  bitDepth = 8;
    int64_t  pts = 0;
    int64_t  dur = 0;
    bool     isIdr = false;
};

static void ConvertP010ToNv12(const uint8_t *src, uint32_t w, uint32_t h, uint8_t *dst)
{
    size_t yCount = static_cast<size_t>(w) * h;
    size_t uvCount = static_cast<size_t>(w) * (h / 2u);
    const uint16_t *sy = reinterpret_cast<const uint16_t *>(src);
    const uint16_t *suv = sy + yCount;
    for (size_t i = 0; i < yCount; ++i)
        dst[i] = static_cast<uint8_t>(sy[i] >> 8);
    uint8_t *duv = dst + yCount;
    for (size_t i = 0; i < uvCount; ++i)
        duv[i] = static_cast<uint8_t>(suv[i] >> 8);
}

static void ConvertNv12ToIyuv(const uint8_t *src, uint32_t w, uint32_t h,
                              uint8_t *dstY, LONG dstYStride,
                              uint8_t *dstU, LONG dstUStride,
                              uint8_t *dstV, LONG dstVStride)
{
    for (uint32_t y = 0; y < h; ++y)
        memcpy(dstY + (ptrdiff_t)y * dstYStride, src + (size_t)y * w, w);
    const uint8_t *srcUv = src + (size_t)w * h;
    for (uint32_t y = 0; y < h / 2u; ++y) {
        const uint8_t *row = srcUv + (size_t)y * w;
        uint8_t *ru = dstU + (ptrdiff_t)y * dstUStride;
        uint8_t *rv = dstV + (ptrdiff_t)y * dstVStride;
        for (uint32_t x = 0; x < w / 2u; ++x) {
            ru[x] = row[x * 2u];
            rv[x] = row[x * 2u + 1u];
        }
    }
}

class AuroraAvdDecMft final : public IMFTransform, public IMFMediaEventGenerator {
public:
    explicit AuroraAvdDecMft(AvdCodec codec) : m_codec(codec), m_ref(1)
    {
        g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
        InitializeCriticalSection(&m_cs);
        memset(&m_sess, 0, sizeof(m_sess));
        m_sess.dev = INVALID_HANDLE_VALUE;
        memset(&m_hevcSess, 0, sizeof(m_hevcSess));
        m_hevcSess.dev = INVALID_HANDLE_VALUE;
        memset(&m_vp9Sess, 0, sizeof(m_vp9Sess));
        m_vp9Sess.dev = INVALID_HANDLE_VALUE;
    }

    ~AuroraAvdDecMft()
    {
        CloseSessionLocked();
        m_outQueue.clear();
        if (m_eventQueue) {
            m_eventQueue->Shutdown();
            m_eventQueue->Release();
            m_eventQueue = nullptr;
        }
        if (m_inType) { m_inType->Release(); m_inType = nullptr; }
        if (m_outType) { m_outType->Release(); m_outType = nullptr; }
        if (m_attrs) { m_attrs->Release(); m_attrs = nullptr; }
        DeleteCriticalSection(&m_cs);
        g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
    }

    HRESULT Init()
    {
        if (!ProbeAppleAvdReady(m_codec))
            return E_FAIL;

        HRESULT hr = MFCreateAttributes(&m_attrs, 8);
        if (FAILED(hr))
            return hr;
        hr = m_attrs->SetUINT32(MF_TRANSFORM_ASYNC, TRUE);
        if (FAILED(hr)) return hr;
        hr = m_attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, FALSE);
        if (FAILED(hr)) return hr;
        hr = m_attrs->SetUINT32(AURORA_MFT_SUPPORT_DYNAMIC_FORMAT_CHANGE, TRUE);
        if (FAILED(hr)) return hr;
        hr = m_attrs->SetUINT32(AURORA_MF_SA_D3D11_AWARE, FALSE);
        if (FAILED(hr)) return hr;
        const wchar_t *hwUrl = (m_codec == AvdCodec::Hevc) ? L"AppleAvdHevc"
                             : (m_codec == AvdCodec::Vp9)  ? L"AppleAvdVp9"
                                                           : L"AppleAvdH264";
        (void)m_attrs->SetString(MFT_ENUM_HARDWARE_URL_Attribute, hwUrl);

        hr = MFCreateEventQueue(&m_eventQueue);
        if (FAILED(hr))
            return hr;
        return S_OK;
    }

    /* ---------------- IUnknown ---------------- */
    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override
    {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IMFTransform)) {
            *ppv = static_cast<IMFTransform *>(this);
        } else if (IsEqualIID(riid, IID_IMFMediaEventGenerator)) {
            *ppv = static_cast<IMFMediaEventGenerator *>(this);
        } else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    STDMETHODIMP_(ULONG) AddRef() override
    {
        return static_cast<ULONG>(m_ref.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    STDMETHODIMP_(ULONG) Release() override
    {
        long n = m_ref.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (n == 0)
            delete this;
        return static_cast<ULONG>(n);
    }

    /* ---------------- IMFMediaEventGenerator ---------------- */
    STDMETHODIMP GetEvent(DWORD dwFlags, IMFMediaEvent **ppEvent) override
    {
        IMFMediaEventQueue *q = nullptr;
        {
            CritLock lk(m_cs);
            q = m_eventQueue;
            if (q) q->AddRef();
        }
        if (!q) return MF_E_SHUTDOWN;
        HRESULT hr = q->GetEvent(dwFlags, ppEvent);
        q->Release();
        return hr;
    }

    STDMETHODIMP BeginGetEvent(IMFAsyncCallback *pCallback, IUnknown *punkState) override
    {
        CritLock lk(m_cs);
        return m_eventQueue ? m_eventQueue->BeginGetEvent(pCallback, punkState) : MF_E_SHUTDOWN;
    }

    STDMETHODIMP EndGetEvent(IMFAsyncResult *pResult, IMFMediaEvent **ppEvent) override
    {
        CritLock lk(m_cs);
        return m_eventQueue ? m_eventQueue->EndGetEvent(pResult, ppEvent) : MF_E_SHUTDOWN;
    }

    STDMETHODIMP QueueEvent(MediaEventType met, REFGUID guidExtendedType,
                            HRESULT hrStatus, const PROPVARIANT *pvValue) override
    {
        CritLock lk(m_cs);
        return m_eventQueue ? m_eventQueue->QueueEventParamVar(met, guidExtendedType, hrStatus, pvValue)
                            : MF_E_SHUTDOWN;
    }

    /* ---------------- IMFTransform ---------------- */
    STDMETHODIMP GetStreamLimits(DWORD *pdwInputMinimum, DWORD *pdwInputMaximum,
                                 DWORD *pdwOutputMinimum, DWORD *pdwOutputMaximum) override
    {
        if (!pdwInputMinimum || !pdwInputMaximum || !pdwOutputMinimum || !pdwOutputMaximum)
            return E_POINTER;
        *pdwInputMinimum = *pdwInputMaximum = 1;
        *pdwOutputMinimum = *pdwOutputMaximum = 1;
        return S_OK;
    }

    STDMETHODIMP GetStreamCount(DWORD *pcInputStreams, DWORD *pcOutputStreams) override
    {
        if (!pcInputStreams || !pcOutputStreams) return E_POINTER;
        *pcInputStreams = 1;
        *pcOutputStreams = 1;
        return S_OK;
    }

    STDMETHODIMP GetStreamIDs(DWORD, DWORD *, DWORD, DWORD *) override { return E_NOTIMPL; }

    STDMETHODIMP GetInputStreamInfo(DWORD dwInputStreamID, MFT_INPUT_STREAM_INFO *pInfo) override
    {
        if (dwInputStreamID != 0) return MF_E_INVALIDSTREAMNUMBER;
        if (!pInfo) return E_POINTER;
        pInfo->hnsMaxLatency = 0;
        pInfo->dwFlags = MFT_INPUT_STREAM_WHOLE_SAMPLES;
        pInfo->cbSize = 0;
        pInfo->cbMaxLookahead = 0;
        pInfo->cbAlignment = 0;
        return S_OK;
    }

    STDMETHODIMP GetOutputStreamInfo(DWORD dwOutputStreamID, MFT_OUTPUT_STREAM_INFO *pInfo) override
    {
        if (dwOutputStreamID != 0) return MF_E_INVALIDSTREAMNUMBER;
        if (!pInfo) return E_POINTER;
        CritLock lk(m_cs);
        pInfo->dwFlags = MFT_OUTPUT_STREAM_WHOLE_SAMPLES |
                         MFT_OUTPUT_STREAM_SINGLE_SAMPLE_PER_BUFFER |
                         MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES;
        uint32_t w = m_dispW ? m_dispW : 1280u;
        uint32_t h = m_dispH ? m_dispH : 720u;
        pInfo->cbSize = w * h * 3u / 2u;
        pInfo->cbAlignment = 0;
        return S_OK;
    }

    STDMETHODIMP GetAttributes(IMFAttributes **ppAttributes) override
    {
        if (!ppAttributes) return E_POINTER;
        CritLock lk(m_cs);
        if (!m_attrs) return E_UNEXPECTED;
        *ppAttributes = m_attrs;
        m_attrs->AddRef();
        return S_OK;
    }

    STDMETHODIMP GetInputStreamAttributes(DWORD dwInputStreamID, IMFAttributes **ppAttributes) override
    {
        if (dwInputStreamID != 0) return MF_E_INVALIDSTREAMNUMBER;
        if (!ppAttributes) return E_POINTER;
        *ppAttributes = nullptr;
        return E_NOTIMPL;
    }

    STDMETHODIMP GetOutputStreamAttributes(DWORD dwOutputStreamID, IMFAttributes **ppAttributes) override
    {
        if (dwOutputStreamID != 0) return MF_E_INVALIDSTREAMNUMBER;
        if (!ppAttributes) return E_POINTER;
        *ppAttributes = nullptr;
        return E_NOTIMPL;
    }

    STDMETHODIMP DeleteInputStream(DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP AddInputStreams(DWORD, DWORD *) override { return E_NOTIMPL; }

    STDMETHODIMP GetInputAvailableType(DWORD dwInputStreamID, DWORD dwTypeIndex,
                                       IMFMediaType **ppType) override
    {
        if (dwInputStreamID != 0) return MF_E_INVALIDSTREAMNUMBER;
        if (!ppType) return E_POINTER;
        *ppType = nullptr;
        DWORD maxTypes = (m_codec == AvdCodec::Hevc) ? 4u
                       : (m_codec == AvdCodec::Vp9)  ? 1u : 2u;
        if (dwTypeIndex >= maxTypes) return MF_E_NO_MORE_TYPES;

        IMFMediaType *mt = nullptr;
        HRESULT hr = MFCreateMediaType(&mt);
        if (FAILED(hr)) return hr;
        mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        if (m_codec == AvdCodec::Hevc) {
            const GUID *subs[4] = {
                &AURORA_MEDIASUBTYPE_HEVC, &AURORA_MEDIASUBTYPE_HEVS,
                &AURORA_MEDIASUBTYPE_HVC1, &AURORA_MEDIASUBTYPE_HEV1,
            };
            mt->SetGUID(MF_MT_SUBTYPE, *subs[dwTypeIndex]);
        } else if (m_codec == AvdCodec::Vp9) {
            mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_VP90);
        } else {
            mt->SetGUID(MF_MT_SUBTYPE, (dwTypeIndex == 0u) ? MFVideoFormat_H264 : AURORA_MEDIASUBTYPE_AVC1);
        }
        *ppType = mt;
        return S_OK;
    }

    STDMETHODIMP GetOutputAvailableType(DWORD dwOutputStreamID, DWORD dwTypeIndex,
                                        IMFMediaType **ppType) override
    {
        if (dwOutputStreamID != 0) return MF_E_INVALIDSTREAMNUMBER;
        if (!ppType) return E_POINTER;
        *ppType = nullptr;
        CritLock lk(m_cs);
        if (!m_inType) return MF_E_TRANSFORM_TYPE_NOT_SET;
        bool supportsP010 = (m_codec == AvdCodec::Hevc || m_codec == AvdCodec::Vp9);
        DWORD typeCount = supportsP010 ? 3u : 2u;
        if (dwTypeIndex >= typeCount) return MF_E_NO_MORE_TYPES;

        uint32_t w = m_dispW ? m_dispW : 1280u;
        uint32_t h = m_dispH ? m_dispH : 720u;

        GUID outSub = MFVideoFormat_NV12;
        bool isP010 = false;
        if (supportsP010 && m_is10Bit) {
            if (dwTypeIndex == 0u) { outSub = AURORA_MEDIASUBTYPE_P010; isP010 = true; }
            else if (dwTypeIndex == 1u) { outSub = MFVideoFormat_NV12; }
            else { outSub = MFVideoFormat_IYUV; }
        } else {
            if (dwTypeIndex == 0u) { outSub = MFVideoFormat_NV12; }
            else if (dwTypeIndex == 1u) { outSub = MFVideoFormat_IYUV; }
            else { outSub = AURORA_MEDIASUBTYPE_P010; isP010 = true; }
        }

        IMFMediaType *mt = nullptr;
        HRESULT hr = MFCreateMediaType(&mt);
        if (FAILED(hr)) return hr;
        mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        mt->SetGUID(MF_MT_SUBTYPE, outSub);
        MFSetAttributeSize(mt, MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(mt, MF_MT_FRAME_RATE, m_fpsNum, m_fpsDen);
        MFSetAttributeRatio(mt, MF_MT_PIXEL_ASPECT_RATIO, m_sarNum, m_sarDen);
        mt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        mt->SetUINT32(MF_MT_DEFAULT_STRIDE, isP010 ? (w * 2u) : w);
        mt->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE);
        mt->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
        mt->SetUINT32(MF_MT_SAMPLE_SIZE, isP010 ? (w * h * 3u) : (w * h * 3u / 2u));

        MFVideoArea area{};
        area.Area.cx = static_cast<LONG>(w);
        area.Area.cy = static_cast<LONG>(h);
        mt->SetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<const UINT8 *>(&area), sizeof(area));
        mt->SetBlob(MF_MT_GEOMETRIC_APERTURE, reinterpret_cast<const UINT8 *>(&area), sizeof(area));

        if (m_hasVideoSignal) {
            mt->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE,
                          m_fullRange ? MFNominalRange_0_255 : MFNominalRange_16_235);
        }
        if (m_hasColorDesc) {
            if (m_primaries == 1u) mt->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
            else if (m_primaries == 6u) mt->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_SMPTE170M);
            else if (m_primaries == 9u) mt->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT2020);
            if (m_matrix == 1u) mt->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
            else if (m_matrix == 6u) mt->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT601);
            else if (m_matrix == 9u) mt->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT2020_10);
            if (m_transfer == 1u) mt->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
            else if (m_transfer == 6u) mt->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_240M);
        }

        *ppType = mt;
        return S_OK;
    }

    STDMETHODIMP SetInputType(DWORD dwInputStreamID, IMFMediaType *pType, DWORD dwFlags) override
    {
        if (dwInputStreamID != 0) return MF_E_INVALIDSTREAMNUMBER;
        CritLock lk(m_cs);
        if (!pType) {
            if (!(dwFlags & MFT_SET_TYPE_TEST_ONLY)) {
                CloseSessionLocked();
                m_outQueue.clear();
                if (m_inType) { m_inType->Release(); m_inType = nullptr; }
            }
            return S_OK;
        }

        GUID major{}, sub{};
        if (FAILED(pType->GetGUID(MF_MT_MAJOR_TYPE, &major)) || !IsEqualGUID(major, MFMediaType_Video))
            return MF_E_INVALIDMEDIATYPE;
        if (FAILED(pType->GetGUID(MF_MT_SUBTYPE, &sub)))
            return MF_E_INVALIDMEDIATYPE;

        if (m_codec == AvdCodec::Vp9) {
            if (!IsEqualGUID(sub, MFVideoFormat_VP90))
                return MF_E_INVALIDMEDIATYPE;

            UINT32 prof = 0;
            bool hint10 = false;
            if (SUCCEEDED(pType->GetUINT32(MF_MT_MPEG2_PROFILE, &prof))) {
                if (prof != 0u && prof != 2u)
                    return MF_E_INVALIDMEDIATYPE; /* Profile 0 (8-bit) or Profile 2 (10-bit) 4:2:0 */
                hint10 = (prof == 2u);
            }

            UINT32 w = 0, h = 0;
            if (SUCCEEDED(MFGetAttributeSize(pType, MF_MT_FRAME_SIZE, &w, &h))) {
                if (w == 0u || h == 0u || (w & 1u) != 0u || (h & 1u) != 0u ||
                    w > AVD_VP9_MAX_WIDTH || h > AVD_VP9_MAX_HEIGHT)
                    return MF_E_INVALIDMEDIATYPE;
            }

            if (dwFlags & MFT_SET_TYPE_TEST_ONLY)
                return S_OK;

            IMFMediaType *clone = nullptr;
            HRESULT hr = MFCreateMediaType(&clone);
            if (FAILED(hr)) return hr;
            hr = pType->CopyAllItems(clone);
            if (FAILED(hr)) { clone->Release(); return hr; }

            CloseSessionLocked();
            m_outQueue.clear();
            if (m_inType) m_inType->Release();
            m_inType = clone;
            m_isAvcc = false;
            m_nalLenSize = 0u;
            m_seqExtradata.clear();

            UINT32 fn = 30u, fd = 1u;
            if (SUCCEEDED(MFGetAttributeRatio(pType, MF_MT_FRAME_RATE, &fn, &fd)) && fn > 0u && fd > 0u) {
                m_fpsNum = fn;
                m_fpsDen = fd;
            }
            if (w > 0u && h > 0u) {
                m_dispW = w;
                m_dispH = h;
            }
            m_is10Bit = hint10;
            m_userChose8BitOn10Bit = false;
            m_streamChangePending = false;
            return S_OK;
        }

        if (m_codec == AvdCodec::Hevc) {
            bool isHevcEs = IsEqualGUID(sub, AURORA_MEDIASUBTYPE_HEVC) ||
                            IsEqualGUID(sub, AURORA_MEDIASUBTYPE_HEVS);
            bool isHvccBox = IsEqualGUID(sub, AURORA_MEDIASUBTYPE_HVC1) ||
                             IsEqualGUID(sub, AURORA_MEDIASUBTYPE_HEV1);
            if (!isHevcEs && !isHvccBox)
                return MF_E_INVALIDMEDIATYPE;

            UINT32 prof = 0;
            bool hint10 = false;
            if (SUCCEEDED(pType->GetUINT32(MF_MT_MPEG2_PROFILE, &prof)) && prof != 0u) {
                if (prof != 1u && prof != 2u) /* HEVC Main (8-bit) or Main10 (10-bit) */
                    return MF_E_INVALIDMEDIATYPE;
                hint10 = (prof == 2u);
            }

            UINT32 w = 0, h = 0;
            if (SUCCEEDED(MFGetAttributeSize(pType, MF_MT_FRAME_SIZE, &w, &h))) {
                if (w == 0u || h == 0u || (w & 1u) != 0u || (h & 1u) != 0u ||
                    w > AVD_HEVC_MAX_WIDTH || h > AVD_HEVC_MAX_HEIGHT)
                    return MF_E_INVALIDMEDIATYPE;
            }

            UINT32 seqLen = 0;
            std::vector<uint8_t> seqBlob;
            struct avd_hevc_sps testSps[AVD_HEVC_MAX_SPS];
            struct avd_hevc_pps testPps[AVD_HEVC_MAX_PPS];
            memset(testSps, 0, sizeof(testSps));
            memset(testPps, 0, sizeof(testPps));
            bool parsedHvcc = false;
            uint8_t parsedNalLenSz = 4u;
            int parsedSpsId = -1;

            if (SUCCEEDED(pType->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &seqLen)) && seqLen > 0u) {
                seqBlob.resize(seqLen);
                if (SUCCEEDED(pType->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, seqBlob.data(), seqLen, &seqLen))) {
                    if (IsHvccRecord(seqBlob.data(), seqLen, isHvccBox)) {
                        if (avd_hevc_parse_hvcc_extradata(seqBlob.data(), seqLen,
                                                          &parsedNalLenSz, testSps, testPps) != AVD_HEVC_OK)
                            return MF_E_INVALIDMEDIATYPE;
                        parsedHvcc = true;
                    } else {
                        struct avd_hevc_nalu nals[64];
                        uint32_t nn = 0u;
                        if (avd_hevc_split_annexb(seqBlob.data(), seqLen, nals, 64u, &nn) != AVD_HEVC_OK)
                            return MF_E_INVALIDMEDIATYPE;
                        for (uint32_t i = 0; i < nn; ++i) {
                            if (nals[i].nal_unit_type == AVD_HEVC_NAL_SPS) {
                                struct avd_hevc_sps s;
                                if (avd_hevc_parse_sps(seqBlob.data() + nals[i].off, nals[i].len, &s) != AVD_HEVC_OK)
                                    return MF_E_INVALIDMEDIATYPE;
                                testSps[s.sps_id] = s;
                            } else if (nals[i].nal_unit_type == AVD_HEVC_NAL_PPS) {
                                struct avd_hevc_pps p;
                                if (avd_hevc_parse_pps(seqBlob.data() + nals[i].off, nals[i].len, testSps, &p) != AVD_HEVC_OK)
                                    return MF_E_INVALIDMEDIATYPE;
                                testPps[p.pps_id] = p;
                            }
                        }
                    }
                    for (int i = 0; i < (int)AVD_HEVC_MAX_SPS; ++i) {
                        if (testSps[i].valid) { parsedSpsId = i; break; }
                    }
                }
            }

            if (dwFlags & MFT_SET_TYPE_TEST_ONLY)
                return S_OK;

            IMFMediaType *clone = nullptr;
            HRESULT hr = MFCreateMediaType(&clone);
            if (FAILED(hr)) return hr;
            hr = pType->CopyAllItems(clone);
            if (FAILED(hr)) { clone->Release(); return hr; }

            CloseSessionLocked();
            m_outQueue.clear();
            if (m_inType) m_inType->Release();
            m_inType = clone;
            m_isAvcc = parsedHvcc || isHvccBox;
            m_nalLenSize = parsedHvcc ? parsedNalLenSz : 4u;
            m_seqExtradata = std::move(seqBlob);

            UINT32 fn = 30u, fd = 1u;
            if (SUCCEEDED(MFGetAttributeRatio(pType, MF_MT_FRAME_RATE, &fn, &fd)) && fn > 0u && fd > 0u) {
                m_fpsNum = fn;
                m_fpsDen = fd;
            }
            if (parsedSpsId >= 0) {
                ApplyHevcSpsMetadataLocked(&testSps[parsedSpsId]);
            } else if (w > 0u && h > 0u) {
                m_dispW = w;
                m_dispH = h;
                m_is10Bit = hint10;
            }
            if (hint10) m_is10Bit = true;
            m_userChose8BitOn10Bit = false;
            m_streamChangePending = false;
            return S_OK;
        }

        bool isH264 = IsEqualGUID(sub, MFVideoFormat_H264);
        bool isAvc1 = IsEqualGUID(sub, AURORA_MEDIASUBTYPE_AVC1);
        if (!isH264 && !isAvc1)
            return MF_E_INVALIDMEDIATYPE;

        /* Reject obviously unsupported profile values up front if caller advertises them. */
        UINT32 prof = 0;
        if (SUCCEEDED(pType->GetUINT32(MF_MT_MPEG2_PROFILE, &prof)) && prof != 0u) {
            if (prof != 66u && prof != 77u && prof != 88u && prof != 100u &&
                prof != 578u) /* Constrained Baseline */
                return MF_E_INVALIDMEDIATYPE;
        }

        UINT32 w = 0, h = 0;
        if (SUCCEEDED(MFGetAttributeSize(pType, MF_MT_FRAME_SIZE, &w, &h))) {
            if (w == 0u || h == 0u || (w & 1u) != 0u || (h & 1u) != 0u ||
                w > AVD_H264_MAX_WIDTH || h > AVD_H264_MAX_HEIGHT)
                return MF_E_INVALIDMEDIATYPE;
        }

        /* Validate sequence header / avcC extradata if present. */
        UINT32 seqLen = 0;
        std::vector<uint8_t> seqBlob;
        struct avd_h264_sps testSps[AVD_H264_MAX_SPS];
        struct avd_h264_pps testPps[AVD_H264_MAX_PPS];
        memset(testSps, 0, sizeof(testSps));
        memset(testPps, 0, sizeof(testPps));
        bool parsedAvcc = false;
        uint8_t parsedNalLenSz = 4u;
        int parsedSpsId = -1;

        if (SUCCEEDED(pType->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &seqLen)) && seqLen > 0u) {
            seqBlob.resize(seqLen);
            if (SUCCEEDED(pType->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, seqBlob.data(), seqLen, &seqLen))) {
                if (IsAvccRecord(seqBlob.data(), seqLen, isAvc1)) {
                    int rc = avd_h264_parse_avcc_extradata(seqBlob.data(), seqLen,
                                                           &parsedNalLenSz, testSps, testPps);
                    if (rc != AVD_H264_OK)
                        return MF_E_INVALIDMEDIATYPE;
                    parsedAvcc = true;
                } else {
                    uint32_t cur = 0;
                    struct avd_h264_nalu n;
                    while (avd_h264_next_nalu_annexb(seqBlob.data(), seqLen, &cur, &n) == 1) {
                        if (n.nal_unit_type == AVD_H264_NAL_SPS) {
                            struct avd_h264_sps s;
                            if (avd_h264_parse_sps(seqBlob.data() + n.off, n.len, &s) != AVD_H264_OK)
                                return MF_E_INVALIDMEDIATYPE;
                            testSps[s.sps_id] = s;
                        } else if (n.nal_unit_type == AVD_H264_NAL_PPS) {
                            struct avd_h264_pps p;
                            if (avd_h264_parse_pps(seqBlob.data() + n.off, n.len, testSps, &p) != AVD_H264_OK)
                                return MF_E_INVALIDMEDIATYPE;
                            testPps[p.pps_id] = p;
                        }
                    }
                }
                for (int i = 0; i < (int)AVD_H264_MAX_SPS; ++i) {
                    if (testSps[i].valid) { parsedSpsId = i; break; }
                }
            }
        }

        if (dwFlags & MFT_SET_TYPE_TEST_ONLY)
            return S_OK;

        IMFMediaType *clone = nullptr;
        HRESULT hr = MFCreateMediaType(&clone);
        if (FAILED(hr)) return hr;
        hr = pType->CopyAllItems(clone);
        if (FAILED(hr)) {
            clone->Release();
            return hr;
        }

        CloseSessionLocked();
        m_outQueue.clear();
        if (m_inType) m_inType->Release();
        m_inType = clone;
        m_isAvcc = parsedAvcc || isAvc1;
        m_nalLenSize = parsedAvcc ? parsedNalLenSz : 4u;
        m_seqExtradata = std::move(seqBlob);

        UINT32 fn = 30u, fd = 1u;
        if (SUCCEEDED(MFGetAttributeRatio(pType, MF_MT_FRAME_RATE, &fn, &fd)) && fn > 0u && fd > 0u) {
            m_fpsNum = fn;
            m_fpsDen = fd;
        }

        if (parsedSpsId >= 0) {
            ApplySpsMetadataLocked(&testSps[parsedSpsId]);
        } else if (w > 0u && h > 0u) {
            m_dispW = w;
            m_dispH = h;
        }
        m_streamChangePending = false;
        return S_OK;
    }

    STDMETHODIMP SetOutputType(DWORD dwOutputStreamID, IMFMediaType *pType, DWORD dwFlags) override
    {
        if (dwOutputStreamID != 0) return MF_E_INVALIDSTREAMNUMBER;
        CritLock lk(m_cs);
        if (!pType) {
            if (!(dwFlags & MFT_SET_TYPE_TEST_ONLY)) {
                if (m_outType) { m_outType->Release(); m_outType = nullptr; }
            }
            return S_OK;
        }
        if (!m_inType) return MF_E_TRANSFORM_TYPE_NOT_SET;

        GUID major{}, sub{};
        if (FAILED(pType->GetGUID(MF_MT_MAJOR_TYPE, &major)) || !IsEqualGUID(major, MFMediaType_Video))
            return MF_E_INVALIDMEDIATYPE;
        if (FAILED(pType->GetGUID(MF_MT_SUBTYPE, &sub)))
            return MF_E_INVALIDMEDIATYPE;

        bool isNv12 = IsEqualGUID(sub, MFVideoFormat_NV12);
        bool isIyuv = IsEqualGUID(sub, MFVideoFormat_IYUV);
        bool isP010 = IsEqualGUID(sub, AURORA_MEDIASUBTYPE_P010) &&
                      (m_codec == AvdCodec::Hevc || m_codec == AvdCodec::Vp9);
        if (!isNv12 && !isIyuv && !isP010)
            return MF_E_INVALIDMEDIATYPE;

        UINT32 w = 0, h = 0;
        if (SUCCEEDED(MFGetAttributeSize(pType, MF_MT_FRAME_SIZE, &w, &h))) {
            if (m_dispW != 0u && m_dispH != 0u && (w != m_dispW || h != m_dispH))
                return MF_E_INVALIDMEDIATYPE;
        }

        if (dwFlags & MFT_SET_TYPE_TEST_ONLY)
            return S_OK;

        IMFMediaType *clone = nullptr;
        HRESULT hr = MFCreateMediaType(&clone);
        if (FAILED(hr)) return hr;
        hr = pType->CopyAllItems(clone);
        if (FAILED(hr)) {
            clone->Release();
            return hr;
        }

        if (m_outType) m_outType->Release();
        m_outType = clone;
        m_outIsIyuv = isIyuv;
        m_outIsP010 = isP010;
        if (m_is10Bit && !isP010)
            m_userChose8BitOn10Bit = true;
        else if (isP010)
            m_userChose8BitOn10Bit = false;
        m_outW = (w != 0u) ? w : m_dispW;
        m_outH = (h != 0u) ? h : m_dispH;
        bool hadPendingChange = m_streamChangePending;
        m_streamChangePending = false;
        if (hadPendingChange && !m_outQueue.empty())
            QueueSimpleEventLocked(METransformHaveOutput);
        return S_OK;
    }

    STDMETHODIMP GetInputCurrentType(DWORD dwInputStreamID, IMFMediaType **ppType) override
    {
        if (dwInputStreamID != 0) return MF_E_INVALIDSTREAMNUMBER;
        if (!ppType) return E_POINTER;
        CritLock lk(m_cs);
        if (!m_inType) return MF_E_TRANSFORM_TYPE_NOT_SET;
        *ppType = m_inType;
        m_inType->AddRef();
        return S_OK;
    }

    STDMETHODIMP GetOutputCurrentType(DWORD dwOutputStreamID, IMFMediaType **ppType) override
    {
        if (dwOutputStreamID != 0) return MF_E_INVALIDSTREAMNUMBER;
        if (!ppType) return E_POINTER;
        CritLock lk(m_cs);
        if (!m_outType) return MF_E_TRANSFORM_TYPE_NOT_SET;
        *ppType = m_outType;
        m_outType->AddRef();
        return S_OK;
    }

    STDMETHODIMP GetInputStatus(DWORD dwInputStreamID, DWORD *pdwFlags) override
    {
        if (dwInputStreamID != 0) return MF_E_INVALIDSTREAMNUMBER;
        if (!pdwFlags) return E_POINTER;
        CritLock lk(m_cs);
        *pdwFlags = m_outQueue.empty() ? MFT_INPUT_STATUS_ACCEPT_DATA : 0;
        return S_OK;
    }

    STDMETHODIMP GetOutputStatus(DWORD *pdwFlags) override
    {
        if (!pdwFlags) return E_POINTER;
        CritLock lk(m_cs);
        *pdwFlags = m_outQueue.empty() ? 0 : MFT_OUTPUT_STATUS_SAMPLE_READY;
        return S_OK;
    }

    STDMETHODIMP SetOutputBounds(LONGLONG, LONGLONG) override { return E_NOTIMPL; }
    STDMETHODIMP ProcessEvent(DWORD, IMFMediaEvent *) override { return E_NOTIMPL; }

    STDMETHODIMP ProcessMessage(MFT_MESSAGE_TYPE eMessage, ULONG_PTR ulParam) override
    {
        CritLock lk(m_cs);
        switch (eMessage) {
        case MFT_MESSAGE_NOTIFY_BEGIN_STREAMING:
            if (!m_inType || !m_outType) return MF_E_TRANSFORM_TYPE_NOT_SET;
            return EnsureSessionLocked();

        case MFT_MESSAGE_NOTIFY_START_OF_STREAM:
            if (!m_inType || !m_outType) return MF_E_TRANSFORM_TYPE_NOT_SET;
            {
                HRESULT hr = EnsureSessionLocked();
                if (FAILED(hr)) return hr;
                m_draining = false;
                m_eos = false;
                if (!m_needInputPending && m_outQueue.empty()) {
                    m_needInputPending = true;
                    QueueSimpleEventLocked(METransformNeedInput);
                }
            }
            return S_OK;

        case MFT_MESSAGE_COMMAND_FLUSH:
            m_outQueue.clear();
            if (m_sessionOpen) {
                if (m_codec == AvdCodec::Hevc) avd_hevc_session_flush(&m_hevcSess);
                else if (m_codec == AvdCodec::Vp9) avd_vp9_session_flush(&m_vp9Sess);
                else avd_h264_session_flush(&m_sess);
            }
            m_draining = false;
            m_eos = false;
            m_streamChangePending = false;
            m_needInputPending = false;
            return S_OK;

        case MFT_MESSAGE_COMMAND_DRAIN:
            {
                size_t before = m_outQueue.size();
                if (m_sessionOpen) {
                    if (m_codec == AvdCodec::Hevc)
                        (void)avd_hevc_session_drain(&m_hevcSess, &AuroraAvdDecMft::OnDecodedHevcFrameThunk, this);
                    else if (m_codec == AvdCodec::H264)
                        (void)avd_h264_session_drain(&m_sess, &AuroraAvdDecMft::OnDecodedFrameThunk, this);
                }
                size_t pushed = m_outQueue.size() - before;
                if (m_outQueue.empty()) {
                    m_draining = false;
                    QueueSimpleEventLocked(METransformDrainComplete);
                } else {
                    m_draining = true;
                    for (size_t i = 0; i < pushed; ++i)
                        QueueSimpleEventLocked(METransformHaveOutput);
                }
            }
            return S_OK;

        case MFT_MESSAGE_COMMAND_MARKER:
            if (m_eventQueue) {
                PROPVARIANT var;
                PropVariantInit(&var);
                var.vt = VT_UI8;
                var.uhVal.QuadPart = static_cast<ULONGLONG>(ulParam);
                m_eventQueue->QueueEventParamVar(METransformMarker, GUID_NULL, S_OK, &var);
            }
            return S_OK;

        case MFT_MESSAGE_NOTIFY_END_OF_STREAM:
            m_eos = true;
            return S_OK;

        case MFT_MESSAGE_NOTIFY_END_STREAMING:
            m_outQueue.clear();
            CloseSessionLocked();
            m_needInputPending = false;
            m_draining = false;
            return S_OK;

        case MFT_MESSAGE_SET_D3D_MANAGER:
            return E_NOTIMPL;

        default:
            return S_OK;
        }
    }

    STDMETHODIMP ProcessInput(DWORD dwInputStreamID, IMFSample *pSample, DWORD) override
    {
        if (dwInputStreamID != 0) return MF_E_INVALIDSTREAMNUMBER;
        if (!pSample) return E_POINTER;

        CritLock lk(m_cs);
        if (!IsAsyncUnlockedLocked()) return MF_E_TRANSFORM_ASYNC_LOCKED;
        if (!m_inType || !m_outType) return MF_E_TRANSFORM_TYPE_NOT_SET;
        if (!m_outQueue.empty()) return MF_E_NOTACCEPTING;

        HRESULT hr = EnsureSessionLocked();
        if (FAILED(hr)) return hr;

        m_needInputPending = false;

        IMFMediaBuffer *buf = nullptr;
        hr = pSample->ConvertToContiguousBuffer(&buf);
        if (FAILED(hr)) return hr;

        BYTE *ptr = nullptr;
        DWORD curLen = 0;
        hr = buf->Lock(&ptr, nullptr, &curLen);
        if (FAILED(hr)) {
            buf->Release();
            return hr;
        }

        LONGLONG sampleTime = 0;
        bool hasTime = SUCCEEDED(pSample->GetSampleTime(&sampleTime));
        LONGLONG sampleDur = 0;
        if (FAILED(pSample->GetSampleDuration(&sampleDur)))
            sampleDur = static_cast<LONGLONG>((10000000ULL * m_fpsDen) / m_fpsNum);

        size_t before = m_outQueue.size();
        int rc = (m_codec == AvdCodec::Hevc)
            ? avd_hevc_session_decode(&m_hevcSess, ptr, curLen,
                                      m_isAvcc, m_nalLenSize, true,
                                      hasTime ? sampleTime : 0, sampleDur,
                                      &AuroraAvdDecMft::OnDecodedHevcFrameThunk, this)
            : (m_codec == AvdCodec::Vp9)
            ? avd_vp9_session_decode(&m_vp9Sess, ptr, curLen,
                                     hasTime ? sampleTime : 0, sampleDur,
                                     &AuroraAvdDecMft::OnDecodedVp9FrameThunk, this)
            : avd_h264_session_decode(&m_sess, ptr, curLen,
                                      m_isAvcc, m_nalLenSize, true,
                                      hasTime ? sampleTime : 0, sampleDur,
                                      &AuroraAvdDecMft::OnDecodedFrameThunk, this);
        buf->Unlock();
        buf->Release();

        if (rc != 0)
            return E_FAIL;

        /* Track dynamic display-dimension change if in-band SPS updated geometry. */
        if (!m_outQueue.empty()) {
            const QueuedFrame &qf = m_outQueue.back();
            if (m_outW != 0u && m_outH != 0u && (qf.w != m_outW || qf.h != m_outH)) {
                m_dispW = qf.w;
                m_dispH = qf.h;
                m_streamChangePending = true;
            }
        }

        size_t pushed = m_outQueue.size() - before;
        if (pushed > 0u) {
            for (size_t i = 0; i < pushed; ++i)
                QueueSimpleEventLocked(METransformHaveOutput);
        } else {
            m_needInputPending = true;
            QueueSimpleEventLocked(METransformNeedInput);
        }
        return S_OK;
    }

    STDMETHODIMP ProcessOutput(DWORD, DWORD cOutputBufferCount,
                               MFT_OUTPUT_DATA_BUFFER *pOutputSamples,
                               DWORD *pdwStatus) override
    {
        if (pdwStatus) *pdwStatus = 0;
        if (cOutputBufferCount < 1u || !pOutputSamples) return E_INVALIDARG;
        if (pOutputSamples[0].dwStreamID != 0u) return MF_E_INVALIDSTREAMNUMBER;

        CritLock lk(m_cs);
        if (!IsAsyncUnlockedLocked()) return MF_E_TRANSFORM_ASYNC_LOCKED;
        if (m_outQueue.empty()) return MF_E_TRANSFORM_NEED_MORE_INPUT;

        QueuedFrame &front = m_outQueue.front();
        bool needFmtChange = (m_outW != 0u && m_outH != 0u && (front.w != m_outW || front.h != m_outH)) ||
                             (front.bitDepth == 10u && !m_outIsP010 && !m_userChose8BitOn10Bit);
        if (needFmtChange) {
            m_dispW = front.w;
            m_dispH = front.h;
            m_is10Bit = (front.bitDepth == 10u);
            m_streamChangePending = true;
            pOutputSamples[0].dwStatus = MFT_OUTPUT_DATA_BUFFER_FORMAT_CHANGE;
            pOutputSamples[0].pEvents = nullptr;
            return MF_E_TRANSFORM_STREAM_CHANGE;
        }

        QueuedFrame frame = std::move(m_outQueue.front());
        m_outQueue.pop_front();

        DWORD outBytes = static_cast<DWORD>(static_cast<size_t>(frame.w) * frame.h * (m_outIsP010 ? 3u : 3u / 2u));
        if (m_outIsP010) outBytes = static_cast<DWORD>(static_cast<size_t>(frame.w) * frame.h * 3u);
        else outBytes = static_cast<DWORD>(static_cast<size_t>(frame.w) * frame.h * 3u / 2u);

        IMFSample *outSample = pOutputSamples[0].pSample;
        bool allocatedSample = false;
        if (!outSample) {
            HRESULT hr = MFCreateSample(&outSample);
            if (FAILED(hr)) return hr;
            IMFMediaBuffer *mb = nullptr;
            hr = MFCreateMemoryBuffer(outBytes, &mb);
            if (FAILED(hr)) {
                outSample->Release();
                return hr;
            }
            outSample->AddBuffer(mb);
            mb->Release();
            allocatedSample = true;
        }

        HRESULT hr = CopyFrameToSampleLocked(frame, outSample);
        if (FAILED(hr)) {
            if (allocatedSample) outSample->Release();
            return hr;
        }

        outSample->SetSampleTime(frame.pts);
        outSample->SetSampleDuration(frame.dur);
        if (frame.isIdr)
            outSample->SetUINT32(AURORA_MFSampleExtension_CleanPoint, TRUE);

        pOutputSamples[0].pSample = outSample;
        pOutputSamples[0].dwStatus = 0;
        pOutputSamples[0].pEvents = nullptr;

        if (m_draining && m_outQueue.empty()) {
            m_draining = false;
            QueueSimpleEventLocked(METransformDrainComplete);
        } else if (!m_draining && m_outQueue.empty() && !m_needInputPending) {
            m_needInputPending = true;
            QueueSimpleEventLocked(METransformNeedInput);
        }
        return S_OK;
    }

private:
    static int OnDecodedFrameThunk(const struct avd_h264_frame_out *f, void *user)
    {
        return static_cast<AuroraAvdDecMft *>(user)->OnDecodedPlane(
            f->y_ptr, f->uv_ptr, f->y_stride, 8u, f->disp_w, f->disp_h, f->pts, f->dur, f->is_idr);
    }

    static int OnDecodedHevcFrameThunk(const struct avd_hevc_frame_out *f, void *user)
    {
        return static_cast<AuroraAvdDecMft *>(user)->OnDecodedPlane(
            f->y_ptr, f->uv_ptr, f->y_stride, f->bit_depth ? f->bit_depth : 8u,
            f->disp_w, f->disp_h, f->pts, f->dur, f->is_idr);
    }

    static int OnDecodedVp9FrameThunk(const struct avd_vp9_frame_out *f, void *user)
    {
        return static_cast<AuroraAvdDecMft *>(user)->OnDecodedPlane(
            f->y_ptr, f->uv_ptr, f->y_stride, f->bit_depth ? f->bit_depth : 8u,
            f->disp_w, f->disp_h, f->pts, f->dur, f->is_keyframe);
    }

    int OnDecodedPlane(const uint8_t *y_ptr, const uint8_t *uv_ptr, uint32_t y_stride,
                       uint8_t bit_depth, uint32_t disp_w, uint32_t disp_h,
                       int64_t pts, int64_t dur, bool is_idr)
    {
        uint32_t bps = (bit_depth > 8u) ? 2u : 1u;
        size_t rowBytes = static_cast<size_t>(disp_w) * bps;
        QueuedFrame qf;
        qf.w = disp_w;
        qf.h = disp_h;
        qf.bitDepth = (bit_depth > 8u) ? 10u : 8u;
        qf.pts = pts;
        qf.dur = dur;
        qf.isIdr = is_idr;
        qf.data.resize(rowBytes * disp_h + rowBytes * (disp_h / 2u));

        uint8_t *dstY = qf.data.data();
        for (uint32_t y = 0; y < disp_h; ++y)
            memcpy(dstY + (size_t)y * rowBytes, y_ptr + (size_t)y * y_stride, rowBytes);
        uint8_t *dstUv = dstY + rowBytes * disp_h;
        for (uint32_t y = 0; y < disp_h / 2u; ++y)
            memcpy(dstUv + (size_t)y * rowBytes, uv_ptr + (size_t)y * y_stride, rowBytes);

        if (qf.bitDepth == 10u)
            m_is10Bit = true;
        m_outQueue.push_back(std::move(qf));
        return 0;
    }

    HRESULT CopyFrameToSampleLocked(const QueuedFrame &frame, IMFSample *sample)
    {
        IMFMediaBuffer *mb = nullptr;
        HRESULT hr = sample->GetBufferByIndex(0, &mb);
        if (FAILED(hr)) return hr;

        bool src10 = (frame.bitDepth == 10u);
        size_t srcRow = static_cast<size_t>(frame.w) * (src10 ? 2u : 1u);
        size_t dstRow = static_cast<size_t>(frame.w) * (m_outIsP010 ? 2u : 1u);

        std::vector<uint8_t> conv;
        const uint8_t *srcData = frame.data.data();
        if (src10 && !m_outIsP010) {
            conv.resize(static_cast<size_t>(frame.w) * frame.h * 3u / 2u);
            ConvertP010ToNv12(frame.data.data(), frame.w, frame.h, conv.data());
            srcData = conv.data();
            srcRow = frame.w;
        } else if (!src10 && m_outIsP010) {
            conv.resize(static_cast<size_t>(frame.w) * frame.h * 3u);
            uint16_t *d = reinterpret_cast<uint16_t *>(conv.data());
            size_t total = static_cast<size_t>(frame.w) * frame.h * 3u / 2u;
            for (size_t i = 0; i < total; ++i)
                d[i] = static_cast<uint16_t>(frame.data[i]) << 8;
            srcData = conv.data();
            srcRow = static_cast<size_t>(frame.w) * 2u;
        }

        IMF2DBuffer *b2d = nullptr;
        if (!m_outIsIyuv && SUCCEEDED(mb->QueryInterface(IID_IMF2DBuffer, reinterpret_cast<void **>(&b2d)))) {
            BYTE *scan0 = nullptr;
            LONG pitch = 0;
            hr = b2d->Lock2D(&scan0, &pitch);
            if (SUCCEEDED(hr)) {
                uint8_t *py = scan0;
                uint8_t *puv = scan0 + (ptrdiff_t)pitch * frame.h;
                size_t copyBytes = (srcRow < dstRow) ? srcRow : dstRow;
                for (uint32_t y = 0; y < frame.h; ++y)
                    memcpy(py + (ptrdiff_t)y * pitch, srcData + (size_t)y * srcRow, copyBytes);
                const uint8_t *suv = srcData + srcRow * frame.h;
                for (uint32_t y = 0; y < frame.h / 2u; ++y)
                    memcpy(puv + (ptrdiff_t)y * pitch, suv + (size_t)y * srcRow, copyBytes);
                b2d->Unlock2D();
                mb->SetCurrentLength(static_cast<DWORD>(abs(pitch) * (frame.h + frame.h / 2u)));
            }
            b2d->Release();
            mb->Release();
            return hr;
        }

        BYTE *dst = nullptr;
        DWORD maxLen = 0;
        hr = mb->Lock(&dst, &maxLen, nullptr);
        if (FAILED(hr)) {
            mb->Release();
            return hr;
        }
        DWORD need = static_cast<DWORD>(dstRow * frame.h + dstRow * (frame.h / 2u));
        if (maxLen < need) {
            mb->Unlock();
            mb->Release();
            return MF_E_BUFFERTOOSMALL;
        }
        if (!m_outIsIyuv) {
            memcpy(dst, srcData, need);
        } else {
            uint8_t *dstY = dst;
            uint8_t *dstU = dstY + (size_t)frame.w * frame.h;
            uint8_t *dstV = dstU + (size_t)(frame.w / 2u) * (frame.h / 2u);
            ConvertNv12ToIyuv(srcData, frame.w, frame.h,
                              dstY, static_cast<LONG>(frame.w),
                              dstU, static_cast<LONG>(frame.w / 2u),
                              dstV, static_cast<LONG>(frame.w / 2u));
        }
        mb->Unlock();
        mb->SetCurrentLength(need);
        mb->Release();
        return S_OK;
    }

    void ApplySpsMetadataLocked(const struct avd_h264_sps *sps)
    {
        m_dispW = sps->disp_w;
        m_dispH = sps->disp_h;
        if (sps->vui_aspect_ratio_present && sps->sar_width > 0u && sps->sar_height > 0u) {
            m_sarNum = sps->sar_width;
            m_sarDen = sps->sar_height;
        }
        if (sps->vui_video_signal_present) {
            m_hasVideoSignal = true;
            m_fullRange = sps->vui_full_range;
        }
        if (sps->vui_colour_desc_present) {
            m_hasColorDesc = true;
            m_primaries = sps->vui_colour_primaries;
            m_transfer = sps->vui_transfer_chars;
            m_matrix = sps->vui_matrix_coeffs;
        }
    }

    void ApplyHevcSpsMetadataLocked(const struct avd_hevc_sps *sps)
    {
        m_dispW = sps->disp_w;
        m_dispH = sps->disp_h;
        m_is10Bit = (sps->bit_depth_luma_minus8 > 0u);
        if (sps->vui_aspect_ratio_present && sps->sar_width > 0u && sps->sar_height > 0u) {
            m_sarNum = sps->sar_width;
            m_sarDen = sps->sar_height;
        }
        if (sps->vui_video_signal_present) {
            m_hasVideoSignal = true;
            m_fullRange = sps->vui_full_range;
        }
        if (sps->vui_colour_desc_present) {
            m_hasColorDesc = true;
            m_primaries = sps->vui_colour_primaries;
            m_transfer = sps->vui_transfer_chars;
            m_matrix = sps->vui_matrix_coeffs;
        }
    }

    HRESULT EnsureSessionLocked()
    {
        if (m_sessionOpen)
            return S_OK;

        if (m_codec == AvdCodec::Vp9) {
            if (avd_vp9_session_open(&m_vp9Sess, true) != AVD_VP9_OK)
                return E_FAIL;
            m_sessionOpen = true;
            return S_OK;
        }

        if (m_codec == AvdCodec::Hevc) {
            if (avd_hevc_session_open(&m_hevcSess, true, false) != AVD_HEVC_OK)
                return E_FAIL;
            m_sessionOpen = true;
            if (!m_seqExtradata.empty()) {
                if (IsHvccRecord(m_seqExtradata.data(), static_cast<UINT32>(m_seqExtradata.size()), m_isAvcc)) {
                    uint8_t nls = 4u;
                    int rc = avd_hevc_parse_hvcc_extradata(
                        m_seqExtradata.data(), static_cast<UINT32>(m_seqExtradata.size()),
                        &nls, m_hevcSess.dpb.sps, m_hevcSess.dpb.pps);
                    if (rc != AVD_HEVC_OK) {
                        CloseSessionLocked();
                        return E_FAIL;
                    }
                    m_isAvcc = true;
                    m_nalLenSize = nls;
                } else {
                    (void)avd_hevc_session_decode(&m_hevcSess, m_seqExtradata.data(),
                                                  static_cast<UINT32>(m_seqExtradata.size()),
                                                  false, 0u, false, 0, 0, nullptr, nullptr);
                }
            }
            return S_OK;
        }

        if (avd_h264_session_open(&m_sess, true, false) != AVD_H264_OK)
            return E_FAIL;
        m_sessionOpen = true;

        /* Pre-load SPS/PPS from input media type sequence header blob. */
        if (!m_seqExtradata.empty()) {
            if (IsAvccRecord(m_seqExtradata.data(), static_cast<UINT32>(m_seqExtradata.size()), m_isAvcc)) {
                uint8_t nls = 4u;
                int rc = avd_h264_parse_avcc_extradata(
                    m_seqExtradata.data(), static_cast<UINT32>(m_seqExtradata.size()),
                    &nls, m_sess.dpb.sps, m_sess.dpb.pps);
                if (rc != AVD_H264_OK) {
                    CloseSessionLocked();
                    return E_FAIL;
                }
                m_isAvcc = true;
                m_nalLenSize = nls;
            } else {
                (void)avd_h264_session_decode(&m_sess, m_seqExtradata.data(),
                                              static_cast<UINT32>(m_seqExtradata.size()),
                                              false, 0u, false, 0, 0, nullptr, nullptr);
            }
        }
        return S_OK;
    }

    void CloseSessionLocked()
    {
        if (m_sessionOpen) {
            if (m_codec == AvdCodec::Hevc) avd_hevc_session_close(&m_hevcSess);
            else if (m_codec == AvdCodec::Vp9) avd_vp9_session_close(&m_vp9Sess);
            else avd_h264_session_close(&m_sess);
            m_sessionOpen = false;
        }
    }

    bool IsAsyncUnlockedLocked() const
    {
        if (!m_attrs) return false;
        UINT32 unlocked = 0;
        return SUCCEEDED(m_attrs->GetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, &unlocked)) && unlocked != 0u;
    }

    void QueueSimpleEventLocked(MediaEventType met)
    {
        if (m_eventQueue)
            m_eventQueue->QueueEventParamVar(met, GUID_NULL, S_OK, nullptr);
    }

    AvdCodec                m_codec = AvdCodec::H264;
    std::atomic<long>       m_ref;
    CRITICAL_SECTION        m_cs{};
    IMFAttributes          *m_attrs = nullptr;
    IMFMediaEventQueue     *m_eventQueue = nullptr;
    IMFMediaType           *m_inType = nullptr;
    IMFMediaType           *m_outType = nullptr;

    struct avd_h264_session m_sess{};
    struct avd_hevc_session m_hevcSess{};
    struct avd_vp9_session  m_vp9Sess{};
    bool                    m_sessionOpen = false;
    bool                    m_isAvcc = false;
    uint8_t                 m_nalLenSize = 4u;
    std::vector<uint8_t>    m_seqExtradata;

    uint32_t m_dispW = 0, m_dispH = 0;
    uint32_t m_outW = 0, m_outH = 0;
    bool     m_outIsIyuv = false;
    bool     m_outIsP010 = false;
    bool     m_is10Bit = false;
    bool     m_userChose8BitOn10Bit = false;
    uint32_t m_fpsNum = 30u, m_fpsDen = 1u;
    uint32_t m_sarNum = 1u, m_sarDen = 1u;

    bool     m_hasVideoSignal = false, m_fullRange = false;
    bool     m_hasColorDesc = false;
    uint8_t  m_primaries = 0, m_transfer = 0, m_matrix = 0;

    bool     m_needInputPending = false;
    bool     m_draining = false;
    bool     m_eos = false;
    bool     m_streamChangePending = false;

    std::deque<QueuedFrame> m_outQueue;
};

class AuroraAvdClassFactory final : public IClassFactory {
public:
    explicit AuroraAvdClassFactory(AvdCodec codec) : m_codec(codec), m_ref(1)
    {
        g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
    }
    ~AuroraAvdClassFactory()
    {
        g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
    }

    STDMETHODIMP QueryInterface(REFIID riid, void **ppv) override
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

    STDMETHODIMP_(ULONG) AddRef() override
    {
        return static_cast<ULONG>(m_ref.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    STDMETHODIMP_(ULONG) Release() override
    {
        long n = m_ref.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (n == 0) delete this;
        return static_cast<ULONG>(n);
    }

    STDMETHODIMP CreateInstance(IUnknown *pUnkOuter, REFIID riid, void **ppv) override
    {
        if (pUnkOuter) return CLASS_E_NOAGGREGATION;
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        AuroraAvdDecMft *mft = new (std::nothrow) AuroraAvdDecMft(m_codec);
        if (!mft) return E_OUTOFMEMORY;
        HRESULT hr = mft->Init();
        if (SUCCEEDED(hr))
            hr = mft->QueryInterface(riid, ppv);
        mft->Release();
        return hr;
    }

    STDMETHODIMP LockServer(BOOL fLock) override
    {
        if (fLock) g_dllRefCount.fetch_add(1, std::memory_order_relaxed);
        else g_dllRefCount.fetch_sub(1, std::memory_order_relaxed);
        return S_OK;
    }

private:
    AvdCodec m_codec = AvdCodec::H264;
    std::atomic<long> m_ref;
};

static HRESULT RegisterComClsid(REFCLSID clsid, const wchar_t *name, const wchar_t *dllPath)
{
    wchar_t clsidStr[64]{};
    if (StringFromGUID2(clsid, clsidStr, 64) == 0)
        return E_FAIL;

    wchar_t keyPath[256]{};
    wsprintfW(keyPath, L"SOFTWARE\\Classes\\CLSID\\%s", clsidStr);

    HKEY hKey = nullptr;
    LONG rc = RegCreateKeyExW(HKEY_LOCAL_MACHINE, keyPath, 0, nullptr,
                              REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hKey, nullptr);
    if (rc != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(rc);
    RegSetValueExW(hKey, nullptr, 0, REG_SZ,
                   reinterpret_cast<const BYTE *>(name),
                   static_cast<DWORD>((wcslen(name) + 1) * sizeof(wchar_t)));

    HKEY hInproc = nullptr;
    rc = RegCreateKeyExW(hKey, L"InprocServer32", 0, nullptr,
                         REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hInproc, nullptr);
    RegCloseKey(hKey);
    if (rc != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(rc);

    RegSetValueExW(hInproc, nullptr, 0, REG_SZ,
                   reinterpret_cast<const BYTE *>(dllPath),
                   static_cast<DWORD>((wcslen(dllPath) + 1) * sizeof(wchar_t)));
    const wchar_t *model = L"Both";
    RegSetValueExW(hInproc, L"ThreadingModel", 0, REG_SZ,
                   reinterpret_cast<const BYTE *>(model),
                   static_cast<DWORD>((wcslen(model) + 1) * sizeof(wchar_t)));
    RegCloseKey(hInproc);
    return S_OK;
}

static void UnregisterComClsid(REFCLSID clsid)
{
    wchar_t clsidStr[64]{};
    if (StringFromGUID2(clsid, clsidStr, 64) == 0)
        return;
    wchar_t keyPath[256]{};
    wsprintfW(keyPath, L"SOFTWARE\\Classes\\CLSID\\%s", clsidStr);
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, keyPath);
}

extern "C" BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_hModule = hInst;
        DisableThreadLibraryCalls(hInst);
    }
    return TRUE;
}

extern "C" HRESULT WINAPI DllCanUnloadNow()
{
    return (g_dllRefCount.load(std::memory_order_acquire) == 0) ? S_OK : S_FALSE;
}

extern "C" HRESULT WINAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID *ppv)
{
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    AvdCodec codec = AvdCodec::H264;
    if (IsEqualCLSID(rclsid, CLSID_AuroraAvdH264Decoder))
        codec = AvdCodec::H264;
    else if (IsEqualCLSID(rclsid, CLSID_AuroraAvdHevcDecoder))
        codec = AvdCodec::Hevc;
    else if (IsEqualCLSID(rclsid, CLSID_AuroraAvdVp9Decoder))
        codec = AvdCodec::Vp9;
    else
        return CLASS_E_CLASSNOTAVAILABLE;

    AuroraAvdClassFactory *f = new (std::nothrow) AuroraAvdClassFactory(codec);
    if (!f) return E_OUTOFMEMORY;
    HRESULT hr = f->QueryInterface(riid, ppv);
    f->Release();
    return hr;
}

extern "C" HRESULT WINAPI DllRegisterServer()
{
    wchar_t dllPath[MAX_PATH]{};
    if (GetModuleFileNameW(g_hModule, dllPath, MAX_PATH) == 0)
        return HRESULT_FROM_WIN32(GetLastError());

    HKEY hPolicy = nullptr;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE,
                        L"SOFTWARE\\Microsoft\\Windows Media Foundation\\HardwareMFT",
                        0, nullptr, REG_OPTION_NON_VOLATILE, KEY_WRITE, nullptr, &hPolicy, nullptr) == ERROR_SUCCESS) {
        DWORD one = 1;
        RegSetValueExW(hPolicy, L"EnableDecoders", 0, REG_DWORD,
                       reinterpret_cast<const BYTE *>(&one), sizeof(one));
        RegCloseKey(hPolicy);
    }

    MFT_REGISTER_TYPE_INFO outTypes8[2] = {
        { MFMediaType_Video, MFVideoFormat_NV12 },
        { MFMediaType_Video, MFVideoFormat_IYUV },
    };
    MFT_REGISTER_TYPE_INFO outTypes10[3] = {
        { MFMediaType_Video, MFVideoFormat_NV12 },
        { MFMediaType_Video, AURORA_MEDIASUBTYPE_P010 },
        { MFMediaType_Video, MFVideoFormat_IYUV },
    };

    const wchar_t *h264Name = L"Apple Silicon Hardware H.264 Decoder";
    HRESULT hr = RegisterComClsid(CLSID_AuroraAvdH264Decoder, h264Name, dllPath);
    if (FAILED(hr))
        return hr;

    MFT_REGISTER_TYPE_INFO h264In[2] = {
        { MFMediaType_Video, MFVideoFormat_H264 },
        { MFMediaType_Video, AURORA_MEDIASUBTYPE_AVC1 },
    };
    IMFAttributes *attrs = nullptr;
    if (SUCCEEDED(MFCreateAttributes(&attrs, 4))) {
        attrs->SetString(MFT_ENUM_HARDWARE_URL_Attribute, L"AppleAvdH264");
        attrs->SetUINT32(MF_TRANSFORM_ASYNC, TRUE);
    }
    hr = MFTRegister(CLSID_AuroraAvdH264Decoder, MFT_CATEGORY_VIDEO_DECODER,
                     const_cast<LPWSTR>(h264Name), MFT_ENUM_FLAG_HARDWARE,
                     2, h264In, 2, outTypes8, attrs);
    if (attrs) attrs->Release();
    if (FAILED(hr))
        return hr;

    const wchar_t *hevcName = L"Apple Silicon Hardware HEVC Decoder";
    hr = RegisterComClsid(CLSID_AuroraAvdHevcDecoder, hevcName, dllPath);
    if (FAILED(hr))
        return hr;

    MFT_REGISTER_TYPE_INFO hevcIn[4] = {
        { MFMediaType_Video, AURORA_MEDIASUBTYPE_HEVC },
        { MFMediaType_Video, AURORA_MEDIASUBTYPE_HEVS },
        { MFMediaType_Video, AURORA_MEDIASUBTYPE_HVC1 },
        { MFMediaType_Video, AURORA_MEDIASUBTYPE_HEV1 },
    };
    attrs = nullptr;
    if (SUCCEEDED(MFCreateAttributes(&attrs, 4))) {
        attrs->SetString(MFT_ENUM_HARDWARE_URL_Attribute, L"AppleAvdHevc");
        attrs->SetUINT32(MF_TRANSFORM_ASYNC, TRUE);
    }
    hr = MFTRegister(CLSID_AuroraAvdHevcDecoder, MFT_CATEGORY_VIDEO_DECODER,
                     const_cast<LPWSTR>(hevcName), MFT_ENUM_FLAG_HARDWARE,
                     4, hevcIn, 3, outTypes10, attrs);
    if (attrs) attrs->Release();
    if (FAILED(hr))
        return hr;

    const wchar_t *vp9Name = L"Apple Silicon Hardware VP9 Decoder";
    hr = RegisterComClsid(CLSID_AuroraAvdVp9Decoder, vp9Name, dllPath);
    if (FAILED(hr))
        return hr;

    MFT_REGISTER_TYPE_INFO vp9In[1] = {
        { MFMediaType_Video, MFVideoFormat_VP90 },
    };
    attrs = nullptr;
    if (SUCCEEDED(MFCreateAttributes(&attrs, 4))) {
        attrs->SetString(MFT_ENUM_HARDWARE_URL_Attribute, L"AppleAvdVp9");
        attrs->SetUINT32(MF_TRANSFORM_ASYNC, TRUE);
    }
    hr = MFTRegister(CLSID_AuroraAvdVp9Decoder, MFT_CATEGORY_VIDEO_DECODER,
                     const_cast<LPWSTR>(vp9Name), MFT_ENUM_FLAG_HARDWARE,
                     1, vp9In, 3, outTypes10, attrs);
    if (attrs) attrs->Release();
    return hr;
}

extern "C" HRESULT WINAPI DllUnregisterServer()
{
    MFTUnregister(CLSID_AuroraAvdVp9Decoder);
    UnregisterComClsid(CLSID_AuroraAvdVp9Decoder);
    MFTUnregister(CLSID_AuroraAvdHevcDecoder);
    UnregisterComClsid(CLSID_AuroraAvdHevcDecoder);
    MFTUnregister(CLSID_AuroraAvdH264Decoder);
    UnregisterComClsid(CLSID_AuroraAvdH264Decoder);
    return S_OK;
}
