/* SPDX-License-Identifier: MIT */
/*
 * smc-fan-ctl.c - User-mode CLI for Apple Silicon SMC fans, battery telemetry,
 * and charge limiting over GUID_DEVINTERFACE_APPLE_SMC (diag v3, IOCTL 0x480008).
 *
 * Build (ARM64 Windows):
 *   aarch64-w64-mingw32-gcc -O2 -Wall -Wextra -Werror tools/smc-fan-ctl.c -lsetupapi -o smc-fan-ctl.exe
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <initguid.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

DEFINE_GUID(GUID_DEVINTERFACE_APPLE_SMC_CLI,
    0x7f3ea6f2, 0x96a4, 0x4c0f,
    0xb6, 0xa8, 0x2a, 0x8a, 0x55, 0xe0, 0xbe, 0x26);

#define SMC_DIAG_IOCTL             0x00480008u
#define SMC_DIAG_VERSION           3u
#define SMC_DIAG_GET_STATUS        1u
#define SMC_DIAG_READ_KEY          2u
#define SMC_DIAG_GET_KEY_INFO      3u
#define SMC_DIAG_SET_FAN_TARGET    4u
#define SMC_DIAG_SET_FAN_AUTO      5u
#define SMC_DIAG_SET_CHARGE_LIMIT  7u
#define SMC_DIAG_MAX_READ          32u

#pragma pack(push, 1)
typedef struct {
    uint32_t Version;
    uint32_t Function;
    uint8_t  Key[4];
    uint32_t Size;
    uint32_t FanIndex;
    uint32_t TargetRpmBits;
} SMC_DIAG_IN;

typedef struct {
    uint32_t SessionUp;
    uint32_t Crashed;
    uint64_t ShmemAddress;
    uint32_t NotificationCount;
    uint32_t LastResultCode;
    uint64_t ConnectedMask;
    uint32_t Size;
    uint8_t  Data[SMC_DIAG_MAX_READ];
    uint32_t KeySize;
    uint8_t  KeyTypeCode[4];
    uint32_t KeyFlags;
} SMC_DIAG_OUT;
#pragma pack(pop)

static HANDLE open_smc_device(void)
{
    GUID guid = GUID_DEVINTERFACE_APPLE_SMC_CLI;
    HDEVINFO info = SetupDiGetClassDevsW(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    SP_DEVICE_INTERFACE_DATA did;
    DWORD req = 0;
    PSP_DEVICE_INTERFACE_DETAIL_DATA_W detail;
    HANDLE h = INVALID_HANDLE_VALUE;

    if (info == INVALID_HANDLE_VALUE)
        return INVALID_HANDLE_VALUE;

    ZeroMemory(&did, sizeof(did));
    did.cbSize = sizeof(did);
    if (!SetupDiEnumDeviceInterfaces(info, NULL, &guid, 0, &did)) {
        SetupDiDestroyDeviceInfoList(info);
        return INVALID_HANDLE_VALUE;
    }

    SetupDiGetDeviceInterfaceDetailW(info, &did, NULL, 0, &req, NULL);
    if (req == 0) {
        SetupDiDestroyDeviceInfoList(info);
        return INVALID_HANDLE_VALUE;
    }

    detail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)calloc(1, req);
    if (!detail) {
        SetupDiDestroyDeviceInfoList(info);
        return INVALID_HANDLE_VALUE;
    }
    detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

    if (SetupDiGetDeviceInterfaceDetailW(info, &did, detail, req, &req, NULL)) {
        h = CreateFileW(detail->DevicePath,
                        GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE,
                        NULL, OPEN_EXISTING, 0, NULL);
    }

    free(detail);
    SetupDiDestroyDeviceInfoList(info);
    return h;
}

static BOOL smc_call(HANDLE h, const SMC_DIAG_IN *in, SMC_DIAG_OUT *out)
{
    DWORD returned = 0;
    ZeroMemory(out, sizeof(*out));
    return DeviceIoControl(h, SMC_DIAG_IOCTL,
                           (LPVOID)in, (DWORD)sizeof(*in),
                           out, (DWORD)sizeof(*out),
                           &returned, NULL);
}

static BOOL smc_key_info(HANDLE h, const char key[4], uint32_t *size_out, char type_out[5], uint32_t *flags_out)
{
    SMC_DIAG_IN in;
    SMC_DIAG_OUT out;

    ZeroMemory(&in, sizeof(in));
    in.Version = SMC_DIAG_VERSION;
    in.Function = SMC_DIAG_GET_KEY_INFO;
    memcpy(in.Key, key, 4);
    if (!smc_call(h, &in, &out) || !out.SessionUp)
        return FALSE;
    if (size_out) *size_out = out.KeySize;
    if (type_out) {
        memcpy(type_out, out.KeyTypeCode, 4);
        type_out[4] = '\0';
    }
    if (flags_out) *flags_out = out.KeyFlags;
    return TRUE;
}

static BOOL smc_read_key(HANDLE h, const char key[4], uint32_t size, uint8_t *buf, uint32_t *actual)
{
    SMC_DIAG_IN in;
    SMC_DIAG_OUT out;

    if (size == 0 || size > SMC_DIAG_MAX_READ)
        return FALSE;
    ZeroMemory(&in, sizeof(in));
    in.Version = SMC_DIAG_VERSION;
    in.Function = SMC_DIAG_READ_KEY;
    memcpy(in.Key, key, 4);
    in.Size = size;
    if (!smc_call(h, &in, &out) || !out.SessionUp || out.Size == 0)
        return FALSE;
    if (out.Size > size)
        out.Size = size;
    memcpy(buf, out.Data, out.Size);
    if (actual) *actual = out.Size;
    return TRUE;
}

static uint16_t rd_u16le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint16_t rd_u16be(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static float rd_f32le(const uint8_t *p)
{
    uint32_t bits = rd_u32le(p);
    float f = 0.0f;
    memcpy(&f, &bits, sizeof(f));
    return f;
}

static uint32_t f32_to_bits(float f)
{
    uint32_t bits = 0u;
    memcpy(&bits, &f, sizeof(bits));
    return bits;
}

static void print_temp(HANDLE h, const char *label, const char *key)
{
    uint32_t sz = 0, got = 0;
    char tc[5] = { 0 };
    uint8_t buf[SMC_DIAG_MAX_READ] = { 0 };

    if (!smc_key_info(h, key, &sz, tc, NULL))
        return;
    if (sz == 4 && strcmp(tc, "flt ") == 0 && smc_read_key(h, key, 4, buf, &got)) {
        printf("  %-10s (%s): %.1f C\n", label, key, rd_f32le(buf));
    }
}

static int cmd_status(HANDLE h)
{
    uint8_t buf[SMC_DIAG_MAX_READ] = { 0 };
    uint32_t sz = 0, got = 0;
    char tc[5] = { 0 };
    uint32_t key_count = 0;
    uint32_t fan_count = 0;
    BOOL has_ftst = FALSE;
    uint32_t i;

    if (smc_read_key(h, "#KEY", 4, buf, &got) && got == 4) {
        key_count = ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16) |
                    ((uint32_t)buf[2] << 8) | (uint32_t)buf[3];
        printf("SMC Keys: %u\n", key_count);
    }

    has_ftst = smc_key_info(h, "Ftst", &sz, tc, NULL) && sz == 1;
    if (smc_read_key(h, "FNum", 1, buf, &got) && got == 1) {
        fan_count = buf[0];
        if (fan_count > 4) fan_count = 4;
    }
    printf("Fans: %u (Ftst=%s)\n", fan_count, has_ftst ? "present" : "absent");
    for (i = 0; i < fan_count; i++) {
        char k[4] = { 'F', (char)('0' + i), 0, 0 };
        float ac = 0, mn = 0, mx = 0, tg = 0;
        uint8_t md = 0xFF;

        k[2] = 'A'; k[3] = 'c';
        if (smc_read_key(h, k, 4, buf, &got) && got == 4) ac = rd_f32le(buf);
        k[2] = 'M'; k[3] = 'n';
        if (smc_read_key(h, k, 4, buf, &got) && got == 4) mn = rd_f32le(buf);
        k[2] = 'M'; k[3] = 'x';
        if (smc_read_key(h, k, 4, buf, &got) && got == 4) mx = rd_f32le(buf);
        k[2] = 'T'; k[3] = 'g';
        if (smc_read_key(h, k, 4, buf, &got) && got == 4) tg = rd_f32le(buf);
        k[2] = 'M'; k[3] = 'd';
        if (smc_read_key(h, k, 1, buf, &got) && got == 1) md = buf[0];
        printf("  Fan %u: Ac=%.0f RPM  Tg=%.0f RPM  Range=[%.0f..%.0f]  Mode=%u\n",
               i, ac, tg, mn, mx, (unsigned)md);
    }

    printf("Temps:\n");
    print_temp(h, "SoC Die", "TVD0");
    print_temp(h, "CPU P", "Tp00");
    print_temp(h, "GPU Die", "Tf34");
    print_temp(h, "Skin", "Ts0P");
    print_temp(h, "Battery", "TB0T");

    printf("Battery:\n");
    {
        uint32_t bcf0_sz = 0;
        BOOL b0rm_native = smc_key_info(h, "BCF0", &bcf0_sz, tc, NULL) && bcf0_sz == 1;
        uint16_t b0dc = 0, b0fc = 0, b0rm = 0, b0av = 0, b0ct = 0;
        int16_t b0ac = 0;
        int32_t b0ap = 0;

        if (smc_read_key(h, "B0DC", 2, buf, &got) && got == 2) b0dc = rd_u16le(buf);
        if (smc_read_key(h, "B0FC", 2, buf, &got) && got == 2) b0fc = rd_u16le(buf);
        if (smc_read_key(h, "B0RM", 2, buf, &got) && got == 2)
            b0rm = b0rm_native ? rd_u16le(buf) : rd_u16be(buf);
        if (smc_read_key(h, "B0AV", 2, buf, &got) && got == 2) b0av = rd_u16le(buf);
        if (smc_read_key(h, "B0AC", 2, buf, &got) && got == 2) b0ac = (int16_t)rd_u16le(buf);
        if (smc_read_key(h, "B0AP", 4, buf, &got) && got == 4) b0ap = (int32_t)rd_u32le(buf);
        if (smc_read_key(h, "B0CT", 2, buf, &got) && got == 2) b0ct = rd_u16le(buf);

        printf("  B0DC=%u mAh  B0FC=%u mAh  B0RM=%u mAh (%s)  Cycles=%u\n",
               b0dc, b0fc, b0rm, b0rm_native ? "LE" : "BE", b0ct);
        printf("  B0AV=%u mV  B0AC=%d mA  B0AP=%d mW\n", b0av, (int)b0ac, (int)b0ap);
        if (smc_key_info(h, "BRSC", &sz, tc, NULL) && (sz == 1 || sz == 2) &&
            smc_read_key(h, "BRSC", sz, buf, &got)) {
            uint32_t brsc = (got == 1) ? buf[0] : rd_u16le(buf);
            printf("  BRSC=%u (sz=%u)\n", brsc, got);
        }
        if (smc_key_info(h, "CHWA", &sz, tc, NULL) && sz == 1 &&
            smc_read_key(h, "CHWA", 1, buf, &got)) {
            printf("  CHWA=%u\n", (unsigned)buf[0]);
        }
        if (smc_key_info(h, "CHLS", &sz, tc, NULL) && sz == 2 &&
            smc_read_key(h, "CHLS", 2, buf, &got)) {
            printf("  CHLS=0x%04X\n", (unsigned)rd_u16le(buf));
        }
    }
    return 0;
}

static uint32_t get_fan_count(HANDLE h)
{
    uint8_t buf[SMC_DIAG_MAX_READ] = { 0 };
    uint32_t got = 0;
    if (smc_read_key(h, "FNum", 1, buf, &got) && got == 1) {
        return buf[0] > 4 ? 4u : (uint32_t)buf[0];
    }
    return 0u;
}

static int cmd_set_fan(HANDLE h, const char *target, const char *rpm_str)
{
    char *end = NULL;
    double rpm_d = strtod(rpm_str, &end);
    uint32_t count = get_fan_count(h);
    uint32_t start = 0, limit = count, i;
    int rc = 0;

    if (end == rpm_str || rpm_d < 0.0 || rpm_d > 10000.0) {
        fprintf(stderr, "invalid rpm: %s\n", rpm_str);
        return 2;
    }
    if (strcmp(target, "all") != 0) {
        long idx = strtol(target, &end, 10);
        if (end == target || idx < 0 || (uint32_t)idx >= count) {
            fprintf(stderr, "invalid fan index: %s (FNum=%u)\n", target, count);
            return 2;
        }
        start = (uint32_t)idx;
        limit = start + 1u;
    }

    for (i = start; i < limit; i++) {
        SMC_DIAG_IN in;
        SMC_DIAG_OUT out;
        ZeroMemory(&in, sizeof(in));
        in.Version = SMC_DIAG_VERSION;
        in.Function = SMC_DIAG_SET_FAN_TARGET;
        in.FanIndex = i;
        in.TargetRpmBits = f32_to_bits((float)rpm_d);
        if (!smc_call(h, &in, &out)) {
            fprintf(stderr, "Fan %u SET_FAN_TARGET failed (err=%lu)\n", i, GetLastError());
            rc = 1;
        } else {
            float applied = (out.Size == 4) ? rd_f32le(out.Data) : (float)rpm_d;
            printf("Fan %u: target applied = %.0f RPM\n", i, applied);
        }
    }
    return rc;
}

static int cmd_auto_fan(HANDLE h, const char *target)
{
    uint32_t count = get_fan_count(h);
    uint32_t start = 0, limit = count, i;
    int rc = 0;

    if (target && strcmp(target, "all") != 0) {
        char *end = NULL;
        long idx = strtol(target, &end, 10);
        if (end == target || idx < 0 || (uint32_t)idx >= count) {
            fprintf(stderr, "invalid fan index: %s (FNum=%u)\n", target, count);
            return 2;
        }
        start = (uint32_t)idx;
        limit = start + 1u;
    }

    for (i = start; i < limit; i++) {
        SMC_DIAG_IN in;
        SMC_DIAG_OUT out;
        ZeroMemory(&in, sizeof(in));
        in.Version = SMC_DIAG_VERSION;
        in.Function = SMC_DIAG_SET_FAN_AUTO;
        in.FanIndex = i;
        if (!smc_call(h, &in, &out)) {
            fprintf(stderr, "Fan %u SET_FAN_AUTO failed (err=%lu)\n", i, GetLastError());
            rc = 1;
        } else {
            printf("Fan %u: restored to auto mode\n", i);
        }
    }
    return rc;
}

static int cmd_charge_limit(HANDLE h, const char *pct_str)
{
    char *end = NULL;
    long pct = strtol(pct_str, &end, 10);
    SMC_DIAG_IN in;
    SMC_DIAG_OUT out;

    if (end == pct_str || pct < 0 || pct > 100) {
        fprintf(stderr, "charge-limit percent must be 0..100 (0/100 = unlimited)\n");
        return 2;
    }
    ZeroMemory(&in, sizeof(in));
    in.Version = SMC_DIAG_VERSION;
    in.Function = SMC_DIAG_SET_CHARGE_LIMIT;
    in.Size = (uint32_t)pct;
    if (!smc_call(h, &in, &out)) {
        fprintf(stderr, "SET_CHARGE_LIMIT failed (err=%lu)\n", GetLastError());
        return 1;
    }
    if (out.Size == 4) {
        printf("Charge limit applied: %u%%\n", rd_u32le(out.Data));
    } else {
        printf("Charge limit request sent (%ld%%)\n", pct);
    }
    return 0;
}

static void usage(void)
{
    fprintf(stderr,
            "Usage:\n"
            "  smc-fan-ctl status\n"
            "  smc-fan-ctl set <fan_idx|all> <rpm>\n"
            "  smc-fan-ctl auto [fan_idx|all]\n"
            "  smc-fan-ctl charge-limit <0..100>\n");
}

int main(int argc, char **argv)
{
    HANDLE h;
    int rc = 0;

    if (argc >= 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        usage();
        return 0;
    }

    h = open_smc_device();
    if (h == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "Failed to open GUID_DEVINTERFACE_APPLE_SMC (err=%lu)\n", GetLastError());
        return 1;
    }

    if (argc == 1 || strcmp(argv[1], "status") == 0) {
        rc = cmd_status(h);
    } else if (strcmp(argv[1], "set") == 0 && argc == 4) {
        rc = cmd_set_fan(h, argv[2], argv[3]);
    } else if (strcmp(argv[1], "auto") == 0 && (argc == 2 || argc == 3)) {
        rc = cmd_auto_fan(h, argc == 3 ? argv[2] : "all");
    } else if (strcmp(argv[1], "charge-limit") == 0 && argc == 3) {
        rc = cmd_charge_limit(h, argv[2]);
    } else {
        usage();
        rc = 2;
    }

    CloseHandle(h);
    return rc;
}
