/* SPDX-License-Identifier: MIT */
/*
 * mft-camera-mp4-test.cpp - End-to-end live verifier:
 *   Apple FaceTime Camera (IMFSourceReader)
 *   -> MFTEnumEx(MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER)
 *   -> AuroraVideoEncMft.dll (Async Hardware IMFTransform -> AppleAve.sys)
 *   -> Windows IMFSinkWriter (compressed H.264/HEVC MP4 muxer passthrough).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../AppleAveIoctl.h"

/* Matches AuroraVideoEncMft.cpp in case MinGW headers omit MFVideoFormat_HEVC */
DEFINE_GUID(AURORA_MFVideoFormat_HEVC,
    0x43564548, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71);

static bool query_ave_caps(AVE_CAPS_OUT *caps)
{
    if (!caps)
        return false;
    memset(caps, 0, sizeof(*caps));
    HANDLE h = CreateFileA(APPLE_AVE_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "FAIL: CreateFile(%s) gle=%lu\n", APPLE_AVE_USER_PATH, GetLastError());
        return false;
    }
    DWORD br = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_AVE_GET_CAPS, NULL, 0, caps, sizeof(*caps), &br, NULL);
    CloseHandle(h);
    if (!ok) {
        fprintf(stderr, "FAIL: IOCTL_AVE_GET_CAPS gle=%lu\n", GetLastError());
        return false;
    }
    return true;
}

static bool utf8_to_wide(const char *s, wchar_t *out, size_t out_chars)
{
    if (!s || !out || out_chars == 0)
        return false;
    return MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)out_chars) > 0;
}

static void wide_to_utf8(const wchar_t *w, char *out, size_t out_bytes)
{
    if (!out || out_bytes == 0)
        return;
    out[0] = '\0';
    if (!w)
        return;
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)out_bytes, NULL, NULL);
}

static uint64_t file_size_w(const wchar_t *path)
{
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fad))
        return 0;
    return ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
}

static HRESULT read_next_camera_sample(IMFSourceReader *reader, UINT32 max_tries, IMFSample **out_sample)
{
    if (!reader || !out_sample)
        return E_POINTER;
    *out_sample = NULL;
    for (UINT32 i = 0; i < max_tries; ++i) {
        DWORD actual_idx = 0;
        DWORD flags = 0;
        LONGLONG ts = 0;
        IMFSample *sample = NULL;
        HRESULT hr = reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                        &actual_idx, &flags, &ts, &sample);
        if (FAILED(hr)) {
            if (sample) sample->Release();
            return hr;
        }
        if ((flags & MF_SOURCE_READERF_ERROR) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
            if (sample) sample->Release();
            return MF_E_END_OF_STREAM;
        }
        if (!sample || (flags & MF_SOURCE_READERF_STREAMTICK)) {
            if (sample) sample->Release();
            continue;
        }
        *out_sample = sample;
        return S_OK;
    }
    return E_FAIL;
}

