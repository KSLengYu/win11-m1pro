// SPDX-License-Identifier: GPL-2.0-only
/*
 * avd-play.cpp - Standalone Win32 hardware-MFT video player & benchmark for AppleAvd.
 *
 * Uses Media Foundation SourceReader ONLY for container demuxing (compressed packets)
 * and explicitly activates Apple Silicon Hardware Decoder MFTs via
 * MFTEnumEx(MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER), bypassing
 * inbox software decoders that outrank test-signed MFTs in plain IMFSourceReader.
 */

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winioctl.h>
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <mferror.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "AppleAvdIoctl.h"

DEFINE_GUID(PLAY_MFVideoFormat_P010,
    0x30313050, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);
DEFINE_GUID(PLAY_MFVideoFormat_HEVC,
    0x43564548, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

static bool QueryAvdStats(uint64_t *outDecoded, uint32_t *outDartErr)
{
    HANDLE h = CreateFileA(APPLE_AVD_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    AVD_CAPS_OUT caps{};
    DWORD br = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_AVD_GET_CAPS, nullptr, 0, &caps, sizeof(caps), &br, nullptr);
    CloseHandle(h);
    if (!ok)
        return false;
    if (outDecoded) *outDecoded = caps.FramesDecoded;
    if (outDartErr) *outDartErr = caps.LastDartError;
    return true;
}

static inline uint8_t ClampU8(int v)
{
    return (v < 0) ? 0u : (v > 255) ? 255u : static_cast<uint8_t>(v);
}

static void ConvertNv12OrP010ToBgra(const uint8_t *src, uint32_t w, uint32_t h, bool isP010,
                                    std::vector<uint8_t> &bgra)
{
    bgra.resize(static_cast<size_t>(w) * h * 4u);
    size_t rowBytes = static_cast<size_t>(w) * (isP010 ? 2u : 1u);
    const uint8_t *yPlane = src;
    const uint8_t *uvPlane = src + rowBytes * h;

    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *dst = bgra.data() + static_cast<size_t>(y) * w * 4u;
        const uint8_t *yRow = yPlane + static_cast<size_t>(y) * rowBytes;
        const uint8_t *uvRow = uvPlane + static_cast<size_t>(y >> 1) * rowBytes;

        for (uint32_t x = 0; x < w; ++x) {
            int Y, U, V;
            if (isP010) {
                uint16_t y16 = reinterpret_cast<const uint16_t *>(yRow)[x];
                uint32_t c = x & ~1u;
                uint16_t u16 = reinterpret_cast<const uint16_t *>(uvRow)[c];
                uint16_t v16 = reinterpret_cast<const uint16_t *>(uvRow)[c + 1u];
                Y = static_cast<int>(y16 >> 8);
                U = static_cast<int>(u16 >> 8);
                V = static_cast<int>(v16 >> 8);
            } else {
                Y = yRow[x];
                uint32_t c = x & ~1u;
                U = uvRow[c];
                V = uvRow[c + 1u];
            }
            /* BT.709 limited-range to BGRA32 */
            int C = Y - 16;
            if (C < 0) C = 0;
            int D = U - 128;
            int E = V - 128;
            int R = (298 * C + 459 * E + 128) >> 8;
            int G = (298 * C - 55 * D - 136 * E + 128) >> 8;
            int B = (298 * C + 516 * D + 128) >> 8;
            dst[x * 4u + 0u] = ClampU8(B);
            dst[x * 4u + 1u] = ClampU8(G);
            dst[x * 4u + 2u] = ClampU8(R);
            dst[x * 4u + 3u] = 255u;
        }
    }
}

static bool g_quit = false;

