/* SPDX-License-Identifier: MIT */
/*
 * dispext_ctl.c -- Diagnostic & root-device helper CLI for AppleDisplayExt & AppleTypeC.
 *
 * Usage:
 *   dispext_ctl.exe status              -- print AppleDisplayExt status & modes
 *   dispext_ctl.exe pattern [0..7]      -- render & swap SMPTE test pattern
 *   dispext_ctl.exe reconnect           -- trigger dcpext1 re-probe
 *   dispext_ctl.exe typec               -- print AppleTypeC port 1 DP state
 *   dispext_ctl.exe install-root <hwid> <inf_path> -- create root device & install INF
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <newdev.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <stdarg.h>
#include "AppleDisplayExtIoctl.h"
#include "../AppleTypeC/AppleTypeCIoctl.h"

int __cdecl printf(const char *fmt, ...)
{
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = wvsprintfA(buf, fmt, ap);
    va_end(ap);
    if (n > 0) {
        DWORD w = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), buf, (DWORD)n, &w, NULL);
    }
    return n;
}
#pragma function(memset)
void * __cdecl memset(void *dst, int val, size_t len)
{
    unsigned char *p = (unsigned char *)dst;
    while (len--) *p++ = (unsigned char)val;
    return dst;
}

static const char *StateName(uint32_t s)
{
    switch (s) {
    case APPLE_DISPEXT_STATE_INIT:       return "INIT";
    case APPLE_DISPEXT_STATE_RTKIT_UP:   return "RTKIT_UP";
    case APPLE_DISPEXT_STATE_DPTX_READY: return "DPTX_READY";
    case APPLE_DISPEXT_STATE_HPD_HIGH:   return "HPD_HIGH";
    case APPLE_DISPEXT_STATE_STREAMING:  return "STREAMING";
    case APPLE_DISPEXT_STATE_ERROR:      return "ERROR";
    default:                             return "UNKNOWN";
    }
}

static int DoStatus(void)
{
    HANDLE h = CreateFileA(APPLE_DISPEXT_WIN32_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("ERR: CreateFile(%s) failed: %lu\n", APPLE_DISPEXT_WIN32_DEVICE_NAME, GetLastError());
        return 1;
    }
    APPLE_DISPEXT_STATUS st;
    DWORD br = 0;
    memset(&st, 0, sizeof(st));
    if (!DeviceIoControl(h, IOCTL_APPLE_DISPEXT_GET_STATUS, NULL, 0, &st, sizeof(st), &br, NULL)) {
        printf("ERR: IOCTL_GET_STATUS failed: %lu\n", GetLastError());
        CloseHandle(h);
        return 1;
    }
    CloseHandle(h);

    printf("AppleDisplayExt v%u | State=%u (%s) | LastStep=%u | LastError=%d (0x%08X)\n",
           st.Version, st.State, StateName(st.State), st.LastStep, st.LastError, (uint32_t)st.LastError);
    printf("  Port=%u DpConn=%u Hpd=%u PowerOn=%u Link=%uMbps x%uLanes\n",
           st.PortIndex, st.DpConnected, st.Hpd, st.PowerOn, st.LinkRateMbps, st.ActiveLanes);
    printf("  Active=%ux%u@%uHz (stride=%u) SwapCount=%u DptxApCalls=%u\n",
           st.ActiveWidth, st.ActiveHeight, st.ActiveFps, st.ActiveStride, st.SwapCount, st.DptxApCallCount);
    printf("  RtkitEPs=0x%08X%08X FbIova[0]=0x%08X%08X FbIova[1]=0x%08X%08X\n",
           (uint32_t)(st.RtkitEndpointsMask >> 32), (uint32_t)st.RtkitEndpointsMask,
           (uint32_t)(st.FbIova[0] >> 32), (uint32_t)st.FbIova[0],
           (uint32_t)(st.FbIova[1] >> 32), (uint32_t)st.FbIova[1]);
    printf("  TimingModes=%u ColorModes=%u\n", st.TimingModeCount, st.ColorModeCount);
    for (uint32_t i = 0; i < st.TimingModeCount && i < APPLE_DISPEXT_MAX_MODES; i++) {
        printf("    [%2u] valid=%u %ux%u @ %u.%02u Hz [%s] pad=0x%08X\n",
               i, st.Modes[i].Valid, st.Modes[i].Width, st.Modes[i].Height,
               st.Modes[i].FpsInt, (st.Modes[i].FpsFrac * 100u) / 65536u,
               (st.Modes[i].Reserved[0] & APPLE_DISPEXT_TIMING_FLAG_SYNTHETIC) ? "synth" : "edid",
               st.Modes[i].Reserved[1]);
    }
    return 0;
}

static int DoEdid(void)
{
    HANDLE h = CreateFileA(APPLE_DISPEXT_WIN32_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("ERR: CreateFile(%s) failed: %lu\n", APPLE_DISPEXT_WIN32_DEVICE_NAME, GetLastError());
        return 1;
    }
    static APPLE_DISPEXT_EDID edid;
    DWORD br = 0;
    memset(&edid, 0, sizeof(edid));
    if (!DeviceIoControl(h, IOCTL_APPLE_DISPEXT_GET_EDID, NULL, 0, &edid, sizeof(edid), &br, NULL)) {
        printf("ERR: IOCTL_GET_EDID failed: %lu\n", GetLastError());
        CloseHandle(h);
        return 1;
    }
    CloseHandle(h);
    printf("EDID Length=%u\n", edid.Length);
    if (edid.Length < 128u) {
        uint32_t diag[8];
        for (uint32_t d = 0u; d < 8u; d++) {
            const uint8_t *p = edid.Data + d * 4u;
            diag[d] = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        }
        if (diag[0] == 0x47414944u) {
            printf("  DIAG stage=%u epRet=0x%08X epLen=%u maxSz=%u respRet=0x%08X usedSz=%u word0=0x%08X\n",
                   diag[1], diag[2], diag[3], diag[4], diag[5], diag[6], diag[7]);
        }
        return 0;
    }
    uint16_t mfgRaw = (uint16_t)(((uint16_t)edid.Data[8] << 8) | edid.Data[9]);
    char mfg[4];
    mfg[0] = (char)('@' + ((mfgRaw >> 10) & 0x1Fu));
    mfg[1] = (char)('@' + ((mfgRaw >> 5) & 0x1Fu));
    mfg[2] = (char)('@' + (mfgRaw & 0x1Fu));
    mfg[3] = '\0';
    uint16_t prod = (uint16_t)edid.Data[10] | ((uint16_t)edid.Data[11] << 8);
    printf("  Mfg=%s Product=0x%04X Size=%ucm x %ucm Blocks=%u\n",
           mfg, prod, (uint32_t)edid.Data[21], (uint32_t)edid.Data[22], (uint32_t)edid.Data[0x7E] + 1u);
    for (uint32_t off = 54u; off <= 108u; off += 18u) {
        if (edid.Data[off] == 0u && edid.Data[off + 1u] == 0u &&
            edid.Data[off + 2u] == 0u && edid.Data[off + 3u] == 0xFCu) {
            char name[14];
            uint32_t n = 0u;
            for (uint32_t j = 0u; j < 13u; j++) {
                uint8_t ch = edid.Data[off + 5u + j];
                if (ch == 0x0Au || ch == 0u) break;
                name[n++] = (ch >= 0x20u && ch < 0x7Fu) ? (char)ch : '?';
            }
            while (n > 0u && name[n - 1u] == ' ') n--;
            name[n] = '\0';
            printf("  Name='%s'\n", name);
            break;
        }
    }
    printf("  Hdr:");
    for (uint32_t i = 0u; i < 16u; i++) {
        printf(" %02X", edid.Data[i]);
    }
    printf("\n");
    return 0;
}

static int DoPerf(void)
{
    HANDLE h = CreateFileA(APPLE_DISPEXT_WIN32_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("ERR: CreateFile(%s) failed: %lu\n", APPLE_DISPEXT_WIN32_DEVICE_NAME, GetLastError());
        return 1;
    }
    APPLE_DISPEXT_PERF p;
    DWORD br = 0;
    memset(&p, 0, sizeof(p));
    if (!DeviceIoControl(h, IOCTL_APPLE_DISPEXT_GET_PERF, NULL, 0, &p, sizeof(p), &br, NULL)) {
        printf("ERR: IOCTL_GET_PERF failed: %lu\n", GetLastError());
        CloseHandle(h);
        return 1;
    }
    CloseHandle(h);

    uint32_t avgCopy = p.TotalFrames ? (uint32_t)(p.CopyUsTotal / p.TotalFrames) : 0u;
    uint32_t swapDen = p.SwappedFrames ? p.SwappedFrames : (uint32_t)p.TotalFrames;
    uint32_t avgSwap = swapDen ? (uint32_t)(p.SwapUsTotal / swapDen) : 0u;
    uint32_t avgWait = p.WaitRetireCount ? (uint32_t)(p.WaitRetireUsTotal / p.WaitRetireCount) : 0u;
    uint32_t avgPx = p.TotalFrames ? (uint32_t)(p.DirtyPixelsTotal / p.TotalFrames) : 0u;
    printf("DispExtPerf: ActiveFps=%u Total=%u Fast=%u Swapped=%u Skipped=%u WaitCnt=%u\n",
           p.ActiveFps, (uint32_t)p.TotalFrames, (uint32_t)p.FastFrames,
           p.SwappedFrames, (uint32_t)p.SkippedFrames, (uint32_t)p.WaitRetireCount);
    printf("  WaitUs: avg=%u last=%u | CopyUs: avg=%u last=%u | SwapUs: avg=%u last=%u\n",
           avgWait, p.LastWaitUs, avgCopy, p.LastCopyUs, avgSwap, p.LastSwapUs);
    printf("  DirtyPx: avg=%u last=%u\n", avgPx, p.LastDirtyPixels);
    return 0;
}

static int DoCrashlog(void)
{
    HANDLE h = CreateFileA(APPLE_DISPEXT_WIN32_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("ERR: CreateFile(%s) failed: %lu\n", APPLE_DISPEXT_WIN32_DEVICE_NAME, GetLastError());
        return 1;
    }
    static APPLE_DISPEXT_CRASHLOG cl;
    DWORD br = 0;
    memset(&cl, 0, sizeof(cl));
    if (!DeviceIoControl(h, IOCTL_APPLE_DISPEXT_GET_CRASHLOG, NULL, 0, &cl, sizeof(cl), &br, NULL)) {
        printf("ERR: IOCTL_GET_CRASHLOG failed: %lu\n", GetLastError());
        CloseHandle(h);
        return 1;
    }
    CloseHandle(h);
    printf("CrashLog: CrashCount=%u RecoveryCount=%u LastSlot=%u LastSwapCount=%u\n",
           cl.CrashCount, cl.RecoveryCount, cl.LastSlotIndex, cl.LastSwapCount);
    printf("  LastCrashIova=0x%08X%08X LastCrashSize=%u DataLen=%u\n",
           (uint32_t)(cl.LastCrashIova >> 32), (uint32_t)cl.LastCrashIova,
           cl.LastCrashSize, cl.DataLength);
    if (cl.Summary[0] != '\0') {
        printf("  Summary: %s\n", cl.Summary);
    }
    if (cl.DataLength > 0u) {
        uint32_t dump = (cl.DataLength < 64u) ? cl.DataLength : 64u;
        printf("  Data[0..%u]:", dump - 1u);
        for (uint32_t i = 0u; i < dump; i++) {
            printf(" %02X", cl.Data[i]);
        }
        printf("\n");
    }
    return 0;
}

static const char *DptxCallName(uint32_t t)
{
    switch (t) {
    case 0:  return "ACTIVATE";
    case 1:  return "DEACTIVATE";
    case 2:  return "GET_MAX_DRIVE";
    case 3:  return "SET_DRIVE";
    case 4:  return "GET_DRIVE";
    case 5:  return "WILL_CHANGE_CFG";
    case 6:  return "DID_CHANGE_CFG";
    case 7:  return "GET_MAX_RATE";
    case 8:  return "GET_RATE";
    case 9:  return "SET_RATE";
    case 10: return "GET_MAX_LANES";
    case 11: return "GET_ACTIVE_LANES";
    case 12: return "SET_ACTIVE_LANES";
    case 13: return "GET_SUPP_DS";
    case 14: return "GET_DS";
    case 15: return "SET_DS";
    case 16: return "GET_SUPP_LMAP";
    case 17: return "SET_LMAP";
    case 18: return "GET_SUPP_HPD";
    case 19: return "FORCE_HPD";
    case 20: return "INACTIVE_SINK";
    case 21: return "SET_TILED_HINTS";
    case 22: return "DEV_NO_RESP";
    case 23: return "DEV_BUSY_TMO";
    case 24: return "DEV_NOT_STARTED";
    case 26: return "GET_VIRT_MODE";
    default: return "UNKNOWN";
    }
}

static int DoTrace(void)
{
    HANDLE h = CreateFileA(APPLE_DISPEXT_WIN32_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("ERR: CreateFile(%s) failed: %lu\n", APPLE_DISPEXT_WIN32_DEVICE_NAME, GetLastError());
        return 1;
    }
    static APPLE_DISPEXT_DPTX_TRACE tr;
    DWORD br = 0;
    memset(&tr, 0, sizeof(tr));
    if (!DeviceIoControl(h, IOCTL_APPLE_DISPEXT_GET_DPTX_TRACE, NULL, 0, &tr, sizeof(tr), &br, NULL)) {
        printf("ERR: IOCTL_GET_DPTX_TRACE failed: %lu\n", GetLastError());
        CloseHandle(h);
        return 1;
    }
    CloseHandle(h);
    printf("DptxTrace: TotalCalls=%u FirstCount=%u Count=%u\n", tr.TotalCalls, tr.FirstCount, tr.Count);
    if (tr.FirstCount > 0u) {
        printf("--- First %u calls of cycle ---\n", tr.FirstCount);
        for (uint32_t i = 0u; i < tr.FirstCount && i < APPLE_DISPEXT_MAX_DPTX_TRACE; i++) {
            const APPLE_DISPEXT_DPTX_TRACE_ENTRY *e = &tr.FirstEntries[i];
            uint32_t rate = e->Extra & 0xFFFFu;
            uint32_t lanes = (e->Extra >> 16) & 0x1Fu;
            uint32_t step = (e->Extra >> 21) & 0x0Fu;
            uint32_t inCfg = (e->Extra >> 25) & 1u;
            uint32_t skip = (e->Extra >> 26) & 1u;
            uint32_t st = (e->Extra >> 27) & 0x1Fu;
            printf("  #%4u t=%2u %-16s arg=0x%02X a1=0x%08X a2=0x%08X rate=%4u lanes=%u step=%2u inCfg=%u skip=%u st=%u +%ums\n",
                   e->Seq, e->CallType, DptxCallName(e->CallType), e->Arg0, e->Arg1, e->Arg2,
                   rate, lanes, step, inCfg, skip, st, e->DeltaMs);
        }
    }
    printf("--- Last %u calls ---\n", tr.Count);
    for (uint32_t i = 0u; i < tr.Count && i < APPLE_DISPEXT_MAX_DPTX_TRACE; i++) {
        const APPLE_DISPEXT_DPTX_TRACE_ENTRY *e = &tr.Entries[i];
        uint32_t rate = e->Extra & 0xFFFFu;
        uint32_t lanes = (e->Extra >> 16) & 0x1Fu;
        uint32_t step = (e->Extra >> 21) & 0x0Fu;
        uint32_t inCfg = (e->Extra >> 25) & 1u;
        uint32_t skip = (e->Extra >> 26) & 1u;
        uint32_t st = (e->Extra >> 27) & 0x1Fu;
        printf("  #%4u t=%2u %-16s arg=0x%02X a1=0x%08X a2=0x%08X rate=%4u lanes=%u step=%2u inCfg=%u skip=%u st=%u +%ums\n",
               e->Seq, e->CallType, DptxCallName(e->CallType), e->Arg0, e->Arg1, e->Arg2,
               rate, lanes, step, inCfg, skip, st, e->DeltaMs);
    }
    return 0;
}

static int DoIomfb(void)
{
    HANDLE h = CreateFileA(APPLE_DISPEXT_WIN32_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("ERR: CreateFile(%s) failed: %lu\n", APPLE_DISPEXT_WIN32_DEVICE_NAME, GetLastError());
        return 1;
    }
    APPLE_DISPEXT_IOMFB_INFO info;
    DWORD br = 0;
    memset(&info, 0, sizeof(info));
    if (!DeviceIoControl(h, IOCTL_APPLE_DISPEXT_GET_IOMFB, NULL, 0, &info, sizeof(info), &br, NULL)) {
        printf("ERR: IOCTL_GET_IOMFB failed: %lu\n", GetLastError());
        CloseHandle(h);
        return 1;
    }
    CloseHandle(h);
    const char *pathName =
        (info.ActiveSwapPath == APPLE_DISPEXT_SWAP_PATH_IOMFB) ? "iomfb-ep37-d589" :
        (info.ActiveSwapPath == APPLE_DISPEXT_SWAP_PATH_IBOOT) ? "iboot-swap" :
        "direct-scanout";
    printf("IOMFB: Supported=%u DcpepReady=%u OpenComplete=%u SwapActive=%u BringUpFailed=%u ActiveSwapPath=%u (%s)\n",
           info.Supported, info.DcpepReady, info.OpenComplete, info.SwapActive, info.BringUpFailed,
           info.ActiveSwapPath, pathName);
    printf("  OpenStep=%u Boot1Step=%u InitRc=%d OpenRc=%d Boot1Status=%d OpenElapsedMs=%u\n",
           info.OpenStep, info.Boot1Step, info.InitRc, info.OpenRc, info.Boot1Status, info.OpenElapsedMs);
    printf("  CallbacksSeen=%u Unknown=%u LastUnknownCb=%u PiodmaReq=%u Rejects=%u SharedRoot=%u PiodmaReady=%u\n",
           info.CallbacksSeen, info.CallbacksUnknown, info.LastUnknownCb,
           info.PiodmaRequests, info.PiodmaRejects, info.PiodmaSharedRoot, info.PiodmaReady);
    printf("  MemdescAllocs=%u DisabledAfterCrash=%u DcpDartErr=0x%08X DispDartErr=0x%08X\n",
           info.MemdescAllocs, info.IomfbDisabledAfterCrash, info.DcpDartErr, info.DispDartErr);
    if (info.LastCbCount > 0u) {
        uint32_t n = (info.LastCbCount < 8u) ? info.LastCbCount : 8u;
        uint32_t start = (info.LastCbCount > 8u) ? (info.LastCbCount % 8u) : 0u;
        printf("  LastCbTags(%u):", info.LastCbCount);
        for (uint32_t i = 0u; i < n; i++) {
            uint32_t packed = info.LastCbTags[(start + i) % 8u];
            char t[5];
            t[0] = (char)((packed) & 0xFFu);
            t[1] = (char)((packed >> 8) & 0xFFu);
            t[2] = (char)((packed >> 16) & 0xFFu);
            t[3] = (char)((packed >> 24) & 0xFFu);
            for (int j = 0; j < 4; j++) {
                if ((unsigned char)t[j] < 0x20u || (unsigned char)t[j] > 0x7Eu) t[j] = '?';
            }
            t[4] = '\0';
            printf(" %s", t);
        }
        printf("\n");
    }
    printf("  Probe: A407Rc=%d A408Rc=%d A408Ret=0x%08X D589Seen=%u\n",
           info.ProbeA407Rc, info.ProbeA408Rc, info.ProbeA408Ret, info.ProbeD589Seen);
    printf("  Swaps: D589Count=%u D592Count=%u D589InLen=%u LastSwapId=%u ConsecFail=%u FallbackCount=%u\n",
           info.D589Count, info.D592Count, info.D589InLen, info.LastSwapId,
           info.ConsecSwapFailures, info.FallbackCount);
    return 0;
}

static int DoHdr(int modeArg)
{
    HANDLE h = CreateFileA(APPLE_DISPEXT_WIN32_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("ERR: CreateFile(%s) failed: %lu\n", APPLE_DISPEXT_WIN32_DEVICE_NAME, GetLastError());
        return 1;
    }
    DWORD br = 0;
    if (modeArg >= 0) {
        APPLE_DISPEXT_HDR_REQ req;
        req.EnableHdr = (uint32_t)(modeArg ? 1u : 0u);
        if (!DeviceIoControl(h, IOCTL_APPLE_DISPEXT_SET_HDR_MODE, &req, sizeof(req), NULL, 0, &br, NULL)) {
            printf("ERR: IOCTL_SET_HDR_MODE(%u) failed: %lu\n", req.EnableHdr, GetLastError());
            CloseHandle(h);
            return 1;
        }
    }
    APPLE_DISPEXT_HDR_INFO info;
    memset(&info, 0, sizeof(info));
    if (!DeviceIoControl(h, IOCTL_APPLE_DISPEXT_GET_HDR_INFO, NULL, 0, &info, sizeof(info), &br, NULL)) {
        printf("ERR: IOCTL_GET_HDR_INFO failed: %lu\n", GetLastError());
        CloseHandle(h);
        return 1;
    }
    CloseHandle(h);
    char fcc[5];
    fcc[0] = (char)(info.SurfaceFourcc & 0xFFu);
    fcc[1] = (char)((info.SurfaceFourcc >> 8) & 0xFFu);
    fcc[2] = (char)((info.SurfaceFourcc >> 16) & 0xFFu);
    fcc[3] = (char)((info.SurfaceFourcc >> 24) & 0xFFu);
    fcc[4] = '\0';
    printf("HDR: Supported=%u Active=%u HdrIdx=%u SdrIdx=%u ActiveIdx=%u Fourcc=%s\n",
           info.Supported, info.Active, info.HdrColorIdx, info.SdrColorIdx,
           info.ActiveColorIdx, fcc);
    return 0;
}

static int DoStress(uint32_t frames, uint32_t delayMs)
{
    HANDLE h = CreateFileA(APPLE_DISPEXT_WIN32_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("ERR: CreateFile(%s) failed: %lu\n", APPLE_DISPEXT_WIN32_DEVICE_NAME, GetLastError());
        return 1;
    }
    static APPLE_DISPEXT_STATUS st0, st1;
    APPLE_DISPEXT_PERF p0, p1;
    DWORD br = 0;
    memset(&st0, 0, sizeof(st0));
    if (!DeviceIoControl(h, IOCTL_APPLE_DISPEXT_GET_STATUS, NULL, 0, &st0, sizeof(st0), &br, NULL) ||
        st0.State != APPLE_DISPEXT_STATE_STREAMING ||
        st0.ActiveWidth == 0u || st0.ActiveHeight == 0u) {
        printf("ERR: DispExt not streaming (State=%u Err=%d)\n", st0.State, st0.LastError);
        CloseHandle(h);
        return 1;
    }
    uint32_t w = st0.ActiveWidth;
    uint32_t hpx = st0.ActiveHeight;
    uint32_t pitch = w * 4u;
    size_t bytes = (size_t)pitch * (size_t)hpx;
    uint8_t *buf = (uint8_t *)VirtualAlloc(NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (buf == NULL) {
        printf("ERR: VirtualAlloc(%u) failed\n", (uint32_t)bytes);
        CloseHandle(h);
        return 1;
    }
    memset(&p0, 0, sizeof(p0));
    DeviceIoControl(h, IOCTL_APPLE_DISPEXT_GET_PERF, NULL, 0, &p0, sizeof(p0), &br, NULL);

    /* One full-frame seed present */
    APPLE_DISPEXT_PRESENT_FAST_REQ req;
    memset(&req, 0, sizeof(req));
    req.UserPixels = (uint64_t)(uintptr_t)buf;
    req.Width = w;
    req.Height = hpx;
    req.Pitch = pitch;
    req.Flags = APPLE_DISPEXT_PRESENT_FAST_FULL;
    if (!DeviceIoControl(h, IOCTL_APPLE_DISPEXT_PRESENT_FAST, &req, sizeof(req), NULL, 0, &br, NULL)) {
        printf("ERR: seed PRESENT_FAST failed: %lu\n", GetLastError());
        VirtualFree(buf, 0, MEM_RELEASE);
        CloseHandle(h);
        return 1;
    }

    uint32_t barW = (w >= 256u) ? 256u : w;
    uint32_t barH = (hpx >= 256u) ? 256u : hpx;
    uint64_t tStart = GetTickCount64();
    uint32_t okFrames = 0u;
    uint32_t failFrames = 0u;

    for (uint32_t i = 0u; i < frames; i++) {
        uint32_t x0 = (w > barW) ? ((i * 16u) % (w - barW)) : 0u;
        uint32_t y0 = (hpx > barH) ? (((i * 7u) / 4u) % (hpx - barH)) : 0u;
        uint32_t color = 0xFF000000u | ((i * 53u & 0xFFu) << 16) | ((i * 97u & 0xFFu) << 8) | (i * 193u & 0xFFu);
        for (uint32_t y = y0; y < y0 + barH; y++) {
            uint32_t *row = (uint32_t *)(buf + (size_t)y * pitch) + x0;
            for (uint32_t x = 0u; x < barW; x++) {
                row[x] = color;
            }
        }
        memset(&req, 0, sizeof(req));
        req.UserPixels = (uint64_t)(uintptr_t)buf;
        req.Width = w;
        req.Height = hpx;
        req.Pitch = pitch;
        req.Flags = 0u;
        req.DirtyCount = 1u;
        req.Dirty[0].Left = x0;
        req.Dirty[0].Top = y0;
        req.Dirty[0].Right = x0 + barW;
        req.Dirty[0].Bottom = y0 + barH;
        if (DeviceIoControl(h, IOCTL_APPLE_DISPEXT_PRESENT_FAST, &req, sizeof(req), NULL, 0, &br, NULL)) {
            okFrames++;
        } else {
            failFrames++;
            if (failFrames >= 5u) break;
        }
        if (delayMs > 0u) {
            Sleep(delayMs);
        }
    }
    uint64_t elapsedMs = GetTickCount64() - tStart;
    Sleep(30); /* let last queued swap settle */

    memset(&st1, 0, sizeof(st1));
    memset(&p1, 0, sizeof(p1));
    DeviceIoControl(h, IOCTL_APPLE_DISPEXT_GET_STATUS, NULL, 0, &st1, sizeof(st1), &br, NULL);
    DeviceIoControl(h, IOCTL_APPLE_DISPEXT_GET_PERF, NULL, 0, &p1, sizeof(p1), &br, NULL);
    VirtualFree(buf, 0, MEM_RELEASE);
    CloseHandle(h);

    uint32_t dSwaps = st1.SwapCount - st0.SwapCount;
    uint32_t dTotal = (uint32_t)(p1.TotalFrames - p0.TotalFrames);
    uint32_t dSwappedPerf = p1.SwappedFrames - p0.SwappedFrames;
    uint32_t dWaits = (uint32_t)(p1.WaitRetireCount - p0.WaitRetireCount);
    uint64_t dCopyUs = p1.CopyUsTotal - p0.CopyUsTotal;
    uint64_t dSwapUs = p1.SwapUsTotal - p0.SwapUsTotal;
    uint32_t presFps = elapsedMs ? (uint32_t)(((uint64_t)okFrames * 1000ULL) / elapsedMs) : 0u;
    uint32_t swapFps = elapsedMs ? (uint32_t)(((uint64_t)dSwaps * 1000ULL) / elapsedMs) : 0u;
    uint32_t avgCopy = dTotal ? (uint32_t)(dCopyUs / dTotal) : 0u;
    uint32_t avgSwap = dSwappedPerf ? (uint32_t)(dSwapUs / dSwappedPerf) : 0u;
    printf("Stress %ux%u@%uHz: req=%u ok=%u fail=%u wallMs=%u delayMs=%u\n",
           w, hpx, st1.ActiveFps, frames, okFrames, failFrames, (uint32_t)elapsedMs, delayMs);
    printf("  PresentedFps=%u SwappedFps=%u dSwaps=%u dSwappedPerf=%u dWaits=%u\n",
           presFps, swapFps, dSwaps, dSwappedPerf, dWaits);
    printf("  avgCopyUs=%u avgSwapUs=%u finalState=%u (%s) lastErr=%d\n",
           avgCopy, avgSwap, st1.State, StateName(st1.State), st1.LastError);
    return (failFrames == 0u && st1.State == APPLE_DISPEXT_STATE_STREAMING) ? 0 : 1;
}

