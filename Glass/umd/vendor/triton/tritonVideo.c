/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 *
 * D3D11.1 / WDDM 2.0 VideoProcessor bridge over DXVK's Vulkan
 * ID3D11VideoDevice / ID3D11VideoContext implementation (d3d11_video.cpp).
 *
 * VideoDecoder remains truthfully unsupported (zero profiles / E_NOTIMPL).
 * VideoProcessor supports GPU YUV->RGB conversion and scaling for DirectComposition
 * video overlays (Edge/Chrome fullscreen playback, Media Foundation, etc.).
 */

#include "tritonVideo.h"
#include "triton_log.h"
#include "tritonFirstDraw.h"

#include <stdlib.h>
#include <string.h>

#define TRITON_VP_MAX_STREAMS 16u
#define TRITON_VP_ENUM_MAGIC  0x5650454du /* 'VPEM' */
#define TRITON_VP_PROC_MAGIC  0x56505243u /* 'VPRC' */
#define TRITON_VP_IV_MAGIC    0x56504956u /* 'VPIV' */
#define TRITON_VP_OV_MAGIC    0x56504f56u /* 'VPOV' */

typedef struct TRITON_VIDEO_PROCESSOR_ENUM {
    UINT32                          magic;
    ID3D11VideoProcessorEnumerator *pHostEnum;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc;
} TRITON_VIDEO_PROCESSOR_ENUM;

typedef struct TRITON_VIDEO_PROCESSOR {
    UINT32                          magic;
    ID3D11VideoProcessor           *pHostProc;
    ID3D11VideoProcessorEnumerator *pHostEnum;
} TRITON_VIDEO_PROCESSOR;

typedef struct TRITON_VIDEO_PROCESSOR_INPUT_VIEW {
    UINT32                          magic;
    PTRITON_RESOURCE                pResource;
    ID3D11VideoProcessorEnumerator *pHostEnum;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC desc;
    ID3D11Resource                 *pBoundHostRes;
    ID3D11VideoProcessorInputView  *pHostView;
} TRITON_VIDEO_PROCESSOR_INPUT_VIEW;

typedef struct TRITON_VIDEO_PROCESSOR_OUTPUT_VIEW {
    UINT32                          magic;
    PTRITON_RESOURCE                pResource;
    ID3D11VideoProcessorEnumerator *pHostEnum;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC desc;
    ID3D11Resource                 *pBoundHostRes;
    ID3D11VideoProcessorOutputView *pHostView;
} TRITON_VIDEO_PROCESSOR_OUTPUT_VIEW;

/* ---------------- VideoDecoder stubs (truthfully unsupported) -------------- */

static void APIENTRY tritonVideoGetDecoderProfileCount(
    D3D10DDI_HDEVICE hDevice, UINT *count)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    if (count)
        *count = 0;
}

static void APIENTRY tritonVideoGetDecoderProfile(
    D3D10DDI_HDEVICE hDevice, UINT index, GUID *profile)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)index;
    if (profile)
        memset(profile, 0, sizeof(*profile));
}

static void APIENTRY tritonVideoCheckDecoderFormat(
    D3D10DDI_HDEVICE hDevice, const GUID *profile, DXGI_FORMAT format,
    BOOL *supported)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)profile;
    (void)format;
    if (supported)
        *supported = FALSE;
}

static void APIENTRY tritonVideoGetDecoderConfigCount(
    D3D10DDI_HDEVICE hDevice,
    const D3D11_1DDI_VIDEO_DECODER_DESC *desc, UINT *count)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)desc;
    if (count)
        *count = 0;
}

static void APIENTRY tritonVideoGetDecoderConfig(
    D3D10DDI_HDEVICE hDevice,
    const D3D11_1DDI_VIDEO_DECODER_DESC *desc, UINT index,
    D3D11_1DDI_VIDEO_DECODER_CONFIG *config)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)desc;
    (void)index;
    if (config)
        memset(config, 0, sizeof(*config));
}

static void APIENTRY tritonVideoGetDecoderBufferTypeCount(
    D3D10DDI_HDEVICE hDevice,
    const D3D11_1DDI_VIDEO_DECODER_DESC *desc, UINT *count)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)desc;
    if (count)
        *count = 0;
}

static void APIENTRY tritonVideoGetDecoderBufferInfo(
    D3D10DDI_HDEVICE hDevice,
    const D3D11_1DDI_VIDEO_DECODER_DESC *desc, UINT index,
    D3D11_1DDI_VIDEO_DECODER_BUFFER_INFO *info)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)desc;
    (void)index;
    if (info)
        memset(info, 0, sizeof(*info));
}

static SIZE_T APIENTRY tritonVideoCalcDecoderSize(
    D3D10DDI_HDEVICE hDevice,
    const D3D11_1DDIARG_CREATEVIDEODECODER *args)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return 0);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)args;
    return 0;
}

static HRESULT APIENTRY tritonVideoCreateDecoder(
    D3D10DDI_HDEVICE hDevice,
    const D3D11_1DDIARG_CREATEVIDEODECODER *args,
    D3D11_1DDI_HDECODE hDecoder, D3D11_1DDI_HRTDECODE hRuntimeDecoder)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return E_FAIL);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)args;
    (void)hDecoder;
    (void)hRuntimeDecoder;
    return E_NOTIMPL;
}

static void APIENTRY tritonVideoDestroyDecoder(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HDECODE hDecoder)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)hDecoder;
}

static HRESULT APIENTRY tritonVideoDecoderExtension(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HDECODE hDecoder,
    const D3D11_1DDIARG_VIDEODECODEREXTENSION *args)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return E_FAIL);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)hDecoder;
    (void)args;
    return E_NOTIMPL;
}

static HRESULT APIENTRY tritonVideoDecoderBeginFrame(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HDECODE hDecoder,
    const D3D11_1DDIARG_VIDEODECODERBEGINFRAME *args)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return E_FAIL);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)hDecoder;
    (void)args;
    return E_NOTIMPL;
}

static void APIENTRY tritonVideoDecoderEndFrame(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HDECODE hDecoder)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)hDecoder;
}

static HRESULT APIENTRY tritonVideoDecoderSubmitBuffers(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HDECODE hDecoder,
    UINT bufferCount, const D3D11_1DDI_VIDEO_DECODER_BUFFER_DESC *buffers)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return E_FAIL);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)hDecoder;
    (void)bufferCount;
    (void)buffers;
    return E_NOTIMPL;
}

/* ---------------- VideoProcessor helpers ----------------------------------- */