int main(int argc, char **argv)
{
    const char *out_path = NULL;
    bool use_hevc = false;
    UINT32 width = 1280u;
    UINT32 height = 720u;
    UINT32 fps = 30u;
    UINT32 bitrate = 4000000u;
    UINT32 frames = 60u;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) out_path = argv[++i];
        else if (strcmp(argv[i], "--h264") == 0) use_hevc = false;
        else if (strcmp(argv[i], "--hevc") == 0) use_hevc = true;
        else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) width = (UINT32)atoi(argv[++i]);
        else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) height = (UINT32)atoi(argv[++i]);
        else if (strcmp(argv[i], "--fps") == 0 && i + 1 < argc) fps = (UINT32)atoi(argv[++i]);
        else if (strcmp(argv[i], "--bitrate") == 0 && i + 1 < argc) bitrate = (UINT32)atoi(argv[++i]);
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) frames = (UINT32)atoi(argv[++i]);
        else {
            fprintf(stderr, "Unknown or incomplete arg: %s\n", argv[i]);
            return 2;
        }
    }

    if (!out_path || !out_path[0]) {
        fprintf(stderr, "Usage: %s --out <path.mp4> [--h264|--hevc] [--width W] [--height H] [--fps F] [--bitrate B] [--frames N]\n", argv[0]);
        return 2;
    }

    wchar_t out_path_w[MAX_PATH * 2];
    if (!utf8_to_wide(out_path, out_path_w, sizeof(out_path_w) / sizeof(out_path_w[0]))) {
        fprintf(stderr, "FAIL: invalid --out path\n");
        return 2;
    }

    AVE_CAPS_OUT caps_before, caps_after;
    if (!query_ave_caps(&caps_before))
        return 1;
    if (!caps_before.Ready) {
        fprintf(stderr, "FAIL: AppleAve not ready (ready=%u last_err=0x%x)\n",
                caps_before.Ready, caps_before.LastError);
        return 1;
    }

    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        fprintf(stderr, "FAIL: CoInitializeEx hr=0x%08lx\n", (unsigned long)hr);
        return 1;
    }
    hr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    if (FAILED(hr)) {
        fprintf(stderr, "FAIL: MFStartup hr=0x%08lx\n", (unsigned long)hr);
        CoUninitialize();
        return 1;
    }

    int rc = 1;
    IMFAttributes *enum_attrs = NULL;
    IMFActivate **devices = NULL;
    UINT32 dev_count = 0;
    IMFMediaSource *source = NULL;
    IMFAttributes *reader_attrs = NULL;
    IMFSourceReader *reader = NULL;
    IMFMediaType *req_in = NULL;
    IMFMediaType *cur_in = NULL;

    IMFActivate **enc_acts = NULL;
    UINT32 enc_count = 0;
    IMFTransform *enc = NULL;
    IMFAttributes *mft_attrs = NULL;
    IMFMediaEventGenerator *ev_gen = NULL;
    IMFMediaType *enc_out_type = NULL;
    IMFMediaType *enc_in_type = NULL;
    IMFMediaType *mux_type = NULL;

    IMFAttributes *writer_attrs = NULL;
    IMFSinkWriter *writer = NULL;
    DWORD stream_idx = 0;

    char cam_name[256] = "unknown";
    char enc_name[256] = "unknown";
    UINT32 seq_hdr_bytes = 0;
    UINT32 sent = 0;
    UINT32 muxed = 0;
    bool draining = false;
    bool streaming_started = false;
    LARGE_INTEGER freq, t0, t1;
    double wall_ms = 0.0;
    const GUID out_subtype = use_hevc ? AURORA_MFVideoFormat_HEVC : MFVideoFormat_H264;
    const LONGLONG frame_dur = 10000000LL / (LONGLONG)fps;

    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    /* 1. Open Apple FaceTime Camera */
    hr = MFCreateAttributes(&enum_attrs, 1);
    if (FAILED(hr)) {
        fprintf(stderr, "FAIL: MFCreateAttributes(enum) hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }
    hr = enum_attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                             MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    if (FAILED(hr)) {
        fprintf(stderr, "FAIL: SetGUID(VIDCAP) hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }
    hr = MFEnumDeviceSources(enum_attrs, &devices, &dev_count);
    if (FAILED(hr) || dev_count == 0 || !devices) {
        fprintf(stderr, "FAIL: MFEnumDeviceSources hr=0x%08lx count=%u\n", (unsigned long)hr, dev_count);
        goto cleanup;
    }
    {
        wchar_t *wname = NULL;
        UINT32 wlen = 0;
        if (SUCCEEDED(devices[0]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &wname, &wlen)) && wname) {
            wide_to_utf8(wname, cam_name, sizeof(cam_name));
            CoTaskMemFree(wname);
        }
    }
    printf("CAMERA[0/%u]: %s\n", dev_count, cam_name);

    hr = devices[0]->ActivateObject(IID_PPV_ARGS(&source));
    if (FAILED(hr) || !source) {
        fprintf(stderr, "FAIL: ActivateObject(camera) hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }
    hr = MFCreateAttributes(&reader_attrs, 1);
    if (FAILED(hr)) {
        fprintf(stderr, "FAIL: MFCreateAttributes(reader) hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }
    reader_attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, FALSE);

    hr = MFCreateSourceReaderFromMediaSource(source, reader_attrs, &reader);
    if (FAILED(hr) || !reader) {
        fprintf(stderr, "FAIL: MFCreateSourceReaderFromMediaSource hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }

    hr = MFCreateMediaType(&req_in);
    if (FAILED(hr)) goto cleanup;
    req_in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    req_in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(req_in, MF_MT_FRAME_SIZE, width, height);

    hr = reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, NULL, req_in);
    if (FAILED(hr)) {
        fprintf(stderr, "FAIL: reader->SetCurrentMediaType(NV12 %ux%u) hr=0x%08lx\n",
                width, height, (unsigned long)hr);
        goto cleanup;
    }
    hr = reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur_in);
    if (FAILED(hr) || !cur_in) {
        fprintf(stderr, "FAIL: reader->GetCurrentMediaType hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }
    {
        GUID sub{};
        UINT32 aw = 0, ah = 0;
        if (FAILED(cur_in->GetGUID(MF_MT_SUBTYPE, &sub)) || !IsEqualGUID(sub, MFVideoFormat_NV12)) {
            fprintf(stderr, "FAIL: camera current subtype is not NV12\n");
            hr = E_FAIL;
            goto cleanup;
        }
        if (FAILED(MFGetAttributeSize(cur_in, MF_MT_FRAME_SIZE, &aw, &ah)) || aw != width || ah != height) {
            fprintf(stderr, "FAIL: camera current size %ux%u != %ux%u\n", aw, ah, width, height);
            hr = E_FAIL;
            goto cleanup;
        }
    }

    /* 2. Enumerate and activate hardware encoder MFT */
    {
        MFT_REGISTER_TYPE_INFO in_info = { MFMediaType_Video, MFVideoFormat_NV12 };
        MFT_REGISTER_TYPE_INFO out_info = { MFMediaType_Video, out_subtype };
        hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
                       MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                       &in_info, &out_info, &enc_acts, &enc_count);
        if (FAILED(hr) || enc_count == 0 || !enc_acts) {
            fprintf(stderr, "FAIL: MFTEnumEx(%s HW) hr=0x%08lx count=%u\n",
                    use_hevc ? "HEVC" : "H264", (unsigned long)hr, enc_count);
            if (SUCCEEDED(hr)) hr = E_FAIL;
            goto cleanup;
        }
        wchar_t wname[256]{};
        enc_acts[0]->GetString(MFT_FRIENDLY_NAME_Attribute, wname, 256, NULL);
        wide_to_utf8(wname, enc_name, sizeof(enc_name));
        printf("HW_ENCODER[0/%u]: %s\n", enc_count, enc_name);

        hr = enc_acts[0]->ActivateObject(IID_IMFTransform, (void **)&enc);
        if (FAILED(hr) || !enc) {
            fprintf(stderr, "FAIL: ActivateObject(enc) hr=0x%08lx\n", (unsigned long)hr);
            goto cleanup;
        }
    }

    hr = enc->GetAttributes(&mft_attrs);
    if (FAILED(hr) || !mft_attrs) {
        fprintf(stderr, "FAIL: enc->GetAttributes hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }
    hr = mft_attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
    if (FAILED(hr)) {
        fprintf(stderr, "FAIL: SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK) hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }
    hr = enc->QueryInterface(IID_PPV_ARGS(&ev_gen));
    if (FAILED(hr) || !ev_gen) {
        fprintf(stderr, "FAIL: QueryInterface(IMFMediaEventGenerator) hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }

    hr = MFCreateMediaType(&enc_out_type);
    if (FAILED(hr)) goto cleanup;
    enc_out_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    enc_out_type->SetGUID(MF_MT_SUBTYPE, out_subtype);
    enc_out_type->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
    enc_out_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(enc_out_type, MF_MT_FRAME_SIZE, width, height);
    MFSetAttributeRatio(enc_out_type, MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(enc_out_type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    enc_out_type->SetUINT32(MF_MT_MPEG2_PROFILE, use_hevc ? 1u : (UINT32)eAVEncH264VProfile_High);

    hr = enc->SetOutputType(0, enc_out_type, 0);
    if (FAILED(hr)) {
        fprintf(stderr, "FAIL: enc->SetOutputType(%s) hr=0x%08lx\n",
                use_hevc ? "HEVC" : "H264", (unsigned long)hr);
        goto cleanup;
    }

    hr = MFCreateMediaType(&enc_in_type);
    if (FAILED(hr)) goto cleanup;
    enc_in_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    enc_in_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    enc_in_type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(enc_in_type, MF_MT_FRAME_SIZE, width, height);
    MFSetAttributeRatio(enc_in_type, MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(enc_in_type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    enc_in_type->SetUINT32(MF_MT_DEFAULT_STRIDE, width);

    hr = enc->SetInputType(0, enc_in_type, 0);
    if (FAILED(hr)) {
        fprintf(stderr, "FAIL: enc->SetInputType(NV12) hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }

    hr = enc->GetOutputCurrentType(0, &mux_type);
    if (FAILED(hr) || !mux_type) {
        fprintf(stderr, "FAIL: enc->GetOutputCurrentType hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }
    hr = mux_type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &seq_hdr_bytes);
    if (FAILED(hr) || seq_hdr_bytes == 0) {
        fprintf(stderr, "FAIL: missing MF_MT_MPEG_SEQUENCE_HEADER hr=0x%08lx bytes=%u\n",
                (unsigned long)hr, seq_hdr_bytes);
        if (SUCCEEDED(hr)) hr = E_FAIL;
        goto cleanup;
    }
    printf("SEQ_HDR_BYTES=%u\n", seq_hdr_bytes);

    /* 3. Create Windows MP4 SinkWriter for compressed passthrough */
    hr = MFCreateAttributes(&writer_attrs, 1);
    if (FAILED(hr)) goto cleanup;
    writer_attrs->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);

    hr = MFCreateSinkWriterFromURL(out_path_w, NULL, writer_attrs, &writer);
    if (FAILED(hr) || !writer) {
        fprintf(stderr, "FAIL: MFCreateSinkWriterFromURL hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }
    hr = writer->AddStream(mux_type, &stream_idx);
    if (FAILED(hr)) {
        fprintf(stderr, "FAIL: writer->AddStream(%s) hr=0x%08lx\n",
                use_hevc ? "HEVC" : "H264", (unsigned long)hr);
        goto cleanup;
    }
    hr = writer->SetInputMediaType(stream_idx, mux_type, NULL);
    if (FAILED(hr)) {
        fprintf(stderr, "FAIL: writer->SetInputMediaType(%s compressed) hr=0x%08lx\n",
                use_hevc ? "HEVC" : "H264", (unsigned long)hr);
        goto cleanup;
    }
    hr = writer->BeginWriting();
    if (FAILED(hr)) {
        fprintf(stderr, "FAIL: writer->BeginWriting hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }

    /* 4. Async encode event loop: Camera -> AuroraVideoEncMft -> IMFSinkWriter */
    hr = enc->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    if (FAILED(hr)) {
        fprintf(stderr, "FAIL: BEGIN_STREAMING hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }
    hr = enc->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    if (FAILED(hr)) {
        fprintf(stderr, "FAIL: START_OF_STREAM hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }
    streaming_started = true;

    for (;;) {
        IMFMediaEvent *ev = NULL;
        hr = ev_gen->GetEvent(0, &ev);
        if (FAILED(hr) || !ev) {
            fprintf(stderr, "FAIL: ev_gen->GetEvent hr=0x%08lx\n", (unsigned long)hr);
            break;
        }
        MediaEventType met = MEUnknown;
        hr = ev->GetType(&met);
        ev->Release();
        if (FAILED(hr)) {
            fprintf(stderr, "FAIL: ev->GetType hr=0x%08lx\n", (unsigned long)hr);
            break;
        }

        if (met == METransformNeedInput) {
            if (sent < frames) {
                IMFSample *cam_sample = NULL;
                hr = read_next_camera_sample(reader, 16u, &cam_sample);
                if (FAILED(hr) || !cam_sample) {
                    fprintf(stderr, "FAIL: read_next_camera_sample sent=%u hr=0x%08lx\n",
                            sent, (unsigned long)hr);
                    break;
                }
                cam_sample->SetSampleTime((LONGLONG)sent * frame_dur);
                cam_sample->SetSampleDuration(frame_dur);
                hr = enc->ProcessInput(0, cam_sample, 0);
                cam_sample->Release();
                if (FAILED(hr)) {
                    fprintf(stderr, "FAIL: enc->ProcessInput sent=%u hr=0x%08lx\n",
                            sent, (unsigned long)hr);
                    break;
                }
                sent++;
            } else if (!draining) {
                draining = true;
                (void)enc->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
                (void)enc->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
            }
        } else if (met == METransformHaveOutput) {
            MFT_OUTPUT_DATA_BUFFER odb{};
            odb.dwStreamID = 0;
            DWORD status = 0;
            hr = enc->ProcessOutput(0, 1, &odb, &status);
            if (odb.pEvents)
                odb.pEvents->Release();
            if (FAILED(hr) || !odb.pSample) {
                fprintf(stderr, "FAIL: enc->ProcessOutput muxed=%u hr=0x%08lx status=0x%lx\n",
                        muxed, (unsigned long)hr, (unsigned long)status);
                if (odb.pSample) odb.pSample->Release();
                break;
            }
            hr = writer->WriteSample(stream_idx, odb.pSample);
            odb.pSample->Release();
            if (FAILED(hr)) {
                fprintf(stderr, "FAIL: writer->WriteSample muxed=%u hr=0x%08lx\n",
                        muxed, (unsigned long)hr);
                break;
            }
            muxed++;
            if (sent == frames && !draining) {
                draining = true;
                (void)enc->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
                (void)enc->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
            }
        } else if (met == METransformDrainComplete) {
            hr = S_OK;
            break;
        }
    }

    if (streaming_started) {
        (void)enc->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        streaming_started = false;
    }

    if (FAILED(hr))
        goto cleanup;

    if (muxed != frames) {
        fprintf(stderr, "FAIL: muxed %u/%u frames\n", muxed, frames);
        hr = E_FAIL;
        goto cleanup;
    }

    hr = writer->Finalize();
    if (FAILED(hr)) {
        fprintf(stderr, "FAIL: writer->Finalize hr=0x%08lx\n", (unsigned long)hr);
        goto cleanup;
    }

    QueryPerformanceCounter(&t1);
    wall_ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;

cleanup:
    if (streaming_started && enc)
        (void)enc->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    if (writer) writer->Release();
    if (writer_attrs) writer_attrs->Release();
    if (mux_type) mux_type->Release();
    if (enc_in_type) enc_in_type->Release();
    if (enc_out_type) enc_out_type->Release();
    if (ev_gen) ev_gen->Release();
    if (mft_attrs) mft_attrs->Release();
    if (enc) enc->Release();
    if (enc_acts) {
        for (UINT32 i = 0; i < enc_count; ++i) {
            if (enc_acts[i]) enc_acts[i]->Release();
        }
        CoTaskMemFree(enc_acts);
    }
    if (cur_in) cur_in->Release();
    if (req_in) req_in->Release();
    if (reader) reader->Release();
    if (reader_attrs) reader_attrs->Release();
    if (source) {
        source->Shutdown();
        source->Release();
    }
    if (devices) {
        for (UINT32 i = 0; i < dev_count; ++i) {
            if (devices[i]) devices[i]->Release();
        }
        CoTaskMemFree(devices);
    }
    if (enum_attrs) enum_attrs->Release();
    MFShutdown();
    CoUninitialize();

    if (SUCCEEDED(hr) && muxed == frames) {
        if (!query_ave_caps(&caps_after))
            return 1;
        uint64_t mp4_bytes = file_size_w(out_path_w);
        uint64_t ave_delta = (caps_after.FramesEncoded >= caps_before.FramesEncoded)
            ? (caps_after.FramesEncoded - caps_before.FramesEncoded) : 0;
        uint64_t ave_errs_delta = (caps_after.EncodeErrors >= caps_before.EncodeErrors)
            ? (caps_after.EncodeErrors - caps_before.EncodeErrors) : 0;
        if (mp4_bytes == 0 || ave_delta < frames || ave_errs_delta != 0 || caps_after.LastDartError != 0) {
            fprintf(stderr,
                    "FAIL: post-check failed codec=%s mp4_bytes=%llu ave_delta=%llu (want >=%u) "
                    "ave_errs_delta=%llu dart_err=0x%x@0x%llx\n",
                    use_hevc ? "HEVC" : "H264",
                    (unsigned long long)mp4_bytes,
                    (unsigned long long)ave_delta, frames,
                    (unsigned long long)ave_errs_delta,
                    caps_after.LastDartError,
                    (unsigned long long)caps_after.LastDartFaultAddr);
            return 1;
        }
        printf("MF_CAMERA_MP4_PASS: codec=%s camera=%s encoder=%s seq_hdr=%u frames=%u "
               "mp4_bytes=%llu ave_delta=%llu ave_errs_delta=%llu dart_err=0x%x wall_ms=%.2f\n",
               use_hevc ? "HEVC" : "H264", cam_name, enc_name, seq_hdr_bytes, muxed,
               (unsigned long long)mp4_bytes,
               (unsigned long long)ave_delta,
               (unsigned long long)ave_errs_delta,
               caps_after.LastDartError, wall_ms);
        rc = 0;
    }

    return rc;
}