static int DoPattern(uint32_t variant)
{
    HANDLE h = CreateFileA(APPLE_DISPEXT_WIN32_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("ERR: CreateFile failed: %lu\n", GetLastError());
        return 1;
    }
    DWORD br = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_APPLE_DISPEXT_TEST_PATTERN, &variant, sizeof(variant), NULL, 0, &br, NULL);
    DWORD err = GetLastError();
    CloseHandle(h);
    if (!ok) {
        printf("ERR: IOCTL_TEST_PATTERN failed: %lu\n", err);
        return 1;
    }
    printf("OK: swapped test pattern variant %u\n", variant);
    return 0;
}

static int DoReconnect(void)
{
    HANDLE h = CreateFileA(APPLE_DISPEXT_WIN32_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("ERR: CreateFile failed: %lu\n", GetLastError());
        return 1;
    }
    DWORD br = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_APPLE_DISPEXT_RECONNECT, NULL, 0, NULL, 0, &br, NULL);
    CloseHandle(h);
    printf("%s: IOCTL_RECONNECT\n", ok ? "OK" : "ERR");
    return ok ? 0 : 1;
}

static int DoColors(void)
{
    HANDLE h = CreateFileA(APPLE_DISPEXT_WIN32_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("ERR: CreateFile failed: %lu\n", GetLastError());
        return 1;
    }
    APPLE_DISPEXT_COLOR_INFO info;
    DWORD br = 0;
    memset(&info, 0, sizeof(info));
    if (!DeviceIoControl(h, IOCTL_APPLE_DISPEXT_GET_COLOR_INFO, NULL, 0, &info, sizeof(info), &br, NULL)) {
        printf("ERR: IOCTL_GET_COLOR_INFO failed: %lu\n", GetLastError());
        CloseHandle(h);
        return 1;
    }
    CloseHandle(h);
    printf("ColorInfo: ActiveColorIdx=%u Count=%u LayerFmt=%u LayerCs=%u LayerEotf=%u UseSetSurf=%u\n",
           info.ActiveColorIdx, info.ColorModeCount, info.LayerFmt, info.LayerColorspace,
           info.LayerEotf, info.UseSetSurface);
    for (uint32_t i = 0; i < info.ColorModeCount && i < 16u; i++) {
        printf("  [%2u]%s valid=%u col=%u eotf=%u enc=%u bpp=%u pad=0x%08X\n",
               i, (i == info.ActiveColorIdx) ? "*" : " ",
               info.Modes[i].Valid, info.Modes[i].Colorimetry, info.Modes[i].Eotf,
               info.Modes[i].Encoding, info.Modes[i].Bpp, info.Modes[i].Pad);
    }
    return 0;
}