static UINT tritonVideoFormatFlags(PTRITON_DEVICE pD, DXGI_FORMAT format)
{
    if (!pD || !pD->pDev1 || !pD->pVideoDev || !pD->pVideoCtx)
        return 0u;

    switch (format) {
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT |
               D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT;
    case DXGI_FORMAT_NV12:
    case DXGI_FORMAT_AYUV:
    case DXGI_FORMAT_YUY2: {
        UINT support = 0u;
        if (SUCCEEDED(ID3D11Device1_CheckFormatSupport(pD->pDev1, format, &support)) &&
            (support & D3D11_FORMAT_SUPPORT_TEXTURE2D) != 0u) {
            return D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT;
        }
        return 0u;
    }
    default:
        return 0u;
    }
}

/* DXVK d3d11_video.cpp checks `if (colorSpace.Nominal_Range)` as a boolean to
 * enable studio 16..235 luma scaling (yMin=0.0627451, yMax=0.9215686). */
static D3D11_VIDEO_PROCESSOR_COLOR_SPACE tritonVideoNormalizeColorSpace(
    const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *ddi)
{
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE out;
    memset(&out, 0, sizeof(out));
    if (!ddi)
        return out;
    out.Usage = ddi->Usage;
    out.RGB_Range = ddi->RGB_Range;
    out.YCbCr_Matrix = ddi->YCbCr_Matrix;
    out.YCbCr_xvYCC = ddi->YCbCr_xvYCC;
    out.Nominal_Range =
        (ddi->Nominal_Range == D3D11_1DDI_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255)
            ? 0u
            : 1u;
    return out;
}

static D3D11_VIDEO_PROCESSOR_COLOR_SPACE tritonVideoDxgiColorSpaceToD3d11(
    D3DDDI_COLOR_SPACE_TYPE cs)
{
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE out;
    memset(&out, 0, sizeof(out));
    switch (cs) {
    case D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_NONE_P709_X601:
    case D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601:
        out.YCbCr_Matrix = 0u;
        out.Nominal_Range = 0u;
        break;
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601:
        out.YCbCr_Matrix = 0u;
        out.Nominal_Range = 1u;
        break;
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709:
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020:
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020:
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_TOPLEFT_P2020:
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G2084_TOPLEFT_P2020:
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_GHLG_TOPLEFT_P2020:
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G24_LEFT_P709:
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G24_LEFT_P2020:
    case D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G24_TOPLEFT_P2020:
        out.YCbCr_Matrix = 1u;
        out.Nominal_Range = 1u;
        break;
    case D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709:
    case D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020:
    case D3DDDI_COLOR_SPACE_YCBCR_FULL_GHLG_TOPLEFT_P2020:
        out.YCbCr_Matrix = 1u;
        out.Nominal_Range = 0u;
        break;
    case D3DDDI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709:
    case D3DDDI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P2020:
    case D3DDDI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020:
    case D3DDDI_COLOR_SPACE_RGB_STUDIO_G24_NONE_P709:
    case D3DDDI_COLOR_SPACE_RGB_STUDIO_G24_NONE_P2020:
        out.RGB_Range = 1u;
        out.YCbCr_Matrix = 0u;
        out.Nominal_Range = 0u;
        break;
    default:
        out.RGB_Range = 0u;
        out.YCbCr_Matrix = 0u;
        out.Nominal_Range = 0u;
        break;
    }
    return out;
}

static ID3D11VideoProcessorInputView *tritonVideoEnsureInputView(
    PTRITON_DEVICE pD, TRITON_VIDEO_PROCESSOR_INPUT_VIEW *iv)
{
    if (!pD || !pD->pVideoDev || !iv || iv->magic != TRITON_VP_IV_MAGIC ||
        !iv->pResource || !iv->pResource->pResource || !iv->pHostEnum)
        return NULL;

    if (iv->pHostView && iv->pBoundHostRes == iv->pResource->pResource)
        return iv->pHostView;

    if (iv->pHostView) {
        ID3D11VideoProcessorInputView_Release(iv->pHostView);
        iv->pHostView = NULL;
    }
    iv->pBoundHostRes = NULL;

    ID3D11VideoProcessorInputView *newView = NULL;
    HRESULT hr = ID3D11VideoDevice_CreateVideoProcessorInputView(
        pD->pVideoDev, iv->pResource->pResource, iv->pHostEnum,
        &iv->desc, &newView);
    if (FAILED(hr) || !newView) {
        TR_LOG("VIDEO_VP: rebind InputView failed hr=0x%08lx fmt=%u",
               (unsigned long)hr, (unsigned)iv->pResource->Format);
        return NULL;
    }
    iv->pHostView = newView;
    iv->pBoundHostRes = iv->pResource->pResource;
    return iv->pHostView;
}

static ID3D11VideoProcessorOutputView *tritonVideoEnsureOutputView(
    PTRITON_DEVICE pD, TRITON_VIDEO_PROCESSOR_OUTPUT_VIEW *ov)
{
    if (!pD || !pD->pVideoDev || !ov || ov->magic != TRITON_VP_OV_MAGIC ||
        !ov->pResource || !ov->pResource->pResource || !ov->pHostEnum)
        return NULL;

    if (ov->pHostView && ov->pBoundHostRes == ov->pResource->pResource)
        return ov->pHostView;

    if (ov->pHostView) {
        ID3D11VideoProcessorOutputView_Release(ov->pHostView);
        ov->pHostView = NULL;
    }
    ov->pBoundHostRes = NULL;

    ID3D11VideoProcessorOutputView *newView = NULL;
    HRESULT hr = ID3D11VideoDevice_CreateVideoProcessorOutputView(
        pD->pVideoDev, ov->pResource->pResource, ov->pHostEnum,
        &ov->desc, &newView);
    if (FAILED(hr) || !newView) {
        TR_LOG("VIDEO_VP: rebind OutputView failed hr=0x%08lx fmt=%u",
               (unsigned long)hr, (unsigned)ov->pResource->Format);
        return NULL;
    }
    ov->pHostView = newView;
    ov->pBoundHostRes = ov->pResource->pResource;
    return ov->pHostView;
}

/* ---------------- VideoProcessorEnumerator DDIs ---------------------------- */

static SIZE_T APIENTRY tritonVideoCalcProcessorEnumSize(
    D3D10DDI_HDEVICE hDevice,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *args)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return 0);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)args;
    return sizeof(TRITON_VIDEO_PROCESSOR_ENUM);
}

