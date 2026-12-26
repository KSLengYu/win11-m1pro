/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * mft-decode-test.cpp - Offline (--direct) and registered/MP4 E2E verifier
 * for AuroraVideoDecMft.dll backed by AppleAvd.sys.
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

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "avd_h264_bitstream.h"
#include "avd_hevc_bitstream.h"
#include "AppleAvdIoctl.h"
#include "tools/AvdWddmUtil.h"

DEFINE_GUID(TEST_CLSID_AuroraAvdH264Decoder,
    0xa5d81420, 0x4832, 0x4634, 0x80, 0x01, 0x41, 0x55, 0x52, 0x4f, 0x52, 0x41);

DEFINE_GUID(TEST_CLSID_AuroraAvdHevcDecoder,
    0xa5d81420, 0x4845, 0x5643, 0x80, 0x02, 0x41, 0x55, 0x52, 0x4f, 0x52, 0x41);

DEFINE_GUID(TEST_MFVideoFormat_HEVC,
    0x43564548, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

typedef HRESULT (WINAPI *PFN_DllGetClassObject)(REFCLSID, REFIID, LPVOID *);

static bool QueryAvdFramesDecoded(uint64_t *outDecoded, uint32_t *outDartErr)
{
    HANDLE h = CreateFileA(APPLE_AVD_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    AVD_CAPS_OUT caps{};
    DWORD br = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_AVD_GET_CAPS, nullptr, 0, &caps, sizeof(caps), &br, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    if (outDecoded) *outDecoded = caps.FramesDecoded;
    if (outDartErr) *outDartErr = caps.LastDartError;
    return true;
}

static std::vector<uint8_t> ReadFileAll(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return {};
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return {}; }
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (fread(buf.data(), 1, static_cast<size_t>(sz), f) != static_cast<size_t>(sz))
        buf.clear();
    fclose(f);
    return buf;
}

/* Split an Annex-B elementary stream into access units (carrying inline SPS/PPS). */
static std::vector<std::vector<uint8_t>> SplitAnnexBAus(const std::vector<uint8_t> &data,
                                                        std::vector<uint8_t> &outSeqHdr)
{
    std::vector<std::vector<uint8_t>> aus;
    std::vector<uint8_t> pendingNonVcl;
    std::vector<uint8_t> curAu;
    bool curHasVcl = false;
    uint32_t cur = 0;
    struct avd_h264_nalu n;

    while (avd_h264_next_nalu_annexb(data.data(), static_cast<uint32_t>(data.size()), &cur, &n) == 1) {
        const uint8_t sc[4] = {0, 0, 0, 1};
        const uint8_t *np = data.data() + n.off;
        if (n.nal_unit_type == 7 || n.nal_unit_type == 8) {
            if (curHasVcl) {
                aus.push_back(std::move(curAu));
                curAu.clear();
                curHasVcl = false;
            }
            if (outSeqHdr.size() < 256u) {
                outSeqHdr.insert(outSeqHdr.end(), sc, sc + 4);
                outSeqHdr.insert(outSeqHdr.end(), np, np + n.len);
            }
            pendingNonVcl.insert(pendingNonVcl.end(), sc, sc + 4);
            pendingNonVcl.insert(pendingNonVcl.end(), np, np + n.len);
        } else if (n.nal_unit_type == 9) {
            if (curHasVcl) {
                aus.push_back(std::move(curAu));
                curAu.clear();
                curHasVcl = false;
            }
        } else if (n.nal_unit_type == 1 || n.nal_unit_type == 5) {
            bool firstMbZero = (n.len >= 2u) && ((np[1] & 0x80u) != 0u);
            if (firstMbZero && curHasVcl) {
                aus.push_back(std::move(curAu));
                curAu.clear();
                curHasVcl = false;
            }
            if (!pendingNonVcl.empty()) {
                curAu.insert(curAu.end(), pendingNonVcl.begin(), pendingNonVcl.end());
                pendingNonVcl.clear();
            }
            curAu.insert(curAu.end(), sc, sc + 4);
            curAu.insert(curAu.end(), np, np + n.len);
            curHasVcl = true;
        }
    }
    if (curHasVcl && !curAu.empty())
        aus.push_back(std::move(curAu));
    return aus;
}

static std::vector<std::vector<uint8_t>> SplitHevcAnnexBAus(const std::vector<uint8_t> &data,
                                                            std::vector<uint8_t> &outSeqHdr)
{
    std::vector<std::vector<uint8_t>> aus;
    std::vector<uint8_t> pendingNonVcl;
    std::vector<uint8_t> curAu;
    bool curHasVcl = false;
    uint32_t cap = 4096u;
    std::vector<struct avd_hevc_nalu> nals(cap);
    uint32_t count = 0u;
    while (avd_hevc_split_annexb(data.data(), static_cast<uint32_t>(data.size()),
                                 nals.data(), cap, &count) == AVD_HEVC_ERR_NOSPC &&
           cap < 65536u) {
        cap *= 2u;
        nals.resize(cap);
    }

    const uint8_t sc[4] = {0, 0, 0, 1};
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *np = data.data() + nals[i].off;
        uint32_t nlen = nals[i].len;
        uint8_t nut = nals[i].nal_unit_type;
        if (nut == AVD_HEVC_NAL_VPS || nut == AVD_HEVC_NAL_SPS || nut == AVD_HEVC_NAL_PPS) {
            if (curHasVcl) {
                aus.push_back(std::move(curAu));
                curAu.clear();
                curHasVcl = false;
            }
            if (outSeqHdr.size() < 512u) {
                outSeqHdr.insert(outSeqHdr.end(), sc, sc + 4);
                outSeqHdr.insert(outSeqHdr.end(), np, np + nlen);
            }
            pendingNonVcl.insert(pendingNonVcl.end(), sc, sc + 4);
            pendingNonVcl.insert(pendingNonVcl.end(), np, np + nlen);
        } else if (nut == AVD_HEVC_NAL_AUD) {
            if (curHasVcl) {
                aus.push_back(std::move(curAu));
                curAu.clear();
                curHasVcl = false;
            }
        } else if (nut <= 23u) {
            bool firstSlice = (nlen >= 3u) && ((np[2] & 0x80u) != 0u);
            if (firstSlice && curHasVcl) {
                aus.push_back(std::move(curAu));
                curAu.clear();
                curHasVcl = false;
            }
            if (!pendingNonVcl.empty()) {
                curAu.insert(curAu.end(), pendingNonVcl.begin(), pendingNonVcl.end());
                pendingNonVcl.clear();
            }
            curAu.insert(curAu.end(), sc, sc + 4);
            curAu.insert(curAu.end(), np, np + nlen);
            curHasVcl = true;
        }
    }
    if (curHasVcl && !curAu.empty())
        aus.push_back(std::move(curAu));
    return aus;
}

