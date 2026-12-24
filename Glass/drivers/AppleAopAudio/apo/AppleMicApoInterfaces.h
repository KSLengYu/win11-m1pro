/* SPDX-License-Identifier: MIT */
#ifndef NTASI_APPLE_MIC_APO_INTERFACES_H
#define NTASI_APPLE_MIC_APO_INTERFACES_H

/*
 * Exact Windows SDK 10.0.26100.0 COM interface declarations, GUIDs, and shared
 * control/telemetry layout for AppleAopMicApo.dll (ARM64 Capture MFX APO).
 *
 * Self-contained so it compiles cleanly under both clang-cl/MSVC and
 * llvm-mingw aarch64-w64-mingw32-g++ without needing AudioBaseProcessingObject.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <unknwn.h>
#include <objbase.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <stdint.h>

/* {7A3E9B12-4F8C-4D6A-9E21-8B5C3A10D4F2} */
static const CLSID CLSID_AppleAopMicApo = {
    0x7a3e9b12, 0x4f8c, 0x4d6a,
    { 0x9e, 0x21, 0x8b, 0x5c, 0x3a, 0x10, 0xd4, 0xf2 }
};
#define APPLE_MIC_APO_CLSID_STR L"{7A3E9B12-4F8C-4D6A-9E21-8B5C3A10D4F2}"
#define APPLE_MIC_APO_REG_KEY   L"SOFTWARE\\AuroraSilicon\\AppleAopMicApo"
#define APPLE_MIC_APO_SHM_NAME  L"Global\\AppleAopMicApoShm"
#define APPLE_MIC_APO_SHM_LOCAL L"Local\\AppleAopMicApoShm"
#define APPLE_MIC_APO_SHM_MAGIC 0x414D4943u /* "AMIC" */
#define APPLE_MIC_APO_SHM_VER   1u

/* {4E997F73-B71F-4798-873B-ED7DFCF15B4D} */
static const IID NTASI_IID_IAudioMediaType = {
    0x4e997f73, 0xb71f, 0x4798,
    { 0x87, 0x3b, 0xed, 0x7d, 0xfc, 0xf1, 0x5b, 0x4d }
};
/* {FD7F2B29-24D0-4B5C-B177-592C39F9CA10} */
static const IID NTASI_IID_IAudioProcessingObject = {
    0xfd7f2b29, 0x24d0, 0x4b5c,
    { 0xb1, 0x77, 0x59, 0x2c, 0x39, 0xf9, 0xca, 0x10 }
};
/* {9E1D6A6D-DDBC-4E95-A4C7-AD64BA37846C} */
static const IID NTASI_IID_IAudioProcessingObjectRT = {
    0x9e1d6a6d, 0xddbc, 0x4e95,
    { 0xa4, 0xc7, 0xad, 0x64, 0xba, 0x37, 0x84, 0x6c }
};
/* {0E5ED805-ABA6-49C3-8F9A-2B8C889C4FA8} */
static const IID NTASI_IID_IAudioProcessingObjectConfiguration = {
    0x0e5ed805, 0xaba6, 0x49c3,
    { 0x8f, 0x9a, 0x2b, 0x8c, 0x88, 0x9c, 0x4f, 0xa8 }
};
/* {2B10E621-22AA-4E95-A93D-0E0D25E66C09} -> verify SDK IID: IAudioSystemEffects = {5FA00F27-ADD6-499A-8A9D-6B98521FA75B} */
static const IID NTASI_IID_IAudioSystemEffects = {
    0x5fa00f27, 0xadd6, 0x499a,
    { 0x8a, 0x9d, 0x6b, 0x98, 0x52, 0x1f, 0xa7, 0x5b }
};
/* {BAFE99D2-7436-44CE-9E0E-4D89AFBFFF56} */
static const IID NTASI_IID_IAudioSystemEffects2 = {
    0xbafe99d2, 0x7436, 0x44ce,
    { 0x9e, 0x0e, 0x4d, 0x89, 0xaf, 0xbf, 0xff, 0x56 }
};
/* {C58B31CD-FC6A-4255-BC1F-AD29BB0A4A17} */
static const IID NTASI_IID_IAudioSystemEffects3 = {
    0xc58b31cd, 0xfc6a, 0x4255,
    { 0xbc, 0x1f, 0xad, 0x29, 0xbb, 0x0a, 0x4a, 0x17 }
};