static HRESULT APIENTRY tritonVideoCreateProcessorEnum(
    D3D10DDI_HDEVICE hDevice,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *args,
    D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
    D3D11_1DDI_HRTVIDEOPROCESSORENUM hRuntimeEnum)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return E_FAIL);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR_ENUM *e =
        (TRITON_VIDEO_PROCESSOR_ENUM *)hEnum.pDrvPrivate;
    (void)hRuntimeEnum;

    if (!pD || !args || !e)
        return E_INVALIDARG;

    memset(e, 0, sizeof(*e));
    e->magic = TRITON_VP_ENUM_MAGIC;
    e->desc.InputFrameFormat = (D3D11_VIDEO_FRAME_FORMAT)args->Desc.InputFrameFormat;
    e->desc.InputFrameRate = args->Desc.InputFrameRate;
    e->desc.InputWidth = args->Desc.InputWidth;
    e->desc.InputHeight = args->Desc.InputHeight;
    e->desc.OutputFrameRate = args->Desc.OutputFrameRate;
    e->desc.OutputWidth = args->Desc.OutputWidth;
    e->desc.OutputHeight = args->Desc.OutputHeight;
    e->desc.Usage = (D3D11_VIDEO_USAGE)args->Desc.Usage;

    if (pD->pVideoDev && pD->pVideoCtx) {
        HRESULT hr = ID3D11VideoDevice_CreateVideoProcessorEnumerator(
            pD->pVideoDev, &e->desc, &e->pHostEnum);
        if (FAILED(hr)) {
            TR_LOG("VIDEO_VP: CreateVideoProcessorEnumerator failed hr=0x%08lx",
                   (unsigned long)hr);
            e->pHostEnum = NULL;
        }
    }
    return S_OK;
}

static void APIENTRY tritonVideoDestroyProcessorEnum(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSORENUM hEnum)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    TRITON_VIDEO_PROCESSOR_ENUM *e =
        (TRITON_VIDEO_PROCESSOR_ENUM *)hEnum.pDrvPrivate;
    if (!e)
        return;
    if (e->pHostEnum) {
        ID3D11VideoProcessorEnumerator_Release(e->pHostEnum);
        e->pHostEnum = NULL;
    }
    e->magic = 0;
}

static void APIENTRY tritonVideoCheckProcessorFormat(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
    DXGI_FORMAT format, UINT *flags)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    (void)hEnum;
    if (!flags)
        return;
    *flags = tritonVideoFormatFlags(pD, format);
}

static void APIENTRY tritonVideoGetProcessorCaps(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
    D3D11_1DDI_VIDEO_PROCESSOR_CAPS *caps)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR_ENUM *e =
        (TRITON_VIDEO_PROCESSOR_ENUM *)hEnum.pDrvPrivate;
    if (!caps)
        return;
    memset(caps, 0, sizeof(*caps));
    if (pD && pD->pVideoDev && pD->pVideoCtx && e && e->pHostEnum) {
        caps->RateConversionCapsCount = 1u;
        caps->MaxInputStreams = TRITON_VP_MAX_STREAMS;
        caps->MaxStreamStates = TRITON_VP_MAX_STREAMS;
    }
}

static void APIENTRY tritonVideoGetRateConversionCaps(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
    UINT index, D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS *caps)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)hEnum;
    if (!caps)
        return;
    memset(caps, 0, sizeof(*caps));
    if (index == 0u) {
        caps->PastFrames = 0u;
        caps->FutureFrames = 0u;
        caps->ConversionCaps =
            D3D11_1DDI_VIDEO_PROCESSOR_CONVERSION_CAPS_FRAME_RATE_CONVERSION;
        caps->ITelecineCaps = 0u;
        caps->CustomRateCount = 0u;
    }
}

static void APIENTRY tritonVideoGetCustomRate(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
    UINT rateIndex, UINT customRateIndex,
    D3D11_1DDI_VIDEO_PROCESSOR_CUSTOM_RATE *rate)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)hEnum;
    (void)rateIndex;
    (void)customRateIndex;
    if (rate)
        memset(rate, 0, sizeof(*rate));
}

static void APIENTRY tritonVideoGetFilterRange(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
    D3D11_1DDI_VIDEO_PROCESSOR_FILTER filter,
    D3D11_1DDI_VIDEO_PROCESSOR_FILTER_RANGE *range)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)hEnum;
    (void)filter;
    if (range)
        memset(range, 0, sizeof(*range));
}

/* ---------------- VideoProcessor lifecycle DDIs ---------------------------- */

static SIZE_T APIENTRY tritonVideoCalcProcessorSize(
    D3D10DDI_HDEVICE hDevice,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSOR *args)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return 0);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)args;
    return sizeof(TRITON_VIDEO_PROCESSOR);
}

static HRESULT APIENTRY tritonVideoCreateProcessor(
    D3D10DDI_HDEVICE hDevice,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSOR *args,
    D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
    D3D11_1DDI_HRTVIDEOPROCESSOR hRuntimeProcessor)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return E_FAIL);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = (TRITON_VIDEO_PROCESSOR *)hProcessor.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR_ENUM *e = NULL;
    (void)hRuntimeProcessor;

    if (!pD || !pD->pVideoDev || !pD->pVideoCtx || !args || !vp)
        return E_NOTIMPL;
    e = (TRITON_VIDEO_PROCESSOR_ENUM *)args->hVideoProcessorEnum.pDrvPrivate;
    if (!e || e->magic != TRITON_VP_ENUM_MAGIC || !e->pHostEnum ||
        args->RateConversionCapsIndex != 0u)
        return E_INVALIDARG;

    memset(vp, 0, sizeof(*vp));
    HRESULT hr = ID3D11VideoDevice_CreateVideoProcessor(
        pD->pVideoDev, e->pHostEnum, 0u, &vp->pHostProc);
    if (FAILED(hr) || !vp->pHostProc) {
        TR_LOG("VIDEO_VP: CreateVideoProcessor failed hr=0x%08lx", (unsigned long)hr);
        tritonFdLog("video: CreateProcessor fail hr=0x%08lx", (unsigned long)hr);
        return FAILED(hr) ? hr : E_FAIL;
    }
    FD_FIRST_CALL("video: CreateProcessor ok");
    ID3D11VideoProcessorEnumerator_AddRef(e->pHostEnum);
    vp->pHostEnum = e->pHostEnum;
    vp->magic = TRITON_VP_PROC_MAGIC;
    return S_OK;
}

static void APIENTRY tritonVideoDestroyProcessor(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hProcessor)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    TRITON_VIDEO_PROCESSOR *vp = (TRITON_VIDEO_PROCESSOR *)hProcessor.pDrvPrivate;
    if (!vp)
        return;
    if (vp->pHostProc) {
        ID3D11VideoProcessor_Release(vp->pHostProc);
        vp->pHostProc = NULL;
    }
    if (vp->pHostEnum) {
        ID3D11VideoProcessorEnumerator_Release(vp->pHostEnum);
        vp->pHostEnum = NULL;
    }
    vp->magic = 0;
}

/* ---------------- VideoProcessor state setter DDIs ------------------------- */