static int DoSetColor(uint32_t colorIdx, uint32_t fmt, uint32_t cs, uint32_t eotf, uint32_t useSurf)
{
    HANDLE h = CreateFileA(APPLE_DISPEXT_WIN32_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("ERR: CreateFile failed: %lu\n", GetLastError());
        return 1;
    }
    APPLE_DISPEXT_COLOR_CFG cfg;
    cfg.ColorIdx = colorIdx;
    cfg.LayerFmt = fmt;
    cfg.LayerColorspace = cs;
    cfg.LayerEotf = eotf;
    cfg.UseSetSurface = useSurf;
    DWORD br = 0;
    BOOL ok = DeviceIoControl(h, IOCTL_APPLE_DISPEXT_SET_COLOR_CFG, &cfg, sizeof(cfg), NULL, 0, &br, NULL);
    DWORD err = GetLastError();
    CloseHandle(h);
    if (!ok) {
        printf("ERR: IOCTL_SET_COLOR_CFG failed: %lu\n", err);
        return 1;
    }
    printf("OK: setcolor idx=%u fmt=%u cs=%u eotf=%u useSurf=%u\n", colorIdx, fmt, cs, eotf, useSurf);
    return 0;
}

static int DoTypeC(void)
{
    HANDLE h = CreateFileA(APPLE_TYPEC_WIN32_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("ERR: CreateFile(%s) failed: %lu\n", APPLE_TYPEC_WIN32_DEVICE_NAME, GetLastError());
        return 1;
    }
    APPLE_TYPEC_STATUS_RESPONSE full;
    DWORD br = 0;
    memset(&full, 0, sizeof(full));
    if (DeviceIoControl(h, IOCTL_APPLE_TYPEC_GET_STATUS, NULL, 0, &full, sizeof(full), &br, NULL)) {
        printf("AppleTypeC v%u Chip=0x%X Board=0x%X GuestMask=0x%X Handoff=%u(%u) Polls=%u\n",
               full.Version, full.ChipId, full.BoardId, full.GuestPortMask,
               full.HandoffValid, full.HandoffSections, full.PollTicks);
        for (uint32_t i = 0; i < APPLE_TYPEC_MAX_PORTS; i++) {
            if (full.Ports[i].Present) {
                printf("  Port[%u]: Plug=%u Flip=%u Usb2=%u Usb3=%u Usb4=%u Dp=%u Mode=%u VID=%04X PID=%04X\n",
                       i, full.Ports[i].PlugPresent, full.Ports[i].Flipped,
                       full.Ports[i].Usb2Conn, full.Ports[i].Usb3Conn,
                       full.Ports[i].Usb4Conn, full.Ports[i].DpConn,
                       full.Ports[i].ActivePhyMode, full.Ports[i].PartnerVid, full.Ports[i].PartnerPid);
            }
        }
    }
    for (uint32_t p = 0; p < APPLE_TYPEC_MAX_PORTS; p++) {
        APPLE_TYPEC_DP_STATE_REQUEST req = { p };
        APPLE_TYPEC_DP_STATE_RESPONSE resp;
        memset(&resp, 0, sizeof(resp));
        if (DeviceIoControl(h, IOCTL_APPLE_TYPEC_DP_GET_STATE, &req, sizeof(req), &resp, sizeof(resp), &br, NULL)) {
            printf("  DP[%u]: DpConn=%u Flip=%u AuxOn=%u Pairs=0x%X MaxLanes=%u Rate=%uMbps Xbar=%u Up=%u Pclk=0x%08X AuxPwr=0x%08X AuxCtrl=0x%08X\n",
                   resp.PortIndex, resp.DpConn, resp.Flipped, resp.AuxOn, resp.ActivePairs,
                   resp.MaxLanes, resp.LinkRateMbps, resp.XbarState, resp.XbarLinkUp,
                   resp.RegPclkStatus, resp.RegAuxPwr, resp.RegAuxCtrl);
        }
    }
    CloseHandle(h);
    return 0;
}