/* Windows ksmedia.h effect type GUIDs */
static const GUID NTASI_AUDIO_EFFECT_TYPE_NOISE_SUPPRESSION = {
    0x6f64adbf, 0x8211, 0x11e2,
    { 0x8c, 0x70, 0x2c, 0x27, 0xd7, 0xf0, 0x01, 0xfa }
};
static const GUID NTASI_AUDIO_EFFECT_TYPE_BEAMFORMING = {
    0x6f64adc1, 0x8211, 0x11e2,
    { 0x8c, 0x70, 0x2c, 0x27, 0xd7, 0xf0, 0x01, 0xfa }
};
/* KSDATAFORMAT_SUBTYPE_IEEE_FLOAT */
static const GUID NTASI_SUBTYPE_IEEE_FLOAT = {
    0x00000003, 0x0000, 0x0010,
    { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 }
};

/* APO error codes (verified verbatim from Windows SDK audioenginebaseapo.h) */
#define NTASI_APOERR_ALREADY_INITIALIZED     ((HRESULT)0x887D0001L)
#define NTASI_APOERR_NOT_INITIALIZED         ((HRESULT)0x887D0002L)
#define NTASI_APOERR_FORMAT_NOT_SUPPORTED    ((HRESULT)0x887D0003L)
#define NTASI_APOERR_INVALID_APO_CLSID       ((HRESULT)0x887D0004L)
#define NTASI_APOERR_NUM_CONNECTIONS_INVALID ((HRESULT)0x887D0007L)
#define NTASI_APOERR_INVALID_CONNECTION_FMT  ((HRESULT)0x887D0009L)
#define NTASI_APOERR_APO_LOCKED              ((HRESULT)0x887D000AL)
#define NTASI_APO_CONN_DESC_SIG              ((UINT32)'ACDS')
#define NTASI_APO_CONN_PROP_SIG              ((UINT32)'ACPS')

typedef LONGLONG NTASI_HNSTIME;

enum NTASI_APO_BUFFER_FLAGS {
    NTASI_BUFFER_INVALID = 0,
    NTASI_BUFFER_VALID   = 1,
    NTASI_BUFFER_SILENT  = 2,
};

enum NTASI_APO_FLAG {
    NTASI_APO_FLAG_NONE                         = 0,
    NTASI_APO_FLAG_INPLACE                      = 0x1,
    NTASI_APO_FLAG_SAMPLESPERFRAME_MUST_MATCH   = 0x2,
    NTASI_APO_FLAG_FRAMESPERSECOND_MUST_MATCH   = 0x4,
    NTASI_APO_FLAG_BITSPERSAMPLE_MUST_MATCH     = 0x8,
    NTASI_APO_FLAG_MIXER                        = 0x10,
};

typedef struct _NTASI_UNCOMPRESSEDAUDIOFORMAT {
    GUID  guidFormatType;
    DWORD dwSamplesPerFrame;
    DWORD dwBytesPerSampleContainer;
    DWORD dwValidBitsPerSample;
    FLOAT fFramesPerSecond;
    DWORD dwChannelMask;
} NTASI_UNCOMPRESSEDAUDIOFORMAT;

typedef struct _NTASI_APO_CONNECTION_PROPERTY {
    UINT_PTR              pBuffer;
    UINT32                u32ValidFrameCount;
    NTASI_APO_BUFFER_FLAGS u32BufferFlags;
    UINT32                u32Signature;
} NTASI_APO_CONNECTION_PROPERTY;

typedef struct _NTASI_APO_CONNECTION_DESCRIPTOR {
    UINT32    Type;
    UINT_PTR  pBuffer;
    UINT32    u32MaxFrameCount;
    IUnknown *pFormat; /* IAudioMediaType* */
    UINT32    u32Signature;
} NTASI_APO_CONNECTION_DESCRIPTOR;

typedef struct _NTASI_APO_REG_PROPERTIES {
    CLSID  clsid;
    UINT32 Flags;
    WCHAR  szFriendlyName[256];
    WCHAR  szCopyrightInfo[256];
    UINT32 u32MajorVersion;
    UINT32 u32MinorVersion;
    UINT32 u32MinInputConnections;
    UINT32 u32MaxInputConnections;
    UINT32 u32MinOutputConnections;
    UINT32 u32MaxOutputConnections;
    UINT32 u32MaxInstances;
    UINT32 u32NumAPOInterfaces;
    IID    iidAPOInterfaceList[1];
} NTASI_APO_REG_PROPERTIES;

typedef struct _NTASI_APOInitBaseStruct {
    UINT32 cbSize;
    CLSID  clsid;
} NTASI_APOInitBaseStruct;

enum NTASI_AUDIO_SYSTEMEFFECT_STATE {
    NTASI_AUDIO_SYSTEMEFFECT_STATE_OFF = 0,
    NTASI_AUDIO_SYSTEMEFFECT_STATE_ON  = 1,
};