static TRITON_VIDEO_PROCESSOR *tritonVideoCastProc(
    D3D11_1DDI_HVIDEOPROCESSOR hVP)
{
    TRITON_VIDEO_PROCESSOR *vp = (TRITON_VIDEO_PROCESSOR *)hVP.pDrvPrivate;
    return (vp && vp->magic == TRITON_VP_PROC_MAGIC && vp->pHostProc) ? vp : NULL;
}

static void APIENTRY tritonVideoSetOutputTargetRect(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    BOOL enable, const RECT *rect)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetOutputTargetRect(
            pD->pVideoCtx, vp->pHostProc, enable, rect);
}

static void APIENTRY tritonVideoSetOutputBackgroundColor(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    BOOL ycbcr, const D3D11_1DDI_VIDEO_COLOR *color)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp && color) {
        D3D11_VIDEO_COLOR hostColor;
        memcpy(&hostColor, color, sizeof(hostColor));
        ID3D11VideoContext_VideoProcessorSetOutputBackgroundColor(
            pD->pVideoCtx, vp->pHostProc, ycbcr, &hostColor);
    }
}

static void APIENTRY tritonVideoSetOutputColorSpace(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *colorSpace)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp && colorSpace) {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs =
            tritonVideoNormalizeColorSpace(colorSpace);
        ID3D11VideoContext_VideoProcessorSetOutputColorSpace(
            pD->pVideoCtx, vp->pHostProc, &cs);
    }
}

static void APIENTRY tritonVideoSetOutputAlphaFillMode(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    D3D11_1DDI_VIDEO_PROCESSOR_ALPHA_FILL_MODE mode, UINT streamIndex)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetOutputAlphaFillMode(
            pD->pVideoCtx, vp->pHostProc,
            (D3D11_VIDEO_PROCESSOR_ALPHA_FILL_MODE)mode, streamIndex);
}

static void APIENTRY tritonVideoSetOutputConstriction(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    BOOL enable, SIZE size)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetOutputConstriction(
            pD->pVideoCtx, vp->pHostProc, enable, size);
}

static void APIENTRY tritonVideoSetOutputStereoMode(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP, BOOL enable)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetOutputStereoMode(
            pD->pVideoCtx, vp->pHostProc, enable);
}

static HRESULT APIENTRY tritonVideoSetOutputExtension(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    const GUID *guid, UINT dataSize, void *data)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return E_FAIL);
    TRITON_DDI_PROGRESS();
    (void)hDevice; (void)hVP; (void)guid; (void)dataSize; (void)data;
    return E_NOTIMPL;
}

static HRESULT APIENTRY tritonVideoGetOutputExtension(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    const GUID *guid, UINT dataSize, void *data)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return E_FAIL);
    TRITON_DDI_PROGRESS();
    (void)hDevice; (void)hVP; (void)guid; (void)dataSize; (void)data;
    return E_NOTIMPL;
}

static void APIENTRY tritonVideoSetStreamFrameFormat(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, D3D11_1DDI_VIDEO_FRAME_FORMAT format)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetStreamFrameFormat(
            pD->pVideoCtx, vp->pHostProc, streamIndex,
            (D3D11_VIDEO_FRAME_FORMAT)format);
}

static void APIENTRY tritonVideoSetStreamColorSpace(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *colorSpace)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp && colorSpace) {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs =
            tritonVideoNormalizeColorSpace(colorSpace);
        ID3D11VideoContext_VideoProcessorSetStreamColorSpace(
            pD->pVideoCtx, vp->pHostProc, streamIndex, &cs);
    }
}

static void APIENTRY tritonVideoSetStreamOutputRate(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, D3D11_1DDI_VIDEO_PROCESSOR_OUTPUT_RATE rate,
    BOOL repeatFrame, const DXGI_RATIONAL *customRate)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetStreamOutputRate(
            pD->pVideoCtx, vp->pHostProc, streamIndex,
            (D3D11_VIDEO_PROCESSOR_OUTPUT_RATE)rate, repeatFrame, customRate);
}

static void APIENTRY tritonVideoSetStreamSourceRect(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, BOOL enable, const RECT *rect)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetStreamSourceRect(
            pD->pVideoCtx, vp->pHostProc, streamIndex, enable, rect);
}

static void APIENTRY tritonVideoSetStreamDestRect(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, BOOL enable, const RECT *rect)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetStreamDestRect(
            pD->pVideoCtx, vp->pHostProc, streamIndex, enable, rect);
}

static void APIENTRY tritonVideoSetStreamAlpha(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, BOOL enable, FLOAT alpha)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetStreamAlpha(
            pD->pVideoCtx, vp->pHostProc, streamIndex, enable, alpha);
}

static void APIENTRY tritonVideoSetStreamPalette(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, UINT count, const UINT *entries)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetStreamPalette(
            pD->pVideoCtx, vp->pHostProc, streamIndex, count, entries);
}

static void APIENTRY tritonVideoSetStreamPixelAspectRatio(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, BOOL enable, const DXGI_RATIONAL *srcAR,
    const DXGI_RATIONAL *dstAR)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetStreamPixelAspectRatio(
            pD->pVideoCtx, vp->pHostProc, streamIndex, enable, srcAR, dstAR);
}

static void APIENTRY tritonVideoSetStreamLumaKey(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, BOOL enable, FLOAT lower, FLOAT upper)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetStreamLumaKey(
            pD->pVideoCtx, vp->pHostProc, streamIndex, enable, lower, upper);
}

static void APIENTRY tritonVideoSetStreamStereoFormat(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, BOOL enable,
    D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FORMAT format,
    BOOL leftViewFrame0, BOOL baseViewFrame0,
    D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FLIP_MODE flipMode, int monoOffset)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetStreamStereoFormat(
            pD->pVideoCtx, vp->pHostProc, streamIndex, enable,
            (D3D11_VIDEO_PROCESSOR_STEREO_FORMAT)format,
            leftViewFrame0, baseViewFrame0,
            (D3D11_VIDEO_PROCESSOR_STEREO_FLIP_MODE)flipMode, monoOffset);
}

static void APIENTRY tritonVideoSetStreamAutoProcessingMode(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, BOOL enable)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetStreamAutoProcessingMode(
            pD->pVideoCtx, vp->pHostProc, streamIndex, enable);
}

static void APIENTRY tritonVideoSetStreamFilter(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, D3D11_1DDI_VIDEO_PROCESSOR_FILTER filter,
    BOOL enable, int level)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetStreamFilter(
            pD->pVideoCtx, vp->pHostProc, streamIndex,
            (D3D11_VIDEO_PROCESSOR_FILTER)filter, enable, level);
}

static void APIENTRY tritonVideoSetStreamRotation(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, BOOL enable,
    D3D11_1DDI_VIDEO_PROCESSOR_ROTATION rotation)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp)
        ID3D11VideoContext_VideoProcessorSetStreamRotation(
            pD->pVideoCtx, vp->pHostProc, streamIndex, enable,
            (D3D11_VIDEO_PROCESSOR_ROTATION)rotation);
}

