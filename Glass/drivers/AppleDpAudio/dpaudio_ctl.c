/* SPDX-License-Identifier: MIT */
/*
 * dpaudio_ctl.c -- Zero-CRT diagnostic CLI for \Device\AppleDpAudio.
 * Usage:
 *   dpaudio_ctl.exe status
 *   dpaudio_ctl.exe tone [duration_ms] [rate] [bits]
 */
#include <windows.h>
#include <stdarg.h>
#include <stdint.h>
#include "AppleDpAudioIoctl.h"

extern int __cdecl strcmp(const char *a, const char *b);
extern int __cdecl atoi(const char *s);

static void PrintStr(const char *s)
{
    DWORD written = 0;
    DWORD len = 0;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    while (s[len]) len++;
    WriteFile(h, s, len, &written, NULL);
}

static void Printf(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    wvsprintfA(buf, fmt, ap);
    va_end(ap);
    PrintStr(buf);
}

static void *memset_local(void *dst, int val, size_t n)
{
    unsigned char *p = (unsigned char *)dst;
    size_t i;
    for (i = 0; i < n; i++) p[i] = (unsigned char)val;
    return dst;
}

static HANDLE OpenDev(void)
{
    return CreateFileA(APPLE_DPAUDIO_WIN32_DEVICE_NAME,
                       GENERIC_READ | GENERIC_WRITE,
                       FILE_SHARE_READ | FILE_SHARE_WRITE,
                       NULL, OPEN_EXISTING, 0, NULL);
}

static int DoStatus(void)
{
    HANDLE h = OpenDev();
    APPLE_DPAUDIO_STATUS st;
    DWORD br = 0;
    if (h == INVALID_HANDLE_VALUE) {
        Printf("ERR: CreateFile(%s) failed: %lu\n", APPLE_DPAUDIO_WIN32_DEVICE_NAME, GetLastError());
        return 1;
    }
    memset_local(&st, 0, sizeof(st));
    if (!DeviceIoControl(h, IOCTL_APPLE_DPAUDIO_GET_STATUS, NULL, 0, &st, sizeof(st), &br, NULL)) {
        Printf("ERR: GET_STATUS failed: %lu\n", GetLastError());
        CloseHandle(h);
        return 1;
    }
    CloseHandle(h);

    Printf("AppleDpAudio v%u | SioBooted=%u Protocol=%u DartInstalled=%u LastStep=%u LastError=%d (0x%08X) Diag=0x%08X\n",
           st.Version, st.SioBooted, st.SioProtocol, st.DartInstalled,
           st.LastStep, (int)st.LastError, (uint32_t)st.LastError, st.DiagDetail);
    Printf("  DART: Err=[0x%08X @ 0x%08X%08X, 0x%08X @ 0x%08X%08X] Tcr0=%08X->%08X Ttbr0=%08X Sid2Tcr=%08X->%08X Strenon=%08X\n",
           st.DartError[0], (uint32_t)(st.DartErrAddr[0] >> 32), (uint32_t)st.DartErrAddr[0],
           st.DartError[1], (uint32_t)(st.DartErrAddr[1] >> 32), (uint32_t)st.DartErrAddr[1],
           st.DartTcr0Before, st.DartTcr0After, st.DartTtbr0After,
           st.DartSid2TcrBefore, st.DartSid2TcrAfter, st.DartStrenonAfter);
    Printf("  RTKit: LastEp=%u Unexp=%u LastPay=0x%08X%08X CpuSt=%08X->%08X CpuCtrl=%08X->%08X Stale=%u\n",
           st.RtkLastEp, st.RtkUnexpCount,
           (uint32_t)(st.RtkLastPayload >> 32), (uint32_t)st.RtkLastPayload,
           st.RtkCpuStatusBefore, st.RtkCpuStatusAfter,
           st.CpuCtrlBefore, st.CpuCtrlAfter, st.StaleDrained);
    Printf("  MMIO: Sio=0x%08X%08X Mbox=0x%08X%08X A2i=%08X I2a=%08X Seg0=0x%08X%08X (0x%X)\n",
           (uint32_t)(st.SioPa >> 32), (uint32_t)st.SioPa,
           (uint32_t)(st.SioMboxPa >> 32), (uint32_t)st.SioMboxPa,
           st.A2iCtrl, st.I2aCtrl,
           (uint32_t)(st.Seg0Remap >> 32), (uint32_t)st.Seg0Remap, st.Seg0Size);
    Printf("  ADT/FW: SegCount=%u FwDataMappings=%u FwParamCount=%u\n",
           st.SegCount, st.FwDataMappings, st.FwParamCount);
    Printf("  Monitor: Connected=%u AvModes=%u Slot=%u Channel=0x%02X\n",
           st.MonitorConnected, st.AvModeCount, st.SlotIndex, st.ActiveChannel);
    Printf("  Stream: Running=%u %uHz/%u-bit/%uch Issued=%u Reports=%u Nacks=%u Underruns=%u Frames=%lu\n",
           st.StreamRunning, st.SampleRate, st.SampleBits, st.Channels,
           st.IssuedCount, st.ReportCount, st.NackCount, st.UnderrunCount,
           (unsigned long)st.FramesRendered);
    return 0;
}