static LRESULT CALLBACK PlayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_CLOSE || msg == WM_DESTROY || (msg == WM_KEYDOWN && wp == VK_ESCAPE)) {
        g_quit = true;
        if (msg == WM_DESTROY) PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static const char *SubtypeLabel(const GUID &sub)
{
    if (IsEqualGUID(sub, MFVideoFormat_H264)) return "H264";
    if (IsEqualGUID(sub, PLAY_MFVideoFormat_HEVC)) return "HEVC";
    if (IsEqualGUID(sub, MFVideoFormat_VP90)) return "VP90";
    if (IsEqualGUID(sub, MFVideoFormat_NV12)) return "NV12";
    if (IsEqualGUID(sub, PLAY_MFVideoFormat_P010)) return "P010";
    if (IsEqualGUID(sub, MFVideoFormat_IYUV)) return "IYUV";
    return "OTHER";
}

static HRESULT NegotiateOutputType(IMFTransform *mft, bool &outIsP010, UINT32 &outW, UINT32 &outH)
{
    IMFMediaType *outType = nullptr;
    HRESULT hr = mft->GetOutputAvailableType(0, 0, &outType);
    if (FAILED(hr))
        return hr;
    GUID sub{};
    outType->GetGUID(MF_MT_SUBTYPE, &sub);
    outIsP010 = IsEqualGUID(sub, PLAY_MFVideoFormat_P010);
    MFGetAttributeSize(outType, MF_MT_FRAME_SIZE, &outW, &outH);
    hr = mft->SetOutputType(0, outType, 0);
    outType->Release();
    return hr;
}

int main(int argc, char **argv)
{
    const char *inPath = nullptr;
    bool benchmark = false;
    uint32_t maxFrames = 0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--benchmark") == 0) benchmark = true;
        else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) maxFrames = static_cast<uint32_t>(strtoul(argv[++i], nullptr, 10));
        else if (!inPath && argv[i][0] != '-') inPath = argv[i];
        else {
            fprintf(stderr, "Usage: %s <video.mp4|.mkv|.webm|.mov> [--benchmark] [--frames N]\n", argv[0]);
            return 1;
        }
    }
    if (!inPath) {
        fprintf(stderr, "ERROR: specify input video file\n");
        return 1;
    }

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);

    wchar_t wpath[MAX_PATH]{};
    MultiByteToWideChar(CP_UTF8, 0, inPath, -1, wpath, MAX_PATH);

    IMFAttributes *srAttrs = nullptr;
    MFCreateAttributes(&srAttrs, 2);
    srAttrs->SetUINT32(MF_SOURCE_READER_DISABLE_DXVA, TRUE);

    IMFSourceReader *reader = nullptr;
    HRESULT hr = MFCreateSourceReaderFromURL(wpath, srAttrs, &reader);
    if (srAttrs) srAttrs->Release();
    if (FAILED(hr)) {
        fprintf(stderr, "ERROR: MFCreateSourceReaderFromURL(%s) failed hr=0x%08lx\n",
                inPath, (unsigned long)hr);
        MFShutdown();
        CoUninitialize();
        return 2;
    }

    reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);

    IMFMediaType *inType = nullptr;
    hr = reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &inType);
    if (FAILED(hr)) {
        fprintf(stderr, "ERROR: GetNativeMediaType failed hr=0x%08lx\n", (unsigned long)hr);
        reader->Release();
        MFShutdown();
        CoUninitialize();
        return 2;
    }

    GUID inSub{};
    UINT32 srcW = 0, srcH = 0;
    inType->GetGUID(MF_MT_SUBTYPE, &inSub);
    MFGetAttributeSize(inType, MF_MT_FRAME_SIZE, &srcW, &srcH);

    MFT_REGISTER_TYPE_INFO inReg = { MFMediaType_Video, inSub };
    IMFActivate **acts = nullptr;
    UINT32 actCount = 0;
    hr = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER,
                   MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                   &inReg, nullptr, &acts, &actCount);
    if (FAILED(hr) || actCount == 0u) {
        fprintf(stderr, "ERROR: no hardware decoder MFT for %s (hr=0x%08lx count=%u)\n",
                SubtypeLabel(inSub), (unsigned long)hr, actCount);
        inType->Release();
        reader->Release();
        MFShutdown();
        CoUninitialize();
        return 3;
    }

    LPWSTR mftName = nullptr;
    UINT32 mftNameLen = 0;
    acts[0]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &mftName, &mftNameLen);
    printf("AVD_PLAY: file=%s codec=%s %ux%u mft='%ls'\n",
           inPath, SubtypeLabel(inSub), srcW, srcH, mftName ? mftName : L"(unknown)");
    if (mftName) CoTaskMemFree(mftName);

    IMFTransform *mft = nullptr;
    hr = acts[0]->ActivateObject(IID_IMFTransform, reinterpret_cast<void **>(&mft));
    for (UINT32 i = 0; i < actCount; ++i) acts[i]->Release();
    CoTaskMemFree(acts);
    if (FAILED(hr) || !mft) {
        fprintf(stderr, "ERROR: ActivateObject failed hr=0x%08lx\n", (unsigned long)hr);
        inType->Release();
        reader->Release();
        MFShutdown();
        CoUninitialize();
        return 3;
    }

    IMFAttributes *mftAttrs = nullptr;
    if (SUCCEEDED(mft->GetAttributes(&mftAttrs))) {
        mftAttrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        mftAttrs->Release();
    }

    hr = mft->SetInputType(0, inType, 0);
    inType->Release();
    if (FAILED(hr)) {
        fprintf(stderr, "ERROR: MFT SetInputType failed hr=0x%08lx\n", (unsigned long)hr);
        mft->Release();
        reader->Release();
        MFShutdown();
        CoUninitialize();
        return 4;
    }

    bool outIsP010 = false;
    UINT32 outW = srcW, outH = srcH;
    hr = NegotiateOutputType(mft, outIsP010, outW, outH);
    if (FAILED(hr)) {
        fprintf(stderr, "ERROR: MFT SetOutputType failed hr=0x%08lx\n", (unsigned long)hr);
        mft->Release();
        reader->Release();
        MFShutdown();
        CoUninitialize();
        return 4;
    }

    IMFMediaEventGenerator *meg = nullptr;
    hr = mft->QueryInterface(IID_IMFMediaEventGenerator, reinterpret_cast<void **>(&meg));
    if (FAILED(hr)) {
        fprintf(stderr, "ERROR: QueryInterface(IMFMediaEventGenerator) failed hr=0x%08lx\n", (unsigned long)hr);
        mft->Release();
        reader->Release();
        MFShutdown();
        CoUninitialize();
        return 4;
    }

    HWND hwnd = nullptr;
    HDC hdc = nullptr;
    if (!benchmark) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = PlayWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"AuroraAvdPlay";
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        RegisterClassW(&wc);
        RECT rc = { 0, 0, static_cast<LONG>(outW ? outW : 1280u), static_cast<LONG>(outH ? outH : 720u) };
        AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
        hwnd = CreateWindowW(wc.lpszClassName, L"Apple Silicon Hardware Video Player (AVD)",
                             WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                             CW_USEDEFAULT, CW_USEDEFAULT,
                             rc.right - rc.left, rc.bottom - rc.top,
                             nullptr, nullptr, wc.hInstance, nullptr);
        hdc = GetDC(hwnd);
    }

    uint64_t avdBefore = 0, avdAfter = 0;
    uint32_t dartErr = 0;
    QueryAvdStats(&avdBefore, nullptr);

    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    bool eof = false;
    bool sentDrain = false;
    uint32_t frames = 0;
    LONGLONG firstPts = -1;
    std::vector<uint8_t> bgra;

    while (!g_quit) {
        if (hwnd) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (g_quit) break;
        }

        IMFMediaEvent *ev = nullptr;
        hr = meg->GetEvent(0, &ev);
        if (FAILED(hr)) break;
        MediaEventType met = MEUnknown;
        ev->GetType(&met);
        ev->Release();

        if (met == METransformNeedInput) {
            if (!eof && (maxFrames == 0u || frames < maxFrames)) {
                DWORD flags = 0;
                LONGLONG ts = 0;
                IMFSample *samp = nullptr;
                hr = reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                        nullptr, &flags, &ts, &samp);
                if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
                    if (samp) samp->Release();
                    eof = true;
                    sentDrain = true;
                    mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
                } else if (samp) {
                    hr = mft->ProcessInput(0, samp, 0);
                    samp->Release();
                    if (FAILED(hr)) {
                        fprintf(stderr, "ERROR: ProcessInput failed hr=0x%08lx\n", (unsigned long)hr);
                        break;
                    }
                }
            } else if (!sentDrain) {
                sentDrain = true;
                mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
            }
        } else if (met == METransformHaveOutput) {
            MFT_OUTPUT_DATA_BUFFER odb{};
            DWORD status = 0;
            hr = mft->ProcessOutput(0, 1, &odb, &status);
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                hr = NegotiateOutputType(mft, outIsP010, outW, outH);
                if (FAILED(hr)) {
                    fprintf(stderr, "ERROR: renegotiate output failed hr=0x%08lx\n", (unsigned long)hr);
                    break;
                }
                continue;
            }
            if (FAILED(hr) || !odb.pSample) {
                fprintf(stderr, "ERROR: ProcessOutput failed hr=0x%08lx\n", (unsigned long)hr);
                break;
            }

            if (hwnd && hdc && outW > 0 && outH > 0) {
                LONGLONG pts = 0;
                if (SUCCEEDED(odb.pSample->GetSampleTime(&pts))) {
                    if (firstPts < 0) firstPts = pts;
                    LARGE_INTEGER now;
                    QueryPerformanceCounter(&now);
                    double elapsedMs = (double)(now.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
                    double targetMs = (double)(pts - firstPts) / 10000.0;
                    if (targetMs > elapsedMs + 2.0 && targetMs - elapsedMs < 500.0)
                        Sleep(static_cast<DWORD>(targetMs - elapsedMs));
                }
                IMFMediaBuffer *mb = nullptr;
                if (SUCCEEDED(odb.pSample->ConvertToContiguousBuffer(&mb))) {
                    BYTE *p = nullptr;
                    DWORD len = 0;
                    if (SUCCEEDED(mb->Lock(&p, nullptr, &len))) {
                        size_t need = static_cast<size_t>(outW) * outH * (outIsP010 ? 6u : 3u) / 2u;
                        if (len >= need) {
                            ConvertNv12OrP010ToBgra(p, outW, outH, outIsP010, bgra);
                            BITMAPINFO bi{};
                            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                            bi.bmiHeader.biWidth = static_cast<LONG>(outW);
                            bi.bmiHeader.biHeight = -static_cast<LONG>(outH);
                            bi.bmiHeader.biPlanes = 1;
                            bi.bmiHeader.biBitCount = 32;
                            bi.bmiHeader.biCompression = BI_RGB;
                            RECT cr{};
                            GetClientRect(hwnd, &cr);
                            StretchDIBits(hdc, 0, 0, cr.right, cr.bottom,
                                          0, 0, outW, outH, bgra.data(), &bi,
                                          DIB_RGB_COLORS, SRCCOPY);
                        }
                        mb->Unlock();
                    }
                    mb->Release();
                }
            }
            odb.pSample->Release();
            frames++;
            if (maxFrames > 0u && frames >= maxFrames && !sentDrain) {
                sentDrain = true;
                mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
            }
        } else if (met == METransformDrainComplete) {
            break;
        }
    }

    QueryPerformanceCounter(&t1);
    double wallMs = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
    double wallFps = (wallMs > 0.0) ? ((double)frames * 1000.0 / wallMs) : 0.0;

    if (hdc) ReleaseDC(hwnd, hdc);
    if (hwnd) DestroyWindow(hwnd);
    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    meg->Release();
    mft->Release();
    reader->Release();

    QueryAvdStats(&avdAfter, &dartErr);
    uint64_t avdDelta = (avdAfter >= avdBefore) ? (avdAfter - avdBefore) : 0;
    printf("AVD_PLAY_DONE: fmt=%s size=%ux%u frames=%u wall_ms=%.2f wall_fps=%.1f avd_delta=%llu dart_err=0x%x\n",
           outIsP010 ? "P010" : "NV12", outW, outH, frames, wallMs, wallFps,
           (unsigned long long)avdDelta, dartErr);

    MFShutdown();
    CoUninitialize();
    return (frames > 0u && avdDelta > 0u && dartErr == 0u) ? 0 : 5;
}