static HRESULT APIENTRY tritonVideoSetStreamExtension(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, const GUID *guid, UINT dataSize, void *data)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return E_FAIL);
    TRITON_DDI_PROGRESS();
    (void)hDevice; (void)hVP; (void)streamIndex;
    (void)guid; (void)dataSize; (void)data;
    return E_NOTIMPL;
}

static HRESULT APIENTRY tritonVideoGetStreamExtension(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, const GUID *guid, UINT dataSize, void *data)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return E_FAIL);
    TRITON_DDI_PROGRESS();
    (void)hDevice; (void)hVP; (void)streamIndex;
    (void)guid; (void)dataSize; (void)data;
    return E_NOTIMPL;
}

/* ---------------- VideoProcessor Input / Output Views ---------------------- */

static SIZE_T APIENTRY tritonVideoCalcProcessorInputViewSize(
    D3D10DDI_HDEVICE hDevice,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *args)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return 0);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)args;
    return sizeof(TRITON_VIDEO_PROCESSOR_INPUT_VIEW);
}

static HRESULT APIENTRY tritonVideoCreateProcessorInputView(
    D3D10DDI_HDEVICE hDevice,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *args,
    D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW hView,
    D3D11_1DDI_HRTVIDEOPROCESSORINPUTVIEW hRTView)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return E_FAIL);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR_INPUT_VIEW *iv =
        (TRITON_VIDEO_PROCESSOR_INPUT_VIEW *)hView.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR_ENUM *e = NULL;
    PTRITON_RESOURCE pRes = NULL;
    (void)hRTView;

    if (!pD || !pD->pVideoDev || !args || !iv)
        return E_INVALIDARG;
    e = (TRITON_VIDEO_PROCESSOR_ENUM *)args->hDrvVideoProcessorEnum.pDrvPrivate;
    pRes = (PTRITON_RESOURCE)args->hDrvResource.pDrvPrivate;
    if (!e || e->magic != TRITON_VP_ENUM_MAGIC || !e->pHostEnum ||
        !pRes || !pRes->pResource)
        return E_INVALIDARG;

    memset(iv, 0, sizeof(*iv));
    iv->desc.FourCC = args->FourCC;
    iv->desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    iv->desc.Texture2D.MipSlice = args->MipSlice;
    iv->desc.Texture2D.ArraySlice = args->FirstArraySlice;

    HRESULT hr = ID3D11VideoDevice_CreateVideoProcessorInputView(
        pD->pVideoDev, pRes->pResource, e->pHostEnum, &iv->desc, &iv->pHostView);
    if (FAILED(hr) || !iv->pHostView) {
        TR_LOG("VIDEO_VP: CreateInputView failed hr=0x%08lx fmt=%u fourcc=0x%08x",
               (unsigned long)hr, (unsigned)pRes->Format, args->FourCC);
        tritonFdLog("video: CreateInputView fail hr=0x%08lx fmt=%u %ux%u fourcc=0x%08x",
                    (unsigned long)hr, (unsigned)pRes->Format,
                    (unsigned)pRes->Width, (unsigned)pRes->Height, args->FourCC);
        return FAILED(hr) ? hr : E_FAIL;
    }
    FD_FIRST_CALL("video: CreateInputView ok fmt=%u %ux%u fourcc=0x%08x",
                  (unsigned)pRes->Format, (unsigned)pRes->Width,
                  (unsigned)pRes->Height, args->FourCC);

    ID3D11VideoProcessorEnumerator_AddRef(e->pHostEnum);
    iv->pHostEnum = e->pHostEnum;
    iv->pResource = pRes;
    iv->pBoundHostRes = pRes->pResource;
    iv->magic = TRITON_VP_IV_MAGIC;
    return S_OK;
}

static void APIENTRY tritonVideoDestroyProcessorInputView(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW hView)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    TRITON_VIDEO_PROCESSOR_INPUT_VIEW *iv =
        (TRITON_VIDEO_PROCESSOR_INPUT_VIEW *)hView.pDrvPrivate;
    if (!iv)
        return;
    if (iv->pHostView) {
        ID3D11VideoProcessorInputView_Release(iv->pHostView);
        iv->pHostView = NULL;
    }
    if (iv->pHostEnum) {
        ID3D11VideoProcessorEnumerator_Release(iv->pHostEnum);
        iv->pHostEnum = NULL;
    }
    iv->pResource = NULL;
    iv->pBoundHostRes = NULL;
    iv->magic = 0;
}

static SIZE_T APIENTRY tritonVideoCalcProcessorOutputViewSize(
    D3D10DDI_HDEVICE hDevice,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW *args)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return 0);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    (void)args;
    return sizeof(TRITON_VIDEO_PROCESSOR_OUTPUT_VIEW);
}

static HRESULT APIENTRY tritonVideoCreateProcessorOutputView(
    D3D10DDI_HDEVICE hDevice,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW *args,
    D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hView,
    D3D11_1DDI_HRTVIDEOPROCESSOROUTPUTVIEW hRTView)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return E_FAIL);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR_OUTPUT_VIEW *ov =
        (TRITON_VIDEO_PROCESSOR_OUTPUT_VIEW *)hView.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR_ENUM *e = NULL;
    PTRITON_RESOURCE pRes = NULL;
    (void)hRTView;

    if (!pD || !pD->pVideoDev || !args || !ov)
        return E_INVALIDARG;
    e = (TRITON_VIDEO_PROCESSOR_ENUM *)args->hDrvVideoProcessorEnum.pDrvPrivate;
    pRes = (PTRITON_RESOURCE)args->hDrvResource.pDrvPrivate;
    if (!e || e->magic != TRITON_VP_ENUM_MAGIC || !e->pHostEnum ||
        !pRes || !pRes->pResource)
        return E_INVALIDARG;

    memset(ov, 0, sizeof(*ov));
    if (args->ArraySize > 1u || args->FirstArraySlice > 0u) {
        ov->desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2DARRAY;
        ov->desc.Texture2DArray.MipSlice = args->MipSlice;
        ov->desc.Texture2DArray.FirstArraySlice = args->FirstArraySlice;
        ov->desc.Texture2DArray.ArraySize = args->ArraySize ? args->ArraySize : 1u;
    } else {
        ov->desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        ov->desc.Texture2D.MipSlice = args->MipSlice;
    }

    HRESULT hr = ID3D11VideoDevice_CreateVideoProcessorOutputView(
        pD->pVideoDev, pRes->pResource, e->pHostEnum, &ov->desc, &ov->pHostView);
    if (FAILED(hr) || !ov->pHostView) {
        TR_LOG("VIDEO_VP: CreateOutputView failed hr=0x%08lx fmt=%u",
               (unsigned long)hr, (unsigned)pRes->Format);
        tritonFdLog("video: CreateOutputView fail hr=0x%08lx fmt=%u %ux%u",
                    (unsigned long)hr, (unsigned)pRes->Format,
                    (unsigned)pRes->Width, (unsigned)pRes->Height);
        return FAILED(hr) ? hr : E_FAIL;
    }
    FD_FIRST_CALL("video: CreateOutputView ok fmt=%u %ux%u",
                  (unsigned)pRes->Format, (unsigned)pRes->Width,
                  (unsigned)pRes->Height);

    ID3D11VideoProcessorEnumerator_AddRef(e->pHostEnum);
    ov->pHostEnum = e->pHostEnum;
    ov->pResource = pRes;
    ov->pBoundHostRes = pRes->pResource;
    ov->magic = TRITON_VP_OV_MAGIC;
    return S_OK;
}