static int DoInstallRoot(const char *hwidA, const char *infA)
{
    wchar_t hwidW[256] = { 0 };
    wchar_t infW[MAX_PATH] = { 0 };
    wchar_t className[64] = { 0 };
    GUID classGuid;
    HDEVINFO devInfo;
    SP_DEVINFO_DATA devData;
    BOOL reboot = FALSE;

    MultiByteToWideChar(CP_UTF8, 0, hwidA, -1, hwidW, 250);
    MultiByteToWideChar(CP_UTF8, 0, infA, -1, infW, MAX_PATH - 1);

    if (!SetupDiGetINFClassW(infW, &classGuid, className, 64, NULL)) {
        printf("ERR: SetupDiGetINFClassW(%s) failed: %lu\n", infA, GetLastError());
        return 1;
    }

    devInfo = SetupDiCreateDeviceInfoList(&classGuid, NULL);
    if (devInfo == INVALID_HANDLE_VALUE) {
        printf("ERR: SetupDiCreateDeviceInfoList failed: %lu\n", GetLastError());
        return 1;
    }

    memset(&devData, 0, sizeof(devData));
    devData.cbSize = sizeof(devData);
    if (!SetupDiCreateDeviceInfoW(devInfo, className, &classGuid, NULL, NULL, DICD_GENERATE_ID, &devData)) {
        printf("ERR: SetupDiCreateDeviceInfoW failed: %lu\n", GetLastError());
        SetupDiDestroyDeviceInfoList(devInfo);
        return 1;
    }

    /* Multi-SZ hardware ID (double null terminated) */
    size_t len = wcslen(hwidW);
    hwidW[len + 1] = L'\0';
    if (!SetupDiSetDeviceRegistryPropertyW(devInfo, &devData, SPDRP_HARDWAREID,
                                           (const BYTE *)hwidW, (DWORD)((len + 2) * sizeof(wchar_t)))) {
        printf("ERR: SetupDiSetDeviceRegistryPropertyW failed: %lu\n", GetLastError());
        SetupDiDestroyDeviceInfoList(devInfo);
        return 1;
    }

    if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, devInfo, &devData)) {
        printf("ERR: DIF_REGISTERDEVICE failed: %lu\n", GetLastError());
        SetupDiDestroyDeviceInfoList(devInfo);
        return 1;
    }

    SetupDiDestroyDeviceInfoList(devInfo);

    if (!UpdateDriverForPlugAndPlayDevicesW(NULL, hwidW, infW, INSTALLFLAG_FORCE, &reboot)) {
        printf("ERR: UpdateDriverForPlugAndPlayDevicesW failed: %lu\n", GetLastError());
        return 1;
    }

    printf("OK: Created root device %s and installed %s (reboot=%d)\n", hwidA, infA, (int)reboot);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "status") == 0) {
        return DoStatus();
    }
    if (strcmp(argv[1], "pattern") == 0) {
        uint32_t v = (argc >= 3) ? (uint32_t)atoi(argv[2]) : 0u;
        return DoPattern(v);
    }
    if (strcmp(argv[1], "reconnect") == 0) {
        return DoReconnect();
    }
    if (strcmp(argv[1], "colors") == 0) {
        return DoColors();
    }
    if (strcmp(argv[1], "setcolor") == 0 && argc >= 6) {
        uint32_t idx = (strcmp(argv[2], "-") == 0) ? 0xFFFFFFFFu : (uint32_t)atoi(argv[2]);
        uint32_t fmt = (uint32_t)atoi(argv[3]);
        uint32_t cs  = (strcmp(argv[4], "-") == 0) ? 0xFFFFFFFFu : (uint32_t)atoi(argv[4]);
        uint32_t eotf = (uint32_t)atoi(argv[5]);
        uint32_t useSurf = (argc >= 7) ? (uint32_t)atoi(argv[6]) : 0u;
        return DoSetColor(idx, fmt, cs, eotf, useSurf);
    }
    if (strcmp(argv[1], "edid") == 0) {
        return DoEdid();
    }
    if (strcmp(argv[1], "perf") == 0) {
        return DoPerf();
    }
    if (strcmp(argv[1], "crashlog") == 0) {
        return DoCrashlog();
    }
    if (strcmp(argv[1], "trace") == 0) {
        return DoTrace();
    }
    if (strcmp(argv[1], "iomfb") == 0) {
        return DoIomfb();
    }
    if (strcmp(argv[1], "audio") == 0) {
        HANDLE h = CreateFileA(APPLE_DISPEXT_WIN32_DEVICE_NAME, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        static APPLE_DISPEXT_AUDIO_INFO info;
        DWORD br = 0;
        uint32_t i;
        if (h == INVALID_HANDLE_VALUE) {
            printf("ERR: open failed (%lu)\n", GetLastError());
            return 1;
        }
        if (argc >= 3 && strcmp(argv[2], "probe") == 0) {
            if (!DeviceIoControl(h, IOCTL_APPLE_DISPEXT_AUDIO_PROBE, NULL, 0, &info, sizeof(info), &br, NULL)) {
                printf("ERR: AUDIO_PROBE failed (%lu)\n", GetLastError());
                CloseHandle(h);
                return 1;
            }
        } else if (argc >= 3 && strcmp(argv[2], "start") == 0) {
            APPLE_DISPEXT_AUDIO_START_REQ req;
            APPLE_DISPEXT_AUDIO_START_RESP resp;
            req.SampleRate = (argc >= 4) ? (uint32_t)atoi(argv[3]) : 48000u;
            req.SampleBits = (argc >= 5) ? (uint32_t)atoi(argv[4]) : 16u;
            req.Channels   = (argc >= 6) ? (uint32_t)atoi(argv[5]) : 2u;
            req.Flags      = 0u;
            memset(&resp, 0, sizeof(resp));
            if (!DeviceIoControl(h, IOCTL_APPLE_DISPEXT_AUDIO_START, &req, sizeof(req), &resp, sizeof(resp), &br, NULL)) {
                printf("ERR: AUDIO_START failed (%lu) lastErr=%d\n", GetLastError(), (int)resp.LastError);
                CloseHandle(h);
                return 1;
            }
            printf("OK: AUDIO_START slot=%u cookie=%u matched=%uHz/%ub/%uch lastErr=%d\n",
                   resp.SlotIndex, resp.ConnectionCookie, resp.MatchedRate,
                   resp.MatchedBits, resp.MatchedChannels, (int)resp.LastError);
            CloseHandle(h);
            return 0;
        } else if (argc >= 3 && strcmp(argv[2], "stop") == 0) {
            if (!DeviceIoControl(h, IOCTL_APPLE_DISPEXT_AUDIO_STOP, NULL, 0, NULL, 0, &br, NULL)) {
                printf("ERR: AUDIO_STOP failed (%lu)\n", GetLastError());
                CloseHandle(h);
                return 1;
            }
            printf("OK: AUDIO_STOP\n");
            CloseHandle(h);
            return 0;
        } else if (!DeviceIoControl(h, IOCTL_APPLE_DISPEXT_GET_AUDIO_INFO, NULL, 0, &info, sizeof(info), &br, NULL)) {
            printf("ERR: GET_AUDIO_INFO failed (%lu)\n", GetLastError());
            CloseHandle(h);
            return 1;
        }
        printf("Audio: Announced=%u Open=%u LinkStarted=%u Slot=%u Port=%u Cookie=%u Ch=%u CmdVer=%u\n",
               info.Announced, info.Open, info.LinkStarted, info.SlotIndex,
               info.PortIndex, info.ConnectionCookie, info.AvChannel, info.CmdSetVersion);
        printf("  Service='%s' Class='%s' ElementsBytes=%u ModeCount=%u AuxRx=%u LastError=%d\n",
               info.ServiceName, info.ProviderClass, info.ElementsBytes,
               info.ModeCount, info.AuxRxCount, (int)info.LastError);
        for (i = 0u; i < info.ModeCount && i < APPLE_DISPEXT_MAX_AUDIO_MODES; i++) {
            uint32_t j;
            printf("  [%2u] %u Hz %u-bit %u-ch cookie=",
                   i, info.Modes[i].SampleRate, info.Modes[i].SampleBits, info.Modes[i].Channels);
            for (j = 0u; j < APPLE_DISPEXT_AUDIO_COOKIE_SIZE; j++) {
                printf("%02X", info.Modes[i].Cookie[j]);
            }
            printf("\n");
        }
        CloseHandle(h);
        return 0;
    }
    if (strcmp(argv[1], "hdr") == 0) {
        int m = -1;
        if (argc >= 3) {
            if (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "1") == 0) m = 1;
            else if (strcmp(argv[2], "off") == 0 || strcmp(argv[2], "0") == 0) m = 0;
        }
        return DoHdr(m);
    }
    if (strcmp(argv[1], "stress") == 0) {
        uint32_t frames = (argc >= 3) ? (uint32_t)atoi(argv[2]) : 2000u;
        uint32_t delayMs = (argc >= 4) ? (uint32_t)atoi(argv[3]) : 0u;
        return DoStress(frames, delayMs);
    }
    if (strcmp(argv[1], "typec") == 0) {
        return DoTypeC();
    }
    if (strcmp(argv[1], "install-root") == 0 && argc >= 4) {
        return DoInstallRoot(argv[2], argv[3]);
    }
    printf("Usage: dispext_ctl.exe [status | iomfb | audio [probe|start [rate] [bits] [ch]|stop] | hdr [on|off] | perf | crashlog | trace | stress [n] [ms] | edid | pattern [0..7] | reconnect | typec | install-root <hwid> <inf>]\n");
    return 1;
}

void mainCRTStartup(void)
{
    char *cmd = GetCommandLineA();
    static char buf[2048];
    char *argv[16];
    int argc = 0;
    size_t n = 0;
    while (cmd[n] && n + 1 < sizeof(buf)) { buf[n] = cmd[n]; n++; }
    buf[n] = '\0';
    char *p = buf;
    while (*p && argc < 16) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '"') {
            p++;
            argv[argc++] = p;
            while (*p && *p != '"') p++;
            if (*p == '"') *p++ = '\0';
        } else {
            argv[argc++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
            if (*p) *p++ = '\0';
        }
    }
    ExitProcess((UINT)main(argc, argv));
}