static HRESULT CreateMftDirect(const char *dllPath, bool isHevc, IMFTransform **ppMft, HMODULE *outMod)
{
    HMODULE mod = LoadLibraryA(dllPath);
    if (!mod) return HRESULT_FROM_WIN32(GetLastError());
    auto fn = reinterpret_cast<PFN_DllGetClassObject>(GetProcAddress(mod, "DllGetClassObject"));
    if (!fn) { FreeLibrary(mod); return E_FAIL; }
    IClassFactory *cf = nullptr;
    REFCLSID clsid = isHevc ? TEST_CLSID_AuroraAvdHevcDecoder : TEST_CLSID_AuroraAvdH264Decoder;
    HRESULT hr = fn(clsid, IID_IClassFactory, reinterpret_cast<void **>(&cf));
    if (FAILED(hr)) { FreeLibrary(mod); return hr; }
    hr = cf->CreateInstance(nullptr, IID_IMFTransform, reinterpret_cast<void **>(ppMft));
    cf->Release();
    if (FAILED(hr)) { FreeLibrary(mod); return hr; }
    *outMod = mod;
    return S_OK;
}

static HRESULT CreateMftRegistered(bool isHevc, IMFTransform **ppMft)
{
    MFT_REGISTER_TYPE_INFO inInfo = { MFMediaType_Video, isHevc ? TEST_MFVideoFormat_HEVC : MFVideoFormat_H264 };
    MFT_REGISTER_TYPE_INFO outInfo = { MFMediaType_Video, MFVideoFormat_NV12 };
    IMFActivate **activates = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER,
                           MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                           &inInfo, &outInfo, &activates, &count);
    printf("MFT_ENUM(%s_DEC_HW): hr=0x%08lx count=%u\n",
           isHevc ? "HEVC" : "H264", (unsigned long)hr, count);
    if (FAILED(hr) || count == 0u) return E_FAIL;

    for (UINT32 i = 0; i < count; ++i) {
        LPWSTR name = nullptr;
        UINT32 nlen = 0;
        if (SUCCEEDED(activates[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &nlen))) {
            printf("  [%u] '%ls'\n", i, name);
            CoTaskMemFree(name);
        }
    }

    hr = activates[0]->ActivateObject(IID_IMFTransform, reinterpret_cast<void **>(ppMft));
    for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
    CoTaskMemFree(activates);
    return hr;
}