static void APIENTRY tritonVideoDestroyProcessorOutputView(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hView)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    TRITON_VIDEO_PROCESSOR_OUTPUT_VIEW *ov =
        (TRITON_VIDEO_PROCESSOR_OUTPUT_VIEW *)hView.pDrvPrivate;
    if (!ov)
        return;
    if (ov->pHostView) {
        ID3D11VideoProcessorOutputView_Release(ov->pHostView);
        ov->pHostView = NULL;
    }
    if (ov->pHostEnum) {
        ID3D11VideoProcessorEnumerator_Release(ov->pHostEnum);
        ov->pHostEnum = NULL;
    }
    ov->pResource = NULL;
    ov->pBoundHostRes = NULL;
    ov->magic = 0;
}

static void APIENTRY tritonVideoInputViewReadAfterWriteHazard(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW hView,
    D3D10DDI_HRESOURCE hRes)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice; (void)hView; (void)hRes;
}

/* ---------------- VideoProcessorBlt ---------------------------------------- */

static HRESULT APIENTRY tritonVideoBlt(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hOutputView,
    UINT outputFrame, UINT streamCount,
    const D3D11_1DDI_VIDEO_PROCESSOR_STREAM *pStreams)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return E_FAIL);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    TRITON_VIDEO_PROCESSOR_OUTPUT_VIEW *ov =
        (TRITON_VIDEO_PROCESSOR_OUTPUT_VIEW *)hOutputView.pDrvPrivate;
    ID3D11VideoProcessorOutputView *hostOV = NULL;
    D3D11_VIDEO_PROCESSOR_STREAM stackStreams[TRITON_VP_MAX_STREAMS];
    D3D11_VIDEO_PROCESSOR_STREAM *hostStreams = stackStreams;
    HRESULT hr;

    if (!pD || !pD->pVideoCtx || !vp || !ov)
        return E_INVALIDARG;
    if (streamCount > 0u && !pStreams)
        return E_INVALIDARG;

    hostOV = tritonVideoEnsureOutputView(pD, ov);
    if (!hostOV)
        return E_FAIL;

    if (streamCount > TRITON_VP_MAX_STREAMS) {
        hostStreams = (D3D11_VIDEO_PROCESSOR_STREAM *)calloc(
            streamCount, sizeof(*hostStreams));
        if (!hostStreams)
            return E_OUTOFMEMORY;
    } else {
        memset(stackStreams, 0, streamCount * sizeof(stackStreams[0]));
    }

    for (UINT i = 0u; i < streamCount; i++) {
        hostStreams[i].Enable = pStreams[i].Enable;
        if (!pStreams[i].Enable)
            continue;
        TRITON_VIDEO_PROCESSOR_INPUT_VIEW *iv =
            (TRITON_VIDEO_PROCESSOR_INPUT_VIEW *)pStreams[i].hInputSurface.pDrvPrivate;
        ID3D11VideoProcessorInputView *hostIV = tritonVideoEnsureInputView(pD, iv);
        if (!hostIV) {
            if (hostStreams != stackStreams)
                free(hostStreams);
            return E_INVALIDARG;
        }
        hostStreams[i].pInputSurface = hostIV;
    }

    hr = ID3D11VideoContext_VideoProcessorBlt(
        pD->pVideoCtx, vp->pHostProc, hostOV, outputFrame,
        streamCount, hostStreams);

    if (FAILED(hr))
        tritonFdLog("video: Blt fail hr=0x%08lx streams=%u", (unsigned long)hr, streamCount);
    else
        FD_FIRST_CALL("video: Blt ok streams=%u dst=%ux%u fmt=%u",
                      streamCount,
                      ov->pResource ? (unsigned)ov->pResource->Width : 0u,
                      ov->pResource ? (unsigned)ov->pResource->Height : 0u,
                      ov->pResource ? (unsigned)ov->pResource->Format : 0u);

    if (hostStreams != stackStreams)
        free(hostStreams);

    return hr;
}