static int DoTone(uint32_t ms, uint32_t rate, uint32_t bits)
{
    HANDLE h = OpenDev();
    APPLE_DPAUDIO_TONE_REQ req;
    APPLE_DPAUDIO_TONE_RESP resp;
    DWORD br = 0;
    if (h == INVALID_HANDLE_VALUE) {
        Printf("ERR: CreateFile(%s) failed: %lu\n", APPLE_DPAUDIO_WIN32_DEVICE_NAME, GetLastError());
        return 1;
    }
    req.DurationMs = ms;
    req.SampleRate = rate;
    req.SampleBits = bits;
    memset_local(&resp, 0, sizeof(resp));
    if (!DeviceIoControl(h, IOCTL_APPLE_DPAUDIO_TONE_TEST, &req, sizeof(req), &resp, sizeof(resp), &br, NULL)) {
        Printf("ERR: TONE_TEST failed: %lu lastStep=%u lastErr=%d\n",
               GetLastError(), resp.LastStep, (int)resp.LastError);
        CloseHandle(h);
        return 1;
    }
    CloseHandle(h);
    Printf("OK: TONE %ums %uHz/%u-bit Issued=%u Reports=%u Nacks=%u DartErr=[0x%08X, 0x%08X] Step=%u Err=%d\n",
           ms, rate, bits, resp.IssuedCount, resp.ReportCount, resp.NackCount,
           resp.DartError[0], resp.DartError[1], resp.LastStep, (int)resp.LastError);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "status") == 0) {
        return DoStatus();
    }
    if (strcmp(argv[1], "tone") == 0) {
        uint32_t ms   = (argc >= 3) ? (uint32_t)atoi(argv[2]) : 1000u;
        uint32_t rate = (argc >= 4) ? (uint32_t)atoi(argv[3]) : 48000u;
        uint32_t bits = (argc >= 5) ? (uint32_t)atoi(argv[4]) : 16u;
        return DoTone(ms, rate, bits);
    }
    Printf("Usage: dpaudio_ctl.exe [status | tone [ms] [rate] [bits]]\n");
    return 1;
}

void mainCRTStartup(void)
{
    char *cmd = GetCommandLineA();
    static char buf[1024];
    char *argv[16];
    int argc = 0;
    size_t n = 0;
    char *p = buf;
    while (cmd[n] && n + 1 < sizeof(buf)) { buf[n] = cmd[n]; n++; }
    buf[n] = '\0';
    while (*p && argc < 16) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '"') {
            p++;
            argv[argc++] = p;
            while (*p && *p != '"') p++;
            if (*p) *p++ = '\0';
        } else {
            argv[argc++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
            if (*p) *p++ = '\0';
        }
    }
    ExitProcess((UINT)main(argc, argv));
}