static int RunNegativeTests(IMFTransform *mft, bool isHevc)
{
    /* 1. Unsupported subtype (MPEG2) must fail */
    IMFMediaType *bad = nullptr;
    MFCreateMediaType(&bad);
    bad->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    bad->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_MPEG2);
    HRESULT hr1 = mft->SetInputType(0, bad, MFT_SET_TYPE_TEST_ONLY);
    bad->Release();

    /* 2. 10-bit profile must fail (H.264 High 10=110, HEVC Main 10=2) */
    MFCreateMediaType(&bad);
    bad->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    bad->SetGUID(MF_MT_SUBTYPE, isHevc ? TEST_MFVideoFormat_HEVC : MFVideoFormat_H264);
    bad->SetUINT32(MF_MT_MPEG2_PROFILE, isHevc ? 2u : 110u);
    HRESULT hr2 = mft->SetInputType(0, bad, MFT_SET_TYPE_TEST_ONLY);
    bad->Release();

    /* 3. Oversized dimensions (>4096) must fail */
    MFCreateMediaType(&bad);
    bad->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    bad->SetGUID(MF_MT_SUBTYPE, isHevc ? TEST_MFVideoFormat_HEVC : MFVideoFormat_H264);
    MFSetAttributeSize(bad, MF_MT_FRAME_SIZE, 7680u, 4320u);
    HRESULT hr3 = mft->SetInputType(0, bad, MFT_SET_TYPE_TEST_ONLY);
    bad->Release();

    printf("NEG_TESTS: bad_subtype=0x%08lx bad_profile=0x%08lx 8k=0x%08lx\n",
           (unsigned long)hr1, (unsigned long)hr2, (unsigned long)hr3);
    return (FAILED(hr1) && FAILED(hr2) && FAILED(hr3)) ? 0 : 1;
}