static void tritonFillVideo11_1(D3D11_1DDI_VIDEODEVICEFUNCS *funcs)
{
    memset(funcs, 0, sizeof(*funcs));
    funcs->pfnGetVideoDecoderProfileCount = tritonVideoGetDecoderProfileCount;
    funcs->pfnGetVideoDecoderProfile = tritonVideoGetDecoderProfile;
    funcs->pfnCheckVideoDecoderFormat = tritonVideoCheckDecoderFormat;
    funcs->pfnGetVideoDecoderConfigCount = tritonVideoGetDecoderConfigCount;
    funcs->pfnGetVideoDecoderConfig = tritonVideoGetDecoderConfig;
    funcs->pfnGetVideoDecoderBufferTypeCount = tritonVideoGetDecoderBufferTypeCount;
    funcs->pfnGetVideoDecoderBufferInfo = tritonVideoGetDecoderBufferInfo;
    funcs->pfnCalcPrivateVideoDecoderSize = tritonVideoCalcDecoderSize;
    funcs->pfnCreateVideoDecoder = tritonVideoCreateDecoder;
    funcs->pfnDestroyVideoDecoder = tritonVideoDestroyDecoder;
    funcs->pfnVideoDecoderExtension = tritonVideoDecoderExtension;
    funcs->pfnVideoDecoderBeginFrame = tritonVideoDecoderBeginFrame;
    funcs->pfnVideoDecoderEndFrame = tritonVideoDecoderEndFrame;
    funcs->pfnVideoDecoderSubmitBuffers = tritonVideoDecoderSubmitBuffers;

    funcs->pfnCalcPrivateVideoProcessorEnumSize = tritonVideoCalcProcessorEnumSize;
    funcs->pfnCreateVideoProcessorEnum = tritonVideoCreateProcessorEnum;
    funcs->pfnDestroyVideoProcessorEnum = tritonVideoDestroyProcessorEnum;
    funcs->pfnCheckVideoProcessorFormat = tritonVideoCheckProcessorFormat;
    funcs->pfnGetVideoProcessorCaps = tritonVideoGetProcessorCaps;
    funcs->pfnGetVideoProcessorRateConversionCaps = tritonVideoGetRateConversionCaps;
    funcs->pfnGetVideoProcessorCustomRate = tritonVideoGetCustomRate;
    funcs->pfnGetVideoProcessorFilterRange = tritonVideoGetFilterRange;
    funcs->pfnCalcPrivateVideoProcessorSize = tritonVideoCalcProcessorSize;
    funcs->pfnCreateVideoProcessor = tritonVideoCreateProcessor;
    funcs->pfnDestroyVideoProcessor = tritonVideoDestroyProcessor;

    funcs->pfnVideoProcessorSetOutputTargetRect = tritonVideoSetOutputTargetRect;
    funcs->pfnVideoProcessorSetOutputBackgroundColor = tritonVideoSetOutputBackgroundColor;
    funcs->pfnVideoProcessorSetOutputColorSpace = tritonVideoSetOutputColorSpace;
    funcs->pfnVideoProcessorSetOutputAlphaFillMode = tritonVideoSetOutputAlphaFillMode;
    funcs->pfnVideoProcessorSetOutputConstriction = tritonVideoSetOutputConstriction;
    funcs->pfnVideoProcessorSetOutputStereoMode = tritonVideoSetOutputStereoMode;
    funcs->pfnVideoProcessorSetOutputExtension = tritonVideoSetOutputExtension;
    funcs->pfnVideoProcessorGetOutputExtension = tritonVideoGetOutputExtension;
    funcs->pfnVideoProcessorSetStreamFrameFormat = tritonVideoSetStreamFrameFormat;
    funcs->pfnVideoProcessorSetStreamColorSpace = tritonVideoSetStreamColorSpace;
    funcs->pfnVideoProcessorSetStreamOutputRate = tritonVideoSetStreamOutputRate;
    funcs->pfnVideoProcessorSetStreamSourceRect = tritonVideoSetStreamSourceRect;
    funcs->pfnVideoProcessorSetStreamDestRect = tritonVideoSetStreamDestRect;
    funcs->pfnVideoProcessorSetStreamAlpha = tritonVideoSetStreamAlpha;
    funcs->pfnVideoProcessorSetStreamPalette = tritonVideoSetStreamPalette;
    funcs->pfnVideoProcessorSetStreamPixelAspectRatio = tritonVideoSetStreamPixelAspectRatio;
    funcs->pfnVideoProcessorSetStreamLumaKey = tritonVideoSetStreamLumaKey;
    funcs->pfnVideoProcessorSetStreamStereoFormat = tritonVideoSetStreamStereoFormat;
    funcs->pfnVideoProcessorSetStreamAutoProcessingMode = tritonVideoSetStreamAutoProcessingMode;
    funcs->pfnVideoProcessorSetStreamFilter = tritonVideoSetStreamFilter;
    funcs->pfnVideoProcessorSetStreamExtension = tritonVideoSetStreamExtension;
    funcs->pfnVideoProcessorGetStreamExtension = tritonVideoGetStreamExtension;
    funcs->pfnVideoProcessorBlt = tritonVideoBlt;

    funcs->pfnCalcPrivateVideoProcessorInputViewSize = tritonVideoCalcProcessorInputViewSize;
    funcs->pfnCreateVideoProcessorInputView = tritonVideoCreateProcessorInputView;
    funcs->pfnDestroyVideoProcessorInputView = tritonVideoDestroyProcessorInputView;
    funcs->pfnCalcPrivateVideoProcessorOutputViewSize = tritonVideoCalcProcessorOutputViewSize;
    funcs->pfnCreateVideoProcessorOutputView = tritonVideoCreateProcessorOutputView;
    funcs->pfnDestroyVideoProcessorOutputView = tritonVideoDestroyProcessorOutputView;
    funcs->pfnVideoProcessorInputViewReadAfterWriteHazard = tritonVideoInputViewReadAfterWriteHazard;
    funcs->pfnVideoProcessorSetStreamRotation = tritonVideoSetStreamRotation;
}

#if D3D11DDI_MINOR_HEADER_VERSION >= 5
static void APIENTRY tritonVideoCheckProcessorFormatConversion(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
    D3DWDDM2_0DDI_CHECK_VIDEO_PROCESSOR_FORMAT_CONVERSION *conversion)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    (void)hEnum;
    if (!conversion)
        return;
    UINT inFlags = tritonVideoFormatFlags(pD, conversion->InputFormat);
    UINT outFlags = tritonVideoFormatFlags(pD, conversion->OutputFormat);
    conversion->Supported =
        ((inFlags & D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) != 0u &&
         (outFlags & D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT) != 0u);
}

static void APIENTRY tritonVideoSetOutputColorSpace1(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    D3DDDI_COLOR_SPACE_TYPE colorSpace)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp) {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs =
            tritonVideoDxgiColorSpaceToD3d11(colorSpace);
        ID3D11VideoContext_VideoProcessorSetOutputColorSpace(
            pD->pVideoCtx, vp->pHostProc, &cs);
    }
}

static void APIENTRY tritonVideoSetStreamColorSpace1(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, D3DDDI_COLOR_SPACE_TYPE colorSpace)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    PTRITON_DEVICE pD = (PTRITON_DEVICE)hDevice.pDrvPrivate;
    TRITON_VIDEO_PROCESSOR *vp = tritonVideoCastProc(hVP);
    if (pD && pD->pVideoCtx && vp) {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE cs =
            tritonVideoDxgiColorSpaceToD3d11(colorSpace);
        ID3D11VideoContext_VideoProcessorSetStreamColorSpace(
            pD->pVideoCtx, vp->pHostProc, streamIndex, &cs);
    }
}

static void APIENTRY tritonVideoSetStreamMirror(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, BOOL enable, BOOL flipH, BOOL flipV)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice; (void)hVP; (void)streamIndex;
    (void)enable; (void)flipH; (void)flipV;
}

static void APIENTRY tritonVideoSetOutputShaderUsage(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    BOOL shaderUsage)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice; (void)hVP; (void)shaderUsage;
}

static HRESULT APIENTRY tritonVideoGetBehaviorHints(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT outputWidth, UINT outputHeight, DXGI_FORMAT outputFormat,
    UINT streamCount,
    const D3DWDDM2_0DDI_VIDEO_PROCESSOR_STREAM_BEHAVIOR_HINT *streams,
    UINT *behaviorHints)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return E_FAIL);
    TRITON_DDI_PROGRESS();
    (void)hDevice; (void)hVP; (void)outputWidth; (void)outputHeight;
    (void)outputFormat; (void)streamCount; (void)streams;
    if (behaviorHints)
        *behaviorHints = 0u;
    return S_OK;
}

