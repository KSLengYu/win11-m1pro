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
#include "avd_vp9_bitstream.h"
#include "AppleAvdIoctl.h"
#include "tools/AvdWddmUtil.h"

enum class TestCodec { H264, Hevc, Vp9 };

DEFINE_GUID(TEST_CLSID_AuroraAvdH264Decoder,
    0xa5d81420, 0x4832, 0x4634, 0x80, 0x01, 0x41, 0x55, 0x52, 0x4f, 0x52, 0x41);

DEFINE_GUID(TEST_CLSID_AuroraAvdHevcDecoder,
    0xa5d81420, 0x4845, 0x5643, 0x80, 0x02, 0x41, 0x55, 0x52, 0x4f, 0x52, 0x41);

DEFINE_GUID(TEST_CLSID_AuroraAvdVp9Decoder,
    0xa5d81420, 0x5650, 0x3930, 0x80, 0x03, 0x41, 0x55, 0x52, 0x4f, 0x52, 0x41);

DEFINE_GUID(TEST_MFVideoFormat_HEVC,
    0x43564548, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

DEFINE_GUID(TEST_MFVideoFormat_P010,
    0x30313050, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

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

static std::vector<std::vector<uint8_t>> SplitIvfPackets(const std::vector<uint8_t> &data,
                                                        uint32_t *outW, uint32_t *outH)
{
    std::vector<std::vector<uint8_t>> pkts;
    struct avd_vp9_ivf_header ih;
    if (avd_vp9_ivf_parse_header(data.data(), data.size(), &ih) != AVD_VP9_OK)
        return pkts;
    if (outW) *outW = ih.width;
    if (outH) *outH = ih.height;
    size_t pos = 32u;
    for (;;) {
        const uint8_t *p = nullptr;
        uint32_t sz = 0u;
        uint64_t pts = 0u;
        int rc = avd_vp9_ivf_next_frame(data.data(), data.size(), &pos, &p, &sz, &pts);
        if (rc <= 0) break;
        pkts.emplace_back(p, p + sz);
    }
    return pkts;
}

static void DumpMftCategory(const char *label, REFCLSID cat, REFGUID sub, bool isEnc, UINT32 flags, const char *flagLabel)
{
    MFT_REGISTER_TYPE_INFO inInfo = { MFMediaType_Video, isEnc ? MFVideoFormat_NV12 : sub };
    MFT_REGISTER_TYPE_INFO outInfo = { MFMediaType_Video, isEnc ? sub : MFVideoFormat_NV12 };
    IMFActivate **acts = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(cat, flags, &inInfo, &outInfo, &acts, &count);
    printf("ENUM %s [%s]: hr=0x%08lx count=%u\n", label, flagLabel, (unsigned long)hr, count);
    if (SUCCEEDED(hr)) {
        for (UINT32 i = 0; i < count; ++i) {
            LPWSTR name = nullptr;
            UINT32 nlen = 0;
            CLSID clsid{};
            acts[i]->GetGUID(MFT_TRANSFORM_CLSID_Attribute, &clsid);
            LPOLESTR cs = nullptr;
            StringFromCLSID(clsid, &cs);
            UINT32 merit = 0;
            acts[i]->GetUINT32(MFT_CODEC_MERIT_Attribute, &merit);
            if (SUCCEEDED(acts[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &nlen))) {
                printf("  [%u] '%ls' clsid=%ls merit=%u\n", i, name, cs ? cs : L"?", merit);
                CoTaskMemFree(name);
            } else {
                printf("  [%u] (unnamed) clsid=%ls merit=%u\n", i, cs ? cs : L"?", merit);
            }
            if (cs) CoTaskMemFree(cs);
            acts[i]->Release();
        }
        CoTaskMemFree(acts);
    }
}

static void RunMftEnumAudit()
{
    const UINT32 hwFlags = MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER;
    const UINT32 allFlags = MFT_ENUM_FLAG_ALL | MFT_ENUM_FLAG_SORTANDFILTER;
    DumpMftCategory("H264_DEC", MFT_CATEGORY_VIDEO_DECODER, MFVideoFormat_H264, false, hwFlags, "HW");
    DumpMftCategory("H264_DEC", MFT_CATEGORY_VIDEO_DECODER, MFVideoFormat_H264, false, allFlags, "ALL");
    DumpMftCategory("HEVC_DEC", MFT_CATEGORY_VIDEO_DECODER, TEST_MFVideoFormat_HEVC, false, hwFlags, "HW");
    DumpMftCategory("HEVC_DEC", MFT_CATEGORY_VIDEO_DECODER, TEST_MFVideoFormat_HEVC, false, allFlags, "ALL");
    DumpMftCategory("VP90_DEC", MFT_CATEGORY_VIDEO_DECODER, MFVideoFormat_VP90, false, hwFlags, "HW");
    DumpMftCategory("VP90_DEC", MFT_CATEGORY_VIDEO_DECODER, MFVideoFormat_VP90, false, allFlags, "ALL");
    DumpMftCategory("H264_ENC", MFT_CATEGORY_VIDEO_ENCODER, MFVideoFormat_H264, true, hwFlags, "HW");
    DumpMftCategory("H264_ENC", MFT_CATEGORY_VIDEO_ENCODER, MFVideoFormat_H264, true, allFlags, "ALL");
    DumpMftCategory("HEVC_ENC", MFT_CATEGORY_VIDEO_ENCODER, TEST_MFVideoFormat_HEVC, true, hwFlags, "HW");
    DumpMftCategory("HEVC_ENC", MFT_CATEGORY_VIDEO_ENCODER, TEST_MFVideoFormat_HEVC, true, allFlags, "ALL");
}

static HRESULT CreateMftDirect(const char *dllPath, TestCodec codec, IMFTransform **ppMft, HMODULE *outMod)
{
    HMODULE mod = LoadLibraryA(dllPath);
    if (!mod) return HRESULT_FROM_WIN32(GetLastError());
    auto fn = reinterpret_cast<PFN_DllGetClassObject>(GetProcAddress(mod, "DllGetClassObject"));
    if (!fn) { FreeLibrary(mod); return E_FAIL; }
    IClassFactory *cf = nullptr;
    REFCLSID clsid = (codec == TestCodec::Hevc) ? TEST_CLSID_AuroraAvdHevcDecoder
                   : (codec == TestCodec::Vp9)  ? TEST_CLSID_AuroraAvdVp9Decoder
                                                : TEST_CLSID_AuroraAvdH264Decoder;
    HRESULT hr = fn(clsid, IID_IClassFactory, reinterpret_cast<void **>(&cf));
    if (FAILED(hr)) { FreeLibrary(mod); return hr; }
    hr = cf->CreateInstance(nullptr, IID_IMFTransform, reinterpret_cast<void **>(ppMft));
    cf->Release();
    if (FAILED(hr)) { FreeLibrary(mod); return hr; }
    *outMod = mod;
    return S_OK;
}

static HRESULT CreateMftRegistered(TestCodec codec, IMFTransform **ppMft)
{
    REFGUID sub = (codec == TestCodec::Hevc) ? TEST_MFVideoFormat_HEVC
                : (codec == TestCodec::Vp9)  ? MFVideoFormat_VP90
                                             : MFVideoFormat_H264;
    const char *label = (codec == TestCodec::Hevc) ? "HEVC"
                      : (codec == TestCodec::Vp9)  ? "VP9" : "H264";
    MFT_REGISTER_TYPE_INFO inInfo = { MFMediaType_Video, sub };
    MFT_REGISTER_TYPE_INFO outInfo = { MFMediaType_Video, MFVideoFormat_NV12 };
    IMFActivate **activates = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER,
                           MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                           &inInfo, &outInfo, &activates, &count);
    printf("MFT_ENUM(%s_DEC_HW): hr=0x%08lx count=%u\n",
           label, (unsigned long)hr, count);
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

static int RunNegativeTests(IMFTransform *mft, TestCodec codec)
{
    REFGUID sub = (codec == TestCodec::Hevc) ? TEST_MFVideoFormat_HEVC
                : (codec == TestCodec::Vp9)  ? MFVideoFormat_VP90
                                             : MFVideoFormat_H264;
    /* 1. Unsupported subtype (MPEG2) must fail */
    IMFMediaType *bad = nullptr;
    MFCreateMediaType(&bad);
    bad->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    bad->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_MPEG2);
    HRESULT hr1 = mft->SetInputType(0, bad, MFT_SET_TYPE_TEST_ONLY);
    bad->Release();

    /* 2. Unsupported profile must fail (H.264 High 10=110, HEVC RExt=4, VP9 Profile 1=1) */
    MFCreateMediaType(&bad);
    bad->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    bad->SetGUID(MF_MT_SUBTYPE, sub);
    bad->SetUINT32(MF_MT_MPEG2_PROFILE, (codec == TestCodec::H264) ? 110u :
                                        (codec == TestCodec::Hevc) ? 4u : 1u);
    HRESULT hr2 = mft->SetInputType(0, bad, MFT_SET_TYPE_TEST_ONLY);
    bad->Release();

    /* 3. Oversized dimensions (>4096) must fail */
    MFCreateMediaType(&bad);
    bad->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    bad->SetGUID(MF_MT_SUBTYPE, sub);
    MFSetAttributeSize(bad, MF_MT_FRAME_SIZE, 7680u, 4320u);
    HRESULT hr3 = mft->SetInputType(0, bad, MFT_SET_TYPE_TEST_ONLY);
    bad->Release();

    printf("NEG_TESTS: bad_subtype=0x%08lx bad_profile=0x%08lx 8k=0x%08lx\n",
           (unsigned long)hr1, (unsigned long)hr2, (unsigned long)hr3);
    return (FAILED(hr1) && FAILED(hr2) && FAILED(hr3)) ? 0 : 1;
}

struct RefCompare {
    FILE    *f = nullptr;
    bool     isP010 = false;
    uint32_t max_err = 0;
    uint64_t diff_bytes = 0;
    uint32_t mismatch_frames = 0;
    uint32_t compared_frames = 0;
    std::vector<uint8_t> buf;
};

static int RunDecodeLoop(IMFTransform *mft, const std::vector<std::vector<uint8_t>> &aus,
                         FILE *fout, RefCompare *ref, uint32_t *outFrames, uint32_t *outW, uint32_t *outH)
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
                GUID nsub{};
                newOut->GetGUID(MF_MT_SUBTYPE, &nsub);
                if (ref) ref->isP010 = IsEqualGUID(nsub, TEST_MFVideoFormat_P010);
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
            if (fout || (ref && ref->f)) {
                IMFMediaBuffer *mb = nullptr;
                odb.pSample->ConvertToContiguousBuffer(&mb);
                BYTE *p = nullptr;
                DWORD len = 0;
                mb->Lock(&p, nullptr, &len);
                if (fout)
                    fwrite(p, 1, len, fout);
                if (ref && ref->f) {
                    DWORD expect = ref->isP010 ? ((*outW) * (*outH) * 3u) : ((*outW) * (*outH) * 3u / 2u);
                    ref->buf.resize(expect);
                    if (len < expect || fread(ref->buf.data(), 1, expect, ref->f) != expect) {
                        ref->max_err = 255u;
                        ref->mismatch_frames++;
                    } else if (ref->isP010) {
                        uint32_t fmax = 0u;
                        const uint16_t *hp = reinterpret_cast<const uint16_t *>(p);
                        const uint16_t *gp = reinterpret_cast<const uint16_t *>(ref->buf.data());
                        DWORD nSamp = expect / 2u;
                        for (DWORD i = 0; i < nSamp; ++i) {
                            if (hp[i] != gp[i]) {
                                ref->diff_bytes++;
                                int hs = static_cast<int>(hp[i] >> 6);
                                int gs = static_cast<int>(gp[i] >> 6);
                                uint32_t d = static_cast<uint32_t>((hs >= gs) ? (hs - gs) : (gs - hs));
                                if (d > fmax) fmax = d;
                            }
                        }
                        if (fmax > ref->max_err) ref->max_err = fmax;
                        if (ref->diff_bytes > 0u && fmax == 0u) ref->mismatch_frames++;
                        else if (fmax > 0u) ref->mismatch_frames++;
                        ref->compared_frames++;
                    } else {
                        uint32_t fmax = 0u;
                        for (DWORD i = 0; i < expect; ++i) {
                            uint32_t d = (p[i] >= ref->buf[i]) ? (p[i] - ref->buf[i]) : (ref->buf[i] - p[i]);
                            if (d != 0u) {
                                ref->diff_bytes++;
                                if (d > fmax) fmax = d;
                            }
                        }
                        if (fmax > ref->max_err) ref->max_err = fmax;
                        if (fmax > 0u) ref->mismatch_frames++;
                        ref->compared_frames++;
                    }
                }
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
    const char *refPath = nullptr;
    const char *mp4Path = nullptr;
    bool registered = false;
    bool doEnum = false;
    TestCodec codec = TestCodec::H264;
    bool testNeg = false;
    bool testFlush = false;
    bool wantP010 = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--direct") == 0 && i + 1 < argc) directDll = argv[++i];
        else if (strcmp(argv[i], "--registered") == 0) registered = true;
        else if (strcmp(argv[i], "--hevc") == 0) codec = TestCodec::Hevc;
        else if (strcmp(argv[i], "--vp9") == 0) codec = TestCodec::Vp9;
        else if (strcmp(argv[i], "--p010") == 0) wantP010 = true;
        else if (strcmp(argv[i], "--enum") == 0) doEnum = true;
        else if (strcmp(argv[i], "--in") == 0 && i + 1 < argc) inPath = argv[++i];
        else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) outPath = argv[++i];
        else if (strcmp(argv[i], "--ref") == 0 && i + 1 < argc) refPath = argv[++i];
        else if (strcmp(argv[i], "--mp4") == 0 && i + 1 < argc) mp4Path = argv[++i];
        else if (strcmp(argv[i], "--test-negative") == 0) testNeg = true;
        else if (strcmp(argv[i], "--test-flush") == 0) testFlush = true;
    }

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);

    if (doEnum) {
        RunMftEnumAudit();
        MFShutdown();
        CoUninitialize();
        return 0;
    }

    if (mp4Path) {
        int rc = RunMp4SourceReaderTest(mp4Path, outPath);
        MFShutdown();
        CoUninitialize();
        return rc;
    }

    if (!inPath || (!directDll && !registered)) {
        fprintf(stderr, "Usage: %s (--direct dll | --registered) [--hevc|--vp9] --in file [--out file.nv12] [--ref ref.nv12] [--test-negative] [--test-flush]\n"
                        "       %s --mp4 file.mp4 [--out file.nv12]\n"
                        "       %s --enum\n", argv[0], argv[0], argv[0]);
        return 1;
    }

    auto data = ReadFileAll(inPath);
    if (data.empty()) {
        fprintf(stderr, "ERROR: cannot read %s\n", inPath);
        return 1;
    }
    std::vector<uint8_t> seqHdr;
    uint32_t ivfW = 0, ivfH = 0;
    auto aus = (codec == TestCodec::Hevc) ? SplitHevcAnnexBAus(data, seqHdr)
             : (codec == TestCodec::Vp9)  ? SplitIvfPackets(data, &ivfW, &ivfH)
                                          : SplitAnnexBAus(data, seqHdr);
    const char *cname = (codec == TestCodec::Hevc) ? "HEVC"
                      : (codec == TestCodec::Vp9)  ? "VP9" : "H264";
    printf("INPUT: %s codec=%s bytes=%zu aus=%zu seq_hdr=%zu\n",
           inPath, cname, data.size(), aus.size(), seqHdr.size());

    IMFTransform *mft = nullptr;
    HMODULE mod = nullptr;
    HRESULT hr = directDll ? CreateMftDirect(directDll, codec, &mft, &mod)
                           : CreateMftRegistered(codec, &mft);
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

    if (testNeg && RunNegativeTests(mft, codec) != 0) {
        printf("FAIL: negative tests failed\n");
        mft->Release();
        MFShutdown();
        CoUninitialize();
        return 3;
    }

    REFGUID inSub = (codec == TestCodec::Hevc) ? TEST_MFVideoFormat_HEVC
                  : (codec == TestCodec::Vp9)  ? MFVideoFormat_VP90
                                               : MFVideoFormat_H264;
    IMFMediaType *inType = nullptr;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    inType->SetGUID(MF_MT_SUBTYPE, inSub);
    if (codec == TestCodec::Vp9 && ivfW > 0 && ivfH > 0)
        MFSetAttributeSize(inType, MF_MT_FRAME_SIZE, ivfW, ivfH);
    if (wantP010 && (codec == TestCodec::Hevc || codec == TestCodec::Vp9))
        inType->SetUINT32(MF_MT_MPEG2_PROFILE, 2u);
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
    UINT32 w = 0, h = 0;
    bool gotP010 = false;
    if (wantP010) {
        for (DWORD idx = 0; idx < 4u; ++idx) {
            IMFMediaType *cand = nullptr;
            if (FAILED(mft->GetOutputAvailableType(0, idx, &cand))) break;
            GUID sub{};
            cand->GetGUID(MF_MT_SUBTYPE, &sub);
            if (IsEqualGUID(sub, TEST_MFVideoFormat_P010)) {
                outType = cand;
                gotP010 = true;
                break;
            }
            cand->Release();
        }
    }
    if (!outType)
        hr = mft->GetOutputAvailableType(0, 0, &outType);
    else
        hr = S_OK;
    if (SUCCEEDED(hr)) {
        GUID sub{};
        outType->GetGUID(MF_MT_SUBTYPE, &sub);
        gotP010 = IsEqualGUID(sub, TEST_MFVideoFormat_P010);
        MFGetAttributeSize(outType, MF_MT_FRAME_SIZE, &w, &h);
        hr = mft->SetOutputType(0, outType, 0);
        outType->Release();
    }
    if (FAILED(hr)) {
        printf("FAIL: SetOutputType hr=0x%08lx\n", (unsigned long)hr);
        mft->Release();
        return 4;
    }
    printf("MFT_TYPES_OK: %s %ux%u\n", gotP010 ? "P010" : "NV12", w, h);

    uint64_t avdBefore = 0, avdAfter = 0;
    uint32_t dartErr = 0;
    QueryAvdFramesDecoded(&avdBefore, nullptr);

    FILE *fout = outPath ? fopen(outPath, "wb") : nullptr;
    RefCompare refCmp;
    refCmp.isP010 = gotP010;
    if (refPath) {
        refCmp.f = fopen(refPath, "rb");
        if (!refCmp.f) {
            fprintf(stderr, "ERROR: cannot open ref %s\n", refPath);
            if (fout) fclose(fout);
            mft->Release();
            return 4;
        }
    }
    uint32_t frames = 0;
    int rc = RunDecodeLoop(mft, aus, fout, refCmp.f ? &refCmp : nullptr, &frames, &w, &h);
    if (fout) fclose(fout);
    if (refCmp.f) fclose(refCmp.f);

    QueryAvdFramesDecoded(&avdAfter, &dartErr);
    printf("MFT_DEC: rc=%d frames=%u/%zu %ux%u avd_delta=%llu dart_err=0x%x",
           rc, frames, aus.size(), w, h,
           (unsigned long long)(avdAfter - avdBefore), dartErr);
    if (refPath)
        printf(" ref_cmp=%u diff_bytes=%llu max_err=%u mismatch_frames=%u",
               refCmp.compared_frames, (unsigned long long)refCmp.diff_bytes,
               refCmp.max_err, refCmp.mismatch_frames);
    printf("\n");

    if (refPath && (refCmp.max_err > 0u || refCmp.mismatch_frames > 0u))
        rc = 7;

    if (rc == 0 && testFlush) {
        mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        uint32_t frames2 = 0;
        int rc2 = RunDecodeLoop(mft, aus, nullptr, nullptr, &frames2, &w, &h);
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
