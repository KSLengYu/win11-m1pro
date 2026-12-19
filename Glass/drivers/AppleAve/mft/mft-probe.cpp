/* SPDX-License-Identifier: MIT */
/* mft-probe.cpp - Enumerate registered Windows Media Foundation hardware video encoders. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <stdio.h>

DEFINE_GUID(PROBE_MFVideoFormat_HEVC,
    0x43564548, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71);

static void probe_one(const char *label, const GUID &sub, UINT32 flags)
{
    MFT_REGISTER_TYPE_INFO outType = { MFMediaType_Video, sub };
    IMFActivate **acts = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, nullptr, &outType, &acts, &count);
    printf("MFTEnumEx(%s, flags=0x%x): hr=0x%08lx count=%u\n", label, flags, (unsigned long)hr, count);
    if (SUCCEEDED(hr) && acts) {
        for (UINT32 i = 0; i < count; ++i) {
            wchar_t name[256] = {};
            acts[i]->GetString(MFT_FRIENDLY_NAME_Attribute, name, 256, nullptr);
            UINT32 mflags = 0;
            acts[i]->GetUINT32(MF_TRANSFORM_FLAGS_Attribute, &mflags);
            IMFTransform *mft = nullptr;
            HRESULT ahr = acts[i]->ActivateObject(IID_IMFTransform, (void **)&mft);
            printf("  [%u] '%ls' flags=0x%x activate=0x%08lx\n", i, name, mflags, (unsigned long)ahr);
            if (mft) mft->Release();
            acts[i]->Release();
        }
        CoTaskMemFree(acts);
    }
}

int main()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
    probe_one("H264_HW", MFVideoFormat_H264, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER);
    probe_one("HEVC_HW", PROBE_MFVideoFormat_HEVC, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER);
    probe_one("H264_ALL", MFVideoFormat_H264, MFT_ENUM_FLAG_ALL | MFT_ENUM_FLAG_SORTANDFILTER);
    probe_one("HEVC_ALL", PROBE_MFVideoFormat_HEVC, MFT_ENUM_FLAG_ALL | MFT_ENUM_FLAG_SORTANDFILTER);
    MFShutdown();
    CoUninitialize();
    return 0;
}