static void APIENTRY tritonVideoQueryCapabilities(
    D3D10DDI_HDEVICE hDevice,
    D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY query,
    UINT dataSize, void *data)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice;
    if (!data)
        return;

    switch (query) {
    case D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_DOWNSAMPLING:
        if (dataSize >= sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING)) {
            D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLING *caps = data;
            caps->Supported = FALSE;
            caps->RealTime = FALSE;
        }
        break;
    case D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_CAPS:
        if (dataSize >= sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS)) {
            D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_CAPS *caps = data;
            caps->Caps = D3DWDDM2_0DDI_VIDEO_DECODER_CAP_UNSUPPORTED;
        }
        break;
    case D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT:
        if (dataSize >= sizeof(D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT)) {
            D3DWDDM2_0DDI_VIDEO_CAPABILITY_DECODER_DOWNSAMPLE_OUTPUT_FORMAT *caps = data;
            caps->Supported = FALSE;
        }
        break;
    case D3DWDDM2_0DDI_VIDEO_CAPABILITY_QUERY_RECOMMEND_DECODER_DOWNSAMPLING:
    default:
        break;
    }
}

static void tritonFillVideoWddm2_0(D3DWDDM2_0DDI_VIDEODEVICEFUNCS *funcs)
{
    memset(funcs, 0, sizeof(*funcs));
    tritonFillVideo11_1((D3D11_1DDI_VIDEODEVICEFUNCS *)funcs);
    funcs->pfnQueryVideoCapabilities = tritonVideoQueryCapabilities;
    funcs->pfnCheckVideoProcessorFormatConversion =
        tritonVideoCheckProcessorFormatConversion;
    funcs->pfnVideoProcessorSetStreamMirror = tritonVideoSetStreamMirror;
    funcs->pfnVideoProcessorSetOutputColorSpace1 = tritonVideoSetOutputColorSpace1;
    funcs->pfnVideoProcessorSetStreamColorSpace1 = tritonVideoSetStreamColorSpace1;
    funcs->pfnVideoProcessorSetOutputShaderUsage = tritonVideoSetOutputShaderUsage;
    funcs->pfnVideoProcessorGetBehaviorHints = tritonVideoGetBehaviorHints;
}
#endif

#if D3D11DDI_MINOR_HEADER_VERSION >= 10
static void APIENTRY tritonVideoSetOutputHDRMetaData(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    D3DDDI_HDR_METADATA_TYPE type, UINT size, const void *metaData)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice; (void)hVP; (void)type; (void)size; (void)metaData;
}

static void APIENTRY tritonVideoSetStreamHDRMetaData(
    D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hVP,
    UINT streamIndex, D3DDDI_HDR_METADATA_TYPE type, UINT size,
    const void *metaData)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return);
    TRITON_DDI_PROGRESS();
    (void)hDevice; (void)hVP; (void)streamIndex;
    (void)type; (void)size; (void)metaData;
}
#endif

HRESULT APIENTRY tritonRetrieveSubObject(
    D3D10DDI_HDEVICE hDevice, UINT32 subDeviceId, SIZE_T paramSize,
    void *params, SIZE_T outputParamSize, void *outputParams)
{
    TRITON_DDI_GUARD(hDevice.pDrvPrivate, return E_FAIL);
    (void)hDevice;

    TR_LOG("VIDEO_SUBOBJECT id=%u param_size=%zu output_size=%zu",
           (unsigned)subDeviceId, paramSize, outputParamSize);

    if (!params || !outputParams)
        return E_INVALIDARG;

    switch (subDeviceId) {
    case D3D11_1DDI_VIDEO_FUNCTIONS: {
        D3D11_1DDI_VIDEO_INPUT *input;
        if (paramSize < sizeof(*input) ||
            outputParamSize < sizeof(D3D11_1DDI_VIDEO_OUTPUT))
            return E_INVALIDARG;
        input = (D3D11_1DDI_VIDEO_INPUT *)params;
        if (!input->p11VideoDeviceFuncs)
            return E_INVALIDARG;
        tritonFillVideo11_1(input->p11VideoDeviceFuncs);
        memset(outputParams, 0, sizeof(D3D11_1DDI_VIDEO_OUTPUT));
        return S_OK;
    }
#if D3D11DDI_MINOR_HEADER_VERSION >= 5
    case D3DWDDM2_0DDI_VIDEO_FUNCTIONS: {
        D3DWDDM2_0DDI_VIDEO_INPUT *input;
        if (paramSize < sizeof(*input) ||
            outputParamSize < sizeof(D3DWDDM2_0DDI_VIDEO_OUTPUT))
            return E_INVALIDARG;
        input = (D3DWDDM2_0DDI_VIDEO_INPUT *)params;
        if (!input->pWDDM2_0VideoDeviceFuncs)
            return E_INVALIDARG;
        tritonFillVideoWddm2_0(input->pWDDM2_0VideoDeviceFuncs);
        memset(outputParams, 0, sizeof(D3DWDDM2_0DDI_VIDEO_OUTPUT));
        return S_OK;
    }
#endif
#if D3D11DDI_MINOR_HEADER_VERSION >= 10
    case D3DWDDM2_1DDI_VIDEO_FUNCTIONS: {
        D3DWDDM2_1DDI_VIDEO_INPUT *input;
        if (paramSize < sizeof(*input) ||
            outputParamSize < sizeof(D3DWDDM2_1DDI_VIDEO_OUTPUT))
            return E_INVALIDARG;
        input = (D3DWDDM2_1DDI_VIDEO_INPUT *)params;
        if (!input->pWDDM2_1VideoDeviceFuncs)
            return E_INVALIDARG;
        memset(input->pWDDM2_1VideoDeviceFuncs, 0,
               sizeof(*input->pWDDM2_1VideoDeviceFuncs));
        tritonFillVideoWddm2_0(
            (D3DWDDM2_0DDI_VIDEODEVICEFUNCS *)input->pWDDM2_1VideoDeviceFuncs);
        input->pWDDM2_1VideoDeviceFuncs->pfnVideoProcessorSetOutputHDRMetaData =
            tritonVideoSetOutputHDRMetaData;
        input->pWDDM2_1VideoDeviceFuncs->pfnVideoProcessorSetStreamHDRMetaData =
            tritonVideoSetStreamHDRMetaData;
        memset(outputParams, 0, sizeof(D3DWDDM2_1DDI_VIDEO_OUTPUT));
        return S_OK;
    }
#endif
    default:
        return E_NOINTERFACE;
    }
}