static int RunDecodeLoop(IMFTransform *mft, const std::vector<std::vector<uint8_t>> &aus,
                         FILE *fout, uint32_t *outFrames, uint32_t *outW, uint32_t *outH)
{
    IMFMediaEventGenerator *meg = nullptr;
    HRESULT hr = mft->QueryInterface(IID_IMFMediaEventGenerator, reinterpret_cast<void **>(&meg));
    if (FAILED(hr)) return 1;

    hr = mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    if (SUCCEEDED(hr)) hr = mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    if (FAILED(hr)) { meg->Release(); return 2; }

    size_t auIdx = 0;
    bool sentDrain = false;
    uint32_t gotFrames = 0;

    for (;;) {
        IMFMediaEvent *ev = nullptr;
        hr = meg->GetEvent(0, &ev);
        if (FAILED(hr)) { meg->Release(); return 3; }
        MediaEventType met = MEUnknown;
        ev->GetType(&met);
        ev->Release();

        if (met == METransformNeedInput) {
            if (auIdx < aus.size()) {
                const auto &au = aus[auIdx];
                IMFSample *samp = nullptr;
                IMFMediaBuffer *mb = nullptr;
                MFCreateSample(&samp);
                MFCreateMemoryBuffer(static_cast<DWORD>(au.size()), &mb);
                BYTE *p = nullptr;
                mb->Lock(&p, nullptr, nullptr);
                memcpy(p, au.data(), au.size());
                mb->Unlock();
                mb->SetCurrentLength(static_cast<DWORD>(au.size()));
                samp->AddBuffer(mb);
                samp->SetSampleTime(static_cast<LONGLONG>(auIdx) * 333333LL);
                samp->SetSampleDuration(333333LL);
                mb->Release();
                hr = mft->ProcessInput(0, samp, 0);
                samp->Release();
                auIdx++;
                if (FAILED(hr)) {
                    printf("FAIL: ProcessInput(%zu) hr=0x%08lx\n", auIdx - 1, (unsigned long)hr);
                    meg->Release();
                    return 4;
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
                IMFMediaType *newOut = nullptr;
                mft->GetOutputAvailableType(0, 0, &newOut);
                mft->SetOutputType(0, newOut, 0);
                MFGetAttributeSize(newOut, MF_MT_FRAME_SIZE, outW, outH);
                newOut->Release();
                continue;
            }
            if (FAILED(hr) || !odb.pSample) {
                printf("FAIL: ProcessOutput hr=0x%08lx\n", (unsigned long)hr);
                meg->Release();
                return 5;
            }
            if (fout) {
                IMFMediaBuffer *mb = nullptr;
                odb.pSample->ConvertToContiguousBuffer(&mb);
                BYTE *p = nullptr;
                DWORD len = 0;
                mb->Lock(&p, nullptr, &len);
                fwrite(p, 1, len, fout);
                mb->Unlock();
                mb->Release();
            }
            odb.pSample->Release();
            gotFrames++;
        } else if (met == METransformDrainComplete) {
            break;
        }
    }

    meg->Release();
    *outFrames = gotFrames;
    return 0;
}

static int RunMp4SourceReaderTest(const char *mp4Path, const char *outPath)
{
    wchar_t wpath[MAX_PATH]{};
    MultiByteToWideChar(CP_UTF8, 0, mp4Path, -1, wpath, MAX_PATH);

    IMFAttributes *attrs = nullptr;
    MFCreateAttributes(&attrs, 2);
    attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);

    IMFSourceReader *reader = nullptr;
    HRESULT hr = MFCreateSourceReaderFromURL(wpath, attrs, &reader);
    if (attrs) attrs->Release();
    if (FAILED(hr)) {
        printf("MP4_FAIL: MFCreateSourceReaderFromURL hr=0x%08lx\n", (unsigned long)hr);
        return 1;
    }

    IMFMediaType *nv12 = nullptr;
    MFCreateMediaType(&nv12);
    nv12->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    nv12->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    hr = reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, nv12);
    nv12->Release();
    if (FAILED(hr)) {
        printf("MP4_FAIL: SetCurrentMediaType(NV12) hr=0x%08lx\n", (unsigned long)hr);
        reader->Release();
        return 2;
    }

    IMFMediaType *cur = nullptr;
    UINT32 w = 0, h = 0;
    reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur);
    MFGetAttributeSize(cur, MF_MT_FRAME_SIZE, &w, &h);
    cur->Release();

    uint64_t avdBefore = 0, avdAfter = 0;
    uint32_t dartErr = 0;
    QueryAvdFramesDecoded(&avdBefore, nullptr);

    FILE *fout = outPath ? fopen(outPath, "wb") : nullptr;
    uint32_t frames = 0;
    for (;;) {
        DWORD flags = 0;
        LONGLONG ts = 0;
        IMFSample *samp = nullptr;
        hr = reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &samp);
        if (FAILED(hr)) break;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            if (samp) samp->Release();
            break;
        }
        if (samp) {
            if (fout && w > 0 && h > 0) {
                IMFMediaBuffer *mb = nullptr;
                samp->ConvertToContiguousBuffer(&mb);
                BYTE *p = nullptr;
                DWORD len = 0;
                mb->Lock(&p, nullptr, &len);
                DWORD expect = w * h * 3u / 2u;
                fwrite(p, 1, (len < expect) ? len : expect, fout);
                mb->Unlock();
                mb->Release();
            }
            samp->Release();
            frames++;
        }
    }
    if (fout) fclose(fout);
    reader->Release();

    QueryAvdFramesDecoded(&avdAfter, &dartErr);
    printf("MP4_READER: %s %ux%u frames=%u avd_delta=%llu dart_err=0x%x\n",
           mp4Path, w, h, frames, (unsigned long long)(avdAfter - avdBefore), dartErr);
    return (frames > 0u && dartErr == 0u) ? 0 : 3;
}