typedef struct _NTASI_AUDIO_SYSTEMEFFECT {
    GUID                           id;
    BOOL                           canSetState;
    NTASI_AUDIO_SYSTEMEFFECT_STATE state;
} NTASI_AUDIO_SYSTEMEFFECT;

/* COM interfaces matching Windows SDK vtable layouts verbatim */
struct NtasiIAudioMediaType : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE IsCompressedFormat(BOOL *pfCompressed) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsEqual(NtasiIAudioMediaType *pIAudioType, DWORD *pdwFlags) = 0;
    virtual const WAVEFORMATEX *STDMETHODCALLTYPE GetAudioFormat(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetUncompressedAudioFormat(NTASI_UNCOMPRESSEDAUDIOFORMAT *pFmt) = 0;
};

struct NtasiIAudioProcessingObject : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Reset(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetLatency(NTASI_HNSTIME *pTime) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRegistrationProperties(NTASI_APO_REG_PROPERTIES **ppRegProps) = 0;
    virtual HRESULT STDMETHODCALLTYPE Initialize(UINT32 cbDataSize, BYTE *pbyData) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsInputFormatSupported(
        NtasiIAudioMediaType *pOppositeFormat,
        NtasiIAudioMediaType *pRequestedInputFormat,
        NtasiIAudioMediaType **ppSupportedInputFormat) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsOutputFormatSupported(
        NtasiIAudioMediaType *pOppositeFormat,
        NtasiIAudioMediaType *pRequestedOutputFormat,
        NtasiIAudioMediaType **ppSupportedOutputFormat) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetInputChannelCount(UINT32 *pu32ChannelCount) = 0;
};

struct NtasiIAudioProcessingObjectRT : public IUnknown {
    virtual void STDMETHODCALLTYPE APOProcess(
        UINT32 u32NumInputConnections,
        NTASI_APO_CONNECTION_PROPERTY **ppInputConnections,
        UINT32 u32NumOutputConnections,
        NTASI_APO_CONNECTION_PROPERTY **ppOutputConnections) = 0;
    virtual UINT32 STDMETHODCALLTYPE CalcInputFrames(UINT32 u32OutputFrameCount) = 0;
    virtual UINT32 STDMETHODCALLTYPE CalcOutputFrames(UINT32 u32InputFrameCount) = 0;
};

struct NtasiIAudioProcessingObjectConfiguration : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE LockForProcess(
        UINT32 u32NumInputConnections,
        NTASI_APO_CONNECTION_DESCRIPTOR **ppInputConnections,
        UINT32 u32NumOutputConnections,
        NTASI_APO_CONNECTION_DESCRIPTOR **ppOutputConnections) = 0;
    virtual HRESULT STDMETHODCALLTYPE UnlockForProcess(void) = 0;
};

struct NtasiIAudioSystemEffects : public IUnknown {
};

struct NtasiIAudioSystemEffects2 : public NtasiIAudioSystemEffects {
    virtual HRESULT STDMETHODCALLTYPE GetEffectsList(
        LPGUID *ppEffectsIds,
        UINT *pcEffects,
        HANDLE Event) = 0;
};

struct NtasiIAudioSystemEffects3 : public NtasiIAudioSystemEffects2 {
    virtual HRESULT STDMETHODCALLTYPE GetControllableSystemEffectsList(
        NTASI_AUDIO_SYSTEMEFFECT **effects,
        UINT *numEffects,
        HANDLE event) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetAudioSystemEffectState(
        GUID effectId,
        NTASI_AUDIO_SYSTEMEFFECT_STATE state) = 0;
};

/* Lock-free shared control & telemetry block between audiodg.exe and mic-dsp-ctl.exe */
typedef struct _APPLE_MIC_APO_SHM {
    uint32_t      Magic;
    uint32_t      Version;
    volatile LONG ControlSeq;

    /* Desired config (written by CLI or loaded from registry on init) */
    uint32_t Mode;
    uint32_t BeamformingEnabled;
    uint32_t NoiseSuppressionEnabled;
    uint32_t AgcEnabled;
    uint32_t HpfEnabled;
    float    NoiseFloorDbOverride;

    /* Live telemetry (updated by APOProcess in audiodg.exe) */
    volatile LONG ActiveInstances;
    uint32_t InputChannels;
    uint32_t OutputChannels;
    uint32_t SampleRate;
    uint32_t ActiveMode;
    uint64_t FramesProcessed;
    float    InputRmsDb[3];
    float    OutputRmsDb;
    float    NoiseFloorDb;
    float    AvgGainReductionDb;
    float    SpatialCoherence;
    float    AgcGainDb;
    uint32_t VoiceActive;
    uint32_t LastProcessTickMs;
} APPLE_MIC_APO_SHM;

#endif /* NTASI_APPLE_MIC_APO_INTERFACES_H */