int main(int argc, char **argv)
{
    const char *directDll = nullptr;
    const char *inPath = nullptr;
    const char *outPath = nullptr;
    const char *mp4Path = nullptr;
    bool registered = false;
    bool isHevc = false;
    bool testNeg = false;
    bool testFlush = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--direct") == 0 && i + 1 < argc) directDll = argv[++i];
        else if (strcmp(argv[i], "--registered") == 0) registered = true;
        else if (strcmp(argv[i], "--hevc") == 0) isHevc = true;
        else if (strcmp(argv[i], "--in") == 0 && i + 1 < argc) inPath = argv[++i];
        else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) outPath = argv[++i];
        else if (strcmp(argv[i], "--mp4") == 0 && i + 1 < argc) mp4Path = argv[++i];
        else if (strcmp(argv[i], "--test-negative") == 0) testNeg = true;
        else if (strcmp(argv[i], "--test-flush") == 0) testFlush = true;
    }

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);

    if (mp4Path) {
        int rc = RunMp4SourceReaderTest(mp4Path, outPath);
        MFShutdown();
        CoUninitialize();
        return rc;
    }

    if (!inPath || (!directDll && !registered)) {
        fprintf(stderr, "Usage: %s (--direct dll | --registered) [--hevc] --in file.h264|h265 [--out file.nv12] [--test-negative] [--test-flush]\n"
                        "       %s --mp4 file.mp4 [--out file.nv12]\n", argv[0], argv[0]);
        return 1;
    }

    auto data = ReadFileAll(inPath);
    if (data.empty()) {
        fprintf(stderr, "ERROR: cannot read %s\n", inPath);
        return 1;
    }
    std::vector<uint8_t> seqHdr;
    auto aus = isHevc ? SplitHevcAnnexBAus(data, seqHdr) : SplitAnnexBAus(data, seqHdr);
    printf("INPUT: %s codec=%s bytes=%zu aus=%zu seq_hdr=%zu\n",
           inPath, isHevc ? "HEVC" : "H264", data.size(), aus.size(), seqHdr.size());

    IMFTransform *mft = nullptr;
    HMODULE mod = nullptr;
    HRESULT hr = directDll ? CreateMftDirect(directDll, isHevc, &mft, &mod)
                           : CreateMftRegistered(isHevc, &mft);
    if (FAILED(hr) || !mft) {
        printf("FAIL: create MFT hr=0x%08lx\n", (unsigned long)hr);
        MFShutdown();
        CoUninitialize();
        return 2;
    }

    IMFAttributes *attrs = nullptr;
    if (SUCCEEDED(mft->GetAttributes(&attrs))) {
        UINT32 async = 0;
        attrs->GetUINT32(MF_TRANSFORM_ASYNC, &async);
        attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
        printf("MFT_ATTRS: async=%u unlocked=1\n", async);
        attrs->Release();
    }

    if (testNeg && RunNegativeTests(mft, isHevc) != 0) {
        printf("FAIL: negative tests failed\n");
        mft->Release();
        MFShutdown();
        CoUninitialize();
        return 3;
    }

    IMFMediaType *inType = nullptr;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, isHevc ? TEST_MFVideoFormat_HEVC : MFVideoFormat_H264);
    if (!seqHdr.empty())
        inType->SetBlob(MF_MT_MPEG_SEQUENCE_HEADER, seqHdr.data(), static_cast<UINT32>(seqHdr.size()));
    hr = mft->SetInputType(0, inType, 0);
    inType->Release();
    if (FAILED(hr)) {
        printf("FAIL: SetInputType hr=0x%08lx\n", (unsigned long)hr);
        mft->Release();
        return 4;
    }

    IMFMediaType *outType = nullptr;
    hr = mft->GetOutputAvailableType(0, 0, &outType);
    UINT32 w = 0, h = 0;
    if (SUCCEEDED(hr)) {
        MFGetAttributeSize(outType, MF_MT_FRAME_SIZE, &w, &h);
        hr = mft->SetOutputType(0, outType, 0);
        outType->Release();
    }
    if (FAILED(hr)) {
        printf("FAIL: SetOutputType hr=0x%08lx\n", (unsigned long)hr);
        mft->Release();
        return 4;
    }
    printf("MFT_TYPES_OK: NV12 %ux%u\n", w, h);

    uint64_t avdBefore = 0, avdAfter = 0;
    uint32_t dartErr = 0;
    QueryAvdFramesDecoded(&avdBefore, nullptr);

    FILE *fout = outPath ? fopen(outPath, "wb") : nullptr;
    uint32_t frames = 0;
    int rc = RunDecodeLoop(mft, aus, fout, &frames, &w, &h);
    if (fout) fclose(fout);

    QueryAvdFramesDecoded(&avdAfter, &dartErr);
    printf("MFT_DEC: rc=%d frames=%u/%zu %ux%u avd_delta=%llu dart_err=0x%x\n",
           rc, frames, aus.size(), w, h,
           (unsigned long long)(avdAfter - avdBefore), dartErr);

    if (rc == 0 && testFlush) {
        mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        uint32_t frames2 = 0;
        int rc2 = RunDecodeLoop(mft, aus, nullptr, &frames2, &w, &h);
        printf("MFT_FLUSH_REDECODE: rc=%d frames=%u/%zu\n", rc2, frames2, aus.size());
        if (rc2 != 0 || frames2 != aus.size()) rc = 6;
    }

    mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
    mft->Release();
    if (mod) FreeLibrary(mod);
    MFShutdown();
    CoUninitialize();
    return (rc == 0 && frames == aus.size() && dartErr == 0u) ? 0 : 5;
}
